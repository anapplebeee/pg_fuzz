/// @file
/// @brief Unit tests for generation policy modules: complexity budget,
/// SQL shape normalization/limiting, fair family scheduling, target rotation
/// and generic result repeatability checks.

// This test suite intentionally uses assert as its failure mechanism;
// keep the checks active in Release/RelWithDebInfo CMake builds too.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <random>
#include <string>

#include "family_scheduler.hh"
#include "query_budget.hh"
#include "result_verify.hh"
#include "server_version.hh"
#include "sql_shape.hh"
#include "target_rotation.hh"

namespace {

void test_query_budget()
{
  query_budget::config cfg;
  cfg.enabled = true;
  cfg.max_sql_bytes = 1024;
  cfg.max_relations = 3;
  cfg.max_from_items = 2;
  cfg.max_select_items = 4;
  cfg.max_srf_rows = 50;
  query_budget::set_config(cfg);
  query_budget::reset_run_stats();
  assert(query_budget::enabled());
  assert(query_budget::max_relations() == 3);

  query_budget::begin_statement();
  assert(query_budget::can_add_relation(3));
  assert(!query_budget::can_add_relation(4));
  query_budget::note_relation();
  query_budget::note_relation();
  query_budget::note_relation();
  assert(!query_budget::can_add_relation(1));

  assert(query_budget::consume_from_item());
  assert(query_budget::consume_from_item());
  assert(!query_budget::consume_from_item());
  for (int i = 0; i < 4; ++i)
    assert(query_budget::consume_select_item());
  assert(!query_budget::consume_select_item());

  query_budget::note_accepted_size(120);
  query_budget::note_accepted_size(80);
  query_budget::note_over_limit();
  query_budget::note_retry();
  assert(query_budget::accepted_statements() == 2);
  assert(query_budget::over_limit_rejections() == 1);
  assert(query_budget::budget_retries() == 1);
  assert(query_budget::max_observed_bytes() == 120);
  assert(query_budget::average_bytes() == 100.0);
  std::string stats = query_budget::stats_json();
  assert(stats.find("\"max_relations\": 3") != std::string::npos);
  assert(stats.find("\"accepted_statements\": 2") != std::string::npos);

  int out = 0;
  std::string err;
  assert(query_budget::parse_limit("42", 0, 100, out, err));
  assert(out == 42);
  assert(!query_budget::parse_limit("101", 0, 100, out, err));
  assert(!query_budget::parse_limit("x", 0, 100, out, err));

  cfg.enabled = false;
  query_budget::set_config(cfg);
  query_budget::begin_statement();
  assert(query_budget::can_add_relation(100));
  assert(query_budget::consume_from_item());
  assert(query_budget::consume_select_item());
}

void test_sql_shape()
{
  std::string a = "SELECT t.col1, 42 FROM public.t WHERE t.id = 'abc'";
  std::string b = "select t.other, 7 from public.t where t.id = 'xyz'";
  std::string c = "select t.col1, 42 from public.t where t.id = 'abc'";
  assert(sql_shape::normalize(a) == sql_shape::normalize(b));
  assert(sql_shape::normalize(a) == sql_shape::normalize(c));
  assert(sql_shape::hash_sql(a) == sql_shape::hash_sql(b));
  std::string d = "select upper(t.col1) from public.t";
  std::string e = "select lower(t.col1) from public.t";
  assert(sql_shape::normalize(d) != sql_shape::normalize(e));
  std::string f = "select 1 /* comment */ from t -- tail\n";
  std::string g = "select 2 from t";
  assert(sql_shape::normalize(f) == sql_shape::normalize(g));
  // Dollar-quoted bodies are recursively normalized so different function
  // bodies remain distinct shapes.
  std::string h = "create function f() returns int language sql as $$ select 1 $$";
  std::string i = "create function f() returns int language sql as $$ select 2 $$";
  std::string j = "create function f() returns int language sql as $$ select x $$";
  assert(sql_shape::normalize(h) != sql_shape::normalize(j));
  assert(sql_shape::normalize(i) != sql_shape::normalize(j));

  sql_shape::shape_limiter limiter;
  limiter.configure(2);
  assert(limiter.enabled());
  assert(limiter.try_accept("f", a));
  assert(limiter.try_accept("f", b));
  assert(!limiter.try_accept("f", c));
  assert(limiter.try_accept("g", c));
  std::string stats = limiter.stats_json();
  assert(stats.find("\"accepted\": 3") != std::string::npos);
  assert(stats.find("\"rejected_duplicates\": 1") != std::string::npos);
  assert(stats.find("\"unique_shapes\": 2") != std::string::npos);

  sql_shape::shape_limiter disabled;
  disabled.configure(0);
  assert(!disabled.enabled());
  assert(disabled.try_accept("f", a));
  assert(disabled.try_accept("f", a));
}

void test_family_scheduler()
{
  family_scheduler::scheduler sched;
  sched.configure(1, 4);
  sched.reset();
  std::vector<family_scheduler::candidate> cands = {
      {"a", 1}, {"b", 2}, {"c", 4}};
  std::mt19937_64 rng(12345);
  for (int i = 0; i < 700; ++i) {
    std::string picked = sched.pick(cands, rng);
    assert(!picked.empty());
    sched.record_result(picked, "ok");
  }
  std::uint64_t a = sched.picks_for("a");
  std::uint64_t b = sched.picks_for("b");
  std::uint64_t c = sched.picks_for("c");
  assert(a + b + c == 700);
  // Weight ratio is 1:2:4 (with cap 4). Fair scheduling stays close.
  assert(a >= 70 && a <= 130);
  assert(b >= 165 && b <= 235);
  assert(c >= 350 && c <= 430);
  std::string stats = sched.stats_json();
  assert(stats.find("\"families_seen\": 3") != std::string::npos);
  assert(stats.find("\"families_picked\": 3") != std::string::npos);

  // Timeout cooldown: the timed-out family is skipped while alternatives
  // remain available.
  family_scheduler::scheduler cd;
  cd.configure(8, 4);
  cd.reset();
  std::vector<family_scheduler::candidate> two = {{"slow", 1}, {"fast", 1}};
  std::string first = cd.pick(two, rng);
  cd.record_result(first, "timeout");
  std::string other = first == "slow" ? "fast" : "slow";
  for (int i = 0; i < 10; ++i) {
    std::string p = cd.pick(two, rng);
    assert(p == other);
    cd.record_result(p, "ok");
  }
  assert(cd.timeouts_for(first) == 1);

  // Shape limiter integration: after duplicate shapes exceed the cap the
  // scheduler stops accepting them.
  cd.configure(1, 4);
  assert(cd.try_accept_shape("f", "select 1"));
  assert(!cd.try_accept_shape("f", "select 2"));
}

void test_target_rotation()
{
  target_rotation::rotator rot;
  rot.configure(true, true);
  rot.reset();
  std::vector<target_rotation::target_entry> targets = {
      {"a", 1}, {"b", 1}, {"c", 1}};
  std::mt19937_64 rng(99);
  std::vector<std::string> first_cycle;
  for (int i = 0; i < 3; ++i)
    first_cycle.push_back(rot.pick(targets, rng));
  std::sort(first_cycle.begin(), first_cycle.end());
  assert((first_cycle == std::vector<std::string>{"a", "b", "c"}));
  for (int i = 0; i < 30; ++i) {
    std::string id = rot.pick(targets, rng);
    assert(!id.empty());
  }
  assert(rot.uses_for("a") >= 10);
  assert(rot.uses_for("b") >= 10);
  assert(rot.uses_for("c") >= 10);
  assert(rot.uses_for("a") <= 12);
  assert(rot.uses_for("b") <= 12);
  assert(rot.uses_for("c") <= 12);
  std::string stats = rot.stats_json();
  assert(stats.find("\"targets_registered\": 3") != std::string::npos);
  assert(stats.find("\"targets_used\": 3") != std::string::npos);

  // Disabling rotation keeps weighted random selection and still records uses.
  target_rotation::rotator plain;
  plain.configure(true, false);
  plain.reset();
  for (int i = 0; i < 20; ++i)
    plain.pick(targets, rng);
  assert(plain.uses_for("a") + plain.uses_for("b") + plain.uses_for("c") == 20);
}

void test_result_verify()
{
  result_verify::check_mode mode = result_verify::check_mode::off;
  std::string err;
  assert(result_verify::parse_check_mode("repeatability", mode, err));
  assert(mode == result_verify::check_mode::repeatability);
  assert(result_verify::parse_check_mode("off", mode, err));
  assert(mode == result_verify::check_mode::off);
  assert(!result_verify::parse_check_mode("bogus", mode, err));

  assert(result_verify::classify_statement(" select 1") ==
         result_verify::statement_kind::query);
  assert(result_verify::classify_statement("with x as (select 1) select * from x") ==
         result_verify::statement_kind::query);
  assert(result_verify::classify_statement("with x as (select 1) update t set a=1") ==
         result_verify::statement_kind::dml);
  assert(result_verify::classify_statement("insert into t values (1)") ==
         result_verify::statement_kind::dml);
  assert(result_verify::classify_statement("create table t(a int)") ==
         result_verify::statement_kind::other);

  assert(result_verify::is_single_statement("select 1;"));
  assert(!result_verify::is_single_statement("select 1; select 2"));
  assert(result_verify::contains_volatile_construct("select random()"));
  assert(result_verify::contains_volatile_construct("select now()"));
  assert(result_verify::contains_volatile_construct("select nextval('s')"));
  assert(result_verify::contains_volatile_construct(
      "select * from t tablesample system (10)"));
  assert(!result_verify::contains_volatile_construct(
      "select a + 1 from t where b = 'random'"));
  assert(!result_verify::contains_volatile_construct(
      "select pg_catalog.pg_typeof(a) from t"));
  assert(result_verify::contains_volatile_construct(
      "select pg_stat_get_numscans('t'::regclass)"));
  assert(result_verify::contains_volatile_construct(
      "select pg_try_advisory_lock(1)"));
  assert(result_verify::contains_volatile_construct(
      "select sys.ora_dbms_random_random() from dual"));
  assert(result_verify::contains_volatile_construct(
      "select sys.ora_dbms_output_get_line() from dual"));
  assert(result_verify::contains_volatile_construct(
      "select pg_catalog.uuidv4()"));
  assert(result_verify::contains_volatile_construct(
      "select sys.uuid_generate_v1mc()"));
  assert(result_verify::contains_volatile_construct(
      "select pg_catalog.uuidv7()"));
  assert(result_verify::contains_volatile_construct(
      "select pg_catalog.txid_current_if_assigned()"));
  assert(result_verify::contains_volatile_construct(
      "select pg_catalog.pg_log_standby_snapshot()"));
  assert(result_verify::contains_volatile_construct(
      "select pg_catalog.pg_export_snapshot()"));
  assert(result_verify::contains_volatile_construct(
      "select * from sys.v$session"));
  assert(result_verify::contains_volatile_construct(
      "select * from pg_catalog.pg_stat_wal"));
  assert(!result_verify::contains_volatile_construct(
      "select pg_catalog.pg_typeof(1)"));

  auto eligible = [](const std::string &family, const std::string &sql,
                     bool autocommit = false, bool checked = false) {
    return result_verify::repeatability_eligible(
        family, sql, autocommit, checked,
        result_verify::check_mode::repeatability);
  };
  assert(eligible("select_simple", "select a from t"));
  assert(eligible("dml_update", "update t set a = 1"));
  assert(!eligible("select_simple", "select a from t", true));
  assert(!eligible("select_simple", "select a from t", false, true));
  assert(!eligible("select_simple", "select random()"));
  assert(!eligible("select_simple", "select 1; select 2"));
  assert(!eligible("transaction_dml_lifecycle", "select 1"));
  assert(!eligible("select_simple", "create table t(a int)"));

  assert(eligible("select_query", "select a from t order by a"));
  assert(eligible("select_query", "select 'limit', \"offset\" from t /* fetch */"));
  assert(!eligible("select_query", "select a from t order by a limit 5"));
  assert(!eligible("select_query", "select * from (select a from t offset 1) q"));
  assert(!eligible("select_query", "select a from t fetch first 5 rows only"));
  assert(!eligible("select_query", "select distinct on (a) a,b from t"));
  assert(!eligible("select_query", "select rownum from t"));
  assert(!eligible("select_query", "select row_number() over (order by a) from t"));
  assert(!eligible("select_query", "select array_agg(a) from t"));
  assert(!eligible("select_query", "select string_agg(a, ',') from t"));
  assert(!eligible("explain", "explain select * from t"));
  std::string skip_reason;
  assert(!result_verify::repeatability_eligible("select_query", "select * from t limit 1",
       false, false, result_verify::check_mode::repeatability, nullptr, &skip_reason));
  assert(skip_reason == "order_dependent_membership_or_value");

  // Independent count-pair contract: compare the two returned cells in C++,
  // reject altered answer, shape, NULL, and fractional values.
  const std::string norec = result_verify::count_oracle_sql(
      "sqlsmith_pt_fixture.t", "v < 3", false,
      result_verify::count_oracle::norec);
  assert(norec.find("where (v < 3)") != std::string::npos);
  assert(norec.find("sum(case when (v < 3) then 1 else 0 end)") != std::string::npos);
  const std::string tlp = result_verify::count_oracle_sql(
      "sqlsmith_pt_fixture.t", "v < 3", true,
      result_verify::count_oracle::tlp);
  assert(tlp.find("where not (v < 3)") != std::string::npos);
  assert(tlp.find("else 1 end = 1") != std::string::npos);
  assert(tlp.find("from dual") != std::string::npos);
  dut_exec_result pair;
  pair.has_result_set = true;
  pair.rows = 1;
  pair.columns = 2;
  pair.first_cells = {{false, "27"}, {false, "027.00"}};
  std::string oracle_detail;
  const auto contract = result_contract_kind::equivalent_counts;
  assert(result_verify::check_result_contract(pair, contract, oracle_detail));
  pair.first_cells[1].value = "26";
  assert(!result_verify::check_result_contract(pair, contract, oracle_detail));
  assert(oracle_detail.find("mismatch") != std::string::npos);
  pair.first_cells[1].value = "27.1";
  assert(!result_verify::check_result_contract(pair, contract, oracle_detail));
  pair.first_cells[1] = {true, "27"};
  assert(!result_verify::check_result_contract(pair, contract, oracle_detail));
  pair.first_cells[1] = {false, "27"};
  pair.columns = 3;
  assert(!result_verify::check_result_contract(pair, contract, oracle_detail));
  assert(result_verify::contains_volatile_construct(
      "select pg_catalog.gs_password_deadline()"));

  using comparison = result_verify::comparison;
  auto capture = [](const std::vector<std::vector<dut_result_cell>> &rows,
                    const std::vector<std::uint32_t> &types,
                    size_t max_rows = 10000, size_t max_bytes = 8*1024*1024) {
    dut_exec_result result;
    result_verify::result_set_capture builder(result, static_cast<long>(rows.size()),
                                               types, max_rows, max_bytes);
    for (const auto &row : rows) {
      for (const auto &cell : row)
        builder.cell(cell.is_null, cell.value);
      builder.end_row();
    }
    builder.finish();
    return result;
  };
  const std::vector<dut_result_cell> a = {{false, "a|b"}, {true, ""}};
  const std::vector<dut_result_cell> b = {{false, std::string("x\0y", 3)}, {false, ""}};
  auto r1 = capture({a, b, a}, {25, 25});
  auto r2 = capture({b, a, a}, {25, 25});
  std::string detail;
  assert(r1.digest != r2.digest); // incidental row order changes diagnostic hash
  assert(r1.first_row != r2.first_row);
  assert(result_verify::compare_repeatability(r1, r2, detail) == comparison::matched);
  assert(detail.empty());
  r2 = capture({b, a, b}, {25, 25});
  assert(result_verify::compare_repeatability(r1, r2, detail) == comparison::mismatched);
  assert(detail.find("multiset") != std::string::npos); // duplicate multiplicity
  r2.digest = r1.digest; // forced digest equality must not mask changed bag
  assert(result_verify::compare_repeatability(r1, r2, detail) == comparison::mismatched);

  // Same flattened first-row preview ("a|b|c"), different cell boundaries.
  auto left = capture({{{false,"a|b"}, {false,"c"}}}, {25,25});
  auto right = capture({{{false,"a"}, {false,"b|c"}}}, {25,25});
  assert(left.first_row == right.first_row);
  assert(result_verify::compare_repeatability(left, right, detail) == comparison::mismatched);
  left = capture({{{true,""}}}, {25});
  right = capture({{{false,"NULL"}}}, {25});
  assert(left.first_row == right.first_row);
  assert(result_verify::compare_repeatability(left, right, detail) == comparison::mismatched);
  right = capture({{{false,""}}}, {25});
  assert(result_verify::compare_repeatability(left, right, detail) == comparison::mismatched);
  left = capture({{{false,"1"}}}, {23});
  right = capture({{{false,"1"}}}, {25});
  assert(result_verify::compare_repeatability(left, right, detail) == comparison::mismatched);
  assert(detail.find("types") != std::string::npos);
  right = capture({{{false,"1"}}}, {0});
  assert(result_verify::compare_repeatability(left, right, detail) == comparison::inconclusive);
  assert(result_verify::check_result_contract(left, result_contract_kind::scalar_one, detail));

  // Streaming ordered hash remains byte-compatible with its old encoding.
  std::uint64_t hash = 1469598103934665603ULL;
  for (unsigned char c : std::string("R1C1;V1:1;")) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  std::ostringstream legacy;
  legacy << std::hex << std::setfill('0') << std::setw(16) << hash;
  assert(left.digest == legacy.str());

  // A large value clipped to "1" must never accidentally satisfy an assertion.
  auto incomplete = capture({{{false,"12345"}}}, {23}, 1, 1);
  assert(!incomplete.exact_row_bag_complete && incomplete.exact_row_bag.empty());
  assert(incomplete.scalar_value == "1" && !incomplete.scalar_complete);
  assert(!result_verify::check_result_contract(incomplete, result_contract_kind::scalar_one, detail));
  assert(result_verify::compare_repeatability(incomplete, incomplete, detail) == comparison::inconclusive);
  incomplete = capture({a, b, a}, {25,25}, 2, 100);
  assert(!incomplete.exact_row_bag_complete && incomplete.exact_row_bag.empty());
  assert(result_verify::compare_repeatability(r1, incomplete, detail) == comparison::inconclusive);
  r2 = r1;
  r2.rows = 4;
  assert(result_verify::compare_repeatability(r1, r2, detail) == comparison::mismatched);
  assert(detail.find("row count") != std::string::npos);
  r2 = r1;
  r2.ok = false;
  r2.sqlstate = "57014";
  r2.message = "canceling statement due to statement timeout";
  assert(result_verify::compare_repeatability(r1, r2, detail) == comparison::inconclusive);
  assert(detail.find("re-execution failed") != std::string::npos);
  dut_exec_result dml1, dml2;
  assert(result_verify::compare_repeatability(dml1, dml2, detail) == comparison::inconclusive);
  dml1.rows = dml2.rows = 10;
  assert(result_verify::compare_repeatability(dml1, dml2, detail) == comparison::matched);
  dml2.rows = 9;
  assert(result_verify::compare_repeatability(dml1, dml2, detail) == comparison::mismatched);
}

void test_server_version_selection()
{
  server_version_info pg16;
  assert(parse_server_version(
      "PostgreSQL 16.4 on x86_64-pc-linux-gnu, compiled by gcc 13.2.0, "
      "64-bit", pg16));
  assert(pg16.major == 16 && pg16.minor == 4 && pg16.patch == 0);
  assert(pg16.version_num == 160004);
  assert(!pg16.has_ivorysql());
  assert(select_pg_generator_version(pg16) == pg_generator_version::pg16);
  assert(std::string(pg_generator_version_name(
             select_pg_generator_version(pg16))) == "pg16");

  server_version_info pg17;
  assert(parse_server_version("PostgreSQL 17.2 on x86_64-pc-linux-gnu", pg17));
  assert(pg17.version_num == 170002);
  assert(select_pg_generator_version(pg17) == pg_generator_version::pg17);

  server_version_info pg18;
  assert(parse_server_version("PostgreSQL 18.1 on x86_64-pc-linux-gnu", pg18));
  assert(pg18.version_num == 180001);
  assert(select_pg_generator_version(pg18) == pg_generator_version::pg18);

  server_version_info ivory19;
  assert(parse_server_version(
      "PostgreSQL 19.0 (IvorySQL 6.0) on x86_64-pc-linux-gnu, compiled by "
      "gcc 13.2.0, 64-bit", ivory19));
  assert(ivory19.major == 19 && ivory19.minor == 0);
  assert(ivory19.version_num == 190000);
  assert(ivory19.has_ivorysql());
  assert(ivory19.ivorysql_major == 6 && ivory19.ivorysql_minor == 0);
  assert(ivory19.ivorysql_version_num == 60000);
  assert(select_pg_generator_version(ivory19) == pg_generator_version::pg19);
  assert(std::string(pg_generator_version_name(
             select_pg_generator_version(ivory19))) == "pg19");

  server_version_info old;
  assert(parse_server_version("PostgreSQL 15.6 on x86_64-pc-linux-gnu", old));
  assert(old.version_num == 150006);
  assert(select_pg_generator_version(old) == pg_generator_version::pg16);

  server_version_info og_old;
  assert(parse_server_version(
      "PostgreSQL 9.2.4 (openGauss-1.0.0 build 1) on x86_64-pc-linux-gnu, "
      "compiled by gcc", og_old));
  assert(og_old.major == 9 && og_old.minor == 2 && og_old.patch == 4);
  assert(og_old.version_num == 90204);
  assert(og_old.has_opengauss());
  assert(og_old.opengauss_major == 1 && og_old.opengauss_minor == 0 &&
         og_old.opengauss_patch == 0);
  assert(og_old.opengauss_version_num == 10000);
  assert(og_old.valid());

  server_version_info og_new;
  assert(parse_server_version(
      "(openGauss 8.0.0-RC1 build 2) compiled at 2025-01-01 on "
      "x86_64-pc-linux-gnu, 64-bit", og_new));
  assert(og_new.has_opengauss());
  assert(og_new.opengauss_major == 8 && og_new.opengauss_minor == 0 &&
         og_new.opengauss_patch == 0);
  assert(og_new.opengauss_version_num == 80000);
  assert(og_new.valid());

  server_version_info og_fallback;
  assert(parse_opengauss_version("7.0.0", og_fallback));
  assert(og_fallback.has_opengauss() && og_fallback.opengauss_major == 7 &&
         og_fallback.opengauss_minor == 0);
  server_version_info og_fallback_named;
  assert(parse_opengauss_version("openGauss 7.0.1", og_fallback_named));
  assert(og_fallback_named.opengauss_major == 7 &&
         og_fallback_named.opengauss_minor == 0 &&
         og_fallback_named.opengauss_patch == 1);

  server_version_info invalid;
  assert(!parse_server_version("not a version string", invalid));
  assert(select_pg_generator_version(invalid) ==
         pg_generator_version::generic);
  assert(std::string(pg_generator_version_name(
             select_pg_generator_version(invalid))) == "pg");
}

} // namespace

int main()
{
  test_query_budget();
  test_sql_shape();
  test_family_scheduler();
  test_target_rotation();
  test_result_verify();
  test_server_version_selection();
  std::cout << "generation policy tests passed" << std::endl;
  return 0;
}