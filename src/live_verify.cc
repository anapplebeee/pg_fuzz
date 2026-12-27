/// @file
/// @brief Independent live result verification (post/pre-flight oracle).

#include "live_verify.hh"

#include "live_pretest.hh"
#include "query_depth.hh"

#include <algorithm>
#include <cstdlib>
#include <random>
#include <sstream>

#ifndef _WIN32
#include <unistd.h>
#endif

extern "C" {
#include <libpq-fe.h>
}

namespace live_verify {

namespace {

struct cell {
  bool is_null = true;
  std::string value;
  std::string text() const { return is_null ? "NULL" : value; }
};

using row = std::vector<cell>;
using rows = std::vector<row>;

struct connection {
  PGconn *conn = 0;
  explicit connection(const std::string &conninfo)
  {
    conn = PQconnectdb(conninfo.c_str());
  }
  ~connection()
  {
    if (conn)
      PQfinish(conn);
  }
  bool ok() const { return conn && PQstatus(conn) == CONNECTION_OK; }
  std::string error() const
  {
    return conn ? std::string(PQerrorMessage(conn)) : "no connection";
  }

  bool exec(const std::string &sql, std::string *err = 0,
            std::string *sqlstate = 0, rows *out = 0)
  {
    PGresult *res = PQexec(conn, sql.c_str());
    ExecStatusType st = PQresultStatus(res);
    bool success = (st == PGRES_COMMAND_OK || st == PGRES_TUPLES_OK);
    if (!success) {
      if (err) {
        const char *msg = PQresultErrorMessage(res);
        *err = (msg && *msg) ? msg : PQerrorMessage(conn);
      }
      if (sqlstate) {
        const char *state = PQresultErrorField(res, PG_DIAG_SQLSTATE);
        *sqlstate = state ? state : "";
      }
    } else if (out) {
      out->clear();
      int nrows = PQntuples(res);
      int ncols = PQnfields(res);
      for (int r = 0; r < nrows; ++r) {
        row one;
        for (int c = 0; c < ncols; ++c) {
          cell v;
          v.is_null = PQgetisnull(res, r, c) != 0;
          if (!v.is_null)
            v.value = PQgetvalue(res, r, c);
          one.push_back(v);
        }
        out->push_back(one);
      }
    }
    PQclear(res);
    return success;
  }

  bool scalar(const std::string &sql, cell &value, std::string &detail)
  {
    rows out;
    std::string err, state;
    if (!exec(sql, &err, &state, &out)) {
      detail = "SQL failed [" + state + "]: " + err + " :: " + sql;
      return false;
    }
    if (out.size() != 1 || out[0].size() != 1) {
      detail = "expected one row/column from: " + sql;
      return false;
    }
    value = out[0][0];
    return true;
  }
};

std::string hex(std::uint64_t value)
{
  std::ostringstream out;
  out << std::hex << (value & 0xffffffffULL);
  return out.str();
}

long long pid_component()
{
#ifdef _WIN32
  return 0;
#else
  return ::getpid();
#endif
}

void add_case(report &rep, const std::string &name, bool passed,
              const std::string &detail)
{
  case_result c;
  c.name = name;
  c.passed = passed;
  c.detail = detail;
  rep.cases.push_back(c);
}

std::string scalar_query(bool oracle, const std::string &expr)
{
  return "select " + expr + (oracle ? " from dual" : "");
}

bool expect_scalar(connection &db, const std::string &name,
                   const std::string &sql, const std::string &expected,
                   report &rep)
{
  cell got;
  std::string detail;
  if (!db.scalar(sql, got, detail)) {
    add_case(rep, name, false, detail);
    return false;
  }
  if (got.is_null || got.value != expected) {
    add_case(rep, name, false,
             "expected " + expected + ", got " + got.text() + " :: " + sql);
    return false;
  }
  add_case(rep, name, true, sql + " => " + got.text());
  return true;
}

bool expect_row(connection &db, const std::string &name,
                const std::string &sql,
                const std::vector<std::string> &expected, report &rep)
{
  rows out;
  std::string err, state;
  if (!db.exec(sql, &err, &state, &out)) {
    add_case(rep, name, false,
             "SQL failed [" + state + "]: " + err + " :: " + sql);
    return false;
  }
  if (out.size() != 1 || out[0].size() != expected.size()) {
    add_case(rep, name, false, "unexpected shape for: " + sql);
    return false;
  }
  std::ostringstream got_text, want_text;
  for (size_t i = 0; i < expected.size(); ++i) {
    if (i) {
      got_text << "|";
      want_text << "|";
    }
    got_text << out[0][i].text();
    want_text << expected[i];
    bool match = expected[i] == "NULL" ? out[0][i].is_null
                                       : (!out[0][i].is_null &&
                                          out[0][i].value == expected[i]);
    if (!match) {
      add_case(rep, name, false,
               "expected [" + want_text.str() + "], got [" +
               got_text.str() + "] :: " + sql);
      return false;
    }
  }
  add_case(rep, name, true, sql + " => " + got_text.str());
  return true;
}

void test_expression_cases(connection &db, std::uint64_t seed, bool oracle,
                           report &rep)
{
  std::mt19937_64 rng(seed ^ 0x9e3779b97f4a7c15ULL);
  long long a = 10 + static_cast<long long>(rng() % 90);
  long long b = 10 + static_cast<long long>(rng() % 90);
  std::string sa = std::to_string(a), sb = std::to_string(b);

  expect_scalar(db, "expr_arithmetic",
                scalar_query(oracle, "(" + sa + " + " + sb + ") * 2"),
                std::to_string((a + b) * 2), rep);
  expect_scalar(db, "expr_three_valued_case",
                scalar_query(oracle,
                    "case when " + sa + " > " + sb +
                    " then 1 when " + sa + " <= " + sb + " then 0 else 2 end"),
                a > b ? "1" : "0", rep);
  expect_scalar(db, "expr_null_comparison",
                scalar_query(oracle,
                    "case when nullif(" + sa + "," + sa + ") > " + sb +
                    " then 1 when nullif(" + sa + "," + sa + ") <= " + sb +
                    " then 0 else 2 end"),
                "2", rep);
  expect_scalar(db, "expr_null_propagation",
                scalar_query(oracle,
                    "case when (" + sa + " + cast(null as integer)) is null "
                    "then 1 else 0 end"),
                "1", rep);
  expect_scalar(db, "expr_coalesce_nullif",
                scalar_query(oracle,
                    "coalesce(nullif(" + sa + "," + sa + "), " + sb + ")"),
                sb, rep);
  std::string word = "sqlsmith_" + hex(seed);
  expect_scalar(db, "expr_string_length",
                scalar_query(oracle, "length('" + word + "')"),
                std::to_string(word.size()), rep);
}

void test_subquery_cases(connection &db, std::uint64_t seed, bool oracle,
                         report &rep)
{
  std::mt19937_64 rng(seed ^ 0xa5a5a5a55a5a5a5aULL);
  long long base = 10 + static_cast<long long>(rng() % 80);
  std::string sbase = std::to_string(base);
  int cap = std::max(1, std::min(query_depth::max(), 8));
  int depth = std::min(cap, 1 + static_cast<int>(rng() % 4));

  std::string query = scalar_query(oracle, sbase);
  for (int i = 0; i < depth; ++i)
    query = scalar_query(oracle, "(" + query + ")");
  expect_scalar(db, "subquery_scalar_depth_" + std::to_string(depth), query,
                sbase, rep);

  std::string inner = "select " + sbase + " v" +
                      (oracle ? " from dual" : "");
  std::string derived = "select v from (" + inner + ") q0";
  for (int i = 1; i < depth; ++i)
    derived = "select v from (" + derived + ") q" + std::to_string(i);
  expect_scalar(db, "subquery_from_depth_" + std::to_string(depth), derived,
                sbase, rep);
}

void test_table_lifecycle(connection &db, std::uint64_t seed, report &rep)
{
  std::mt19937_64 rng(seed ^ 0x123456789abcdef0ULL);
  long long a = 1 + static_cast<long long>(rng() % 1000);
  long long b = 1 + static_cast<long long>(rng() % 1000);
  long long c = 1 + static_cast<long long>(rng() % 1000);
  std::string table = "sqlsmith_vrf_" + hex(seed) + "_" +
                      std::to_string(pid_component());
  std::string err, state;
  db.exec("drop table if exists " + table + " cascade", &err, &state);
  if (!db.exec("create table " + table +
               " (id integer primary key, v integer not null)",
               &err, &state)) {
    add_case(rep, "table_dml_savepoint", false,
             "create table failed [" + state + "]: " + err);
    return;
  }
  auto run = [&](const std::string &sql) -> bool {
    std::string e, s;
    return db.exec(sql, &e, &s);
  };
  run("begin");
  run("insert into " + table + " (id, v) values (1, " + std::to_string(a) + ")");
  run("insert into " + table + " (id, v) values (2, " + std::to_string(b) + ")");
  run("savepoint sqlsmith_sp");
  run("insert into " + table + " (id, v) values (3, " + std::to_string(c) + ")");
  run("rollback to savepoint sqlsmith_sp");
  run("update " + table + " set v = v + 1 where id = 2");
  expect_row(db, "table_dml_savepoint",
             "select count(*), sum(v) from " + table,
             {"2", std::to_string(a + b + 1)}, rep);
  run("rollback");
  expect_row(db, "table_transaction_rollback",
             "select count(*), sum(v) from " + table, {"0", "NULL"}, rep);

  run("begin");
  run("insert into " + table + " (id, v) values (1, " + std::to_string(a) + ")");
  run("commit");
  expect_row(db, "table_commit_visible",
             "select count(*), sum(v) from " + table,
             {"1", std::to_string(a)}, rep);

  run("begin");
  run("delete from " + table + " where id = 1");
  run("rollback");
  expect_row(db, "table_delete_rollback",
             "select count(*), sum(v) from " + table,
             {"1", std::to_string(a)}, rep);

  std::string dup_err, dup_state;
  bool dup_failed = !db.exec(
      "insert into " + table + " (id, v) values (1, " + std::to_string(a) + ")",
      &dup_err, &dup_state);
  add_case(rep, "error_sqlstate_unique",
           dup_failed && dup_state == "23505",
           dup_failed ? "SQLSTATE " + dup_state
                      : "duplicate insert unexpectedly succeeded");
  db.exec("rollback", &err, &state);
  db.exec("drop table if exists " + table + " cascade", &err, &state);
}

void test_oracle_result_cases(connection &db, report &rep)
{
  expect_scalar(db, "oracle_result_nvl_edge",
                "select nvl(cast(null as integer), -2147483648) from dual",
                "-2147483648", rep);
  expect_scalar(db, "oracle_result_decode_null",
                "select decode(null, 0, 'a', 'z') from dual", "z", rep);
  expect_row(db, "oracle_result_add_months_month_end",
             "select to_char(add_months(date '2024-02-29', 1), 'YYYY-MM-DD'),"
             " to_char(add_months(date '2024-01-31', 1), 'YYYY-MM-DD')"
             " from dual",
             {"2024-03-31", "2024-02-29"}, rep);
  expect_row(db, "oracle_result_regexp",
             "select regexp_replace('abc123', '[0-9]', 'X'),"
             " regexp_count('abc123', '[0-9]'),"
             " regexp_substr('mail42', '[0-9]+'),"
             " regexp_instr('mail42', '[0-9]+') from dual",
             {"abcXXX", "3", "42", "5"}, rep);
  expect_scalar(db, "oracle_result_raw_utf8_length",
                "select length(utl_raw.cast_to_raw('中文测试')) from dual",
                "12", rep);
  expect_scalar(db, "oracle_result_url_escape_default",
                "select utl_url.escape('http://x y/z?a=b&c=d') from dual",
                "http://x%20y/z?a=b&c=d", rep);
  expect_scalar(db, "oracle_result_edit_distance_utf8",
                "select utl_match.edit_distance('中文测试', 'abc') from dual",
                "12", rep);
  expect_row(db, "oracle_result_byte_functions",
             "select instrb('中文abc', 'a'), substrb('中文abc', 7, 3)"
             " from dual",
             {"7", "abc"}, rep);
  expect_scalar(db, "oracle_result_yminterval",
                "select to_yminterval('1-2') from dual",
                "+000000001-02", rep);
  expect_scalar(db, "oracle_result_structured_selfcheck",
                "with q(x, y, s, g) as ("
                "select -2147483648, 7, 'alpha', 1 from dual union all "
                "select 2147483647, -42, 'beta', 2 from dual union all "
                "select 0, 7, 'alpha', 1 from dual), "
                "p as (select x, y, s, g from q where x >= 0) "
                "select case when (select count(*) from p) = 2 and "
                "(select min(x) from p) = 0 and "
                "(select listagg(s, ',') within group "
                "(order by s, x, y, g) from p) = 'alpha,beta' "
                "then 1 else 0 end from dual",
                "1", rep);
}

void test_error_semantics_case(connection &db, bool oracle, report &rep)
{
  std::string err, state;
  bool failed = !db.exec(scalar_query(oracle, "1 / 0"), &err, &state);
  add_case(rep, "error_sqlstate_division_zero",
           failed && state == "22012",
           failed ? "SQLSTATE " + state + ": " + err
                  : "division by zero unexpectedly succeeded");
}

void test_pre_test_calls(connection &db, const live_pretest::result *pretest,
                         bool oracle, report &rep)
{
  if (!pretest || !pretest->active || pretest->created.empty())
    return;

  bool saw_callable = false;
  for (const auto &obj : pretest->created) {
    if (obj.kind == "package") {
      saw_callable = true;
      std::string ident = obj.ident;
      if (obj.ddl.find("function f_int") != std::string::npos) {
        expect_scalar(db, "pre_test_package_function",
                      "select " + ident + ".f_int(42) from dual", "42", rep);
      } else if (obj.ddl.find("function f_num") != std::string::npos) {
        expect_scalar(db, "pre_test_package_function",
                      "select " + ident + ".f_num(42) from dual", "42", rep);
      } else if (obj.ddl.find("function f_txt") != std::string::npos) {
        expect_scalar(db, "pre_test_package_function",
                      "select " + ident + ".f_txt('ok') from dual", "ok", rep);
      }
      if (obj.ddl.find("procedure p_noarg") != std::string::npos) {
        std::string err, state;
        bool ok = db.exec("call " + ident + ".p_noarg()", &err, &state);
        add_case(rep, "pre_test_package_procedure", ok,
                 ok ? "call " + ident + ".p_noarg()"
                    : "call failed [" + state + "]: " + err);
      }
    } else if (obj.kind == "function") {
      saw_callable = true;
      expect_scalar(db, "pre_test_function",
                    "select " + obj.ident + "(42)" +
                        (oracle ? " from dual" : ""),
                    "42", rep);
    } else if (obj.kind == "procedure") {
      saw_callable = true;
      std::string err, state;
      bool ok = db.exec("call " + obj.ident + "(1)", &err, &state);
      add_case(rep, "pre_test_procedure", ok,
               ok ? "call " + obj.ident + "(1)"
                  : "call failed [" + state + "]: " + err);
    }
  }
  if (!saw_callable)
    add_case(rep, "pre_test_fixture", false,
             "pre_test active but no callable objects recorded");
}

} // namespace

long report::passed() const
{
  long n = 0;
  for (const auto &c : cases)
    if (c.passed)
      ++n;
  return n;
}

long report::failed() const
{
  return static_cast<long>(cases.size()) - passed();
}

report run(const std::string &conninfo, std::uint64_t seed, bool oracle_mode,
           const live_pretest::result *pretest)
{
  report rep;
  connection db(conninfo);
  if (!db.ok()) {
    add_case(rep, "connect", false, db.error());
    return rep;
  }
  add_case(rep, "connect", true, "connected");
  test_expression_cases(db, seed, oracle_mode, rep);
  test_subquery_cases(db, seed, oracle_mode, rep);
  test_table_lifecycle(db, seed, rep);
  test_error_semantics_case(db, oracle_mode, rep);
  if (oracle_mode)
    test_oracle_result_cases(db, rep);
  test_pre_test_calls(db, pretest, oracle_mode, rep);
  return rep;
}

} // namespace live_verify