#include "redis_client.hh"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace redis {

namespace {

using steady_clock = std::chrono::steady_clock;

int remaining_ms(steady_clock::time_point deadline)
{
  auto now = steady_clock::now();
  if (now >= deadline)
    return 0;
  auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
  if (diff.count() > 2147483647LL)
    return 2147483647;
  return static_cast<int>(diff.count());
}

// Wait for fd readiness until deadline. Returns 1 ready, 0 timeout, -1 error.
int wait_fd(int fd, short events, steady_clock::time_point deadline,
            std::string &error)
{
  for (;;) {
    int wait = remaining_ms(deadline);
    if (wait <= 0)
      return 0;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    int rc = ::poll(&pfd, 1, wait);
    if (rc > 0) {
      if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
        return 1; // let recv/send report the precise condition
      return 1;
    }
    if (rc == 0)
      return 0;
    if (errno == EINTR)
      continue;
    error = std::string("poll failed: ") + std::strerror(errno);
    return -1;
  }
}

} // namespace

client::~client()
{
  close();
}

void client::close()
{
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
  read_buffer_.clear();
  broken_ = false;
  peer_name_.clear();
}

void client::fail_connection()
{
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
  read_buffer_.clear();
  broken_ = true;
}

bool client::connect(const uri &u, int timeout_ms, std::string &error)
{
  close();
  error.clear();
  if (timeout_ms <= 0)
    timeout_ms = 2000;
  auto deadline = steady_clock::now() + std::chrono::milliseconds(timeout_ms);

  struct addrinfo hints;
  std::memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  struct addrinfo *result = nullptr;
  std::string port = std::to_string(u.port);
  int gai = ::getaddrinfo(u.host.c_str(), port.c_str(), &hints, &result);
  if (gai != 0) {
    error = std::string("resolve ") + u.host + ":" + port + " failed: " +
            ::gai_strerror(gai);
    return false;
  }

  int fd = -1;
  std::string connect_error = "no usable address";
  for (struct addrinfo *ai = result; ai; ai = ai->ai_next) {
    fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      connect_error = std::string("socket failed: ") + std::strerror(errno);
      continue;
    }
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
      ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (rc == 0)
      break;
    if (errno == EINPROGRESS) {
      std::string wait_error;
      int ready = wait_fd(fd, POLLOUT, deadline, wait_error);
      if (ready == 1) {
        int soerr = 0;
        socklen_t len = sizeof(soerr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) == 0 &&
            soerr == 0) {
          break;
        }
        connect_error = std::string("connect failed: ") +
                        std::strerror(soerr ? soerr : ECONNREFUSED);
      } else if (ready == 0) {
        connect_error = "connect timed out";
      } else {
        connect_error = wait_error;
      }
    } else {
      connect_error = std::string("connect failed: ") + std::strerror(errno);
    }
    ::close(fd);
    fd = -1;
  }
  ::freeaddrinfo(result);
  if (fd < 0) {
    error = "Redis connect " + u.host + ":" + port + " failed: " + connect_error;
    return false;
  }
  fd_ = fd;
  broken_ = false;
  peer_name_ = u.host + ":" + port;

  // Connection set-up commands share the remaining connect budget.
  auto run_setup = [&](const std::vector<std::string> &args,
                       value &reply) -> bool {
    int remaining = remaining_ms(deadline);
    if (remaining <= 0) {
      error = "connection setup timed out";
      return false;
    }
    command_result res = command(args, remaining);
    if (!res.has_reply()) {
      error = "connection setup " + args[0] + " failed: " +
              (res.error.empty() ? "transport error" : res.error);
      return false;
    }
    if (res.reply.is_error()) {
      error = "connection setup " + args[0] + " rejected: " +
              format_value(res.reply);
      return false;
    }
    reply = std::move(res.reply);
    return true;
  };

  value unused;
  if (u.has_password) {
    std::vector<std::string> args;
    args.push_back("AUTH");
    if (u.has_username)
      args.push_back(u.username);
    args.push_back(u.password);
    if (!run_setup(args, unused)) {
      fail_connection();
      return false;
    }
  }
  if (u.db != 0) {
    std::vector<std::string> args = {"SELECT", std::to_string(u.db)};
    if (!run_setup(args, unused)) {
      fail_connection();
      return false;
    }
  }
  value pong;
  if (!run_setup({"PING"}, pong) || pong.kind != value_kind::simple_string ||
      pong.text != "PONG") {
    if (error.empty())
      error = "unexpected PING reply: " + format_value(pong);
    fail_connection();
    return false;
  }
  return true;
}

bool client::write_all(const std::string &data, int timeout_ms, bool &timed_out,
                       std::string &error)
{
  timed_out = false;
  if (fd_ < 0) {
    error = "not connected";
    return false;
  }
  auto deadline = steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::size_t offset = 0;
  while (offset < data.size()) {
    ssize_t n = ::send(fd_, data.data() + offset, data.size() - offset,
                       MSG_NOSIGNAL);
    if (n > 0) {
      offset += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      int ready = wait_fd(fd_, POLLOUT, deadline, error);
      if (ready == 1)
        continue;
      if (ready == 0) {
        timed_out = true;
        error = "write timed out";
      }
      return false;
    }
    error = std::string("send failed: ") + std::strerror(errno);
    return false;
  }
  return true;
}

command_result client::read_reply(int timeout_ms)
{
  command_result res;
  if (timeout_ms <= 0)
    timeout_ms = 2000;
  auto deadline = steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  char buf[16384];
  for (;;) {
    parse_result parsed = parse_reply(read_buffer_);
    if (parsed.state == parse_result::status::ok) {
      read_buffer_.erase(0, parsed.consumed);
      res.state = command_result::status::ok;
      res.reply = std::move(parsed.reply);
      return res;
    }
    if (parsed.state == parse_result::status::protocol_error) {
      res.state = command_result::status::protocol_error;
      res.error = parsed.error;
      fail_connection();
      return res;
    }
    std::string wait_error;
    int ready = wait_fd(fd_, POLLIN, deadline, wait_error);
    if (ready == 0) {
      res.state = command_result::status::timeout;
      res.error = "read timed out";
      fail_connection();
      return res;
    }
    if (ready < 0) {
      res.state = command_result::status::connection_lost;
      res.error = wait_error;
      fail_connection();
      return res;
    }
    ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
    if (n > 0) {
      read_buffer_.append(buf, static_cast<std::size_t>(n));
      continue;
    }
    if (n == 0) {
      res.state = command_result::status::connection_lost;
      res.error = "peer closed connection";
      fail_connection();
      return res;
    }
    if (errno == EINTR)
      continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK)
      continue;
    res.state = command_result::status::connection_lost;
    res.error = std::string("recv failed: ") + std::strerror(errno);
    fail_connection();
    return res;
  }
}

command_result client::command(const std::vector<std::string> &args,
                               int timeout_ms)
{
  command_result res;
  auto start = steady_clock::now();
  if (fd_ < 0 || broken_) {
    res.state = command_result::status::connection_lost;
    res.error = "not connected";
    res.elapsed_ms = 0.0;
    return res;
  }
  if (timeout_ms <= 0)
    timeout_ms = 2000;
  std::string wire = encode_command(args);
  bool timed_out = false;
  std::string error;
  auto write_deadline = steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  if (!write_all(wire, timeout_ms, timed_out, error)) {
    res.elapsed_ms = std::chrono::duration<double, std::milli>(
                         steady_clock::now() - start)
                         .count();
    if (timed_out) {
      res.state = command_result::status::timeout;
      res.error = error;
    } else {
      res.state = command_result::status::connection_lost;
      res.error = error;
    }
    fail_connection();
    return res;
  }
  int read_budget = remaining_ms(write_deadline);
  if (read_budget <= 0) {
    res.state = command_result::status::timeout;
    res.error = "command timed out before reading reply";
    res.elapsed_ms = std::chrono::duration<double, std::milli>(
                         steady_clock::now() - start)
                         .count();
    fail_connection();
    return res;
  }
  res = read_reply(read_budget);
  res.elapsed_ms =
      std::chrono::duration<double, std::milli>(steady_clock::now() - start)
          .count();
  return res;
}

} // namespace redis