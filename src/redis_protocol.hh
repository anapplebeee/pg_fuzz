/// @file
/// @brief Minimal RESP2 protocol codec and Redis URI helpers.
///
/// The Redis backend intentionally has no third-party client dependency: the
/// subset of RESP2 needed by the fuzzer is small, and keeping encoding/parsing
/// pure makes it unit-testable without a live server.

#ifndef REDIS_PROTOCOL_HH
#define REDIS_PROTOCOL_HH

#include <cstddef>
#include <string>
#include <vector>

namespace redis {

enum class value_kind {
  simple_string,
  bulk_string,
  integer,
  nil,
  array,
  error
};

struct value {
  value_kind kind = value_kind::nil;
  std::string text;
  long long integer = 0;
  std::vector<value> elements;

  bool is_error() const { return kind == value_kind::error; }
  bool is_nil() const { return kind == value_kind::nil; }

  static value make_simple(std::string s);
  static value make_bulk(std::string s);
  static value make_integer(long long n);
  static value make_nil();
  static value make_array(std::vector<value> items = {});
  static value make_error(std::string s);
};

/// Encode one command as a RESP2 array of bulk strings.
std::string encode_command(const std::vector<std::string> &args);

/// Encode a RESP2 value (used by tests and the small local fake server).
std::string encode_value(const value &v);

struct parse_result {
  enum class status { ok, need_more, protocol_error };
  status state = status::need_more;
  value reply;
  std::size_t consumed = 0;
  std::string error;
};

/// Parse the first complete RESP2 value at the start of `buffer`.
parse_result parse_reply(const std::string &buffer);

/// First whitespace-delimited token of a Redis error reply (WRONGTYPE, ERR, ...).
std::string error_prefix(const std::string &error_text);

/// Human-safe representation for evidence and mismatch messages.
std::string escape_bytes(const std::string &bytes);
std::string format_command(const std::vector<std::string> &args);
std::string format_value(const value &v);
std::string reply_preview(const value &v, std::size_t max_chars = 240);

/// Logical equality used by the state model checker. Error replies compare
/// only their error class prefix because Redis appends free-form detail.
bool replies_equal(const value &expected, const value &actual);

struct uri {
  std::string host = "127.0.0.1";
  int port = 6379;
  int db = 0;
  std::string username;
  std::string password;
  bool has_password = false;
  bool has_username = false;
};

/// Parse redis://[[user]:password@]host[:port][/db]. rediss:// is rejected
/// because the first phase does not link a TLS implementation.
bool parse_uri(const std::string &text, uri &out, std::string &error);

/// Redact credentials in a Redis URI for reports/logs.
std::string sanitize_uri(const std::string &text);

} // namespace redis

#endif