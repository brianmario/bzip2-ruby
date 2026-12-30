#ifndef _RB_BZIP2_COMMON_H_
#define _RB_BZIP2_COMMON_H_

#include <limits.h>
#include <string.h>
#include <ruby.h>
#include <ruby/io.h>
#include <bzlib.h>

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

void *bz_malloc(void *opaque, int m, int n);
void bz_free(void *opaque, void *p);
NORETURN(void bz_raise(int err));
VALUE bz_exclusive(VALUE obj, int *busy, VALUE (*body)(VALUE), VALUE arg);
int bz_io_closed(VALUE io);
VALUE bz_io_close(VALUE io);

#endif
