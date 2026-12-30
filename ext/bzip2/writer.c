#include "writer.h"

/*
 * Small writes are collected up to this size. Compressing a lot at once makes
 * it worth letting other threads run meanwhile, see bz_run.
 */
#define BZ_RB_CHUNK (1024 * 1024)
#define BZ_RB_LARGE (256 * 1024) /* writes from this size on aren't collected */
#define BZ_RB_RELEASE 65536

/*
 * What a writer needs to finish its stream lives in an object of its own, which
 * is also the writer's finalizer. Ruby runs finalizers when the writer has been
 * collected, or at exit, at a point where it's safe to call methods on the
 * underlying IO. That isn't safe in the functions that free memory during GC.
 */
struct bz_stream_out {
    struct bz_shared shared;
    bz_stream bzs;
    VALUE pid, ractor;
    int blocks, work, flags;
    int active, failed, used, finalizing;
    char *in;                     /* collected input, not compressed from `in_off` on */
    size_t in_off, in_len, in_cap;
    char *buf;                    /* compressed output */
    size_t buf_size;
};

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
    if (out->active) {
        out->active = 0;
        BZ2_bzCompressEnd(&out->bzs);
        rb_gc_adjust_memory_usage(-(ssize_t)bz_out_native_size(out));
    }
    xfree(out->in);
    xfree(out->buf);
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

    return sizeof(*out) + out->in_cap + out->buf_size + (out->active ? bz_out_native_size(out) : 0);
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
    err = bz_run(BZ2_bzCompress, &out->bzs, action,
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
        if (out->flags & BZ2_RB_INTERNAL) {
            rb_str_cat(out->shared.io, out->buf, (long)len);
        } else {
            rb_funcall(out->shared.io, id_write, 1, rb_str_new(out->buf, (long)len));
        }
    }
    out->failed = 0;
    return err;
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
    if (!(out->flags & BZ2_RB_INTERNAL) && rb_respond_to(out->shared.io, id_flush)) {
        rb_funcall(out->shared.io, id_flush, 0);
    }
    return Qnil;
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
 *    initialize(io = nil, level: 9, work: 0)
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
 */
static VALUE bz_writer_init(int argc, VALUE *argv, VALUE obj) {
    struct bz_stream_out *out = bz_get_out(obj);
    struct bz_writer *writer;
    VALUE io, blocks, work, options[2];
    const ID names[2] = { rb_intern("level"), rb_intern("work") };
    int blocks_i, work_i;

    bz_get_options(&argc, argv, 2, names, options);
    rb_scan_args(argc, argv, "03", &io, &blocks, &work);
    if (!NIL_P(options[0])) {
        blocks = options[0];
    }
    if (!NIL_P(options[1])) {
        work = options[1];
    }
    blocks_i = NIL_P(blocks) ? DEFAULT_BLOCKS : NUM2INT(blocks);
    work_i = NIL_P(work) ? 0 : NUM2INT(work);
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

/* There has to be room for it below BZ_RB_CHUNK */
static void bz_out_collect(struct bz_stream_out *out, VALUE str) {
    size_t len = (size_t)RSTRING_LEN(str);

    if (out->in_len + len > out->in_cap) {
        size_t cap = out->in_cap ? out->in_cap : 1024;

        while (cap < out->in_len + len) {
            cap *= 2;
        }
        REALLOC_N(out->in, char, cap);
        out->in_cap = cap;
    }
    if (len) {
        memcpy(out->in + out->in_len, RSTRING_PTR(str), len);
        out->in_len += len;
    }
}

static VALUE bz_writer_write_body(VALUE arg) {
    struct bz_write_args *args = (struct bz_write_args *)arg;
    struct bz_stream_out *out = args->out;
    size_t len = (size_t)RSTRING_LEN(args->str), off = 0;

    bz_out_start(out);
    if (len >= BZ_RB_LARGE || out->in_len + len > BZ_RB_CHUNK) {
        bz_out_feed_collected(out);
    }
    if (len >= BZ_RB_LARGE) {
        bz_out_feed(out, RSTRING_PTR(args->str), len, &off);
    } else {
        bz_out_collect(out, args->str);
    }
    return Qnil;
}

VALUE bz_writer_write_str(VALUE obj, VALUE str) {
    struct bz_write_args args;

    args.out = bz_get_open_out(obj);
    if (!args.out->shared.busy && args.out->active && !args.out->failed &&
        RSTRING_LEN(str) < BZ_RB_LARGE &&
        args.out->in_len + (size_t)RSTRING_LEN(str) <= BZ_RB_CHUNK) {
        /* No other thread runs during this, so small writes needn't lock */
        bz_out_collect(args.out, str);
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
