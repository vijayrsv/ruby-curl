[![Gem Version](https://badge.fury.io/rb/ruby-curl.svg)](https://badge.fury.io/rb/ruby-curl)


# Introduction

Ruby-curl aims to be a true libcurl binding for Ruby. Currently, ruby-curl offers full support for the HTTP protocol over libcurl’s easy interface, and can run several easy handles at once over the multi interface. Just like libcurl, when using ruby-curl you init your easy-session and get a handle, which you use as input to the following interface functions you use.



# Requirements

```
Ruby 2.7 or higher

Libcurl 7.28.0 or higher
```

Building the gem needs a C compiler, the libcurl headers and `curl-config` (on Debian and Ubuntu: `build-essential`, `ruby-dev` and `libcurl4-openssl-dev`).


# Installation

Bundler:
```
gem 'ruby-curl'
```

Manual:
```
gem install ruby-curl
```



# Usage:

```
require 'ruby-curl'

curl = Curl::Easy.new
curl.setopt(Curl::Opt::URL, "https://example.com")

res = curl.perform
# <!doctype html>...

res
# => 0 # CURLE_OK

curl.cleanup
```

Like libcurl, the calls answer with a result code instead of raising: `setopt` and `perform` return a `CURLcode` (`Curl::Error::OK` is 0), and `getinfo` returns the value together with one.

```
curl.getinfo(Curl::Info::RESPONSE_CODE)
# => [200, 0]

Curl::Easy.strerror(Curl::Error::OPERATION_TIMEDOUT)
# => "Timeout was reached"
```

A handle that is not cleaned up is closed when it is garbage collected. After `cleanup`, every call on it returns `Curl::Error::BAD_FUNCTION_ARGUMENT`.


## Callbacks

`WRITEFUNCTION`, `HEADERFUNCTION` and `READFUNCTION` take the name of a method of the handle, so the callbacks go into a subclass of `Curl::Easy` (or into singleton methods). The method is called the way libcurl calls a C callback: with the data as a `StringIO`, `size`, `nmemb`, and whatever was set as `WRITEDATA`, `HEADERDATA` or `READDATA`.

```
class Download < Curl::Easy
  def on_body(io, size, nmemb, body)
    body << io.read
    size * nmemb # any other count aborts the transfer
  end
end

curl = Download.new("https://example.com")
curl.setopt(Curl::Opt::WRITEFUNCTION, :on_body)
curl.setopt(Curl::Opt::WRITEDATA, body = +"")
curl.perform
```

A read callback writes at most `size * nmemb` bytes to the `StringIO` and returns how many it wrote; 0 ends the upload.

An exception raised in a callback aborts the transfer and comes out of `perform`.


## Multi

```
multi = Curl::Multi.new

handles = urls.map do |url|
  curl = Download.new(url)
  curl.setopt(Curl::Opt::WRITEFUNCTION, :on_body)
  curl.setopt(Curl::Opt::WRITEDATA, +"")
  multi.add_handle(curl)
  curl
end

multi.perform # returns once every transfer is done
# => 0 # CURLM_OK

while (message = multi.info_read)
  msg, curl, result, msgs_in_queue = message
  # msg is Curl::Msg::DONE, result the CURLcode of curl's transfer
  curl.getinfo(Curl::Info::RESPONSE_CODE) if result == Curl::Error::OK
end

handles.each do |curl|
  multi.remove_handle(curl)
  curl.cleanup
end

multi.cleanup
```

`perform` only tells how the multi handle itself fared. How each transfer went is in the messages that `info_read` hands out one at a time, as `[msg, easy, result, msgs_in_queue]`, until it returns `nil`. Removing a handle drops its message.


## Threads

`perform` lets other Ruby threads run while it waits for the network, and it can be interrupted (`Timeout`, `Thread#kill`, Ctrl-C).

While a transfer is running, its handle belongs to the thread that called `perform`: other threads get a `ThreadError` from it. A callback may call `setopt` and `getinfo` on its handle, but not `perform`, `cleanup` or `reset`, and it may not add handles to or remove them from the multi that is running it; those raise a `RuntimeError`.



# Development

```
rake test
```

builds the extension in `ext` and runs the tests against a small HTTP server of their own.
