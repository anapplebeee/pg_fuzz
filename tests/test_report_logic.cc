/// @file
/// @brief Pure unit tests for run_report and sql_minimizer (no database).

#include "run_report.hh"
#include "sql_minimizer.hh"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

void require(bool ok, const std::string &message)
{
  if (!ok)
    throw std::runtime_error(message);
}

bool contains(const std::string &hay, const std::string &needle)
{
  return hay.find(needle) != std::string::npos;
}

std::string slurp(const std::string &path)
{
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

} // namespace

int main()
try {
  using namespace run_report;

  // JSON escaping
  require(json_escape("a\"b\\c\n\t") == "\"a\\\"b\\\\c\\n\\t\"",
          "json_escape basic");
  require(json_escape(std::string("\x01", 1)) == "\"\\u0001\"",
          "json_escape control");

  // Error classification
  require(classify_error("22012", "division by zero") == error_class::expected,
          "22 class expected");
  require(classify_error("22012", "division by zero", true) ==
              error_class::unexpected,
          "strict class 22 unexpected");
  require(classify_error("22023", "invalid hexadecimal data") ==
              error_class::expected,
          "default 22023 expected");
  require(classify_error("22023", "invalid hexadecimal data", true) ==
              error_class::unexpected,
          "strict 22023 unexpected");
  require(classify_error("23505", "duplicate key value violates unique constraint", true) ==
              error_class::expected,
          "strict 23 stays expected");
  require(classify_error("23505", "duplicate key value violates unique constraint") == error_class::expected,
          "23 class expected");
  require(classify_error("55P03",
      "could not obtain lock on relation \"fixture\".\"t\"", true) ==
              error_class::expected,
          "NOWAIT lock conflict is expected under concurrent sessions");
  require(classify_error("55P03", "could not obtain lock on relation") ==
              error_class::expected,
          "55P03 lock not available expected");
  require(classify_error("57014", "canceling statement due to statement timeout") == error_class::timeout,
          "timeout SQLSTATE");
  require(classify_error("", "ERROR: canceling statement due to statement timeout") == error_class::timeout,
          "timeout message");
  require(classify_error("42501", "permission denied") == error_class::environmental,
          "privilege environmental");
  require(classify_error("08006", "connection failure") == error_class::environmental,
          "connection environmental");
  require(classify_error("42601", "syntax error") == error_class::unexpected,
          "syntax unexpected");
  require(classify_error("42P01", "relation does not exist") == error_class::unexpected,
          "undefined relation unexpected");
  require(classify_error("42883", "function does not exist") == error_class::unexpected,
          "undefined function unexpected");
  require(classify_error("0A000", "feature not supported") == error_class::unexpected,
          "unsupported feature unexpected");
  require(classify_error("0A000",
      "cannot alter type of a column used by a view or rule") ==
              error_class::expected,
          "view-dependent column type change expected");
  require(classify_error("0A000",
      "cannot truncate a table referenced in a foreign key constraint") ==
              error_class::expected,
          "truncate FK dependency expected");
  require(classify_error("0A000",
      "timestamps cannot be binned into intervals containing months or years") ==
              error_class::expected,
          "time_bucket month/year interval expected");
  require(classify_error("0A000", "other unsupported feature") ==
              error_class::unexpected,
          "unrelated 0A000 remains unexpected");
  require(classify_error("0A000",
      "unsupported XML feature\nDETAIL:  This functionality requires the "
      "server to be built with libxml support.") == error_class::environmental,
          "missing libxml support is environmental");
  require(classify_error("XX000", "internal error") == error_class::unexpected,
          "internal unexpected");

  // Fingerprint normalization and dedup
  require(error_fingerprint("22012", "division by zero") ==
              error_fingerprint("22012", "division by zero"),
          "fingerprint stable");
  require(error_fingerprint("42601", "near 'ABC': syntax") ==
              "42601|near '?': syntax",
          "fingerprint replaces quoted literal with one placeholder");
  require(error_fingerprint("22P02", "invalid input syntax for type integer: \"12\"") ==
              error_fingerprint("22P02", "invalid input syntax for type integer: \"99\""),
          "fingerprint normalizes quoted literals");
  require(error_fingerprint("22003", "value 123 out of range for type integer") ==
              error_fingerprint("22003", "value 7 out of range for type integer"),
          "fingerprint normalizes numbers");
  require(error_fingerprint("22012", "division by zero") !=
              error_fingerprint("23505", "duplicate key"),
          "fingerprint keeps sqlstate");

  // Credentials may appear in URI authority, options, or escaped values.
  for (const auto &dsn : {
       "host=localhost port=5432 password=secret user=rjdb",
       "host=h password='a b' dbname=x",
       "postgresql://user:fixture_password@localhost/example",
       "postgresql://localhost/example?password=fixture_password",
       "passfile=/tmp/private_fixture sslkey=/tmp/private_fixture",
       "options='-c custom.secret=fixture_password'"})
    require(sanitize_conninfo(dsn) == "[redacted]",
            "no DSN material retained in evidence");

  // Reporter evidence directory, dedup and summary
  std::string root = (std::filesystem::temp_directory_path() /
      ("sqlsmith_report_test_" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()))).string();
  run_config cfg;
  cfg.seed = 17;
  cfg.dialect = "postgres";
  cfg.target_sanitized = "postgresql://fixture:secret@localhost/example";
  cfg.database_name = "pg_fuzz_test";
  cfg.server_version = "16.4";
  cfg.server_banner = "PostgreSQL 16.4 fixture";
  cfg.generator_version = "pg16";
  cfg.evidence_root = root;
  cfg.fail_on_unexpected = true;
  cfg.initial_rng_state = "17 4242 1";
  reporter rep;
  rep.begin(cfg);
  require(!rep.run_dir().empty(), "run dir created");
  query_record ok;
  ok.index = 1;
  ok.family = "select_query";
  ok.sql = "select 1";
  ok.status = "ok";
  ok.rows = 1;
  ok.elapsed_ms = 0.5;
  ok.syntax_candidates = {"where/omitted", "where/included", "limit/included"};
  ok.syntax_selected = {"where/included"};
  ok.repeatability_outcome = "inconclusive";
  ok.repeatability_detail = "exact row bag exceeds capture budget";
  ok.repeatability_second_digest = "second-diagnostic-digest";
  rep.query(ok);
  for (int i = 0; i < 2; ++i) {
    query_record bad;
    bad.index = 2 + i;
    bad.family = "select_agg";
    bad.sql = i == 0 ? "select a from t" : "select b from u";
    bad.status = "unexpected_error";
    bad.sqlstate = "42P01";
    bad.message = "relation \"x" + std::to_string(i) + "\" does not exist";
    bad.elapsed_ms = 1.0;
    bad.rng_state_before = "state-" + std::to_string(i);
    rep.query(bad);
  }
  query_record expected;
  expected.index = 4;
  expected.family = "select_query";
  expected.sql = "select 1/0";
  expected.status = "expected_error";
  expected.sqlstate = "22012";
  expected.message = "division by zero";
  rep.query(expected);
  query_record skipped;
  skipped.index = 5;
  skipped.family = "select_query";
  skipped.sql = "select 2";
  skipped.status = "skipped";
  skipped.executed = false;
  skipped.syntax_selected = {"where/omitted"};
  skipped.syntax_candidates = {"where/omitted", "where/included"};
  rep.query(skipped);
  query_record checked_ok;
  checked_ok.index = 6;
  checked_ok.family = "select_query";
  checked_ok.sql = "select 1 from dual";
  checked_ok.status = "ok";
  checked_ok.rows = 1;
  checked_ok.result_checked = true;
  checked_ok.result_digest = "0123456789abcdef";
  checked_ok.result_preview = "1";
  rep.query(checked_ok);
  query_record mismatch;
  mismatch.index = 7;
  mismatch.family = "oracle_expr_selfcheck";
  mismatch.sql = "select 0 from dual";
  mismatch.status = "result_mismatch";
  mismatch.rows = 1;
  mismatch.result_checked = true;
  mismatch.result_digest = "fedcba9876543210";
  mismatch.result_preview = "0";
  mismatch.message = "self-check expected one row with value 1, got rows=1 first_row=[0]";
  mismatch.rng_state_before = "state-mismatch";
  rep.query(mismatch);
  query_record parser_error;
  parser_error.index = 8;
  parser_error.family = "oracle_alter_package";
  parser_error.sql = "alter package p compile;";
  parser_error.status = "parser_error";
  parser_error.executed = false;
  parser_error.sqlstate = "42601";
  parser_error.message = "parser rejected SQL [42601] at character 17: syntax error";
  parser_error.rng_state_before = "state-parser";
  rep.query(parser_error);
  rep.verify_case("expr_arithmetic", true, "passed");
  rep.verify_case("subquery_depth", false, "mismatch");
  std::string summary = rep.finish("\"post_test\": {\"cleanup_ok\": true}");
  require(rep.generated() == 8, "reporter generated count");
  require(rep.count("ok") == 2, "reporter ok count");
  require(rep.unexpected() == 4, "reporter unexpected count");
  require(rep.unique_errors() == 4, "reporter unique error dedup");
  require(rep.result_checked() == 2, "reporter result checked count");
  require(rep.result_mismatches() == 1, "reporter result mismatch count");
  require(rep.exit_code() == 1, "fail-on-unexpected exit code");
  require(contains(summary, "\"unexpected_errors\": 4"), "summary unexpected");
  require(contains(summary, "\"generator_version\": \"pg16\""),
          "summary generator version");
  require(contains(summary, "PostgreSQL 16.4 fixture") &&
          contains(slurp(rep.run_dir() + "/manifest.json"), "PostgreSQL 16.4 fixture"),
          "original server banner preserved in summary and manifest");
  require(contains(summary, "\"unique_errors\": 4"), "summary unique errors");
  require(contains(summary, "\"generator_decision_coverage\":") &&
          contains(summary, "\"discovered_candidates\": 3") &&
          contains(summary, "\"missing_candidates\": [\"limit/included\"]"),
          "branch evidence distinguishes missing and selected candidates");

  require(contains(summary, "\"classification\": \"parser_error\""),
          "parser error classification");
  require(contains(summary, "\"result_checked\": 2"), "summary result checked");
  require(contains(summary, "\"result_mismatches\": 1"), "summary result mismatches");
  require(contains(summary, "\"classification\": \"result_mismatch\""),
          "result mismatch classification");
  require(contains(summary, "\"passed\": 1"), "verification summary");
  require(contains(summary, "post_test"), "extra members preserved");
  require(!contains(summary, "secret"), "target redacted in summary");
  require(!contains(slurp(rep.run_dir() + "/manifest.json"), "secret"),
          "target redacted in manifest");
  require(std::filesystem::exists(rep.run_dir() + "/summary.json"),
          "summary.json exists");
  require(std::filesystem::exists(rep.run_dir() + "/manifest.json"),
          "manifest.json exists");
  require(std::filesystem::exists(rep.run_dir() + "/queries.jsonl"),
          "queries.jsonl exists");
  require(std::filesystem::exists(rep.run_dir() + "/errors.jsonl"),
          "errors.jsonl exists");
  std::string qlines = slurp(rep.run_dir() + "/queries.jsonl");
  size_t newlines = 0;
  for (char c : qlines)
    if (c == '\n')
      ++newlines;
  require(newlines == 8, "queries.jsonl has one line per record including skipped");
  require(contains(qlines, "\"executed\": false"),
          "skipped record retained in queries.jsonl");
  require(contains(qlines, "\"result_checked\": true"),
          "result_checked serialized in queries.jsonl");
  require(contains(qlines, "\"result_digest\": \"0123456789abcdef\""),
          "result digest serialized in queries.jsonl");
  require(contains(qlines, "\"result_preview\": \"0\""),
          "result preview serialized in queries.jsonl");
  require(contains(qlines, "\"repeatability_outcome\": \"inconclusive\"") &&
          contains(qlines, "\"repeatability_detail\": \"exact row bag exceeds capture budget\"") &&
          contains(qlines, "\"repeatability_second_digest\": \"second-diagnostic-digest\""),
          "repeatability evidence preserved independently of result_checked");
  require(contains(qlines, "\"rng_state_before\": \"state-0\""),
          "rng state before serialized for unexpected errors");
  require(std::filesystem::exists(rep.run_dir() + "/rng_state.initial"),
          "initial rng state evidence exists");
  require(contains(slurp(rep.run_dir() + "/rng_state.initial"), "17 4242 1"),
          "initial rng state content");
  require(std::filesystem::exists(rep.run_dir() + "/repro/error-2.sql") &&
              slurp(rep.run_dir() + "/repro/error-2.sql") == "select a from t\n",
          "repro SQL example saved for first error occurrence");
  require(slurp(rep.run_dir() + "/repro/error-2.rngstate") == "state-0\n",
          "repro RNG state saved for first error occurrence");
  require(std::filesystem::exists(rep.run_dir() + "/repro/error-7.sql") &&
              slurp(rep.run_dir() + "/repro/error-7.rngstate") ==
                  "state-mismatch\n",
          "repro context saved for result mismatch");
  require(contains(summary, "\"example_rng_state_file\":") &&
              contains(summary, "error-2.rngstate") &&
              contains(summary, "\"rng_state_initial\":"),
          "summary exposes repro context and initial RNG evidence");
  require(contains(slurp(rep.run_dir() + "/manifest.json"),
                   "rng_state.initial"),
          "manifest records initial rng state file");

  // Minimizer tokenizer and delta debugging
  std::vector<std::string> toks = sql_minimizer::tokenize(
      "select 1/0 from t where s = 'a b' -- trailing\n");
  require(toks.size() >= 7, "tokenizer splits atoms");
  require(sql_minimizer::join(toks).find("'a b'") != std::string::npos,
          "string literal kept together");
  auto dollar = sql_minimizer::tokenize("do $$ begin return 1; end $$");
  require(dollar.size() == 2 &&
              dollar[1].find("return 1") != std::string::npos,
          "dollar quoted body kept together");
  auto slash = sql_minimizer::tokenize("select 'a\\' , 2");
  require(slash.size() == 4 && slash[1] == "'a\\'",
          "standard string keeps trailing backslash inside literal");
  auto hash_shift = sql_minimizer::tokenize("select a #>> '{x}'");
  bool saw_hash_shift = false;
  for (const auto &tok : hash_shift)
    if (tok == "#>>")
      saw_hash_shift = true;
  require(saw_hash_shift, "tokenizer prefers longest multi-character operator");

  auto predicate = [](const std::string &sql) {
    return sql.find("1 / 0") != std::string::npos &&
           sql.find("select") != std::string::npos;
  };
  std::string failing =
      "select a, b, c, 1 / 0, d + e from tbl where x = 1 order by y limit 5";
  auto min = sql_minimizer::minimize(failing, predicate, 300);
  require(min.minimized, "minimizer found predicate");
  require(min.minimized_tokens < min.original_tokens, "minimizer reduced tokens");
  require(contains(min.sql, "1 / 0"), "minimized SQL retains failing core");
  require(min.evaluations >= 2, "minimizer recorded evaluations");

  auto nofail = sql_minimizer::minimize(failing,
      [](const std::string &) { return false; }, 50);
  require(!nofail.minimized && nofail.sql == failing,
          "minimizer returns original when predicate false");

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::cout << "PASS report classification/dedup/evidence and minimizer logic\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}