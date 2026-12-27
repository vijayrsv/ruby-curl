[![Gem Version](https://badge.fury.io/rb/ruby-curl.svg)](https://badge.fury.io/rb/ruby-curl)


# Introduction

Ruby-curl aims to be a true libcurl binding for Ruby. Currently, ruby-curl offers full support for the HTTP protocol over libcurl’s easy interface, and can run several easy handles at once over the multi interface. Just like libcurl, when using ruby-curl you init your easy-session and get a handle, which you use as input to the following interface functions you use.



# Requirements

```
Ruby 3.3 or higher

Libcurl 7.28.0 or higher
```

Building the gem needs a C compiler, the libcurl headers and `curl-config` (on Debian and Ubuntu: `build-essential`, `ruby-dev` and `libcurl4-openssl-dev`; on macOS: the Command Line Tools, `xcode-select --install`).


# Installation

Bundler:
```
gem 'ruby-curl'
```

Manual:
```
gem install ruby-curl
```

Version 3 changes what a number of calls do; [CHANGELOG.md](CHANGELOG.md) lists them for those coming from 2.0.0.

The `curb` gem defines the same `Curl` module and is loaded under the same name, `curl`. With both gems in one application, `require 'ruby-curl'` ends up with curb's code, so an application can use one of the two, not both.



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

A handle that is not cleaned up is closed when it is garbage collected. Until then it keeps its connections and file descriptors open, and the garbage collector does not know how many of those there are, so call `cleanup` on handles that are done with. After `cleanup`, every call on a handle returns `Curl::Error::BAD_FUNCTION_ARGUMENT`.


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

A read callback writes at most `size * nmemb` bytes to the `StringIO` and returns how many it wrote; 0 ends the upload. Without a `READFUNCTION` an upload is empty: unlike the `curl` tool, the binding never reads the standard input of the process.

An exception raised in a callback aborts the transfer and comes out of `perform`. In a multi, the transfers that have a callback due in the same step are aborted with it (their result is `Curl::Error::WRITE_ERROR` or `Curl::Error::ABORTED_BY_CALLBACK`); the others are where they were and go on with the next `perform`.

A callback has to return: libcurl is in the middle of a call for as long as it runs. If it hands control to another fiber that never comes back (an `Enumerator` that is read with `next` and then dropped half way, say), the handle can't be used or closed any more, and its connection stays open until the process ends.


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

`perform` lets other Ruby threads run while it waits for the network, and it can be interrupted (`Timeout`, `Thread#kill`, Ctrl-C). With a libcurl older than 7.87.0, a transfer that is ended while a host name is still being looked up waits for that lookup, and the other threads wait with it.

While a transfer is running, its handle belongs to the thread that called `perform`: other threads get a `ThreadError` from it. A callback may call `getinfo` on its handle and `info_read` on the multi that is running it. Everything else raises a `RuntimeError` there: `setopt`, `perform`, `cleanup`, `reset`, and adding handles to or removing them from that multi.

Options are set before a transfer and stay as they are until it is over, because libcurl keeps using the body, the lists and the callbacks it was given. A `Multi#perform` that an exception cut short (a `Timeout`, say) leaves its transfers half done for the next `perform` to go on with; until then `setopt` and `reset` raise a `RuntimeError` on those handles. `remove_handle` ends a handle's transfer and makes it changeable again.



# Development

```
rake test
```

builds the extension in `ext` and runs the tests against a small HTTP server of their own.
