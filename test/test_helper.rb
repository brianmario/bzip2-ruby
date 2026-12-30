require 'minitest/autorun'
require 'bzip2'
require 'open3'
require 'stringio'
require 'tmpdir'

class Bzip2Test < Minitest::Test
  # Runs the bzip2 command, so that the tests don't only compare us with ourselves
  def bzip2(input, *options)
    out, status = Open3.capture2('bzip2', '-c', *options, stdin_data: input, binmode: true)
    assert_predicate status, :success?
    out
  end

  # Incompressible, but the same each time
  def noise(size, seed = 1)
    Random.new(seed).bytes(size)
  end

  # Runs a script in its own process. Returns everything it printed, and its status.
  def run_ruby(script, *args)
    includes = $LOAD_PATH.select { |path| File.exist?(File.join(path, 'bzip2')) }.flat_map { |path| ['-I', path] }
    Open3.capture2e(RbConfig.ruby, *includes, '-rbzip2', '-e', script, *args)
  end
end
