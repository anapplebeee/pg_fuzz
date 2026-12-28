/// @file
/// @brief Live-catalog-driven random Redis command generator.

#ifndef REDIS_GENERATOR_HH
#define REDIS_GENERATOR_HH

#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "redis_catalog.hh"
#include "redis_model.hh"

namespace redis {
namespace gen {

struct command_step {
  std::string family;
  std::vector<std::string> args;
};

/// Commands implemented by the first-phase model/generator. The runner asks
/// COMMAND INFO for exactly these names and the generator only emits commands
/// present in the live catalog.
const std::vector<std::string> &implemented_commands();

class generator {
public:
  generator(const catalog &cat, std::uint64_t seed, std::string key_prefix);

  bool has_available_commands() const { return !available_.empty(); }
  const std::vector<std::string> &available_commands() const {
    return available_;
  }
  const std::vector<std::string> &key_pool() const { return keys_; }

  /// Remove skipped commands from the live-catalog available command set.
  void exclude_commands(const std::set<std::string> &excluded);

  std::vector<std::vector<std::string>> fixture_commands() const;

  /// Generate one next command. The model state drives key/type/member
  /// selection so both hit and WRONGTYPE/miss paths occur frequently.
  command_step next(const model::state &state);

private:
  const catalog &catalog_;
  std::mt19937_64 rng_;
  std::string prefix_;
  std::vector<std::string> keys_;
  std::vector<std::string> available_;

  std::uint64_t rand_u64();
  long long rand_int(long long lo, long long hi);
  bool chance(int percent);
  std::string random_bytes();
  std::string random_value();
  std::string random_int_string(long long lo, long long hi);
  const std::string &random_pool_key();
  std::string choose_key(const model::state &state, model::key_type type,
                         int prefer_percent = 75);
  std::string choose_existing_key(const model::state &state, int percent = 80);
  std::string choose_field_or_member(const model::state &state,
                                     const std::string &key,
                                     model::key_type type,
                                     int percent = 60);
  std::string choose_list_element(const model::state &state,
                                  const std::string &key, int percent = 60);
  std::string choose_integer_key(const model::state &state);

  command_step build(const std::string &cmd, const model::state &state);
};

} // namespace gen
} // namespace redis

#endif