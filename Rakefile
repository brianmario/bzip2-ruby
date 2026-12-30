require 'bundler/gem_tasks'
require 'rake/extensiontask'
require 'rspec/core/rake_task'

Rake::ExtensionTask.new('bzip2') do |ext|
  ext.lib_dir = File.join('lib', 'bzip2')
end

RSpec::Core::RakeTask.new(:spec)
task :spec => :compile
task :default => :spec
