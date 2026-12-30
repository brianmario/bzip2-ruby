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

  def test_other_threads_run_while_a_single_block_is_uncompressed
    Dir.mktmpdir do |dir|
      path = File.join(dir, "file")
      File.binwrite(path, bzip2(noise(790_000)))
      [Bzip2::Reader.new(File.binread(path)), Bzip2::Reader.open(path)].each do |reader|
        running = true
        count = 0
        counter = Thread.new { count += 1 while running }
        Thread.pass until count > 0
        before = count
        reader.getc
        found = count - before
        running = false
        counter.join
        reader.close
        assert_operator found, :>, 1000
      end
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

  # Mutex has a bug before Ruby 4.1 that leaves the second thread waiting
  def test_interrupting_a_waiting_thread_doesnt_block_the_next
    io = Class.new do
      attr_reader :waiting
      def initialize; @waiting = Queue.new; @go = Queue.new; end
      def write(data) @waiting << true; @go.pop; data.bytesize; end
      def go; @go << true; end
    end.new
    30.times do
      writer = Bzip2::Writer.new(io, level: 1)
      writer.write("data")
      # In the middle of the write of its io, with the other two waiting for it
      first = nil
      holder = Thread.new { writer.flush; first.raise(IOError, "stop") }
      io.waiting.pop
      first = Thread.new { writer.flush }
      first.report_on_exception = false
      Thread.pass until first.stop?
      second = Thread.new { writer.flush }
      Thread.pass until second.stop?
      io.go
      assert holder.join(5)
      assert second.join(5), "still waiting"
      begin
        assert first.join(5)
      rescue IOError => error
        assert_equal "stop", error.message
      end
    end
  end

  def test_works_in_signal_handlers
    writer = Bzip2::Writer.new
    result = nil
    signal = Signal.list.key?("USR1") ? "USR1" : "INT" # Windows has no USR1
    previous = trap(signal) do
      begin
        writer << "data"
        result = [Bzip2.uncompress(Bzip2.compress("a")), Bzip2.uncompress(writer.close)]
      rescue Exception => error
        result = error
      end
    end
    Process.kill(signal, Process.pid)
    100.times { result ? break : sleep(0.01) }
    assert_equal ["a", "data"], result
  ensure
    trap(signal, previous || "DEFAULT")
  end

  # Ruby 3.0 waited forever, and 3.1 and up raised a ThreadError
  def test_raises_if_another_fiber_of_the_thread_is_in_the_middle_of_it
    out, = run_ruby(<<-'RUBY')
      require 'stringio'
      Thread.new { sleep 20; print "hangs"; STDOUT.flush; exit! }
      io_class = Class.new do
        def initialize(data) @io = StringIO.new(data) end
        def read(length) Fiber.yield; @io.read(length) end
        def write(data) Fiber.yield; data.bytesize end
      end
      try = lambda { |&block| begin; block.call; rescue IOError => e; e.class; end }

      reader = Bzip2::Reader.new(io_class.new(Bzip2.compress("a\nb\n")))
      fiber = Fiber.new { reader.gets }
      fiber.resume
      results = [try.call { reader.gets }, try.call { reader.close }, Fiber.new { try.call { reader.read } }.resume]
      results << fiber.resume << reader.gets

      writer = Bzip2::Writer.new(io_class.new(""))
      fiber = Fiber.new { writer.write("a"); writer.flush; :flushed }
      fiber.resume
      results << try.call { writer.flush } << fiber.resume
      print results.inspect
    RUBY
    assert_includes out, '[IOError, IOError, IOError, "a\n", "b\n", IOError, :flushed]'
  end
end
