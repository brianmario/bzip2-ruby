#include "reader.h"

/*
 * How much to ask the underlying IO for at a time. Reading waits until all of it
 * is there, so it's only a lot for files, which don't keep anyone waiting.
 */
#define BZ_RB_READSIZE 1024
#define BZ_RB_FILE_READSIZE (256 * 1024)

/* How much to decompress at a time, once it turns out that there's a lot */
#define BZ_RB_MAX_FILL (4 * 1024 * 1024)
#define BZ_RB_RELEASE_IN 65536
#define BZ_RB_RELEASE_OUT 131072

enum bz_reader_state {
    BZ_FRESH,   /* nothing read yet */
    BZ_RUNNING, /* in the middle of a compressed stream */
    BZ_BETWEEN, /* a stream ended, and what follows it hasn't been looked at */
    BZ_DONE,    /* no more streams */
    BZ_FAILED   /* the data was invalid, `error` says how */
};

struct bz_reader {
    struct bz_shared shared;
    bz_stream bzs;
    VALUE in;          /* compressed input, a String that nothing else changes */
    size_t in_off;     /* how much of it is used */
    char *buf;         /* decompressed data, unread from `pos` up to `len` */
    size_t pos, len, cap;
    size_t fill;       /* how much room to make for the next step */
    int filled;        /* the last step used all of its room, so there's more to come */
    LONG_LONG total;   /* bytes decompressed so far */
    enum bz_reader_state state;
    int error, small, flags, read_size;
    long lineno;
};

static size_t bz_reader_native_size(const struct bz_reader *r) {
    return r->small ? 2400000 : 3700000;
}

static void bz_reader_mark(void *ptr) {
    struct bz_reader *r = ptr;

    rb_gc_mark(r->shared.io);
    rb_gc_mark(r->shared.mutex);
    rb_gc_mark(r->shared.owner);
    rb_gc_mark(r->in);
}

static void bz_reader_end(struct bz_reader *r, enum bz_reader_state state) {
    if (r->state == BZ_RUNNING) {
        BZ2_bzDecompressEnd(&r->bzs);
        rb_gc_adjust_memory_usage(-(ssize_t)bz_reader_native_size(r));
    }
    r->state = state;
}

static void bz_reader_release(struct bz_reader *r) {
    bz_reader_end(r, BZ_FRESH);
    xfree(r->buf);
    r->buf = NULL;
    r->pos = r->len = r->cap = 0;
    r->fill = BZ_RB_BLOCKSIZE;
}

static void bz_reader_free(void *ptr) {
    bz_reader_release(ptr);
    xfree(ptr);
}

static size_t bz_reader_memsize(const void *ptr) {
    const struct bz_reader *r = ptr;

    return sizeof(*r) + r->cap + (r->state == BZ_RUNNING ? bz_reader_native_size(r) : 0);
}

static const rb_data_type_t bz_reader_type = {
    "Bzip2::Reader",
    { bz_reader_mark, bz_reader_free, bz_reader_memsize },
    0, 0, RUBY_TYPED_FREE_IMMEDIATELY
};

static struct bz_reader *bz_get_any_reader(VALUE obj) {
    struct bz_reader *r;

    TypedData_Get_Struct(obj, struct bz_reader, &bz_reader_type, r);
    return r;
}

static struct bz_reader *bz_get_reader(VALUE obj) {
    struct bz_reader *r = bz_get_any_reader(obj);

    bz_check_open(&r->shared);
    return r;
}

static size_t bz_in_left(const struct bz_reader *r) {
    return (size_t)RSTRING_LEN(r->in) - r->in_off;
}

/* Adds more input after what's left. Returns 0 if there is no more. */
static int bz_read_input(struct bz_reader *r) {
    VALUE str;

    if (r->flags & BZ2_RB_INTERNAL) {
        return 0;
    }
    str = rb_funcall(r->shared.io, id_read, 1, INT2FIX(r->read_size));
    if (!RB_TYPE_P(str, T_STRING) || RSTRING_LEN(str) == 0) {
        return 0;
    }
    if (bz_in_left(r)) {
        VALUE rest = rb_str_new(RSTRING_PTR(r->in) + r->in_off, bz_str_len(bz_in_left(r)));

        str = rb_str_cat(rest, RSTRING_PTR(str), RSTRING_LEN(str));
    }
    /* The IO may use the same String for the next read */
    r->in = rb_str_new_frozen(str);
    r->in_off = 0;
    return 1;
}

/*
 * Whether another compressed stream follows the one that ended. Tools like
 * pbzip2 write files as many small streams, and joining bz2 files gives a valid
 * bz2 file. Anything else is left for Bzip2::Reader#unused.
 */
static int bz_another_stream(struct bz_reader *r) {
    size_t i;

    for (i = 0; i < 4; i++) {
        char c;

        if (bz_in_left(r) <= i && !bz_read_input(r)) {
            return 0;
        }
        c = RSTRING_PTR(r->in)[r->in_off + i];
        if (i < 3 ? c != "BZh"[i] : (c < '1' || c > '9')) {
            return 0;
        }
    }
    return 1;
}

static void bz_reader_start(struct bz_reader *r) {
    int err;

    /* This can start a GC, so it comes first */
    rb_gc_adjust_memory_usage((ssize_t)bz_reader_native_size(r));
    memset(&r->bzs, 0, sizeof(r->bzs));
    r->bzs.bzalloc = bz_malloc;
    r->bzs.bzfree = bz_free;
    err = BZ2_bzDecompressInit(&r->bzs, 0, r->small);
    if (err != BZ_OK) {
        rb_gc_adjust_memory_usage(-(ssize_t)bz_reader_native_size(r));
        bz_raise(err);
    }
    r->state = BZ_RUNNING;
}

/* Finds out what follows a stream that ended */
static void bz_reader_settle(struct bz_reader *r) {
    if (r->state == BZ_BETWEEN) {
        if (bz_another_stream(r)) {
            bz_reader_start(r);
        } else {
            r->state = BZ_DONE;
        }
    }
}

static int bz_decompress_step(void *bzs, int action) {
    return BZ2_bzDecompress(bzs);
}

/*
 * Decompresses some more data and adds it to what hasn't been read yet. Returns
 * 0 at the end of the data, and raises if the input is invalid or cut off.
 */
static int bz_fill(struct bz_reader *r) {
    if (r->state == BZ_DONE) {
        return 0;
    }
    if (r->pos) {
        memmove(r->buf, r->buf + r->pos, r->len - r->pos);
        r->len -= r->pos;
        r->pos = 0;
    }
    while (1) {
        size_t left, room, out;
        unsigned int in_chunk, out_chunk;
        int err, raised, large;

        rb_thread_check_ints();
        bz_reader_settle(r);
        if (r->state == BZ_DONE) {
            return 0;
        }
        if (r->state == BZ_FAILED) {
            bz_raise(r->error);
        }
        if (r->state == BZ_FRESH) {
            bz_reader_start(r);
        }
        if (!bz_in_left(r) && !bz_read_input(r)) {
            bz_raise(BZ_UNEXPECTED_EOF);
        }

        left = bz_in_left(r);
        /*
         * The step that has all of a block's input does most of the work for it,
         * even if there's little room for the output. This makes that one release.
         */
        large = r->bzs.total_in_lo32 + left >= BZ_RB_RELEASE_IN;
        if (large && r->fill < BZ_RB_RELEASE_OUT) {
            r->fill = BZ_RB_RELEASE_OUT;
        }
        if (r->cap - r->len < r->fill) {
            size_t cap = r->cap * 2;

            if (cap < r->len + r->fill) {
                cap = r->len + r->fill;
            }
            REALLOC_N(r->buf, char, cap);
            r->cap = cap;
        }
        room = r->cap - r->len;
        in_chunk = left > INT_MAX ? INT_MAX : (unsigned int)left;
        out_chunk = room > INT_MAX ? INT_MAX : (unsigned int)room;
        r->bzs.next_in = RSTRING_PTR(r->in) + r->in_off;
        r->bzs.avail_in = in_chunk;
        r->bzs.next_out = r->buf + r->len;
        r->bzs.avail_out = out_chunk;
        err = bz_run(bz_decompress_step, &r->bzs, 0,
            (in_chunk >= 4096 || (large && r->filled)) && out_chunk >= BZ_RB_RELEASE_OUT ? BZ_OFFLOAD : BZ_HOLD, &raised);
        r->in_off += in_chunk - r->bzs.avail_in;
        out = out_chunk - r->bzs.avail_out;
        r->len += out;
        r->total += out;
        if (err == BZ_STREAM_END) {
            bz_reader_end(r, BZ_BETWEEN);
        } else if (err != BZ_OK) {
            r->error = err;
            bz_reader_end(r, BZ_FAILED);
        }
        r->filled = out == room;
        if (r->filled && r->fill < BZ_RB_MAX_FILL) {
            r->fill *= 4;
        }
        if (raised) {
            rb_jump_tag(raised);
        }
        if (out) {
            return 1;
        }
    }
}

static VALUE bz_take(struct bz_reader *r, size_t n) {
    VALUE str = rb_str_new(r->buf + r->pos, bz_str_len(n));

    r->pos += n;
    return str;
}

/* Puts data in front of what hasn't been read yet */
static void bz_put_back(struct bz_reader *r, const char *ptr, size_t n) {
    if (n > r->pos) {
        size_t unread = r->len - r->pos;
        size_t cap = n + unread + BZ_RB_BLOCKSIZE;
        char *buf = ALLOC_N(char, cap);

        if (unread) {
            memcpy(buf + n, r->buf + r->pos, unread);
        }
        xfree(r->buf);
        r->buf = buf;
        r->cap = cap;
        r->pos = n;
        r->len = n + unread;
    }
    r->pos -= n;
    if (n) {
        memcpy(r->buf + r->pos, ptr, n);
    }
}

struct bz_read_args {
    struct bz_reader *r;
    long n;            /* bytes to read at most, or -1 for no limit */
    const char *sep;
    size_t sep_len;
    int paragraph;
    int buffered;      /* return Qundef instead of decompressing more */
    int found;         /* set if the line ends with the separator */
};

static VALUE bz_read_body(VALUE arg) {
    struct bz_read_args *args = (struct bz_read_args *)arg;
    struct bz_reader *r = args->r;
    int fresh = r->state == BZ_FRESH;
    VALUE res = rb_str_new(0, 0);

    while (args->n < 0 || RSTRING_LEN(res) < args->n) {
        size_t avail = r->len - r->pos;

        if (args->n >= 0 && avail > (size_t)(args->n - RSTRING_LEN(res))) {
            avail = (size_t)(args->n - RSTRING_LEN(res));
        }
        if (avail) {
            rb_str_cat(res, r->buf + r->pos, bz_str_len(avail));
            r->pos += avail;
        } else if (!bz_fill(r)) {
            break;
        }
    }
    /* Reading everything gives an empty string once, if there is no data */
    if (RSTRING_LEN(res) == 0 && args->n != 0 && !(fresh && args->n < 0)) {
        return Qnil;
    }
    return res;
}

static VALUE bz_read_bytes(VALUE obj, long n) {
    struct bz_read_args args = { 0 };

    args.r = bz_get_reader(obj);
    if (!args.r->shared.busy && n >= 0 && (size_t)n <= args.r->len - args.r->pos) {
        /* No other thread runs during this, so small reads needn't lock */
        return bz_take(args.r, (size_t)n);
    }
    args.n = n;
    return bz_exclusive(obj, &args.r->shared, bz_read_body, (VALUE)&args);
}

static void bz_skip_newlines(struct bz_reader *r) {
    do {
        while (r->pos < r->len) {
            if (r->buf[r->pos] != '\n') {
                return;
            }
            r->pos++;
        }
    } while (bz_fill(r));
}

static VALUE bz_gets_body(VALUE arg) {
    struct bz_read_args *args = (struct bz_read_args *)arg;
    struct bz_reader *r = args->r;
    size_t scanned = 0, limit = args->n < 0 ? SIZE_MAX : (size_t)args->n;
    VALUE res;

    if (args->paragraph) {
        bz_skip_newlines(r);
    }
    while (1) {
        size_t avail = r->len - r->pos;

        if (avail > limit) {
            avail = limit;
        }

        while (avail - scanned >= args->sep_len) {
            const char *start = r->buf + r->pos + scanned;
            const char *found = memchr(start, args->sep[0], avail - scanned - args->sep_len + 1);

            if (!found) {
                scanned = avail - args->sep_len + 1;
                break;
            }
            scanned = (size_t)(found - (r->buf + r->pos));
            if (memcmp(found, args->sep, args->sep_len) == 0) {
                res = bz_take(r, scanned + args->sep_len);
                if (args->paragraph) {
                    bz_skip_newlines(r);
                }
                r->lineno++;
                args->found = 1;
                return res;
            }
            scanned++;
        }
        if (avail == limit) {
            r->lineno++;
            return bz_take(r, limit);
        }
        if (args->buffered) {
            return Qundef;
        }
        if (!bz_fill(r)) {
            break;
        }
    }
    if (r->len == r->pos) {
        return Qnil;
    }
    r->lineno++;
    return bz_take(r, r->len - r->pos);
}

/* The arguments of #gets and the like: ([sep], [limit], chomp: false), as in IO */
struct bz_line_args {
    VALUE sep;
    long limit;
    int chomp;
};

static struct bz_line_args bz_parse_line_args(int argc, VALUE *argv) {
    struct bz_line_args line = { rb_rs, -1, 0 };

    const ID names[1] = { rb_intern("chomp") };
    VALUE chomp;

    bz_get_options(&argc, argv, 1, names, &chomp);
    line.chomp = RTEST(chomp);
    rb_check_arity(argc, 0, 2);
    if (argc == 2 || (argc == 1 && (NIL_P(argv[0]) || RB_TYPE_P(argv[0], T_STRING)))) {
        line.sep = argv[0];
        if (!NIL_P(line.sep)) {
            Check_Type(line.sep, T_STRING);
        }
        argc--;
        argv++;
    }
    if (argc && !NIL_P(argv[0])) {
        line.limit = NUM2LONG(argv[0]);
        if (line.limit < 0) {
            line.limit = -1;
        }
    }
    if (!NIL_P(line.sep)) {
        line.sep = rb_str_new_frozen(line.sep);
    }
    return line;
}

/* Reading lines of no length would never end */
static struct bz_line_args bz_parse_lines_args(int argc, VALUE *argv) {
    struct bz_line_args line = bz_parse_line_args(argc, argv);

    if (line.limit == 0) {
        rb_raise(rb_eArgError, "invalid limit: 0");
    }
    return line;
}

static VALUE bz_read_line(VALUE obj, const struct bz_line_args *line) {
    struct bz_read_args args = { 0 };
    VALUE sep = line->sep, res;

    args.r = bz_get_reader(obj);
    if (line->limit == 0) {
        return rb_str_new(0, 0);
    }
    if (NIL_P(sep)) {
        res = bz_read_bytes(obj, line->limit);
        return NIL_P(res) || RSTRING_LEN(res) == 0 ? Qnil : res;
    }
    args.n = line->limit;
    args.sep = RSTRING_PTR(sep);
    args.sep_len = (size_t)RSTRING_LEN(sep);
    if (args.sep_len == 0) {
        args.sep = "\n\n";
        args.sep_len = 2;
        args.paragraph = 1;
    }
    /* No other thread runs while this only looks at the buffer, so it needn't lock */
    args.buffered = !args.r->shared.busy && !args.paragraph;
    res = args.buffered ? bz_gets_body((VALUE)&args) : Qundef;
    if (res == Qundef) {
        args.buffered = 0;
        res = bz_exclusive(obj, &args.r->shared, bz_gets_body, (VALUE)&args);
    }
    if (line->chomp && args.found) {
        /* This also removes the \r of \r\n, as IO does */
        res = rb_funcall(res, rb_intern("chomp"), 1, sep);
    }
    RB_GC_GUARD(sep);
    return res;
}

/*
 * Creates a new Bzip2::Reader
 * @private
 */
static VALUE bz_reader_s_alloc(VALUE klass) {
    struct bz_reader *r;
    VALUE obj = TypedData_Make_Struct(klass, struct bz_reader, &bz_reader_type, r);

    r->shared.io = Qnil;
    r->in = Qnil;
    r->shared.mutex = Qnil;
    r->shared.mutex = rb_mutex_new();
    return obj;
}

static VALUE bz_close_body(VALUE arg) {
    struct bz_reader *r = (struct bz_reader *)arg;
    VALUE io = r->shared.io;

    r->shared.io = Qnil;
    r->in = Qnil;
    r->in_off = 0;
    bz_reader_release(r);
    return io;
}

/*
 * Closes this reader to disallow further reads.
 *
 *     reader = Bzip2::Reader.new File.open('file', 'rb')
 *     reader.close
 *
 *     reader.closed? # => true
 *
 * @return [File, nil] the io with which the reader was created, or `nil` if
 *    the reader opened it, or is closed already
 */
static VALUE bz_reader_close(VALUE obj) {
    struct bz_reader *r = bz_get_any_reader(obj);
    VALUE io = bz_exclusive_close(obj, &r->shared, bz_close_body, (VALUE)r);

    if (NIL_P(io)) {
        return Qnil;
    }
    if (r->flags & BZ2_RB_CLOSE) {
        return bz_io_close(io);
    }
    return (r->flags & BZ2_RB_INTERNAL) ? Qnil : io;
}

/*
 * Closes this reader like Bzip2::Reader#close, and the underlying io as well
 *
 * @return [nil]
 */
static VALUE bz_reader_close_bang(VALUE obj) {
    struct bz_reader *r = bz_get_any_reader(obj);

    if (!NIL_P(r->shared.io) && !(r->flags & BZ2_RB_INTERNAL)) {
        r->flags |= BZ2_RB_CLOSE;
    }
    bz_reader_close(obj);
    return Qnil;
}

/*
 * Tests whether this reader has be closed.
 *
 * @return [Boolean] `true` if it is or `false` otherwise.
 */
static VALUE bz_reader_closed(VALUE obj) {
    return NIL_P(bz_get_any_reader(obj)->shared.io) ? Qtrue : Qfalse;
}

/*
 * Returns the underlying io, or the String, which the reader was created with
 *
 * @return [File, String] whatever the stream was constructed with
 * @raise [IOError] if the stream has been closed
 */
static VALUE bz_reader_to_io(VALUE obj) {
    return bz_get_reader(obj)->shared.io;
}

/* Opens a file, and creates a reader that will close it */
static VALUE bz_reader_open_file(int argc, VALUE *argv, VALUE klass) {
    VALUE res, *args;

    if (argc < 1) {
        rb_raise(rb_eArgError, "invalid number of arguments");
    }
    args = ALLOCA_N(VALUE, argc);
    MEMCPY(args, argv, VALUE, argc);
    args[0] = rb_funcall(rb_cFile, id_open, 2, argv[0], rb_str_new_cstr("rb"));
    res = bz_new_with_file(klass, argc, args);
    bz_get_reader(res)->flags |= BZ2_RB_CLOSE;
    return res;
}

/*
 * call-seq:
 *   open(filename, &block=nil) -> Bzip2::Reader
 *
 * @param [String] filename the name of the file to read from
 * @yieldparam [Bzip2::Reader] reader the Bzip2::Reader instance
 *
 * If a block is given, the created Bzip2::Reader instance is yielded to the
 * block and will be closed when the block completes. It is guaranteed via
 * `ensure` that the reader is closed
 *
 * If a block is not given, a Bzip2::Reader instance will be returned
 *
 *     Bzip2::Reader.open('file') { |f| puts f.gets }
 *
 *     reader = Bzip2::Reader.open('file')
 *     puts reader.gets
 *     reader.close
 *
 * @return [Bzip2::Reader, nil]
 */
static VALUE bz_reader_s_open(int argc, VALUE *argv, VALUE klass) {
    VALUE res = bz_reader_open_file(argc, argv, klass);

    if (rb_block_given_p()) {
        return rb_ensure(rb_yield, res, bz_reader_close, res);
    }
    return res;
}

/*
 * call-seq:
 *    initialize(io, small: false)
 *
 * Creates a new stream for reading a bzip file or string
 *
 * @param [File, string, #read] io the source for input data. If the source is
 *    a file or something responding to #read, then data will be read via #read,
 *    otherwise if the input is a string it will be taken as the literal data
 *    to decompress
 * @param [Boolean] small whether to use less memory, at half the speed. This can
 *    be a positional argument as well
 */
static VALUE bz_reader_init(int argc, VALUE *argv, VALUE obj) {
    struct bz_reader *r = bz_get_any_reader(obj);
    VALUE io, small, small_option, in = rb_str_new(0, 0);
    const ID names[1] = { rb_intern("small") };
    int flags = 0, read_size = BZ_RB_READSIZE;

    bz_get_options(&argc, argv, 1, names, &small_option);
    rb_scan_args(argc, argv, "11", &io, &small);
    if (!NIL_P(small_option)) {
        small = small_option;
    }
    if (rb_respond_to(io, id_read)) {
        if (RB_TYPE_P(io, T_FILE)) {
            rb_io_t *fptr;

            GetOpenFile(io, fptr);
            rb_io_check_readable(fptr);
            if (RTEST(rb_funcall(rb_cFile, rb_intern("file?"), 1, io))) {
                read_size = BZ_RB_FILE_READSIZE;
            }
        } else if (bz_io_closed(io)) {
            rb_raise(rb_eArgError, "closed object");
        }
    } else {
        if (!rb_respond_to(io, id_str)) {
            rb_raise(rb_eArgError, "first argument must respond to #read");
        }
        io = rb_funcall(io, id_str, 0);
        if (!RB_TYPE_P(io, T_STRING)) {
            rb_raise(rb_eArgError, "#to_str must return a String");
        }
        in = io;
        flags = BZ2_RB_INTERNAL;
    }
    in = rb_str_new_frozen(in);
    if (!NIL_P(r->shared.io) || r->shared.busy) {
        rb_raise(rb_eIOError, "already initialized");
    }
    r->shared.io = io;
    r->in = in;
    r->in_off = 0;
    /* People pass a mode here, such as "rb", as if this were File.open */
    r->small = RTEST(small) && !RB_TYPE_P(small, T_STRING);
    r->flags = flags;
    r->read_size = read_size;
    r->fill = BZ_RB_BLOCKSIZE;
    r->lineno = 0;
    r->total = 0;
    return obj;
}

/*
 * call-seq:
 *    read(len = nil, buffer = nil)
 *
 * Read decompressed data from the stream.
 *
 *     Bzip2::Reader.new(Bzip2.compress('ab')).read    # => "ab"
 *     Bzip2::Reader.new(Bzip2.compress('ab')).read(1) # => "a"
 *
 * @return [String, nil] the decompressed data read or `nil` if eoz has been
 *    reached
 * @param [Integer] len the number of decompressed bytes which should be read.
 *    If nothing is specified, the entire stream is read
 * @param [String] buffer a string to put the data in and return, instead of a new one
 */
VALUE bz_reader_read(int argc, VALUE *argv, VALUE obj) {
    long n = -1;
    VALUE res;

    rb_check_arity(argc, 0, 2);
    if (argc && !NIL_P(argv[0])) {
        n = NUM2LONG(argv[0]);
        if (n < 0) {
            rb_raise(rb_eArgError, "negative length %ld given", n);
        }
    }
    if (argc < 2 || NIL_P(argv[1])) {
        return bz_read_bytes(obj, n);
    }
    StringValue(argv[1]);
    rb_str_modify(argv[1]);
    res = bz_read_bytes(obj, n);
    rb_str_replace(argv[1], NIL_P(res) ? rb_str_new(0, 0) : res);
    return NIL_P(res) ? Qnil : argv[1];
}

struct bz_str_args {
    struct bz_reader *r;
    VALUE str;
};

static VALUE bz_put_back_body(VALUE arg) {
    struct bz_str_args *args = (struct bz_str_args *)arg;

    if (args->r->state == BZ_FRESH) {
        bz_raise(BZ_SEQUENCE_ERROR);
    }
    bz_put_back(args->r, RSTRING_PTR(args->str), (size_t)RSTRING_LEN(args->str));
    return Qnil;
}

/* Runs `body` with a String that nothing changes while this waits */
static VALUE bz_exclusive_str(VALUE obj, VALUE str, VALUE (*body)(VALUE)) {
    struct bz_str_args args;

    Check_Type(str, T_STRING);
    args.r = bz_get_reader(obj);
    args.str = str = rb_str_new_frozen(str);
    bz_exclusive(obj, &args.r->shared, body, (VALUE)&args);
    RB_GC_GUARD(str);
    return Qnil;
}

/*
 * call-seq:
 *    ungetc(byte)
 *
 * "Ungets" a character/byte. This rewinds the stream by 1 character and inserts
 * the given character into that position. The next read will return the given
 * character as the first one read
 *
 *     reader = Bzip2::Reader.new Bzip2.compress('abc')
 *     reader.getc         # => 97
 *     reader.ungetc 97    # => nil
 *     reader.getc         # => 97
 *     reader.ungetc 42    # => nil
 *     reader.getc         # => 42
 *     reader.getc         # => 98
 *     reader.getc         # => 99
 *     reader.ungetc 100   # => nil
 *     reader.getc         # => 100
 *
 * @param [Integer] byte the byte to 'unget'
 * @return [nil] always
 */
static VALUE bz_reader_ungetc(VALUE obj, VALUE a) {
    char c = (char)NUM2INT(a);

    return bz_exclusive_str(obj, rb_str_new(&c, 1), bz_put_back_body);
}

/*
 * call-seq:
 *    ungets(str)
 *
 * Equivalently "unget" a string. When called on a string that was just read
 * from the stream, this inserts the string back into the stream to br read
 * again.
 *
 * When called with a string which hasn't been read from the stream, it does
 * the same thing, and the next read line/data will start from the beginning
 * of the given data and the continue on with the rest of the stream.
 *
 *     reader = Bzip2::Reader.new Bzip2.compress("a\nb")
 *     reader.gets           # => "a\n"
 *     reader.ungets "a\n"   # => nil
 *     reader.gets           # => "a\n"
 *     reader.ungets "foo"   # => nil
 *     reader.gets           # => "foob"
 *
 * @param [String] str the string to insert back into the stream
 * @return [nil] always
 */
static VALUE bz_reader_ungets(VALUE obj, VALUE a) {
    return bz_exclusive_str(obj, a, bz_put_back_body);
}

/*
 * Reads one character from the stream, returning the byte read.
 *
 *     reader = Bzip2::Reader.new Bzip2.compress('ab')
 *     reader.getc # => 97
 *     reader.getc # => 98
 *     reader.getc # => nil
 *
 * @return [Integer, nil] the byte value of the character read or `nil` if eoz
 *    has been reached
 */
static VALUE bz_reader_getc(VALUE obj) {
    VALUE str = bz_read_bytes(obj, 1);

    return NIL_P(str) ? Qnil : INT2FIX((unsigned char)RSTRING_PTR(str)[0]);
}

NORETURN(static void bz_eoz_error(void));
static void bz_eoz_error(void) {
    rb_raise(bz_eEOZError, "End of Zip component reached");
}

/*
 * Performs the same as Bzip2::Reader#getc except Bzip2::EOZError is raised if
 * eoz has been readhed
 *
 * @raise [Bzip2::EOZError] if eoz has been reached
 */
static VALUE bz_reader_readchar(VALUE obj) {
    VALUE res = bz_reader_getc(obj);

    if (NIL_P(res)) {
        bz_eoz_error();
    }
    return res;
}

/*
 * call-seq:
 *    gets(sep = "\n", limit = nil, chomp: false)
 *
 * Reads a line from the stream until the separator is reached. This does not
 * throw an exception, but rather returns nil if an eoz/eof error occurs
 *
 *     reader = Bzip2::Reader.new Bzip2.compress("a\nb")
 *     reader.gets # => "a\n"
 *     reader.gets # => "b"
 *     reader.gets # => nil
 *
 * @return [String, nil] the read data or nil if eoz has been reached
 * @see Bzip2::Reader#readline
 */
static VALUE bz_reader_gets_m(int argc, VALUE *argv, VALUE obj) {
    struct bz_line_args args = bz_parse_line_args(argc, argv);
    VALUE str = bz_read_line(obj, &args);

    if (!NIL_P(str)) {
        rb_lastline_set(str);
    }
    return str;
}

/*
 * call-seq:
 *    readline(sep = "\n", limit = nil, chomp: false)
 *
 * Reads one line from the stream and returns it (including the separator)
 *
 *     reader = Bzip2::Reader.new Bzip2.compress("a\nb")
 *     reader.readline # => "a\n"
 *     reader.readline # => "b"
 *     reader.readline # => raises Bzip2::EOZError
 *
 *
 * @param [String] sep the newline separator character
 * @return [String] the read line
 * @see Bzip2::Reader.readlines
 * @raise [Bzip2::EOZError] if the stream has reached its end
 */
static VALUE bz_reader_readline(int argc, VALUE *argv, VALUE obj) {
    VALUE res = bz_reader_gets_m(argc, argv, obj);

    if (NIL_P(res)) {
        bz_eoz_error();
    }
    return res;
}

/*
 * call-seq:
 *    readlines(sep = "\n", limit = nil, chomp: false)
 *
 * Reads the lines of the files and returns the result as an array.
 *
 * If the stream has reached eoz, then an empty array is returned
 *
 * @param [String] sep the newline separator character
 * @return [Array] an array of lines read
 * @see Bzip2::Reader.readlines
 */
static VALUE bz_reader_readlines(int argc, VALUE *argv, VALUE obj) {
    struct bz_line_args args = bz_parse_lines_args(argc, argv);
    VALUE line, ary = rb_ary_new();

    while (!NIL_P(line = bz_read_line(obj, &args))) {
        rb_ary_push(ary, line);
    }
    return ary;
}

/*
 * call-seq:
 *    each(sep = "\n", limit = nil, chomp: false, &block)
 *
 * Iterates over the lines of the stream.
 *
 * @param [String] sep the byte which separates lines
 * @yieldparam [String] line the next line of the file (including the separator
 *    character)
 * @see Bzip2::Reader.foreach
 */
static VALUE bz_reader_each_line(int argc, VALUE *argv, VALUE obj) {
    struct bz_line_args args;
    VALUE line;

    RETURN_ENUMERATOR(obj, argc, argv);
    args = bz_parse_lines_args(argc, argv);
    while (!NIL_P(line = bz_read_line(obj, &args))) {
        rb_yield(line);
    }
    return obj;
}

/*
 * call-seq:
 *    each_byte(&block)
 *
 * Iterates over the decompressed bytes of the file.
 *
 *     Bzip2::Writer.open('file'){ |f| f << 'asdf' }
 *     reader = Bzip2::Reader.new File.open('file', 'rb')
 *     reader.each_byte{ |b| puts "#{b} #{b.chr}" }
 *
 *     # Output:
 *     # 97 a
 *     # 115 s
 *     # 100 d
 *     # 102 f
 *
 * @yieldparam [Integer] byte the decompressed bytes of the file
 */
static VALUE bz_reader_each_byte(VALUE obj) {
    VALUE byte;

    RETURN_ENUMERATOR(obj, 0, 0);
    while (!NIL_P(byte = bz_reader_getc(obj))) {
        rb_yield(byte);
    }
    return obj;
}

static VALUE bz_unused_body(VALUE arg) {
    struct bz_reader *r = (struct bz_reader *)arg;
    VALUE res;

    bz_reader_settle(r);
    if (r->state != BZ_DONE) {
        return Qnil;
    }
    res = rb_str_new(RSTRING_PTR(r->in) + r->in_off, bz_str_len(bz_in_left(r)));
    r->in_off = (size_t)RSTRING_LEN(r->in);
    return res;
}

/*
 * Returns the input that follows the compressed data, if there is any and it
 * isn't compressed data as well. It's only returned once.
 *
 * @return [String, nil] the input which wasn't used, or `nil` if the end of the
 *    compressed data hasn't been reached
 */
static VALUE bz_reader_unused(VALUE obj) {
    struct bz_reader *r = bz_get_reader(obj);

    return bz_exclusive(obj, &r->shared, bz_unused_body, (VALUE)r);
}

static VALUE bz_set_unused_body(VALUE arg) {
    struct bz_str_args *args = (struct bz_str_args *)arg;
    struct bz_reader *r = args->r;
    VALUE in = rb_str_new(RSTRING_PTR(r->in) + r->in_off, bz_str_len(bz_in_left(r)));

    rb_str_cat(in, RSTRING_PTR(args->str), RSTRING_LEN(args->str));
    r->in = rb_str_new_frozen(in);
    r->in_off = 0;
    return Qnil;
}

/*
 * call-seq:
 *    unused=(str)
 *
 * Adds compressed data to be read before the rest of the io, such as what
 * another reader of the same io returned from Bzip2::Reader#unused.
 *
 * @param [String] str the compressed data
 */
static VALUE bz_reader_set_unused(VALUE obj, VALUE a) {
    return bz_exclusive_str(obj, a, bz_set_unused_body);
}

static VALUE bz_eof_body(VALUE arg) {
    struct bz_reader *r = (struct bz_reader *)arg;

    return r->pos == r->len && !bz_fill(r) ? Qtrue : Qfalse;
}

/*
 * Test whether all of the data has been read. Like IO#eof?, this reads ahead if
 * it has to.
 *
 * @return [Boolean] `true` if there is nothing more to read or `false` otherwise
 */
static VALUE bz_reader_eof(VALUE obj) {
    struct bz_reader *r = bz_get_reader(obj);

    return bz_exclusive(obj, &r->shared, bz_eof_body, (VALUE)r);
}

/*
 * Test whether the end of the bzip stream has been reached. This is the same as
 * Bzip2::Reader#eof?, except before the first read.
 *
 * @return [Boolean, nil] `true` if the reader is at the end of the bz stream,
 *                   `false` if it isn't, or `nil` if nothing has been read yet
 */
static VALUE bz_reader_eoz(VALUE obj) {
    return bz_get_reader(obj)->state == BZ_FRESH ? Qnil : bz_reader_eof(obj);
}

static VALUE bz_finish_body(VALUE arg) {
    struct bz_reader *r = (struct bz_reader *)arg;

    if (r->state != BZ_FRESH) {
        do {
            r->pos = r->len;
        } while (bz_fill(r));
        bz_reader_release(r);
    }
    return Qnil;
}

/*
 * Skips the rest of the compressed data. If the io has more after that, the next
 * read starts over from there.
 *
 * @return [nil] always
 */
static VALUE bz_reader_finish(VALUE obj) {
    struct bz_reader *r = bz_get_reader(obj);

    return bz_exclusive(obj, &r->shared, bz_finish_body, (VALUE)r);
}

struct foreach_arg {
    int argc;
    VALUE *argv;
    VALUE reader;
};

static VALUE bz_foreach_body(VALUE arg) {
    struct foreach_arg *args = (struct foreach_arg *)arg;

    bz_reader_each_line(args->argc, args->argv, args->reader);
    return Qnil;
}

static VALUE bz_readlines_body(VALUE arg) {
    struct foreach_arg *args = (struct foreach_arg *)arg;

    return bz_reader_readlines(args->argc, args->argv, args->reader);
}

static VALUE bz_with_file(int argc, VALUE *argv, VALUE klass, VALUE (*body)(VALUE)) {
    struct foreach_arg args;

    rb_check_arity(argc, 1, 4);
    args.argc = argc - 1;
    args.argv = argv + 1;
    args.reader = bz_reader_open_file(1, argv, klass);
    return rb_ensure(body, (VALUE)&args, bz_reader_close, args.reader);
}

/*
 * call-seq:
 *    foreach(filename, &block)
 *
 * Reads a bz2 compressed file and yields each line to the block
 *
 *     Bzip2::Writer.open('file'){ |f| f << "a\n" << "b\n" << "c\n\nd" }
 *     Bzip2::Reader.foreach('file'){ |l| p l }
 *
 *     # Output:
 *     # "a\n"
 *     # "b\n"
 *     # "c\n"
 *     # "\n"
 *     # "d"
 *
 * @param [String] filename the path to the file to open
 * @yieldparam [String] each line of the file
 */
static VALUE bz_reader_s_foreach(int argc, VALUE *argv, VALUE klass) {
    RETURN_ENUMERATOR(klass, argc, argv);
    return bz_with_file(argc, argv, klass, bz_foreach_body);
}

/*
 * call-seq:
 *    readlines(filename, separator="\n")
 *
 * Opens the given bz2 compressed file for reading and decompresses the file,
 * returning an array of the lines of the file. A line is denoted by the
 * separator argument.
 *
 *     Bzip2::Writer.open('file'){ |f| f << "a\n" << "b\n" << "c\n\nd" }
 *
 *     Bzip2::Reader.readlines('file')      # => ["a\n", "b\n", "c\n", "\n", "d"]
 *     Bzip2::Reader.readlines('file', 'c') # => ["a\nb\nc", "\n\nd"]
 *
 * @param [String] filename the path to the file to read
 * @param [String] separator the character to denote a newline in the file
 * @see Bzip2::Reader#readlines
 * @return [Array] an array of lines for the file
 * @raise [Bzip2::Error] if the file is not a valid bz2 compressed file
 */
static VALUE bz_reader_s_readlines(int argc, VALUE *argv, VALUE klass) {
    return bz_with_file(argc, argv, klass, bz_readlines_body);
}

/*
 * Returns the current line number that the stream is at. This number is based
 * on how many lines have been read, whichever separator was used
 *
 *     reader = Bzip2::Reader.new Bzip2.compress("a\nb")
 *     reader.lineno     # => 0
 *     reader.readline   # => "a\n"
 *     reader.lineno     # => 1
 *     reader.readline   # => "b"
 *     reader.lineno     # => 2
 *
 * @return [Integer] the current line number
 */
static VALUE bz_reader_lineno(VALUE obj) {
    return LONG2NUM(bz_get_reader(obj)->lineno);
}

/*
 * call-seq:
 *    lineno=(num)
 *
 * Sets the internal line number count that this stream should be set at
 *
 *     reader = Bzip2::Reader.new Bzip2.compress("a\nb")
 *     reader.lineno     # => 0
 *     reader.readline   # => "a\n"
 *     reader.lineno     # => 1
 *     reader.lineno = 0
 *     reader.readline   # => "b"
 *     reader.lineno     # => 1
 *
 * @note This does not actually rewind or move the stream forward
 * @param [Integer] lineno the line number which the stream should consider
 *    being set at
 * @return [Integer] the line number provided
 */
static VALUE bz_reader_set_lineno(VALUE obj, VALUE lineno) {
    long n = NUM2LONG(lineno);

    bz_get_reader(obj)->lineno = n;
    return lineno;
}

/*
 * Returns the position in the decompressed data, in bytes
 *
 *     reader = Bzip2::Reader.new Bzip2.compress("a\nb")
 *     reader.gets # => "a\n"
 *     reader.pos  # => 2
 *
 * @return [Integer] how many bytes have been read
 */
static VALUE bz_reader_pos(VALUE obj) {
    struct bz_reader *r = bz_get_reader(obj);
    LONG_LONG pos = r->total - (LONG_LONG)(r->len - r->pos);

    /* More may have been put back than was read */
    return LL2NUM(pos < 0 ? 0 : pos);
}

void Init_bzip2_reader(VALUE bz_mBzip2) {
    bz_cReader = rb_define_class_under(bz_mBzip2, "Reader", rb_cObject);
    rb_include_module(bz_cReader, rb_mEnumerable);
    rb_define_alloc_func(bz_cReader, bz_reader_s_alloc);
    rb_define_singleton_method(bz_cReader, "open",      bz_reader_s_open, -1);
    rb_define_singleton_method(bz_cReader, "foreach",   bz_reader_s_foreach,   -1);
    rb_define_singleton_method(bz_cReader, "readlines", bz_reader_s_readlines, -1);
    rb_define_method(bz_cReader, "initialize",  bz_reader_init,      -1);
    rb_define_method(bz_cReader, "read",        bz_reader_read,      -1);
    rb_define_method(bz_cReader, "unused",      bz_reader_unused,     0);
    rb_define_method(bz_cReader, "unused=",     bz_reader_set_unused, 1);
    rb_define_method(bz_cReader, "ungetc",      bz_reader_ungetc,     1);
    rb_define_method(bz_cReader, "ungets",      bz_reader_ungets,     1);
    rb_define_method(bz_cReader, "getc",        bz_reader_getc,       0);
    rb_define_method(bz_cReader, "getbyte",     bz_reader_getc,       0);
    rb_define_method(bz_cReader, "gets",        bz_reader_gets_m,    -1);
    rb_define_method(bz_cReader, "readchar",    bz_reader_readchar,   0);
    rb_define_method(bz_cReader, "readbyte",    bz_reader_readchar,   0);
    rb_define_method(bz_cReader, "readline",    bz_reader_readline,  -1);
    rb_define_method(bz_cReader, "readlines",   bz_reader_readlines, -1);
    rb_define_method(bz_cReader, "each",        bz_reader_each_line, -1);
    rb_define_method(bz_cReader, "each_byte",   bz_reader_each_byte,  0);
    rb_define_method(bz_cReader, "close",       bz_reader_close,      0);
    rb_define_method(bz_cReader, "close!",      bz_reader_close_bang, 0);
    rb_define_method(bz_cReader, "finish",      bz_reader_finish,     0);
    rb_define_method(bz_cReader, "closed?",     bz_reader_closed,     0);
    rb_define_method(bz_cReader, "eoz?",        bz_reader_eoz,        0);
    rb_define_method(bz_cReader, "eof?",        bz_reader_eof,        0);
    rb_define_method(bz_cReader, "lineno",      bz_reader_lineno,     0);
    rb_define_method(bz_cReader, "lineno=",     bz_reader_set_lineno, 1);
    rb_define_method(bz_cReader, "pos",         bz_reader_pos,        0);
    rb_define_method(bz_cReader, "to_io",       bz_reader_to_io,      0);
    rb_define_alias(bz_cReader, "tell", "pos");
    rb_define_alias(bz_cReader, "each_line", "each");
    rb_define_alias(bz_cReader, "closed", "closed?");
    rb_define_alias(bz_cReader, "eoz", "eoz?");
    rb_define_alias(bz_cReader, "eof", "eof?");
}
