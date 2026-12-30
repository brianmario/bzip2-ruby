require_relative 'test_helper'

class WriterTest < Bzip2Test
  def file
    File.join(Dir.tmpdir, "bzip2-ruby-test-#{$$}")
  end

  class Dummy
    def to_s
      "dummy"
    end
  end

  def teardown
    File.delete(file) if File.exist?(file)
  end

  def test_performs_like_io_when_using_the_method
    Bzip2::Writer.open(file, "w") do |file|
      file << 1 << "\n" << Dummy.new << "\n" << "cat\n"
    end
    expected = [ "1\n", "dummy\n", "cat\n"]
    actual   = []
    Bzip2::Reader.foreach(file){ |line| actual.push line }
    assert_equal expected, actual
  end

  def test_doesnt_immediately_flush_the_data_when_written_to
    io = File.new(file, "wb")
    bz2 = Bzip2::Writer.new(io)
    bz2 << 1 << "\n" << Dummy.new << "\n" << "cat\n"
    bz = Bzip2::Reader.new(file)
    assert_raises(Bzip2::Error) { bz.gets }
    Bzip2::Reader.open(file) { |reader| assert_raises(Bzip2::Error) { reader.gets } }
    bz2.close
    io.close
    Bzip2::Reader.open(file) { |reader| assert_equal("1\ndummy\ncat\n", reader.read) }
    assert_raises(IOError) { Bzip2::Reader.new(io) }
  end

  def test_behaves_the_same_as_io_print_when_using_print
    Bzip2::Writer.open(file) do |file|
      file.print "foo\n" * 4096, "\n" * 4096,
                 "bar" * 4096, "\n" * 4096, "zot\n" * 1024
    end

    Bzip2::Reader.open(file) do |file|
      assert_equal "foo\n" * 4096 + "\n", file.gets('')
      assert_equal "bar" * 4096 + "\n\n", file.gets('')
      assert_equal "zot\n" * 1024, file.gets('')
    end
  end

  def test_respects_specific_global_variables_like_io_print_does_via_print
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
      assert_equal "hello12wombat\n3,4:5,6:\n", file.gets(nil)
    end
  end

  def test_only_writes_one_byte_via_the_putc_method
    Bzip2::Writer.open(file, "wb") do |file|
      file.putc "A"
      0.upto(255) { |ch| file.putc ch }
    end

    Bzip2::Reader.open(file, "rb") do |file|
      assert_equal 'A'.bytes.first, file.getc
      0.upto(255) { |ch| assert_equal(ch, file.getc) }
    end
  end

  def test_behaves_the_same_as_io_puts_when_using_puts
    Bzip2::Writer.open(file, "w") do |file|
      file.puts "line 1", "line 2"
      file.puts [ Dummy.new, 4 ]
    end

    Bzip2::Reader.open(file) do |file|
      assert_equal "line 1\n", file.gets
      assert_equal "line 2\n", file.gets
      assert_equal "dummy\n", file.gets
      assert_equal "4\n", file.gets
    end
  end

  def test_writes_data_successfully_to_a_file_and_returns_the_length_of_the_data
    Bzip2::Writer.open(file, "w") do |file|
      assert_equal 10, file.write('*' * 10)
      assert_equal 5, file.write('!' * 5)
      assert_equal 0, file.write('')
      assert_equal 1, file.write(1)
      assert_equal 3, file.write(2.30000)
      assert_equal 1, file.write("\n")
    end

    Bzip2::Reader.open(file) do |file|
      assert_equal "**********!!!!!12.3\n", file.gets
    end
  end

  def test_returns_the_compressed_data_when_no_constructor_argument_is_specified
    file = Bzip2::Writer.new
    file << ('*' * 10) << ('!' * 5) << '' << 1 << 2.3000 << "\n"
    assert_equal "**********!!!!!12.3\n", Bzip2::bunzip2(file.flush)
  end

  def test_compresses_data_via_the_bzip2_shortcut
    data = ["**********!!!!!12.3\n"]
    data << "foo\n"*4096 + "\n"*4096 + "bar"*4096 + "\n"*4096 + "zot\n"*1024

    data.each do |test|
      assert_equal test, Bzip2::bunzip2(Bzip2::bzip2(test))
    end
  end

  def test_correctly_reports_when_a_writer_is_closed
    writer = Bzip2::Writer.open(file, 'w')
    refute_predicate writer, :closed?
    writer.close
    assert_predicate writer, :closed?
  end

  def test_writes_what_the_bzip2_command_reads
    data = noise(1_500_000) + "a" * 2_000_000 + "\n"
    assert_equal data, bzip2(Bzip2.compress(data), '-d')

    [1, 9].each do |blocks|
      io = StringIO.new("".b)
      writer = Bzip2::Writer.new(io, blocks, 30)
      data.scan(/.{1,70000}/mn) { |part| assert_equal(part.size, writer.write(part)) }
      assert_same io, writer.close
      assert_equal "BZh#{blocks}", io.string[0, 4]
      assert_equal data, bzip2(io.string, '-d')
    end
  end

  def test_named_options
    data = noise(300_000) * 2
    [1, 9].each do |level|
      compressed = Bzip2.compress(data, level: level, work: 10)
      assert_equal "BZh#{level}", compressed[0, 4]
      assert_equal data, bzip2(compressed, '-d')

      writer = Bzip2::Writer.new(level: level)
      writer << data
      assert_equal "BZh#{level}", writer.close[0, 4]

      [[], ["w"]].each do |mode|
        Bzip2::Writer.open(file, *mode, level: level) { |w| w << data }
        assert_equal "BZh#{level}", File.binread(file, 4)
        assert_equal data, Bzip2::Reader.open(file, &:read)
      end
    end
    assert_equal data, Bzip2.uncompress(Bzip2.bzip2(data, level: 1))
    assert_raises(Bzip2::Error) { Bzip2.compress("a", level: 10) }
    assert_raises(ArgumentError) { Bzip2.compress("a", levle: 1) }
    assert_raises(ArgumentError) { Bzip2.compress("a", 1) }
  end

  def test_closing_twice_does_nothing
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(io)
    writer << "data"
    assert_same io, writer.close
    assert_nil writer.close
    assert_nil writer.close!
    refute_predicate io, :closed?
    assert_equal "data", Bzip2.uncompress(io.string)

    writer = Bzip2::Writer.new
    writer.flush
    assert_nil writer.close
  end

  def test_raises_for_sizes_out_of_range
    assert_raises(Bzip2::Error) { Bzip2::Writer.new(nil, 10).write("a") }
    assert_raises(Bzip2::Error) { Bzip2::Writer.new(nil, 0).write("a") }
  end

  def test_takes_several_arguments_in_write_and_warns_about_nothing
    script = <<-'RUBY'
      $VERBOSE = true
      writer = Bzip2::Writer.new
      print writer.write("a", 1, :b)
      writer.puts "x", ["y"]
      writer.print "z"
      print Bzip2.uncompress(writer.close)
    RUBY
    out, = run_ruby(script)
    assert_equal "3a1bx\ny\nz", out
  end

  def test_returns_plain_strings
    string = Bzip2.compress("data")
    assert_instance_of String, string
    assert_equal [], string.singleton_methods
    assert_equal Encoding::BINARY, string.encoding
  end

  def test_writes_a_valid_file_even_if_there_is_no_data
    Bzip2::Writer.open(file) { }
    assert_equal "", bzip2(File.binread(file), '-d')
    Bzip2::Reader.open(file) { |reader| assert_equal("", reader.read) }
    assert_equal "", Bzip2.uncompress(Bzip2::Writer.new.close)
  end

  def test_can_go_on_after_a_flush
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(io)
    writer.write("one ")
    assert_nil writer.flush
    assert_equal "one ", Bzip2.uncompress(io.string)
    writer.flush
    writer.write("two")
    writer.close
    assert_equal "one two", Bzip2.uncompress(io.string)
    assert_equal "one two", bzip2(io.string, '-d')
  end

  def test_treats_a_file_name_as_a_name_not_as_a_command
    assert_raises(SystemCallError) { Bzip2::Writer.open("|cat/", "r+") }
    assert_raises(SystemCallError) { Bzip2::Writer.open("|cat/") }
  end

  # when the io fails
  def io_class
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

  def test_raises_and_doesnt_write_anything_after_the_gap
    io = io_class.new
    writer = Bzip2::Writer.new(io, 1)
    io.failing = true
    assert_raises(Errno::ENOSPC) { writer.write(noise(500_000)) }
    io.failing = false
    assert_raises(Bzip2::Error) { writer.write("more") }
    assert_raises(Bzip2::Error) { writer.flush }
    assert_same io, writer.close
    assert_equal "", io.data
    assert_predicate writer, :closed?
  end

  def test_closes_both_if_the_last_write_fails
    io = io_class.new
    writer = Bzip2::Writer.new(io)
    writer.write("data")
    io.failing = true
    assert_raises(Errno::ENOSPC) { writer.close! }
    assert_predicate writer, :closed?
    assert_predicate io, :closed?
  end

  def test_raises_when_closed_after_the_io
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(io)
    writer.write("data")
    io.close
    assert_raises(IOError) { writer.close }
    assert_predicate writer, :closed?
  end

  def test_raises_when_the_io_uses_the_writer_its_being_written_by
    [[:write, "a"], [:close], [:flush]].each do |action|
      io = Class.new { attr_accessor :hook; def write(_); hook.call; end }.new
      writer = Bzip2::Writer.new(io)
      io.hook = lambda { writer.send(*action) }
      writer.write("data")
      assert_match(/already in use/, assert_raises(IOError) { writer.close }.message)
    end
  end

  # closing
  def test_closes_the_io_with_close
    io = File.open(file, "wb")
    writer = Bzip2::Writer.new(io)
    writer.write("data")
    assert_nil writer.close!
    assert_predicate io, :closed?
    Bzip2::Reader.open(file) { |reader| assert_equal("data", reader.read) }
  end

  def test_raises_when_used_afterwards
    writer = Bzip2::Writer.new
    writer.close
    [[:write, "a"], [:puts], [:flush], [:to_io], [:putc, 1]].each do |call|
      assert_match(/\Aclosed IO\z/, assert_raises(IOError) { writer.send(*call) }.message)
    end
  end

  def test_can_be_done_inside_the_block_of_open
    assert_equal :result, Bzip2::Writer.open(file) { |writer| writer << "data"; writer.close; :result }
    Bzip2::Reader.open(file) { |reader| assert_equal("data", reader.read) }
  end

  # a writer that is never closed
  def test_finishes_when_its_garbage_collected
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
    assert_equal "ok", out
  end

  def test_finishes_when_ruby_exits
    out, status = run_ruby(<<-'RUBY', file)
      io = File.open(ARGV[0], "wb")
      $writer = Bzip2::Writer.new(io)
      $writer << "at exit"
    RUBY
    assert_equal "", out
    assert_predicate status, :success?
    Bzip2::Reader.open(file) { |reader| assert_equal("at exit", reader.read) }
  end

  def test_warns_if_the_io_was_closed_first
    out, = run_ruby(<<-'RUBY', file)
      io = File.open(ARGV[0], "wb")
      Bzip2::Writer.new(io) << "lost"
      io.close
    RUBY
    assert_includes out, "wasn't closed before its IO"
  end

  def test_isnt_finished_by_a_forked_child_as_well
    skip 'needs fork' unless Process.respond_to?(:fork)
    out, = run_ruby(<<-'RUBY', file)
      writer = Bzip2::Writer.open(ARGV[0])
      writer << "once"
      Process.wait(fork { exit })
      writer.close
    RUBY
    assert_equal "", out
    Bzip2::Reader.open(file) { |reader| assert_equal("once", reader.read) }
  end
end
