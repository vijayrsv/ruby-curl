# coding: utf-8
lib = File.expand_path("../lib", __FILE__)
$LOAD_PATH.unshift(lib) unless $LOAD_PATH.include?(lib)
require "ruby-curl/version"

Gem::Specification.new do |spec|
  spec.name        = 'ruby-curl'
  spec.version     = Curl::VERSION 
  spec.summary     = %q{Ruby binding for libcurl's easy and multi interfaces.}
  spec.description = %q{True Ruby binding for cURL.}
  spec.authors     = ["Vijayakumar Ramachandran", "Shivam Singh"]
  spec.email       = ["vijayrepomailzbox@gmail.com", "singhshivam.172@gmail.com"]
  spec.homepage    = "https://github.com/vijayrsv/ruby-curl"
  spec.license     = "MIT"
  spec.required_ruby_version = ">= 3.3"

	# Prevent pushing this gem to RubyGems.org. To allow pushes either set the 'allowed_push_host'
  # to allow pushing to a single host or delete this section to allow pushing to any host.
  if spec.respond_to?(:metadata)
    spec.metadata["allowed_push_host"] = "https://rubygems.org"
    spec.metadata["changelog_uri"] = "https://github.com/vijayrsv/ruby-curl/blob/master/CHANGELOG.md"
  else
    raise "RubyGems 2.0 or newer is required to protect against " \
      "public gem pushes."
  end

  spec.files         = `git ls-files -z`.split("\x0").reject do |f|
    f.match(%r{^(test|spec|features|\.github)/})
  end
  spec.bindir        = "exe"
  spec.executables   = spec.files.grep(%r{^exe/}) { |f| File.basename(f) }
	spec.extensions    = %w[ext/extconf.rb]
  spec.require_paths = ["lib"]

  spec.add_development_dependency "rake", "~> 13.0"
  spec.add_development_dependency "minitest", ">= 5.0", "< 7"

  spec.add_dependency "stringio", "~> 3.0", ">= 3.0.8"

  spec.requirements << "libcurl, >= 7.28.0"
end
