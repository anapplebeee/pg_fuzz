#include "redis_catalog.hh"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <sstream>

namespace redis {

namespace {

std::string lower_copy(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

bool parse_int_field(const value &v, long long &out)
{
  if (v.kind == value_kind::integer) {
    out = v.integer;
    return true;
  }
  if (v.kind == value_kind::bulk_string || v.kind == value_kind::simple_string) {
    errno = 0;
    char *end = nullptr;
    long long n = std::strtoll(v.text.c_str(), &end, 10);
    if (errno != ERANGE && end != v.text.c_str() && *end == '\0') {
      out = n;
      return true;
    }
  }
  return false;
}

bool text_field(const value &v, std::string &out)
{
  if (v.kind == value_kind::bulk_string || v.kind == value_kind::simple_string) {
    out = v.text;
    return true;
  }
  return false;
}

bool string_array_field(const value &v, std::vector<std::string> &out)
{
  if (v.kind == value_kind::nil) {
    out.clear();
    return true;
  }
  if (v.kind != value_kind::array)
    return false;
  out.clear();
  out.reserve(v.elements.size());
  for (const auto &item : v.elements) {
    std::string s;
    if (!text_field(item, s))
      return false;
    out.push_back(std::move(s));
  }
  return true;
}

} // namespace

bool catalog::has(const std::string &name) const
{
  return commands.find(lower_copy(name)) != commands.end();
}

const command_info *catalog::find(const std::string &name) const
{
  auto it = commands.find(lower_copy(name));
  return it == commands.end() ? nullptr : &it->second;
}

bool parse_info_server(const std::string &info_text, catalog &out,
                       std::string &error)
{
  out.info_fields.clear();
  out.vendor = "redis";
  out.version = "unknown";
  out.mode = "standalone";
  std::istringstream lines(info_text);
  std::string line;
  while (std::getline(lines, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty() || line[0] == '#')
      continue;
    std::size_t colon = line.find(':');
    if (colon == std::string::npos || colon == 0)
      continue;
    std::string key = line.substr(0, colon);
    std::string val = line.substr(colon + 1);
    out.info_fields[key] = val;
  }
  auto get_field = [&](const std::string &key) -> std::string {
    auto it = out.info_fields.find(key);
    return it == out.info_fields.end() ? std::string() : it->second;
  };
  std::string redis_version = get_field("redis_version");
  std::string valkey_version = get_field("valkey_version");
  if (!valkey_version.empty() || !get_field("server_name").empty()) {
    std::string server_name = get_field("server_name");
    if (lower_copy(server_name) == "valkey" || !valkey_version.empty())
      out.vendor = "valkey";
  } else {
    out.vendor = "redis";
  }
  if (out.vendor == "valkey") {
    out.version = !valkey_version.empty() ? valkey_version : redis_version;
  } else {
    out.version = redis_version;
  }
  if (out.version.empty()) {
    error = "INFO server reply did not contain redis_version or valkey_version";
    return false;
  }
  std::string mode = get_field("redis_mode");
  if (!mode.empty())
    out.mode = mode;
  return true;
}

bool parse_command_info(const value &reply, catalog &out, std::string &error)
{
  if (reply.kind != value_kind::array) {
    error = "COMMAND INFO reply is not an array";
    return false;
  }
  for (std::size_t i = 0; i < reply.elements.size(); ++i) {
    const value &entry = reply.elements[i];
    if (entry.kind == value_kind::nil)
      continue;
    if (entry.kind != value_kind::array || entry.elements.size() < 6) {
      error = "malformed COMMAND INFO entry at index " + std::to_string(i);
      return false;
    }
    command_info info;
    if (!text_field(entry.elements[0], info.name)) {
      error = "COMMAND INFO entry " + std::to_string(i) +
              " has no command name";
      return false;
    }
    info.name = lower_copy(info.name);
    long long arity = 0, first = 0, last = 0, step = 0;
    if (!parse_int_field(entry.elements[1], arity) ||
        !parse_int_field(entry.elements[3], first) ||
        !parse_int_field(entry.elements[4], last) ||
        !parse_int_field(entry.elements[5], step)) {
      error = "COMMAND INFO entry " + info.name + " has invalid numeric fields";
      return false;
    }
    if (arity < -100000 || arity > 100000 || first < -100000 ||
        first > 100000 || last < -100000 || last > 100000 || step < 0 ||
        step > 100000) {
      error = "COMMAND INFO entry " + info.name + " has out-of-range fields";
      return false;
    }
    info.arity = static_cast<int>(arity);
    info.first_key = static_cast<int>(first);
    info.last_key = static_cast<int>(last);
    info.step = static_cast<int>(step);
    if (!string_array_field(entry.elements[2], info.flags)) {
      error = "COMMAND INFO entry " + info.name + " has malformed flags";
      return false;
    }
    if (entry.elements.size() > 6 &&
        !string_array_field(entry.elements[6], info.acl_categories)) {
      error = "COMMAND INFO entry " + info.name + " has malformed ACL classes";
      return false;
    }
    if (entry.elements.size() > 7 &&
        !string_array_field(entry.elements[7], info.tips)) {
      error = "COMMAND INFO entry " + info.name + " has malformed tips";
      return false;
    }
    out.commands[info.name] = std::move(info);
  }
  return true;
}

std::vector<int> key_positions(const command_info &info, std::size_t argc)
{
  std::vector<int> positions;
  if (info.first_key <= 0 || argc == 0)
    return positions;
  if (static_cast<std::size_t>(info.first_key) >= argc)
    return positions;
  int last = info.last_key;
  if (last < 0) {
    last = static_cast<int>(argc) + last;
  } else if (last == 0) {
    return positions;
  }
  int step = info.step > 0 ? info.step : 1;
  if (last < info.first_key)
    return positions;
  for (int idx = info.first_key;
       idx <= last && static_cast<std::size_t>(idx) < argc; idx += step)
    positions.push_back(idx);
  return positions;
}

bool validate_command(const catalog &cat, const std::vector<std::string> &args,
                      std::string &error)
{
  error.clear();
  if (args.empty()) {
    error = "empty Redis command";
    return false;
  }
  const command_info *info = cat.find(args[0]);
  if (!info) {
    error = "command not present in live COMMAND INFO catalog: " + args[0];
    return false;
  }
  long long argc = static_cast<long long>(args.size());
  if (info->arity > 0 && argc != info->arity) {
    error = "command " + info->name + " expects " +
            std::to_string(info->arity) + " args (including command), got " +
            std::to_string(argc);
    return false;
  }
  if (info->arity < 0 && argc < -info->arity) {
    error = "command " + info->name + " expects at least " +
            std::to_string(-info->arity) + " args (including command), got " +
            std::to_string(argc);
    return false;
  }
  if (info->first_key != 0) {
    if (info->first_key < 0 || info->step < 0) {
      error = "invalid key metadata for " + info->name;
      return false;
    }
    int last = info->last_key;
    if (last < 0)
      last += static_cast<int>(argc);
    if (last < info->first_key ||
        (info->step > 0 && static_cast<int>(argc) <= info->first_key)) {
      error = "generated argument count does not match key metadata for " +
              info->name;
      return false;
    }
    int step = info->step > 0 ? info->step : 1;
    for (int idx = info->first_key; idx <= last; idx += step) {
      if (idx <= 0 || idx >= static_cast<int>(argc)) {
        error = "key position out of range for " + info->name;
        return false;
      }
    }
  }
  return true;
}

} // namespace redis