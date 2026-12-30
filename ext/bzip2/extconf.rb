# encoding: UTF-8
require 'mkmf'

# The headers of Ruby 2 aren't valid in C23, the default since GCC 15
$CFLAGS << ' -std=gnu11' if RUBY_VERSION < '3' && try_cflags('-std=gnu11')

dir_config('bz2')

unless have_header('bzlib.h') && have_library('bz2', 'BZ2_bzDecompressInit', 'bzlib.h')
  abort "libbz2 not found. Install its development files (libbz2-dev, bzip2-devel or bzip2), " \
        "or say where they are with --with-bz2-dir"
end

# For the threads option, which uses one thread without it
if have_header('pthread.h') && !have_func('pthread_create', 'pthread.h')
  have_library('pthread', 'pthread_create', 'pthread.h') && $defs.push('-DHAVE_PTHREAD_CREATE')
end
have_func('rb_funcallv_kw', 'ruby.h')
have_type('rb_len_t', 'ruby.h')

create_makefile('bzip2/bzip2')
