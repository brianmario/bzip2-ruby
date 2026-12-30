require_relative 'test_helper'

class ReaderTest < Bzip2Test
  def setup
    @file = File.join(Dir.tmpdir, "bzip2-ruby-test-#{$$}")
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

  def teardown
    File.delete(@file) if File.exist?(@file)
  end

  def test_iterate_over_each_line_of_the_file_via_the_foreach_method
    lines = []
    Bzip2::Reader.foreach(@file){ |line| lines << line }
    assert_equal @data, lines

    lines.clear
    Bzip2::Reader.foreach(@file, nil) do |file|
      file.split(/\n/).each{ |line| lines << line + "\n" }
    end
    assert_equal @data, lines

    count = 0
    Bzip2::Reader.foreach(@file, ' ') do |thing|
      count += 1
    end
    assert_equal 41, count
  end

  def test_returns_an_array_of_the_lines_read_via_readlines
    lines = Bzip2::Reader.readlines(@file)
    assert_equal @data, lines

    lines = Bzip2::Reader.readlines(@file, nil)
    assert_equal [@data.join], lines
  end

  def test_track_when_the_stream_has_been_closed
    f = Bzip2::Reader.open(@file)
    refute_predicate f, :closed?
    f.close
    assert_predicate f, :closed?
  end

  [:each, :each_line].each do |method|
    define_method("test_iterates_over_the_lines_when_using_#{method}") do
      Bzip2::Reader.open(@file) do |file|
        list = []
        file.send(method){ |l| list << l }
        assert_equal @data, list
      end

      Bzip2::Reader.open(@file) do |file|
        file.send(method, nil) do |contents|
          assert_equal @data.join, contents
        end
      end

      count = 0
      Bzip2::Reader.open(@file) do |file|
        file.send(method, ' ') do |thing|
          count += 1
        end
      end
      assert_equal 41, count
    end
  end


  def test_iterates_over_the_decompressed_bytes_via_each_byte
    bytes = @data.join.bytes.to_a

    Bzip2::Reader.open(@file) do |file|
      file.each_byte do |b|
        assert_equal bytes.shift, b
      end
    end

    assert_equal 0, bytes.size
  end

  def test_keeps_track_of_when_eof_has_been_reached
    Bzip2::Reader.open(@file) do |file|
      @data.size.times do
        refute_predicate file, :eof?
        file.gets
      end

      assert_predicate file, :eof?
    end
  end

  def test_gets_only_one_byte_at_a_time_via_getc_and_doesnt_raise_an_exception
    bytes = @data.join.bytes.to_a

    Bzip2::Reader.open(@file) do |file|
      while ch = file.getc
        assert_equal bytes.shift, ch
      end

      assert_nil file.getc
    end

    assert_equal 0, bytes.size
  end

  def test_reads_an_entire_line_via_gets
    Bzip2::Reader.open(@file) do |file|
      lines = []
      while line = file.gets
        lines << line
      end
      assert_equal @data, lines

      assert_nil file.gets
    end

    Bzip2::Reader.open(@file) do |file|
      lines = []
      while line = file.gets("line\n")
        lines << line
      end
      assert_equal @data, lines

      assert_nil file.gets
    end

    lines = String.new
    Bzip2::Reader.open(@file) do |file|
      while contents = file.gets(nil)
        lines << contents
      end
    end
    assert_equal @data.join, lines

    count = 0
    Bzip2::Reader.open(@file) do |file|
      count += 1 while file.gets(' ')
    end
    assert_equal 41, count
  end

  def test_reads_the_entire_file_or_a_specified_length_when_using_read
    Bzip2::Reader.open(@file) do |file|
      assert_equal @data.join, file.read
    end

    Bzip2::Reader.open(@file) do |file|
      assert_equal "00: This is ", file.read(12)
      assert_equal "a line\n01: T", file.read(12)
    end
  end

  def test_reads_one_character_and_returns_the_byte_value_of_the_character_read
    count = 0
    data = @data.join
    Bzip2::Reader.open(@file) do |file|
      @data.join.bytes do |byte|
        assert_equal byte, file.readchar
      end

      assert_raises(Bzip2::EOZError) { file.readchar }
    end
  end

  def test_reads_one_line_at_a_time_and_raises_and_exception_when_no_more
    count = 0
    Bzip2::Reader.open(@file) do |file|
      lines = []
      @data.size.times do |count|
        lines << file.readline
      end

      assert_equal @data, lines
      assert_raises(Bzip2::EOZError) { file.readline }
    end

    Bzip2::Reader.open(@file) do |file|
      assert_equal @data.join, file.readline(nil)

      assert_raises(Bzip2::EOZError) { file.readline }
    end

    Bzip2::Reader.open(@file) do |file|
      41.times { |count| file.readline(' ') }
      assert_raises(Bzip2::EOZError) { file.readline }
    end
  end

  def test_returns_an_array_of_lines_in_the_file
    Bzip2::Reader.open(@file) do |file|
      assert_equal @data, file.readlines
    end

    Bzip2::Reader.open(@file) do |file|
      assert_equal [@data.join], file.readlines(nil)
    end
  end

  def test_rewinds_the_stream_when_ungetc_is_called_and_returns_that_byte_next
    Bzip2::Reader.open(@file) do |file|
      assert_equal '0'.bytes.first, file.getc
      assert_equal '0'.bytes.first, file.getc
      assert_equal ':'.bytes.first, file.getc
      assert_equal ' '.bytes.first, file.getc

      assert_nil file.ungetc(':'.bytes.first)
      assert_equal ':'.bytes.first, file.getc

      file.read

      assert_nil file.ungetc('A'.bytes.first)
      assert_equal 'A'.bytes.first, file.getc
    end
  end

  def test_rewinds_the_stream_when_ungets_is_called
    Bzip2::Reader.open(@file) do |file|
      assert_equal @data[0], file.gets
      assert_equal 1, file.lineno
      assert_nil file.ungets(@data[0])
      assert_equal @data[0], file.gets
    end
  end

  def test_reads_entire_lines_via_readline_and_throws_an_exception_when_there_is
    string = File.read(@file)
    file = Bzip2::Reader.new(string)
    lines = []
    @data.size.times do |count|
      lines << file.readline
    end
    assert_equal @data, lines
    assert_raises(Bzip2::EOZError) { file.readline }
    file.close

    file = Bzip2::Reader.new(string)
    assert_equal @data.join, file.readline(nil)
    assert_raises(Bzip2::EOZError) { file.readline }
    file.close
  end

  # input
  def text
    "line one\nline two\n"
  end

  def test_reads_from_anything_with_a_read_method
    assert_equal text, Bzip2::Reader.new(StringIO.new(bzip2(text))).read
  end

  def test_reads_what_bzip2_writes_at_any_block_size
    data = noise(300_000) + "a" * 1_000_000 + noise(1_000_000, 2)
    %w[-1 -9].each do |size|
      assert_equal data, Bzip2.uncompress(bzip2(data, size))
      assert_equal data, Bzip2::Reader.new(StringIO.new(bzip2(data, size)), true).read
    end
  end

  def test_doesnt_change_the_string_it_reads
    input = bzip2(text)
    copy = input.dup
    Bzip2.uncompress(input)
    assert_equal copy, input
  end

  def test_copes_with_an_io_that_uses_the_same_buffer_for_every_read
    io = Class.new do
      def initialize(data)
        @data, @buffer = StringIO.new(data), String.new
      end

      def read(length)
        @data.read(length, @buffer) && @buffer
      end
    end
    data = noise(50_000)
    assert_equal data, Bzip2::Reader.new(io.new(bzip2(data))).read
  end

  def test_raises_for_data_that_isnt_bz2_is_damaged_or_is_cut_off
    good = bzip2(noise(10_000))
    damaged = good.dup
    damaged.setbyte(5000, damaged.getbyte(5000) ^ 0xff)

    assert_raises(Bzip2::Error) { Bzip2.uncompress("not bz2") }
    assert_raises(Bzip2::Error) { Bzip2.uncompress(damaged) }
    assert_raises(Bzip2::EOZError) { Bzip2.uncompress(good[0, 5000]) }
    assert_raises(Bzip2::EOZError) { Bzip2.uncompress("") }
  end

  def test_keeps_raising_after_an_error
    reader = Bzip2::Reader.new("not bz2")
    3.times { assert_raises(Bzip2::Error) { reader.read } }
    reader.close
  end

  def test_treats_a_file_name_as_a_name_not_as_a_command
    errors = [Errno::ENOENT, Errno::EINVAL] # Windows says that the name is invalid
    assert_raises(*errors) { Bzip2::Reader.open("|echo hello") }
    assert_raises(*errors) { Bzip2::Reader.foreach("|echo hello") {} }
    assert_raises(*errors) { Bzip2::Reader.readlines("|echo hello") }
  end

  def test_raises_when_the_io_uses_the_reader_its_being_read_by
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
      assert_match(/already in use/, assert_raises(IOError) { source.reader.read }.message)
    end
  end

  # several streams in one file
  def test_reads_all_of_them
    parts = [noise(100_000), "b" * 900_000, "", "last\n"]
    joined = parts.map { |part| bzip2(part) }.join

    assert_equal parts.join, Bzip2.uncompress(joined)
    reader = Bzip2::Reader.new(StringIO.new(joined))
    assert_equal parts.join, reader.read
    assert_predicate reader, :eof?
  end

  def test_reads_lines_across_them
    reader = Bzip2::Reader.new(bzip2("one\ntw") + bzip2("o\nthree"))
    assert_equal ["one\n", "two\n", "three"], reader.readlines
  end

  def test_leaves_anything_else_to_unused
    ["trailing", "B", "BZ", "BZh0 no", "\0" * 5000].each do |rest|
      reader = Bzip2::Reader.new(StringIO.new(bzip2("data") + rest))
      assert_equal "da", reader.read(2)
      assert_equal "ta", reader.read
      assert_predicate reader, :eof?
      unused = reader.unused
      assert_operator rest, :start_with?, unused
      refute_empty unused
      assert_equal "", reader.unused
    end
  end

  def test_continues_with_what_another_reader_left_over
    io = StringIO.new(bzip2("data") + "separator" + bzip2("more"))
    first = Bzip2::Reader.new(io)
    assert_nil first.unused
    assert_equal "data", first.read

    second = Bzip2::Reader.new(io)
    second.unused = first.unused.sub("separator", "")
    assert_equal "more", second.read
  end

  # reading
  def test_returns_nil_at_the_end_when_a_length_is_given
    [1, 5, 16384, 50_000].each do |length|
      data = noise(50_000)
      reader = Bzip2::Reader.new(bzip2(data))
      chunks = []
      while chunk = reader.read(length)
        refute_empty chunk
        chunks << chunk
      end
      assert_equal data, chunks.join
      assert_nil reader.read(length)
      assert_equal "", reader.read(0)
    end
  end

  def test_returns_an_empty_string_for_empty_data
    assert_equal "", Bzip2.uncompress(bzip2(""))
    reader = Bzip2::Reader.new(bzip2(""))
    assert_predicate reader, :eof?
    assert_nil reader.gets
    assert_equal [], reader.readlines
  end

  def test_says_when_the_end_is_reached_wherever_it_is
    [16383, 16384, 16385, 32768].each do |size|
      reader = Bzip2::Reader.new(bzip2("a" * size))
      assert_equal size, reader.read(size).size
      assert_predicate reader, :eof?
      assert_equal true, reader.eoz?
    end
  end

  def test_finds_separators_in_binary_data
    data = noise(100_000)
    ["\r\n", "\xff\xfe", "\x80", "\x80\x00\x81", data[70_000, 40], data[-3, 3], "absent"].each do |sep|
      sep = sep.b
      reader = Bzip2::Reader.new(bzip2(data))
      assert_equal StringIO.new(data).readlines(sep), reader.readlines(sep)
    end
    assert_equal "\xff\xfe".b * 9000, Bzip2::Reader.new(bzip2("\xff\xfe".b * 9000)).gets('')
  end

  def test_finds_separators_that_repeat_or_are_split_between_reads
    { "aab" => "aaab" * 9000, "ab" => "x" * 16383 + "ab" + "y" * 16382 + "abz",
      "abab" => "abaabab" * 5000 }.each do |sep, data|
      assert_equal StringIO.new(data).readlines(sep), Bzip2::Reader.new(bzip2(data)).readlines(sep)
    end
  end

  def test_reads_paragraphs_like_io_does
    data = "\n\none\ntwo\n\n\n\nthree\n\nfour\n"
    File.binwrite(@file, data)
    assert_equal File.readlines(@file, ''), Bzip2::Reader.new(bzip2(data)).readlines('')
  end

  def test_returns_enumerators
    assert_equal ["a\n", "b\n"], Bzip2::Reader.new(bzip2("a\nb\n")).each.to_a
    assert_equal [97, 98], Bzip2::Reader.new(bzip2("ab")).each_byte.to_a
    assert_equal @data, Bzip2::Reader.foreach(@file).to_a

    lines = Bzip2::Reader.foreach(@file, chomp: true)
    2.times { assert_equal @data.map(&:chomp), lines.to_a }
  end

  def test_takes_the_same_line_arguments_as_io
    data = "one\r\ntwo\n\n\nthree and more\n\nx" + "y" * 40_000 + "\nlast"
    File.binwrite(@file, data)
    [[], ["\n"], [""], [nil], ["e"], ["\r\n"], [5], [nil, 5], ["\n", 4], ["e", 100], ["absent", 20_000], [-1]].each do |args|
      [{}, { chomp: true }].each do |options|
        next if args == [""] && options.any? # IO's result depends on the Ruby version
        expected = File.open(@file, "rb") { |io| io.readlines(*args, **options) }
        assert_equal expected, Bzip2::Reader.new(bzip2(data)).readlines(*args, **options), [args, options].inspect
        assert_equal expected, Bzip2::Reader.new(bzip2(data)).each(*args, **options).to_a
      end
    end
    assert_equal %w[one two three], Bzip2::Reader.new(bzip2("one\n\n\ntwo\n\nthree")).readlines("", chomp: true)
  end

  def test_line_limits
    assert_equal "", Bzip2::Reader.new(bzip2("abc")).gets(0)
    assert_raises(ArgumentError) { Bzip2::Reader.new(bzip2("abc")).readlines(0) }
    assert_raises(ArgumentError) { Bzip2::Reader.new(bzip2("abc")).each(0) { } }
    assert_raises(ArgumentError) { Bzip2::Reader.new(bzip2("abc")).gets(chop: true) }
    assert_raises(TypeError) { Bzip2::Reader.new(bzip2("abc")).gets(:a) }
  end

  def test_reads_into_a_buffer
    reader = Bzip2::Reader.new(bzip2("abcdef"))
    buffer = "old contents".dup
    assert_same buffer, reader.read(4, buffer)
    assert_equal "abcd", buffer
    assert_same buffer, reader.read(nil, buffer)
    assert_equal "ef", buffer
    assert_nil reader.read(1, buffer)
    assert_equal "", buffer
    assert_raises(RuntimeError) { Bzip2::Reader.new(bzip2("abc")).read(1, "frozen".freeze) }
  end

  def test_works_with_io_copy_stream
    data = noise(100_000)
    out = StringIO.new("".b)
    assert_equal data.size, IO.copy_stream(Bzip2::Reader.new(bzip2(data)), out)
    assert_equal data, out.string
  end

  def test_works_with_csv
    begin
      require 'csv'
    rescue LoadError
      skip 'needs csv'
    end
    assert_equal [%w[a b], ["1", "2\n3"]], CSV.new(Bzip2::Reader.new(bzip2("a,b\r\n1,\"2\n3\"\r\n"))).read
  end

  def test_named_options
    data = noise(100_000)
    assert_equal data, Bzip2::Reader.new(bzip2(data), small: true).read
    File.binwrite(@file, bzip2(data))
    assert_equal data, Bzip2::Reader.open(@file, small: true, &:read)
    assert_raises(ArgumentError) { Bzip2::Reader.new(bzip2(data), smal: true) }

    subclass = Class.new(Bzip2::Reader) do
      attr_reader :given
      def initialize(io, small: false)
        super
        @given = small
      end
    end
    assert_equal :given, subclass.open(@file, small: :given, &:given)
  end

  def test_isnt_slowed_down_by_a_mode
    # A true second argument means to use less memory, at half the speed
    require 'objspace'
    sizes = ["rb", false, true, { small: true }].map do |small|
      Bzip2::Reader.open(@file, *(small unless small.is_a?(Hash)), **(small.is_a?(Hash) ? small : {})) do |reader|
        reader.unused = bzip2(noise(300_000))
        reader.read(1)
        ObjectSpace.memsize_of(reader)
      end
    end
    assert_equal sizes[1], sizes[0]
    assert_operator sizes[2], :<, sizes[1]
    assert_equal sizes[2], sizes[3]
  end

  def test_reads_bytes_under_ios_names
    reader = Bzip2::Reader.new(bzip2("ab"))
    assert_equal 97, reader.getbyte
    assert_equal 98, reader.readbyte
    assert_nil reader.getbyte
    assert_raises(Bzip2::EOZError) { reader.readbyte }
  end

  def test_knows_its_position
    reader = Bzip2::Reader.new(bzip2(@data.join))
    assert_equal 0, reader.pos
    reader.gets
    assert_equal @data[0].size, reader.pos
    reader.ungetc(10)
    assert_equal @data[0].size - 1, reader.tell
    reader.read
    assert_equal @data.join.size, reader.pos
  end

  def test_works_with_gem_package_tarreader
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
    assert_equal ({ "a.txt" => "hello", "b.txt" => "b" * 700 }), files
  end

  # putting data back
  def test_returns_it_before_the_rest_however_much_there_is
    [1, 10, 3000, 16384, 50_000].each do |size|
      back = noise(size, 7)
      data = "x" * 2000 + "\n" + "a" * 30_000 + "\n" + "t" * 50
      reader = Bzip2::Reader.new(bzip2(data))
      reader.gets
      reader.gets
      reader.ungets(back)
      reader.ungets("first")
      assert_equal "first" + back + "t" * 50, reader.read
    end
  end

  def test_takes_back_more_bytes_than_were_read
    reader = Bzip2::Reader.new(bzip2("abc"))
    reader.getc
    5000.times { |i| reader.ungetc(i & 0xff) }
    expected = (0...5000).map { |i| i & 0xff }.reverse.pack("C*") + "bc"
    assert_equal 0, reader.pos
    assert_equal expected, reader.read
  end

  def test_works_at_the_end_of_the_data
    reader = Bzip2::Reader.new(bzip2("abc"))
    reader.read
    reader.ungets("again")
    refute_predicate reader, :eof?
    assert_equal "again", reader.read
    assert_nil reader.read
  end

  def test_isnt_collected_while_its_in_use
    data = "line\n" * 5000
    input = bzip2(data)
    begin
      GC.stress = true
      results = [Bzip2.uncompress(input), Bzip2.uncompress(Bzip2.compress(data))]
    ensure
      GC.stress = false
    end
    assert_equal [data, data], results
  end

  # closing
  def test_closing_twice_does_nothing
    File.open(@file, "rb") do |io|
      reader = Bzip2::Reader.new(io)
      assert_same io, reader.close
      assert_nil reader.close
      assert_nil reader.close!
      refute_predicate io, :closed?
    end
  end

  def test_returns_the_io_and_leaves_it_open
    File.open(@file, "rb") do |io|
      assert_same io, Bzip2::Reader.new(io).close
      refute_predicate io, :closed?
    end
  end

  def test_closes_the_io_with_close
    io = File.open(@file, "rb")
    reader = Bzip2::Reader.new(io)
    assert_nil reader.close!
    assert_predicate reader, :closed?
    assert_predicate io, :closed?
  end

  def test_raises_when_used_afterwards
    reader = Bzip2::Reader.new(bzip2("abc"))
    reader.read(1)
    reader.close
    [[:read], [:gets], [:getc], [:eof?], [:finish], [:unused], [:ungetc, 1], [:pos]].each do |call|
      assert_match(/\Aclosed IO\z/, assert_raises(IOError) { reader.send(*call) }.message)
    end
  end

  def test_can_be_done_inside_the_block_of_open_and_foreach
    assert_equal :result, Bzip2::Reader.open(@file) { |reader| reader.close; :result }
  end

  def test_raises_for_a_reader_that_was_never_initialized
    assert_raises(IOError) { Bzip2::Reader.allocate.read }
    assert_raises(IOError) { Bzip2::Reader.new(bzip2("abc")).dup.read }
  end
end
