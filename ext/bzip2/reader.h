#ifndef _RB_BZIP2_READER_H_
#define _RB_BZIP2_READER_H_

#include "common.h"

VALUE bz_reader_read(int argc, VALUE *argv, VALUE obj);
void Init_bzip2_reader(VALUE bz_mBzip2);

#endif
