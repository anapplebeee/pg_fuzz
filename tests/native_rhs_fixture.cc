/// CPU-only catalog fixture that calls the actual native query_spec generator
/// and report writer. It does not start, contact or execute SQL on a database.
#include "grammar.hh"
#include "grammar_ext.hh"
#include "ivory_oracle.hh"
#include "opengauss.hh"
#include "query_budget.hh"
#include "query_depth.hh"
#include "run_report.hh"
#include "schema.hh"

#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

struct fixture_schema : schema {
  std::string quote_name(const std::string &id) override { return id; }
  explicit fixture_schema(const std::string &mode) {
    if (mode == "ivory-pg") generator = std::make_shared<pg19_generator>();
    else if (mode == "ivory-oracle") generator = std::make_shared<ivory6_oracle_generator>();
    else if (mode == "og") generator = std::make_shared<opengauss_generator>();
    else generator = std::make_shared<pg16_generator>();
    version_num = 160004;
    version = "offline native generator fixture, not a server";
    booltype = sqltype::get("bool");
    inttype = sqltype::get("int4");
    internaltype = sqltype::get("internal");
    arraytype = sqltype::get("anyarray");
    internaltype->pseudo = true;
    arraytype->pseudo = true;
    auto text = sqltype::get("text");
    auto numeric = sqltype::get("numeric");
    types = {booltype, inttype, text, numeric, internaltype, arraytype};
    for (auto ty : {booltype, inttype, text, numeric}) {
      for (auto symbol : {"=", "<>", "<", ">"}) {
        op o(symbol, ty, ty, booltype);
        register_operator(o);
      }
    }
    for (auto symbol : {"+", "-", "*"}) {
      op o(symbol, inttype, inttype, inttype);
      register_operator(o);
    }
    for (int i = 0; i < 3; ++i) {
      table t("fixture_" + std::to_string(i), "rhs_fixture", true, true);
      t.cols.emplace_back("i", inttype);
      t.cols.emplace_back("s", text);
      t.cols.emplace_back("n", numeric);
      t.cols.emplace_back("b", booltype);
      tables.push_back(t);
    }
    active_test_schema = "rhs_fixture";
    routine abs("pg_catalog", "abs_int4", inttype, "abs");
    abs.argtypes.push_back(inttype);
    register_routine(abs);
    routine count("pg_catalog", "count_int4", inttype, "count");
    count.argtypes.push_back(inttype);
    register_aggregate(count);
    generate_indexes();
  }
};

void check_parser_generation_policy(scope &s) {
  auto families = opengauss_statement_families();
  auto find = [&](const std::string &name) {
    auto it = std::find_if(families.begin(), families.end(), [&](const auto &f) {
      return f.name == name;
    });
    if (it == families.end()) throw std::runtime_error("missing expected family");
    return *it;
  };
  auto verify = find("og_verify");
  auto alter = find("og_alter_schema");
  auto call = find("og_call");
  set_parser_syntax_check_active(true, false);
  require(parser_syntax_check_active() && !parser_only_generation_active(),
          "parser check incorrectly enables syntax-only generation");
  require(verify.available(&s) && !call.available(&s), "parser check family gates");
  for (int i = 0; i < 20; ++i) {
    std::ostringstream sql, alter_sql;
    verify.make(&s)->out(sql);
    require(sql.str().find("create table") == std::string::npos &&
            sql.str().find("drop table") == std::string::npos,
            "parser check VERIFY emitted offline lifecycle");
    alter.make(&s)->out(alter_sql);
    require(alter_sql.str().find(" with blockchain") == std::string::npos,
            "parser check emitted ledger-only option");
  }
  auto tables = s.schema->base_tables;
  s.schema->base_tables.clear();
  require(!verify.available(&s), "parser check accepted VERIFY without user table");
  bool rejected = false;
  try { verify.make(&s); } catch (const std::runtime_error &) { rejected = true; }
  require(rejected, "parser check fell back to an offline VERIFY shape");
  set_parser_syntax_check_active(true, true);
  require(verify.available(&s), "parser only requires live tables");
  s.schema->base_tables = tables;
  require(parser_syntax_check_active() && parser_only_generation_active(),
          "parser only policy");
  std::ostringstream verify_only;
  verify.make(&s)->out(verify_only);
  require(verify_only.str().find("create table") != std::string::npos,
          "parser-only lifecycle disappeared");
  set_parser_syntax_check_active(false, false);
  require(!parser_syntax_check_active() && !parser_only_generation_active(),
          "parser off policy");
}
}

int main(int argc, char **argv) try {
  // Fixed, bounded functional fixtures, not the production workload CLI.
  if (argc != 3 && argc != 4) return 2;
  const std::string mode = argv[2];
  if (mode != "pg" && mode != "ivory-pg" && mode != "ivory-oracle" && mode != "og")
    return 2;
  if (argc == 4 && std::string(argv[3]) != "alternate") return 2;
  const long fixture_seed = argc == 4 ? 20261229 : 20261228;
  fixture_schema db(mode);
  scope s;
  db.fill_scope(s);
  s.new_stmt();
  smith::rng.seed(fixture_seed);
  query_depth::set_max(1);
  query_budget::config budget;
  budget.max_relations = 5;
  budget.max_from_items = 2;
  budget.max_select_items = 3;
  query_budget::set_config(budget);
  grammar_tree::configure_branch_balance(true);
  if (mode == "og") check_parser_generation_policy(s);

  run_report::run_config config;
  config.version = "native-ast-fixture";
  config.seed = fixture_seed;
  config.generator_version = db.generator->version_tag();
  config.subquery_depth = query_depth::max();
  config.branch_balance = true;
  std::ostringstream initial_rng;
  initial_rng << smith::rng;
  config.initial_rng_state = initial_rng.str();
  config.evidence_root = argv[1];
  config.dialect = mode == "og" ? "opengauss" :
                   mode == "ivory-oracle" ? "ivory-oracle" : "postgres";
  config.server_banner = db.version;
  // These are requested synthetic adapter selections, never server claims.
  config.compatible_mode = mode == "og" ? "NOT_MEASURED" :
                           mode == "ivory-oracle" ? "oracle" : "pg";
  run_report::reporter reporter;
  reporter.begin(config);
  std::set<std::string> all_forms;
  long index = 0;
  const size_t expected_forms = mode == "og" ? 7 : 8;
  int attempts = 0;
  std::map<std::string, long> construction_failures;
  for (; attempts < 400 && all_forms.size() < expected_forms; ++attempts) {
    s.new_stmt();
    query_budget::begin_statement();
    grammar_tree::family_scope family("select_query");
    std::shared_ptr<query_spec> q;
    try {
      q = std::make_shared<query_spec>(nullptr, &s);
    } catch (const std::runtime_error &e) {
      ++construction_failures[e.what()];
      reporter.note_generation_failure();
      continue; // no accepted AST; don't count speculative decisions
    }
    std::ostringstream sql;
    require(q->rendered_rhs_forms().empty(), "constructor falsely claimed render");
    q->out(sql);
    auto forms = q->rendered_rhs_forms();
    require(!forms.empty(), "root typed AST emitted no proof");
    require(forms[0] == (q->search ? "query_spec.root.where.included" :
                                     "query_spec.root.where.omitted"),
            "root WHERE proof disagrees with retained AST");
    q->syntax_decisions = collect_syntax_decisions(*q);
    grammar_tree::commit_rendered_branches(q->syntax_decisions);
    run_report::query_record row;
    row.index = ++index;
    row.family = "select_query";
    row.sql = sql.str();
    row.status = "skipped";
    row.executed = false;
    attach_syntax_decisions(row, *q);
    require(row.native_rhs_forms == forms, "runner lost rendered AST form proof");
    reporter.query(row);
    all_forms.insert(forms.begin(), forms.end());

    if (!q->limit_clause.empty()) {
      // Simulate a child clause replacement; no stale limit proof may survive.
      q->limit_clause = " limit 999";
      std::ostringstream modified;
      q->out(modified);
      require(q->rendered_rhs_forms().size() == 1,
              "replaced LIMIT falsely retained its previous AST proof");
    }
  }
  require(all_forms.size() == expected_forms, "fixture did not reach all eligible forms");
  std::ostringstream fixture;
  fixture << "\"synthetic_fixture\": {\"catalog_origin\": \"CPU_ONLY_SYNTHETIC\", "
          << "\"mode\": " << run_report::json_escape(mode)
          << ", \"catalog_version_num\": " << db.version_num
          << ", \"attempt_limit\": 400, \"attempts\": " << attempts
          << ", \"max_relations\": " << budget.max_relations
          << ", \"max_from_items\": " << budget.max_from_items
          << ", \"max_select_items\": " << budget.max_select_items
          << ", \"accepted_root_forms\": " << all_forms.size()
          << ", \"expected_root_forms\": " << expected_forms
          << ", \"construction_failure_reasons\": {";
  bool first = true;
  for (const auto &entry : construction_failures) {
    if (!first) fixture << ", ";
    first = false;
    fixture << run_report::json_escape(entry.first) << ": " << entry.second;
  }
  fixture << "}}";
  reporter.finish(fixture.str());
  std::cout << reporter.run_dir() << "/summary.json\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
