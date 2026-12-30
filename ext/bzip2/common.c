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

/*
 * Takes keyword arguments off the end of the others. Options that aren't given
 * are nil. Returns whether there were any.
 */
int bz_get_options(int *argc, VALUE *argv, int n, const ID *names, VALUE *values) {
    int i;

    for (i = 0; i < n; i++) {
        values[i] = Qnil;
    }
    if (!*argc || !RB_TYPE_P(argv[*argc - 1], T_HASH)) {
        return 0;
    }
    /* This removes the keys it finds, and the caller may use the Hash again */
    rb_get_kwargs(rb_obj_dup(argv[--*argc]), names, 0, n, values);
    for (i = 0; i < n; i++) {
        if (values[i] == Qundef) {
            values[i] = Qnil;
        }
    }
    return 1;
}

/* Calls `new` from .open, which got the keyword arguments of `new` as well */
VALUE bz_new_with_file(VALUE klass, int argc, VALUE *argv) {
#ifdef HAVE_RB_FUNCALLV_KW
    return rb_funcallv_kw(klass, id_new, argc, argv,
        RB_TYPE_P(argv[argc - 1], T_HASH) ? RB_PASS_KEYWORDS : RB_NO_KEYWORDS);
#else
    return rb_funcallv(klass, id_new, argc, argv);
#endif
}

struct bz_step {
    int (*step)(void *, int);
    void *arg;
    int action, done, res;
};

static void *bz_run_step(void *ptr) {
    struct bz_step *s = ptr;

    s->res = s->step(s->arg, s->action);
    s->done = 1;
    return NULL;
}

#ifdef BZ_RB_CAN_OFFLOAD
/*
 * A fiber scheduler can have the step run by another thread, while this one runs
 * other fibers. If it raises instead of waiting for the end, the step must not
 * go on with memory that's freed by then, or start later. So this waits for a
 * step that has started, and keeps one that hasn't from ever starting.
 */
enum { BZ_QUEUED, BZ_STARTED, BZ_ENDED, BZ_ABANDONED };

struct bz_offload {
    struct bz_step s;
    rb_atomic_t status;
};

static void *bz_offload_step(void *ptr) {
    struct bz_offload *o = ptr;

    if (RUBY_ATOMIC_CAS(o->status, BZ_QUEUED, BZ_STARTED) == BZ_QUEUED) {
        bz_run_step(&o->s);
        RUBY_ATOMIC_SET(o->status, BZ_ENDED);
    }
    return NULL;
}

static VALUE bz_offload_body(VALUE arg) {
    rb_nogvl(bz_offload_step, (void *)arg, NULL, NULL, RB_NOGVL_INTR_FAIL | RB_NOGVL_OFFLOAD_SAFE);
    return Qnil;
}

static void *bz_offload_pause(void *ptr) {
    struct timespec pause = { 0, 200000 };

    nanosleep(&pause, NULL);
    return NULL;
}

static void bz_run_offloaded(struct bz_step *s, int *raised) {
    struct bz_offload *o = ALLOC(struct bz_offload);
    rb_atomic_t status;

    o->s = *s;
    o->status = BZ_QUEUED;
    rb_protect(bz_offload_body, (VALUE)o, raised);
    status = RUBY_ATOMIC_CAS(o->status, BZ_QUEUED, BZ_ABANDONED);
    if (status == BZ_QUEUED) {
        if (*raised) {
            /* The scheduler may still have it, so this small struct is never freed */
            rb_jump_tag(*raised);
        }
        xfree(o);
        return;
    }
    while (RUBY_ATOMIC_CAS(o->status, BZ_ENDED, BZ_ENDED) != BZ_ENDED) {
        /* This doesn't raise, but may return at once if there's an interrupt */
        rb_thread_call_without_gvl2(bz_offload_pause, NULL, NULL, NULL);
    }
    *s = o->s;
    xfree(o);
}

static int bz_can_offload(void) {
    VALUE scheduler = rb_fiber_scheduler_current();

    return !NIL_P(scheduler) && rb_respond_to(scheduler, rb_intern("blocking_operation_wait"));
}
#endif

/*
 * Runs one step of libbz2, and lets others run Ruby code meanwhile if `release`
 * says so. That's only worth it for a lot of data, because getting back to Ruby
 * can take as long as another thread's whole time slice.
 *
 * The caller's streams and buffers are safe, since they're in bz_exclusive. This
 * can raise before the step, but never after it: its results would be lost. If
 * `raised` is set, the caller has to use the results and then call rb_jump_tag.
 */
int bz_run(int (*step)(void *, int), void *arg, int action, enum bz_release release, int *raised) {
    struct bz_step s = { step, arg, action, 0, 0 };

    *raised = 0;
#ifdef BZ_RB_CAN_OFFLOAD
    if (release == BZ_OFFLOAD && bz_can_offload()) {
        bz_run_offloaded(&s, raised);
    } else
#endif
    if (release != BZ_HOLD) {
        int tries;

        /*
         * Does nothing if there's a signal, an exception from another thread, or
         * just the end of this one's time slice. Where the first two have to
         * wait, such as in a signal handler, trying again wouldn't ever help.
         */
        for (tries = 0; tries < 3 && !s.done; tries++) {
            if (tries) {
                rb_thread_check_ints();
            }
            rb_thread_call_without_gvl2(bz_run_step, &s, NULL, NULL);
        }
    }
    if (!s.done) {
        rb_thread_check_ints();
        bz_run_step(&s);
    }
    return s.res;
}

/* Something that's different in each Ractor */
VALUE bz_current_ractor(void) {
#ifdef BZ_RB_RACTORS
    return rb_funcall(rb_cRactor, rb_intern("current"), 0);
#else
    return Qnil;
#endif
}

void bz_check_open(const struct bz_shared *shared) {
    if (NIL_P(shared->io)) {
        rb_raise(rb_eIOError, "closed IO");
    }
}

struct bz_exclusive_args {
    struct bz_shared *shared;
    VALUE (*body)(VALUE);
    VALUE arg;
    int closing;
};

VALUE bz_not_busy(VALUE arg) {
    ((struct bz_shared *)arg)->busy = 0;
    ((struct bz_shared *)arg)->owner = 0;
    return Qnil;
}

static VALUE bz_exclusive_body(VALUE arg) {
    struct bz_exclusive_args *args = (struct bz_exclusive_args *)arg;

    /* Another thread may have closed it while this one was waiting */
    if (args->closing && NIL_P(args->shared->io)) {
        return Qnil;
    }
    bz_check_open(args->shared);
    if (args->shared->busy) {
        /* Its thread is gone, because of a fork or with a fiber unfinished, so it's in no usable state */
        rb_raise(rb_eIOError, "stream was left in the middle of something, by a fork or an unfinished fiber");
    }
    args->shared->busy = 1;
    args->shared->owner = rb_thread_current();
    return rb_ensure(args->body, args->arg, bz_not_busy, (VALUE)args->shared);
}

struct bz_lock_args {
    VALUE mutex;
    int locked;
};

static VALUE bz_lock_body(VALUE arg) {
    struct bz_lock_args *args = (struct bz_lock_args *)arg;

    rb_mutex_lock(args->mutex);
    args->locked = 1;
    return Qnil;
}

/*
 * Before Ruby 4.1, a thread that gets an exception just as it's given the Mutex
 * leaves it unlocked without waking the next thread, which then waits forever.
 * Unlocking it once more wakes that one.
 */
static VALUE bz_lock_ensure(VALUE arg) {
    struct bz_lock_args *args = (struct bz_lock_args *)arg;

    if (!args->locked && RTEST(rb_mutex_trylock(args->mutex))) {
        rb_mutex_unlock(args->mutex);
    }
    return Qnil;
}

/* Whether a fiber that waits lets the other fibers of its thread run */
static int bz_fibers_can_wait(void) {
    VALUE fiber = rb_const_get(rb_cObject, rb_intern("Fiber"));
    ID scheduler = rb_intern("scheduler");

    return rb_respond_to(fiber, scheduler) && RTEST(rb_funcall(fiber, scheduler, 0)) &&
        !RTEST(rb_funcall(fiber, rb_intern("blocking?"), 0));
}

static VALUE bz_synchronize(VALUE obj, struct bz_exclusive_args *args) {
    VALUE mutex = args->shared->mutex, res;

    if (NIL_P(mutex)) {
        rb_raise(rb_eIOError, "uninitialized stream");
    }
    /* Unlike locking it, trying to works in signal handlers */
    if (!RTEST(rb_mutex_trylock(mutex))) {
        struct bz_lock_args lock = { mutex, 0 };

        if (RTEST(rb_funcall(mutex, rb_intern("owned?"), 0))) {
            rb_raise(rb_eIOError, "stream is already in use, by its own IO");
        }
        /* It would wait forever. Ruby 3.0 doesn't notice, and later ones raise a ThreadError. */
        if (args->shared->owner == rb_thread_current() && !bz_fibers_can_wait()) {
            rb_raise(rb_eIOError, "stream is already in use, by another fiber of this thread");
        }
        rb_ensure(bz_lock_body, (VALUE)&lock, bz_lock_ensure, (VALUE)&lock);
    }
    res = rb_ensure(bz_exclusive_body, (VALUE)args, rb_mutex_unlock, mutex);
    RB_GC_GUARD(mutex);
    RB_GC_GUARD(obj);
    return res;
}

/*
 * Runs `body` while no other thread can use the same reader or writer. Other
 * threads get to run while the underlying IO is called, and while a lot of data
 * is processed, and they wait here. `obj` owns the memory that `shared` and
 * `arg` point to, and is kept alive until this returns.
 */
VALUE bz_exclusive(VALUE obj, struct bz_shared *shared, VALUE (*body)(VALUE), VALUE arg) {
    struct bz_exclusive_args args = { shared, body, arg, 0 };

    bz_check_open(shared);
    return bz_synchronize(obj, &args);
}

/* The same, but does nothing if it's closed already */
VALUE bz_exclusive_close(VALUE obj, struct bz_shared *shared, VALUE (*body)(VALUE), VALUE arg) {
    struct bz_exclusive_args args = { shared, body, arg, 1 };

    return NIL_P(shared->io) ? Qnil : bz_synchronize(obj, &args);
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
