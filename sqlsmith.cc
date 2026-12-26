#include "config.h"

#include <cctype>
#include <fstream>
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
#include "query_depth.hh"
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

string pre_test_summary_json(const live_pretest::result *res, bool enabled)
{
  ostringstream out;
  out << "\"pre_test\": {\"enabled\": " << (enabled ? "true" : "false")
      << ", \"active\": " << (res && res->active ? "true" : "false")
      << ", \"ok\": " << (!res || res->failures.empty() ? "true" : "false")
      << ", \"schema\": " << run_report::json_escape(res ? res->test_schema : "")
      << ", \"created\": " << (res ? res->created.size() : 0)
      << ", \"failures\": [";
  if (res) {
    for (size_t i = 0; i < res->failures.size(); ++i) {
      if (i) out << ", ";
      out << run_report::json_escape(res->failures[i]);
    }
  }
  out << "]}";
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
      pqxx::result r = w.exec(
          "select current_database(), current_setting('server_version'), "
          "coalesce(current_setting('ivorysql.compatible_mode', true), '')");
      if (!r.empty()) {
        db_name = r[0][0].as<string>();
        server_version = r[0][1].as<string>();
        compat_mode = r[0][2].as<string>();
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
  // Explicit allow list: comma-separated exact names.
  stringstream allow(allow_option);
  string item;
  while (getline(allow, item, ',')) {
    if (item == db_name || item == lower)
      return true;
  }
  // Conventional disposable names.
  return lower.find("fuzz") != string::npos ||
         lower.find("sqlsmith") != string::npos ||
         lower.find("test") != string::npos ||
         lower.rfind("pg_fuzz", 0) == 0;
}

} // namespace

int main(int argc, char *argv[])
{
  cerr << PACKAGE_NAME " " GITREV << endl;

  map<string,string> options;
  regex optregex("--(help|log-to|verbose|target|sqlite|monetdb|version|dump-all-graphs|dump-all-queries|seed|dry-run|max-queries|max-seconds|rng-state|exclude-catalog|grammar-coverage|subquery-depth|pre-test|evidence-dir|report|verify|fail-on-unexpected|safe-only|require-test-db|allow-database|statement-timeout-ms|minimize|generator|skip-ivory-unsupported|skip-file|builtin-sweep|builtin-inventory)(?:=((?:.|\n)*))?");
  
  for(char **opt = argv+1 ;opt < argv+argc; opt++) {
    smatch match;
    string s(*opt);
    if (regex_match(s, match, optregex)) {
      options[string(match[1])] = match[2].matched ? string(match[2]) : string();
    } else {
      cerr << "Cannot parse option: " << *opt << endl;
      options["help"] = "";
    }
  }

  if (options.count("help")) {
    cerr <<
      "    --target=connstr     postgres database to send queries to" << endl <<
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
      "    --dry-run            print queries instead of executing them" << endl <<
      "    --exclude-catalog    don't generate queries using catalog relations" << endl <<
      "    --max-queries=long   terminate after generating this many queries" << endl <<
      "    --max-seconds=long   terminate after this wall-clock budget" << endl <<
      "    --rng-state=string   deserialize dumped rng state" << endl <<
      "    --grammar-coverage   print registered families/features/keywords JSON and exit" << endl <<
      "    --subquery-depth=int maximum subquery nesting level (default 3; 1..64)" << endl <<
      "    --pre-test[=0|1]     create seeded isolated-schema fixtures before doing_test" << endl <<
      "    --evidence-dir=DIR   write manifest/queries/errors/summary JSON evidence" << endl <<
      "    --report=PATH        write machine-readable summary JSON to PATH" << endl <<
      "    --verify             run independent live result-verification cases" << endl <<
      "    --fail-on-unexpected exit non-zero on unexpected random errors" << endl <<
      "    --safe-only          only generate low-risk families (no admin/DCL/bulk)" << endl <<
      "    --require-test-db    refuse non-test database names unless --allow-database" << endl <<
      "    --allow-database=NAME comma-separated exact database names for the gate" << endl <<
      "    --statement-timeout-ms=N override DUT statement_timeout (default 10000)" << endl <<
      "    --minimize=FILE      minimize a failing SQL file against --target and exit" << endl <<
      "    --generator=NAME     select generator: pg | ivorysql_oracle | oracle" << endl <<
      "    --skip-ivory-unsupported with --generator=oracle, skip families IvorySQL does not support" << endl <<
      "    --skip-file=PATH     load skip rules (function/package_function/proc/feature, one per line)" << endl <<
      "    --builtin-sweep      run every targetable built-in function/package member once before random fuzzing (Oracle mode)" << endl <<
      "    --builtin-inventory=PATH write the live built-in catalog inventory JSON to PATH" << endl <<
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
           << "' (expected pg, ivorysql_oracle or oracle)" << endl;
      return 1;
    }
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

  long timeout_ms = 10000;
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

  bool pre_test_enabled = options.count("pre-test") &&
      options["pre-test"] != "0" && options["pre-test"] != "false" &&
      options["pre-test"] != "off";
  bool dry_run = options.count("dry-run");
  if (pre_test_enabled && dry_run) {
    cerr << "--pre-test cannot be combined with --dry-run" << endl;
    return 1;
  }
  if (options.count("verify") && dry_run) {
    cerr << "--verify cannot be combined with --dry-run" << endl;
    return 1;
  }
  if (pre_test_enabled && (options.count("sqlite") || options.count("monetdb"))) {
    cerr << "--pre-test is only supported for PostgreSQL/IvorySQL targets" << endl;
    return 1;
  }
  if (options.count("safe-only"))
    set_safe_only(true);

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
      if (options.count("rng-state")) {
	   istringstream(options["rng-state"]) >> smith::rng;
      } else {
	   smith::rng.seed(seed);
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
      else if (oracle_mode)
        dialect = "ivory-oracle";

      bool builtin_sweep_enabled = options.count("builtin-sweep") &&
          options["builtin-sweep"] != "0" &&
          options["builtin-sweep"] != "false" &&
          options["builtin-sweep"] != "off";
      if (builtin_sweep_enabled && !oracle_mode) {
        cerr << "--builtin-sweep currently requires an Oracle-compatible "
                "target/generator (ivorysql_oracle or oracle)" << endl;
        return 2;
      }

      run_report::run_config rcfg;
      rcfg.version = GITREV;
      rcfg.seed = seed;
      rcfg.dialect = dialect;
      rcfg.target_sanitized = options.count("target") ? options["target"] : "";
      rcfg.database_name = db_name;
      rcfg.server_version = server_version;
      rcfg.compatible_mode = compat_mode;
      rcfg.max_queries = max_queries;
      rcfg.max_seconds = max_seconds;
      rcfg.subquery_depth = query_depth::max();
      rcfg.pre_test = pre_test_enabled;
      rcfg.safe_only = options.count("safe-only") != 0;
      rcfg.verify = options.count("verify") != 0;
      rcfg.fail_on_unexpected = options.count("fail-on-unexpected") != 0;
      rcfg.evidence_root = options.count("evidence-dir") ? options["evidence-dir"] : "";
      rcfg.report_path = options.count("report") ? options["report"] : "";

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
      string post_test_json = "\"post_test\": {\"cleanup_ok\": false}";

      if (pre_test_enabled) {
        shared_ptr<dut_base> exec_dut = ensure_dut();
        auto exec_ddl = [&](const string &stmt) {
          dut_exec_result r = exec_dut->execute(stmt, true);
          if (!r.ok)
            throw runtime_error(r.message + " [" + r.sqlstate + "]");
        };
        auto refresh = [&](const string &nsp) {
          if (auto sp = dynamic_pointer_cast<schema_pqxx>(schema))
            sp->reload_test_schema(nsp);
        };
        string test_schema = "sqlsmith_pt_" + hex32(static_cast<uint64_t>(seed)) +
                             "_" + to_string(getpid());
        pretest_result = live_pretest::run(
            static_cast<uint64_t>(seed), oracle_mode, test_schema,
            exec_ddl, refresh);
        if (!pretest_result.ok()) {
          cerr << "pre_test failed:" << endl;
          for (const auto &f : pretest_result.failures)
            cerr << "  " << f << endl;
          live_pretest::cleanup(pretest_result, exec_ddl);
          reporter.finish(pre_test_summary_json(&pretest_result, true));
          return 1;
        }
        cerr << "pre_test created " << pretest_result.created.size()
             << " fixtures in schema " << pretest_result.test_schema << endl;
      }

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

      if (dry_run) {
        long queries_generated = 0;
        while (true) {
          shared_ptr<prod> gen = statement_factory(&scope);
          ostringstream sql;
          gen->out(sql);
          for (auto l : loggers)
            l->generated(*gen);
          cout << sql.str() << ";" << endl;
          queries_generated++;

          run_report::query_record rec;
          rec.index = queries_generated;
          rec.family = last_statement_family();
          rec.sql = sql.str();
          rec.status = "skipped";
          rec.executed = false;
          rec.result_checked = gen->result_checked();
          reporter.query(rec);

          if (max_queries >= 0 && queries_generated >= max_queries) {
            break;
          }
        }
      }

      // Verify-only runs may request --max-queries=0; skip the fuzz loop.
      bool post_cleanup_ok = !pre_test_enabled;
      if (!dry_run) {
      long queries_generated = 0;
      long generation_failures = 0;
      auto loop_start = steady_clock::now();

      auto run_generated = [&](shared_ptr<prod> gen, bool sweep) {
        ++queries_generated;
        string family = last_statement_family();
        bool autocommit = last_statement_autocommit();
        ostringstream sql;
        gen->out(sql);
        string sql_text = sql.str();

        for (auto l : loggers)
          l->generated(*gen);

        dut_exec_result result = ensure_dut()->execute(sql_text, autocommit);
        run_report::query_record rec;
        rec.index = queries_generated;
        rec.family = family;
        rec.sql = sql_text;
        rec.executed = true;
        rec.rows = result.rows;
        rec.elapsed_ms = result.elapsed_ms;
        rec.sqlstate = result.sqlstate;
        rec.message = result.message;
        rec.result_checked = gen->result_checked();
        rec.result_digest = result.digest;
        rec.result_preview = result.first_row;
        rec.target_ids = gen->coverage_target_ids();
        rec.check_kind = gen->check_kind();
        rec.sweep = sweep;

        if (result.ok) {
          if (rec.result_checked &&
              (result.rows != 1 || result.scalar_is_null ||
               result.scalar_value != "1")) {
            rec.status = "result_mismatch";
            std::ostringstream detail;
            detail << "self-check expected one row with value 1, got rows="
                   << result.rows << " first_row=[" << result.first_row
                   << "]";
            rec.message = detail.str();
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
        reporter.query(rec);

        if (result.broken) {
          this_thread::sleep_for(milliseconds(1000));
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
          try {
            shared_ptr<prod> gen =
                make_builtin_target_production(&scope, *t, true);
            bool autocommit = t->risk_class ==
                builtin_catalog::risk::pure;
            if (t->package == "dbms_transaction" &&
                (t->name == "commit" || t->name == "rollback"))
              autocommit = true;
            set_last_statement_meta(t->family, autocommit,
                                    t->risk_class ==
                                        builtin_catalog::risk::pure);
            run_generated(gen, true);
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
        run_generated(gen, false);
      }
      }

      if (pre_test_enabled) {
        auto exec_cleanup = [&](const string &stmt) {
          dut_exec_result r = ensure_dut()->execute(stmt, true);
          if (!r.ok)
            throw runtime_error(r.message);
        };
        try {
          live_pretest::cleanup(pretest_result, exec_cleanup);
          post_cleanup_ok = true;
        } catch (const std::exception &e) {
          cerr << "post_test cleanup failed: " << e.what() << endl;
          post_cleanup_ok = false;
        }
      }
      post_test_json = "\"post_test\": {\"cleanup_ok\": " +
                       string(post_cleanup_ok ? "true" : "false") +
                       ", \"schema\": " +
                       run_report::json_escape(pretest_result.test_schema) +
                       "}";

      if (global_cerr_logger)
        global_cerr_logger->report();

      string extra = pre_test_summary_json(
          pre_test_enabled ? &pretest_result : nullptr, pre_test_enabled);
      extra += ",\n" + post_test_json;
      reporter.finish(extra);
      if (options.count("report") || options.count("evidence-dir")) {
        cerr << "report: generated=" << reporter.generated()
             << " unexpected=" << reporter.unexpected()
             << " unique_errors=" << reporter.unique_errors()
             << " run_dir=" << reporter.run_dir() << endl;
      }
      if (verify_failed)
        return 1;
      return reporter.exit_code();
    }
  catch (const exception &e) {
    cerr << e.what() << endl;
    return 1;
  }
}