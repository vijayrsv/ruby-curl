require 'minitest/autorun'
require 'rbconfig'
require 'socket'
require 'timeout'
require 'ruby-curl'

# A small HTTP server on threads of this very process. That the tests get an
# answer from it at all shows that perform lets other threads run while it waits.
class TestServer
  def initialize
    @server = TCPServer.new('127.0.0.1', 0)
    @workers = []
    @acceptor = Thread.new { accept }
  end

  def url(path)
    "http://127.0.0.1:#{@server.addr[1]}#{path}"
  end

  def close
    @acceptor.kill
    @workers.each(&:kill)
    @server.close
  end

  private

  def accept
    loop do
      client = @server.accept
      @workers << Thread.new { serve(client) }
    end
  end

  def serve(client)
    verb, path = client.gets.to_s.split
    head = +''
    while (line = client.gets) && line != "\r\n"
      head << line
    end
    client.write("HTTP/1.1 100 Continue\r\n\r\n") if head =~ /^Expect:/i
    length = head[/^Content-Length: (\d+)/i, 1].to_i
    respond(client, verb, path, head, length > 0 ? client.read(length).to_s : '')
  rescue IOError, SystemCallError
    # the client went away, as some of the tests make it do
  ensure
    client.close
  end

  def respond(client, _verb, path, head, body)
    case path
    when '/hello'    then reply(client, 'hello world', 'Content-Type' => 'text/plain')
    when '/untyped'  then reply(client, 'no content type')
    when '/empty'    then reply(client, '')
    when '/headers'  then reply(client, head)
    when '/echo'     then reply(client, body)
    when '/big'      then reply(client, 'x' * 1_000_000)
    when '/redirect' then reply(client, '', { 'Location' => '/hello' }, '302 Found')
    when '/stall'    then sleep
    when %r{\A/slow/(\d+)\z}
      sleep(Regexp.last_match(1).to_i / 1000.0)
      reply(client, 'slow')
    else reply(client, 'not found', {}, '404 Not Found')
    end
  end

  def reply(client, body, headers = {}, status = '200 OK')
    head = headers.map { |name, value| "#{name}: #{value}\r\n" }.join
    client.write("HTTP/1.1 #{status}\r\n#{head}Content-Length: #{body.bytesize}\r\nConnection: close\r\n\r\n#{body}")
  end
end

SERVER = TestServer.new
Minitest.after_run { SERVER.close }

# Curl::Easy calls its callbacks on itself, so they live in a subclass. A test
# can pass a lambda as WRITEDATA to decide what the write callback does.
class Collector < Curl::Easy
  attr_reader :body, :headers

  def initialize(url = nil)
    super
    @body = ''.b
    @headers = ''.b
    collect
  end

  def collect
    setopt(Curl::Opt::WRITEFUNCTION, :on_body)
    setopt(Curl::Opt::HEADERFUNCTION, 'on_header')
  end

  def on_body(io, _size, _nmemb, hook)
    chunk = io.read
    @body << chunk
    hook ? hook.call(chunk) : chunk.bytesize
  end

  def on_header(io, size, nmemb, _data)
    @headers << io.read
    size * nmemb
  end

  def on_read(io, size, nmemb, source)
    io.write(source.read(size * nmemb).to_s)
  end
end

# Checks on threads that hold on a slow or busy machine as well as on a fast one.
module ThreadChecks
  # How often another thread got to run while the block did, well inside of it.
  # For a block that keeps the GVL to itself that is 0, whatever the machine.
  def ticks_during
    times = []
    ticker = Thread.new do
      loop do
        times << Process.clock_gettime(Process::CLOCK_MONOTONIC)
        sleep 0.01
      end
    end
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    yield
    finished = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    ticker.kill
    ticker.join
    times.count { |time| time > started + 0.05 && time < finished - 0.05 }
  end

  # Waits for a perform on another thread to have begun, however long that
  # thread takes to get there: from then on the block's call is refused.
  def wait_until_busy
    Timeout.timeout(10) do
      loop do
        yield
        sleep 0.005
      end
    end
  rescue ThreadError
    nil
  end
end
