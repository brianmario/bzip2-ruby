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

## Development

`bundle install`, then `bundle exec rake` compiles the extension and runs the tests. They need the `bzip2` command.

## Copying

```
This extension module is copyrighted free software by Guy Decoux
You can redistribute it and/or modify it under the same term as Ruby.
Guy Decoux <ts@moulon.inra.fr>
```

## Modifications from origin version

* Switch to Jeweler
* Renamed BZ2 module/namespace to Bzip2
* Renamed compiled binary from "bz2" to "bzip2"
* Renamed gem from "bz2" to "bzip2-ruby"
* Converted original tests to rspec, and later to Minitest
* 1.9 compatibility
