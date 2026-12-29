/// @file
/// @brief Machine-readable live-run report, error classification and evidence.

#include "run_report.hh"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#ifndef _WIN32
#include <unistd.h>
#else
#include <process.h>
#endif

namespace run_report {

namespace {

using steady_clock = std::chrono::steady_clock;

long now_ms()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      steady_clock::now().time_since_epoch()).count();
}

std::string iso_time(std::time_t t)
{
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  std::ostringstream out;
  out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
  return out.str();
}

std::string local_stamp(std::time_t t)
{
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  std::ostringstream out;
  out << std::put_time(&tm, "%Y%m%d-%H%M%S");
  return out.str();
}

std::string lower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

std::string normalize_message(const std::string &message)
{
  std::string out;
  out.reserve(message.size());
  bool in_quote = false;
  bool last_space = false;
  int digits = 0;
  for (size_t i = 0; i < message.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(message[i]);
    if (in_quote) {
      if (c == '\'') {
        if (i + 1 < message.size() && message[i + 1] == '\'') {
          ++i;
          continue;
        }
        in_quote = false;
        out.push_back('\'');
        continue;
      }
      if (c == '\\' && i + 1 < message.size())
        ++i;
      continue;
    }
    if (c == '\'') {
      in_quote = true;
      out.push_back('\'');
      out.push_back('?');
      last_space = false;
      continue;
    }
    if (std::isdigit(c)) {
      if (digits++ == 0)
        out.push_back('?');
      continue;
    }
    digits = 0;
    if (std::isspace(c)) {
      if (!last_space && !out.empty())
        out.push_back(' ');
      last_space = true;
      continue;
    }
    last_space = false;
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  if (out.size() > 180)
    out.resize(180);
  return out;
}

template <class Items>
std::string string_array(const Items &items)
{
  std::ostringstream out;
  out << "[";
  bool first = true;
  for (const auto &item : items) {
    if (!first) out << ",";
    first = false;
    out << json_escape(item);
  }
  out << "]";
  return out.str();
}

std::string opt(const std::string &name, const std::string &value)
{
  return "  \"" + name + "\": " + value;
}

} // namespace

std::string json_escape(const std::string &text)
{
  std::ostringstream out;
  out << '"';
  for (unsigned char c : text) {
    switch (c) {
    case '"': out << "\\\""; break;
    case '\\': out << "\\\\"; break;
    case '\n': out << "\\n"; break;
    case '\r': out << "\\r"; break;
    case '\t': out << "\\t"; break;
    case '\b': out << "\\b"; break;
    case '\f': out << "\\f"; break;
    default:
      if (c < 0x20)
        out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
            << static_cast<int>(c) << std::dec;
      else
        out << static_cast<char>(c);
    }
  }
  out << '"';
  return out.str();
}

namespace {

// The summary and JSONL evidence share exactly the same serializer.
std::string error_group_json(const error_group &g)
{
  std::ostringstream out;
  out << "{\"fingerprint\": " << json_escape(g.fingerprint)
      << ", \"sqlstate\": " << json_escape(g.sqlstate)
      << ", \"message\": " << json_escape(g.normalized_message)
      << ", \"classification\": " << json_escape(g.classification)
      << ", \"classifications\": {";
  size_t i = 0;
  for (const auto &kv : g.classifications) {
    if (i++) out << ", ";
    out << json_escape(kv.first) << ": " << kv.second;
  }
  out << "}, \"count\": " << g.count
      << ", \"example_family\": " << json_escape(g.example_family)
      << ", \"example_index\": " << g.example_index
      << ", \"example_elapsed_ms\": " << std::fixed << std::setprecision(3)
      << g.example_elapsed_ms
      << ", \"example_sql_file\": " << json_escape(g.example_sql_file)
      << ", \"example_rng_state_file\": " << json_escape(g.example_rng_state_file)
      << ", \"example_sql\": " << json_escape(g.example_sql) << "}";
  return out.str();
}

std::string classification_for_status(const std::string &status)
{
  if (status == "parser_error" || status == "result_mismatch" ||
      status == "timeout" || status == "skipped" || status == "ok")
    return status;
  if (status == "expected_error") return "expected";
  if (status == "environmental_error") return "environmental";
  return "unexpected";
}

} // namespace

const char *class_name(error_class kind)
{
  switch (kind) {
  case error_class::expected: return "expected";
  case error_class::timeout: return "timeout";
  case error_class::environmental: return "environmental";
  case error_class::unexpected: return "unexpected";
  }
  return "unexpected";
}

error_class classify_error(const std::string &sqlstate,
                           const std::string &message,
                           bool strict_data_exceptions)
{
  std::string state = sqlstate;
  std::string msg = lower(message);

  if (state == "57014" || msg.find("canceling statement due to statement timeout") != std::string::npos ||
      msg.find("statement timeout") != std::string::npos)
    return error_class::timeout;

  if (state.size() >= 2) {
    std::string cls = state.substr(0, 2);
    if (cls == "22") {
      // Oracle-compatible generators emit valid, type-checked expressions.
      // A SQLSTATE class 22 error there is a semantic defect (e.g. odd-length
      // HEXTORAW or invalid format model accepted by Oracle), not random
      // DML noise; never silently downgrade it to expected_error.
      if (strict_data_exceptions)
        return error_class::unexpected;
      return error_class::expected;                     // data exception
    }
    if (state == "55P03") {
      // lock_not_available is the documented result of NOWAIT lock attempts
      // colliding with another concurrent session; treat it as an expected
      // operational outcome rather than an engine defect.
      return error_class::expected;
    }
    if (cls == "23") return error_class::expected;      // integrity constraint
    if (cls == "54") return error_class::expected;      // program/resource limit
    if (cls == "42" && state == "42501") return error_class::environmental;
    if (cls == "08") return error_class::environmental; // connection exception
    if (cls == "53") return error_class::environmental; // insufficient resources
    if (cls == "58") return error_class::environmental; // system error
    if (state == "57P01" || state == "57P02" || state == "57P03")
      return error_class::environmental;
  }

  // A missing language/extension handler or an unavailable feature on a
  // disposable superuser test database is environmental, but a syntax error
  // (42601), undefined object (42P01/42703/42883), or unsupported construct
  // (0A000) stays unexpected: it is exactly what the fuzzer is meant to find.
  // A pre_test fixture view can depend on a generated table column; PostgreSQL
// rejects ALTER COLUMN TYPE on such columns with 0A000.  That dependency is a
// known consequence of the fixture schema, not an engine bug.  Other 0A000
// unsupported constructs remain unexpected.
  if (state == "0A000" &&
      (msg.find("cannot alter type of a column used by a view or rule") !=
           std::string::npos ||
       msg.find("cannot truncate a table referenced in a foreign key "
                "constraint") != std::string::npos ||
       msg.find("cannot be binned into intervals containing months or "
                "years") != std::string::npos))
    return error_class::expected;

  // XML helpers exist in pg_proc even on builds compiled without libxml;
  // calling them there is a build-configuration limitation, not an engine
  // bug.  Keep the diagnostic visible in the summary as environmental.
  if (state == "0A000" &&
      (msg.find("unsupported xml feature") != std::string::npos ||
       msg.find("requires the server to be built with libxml support") !=
           std::string::npos))
    return error_class::environmental;

  if (state == "55000" &&
      (msg.find("extension") != std::string::npos ||
       msg.find("must be owner") != std::string::npos))
    return error_class::environmental;

  return error_class::unexpected;
}

std::string error_fingerprint(const std::string &sqlstate,
                              const std::string &message)
{
  return sqlstate + "|" + normalize_message(message);
}

std::string sanitize_conninfo(const std::string &conninfo)
{
  // Connection strings can be URIs or quoted/escaped key/value lists with
  // arbitrary authentication options. Never persist any part of a raw DSN.
  // Database name, server version and compatibility mode are recorded
  // separately from the actual connection.
  return conninfo.empty() ? "" : "[redacted]";
}

reporter::reporter() = default;

reporter::~reporter()
{
  if (queries_out_.is_open())
    queries_out_.close();
}

void reporter::write_text_file(const std::string &path,
                               const std::string &text) const
{
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out)
    throw std::runtime_error("cannot open evidence output: " + path);
  out << text;
  out.close();
  if (!out)
    throw std::runtime_error("cannot write evidence output: " + path);
}

void reporter::begin(const run_config &config)
{
  cfg_ = config;
  auto now = std::chrono::system_clock::to_time_t(
      std::chrono::system_clock::now());
  started_at_ = iso_time(now);
  started_ms_ = now_ms();
  begun_ = true;
  records_ = executed_ = ok_ = expected_errors_ = environmental_errors_ = 0;
  unexpected_errors_ = timeouts_ = skipped_ = broken_connections_ = 0;
  generation_failures_ = total_rows_ = rows_known_ = 0;
  result_checked_ = result_mismatches_ = 0;
  total_elapsed_ms_ = 0;
  families_.clear();
  errors_.clear();
  syntax_candidates_.clear();
  syntax_generated_.clear();
  syntax_executed_.clear();
  syntax_executed_ok_.clear();
  syntax_checked_.clear();
  syntax_traced_queries_ = 0;
  verification_lines_.clear();
  verification_records_.clear();
  verification_total_ = verification_passed_ = 0;
  sql_seen_.clear();
  unique_executed_sql_ = 0;
  statuses_.clear();

  if (!cfg_.evidence_root.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(cfg_.evidence_root, ec);
    if (ec)
      throw std::runtime_error("cannot create evidence root: " + ec.message());
    std::string base = cfg_.evidence_root + "/run-" + local_stamp(now) +
                       "-" + std::to_string(
#ifdef _WIN32
                           _getpid()
#else
                           ::getpid()
#endif
                       );
    std::string dir = base;
    for (int i = 1; !std::filesystem::create_directory(dir, ec); ++i) {
      if (ec)
        throw std::runtime_error("cannot create evidence run directory: " +
                                 ec.message());
      dir = base + "-" + std::to_string(i);
    }
    run_dir_ = dir;
    cfg_.run_id = std::filesystem::path(dir).filename().string();
    queries_out_.open(dir + "/queries.jsonl",
                      std::ios::binary | std::ios::trunc);
    if (!queries_out_)
      throw std::runtime_error("cannot open queries evidence");
  } else if (!cfg_.report_path.empty()) {
    cfg_.run_id = "run-" + local_stamp(now);
  }
}

void reporter::ensure_started()
{
  if (!begun_) {
    run_config fallback;
    begin(fallback);
  }
}

void reporter::query(const query_record &record)
{
  ensure_started();
  ++records_;
  if (!record.sql.empty())
    sql_seen_.emplace(record.sql, false);
  statuses_[record.status]++;
  family_count &fc = families_[record.family];
  ++fc.generated;
  if (!record.syntax_selected.empty())
    ++syntax_traced_queries_;
  syntax_candidates_.insert(record.syntax_candidates.begin(), record.syntax_candidates.end());
  syntax_generated_.insert(record.syntax_selected.begin(), record.syntax_selected.end());
  if (record.executed) {
    syntax_executed_.insert(record.syntax_selected.begin(), record.syntax_selected.end());
    if (record.status == "ok")
      syntax_executed_ok_.insert(record.syntax_selected.begin(), record.syntax_selected.end());
    if (record.result_checked &&
        (record.status == "ok" || record.status == "result_mismatch"))
      syntax_checked_.insert(record.syntax_selected.begin(), record.syntax_selected.end());
  }
  if (queries_out_.is_open()) {
    queries_out_ << "{\"index\": " << record.index
                 << ", \"family\": " << json_escape(record.family)
                 << ", \"status\": " << json_escape(record.status)
                 << ", \"sqlstate\": " << json_escape(record.sqlstate)
                 << ", \"message\": " << json_escape(record.message)
                 << ", \"rows\": " << record.rows
                 << ", \"elapsed_ms\": " << std::fixed << std::setprecision(3)
                 << record.elapsed_ms
                 << ", \"executed\": " << (record.executed ? "true" : "false")
                 << ", \"result_checked\": "
                 << (record.result_checked ? "true" : "false")
                 << ", \"result_digest\": "
                 << json_escape(record.result_digest)
                 << ", \"result_preview\": "
                 << json_escape(record.result_preview)
                 << ", \"repeatability_outcome\": " << json_escape(record.repeatability_outcome)
                 << ", \"repeatability_detail\": " << json_escape(record.repeatability_detail)
                 << ", \"repeatability_second_digest\": " << json_escape(record.repeatability_second_digest)
                 << ", \"repeatability_second_sqlstate\": " << json_escape(record.repeatability_second_sqlstate)
                 << ", \"target_ids\": [";
    for (size_t ti = 0; ti < record.target_ids.size(); ++ti) {
      if (ti)
        queries_out_ << ", ";
      queries_out_ << json_escape(record.target_ids[ti]);
    }
    queries_out_ << "], \"syntax_selected\": " << string_array(record.syntax_selected)
                 << ", \"syntax_candidates\": " << string_array(record.syntax_candidates)
                 << ", \"native_rhs_forms\": " << string_array(record.native_rhs_forms)
                 << ", \"check_kind\": "
                 << json_escape(record.check_kind)
                 << ", \"sweep\": " << (record.sweep ? "true" : "false")
                 << ", \"sql\": " << json_escape(record.sql);
    if (!record.rng_state_before.empty())
      queries_out_ << ", \"rng_state_before\": "
                   << json_escape(record.rng_state_before);
    queries_out_ << "}\n";
    queries_out_.flush();
    if (!queries_out_)
      throw std::runtime_error("cannot write queries evidence");
  }
  const bool parser_error = record.status == "parser_error";
  if (!record.executed && !parser_error) {
    ++skipped_;
    ++fc.skipped;
    return;
  }
  if (record.executed) {
    ++executed_;
    if (record.rows >= 0) {
      total_rows_ += record.rows;
      ++rows_known_;
    }
    total_elapsed_ms_ += record.elapsed_ms;
    bool &first_execution_seen = sql_seen_[record.sql];
    if (!first_execution_seen) {
      first_execution_seen = true;
      ++unique_executed_sql_;
    }

    if (record.result_checked) {
      ++result_checked_;
      ++fc.result_checked;
    }
  }
  if (parser_error) {
    ++unexpected_errors_;
    ++fc.unexpected_errors;
  } else if (record.status == "ok") {
    ++ok_;
    ++fc.ok;
  } else if (record.status == "expected_error") {
    ++expected_errors_;
    ++fc.expected_errors;
  } else if (record.status == "environmental_error") {
    ++environmental_errors_;
    ++fc.environmental_errors;
  } else if (record.status == "timeout") {
    ++timeouts_;
    ++fc.timeouts;
  } else if (record.status == "skipped") {
    ++skipped_;
    ++fc.skipped;
  } else if (record.status == "result_mismatch") {
    ++unexpected_errors_;
    ++result_mismatches_;
    ++fc.unexpected_errors;
    ++fc.result_mismatches;
  } else {
    ++unexpected_errors_;
    ++fc.unexpected_errors;
  }

  if (!record.sqlstate.empty() || record.status != "ok") {
    std::string fp = error_fingerprint(record.sqlstate, record.message);
    error_group &g = errors_[fp];
    if (g.count == 0) {
      g.fingerprint = fp;
      g.sqlstate = record.sqlstate;
      g.normalized_message = normalize_message(record.message);
      g.classification = classification_for_status(record.status);
      g.example_family = record.family;
      g.example_sql = record.sql;
      g.example_elapsed_ms = record.elapsed_ms;
      g.example_index = record.index;
      if (!run_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(run_dir_ + "/repro", ec);
        std::string suffix = std::to_string(record.index);
        if (!record.sql.empty()) {
          g.example_sql_file = run_dir_ + "/repro/error-" + suffix + ".sql";
          write_text_file(g.example_sql_file, record.sql + "\n");
        }
        if (!record.rng_state_before.empty()) {
          g.example_rng_state_file =
              run_dir_ + "/repro/error-" + suffix + ".rngstate";
          write_text_file(g.example_rng_state_file,
                          record.rng_state_before + "\n");
        }
      }
    }
    ++g.count;
    ++g.classifications[classification_for_status(record.status)];
  }
}

void reporter::verify_case(const std::string &name, bool passed,
                           const std::string &detail)
{
  ++verification_total_;
  if (passed)
    ++verification_passed_;
  verification_records_.push_back(
      "{\"name\": " + json_escape(name) + ", \"passed\": " +
      (passed ? "true" : "false") + ", \"detail\": " +
      json_escape(detail) + "}");
}

long reporter::count(const std::string &status) const
{
  auto it = statuses_.find(status);
  return it == statuses_.end() ? 0 : it->second;
}

int reporter::exit_code() const
{
  if (cfg_.fail_on_unexpected &&
      (unexpected_errors_ > 0 || verification_passed_ != verification_total_))
    return 1;
  return 0;
}

std::string reporter::summary_json(const std::string &extra_members) const
{
  std::ostringstream out;
  out << "{\n";
  out << opt("format", json_escape("sqlsmith-run-report-v1")) << ",\n";
  out << opt("tool", json_escape(cfg_.tool)) << ",\n";
  out << opt("version", json_escape(cfg_.version)) << ",\n";
  out << opt("run_id", json_escape(cfg_.run_id)) << ",\n";
  out << opt("started_at", json_escape(started_at_)) << ",\n";
  out << opt("finished_at", json_escape(finished_at_)) << ",\n";
  out << opt("duration_ms", std::to_string(duration_ms_)) << ",\n";
  out << opt("seed", std::to_string(cfg_.seed)) << ",\n";
  out << opt("dialect", json_escape(cfg_.dialect)) << ",\n";
  out << opt("target", json_escape(sanitize_conninfo(cfg_.target_sanitized)))
      << ",\n";
  out << "  \"database\": {\"name\": " << json_escape(cfg_.database_name)
      << ", \"server_version\": " << json_escape(cfg_.server_version)
      << ", \"server_banner\": " << json_escape(cfg_.server_banner)
      << ", \"generator_version\": "
      << json_escape(cfg_.generator_version)
      << ", \"compatible_mode\": " << json_escape(cfg_.compatible_mode)
      << "},\n";
  out << "  \"options\": {\"max_queries\": " << cfg_.max_queries
      << ", \"max_seconds\": " << cfg_.max_seconds
      << ", \"subquery_depth\": " << cfg_.subquery_depth
      << ", \"pre_test\": " << (cfg_.pre_test ? "true" : "false")
      << ", \"safe_only\": " << (cfg_.safe_only ? "true" : "false")
      << ", \"branch_balance\": " << (cfg_.branch_balance ? "true" : "false")
      << ", \"verify\": " << (cfg_.verify ? "true" : "false")
      << ", \"fail_on_unexpected\": "
      << (cfg_.fail_on_unexpected ? "true" : "false") << "},\n";
  out << "  \"counts\": {\"generated\": " << records_
      << ", \"executed\": " << executed_
      << ", \"ok\": " << ok_
      << ", \"expected_errors\": " << expected_errors_
      << ", \"environmental_errors\": " << environmental_errors_
      << ", \"unexpected_errors\": " << unexpected_errors_
      << ", \"timeouts\": " << timeouts_
      << ", \"skipped\": " << skipped_
      << ", \"broken_connections\": " << broken_connections_
      << ", \"generation_failures\": " << generation_failures_
      << ", \"result_checked\": " << result_checked_
      << ", \"result_mismatches\": " << result_mismatches_
      << ", \"unique_sql\": " << unique_sql()
      << ", \"unique_generated_sql\": " << unique_generated_sql()
      << ", \"unique_executed_sql\": " << unique_sql()
      << ", \"unique_errors\": " << errors_.size()
      << ", \"avg_elapsed_ms\": "
      << std::fixed << std::setprecision(3)
      << (executed_ ? total_elapsed_ms_ / executed_ : 0.0)
      << "},\n";
  out << "  \"coverage_scope\": "
      << json_escape("runtime counts are per generated statement family; "
                     "grammar sub-rule coverage is NOT_MEASURED and keyword "
                     "grammar coverage is NOT_MEASURED") << ",\n";
  std::vector<std::string> missing_branches;
  for (const auto &id : syntax_candidates_)
    if (!syntax_generated_.count(id))
      missing_branches.push_back(id);
  out << "  \"generator_decision_coverage\": {"
      << "\"scope\": " << json_escape("instrumented emitted grammar-tree and visited AST choices on retained generated statements; not official grammar RHS coverage")
      << ", \"official_grammar_branch_denominator\": " << json_escape("NOT_MEASURED")
      << ", \"balanced\": " << (cfg_.branch_balance ? "true" : "false")
      << ", \"traced_queries\": " << syntax_traced_queries_
      << ", \"discovered_candidates\": " << syntax_candidates_.size()
      << ", \"generated\": " << syntax_generated_.size()
      << ", \"executed\": " << syntax_executed_.size()
      << ", \"executed_ok\": " << syntax_executed_ok_.size()
      << ", \"checked_query_outcomes\": " << syntax_checked_.size()
      << ", \"missing_candidates\": " << string_array(missing_branches) << "},\n";
  out << "  \"families\": {\n";
  size_t fi = 0;
  for (const auto &kv : families_) {
    const family_count &f = kv.second;
    out << "    " << json_escape(kv.first) << ": {\"generated\": "
        << f.generated << ", \"ok\": " << f.ok
        << ", \"expected_errors\": " << f.expected_errors
        << ", \"environmental_errors\": " << f.environmental_errors
        << ", \"unexpected_errors\": " << f.unexpected_errors
        << ", \"timeouts\": " << f.timeouts
        << ", \"result_checked\": " << f.result_checked
        << ", \"result_mismatches\": " << f.result_mismatches
        << ", \"skipped\": " << f.skipped << "}"
        << (++fi == families_.size() ? "\n" : ",\n");
  }
  out << "  },\n";
  out << "  \"errors\": [\n";
  size_t ei = 0;
  for (const auto &kv : errors_) {
    const error_group &g = kv.second;
    out << "    " << error_group_json(g)
        << (++ei == errors_.size() ? "\n" : ",\n");
  }
  out << "  ],\n";
  out << "  \"verification\": {\"total\": " << verification_total_
      << ", \"passed\": " << verification_passed_
      << ", \"failed\": " << (verification_total_ - verification_passed_)
      << ", \"cases\": [\n    ";
  for (size_t i = 0; i < verification_records_.size(); ++i) {
    if (i) out << ",\n    ";
    out << verification_records_[i];
  }
  out << "\n  ]},\n";
  out << "  \"evidence\": {\"run_dir\": " << json_escape(run_dir_)
      << ", \"queries\": "
      << json_escape(run_dir_.empty() ? "" : run_dir_ + "/queries.jsonl")
      << ", \"errors\": "
      << json_escape(run_dir_.empty() ? "" : run_dir_ + "/errors.jsonl")
      << ", \"errors_format\": \"jsonl-v2\""
      << ", \"summary\": "
      << json_escape(run_dir_.empty() ? "" : run_dir_ + "/summary.json")
      << ", \"manifest\": "
      << json_escape(run_dir_.empty() ? "" : run_dir_ + "/manifest.json")
      << ", \"repro_dir\": "
      << json_escape(run_dir_.empty() ? "" : run_dir_ + "/repro")
      << ", \"rng_state_initial\": "
      << json_escape(run_dir_.empty() || cfg_.initial_rng_state.empty()
                         ? "" : run_dir_ + "/rng_state.initial")
      << "}";
  if (!extra_members.empty())
    out << ",\n" << extra_members;
  out << "\n}\n";
  return out.str();
}

std::string reporter::finish(const std::string &extra_members)
{
  ensure_started();
  finished_at_ = iso_time(std::chrono::system_clock::to_time_t(
      std::chrono::system_clock::now()));
  duration_ms_ = now_ms() - started_ms_;
  if (queries_out_.is_open()) {
    queries_out_.flush();
    queries_out_.close();
    if (!queries_out_)
      throw std::runtime_error("cannot finish queries evidence");
  }

  std::string summary = summary_json(extra_members);
  if (!run_dir_.empty()) {
    std::ostringstream errs;
    for (const auto &kv : errors_)
      errs << error_group_json(kv.second) << "\n";
    write_text_file(run_dir_ + "/errors.jsonl", errs.str());
    write_text_file(run_dir_ + "/summary.json", summary);
    if (!cfg_.initial_rng_state.empty())
      write_text_file(run_dir_ + "/rng_state.initial",
                      cfg_.initial_rng_state + "\n");

    std::ostringstream manifest;
    manifest << "{\n"
             << opt("format", json_escape("sqlsmith-run-manifest-v1")) << ",\n"
             << opt("run_id", json_escape(cfg_.run_id)) << ",\n"
             << opt("started_at", json_escape(started_at_)) << ",\n"
             << opt("tool", json_escape(cfg_.tool)) << ",\n"
             << opt("version", json_escape(cfg_.version)) << ",\n"
             << opt("seed", std::to_string(cfg_.seed)) << ",\n"
             << opt("dialect", json_escape(cfg_.dialect)) << ",\n"
             << opt("database", json_escape(cfg_.database_name)) << ",\n"
             << opt("server_version", json_escape(cfg_.server_version)) << ",\n"
             << opt("server_banner", json_escape(cfg_.server_banner)) << ",\n"
             << opt("generator_version",
                    json_escape(cfg_.generator_version))
             << ",\n"
             << opt("compatible_mode", json_escape(cfg_.compatible_mode))
             << ",\n"
             << opt("target_sanitized",
                    json_escape(sanitize_conninfo(cfg_.target_sanitized)))
             << ",\n"
             << opt("rng_state_initial_file",
                    json_escape(cfg_.initial_rng_state.empty()
                                    ? "" : run_dir_ + "/rng_state.initial"))
             << "\n}\n";
    write_text_file(run_dir_ + "/manifest.json", manifest.str());
  }
  if (!cfg_.report_path.empty()) {
    std::error_code ec;
    auto parent = std::filesystem::path(cfg_.report_path).parent_path();
    if (!parent.empty())
      std::filesystem::create_directories(parent, ec);
    write_text_file(cfg_.report_path, summary);
  }
  return summary;
}

} // namespace run_report