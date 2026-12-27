require_relative 'helper'

class TestMulti < Minitest::Test
  OK = 0

  def setup
    @multi = Curl::Multi.new
  end

  def teardown
    @multi.cleanup
  end

  def attach(path = '/hello')
    easy = Collector.new(SERVER.url(path))
    assert_equal OK, @multi.add_handle(easy)
    easy
  end

  def attach_without_keeping(count, bodies)
    count.times do
      attach.setopt(Curl::Opt::WRITEDATA, lambda { |chunk|
        bodies << chunk
        chunk.bytesize
      })
    end
  end

  def test_perform_runs_every_transfer
    handles = Array.new(5) { attach }
    assert_equal OK, @multi.perform
    handles.each do |easy|
      assert_equal 'hello world', easy.body
      assert_equal [200, OK], easy.getinfo(Curl::Info::RESPONSE_CODE)
      assert_equal OK, @multi.remove_handle(easy)
      easy.cleanup
    end
  end

  def test_perform_with_nothing_attached
    assert_equal OK, @multi.perform
    assert_nil @multi.info_read
  end

  def test_info_read_tells_how_each_transfer_went
    good = Array.new(3) { attach }
    bad = attach
    bad.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { 0 })
    assert_nil @multi.info_read

    assert_equal OK, @multi.perform
    results = {}
    left = []
    while (message = @multi.info_read)
      msg, easy, result, msgs_in_queue = message
      assert_equal Curl::Msg::DONE, msg
      results[easy] = result
      left << msgs_in_queue
    end

    assert_equal [3, 2, 1, 0], left
    assert_equal 4, results.size
    good.each { |easy| assert_equal Curl::Error::OK, results.fetch(easy) }
    assert_equal Curl::Error::WRITE_ERROR, results.fetch(bad)
    assert_nil @multi.info_read
  end

  def test_info_read_knows_a_handle_that_was_reset
    easy = attach
    assert_equal OK, @multi.perform
    assert_same easy, @multi.info_read[1]

    assert_equal OK, @multi.remove_handle(easy)
    easy.reset
    easy.setopt(Curl::Opt::URL, SERVER.url('/hello'))
    easy.collect
    assert_equal OK, @multi.add_handle(easy)
    assert_equal OK, @multi.perform
    assert_equal [Curl::Msg::DONE, easy, Curl::Error::OK, 0], @multi.info_read
  end

  def test_info_read_has_nothing_for_a_handle_that_is_gone
    removed = attach
    cleaned = attach
    assert_equal OK, @multi.perform
    assert_equal OK, @multi.remove_handle(removed)
    cleaned.cleanup
    assert_nil @multi.info_read

    attach
    assert_equal OK, @multi.perform
    @multi.cleanup
    assert_nil @multi.info_read
  end

  def test_attached_handles_are_kept_alive
    bodies = []
    attach_without_keeping(5, bodies)
    GC.start
    assert_equal OK, @multi.perform
    assert_equal ['hello world'] * 5, bodies
  end

  def test_a_handle_is_attached_to_one_multi_at_a_time
    easy = attach
    refute_equal OK, @multi.add_handle(easy)
    assert_equal Curl::Error::FAILED_INIT, easy.perform

    assert_equal OK, @multi.remove_handle(easy)
    assert_equal OK, @multi.remove_handle(easy)
    assert_equal OK, easy.perform
    assert_equal 'hello world', easy.body
  ensure
    easy.cleanup
  end

  def test_only_easy_handles_can_be_attached
    assert_raises(TypeError) { @multi.add_handle(Object.new) }
    assert_raises(TypeError) { @multi.add_handle(nil) }
    assert_raises(TypeError) { @multi.remove_handle(@multi) }
  end

  def test_an_exception_in_a_callback_comes_out_of_perform
    attach('/slow/100')
    attach.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { raise ArgumentError, 'boom' })
    error = assert_raises(ArgumentError) { @multi.perform }
    assert_equal 'boom', error.message

    assert_equal OK, @multi.perform
  end

  def test_the_set_of_handles_cannot_change_from_a_callback
    easy = attach
    %i[remove_handle add_handle].each do |call|
      easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { @multi.public_send(call, easy) })
      assert_raises(RuntimeError, call.to_s) { @multi.perform }
      assert_equal OK, @multi.remove_handle(easy)
      assert_equal OK, @multi.add_handle(easy)
    end
    %i[perform cleanup].each do |call|
      easy.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { @multi.public_send(call) })
      assert_raises(RuntimeError, call.to_s) { @multi.perform }
      assert_equal OK, @multi.remove_handle(easy)
      assert_equal OK, @multi.add_handle(easy)
    end
  end

  def test_a_handle_stays_as_it_is_until_its_transfer_is_over
    easy = attach('/stall')
    assert_raises(Timeout::Error) { Timeout.timeout(0.2) { @multi.perform } }

    # the transfer is still there, for the next perform to go on with
    assert_raises(RuntimeError) { easy.setopt(Curl::Opt::POSTFIELDS, 'another body') }
    assert_raises(RuntimeError) { easy.reset }
    assert_equal [0, OK], easy.getinfo(Curl::Info::RESPONSE_CODE)

    assert_equal OK, @multi.remove_handle(easy)
    assert_equal OK, easy.setopt(Curl::Opt::URL, SERVER.url('/hello'))
    assert_equal OK, @multi.add_handle(easy)
    assert_equal OK, @multi.perform
    assert_equal 'hello world', easy.body
    assert_equal OK, easy.setopt(Curl::Opt::TIMEOUT, 5)
  end

  def test_a_callback_cannot_set_options_of_the_multi
    attach.setopt(Curl::Opt::WRITEDATA, ->(_chunk) { @multi.setopt(Curl::MOpt::MAXCONNECTS, 4) })
    assert_raises(RuntimeError) { @multi.perform }
  end

  def test_a_multi_is_initialized_once
    assert_raises(RuntimeError) { @multi.send(:initialize) }
    easy = attach
    assert_equal OK, @multi.perform
    assert_equal 'hello world', easy.body
  end

  # libcurl wants the handles removed before a multi handle is cleaned up
  def test_the_handles_of_a_cleaned_up_multi_are_on_their_own_again
    handles = Array.new(4) { attach }
    assert_equal OK, @multi.perform
    assert_equal OK, @multi.cleanup

    other = Curl::Multi.new
    handles.each do |easy|
      easy.body.clear
      assert_equal OK, easy.perform
      assert_equal 'hello world', easy.body
      assert_equal OK, other.add_handle(easy)
    end
    assert_equal OK, other.perform
  ensure
    other&.cleanup
    handles&.each(&:cleanup)
  end

  def test_cleanup_lets_go_of_the_handles
    easy = attach
    assert_equal OK, @multi.cleanup
    refute_equal OK, @multi.cleanup
    refute_equal OK, @multi.add_handle(easy)
    refute_equal OK, @multi.perform

    assert_equal OK, easy.perform
    assert_equal 'hello world', easy.body
  ensure
    easy.cleanup
  end

  def test_cleaning_up_an_attached_handle_detaches_it
    gone = attach
    stays = attach
    gone.cleanup
    assert_equal OK, @multi.perform
    assert_equal '', gone.body
    assert_equal 'hello world', stays.body
    refute_equal OK, @multi.add_handle(gone)
  end

  def test_only_its_own_multi_lets_go_of_a_handle
    easy = attach
    other = Curl::Multi.new
    refute_equal OK, other.remove_handle(easy)
    assert_equal OK, @multi.perform
    assert_equal 'hello world', easy.body

    easy.cleanup
    refute_equal OK, @multi.remove_handle(easy)
    other.cleanup
    refute_equal OK, other.remove_handle(Collector.new)
  end

  def test_handles_nobody_cleans_up_are_left_to_the_gc
    10.times do
      multi = Curl::Multi.new
      3.times { multi.add_handle(Collector.new(SERVER.url('/hello'))) }
      assert_equal OK, multi.perform
    end
    GC.start
    refute_equal OK, Curl::Multi.allocate.perform
  end

  def test_setopt
    assert_equal OK, @multi.setopt(Curl::MOpt::MAXCONNECTS, 4)
    assert_raises(TypeError) { @multi.setopt(0, 1) }
  end

  def test_other_threads_run_during_perform
    attach('/slow/300')
    ticks = 0
    ticker = Thread.new do
      loop do
        ticks += 1
        sleep 0.01
      end
    end
    assert_equal OK, @multi.perform
    ticker.kill
    assert_operator ticks, :>, 10
  end

  def test_perform_can_be_interrupted
    attach('/stall')
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    assert_raises(Timeout::Error) { Timeout.timeout(0.2) { @multi.perform } }
    assert_operator Process.clock_gettime(Process::CLOCK_MONOTONIC) - started, :<, 2
  end

  def test_a_busy_multi_is_off_limits_to_other_threads
    easy = attach('/slow/500')
    performer = Thread.new { @multi.perform }
    sleep 0.1
    assert_raises(ThreadError) { @multi.add_handle(Collector.new) }
    assert_raises(ThreadError) { @multi.setopt(Curl::MOpt::MAXCONNECTS, 4) }
    assert_raises(ThreadError) { @multi.info_read }
    assert_raises(ThreadError) { easy.getinfo(Curl::Info::RESPONSE_CODE) }
    assert_raises(ThreadError) { easy.cleanup }
    assert_equal OK, performer.value
    assert_equal 'slow', easy.body
  end

  def test_strerror
    assert_equal 'No error', Curl::Multi.strerror(OK)
  end
end
