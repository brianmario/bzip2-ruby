# encoding: UTF-8
require 'mkmf'

dir_config('bz2')

unless have_header('bzlib.h') && have_library('bz2', 'BZ2_bzDecompressInit', 'bzlib.h')
  abort "libbz2 not found. Install its development files (libbz2-dev, bzip2-devel or bzip2), " \
        "or say where they are with --with-bz2-dir"
end

have_func('rb_funcallv_kw', 'ruby.h')

create_makefile('bzip2/bzip2')
