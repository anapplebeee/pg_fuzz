/// @file
/// @brief Small blocking POSIX TCP RESP2 client with poll-based timeouts.

#ifndef REDIS_CLIENT_HH
#define REDIS_CLIENT_HH

#include <string>
#include <vector>

#include "redis_protocol.hh"

namespace redis {

struct command_result {
  enum class status {
    ok,
    timeout,
    connection_lost,
    protocol_error,
  };
  status state = status::ok;
  value reply;
  std::string error;
  double elapsed_ms = 0.0;

  bool has_reply() const { return state == status::ok; }
};

class client {
public:
  client() = default;
  ~client();
  client(const client &) = delete;
  client &operator=(const client &) = delete;

  /// Connect, authenticate/select db if requested, and PING the server.
  bool connect(const uri &u, int timeout_ms, std::string &error);
  void close();
  bool is_connected() const { return fd_ >= 0 && !broken_; }
  bool is_broken() const { return broken_; }

  /// Send one command and wait for its complete RESP2 reply. Any transport
  /// failure closes the socket because the stream position is then unknown.
  command_result command(const std::vector<std::string> &args,
                         int timeout_ms);

private:
  int fd_ = -1;
  bool broken_ = false;
  std::string read_buffer_;
  std::string peer_name_;

  bool write_all(const std::string &data, int timeout_ms, bool &timed_out,
                 std::string &error);
  command_result read_reply(int timeout_ms);
  void fail_connection();
};

} // namespace redis

#endif