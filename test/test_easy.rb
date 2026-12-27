require_relative 'helper'

class TestEasy < Minitest::Test
  include ThreadChecks

  OK = Curl::Error::OK
  BAD_ARGUMENT = Curl::Error::BAD_FUNCTION_ARGUMENT

  def setup
    @easy = Collector.new(SERVER.url('/hello'))
  end

  def teardown
    @easy.cleanup
  end

  def go(path)
    @easy.setopt(Curl::Opt::URL, SERVER.url(path))
    @easy.perform
  end

  def test_perform
    assert_equal OK, @easy.perform
    assert_equal 'hello world', @easy.body
    assert_match(%r{\AHTTP/1.1 200 OK\r\n}, @easy.headers)
  end

  def test_perform_reports_a_failed_transfer
    @easy.setopt(Curl::Opt::URL, 'nosuch://host/')
    assert_equal Curl::Error::UNSUPPORTED_PROTOCOL, @easy.perform
  end

  def test_a_body_that_takes_many_callbacks
    assert_equal OK, go('/big')
    assert_equal 1_000_000, @easy.body.bytesize
  end

  def test_getinfo
    @easy.perform
    assert_equal [200, OK], @easy.getinfo(Curl::Info::RESPONSE_CODE)
    assert_equal ['text/plain', OK], @easy.getinfo(Curl::Info::CONTENT_TYPE)
    assert_equal [SERVER.url('/hello'), OK], @easy.getinfo(Curl::Info::EFFECTIVE_URL)
    assert_kind_of Float, @easy.getinfo(Curl::Info::TOTAL_TIME).first
    assert_raises(TypeError) { @easy.getinfo(0) }
  end

  def test_getinfo_gives_nil_for_a_string_libcurl_does_not_have
    assert_equal OK, go('/untyped')
    assert_equal [nil, OK], @easy.getinfo(Curl::Info::CONTENT_TYPE)
    assert_equal [nil, OK], @easy.getinfo(Curl::Info::REDIRECT_URL)
  end

  def test_redirects
    assert_equal OK, go('/redirect')
    assert_equal [SERVER.url('/hello'), OK], @easy.getinfo(Curl::Info::REDIRECT_URL)

    @easy.setopt(Curl::Opt::FOLLOWLOCATION, 1)
    assert_equal OK, @easy.perform
    assert_equal 'hello world', @easy.body
    assert_equal [1, OK], @easy.getinfo(Curl::Info::REDIRECT_COUNT)
  end

  def test_reset_leaves_the_handle_usable
    @easy.setopt(Curl::Opt::HTTPHEADER, ['X-Before-Reset: 1'])
    @easy.perform
    @easy.body.clear

    assert_nil @easy.reset
    assert_equal OK, @easy.setopt(Curl::Opt::URL, SERVER.url('/headers'))
    @easy.collect
    assert_equal OK, @easy.perform
    assert_match(/^Host: /, @easy.body)
    refute_match(/X-Before-Reset/, @easy.body)
  end

  def test_a_list_option_can_be_set_again
    200.times do |round|
      assert_equal OK, @easy.setopt(Curl::Opt::HTTPHEADER, ["X-Round: #{round}", "X-Padding: #{'p' * 64}"])
    end
    assert_equal OK, go('/headers')
    assert_match(/^X-Round: 199\r$/, @easy.body)
    refute_match(/^X-Round: 198\r$/, @easy.body)
  end

  def test_a_list_option_is_emptied_by_an_empty_array
    @easy.setopt(Curl::Opt::HTTPHEADER, ['X-Gone: 1'])
    assert_equal OK, @easy.setopt(Curl::Opt::HTTPHEADER, [])
    assert_equal OK, go('/headers')
    refute_match(/X-Gone/, @easy.body)
  end

  def test_a_bad_list_leaves_the_old_one_in_place
    @easy.setopt(Curl::Opt::HTTPHEADER, ['X-Kept: yes'])
    assert_raises(TypeError) { @easy.setopt(Curl::Opt::HTTPHEADER, 'X-Kept: no') }
    assert_raises(TypeError) { @easy.setopt(Curl::Opt::HTTPHEADER, ['X-Kept: no', 1]) }
    assert_equal OK, go('/headers')
    assert_match(/^X-Kept: yes\r$/, @easy.body)
  end

  def test_setopt
    assert_equal OK, @easy.setopt(Curl::Opt::MAXCONNECTS, 2)
    assert_equal OK, @easy.setopt(Curl::Opt::USERAGENT, 'ruby-curl test')
    assert_equal OK, @easy.setopt(Curl::Opt::USERAGENT, nil)
    assert_raises(TypeError) { @easy.setopt(Curl::Opt::PRIVATE, 1) }
    assert_raises(TypeError) { @easy.setopt(Curl::Opt::TIMEOUT, 'soon') }
    assert_equal OK, @easy.perform
  end

  def test_setopt_takes_every_option_there_is_a_constant_for
    easy = Curl::Easy.new
    rejected = (Curl::Opt.constants - [:PRIVATE]).select do |name|
      easy.setopt(Curl::Opt.const_get(name), 0)
      false
    rescue TypeError => e # a 0 is the wrong type for many of them, which is fine
      e.message == 'Unsupported option.'
    end
    assert_empty rejected
  ensure
    easy.cleanup
  end

  def test_an_exception_in_a_callback_comes_out_of_perform
    @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { raise ArgumentError, 'boom' })
    error = assert_raises(ArgumentError) { @easy.perform }
    assert_equal 'boom', error.message

    # and the handle is none the worse for it
    @easy.setopt(Curl::Opt::WRITEDATA, nil)
    @easy.body.clear
    assert_equal OK, @easy.perform
    assert_equal 'hello world', @easy.body
  end

  def test_a_throw_in_a_callback_comes_out_of_perform
    @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { throw :enough, 42 })
    assert_equal 42, catch(:enough) { @easy.perform }
  end

  def test_a_callback_has_to_return_a_count
    @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { nil })
    assert_raises(TypeError) { @easy.perform }

    @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { 0 })
    assert_equal Curl::Error::WRITE_ERROR, @easy.perform

    # libcurl's "pause" is no count either: nothing could ever unpause the transfer
    @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { 0x10000001 })
    assert_equal Curl::Error::WRITE_ERROR, Timeout.timeout(5) { @easy.perform }
  end

  def test_an_upload_without_a_read_callback_is_empty
    keyboard = $stdin.dup
    ours, theirs = IO.pipe
    $stdin.reopen(ours) # libcurl's own default would wait for this pipe, and nothing could interrupt it

    @easy.setopt(Curl::Opt::URL, SERVER.url('/echo'))
    @easy.setopt(Curl::Opt::UPLOAD, 1)
    assert_equal OK, @easy.perform
    assert_equal '', @easy.body
  ensure
    $stdin.reopen(keyboard)
    [keyboard, ours, theirs].each(&:close)
  end

  def test_reset_lets_go_of_a_resolve_list_nobody_has_used
    @easy.setopt(Curl::Opt::RESOLVE, %w[a.invalid:80:127.0.0.1 b.invalid:80:127.0.0.1 c.invalid:80:127.0.0.1])
    @easy.reset
    @easy.collect
    @easy.setopt(Curl::Opt::URL, SERVER.url('/hello'))
    assert_equal OK, @easy.perform
    assert_equal 'hello world', @easy.body
  end

  # #to_int and #to_str are Ruby code, and Ruby code can do anything to the handle
  def test_a_value_may_clean_the_handle_up_while_it_is_converted
    closed = Curl::Error::BAD_FUNCTION_ARGUMENT
    {
      Curl::Opt::TIMEOUT => :to_int, Curl::Opt::MAXCONNECTS => :to_int, Curl::Opt::MAX_RECV_SPEED_LARGE => :to_int,
      Curl::Opt::URL => :to_str, Curl::Opt::USERAGENT => :to_str, Curl::Opt::POSTFIELDS => :to_str,
      Curl::Opt::WRITEFUNCTION => :to_str
    }.each do |option, conversion|
      easy = Collector.new(SERVER.url('/hello'))
      sly = Object.new
      sly.define_singleton_method(conversion) do
        easy.cleanup
        conversion == :to_int ? 5 : 'on_body'
      end
      assert_equal closed, easy.setopt(option, sly), option.to_s
    end

    easy = Collector.new(SERVER.url('/hello'))
    sly = Object.new
    sly.define_singleton_method(:to_str) { easy.cleanup; 'X-Sly: 1' }
    assert_equal closed, easy.setopt(Curl::Opt::HTTPHEADER, ['X-Plain: 1', sly])
  end

  def test_a_value_cannot_let_another_thread_in_while_it_is_converted
    easy = @easy
    easy.setopt(Curl::Opt::URL, SERVER.url('/slow/500'))
    performer = nil
    busy = -> { wait_until_busy { easy.getinfo(Curl::Info::RESPONSE_CODE) } }
    slow = Object.new
    slow.define_singleton_method(:to_int) do
      performer = Thread.new { easy.perform }
      busy.call
      5
    end
    assert_raises(ThreadError) { easy.setopt(Curl::Opt::TIMEOUT, slow) }
    assert_equal OK, performer.value
  end

  def test_a_callback_can_ask_the_handle_but_not_end_its_transfer
    codes = []
    @easy.setopt(Curl::Opt::WRITEDATA, lambda { |chunk|
      codes << @easy.getinfo(Curl::Info::RESPONSE_CODE)
      chunk.bytesize
    })
    assert_equal OK, @easy.perform
    assert_equal [[200, OK]], codes

    %i[perform cleanup reset].each do |call|
      @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { @easy.public_send(call) })
      assert_raises(RuntimeError, call.to_s) { @easy.perform }
    end
  end

  # libcurl goes on using the body, the lists and the callbacks it was given
  # until the transfer is over, so none of them may be swapped in the middle of it.
  def test_a_callback_cannot_change_the_options_of_its_transfer
    changes = [
      -> { @easy.setopt(Curl::Opt::POSTFIELDS, 'another body') },
      -> { @easy.setopt(Curl::Opt::HTTPHEADER, ['X-Another: 1']) },
      -> { @easy.setopt(Curl::Opt::WRITEFUNCTION, nil) },
      -> { @easy.setopt(Curl::Opt::TIMEOUT, 1) }
    ]
    changes.each_with_index do |change, i|
      @easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { change.call })
      assert_raises(RuntimeError, i.to_s) { @easy.perform }
    end

    @easy.setopt(Curl::Opt::WRITEDATA, nil)
    @easy.body.clear
    assert_equal OK, @easy.perform
    assert_equal 'hello world', @easy.body
  end

  def test_a_handle_is_initialized_once
    assert_raises(RuntimeError) { @easy.send(:initialize, SERVER.url('/empty')) }
    assert_equal OK, @easy.perform
    assert_equal 'hello world', @easy.body
  end

  def test_a_callback_can_run_another_handle
    other = Collector.new(SERVER.url('/hello'))
    @easy.setopt(Curl::Opt::WRITEDATA, lambda { |chunk|
      other.perform
      chunk.bytesize
    })
    assert_equal OK, @easy.perform
    assert_equal 'hello world', other.body
  ensure
    other.cleanup
  end

  def test_a_cleaned_up_handle_answers_with_an_error_code
    2.times { assert_nil @easy.cleanup }
    assert_equal BAD_ARGUMENT, @easy.perform
    assert_equal BAD_ARGUMENT, @easy.setopt(Curl::Opt::URL, SERVER.url('/hello'))
    assert_equal [nil, BAD_ARGUMENT], @easy.getinfo(Curl::Info::RESPONSE_CODE)
    assert_nil @easy.reset
  end

  def test_handles_nobody_cleans_up_are_left_to_the_gc
    20.times { assert_equal OK, Collector.new(SERVER.url('/hello')).perform }
    GC.start
    assert_equal BAD_ARGUMENT, Curl::Easy.allocate.perform
  end

  def test_postfields_are_copied
    @easy.setopt(Curl::Opt::POSTFIELDS, "name=#{'v' * 5000}")
    GC.start
    Array.new(1000) { 'z' * 5005 }
    assert_equal OK, go('/echo')
    assert_equal "name=#{'v' * 5000}", @easy.body
  end

  def test_postfields_can_hold_any_byte
    @easy.setopt(Curl::Opt::POSTFIELDS, "nul \0 and high \xFF".b)
    assert_equal OK, go('/echo')
    assert_equal "nul \0 and high \xFF".b, @easy.body

    @easy.body.clear
    @easy.setopt(Curl::Opt::POSTFIELDS, '')
    assert_equal OK, @easy.perform
    assert_equal '', @easy.body

    assert_equal OK, @easy.setopt(Curl::Opt::POSTFIELDS, nil)
  end

  def test_upload_through_the_read_callback
    payload = 'u' * 100_000
    @easy.setopt(Curl::Opt::UPLOAD, 1)
    @easy.setopt(Curl::Opt::INFILESIZE, payload.bytesize)
    @easy.setopt(Curl::Opt::READFUNCTION, :on_read)
    @easy.setopt(Curl::Opt::READDATA, StringIO.new(payload))
    assert_equal OK, go('/echo')
    assert_equal payload, @easy.body
  end

  def test_a_read_callback_cannot_overrun_libcurls_buffer
    def @easy.on_read(io, size, nmemb, _data)
      io.write('o' * (size * nmemb + 1))
    end
    @easy.setopt(Curl::Opt::UPLOAD, 1)
    @easy.setopt(Curl::Opt::INFILESIZE, 10)
    @easy.setopt(Curl::Opt::READFUNCTION, :on_read)
    assert_raises(RangeError) { go('/echo') }
  end

  def test_a_read_callback_cannot_claim_more_than_it_wrote
    def @easy.on_read(_io, _size, _nmemb, _data)
      10
    end
    @easy.setopt(Curl::Opt::UPLOAD, 1)
    @easy.setopt(Curl::Opt::INFILESIZE, 10)
    @easy.setopt(Curl::Opt::READFUNCTION, :on_read)
    assert_raises(RangeError) { go('/echo') }
  end

  def test_data_without_a_function_is_no_file_pointer_for_libcurl
    easy = Curl::Easy.new(SERVER.url('/empty'))
    easy.setopt(Curl::Opt::WRITEDATA, Object.new)
    easy.setopt(Curl::Opt::HEADERDATA, Object.new)
    easy.setopt(Curl::Opt::READDATA, Object.new)
    assert_equal OK, easy.perform
  ensure
    easy.cleanup
  end

  def test_headers_go_to_the_write_function_when_only_headerdata_is_set
    easy = Curl::Easy.new(SERVER.url('/hello'))
    def easy.on_write(io, size, nmemb, into)
      into << io.read
      size * nmemb
    end
    easy.setopt(Curl::Opt::WRITEFUNCTION, :on_write)
    easy.setopt(Curl::Opt::WRITEDATA, body = [])
    easy.setopt(Curl::Opt::HEADERDATA, headers = [])
    assert_equal OK, easy.perform
    assert_equal ['hello world'], body
    assert_equal "HTTP/1.1 200 OK\r\n", headers.first
  ensure
    easy.cleanup
  end

  def test_a_function_can_be_taken_away_again
    @easy.setopt(Curl::Opt::HEADERFUNCTION, nil)
    assert_equal OK, @easy.perform
    assert_equal '', @easy.headers
    assert_equal 'hello world', @easy.body
  end

  def test_other_threads_run_during_perform
    ticks = ticks_during { assert_equal OK, go('/slow/500') }
    assert_operator ticks, :>, 1
  end

  def test_perform_can_be_interrupted
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    assert_raises(Timeout::Error) { Timeout.timeout(0.2) { go('/stall') } }
    assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, :<, 2

    assert_equal OK, go('/hello')
    assert_equal 'hello world', @easy.body
  end

  def test_a_busy_handle_is_off_limits_to_other_threads
    performer = Thread.new { go('/slow/500') }
    wait_until_busy { @easy.getinfo(Curl::Info::RESPONSE_CODE) }
    assert_raises(ThreadError) { @easy.getinfo(Curl::Info::RESPONSE_CODE) }
    assert_raises(ThreadError) { @easy.setopt(Curl::Opt::TIMEOUT, 1) }
    assert_raises(ThreadError) { @easy.cleanup }
    assert_equal OK, performer.value
    assert_equal 'slow', @easy.body
  end

  def test_callbacks_work_without_the_caller_requiring_stringio
    script = <<~RUBY
      require 'curl'
      easy = Curl::Easy.new(ARGV[0])
      def easy.on_body(io, size, nmemb, _data)
        print io.read
        size * nmemb
      end
      easy.setopt(Curl::Opt::WRITEFUNCTION, :on_body)
      exit easy.perform
    RUBY
    ext = File.expand_path('../ext', __dir__)
    output = IO.popen([RbConfig.ruby, '-I', ext, '-e', script, SERVER.url('/hello')], &:read)
    assert_equal 'hello world', output
    assert_predicate $?, :success?
  end

  def test_strerror
    assert_equal 'No error', Curl::Easy.strerror(OK)
    assert_kind_of String, Curl::LIBCURL_VERSION
  end
end
