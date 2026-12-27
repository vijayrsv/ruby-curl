# Changelog

## 3.0.0 (2026-12-27)

Changes since 2.0.0. The classes, methods and arguments are the same; what a number of calls do in the cases below is not, which is why this is a major version.

### Requirements

- Ruby 3.3 or higher (2.0.0 asked for 2.7).
- libcurl 7.28.0 or higher, as before.
- Builds with GCC 14 and newer. 2.0.0 did not compile there, which is what `gem install` ran into on Ubuntu 26.04.

### Changed

Threads

- `perform` lets other Ruby threads run while it waits for the network. In 2.0.0 every thread of the process stood still until the transfer was over.
- `perform` can be interrupted: `Timeout`, `Thread#kill` and signals take effect at once instead of after the transfer.
- While a transfer is running, its handle belongs to the thread that called `perform`. Other threads get a `ThreadError` from it.
- A callback may call `getinfo` on its handle and `info_read` on the multi that is running it. `setopt`, `perform`, `cleanup`, `reset`, `add_handle` and `remove_handle` raise a `RuntimeError` there.
- `setopt` and `reset` raise a `RuntimeError` on a handle whose transfer a `Multi#perform` began and did not finish (a `perform` that an exception cut short). `remove_handle` ends the transfer and makes the handle changeable again.

Callbacks

- An exception raised in a callback aborts the transfer and comes out of `perform`. The handle can be used again afterwards.
- A callback has to return an Integer. Anything else raises a `TypeError` out of `perform`; 2.0.0 took it for some number.
- A read callback that returns more bytes than it wrote, or more than libcurl has room for, raises a `RangeError`.
- A callback that returns libcurl's "pause" value fails the transfer. There is no call to unpause one.
- With `HEADERDATA` set and no `HEADERFUNCTION`, the write method gets the headers together with the `HEADERDATA` object.
- An upload without a `READFUNCTION` is empty. 2.0.0 left libcurl to read the standard input of the process.
- The caller no longer has to `require 'stringio'`.

Results

- `Multi#perform` returns libcurl's result code. 2.0.0 always returned 0.
- After `cleanup`, every call on a handle returns `Curl::Error::BAD_FUNCTION_ARGUMENT` (for `getinfo`: `[nil, Curl::Error::BAD_FUNCTION_ARGUMENT]`).
- `getinfo` gives `nil` for a string libcurl has no value for, such as the content type of a response without one. 2.0.0 raised an `ArgumentError`.
- `Multi#remove_handle` answers for a handle the multi does not hold without asking libcurl: `CURLM_OK` for a handle that is attached nowhere, `CURLM_BAD_EASY_HANDLE` for one that is attached to another multi.
- `add_handle` and `remove_handle` raise a `TypeError` for anything but a `Curl::Easy`.
- `Curl::Easy.strerror` and `Curl::Multi.strerror` raise a `RangeError` for a number that does not fit an `int`.
- Calling `initialize` on a handle a second time raises a `RuntimeError`.

Options

- `POSTFIELDS` is copied when it is set, with its length. A body may contain NUL bytes, and changing the String afterwards does not change what is sent.
- On libcurl 7.87.0 and newer, handles start with `CURLOPT_QUICK_EXIT` on, so that ending a transfer while a host name is still being looked up does not hold up the other threads. `setopt(Curl::Opt::QUICK_EXIT, 0)` turns it off.

Lifetime

- A handle that is not cleaned up is closed when it is garbage collected. In 2.0.0 its libcurl session was never closed.
- A multi keeps the handles that are attached to it alive.
- `Multi#cleanup` takes its handles off first. They can be used on their own, or with another multi, afterwards.

### Added

- `Curl::Multi#info_read` (`curl_multi_info_read`) and `Curl::Msg::DONE`, to learn how each transfer of a multi ended.
- `Curl::Opt::TLSAUTH_USERNAME` and `Curl::Opt::QUICK_EXIT`.
- `setopt` accepts `Curl::Opt::TRANSFERTEXT`, which 2.0.0 had the constant for and rejected.
- A test suite (`rake test`) and CI on Linux (x86_64 and arm64) and macOS.
- README sections on callbacks, the multi interface and threads.

### Fixed

- The build with GCC 14 and newer.
- Setting `HTTPHEADER`, `HTTP200ALIASES`, `RESOLVE` or `PROXYHEADER` a second time used memory that had just been freed.
- A read callback could write past the end of libcurl's buffer.
- Using a handle after `cleanup` used freed memory.
- `reset` threw the libcurl session away: every call after it failed with `BAD_FUNCTION_ARGUMENT`.
- `reset` after `setopt(Curl::Opt::RESOLVE, ...)` crashed the next `perform`.
- libcurl was left with a pointer into the String passed as `POSTFIELDS`, which Ruby may have freed or changed by the time of `perform`.
- `WRITEDATA`, `HEADERDATA` or `READDATA` set without the matching function was handed to libcurl as a file: `perform` crashed for `HEADERDATA` and `READDATA`, and failed with a write error for `WRITEDATA`.
- An easy handle attached to a multi could be garbage collected in the middle of its transfer.
- `Multi#cleanup`, or the garbage collection of a multi, with finished handles still attached left those handles pointing at freed memory (libcurl 8.2 to 8.9).
- A value whose `to_int` or `to_str` cleaned the handle up, or started a transfer on it, got past the checks of `setopt`.
- `setopt` leaked the name of a callback each time one was set again.
- `Curl::Opt::TLSAUTH_USERNAME` was missing although `setopt` handled the option.
