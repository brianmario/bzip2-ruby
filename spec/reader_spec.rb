# encoding: UTF-8
require 'spec_helper'

describe Bzip2::Reader do
  before(:each) do
    @file = File.join(Dir.tmpdir, "bzip2-ruby-spec-#{$$}")
    @data = [
      "00: This is a line\n",
      "01: This is a line\n",
      "02: This is a line\n",
      "03: This is a line\n",
      "04: This is a line\n",
      "05: This is a line\n",
      "06: This is a line\n",
      "07: This is a line\n",
      "08: This is a line\n",
      "09: This is a line\n"
    ]

    File.binwrite(@file, bzip2(@data.join))
  end

  after(:each) do
    File.delete(@file) if File.exist?(@file)
  end

  it "iterate over each line of the file via the foreach method" do
    lines = []
    Bzip2::Reader.foreach(@file){ |line| lines << line }
    lines.should == @data

    lines.clear
    Bzip2::Reader.foreach(@file, nil) do |file|
      file.split(/\n/).each{ |line| lines << line + "\n" }
    end
    lines.should == @data

    count = 0
    Bzip2::Reader.foreach(@file, ' ') do |thing|
      count += 1
    end
    count.should == 41
  end

  it "returns an array of the lines read via #readlines" do
    lines = Bzip2::Reader.readlines(@file)
    lines.should == @data

    lines = Bzip2::Reader.readlines(@file, nil)
    lines.should == [@data.join]
  end

  it "track when the stream has been closed" do
    f = Bzip2::Reader.open(@file)
    f.should_not be_closed
    f.close
    f.should be_closed
  end

  shared_examples_for 'a line iterator' do |method|
    it "iterates over the lines when using #each" do
      Bzip2::Reader.open(@file) do |file|
        list = []
        file.send(method){ |l| list << l }
        list.should == @data
      end

      Bzip2::Reader.open(@file) do |file|
        file.send(method, nil) do |contents|
          contents.should == @data.join
        end
      end

      count = 0
      Bzip2::Reader.open(@file) do |file|
        file.send(method, ' ') do |thing|
          count += 1
        end
      end
      41.should == count
    end
  end

  it_should_behave_like 'a line iterator', :each
  it_should_behave_like 'a line iterator', :each_line

  it "iterates over the decompressed bytes via #each_byte" do
    bytes = @data.join.bytes.to_a

    Bzip2::Reader.open(@file) do |file|
      file.each_byte do |b|
        b.should == bytes.shift
      end
    end

    bytes.size.should == 0
  end

  it "keeps track of when eof has been reached" do
    Bzip2::Reader.open(@file) do |file|
      @data.size.times do
        file.should_not be_eof
        file.gets
      end

      file.should be_eof
    end
  end

  it "gets only one byte at a time via getc and doesn't raise an exception" do
    bytes = @data.join.bytes.to_a

    Bzip2::Reader.open(@file) do |file|
      while ch = file.getc
        ch.should == bytes.shift
      end

      file.getc.should be_nil
    end

    bytes.size.should == 0
  end

  it "reads an entire line via gets" do
    Bzip2::Reader.open(@file) do |file|
      lines = []
      while line = file.gets
        lines << line
      end
      lines.should == @data

      file.gets.should be_nil
    end

    Bzip2::Reader.open(@file) do |file|
      lines = []
      while line = file.gets("line\n")
        lines << line
      end
      lines.should == @data

      file.gets.should be_nil
    end

    lines = String.new
    Bzip2::Reader.open(@file) do |file|
      while contents = file.gets(nil)
        lines << contents
      end
    end
    lines.should == @data.join

    count = 0
    Bzip2::Reader.open(@file) do |file|
      count += 1 while file.gets(' ')
    end
    41.should == count
  end

  it "reads the entire file or a specified length when using #read" do
    Bzip2::Reader.open(@file) do |file|
      file.read.should == @data.join
    end

    Bzip2::Reader.open(@file) do |file|
      file.read(12).should == "00: This is "
      file.read(12).should == "a line\n01: T"
    end
  end

  it "reads one character and returns the byte value of the character read" do
    count = 0
    data = @data.join
    Bzip2::Reader.open(@file) do |file|
      @data.join.bytes do |byte|
        file.readchar.should == byte
      end

      lambda { file.readchar }.should raise_error(Bzip2::EOZError)
    end
  end

  it "reads one line at a time and raises and exception when no more" do
    count = 0
    Bzip2::Reader.open(@file) do |file|
      lines = []
      @data.size.times do |count|
        lines << file.readline
      end

      lines.should == @data
      lambda { file.readline }.should raise_error(Bzip2::EOZError)
    end

    Bzip2::Reader.open(@file) do |file|
      file.readline(nil).should == @data.join

      lambda { file.readline }.should raise_error(Bzip2::EOZError)
    end

    Bzip2::Reader.open(@file) do |file|
      41.times { |count| file.readline(' ') }
      lambda { file.readline }.should raise_error(Bzip2::EOZError)
    end
  end

  it "returns an array of lines in the file" do
    Bzip2::Reader.open(@file) do |file|
      file.readlines.should == @data
    end

    Bzip2::Reader.open(@file) do |file|
      file.readlines(nil).should == [@data.join]
    end
  end

  it "rewinds the stream when #ungetc is called and returns that byte next" do
    Bzip2::Reader.open(@file) do |file|
      '0'.bytes.first.should == file.getc
      '0'.bytes.first.should == file.getc
      ':'.bytes.first.should == file.getc
      ' '.bytes.first.should == file.getc

      file.ungetc(':'.bytes.first).should be_nil
      ':'.bytes.first.should == file.getc

      file.read

      file.ungetc('A'.bytes.first).should be_nil
      'A'.bytes.first.should == file.getc
    end
  end

  it "rewinds the stream when #ungets is called" do
    Bzip2::Reader.open(@file) do |file|
      @data[0].should == file.gets
      1.should == file.lineno
      file.ungets(@data[0]).should be_nil
      @data[0].should == file.gets
    end
  end

  it "reads entire lines via readline and throws an exception when there is" do
    string = File.read(@file)
    file = Bzip2::Reader.new(string)
    lines = []
    @data.size.times do |count|
      lines << file.readline
    end
    lines.should == @data
    lambda { file.readline }.should raise_error(Bzip2::EOZError)
    file.close

    file = Bzip2::Reader.new(string)
    file.readline(nil).should == @data.join
    lambda { file.readline }.should raise_error(Bzip2::EOZError)
    file.close
  end

  describe "input" do
    let(:text) { "line one\nline two\n" }

    it "reads from anything with a read method" do
      Bzip2::Reader.new(StringIO.new(bzip2(text))).read.should == text
    end

    it "reads what bzip2 writes, at any block size" do
      data = noise(300_000) + "a" * 1_000_000 + noise(1_000_000, 2)
      %w[-1 -9].each do |size|
        Bzip2.uncompress(bzip2(data, size)).should == data
        Bzip2::Reader.new(StringIO.new(bzip2(data, size)), true).read.should == data
      end
    end

    it "doesn't change the string it reads" do
      input = bzip2(text)
      copy = input.dup
      Bzip2.uncompress(input)
      input.should == copy
    end

    it "copes with an io that uses the same buffer for every read" do
      io = Class.new do
        def initialize(data)
          @data, @buffer = StringIO.new(data), String.new
        end

        def read(length)
          @data.read(length, @buffer) && @buffer
        end
      end
      data = noise(50_000)
      Bzip2::Reader.new(io.new(bzip2(data))).read.should == data
    end

    it "raises for data that isn't bz2, is damaged, or is cut off" do
      good = bzip2(noise(10_000))
      damaged = good.dup
      damaged.setbyte(5000, damaged.getbyte(5000) ^ 0xff)

      lambda { Bzip2.uncompress("not bz2") }.should raise_error(Bzip2::Error)
      lambda { Bzip2.uncompress(damaged) }.should raise_error(Bzip2::Error)
      lambda { Bzip2.uncompress(good[0, 5000]) }.should raise_error(Bzip2::EOZError)
      lambda { Bzip2.uncompress("") }.should raise_error(Bzip2::EOZError)
    end

    it "keeps raising after an error" do
      reader = Bzip2::Reader.new("not bz2")
      3.times { lambda { reader.read }.should raise_error(Bzip2::Error) }
      reader.close
    end

    it "treats a file name as a name, not as a command" do
      lambda { Bzip2::Reader.open("|echo hello") }.should raise_error(Errno::ENOENT)
      lambda { Bzip2::Reader.foreach("|echo hello") {} }.should raise_error(Errno::ENOENT)
      lambda { Bzip2::Reader.readlines("|echo hello") }.should raise_error(Errno::ENOENT)
    end

    it "raises when the io uses the reader it's being read by" do
      io = Class.new do
        attr_accessor :reader, :action
        def read(_length)
          reader.send(*action)
        end
      end
      [[:read], [:close], [:finish], [:gets], [:ungets, "a"], [:unused=, "a"]].each do |action|
        source = io.new
        source.reader = Bzip2::Reader.new(source)
        source.action = action
        lambda { source.reader.read }.should raise_error(IOError, /already in use/)
      end
    end
  end

  describe "several streams in one file" do
    it "reads all of them" do
      parts = [noise(100_000), "b" * 900_000, "", "last\n"]
      joined = parts.map { |part| bzip2(part) }.join

      Bzip2.uncompress(joined).should == parts.join
      reader = Bzip2::Reader.new(StringIO.new(joined))
      reader.read.should == parts.join
      reader.should be_eof
    end

    it "reads lines across them" do
      reader = Bzip2::Reader.new(bzip2("one\ntw") + bzip2("o\nthree"))
      reader.readlines.should == ["one\n", "two\n", "three"]
    end

    it "leaves anything else to #unused" do
      ["trailing", "B", "BZ", "BZh0 no", "\0" * 5000].each do |rest|
        reader = Bzip2::Reader.new(StringIO.new(bzip2("data") + rest))
        reader.read(2).should == "da"
        reader.read.should == "ta"
        reader.should be_eof
        unused = reader.unused
        rest.should start_with(unused)
        unused.should_not be_empty
        reader.unused.should == ""
      end
    end

    it "continues with what another reader left over" do
      io = StringIO.new(bzip2("data") + "separator" + bzip2("more"))
      first = Bzip2::Reader.new(io)
      first.unused.should be_nil
      first.read.should == "data"

      second = Bzip2::Reader.new(io)
      second.unused = first.unused.sub("separator", "")
      second.read.should == "more"
    end
  end

  describe "reading" do
    it "returns nil at the end when a length is given" do
      [1, 5, 16384, 50_000].each do |length|
        data = noise(50_000)
        reader = Bzip2::Reader.new(bzip2(data))
        chunks = []
        while chunk = reader.read(length)
          chunk.should_not be_empty
          chunks << chunk
        end
        chunks.join.should == data
        reader.read(length).should be_nil
        reader.read(0).should == ""
      end
    end

    it "returns an empty string for empty data" do
      Bzip2.uncompress(bzip2("")).should == ""
      reader = Bzip2::Reader.new(bzip2(""))
      reader.should be_eof
      reader.gets.should be_nil
      reader.readlines.should == []
    end

    it "says when the end is reached, wherever it is" do
      [16383, 16384, 16385, 32768].each do |size|
        reader = Bzip2::Reader.new(bzip2("a" * size))
        reader.read(size).size.should == size
        reader.should be_eof
        reader.eoz?.should == true
      end
    end

    it "finds separators in binary data" do
      data = noise(100_000)
      ["\r\n", "\xff\xfe", "\x80", "\x80\x00\x81", data[70_000, 40], data[-3, 3], "absent"].each do |sep|
        sep = sep.b
        reader = Bzip2::Reader.new(bzip2(data))
        reader.readlines(sep).should == StringIO.new(data).readlines(sep)
      end
      Bzip2::Reader.new(bzip2("\xff\xfe".b * 9000)).gets('').should == "\xff\xfe".b * 9000
    end

    it "finds separators that repeat, or are split between reads" do
      { "aab" => "aaab" * 9000, "ab" => "x" * 16383 + "ab" + "y" * 16382 + "abz",
        "abab" => "abaabab" * 5000 }.each do |sep, data|
        Bzip2::Reader.new(bzip2(data)).readlines(sep).should == StringIO.new(data).readlines(sep)
      end
    end

    it "reads paragraphs like IO does" do
      data = "\n\none\ntwo\n\n\n\nthree\n\nfour\n"
      File.binwrite(@file, data)
      Bzip2::Reader.new(bzip2(data)).readlines('').should == File.readlines(@file, '')
    end

    it "returns enumerators" do
      Bzip2::Reader.new(bzip2("a\nb\n")).each.to_a.should == ["a\n", "b\n"]
      Bzip2::Reader.new(bzip2("ab")).each_byte.to_a.should == [97, 98]
      Bzip2::Reader.foreach(@file).to_a.should == @data
    end

    it "knows its position" do
      reader = Bzip2::Reader.new(bzip2(@data.join))
      reader.pos.should == 0
      reader.gets
      reader.pos.should == @data[0].size
      reader.ungetc(10)
      reader.tell.should == @data[0].size - 1
      reader.read
      reader.pos.should == @data.join.size
    end

    it "works with Gem::Package::TarReader" do
      require 'rubygems/package'
      tar = StringIO.new("".b)
      Gem::Package::TarWriter.new(tar) do |writer|
        writer.add_file_simple("a.txt", 0644, 5) { |f| f.write("hello") }
        writer.add_file_simple("b.txt", 0644, 700) { |f| f.write("b" * 700) }
      end
      files = {}
      Gem::Package::TarReader.new(Bzip2::Reader.new(bzip2(tar.string))).each do |entry|
        files[entry.full_name] = entry.read
      end
      files.should == { "a.txt" => "hello", "b.txt" => "b" * 700 }
    end
  end

  describe "putting data back" do
    it "returns it before the rest, however much there is" do
      [1, 10, 3000, 16384, 50_000].each do |size|
        back = noise(size, 7)
        data = "x" * 2000 + "\n" + "a" * 30_000 + "\n" + "t" * 50
        reader = Bzip2::Reader.new(bzip2(data))
        reader.gets
        reader.gets
        reader.ungets(back)
        reader.ungets("first")
        reader.read.should == "first" + back + "t" * 50
      end
    end

    it "takes back more bytes than were read" do
      reader = Bzip2::Reader.new(bzip2("abc"))
      reader.getc
      5000.times { |i| reader.ungetc(i & 0xff) }
      expected = (0...5000).map { |i| i & 0xff }.reverse.pack("C*") + "bc"
      reader.pos.should == 0
      reader.read.should == expected
    end

    it "works at the end of the data" do
      reader = Bzip2::Reader.new(bzip2("abc"))
      reader.read
      reader.ungets("again")
      reader.should_not be_eof
      reader.read.should == "again"
      reader.read.should be_nil
    end
  end

  it "isn't collected while it's in use" do
    data = "line\n" * 5000
    input = bzip2(data)
    begin
      GC.stress = true
      results = [Bzip2.uncompress(input), Bzip2.uncompress(Bzip2.compress(data))]
    ensure
      GC.stress = false
    end
    results.should == [data, data]
  end

  describe "closing" do
    it "returns the io, and leaves it open" do
      File.open(@file, "rb") do |io|
        Bzip2::Reader.new(io).close.should equal(io)
        io.should_not be_closed
      end
    end

    it "closes the io with #close!" do
      io = File.open(@file, "rb")
      reader = Bzip2::Reader.new(io)
      reader.close!.should be_nil
      reader.should be_closed
      io.should be_closed
    end

    it "raises when used afterwards" do
      reader = Bzip2::Reader.new(bzip2("abc"))
      reader.read(1)
      reader.close
      [[:read], [:gets], [:getc], [:eof?], [:close], [:finish], [:unused], [:ungetc, 1], [:pos]].each do |call|
        lambda { reader.send(*call) }.should raise_error(IOError, "closed IO")
      end
    end

    it "can be done inside the block of .open and .foreach" do
      Bzip2::Reader.open(@file) { |reader| reader.close; :result }.should == :result
    end

    it "raises for a reader that was never initialized" do
      lambda { Bzip2::Reader.allocate.read }.should raise_error(IOError)
      lambda { Bzip2::Reader.new(bzip2("abc")).dup.read }.should raise_error(IOError)
    end
  end
end
