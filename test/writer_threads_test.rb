require_relative 'test_helper'
require 'timeout'

# The threads option, which compresses on several cores
class WriterThreadsTest < Bzip2Test
  PIECE = 100_000 - 19 # at level 1

  def text(size)
    random = Random.new(3)
    line = -> { "#{random.rand(1_000_000)} some text #{random.rand(50)}\n" }
    Array.new(size / 20) { line.call }.join[0, size]
  end

  def test_sizes_around_the_pieces
    data = text(PIECE * 7)
    [0, 1, PIECE - 1, PIECE, PIECE + 1, PIECE * 3 - 1, PIECE * 3, PIECE * 3 + 1, PIECE * 7].each do |size|
      part = data[0, size]
      results = [2, 3, 8, 256].map { |threads| Bzip2.compress(part, level: 1, threads: threads) }
      assert_equal 1, results.uniq.size, size
      assert_equal part, bzip2(results[0], "-d"), size
      assert_equal part, Bzip2.uncompress(results[0]), size
      pieces = size.zero? ? 1 : (size + PIECE - 1) / PIECE
      assert_equal pieces, results[0].scan("BZh11AY&SY".b).size, size unless size.zero?
    end
  end

  def test_writes_of_any_size_give_the_same
    data = text(1_500_000)
    expected = Bzip2.compress(data, level: 1, threads: 3)
    random = Random.new(5)
    [100, 50_000, 400_000, 1_000_000].each do |most|
      io = StringIO.new("".b)
      writer = Bzip2::Writer.new(io, level: 1, threads: 3)
      offset = 0
      while offset < data.size
        offset += writer.write(data.byteslice(offset, random.rand(most) + 1))
      end
      assert_same io, writer.close
      assert_equal expected, io.string, most
    end
  end

  def test_one_thread_is_the_default
    data = text(300_000)
    assert_equal Bzip2.compress(data, level: 1), Bzip2.compress(data, level: 1, threads: 1)
    assert_equal Bzip2.compress(data, level: 1), Bzip2.compress(data, level: 1, threads: nil)
    assert_equal bzip2(data, "-1"), Bzip2.compress(data, level: 1)
  end

  # Runs of four bytes take up five in a block, and noise grows
  def test_data_that_grows
    ["aaaabbbb" * 60_000, noise(500_000), "a" * 1_000_000, "\0\0\0\0\1".b * 100_000].each do |data|
      [1, 9].each { |level| assert_equal data.b, bzip2(Bzip2.compress(data, level: level, threads: 4), "-d") }
    end
  end

  def test_passes_on_data_as_it_goes
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(io, level: 1, threads: 2)
    data = noise(PIECE)
    sizes = Array.new(8) { writer.write(data); io.string.size }
    assert_equal [0, 0], sizes[0, 2]
    sizes.each_with_index { |size, i| assert_operator size, :>=, (i - 1) * PIECE }
    writer.close
    assert_equal data * 8, Bzip2.uncompress(io.string)
  end

  def test_flush
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(io, level: 1, threads: 2)
    writer.write("one")
    writer.flush
    assert_equal "one", Bzip2.uncompress(io.string)
    size = io.string.size
    writer.flush
    assert_equal size, io.string.size
    writer.write("two" * 100_000)
    writer.close
    assert_equal "one" + "two" * 100_000, Bzip2.uncompress(io.string)
  end

  def test_empty_ones_are_valid
    [Bzip2.compress("", threads: 2), Bzip2::Writer.new(threads: 2).close, Bzip2::Writer.new(threads: 2).flush].each do |empty|
      assert_equal Bzip2.compress(""), empty
    end
  end

  def test_open_takes_it
    Dir.mktmpdir do |dir|
      path = File.join(dir, "file")
      data = text(400_000)
      Bzip2::Writer.open(path, "wb", level: 1, threads: 4) { |file| file << data }
      assert_equal data, Bzip2::Reader.open(path) { |file| file.read }
    end
  end

  def test_raises_for_values_out_of_range
    [0, -1, 257].each { |threads| assert_raises(ArgumentError) { Bzip2.compress("a", threads: threads) } }
    assert_raises(TypeError) { Bzip2.compress("a", threads: "4") }
    assert_raises(Bzip2::Error) { Bzip2.compress("a", threads: 2, level: 10) }
    assert_raises(Bzip2::Error) { Bzip2.compress("a", threads: 2, level: 0) }
    assert_raises(Bzip2::Error) { Bzip2.compress("a", threads: 2, work: 251) }
  end

  def test_raises_after_a_failed_write
    io = Class.new do
      attr_reader :writes
      def write(data)
        @writes = @writes.to_i + 1
        raise IOError, "full" if @writes == 2
        data.bytesize
      end
    end.new
    writer = Bzip2::Writer.new(io, level: 1, threads: 3)
    assert_equal "full", assert_raises(IOError) { writer.write(noise(PIECE * 3)) }.message
    assert_raises(Bzip2::Error) { writer.write("a"); writer.flush }
    writer.close
    assert_equal 2, io.writes
  end

  def test_other_threads_run_and_can_use_it_too
    data = text(1_000_000)
    expected = Bzip2.compress(data, level: 1, threads: 2)
    results = Array.new(4) { Thread.new { Array.new(5) { Bzip2.compress(data, level: 1, threads: 3) } } }.flat_map(&:value)
    assert_equal [expected], results.uniq

    writer = Bzip2::Writer.new(level: 1, threads: 3)
    threads = Array.new(4) { |i| Thread.new { 5000.times { |j| writer.write("#{i} #{j} #{'x' * 50}\n") } } }
    threads.each(&:join)
    lines = Bzip2.uncompress(writer.close).lines
    assert_equal 20_000, lines.uniq.size
  end

  def test_can_be_interrupted
    data = noise(3_000_000)
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    assert_raises(Timeout::Error) { Timeout.timeout(0.1) { loop { Bzip2.compress(data, threads: 3) } } }
    assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, :<, 3
  end

  def test_interrupted_writes_keep_everything_written_before
    stop = Class.new(StandardError)
    writer = Bzip2::Writer.new(level: 1, threads: 2)
    written = []
    thread = Thread.new do
      Thread.current.report_on_exception = false
      100_000.times do |i|
        begin
          line = "#{i} #{'y' * (i % 90)}\n"
          writer.write(line)
          written << line
        rescue stop
          # This line may be missing, but no other
        end
      end
    end
    begin
      while thread.alive?
        sleep 0.002
        thread.raise(stop)
      end
      thread.join
    rescue stop
      # Between two writes
    end
    lines = Bzip2.uncompress(writer.close).lines
    assert_empty written - lines
    assert_equal lines.map(&:to_i).sort.uniq, lines.map(&:to_i)
  end

  def test_finishes_without_being_closed
    Dir.mktmpdir do |dir|
      path = File.join(dir, "file")
      out, status = run_ruby(<<-'RUBY', path)
        $writer = Bzip2::Writer.new(File.open(ARGV[0], "wb"), level: 1, threads: 3)
        $writer.write("data\n" * 200_000)
      RUBY
      assert_predicate status, :success?, out
      assert_equal "data\n" * 200_000, bzip2(File.binread(path), "-d")
    end
  end

  def test_works_in_ractors
    skip "needs Ruby 4.0" if RUBY_VERSION < "4"
    out, = run_ruby(<<-'RUBY')
      Warning[:experimental] = false
      ractors = Array.new(3) do |i|
        Ractor.new(i) do |i|
          data = Random.new(i).bytes(700_000)
          5.times.all? { Bzip2.uncompress(Bzip2.compress(data, level: 1, threads: 3)) == data }
        end
      end
      print ractors.map(&:value).inspect
    RUBY
    assert_includes out, "[true, true, true]"
  end

  def test_works_in_a_forked_child
    skip "needs fork" unless Process.respond_to?(:fork)
    data = text(500_000)
    expected = Bzip2.compress(data, level: 1, threads: 3)
    pid = fork { exit!(Bzip2.compress(data, level: 1, threads: 3) == expected) }
    assert_predicate Process.wait2(pid)[1], :success?
  end
end
