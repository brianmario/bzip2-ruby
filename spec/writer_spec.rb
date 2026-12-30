# encoding: UTF-8
require 'spec_helper'

describe Bzip2::Writer do
  let(:file){ File.join(Dir.tmpdir, "bzip2-ruby-spec-#{$$}") }

  class Dummy
    def to_s
      "dummy"
    end
  end

  after(:each) do
    File.delete(file) if File.exist?(file)
  end

  it "performs like IO#<< when using the #<< method" do
    Bzip2::Writer.open(file, "w") do |file|
      file << 1 << "\n" << Dummy.new << "\n" << "cat\n"
    end
    expected = [ "1\n", "dummy\n", "cat\n"]
    actual   = []
    Bzip2::Reader.foreach(file){ |line| actual.push line }
    actual.should == expected
  end

  it "doesn't immediately flush the data when written to" do
    io = File.new(file, "w")
    bz2 = Bzip2::Writer.new(io)
    bz2 << 1 << "\n" << Dummy.new << "\n" << "cat\n"
    bz = Bzip2::Reader.new(file)
    lambda { bz.gets }.should raise_error(Bzip2::Error)
    bz = Bzip2::Reader.open(file)
    lambda { bz.gets }.should raise_error(Bzip2::Error)
    bz2.close
    io.close
    Bzip2::Reader.open(file) { |reader| reader.read.should == "1\ndummy\ncat\n" }
    lambda { Bzip2::Reader.new(io) }.should raise_error(IOError)
  end

  it "behaves the same as IO#print when using #print" do
    Bzip2::Writer.open(file) do |file|
      file.print "foo\n" * 4096, "\n" * 4096,
                 "bar" * 4096, "\n" * 4096, "zot\n" * 1024
    end

    Bzip2::Reader.open(file) do |file|
      file.gets('').should == "foo\n" * 4096 + "\n"
      file.gets('').should == "bar" * 4096 + "\n\n"
      file.gets('').should == "zot\n" * 1024
    end
  end

  it "respects specific global variables like IO#print does via #print" do
    Bzip2::Writer.open(file) do |file|
      file.print "hello"
      file.print 1,2
      $_ = "wombat\n"
      file.print
      $\ = ":"
      $, = ","
      file.print 3, 4
      file.print 5, 6
      $\ = nil
      file.print "\n"
      $, = nil
    end

    Bzip2::Reader.open(file) do |file|
      file.gets(nil).should == "hello12wombat\n3,4:5,6:\n"
    end
  end

  it "only writes one byte via the #putc method" do
    Bzip2::Writer.open(file, "wb") do |file|
      file.putc "A"
      0.upto(255) { |ch| file.putc ch }
    end

    Bzip2::Reader.open(file, "rb") do |file|
      file.getc.should == 'A'.bytes.first
      0.upto(255) { |ch| file.getc.should == ch }
    end
  end

  it "behaves the same as IO#puts when using #puts" do
    Bzip2::Writer.open(file, "w") do |file|
      file.puts "line 1", "line 2"
      file.puts [ Dummy.new, 4 ]
    end

    Bzip2::Reader.open(file) do |file|
      file.gets.should == "line 1\n"
      file.gets.should == "line 2\n"
      file.gets.should == "dummy\n"
      file.gets.should == "4\n"
    end
  end

  it "writes data successfully to a file and returns the length of the data" do
    Bzip2::Writer.open(file, "w") do |file|
      file.write('*' * 10).should == 10
      file.write('!' * 5).should == 5
      file.write('').should == 0
      file.write(1).should == 1
      file.write(2.30000).should == 3
      file.write("\n").should == 1
    end

    Bzip2::Reader.open(file) do |file|
      file.gets.should == "**********!!!!!12.3\n"
    end
  end

  it "returns the compressed data when no constructor argument is specified" do
    file = Bzip2::Writer.new
    file << ('*' * 10) << ('!' * 5) << '' << 1 << 2.3000 << "\n"
    Bzip2::bunzip2(file.flush).should == "**********!!!!!12.3\n"
  end

  it "compresses data via the #bzip2 shortcut" do
    data = ["**********!!!!!12.3\n"]
    data << "foo\n"*4096 + "\n"*4096 + "bar"*4096 + "\n"*4096 + "zot\n"*1024

    data.each do |test|
      Bzip2::bunzip2(Bzip2::bzip2(test)).should == test
    end
  end

  it "correctly reports when a writer is closed" do
    writer = Bzip2::Writer.open(file, 'w')
    writer.should_not be_closed
    writer.close
    writer.should be_closed
  end

  it "writes what the bzip2 command reads" do
    data = noise(1_500_000) + "a" * 2_000_000 + "\n"
    bzip2(Bzip2.compress(data), '-d').should == data

    [1, 9].each do |blocks|
      io = StringIO.new("".b)
      writer = Bzip2::Writer.new(io, blocks, 30)
      data.scan(/.{1,70000}/mn) { |part| writer.write(part).should == part.size }
      writer.close.should equal(io)
      io.string[0, 4].should == "BZh#{blocks}"
      bzip2(io.string, '-d').should == data
    end
  end

  it "raises for sizes out of range" do
    lambda { Bzip2::Writer.new(nil, 10).write("a") }.should raise_error(Bzip2::Error)
    lambda { Bzip2::Writer.new(nil, 0).write("a") }.should raise_error(Bzip2::Error)
  end

  it "takes several arguments in #write, and warns about nothing" do
    script = <<-'RUBY'
      $VERBOSE = true
      writer = Bzip2::Writer.new
      print writer.write("a", 1, :b)
      writer.puts "x", ["y"]
      writer.print "z"
      print Bzip2.uncompress(writer.close)
    RUBY
    out, = run_ruby(script)
    out.should == "3a1bx\ny\nz"
  end

  it "returns plain strings" do
    string = Bzip2.compress("data")
    string.should be_an_instance_of(String)
    string.singleton_methods.should == []
    string.encoding.should == Encoding::BINARY
  end

  it "writes a valid file even if there is no data" do
    Bzip2::Writer.open(file) { }
    bzip2(File.binread(file), '-d').should == ""
    Bzip2::Reader.open(file) { |reader| reader.read.should == "" }
    Bzip2.uncompress(Bzip2::Writer.new.close).should == ""
  end

  it "can go on after a flush" do
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(io)
    writer.write("one ")
    writer.flush.should be_nil
    Bzip2.uncompress(io.string).should == "one "
    writer.flush
    writer.write("two")
    writer.close
    Bzip2.uncompress(io.string).should == "one two"
    bzip2(io.string, '-d').should == "one two"
  end

  it "treats a file name as a name, not as a command" do
    lambda { Bzip2::Writer.open("|cat/", "r+") }.should raise_error(SystemCallError)
    lambda { Bzip2::Writer.open("|cat/") }.should raise_error(SystemCallError)
  end

  describe "when the io fails" do
    let(:io_class) do
      Class.new do
        attr_accessor :failing, :closed
        attr_reader :data
        def initialize; @data = "".b; end
        def write(data)
          raise Errno::ENOSPC if failing
          @data << data
          data.bytesize
        end
        def close; self.closed = true; end
        def closed?; !!closed; end
      end
    end

    it "raises, and doesn't write anything after the gap" do
      io = io_class.new
      writer = Bzip2::Writer.new(io, 1)
      io.failing = true
      lambda { writer.write(noise(500_000)) }.should raise_error(Errno::ENOSPC)
      io.failing = false
      lambda { writer.write("more") }.should raise_error(Bzip2::Error)
      lambda { writer.flush }.should raise_error(Bzip2::Error)
      writer.close.should equal(io)
      io.data.should == ""
      writer.should be_closed
    end

    it "closes both if the last write fails" do
      io = io_class.new
      writer = Bzip2::Writer.new(io)
      writer.write("data")
      io.failing = true
      lambda { writer.close! }.should raise_error(Errno::ENOSPC)
      writer.should be_closed
      io.should be_closed
    end

    it "raises when closed after the io" do
      io = StringIO.new("".b)
      writer = Bzip2::Writer.new(io)
      writer.write("data")
      io.close
      lambda { writer.close }.should raise_error(IOError)
      writer.should be_closed
    end

    it "raises when the io uses the writer it's being written by" do
      [[:write, "a"], [:close], [:flush]].each do |action|
        io = Class.new { attr_accessor :hook; def write(_); hook.call; end }.new
        writer = Bzip2::Writer.new(io)
        io.hook = lambda { writer.send(*action) }
        writer.write("data")
        lambda { writer.close }.should raise_error(IOError, /already in use/)
      end
    end
  end

  describe "closing" do
    it "closes the io with #close!" do
      io = File.open(file, "wb")
      writer = Bzip2::Writer.new(io)
      writer.write("data")
      writer.close!.should be_nil
      io.should be_closed
      Bzip2::Reader.open(file) { |reader| reader.read.should == "data" }
    end

    it "raises when used afterwards" do
      writer = Bzip2::Writer.new
      writer.close
      [[:write, "a"], [:puts], [:flush], [:close], [:to_io], [:putc, 1]].each do |call|
        lambda { writer.send(*call) }.should raise_error(IOError, "closed IO")
      end
    end

    it "can be done inside the block of .open" do
      Bzip2::Writer.open(file) { |writer| writer << "data"; writer.close; :result }.should == :result
      Bzip2::Reader.open(file) { |reader| reader.read.should == "data" }
    end
  end

  describe "a writer that is never closed" do
    it "finishes when it's garbage collected" do
      script = <<-'RUBY'
        require 'stringio'
        ios = Array.new(50) { StringIO.new("".b) }
        make = lambda { |io| Bzip2::Writer.new(io, 1).write("x" * 5000) }
        ios.each { |io| make.call(io) }
        5.times { GC.start; Array.new(10_000) { "garbage" * 10 } }
        done = ios.count { |io| io.string.size > 0 && Bzip2.uncompress(io.string) == "x" * 5000 }
        print done > 40 ? "ok" : "only #{done}"
        STDOUT.flush
        exit!
      RUBY
      out, = run_ruby(script)
      out.should == "ok"
    end

    it "finishes when Ruby exits" do
      out, status = run_ruby(<<-'RUBY', file)
        io = File.open(ARGV[0], "wb")
        $writer = Bzip2::Writer.new(io)
        $writer << "at exit"
      RUBY
      out.should == ""
      status.should be_success
      Bzip2::Reader.open(file) { |reader| reader.read.should == "at exit" }
    end

    it "warns if the io was closed first" do
      out, = run_ruby(<<-'RUBY', file)
        io = File.open(ARGV[0], "wb")
        Bzip2::Writer.new(io) << "lost"
        io.close
      RUBY
      out.should include("wasn't closed before its IO")
    end

    it "isn't finished by a forked child as well", if: Process.respond_to?(:fork) do
      out, = run_ruby(<<-'RUBY', file)
        writer = Bzip2::Writer.open(ARGV[0])
        writer << "once"
        Process.wait(fork { exit })
        writer.close
      RUBY
      out.should == ""
      Bzip2::Reader.open(file) { |reader| reader.read.should == "once" }
    end
  end
end
