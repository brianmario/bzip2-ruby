require_relative 'test_helper'

class RactorTest < Bzip2Test
  def ractor(script)
    skip "needs Ractor" unless defined?(Ractor)
    out, = run_ruby(<<-RUBY)
      require 'stringio'
      Warning[:experimental] = false
      value = lambda { |ractor| ractor.respond_to?(:value) ? ractor.value : ractor.take }
      #{script}
    RUBY
    out
  end

  def needs_support
    skip "needs Ruby 4.0" if RUBY_VERSION < "4"
  end

  def test_raises_before_ruby_4
    skip "supported" if RUBY_VERSION >= "4"
    assert_includes ractor(<<-'RUBY'), "UnsafeError"
      print value.(Ractor.new { begin; Bzip2.compress("a"); rescue => error; error.class.name; end })
    RUBY
  end

  def test_everything_works_in_several_at_once
    needs_support
    assert_includes ractor(<<-'RUBY'), "[:ok, :ok, :ok, :ok]"
      ractors = Array.new(4) do |i|
        Ractor.new(i) do |i|
          random = Random.new(i)
          40.times do
            data = Array.new(3000) { "#{random.rand(1000)}\n" }.join * (1 + random.rand(20))
            raise "one-shot" unless Bzip2.uncompress(Bzip2.compress(data, level: 1)) == data
            io = StringIO.new("".b)
            writer = Bzip2::Writer.new(io)
            data.each_line { |line| writer.write(line) }
            writer.puts "end"
            writer.close
            io.rewind
            reader = Bzip2::Reader.new(io)
            raise "lines" unless reader.each_line.to_a == data.lines + ["end\n"]
            GC.start if random.rand(5) == 0
          end
          begin
            Bzip2.uncompress("nonsense")
          rescue Bzip2::Error
            Bzip2::VERSION && :ok
          end
        end
      end
      print ractors.map(&value).inspect
    RUBY
  end

  # Any Ractor may run a finalizer
  def test_an_unclosed_writer_never_uses_its_io_from_another
    needs_support
    out = ractor(<<-'RUBY')
      class OwnIO
        def initialize; @ractor = Ractor.current; end
        def write(data)
          $stderr.write(Ractor.current == @ractor ? "[own]" : "[other]")
          data.bytesize
        end
      end
      ractors = Array.new(4) do
        Ractor.new do
          200.times { |i| Bzip2::Writer.new(OwnIO.new, 1).write("x" * 5000); GC.start if i % 20 == 0 }
        end
      end
      ractors.each(&value)
      GC.start
      STDERR.write("[done]")
    RUBY
    assert_includes out, "[done]"
    assert_includes out, "[own]"
    refute_includes out, "[other]"
    assert_includes out, "another Ractor"
  end

  def test_streams_stay_in_their_ractor
    needs_support
    assert_includes ractor(<<-'RUBY'), "both refused"
      streams = [Bzip2::Reader.new(Bzip2.compress("a")), Bzip2::Writer.new]
      print "both refused" if streams.all? { |stream| begin; Ractor.make_shareable(stream); false; rescue Ractor::Error; true; end }
    RUBY
  end
end
