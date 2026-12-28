#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "redis_catalog.hh"
#include "redis_generator.hh"
#include "redis_model.hh"
#include "redis_protocol.hh"
#include "skip_filter.hh"

using namespace redis;

static int failures = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n";               \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

#define CHECK_EQ(actual, expected)                                             \
  do {                                                                         \
    auto _a = (actual);                                                        \
    auto _e = (expected);                                                      \
    if (!(_a == _e)) {                                                         \
      std::cerr << "FAIL line " << __LINE__ << ": " #actual " == " #expected   \
                << " (got " << _a << ", expected " << _e << ")\n";            \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

static value simple(const std::string &s) { return value::make_simple(s); }
static value bulk(const std::string &s) { return value::make_bulk(s); }
static value integer(long long n) { return value::make_integer(n); }
static value nil() { return value::make_nil(); }
static value error(const std::string &s) { return value::make_error(s); }
static value arr(std::vector<value> items) {
  return value::make_array(std::move(items));
}

static void test_resp_codec()
{
  const std::vector<std::string> cmd = {"SET", std::string("key\r\n\0x", 7),
                                        ""};
  const std::string wire = encode_command(cmd);
  std::string expected = "*3\r\n$3\r\nSET\r\n$7\r\nkey\r\n";
  expected.push_back('\0');
  expected += "x\r\n$0\r\n\r\n";
  CHECK_EQ(wire, expected);

  parse_result pr = parse_reply("+OK\r\nrest");
  CHECK(pr.state == parse_result::status::ok);
  CHECK_EQ(pr.consumed, std::size_t(5));
  CHECK(pr.reply.kind == value_kind::simple_string);
  CHECK_EQ(pr.reply.text, "OK");

  pr = parse_reply("-WRONGTYPE bad thing\r\n");
  CHECK(pr.state == parse_result::status::ok);
  CHECK(pr.reply.is_error());
  CHECK_EQ(error_prefix(pr.reply.text), "WRONGTYPE");

  pr = parse_reply(":12345\r\n");
  CHECK(pr.state == parse_result::status::ok);
  CHECK_EQ(static_cast<int>(pr.reply.kind),
           static_cast<int>(value_kind::integer));
  CHECK_EQ(pr.reply.integer, 12345LL);

  pr = parse_reply("$-1\r\n");
  CHECK(pr.state == parse_result::status::ok);
  CHECK(pr.reply.is_nil());

  pr = parse_reply("*-1\r\n");
  CHECK(pr.state == parse_result::status::ok);
  CHECK(pr.reply.is_nil());

  std::string binary_bulk = "$7\r\nab\r\n";
  binary_bulk.push_back('\0');
  binary_bulk += "cd\r\n";
  pr = parse_reply(binary_bulk);
  CHECK(pr.state == parse_result::status::ok);
  CHECK(pr.reply.kind == value_kind::bulk_string);
  CHECK_EQ(pr.reply.text.size(), std::size_t(7));
  CHECK(pr.reply.text == std::string("ab\r\n\0cd", 7));

  // Incremental / incomplete parsing.
  pr = parse_reply("$5\r\nab");
  CHECK(pr.state == parse_result::status::need_more);
  pr = parse_reply("$5\r\nabcdefgh");
  CHECK(pr.state == parse_result::status::protocol_error);
  pr = parse_reply("*2\r\n+OK\r\n$3\r\nabc\r\n");
  CHECK(pr.state == parse_result::status::ok);
  CHECK_EQ(static_cast<int>(pr.reply.kind),
           static_cast<int>(value_kind::array));
  CHECK_EQ(pr.reply.elements.size(), std::size_t(2));
  CHECK_EQ(pr.reply.elements[1].text, "abc");
  pr = parse_reply("*2\r\n:1\r\n");
  CHECK(pr.state == parse_result::status::need_more);
  pr = parse_reply("?bogus\r\n");
  CHECK(pr.state == parse_result::status::protocol_error);
  pr = parse_reply("$2\r\nabc\r\n");
  CHECK(pr.state == parse_result::status::protocol_error);
  pr = parse_reply("$99999999999\r\n");
  CHECK(pr.state == parse_result::status::protocol_error);
  std::string expected_encoded = "*4\r\n+OK\r\n$4\r\na\r\n";
  expected_encoded.push_back('\0');
  expected_encoded += "\r\n:-5\r\n$-1\r\n";
  CHECK_EQ(encode_value(arr({simple("OK"), bulk(std::string("a\r\n\0", 4)),
                             integer(-5), nil()})),
           expected_encoded);
}

static void test_reply_compare_and_format()
{
  CHECK(replies_equal(error("WRONGTYPE one"), error("WRONGTYPE two")));
  CHECK(!replies_equal(error("WRONGTYPE one"), error("ERR two")));
  CHECK(replies_equal(nil(), nil()));
  CHECK(replies_equal(bulk("a"), bulk("a")));
  CHECK(!replies_equal(bulk("a"), simple("a")));
  CHECK(replies_equal(arr({integer(1), bulk("x")}),
                      arr({integer(1), bulk("x")})));
  CHECK(!replies_equal(arr({integer(1)}), arr({integer(2)})));
  CHECK_EQ(escape_bytes(std::string("a\r\n\0\"\\", 6)),
           "\"a\\r\\n\\x00\\\"\\\\\"");
  CHECK_EQ(format_command({"SET", "a b", std::string("x\0", 2)}),
           "SET \"a b\" \"x\\x00\"");
  CHECK_EQ(format_value(arr({integer(1), bulk("x")})), "[:1,$\"x\"]");
  CHECK_EQ(reply_preview(bulk("abcdef"), 8), "$\"abc...");
}

static void test_uri()
{
  uri u;
  std::string err;
  CHECK(parse_uri("redis://127.0.0.1:6380/2", u, err));
  CHECK_EQ(u.host, "127.0.0.1");
  CHECK_EQ(u.port, 6380);
  CHECK_EQ(u.db, 2);
  CHECK(!u.has_password);

  CHECK(parse_uri("redis://alice:s%40cret@example.com/db/0", u, err) == false);
  CHECK(parse_uri("redis://alice:s%40cret@example.com:6379/0", u, err));
  CHECK_EQ(u.username, "alice");
  CHECK_EQ(u.password, "s@cret");
  CHECK(u.has_password && u.has_username);
  CHECK_EQ(u.db, 0);
  CHECK_EQ(sanitize_uri("redis://alice:s%40cret@example.com:6379/0"),
           "redis://alice:***@example.com:6379/0");
  CHECK_EQ(sanitize_uri("redis://:secret@localhost:6379"),
           "redis://:***@localhost:6379");
  CHECK_EQ(sanitize_uri("redis://localhost:6379/1"),
           "redis://localhost:6379/1");

  CHECK(parse_uri("redis://[::1]:6380/3", u, err));
  CHECK_EQ(u.host, "::1");
  CHECK_EQ(u.port, 6380);
  CHECK_EQ(u.db, 3);

  CHECK(parse_uri("redis://localhost", u, err));
  CHECK_EQ(u.port, 6379);
  CHECK_EQ(u.db, 0);

  CHECK(!parse_uri("rediss://localhost:6379", u, err));
  CHECK(err.find("TLS") != std::string::npos);
  CHECK(!parse_uri("postgres://localhost/db", u, err));
  CHECK(!parse_uri("redis://localhost:0", u, err));
  CHECK(!parse_uri("redis://localhost:99999", u, err));
  CHECK(!parse_uri("redis://localhost:6379/notadb", u, err));
  CHECK(!parse_uri("redis://", u, err));
  CHECK(!parse_uri("redis://:6379", u, err));
  CHECK(!parse_uri("redis://host:6379/0?x=1", u, err));
}

static command_info info(const std::string &name, int arity, int first = 0,
                         int last = 0, int step = 0)
{
  command_info ci;
  ci.name = name;
  ci.arity = arity;
  ci.first_key = first;
  ci.last_key = last;
  ci.step = step;
  return ci;
}

static catalog core_catalog()
{
  catalog cat;
  cat.vendor = "redis";
  cat.version = "7.2.5";
  cat.mode = "standalone";
  const std::map<std::string, command_info> cmds = {
      {"ping", info("ping", -1)},
      {"echo", info("echo", 2)},
      {"del", info("del", -2, 1, -1, 1)},
      {"exists", info("exists", -2, 1, -1, 1)},
      {"type", info("type", 2, 1, 1, 1)},
      {"rename", info("rename", 3, 1, 2, 1)},
      {"renamenx", info("renamenx", 3, 1, 2, 1)},
      {"set", info("set", -3, 1, 1, 1)},
      {"get", info("get", 2, 1, 1, 1)},
      {"strlen", info("strlen", 2, 1, 1, 1)},
      {"append", info("append", 3, 1, 1, 1)},
      {"incr", info("incr", 2, 1, 1, 1)},
      {"decr", info("decr", 2, 1, 1, 1)},
      {"incrby", info("incrby", 3, 1, 1, 1)},
      {"decrby", info("decrby", 3, 1, 1, 1)},
      {"lpush", info("lpush", -3, 1, 1, 1)},
      {"rpush", info("rpush", -3, 1, 1, 1)},
      {"lpop", info("lpop", -2, 1, 1, 1)},
      {"rpop", info("rpop", -2, 1, 1, 1)},
      {"llen", info("llen", 2, 1, 1, 1)},
      {"lindex", info("lindex", 3, 1, 1, 1)},
      {"lrange", info("lrange", 4, 1, 1, 1)},
      {"lset", info("lset", 4, 1, 1, 1)},
      {"lrem", info("lrem", 4, 1, 1, 1)},
      {"hset", info("hset", -4, 1, 1, 1)},
      {"hget", info("hget", 3, 1, 1, 1)},
      {"hdel", info("hdel", -3, 1, 1, 1)},
      {"hexists", info("hexists", 3, 1, 1, 1)},
      {"hlen", info("hlen", 2, 1, 1, 1)},
      {"hstrlen", info("hstrlen", 3, 1, 1, 1)},
      {"sadd", info("sadd", -3, 1, 1, 1)},
      {"srem", info("srem", -3, 1, 1, 1)},
      {"sismember", info("sismember", 3, 1, 1, 1)},
      {"scard", info("scard", 2, 1, 1, 1)},
      {"zadd", info("zadd", -4, 1, 1, 1)},
      {"zrem", info("zrem", -3, 1, 1, 1)},
      {"zcard", info("zcard", 2, 1, 1, 1)},
      {"zscore", info("zscore", 3, 1, 1, 1)},
      {"zrank", info("zrank", 3, 1, 1, 1)},
      {"zrevrank", info("zrevrank", 3, 1, 1, 1)},
      {"zrange", info("zrange", -4, 1, 1, 1)},
  };
  for (const auto &kv : cmds)
    cat.commands[kv.first] = kv.second;
  return cat;
}

static void test_catalog_parse_and_validate()
{
  catalog cat;
  std::string err;
  CHECK(parse_info_server(
      "# Server\r\nredis_version:7.2.5\r\nredis_mode:standalone\r\n"
      "server_name:redis\r\narch_bits:64\r\n",
      cat, err));
  CHECK_EQ(cat.vendor, "redis");
  CHECK_EQ(cat.version, "7.2.5");
  CHECK_EQ(cat.mode, "standalone");

  CHECK(parse_info_server(
      "# Server\r\nredis_version:7.2.5\r\nredis_mode:cluster\r\n",
      cat, err));
  CHECK_EQ(cat.mode, "cluster");
  CHECK(parse_info_server(
      "# Server\r\nredis_version:7.2.5\r\nvalkey_version:8.0.1\r\n"
      "server_name:valkey\r\n",
      cat, err));
  CHECK_EQ(cat.vendor, "valkey");
  CHECK_EQ(cat.version, "8.0.1");
  CHECK_EQ(cat.mode, "standalone");

  CHECK(parse_info_server("redis_version:7.0.0\r\n", cat, err));
  CHECK_EQ(cat.vendor, "redis");
  CHECK_EQ(cat.version, "7.0.0");
  CHECK_EQ(cat.mode, "standalone");

  CHECK(!parse_info_server("redis_mode:standalone\r\n", cat, err));

  value reply = arr({
      arr({bulk("set"), integer(-3), arr({simple("write")}), integer(1),
           integer(1), integer(1), arr({simple("@write")}),
           arr({simple("RW")})}),
      nil(),
      arr({bulk("GET"), integer(2), arr({simple("readonly")}), integer(1),
           integer(1), integer(1), arr({simple("@read")})}),
      arr({bulk("DEL"), integer(-2), arr({simple("write")}), integer(1),
           integer(-1), integer(1), arr({})}),
  });
  catalog live;
  CHECK(parse_command_info(reply, live, err));
  CHECK_EQ(live.commands.size(), std::size_t(3));
  CHECK(live.has("SET"));
  CHECK(live.has("get"));
  CHECK(!live.has("ping"));
  CHECK_EQ(live.find("del")->last_key, -1);

  CHECK(validate_command(live, {"SET", "k", "v"}, err));
  CHECK(validate_command(live, {"SET", "k", "v", "NX"}, err));
  CHECK(validate_command(live, {"GET", "k"}, err));
  CHECK(validate_command(live, {"DEL", "a", "b"}, err));
  CHECK(!validate_command(live, {"SET", "k"}, err));
  CHECK(!validate_command(live, {"GET", "k", "extra"}, err));
  CHECK(!validate_command(live, {"PING"}, err));
  CHECK(!validate_command(live, {"DEL"}, err));
  CHECK(!validate_command(live, {}, err));

  const command_info *get = live.find("GET");
  auto positions = key_positions(*get, 2);
  CHECK_EQ(positions.size(), std::size_t(1));
  CHECK_EQ(positions[0], 1);
  const command_info *del = live.find("DEL");
  positions = key_positions(*del, 3);
  CHECK_EQ(positions.size(), std::size_t(2));
  CHECK_EQ(positions[0], 1);
  CHECK_EQ(positions[1], 2);

  CHECK(!parse_command_info(bulk("nope"), live, err));
  CHECK(!parse_command_info(arr({arr({bulk("x")})}), live, err));
}

static model::apply_result apply(model::state &st,
                                 const std::vector<std::string> &args)
{
  return st.apply(args);
}

static void test_model_protocol_key_string()
{
  model::state st;
  auto r = apply(st, {"PING"});
  CHECK(r.valid && !r.expect_error);
  CHECK(replies_equal(r.reply, simple("PONG")));
  r = apply(st, {"PING", "hi"});
  CHECK(replies_equal(r.reply, bulk("hi")));
  r = apply(st, {"ECHO", std::string("a\0b", 3)});
  CHECK(replies_equal(r.reply, bulk(std::string("a\0b", 3))));

  r = apply(st, {"EXISTS", "a", "a"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"SET", "a", std::string("v\0\r\n", 4)});
  CHECK(replies_equal(r.reply, simple("OK")));
  r = apply(st, {"GET", "a"});
  CHECK(replies_equal(r.reply, bulk(std::string("v\0\r\n", 4))));
  r = apply(st, {"STRLEN", "a"});
  CHECK(replies_equal(r.reply, integer(4)));
  r = apply(st, {"EXISTS", "a", "a", "missing"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"TYPE", "a"});
  CHECK(replies_equal(r.reply, simple("string")));
  r = apply(st, {"TYPE", "missing"});
  CHECK(replies_equal(r.reply, simple("none")));

  r = apply(st, {"SET", "a", "x", "NX"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"GET", "a"});
  CHECK(replies_equal(r.reply, bulk(std::string("v\0\r\n", 4))));
  r = apply(st, {"SET", "a", "x", "XX"});
  CHECK(replies_equal(r.reply, simple("OK")));
  r = apply(st, {"SET", "missing", "x", "XX"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"SET", "new", "v", "NX"});
  CHECK(replies_equal(r.reply, simple("OK")));

  r = apply(st, {"APPEND", "new", "!"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"APPEND", "brand", "z"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"GET", "new"});
  CHECK(replies_equal(r.reply, bulk("v!")));

  r = apply(st, {"INCR", "counter"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"INCRBY", "counter", "10"});
  CHECK(replies_equal(r.reply, integer(11)));
  r = apply(st, {"DECR", "counter"});
  CHECK(replies_equal(r.reply, integer(10)));
  r = apply(st, {"DECRBY", "counter", "3"});
  CHECK(replies_equal(r.reply, integer(7)));
  r = apply(st, {"GET", "counter"});
  CHECK(replies_equal(r.reply, bulk("7")));
  apply(st, {"SET", "text", "01"});
  r = apply(st, {"INCR", "text"});
  CHECK(r.valid && r.expect_error);
  CHECK_EQ(error_prefix(r.reply.text), "ERR");
  r = apply(st, {"GET", "text"});
  CHECK(replies_equal(r.reply, bulk("01")));
  apply(st, {"SET", "max", "9223372036854775807"});
  r = apply(st, {"INCR", "max"});
  CHECK(r.expect_error);
  CHECK_EQ(error_prefix(r.reply.text), "ERR");
  apply(st, {"SET", "intmin", "5"});
  r = apply(st, {"DECRBY", "intmin", "-9223372036854775808"});
  CHECK(r.expect_error);
  CHECK_EQ(r.reply.text, "ERR decrement would overflow");
  r = apply(st, {"GET", "intmin"});
  CHECK(replies_equal(r.reply, bulk("5")));
  r = apply(st, {"INCRBY", "intmin", "-9223372036854775808"});
  CHECK(!r.expect_error);
  CHECK(replies_equal(r.reply, integer(-9223372036854775803LL)));
  r = apply(st, {"DECRBY", "missing", "-9223372036854775808"});
  CHECK(r.expect_error);
  CHECK_EQ(r.reply.text, "ERR decrement would overflow");
  r = apply(st, {"DECRBY", "missing", "notanint"});
  CHECK(r.expect_error);
  CHECK_EQ(r.reply.text, "ERR value is not an integer or out of range");

  // Wrong type does not mutate value.
  r = apply(st, {"GET", "missing"});
  CHECK(replies_equal(r.reply, nil()));
  apply(st, {"RPUSH", "list", "a"});
  r = apply(st, {"GET", "list"});
  CHECK(r.expect_error);
  CHECK_EQ(error_prefix(r.reply.text), "WRONGTYPE");
  r = apply(st, {"INCR", "list"});
  CHECK(r.expect_error);
  CHECK_EQ(error_prefix(r.reply.text), "WRONGTYPE");
  r = apply(st, {"DECRBY", "list", "-9223372036854775808"});
  CHECK(r.expect_error);
  CHECK_EQ(r.reply.text, "ERR decrement would overflow");
  r = apply(st, {"DECRBY", "list", "notanint"});
  CHECK(r.expect_error);
  CHECK_EQ(r.reply.text, "ERR value is not an integer or out of range");
  r = apply(st, {"APPEND", "list", "x"});
  CHECK(r.expect_error);

  r = apply(st, {"DEL", "a", "a", "missing"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"TYPE", "a"});
  CHECK(replies_equal(r.reply, simple("none")));

  // RENAME / RENAMENX.
  r = apply(st, {"RENAME", "missing", "x"});
  CHECK(r.expect_error);
  CHECK_EQ(error_prefix(r.reply.text), "ERR");
  r = apply(st, {"RENAME", "new", "renamed"});
  CHECK(replies_equal(r.reply, simple("OK")));
  r = apply(st, {"GET", "new"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"GET", "renamed"});
  CHECK(replies_equal(r.reply, bulk("v!")));
  r = apply(st, {"RENAME", "renamed", "renamed"});
  CHECK(replies_equal(r.reply, simple("OK")));
  r = apply(st, {"RENAMENX", "counter", "renamed"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"RENAMENX", "counter", "counter2"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"GET", "counter"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"GET", "counter2"});
  CHECK(replies_equal(r.reply, bulk("7")));

  long long parsed = 0;
  CHECK(model::state::parse_integer_string("0", parsed) && parsed == 0);
  CHECK(model::state::parse_integer_string("-12", parsed) && parsed == -12);
  CHECK(model::state::parse_integer_string("-9223372036854775808", parsed) &&
        parsed == std::numeric_limits<long long>::min());
  CHECK(!model::state::parse_integer_string("01", parsed));
  CHECK(!model::state::parse_integer_string("-0", parsed));
  CHECK(!model::state::parse_integer_string("+1", parsed));
  CHECK(!model::state::parse_integer_string("", parsed));
  CHECK(!model::state::parse_integer_string("-", parsed));
  CHECK(!model::state::parse_integer_string("9223372036854775808", parsed));
}

static void test_model_collections()
{
  model::state st;

  // Lists.
  auto r = apply(st, {"LPUSH", "l", "a", "b"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"RPUSH", "l", "c"});
  CHECK(replies_equal(r.reply, integer(3)));
  r = apply(st, {"LRANGE", "l", "0", "-1"});
  CHECK(replies_equal(r.reply, arr({bulk("b"), bulk("a"), bulk("c")})));
  r = apply(st, {"LRANGE", "l", "-2", "-1"});
  CHECK(replies_equal(r.reply, arr({bulk("a"), bulk("c")})));
  r = apply(st, {"LRANGE", "l", "5", "10"});
  CHECK(replies_equal(r.reply, arr({})));
  r = apply(st, {"LRANGE", "missing", "0", "-1"});
  CHECK(replies_equal(r.reply, arr({})));
  r = apply(st, {"LLEN", "l"});
  CHECK(replies_equal(r.reply, integer(3)));
  r = apply(st, {"LINDEX", "l", "0"});
  CHECK(replies_equal(r.reply, bulk("b")));
  r = apply(st, {"LINDEX", "l", "-1"});
  CHECK(replies_equal(r.reply, bulk("c")));
  r = apply(st, {"LINDEX", "l", "9"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"LINDEX", "missing", "0"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"LSET", "l", "1", "A"});
  CHECK(replies_equal(r.reply, simple("OK")));
  r = apply(st, {"LSET", "l", "9", "X"});
  CHECK(r.expect_error);
  r = apply(st, {"LSET", "missing", "0", "X"});
  CHECK(r.expect_error);
  r = apply(st, {"LREM", "l", "1", "a"});
  CHECK(replies_equal(r.reply, integer(0)));
  apply(st, {"RPUSH", "l", "a", "a"});
  r = apply(st, {"LREM", "l", "-1", "a"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"LPOP", "l"});
  CHECK(replies_equal(r.reply, bulk("b")));
  r = apply(st, {"RPOP", "l"});
  CHECK(replies_equal(r.reply, bulk("a")));
  r = apply(st, {"LREM", "l", "0", "A"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"LPOP", "l"});
  CHECK(replies_equal(r.reply, bulk("c")));
  r = apply(st, {"LPOP", "l"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"EXISTS", "l"});
  CHECK(replies_equal(r.reply, integer(0)));

  // Hashes.
  r = apply(st, {"HSET", "h", "f1", "v1", "f2", "v2"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"HSET", "h", "f1", "new"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"HGET", "h", "f1"});
  CHECK(replies_equal(r.reply, bulk("new")));
  r = apply(st, {"HGET", "h", "missing"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"HEXISTS", "h", "f2"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"HLEN", "h"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"HSTRLEN", "h", "f1"});
  CHECK(replies_equal(r.reply, integer(3)));
  r = apply(st, {"HSTRLEN", "h", "missing"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"HDEL", "h", "f1", "f1", "missing"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"HDEL", "h", "f2"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"EXISTS", "h"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"HGET", "h", "x"});
  CHECK(replies_equal(r.reply, nil()));

  // Sets.
  r = apply(st, {"SADD", "s", "a", "b", "a"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"SCARD", "s"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"SISMEMBER", "s", "a"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"SISMEMBER", "s", "z"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"SREM", "s", "a", "z"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"SREM", "s", "b"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"EXISTS", "s"});
  CHECK(replies_equal(r.reply, integer(0)));

  // Sorted sets: tie ordering is score then member lexicographic.
  r = apply(st, {"ZADD", "z", "2", "b", "1", "c", "1", "a"});
  CHECK(replies_equal(r.reply, integer(3)));
  r = apply(st, {"ZADD", "z", "5", "b"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"ZCARD", "z"});
  CHECK(replies_equal(r.reply, integer(3)));
  r = apply(st, {"ZSCORE", "z", "b"});
  CHECK(replies_equal(r.reply, bulk("5")));
  r = apply(st, {"ZSCORE", "z", "missing"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"ZRANGE", "z", "0", "-1"});
  CHECK(replies_equal(r.reply, arr({bulk("a"), bulk("c"), bulk("b")})));
  r = apply(st, {"ZRANK", "z", "b"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"ZREVRANK", "z", "b"});
  CHECK(replies_equal(r.reply, integer(0)));
  r = apply(st, {"ZRANK", "z", "missing"});
  CHECK(replies_equal(r.reply, nil()));
  r = apply(st, {"ZREM", "z", "a", "missing"});
  CHECK(replies_equal(r.reply, integer(1)));
  r = apply(st, {"ZREM", "z", "b", "c"});
  CHECK(replies_equal(r.reply, integer(2)));
  r = apply(st, {"EXISTS", "z"});
  CHECK(replies_equal(r.reply, integer(0)));

  // Cross-type WRONGTYPE checks.
  apply(st, {"SET", "str", "x"});
  apply(st, {"SET", "l", "x"}); // overwrite list with string
  r = apply(st, {"LPUSH", "l", "a"});
  CHECK(r.expect_error);
  CHECK_EQ(error_prefix(r.reply.text), "WRONGTYPE");
  r = apply(st, {"HSET", "str", "f", "v"});
  CHECK(r.expect_error);
  r = apply(st, {"SADD", "str", "x"});
  CHECK(r.expect_error);
  r = apply(st, {"ZADD", "str", "1", "x"});
  CHECK(r.expect_error);
  r = apply(st, {"HSET", "l", "f", "v"});
  CHECK(r.expect_error);
  r = apply(st, {"ZADD", "zfmt", "notanint", "m"});
  CHECK(r.expect_error);
}

static void test_generator_and_catalog_simulation()
{
  catalog cat = core_catalog();
  std::map<std::string, long long> command_counts;
  for (std::uint64_t seed = 1; seed <= 8; ++seed) {
    gen::generator generator(cat, seed, "p" + std::to_string(seed));
    CHECK(generator.has_available_commands());
    CHECK_EQ(generator.available_commands().size(),
             gen::implemented_commands().size());
    model::state st;
    std::string err;
    auto fixtures = generator.fixture_commands();
    CHECK_EQ(fixtures.size(), std::size_t(5));
    for (const auto &cmd : fixtures) {
      CHECK(validate_command(cat, cmd, err));
      auto r = st.apply(cmd);
      CHECK(r.valid && !r.expect_error);
    }
    std::map<model::key_type, long long> type_seen;
    for (int i = 0; i < 1500; ++i) {
      gen::command_step step = generator.next(st);
      CHECK(!step.args.empty());
      CHECK(validate_command(cat, step.args, err));
      if (!validate_command(cat, step.args, err)) {
        std::cerr << "invalid generated command: " << format_command(step.args)
                  << " err=" << err << "\n";
        break;
      }
      CHECK(step.family.rfind("redis.", 0) == 0);
      command_counts[step.args[0]]++;
      model::state next = st;
      auto r = next.apply(step.args);
      CHECK(r.valid);
      if (!r.valid) {
        std::cerr << "model rejected generated command: "
                  << format_command(step.args) << " detail=" << r.detail
                  << "\n";
        break;
      }
      if (!r.expect_error)
        st = std::move(next);
      for (const auto &kv : st.keys)
        type_seen[kv.second.type]++;
    }
    CHECK(type_seen[model::key_type::string] > 0);
    CHECK(type_seen[model::key_type::list] > 0);
    CHECK(type_seen[model::key_type::hash] > 0);
    CHECK(type_seen[model::key_type::set] > 0);
    CHECK(type_seen[model::key_type::zset] > 0);
  }
  for (const auto &cmd : gen::implemented_commands())
    CHECK(command_counts[cmd] > 0);

  // Skip filtering removes commands from the available set.
  gen::generator filtered(cat, 42, "skip");
  filtered.exclude_commands({"SET", "ZADD"});
  CHECK_EQ(filtered.available_commands().size(),
           gen::implemented_commands().size() - 2);
  model::state st;
  for (int i = 0; i < 500; ++i) {
    auto step = filtered.next(st);
    CHECK(step.args[0] != "SET");
    CHECK(step.args[0] != "ZADD");
    model::state next = st;
    auto r = next.apply(step.args);
    CHECK(r.valid);
    if (!r.expect_error)
      st = std::move(next);
  }

  // Catalog missing commands are excluded automatically.
  catalog partial = core_catalog();
  partial.commands.erase("set");
  partial.commands.erase("get");
  gen::generator partial_gen(partial, 7, "partial");
  CHECK(partial_gen.has_available_commands());
  for (const auto &cmd : partial_gen.available_commands()) {
    CHECK(cmd != "SET");
    CHECK(cmd != "GET");
  }
  CHECK_EQ(partial_gen.available_commands().size(),
           gen::implemented_commands().size() - 2);
}

static void test_skip_filter_command_rules()
{
  {
    std::istringstream in(
        "# redis skip list\n"
        "command FLUSHALL\n"
        "command set\n"
        "function pg_catalog.abs\n"
        "feature select_list\n");
    skip_filter::list lst;
    lst.parse(in, "test");
    CHECK(lst.skips_command("FLUSHALL"));
    CHECK(lst.skips_command("flushall"));
    CHECK(lst.skips_command("Set"));
    CHECK(!lst.skips_command("GET"));
    CHECK(!lst.matches_family("flushall"));
    CHECK(lst.matches_family("select_list"));
    CHECK(lst.matches_callable(builtin_catalog::kind::scalar, "pg_catalog", "",
                               "abs", {}));
    CHECK(!lst.sql_references_skipped("SELECT flushall()"));
  }
  for (const char *bad : {"command foo.bar\n", "command f()\n",
                          "command\n"}) {
    std::istringstream in(bad);
    skip_filter::list lst;
    bool threw = false;
    try {
      lst.parse(in, "bad");
    } catch (const skip_filter::parse_error &) {
      threw = true;
    }
    CHECK(threw);
  }
}

int main()
{
  test_resp_codec();
  test_reply_compare_and_format();
  test_uri();
  test_catalog_parse_and_validate();
  test_model_protocol_key_string();
  test_model_collections();
  test_generator_and_catalog_simulation();
  test_skip_filter_command_rules();
  if (failures) {
    std::cerr << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "redis unit tests passed\n";
  return 0;
}