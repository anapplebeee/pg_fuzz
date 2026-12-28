#include "redis_generator.hh"

#include <algorithm>
#include <cctype>
#include <set>

namespace redis {
namespace gen {

const std::vector<std::string> &implemented_commands()
{
  static const std::vector<std::string> cmds = {
      // protocol
      "PING", "ECHO",
      // key
      "DEL", "EXISTS", "TYPE", "RENAME", "RENAMENX",
      // string
      "SET", "GET", "STRLEN", "APPEND", "INCR", "DECR", "INCRBY", "DECRBY",
      // list
      "LPUSH", "RPUSH", "LPOP", "RPOP", "LLEN", "LINDEX", "LRANGE", "LSET",
      "LREM",
      // hash
      "HSET", "HGET", "HDEL", "HEXISTS", "HLEN", "HSTRLEN",
      // set
      "SADD", "SREM", "SISMEMBER", "SCARD",
      // sorted set
      "ZADD", "ZREM", "ZCARD", "ZSCORE", "ZRANK", "ZREVRANK", "ZRANGE",
  };
  return cmds;
}

namespace {

std::string family_for(const std::string &cmd)
{
  if (cmd == "PING" || cmd == "ECHO")
    return "redis.protocol";
  if (cmd == "DEL" || cmd == "EXISTS" || cmd == "TYPE" ||
      cmd == "RENAME" || cmd == "RENAMENX")
    return "redis.key";
  if (cmd == "SET" || cmd == "GET" || cmd == "STRLEN" || cmd == "APPEND" ||
      cmd == "INCR" || cmd == "DECR" || cmd == "INCRBY" || cmd == "DECRBY")
    return "redis.string";
  if (cmd == "LPUSH" || cmd == "RPUSH" || cmd == "LPOP" || cmd == "RPOP" ||
      cmd == "LLEN" || cmd == "LINDEX" || cmd == "LRANGE" || cmd == "LSET" ||
      cmd == "LREM")
    return "redis.list";
  if (cmd == "HSET" || cmd == "HGET" || cmd == "HDEL" ||
      cmd == "HEXISTS" || cmd == "HLEN" || cmd == "HSTRLEN")
    return "redis.hash";
  if (cmd == "SADD" || cmd == "SREM" || cmd == "SISMEMBER" || cmd == "SCARD")
    return "redis.set";
  if (cmd == "ZADD" || cmd == "ZREM" || cmd == "ZCARD" || cmd == "ZSCORE" ||
      cmd == "ZRANK" || cmd == "ZREVRANK" || cmd == "ZRANGE")
    return "redis.zset";
  return "redis.unknown";
}

} // namespace

generator::generator(const catalog &cat, std::uint64_t seed,
                     std::string key_prefix)
    : catalog_(cat), rng_(seed), prefix_(std::move(key_prefix))
{
  keys_.reserve(25);
  for (const char *suffix : {":f:string", ":f:list", ":f:hash", ":f:set",
                             ":f:zset"})
    keys_.push_back(prefix_ + suffix);
  for (int i = 0; i < 20; ++i)
    keys_.push_back(prefix_ + ":k:" + std::to_string(i));
  for (const auto &cmd : implemented_commands()) {
    if (catalog_.has(cmd))
      available_.push_back(cmd);
  }
}

std::uint64_t generator::rand_u64()
{
  return rng_();
}

long long generator::rand_int(long long lo, long long hi)
{
  if (hi <= lo)
    return lo;
  std::uniform_int_distribution<long long> dist(lo, hi);
  return dist(rng_);
}

bool generator::chance(int percent)
{
  return static_cast<int>(rand_u64() % 100) < percent;
}

std::string generator::random_bytes()
{
  int len = static_cast<int>(rand_int(0, 48));
  if (chance(12))
    len = static_cast<int>(rand_int(64, 128));
  std::string out;
  out.reserve(static_cast<std::size_t>(len));
  int mode = static_cast<int>(rand_int(0, 9));
  static const char printable[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
      "-_:./@+=!?*()[]{}'\"\\ ";
  for (int i = 0; i < len; ++i) {
    unsigned char c = 0;
    if (mode < 6) {
      c = static_cast<unsigned char>(
          printable[rand_int(0, static_cast<long long>(sizeof(printable) - 2))]);
    } else if (mode < 9) {
      c = static_cast<unsigned char>(rand_int(0, 255));
    } else {
      // Explicitly include CR/LF/NUL bytes for RESP framing checks.
      static const unsigned char tricky[] = {0, 1, '\r', '\n', '\t', 0x7f,
                                             0x80, 0xff, 'a', 'b', ' '};
      c = tricky[rand_int(0, static_cast<long long>(sizeof(tricky) - 1))];
    }
    out.push_back(static_cast<char>(c));
  }
  return out;
}

std::string generator::random_value()
{
  int choice = static_cast<int>(rand_int(0, 19));
  if (choice < 4)
    return random_int_string(-1000, 1000);
  if (choice == 4)
    return std::string();
  if (choice == 5)
    return std::string("line1\r\nline2\x00tail");
  if (choice == 6)
    return std::string("9223372036854775807");
  if (choice == 7)
    return std::string("-9223372036854775808");
  return random_bytes();
}

std::string generator::random_int_string(long long lo, long long hi)
{
  return std::to_string(rand_int(lo, hi));
}

const std::string &generator::random_pool_key()
{
  std::size_t idx = static_cast<std::size_t>(rand_int(0, static_cast<long long>(keys_.size() - 1)));
  return keys_[idx];
}

std::string generator::choose_key(const model::state &state,
                                  model::key_type type, int prefer_percent)
{
  auto typed = state.keys_of_type(type);
  if (!typed.empty() && chance(prefer_percent))
    return typed[static_cast<std::size_t>(
        rand_int(0, static_cast<long long>(typed.size() - 1)))];
  return random_pool_key();
}

std::string generator::choose_existing_key(const model::state &state,
                                           int percent)
{
  auto all = state.all_keys();
  if (!all.empty() && chance(percent))
    return all[static_cast<std::size_t>(
        rand_int(0, static_cast<long long>(all.size() - 1)))];
  return random_pool_key();
}

std::string generator::choose_field_or_member(const model::state &state,
                                              const std::string &key,
                                              model::key_type type,
                                              int percent)
{
  auto it = state.keys.find(key);
  if (it != state.keys.end() && it->second.type == type && chance(percent)) {
    std::vector<std::string> candidates;
    if (type == model::key_type::hash) {
      for (const auto &kv : it->second.hash)
        candidates.push_back(kv.first);
    } else if (type == model::key_type::set) {
      for (const auto &m : it->second.set)
        candidates.push_back(m);
    } else if (type == model::key_type::zset) {
      for (const auto &kv : it->second.zset)
        candidates.push_back(kv.first);
    }
    if (!candidates.empty()) {
      return candidates[static_cast<std::size_t>(
          rand_int(0, static_cast<long long>(candidates.size() - 1)))];
    }
  }
  return random_bytes();
}

std::string generator::choose_list_element(const model::state &state,
                                           const std::string &key,
                                           int percent)
{
  auto it = state.keys.find(key);
  if (it != state.keys.end() && it->second.type == model::key_type::list &&
      !it->second.list.empty() && chance(percent)) {
    return it->second.list[static_cast<std::size_t>(
        rand_int(0, static_cast<long long>(it->second.list.size() - 1)))];
  }
  return random_bytes();
}

std::string generator::choose_integer_key(const model::state &state)
{
  std::vector<std::string> integer_keys;
  for (const auto &kv : state.keys) {
    long long ignored = 0;
    if (kv.second.type == model::key_type::string &&
        model::state::parse_integer_string(kv.second.str, ignored))
      integer_keys.push_back(kv.first);
  }
  if (!integer_keys.empty() && chance(65))
    return integer_keys[static_cast<std::size_t>(
        rand_int(0, static_cast<long long>(integer_keys.size() - 1)))];
  return choose_key(state, model::key_type::string, 65);
}

void generator::exclude_commands(const std::set<std::string> &excluded)
{
  std::set<std::string> normalized;
  for (const auto &name : excluded) {
    std::string up = name;
    for (char &c : up)
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    normalized.insert(std::move(up));
  }
  available_.erase(
      std::remove_if(available_.begin(), available_.end(),
                     [&](const std::string &cmd) {
                       return normalized.count(cmd) != 0;
                     }),
      available_.end());
}

std::vector<std::vector<std::string>> generator::fixture_commands() const
{
  return {
      {"SET", keys_[0], "fixture-string-value"},
      {"RPUSH", keys_[1], "alpha", "beta", "gamma"},
      {"HSET", keys_[2], "field1", "value1", "field2", "value2"},
      {"SADD", keys_[3], "a", "b", "c"},
      {"ZADD", keys_[4], "1", "one", "2", "two"},
  };
}

command_step generator::next(const model::state &state)
{
  if (available_.empty()) {
    command_step empty;
    empty.family = "redis.none";
    return empty;
  }
  std::size_t idx = static_cast<std::size_t>(
      rand_int(0, static_cast<long long>(available_.size() - 1)));
  const std::string &cmd = available_[idx];
  return build(cmd, state);
}

command_step generator::build(const std::string &cmd,
                              const model::state &state)
{
  command_step step;
  step.family = family_for(cmd);
  step.args.push_back(cmd);

  if (cmd == "PING") {
    if (chance(75)) {
      // no payload
    } else {
      step.args.push_back(random_bytes());
    }
    return step;
  }
  if (cmd == "ECHO") {
    step.args.push_back(random_value());
    return step;
  }
  if (cmd == "DEL" || cmd == "EXISTS") {
    int n = static_cast<int>(rand_int(1, 3));
    for (int i = 0; i < n; ++i)
      step.args.push_back(random_pool_key());
    return step;
  }
  if (cmd == "TYPE") {
    step.args.push_back(random_pool_key());
    return step;
  }
  if (cmd == "RENAME" || cmd == "RENAMENX") {
    std::string src = choose_existing_key(state, 85);
    std::string dst = random_pool_key();
    if (dst == src) {
      // Ensure the two key arguments differ; same-key RENAME has its own
      // special case and is not the main target here.
      for (const auto &candidate : keys_) {
        if (candidate != src) {
          dst = candidate;
          break;
        }
      }
    }
    step.args.push_back(src);
    step.args.push_back(dst);
    return step;
  }
  if (cmd == "SET") {
    std::string key = random_pool_key();
    step.args.push_back(key);
    step.args.push_back(random_value());
    if (chance(30))
      step.args.push_back(chance(50) ? "NX" : "XX");
    return step;
  }
  if (cmd == "GET" || cmd == "STRLEN" || cmd == "APPEND") {
    std::string key = choose_key(state, model::key_type::string, 80);
    step.args.push_back(key);
    if (cmd == "APPEND")
      step.args.push_back(random_bytes());
    return step;
  }
  if (cmd == "INCR" || cmd == "DECR") {
    step.args.push_back(choose_integer_key(state));
    return step;
  }
  if (cmd == "INCRBY" || cmd == "DECRBY") {
    step.args.push_back(choose_integer_key(state));
    if (chance(5)) {
      // Exercise 64-bit boundary arithmetic and overflow handling.
      step.args.push_back(chance(50) ? std::string("9223372036854775807")
                                     : std::string("-9223372036854775808"));
    } else {
      step.args.push_back(random_int_string(-100, 100));
    }
    return step;
  }
  if (cmd == "LPUSH" || cmd == "RPUSH") {
    step.args.push_back(choose_key(state, model::key_type::list, 70));
    int n = static_cast<int>(rand_int(1, 4));
    std::string previous;
    for (int i = 0; i < n; ++i) {
      std::string value;
      if (i > 0 && chance(30))
        value = previous;
      else
        value = random_bytes();
      if (i == 0)
        previous = value;
      step.args.push_back(value);
    }
    return step;
  }
  if (cmd == "LPOP" || cmd == "RPOP" || cmd == "LLEN") {
    step.args.push_back(choose_key(state, model::key_type::list, 80));
    return step;
  }
  if (cmd == "LINDEX") {
    step.args.push_back(choose_key(state, model::key_type::list, 80));
    step.args.push_back(random_int_string(-8, 8));
    return step;
  }
  if (cmd == "LRANGE") {
    step.args.push_back(choose_key(state, model::key_type::list, 80));
    step.args.push_back(random_int_string(-8, 8));
    step.args.push_back(random_int_string(-8, 8));
    return step;
  }
  if (cmd == "LSET") {
    step.args.push_back(choose_key(state, model::key_type::list, 80));
    step.args.push_back(random_int_string(-5, 5));
    step.args.push_back(random_bytes());
    return step;
  }
  if (cmd == "LREM") {
    std::string key = choose_key(state, model::key_type::list, 80);
    step.args.push_back(key);
    step.args.push_back(random_int_string(-3, 3));
    step.args.push_back(choose_list_element(state, key, 60));
    return step;
  }
  if (cmd == "HSET") {
    std::string key = choose_key(state, model::key_type::hash, 70);
    step.args.push_back(key);
    int n = static_cast<int>(rand_int(1, 3));
    for (int i = 0; i < n; ++i) {
      std::string field;
      if (chance(35))
        field = choose_field_or_member(state, key, model::key_type::hash, 70);
      else
        field = random_bytes();
      step.args.push_back(field);
      step.args.push_back(random_bytes());
    }
    return step;
  }
  if (cmd == "HGET" || cmd == "HEXISTS" || cmd == "HSTRLEN" || cmd == "HDEL") {
    std::string key = choose_key(state, model::key_type::hash, 80);
    step.args.push_back(key);
    int n = cmd == "HDEL" ? static_cast<int>(rand_int(1, 3)) : 1;
    for (int i = 0; i < n; ++i)
      step.args.push_back(
          choose_field_or_member(state, key, model::key_type::hash, 60));
    return step;
  }
  if (cmd == "HLEN") {
    step.args.push_back(choose_key(state, model::key_type::hash, 80));
    return step;
  }
  if (cmd == "SADD") {
    std::string key = choose_key(state, model::key_type::set, 70);
    step.args.push_back(key);
    int n = static_cast<int>(rand_int(1, 4));
    std::string first;
    for (int i = 0; i < n; ++i) {
      std::string member;
      if (i > 0 && chance(20))
        member = first;
      else if (chance(35))
        member = choose_field_or_member(state, key, model::key_type::set, 70);
      else
        member = random_bytes();
      if (i == 0)
        first = member;
      step.args.push_back(member);
    }
    return step;
  }
  if (cmd == "SREM" || cmd == "SISMEMBER") {
    std::string key = choose_key(state, model::key_type::set, 80);
    step.args.push_back(key);
    int n = cmd == "SREM" ? static_cast<int>(rand_int(1, 3)) : 1;
    for (int i = 0; i < n; ++i)
      step.args.push_back(
          choose_field_or_member(state, key, model::key_type::set, 60));
    return step;
  }
  if (cmd == "SCARD") {
    step.args.push_back(choose_key(state, model::key_type::set, 80));
    return step;
  }
  if (cmd == "ZADD") {
    std::string key = choose_key(state, model::key_type::zset, 70);
    step.args.push_back(key);
    int n = static_cast<int>(rand_int(1, 4));
    std::string first;
    for (int i = 0; i < n; ++i) {
      std::string member;
      if (i > 0 && chance(20))
        member = first;
      else if (chance(40))
        member = choose_field_or_member(state, key, model::key_type::zset, 75);
      else
        member = random_bytes();
      if (i == 0)
        first = member;
      step.args.push_back(random_int_string(-10, 10));
      step.args.push_back(member);
    }
    return step;
  }
  if (cmd == "ZREM") {
    std::string key = choose_key(state, model::key_type::zset, 80);
    step.args.push_back(key);
    int n = static_cast<int>(rand_int(1, 3));
    for (int i = 0; i < n; ++i)
      step.args.push_back(
          choose_field_or_member(state, key, model::key_type::zset, 60));
    return step;
  }
  if (cmd == "ZCARD") {
    step.args.push_back(choose_key(state, model::key_type::zset, 80));
    return step;
  }
  if (cmd == "ZSCORE" || cmd == "ZRANK" || cmd == "ZREVRANK") {
    std::string key = choose_key(state, model::key_type::zset, 80);
    step.args.push_back(key);
    step.args.push_back(
        choose_field_or_member(state, key, model::key_type::zset, 60));
    return step;
  }
  if (cmd == "ZRANGE") {
    step.args.push_back(choose_key(state, model::key_type::zset, 80));
    step.args.push_back(random_int_string(-8, 8));
    step.args.push_back(random_int_string(-8, 8));
    return step;
  }

  // Should be unreachable because available_ is a subset of implemented_commands.
  step.family = "redis.unknown";
  return step;
}

} // namespace gen
} // namespace redis