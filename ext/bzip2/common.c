#include "common.h"

/*
 * libbz2 calls these while its own state is half built, so they can't raise or
 * start a GC the way Ruby's allocator can.
 */
void *bz_malloc(void *opaque, int m, int n) {
    return malloc((size_t)m * (size_t)n);
}

void bz_free(void *opaque, void *p) {
    free(p);
}

void bz_raise(int error) {
    VALUE exc = bz_eError;
    const char *msg;

    switch (error) {
        case BZ_SEQUENCE_ERROR:
            msg = "incorrect sequence";
            break;
        case BZ_PARAM_ERROR:
            msg = "parameter out of range";
            break;
        case BZ_MEM_ERROR:
            msg = "not enough memory is available";
            break;
        case BZ_DATA_ERROR:
            msg = "data integrity error is detected";
            break;
        case BZ_DATA_ERROR_MAGIC:
            msg = "compressed stream does not start with the correct magic bytes";
            break;
        case BZ_IO_ERROR:
            msg = "error reading or writing";
            break;
        case BZ_UNEXPECTED_EOF:
            exc = bz_eEOZError;
            msg = "compressed file finishes before the logical end of stream is detected";
            break;
        case BZ_OUTBUFF_FULL:
            msg = "output buffer full";
            break;
        default:
            msg = "unknown error";
    }
    rb_raise(exc, "%s", msg);
}

static VALUE bz_release(VALUE busy) {
    *(int *)busy = 0;
    return Qnil;
}

/*
 * Runs +body+ while nothing else can use the same reader or writer. The
 * underlying IO is called in the middle of reading and writing, and it can
 * switch threads or call back into the same object. +obj+ owns the memory that
 * +busy+ and +arg+ point to, and is kept alive until this returns.
 */
VALUE bz_exclusive(VALUE obj, int *busy, VALUE (*body)(VALUE), VALUE arg) {
    VALUE res;

    if (*busy) {
        rb_raise(rb_eIOError, "stream is already in use, by another thread or by its own IO");
    }
    *busy = 1;
    res = rb_ensure(body, arg, bz_release, (VALUE)busy);
    RB_GC_GUARD(obj);
    return res;
}

int bz_io_closed(VALUE io) {
    return rb_respond_to(io, id_closed) && RTEST(rb_funcall(io, id_closed, 0));
}

VALUE bz_io_close(VALUE io) {
    if (!bz_io_closed(io) && rb_respond_to(io, id_close)) {
        rb_funcall(io, id_close, 0);
    }
    return Qnil;
}
