#include "common.h"
#include "reader.h"
#include "writer.h"

VALUE bz_cWriter, bz_cReader;
VALUE bz_eError, bz_eEOZError;

ID id_new, id_write, id_open, id_flush, id_read;
ID id_closed, id_close, id_str, id_pid;

/*
 * call-seq:
 *   compress(str, level: 9, work: 0, threads: 1)
 *
 * Shortcut for compressing just a string.
 *
 *     Bzip2.uncompress Bzip2.compress('data') # => 'data'
 *
 * @param [String] str the string to compress
 * @param [Integer] level the block size, from 1 (100 kB) to 9 (900 kB). Larger
 *    blocks compress better, and use more memory
 * @param [Integer] work see Bzip2::Writer#initialize
 * @param [Integer] threads see Bzip2::Writer#initialize
 * @return [String] `str` compressed with bz2
 */
static VALUE bz_compress(int argc, VALUE *argv, VALUE self) {
    VALUE str, options, writer;

    rb_scan_args(argc, argv, "1:", &str, &options);
    StringValue(str);
    writer = rb_class_new_instance(NIL_P(options) ? 0 : 1, &options, bz_cWriter);
    bz_writer_write_str(writer, str);
    return bz_writer_close(writer);
}

/*
 * call-seq:
 *    uncompress(data)
 *
 * Decompress a string of bz2 compressed data.
 *
 *     Bzip2.uncompress Bzip2.compress('asdf') # => 'asdf'
 *
 * @param [String] data bz2 compressed data
 * @return [String] `data` as uncompressed bz2 data
 * @raise [Bzip2::Error] if `data` is not valid bz2 data
 */
static VALUE bz_uncompress(VALUE self, VALUE data) {
    StringValue(data);
    return bz_reader_read(0, 0, rb_class_new_instance(1, &data, bz_cReader));
}

void Init_bzip2(void) {
    VALUE bz_mBzip2;

#ifdef BZ_RB_RACTORS
    /* The globals here are only set below, and hold nothing but IDs and classes */
    rb_ext_ractor_safe(true);
#endif

    id_new    = rb_intern("new");
    id_write  = rb_intern("write");
    id_open   = rb_intern("open");
    id_flush  = rb_intern("flush");
    id_read   = rb_intern("read");
    id_close  = rb_intern("close");
    id_closed = rb_intern("closed?");
    id_str    = rb_intern("to_str");
    id_pid    = rb_intern("pid");

    bz_mBzip2    = rb_define_module("Bzip2");
    bz_eError    = rb_define_class_under(bz_mBzip2, "Error", rb_eIOError);
    bz_eEOZError = rb_define_class_under(bz_mBzip2, "EOZError", bz_eError);

    rb_define_singleton_method(bz_mBzip2, "compress",   bz_compress,   -1);
    rb_define_singleton_method(bz_mBzip2, "bzip2",      bz_compress,   -1);
    rb_define_singleton_method(bz_mBzip2, "uncompress", bz_uncompress,  1);
    rb_define_singleton_method(bz_mBzip2, "decompress", bz_uncompress,  1);
    rb_define_singleton_method(bz_mBzip2, "bunzip2",    bz_uncompress,  1);

    Init_bzip2_writer(bz_mBzip2);
    Init_bzip2_reader(bz_mBzip2);
}
