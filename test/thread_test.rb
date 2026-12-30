require_relative 'test_helper'
require 'timeout'

class ThreadTest < Bzip2Test
  def test_other_threads_run_meanwhile
    data = noise(2_000_000)
    compressed = Bzip2.compress(data)
    # Without letting go, a thread that never sleeps only gets to count between calls
    [-> { Bzip2.compress(data) }, -> { Bzip2.uncompress(compressed) }].each do |work|
      running = true
      count = 0
      counter = Thread.new { count += 1 while running }
      work.call
      running = false
      counter.join
      assert_operator count, :>, 1000
    end
  end

  def test_threads_can_share_a_writer
    [StringIO.new("".b), nil].each do |io|
      writer = Bzip2::Writer.new(io, level: 1)
      written = Array.new(8) do |i|
        lines = Array.new(2000) { |j| "#{i} #{j} #{'x' * 50}\n" }
        Thread.new { lines.each { |line| writer.write(line) } }
        .tap { |thread| thread[:lines] = lines }
      end
      written.each(&:join)
      result = writer.close
      lines = Bzip2.uncompress(io ? io.string : result).lines
      assert_equal written.flat_map { |thread| thread[:lines] }.sort, lines.sort
    end
  end

  def test_threads_can_share_a_reader
    lines = Array.new(20_000) { |i| "line #{i}\n" }
    source = Class.new do
      def initialize(data) @io = StringIO.new(data) end
      def read(length) Thread.pass; @io.read(length) end
    end
    reader = Bzip2::Reader.new(source.new(bzip2(lines.join)))
    seen = Array.new(6) { Thread.new { found = []; while (line = reader.gets); found << line; end; found } }.flat_map(&:value)
    assert_equal lines.sort, seen.sort
  end

  def test_closing_while_another_thread_reads
    data = "text\n" * 500_000
    compressed = Bzip2.compress(data)
    20.times do |i|
      reader = Bzip2::Reader.new(compressed)
      thread = Thread.new do
        begin
          true while reader.read(100_000)
          :done
        rescue IOError => error
          error.message
        end
      end
      sleep 0.0002 * i
      reader.close
      assert_includes [:done, "closed IO"], thread.value
    end
  end

  def test_can_be_interrupted
    data = noise(3_000_000)
    many = Bzip2.compress("a" * 45_000_000) * 40
    read = lambda do
      reader = Bzip2::Reader.new(many)
      true while reader.read(1_000_000)
    end
    [-> { loop { Bzip2.compress(data) } }, read].each do |work|
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      assert_raises(Timeout::Error) { Timeout.timeout(0.1) { work.call } }
      assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, :<, 3
    end
  end

  def test_works_after_being_interrupted
    data = noise(3_000_000)
    compressed = Bzip2.compress(data)
    stop = Class.new(StandardError)
    20.times do |i|
      reader = Bzip2::Reader.new(compressed)
      thread = Thread.new do
        begin
          reader.read(1)
          reader.read
        rescue stop
          :stopped
        end
      end
      thread.report_on_exception = false
      sleep 0.001 * i
      begin
        thread.raise(stop)
        thread.value
      rescue stop
        # Before it got going
      end
      # Whatever it was doing, the reader isn't left locked and gives valid data
      rest = reader.read.to_s
      assert data.end_with?(rest), "at #{i}"
      assert_predicate reader, :eof?
    end
  end

  def test_interrupted_writes_keep_everything_written_before
    stop = Class.new(StandardError)
    writer = Bzip2::Writer.new(level: 1)
    written = []
    thread = Thread.new do
      Thread.current.report_on_exception = false
      200_000.times do |i|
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
end
