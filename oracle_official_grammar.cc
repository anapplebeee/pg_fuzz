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

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "prod.hh"
#include "random.hh"
#include "schema.hh"

using namespace std;

namespace {

long long official_int64(long long lo, long long hi)
{
  std::uniform_int_distribution<long long> dist(lo, hi);
  return dist(smith::rng);
}

int official_int(int lo, int hi)
{
  return static_cast<int>(official_int64(lo, hi));
}

string official_pick(const vector<string> &choices)
{
  return choices[static_cast<size_t>(official_int(0, static_cast<int>(choices.size()) - 1))];
}

bool official_chance(int num, int den)
{
  return official_int(1, den) <= num;
}

string official_sql_string(const string &s)
{
  string out = "'";
  for (char c : s) {
    if (c == '\'')
      out += "''";
    else if (c == '\n')
      out += ' ';
    else
      out += c;
  }
  out += "'";
  return out;
}

string official_text(int maxlen)
{
  static const char chars[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-.:/";
  int n = official_int(1, std::max(1, maxlen));
  string out;
  out.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i)
    out += chars[official_int(0, static_cast<int>(sizeof(chars) - 2))];
  return out;
}

string official_bounded_text(int maxlen)
{
  static const char chars[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
  int n = official_int(1, std::max(1, maxlen));
  string out;
  out.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i)
    out += chars[official_int(0, static_cast<int>(sizeof(chars) - 2))];
  return out;
}

long long official_number()
{
  switch (official_int(0, 9)) {
  case 0: return 0;
  case 1: return 1;
  case 2: return -1;
  case 3: return static_cast<long long>(std::numeric_limits<int>::max());
  case 4: return static_cast<long long>(std::numeric_limits<int>::min());
  case 5: return official_int64(-999, 999);
  case 6: return official_int64(-1000000000LL, 1000000000LL);
  case 7: return official_int64(-1000000000000LL, 1000000000000LL);
  default: return official_int64(-100000, 100000);
  }
}

string official_num_literal()
{
  long long v = official_number();
  if (official_chance(1, 4)) {
    int scale = official_int(1, 3);
    long long frac = official_int64(0, 999);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%lld.%03lld", v, frac);
    string s = buf;
    while (static_cast<int>(s.size()) > 0 && scale >= 0 && s.back() == '0') {
      s.pop_back();
    }
    if (s.back() == '.')
      s.pop_back();
    return s;
  }
  return to_string(v);
}

struct official_row {
  long long x = 0;
  long long y = 0;
  long long z = 0;
  long long g = 1;
  string s;
};

vector<official_row> official_rows(int n)
{
  vector<official_row> rows;
  rows.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) {
    official_row r;
    if (i > 0 && official_chance(1, 5))
      r = rows[static_cast<size_t>(official_int(0, static_cast<int>(rows.size()) - 1))];
    else {
      r.x = official_number();
      if (official_chance(1, 4))
        r.x = official_int64(-20, 20);
      r.y = official_int64(-1000, 1000);
      r.z = official_int64(-1000, 1000);
      r.g = official_int64(1, official_int(1, 4));
      r.s = official_text(16);
    }
    rows.push_back(r);
  }
  return rows;
}

string official_rows_sql(const vector<official_row> &rows, bool with_y = true,
                         bool with_z = false)
{
  ostringstream out;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      out << " union all ";
    out << "select " << rows[i].x << " x, " << rows[i].y << " y";
    if (with_z)
      out << ", " << rows[i].z << " z";
    out << ", " << rows[i].g << " g, " << official_sql_string(rows[i].s)
        << " s from dual";
  }
  (void)with_y;
  return out.str();
}

struct official_text_stmt : prod {
  string text;
  bool checked = false;
  official_text_stmt(prod *p, struct scope *s, const string &sql,
                     bool result_checked = false)
      : prod(p) {
    scope = s;
    text = sql;
    checked = result_checked;
  }
  bool result_checked() const override { return checked; }
  virtual void out(ostream &out) { out << text; }
};

string official_set_operators()
{
  int m = official_int(2, 4);
  int k = official_int(2, 4);
  vector<official_row> a = official_rows(m);
  vector<official_row> b = official_rows(k);
  if (official_chance(1, 2))
    b[0] = a[static_cast<size_t>(official_int(0, m - 1))];
  if (official_chance(1, 4) && m >= 2)
    a[static_cast<size_t>(m - 1)] = a[0];
  string qa =
      "select x, s from (" + official_rows_sql(a) + ") qa";
  string qb =
      "select x, s from (" + official_rows_sql(b) + ") qb";
  static const char *ops[] = {"union", "union all", "intersect",
                              "intersect all", "except", "except all",
                              "minus"};
  string op = ops[official_int(0, 6)];
  string order = official_chance(1, 2) ? " order by 1, 2" : "";
  return qa + " " + op + " " + qb + order;
}

string official_cte_recursive()
{
  long long base = official_int64(-1000, 1000);
  long long step = official_int64(1, 4);
  int n = official_int(3, 9);
  long long bound = base + step * n;
  switch (official_int(0, 4)) {
  case 0:
    return "with q(a, b) as (select " + to_string(base) + " a, " +
           official_sql_string(official_text(10)) +
           " b from dual) select a, b from q where a <> " +
           to_string(bound) + " order by a";
  case 1:
    return "with q(a) as (select " + to_string(base) +
           " from dual union all select a + " + to_string(step) +
           " from q where a < " + to_string(bound) +
           ") select a from q order by a";
  case 2:
    return "with t(a) as (select " + to_string(base) +
           " from dual union all select a + " + to_string(step) +
           " from t where a < " + to_string(bound) +
           ") search depth first by a set ord select a, ord from t order by ord";
  case 3:
    return "with t(a) as (select " + to_string(base) +
           " from dual union all select a + " + to_string(step) +
           " from t where a < " + to_string(bound) +
           ") search breadth first by a set ord select a, ord from t order by ord";
  default:
    return "with t(a) as (select " + to_string(base) +
           " from dual union all select a + " + to_string(step) +
           " from t where a < " + to_string(bound) +
           ") cycle a set cyc to 'Y' default 'N' select a, cyc from t order by a";
  }
}

string official_hierarchical()
{
  int n = official_int(2, 8);
  vector<string> exprs = {
      "level lv", "connect_by_root dummy rt", "connect_by_isleaf lf",
      "sys_connect_by_path(dummy, " +
          official_sql_string(official_pick({"/", ":", "-", "|"})) + ") path",
      "level lv, connect_by_root dummy rt",
      "sys_connect_by_path(to_char(level), " +
          official_sql_string(official_pick({"/", ".", "->"})) + ") path"};
  vector<string> tails;
  tails.push_back("start with 1 = 1 connect by level <= " + to_string(n));
  tails.push_back("start with 1 = 1 connect by nocycle level <= " +
                  to_string(n));
  tails.push_back("start with 1 = 1 connect by prior sys_guid() is not null and level <= " +
                  to_string(n));
  if (official_chance(1, 2))
    tails.push_back("start with 1 = 1 connect by level <= " + to_string(n) +
                    " order siblings by dummy desc");
  else
    tails.push_back("start with 1 = 1 connect by level <= " + to_string(n) +
                    " order siblings by dummy");
  return "select " + official_pick(exprs) + " from dual " +
         official_pick(tails);
}

string official_grouping_sets()
{
  int n = official_int(3, 7);
  vector<official_row> rows = official_rows(n);
  for (auto &r : rows) {
    r.x = official_int64(-10, 10);
    r.y = official_int64(-5, 5);
    r.z = official_int64(-1000, 1000);
  }
  string src = official_rows_sql(rows, true, true);
  string base = "select x, y, z from (" + src + ") ";
  string cols = official_pick({"x, y", "x, y, z", "y, x"});
  switch (official_int(0, 4)) {
  case 0:
    return "select x, y, sum(z), count(*) from (" + src +
           ") group by rollup(" + cols + ") order by 1, 2";
  case 1:
    return "select x, y, sum(z), count(*) from (" + src +
           ") group by cube(" + cols + ") order by 1, 2";
  case 2:
    return "select x, y, grouping(x), grouping(y), sum(z) from (" + src +
           ") group by grouping sets ((x), (y), ()) order by 1, 2";
  case 3:
    return "select x, y, grouping(x), grouping_id(x, y), sum(z) from (" +
           src + ") group by rollup(x, y) order by 1, 2";
  default:
    return "select x, y, grouping_id(x, y), sum(z), count(z) from (" + src +
           ") group by grouping sets ((x, y), (x), (y), ()) order by 1, 2";
  }
}

string official_analytic_functions()
{
  int n = official_int(4, 8);
  vector<official_row> rows = official_rows(n);
  for (auto &r : rows) {
    r.x = official_int64(-100, 100000);
    r.g = official_int64(1, official_int(1, 3));
  }
  string src = "(" + official_rows_sql(rows) + ")";
  int nt = official_int(2, 5);
  int off = official_int(1, 3);
  long long def = official_int64(-1000, 1000);
  vector<string> exprs = {
      "row_number() over (partition by g order by x) rn",
      "rank() over (partition by g order by x) rk",
      "dense_rank() over (order by g, x) dr",
      "ntile(" + to_string(nt) + ") over (order by x, s) nt",
      "lag(x, " + to_string(off) + ", " + to_string(def) +
          ") over (partition by g order by x, s) lg",
      "lead(x, " + to_string(off) + ") over (order by x, s) ld",
      "first_value(x) over (partition by g order by x, s) fv",
      "last_value(x) over (partition by g order by x, s rows between "
      "unbounded preceding and unbounded following) lv",
      "sum(x) over (partition by g order by x, s rows between unbounded "
      "preceding and current row) run_sum",
      "avg(x) over (partition by g) avg_g",
      "count(*) over (partition by g) cnt_g",
      "ratio_to_report(x) over (partition by g) rtr",
      "min(x) over (order by x, s rows between 1 preceding and 1 following) mn",
      "max(x) over (order by x, s range between unbounded preceding and "
      "current row) mx"};
  int picks = official_int(2, 4);
  vector<string> chosen;
  for (int i = 0; i < picks; ++i)
    chosen.push_back(official_pick(exprs));
  ostringstream sel;
  sel << "select x, y, g, s";
  for (size_t i = 0; i < chosen.size(); ++i)
    sel << ", " << chosen[i];
  sel << " from " << src << " order by x, y, g, s";
  return sel.str();
}

string official_fetch_offset()
{
  int n = official_int(3, 8);
  vector<official_row> rows = official_rows(n);
  for (auto &r : rows) {
    if (official_chance(1, 2))
      r.x = official_int64(-5, 5);
    else
      r.x = official_number();
    r.y = official_int64(-100, 100);
  }
  string src = "(" + official_rows_sql(rows) + ")";
  int off = official_int(0, n - 1);
  int cnt = official_int(1, 3);
  string fetch_word = cnt == 1 ? "row" : "rows";
  switch (official_int(0, 5)) {
  case 0:
    return "select x, s from " + src + " order by x, s offset " +
           to_string(off) + " rows fetch next " + to_string(cnt) + " " +
           fetch_word + " only";
  case 1:
    return "select x, s from " + src + " order by x, s fetch first " +
           to_string(cnt) + " " + fetch_word + " only";
  case 2:
    return "select x, s from " + src + " order by x, s offset " +
           to_string(off) + " row fetch next " + to_string(cnt) + " " +
           fetch_word + " with ties";
  case 3:
    return "select x, s from " + src + " order by x, s fetch first " +
           to_string(official_int(10, 80)) +
           " percent rows only";
  case 4:
    return "select x, s from " + src + " order by x, s offset " +
           to_string(off) + " rows fetch next " + to_string(cnt) +
           " percent rows with ties";
  default:
    return "select dummy from dual for update";
  }
}

string official_json_functions()
{
  long long a = official_number();
  string tok = official_text(12);
  string key = official_text(8);
  switch (official_int(0, 5)) {
  case 0:
    return "select json_object(" + official_sql_string(key) + " value " +
           to_string(a) + ", 'b' value " + official_sql_string(tok) +
           ") from dual";
  case 1: {
    string arr = "json_array(" + to_string(a) + ", " +
                 official_sql_string(tok) + ", " +
                 to_string(official_int64(-100, 100)) + ")";
    return "select " + arr + " from dual";
  }
  case 2:
    return "select json_value(json_object('a' value " + to_string(a) +
           "), '$.a') from dual";
  case 3:
    return "select json_query(json_object('a' value json_array(" +
           to_string(a) + ", " + official_sql_string(tok) +
           ")), '$.a') from dual";
  case 4:
    return "select * from json_table(" +
           official_sql_string("{\"a\":" + to_string(a) + ",\"b\":[" +
                               to_string(a) + "," +
                               to_string(a + official_int(1, 9)) + "]}") +
           ", '$' columns a number path '$.a', b varchar2(30) format json "
           "path '$.b')";
  default:
    return "select json_value(" +
           official_sql_string("{\"k\":\"" + tok + "\",\"n\":" +
                               to_string(a) + "}") +
           ", '$.k') from dual";
  }
}

string official_xmltable()
{
  int n = official_int(2, 4);
  ostringstream xml;
  xml << "<root>";
  for (int i = 0; i < n; ++i) {
    xml << "<item id=\"" << official_int(1, 999) << "\">"
        << official_int(-1000, 100000) << "</item>";
  }
  xml << "</root>";
  string xlit = official_sql_string(xml.str());
  switch (official_int(0, 2)) {
  case 0:
    return "select * from xmltable('/root/item' passing xmltype(" + xlit +
           ") columns val number path '.', attr varchar2(20) path '@id')";
  case 1:
    return "select xmlquery('/root/item/text()' passing xmltype(" + xlit +
           ") returning content) from dual";
  default:
    return "select * from xmltable('/root/item[@id]' passing xmltype(" +
           xlit + ") columns id number path '@id', val varchar2(30) path '.')";
  }
}

string official_model_clause()
{
  long long a = official_int64(-1000, 1000);
  long long b = official_int64(-1000, 1000);
  switch (official_int(0, 2)) {
  case 0:
    return "select x from dual model dimension by (1 d) "
           "measures (cast(0 as number) x) rules (x[1] = " +
           to_string(a) + ")";
  case 1:
    return "select x, y from dual model dimension by (1 d) "
           "measures (cast(0 as number) x, cast(0 as number) y) "
           "rules (x[1] = " + to_string(a) + ", y[1] = " + to_string(a) +
           " + " + to_string(b) + ")";
  default:
    return "select x from dual model dimension by (1 d) "
           "measures (cast(0 as number) x) rules (x[1] = " +
           to_string(a) + " * " + to_string(b) + " + " +
           to_string(official_int64(-100, 100)) + ")";
  }
}

string official_unique_name(scope *s, const char *prefix)
{
  // stmt_uid restarts at 0 for every sqlsmith process; append a random suffix
  // so repeated runs and differential probes do not collide with objects that
  // earlier DDL statements left in the schema.
  return s->stmt_uid(prefix) + "_" + to_string(official_int(100000, 999999));
}

string official_create_table(scope *s)
{
  string name = official_unique_name(s, "sqlsmith_ora_tbl");
  long long a = official_number();
  string col = "c" + to_string(official_int(0, 999));
  switch (official_int(0, 4)) {
  case 0:
    return "create table " + name + "(id number primary key, " + col +
           " varchar2(" + to_string(official_int(5, 100)) +
           ") default " + official_sql_string(official_text(12)) +
           ", created timestamp default systimestamp, constraint chk_" + name +
           " check (id >= " + to_string(official_int(-100, 0)) + "))";
  case 1: {
    int n = official_int(2, 4);
    vector<official_row> rows = official_rows(n);
    return "create table " + name + " as select x id, " +
           official_sql_string(official_text(10)) + " name, s val from (" +
           official_rows_sql(rows) + ")";
  }
  case 2:
    return "create global temporary table " + name + "(id number, " + col +
           " varchar2(" + to_string(official_int(5, 80)) + ")) on commit " +
           official_pick({"preserve rows", "delete rows"});
  case 3: {
    int prec = official_int(5, 19);
    int scale = official_int(0, std::min(4, prec - 2));
    long long max_int = 1;
    for (int i = 0; i < prec - scale && max_int <= 9999; ++i)
      max_int *= 10;
    long long lim = std::min(9999LL, max_int - 1);
    long long lo = official_int64(-lim, 0);
    long long hi = official_int64(0, lim);
    long long def = official_int64(lo, hi);
    return "create table " + name + "(id number(" +
           to_string(official_int(5, 19)) + ") primary key, " + col +
           " number(" + to_string(prec) + ", " + to_string(scale) +
           ") default " + to_string(def) + " check (" + col + " between " +
           to_string(lo) + " and " + to_string(hi) +
           "), amt number, created date default date '2024-01-01')";
  }
  default:
    return "create table " + name + "(id number, " + col +
           " varchar2(" + to_string(official_int(5, 80)) +
           ") unique, amt number default " + to_string(a) +
           ", constraint pk_" + name + " primary key (id))";
  }
}

string official_create_view(scope *s)
{
  string name = official_unique_name(s, "sqlsmith_ora_vw");
  int n = official_int(2, 4);
  vector<official_row> rows = official_rows(n);
  string q = "select x, s from (" + official_rows_sql(rows) + ") order by x";
  string force = official_pick({"", "force ", "noforce "});
  string replace = official_pick({"create ", "create or replace "});
  switch (official_int(0, 3)) {
  case 0:
    return replace + force + "view " + name + " as " + q;
  case 1:
    return replace + force + "view " + name + "(vx, vs) as " + q +
           " with read only";
  case 2:
    return replace + "view " + name + " as select x, s from (" +
           official_rows_sql(rows) + ") where x > " +
           to_string(official_int64(-100, 100)) + " with check option";
  default:
    return replace + "force view " + name + " as select " +
           to_string(official_number()) + " x from dual";
  }
}

string official_create_sequence(scope *s)
{
  string name = official_unique_name(s, "sqlsmith_ora_seq");
  long long start = official_int64(1, 200);
  long long inc = official_int64(1, 10);
  long long maxv = start + official_int64(1000, 1000000);
  long long minv = official_int64(-1000, 0);
  long long cache = official_int64(2, 20);
  if (official_chance(1, 5))
    inc = -inc;
  if (inc < 0 && start > 1000)
    start = 200;
  string opts = " start with " + to_string(start) + " increment by " +
                to_string(inc) + " minvalue " + to_string(minv) +
                " maxvalue " + to_string(maxv);
  if (official_chance(1, 2))
    opts += " cycle";
  else
    opts += " nocycle";
  if (official_chance(1, 4))
    opts += " nocache";
  else
    opts += " cache " + to_string(cache);
  if (official_chance(1, 3))
    opts += " order";
  return "create sequence " + name + opts;
}

string official_datatypes()
{
  long long n1 = official_number();
  long long whole = official_int64(-99999, 99999);
  int cents = official_int(0, 99);
  string n2 = to_string(whole) + (whole < 0 ? "" : "") + "." +
              (cents < 10 ? "0" : "") + to_string(cents);
  int yy = official_int(1900, 2099);
  int mo = official_int(1, 12);
  int dd = official_int(1, 28);
  char datebuf[32];
  std::snprintf(datebuf, sizeof(datebuf), "%04d-%02d-%02d", yy, mo, dd);
  string date = datebuf;
  int hh = official_int(0, 23), mi = official_int(0, 59),
      ss = official_int(0, 59);
  ostringstream tsbuf;
  tsbuf << date << " " << (hh < 10 ? "0" : "") << hh << ":"
        << (mi < 10 ? "0" : "") << mi << ":" << (ss < 10 ? "0" : "") << ss
        << ".123";
  string ts = tsbuf.str();
  string tz = "timestamp '" + ts + " +0" + to_string(official_int(0, 9)) +
              ":00'";
  string ym = to_string(official_int(1, 9)) + "-" + to_string(official_int(0, 11));
  string ds = to_string(official_int(1, 9)) + " " +
              (hh < 10 ? "0" : "") + to_string(hh) + ":" +
              (mi < 10 ? "0" : "") + to_string(mi) + ":" +
              (ss < 10 ? "0" : "") + to_string(ss);
  string txt = official_text(12);
  string ctxt = official_bounded_text(5);
  string ntxt = official_bounded_text(5);
  string rawhex = "A1B2";
  long long pi = official_int64(-2000000000LL, 2000000000LL);
  long long si = official_int64(0, 2000000000LL);
  long long iv = official_int64(-1000000, 1000000);
  ostringstream out;
  out << "declare n1 number := " << n1 << "; n2 number(10,2) := " << n2
      << "; bf binary_float := cast(1.5 as binary_float); "
      << "bd binary_double := cast(2.5 as binary_double); "
      << "d date := date '" << date << "'; ts timestamp := timestamp '"
      << ts << "'; tstz timestamp with time zone := " << tz << "; "
      << "tsltz timestamp with local time zone := timestamp '" << ts << "'; "
      << "iym interval year to month := interval '" << ym
      << "' year to month; ids interval day to second := interval '" << ds
      << "' day to second; c char(5) := " << official_sql_string(ctxt)
      << "; v varchar2(20) := " << official_sql_string(txt) << "; "
      << "nc nchar(5) := " << official_sql_string(ntxt)
      << "; nv nvarchar2(20) := " << official_sql_string(ntxt) << "; "
      << "r raw(4) := hextoraw('" << rawhex
      << "'); lr long raw; cl clob := to_clob(" << official_sql_string(txt)
      << "); bl blob := to_blob(hextoraw('" << rawhex << "')); "
      << "rid rowid; urid urowid; xt xmltype := xmltype('<a>"
      << official_int(1, 9) << "</a>'); flag boolean := true; "
      << "pi pls_integer := " << pi << "; si simple_integer := " << si
      << "; intv integer := " << iv << "; begin select rowid into rid from dual; "
      << "urid := rid; lr := hextoraw('" << rawhex << "'); "
      << "if n1 <> " << n1 << " or n2 <> " << n2
      << " or abs(bf - 1.5) > 0.001 or abs(bd - 2.5) > 0.001"
      << " or d <> date '" << date << "' or ts <> timestamp '" << ts << "'"
      << " or trim(c) <> " << official_sql_string(ctxt)
      << " or v <> " << official_sql_string(txt)
      << " or trim(nc) <> " << official_sql_string(ntxt)
      << " or nv <> " << official_sql_string(ntxt)
      << " or rawtohex(r) <> '" << rawhex << "'"
      << " or lr is null or cl is null or bl is null"
      << " or rid is null or urid is null or xt is null"
      << " or not flag or pi <> " << pi << " or si <> " << si
      << " or intv <> " << iv
      << " or iym <> interval '" << ym << "' year to month"
      << " or ids <> interval '" << ds << "' day to second"
      << " or tstz is null or tsltz is null then "
      << "raise_application_error(-20000, 'datatype check'); end if; end; "
      << "select 1 from dual";
  return out.str();
}

string official_merge_dml(scope *s)
{
  string t = official_unique_name(s, "sqlsmith_ora_mrg");
  string u = official_unique_name(s, "sqlsmith_ora_src");
  long long add = official_int64(-100, 100);
  long long t1 = official_number();
  long long t2 = official_number();
  long long t3 = official_number();
  long long s1 = official_number();
  long long s2 = official_number();
  long long s3 = official_number();
  long long s4 = official_number();
  long long expected_sum = (s1 + add) + t2 + (s2 + add) + (s3 + add);
  // Target initially has ids 1 and 3.  Source contains 1 (update), 2 (insert)
  // and 4 (insert).  id 3 remains untouched.
  ostringstream out;
  out << "declare cnt number; sm number; begin "
      << "execute immediate 'create table " << t
      << " (id number primary key, v number)'; "
      << "execute immediate 'create table " << u
      << " (id number, v number)'; "
      << "execute immediate 'insert into " << t << " values (1," << t1
      << ")'; "
      << "execute immediate 'insert into " << t << " values (3," << t2
      << ")'; "
      << "execute immediate 'insert into " << u << " values (1," << s1
      << ")'; "
      << "execute immediate 'insert into " << u << " values (2," << s2
      << ")'; "
      << "execute immediate 'insert into " << u << " values (4," << s3
      << ")'; "
      << "execute immediate 'merge into " << t << " d using " << u
      << " s on (d.id = s.id) when matched then update set d.v = s.v + "
      << add << " when not matched then insert (d.id, d.v) values (s.id, s.v + "
      << add << ")'; "
      << "execute immediate 'select count(*), nvl(sum(v),0) from " << t
      << "' into cnt, sm; "
      << "if cnt <> 4 or sm <> " << expected_sum
      << " then raise_application_error(-20001, 'merge mismatch'); end if; "
      << "execute immediate 'drop table " << t << "'; "
      << "execute immediate 'drop table " << u << "'; "
      << "exception when others then "
      << "begin execute immediate 'drop table " << u
      << "'; exception when others then null; end; "
      << "begin execute immediate 'drop table " << t
      << "'; exception when others then null; end; raise; end; "
      << "select 1 from dual";
  (void)t3;
  (void)s4;
  return out.str();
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
                                               official_datatypes(), true);
      } },
    { "oracle_official_merge_dml", "DoStmt",
      "Oracle MERGE INTO ... USING ... WHEN MATCHED/NOT MATCHED",
      2, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_text_stmt>((prod *)0, s,
                                               official_merge_dml(s), true);
      } }
  };
  families.insert(families.end(), extra.begin(), extra.end());
  return families;
}