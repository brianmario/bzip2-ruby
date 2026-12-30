require 'bundler/gem_tasks'
require 'rake/extensiontask'
require 'rake/testtask'

Rake::ExtensionTask.new('bzip2') do |ext|
  ext.lib_dir = File.join('lib', 'bzip2')
end

Rake::TestTask.new(test: :compile) do |t|
  t.test_files = FileList['test/**/*_test.rb']
  t.warning = false
end

task default: :test
