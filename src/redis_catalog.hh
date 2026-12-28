/// @file
/// @brief Redis live command metadata loaded from INFO server / COMMAND INFO.

#ifndef REDIS_CATALOG_HH
#define REDIS_CATALOG_HH

#include <map>
#include <string>
#include <vector>

#include "redis_protocol.hh"

namespace redis {

struct command_info {
  std::string name;
  int arity = 0;
  std::vector<std::string> flags;
  int first_key = 0;
  int last_key = 0;
  int step = 0;
  std::vector<std::string> acl_categories;
  std::vector<std::string> tips;
};

struct catalog {
  std::string vendor = "redis";
  std::string version = "unknown";
  std::string mode = "standalone";
  std::map<std::string, std::string> info_fields;
  std::map<std::string, command_info> commands;

  bool has(const std::string &name) const;
  const command_info *find(const std::string &name) const;
};

/// Parse `INFO server` payload.
bool parse_info_server(const std::string &info_text, catalog &out,
                       std::string &error);

/// Parse the reply of `COMMAND INFO ...` and merge entries into `out`.
bool parse_command_info(const value &reply, catalog &out, std::string &error);

/// 1-based argument positions that the metadata declares as keys.
std::vector<int> key_positions(const command_info &info, std::size_t argc);

/// Validate argument count and key metadata before sending a generated command.
bool validate_command(const catalog &cat, const std::vector<std::string> &args,
                      std::string &error);

} // namespace redis

#endif