## 1.0.0 (unreleased)

* Work on Ruby 2.6 to 4.1. Older Rubies are no longer supported
* Rework how the extension manages its memory and its use of the underlying IO. This fixes crashes and memory leaks
* Read all of the streams in a file which has several, instead of stopping after the first. Tools like pbzip2 write such
  files, and so does Bzip2::Writer after a flush. Input that follows the compressed data is still available from
  Bzip2::Reader#unused
* A Bzip2::Writer which is never closed still finishes its stream when it's garbage collected or when Ruby exits, but no
  longer when only its io is closed. Closing the io first now raises, or warns if the writer is never closed
* Files are opened with File.open instead of Kernel#open, and always in binary mode
* Fix #gets with separators longer than a byte, and with binary data
* Fix #ungetc and #ungets returning data in the wrong order, or more than once
* Bzip2::Reader#read returns nil at the end if a length is given, as IO#read does
* Bzip2::Reader#eof? reads ahead, so that it's right wherever the data ends. It ignores input after the compressed data
* Bzip2::Reader#close! and Bzip2::Writer#close! close the underlying IO
* Closing a Bzip2::Writer without writing to it gives a valid, empty bz2 file
* Bzip2::Writer raises after a failed write, instead of leaving a gap in the data
* Other Ruby threads run while a lot of data is compressed or decompressed, so several threads can do it at once
* Threads can share a reader or writer, and wait for each other. An IO that uses the reader or writer it belongs to raises
  an IOError, and so does a fiber if another one of its thread is in the middle of using it, unless there's a scheduler
* Work in any Ractor, on Ruby 4.0 and up. Close writers there: one that's never closed can't always finish its stream when
  it's garbage collected once a program uses Ractors, and warns instead
* On Ruby 4.0 and up, a fiber scheduler with a `blocking_operation_wait` hook can run other fibers while a lot of data is
  compressed or decompressed
* Closing a reader or writer again does nothing and returns nil
* Take options by name: `Bzip2::Reader.new(io, small: true)`, `Bzip2::Writer.new(io, level: 9, work: 30)` and
  `Bzip2.compress(data, level: 1)`. Passing them by position still works for readers and writers
* Add a `threads:` option to Bzip2.compress and Bzip2::Writer, which compresses on several cores. The result is made of
  several streams, which 0.2.7 and some other programs don't read past the first
* Bzip2::Writer collects small writes, up to 1 MB, before it compresses them
* Add Bzip2::Reader#pos and #tell, which Gem::Package::TarReader needs
* Bzip2::Reader#gets, #readline, #readlines, #each and the class methods take a limit and `chomp: true`, and #read takes a
  buffer, as in IO. This makes IO.copy_stream and CSV work with a reader
* Add Bzip2::Reader#getbyte and #readbyte. They do the same as #getc and #readchar, which return bytes as well
* Passing a mode like "rb" to Bzip2::Reader.open no longer turns on the slower mode that uses less memory
* Bzip2::Reader#each, #each_byte and .foreach return an enumerator without a block
* Bzip2::Writer#write takes several arguments, and #putc returns 1 as documented
* Fail with a clear message when libbz2 isn't installed. On Windows, RubyInstaller now installs it with the gem
* On Windows, raise if a line is too long for a String, instead of returning part of it
* Bring back `require 'bzip2-ruby'`
* Add the license, which is the same as Ruby's, to the gem and its gemspec

## 0.2.7 2010-11-16

* Add documentation for an overview of the Bzip2 module
* Document the class methods on Bzip2 and get them to show up in yarddoc
* Remove the ConfigError class because searching for it showed no instances of its usage
* Add a Usage section to the README and a bit about adding it to a Gemfile
* Improve the reader_spec.rb by making it more resilient in lots of places and a bit more descriptive/terse in
* Add a lot more documentation for the Reader class and also touch up the Writer class a bit
* Make the Writer specs more descriptive by giving them some doc strings.
* Wrap up documentation of the Bzip2::Writer class.
* Add lib/bzip2-ruby.rb so it's not always necessary to specify to require 'bzip2' in Gemfiles and such
* Start documenting the Bzip2::Writer class
* Fix a few compiler warnings
* Removed some dead code
* Fix for ruby 1.9 compatibility.
* Fix segfault when exiting in ruby 1.9
* Follow the newer conventions of rspec
* Migrate to using Bundler instead of Jeweler
* use malloc/free instead of ruby_xmalloc/ruby_xfree

## 0.2.6 2009-10-6

* Updated to support Ruby 1.8.5

## 0.2.5 2009-06-07

* initial conversion of original tests over to rspec

## 0.2.4 2009-05-02

* renamed BZ2 module/namespace to Bzip2

## 0.2.3 2009-05-02

* renamed gem to bzip2-ruby from bz2
* initial conversion to jeweler
* bundling gemspec
* README and file structure organization updates
* updated Init_*() ruby initializer function to match new gem name

## 0.2.2 2008-12-22

* 1 major enhancement:
  * Gemify bz2 library from http://moulon.inra.fr/ruby/bz2.html
  * All credit goes to Guy Decoux <ts@moulon.inra.fr>

## 0.2.1

* replaced rb_proc_new() with bz_proc_new() for 1.6
(Thanks "Akinori MUSHA" <knu@iDaemons.org>)

## 0.1.9

* corrected BZ_FINISH_OK (Thanks Rudi Cilibrasi <Rudi.Cilibrasi@cwi.nl>)

## 0.1.6

* adapted for 1.8.0 (ihi)
* modified ::new
* BZ2::Writer#finish (same than #flush)

## 0.1.5

* corrected extconf.rb
* added close!
* replaced close(false) by #finish
* corrected #flush

## 0.1.4

* corrected bz_iv
* #to_io
* corrected ::Reader#close

## 0.1.3

* corrected #lineno
* corrected ::Writer::new(nil)
* taint result

## 0.1.2

* better (???) interface for #read
* finalize for objects which respond to #closed?

## 0.1.1

* better interface for T_FILE
* corrected bug with gc (buf)
* Reader#lineno, Reader#lineno=, Reader#ungets
* corrected Reader#unused
* taint check in #initialize
* BZ2::bzip2, BZ2::bunzip2
* too many exceptions