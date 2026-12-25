/// @file
/// @brief Oracle Database 21c official-syntax additions.
///
/// These families are authored from Oracle SQL Language Reference categories
/// (set operators, recursive subquery factoring, hierarchical queries, grouping
/// extensions, analytic functions, row limiting, SQL/JSON, XMLTABLE, MODEL,
/// Oracle DDL and MERGE). They are named oracle_official_* and are emitted
/// only by the "oracle" generator. --skip-ivory-unsupported excludes them
/// from Oracle/IvorySQL comparative runs because IvorySQL does not implement
/// the corresponding syntax.

#include "grammar_ext.hh"

#include <memory>
#include <random>
#include <string>
#include <vector>

#include "prod.hh"
#include "random.hh"
#include "schema.hh"

using namespace std;

namespace {

int official_int(int lo, int hi)
{
  std::uniform_int_distribution<int> dist(lo, hi);
  return dist(smith::rng);
}

string official_pick(const vector<string> &choices)
{
  return choices[official_int(0, static_cast<int>(choices.size()) - 1)];
}

struct official_text_stmt : prod {
  string text;
  official_text_stmt(prod *p, struct scope *s, const string &sql) : prod(p) {
    scope = s;
    text = sql;
  }
  virtual void out(ostream &out) { out << text; }
};

string official_set_operators()
{
  int a = official_int(-99, 99);
  int b = official_int(-99, 99);
  switch (official_int(0, 6)) {
  case 0:
    return "select " + to_string(a) + " x from dual union select " +
           to_string(b) + " from dual order by 1";
  case 1:
    return "select " + to_string(a) + " x from dual union all select " +
           to_string(b) + " from dual order by 1";
  case 2:
    return "select " + to_string(a) + " x from dual intersect select " +
           to_string(a) + " from dual";
  case 3:
    return "select " + to_string(a) + " x from dual intersect all select " +
           to_string(a) + " from dual";
  case 4:
    return "select " + to_string(a) + " x from dual except select " +
           to_string(b) + " from dual order by 1";
  case 5:
    return "select " + to_string(a) + " x from dual minus select " +
           to_string(b) + " from dual order by 1";
  default:
    return "select " + to_string(a) + " x from dual except all select " +
           to_string(b) + " from dual order by 1";
  }
}

string official_cte_recursive()
{
  int n = official_int(2, 5);
  switch (official_int(0, 3)) {
  case 0:
    return "with q(x) as (select " + to_string(n) +
           " from dual) select x from q";
  case 1:
    return "with q(x) as (select " + to_string(n) +
           " from dual union all select x + 1 from q where x < " +
           to_string(n + 2) + ") select x from q order by x";
  case 2:
    return "with t(n) as (select 1 from dual union all "
           "select n + 1 from t where n < " + to_string(n) +
           ") search depth first by n set ord select n, ord from t";
  default:
    return "with t(n) as (select 1 from dual union all "
           "select n + 1 from t where n < " + to_string(n) +
           ") cycle n set cyc to 'Y' default 'N' select n, cyc from t";
  }
}

string official_hierarchical()
{
  int n = official_int(2, 4);
  switch (official_int(0, 3)) {
  case 0:
    return "select level, dummy from dual start with 1 = 1 "
           "connect by level <= " + to_string(n);
  case 1:
    return "select level, connect_by_root dummy, "
           "connect_by_isleaf from dual start with 1 = 1 "
           "connect by level <= " + to_string(n);
  case 2:
    return "select level, sys_connect_by_path(dummy, '/') from dual "
           "start with 1 = 1 connect by nocycle level <= " + to_string(n);
  default:
    return "select level, dummy from dual start with 1 = 1 "
           "connect by level <= " + to_string(n) +
           " order siblings by dummy desc";
  }
}

string official_grouping_sets()
{
  int a = official_int(1, 9);
  switch (official_int(0, 3)) {
  case 0:
    return "select x, y, sum(z) from (select 1 x, 2 y, " +
           to_string(a) + " z from dual union all select 1, 2, " +
           to_string(a + 1) + " from dual) group by rollup(x, y)";
  case 1:
    return "select x, y, sum(z) from (select 1 x, 2 y, " +
           to_string(a) + " z from dual union all select 1, 3, " +
           to_string(a + 1) + " from dual) group by cube(x, y)";
  case 2:
    return "select x, y, sum(z) from (select 1 x, 2 y, " +
           to_string(a) + " z from dual union all select 1, 3, " +
           to_string(a + 1) + " from dual) group by grouping sets "
           "((x), (y), ())";
  default:
    return "select x, y, grouping(x), grouping_id(x, y), sum(z) from "
           "(select 1 x, 2 y, " + to_string(a) + " z from dual) "
           "group by rollup(x, y)";
  }
}

string official_analytic_functions()
{
  int a = official_int(1, 20);
  int b = official_int(21, 40);
  switch (official_int(0, 2)) {
  case 0:
    return "select x, row_number() over (order by x) rn, "
           "rank() over (order by g) rk, dense_rank() over (order by g) dr, "
           "ntile(2) over (order by x) nt from (select " + to_string(a) +
           " x, 1 g from dual union all select " + to_string(b) +
           " x, 1 g from dual union all select " + to_string(a + 1) +
           " x, 2 g from dual) q order by x";
  case 1:
    return "select x, lag(x) over (order by x) lg, "
           "lead(x) over (order by x) ld, "
           "first_value(x) over (order by x) fv, "
           "last_value(x) over (order by x rows between unbounded preceding "
           "and unbounded following) lv from (select " + to_string(a) +
           " x from dual union all select " + to_string(b) +
           " from dual) q order by x";
  default:
    return "select x, sum(x) over (order by x rows between unbounded "
           "preceding and current row) running_sum, "
           "ratio_to_report(x) over () rtr from (select " + to_string(a) +
           " x from dual union all select " + to_string(b) +
           " from dual) q order by x";
  }
}

string official_fetch_offset()
{
  int a = official_int(1, 9);
  int b = official_int(10, 19);
  switch (official_int(0, 4)) {
  case 0:
    return "select x from (select " + to_string(a) +
           " x from dual union all select " + to_string(b) +
           " from dual) order by x offset 0 rows fetch next 1 rows only";
  case 1:
    return "select x from (select " + to_string(a) +
           " x from dual union all select " + to_string(b) +
           " from dual) order by x offset 1 rows fetch next 1 rows only";
  case 2:
    return "select x from (select " + to_string(a) +
           " x from dual union all select " + to_string(b) +
           " from dual) order by x fetch first 1 rows only";
  case 3:
    return "select x from (select " + to_string(a) +
           " x from dual union all select " + to_string(a) +
           " from dual union all select " + to_string(b) +
           " from dual) order by x fetch first 2 rows with ties";
  default:
    return "select dummy from dual for update";
  }
}

string official_json_functions()
{
  int a = official_int(1, 99);
  string tok = "j" + to_string(a);
  switch (official_int(0, 4)) {
  case 0:
    return "select json_object('a' value " + to_string(a) +
           ", 'b' value '" + tok + "') from dual";
  case 1:
    return "select json_array(" + to_string(a) + ", 2, '" + tok +
           "') from dual";
  case 2:
    return "select json_value(json_object('a' value " + to_string(a) +
           "), '$.a') from dual";
  case 3:
    return "select json_query(json_object('a' value json_array(" +
           to_string(a) + ", 2)), '$.a') from dual";
  default:
    return "select * from json_table('{\"a\":" + to_string(a) +
           ",\"b\":[1,2]}', '$' columns a number path '$.a', "
           "b varchar2(20) format json path '$.b')";
  }
}

string official_xmltable()
{
  int a = official_int(1, 99);
  string xml = "<root><item>" + to_string(a) +
               "</item><item>" + to_string(a + 1) +
               "</item></root>";
  switch (official_int(0, 1)) {
  case 0:
    return "select * from xmltable('/root/item' passing xmltype('" + xml +
           "') columns val number path '.')";
  default:
    return "select xmlquery('/root/item/text()' passing xmltype('" + xml +
           "') returning content) from dual";
  }
}

string official_model_clause()
{
  int a = official_int(1, 99);
  switch (official_int(0, 1)) {
  case 0:
    return "select x from dual model dimension by (1 d) "
           "measures (cast(1 as number) x) rules (x[1] = " +
           to_string(a) + ")";
  default:
    return "select x from dual model dimension by (1 d) "
           "measures (dummy x) rules (x[1] = 'X')";
  }
}

string official_create_table(scope *s)
{
  string name = s->stmt_uid("sqlsmith_ora_tbl");
  int a = official_int(1, 99);
  switch (official_int(0, 2)) {
  case 0:
    return "create table " + name +
           "(id number primary key, name varchar2(30) default 'x', "
           "created timestamp default systimestamp, "
           "constraint chk_" + name + " check (id >= 0))";
  case 1:
    return "create table " + name + " as select " + to_string(a) +
           " id, 'x' name from dual";
  default:
    return "create global temporary table " + name +
           "(id number, name varchar2(30)) on commit preserve rows";
  }
}

string official_create_view(scope *s)
{
  string name = s->stmt_uid("sqlsmith_ora_vw");
  int a = official_int(1, 99);
  switch (official_int(0, 2)) {
  case 0:
    return "create or replace view " + name + " as select " +
           to_string(a) + " x from dual";
  case 1:
    return "create or replace view " + name +
           " (x) as select " + to_string(a) + " from dual with read only";
  default:
    return "create or replace force view " + name +
           " as select " + to_string(a) + " x from dual";
  }
}

string official_create_sequence(scope *s)
{
  string name = s->stmt_uid("sqlsmith_ora_seq");
  int a = official_int(1, 50);
  return "create sequence " + name + " start with " + to_string(a) +
         " increment by 1 cache 2";
}

string official_datatypes()
{
  int n = official_int(1, 99);
  return "declare n1 number := " + to_string(n) +
         "; n2 number(10,2) := 1.25; bf binary_float := 1.5f; "
         "bd binary_double := 2.5d; d date := date '2024-01-31'; "
         "ts timestamp := timestamp '2024-01-31 12:34:56.789'; "
         "tstz timestamp with time zone := "
         "timestamp '2024-01-31 12:34:56.789 +08:00'; "
         "tsltz timestamp with local time zone := "
         "timestamp '2024-01-31 12:34:56.789'; "
         "iym interval year to month := interval '1' year; "
         "ids interval day to second := interval '1 02:03:04' day to second; "
         "c char(5) := 'a'; v varchar2(20) := 'abc'; "
         "nc nchar(5) := 'a'; nv nvarchar2(20) := 'abc'; "
         "r raw(4) := hextoraw('0102'); lr long raw; "
         "cl clob; bl blob; rid rowid; urid urowid; xt xmltype; "
         "flag boolean := true; pi pls_integer := 1; si simple_integer := 2; "
         "intv integer := 3; begin null; end;";
}

string official_merge_dml(scope *s)
{
  string t = s->stmt_uid("sqlsmith_ora_mrg");
  string u = s->stmt_uid("sqlsmith_ora_src");
  int a = official_int(1, 99);
  string create_t = "create table " + t +
      "(id number primary key, v varchar2(10))";
  string create_u = "create table " + u +
      "(id number, v varchar2(10))";
  string insert_u = "insert into " + u + " values (" + to_string(a) +
      ", ''new'')";
  string merge = "merge into " + t + " d using " + u +
      " s on (d.id = s.id) when matched then update set d.v = s.v "
      "when not matched then insert (d.id, d.v) values (s.id, s.v)";
  string drop_t = "drop table " + t;
  string drop_u = "drop table " + u;
  return "begin execute immediate '" + create_t + "'; execute immediate '" +
      create_u + "'; execute immediate '" + insert_u + "'; execute immediate '" +
      merge + "'; execute immediate '" + drop_t + "'; execute immediate '" +
      drop_u + "'; exception when others then begin execute immediate '" +
      drop_u + "'; exception when others then null; end; begin execute "
      "immediate '" + drop_t + "'; exception when others then null; end; end;";
}

} // namespace

vector<statement_family> oracle_official_statement_families()
{
  vector<statement_family> families = oracle_statement_families();
  vector<statement_family> extra = {
    { "oracle_official_set_operators", "SelectStmt",
      "Oracle UNION/INTERSECT/EXCEPT/MINUS set operators",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_set_operators());
      } },
    { "oracle_official_cte_recursive", "SelectStmt",
      "Oracle WITH, recursive subquery factoring, SEARCH/CYCLE clauses",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_cte_recursive());
      } },
    { "oracle_official_hierarchical", "SelectStmt",
      "Oracle hierarchical START WITH/CONNECT BY/NOCYCLE/ORDER SIBLINGS BY",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_hierarchical());
      } },
    { "oracle_official_grouping_sets", "SelectStmt",
      "Oracle ROLLUP/CUBE/GROUPING SETS/GROUPING/GROUPING_ID",
      3, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_grouping_sets());
      } },
    { "oracle_official_analytic_functions", "SelectStmt",
      "Oracle analytic/window functions and RATIO_TO_REPORT",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_analytic_functions());
      } },
    { "oracle_official_fetch_offset", "SelectStmt",
      "Oracle OFFSET/FETCH FIRST/NEXT/WITH TIES/For Update",
      3, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_fetch_offset());
      } },
    { "oracle_official_json_functions", "SelectStmt",
      "Oracle SQL/JSON JSON_OBJECT/JSON_ARRAY/JSON_VALUE/JSON_QUERY/JSON_TABLE",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_json_functions());
      } },
    { "oracle_official_xmltable", "SelectStmt",
      "Oracle XMLTABLE/XMLQUERY with XMLTYPE",
      3, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_xmltable());
      } },
    { "oracle_official_model_clause", "SelectStmt",
      "Oracle MODEL clause with DIMENSION BY/MEASURES/RULES",
      2, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_model_clause());
      } },
    { "oracle_official_create_table", "CreateStmt",
      "Oracle CREATE TABLE with NUMBER/VARCHAR2/TIMESTAMP/constraints, CTAS and GTT",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_create_table(s));
      } },
    { "oracle_official_create_view", "ViewStmt",
      "Oracle CREATE [OR REPLACE] [FORCE] VIEW with READ ONLY",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_create_view(s));
      } },
    { "oracle_official_create_sequence", "CreateSeqStmt",
      "Oracle CREATE SEQUENCE START WITH/INCREMENT BY/CACHE",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_create_sequence(s));
      } },
    { "oracle_official_datatypes", "DoStmt",
      "Oracle PL/SQL declarations for Oracle-only types (NVARCHAR2/PLS_INTEGER/"
      "SIMPLE_INTEGER/ROWID/UROWID/XMLTYPE/INTERVAL/BFILE-free types)",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_datatypes());
      } },
    { "oracle_official_merge_dml", "DoStmt",
      "Oracle MERGE INTO ... USING ... WHEN MATCHED/NOT MATCHED",
      2, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_merge_dml(s));
      } }
  };
  families.insert(families.end(), extra.begin(), extra.end());
  return families;
}