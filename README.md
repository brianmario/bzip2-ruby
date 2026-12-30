# Ruby C bindings to libbzip2

## Installation

It needs Ruby 2.6 or newer, and libbz2 with its header files (`libbz2-dev` on Debian and Ubuntu, `bzip2-devel` on
Fedora, part of Xcode's command line tools on macOS). On Windows, RubyInstaller with DevKit
installs it with the gem.

`gem install bzip2-ruby`

If libbz2 is somewhere else, say where:

`gem install bzip2-ruby -- --with-bz2-dir=<libbz2's directory>`

Or in a Gemfile

`gem 'bzip2-ruby'`

## Usage

The full documentation is hosted on [rubydoc.info](https://www.rubydoc.info/gems/bzip2-ruby).

Here's a quick overview:

``` ruby
require 'bzip2'

# Quick shortcuts
data = Bzip2.compress 'string'
Bzip2.uncompress data
Bzip2.compress data, level: 1 # 1 uses the least memory, 9 (the default) usually gives the smallest result

# Creating a bz2 compressed file
io = File.open('file', 'wb')
writer = Bzip2::Writer.new io
writer << 'data1'
writer.puts 'data2'
writer.print 'data3'
writer.printf '%s', 'data4'
writer.close # finishes the data, always do this before closing the io
io.close

Bzip2::Writer.open('file'){ |f| f << data }

# Reading a bz2 compressed file
reader = Bzip2::Reader.new File.open('file', 'rb')
reader.gets # => "data1data2\n"
reader.read # => 'data3data4'

reader.readline # => raises Bzip2::EOZError

Bzip2::Reader.open('file'){ |f| puts f.read }
Bzip2::Reader.open('file', small: true){ |f| puts f.read } # slower, uses less memory
```

If you open the file yourself, use `'wb'` and `'rb'`. Without the `b`, Windows changes the line endings, which damages
the data. `Bzip2::Writer.open` and `Bzip2::Reader.open` take care of that.

Always close a writer. That finishes the compressed data, and it's when errors show up, such as a full disk. With a
block, `Bzip2::Writer.open` does it for you. A writer that is never closed is finished when Ruby cleans it up, but only
if its io is still open then, and not reliably in a program that uses Ractors. It warns if it can't be.

### Options

* `level:` from 1 to 9, for `Bzip2.compress` and writers. Lower levels use less memory, higher ones usually compress
  better. The default is 9
* `work:` from 0 to 250, for `Bzip2.compress` and writers. How hard to try with very repetitive data before
  switching to a slower method that copes better with it. The default, 0, means 30
* `threads:` from 1 to 256, for `Bzip2.compress` and writers. Compresses on several cores, see below. The default is 1
* `small: true`, for readers. Uses less memory, but takes about twice as long

### Compressing on several cores

``` ruby
require 'etc'

Bzip2.compress data, threads: 4
Bzip2::Writer.open('file', threads: Etc.nprocessors){ |f| f << data }
```

It's worth it from about 1 MB of data on: each thread compresses one block at a time, 900 kB at the default level. A
writer collects a block for each thread before it compresses them. Each thread uses about 10 MB at the default level.

The result is slightly larger, and it's made of several streams, as with pbzip2. The `bzip2` command and this gem read
all of them. Some other programs, including bzip2-ruby 0.2.7, stop after the first one **without an error**, so check
what will read the data. The result is the same for any number of threads above 1.

### Threads, Ractors and fibers

* Other threads run while a lot of data is compressed or decompressed, so several threads can do it at once
* Threads can share a reader or writer, and wait for each other
* On Ruby 4.0 and up, everything works in any Ractor. Close writers there, for the reason above
* On Ruby 4.0 and up, a fiber scheduler with a `blocking_operation_wait` hook can run other fibers during big jobs

## Upgrading from 0.2.7

Most programs only need Ruby 2.6 or newer. These changes might affect yours:

* Close a writer before its io. Closing only the io used to finish the compressed data, and now the writer raises, or
  warns if it's never closed
* `Bzip2::Reader` reads all of the streams in a file, instead of stopping after the first
* `Bzip2::Reader#read` with a length returns `nil` at the end, as `IO#read` does
* `Bzip2::Reader.open` and `Bzip2::Writer.open` use `File.open`, not `Kernel#open`, so they only take file names
* Closing a reader or writer again does nothing, instead of raising
* `Bzip2::Reader.open(file, "rb")` no longer turns on the slower mode that uses less memory. Pass `small: true` for that

The [changelog](CHANGELOG.md) has the rest.

## Development

`bundle install`, then `bundle exec rake` compiles the extension and runs the tests. They need the `bzip2` command.

## Copying

bzip2-ruby has the same license as Ruby. See [COPYING](COPYING.md) and [BSDL](BSDL.md). The original notice:

```
This extension module is copyrighted free software by Guy Decoux
You can redistribute it and/or modify it under the same term as Ruby.
Guy Decoux <ts@moulon.inra.fr>
```

## History

This started as Guy Decoux's bz2 extension. The gem, the module and the compiled file were renamed to `bzip2-ruby`,
`Bzip2` and `bzip2`.
