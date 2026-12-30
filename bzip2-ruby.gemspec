require './lib/bzip2/version'

Gem::Specification.new do |s|
  s.name     = 'bzip2-ruby'
  s.version  = Bzip2::VERSION
  s.authors  = ['Guy Decoux', 'Brian Lopez']
  s.email    = ['seniorlopez@gmail.com']
  s.license  = 'Ruby'
  s.homepage = 'https://github.com/brianmario/bzip2-ruby'
  s.summary  = 'Ruby C bindings to libbzip2.'
  s.metadata = {
    'source_code_uri' => 'https://github.com/brianmario/bzip2-ruby',
    'bug_tracker_uri' => 'https://github.com/brianmario/bzip2-ruby/issues',
    'documentation_uri' => 'https://www.rubydoc.info/gems/bzip2-ruby',
    'changelog_uri' => 'https://github.com/brianmario/bzip2-ruby/blob/master/CHANGELOG.md',
    'rubygems_mfa_required' => 'true',
    'msys2_mingw_dependencies' => 'bzip2' # RubyInstaller installs it on Windows
  }

  s.required_ruby_version = '>= 2.6.0'
  s.extensions    = ['ext/bzip2/extconf.rb']
  s.files         = `git ls-files -- *.md .yardopts ext lib`.split("\n")
  s.require_paths = ['lib']
  s.extra_rdoc_files = `git ls-files -- *.md`.split("\n")
  s.rdoc_options  = ['--markup', 'markdown', '--main', 'README.md']

  # tests
  s.add_development_dependency 'csv'
  s.add_development_dependency 'rake'
  s.add_development_dependency 'rake-compiler', '~> 1.2'
  s.add_development_dependency 'minitest', '>= 5'
end
