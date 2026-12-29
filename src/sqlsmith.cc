#include "config.h"

#include <cctype>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <chrono>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>

#ifndef HAVE_BOOST_REGEX
#include <regex>
#else
#include <boost/regex.hpp>
using boost::regex;
using boost::smatch;
using boost::regex_match;
#endif

#include <thread>
#include <typeinfo>

#include "random.hh"
#include "grammar.hh"
#include "grammar_ext.hh"
#include "grammar_tree.hh"
#include "query_depth.hh"
#include "query_budget.hh"
#include "family_scheduler.hh"
#include "result_verify.hh"
#include "target_rotation.hh"
#include "redis_fuzz.hh"
#include "relmodel.hh"
#include "schema.hh"
#include "gitrev.h"

#include "log.hh"
#include "dump.hh"
#include "impedance.hh"
#include "dut.hh"

#ifdef HAVE_LIBSQLITE3
#include "sqlite.hh"
#endif

#ifdef HAVE_MONETDB
#include "monetdb.hh"
#endif

#include "postgres.hh"
#include "live_pretest.hh"
#include "live_verify.hh"
#include "run_report.hh"
#include "sql_minimizer.hh"
#include "skip_filter.hh"
#include "parser/base_parser.hh"

using namespace std;

using namespace std::chrono;

extern "C" {
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
}

/* make the cerr logger globally accessible so we can emit one last
   report on SIGINT */
cerr_logger *global_cerr_logger;

extern "C" void cerr_log_handler(int)
{
  if (global_cerr_logger)
    global_cerr_logger->report();
  exit(1);
}

namespace {

string hex32(uint64_t value)
{
  ostringstream out;
  out << hex << setw(8) << setfill('0') << (value & 0xffffffffULL);
  return out.str();
}

string pre_test_summary_json(const live_pretest::result *res, bool enabled,
                             const string &fixture_sql_path = "")
{
  ostringstream out;
  out << "\"pre_test\": {\"enabled\": " << (enabled ? "true" : "false")
      << ", \"active\": " << (res && res->active ? "true" : "false")
      << ", \"ok\": " << (!res || res->failures.empty() ? "true" : "false")
      << ", \"schema\": " << run_report::json_escape(res ? res->test_schema : "")
      << ", \"fixture_sql\": "
      << run_report::json_escape(fixture_sql_path)
      << ", \"created\": " << (res ? res->created.size() : 0)
      << ", \"failures\": [";
  if (res) {
    for (size_t i = 0; i < res->failures.size(); ++i) {
      if (i) out << ", ";
      out << run_report::json_escape(res->failures[i]);
    }
  }
  out << "], \"objects\": [";
  if (res) {
    for (size_t i = 0; i < res->created.size(); ++i) {
      if (i) out << ", ";
      out << "{\"kind\": "
          << run_report::json_escape(res->created[i].kind)
          << ", \"ident\": "
          << run_report::json_escape(res->created[i].ident) << "}";
    }
  }
  out << "]}";
  return out.str();
}

string quote_sql_ident(const string &ident)
{
  string out = "\"";
  for (char ch : ident) {
    if (ch == '"')
      out += "\"\"";
    else
      out.push_back(ch);
  }
  out.push_back('"');
  return out;
}

bool write_evidence_text(const string &path, const string &content,
                         string &error)
{
  if (path.empty())
    return true;
  ofstream out(path, ios::binary | ios::trunc);
  if (!out) {
    error = "cannot write " + path;
    return false;
  }
  out << content;
  out.close();
  if (!out) {
    error = "failed writing " + path;
    return false;
  }
  return true;
}

string fixture_sql_text(const live_pretest::result &res)
{
  ostringstream out;
  out << "-- sqlsmith pre_test fixture for schema " << res.test_schema
      << " (seed " << res.seed << ")\n";
  for (const auto &obj : res.created) {
    out << "-- " << obj.kind << " " << obj.ident << "\n";
    const string &ddl = obj.ddl;
    out << ddl;
    if (ddl.empty() || ddl.back() != ';')
      out << ';';
    out << "\n";
  }
  return out.str();
}

string fixture_objects_json(const live_pretest::result &res)
{
  ostringstream out;
  out << "{\"format\": \"sqlsmith-pre-test-objects-v1\""
      << ", \"schema\": " << run_report::json_escape(res.test_schema)
      << ", \"objects\": [";
  for (size_t i = 0; i < res.created.size(); ++i) {
    if (i) out << ", ";
    out << "{\"kind\": " << run_report::json_escape(res.created[i].kind)
        << ", \"ident\": " << run_report::json_escape(res.created[i].ident)
        << ", \"ddl\": " << run_report::json_escape(res.created[i].ddl) << "}";
  }
  out << "]}\n";
  return out.str();
}

int run_minimize_mode(const string &target, const string &sql_file,
                      long timeout_ms)
{
  ifstream in(sql_file, ios::binary);
  if (!in) {
    cerr << "cannot read --minimize file: " << sql_file << endl;
    return 2;
  }
  string sql((istreambuf_iterator<char>(in)), istreambuf_iterator<char>());
  if (sql.empty()) {
    cerr << "--minimize input is empty" << endl;
    return 2;
  }

  dut_libpq db(target);
  db.set_statement_timeout_ms(timeout_ms);
  dut_exec_result original = db.execute(sql, false);
  if (original.ok) {
    cerr << "input SQL succeeded; no failure to minimize" << endl;
    return 2;
  }
  if (original.broken) {
    cerr << "input SQL broke the connection; cannot minimize" << endl;
    return 2;
  }
  string original_fp = run_report::error_fingerprint(
      original.sqlstate, original.message);
  auto same_failure = [&](const string &candidate) {
    dut_exec_result r = db.execute(candidate, false);
    if (r.ok || r.broken)
      return false;
    if (run_report::error_fingerprint(r.sqlstate, r.message) == original_fp)
      return true;
    return !original.sqlstate.empty() && r.sqlstate == original.sqlstate;
  };
  sql_minimizer::outcome out = sql_minimizer::minimize(sql, same_failure, 300);
  cout << out.sql << "\n";
  cerr << "minimized " << out.original_tokens << " -> "
       << out.minimized_tokens << " tokens in " << out.evaluations
       << " evaluations" << endl;
  return out.minimized ? 0 : 1;
}

void collect_database_metadata(shared_ptr<schema> schema, string &db_name,
                               string &server_version, string &compat_mode)
{
  db_name.clear();
  server_version = schema ? schema->version : "";
  compat_mode.clear();
  if (auto sp = dynamic_pointer_cast<schema_pqxx>(schema)) {
    try {
      pqxx::work w(sp->c);
      if (schema->generator &&
          schema->generator->kind() == generator_kind::opengauss) {
        // openGauss 9.2-based catalog/server lacks current_setting(text,bool).
        pqxx::result r = w.exec(
            "select current_database(), current_setting('server_version')");
        if (!r.empty()) {
          db_name = r[0][0].as<string>();
          server_version = r[0][1].as<string>();
        }
        try {
          pqxx::result mr =
              w.exec("select current_setting('sql_compatibility')");
          if (!mr.empty())
            compat_mode = mr[0][0].as<string>();
        } catch (const std::exception &) {
        }
      } else {
        pqxx::result r = w.exec(
            "select current_database(), current_setting('server_version'), "
            "coalesce(current_setting('ivorysql.compatible_mode', true), '')");
        if (!r.empty()) {
          db_name = r[0][0].as<string>();
          server_version = r[0][1].as<string>();
          compat_mode = r[0][2].as<string>();
        }
      }
    } catch (const std::exception &e) {
      cerr << "warning: could not query database metadata: " << e.what()
           << endl;
    }
  }
  if (compat_mode.empty() && schema && schema->generator) {
    if (schema->generator->oracle_mode())
      compat_mode = "oracle";
    else if (schema->generator->supports_ivory_family())
      compat_mode = "pg";
  }
}

bool database_name_allowed(const string &db_name, const string &allow_option)
{
  if (db_name.empty())
    return false;
  string lower = db_name;
  for (char &c : lower)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  // Explicit allow list: comma-separated names (trimmed, case-insensitive).
  stringstream allow(allow_option);
  string item;
  while (getline(allow, item, ',')) {
    size_t b = 0, e = item.size();
    while (b < e && std::isspace(static_cast<unsigned char>(item[b])))
      ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(item[e - 1])))
      --e;
    string trimmed = item.substr(b, e - b);
    if (trimmed.empty())
      continue;
    string folded = trimmed;
    for (char &c : folded)
      c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (trimmed == db_name || folded == lower)
      return true;
  }
  // Conventional disposable names.
  return lower.find("fuzz") != string::npos ||
         lower.find("sqlsmith") != string::npos ||
         lower.find("test") != string::npos ||
         lower.rfind("pg_fuzz", 0) == 0;
}

live_pretest::catalog_snapshot snapshot_from_schema(const schema &s)
{
  live_pretest::catalog_snapshot snap;
  std::map<std::string, live_pretest::catalog_type> unique;
  for (sqltype *t : s.types) {
    if (!t || t->pseudo)
      continue;
    const type_value::spec *sp = s.find_type_spec(t);
    if (!sp)
      continue;
    if (sp->kind == type_value::family::unknown || !sp->labels.empty())
      continue; // enums require dedicated DDL; scalar types are sampled here
    std::string base = sp->base.empty()
        ? type_value::canonical_name(t->name) : sp->base;
    base = type_value::canonical_name(base);
    if (base.empty() || unique.count(base))
      continue;
    live_pretest::catalog_type ct;
    ct.ddl_name = t->name;
    ct.base = base;
    ct.spec = *sp;
    ct.spec.base = base;
    unique.emplace(base, ct);
  }
  for (auto &entry : unique)
    snap.types.push_back(entry.second);
  return snap;
}

} // namespace

struct scope_cleanup_guard {
  std::function<void()> fn;
  ~scope_cleanup_guard() {
    if (fn) {
      try {
        fn();
      } catch (...) {
      }
    }
  }
  void dismiss() { fn = nullptr; }
};

int main(int argc, char *argv[])
{
  cerr << PACKAGE_NAME " " GITREV << endl;

  map<string,string> options;
  regex optregex("--(help|no-connect|log-to|verbose|target|sqlite|monetdb|version|dump-all-graphs|dump-all-queries|seed|dry-run|max-queries|max-seconds|rng-state|exclude-catalog|grammar-coverage|subquery-depth|pre-test|pre-test-schema|evidence-dir|report|verify|fail-on-unexpected|safe-only|require-test-db|allow-database|statement-timeout-ms|minimize|generator|skip-ivory-unsupported|include-ivory-unsupported|legacy-self-check|skip-file|builtin-sweep|builtin-inventory|max-sql-bytes|max-relations|max-from-items|max-select-items|max-srf-rows|max-family-shape|weight-cap|family-weight|result-check|metadata-refresh-every|fixture-reset-every|target-rotate|concurrent-sessions|concurrent-every|parser|branch-balance|redis-key-prefix)(?:=((?:.|\n)*))?");
  
  bool option_parse_error = false;
  for(char **opt = argv+1 ;opt < argv+argc; opt++) {
    smatch match;
    string s(*opt);
    if (regex_match(s, match, optregex)) {
      options[string(match[1])] = match[2].matched ? string(match[2]) : string();
    } else {
      cerr << "Cannot parse option: " << *opt << endl;
      option_parse_error = true;
      options["help"] = "";
    }
  }

  // A strict no-connection assertion. It must be checked before any
  // backend dispatch, logger connection, or live catalog construction.
  // Do not imply that --dry-run or --parser=only is an offline generator.
  if (options.count("no-connect")) {
    bool introspection = options.count("help") || options.count("version") ||
                         options.count("grammar-coverage");
    bool metadata_only = introspection && !option_parse_error && options["no-connect"].empty();
    for (const auto &kv : options)
      if (kv.first != "no-connect" && kv.first != "help" &&
          kv.first != "version" && kv.first != "grammar-coverage")
        metadata_only = false;
    if (!metadata_only) {
      cerr << "--no-connect refuses database-backed generation; "
              "--dry-run and --parser=only still load a live catalog. "
              "Use the separate CPU native_rhs_fixture for the bounded "
              "synthetic SELECT contract test." << endl;
      return 2;
    }
  }

  if (options.count("help")) {
    cerr <<
      "    --target=connstr     postgres database to send queries to" << endl <<
      "    --target=redis://host:port[/db] use the Redis backend (implies --generator=redis)" << endl <<
      "    --redis-key-prefix=STR key prefix for Redis runs (default sqlsmith_redis_<seed>_<pid>)" << endl <<
#ifdef HAVE_LIBSQLITE3
      "    --sqlite=URI         SQLite database to send queries to" << endl <<
#endif
#ifdef HAVE_MONETDB
      "    --monetdb=connstr    MonetDB database to send queries to" <<endl <<
#endif
      "    --log-to=connstr     log errors to postgres database" << endl <<
      "    --seed=int           seed RNG with specified int instead of PID" << endl <<
      "    --dump-all-queries   print queries as they are generated" << endl <<
      "    --dump-all-graphs    dump generated ASTs" << endl <<
      "    --dry-run            print generated queries, but still connect to load catalog metadata" << endl <<
      "    --no-connect         assert no database connectivity; only help/version/static grammar metadata allowed" << endl <<
      "    --exclude-catalog    don't generate queries using catalog relations" << endl <<
      "    --max-queries=long   terminate after generating this many queries" << endl <<
      "    --max-seconds=long   terminate after this wall-clock budget" << endl <<
      "    --rng-state=string   deserialize dumped rng state" << endl <<
      "    --grammar-coverage   print registered families/features/keywords JSON and exit" << endl <<
      "    --subquery-depth=int maximum subquery nesting level (default 3; 1..64)" << endl <<
      "    --pre-test[=0|1]     create seeded isolated-schema fixtures before doing_test" << endl <<
      "    --pre-test-schema=NAME pin pre_test schema (sqlsmith_pt_* only; for replay)" << endl <<
      "    --evidence-dir=DIR   write manifest/queries/errors/summary JSON evidence" << endl <<
      "    --report=PATH        write machine-readable summary JSON to PATH" << endl <<
      "    --verify             run independent live result-verification cases" << endl <<
      "    --fail-on-unexpected exit non-zero on unexpected random errors" << endl <<
      "    --safe-only          only generate low-risk families (no admin/DCL/bulk)" << endl <<
      "    --require-test-db    refuse non-test database names unless --allow-database" << endl <<
      "    --allow-database=NAME comma-separated exact database names for the gate" << endl <<
      "    --statement-timeout-ms=N override DUT statement_timeout (default 2000)" << endl <<
      "    --minimize=FILE      minimize a failing SQL file against --target and exit" << endl <<
      "    --generator=NAME     select generator: pg | ivorysql_oracle | opengauss | oracle | redis" << endl <<
      "    --skip-ivory-unsupported with --generator=oracle, skip families IvorySQL does not support" << endl <<
      "    --include-ivory-unsupported with --generator=ivorysql_oracle, also emit known-unsupported families for probing" << endl <<
      "    --legacy-self-check  re-enable fixed-expectation self-check families (disabled by default)" << endl <<
      "    --target-rotate=0|1  rotate builtin catalog targets by least-use (default 1)" << endl <<
      "    --branch-balance    prioritize underused rendered grammar-tree decisions" << endl <<
      "    --skip-file=PATH     load skip rules (function/package_function/proc/feature/command, one per line)" << endl <<
      "    --builtin-sweep      run every targetable built-in function/package member once before random fuzzing (PostgreSQL and Oracle-compatible modes)" << endl <<
      "    --builtin-inventory=PATH write the live built-in catalog inventory JSON to PATH" << endl <<
      "    --max-sql-bytes=N    reject generated SQL longer than N bytes (default 32768; 0 disables budget)" << endl <<
      "    --max-relations=N    bound relations per generated statement (default 8)" << endl <<
      "    --max-from-items=N   bound FROM items per select (default 4)" << endl <<
      "    --max-select-items=N bound SELECT list items per select (default 8)" << endl <<
      "    --max-srf-rows=N     bound generate_series rows per SRF call (default 200)" << endl <<
      "    --max-family-shape=N cap identical normalized shapes per family (default 8; 0 disables)" << endl <<
      "    --weight-cap=N       cap effective family weight in fair scheduling (default 4)" << endl <<
      "    --family-weight=NAME=N[,NAME=N...] override family scheduling weight (NAME may end with *; repeatable via comma list)" << endl <<
      "    --result-check=MODE  off | repeatability (default; rollback SELECT/DML exact row-bag or affected-count check)" << endl <<
      "    --metadata-refresh-every=N reload test schema metadata every N scheduled statements (default 1000; 0 disables)" << endl <<
      "    --fixture-reset-every=N replay fixture inserts every N scheduled statements (experimental; default 0)" << endl <<
      "    --concurrent-sessions=N run N additional PostgreSQL connections concurrently every K scheduled queries (default 0)" << endl <<
      "    --concurrent-every=N  concurrency probe interval in scheduled queries (default 20)" << endl <<
      "    --parser=off|check|only validate generated SQL with the dialect's local Bison/Flex parser" << endl <<
      "                         (check: reject invalid SQL before sending to the database;" << endl <<
      "                          only: parser-only fast check; connects for metadata, not generated SQL)" << endl <<
      "    --verbose            emit progress output" << endl <<
      "    --version            print version information and exit" << endl <<
      "    --help               print available command line options and exit" << endl;
    return 0;
  } else if (options.count("version")) {
    return 0;
  }

  if (options.count("grammar-coverage")) {
    dump_grammar_coverage(cout);
    return 0;
  }

  if (redis::is_redis_invocation(options))
    return redis::run_redis_fuzz(options);

  if (options.count("skip-ivory-unsupported")) {
    if (!options.count("generator") || options["generator"] != "oracle") {
      cerr << "--skip-ivory-unsupported requires --generator=oracle" << endl;
      return 1;
    }
    if (options["skip-ivory-unsupported"] == "0" ||
        options["skip-ivory-unsupported"] == "false" ||
        options["skip-ivory-unsupported"] == "off") {
      set_skip_ivory_unsupported(false);
    } else {
      set_skip_ivory_unsupported(true);
    }
  }

  string generator_override;
  if (options.count("generator")) {
    generator_override = options["generator"];
    generator_kind parsed_kind = generator_kind::pg;
    if (!parse_generator_kind(generator_override, parsed_kind)) {
      cerr << "invalid --generator value '" << generator_override
           << "' (expected pg, ivorysql_oracle, opengauss or oracle)" << endl;
      return 1;
    }
  }

  enum class parser_run_mode { off, check, only };
  parser_run_mode parser_mode = parser_run_mode::off;
  if (options.count("parser")) {
    string v = options["parser"];
    for (char &c : v)
      c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (v.empty() || v == "1" || v == "on" || v == "true" || v == "check") {
      parser_mode = parser_run_mode::check;
    } else if (v == "only" || v == "local") {
      parser_mode = parser_run_mode::only;
    } else if (v == "0" || v == "off" || v == "false" || v == "none") {
      parser_mode = parser_run_mode::off;
    } else {
      cerr << "invalid --parser value '" << options["parser"]
           << "' (expected off, check or only)" << endl;
      return 1;
    }
  }
  const char *parser_mode_token =
      parser_mode == parser_run_mode::only ? "only"
      : (parser_mode == parser_run_mode::check ? "check" : "off");
  if (parser_mode != parser_run_mode::off &&
      (options.count("sqlite") || options.count("monetdb"))) {
    cerr << "--parser is only supported for PostgreSQL/IvorySQL/openGauss targets" << endl;
    return 1;
  }
  if (parser_mode != parser_run_mode::off &&
      generator_override == "oracle") {
    cerr << "--parser is not available for --generator=" << generator_override
         << " (supported generators: pg, ivorysql_oracle, opengauss)" << endl;
    return 1;
  }

  if (options.count("subquery-depth")) {
    int subquery_depth = query_depth::default_max;
    string depth_err;
    if (!query_depth::parse_subquery_depth(options["subquery-depth"],
                                           subquery_depth, depth_err)) {
      cerr << depth_err << endl;
      return 1;
    }
    query_depth::set_max(subquery_depth);
  }

  long timeout_ms = 2000;
  if (options.count("statement-timeout-ms")) {
    try {
      timeout_ms = stol(options["statement-timeout-ms"]);
      if (timeout_ms <= 0)
        throw invalid_argument("non-positive");
    } catch (const std::exception &) {
      cerr << "invalid --statement-timeout-ms value: "
           << options["statement-timeout-ms"] << endl;
      return 1;
    }
  }

  if (options.count("legacy-self-check"))
    set_legacy_self_check(true);
  if (options.count("include-ivory-unsupported"))
    set_include_ivory_unsupported(true);

  query_budget::config budget_cfg;
  auto parse_budget = [&](const char *name, int minimum, int maximum,
                          int &field) -> bool {
    if (!options.count(name))
      return true;
    string err;
    if (!query_budget::parse_limit(options[name], minimum, maximum, field,
                                   err)) {
      cerr << "invalid --" << name << ": " << err << endl;
      return false;
    }
    return true;
  };
  if (!parse_budget("max-sql-bytes", 0, 16 * 1024 * 1024,
                    budget_cfg.max_sql_bytes) ||
      !parse_budget("max-relations", 1, 1000, budget_cfg.max_relations) ||
      !parse_budget("max-from-items", 1, 100, budget_cfg.max_from_items) ||
      !parse_budget("max-select-items", 1, 100, budget_cfg.max_select_items) ||
      !parse_budget("max-srf-rows", 1, 100000, budget_cfg.max_srf_rows))
    return 1;
  budget_cfg.enabled = budget_cfg.max_sql_bytes > 0;
  query_budget::set_config(budget_cfg);
  query_budget::reset_run_stats();

  int max_family_shape = 8;
  int weight_cap = 4;
  if (!parse_budget("max-family-shape", 0, 100000, max_family_shape) ||
      !parse_budget("weight-cap", 1, 1000, weight_cap))
    return 1;
  if (options.count("family-weight")) {
    auto trim = [](std::string v) {
      size_t b = v.find_first_not_of(" \t");
      size_t e = v.find_last_not_of(" \t");
      if (b == std::string::npos)
        return std::string();
      return v.substr(b, e - b + 1);
    };
    std::string spec = options["family-weight"];
    if (trim(spec).empty()) {
      cerr << "invalid --family-weight: expected NAME=N" << endl;
      return 1;
    }
    std::stringstream stream(spec);
    std::string item;
    while (std::getline(stream, item, ',')) {
      item = trim(item);
      size_t eq = item.rfind('=');
      if (eq == std::string::npos) {
        cerr << "invalid --family-weight entry: " << item << endl;
        return 1;
      }
      std::string name = trim(item.substr(0, eq));
      std::string raw_weight = trim(item.substr(eq + 1));
      int weight = 0;
      bool numeric = !name.empty() && !raw_weight.empty();
      size_t used = 0;
      if (numeric) {
        try {
          weight = std::stoi(raw_weight, &used);
        } catch (const std::exception &) {
          numeric = false;
        }
      }
      if (!numeric || used != raw_weight.size() || weight < 1 || weight > 1000) {
        cerr << "invalid --family-weight entry: " << item
             << " (expected NAME=WEIGHT with 1 <= WEIGHT <= 1000)" << endl;
        return 1;
      }
      set_family_weight_override(name, weight);
    }
  }
  family_scheduler::scheduler::global().configure(max_family_shape, weight_cap);
  family_scheduler::scheduler::global().reset();

  bool target_rotate = true;
  if (options.count("target-rotate")) {
    string v = options["target-rotate"];
    if (v == "0" || v == "false" || v == "off")
      target_rotate = false;
    else if (!v.empty() && v != "1" && v != "true" && v != "on") {
      cerr << "invalid --target-rotate value: " << v << endl;
      return 1;
    }
  }
  target_rotation::rotator::global().configure(true, target_rotate);
  target_rotation::rotator::global().reset();

  result_verify::check_mode result_check_mode =
      result_verify::check_mode::repeatability;
  if (options.count("result-check")) {
    string err;
    if (!result_verify::parse_check_mode(options["result-check"],
                                         result_check_mode, err)) {
      cerr << "invalid --result-check: " << err << endl;
      return 1;
    }
  }

  long metadata_refresh_every = 1000;
  long fixture_reset_every = 0;
  long concurrent_sessions = 0;
  long concurrent_every = 20;
  auto parse_long_option = [&](const char *name, long minimum, long maximum,
                               long &field) -> bool {
    if (!options.count(name))
      return true;
    try {
      size_t pos = 0;
      string text = options[name];
      long v = stol(text, &pos);
      if (pos != text.size() || v < minimum || v > maximum)
        throw invalid_argument("out of range");
      field = v;
      return true;
    } catch (const std::exception &) {
      cerr << "invalid --" << name << " value: " << options[name] << endl;
      return false;
    }
  };
  if (!parse_long_option("metadata-refresh-every", 0, 1000000000L,
                         metadata_refresh_every) ||
      !parse_long_option("fixture-reset-every", 0, 1000000000L,
                         fixture_reset_every) ||
      !parse_long_option("concurrent-sessions", 0, 32, concurrent_sessions) ||
      !parse_long_option("concurrent-every", 1, 1000000L, concurrent_every))
    return 1;
  if (concurrent_sessions > 0 && (options.count("sqlite") ||
                                  options.count("monetdb"))) {
    cerr << "--concurrent-sessions is only supported for PostgreSQL/IvorySQL targets"
         << endl;
    return 1;
  }

  if (options.count("minimize")) {
    if (!options.count("target")) {
      cerr << "--minimize requires --target=connstr" << endl;
      return 1;
    }
    return run_minimize_mode(options["target"], options["minimize"], timeout_ms);
  }

  skip_filter::list skip_list_obj;
  if (options.count("skip-file")) {
    if (options["skip-file"].empty()) {
      cerr << "--skip-file requires a file path" << endl;
      return 1;
    }
    try {
      skip_list_obj.load_file(options["skip-file"]);
    } catch (const std::exception &e) {
      cerr << "invalid --skip-file: " << e.what() << endl;
      return 1;
    }
    skip_filter::set_active(&skip_list_obj);
    cerr << "skip file: loaded " << skip_list_obj.size() << " rule(s) from "
         << options["skip-file"] << endl;
  }

  bool pre_test_enabled = false;
  bool pre_test_explicit = options.count("pre-test") != 0;
  bool dry_run = options.count("dry-run");
  bool parser_only = parser_mode == parser_run_mode::only;
  bool non_executing = dry_run || parser_only;
  bool target_is_pg = !options.count("sqlite") && !options.count("monetdb");
  if (pre_test_explicit) {
    string v = options["pre-test"];
    pre_test_enabled = !(v == "0" || v == "false" || v == "off");
  } else {
    // Design lifecycle: pre_test is part of every disposable live PostgreSQL
    // / IvorySQL run; dry-run / parser-only and embedded backends stay read-only.
    pre_test_enabled = !non_executing && target_is_pg;
  }
  if (pre_test_enabled && dry_run) {
    cerr << "--pre-test cannot be combined with --dry-run" << endl;
    return 1;
  }
  if (pre_test_enabled && parser_only) {
    cerr << "--pre-test cannot be combined with --parser=only" << endl;
    return 1;
  }
  if (options.count("verify") && dry_run) {
    cerr << "--verify cannot be combined with --dry-run" << endl;
    return 1;
  }
  if (options.count("verify") && parser_only) {
    cerr << "--verify cannot be combined with --parser=only" << endl;
    return 1;
  }
  if (parser_only && concurrent_sessions > 0) {
    cerr << "--parser=only cannot be combined with --concurrent-sessions"
         << endl;
    return 1;
  }
  if (pre_test_enabled && !target_is_pg) {
    cerr << "--pre-test is only supported for PostgreSQL/IvorySQL targets" << endl;
    return 1;
  }
  string pre_test_schema_override;
  if (options.count("pre-test-schema")) {
    pre_test_schema_override = options["pre-test-schema"];
    if (!live_pretest::valid_test_schema(pre_test_schema_override)) {
      cerr << "--pre-test-schema must be a lowercase identifier starting with "
              "sqlsmith_pt_ and at most 63 bytes" << endl;
      return 1;
    }
    if (!pre_test_enabled) {
      cerr << "--pre-test-schema requires an enabled pre_test" << endl;
      return 1;
    }
  }
  if (options.count("safe-only"))
    set_safe_only(true);
  bool branch_balance = false;
  if (options.count("branch-balance")) {
    const string &value = options["branch-balance"];
    if (value.empty() || value == "1" || value == "on" || value == "true")
      branch_balance = true;
    else if (value != "0" && value != "off" && value != "false") {
      cerr << "invalid --branch-balance (expected on/off)" << endl;
      return 1;
    }
  }
  grammar_tree::configure_branch_balance(branch_balance);


  long max_queries = -1;
  long max_seconds = -1;
  try {
    if (options.count("max-queries"))
      max_queries = stol(options["max-queries"]);
    if (options.count("max-seconds"))
      max_seconds = stol(options["max-seconds"]);
  } catch (const std::exception &) {
    cerr << "invalid numeric value for --max-queries/--max-seconds" << endl;
    return 1;
  }
  if ((options.count("max-queries") && max_queries < 0) ||
      (options.count("max-seconds") && max_seconds < 0)) {
    cerr << "--max-queries/--max-seconds must be non-negative" << endl;
    return 1;
  }

  try
    {
      shared_ptr<schema> schema;
      if (options.count("sqlite")) {
#ifdef HAVE_LIBSQLITE3
	schema = make_shared<schema_sqlite>(options["sqlite"], options.count("exclude-catalog"));
#else
	cerr << "Sorry, " PACKAGE_NAME " was compiled without SQLite support." << endl;
	return 1;
#endif
      }
      else if(options.count("monetdb")) {
#ifdef HAVE_MONETDB
	schema = make_shared<schema_monetdb>(options["monetdb"]);
#else
	cerr << "Sorry, " PACKAGE_NAME " was compiled without MonetDB support." << endl;
	return 1;
#endif
      }
      else
	schema = make_shared<schema_pqxx>(options["target"], options.count("exclude-catalog"),
	                                   generator_override);

      long seed = options.count("seed") ? stol(options["seed"]) : getpid();
      string initial_rng_state;
      if (options.count("rng-state")) {
        string rng_arg = options["rng-state"];
        string serialized;
        if (!rng_arg.empty() && rng_arg[0] == '@') {
          string path = rng_arg.substr(1);
          ifstream f(path, ios::binary);
          if (!f) {
            cerr << "cannot read --rng-state file: " << path << endl;
            return 1;
          }
          ostringstream ss;
          ss << f.rdbuf();
          serialized = ss.str();
        } else {
          serialized = rng_arg;
        }
        istringstream state_stream(serialized);
        state_stream >> smith::rng;
        if (state_stream.fail()) {
          cerr << "invalid --rng-state value" << endl;
          return 1;
        }
        ostringstream normalized;
        normalized << smith::rng;
        initial_rng_state = normalized.str();
      } else {
        smith::rng.seed(seed);
        ostringstream normalized;
        normalized << smith::rng;
        initial_rng_state = normalized.str();
      }

      string db_name, server_version, compat_mode;
      collect_database_metadata(schema, db_name, server_version, compat_mode);

      if (options.count("require-test-db") &&
          !database_name_allowed(db_name, options.count("allow-database")
                                          ? options["allow-database"] : "")) {
        cerr << "refusing to run against non-test database '" << db_name
             << "'; use a disposable test database or pass "
                "--allow-database=" << db_name << " explicitly" << endl;
        return 2;
      }

      bool oracle_mode = schema->generator && schema->generator->oracle_mode();
      string dialect = "postgres";
      if (options.count("sqlite"))
        dialect = "sqlite";
      else if (options.count("monetdb"))
        dialect = "monetdb";
      else if (schema->generator && schema->generator->kind() == generator_kind::oracle)
        dialect = "oracle";
      else if (schema->generator &&
               schema->generator->kind() == generator_kind::opengauss)
        dialect = "opengauss";
      else if (oracle_mode)
        dialect = "ivory-oracle";

      std::unique_ptr<pgfuzz::base_parser> syntax_parser;
      if (parser_mode != parser_run_mode::off) {
        if (!schema->generator) {
          cerr << "--parser requires a target generator (pg, ivorysql_oracle or opengauss)"
               << endl;
          return 1;
        }
        pgfuzz::parser_dialect parser_dialect;
        switch (schema->generator->kind()) {
        case generator_kind::pg:
          parser_dialect = pgfuzz::parser_dialect::pg;
          break;
        case generator_kind::ivorysql_oracle:
          parser_dialect = pgfuzz::parser_dialect::ivorysql_oracle;
          break;
        case generator_kind::opengauss:
          parser_dialect = pgfuzz::parser_dialect::opengauss;
          break;
        case generator_kind::oracle:
          cerr << "--parser is not available for --generator="
               << generator_kind_name(schema->generator->kind())
                  << " (supported generators: pg, ivorysql_oracle, opengauss)"
               << endl;
          return 1;
        }
        syntax_parser = pgfuzz::make_parser(parser_dialect);
        if (!syntax_parser || !syntax_parser->available()) {
          cerr << "--parser requested but the local parser layer is not "
                  "available for this generator in this build; configure with "
                  "PGFUZZ_ENABLE_PARSER=ON and valid PostgreSQL/IvorySQL/openGauss "
                  "source trees"
               << endl;
          return 2;
        }
        set_parser_syntax_check_active(true, parser_only);
        cerr << "parser: mode=" << parser_mode_token << " dialect="
             << syntax_parser->name() << endl;
      }

      bool builtin_sweep_enabled = options.count("builtin-sweep") &&
          options["builtin-sweep"] != "0" &&
          options["builtin-sweep"] != "false" &&
          options["builtin-sweep"] != "off";
      if (builtin_sweep_enabled && schema->builtin.targets.empty()) {
        cerr << "--builtin-sweep requested but the live built-in catalog is empty" << endl;
        return 2;
      }

      run_report::run_config rcfg;
      rcfg.version = GITREV;
      rcfg.seed = seed;
      rcfg.dialect = dialect;
      rcfg.target_sanitized = options.count("target") ? options["target"] : "";
      rcfg.database_name = db_name;
      rcfg.server_version = server_version;
      rcfg.server_banner = schema->version;
      rcfg.generator_version =
          schema->generator ? schema->generator->version_tag() : "";
      rcfg.compatible_mode = compat_mode;
      rcfg.max_queries = max_queries;
      rcfg.max_seconds = max_seconds;
      rcfg.subquery_depth = query_depth::max();
      rcfg.pre_test = pre_test_enabled;
      rcfg.safe_only = options.count("safe-only") != 0;
      rcfg.branch_balance = branch_balance;
      rcfg.verify = options.count("verify") != 0;
      rcfg.fail_on_unexpected = options.count("fail-on-unexpected") != 0;
      rcfg.evidence_root = options.count("evidence-dir") ? options["evidence-dir"] : "";
      rcfg.report_path = options.count("report") ? options["report"] : "";
      rcfg.initial_rng_state = initial_rng_state;

      run_report::reporter reporter;
      reporter.begin(rcfg);

      if (!options.count("sqlite") && !options.count("monetdb")) {
        string inv_path;
        if (options.count("builtin-inventory"))
          inv_path = options["builtin-inventory"];
        else if (!reporter.run_dir().empty())
          inv_path = reporter.run_dir() + "/builtin_inventory.json";
        if (!inv_path.empty()) {
          ofstream inv(inv_path, ios::binary | ios::trunc);
          if (inv) {
            string inv_dialect = dialect;
            if (schema->generator)
              inv_dialect = generator_kind_name(schema->generator->kind());
            builtin_catalog::write_inventory_json(
                inv, schema->builtin, inv_dialect, server_version, compat_mode);
            inv.close();
            cerr << "builtin inventory: " << inv_path << " (targets="
                 << schema->builtin.targets.size() << ")" << endl;
          } else {
            cerr << "warning: cannot write builtin inventory to " << inv_path
                 << endl;
          }
        }
      }

      vector<shared_ptr<logger> > loggers;
      loggers.push_back(make_shared<impedance_feedback>());

      if (options.count("log-to"))
	loggers.push_back(make_shared<pqxx_logger>(
	     options.count("sqlite") ? options["sqlite"] : options["target"],
	     options["log-to"], *schema));

      if (options.count("verbose")) {
	auto l = make_shared<cerr_logger>();
	global_cerr_logger = &*l;
	loggers.push_back(l);
	signal(SIGINT, cerr_log_handler);
      }
      
      if (options.count("dump-all-graphs"))
	loggers.push_back(make_shared<ast_logger>());

      if (options.count("dump-all-queries"))
	loggers.push_back(make_shared<query_dumper>());

      scope scope;
      shared_ptr<dut_base> dut;

      auto ensure_dut = [&]() -> shared_ptr<dut_base> {
        if (dut)
          return dut;
        if (options.count("sqlite")) {
#ifdef HAVE_LIBSQLITE3
          dut = make_shared<dut_sqlite>(options["sqlite"]);
#else
          throw runtime_error("SQLite support not compiled in");
#endif
        } else if (options.count("monetdb")) {
#ifdef HAVE_MONETDB
          dut = make_shared<dut_monetdb>(options["monetdb"]);
#else
          throw runtime_error("MonetDB support not compiled in");
#endif
        } else {
          dut = make_shared<dut_libpq>(options["target"]);
        }
        if (auto lp = dynamic_pointer_cast<dut_libpq>(dut))
          lp->set_statement_timeout_ms(timeout_ms);
        return dut;
      };

      live_pretest::result pretest_result;
      string post_test_json;
      string pre_test_fixture_sql_path;

      auto exec_ddl = [&](const string &stmt) {
        dut_exec_result r = ensure_dut()->execute(stmt, true);
        if (!r.ok)
          throw runtime_error(r.message + " [" + r.sqlstate + "]");
      };

      auto probe_schema_residual = [&](const string &nsp, bool &schema_exists,
                                       long &residual_objects,
                                       string &probe_error) -> bool {
        schema_exists = false;
        residual_objects = 0;
        probe_error.clear();
        if (nsp.empty())
          return true;
        try {
          string esc;
          for (char ch : nsp) {
            if (ch == '\'')
              esc += "''";
            else
              esc.push_back(ch);
          }
          string q =
              "select (select count(*) from pg_catalog.pg_namespace "
              "where nspname = '" + esc + "')::text || ',' || "
              "(select count(*) from pg_catalog.pg_class c "
              "join pg_catalog.pg_namespace n on n.oid = c.relnamespace "
              "where n.nspname = '" + esc + "')::text || ',' || "
              "(select count(*) from pg_catalog.pg_proc p "
              "join pg_catalog.pg_namespace n on n.oid = p.pronamespace "
              "where n.nspname = '" + esc + "')::text";
          dut_exec_result r = ensure_dut()->execute(q, true);
          if (!r.ok) {
            probe_error = r.message + " [" + r.sqlstate + "]";
            return false;
          }
          string value = r.scalar_value.empty() ? r.first_row : r.scalar_value;
          size_t a = value.find(',');
          size_t b = a == string::npos ? string::npos : value.find(',', a + 1);
          if (a == string::npos || b == string::npos) {
            probe_error = "unexpected residual probe output: " + value;
            return false;
          }
          schema_exists = stol(value.substr(0, a)) > 0;
          long rels = stol(value.substr(a + 1, b - a - 1));
          long procs = stol(value.substr(b + 1));
          residual_objects = rels + procs;
          return true;
        } catch (const std::exception &e) {
          probe_error = e.what();
          return false;
        }
      };

      auto make_post_test_json = [&](bool cleanup_ok, const string &schema,
                                     bool schema_exists, long residual,
                                     const string &cleanup_error,
                                     const string &ledger_path) {
        ostringstream out;
        out << "\"post_test\": {\"cleanup_ok\": "
            << (cleanup_ok ? "true" : "false")
            << ", \"schema\": " << run_report::json_escape(schema)
            << ", \"schema_exists\": " << (schema_exists ? "true" : "false")
            << ", \"residual_objects\": " << residual
            << ", \"cleanup_error\": "
            << run_report::json_escape(cleanup_error)
            << ", \"policy\": \"drop_schema_cascade\""
            << ", \"ledger\": " << run_report::json_escape(ledger_path)
            << "}";
        return out.str();
      };

      auto cleanup_pre_test = [&](const live_pretest::result &pres,
                                  bool &cleanup_ok, bool &schema_exists,
                                  long &residual_objects,
                                  string &cleanup_error,
                                  string &ledger_path) {
        cleanup_ok = true;
        schema_exists = false;
        residual_objects = 0;
        cleanup_error.clear();
        ledger_path.clear();
        if (!pres.active) {
          post_test_json = make_post_test_json(true, pres.test_schema, false,
                                               0, "", "");
          return;
        }
        live_pretest::cleanup_report cr =
            live_pretest::cleanup_checked(pres, exec_ddl);
        if (!cr.drop_ok) {
          cleanup_ok = false;
          cleanup_error = cr.error;
        }
        string probe_error;
        if (!probe_schema_residual(pres.test_schema, schema_exists,
                                   residual_objects, probe_error)) {
          cleanup_ok = false;
          if (cleanup_error.empty())
            cleanup_error = probe_error;
        } else if (schema_exists || residual_objects > 0) {
          cleanup_ok = false;
          ostringstream detail;
          detail << "schema_exists=" << (schema_exists ? "true" : "false")
                 << " residual_objects=" << residual_objects;
          if (!cleanup_error.empty())
            cleanup_error += "; ";
          cleanup_error += detail.str();
        }
        if (!reporter.run_dir().empty()) {
          ledger_path = reporter.run_dir() + "/post_test_cleanup.json";
          ostringstream ledger;
          ledger << "{\"format\": \"sqlsmith-post-test-cleanup-v1\""
                 << ", \"schema\": "
                 << run_report::json_escape(pres.test_schema)
                 << ", \"drop_attempted\": "
                 << (cr.attempted ? "true" : "false")
                 << ", \"drop_ok\": " << (cr.drop_ok ? "true" : "false")
                 << ", \"cleanup_ok\": "
                 << (cleanup_ok ? "true" : "false")
                 << ", \"schema_exists\": "
                 << (schema_exists ? "true" : "false")
                 << ", \"residual_objects\": " << residual_objects
                 << ", \"cleanup_error\": "
                 << run_report::json_escape(cleanup_error) << "}\n";
          string werr;
          if (!write_evidence_text(ledger_path, ledger.str(), werr))
            cerr << "warning: " << werr << endl;
        }
        post_test_json = make_post_test_json(cleanup_ok, pres.test_schema,
                                             schema_exists, residual_objects,
                                             cleanup_error, ledger_path);
      };

      scope_cleanup_guard pretest_cleanup_guard;

      auto reload_test_metadata = [&](const string &nsp) {
        if (auto sp = dynamic_pointer_cast<schema_pqxx>(schema)) {
          sp->reload_test_schema(nsp);
          schema->fill_scope(scope);
        }
      };
      auto search_path_sql = [&](const string &test_schema) {
        return "set search_path to " + quote_sql_ident(test_schema) +
               ", public";
      };
      if (pre_test_enabled) {
        auto refresh = [&](const string &nsp) {
          reload_test_metadata(nsp);
        };
        string test_schema = pre_test_schema_override.empty()
            ? "sqlsmith_pt_" + hex32(static_cast<uint64_t>(seed)) + "_" +
                  to_string(getpid())
            : pre_test_schema_override;
        live_pretest::catalog_snapshot snapshot =
            snapshot_from_schema(*schema);
        pretest_result = live_pretest::run(
            static_cast<uint64_t>(seed), oracle_mode, test_schema,
            exec_ddl, refresh, &snapshot,
            schema->generator &&
                schema->generator->kind() == generator_kind::opengauss);
        if (!reporter.run_dir().empty() && !pretest_result.created.empty()) {
          pre_test_fixture_sql_path =
              reporter.run_dir() + "/pre_test_fixture.sql";
          string werr;
          if (!write_evidence_text(pre_test_fixture_sql_path,
                                   fixture_sql_text(pretest_result), werr))
            cerr << "warning: " << werr << endl;
          werr.clear();
          if (!write_evidence_text(reporter.run_dir() +
                                       "/pre_test_objects.json",
                                   fixture_objects_json(pretest_result), werr))
            cerr << "warning: " << werr << endl;
        }
        if (!pretest_result.ok()) {
          cerr << "pre_test failed:" << endl;
          for (const auto &f : pretest_result.failures)
            cerr << "  " << f << endl;
          bool cleanup_ok = false, schema_exists = false;
          long residual_objects = 0;
          string cleanup_error, ledger_path;
          cleanup_pre_test(pretest_result, cleanup_ok, schema_exists,
                           residual_objects, cleanup_error, ledger_path);
          pretest_cleanup_guard.dismiss();
          string extra = pre_test_summary_json(&pretest_result, true,
                                               pre_test_fixture_sql_path);
          if (!post_test_json.empty())
            extra += ",\n" + post_test_json;
          reporter.finish(extra);
          return 1;
        }
        schema->active_test_schema = pretest_result.test_schema;
        // Route unqualified generated DDL into the isolated pre_test schema so
        // post_test's DROP SCHEMA CASCADE removes it; public remains as the
        // fallback for pre-existing objects.
        pretest_cleanup_guard.fn = [&]() {
          bool cleanup_ok = false, schema_exists = false;
          long residual_objects = 0;
          string cleanup_error, ledger_path;
          cleanup_pre_test(pretest_result, cleanup_ok, schema_exists,
                           residual_objects, cleanup_error, ledger_path);
          cerr << "post_test emergency cleanup "
               << (cleanup_ok ? "ok" : "failed") << " for schema "
               << pretest_result.test_schema;
          if (!cleanup_ok)
            cerr << ": " << cleanup_error;
          cerr << endl;
        };
        dut_exec_result path_result = ensure_dut()->execute(
            search_path_sql(pretest_result.test_schema), true);
        if (!path_result.ok)
          throw std::runtime_error("could not set test schema search_path: " +
                                   path_result.message);
        cerr << "pre_test created " << pretest_result.created.size()
             << " fixtures in schema " << pretest_result.test_schema << endl;
      }

      // Some generated statements (DISCARD ALL / RESET ALL / SET search_path)
      // reset the session search_path.  Re-apply the isolated pre_test schema
      // so subsequent unqualified DDL stays inside the drop-safe schema.
      auto statement_resets_search_path = [](const string &sql_text) {
        string lower = sql_text;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return (char)std::tolower(c); });
        return lower.find("discard all") != string::npos ||
               lower.find("reset all") != string::npos ||
               (lower.find("set search_path") != string::npos &&
                lower.find("set local search_path") == string::npos);
      };
      auto restore_search_path_if_needed = [&](const string &sql_text) {
        if (!pre_test_enabled || pretest_result.test_schema.empty())
          return;
        if (!statement_resets_search_path(sql_text))
          return;
        try {
          ensure_dut()->execute(search_path_sql(pretest_result.test_schema),
                                true);
        } catch (const std::exception &) {
        }
      };

      schema->fill_scope(scope);

      bool verify_failed = false;
      if (options.count("verify")) {
        live_verify::report vr = live_verify::run(
            options["target"], static_cast<uint64_t>(seed), oracle_mode,
            pre_test_enabled ? &pretest_result : nullptr);
        for (const auto &c : vr.cases) {
          reporter.verify_case(c.name, c.passed, c.detail);
          if (!c.passed)
            cerr << "verify FAILED: " << c.name << ": " << c.detail << endl;
        }
        cerr << "verify: " << vr.passed() << "/" << vr.cases.size()
             << " cases passed" << endl;
        verify_failed = !vr.ok();
      }

      long parser_checked = 0;
      long parser_invalid = 0;
      auto format_parser_error = [](const pgfuzz::parse_result &pr) {
        ostringstream out;
        out << "parser rejected SQL";
        if (!pr.sqlstate.empty())
          out << " [" << pr.sqlstate << "]";
        if (pr.error_position > 0)
          out << " at character " << pr.error_position;
        if (!pr.error_message.empty())
          out << ": " << pr.error_message;
        return out.str();
      };
      auto report_parser_error = [&](const string &sql_text,
                                     const string &sqlstate,
                                     const string &message) {
        cerr << "\n--- PARSER ERROR ---\n" << sql_text << "\n--- ERROR["
             << (sqlstate.empty() ? string("42601") : sqlstate) << "]: "
             << message << "\n";
      };
      // Returns true when the SQL is accepted (or parser is disabled).  When
      // invalid, fills sqlstate/message and increments the parser counters.
      auto validate_sql = [&](const string &sql_text, string &sqlstate,
                              string &message) -> bool {
        if (!syntax_parser)
          return true;
        ++parser_checked;
        pgfuzz::parse_result pr = syntax_parser->parse(sql_text);
        if (pr.valid)
          return true;
        ++parser_invalid;
        sqlstate = pr.sqlstate;
        message = format_parser_error(pr);
        return false;
      };

      if (non_executing) {
        long queries_generated = 0;
        long generation_failures = 0;
        auto branch_start = steady_clock::now();
        while (max_queries < 0 || queries_generated < max_queries) {
          if (max_seconds >= 0 &&
              duration_cast<milliseconds>(steady_clock::now() - branch_start)
                      .count() >= max_seconds * 1000)
            break;
          shared_ptr<prod> gen;
          std::mt19937_64 rng_before = smith::rng;
          try {
            gen = statement_factory(&scope);
          } catch (const std::exception &e) {
            reporter.note_generation_failure();
            if (++generation_failures > 100) {
              cerr << "generation failed repeatedly: " << e.what() << endl;
              break;
            }
            continue;
          }
          generation_failures = 0;
          ostringstream sql;
          gen->out(sql);
          string sql_text = sql.str();
          for (auto l : loggers)
            l->generated(*gen);
          if (dry_run)
            cout << sql_text << ";" << endl;
          ++queries_generated;

          run_report::query_record rec;
          rec.index = queries_generated;
          rec.family = last_statement_family();
          rec.sql = sql_text;
          rec.executed = false;
          rec.status = "skipped";
          rec.result_checked = false;
          rec.target_ids = gen->coverage_target_ids();
          attach_syntax_decisions(rec, *gen);
          if (syntax_parser) {
            string parser_sqlstate, parser_message;
            if (!validate_sql(sql_text, parser_sqlstate, parser_message)) {
              rec.status = "parser_error";
              rec.sqlstate = parser_sqlstate;
              rec.message = parser_message;
              rec.check_kind = "parser_syntax";
              ostringstream rng_out;
              rng_out << rng_before;
              rec.rng_state_before = rng_out.str();
              report_parser_error(sql_text, parser_sqlstate, parser_message);
            } else if (parser_only) {
              rec.status = "parser_ok";
            }
          }
          reporter.query(rec);
        }
      }

      // Verify-only runs may request --max-queries=0; skip the fuzz loop.
      bool post_cleanup_ok = !pre_test_enabled;
      long queries_generated = 0;
      long scheduled_queries = 0;
      long generation_failures = 0;
      long repeat_attempted = 0;
      long repeat_matched = 0;
      long repeat_mismatches = 0;
      long repeat_inconclusive = 0;
      long metadata_refreshes = 0;
      long metadata_refresh_failures = 0;
      long fixture_resets = 0;
      long fixture_reset_failures = 0;
      long concurrent_sessions_run = 0;
      long concurrent_probes = 0;
      long concurrent_errors = 0;
      auto loop_start = steady_clock::now();
      if (!non_executing) {

      auto run_generated = [&](shared_ptr<prod> gen, bool sweep,
                               const std::mt19937_64 &rng_before) {
        ++queries_generated;
        string family = last_statement_family();
        bool autocommit = last_statement_autocommit();
        ostringstream sql;
        gen->out(sql);
        string sql_text = sql.str();

        for (auto l : loggers)
          l->generated(*gen);

        string parser_sqlstate, parser_message;
        if (!validate_sql(sql_text, parser_sqlstate, parser_message)) {
          run_report::query_record rec;
          rec.index = queries_generated;
          rec.family = family;
          rec.sql = sql_text;
          rec.executed = false;
          rec.status = "parser_error";
          rec.sqlstate = parser_sqlstate;
          rec.message = parser_message;
          rec.result_checked = false;
          rec.target_ids = gen->coverage_target_ids();
          attach_syntax_decisions(rec, *gen);
          rec.check_kind = "parser_syntax";
          rec.sweep = sweep;
          ostringstream rng_out;
          rng_out << rng_before;
          rec.rng_state_before = rng_out.str();
          report_parser_error(sql_text, parser_sqlstate, parser_message);
          family_scheduler::scheduler::global().record_result(family,
                                                              rec.status);
          reporter.query(rec);
          return;
        }

        dut_exec_result result = ensure_dut()->execute(sql_text, autocommit);
        restore_search_path_if_needed(sql_text);
        run_report::query_record rec;
        rec.index = queries_generated;
        rec.family = family;
        rec.sql = sql_text;
        rec.executed = true;
        rec.rows = result.rows;
        rec.elapsed_ms = result.elapsed_ms;
        rec.sqlstate = result.sqlstate;
        rec.message = result.message;
        rec.result_checked = result.ok && gen->result_checked();
        rec.result_digest = result.digest;
        rec.result_preview = result.first_row;
        rec.target_ids = gen->coverage_target_ids();
        attach_syntax_decisions(rec, *gen);
        rec.check_kind = gen->check_kind();
        rec.sweep = sweep;

        if (result.ok) {
          std::string contract_detail;
          if (rec.result_checked && !result_verify::check_result_contract(
                  result, gen->result_contract(), contract_detail)) {
            rec.status = "result_mismatch";
            rec.message = contract_detail + ", rows=" + to_string(result.rows) +
                          " first_row=[" + result.first_row + "]";
            if (getenv("SQLSMITH_PRINT_ERROR_QUERY") ||
                options.count("verbose")) {
              cerr << "\n--- RESULT MISMATCH ---\n" << sql_text
                   << "\n--- " << rec.message << "\n";
            }
            dut::failure failure_to_log(rec.message, "RESULT_MISMATCH");
            for (auto l : loggers)
              try {
                l->error(*gen, failure_to_log);
              } catch (runtime_error &e) {
                cerr << endl << "log failed: " << typeid(*l).name() << ": "
                     << e.what() << endl;
              }
          } else {
            rec.status = "ok";
            result_verify::statement_kind stmt_kind =
                result_verify::statement_kind::other;
            std::string repeatability_skip_reason;
            if (result_verify::repeatability_eligible(
                    family, sql_text, autocommit, rec.result_checked,
                    result_check_mode, &stmt_kind, &repeatability_skip_reason)) {
              dut_exec_result second =
                  ensure_dut()->execute(sql_text, autocommit);
              restore_search_path_if_needed(sql_text);
              ++repeat_attempted;
              std::string detail;
              const auto comparison = result_verify::compare_repeatability(
                  result, second, detail);
              rec.repeatability_outcome = result_verify::comparison_name(comparison);
              rec.repeatability_detail = detail;
              rec.repeatability_second_digest = second.digest;
              rec.repeatability_second_sqlstate = second.sqlstate;
              rec.check_kind = result_verify::check_kind_for(stmt_kind);
              if (comparison == result_verify::comparison::matched) {
                ++repeat_matched;
              } else if (comparison == result_verify::comparison::mismatched) {
                rec.status = "result_mismatch";
                rec.message = detail;
                ++repeat_mismatches;
              } else {
                ++repeat_inconclusive;
                // An oversized/missing result is not a semantic finding.
                // A failed re-execution remains a real SQL error, classified
                // by its own SQLSTATE rather than hidden or called a mismatch.
                if (!second.ok) {
                  if (second.broken)
                    reporter.note_broken_connection();
                  rec.sqlstate = second.sqlstate;
                  rec.message = detail;
                  if (second.timeout)
                    rec.status = "timeout";
                  else {
                    const auto cls = run_report::classify_error(
                        second.sqlstate, second.message, family.rfind("oracle_", 0) == 0);
                    switch (cls) {
                    case run_report::error_class::expected:
                      rec.status = "expected_error"; break;
                    case run_report::error_class::timeout:
                      rec.status = "timeout"; break;
                    case run_report::error_class::environmental:
                      rec.status = "environmental_error"; break;
                    default:
                      rec.status = "unexpected_error"; break;
                    }
                  }
                }
              }
              if (rec.status != "ok") {
                if (getenv("SQLSMITH_PRINT_ERROR_QUERY") ||
                    options.count("verbose")) {
                  cerr << "\n--- REPEATABILITY " << rec.repeatability_outcome << " ---\n"
                       << sql_text << "\n--- " << rec.message << "\n";
                }
                dut::failure failure_to_log(rec.message,
                    rec.status == "result_mismatch" ? "RESULT_MISMATCH" : rec.sqlstate);
                for (auto l : loggers)
                  try {
                    l->error(*gen, failure_to_log);
                  } catch (runtime_error &e) {
                    cerr << endl << "log failed: " << typeid(*l).name() << ": "
                         << e.what() << endl;
                  }
              }
            } else {
              rec.repeatability_detail = repeatability_skip_reason;
            }
            if (rec.status == "ok")
              for (auto l : loggers)
                l->executed(*gen);
          }
        } else {
          if (result.broken)
            reporter.note_broken_connection();
          if (result.timeout) {
            rec.status = "timeout";
          } else {
            const bool strict_oracle_data_errors =
                rec.family.rfind("oracle_", 0) == 0;
            run_report::error_class cls =
                run_report::classify_error(result.sqlstate, result.message,
                                           strict_oracle_data_errors);
            switch (cls) {
            case run_report::error_class::expected:
              rec.status = "expected_error";
              break;
            case run_report::error_class::timeout:
              rec.status = "timeout";
              break;
            case run_report::error_class::environmental:
              rec.status = "environmental_error";
              break;
            default:
              rec.status = "unexpected_error";
              break;
            }
          }
          if (getenv("SQLSMITH_PRINT_ERROR_QUERY") ||
              (options.count("verbose") &&
               rec.status == "unexpected_error")) {
            cerr << "\n--- FAILED QUERY ---\n" << sql_text
                 << "\n--- ERROR[" << result.sqlstate << "]: " << result.message
                 << "\n";
          }
          dut::failure failure_to_log(result.message, result.sqlstate);
          for (auto l : loggers)
            try {
              l->error(*gen, failure_to_log);
            } catch (runtime_error &e) {
              cerr << endl << "log failed: " << typeid(*l).name() << ": "
                   << e.what() << endl;
            }
        }
        if (rec.status == "unexpected_error" ||
            rec.status == "result_mismatch" ||
            rec.status == "timeout") {
          ostringstream rng_out;
          rng_out << rng_before;
          rec.rng_state_before = rng_out.str();
        }
        family_scheduler::scheduler::global().record_result(family, rec.status);
        reporter.query(rec);

        if (result.broken) {
          this_thread::sleep_for(milliseconds(1000));
        }
      };

      vector<shared_ptr<dut_libpq> > extra_duts;
      vector<struct scope> extra_scopes;
      if (concurrent_sessions > 0 && options.count("target")) {
        for (long i = 0; i < concurrent_sessions; ++i) {
          auto conn = make_shared<dut_libpq>(options["target"]);
          conn->set_statement_timeout_ms(timeout_ms);
          if (pre_test_enabled && !pretest_result.test_schema.empty()) {
            dut_exec_result sp_res = conn->execute(
                search_path_sql(pretest_result.test_schema), true);
            if (!sp_res.ok)
              cerr << "warning: concurrent session search_path failed: "
                   << sp_res.message << endl;
          }
          extra_duts.push_back(conn);
          extra_scopes.emplace_back();
          schema->fill_scope(extra_scopes.back());
        }
        cerr << "concurrent sessions: " << extra_duts.size() << endl;
      }

      auto run_concurrent_probe = [&]() {
        if (extra_duts.empty())
          return;
        struct probe_item {
          shared_ptr<dut_libpq> conn;
          shared_ptr<prod> gen;
          string sql;
          string family;
          bool autocommit = false;
          bool restore_search_path = false;
          bool parser_invalid = false;
          string parser_sqlstate;
          string parser_message;
          std::mt19937_64 rng_before = smith::rng;
        };
        vector<probe_item> items;
        bool prev_safe = safe_only_enabled();
        set_safe_only(true);
        for (size_t i = 0; i < extra_duts.size(); ++i) {
          try {
            probe_item item;
            item.conn = extra_duts[i];
            item.rng_before = smith::rng;
            item.gen = statement_factory(&extra_scopes[i]);
            item.family = last_statement_family();
            item.autocommit = last_statement_autocommit();
            ostringstream sql;
            item.gen->out(sql);
            item.sql = sql.str();
            item.restore_search_path =
                statement_resets_search_path(item.sql);
            if (!validate_sql(item.sql, item.parser_sqlstate,
                              item.parser_message))
              item.parser_invalid = true;
            items.push_back(item);
          } catch (const std::exception &) {
            ++concurrent_errors;
          }
        }
        set_safe_only(prev_safe);
        if (items.empty())
          return;
        vector<dut_exec_result> results(items.size());
        vector<thread> threads;
        size_t parser_valid_count = 0;
        for (size_t i = 0; i < items.size(); ++i) {
          if (items[i].parser_invalid)
            continue;
          ++parser_valid_count;
          threads.emplace_back([&, i]() {
            try {
              results[i] =
                  items[i].conn->execute(items[i].sql, items[i].autocommit);
              if (items[i].restore_search_path && pre_test_enabled &&
                  !pretest_result.test_schema.empty())
                items[i].conn->execute(
                    search_path_sql(pretest_result.test_schema), true);
            } catch (const std::exception &e) {
              results[i].ok = false;
              results[i].message = e.what();
            }
          });
        }
        for (auto &t : threads)
          t.join();
        ++concurrent_probes;
        concurrent_sessions_run += static_cast<long>(parser_valid_count);
        for (size_t i = 0; i < items.size(); ++i) {
          ++queries_generated;
          run_report::query_record rec;
          rec.index = queries_generated;
          rec.family = items[i].family;
          rec.sql = items[i].sql;
          rec.result_checked = false;
          rec.target_ids = items[i].gen->coverage_target_ids();
          attach_syntax_decisions(rec, *items[i].gen);
          if (items[i].parser_invalid) {
            rec.executed = false;
            rec.status = "parser_error";
            rec.sqlstate = items[i].parser_sqlstate;
            rec.message = items[i].parser_message;
            rec.check_kind = "parser_syntax";
            ostringstream rng_out;
            rng_out << items[i].rng_before;
            rec.rng_state_before = rng_out.str();
            report_parser_error(items[i].sql, items[i].parser_sqlstate,
                                items[i].parser_message);
            family_scheduler::scheduler::global().record_result(
                items[i].family, rec.status);
            reporter.query(rec);
            continue;
          }
          restore_search_path_if_needed(items[i].sql);
          rec.executed = true;
          rec.rows = results[i].rows;
          rec.elapsed_ms = results[i].elapsed_ms;
          rec.sqlstate = results[i].sqlstate;
          rec.message = results[i].message;
          rec.result_digest = results[i].digest;
          rec.result_preview = results[i].first_row;
          rec.check_kind = "concurrent_session";
          if (results[i].ok) {
            rec.result_checked = items[i].gen->result_checked();
            if (rec.result_checked && !items[i].gen->check_kind().empty())
              rec.check_kind = items[i].gen->check_kind();
            std::string contract_detail;
            bool self_ok = !rec.result_checked ||
                result_verify::check_result_contract(results[i],
                    items[i].gen->result_contract(), contract_detail);
            rec.status = self_ok ? "ok" : "result_mismatch";
            if (!self_ok) {
              rec.message = "concurrent self-check: " + contract_detail;
              ++concurrent_errors;
            }
          } else if (results[i].timeout || results[i].sqlstate == "57014") {
            rec.status = "timeout";
          } else {
            const bool strict_oracle =
                rec.family.rfind("oracle_", 0) == 0;
            run_report::error_class cls = run_report::classify_error(
                results[i].sqlstate, results[i].message, strict_oracle);
            switch (cls) {
            case run_report::error_class::expected:
              rec.status = "expected_error";
              break;
            case run_report::error_class::timeout:
              rec.status = "timeout";
              break;
            case run_report::error_class::environmental:
              rec.status = "environmental_error";
              break;
            default:
              rec.status = "unexpected_error";
              ++concurrent_errors;
              break;
            }
          }
          if (rec.status == "unexpected_error" ||
              rec.status == "result_mismatch" ||
              rec.status == "timeout") {
            ostringstream rng_out;
            rng_out << items[i].rng_before;
            rec.rng_state_before = rng_out.str();
          }
          family_scheduler::scheduler::global().record_result(
              items[i].family, rec.status);
          reporter.query(rec);
        }
      };

      if (builtin_sweep_enabled) {
        vector<const builtin_catalog::target *> sweep_targets;
        for (const auto &t : schema->builtin.targets) {
          if (!t.targetable)
            continue;
          if (options.count("safe-only") &&
              t.risk_class != builtin_catalog::risk::pure)
            continue;
          sweep_targets.push_back(&t);
        }
        auto priority = [](const builtin_catalog::target &t) {
          if (t.target_kind == builtin_catalog::kind::scalar ||
              t.target_kind == builtin_catalog::kind::aggregate ||
              t.target_kind == builtin_catalog::kind::window_function ||
              t.target_kind == builtin_catalog::kind::set_returning)
            return 0;
          switch (t.risk_class) {
          case builtin_catalog::risk::pure: return 1;
          case builtin_catalog::risk::session_state: return 2;
          case builtin_catalog::risk::transaction: return 3;
          case builtin_catalog::risk::resource: return 4;
          default: return 5;
          }
        };
        stable_sort(sweep_targets.begin(), sweep_targets.end(),
                    [&](const builtin_catalog::target *a,
                        const builtin_catalog::target *b) {
                      int pa = priority(*a), pb = priority(*b);
                      if (pa != pb)
                        return pa < pb;
                      return a->id < b->id;
                    });
        cerr << "builtin sweep: " << sweep_targets.size()
             << " targetable built-in targets" << endl;
        size_t sweep_done = 0;
        for (const auto *t : sweep_targets) {
          if (max_seconds >= 0 &&
              duration_cast<milliseconds>(steady_clock::now() - loop_start)
                      .count() >= max_seconds * 1000)
            break;
          std::mt19937_64 rng_before = smith::rng;
          try {
            shared_ptr<prod> gen =
                make_builtin_target_production(&scope, *t, true);
            bool autocommit = t->risk_class ==
                builtin_catalog::risk::pure;
            if (gen->requires_autocommit())
              autocommit = true;
            if (t->package == "dbms_transaction" &&
                (t->name == "commit" || t->name == "rollback"))
              autocommit = true;
            set_last_statement_meta(t->family, autocommit,
                                    t->risk_class ==
                                        builtin_catalog::risk::pure);
            run_generated(gen, true, rng_before);
          } catch (const std::exception &e) {
            reporter.note_generation_failure();
            ++queries_generated;
            run_report::query_record rec;
            rec.index = queries_generated;
            rec.family = t->family;
            rec.executed = false;
            rec.status = "skipped";
            rec.target_ids = {t->id};
            rec.sweep = true;
            rec.message = e.what();
            reporter.query(rec);
            if (options.count("verbose"))
              cerr << "builtin sweep generation failed for " << t->id << ": "
                   << e.what() << endl;
          }
          ++sweep_done;
          if (options.count("verbose") && sweep_done % 50 == 0)
            cerr << "builtin sweep " << sweep_done << "/"
                 << sweep_targets.size() << endl;
        }
        cerr << "builtin sweep finished: " << sweep_done << "/"
             << sweep_targets.size() << " targets in "
             << duration_cast<milliseconds>(steady_clock::now() - loop_start)
                    .count() << " ms" << endl;
      }

      while (max_queries < 0 || queries_generated < max_queries) {
        if (max_seconds >= 0 &&
            duration_cast<milliseconds>(steady_clock::now() - loop_start)
                    .count() >= max_seconds * 1000)
          break;

        shared_ptr<prod> gen;
        std::mt19937_64 rng_before = smith::rng;
        try {
          gen = statement_factory(&scope);
        } catch (const std::exception &e) {
          reporter.note_generation_failure();
          if (++generation_failures > 100) {
            cerr << "generation failed repeatedly: " << e.what() << endl;
            break;
          }
          continue;
        }
        generation_failures = 0;
        ++scheduled_queries;
        run_generated(gen, false, rng_before);

        if (!extra_duts.empty() && concurrent_every > 0 &&
            scheduled_queries % concurrent_every == 0)
          run_concurrent_probe();

        if (pre_test_enabled && metadata_refresh_every > 0 &&
            scheduled_queries % metadata_refresh_every == 0 &&
            !pretest_result.test_schema.empty()) {
          try {
            reload_test_metadata(pretest_result.test_schema);
            for (size_t i = 0; i < extra_scopes.size(); ++i)
              schema->fill_scope(extra_scopes[i]);
            ++metadata_refreshes;
          } catch (const std::exception &e) {
            ++metadata_refresh_failures;
            if (options.count("verbose"))
              cerr << "metadata refresh failed: " << e.what() << endl;
          }
        }

        if (pre_test_enabled && fixture_reset_every > 0 &&
            scheduled_queries % fixture_reset_every == 0) {
          try {
            auto reset_exec = [&](const std::string &stmt) {
              dut_exec_result r = ensure_dut()->execute(stmt, true);
              if (!r.ok)
                throw std::runtime_error(r.message.empty() ? "fixture reset failed"
                                                           : r.message);
            };
            live_pretest::reset_report rr =
                live_pretest::reset_fixtures(pretest_result, reset_exec);
            if (rr.ok)
              ++fixture_resets;
            else {
              ++fixture_reset_failures;
              if (options.count("verbose"))
                cerr << "fixture reset failed: " << rr.error << endl;
            }
          } catch (const std::exception &e) {
            ++fixture_reset_failures;
            if (options.count("verbose"))
              cerr << "fixture reset failed: " << e.what() << endl;
          }
        }
      }
      }

      if (pre_test_enabled) {
        bool cleanup_ok = false, schema_exists = false;
        long residual_objects = 0;
        string cleanup_error, ledger_path;
        cleanup_pre_test(pretest_result, cleanup_ok, schema_exists,
                         residual_objects, cleanup_error, ledger_path);
        pretest_cleanup_guard.dismiss();
        post_cleanup_ok = cleanup_ok;
        if (!cleanup_ok)
          cerr << "post_test cleanup check failed: " << cleanup_error << endl;
      } else if (post_test_json.empty()) {
        post_test_json = make_post_test_json(true, "", false, 0, "", "");
      }

      if (global_cerr_logger)
        global_cerr_logger->report();

      string extra = pre_test_summary_json(
          pre_test_enabled ? &pretest_result : nullptr, pre_test_enabled,
          pre_test_fixture_sql_path);
      extra += ",\n" + post_test_json;
      {
        ostringstream st;
        st << "{\"mode\": \"" << parser_mode_token << "\", \"dialect\": \""
           << (syntax_parser ? syntax_parser->name() : "none")
           << "\", \"available\": "
           << (syntax_parser && syntax_parser->available() ? "true" : "false")
           << ", \"checked\": " << parser_checked
           << ", \"invalid\": " << parser_invalid << "}";
        extra += ",\n\"parser\": " + st.str();
        if (parser_mode != parser_run_mode::off)
          cerr << "parser: checked=" << parser_checked
               << " invalid=" << parser_invalid << endl;
      }
      extra += ",\n\"query_budget\": {" + query_budget::stats_json() + "}";
      extra += ",\n\"family_scheduler\": {" +
               family_scheduler::scheduler::global().stats_json() + "}";
      extra += ",\n\"target_rotation\": {" +
               target_rotation::rotator::global().stats_json() + "}";
      {
        ostringstream st;
        st << "{\"mode\": \""
           << result_verify::check_mode_token(result_check_mode)
           << "\", \"comparison\": \"bounded_exact_row_multiset_or_affected_count\""
           << ", \"repeatability_attempted\": " << repeat_attempted
           << ", \"repeatability_checked\": " << repeat_matched + repeat_mismatches
           << ", \"repeatability_matched\": " << repeat_matched
           << ", \"repeatability_inconclusive\": " << repeat_inconclusive
           << ", \"result_mismatches\": " << repeat_mismatches << "}";
        extra += ",\n\"result_verification\": " + st.str();
      }
      extra += ",\n\"ivorysql_support_matrix\": " +
               ivorysql_support_matrix_json();
      {
        ostringstream st;
        st << "{\"metadata_refresh_every\": " << metadata_refresh_every
           << ", \"metadata_refreshes\": " << metadata_refreshes
           << ", \"metadata_refresh_failures\": "
           << metadata_refresh_failures
           << ", \"fixture_reset_every\": " << fixture_reset_every
           << ", \"fixture_resets\": " << fixture_resets
           << ", \"fixture_reset_failures\": " << fixture_reset_failures
           << ", \"concurrent_sessions\": " << concurrent_sessions
           << ", \"concurrent_every\": " << concurrent_every
           << ", \"concurrent_probes\": " << concurrent_probes
           << ", \"concurrent_executions\": " << concurrent_sessions_run
           << ", \"concurrent_errors\": " << concurrent_errors << "}";
        extra += ",\n\"adaptive_runtime\": " + st.str();
      }
      reporter.finish(extra);
      if (options.count("report") || options.count("evidence-dir")) {
        cerr << "report: generated=" << reporter.generated()
             << " unexpected=" << reporter.unexpected()
             << " unique_errors=" << reporter.unique_errors()
             << " run_dir=" << reporter.run_dir() << endl;
      }
      if (verify_failed || !post_cleanup_ok)
        return 1;
      return reporter.exit_code();
    }
  catch (const exception &e) {
    cerr << e.what() << endl;
    return 1;
  }
}