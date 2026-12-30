# encoding: UTF-8
require 'rspec'
require 'bzip2'
require 'open3'
require 'stringio'
require 'tempfile'

RSpec.configure do |config|
  config.expect_with(:rspec) { |c| c.syntax = [:should, :expect] }
end

module SpecHelpers
  # Runs the bzip2 command, so that the tests don't only compare us with ourselves
  def bzip2(input, *options)
    out, status = Open3.capture2('bzip2', '-c', *options, stdin_data: input, binmode: true)
    raise "bzip2 failed: #{status}" unless status.success?
    out
  end

  # Incompressible, but the same each time
  def noise(size, seed = 1)
    Random.new(seed).bytes(size)
  end

  def run_ruby(script, *args)
    lib = File.expand_path('../../lib', __FILE__)
    paths = $LOAD_PATH.select { |path| File.directory?(File.join(path, 'bzip2')) }
    includes = (paths + [lib]).flat_map { |path| ['-I', path] }
    Open3.capture2e(RbConfig.ruby, *includes, '-rbzip2', '-e', script, *args)
  end
end

RSpec.configure { |config| config.include SpecHelpers }
