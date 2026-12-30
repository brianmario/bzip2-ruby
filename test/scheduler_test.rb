require_relative 'test_helper'
require 'fiber'

# Fibers with a scheduler. Its hooks do as little as possible.
class SchedulerTest < Bzip2Test
  class Scheduler
    attr_reader :offloaded

    def initialize
      @ready = []
      @waiting = {} # Ruby relies on this to keep the fibers from being collected
      @offloaded = 0
      @threads = []
    end

    def close
      until @ready.empty? && @waiting.empty?
        ready, @ready = @ready, []
        ready.each { |fiber| fiber.resume if fiber.alive? }
        Thread.pass
      end
      @threads.each(&:join)
    end

    def pause
      @ready << Fiber.current
      Fiber.yield
    end

    def fiber(&block) Fiber.new(blocking: false, &block).tap(&:resume) end
    def kernel_sleep(duration = nil) pause end
    def io_wait(io, events, timeout = nil) pause; events end

    def fiber_interrupt(fiber, exception) fiber.raise(exception) end

    def block(blocker, timeout = nil)
      @waiting[Fiber.current] = true
      Fiber.yield
      true
    end

    def unblock(blocker, fiber)
      @waiting.delete(fiber)
      @ready << fiber
    end
  end

  # Other threads do the work
  class Offloading < Scheduler
    def blocking_operation_wait(work)
      @offloaded += 1
      @threads << thread = Thread.new { work.call }
      pause while thread.alive?
    end
  end

  # Interrupts the fiber, either before the work starts or once it's done
  class Interrupting < Offloading
    Stop = Class.new(StandardError)
    attr_accessor :times, :early

    def blocking_operation_wait(work)
      interrupt = offloaded < times
      if interrupt && early
        @offloaded += 1
      else
        super
      end
      raise Stop if interrupt
    end
  end

  def with_scheduler(scheduler)
    skip "needs Fiber.set_scheduler" unless Fiber.respond_to?(:set_scheduler)
    Thread.new do
      Thread.current.report_on_exception = false
      Fiber.set_scheduler(scheduler)
      yield
    end.join
    scheduler
  end

  def needs_offloading
    skip "needs Ruby 4.0" if RUBY_VERSION < "4"
  end

  # An IO that lets the other fibers run
  class Yielding
    def initialize(io) @io = io end
    def read(length) sleep 0; @io.read(length) end
    def write(data) sleep 0; @io.write(data) end
  end

  def test_fibers_can_share_a_reader_and_a_writer
    lines = Array.new(20_000) { |i| "line #{i}\n" }
    reader = Bzip2::Reader.new(Yielding.new(StringIO.new(bzip2(lines.join))))
    io = StringIO.new("".b)
    writer = Bzip2::Writer.new(Yielding.new(io), level: 1)
    seen = []
    [Scheduler, Offloading].each do |scheduler|
      with_scheduler(scheduler.new) do
        4.times do
          Fiber.schedule do
            while (line = reader.gets)
              seen << line
              writer.write(line)
              writer.flush if (seen.size % 2000).zero?
            end
          end
        end
      end
    end
    writer.close
    assert_equal lines.sort, seen.sort
    assert_equal lines.sort, Bzip2.uncompress(io.string).lines.sort
  end

  def test_other_fibers_run_meanwhile
    needs_offloading
    data = noise(3_000_000)
    count = 0
    result = nil
    scheduler = with_scheduler(Offloading.new) do
      Fiber.schedule { result = Bzip2.uncompress(Bzip2.compress(data)) }
      Fiber.schedule do
        until result
          count += 1
          sleep 0
        end
      end
    end
    assert_equal data, result
    assert_operator scheduler.offloaded, :>, 3
    assert_operator count, :>, 10
  end

  def test_compressing_on_several_threads
    needs_offloading
    data = noise(1_000_000)
    [nil, true, false].each do |early|
      scheduler = Interrupting.new
      scheduler.early = early
      scheduler.times = early.nil? ? 0 : 1
      result = nil
      io = StringIO.new("".b)
      with_scheduler(scheduler) do
        Fiber.schedule do
          writer = Bzip2::Writer.new(io, level: 1, threads: 3)
          begin
            writer.write(data)
            result = :written
          rescue Interrupting::Stop
            GC.start
            result = :stopped
          end
          writer.close
        end
      end
      assert_operator scheduler.offloaded, :>, 0
      assert_equal early.nil? ? :written : :stopped, result
      assert_equal data, Bzip2.uncompress(io.string) if early.nil?
    end
  end

  # A line that doesn't fit is compressed in two parts, with an interrupt in between
  def test_interrupted_writes_on_several_threads_are_all_or_nothing
    needs_offloading
    scheduler = Interrupting.new
    scheduler.early = true
    scheduler.times = 3
    writer = Bzip2::Writer.new(level: 1, threads: 2)
    written = []
    stopped = 0
    with_scheduler(scheduler) do
      Fiber.schedule do
        12_000.times do |i|
          line = "#{i} #{'z' * 41}\n"
          begin
            writer.write(line)
            written << line
          rescue Interrupting::Stop
            stopped += 1
          end
        end
      end
    end
    assert_equal 3, stopped
    assert_equal written, Bzip2.uncompress(writer.close).lines
  end

  def test_interrupted_fibers
    needs_offloading
    data = noise(2_000_000)
    compressed = Bzip2.compress(data)
    [true, false].each do |early|
      [1, 2, 3].each do |times|
        scheduler = Interrupting.new
        scheduler.early = early
        scheduler.times = times
        found = "".b
        with_scheduler(scheduler) do
          Fiber.schedule do
            reader = Bzip2::Reader.new(compressed)
            begin
              while (part = reader.read(100_000))
                found << part
              end
            rescue Interrupting::Stop
              GC.start
              retry
            end
          end
        end
        assert_operator scheduler.offloaded, :>=, times
        # What a read had collected is lost with it, but nothing else, and nothing is repeated
        assert_operator found.size, :>=, data.size - times * 100_000
        assert data.end_with?(found[-500_000..-1])

        scheduler = Interrupting.new
        scheduler.early = early
        scheduler.times = 1
        io = StringIO.new("".b)
        with_scheduler(scheduler) do
          Fiber.schedule do
            writer = Bzip2::Writer.new(io, level: 1)
            assert_raises(Interrupting::Stop) { writer.write(data) }
            GC.start
            if early
              # It never started, so it can go on
              writer.write(data)
              writer.close
            else
              assert_raises(Bzip2::Error) { writer.write(data) }
              writer.close
            end
          end
        end
        assert_equal data, Bzip2.uncompress(io.string) if early
      end
    end
  end
end
