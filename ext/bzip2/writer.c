#include "writer.h"

#ifdef HAVE_PTHREAD_CREATE
#include <pthread.h>
#include <signal.h>
#endif

/*
 * Small writes are collected up to this size. Compressing a lot at once makes
 * it worth letting other threads run meanwhile, see bz_run.
 */
#define BZ_RB_CHUNK (1024 * 1024)
#define BZ_RB_LARGE (256 * 1024) /* writes from this size on aren't collected */
#define BZ_RB_RELEASE 65536
#define BZ_RB_MAX_THREADS 256

/*
 * What a writer needs to finish its stream lives in an object of its own, which
 * is also the writer's finalizer. Ruby runs finalizers when the writer has been
 * collected, or at exit, at a point where it's safe to call methods on the
 * underlying IO. That isn't safe in the functions that free memory during GC.
 */
struct bz_piece;

struct bz_stream_out {
    struct bz_shared shared;
    bz_stream bzs;
    VALUE pid, ractor;
    int blocks, work, flags;
    int active, failed, used, finalizing;
    char *in;                     /* collected input, not compressed from `in_off` on */
    size_t in_off, in_len, in_cap;
    size_t in_max;                /* how much to collect */
    char *buf;                    /* compressed output */
    size_t buf_size;
    int threads;                  /* with more than one, only what follows is used, not bzs and buf */
    int pieces_len, wrote_piece;
    struct bz_piece *pieces;
};

/*
 * With several threads, the input is cut into pieces, and each one becomes a
 * stream of its own. They're cut at the same places for any number of threads,
 * so that the output is the same.
 */
struct bz_piece {
    const char *in;
    size_t in_len;
    char *out;
    unsigned int out_len;
    int err;
};

struct bz_batch {
    struct bz_piece *pieces;
    int len, next;
    int blocks, work, threads;
#ifdef HAVE_PTHREAD_CREATE
    pthread_mutex_t mutex;
#endif
};

/* One block, which has room for this much, unless the data has many short runs */
static size_t bz_piece_size(const struct bz_stream_out *out) {
    return 100000 * (size_t)out->blocks - 19;
}

/* The most that a piece can take up when it's compressed, according to libbz2's manual */
static size_t bz_piece_out_size(const struct bz_stream_out *out) {
    size_t size = bz_piece_size(out);

    return size + size / 100 + 601;
}

struct bz_writer {
    VALUE out;
};

static VALUE bz_cStreamOut;

static size_t bz_out_native_size(const struct bz_stream_out *out) {
    return 400000 + 800000 * (size_t)out->blocks;
}

static void bz_out_mark(void *ptr) {
    struct bz_stream_out *out = ptr;

    rb_gc_mark(out->shared.io);
    rb_gc_mark(out->shared.mutex);
    rb_gc_mark(out->shared.owner);
    rb_gc_mark(out->pid);
    rb_gc_mark(out->ractor);
}

static void bz_out_end(struct bz_stream_out *out) {
    int i;

    if (out->active && out->threads > 1) {
        out->active = 0;
    } else if (out->active) {
        out->active = 0;
        BZ2_bzCompressEnd(&out->bzs);
        rb_gc_adjust_memory_usage(-(ssize_t)bz_out_native_size(out));
    }
    xfree(out->in);
    xfree(out->buf);
    for (i = 0; i < out->pieces_len; i++) {
        xfree(out->pieces[i].out);
    }
    xfree(out->pieces);
    out->pieces = NULL;
    out->pieces_len = 0;
    out->in = out->buf = NULL;
    out->buf_size = 0;
    out->in_off = out->in_len = out->in_cap = 0;
}

static void bz_out_free(void *ptr) {
    bz_out_end(ptr);
    xfree(ptr);
}

static size_t bz_out_memsize(const void *ptr) {
    const struct bz_stream_out *out = ptr;

    size_t size = sizeof(*out) + out->in_cap + out->buf_size;

    if (out->threads > 1) {
        return size + (size_t)out->pieces_len * (sizeof(*out->pieces) + bz_piece_out_size(out));
    }
    return size + (out->active ? bz_out_native_size(out) : 0);
}

static const rb_data_type_t bz_out_type = {
    "Bzip2::Writer::StreamOut",
    { bz_out_mark, bz_out_free, bz_out_memsize },
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY
};

static void bz_writer_mark(void *ptr) {
    rb_gc_mark(((struct bz_writer *)ptr)->out);
}

static size_t bz_writer_memsize(const void *ptr) {
    return sizeof(struct bz_writer);
}

static const rb_data_type_t bz_writer_type = {
    "Bzip2::Writer",
    { bz_writer_mark, RUBY_DEFAULT_FREE, bz_writer_memsize },
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY
};

static struct bz_stream_out *bz_get_out(VALUE obj) {
    struct bz_writer *writer;
    struct bz_stream_out *out;

    TypedData_Get_Struct(obj, struct bz_writer, &bz_writer_type, writer);
    TypedData_Get_Struct(writer->out, struct bz_stream_out, &bz_out_type, out);
    return out;
}

static struct bz_stream_out *bz_get_open_out(VALUE obj) {
    struct bz_stream_out *out = bz_get_out(obj);

    bz_check_open(&out->shared);
    return out;
}

static void bz_out_start(struct bz_stream_out *out) {
    int err;

    if (out->failed) {
        bz_raise(BZ_IO_ERROR);
    }
    if (out->active) {
        return;
    }
    if (out->threads > 1) {
        if (out->blocks < 1 || out->blocks > 9 || out->work < 0 || out->work > 250) {
            bz_raise(BZ_PARAM_ERROR);
        }
        out->in_max = bz_piece_size(out) * (size_t)out->threads;
        out->wrote_piece = 0;
        out->active = out->used = 1;
        return;
    }
    /* These can start a GC or raise, so they come first */
    if (!out->buf) {
        /*
         * Has room for a whole block, so that compressing one takes one step. The
         * check is for sizes out of range, which libbz2 refuses below.
         */
        size_t size = out->blocks >= 1 && out->blocks <= 9 ? (out->blocks + 1) * 100000 : 1;

        out->buf = ALLOC_N(char, size);
        out->buf_size = size;
    }
    rb_gc_adjust_memory_usage((ssize_t)bz_out_native_size(out));
    memset(&out->bzs, 0, sizeof(out->bzs));
    out->bzs.bzalloc = bz_malloc;
    out->bzs.bzfree = bz_free;
    err = BZ2_bzCompressInit(&out->bzs, out->blocks, 0, out->work);
    if (err != BZ_OK) {
        rb_gc_adjust_memory_usage(-(ssize_t)bz_out_native_size(out));
        bz_raise(err);
    }
    out->active = out->used = 1;
}

static void bz_out_pass_on(struct bz_stream_out *out, const char *ptr, size_t len) {
    if (out->flags & BZ2_RB_INTERNAL) {
        rb_str_cat(out->shared.io, ptr, bz_str_len(len));
    } else {
        rb_funcall(out->shared.io, id_write, 1, rb_str_new(ptr, bz_str_len(len)));
    }
}

static int bz_compress_step(void *bzs, int action) {
    return BZ2_bzCompress(bzs, action);
}

/*
 * Compresses some input and passes on what comes out. If the IO raises, that
 * part of the stream is lost, so nothing may be written after it. The same goes
 * for a fiber that's interrupted while another thread compresses for it.
 */
static int bz_out_compress(struct bz_stream_out *out, int action, int release) {
    size_t len;
    int err, raised;

    out->bzs.next_out = out->buf;
    out->bzs.avail_out = (unsigned int)out->buf_size;
    err = bz_run(bz_compress_step, &out->bzs, action,
        /* Finalizers run in the middle of anything, such as the scheduler's own code */
        !release ? BZ_HOLD : out->finalizing ? BZ_RELEASE : BZ_OFFLOAD, &raised);
    out->failed = 1;
    if (raised) {
        rb_jump_tag(raised);
    }
    if (err < 0) {
        bz_raise(err);
    }
    len = out->buf_size - out->bzs.avail_out;
    if (len) {
        bz_out_pass_on(out, out->buf, len);
    }
    out->failed = 0;
    return err;
}

static void bz_compress_piece(struct bz_piece *piece, const struct bz_batch *batch) {
    bz_stream bzs;

    memset(&bzs, 0, sizeof(bzs));
    bzs.bzalloc = bz_malloc;
    bzs.bzfree = bz_free;
    piece->err = BZ2_bzCompressInit(&bzs, batch->blocks, 0, batch->work);
    if (piece->err != BZ_OK) {
        return;
    }
    bzs.next_in = (char *)piece->in;
    bzs.avail_in = (unsigned int)piece->in_len;
    bzs.next_out = piece->out;
    bzs.avail_out = piece->out_len;
    piece->err = BZ2_bzCompress(&bzs, BZ_FINISH);
    piece->out_len -= bzs.avail_out;
    BZ2_bzCompressEnd(&bzs);
}

static struct bz_piece *bz_next_piece(struct bz_batch *batch) {
    struct bz_piece *piece = NULL;

#ifdef HAVE_PTHREAD_CREATE
    pthread_mutex_lock(&batch->mutex);
#endif
    if (batch->next < batch->len) {
        piece = &batch->pieces[batch->next++];
    }
#ifdef HAVE_PTHREAD_CREATE
    pthread_mutex_unlock(&batch->mutex);
#endif
    return piece;
}

static void *bz_compress_pieces(void *arg) {
    struct bz_batch *batch = arg;
    struct bz_piece *piece;

    while ((piece = bz_next_piece(batch))) {
        bz_compress_piece(piece, batch);
    }
    return NULL;
}

/*
 * Compresses all of the pieces. The other threads only live as long as this, and
 * know nothing about Ruby. If they can't be started, fewer do all of the work.
 */
static int bz_batch_step(void *arg, int action) {
    struct bz_batch *batch = arg;
#ifdef HAVE_PTHREAD_CREATE
    pthread_t threads[BZ_RB_MAX_THREADS];
    int i, len = 0, want = (batch->threads < batch->len ? batch->threads : batch->len) - 1;
#ifndef _WIN32
    sigset_t all, old;
#endif

    pthread_mutex_init(&batch->mutex, NULL);
#ifndef _WIN32
    /* Signals are for Ruby's threads */
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
#endif
    while (len < want && pthread_create(&threads[len], NULL, bz_compress_pieces, batch) == 0) {
        len++;
    }
#ifndef _WIN32
    pthread_sigmask(SIG_SETMASK, &old, NULL);
#endif
#endif
    bz_compress_pieces(batch);
#ifdef HAVE_PTHREAD_CREATE
    for (i = 0; i < len; i++) {
        pthread_join(threads[i], NULL);
    }
    pthread_mutex_destroy(&batch->mutex);
#endif
    return BZ_OK;
}

/* Compresses at most `in_max` bytes on several threads, and passes them on in order */
static void bz_out_compress_pieces(struct bz_stream_out *out, const char *ptr, size_t len) {
    size_t size = bz_piece_size(out);
    struct bz_batch batch = { 0 };
    int i, raised;

    batch.len = len ? (int)((len + size - 1) / size) : 1;
    if (!out->pieces) {
        out->pieces = ZALLOC_N(struct bz_piece, out->threads);
    }
    for (i = 0; i < batch.len; i++) {
        struct bz_piece *piece = &out->pieces[i];

        if (i == out->pieces_len) {
            piece->out = ALLOC_N(char, bz_piece_out_size(out));
            out->pieces_len++;
        }
        piece->in = ptr + size * (size_t)i;
        piece->in_len = i < batch.len - 1 ? size : len - size * (size_t)i;
        piece->out_len = (unsigned int)bz_piece_out_size(out);
    }
    batch.pieces = out->pieces;
    batch.blocks = out->blocks;
    batch.work = out->work;
    batch.threads = out->threads;
    rb_thread_check_ints();
    bz_run(bz_batch_step, &batch, 0,
        len < BZ_RB_RELEASE ? BZ_HOLD : out->finalizing ? BZ_RELEASE : BZ_OFFLOAD, &raised);
    out->failed = 1;
    if (raised) {
        rb_jump_tag(raised);
    }
    for (i = 0; i < batch.len; i++) {
        if (out->pieces[i].err != BZ_STREAM_END) {
            bz_raise(out->pieces[i].err < 0 ? out->pieces[i].err : BZ_OUTBUFF_FULL);
        }
        bz_out_pass_on(out, out->pieces[i].out, out->pieces[i].out_len);
    }
    out->failed = 0;
    out->wrote_piece = 1;
}

/* Compresses `len` bytes, from `off` on, and moves `off` along */
static void bz_out_feed(struct bz_stream_out *out, const char *ptr, size_t len, size_t *off) {
    while (*off < len) {
        size_t chunk = len - *off > BZ_RB_CHUNK ? BZ_RB_CHUNK : len - *off;

        rb_thread_check_ints();
        out->bzs.next_in = (char *)ptr + *off;
        out->bzs.avail_in = (unsigned int)chunk;
        bz_out_compress(out, BZ_RUN, chunk >= BZ_RB_RELEASE);
        *off += chunk - out->bzs.avail_in;
    }
}

/* Compresses the input that was collected */
static void bz_out_feed_collected(struct bz_stream_out *out) {
    bz_out_feed(out, out->in, out->in_len, &out->in_off);
    out->in_off = out->in_len = 0;
}

static VALUE bz_out_flush_io(struct bz_stream_out *out) {
    if (!(out->flags & BZ2_RB_INTERNAL) && rb_respond_to(out->shared.io, id_flush)) {
        rb_funcall(out->shared.io, id_flush, 0);
    }
    return Qnil;
}

/* Ends the compressed stream, if there is one. More data starts another. */
static VALUE bz_out_finish(VALUE arg) {
    struct bz_stream_out *out = (struct bz_stream_out *)arg;
    int release;

    if (!out->active) {
        return Qnil;
    }
    if (out->failed) {
        bz_raise(BZ_IO_ERROR);
    }
    if (out->threads > 1) {
        /* Without any data, this writes an empty stream */
        if (out->in_len || !out->wrote_piece) {
            bz_out_compress_pieces(out, out->in, out->in_len);
        }
        bz_out_end(out);
        return bz_out_flush_io(out);
    }
    bz_out_feed_collected(out);
    out->bzs.next_in = NULL;
    out->bzs.avail_in = 0;
    /* The first step compresses the last block, and any others only write the rest */
    release = out->bzs.total_in_hi32 || out->bzs.total_in_lo32 >= BZ_RB_RELEASE;
    while (bz_out_compress(out, BZ_FINISH, release) != BZ_STREAM_END) {
        release = 0;
        rb_thread_check_ints();
    }
    bz_out_end(out);
    return bz_out_flush_io(out);
}

static VALUE bz_out_close_finish(VALUE arg) {
    struct bz_stream_out *out = (struct bz_stream_out *)arg;

    /* The write that failed has already raised */
    if (out->failed) {
        return Qnil;
    }
    /* A file without any stream in it isn't a valid bz2 file */
    if (!out->used && ((out->flags & BZ2_RB_INTERNAL) || !bz_io_closed(out->shared.io))) {
        bz_out_start(out);
    }
    return bz_out_finish(arg);
}

static VALUE bz_out_close_cleanup(VALUE arg) {
    struct bz_stream_out *out = (struct bz_stream_out *)arg;
    VALUE io = out->shared.io;

    bz_out_end(out);
    out->shared.io = Qnil;
    if (out->flags & BZ2_RB_CLOSE) {
        bz_io_close(io);
    }
    return Qnil;
}

static VALUE bz_out_close(VALUE arg) {
    struct bz_stream_out *out = (struct bz_stream_out *)arg;
    VALUE res = (out->flags & BZ2_RB_CLOSE) ? Qnil : out->shared.io;

    rb_ensure(bz_out_close_finish, arg, bz_out_close_cleanup, arg);
    return res;
}

/* The finalizer. `self` is a StreamOut, the writer is gone already. */
static VALUE bz_out_finalize(VALUE self, VALUE object_id) {
    struct bz_stream_out *out;

    TypedData_Get_Struct(self, struct bz_stream_out, &bz_out_type, out);
    /* A forked child has a copy of the writer, but the stream isn't its to end */
    if (NIL_P(out->shared.io) || out->shared.busy || out->pid != rb_funcall(rb_mProcess, id_pid, 0)) {
        return Qnil;
    }
    if (out->active && !out->failed && bz_io_closed(out->shared.io)) {
        rb_warn("Bzip2::Writer wasn't closed before its IO, so the compressed data is incomplete");
        return Qnil;
    }
    if (!out->active && !(out->flags & BZ2_RB_CLOSE)) {
        return Qnil;
    }
    /* Any Ractor may run this, but only its own may use the io */
    if (out->ractor != bz_current_ractor()) {
        rb_warn("Bzip2::Writer wasn't closed, and another Ractor can't do that, so the compressed data is incomplete");
        return Qnil;
    }
    out->finalizing = 1;
    /* Nothing else can get at it, and finalizers can't always lock a Mutex */
    out->shared.busy = 1;
    rb_ensure(bz_out_close, (VALUE)out, bz_not_busy, (VALUE)&out->shared);
    RB_GC_GUARD(self);
    return Qnil;
}

/*
 * Closes this writer for further use. The remaining data is compressed and
 * flushed.
 *
 * If the writer was constructed with an io object, that object is returned.
 * Otherwise, the actual compressed data is returned. Closing it again does
 * nothing, and returns nil
 *
 *     writer = Bzip2::Writer.new File.open('path', 'wb')
 *     writer << 'a'
 *     writer.close # => #<File:path>
 *
 *     writer = Bzip2::Writer.new
 *     writer << 'a'
 *     writer.close # => "BZh91AY&SY...
 */
VALUE bz_writer_close(VALUE obj) {
    struct bz_stream_out *out = bz_get_out(obj);

    return bz_exclusive_close(obj, &out->shared, bz_out_close, (VALUE)out);
}

/*
 * Closes this writer like Bzip2::Writer#close, and the underlying io as well
 *
 * @return [nil]
 */
static VALUE bz_writer_close_bang(VALUE obj) {
    struct bz_stream_out *out = bz_get_out(obj);

    if (!NIL_P(out->shared.io) && !(out->flags & BZ2_RB_INTERNAL)) {
        out->flags |= BZ2_RB_CLOSE;
    }
    bz_writer_close(obj);
    return Qnil;
}

/*
 * Tests whether this writer is closed
 *
 * @return [Boolean] `true` if the writer is closed or `false` otherwise
 */
static VALUE bz_writer_closed(VALUE obj) {
    return NIL_P(bz_get_out(obj)->shared.io) ? Qtrue : Qfalse;
}

/*
 * Returns the underlying io which the writer was created with. Without one,
 * returns the String which the compressed data is collected in.
 *
 * @return [File, String] similar to whatever the stream was constructed with
 * @raise [IOError] if the stream has been closed
 */
static VALUE bz_writer_to_io(VALUE obj) {
    return bz_get_open_out(obj)->shared.io;
}

static VALUE bz_writer_s_alloc(VALUE klass) {
    struct bz_writer *writer;
    struct bz_stream_out *out;
    VALUE obj = TypedData_Make_Struct(klass, struct bz_writer, &bz_writer_type, writer);

    writer->out = TypedData_Make_Struct(bz_cStreamOut, struct bz_stream_out, &bz_out_type, out);
    out->shared.io = out->shared.mutex = out->pid = out->ractor = Qnil;
    out->shared.mutex = rb_mutex_new();
    return obj;
}

/*
 * Ends the compressed stream and writes all of it to the underlying IO. Data
 * written after this starts another stream, which Bzip2::Reader and the `bzip2`
 * command read as a continuation of the first.
 *
 * If this writer was constructed with no underlying io object, the compressed
 * data is returned as a string, and the writer is closed.
 *
 * @return [String, nil]
 * @raise [IOError] if the stream has been closed
 */
static VALUE bz_writer_flush(VALUE obj) {
    struct bz_stream_out *out = bz_get_open_out(obj);

    if (out->flags & BZ2_RB_INTERNAL) {
        return bz_writer_close(obj);
    }
    return bz_exclusive(obj, &out->shared, bz_out_finish, (VALUE)out);
}

/*
 * call-seq:
 *   open(filename, mode='wb', &block=nil) -> Bzip2::Writer
 *
 * @param [String] filename the name of the file to write to
 * @param [String] mode a mode string passed to File.open
 * @yieldparam [Bzip2::Writer] writer the Bzip2::Writer instance
 *
 * If a block is given, the created Bzip2::Writer instance is yielded to the
 * block and will be closed when the block completes. It is guaranteed via
 * `ensure` that the writer is closed
 *
 * If a block is not given, a Bzip2::Writer instance will be returned
 *
 *     Bzip2::Writer.open('file') { |f| f << data }
 *
 *     writer = Bzip2::Writer.open('file')
 *     writer << data
 *     writer.close
 *
 * @return [Bzip2::Writer, nil]
 */
static VALUE bz_writer_s_open(int argc, VALUE *argv, VALUE klass) {
    VALUE res, file, *args;
    int has_mode, rest;

    if (argc < 1) {
        rb_raise(rb_eArgError, "invalid number of arguments");
    }
    has_mode = argc > 1 && !RB_TYPE_P(argv[1], T_HASH);
    file = rb_funcall(rb_cFile, id_open, 2, argv[0], has_mode ? argv[1] : rb_str_new_cstr("wb"));
    rb_io_binmode(file);

    /* The io takes the place of the name and the mode */
    args = ALLOCA_N(VALUE, argc);
    args[0] = file;
    rest = argc - 1 - has_mode;
    MEMCPY(args + 1, argv + 1 + has_mode, VALUE, rest);
    res = bz_new_with_file(klass, rest + 1, args);
    bz_get_open_out(res)->flags |= BZ2_RB_CLOSE;
    if (rb_block_given_p()) {
        return rb_ensure(rb_yield, res, bz_writer_close, res);
    }
    return res;
}

/*
 * call-seq:
 *    initialize(io = nil, level: 9, work: 0, threads: 1)
 *
 * Creates a new Bzip2::Writer for compressing a stream of data. An optional
 * io object (something responding to `write`) can be supplied which data
 * will be written to.
 *
 * If nothing is given, the Bzip2::Writer#flush method can be called to retrieve
 * the compressed stream so far.
 *
 *     writer = Bzip2::Writer.new File.open('files.bz2', 'wb')
 *     writer << 'a'
 *     writer << 'b'
 *     writer.close
 *
 *     writer = Bzip2::Writer.new
 *     writer << 'abcde'
 *     writer.flush # => 'abcde' compressed
 *
 * Always close the writer, and do it before closing the io. A writer which is
 * never closed ends its stream when it's garbage collected or when Ruby exits,
 * unless the io is closed by then.
 *
 * @param [File, #write] io the file which to write compressed data to
 * @param [Integer] level the block size, from 1 (100 kB) to 9 (900 kB). Larger
 *    blocks compress better, and use more memory
 * @param [Integer] work how hard to try on repetitive data, from 0 to 250.
 *    Both can be positional arguments as well, in this order
 * @param [Integer] threads how many threads to compress on, up to 256. With more
 *    than one, the result is made of many streams, one for each block. The bzip2
 *    command and Bzip2::Reader read all of them, but some programs stop after
 *    the first. Each thread uses about 10 MB at level 9
 */
static VALUE bz_writer_init(int argc, VALUE *argv, VALUE obj) {
    struct bz_stream_out *out = bz_get_out(obj);
    struct bz_writer *writer;
    VALUE io, blocks, work, options[3];
    const ID names[3] = { rb_intern("level"), rb_intern("work"), rb_intern("threads") };
    int blocks_i, work_i, threads;

    bz_get_options(&argc, argv, 3, names, options);
    rb_scan_args(argc, argv, "03", &io, &blocks, &work);
    if (!NIL_P(options[0])) {
        blocks = options[0];
    }
    if (!NIL_P(options[1])) {
        work = options[1];
    }
    blocks_i = NIL_P(blocks) ? DEFAULT_BLOCKS : NUM2INT(blocks);
    work_i = NIL_P(work) ? 0 : NUM2INT(work);
    threads = NIL_P(options[2]) ? 1 : NUM2INT(options[2]);
    if (threads < 1 || threads > BZ_RB_MAX_THREADS) {
        rb_raise(rb_eArgError, "threads has to be from 1 to %d", BZ_RB_MAX_THREADS);
    }
    if (!NIL_P(io)) {
        if (!rb_respond_to(io, id_write)) {
            rb_raise(rb_eArgError, "first argument must respond to #write");
        }
        if (RB_TYPE_P(io, T_FILE)) {
            rb_io_t *fptr;

            GetOpenFile(io, fptr);
            rb_io_check_writable(fptr);
        } else if (bz_io_closed(io)) {
            rb_raise(rb_eArgError, "closed object");
        }
    }
    if (!NIL_P(out->shared.io) || out->shared.busy) {
        rb_raise(rb_eIOError, "already initialized");
    }
    out->blocks = blocks_i;
    out->work = work_i;
    out->threads = threads;
    out->in_max = BZ_RB_CHUNK;
    out->failed = out->used = 0;
    if (NIL_P(io)) {
        out->flags = BZ2_RB_INTERNAL;
        out->shared.io = rb_str_new(0, 0);
    } else {
        out->flags = 0;
        out->pid = rb_funcall(rb_mProcess, id_pid, 0);
        out->ractor = bz_current_ractor();
        TypedData_Get_Struct(obj, struct bz_writer, &bz_writer_type, writer);
        rb_define_finalizer(obj, writer->out);
        out->shared.io = io;
    }
    return obj;
}

struct bz_write_args {
    struct bz_stream_out *out;
    VALUE str;
};

/* There has to be room for it below `in_max` */
static void bz_out_collect(struct bz_stream_out *out, const char *ptr, size_t len) {

    if (out->in_len + len > out->in_cap) {
        size_t cap = out->in_cap ? out->in_cap : 1024;

        while (cap < out->in_len + len) {
            cap *= 2;
        }
        REALLOC_N(out->in, char, cap);
        out->in_cap = cap;
    }
    if (len) {
        memcpy(out->in + out->in_len, ptr, len);
        out->in_len += len;
    }
}

static VALUE bz_out_compress_collected(VALUE arg) {
    struct bz_stream_out *out = (struct bz_stream_out *)arg;

    bz_out_compress_pieces(out, out->in, out->in_len);
    out->in_len = 0;
    return Qnil;
}

static void bz_out_write_pieces(struct bz_stream_out *out, const char *ptr, size_t len) {
    size_t before = out->in_len;
    int raised;

    while (len) {
        size_t n = out->in_max - out->in_len;

        if (n == 0) {
            rb_protect(bz_out_compress_collected, (VALUE)out, &raised);
            if (raised) {
                /* If it was interrupted before it started, forget the part that was just added */
                if (!out->failed) {
                    out->in_len = before;
                }
                rb_jump_tag(raised);
            }
            before = 0;
        } else if (out->in_len == 0 && len >= n) {
            /* Enough for all of the threads, so there's no need to copy it */
            bz_out_compress_pieces(out, ptr, n);
            ptr += n;
            len -= n;
        } else {
            n = len < n ? len : n;
            bz_out_collect(out, ptr, n);
            ptr += n;
            len -= n;
        }
    }
}

static VALUE bz_writer_write_body(VALUE arg) {
    struct bz_write_args *args = (struct bz_write_args *)arg;
    struct bz_stream_out *out = args->out;
    size_t len = (size_t)RSTRING_LEN(args->str), off = 0;

    bz_out_start(out);
    if (out->threads > 1) {
        bz_out_write_pieces(out, RSTRING_PTR(args->str), len);
        return Qnil;
    }
    if (len >= BZ_RB_LARGE || out->in_len + len > BZ_RB_CHUNK) {
        bz_out_feed_collected(out);
    }
    if (len >= BZ_RB_LARGE) {
        bz_out_feed(out, RSTRING_PTR(args->str), len, &off);
    } else {
        bz_out_collect(out, RSTRING_PTR(args->str), len);
    }
    return Qnil;
}

VALUE bz_writer_write_str(VALUE obj, VALUE str) {
    struct bz_write_args args;

    args.out = bz_get_open_out(obj);
    if (!args.out->shared.busy && args.out->active && !args.out->failed &&
        RSTRING_LEN(str) < BZ_RB_LARGE &&
        args.out->in_len + (size_t)RSTRING_LEN(str) <= args.out->in_max) {
        /* No other thread runs during this, so small writes needn't lock */
        bz_out_collect(args.out, RSTRING_PTR(str), (size_t)RSTRING_LEN(str));
        return Qnil;
    }
    /* The IO, or another thread, could change the original during the write */
    args.str = str = rb_str_new_frozen(str);
    bz_exclusive(obj, &args.out->shared, bz_writer_write_body, (VALUE)&args);
    RB_GC_GUARD(str);
    return Qnil;
}

/*
 * call-seq:
 *    write(data, ...)
 *
 * Actually writes some data into this stream.
 *
 * @param [String] data the data to write
 * @return [Integer] the length of the data which was written (uncompressed)
 * @raise [IOError] if the stream has been closed
 */
static VALUE bz_writer_write(int argc, VALUE *argv, VALUE obj) {
    size_t total = 0;
    int i;

    bz_get_open_out(obj);
    for (i = 0; i < argc; i++) {
        VALUE str = rb_obj_as_string(argv[i]);

        total += (size_t)RSTRING_LEN(str);
        bz_writer_write_str(obj, str);
    }
    return SIZET2NUM(total);
}

/*
 * call-seq:
 *    putc(num)
 *
 * Write one byte into this stream.
 * @param [Integer] num the number value of the character to write
 * @return [Integer] always 1
 * @raise [IOError] if the stream has been closed
 */
static VALUE bz_writer_putc(VALUE obj, VALUE a) {
    char c = NUM2CHR(a);

    bz_writer_write_str(obj, rb_str_new(&c, 1));
    return INT2FIX(1);
}

void Init_bzip2_writer(VALUE bz_mBzip2) {
    bz_cWriter = rb_define_class_under(bz_mBzip2, "Writer", rb_cObject);
    rb_define_alloc_func(bz_cWriter, bz_writer_s_alloc);
    rb_define_singleton_method(bz_cWriter, "open",  bz_writer_s_open,    -1);
    rb_define_method(bz_cWriter, "initialize",      bz_writer_init,      -1);
    rb_define_method(bz_cWriter, "write",           bz_writer_write,     -1);
    rb_define_method(bz_cWriter, "putc",            bz_writer_putc,       1);
    rb_define_method(bz_cWriter, "puts",            rb_io_puts,          -1);
    rb_define_method(bz_cWriter, "print",           rb_io_print,         -1);
    rb_define_method(bz_cWriter, "printf",          rb_io_printf,        -1);
    rb_define_method(bz_cWriter, "<<",              rb_io_addstr,         1);
    rb_define_method(bz_cWriter, "flush",           bz_writer_flush,      0);
    rb_define_method(bz_cWriter, "close",           bz_writer_close,      0);
    rb_define_method(bz_cWriter, "close!",          bz_writer_close_bang, 0);
    rb_define_method(bz_cWriter, "closed?",         bz_writer_closed,     0);
    rb_define_method(bz_cWriter, "to_io",           bz_writer_to_io,      0);
    rb_define_alias(bz_cWriter, "finish", "flush");
    rb_define_alias(bz_cWriter, "closed", "closed?");

    bz_cStreamOut = rb_define_class_under(bz_cWriter, "StreamOut", rb_cObject);
    rb_undef_alloc_func(bz_cStreamOut);
    rb_undef_method(CLASS_OF(bz_cStreamOut), "new");
    rb_define_method(bz_cStreamOut, "call", bz_out_finalize, 1);
    rb_funcall(bz_cWriter, rb_intern("private_constant"), 1, ID2SYM(rb_intern("StreamOut")));
}
