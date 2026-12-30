#include "common.h"
#include "reader.h"
#include "writer.h"

VALUE bz_cWriter, bz_cReader;
VALUE bz_eError, bz_eEOZError;

ID id_new, id_write, id_open, id_flush, id_read;
ID id_closed, id_close, id_str, id_pid;

/*
 * call-seq:
 *   compress(str)
 *
 * Shortcut for compressing just a string.
 *
 *    Bzip2.uncompress Bzip2.compress('data') # => 'data'
 *
 * @param [String] str the string to compress
 * @return [String] +str+ compressed with bz2
 */
static VALUE bz_compress(VALUE self, VALUE str) {
    VALUE writer;

    StringValue(str);
    writer = rb_class_new_instance(0, 0, bz_cWriter);
    bz_writer_write_str(writer, str);
    return bz_writer_close(writer);
}

/*
 * call-seq:
 *    uncompress(data)
 * Decompress a string of bz2 compressed data.
 *
 *    Bzip2.uncompress Bzip2.compress('asdf') # => 'asdf'
 *
 * @param [String] data bz2 compressed data
 * @return [String] +data+ as uncompressed bz2 data
 * @raise [Bzip2::Error] if +data+ is not valid bz2 data
 */
static VALUE bz_uncompress(VALUE self, VALUE data) {
    StringValue(data);
    return bz_reader_read(0, 0, rb_class_new_instance(1, &data, bz_cReader));
}

void Init_bzip2(void) {
    VALUE bz_mBzip2, bz_mBzip2Singleton;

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

    bz_mBzip2Singleton = rb_singleton_class(bz_mBzip2);
    rb_define_singleton_method(bz_mBzip2, "compress",   bz_compress,    1);
    rb_define_singleton_method(bz_mBzip2, "uncompress", bz_uncompress,  1);
    rb_define_alias(bz_mBzip2Singleton, "bzip2",      "compress");
    rb_define_alias(bz_mBzip2Singleton, "decompress", "uncompress");
    rb_define_alias(bz_mBzip2Singleton, "bunzip2",    "uncompress");

    Init_bzip2_writer(bz_mBzip2);
    Init_bzip2_reader(bz_mBzip2);
}
