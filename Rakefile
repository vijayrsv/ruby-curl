require 'rake/clean'
require 'rake/testtask'
require 'rbconfig'

EXTENSION = "ext/curl.#{RbConfig::CONFIG['DLEXT']}"

file 'ext/Makefile' => 'ext/extconf.rb' do
  Dir.chdir('ext') { ruby 'extconf.rb' }
end

file EXTENSION => ['ext/Makefile', *FileList['ext/*.{c,h}']] do
  sh 'make', '-C', 'ext'
end

desc 'Build the extension'
task compile: EXTENSION

Rake::TestTask.new(:test) do |t|
  t.libs << 'ext' << 'test'
  t.test_files = FileList['test/test_*.rb']
end
task test: :compile

CLEAN.include('ext/*.o', 'ext/Makefile', 'ext/mkmf.log', EXTENSION)

task default: :test
