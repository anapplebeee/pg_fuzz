#include "redis_protocol.hh"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace redis {

namespace {

constexpr int max_depth = 32;
constexpr long long max_bulk_bytes = 64LL * 1024 * 1024;
constexpr long long max_array_items = 1000000;

bool parse_signed_integer(const std::string &text, long long &out)
{
  if (text.empty())
    return false;
  errno = 0;
  char *end = nullptr;
  long long value = std::strtoll(text.c_str(), &end, 10);
  if (errno == ERANGE || end == text.c_str() || *end != '\0')
    return false;
  out = value;
  return true;
}

bool read_line(const std::string &buf, std::size_t &pos, std::string &line,
               bool &need_more)
{
  std::size_t end = buf.find("\r\n", pos);
  if (end == std::string::npos) {
    need_more = true;
    return false;
  }
  line = buf.substr(pos, end - pos);
  pos = end + 2;
  return true;
}

enum class step { ok, need_more, bad };

step parse_at(const std::string &buf, std::size_t &pos, int depth, value &out,
              std::string &error)
{
  if (depth > max_depth) {
    error = "RESP nesting exceeds limit";
    return step::bad;
  }
  if (pos >= buf.size())
    return step::need_more;
  char type = buf[pos++];
  if (type == '+' || type == '-' || type == ':') {
    std::string line;
    bool more = false;
    if (!read_line(buf, pos, line, more)) {
      if (more)
        return step::need_more;
      error = "malformed RESP line";
      return step::bad;
    }
    if (type == '+') {
      out = value::make_simple(line);
    } else if (type == '-') {
      out = value::make_error(line);
    } else {
      long long n = 0;
      if (!parse_signed_integer(line, n)) {
        error = "invalid RESP integer";
        return step::bad;
      }
      out = value::make_integer(n);
    }
    return step::ok;
  }
  if (type == '$') {
    std::string line;
    bool more = false;
    if (!read_line(buf, pos, line, more)) {
      if (more)
        return step::need_more;
      error = "malformed RESP bulk length";
      return step::bad;
    }
    long long len = 0;
    if (!parse_signed_integer(line, len)) {
      error = "invalid RESP bulk length";
      return step::bad;
    }
    if (len == -1) {
      out = value::make_nil();
      return step::ok;
    }
    if (len < 0 || len > max_bulk_bytes) {
      error = "RESP bulk length out of range";
      return step::bad;
    }
    std::size_t need = static_cast<std::size_t>(len) + 2;
    if (buf.size() - pos < need) {
      // Validate the trailing CRLF only once the body is complete.
      return step::need_more;
    }
    if (buf[pos + static_cast<std::size_t>(len)] != '\r' ||
        buf[pos + static_cast<std::size_t>(len) + 1] != '\n') {
      error = "bulk string missing CRLF terminator";
      return step::bad;
    }
    out = value::make_bulk(buf.substr(pos, static_cast<std::size_t>(len)));
    pos += need;
    return step::ok;
  }
  if (type == '*') {
    std::string line;
    bool more = false;
    if (!read_line(buf, pos, line, more)) {
      if (more)
        return step::need_more;
      error = "malformed RESP array length";
      return step::bad;
    }
    long long count = 0;
    if (!parse_signed_integer(line, count)) {
      error = "invalid RESP array length";
      return step::bad;
    }
    if (count == -1) {
      out = value::make_nil();
      return step::ok;
    }
    if (count < 0 || count > max_array_items) {
      error = "RESP array length out of range";
      return step::bad;
    }
    value arr = value::make_array();
    arr.elements.reserve(static_cast<std::size_t>(count));
    for (long long i = 0; i < count; ++i) {
      value item;
      step st = parse_at(buf, pos, depth + 1, item, error);
      if (st != step::ok)
        return st;
      arr.elements.push_back(std::move(item));
    }
    out = std::move(arr);
    return step::ok;
  }
  error = std::string("unsupported RESP type byte 0x") +
          [&]() {
            std::ostringstream os;
            os << std::hex << std::setw(2) << std::setfill('0')
               << static_cast<int>(static_cast<unsigned char>(type));
            return os.str();
          }();
  return step::bad;
}

std::string percent_decode(const std::string &in, bool &ok)
{
  ok = true;
  std::string out;
  out.reserve(in.size());
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '%' && i + 2 < in.size()) {
      int hi = hex(in[i + 1]);
      int lo = hex(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

} // namespace

value value::make_simple(std::string s)
{
  value v;
  v.kind = value_kind::simple_string;
  v.text = std::move(s);
  return v;
}

value value::make_bulk(std::string s)
{
  value v;
  v.kind = value_kind::bulk_string;
  v.text = std::move(s);
  return v;
}

value value::make_integer(long long n)
{
  value v;
  v.kind = value_kind::integer;
  v.integer = n;
  return v;
}

value value::make_nil()
{
  return value();
}

value value::make_array(std::vector<value> items)
{
  value v;
  v.kind = value_kind::array;
  v.elements = std::move(items);
  return v;
}

value value::make_error(std::string s)
{
  value v;
  v.kind = value_kind::error;
  v.text = std::move(s);
  return v;
}

std::string encode_command(const std::vector<std::string> &args)
{
  std::string out;
  out.reserve(32 + args.size() * 16);
  out += '*';
  out += std::to_string(args.size());
  out += "\r\n";
  for (const auto &arg : args) {
    out += '$';
    out += std::to_string(arg.size());
    out += "\r\n";
    out += arg;
    out += "\r\n";
  }
  return out;
}

std::string encode_value(const value &v)
{
  switch (v.kind) {
  case value_kind::simple_string:
    return "+" + v.text + "\r\n";
  case value_kind::error:
    return "-" + v.text + "\r\n";
  case value_kind::integer:
    return ":" + std::to_string(v.integer) + "\r\n";
  case value_kind::nil:
    return "$-1\r\n";
  case value_kind::bulk_string:
    return "$" + std::to_string(v.text.size()) + "\r\n" + v.text + "\r\n";
  case value_kind::array: {
    std::string out = "*" + std::to_string(v.elements.size()) + "\r\n";
    for (const auto &item : v.elements)
      out += encode_value(item);
    return out;
  }
  }
  return "$-1\r\n";
}

parse_result parse_reply(const std::string &buffer)
{
  parse_result result;
  std::size_t pos = 0;
  value reply;
  std::string error;
  step st = parse_at(buffer, pos, 0, reply, error);
  if (st == step::ok) {
    result.state = parse_result::status::ok;
    result.reply = std::move(reply);
    result.consumed = pos;
  } else if (st == step::need_more) {
    result.state = parse_result::status::need_more;
  } else {
    result.state = parse_result::status::protocol_error;
    result.error = error.empty() ? "invalid RESP reply" : error;
  }
  return result;
}

std::string error_prefix(const std::string &error_text)
{
  std::size_t end = error_text.find_first_of(" \t\r\n");
  std::string token = error_text.substr(0, end);
  for (char &c : token)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return token;
}

std::string escape_bytes(const std::string &bytes)
{
  std::ostringstream out;
  out << '"';
  for (unsigned char c : bytes) {
    switch (c) {
    case '"': out << "\\\""; break;
    case '\\': out << "\\\\"; break;
    case '\n': out << "\\n"; break;
    case '\r': out << "\\r"; break;
    case '\t': out << "\\t"; break;
    default:
      if (c >= 0x20 && c < 0x7f) {
        out << static_cast<char>(c);
      } else {
        out << "\\x" << std::hex << std::setw(2) << std::setfill('0')
            << static_cast<int>(c) << std::dec;
      }
    }
  }
  out << '"';
  return out.str();
}

std::string format_command(const std::vector<std::string> &args)
{
  std::ostringstream out;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i)
      out << ' ';
    if (i == 0)
      out << args[i];
    else
      out << escape_bytes(args[i]);
  }
  return out.str();
}

std::string format_value(const value &v)
{
  switch (v.kind) {
  case value_kind::simple_string:
    return "+" + v.text;
  case value_kind::error:
    return "-" + v.text;
  case value_kind::integer:
    return ":" + std::to_string(v.integer);
  case value_kind::nil:
    return "(nil)";
  case value_kind::bulk_string:
    return "$" + escape_bytes(v.text);
  case value_kind::array: {
    std::ostringstream out;
    out << '[';
    for (std::size_t i = 0; i < v.elements.size(); ++i) {
      if (i)
        out << ',';
      out << format_value(v.elements[i]);
    }
    out << ']';
    return out.str();
  }
  }
  return "(nil)";
}

std::string reply_preview(const value &v, std::size_t max_chars)
{
  std::string formatted = format_value(v);
  if (formatted.size() <= max_chars)
    return formatted;
  if (max_chars <= 3)
    return formatted.substr(0, max_chars);
  return formatted.substr(0, max_chars - 3) + "...";
}

bool replies_equal(const value &expected, const value &actual)
{
  if (expected.kind == value_kind::error) {
    if (actual.kind != value_kind::error)
      return false;
    return error_prefix(expected.text) == error_prefix(actual.text);
  }
  if (expected.kind != actual.kind)
    return false;
  switch (expected.kind) {
  case value_kind::simple_string:
  case value_kind::bulk_string:
  case value_kind::error:
    return expected.text == actual.text;
  case value_kind::integer:
    return expected.integer == actual.integer;
  case value_kind::nil:
    return true;
  case value_kind::array:
    if (expected.elements.size() != actual.elements.size())
      return false;
    for (std::size_t i = 0; i < expected.elements.size(); ++i)
      if (!replies_equal(expected.elements[i], actual.elements[i]))
        return false;
    return true;
  }
  return false;
}

bool parse_uri(const std::string &text, uri &out, std::string &error)
{
  out = uri();
  error.clear();
  const std::string scheme = "redis://";
  if (text.rfind("rediss://", 0) == 0) {
    error = "rediss:// (TLS) is not supported by the built-in Redis client";
    return false;
  }
  if (text.rfind(scheme, 0) != 0) {
    error = "Redis target must use redis://host:port[/db]";
    return false;
  }
  std::string rest = text.substr(scheme.size());
  if (rest.empty()) {
    error = "empty Redis URI";
    return false;
  }
  std::size_t slash = rest.find('/');
  std::string authority = slash == std::string::npos
                              ? rest
                              : rest.substr(0, slash);
  std::string path = slash == std::string::npos ? "" : rest.substr(slash + 1);
  if (!path.empty() && path.find('?') != std::string::npos) {
    error = "Redis URI query parameters are not supported";
    return false;
  }
  std::size_t at = authority.rfind('@');
  std::string hostport = authority;
  if (at != std::string::npos) {
    std::string userinfo = authority.substr(0, at);
    hostport = authority.substr(at + 1);
    std::size_t colon = userinfo.find(':');
    bool ok = true;
    if (colon == std::string::npos) {
      out.username = percent_decode(userinfo, ok);
      out.has_username = !out.username.empty();
    } else {
      out.username = percent_decode(userinfo.substr(0, colon), ok);
      out.password = percent_decode(userinfo.substr(colon + 1), ok);
      out.has_username = !out.username.empty();
      out.has_password = true;
    }
    if (!ok) {
      error = "invalid percent-encoding in Redis URI credentials";
      return false;
    }
  }
  std::string host;
  std::string port_text;
  if (!hostport.empty() && hostport.front() == '[') {
    std::size_t close = hostport.find(']');
    if (close == std::string::npos) {
      error = "unterminated IPv6 host in Redis URI";
      return false;
    }
    host = hostport.substr(1, close - 1);
    if (close + 1 < hostport.size()) {
      if (hostport[close + 1] != ':') {
        error = "invalid IPv6 host/port in Redis URI";
        return false;
      }
      port_text = hostport.substr(close + 2);
    }
  } else {
    std::size_t colon = hostport.rfind(':');
    if (colon == std::string::npos) {
      host = hostport;
    } else {
      host = hostport.substr(0, colon);
      port_text = hostport.substr(colon + 1);
    }
  }
  if (host.empty()) {
    error = "missing host in Redis URI";
    return false;
  }
  out.host = host;
  if (!port_text.empty()) {
    errno = 0;
    char *end = nullptr;
    long p = std::strtol(port_text.c_str(), &end, 10);
    if (errno == ERANGE || end == port_text.c_str() || *end != '\0' ||
        p <= 0 || p > 65535) {
      error = "invalid port in Redis URI: " + port_text;
      return false;
    }
    out.port = static_cast<int>(p);
  }
  if (!path.empty() && path != "/") {
    std::string db_text = path;
    if (!db_text.empty() && db_text.back() == '/')
      db_text.pop_back();
    if (!db_text.empty()) {
      errno = 0;
      char *end = nullptr;
      long db = std::strtol(db_text.c_str(), &end, 10);
      if (errno == ERANGE || end == db_text.c_str() || *end != '\0' ||
          db < 0 || db > 65535) {
        error = "invalid database index in Redis URI: " + path;
        return false;
      }
      out.db = static_cast<int>(db);
    }
  }
  return true;
}

std::string sanitize_uri(const std::string &text)
{
  const std::string scheme = "redis://";
  if (text.rfind(scheme, 0) != 0)
    return text;
  std::string rest = text.substr(scheme.size());
  std::size_t slash = rest.find('/');
  std::size_t at = rest.rfind('@', slash == std::string::npos ? std::string::npos : slash);
  if (at == std::string::npos)
    return text;
  std::string userinfo = rest.substr(0, at);
  std::size_t colon = userinfo.find(':');
  if (colon == std::string::npos)
    return text;
  return scheme + userinfo.substr(0, colon + 1) + "***@" +
         rest.substr(at + 1);
}

} // namespace redis