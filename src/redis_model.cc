#include "redis_model.hh"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <limits>
#include <utility>

namespace redis {
namespace model {

namespace {

std::string upper_copy(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::toupper(c); });
  return s;
}

bool parse_arg_int(const std::string &text, long long &out)
{
  return state::parse_integer_string(text, out);
}

apply_result ok_reply(value v)
{
  apply_result res;
  res.valid = true;
  res.reply = std::move(v);
  return res;
}

apply_result error_reply(const std::string &text)
{
  apply_result res;
  res.valid = true;
  res.expect_error = true;
  res.reply = value::make_error(text);
  res.detail = text;
  return res;
}

apply_result invalid_command(const std::string &detail)
{
  apply_result res;
  res.valid = false;
  res.detail = detail;
  return res;
}

const entry *find_entry(const std::map<std::string, entry> &keys,
                        const std::string &key)
{
  auto it = keys.find(key);
  return it == keys.end() ? nullptr : &it->second;
}

apply_result wrongtype()
{
  return error_reply("WRONGTYPE Operation against a key holding the wrong kind of value");
}

bool check_existing_type(const std::map<std::string, entry> &keys,
                         const std::string &key, key_type expected,
                         apply_result &err)
{
  const entry *e = find_entry(keys, key);
  if (e && e->type != expected) {
    err = wrongtype();
    return false;
  }
  return true;
}

entry &upsert_type(std::map<std::string, entry> &keys, const std::string &key,
                   key_type type)
{
  auto it = keys.find(key);
  if (it == keys.end()) {
    entry e;
    e.type = type;
    return keys.emplace(key, std::move(e)).first->second;
  }
  it->second.type = type;
  return it->second;
}

void erase_if_empty(std::map<std::string, entry> &keys,
                    const std::string &key)
{
  auto it = keys.find(key);
  if (it == keys.end())
    return;
  const entry &e = it->second;
  switch (e.type) {
  case key_type::list:
    if (e.list.empty())
      keys.erase(it);
    break;
  case key_type::hash:
    if (e.hash.empty())
      keys.erase(it);
    break;
  case key_type::set:
    if (e.set.empty())
      keys.erase(it);
    break;
  case key_type::zset:
    if (e.zset.empty())
      keys.erase(it);
    break;
  default:
    break;
  }
}

bool normalize_range(long long size, long long start, long long stop,
                     long long &out_start, long long &out_stop)
{
  if (size <= 0)
    return false;
  __int128 s = start;
  __int128 e = stop;
  if (s < 0)
    s += size;
  if (e < 0)
    e += size;
  if (s < 0)
    s = 0;
  if (e < 0 || s > e || s >= size)
    return false;
  if (e >= size)
    e = size - 1;
  out_start = static_cast<long long>(s);
  out_stop = static_cast<long long>(e);
  return true;
}

std::vector<std::pair<long long, std::string>>
sorted_zset(const entry &e, bool reverse)
{
  std::vector<std::pair<long long, std::string>> items;
  items.reserve(e.zset.size());
  for (const auto &kv : e.zset)
    items.emplace_back(kv.second, kv.first);
  std::sort(items.begin(), items.end(), [reverse](const auto &a, const auto &b) {
    if (a.first != b.first)
      return reverse ? a.first > b.first : a.first < b.first;
    return reverse ? a.second > b.second : a.second < b.second;
  });
  return items;
}

} // namespace

const char *type_name(key_type type)
{
  switch (type) {
  case key_type::none: return "none";
  case key_type::string: return "string";
  case key_type::list: return "list";
  case key_type::hash: return "hash";
  case key_type::set: return "set";
  case key_type::zset: return "zset";
  }
  return "none";
}

bool state::parse_integer_string(const std::string &text, long long &out)
{
  if (text.empty())
    return false;
  if (text == "0") {
    out = 0;
    return true;
  }
  std::size_t pos = 0;
  bool neg = false;
  if (text[pos] == '-') {
    neg = true;
    ++pos;
  }
  if (pos >= text.size() || text[pos] < '1' || text[pos] > '9')
    return false; // Redis string2ll rejects '+', leading zeroes and "-0"
  __int128 acc = 0;
  for (; pos < text.size(); ++pos) {
    char c = text[pos];
    if (c < '0' || c > '9')
      return false;
    acc = acc * 10 + (c - '0');
    __int128 limit = static_cast<__int128>(
                         std::numeric_limits<long long>::max()) +
                     (neg ? 1 : 0);
    if (acc > limit)
      return false;
  }
  if (neg) {
    if (acc == static_cast<__int128>(std::numeric_limits<long long>::max()) + 1)
      out = std::numeric_limits<long long>::min();
    else
      out = -static_cast<long long>(acc);
  } else {
    out = static_cast<long long>(acc);
  }
  return true;
}

std::vector<std::string> state::keys_of_type(key_type type) const
{
  std::vector<std::string> out;
  for (const auto &kv : keys)
    if (kv.second.type == type)
      out.push_back(kv.first);
  return out;
}

std::vector<std::string> state::all_keys() const
{
  std::vector<std::string> out;
  out.reserve(keys.size());
  for (const auto &kv : keys)
    out.push_back(kv.first);
  return out;
}

apply_result state::apply(const std::vector<std::string> &args)
{
  if (args.empty())
    return invalid_command("empty command");
  std::string cmd = upper_copy(args[0]);

  // ---- protocol helpers -------------------------------------------------
  if (cmd == "PING") {
    if (args.size() == 1)
      return ok_reply(value::make_simple("PONG"));
    if (args.size() == 2)
      return ok_reply(value::make_bulk(args[1]));
    return invalid_command("PING arity");
  }
  if (cmd == "ECHO") {
    if (args.size() != 2)
      return invalid_command("ECHO arity");
    return ok_reply(value::make_bulk(args[1]));
  }

  // ---- key commands -----------------------------------------------------
  if (cmd == "DEL") {
    if (args.size() < 2)
      return invalid_command("DEL arity");
    long long removed = 0;
    for (std::size_t i = 1; i < args.size(); ++i)
      removed += static_cast<long long>(keys.erase(args[i]));
    return ok_reply(value::make_integer(removed));
  }
  if (cmd == "EXISTS") {
    if (args.size() < 2)
      return invalid_command("EXISTS arity");
    long long count = 0;
    for (std::size_t i = 1; i < args.size(); ++i)
      if (keys.find(args[i]) != keys.end())
        ++count;
    return ok_reply(value::make_integer(count));
  }
  if (cmd == "TYPE") {
    if (args.size() != 2)
      return invalid_command("TYPE arity");
    const entry *e = find_entry(keys, args[1]);
    return ok_reply(value::make_simple(e ? type_name(e->type) : "none"));
  }
  if (cmd == "RENAME" || cmd == "RENAMENX") {
    if (args.size() != 3)
      return invalid_command(cmd + " arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return error_reply("ERR no such key");
    bool nx = cmd == "RENAMENX";
    if (args[1] == args[2]) {
      // Redis replies OK for RENAME key key; RENAMENX returns 0 because the
      // destination exists (it is the same key).
      return nx ? ok_reply(value::make_integer(0))
                : ok_reply(value::make_simple("OK"));
    }
    if (nx && keys.find(args[2]) != keys.end())
      return ok_reply(value::make_integer(0));
    entry moved = std::move(it->second);
    keys.erase(it);
    keys[args[2]] = std::move(moved);
    return nx ? ok_reply(value::make_integer(1))
              : ok_reply(value::make_simple("OK"));
  }

  // ---- string commands --------------------------------------------------
  if (cmd == "SET") {
    if (args.size() != 3 && args.size() != 4)
      return invalid_command("SET arity");
    bool nx = false, xx = false;
    if (args.size() == 4) {
      std::string opt = upper_copy(args[3]);
      if (opt == "NX")
        nx = true;
      else if (opt == "XX")
        xx = true;
      else
        return invalid_command("SET option must be NX or XX");
    }
    bool exists = keys.find(args[1]) != keys.end();
    if ((nx && exists) || (xx && !exists))
      return ok_reply(value::make_nil());
    entry e;
    e.type = key_type::string;
    e.str = args[2];
    keys[args[1]] = std::move(e);
    return ok_reply(value::make_simple("OK"));
  }
  if (cmd == "GET") {
    if (args.size() != 2)
      return invalid_command("GET arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_nil());
    if (e->type != key_type::string)
      return wrongtype();
    return ok_reply(value::make_bulk(e->str));
  }
  if (cmd == "STRLEN") {
    if (args.size() != 2)
      return invalid_command("STRLEN arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::string)
      return wrongtype();
    return ok_reply(value::make_integer(static_cast<long long>(e->str.size())));
  }
  if (cmd == "APPEND") {
    if (args.size() != 3)
      return invalid_command("APPEND arity");
    apply_result err;
    if (!check_existing_type(keys, args[1], key_type::string, err))
      return err;
    entry &e = upsert_type(keys, args[1], key_type::string);
    e.str.append(args[2]);
    return ok_reply(value::make_integer(static_cast<long long>(e.str.size())));
  }
  if (cmd == "INCR" || cmd == "DECR" || cmd == "INCRBY" || cmd == "DECRBY") {
    bool by = cmd == "INCRBY" || cmd == "DECRBY";
    if (args.size() != (by ? 3u : 2u))
      return invalid_command(cmd + " arity");
    __int128 delta = 0;
    if (cmd == "INCR") {
      delta = 1;
    } else if (cmd == "DECR") {
      delta = -1;
    } else {
      long long inc = 0;
      if (!parse_arg_int(args[2], inc))
        return error_reply("ERR value is not an integer or out of range");
      // Redis checks the decrement argument before key lookup/type checking:
      // DECRBY rejects LLONG_MIN even when the mathematical result fits.
      if (cmd == "DECRBY" && inc == std::numeric_limits<long long>::min())
        return error_reply("ERR decrement would overflow");
      delta = cmd == "INCRBY" ? static_cast<__int128>(inc)
                              : -static_cast<__int128>(inc);
    }
    apply_result err;
    if (!check_existing_type(keys, args[1], key_type::string, err))
      return err;
    __int128 current = 0;
    const entry *e = find_entry(keys, args[1]);
    if (e) {
      long long parsed = 0;
      if (!parse_integer_string(e->str, parsed))
        return error_reply("ERR value is not an integer or out of range");
      current = parsed;
    }
    __int128 next = current + delta;
    if (next < std::numeric_limits<long long>::min() ||
        next > std::numeric_limits<long long>::max())
      return error_reply("ERR increment or decrement would overflow");
    entry &dst = upsert_type(keys, args[1], key_type::string);
    dst.str = std::to_string(static_cast<long long>(next));
    return ok_reply(value::make_integer(static_cast<long long>(next)));
  }

  // ---- list commands ----------------------------------------------------
  if (cmd == "LPUSH" || cmd == "RPUSH") {
    if (args.size() < 3)
      return invalid_command(cmd + " arity");
    apply_result err;
    if (!check_existing_type(keys, args[1], key_type::list, err))
      return err;
    entry &e = upsert_type(keys, args[1], key_type::list);
    for (std::size_t i = 2; i < args.size(); ++i) {
      if (cmd == "LPUSH")
        e.list.insert(e.list.begin(), args[i]);
      else
        e.list.push_back(args[i]);
    }
    return ok_reply(value::make_integer(static_cast<long long>(e.list.size())));
  }
  if (cmd == "LPOP" || cmd == "RPOP") {
    if (args.size() != 2)
      return invalid_command(cmd + " arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return ok_reply(value::make_nil());
    if (it->second.type != key_type::list)
      return wrongtype();
    entry &e = it->second;
    std::string popped = cmd == "LPOP" ? e.list.front() : e.list.back();
    if (cmd == "LPOP")
      e.list.erase(e.list.begin());
    else
      e.list.pop_back();
    erase_if_empty(keys, args[1]);
    return ok_reply(value::make_bulk(std::move(popped)));
  }
  if (cmd == "LLEN") {
    if (args.size() != 2)
      return invalid_command("LLEN arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::list)
      return wrongtype();
    return ok_reply(value::make_integer(static_cast<long long>(e->list.size())));
  }
  if (cmd == "LINDEX") {
    if (args.size() != 3)
      return invalid_command("LINDEX arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_nil());
    if (e->type != key_type::list)
      return wrongtype();
    long long idx = 0;
    if (!parse_arg_int(args[2], idx))
      return error_reply("ERR value is not an integer or out of range");
    long long size = static_cast<long long>(e->list.size());
    if (idx < 0)
      idx += size;
    if (idx < 0 || idx >= size)
      return ok_reply(value::make_nil());
    return ok_reply(
        value::make_bulk(e->list[static_cast<std::size_t>(idx)]));
  }
  if (cmd == "LRANGE") {
    if (args.size() != 4)
      return invalid_command("LRANGE arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_array());
    if (e->type != key_type::list)
      return wrongtype();
    long long start = 0, stop = 0;
    if (!parse_arg_int(args[2], start) || !parse_arg_int(args[3], stop))
      return error_reply("ERR value is not an integer or out of range");
    long long lo = 0, hi = 0;
    value arr = value::make_array();
    if (normalize_range(static_cast<long long>(e->list.size()), start, stop,
                        lo, hi)) {
      for (long long i = lo; i <= hi; ++i)
        arr.elements.push_back(
            value::make_bulk(e->list[static_cast<std::size_t>(i)]));
    }
    return ok_reply(std::move(arr));
  }
  if (cmd == "LSET") {
    if (args.size() != 4)
      return invalid_command("LSET arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return error_reply("ERR no such key");
    if (it->second.type != key_type::list)
      return wrongtype();
    long long idx = 0;
    if (!parse_arg_int(args[2], idx))
      return error_reply("ERR value is not an integer or out of range");
    long long size = static_cast<long long>(it->second.list.size());
    if (idx < 0)
      idx += size;
    if (idx < 0 || idx >= size)
      return error_reply("ERR index out of range");
    it->second.list[static_cast<std::size_t>(idx)] = args[3];
    return ok_reply(value::make_simple("OK"));
  }
  if (cmd == "LREM") {
    if (args.size() != 4)
      return invalid_command("LREM arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return ok_reply(value::make_integer(0));
    if (it->second.type != key_type::list)
      return wrongtype();
    long long count = 0;
    if (!parse_arg_int(args[2], count))
      return error_reply("ERR value is not an integer or out of range");
    auto &list = it->second.list;
    const std::string &needle = args[3];
    long long removed = 0;
    if (count > 0) {
      for (auto lit = list.begin();
           lit != list.end() && removed < count;) {
        if (*lit == needle) {
          lit = list.erase(lit);
          ++removed;
        } else {
          ++lit;
        }
      }
    } else if (count < 0) {
      long long limit = count == std::numeric_limits<long long>::min()
                            ? std::numeric_limits<long long>::max()
                            : -count;
      auto lit = list.end();
      while (lit != list.begin() && removed < limit) {
        auto cur = std::prev(lit);
        if (*cur == needle) {
          lit = list.erase(cur);
          ++removed;
        } else {
          lit = cur;
        }
      }
    } else {
      for (auto lit = list.begin(); lit != list.end();) {
        if (*lit == needle) {
          lit = list.erase(lit);
          ++removed;
        } else {
          ++lit;
        }
      }
    }
    erase_if_empty(keys, args[1]);
    return ok_reply(value::make_integer(removed));
  }

  // ---- hash commands ----------------------------------------------------
  if (cmd == "HSET") {
    if (args.size() < 4 || (args.size() - 2) % 2 != 0)
      return invalid_command("HSET arity");
    apply_result err;
    if (!check_existing_type(keys, args[1], key_type::hash, err))
      return err;
    entry &e = upsert_type(keys, args[1], key_type::hash);
    long long added = 0;
    for (std::size_t i = 2; i < args.size(); i += 2) {
      auto [it, inserted] = e.hash.emplace(args[i], args[i + 1]);
      if (inserted)
        ++added;
      else
        it->second = args[i + 1];
    }
    return ok_reply(value::make_integer(added));
  }
  if (cmd == "HGET") {
    if (args.size() != 3)
      return invalid_command("HGET arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_nil());
    if (e->type != key_type::hash)
      return wrongtype();
    auto it = e->hash.find(args[2]);
    if (it == e->hash.end())
      return ok_reply(value::make_nil());
    return ok_reply(value::make_bulk(it->second));
  }
  if (cmd == "HDEL") {
    if (args.size() < 3)
      return invalid_command("HDEL arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return ok_reply(value::make_integer(0));
    if (it->second.type != key_type::hash)
      return wrongtype();
    long long removed = 0;
    for (std::size_t i = 2; i < args.size(); ++i)
      removed += static_cast<long long>(it->second.hash.erase(args[i]));
    erase_if_empty(keys, args[1]);
    return ok_reply(value::make_integer(removed));
  }
  if (cmd == "HEXISTS") {
    if (args.size() != 3)
      return invalid_command("HEXISTS arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::hash)
      return wrongtype();
    return ok_reply(value::make_integer(
        e->hash.find(args[2]) != e->hash.end() ? 1 : 0));
  }
  if (cmd == "HLEN") {
    if (args.size() != 2)
      return invalid_command("HLEN arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::hash)
      return wrongtype();
    return ok_reply(value::make_integer(static_cast<long long>(e->hash.size())));
  }
  if (cmd == "HSTRLEN") {
    if (args.size() != 3)
      return invalid_command("HSTRLEN arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::hash)
      return wrongtype();
    auto it = e->hash.find(args[2]);
    if (it == e->hash.end())
      return ok_reply(value::make_integer(0));
    return ok_reply(
        value::make_integer(static_cast<long long>(it->second.size())));
  }

  // ---- set commands -----------------------------------------------------
  if (cmd == "SADD") {
    if (args.size() < 3)
      return invalid_command("SADD arity");
    apply_result err;
    if (!check_existing_type(keys, args[1], key_type::set, err))
      return err;
    entry &e = upsert_type(keys, args[1], key_type::set);
    long long added = 0;
    for (std::size_t i = 2; i < args.size(); ++i)
      if (e.set.insert(args[i]).second)
        ++added;
    return ok_reply(value::make_integer(added));
  }
  if (cmd == "SREM") {
    if (args.size() < 3)
      return invalid_command("SREM arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return ok_reply(value::make_integer(0));
    if (it->second.type != key_type::set)
      return wrongtype();
    long long removed = 0;
    for (std::size_t i = 2; i < args.size(); ++i)
      removed += static_cast<long long>(it->second.set.erase(args[i]));
    erase_if_empty(keys, args[1]);
    return ok_reply(value::make_integer(removed));
  }
  if (cmd == "SISMEMBER") {
    if (args.size() != 3)
      return invalid_command("SISMEMBER arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::set)
      return wrongtype();
    return ok_reply(value::make_integer(
        e->set.find(args[2]) != e->set.end() ? 1 : 0));
  }
  if (cmd == "SCARD") {
    if (args.size() != 2)
      return invalid_command("SCARD arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::set)
      return wrongtype();
    return ok_reply(value::make_integer(static_cast<long long>(e->set.size())));
  }

  // ---- sorted set commands ---------------------------------------------
  if (cmd == "ZADD") {
    if (args.size() < 4 || (args.size() - 2) % 2 != 0)
      return invalid_command("ZADD arity");
    apply_result err;
    if (!check_existing_type(keys, args[1], key_type::zset, err))
      return err;
    std::vector<std::pair<long long, std::string>> pairs;
    pairs.reserve((args.size() - 2) / 2);
    for (std::size_t i = 2; i < args.size(); i += 2) {
      long long score = 0;
      if (!parse_arg_int(args[i], score))
        return error_reply("ERR value is not a valid float");
      pairs.emplace_back(score, args[i + 1]);
    }
    entry &e = upsert_type(keys, args[1], key_type::zset);
    long long added = 0;
    for (const auto &p : pairs) {
      auto [it, inserted] = e.zset.emplace(p.second, p.first);
      if (inserted)
        ++added;
      else
        it->second = p.first;
    }
    return ok_reply(value::make_integer(added));
  }
  if (cmd == "ZREM") {
    if (args.size() < 3)
      return invalid_command("ZREM arity");
    auto it = keys.find(args[1]);
    if (it == keys.end())
      return ok_reply(value::make_integer(0));
    if (it->second.type != key_type::zset)
      return wrongtype();
    long long removed = 0;
    for (std::size_t i = 2; i < args.size(); ++i)
      removed += static_cast<long long>(it->second.zset.erase(args[i]));
    erase_if_empty(keys, args[1]);
    return ok_reply(value::make_integer(removed));
  }
  if (cmd == "ZCARD") {
    if (args.size() != 2)
      return invalid_command("ZCARD arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_integer(0));
    if (e->type != key_type::zset)
      return wrongtype();
    return ok_reply(value::make_integer(static_cast<long long>(e->zset.size())));
  }
  if (cmd == "ZSCORE") {
    if (args.size() != 3)
      return invalid_command("ZSCORE arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_nil());
    if (e->type != key_type::zset)
      return wrongtype();
    auto it = e->zset.find(args[2]);
    if (it == e->zset.end())
      return ok_reply(value::make_nil());
    return ok_reply(value::make_bulk(std::to_string(it->second)));
  }
  if (cmd == "ZRANK" || cmd == "ZREVRANK") {
    if (args.size() != 3)
      return invalid_command(cmd + " arity");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_nil());
    if (e->type != key_type::zset)
      return wrongtype();
    if (e->zset.find(args[2]) == e->zset.end())
      return ok_reply(value::make_nil());
    auto items = sorted_zset(*e, cmd == "ZREVRANK");
    for (std::size_t i = 0; i < items.size(); ++i)
      if (items[i].second == args[2])
        return ok_reply(value::make_integer(static_cast<long long>(i)));
    return ok_reply(value::make_nil());
  }
  if (cmd == "ZRANGE") {
    if (args.size() != 4)
      return invalid_command("ZRANGE arity (WITHSCORES unsupported by model)");
    const entry *e = find_entry(keys, args[1]);
    if (!e)
      return ok_reply(value::make_array());
    if (e->type != key_type::zset)
      return wrongtype();
    long long start = 0, stop = 0;
    if (!parse_arg_int(args[2], start) || !parse_arg_int(args[3], stop))
      return error_reply("ERR value is not an integer or out of range");
    auto items = sorted_zset(*e, false);
    long long lo = 0, hi = 0;
    value arr = value::make_array();
    if (normalize_range(static_cast<long long>(items.size()), start, stop,
                        lo, hi)) {
      for (long long i = lo; i <= hi; ++i)
        arr.elements.push_back(
            value::make_bulk(items[static_cast<std::size_t>(i)].second));
    }
    return ok_reply(std::move(arr));
  }

  return invalid_command("unsupported Redis command in model: " + cmd);
}

} // namespace model
} // namespace redis