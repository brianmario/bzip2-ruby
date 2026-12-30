#ifndef _RB_BZIP2_WRITER_H_
#define _RB_BZIP2_WRITER_H_

#include "common.h"

VALUE bz_writer_write_str(VALUE obj, VALUE str);
VALUE bz_writer_close(VALUE obj);
void Init_bzip2_writer(VALUE bz_mBzip2);

#endif
