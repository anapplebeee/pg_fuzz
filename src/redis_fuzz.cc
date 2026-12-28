#include "redis_fuzz.hh"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#include <unistd.h>
#include <vector>

#include "redis_catalog.hh"
#include "redis_client.hh"
#include "redis_generator.hh"
#include "redis_model.hh"
#include "redis_protocol.hh"
#include "run_report.hh"
#include "skip_filter.hh"
#include "config.h"
#include "gitrev.h"

namespace redis {

namespace {

using steady_clock = std::chrono::steady_clock;
using clock_duration = std::chrono::milliseconds;

std::string lower_copy(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

bool starts_with(const std::string &text, const std::string &prefix)
{
  return text.size() >= prefix.size() &&
         text.compare(0, prefix.size(), prefix) == 0;
}

bool parse_long_strict(const std::string &text, long long &out)
{
  if (text.empty())
    return false;
  try {
    std::size_t pos = 0;
    long long v = std::stoll(text, &pos, 10);
    if (pos != text.size())
      return false;
    out = v;
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

bool option_enabled(const std::string &value)
{
  return !(value == "0" || value == "false" || value == "off" ||
           value == "no");
}

std::string seed_snapshot_json(long long seed, long query_index)
{
  return "{\"generator\":\"redis\",\"seed\":" + std::to_string(seed) +
         ",\"query_index\":" + std::to_string(query_index) + "}";
}

std::string hex_encode(const std::string &bytes)
{
  std::ostringstream out;
  out << std::hex << std::setfill('0');
  for (unsigned char c : bytes)
    out << std::setw(2) << static_cast<int>(c);
  return out.str();
}

std::string evidence_command(const std::vector<std::string> &args)
{
  return format_command(args) + "\n# RESP2 request hex: " +
         hex_encode(encode_command(args));
}

bool validate_key_prefix(const std::string &prefix, std::string &error)
{
  if (prefix.empty() || prefix.size() > 96) {
    error = "--redis-key-prefix must be 1..96 characters";
    return false;
  }
  for (unsigned char c : prefix) {
    bool ok = std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    if (!ok) {
      error = "--redis-key-prefix may only contain letters, digits, '_', '-', "
              "'.' and ':'";
      return false;
    }
  }
  return true;
}

struct cleanup_result {
  bool ok = false;
  long long removed = 0;
  std::size_t residual = 0;
  std::string error;
};

bool scan_prefix_keys(client &conn, const std::string &prefix, int timeout_ms,
                      std::vector<std::string> &out, std::string &error)
{
  out.clear();
  std::set<std::string> unique;
  const std::string pattern = prefix + ":*";
  std::string cursor = "0";
  long long iterations = 0;
  do {
    command_result cr =
        conn.command({"SCAN", cursor, "MATCH", pattern, "COUNT", "500"},
                     timeout_ms);
    if (!cr.has_reply()) {
      error = "SCAN transport failure: " +
              (cr.error.empty() ? std::string("unknown error") : cr.error);
      return false;
    }
    if (cr.reply.is_error()) {
      error = "SCAN error: " + cr.reply.text;
      return false;
    }
    if (cr.reply.kind != value_kind::array ||
        cr.reply.elements.size() != 2 ||
        (cr.reply.elements[0].kind != value_kind::bulk_string &&
         cr.reply.elements[0].kind != value_kind::simple_string) ||
        cr.reply.elements[1].kind != value_kind::array) {
      error = "SCAN reply has unexpected shape: " +
              reply_preview(cr.reply);
      return false;
    }
    cursor = cr.reply.elements[0].text;
    for (const auto &item : cr.reply.elements[1].elements) {
      if (item.kind != value_kind::bulk_string &&
          item.kind != value_kind::simple_string) {
        error = "SCAN returned a non-string key";
        return false;
      }
      unique.insert(item.text);
    }
    if (++iterations > 200000 || unique.size() > 1000000) {
      error = "SCAN exceeded safety bounds while cleaning prefix";
      return false;
    }
  } while (cursor != "0");
  out.assign(unique.begin(), unique.end());
  return true;
}

cleanup_result cleanup_prefix(client &conn, const std::string &prefix,
                              int timeout_ms)
{
  cleanup_result res;
  std::string error;
  std::vector<std::string> keys;
  if (!scan_prefix_keys(conn, prefix, timeout_ms, keys, error)) {
    res.error = error;
    return res;
  }
  for (std::size_t offset = 0; offset < keys.size(); offset += 200) {
    std::vector<std::string> args = {"DEL"};
    for (std::size_t i = offset;
         i < keys.size() && i < offset + 200; ++i)
      args.push_back(keys[i]);
    command_result cr = conn.command(args, timeout_ms);
    if (!cr.has_reply()) {
      res.error = "DEL transport failure: " +
                  (cr.error.empty() ? std::string("unknown error") : cr.error);
      return res;
    }
    if (cr.reply.is_error()) {
      res.error = "DEL error: " + cr.reply.text;
      return res;
    }
    if (cr.reply.kind != value_kind::integer) {
      res.error = "DEL returned unexpected reply: " + reply_preview(cr.reply);
      return res;
    }
    res.removed += cr.reply.integer;
  }
  std::vector<std::string> residual;
  if (!scan_prefix_keys(conn, prefix, timeout_ms, residual, error)) {
    res.error = error;
    return res;
  }
  res.residual = residual.size();
  if (!residual.empty()) {
    res.error = "residual keys remain after DEL";
    return res;
  }
  res.ok = true;
  return res;
}

bool apply_fixture_commands(const catalog &cat,
                            const std::vector<std::vector<std::string>> &cmds,
                            client &conn, model::state &model, int timeout_ms,
                            std::string *log_text, std::string &error)
{
  for (const auto &cmd : cmds) {
    if (!validate_command(cat, cmd, error)) {
      error = "fixture command failed local metadata validation: " + error;
      return false;
    }
    model::state next = model;
    model::apply_result predicted = next.apply(cmd);
    if (!predicted.valid || predicted.expect_error) {
      error = "fixture command rejected by local model: " +
              (predicted.detail.empty() ? format_command(cmd) : predicted.detail);
      return false;
    }
    command_result cr = conn.command(cmd, timeout_ms);
    if (!cr.has_reply()) {
      error = "fixture command transport failure: " +
              (cr.error.empty() ? std::string("unknown error") : cr.error);
      return false;
    }
    if (cr.reply.is_error()) {
      error = "fixture command failed on server: " + cr.reply.text;
      return false;
    }
    if (!replies_equal(predicted.reply, cr.reply)) {
      error = "fixture reply mismatch: expected " +
              format_value(predicted.reply) + ", got " +
              format_value(cr.reply);
      return false;
    }
    model = std::move(next);
    if (log_text)
      *log_text += format_command(cmd) + "\n";
  }
  return true;
}

bool write_text_file(const std::string &path, const std::string &content)
{
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out)
    return false;
  out << content;
  return static_cast<bool>(out);
}

struct command_stat {
  long long generated = 0;
  long long ok = 0;
  long long expected_errors = 0;
  long long mismatches = 0;
  long long timeouts = 0;
  long long transport_errors = 0;
};

std::string build_redis_extra(
    const catalog &cat, const std::string &key_prefix,
    const std::string &vendor, const std::string &version,
    const std::string &mode, std::size_t implemented_count,
    std::size_t available_count,
    const std::vector<std::string> &unavailable,
    const std::vector<std::string> &skipped,
    long long fixture_commands, bool fixture_ok, long long resets,
    long long resets_mismatch, long long resets_transport, long long reconnects,
    const cleanup_result &cleanup, bool cleanup_attempted,
    const std::map<std::string, command_stat> &stats,
    const std::string &run_error)
{
  std::ostringstream out;
  out << "  \"redis\": {\n"
      << "    \"protocol\": \"resp2\",\n"
      << "    \"server_vendor\": " << run_report::json_escape(vendor) << ",\n"
      << "    \"server_version\": " << run_report::json_escape(version) << ",\n"
      << "    \"server_mode\": " << run_report::json_escape(mode) << ",\n"
      << "    \"key_prefix\": " << run_report::json_escape(key_prefix) << ",\n"
      << "    \"implemented_commands\": " << implemented_count << ",\n"
      << "    \"available_commands\": " << available_count << ",\n"
      << "    \"catalog_commands_loaded\": " << cat.commands.size() << ",\n"
      << "    \"unavailable_commands\": [";
  for (std::size_t i = 0; i < unavailable.size(); ++i) {
    if (i)
      out << ", ";
    out << run_report::json_escape(unavailable[i]);
  }
  out << "],\n    \"skipped_commands\": [";
  for (std::size_t i = 0; i < skipped.size(); ++i) {
    if (i)
      out << ", ";
    out << run_report::json_escape(skipped[i]);
  }
  out << "],\n"
      << "    \"fixture_commands\": " << fixture_commands << ",\n"
      << "    \"fixture_ok\": " << (fixture_ok ? "true" : "false") << ",\n"
      << "    \"state_resets_after_mismatch\": " << resets_mismatch << ",\n"
      << "    \"state_resets_after_transport\": " << resets_transport << ",\n"
      << "    \"state_resets_total\": " << resets << ",\n"
      << "    \"reconnects\": " << reconnects << ",\n"
      << "    \"cleanup_attempted\": "
      << (cleanup_attempted ? "true" : "false") << ",\n"
      << "    \"cleanup_ok\": " << (cleanup.ok ? "true" : "false") << ",\n"
      << "    \"cleanup_removed_keys\": " << cleanup.removed << ",\n"
      << "    \"cleanup_residual_keys\": " << cleanup.residual << ",\n"
      << "    \"cleanup_error\": "
      << run_report::json_escape(cleanup.error) << ",\n"
      << "    \"run_error\": " << run_report::json_escape(run_error) << ",\n"
      << "    \"command_stats\": {";
  std::size_t idx = 0;
  for (const auto &kv : stats) {
    const command_stat &s = kv.second;
    if (idx++)
      out << ",";
    out << "\n      " << run_report::json_escape(kv.first)
        << ": {\"generated\": " << s.generated << ", \"ok\": " << s.ok
        << ", \"expected_errors\": " << s.expected_errors
        << ", \"mismatches\": " << s.mismatches
        << ", \"timeouts\": " << s.timeouts
        << ", \"transport_errors\": " << s.transport_errors << "}";
  }
  out << "\n    }\n  }";
  return out.str();
}

int run_redis_impl(const std::map<std::string, std::string> &options)
{
  if (options.count("sqlite") || options.count("monetdb")) {
    std::cerr << "Redis backend cannot be combined with --sqlite/--monetdb"
              << std::endl;
    return 1;
  }
  if (!options.count("target") || options.at("target").empty()) {
    std::cerr << "Redis backend requires --target=redis://host:port[/db]"
              << std::endl;
    return 1;
  }
  if (options.count("generator")) {
    std::string gen = lower_copy(options.at("generator"));
    if (gen != "redis") {
      std::cerr << "Redis target requires --generator=redis (or omit "
                   "--generator); got '--generator="
                << options.at("generator") << "'" << std::endl;
      return 1;
    }
  }

  static const std::set<std::string> unsupported_options = {
      "sqlite", "monetdb", "log-to", "dump-all-graphs", "dry-run",
      "exclude-catalog", "subquery-depth", "pre-test-schema", "verify", "branch-balance",
      "require-test-db", "allow-database", "minimize",
      "skip-ivory-unsupported", "include-ivory-unsupported",
      "legacy-self-check", "builtin-sweep", "builtin-inventory",
      "max-sql-bytes", "max-relations", "max-from-items",
      "max-select-items", "max-srf-rows", "max-family-shape", "weight-cap",
      "result-check", "metadata-refresh-every", "fixture-reset-every",
      "target-rotate", "concurrent-sessions", "concurrent-every",
      "parser", "rng-state", "grammar-coverage",
  };
  for (const auto &name : unsupported_options) {
    if (options.count(name)) {
      if (name == "grammar-coverage") // already handled before dispatch
        continue;
      std::cerr << "option --" << name
                << " is not supported by the Redis backend" << std::endl;
      return 1;
    }
  }

  long long seed = ::getpid();
  if (options.count("seed")) {
    if (!parse_long_strict(options.at("seed"), seed)) {
      std::cerr << "invalid --seed value: " << options.at("seed") << std::endl;
      return 1;
    }
  }

  long long max_queries = -1;
  long long max_seconds = -1;
  long long timeout_ms = 2000;
  if (options.count("max-queries")) {
    if (!parse_long_strict(options.at("max-queries"), max_queries) ||
        max_queries < 0) {
      std::cerr << "--max-queries must be a non-negative integer" << std::endl;
      return 1;
    }
  }
  if (options.count("max-seconds")) {
    if (!parse_long_strict(options.at("max-seconds"), max_seconds) ||
        max_seconds < 0) {
      std::cerr << "--max-seconds must be a non-negative integer" << std::endl;
      return 1;
    }
  }
  if (options.count("statement-timeout-ms")) {
    if (!parse_long_strict(options.at("statement-timeout-ms"), timeout_ms) ||
        timeout_ms <= 0 || timeout_ms > 3600000) {
      std::cerr << "--statement-timeout-ms must be in 1..3600000" << std::endl;
      return 1;
    }
  }

  bool pre_test_enabled = true;
  if (options.count("pre-test"))
    pre_test_enabled = option_enabled(options.at("pre-test"));
  bool verbose = options.count("verbose") != 0;
  bool dump_queries = options.count("dump-all-queries") != 0;
  bool fail_on_unexpected = options.count("fail-on-unexpected") != 0;
  bool safe_only = options.count("safe-only") != 0;

  uri endpoint;
  std::string parse_error;
  if (!parse_uri(options.at("target"), endpoint, parse_error)) {
    std::cerr << "invalid Redis target: " << parse_error << std::endl;
    return 1;
  }

  std::string key_prefix;
  if (options.count("redis-key-prefix")) {
    key_prefix = options.at("redis-key-prefix");
  } else {
    key_prefix = "sqlsmith_redis_" + std::to_string(seed) + "_" +
                 std::to_string(::getpid());
  }
  std::string prefix_error;
  if (!validate_key_prefix(key_prefix, prefix_error)) {
    std::cerr << prefix_error << std::endl;
    return 1;
  }

  skip_filter::list redis_skip_list;
  if (options.count("skip-file")) {
    if (options.at("skip-file").empty()) {
      std::cerr << "--skip-file requires a file path" << std::endl;
      return 1;
    }
    try {
      redis_skip_list.load_file(options.at("skip-file"));
    } catch (const std::exception &e) {
      std::cerr << "invalid --skip-file: " << e.what() << std::endl;
      return 1;
    }
    std::cerr << "skip file: loaded " << redis_skip_list.size()
              << " rule(s) from " << options.at("skip-file") << std::endl;
  }

  client conn;
  std::string connect_error;
  if (!conn.connect(endpoint, static_cast<int>(timeout_ms), connect_error)) {
    std::cerr << connect_error << std::endl;
    return 2;
  }

  // Load live server metadata and command arity/key metadata.
  catalog cat;
  {
    command_result info_res = conn.command({"INFO", "server"},
                                           static_cast<int>(timeout_ms));
    if (!info_res.has_reply()) {
      std::cerr << "INFO server failed: " << info_res.error << std::endl;
      return 2;
    }
    if (info_res.reply.is_error()) {
      std::cerr << "INFO server rejected: " << info_res.reply.text << std::endl;
      return 2;
    }
    if (info_res.reply.kind != value_kind::bulk_string &&
        info_res.reply.kind != value_kind::simple_string) {
      std::cerr << "INFO server returned unexpected reply: "
                << reply_preview(info_res.reply) << std::endl;
      return 2;
    }
    std::string cat_error;
    if (!parse_info_server(info_res.reply.text, cat, cat_error)) {
      std::cerr << "failed to parse INFO server: " << cat_error << std::endl;
      return 2;
    }
    if (cat.mode != "standalone") {
      std::cerr << "Redis backend supports standalone mode only; server "
                   "reports redis_mode='"
                << cat.mode << "'" << std::endl;
      return 2;
    }
    std::vector<std::string> args = {"COMMAND", "INFO"};
    for (const auto &name : gen::implemented_commands())
      args.push_back(name);
    command_result ci_res =
        conn.command(args, static_cast<int>(timeout_ms));
    if (!ci_res.has_reply()) {
      std::cerr << "COMMAND INFO failed: " << ci_res.error << std::endl;
      return 2;
    }
    if (ci_res.reply.is_error()) {
      std::cerr << "COMMAND INFO rejected: " << ci_res.reply.text << std::endl;
      return 2;
    }
    if (!parse_command_info(ci_res.reply, cat, cat_error)) {
      std::cerr << "failed to parse COMMAND INFO: " << cat_error << std::endl;
      return 2;
    }
  }

  gen::generator generator(cat, static_cast<std::uint64_t>(seed), key_prefix);
  std::vector<std::string> skipped_cmds;
  std::set<std::string> excluded;
  for (const auto &cmd : gen::implemented_commands()) {
    if (redis_skip_list.skips_command(cmd)) {
      skipped_cmds.push_back(cmd);
      excluded.insert(cmd);
    }
  }
  if (!excluded.empty())
    generator.exclude_commands(excluded);
  if (!generator.has_available_commands()) {
    std::cerr << "no implemented Redis commands are available in the live "
                 "catalog after skip filtering"
              << std::endl;
    return 2;
  }

  std::vector<std::string> unavailable;
  for (const auto &cmd : gen::implemented_commands()) {
    if (!cat.has(cmd))
      unavailable.push_back(cmd);
  }

  run_report::run_config rcfg;
  rcfg.tool = "SQLsmith Redis";
  rcfg.version = GITREV;
  rcfg.seed = static_cast<long>(seed);
  rcfg.dialect = "redis";
  rcfg.target_sanitized = sanitize_uri(options.at("target"));
  rcfg.database_name = "db" + std::to_string(endpoint.db);
  rcfg.server_version = cat.version;
  rcfg.generator_version = cat.vendor + "_" + cat.version;
  rcfg.compatible_mode = "resp2";
  rcfg.max_queries = max_queries;
  rcfg.max_seconds = max_seconds;
  rcfg.pre_test = pre_test_enabled;
  rcfg.safe_only = safe_only;
  rcfg.verify = false;
  rcfg.fail_on_unexpected = fail_on_unexpected;
  rcfg.evidence_root =
      options.count("evidence-dir") ? options.at("evidence-dir") : "";
  rcfg.report_path = options.count("report") ? options.at("report") : "";
  rcfg.initial_rng_state =
      "{\"generator\":\"redis\",\"seed\":" + std::to_string(seed) + "}";

  run_report::reporter reporter;
  reporter.begin(rcfg);
  const std::string &run_dir = reporter.run_dir();

  if (verbose) {
    std::cerr << "redis: vendor=" << cat.vendor << " version=" << cat.version
              << " mode=" << cat.mode
              << " db=" << endpoint.db
              << " key_prefix=" << key_prefix
              << " implemented=" << gen::implemented_commands().size()
              << " available=" << generator.available_commands().size()
              << " skipped=" << skipped_cmds.size()
              << " timeout_ms=" << timeout_ms << std::endl;
  }

  model::state model;
  long long fixture_commands = 0;
  bool fixture_ok = false;
  std::string fixture_error;
  std::string fixture_log;
  bool cleanup_attempted = false;
  cleanup_result cleanup_res;
  cleanup_res.error = "cleanup not attempted";
  long long resets = 0;
  long long resets_after_mismatch = 0;
  long long resets_after_transport = 0;
  long long reconnects = 0;
  std::string run_error;
  bool aborted = false;
  bool unrecoverable_disconnect = false;

  std::map<std::string, command_stat> stats;
  for (const auto &cmd : generator.available_commands())
    stats[cmd];

  auto do_cleanup = [&]() {
    if (cleanup_attempted)
      return;
    cleanup_attempted = true;
    if (!conn.is_connected()) {
      std::string cerr_msg;
      if (!conn.connect(endpoint, static_cast<int>(timeout_ms), cerr_msg)) {
        cleanup_res.ok = false;
        cleanup_res.error =
            "could not reconnect for cleanup: " + cerr_msg;
        return;
      }
    }
    cleanup_res = cleanup_prefix(conn, key_prefix,
                                 static_cast<int>(timeout_ms));
  };

  auto finish_and_write = [&](int exit_code_override) -> int {
    do_cleanup();
    std::string fixture_path;
    std::string cleanup_path;
    if (!run_dir.empty()) {
      if (pre_test_enabled) {
        fixture_path = run_dir + "/pre_test_fixtures.redis";
        if (!write_text_file(fixture_path,
                             "# Redis pre_test fixtures (key_prefix=" +
                                 key_prefix + ")\n" + fixture_log))
          run_error += (run_error.empty() ? "" : "; ") +
                       std::string("failed to write pre_test_fixtures.redis");
      }
      cleanup_path = run_dir + "/post_test_cleanup.json";
      std::ostringstream cj;
      cj << "{\n"
         << "  \"policy\": \"scan_match_prefix_del\",\n"
         << "  \"key_prefix\": " << run_report::json_escape(key_prefix)
         << ",\n"
         << "  \"cleanup_attempted\": "
         << (cleanup_attempted ? "true" : "false") << ",\n"
         << "  \"cleanup_ok\": " << (cleanup_res.ok ? "true" : "false")
         << ",\n"
         << "  \"removed_keys\": " << cleanup_res.removed << ",\n"
         << "  \"residual_keys\": " << cleanup_res.residual << ",\n"
         << "  \"error\": " << run_report::json_escape(cleanup_res.error)
         << "\n}\n";
      if (!write_text_file(cleanup_path, cj.str()))
        run_error += (run_error.empty() ? "" : "; ") +
                     std::string("failed to write post_test_cleanup.json");
    }
    std::string extra = build_redis_extra(
        cat, key_prefix, cat.vendor, cat.version, cat.mode,
        gen::implemented_commands().size(), generator.available_commands().size(),
        unavailable, skipped_cmds, fixture_commands, fixture_ok, resets,
        resets_after_mismatch, resets_after_transport, reconnects, cleanup_res,
        cleanup_attempted, stats, run_error);
    std::string summary = reporter.finish(extra);
    (void)summary;
    long ok = reporter.count("ok");
    long expected = reporter.count("expected_error");
    long mismatches = reporter.count("result_mismatch");
    long unexpected = reporter.unexpected();
    long timeouts = reporter.count("timeout");
    std::cerr << "redis run: generated=" << reporter.generated()
              << " ok=" << ok << " expected_errors=" << expected
              << " mismatches=" << mismatches
              << " unexpected_errors=" << unexpected
              << " timeouts=" << timeouts
              << " resets=" << resets << " reconnects=" << reconnects
              << " cleanup_ok=" << (cleanup_res.ok ? "true" : "false");
    if (!run_dir.empty())
      std::cerr << " evidence_dir=" << run_dir;
    if (!rcfg.report_path.empty())
      std::cerr << " report=" << rcfg.report_path;
    if (!run_error.empty())
      std::cerr << " error=\"" << run_error << "\"";
    std::cerr << std::endl;
    int rc = exit_code_override;
    if (rc == 0)
      rc = reporter.exit_code();
    if (rc == 0 && !cleanup_res.ok)
      rc = 1;
    if (rc == 0 && unrecoverable_disconnect)
      rc = 1;
    return rc;
  };

  // Pre-test: deterministic fixture keyspace shared with the model.
  if (pre_test_enabled) {
    auto fixtures = generator.fixture_commands();
    model::state fixture_state;
    if (!apply_fixture_commands(cat, fixtures, conn, fixture_state,
                                static_cast<int>(timeout_ms), &fixture_log,
                                fixture_error)) {
      fixture_commands = static_cast<long long>(
          std::count(fixture_log.begin(), fixture_log.end(), '\n'));
      fixture_ok = false;
      run_error = fixture_error;
      std::cerr << "pre_test fixture failed: " << fixture_error << std::endl;
      return finish_and_write(2);
    }
    fixture_commands = static_cast<long long>(fixtures.size());
    model = std::move(fixture_state);
    fixture_ok = true;
  } else {
    fixture_ok = true;
  }

  auto reset_state = [&]() -> bool {
    cleanup_result cl =
        cleanup_prefix(conn, key_prefix, static_cast<int>(timeout_ms));
    if (!cl.ok) {
      run_error = "reset cleanup failed: " + cl.error;
      return false;
    }
    model::state fresh;
    if (pre_test_enabled) {
      std::string ferr;
      if (!apply_fixture_commands(cat, generator.fixture_commands(), conn,
                                  fresh, static_cast<int>(timeout_ms), nullptr,
                                  ferr)) {
        run_error = "reset fixture replay failed: " + ferr;
        return false;
      }
    }
    model = std::move(fresh);
    ++resets;
    return true;
  };

  auto try_reconnect = [&]() -> bool {
    std::string err;
    for (int attempt = 0; attempt < 3; ++attempt) {
      err.clear();
      if (conn.connect(endpoint, static_cast<int>(timeout_ms), err)) {
        ++reconnects;
        if (verbose)
          std::cerr << "redis: reconnected to server" << std::endl;
        return true;
      }
      if (attempt < 2)
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    run_error = "reconnect failed: " + err;
    return false;
  };

  auto reset_after_transport_failure = [&]() -> bool {
    if (!reset_state())
      return false;
    ++resets_after_transport;
    return true;
  };

  long long generated = 0;
  auto fuzz_start = steady_clock::now();
  for (;;) {
    if (max_queries >= 0 && generated >= max_queries)
      break;
    if (max_seconds >= 0) {
      auto elapsed = std::chrono::duration_cast<clock_duration>(
                         steady_clock::now() - fuzz_start)
                         .count();
      if (elapsed >= max_seconds * 1000)
        break;
    }
    if (!conn.is_connected()) {
      if (!try_reconnect()) {
        unrecoverable_disconnect = true;
        aborted = true;
        break;
      }
    }

    gen::command_step step = generator.next(model);
    if (step.args.empty() || step.args[0].empty()) {
      reporter.note_generation_failure();
      run_error = "generator produced an empty command";
      aborted = true;
      break;
    }
    std::string validation_error;
    if (!validate_command(cat, step.args, validation_error)) {
      reporter.note_generation_failure();
      run_error = "generated command failed live catalog validation: " +
                  validation_error;
      aborted = true;
      break;
    }
    model::state next = model;
    model::apply_result predicted = next.apply(step.args);
    if (!predicted.valid) {
      reporter.note_generation_failure();
      run_error = "generator produced a command not accepted by the model: " +
                  predicted.detail;
      aborted = true;
      break;
    }

    const std::string cmd_name = step.args[0];
    command_stat &st = stats[cmd_name];
    ++st.generated;
    ++generated;
    run_report::query_record rec;
    rec.index = generated;
    rec.family = step.family;
    rec.sql = evidence_command(step.args);
    if (dump_queries)
      std::cerr << format_command(step.args) << std::endl;

    command_result cr =
        conn.command(step.args, static_cast<int>(timeout_ms));
    rec.elapsed_ms = cr.elapsed_ms;

    auto set_failure_rng = [&]() {
      rec.rng_state_before = seed_snapshot_json(seed, generated);
    };

    if (cr.state == command_result::status::timeout) {
      rec.status = "timeout";
      rec.sqlstate = "REDIS_TIMEOUT";
      rec.message = "Redis command timed out after " +
                    std::to_string(timeout_ms) + " ms" +
                    (cr.error.empty() ? "" : ": " + cr.error);
      rec.executed = true;
      rec.result_checked = false;
      set_failure_rng();
      ++st.timeouts;
      reporter.note_broken_connection();
      reporter.query(rec);
      if (!try_reconnect() || !reset_after_transport_failure()) {
        unrecoverable_disconnect = !conn.is_connected();
        aborted = true;
        break;
      }
    } else if (cr.state == command_result::status::connection_lost ||
               cr.state == command_result::status::protocol_error) {
      bool proto =
          cr.state == command_result::status::protocol_error;
      rec.status = "unexpected_error";
      rec.sqlstate = proto ? "REDIS_PROTOCOL_ERROR" : "REDIS_CONNECTION_LOST";
      rec.message = std::string(proto ? "RESP protocol error: "
                                      : "Redis connection lost: ") +
                    (cr.error.empty() ? std::string("unknown error")
                                      : cr.error);
      rec.executed = true;
      rec.result_checked = false;
      set_failure_rng();
      ++st.transport_errors;
      reporter.note_broken_connection();
      reporter.query(rec);
      if (!try_reconnect() || !reset_after_transport_failure()) {
        unrecoverable_disconnect = !conn.is_connected();
        aborted = true;
        break;
      }
    } else {
      const value &reply = cr.reply;
      if (predicted.expect_error) {
        if (reply.is_error() &&
            error_prefix(predicted.reply.text) == error_prefix(reply.text)) {
          rec.status = "expected_error";
          std::string prefix = error_prefix(reply.text);
          rec.sqlstate = prefix.empty() ? "REDIS_ERROR" : "REDIS_" + prefix;
          rec.message = reply.text;
          rec.executed = true;
          rec.result_checked = false;
          rec.result_digest = format_value(reply);
          rec.result_preview = reply_preview(reply);
          ++st.expected_errors;
          reporter.query(rec);
        } else {
          rec.status = "result_mismatch";
          rec.sqlstate = "REDIS_RESULT_MISMATCH";
          rec.message = "model expected " + format_value(predicted.reply) +
                        ", server returned " + format_value(reply);
          rec.executed = true;
          rec.result_checked = true;
          rec.result_digest = format_value(reply);
          rec.result_preview = reply_preview(reply);
          rec.check_kind = "model_error";
          set_failure_rng();
          ++st.mismatches;
          reporter.query(rec);
          if (!reset_state()) {
            aborted = true;
            break;
          }
          ++resets_after_mismatch;
        }
      } else if (replies_equal(predicted.reply, reply)) {
        rec.status = "ok";
        rec.executed = true;
        rec.result_checked = true;
        rec.check_kind = "model_exact";
        rec.result_digest = format_value(reply);
        rec.result_preview = reply_preview(reply);
        if (reply.kind == value_kind::array)
          rec.rows = static_cast<long>(reply.elements.size());
        else if (reply.kind == value_kind::nil)
          rec.rows = 0;
        else
          rec.rows = 1;
        model = std::move(next);
        ++st.ok;
        reporter.query(rec);
      } else {
        rec.status = "result_mismatch";
        rec.sqlstate = "REDIS_RESULT_MISMATCH";
        rec.message = "model expected " + format_value(predicted.reply) +
                      ", server returned " + format_value(reply);
        rec.executed = true;
        rec.result_checked = true;
        rec.result_digest = format_value(reply);
        rec.result_preview = reply_preview(reply);
        rec.check_kind = "model_exact";
        set_failure_rng();
        ++st.mismatches;
        reporter.query(rec);
        if (!reset_state()) {
          aborted = true;
          break;
        }
        ++resets_after_mismatch;
      }
    }

    if (verbose && generated % 1000 == 0) {
      std::cerr << "redis: generated=" << generated
                << " ok=" << reporter.count("ok")
                << " expected_errors=" << reporter.count("expected_error")
                << " mismatches=" << reporter.count("result_mismatch")
                << " timeouts=" << reporter.count("timeout") << std::endl;
    }
  }

  if (aborted && verbose && !run_error.empty())
    std::cerr << "redis: aborting: " << run_error << std::endl;

  return finish_and_write(aborted ? 1 : 0);
}

} // namespace

bool is_redis_invocation(const std::map<std::string, std::string> &options)
{
  if (options.count("generator") &&
      lower_copy(options.at("generator")) == "redis")
    return true;
  if (options.count("target")) {
    const std::string &target = options.at("target");
    if (starts_with(target, "redis://") || starts_with(target, "rediss://"))
      return true;
  }
  if (options.count("redis-key-prefix"))
    return true;
  return false;
}

int run_redis_fuzz(const std::map<std::string, std::string> &options)
{
  try {
    return run_redis_impl(options);
  } catch (const std::exception &e) {
    std::cerr << "Redis backend failed: " << e.what() << std::endl;
    return 2;
  }
}

} // namespace redis