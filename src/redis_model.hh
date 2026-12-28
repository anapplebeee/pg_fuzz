/// @file
/// @brief Deterministic in-memory Redis data model for result checking.
///
/// The generator mutates a copy of the model before sending a command; the
/// copy becomes the live model only when Redis returns the predicted reply.

#ifndef REDIS_MODEL_HH
#define REDIS_MODEL_HH

#include <map>
#include <set>
#include <string>
#include <vector>

#include "redis_protocol.hh"

namespace redis {
namespace model {

enum class key_type { none, string, list, hash, set, zset };

const char *type_name(key_type type);

struct entry {
  key_type type = key_type::none;
  std::string str;
  std::vector<std::string> list;
  std::map<std::string, std::string> hash;
  std::set<std::string> set;
  std::map<std::string, long long> zset; // member -> integral score
};

struct apply_result {
  /// false means the generated command shape is invalid for this model
  /// (a generator bug that should never be sent).
  bool valid = false;
  bool expect_error = false;
  value reply;
  std::string detail;
};

class state {
public:
  std::map<std::string, entry> keys;

  /// Parse and execute one command against the in-memory state. On expected
  /// Redis errors no state mutation occurs.
  apply_result apply(const std::vector<std::string> &args);

  std::vector<std::string> keys_of_type(key_type type) const;
  std::vector<std::string> all_keys() const;
  std::size_t key_count() const { return keys.size(); }

  static bool parse_integer_string(const std::string &text, long long &out);
};

} // namespace model
} // namespace redis

#endif