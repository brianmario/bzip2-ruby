#ifndef _RB_BZIP2_COMMON_H_
#define _RB_BZIP2_COMMON_H_

#include <limits.h>
#include <string.h>
#include <ruby.h>
#include <ruby/io.h>
#include <ruby/thread.h>
#include <ruby/version.h>
/*
 * Ruby 3 has both of these in some form. But its own finalizers can crash in
 * Ractors, and so can a scheduler that gives up on something offloaded.
 */
#if RUBY_API_VERSION_MAJOR >= 4
#ifdef RB_NOGVL_OFFLOAD_SAFE
#include <time.h>
#include <ruby/atomic.h>
#include <ruby/fiber/scheduler.h>
#define BZ_RB_CAN_OFFLOAD
#endif
#include <ruby/ractor.h>
#define BZ_RB_RACTORS
#endif
#include <bzlib.h>

/* What Ruby counts the bytes of a String in. On Windows, a long only has 32 bits */
#ifdef HAVE_TYPE_RB_LEN_T
typedef rb_len_t bz_len_t;
#else
typedef long bz_len_t;
#endif

static inline bz_len_t bz_str_len(size_t n) {
    bz_len_t len = (bz_len_t)n;

    if (len < 0 || (size_t)len != n) {
        rb_raise(rb_eArgError, "too much data for a String");
    }
    return len;
}

/* The underlying IO was opened by this object, so it also closes it */
#define BZ2_RB_CLOSE    1
/* There is no underlying IO, only a String */
#define BZ2_RB_INTERNAL 2

#define BZ_RB_BLOCKSIZE 16384
#define DEFAULT_BLOCKS 9

extern VALUE bz_cWriter, bz_cReader;
extern VALUE bz_eError, bz_eEOZError;

extern ID id_new, id_write, id_open, id_flush, id_read;
extern ID id_closed, id_close, id_str, id_pid;

/* What readers and writers need to be used by one thread at a time */
struct bz_shared {
    VALUE io;          /* nil if closed */
    VALUE mutex;
    VALUE owner;       /* the thread that uses it, or 0 */
    int busy;
};

VALUE bz_not_busy(VALUE arg);
void bz_check_open(const struct bz_shared *shared);
void *bz_malloc(void *opaque, int m, int n);
void bz_free(void *opaque, void *p);
NORETURN(void bz_raise(int err));
int bz_get_options(int *argc, VALUE *argv, int n, const ID *names, VALUE *values);
VALUE bz_new_with_file(VALUE klass, int argc, VALUE *argv);
/* How bz_run may run a step */
enum bz_release {
    BZ_HOLD,     /* no other thread runs meanwhile */
    BZ_RELEASE,  /* other threads run */
    BZ_OFFLOAD   /* and so do other fibers, if their scheduler can do that */
};

int bz_run(int (*step)(bz_stream *, int), bz_stream *bzs, int action, enum bz_release release, int *raised);
VALUE bz_current_ractor(void);
VALUE bz_exclusive(VALUE obj, struct bz_shared *shared, VALUE (*body)(VALUE), VALUE arg);
VALUE bz_exclusive_close(VALUE obj, struct bz_shared *shared, VALUE (*body)(VALUE), VALUE arg);
int bz_io_closed(VALUE io);
VALUE bz_io_close(VALUE io);

#endif
