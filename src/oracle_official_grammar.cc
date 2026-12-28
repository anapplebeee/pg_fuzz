/// @file
/// @brief Oracle Database 21c official-syntax additions.
///
/// These families are authored from Oracle SQL Language Reference categories
/// (set operators, recursive subquery factoring, hierarchical queries, grouping
/// extensions, analytic functions, row limiting, SQL/JSON, XMLTABLE, MODEL,
/// Oracle DDL and MERGE).  They are named oracle_official_* and are emitted
/// only by the "oracle" generator. --skip-ivory-unsupported excludes them
/// from Oracle/IvorySQL comparative runs because IvorySQL does not implement
/// the corresponding syntax.
///
/// Every family now composes its SQL from a random grammar tree
/// (grammar_tree.hh): statement structure, clauses, alternatives, optional
/// elements, repetition counts, identifiers and typed literals are sampled at
/// generation time instead of filling a single literal skeleton.

#include "grammar_ext.hh"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "grammar_tree.hh"
#include "prod.hh"
#include "random.hh"
#include "schema.hh"

using namespace std;
namespace gt = grammar_tree;

namespace {

typedef gt::node_ptr tnode;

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
  return choices[static_cast<size_t>(
      official_int(0, static_cast<int>(choices.size()) - 1))];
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

string official_hex(int bytes)
{
  static const char digits[] = "0123456789ABCDEF";
  string out;
  for (int i = 0; i < bytes; ++i) {
    int v = official_int(0, 255);
    out += digits[v >> 4];
    out += digits[v & 15];
  }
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
      r = rows[static_cast<size_t>(
          official_int(0, static_cast<int>(rows.size()) - 1))];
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

tnode official_join(vector<tnode> items, const string &sep)
{
  if (items.empty())
    return gt::text("");
  vector<tnode> parts;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i)
      parts.push_back(gt::text(sep));
    parts.push_back(items[i]);
  }
  return gt::seq(std::move(parts));
}

tnode official_rows_tree(const vector<official_row> &rows, bool with_z = false)
{
  vector<tnode> parts;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      parts.push_back(gt::text(" union all "));
    ostringstream row;
    row << "select " << rows[i].x << " x, " << rows[i].y << " y";
    if (with_z)
      row << ", " << rows[i].z << " z";
    row << ", " << rows[i].g << " g, " << official_sql_string(rows[i].s)
        << " s from dual";
    parts.push_back(gt::text(row.str()));
  }
  return gt::seq(std::move(parts));
}

tnode official_rows_source(const vector<official_row> &rows, const string &alias,
                           bool with_z = false)
{
  return gt::seq({
      gt::text("("), official_rows_tree(rows, with_z), gt::text(") "),
      gt::text(alias),
  });
}

struct official_grammar_stmt : prod {
  tnode tree;
  string text;
  bool checked = false;
  official_grammar_stmt(prod *p, struct scope *s, tnode root,
                        bool result_checked = false)
      : prod(p), tree(std::move(root)), checked(result_checked) {
    scope = s;
    text = render_grammar(tree);
  }
  bool result_checked() const override { return checked; }
  virtual void out(ostream &out) { out << text; }
};

tnode official_set_operators()
{
  int m = official_int(2, 4);
  int k = official_int(2, 4);
  vector<official_row> a = official_rows(m);
  vector<official_row> b = official_rows(k);
  if (official_chance(1, 2))
    b[0] = a[static_cast<size_t>(official_int(0, m - 1))];
  if (official_chance(1, 4) && m >= 2)
    a[static_cast<size_t>(m - 1)] = a[0];
  string al = gt::identifier("qa");
  string bl = gt::identifier("qb");
  tnode qa = gt::seq({
      gt::text("select x, s from "), official_rows_source(a, al),
  });
  tnode qb = gt::seq({
      gt::text("select x, s from "), official_rows_source(b, bl),
  });
  tnode op = gt::choice({
      gt::text("union"), gt::text("union all"),
      gt::text("intersect"), gt::text("intersect all"),
      gt::text("except"), gt::text("except all"),
      gt::text("minus"),
  });
  tnode order = gt::optional(gt::seq({
      gt::text(" order by "),
      gt::choice({ gt::text("1"), gt::text("2"), gt::text("1, 2"),
                   gt::text("1 asc, 2 desc"), gt::text("1 desc, 2") }),
  }), 65);
  return gt::seq({ qa, gt::text(" "), op, gt::text(" "), qb, order });
}

tnode official_cte_recursive()
{
  long long base = official_int64(-1000, 1000);
  long long step = official_int64(1, 4);
  int n = official_int(3, 9);
  string bound = to_string(base + step * n);
  string cte = gt::identifier("q");
  string col = official_pick({ "a", "v", "n" });
  string ord = gt::identifier("ord");
  string cyc = gt::identifier("cyc");
  tnode recursive_body = gt::seq({
      gt::text("with "), gt::text(cte), gt::text("("), gt::text(col),
      gt::text(") as (select "), gt::text(to_string(base)),
      gt::text(" from dual union all select "), gt::text(col),
      gt::text(" + "), gt::text(to_string(step)), gt::text(" from "),
      gt::text(cte), gt::text(" where "), gt::text(col), gt::text(" < "),
      gt::text(bound), gt::text(") "),
  });
  vector<tnode> tails = {
      gt::seq({ gt::text("select "), gt::text(col), gt::text(" from "),
                gt::text(cte), gt::text(" order by "), gt::text(col),
                gt::choice({ gt::text(""), gt::text(" desc") }) }),
      gt::seq({ gt::text("search depth first by "), gt::text(col),
                gt::text(" set "), gt::text(ord), gt::text(" select "),
                gt::text(col), gt::text(", "), gt::text(ord), gt::text(" from "),
                gt::text(cte), gt::text(" order by "), gt::text(ord) }),
      gt::seq({ gt::text("search breadth first by "), gt::text(col),
                gt::text(" set "), gt::text(ord), gt::text(" select "),
                gt::text(col), gt::text(", "), gt::text(ord), gt::text(" from "),
                gt::text(cte), gt::text(" order by "), gt::text(ord) }),
      gt::seq({ gt::text("cycle "), gt::text(col), gt::text(" set "),
                gt::text(cyc), gt::text(" to 'Y' default 'N' select "),
                gt::text(col), gt::text(", "), gt::text(cyc), gt::text(" from "),
                gt::text(cte), gt::text(" order by "), gt::text(col) }),
  };
  tnode non_recursive = gt::seq({
      gt::text("with "), gt::text(cte), gt::text("(c, b) as (select "),
      gt::text(to_string(base)), gt::text(" c, "),
      gt::text(official_sql_string(official_text(10))),
      gt::text(" b from dual) select c, b from "), gt::text(cte),
      gt::text(" where c <> "), gt::text(bound),
      gt::text(" order by c"),
  });
  return gt::choice({
      non_recursive,
      gt::seq({ recursive_body, gt::choice(tails) }),
  });
}

tnode official_hierarchical()
{
  int n = official_int(2, 8);
  string sep = official_pick({ "/", ":", "-", "|", "." });
  vector<tnode> exprs = {
      gt::seq({ gt::text("level "), gt::text(gt::identifier("lv")) }),
      gt::seq({ gt::text("connect_by_root dummy "),
                gt::text(gt::identifier("rt")) }),
      gt::seq({ gt::text("connect_by_isleaf "),
                gt::text(gt::identifier("lf")) }),
      gt::seq({ gt::text("sys_connect_by_path(dummy, "),
                gt::text(official_sql_string(sep)), gt::text(") "),
                gt::text(gt::identifier("path")) }),
      gt::seq({ gt::text("to_char(level) "),
                gt::text(gt::identifier("lvl")) }),
      gt::seq({ gt::text("sys_connect_by_path(to_char(level), "),
                gt::text(official_sql_string(sep)), gt::text(") "),
                gt::text(gt::identifier("p")) }),
      gt::text("level lv, connect_by_root dummy rt"),
  };
  tnode limit = gt::seq({
      gt::text("start with 1 = 1 connect by level <= "), gt::text(to_string(n)),
  });
  vector<tnode> tails = {
      limit,
      gt::seq({ gt::text("start with 1 = 1 connect by nocycle level <= "),
                gt::text(to_string(n)) }),
      gt::seq({ gt::text("start with 1 = 1 connect by prior sys_guid() "
                         "is not null and level <= "),
                gt::text(to_string(n)) }),
      gt::seq({ limit, gt::text(" order siblings by dummy "),
                gt::choice({ gt::text("asc"), gt::text("desc") }) }),
  };
  return gt::seq({
      gt::text("select "), gt::choice(exprs), gt::text(" from dual "),
      gt::choice(tails),
  });
}

tnode official_grouping_sets()
{
  int n = official_int(3, 7);
  vector<official_row> rows = official_rows(n);
  for (auto &r : rows) {
    r.x = official_int64(-10, 10);
    r.y = official_int64(-5, 5);
    r.z = official_int64(-1000, 1000);
  }
  string alias = gt::identifier("q");
  tnode src = official_rows_source(rows, alias, true);
  tnode cols = gt::choice({
      gt::text("x, y"), gt::text("x, y, z"), gt::text("y, x"),
      gt::text("z, x"),
  });
  tnode from = gt::seq({ gt::text(" from "), src });
  return gt::choice({
      gt::seq({ gt::text("select x, y, sum(z), count(*)"), from,
                gt::text(" group by rollup("), cols, gt::text(") order by 1, 2") }),
      gt::seq({ gt::text("select x, y, sum(z), count(*)"), from,
                gt::text(" group by cube("), cols, gt::text(") order by 1, 2") }),
      gt::seq({ gt::text("select x, y, grouping(x), grouping(y), sum(z)"), from,
                gt::text(" group by grouping sets ("),
                gt::choice({ gt::text("(x), (y), ()"),
                             gt::text("(x, y), (x), ()"),
                             gt::text("(x), ()") }),
                gt::text(") order by 1, 2") }),
      gt::seq({ gt::text("select x, y, grouping(x), grouping_id(x, y), sum(z)"),
                from, gt::text(" group by rollup(x, y) order by 1, 2") }),
      gt::seq({ gt::text("select x, y, grouping_id(x, y), sum(z), count(z)"),
                from,
                gt::text(" group by grouping sets ((x, y), (x), (y), ()) "
                         "order by 1, 2") }),
  });
}

tnode official_analytic_functions()
{
  int n = official_int(4, 8);
  vector<official_row> rows = official_rows(n);
  for (auto &r : rows) {
    r.x = official_int64(-100, 100000);
    r.g = official_int64(1, official_int(1, 3));
  }
  string alias = gt::identifier("w");
  tnode src = official_rows_source(rows, alias);
  int nt = official_int(2, 5);
  long long off = official_int(1, 3);
  long long def = official_int64(-1000, 1000);
  auto partition = []() -> tnode {
    return gt::optional(gt::text("partition by g"), 70);
  };
  auto order_clause = []() -> tnode {
    return gt::seq({
        gt::text("order by x"),
        gt::choice({ gt::text(""), gt::text(" desc") }),
        gt::text(", s"),
    });
  };
  auto frame = []() -> tnode {
    return gt::choice({
        gt::text("rows between unbounded preceding and current row"),
        gt::text("rows between 1 preceding and 1 following"),
        gt::text("rows between current row and unbounded following"),
        gt::text("range between unbounded preceding and current row"),
        gt::text("rows between unbounded preceding and unbounded following"),
    });
  };
  auto over_basic = [&]() -> tnode {
    vector<tnode> parts = { gt::text("over (") };
    parts.push_back(gt::seq({ partition(), gt::text(" ") }));
    parts.push_back(gt::seq({ order_clause(), gt::text(" ") }));
    parts.push_back(gt::choice({
        gt::text(""), gt::seq({ frame(), gt::text(" ") }),
    }));
    parts.push_back(gt::text(")"));
    return gt::seq(std::move(parts));
  };
  auto over_rank = [&]() -> tnode {
    return gt::seq({
        gt::text("over ("),
        gt::optional(gt::text("partition by g "), 65),
        order_clause(), gt::text(")"),
    });
  };
  vector<tnode> exprs = {
      gt::seq({ gt::text("row_number() "), over_rank() }),
      gt::seq({ gt::text("rank() "), over_rank() }),
      gt::seq({ gt::text("dense_rank() "), over_rank() }),
      gt::seq({ gt::text("ntile("), gt::text(to_string(nt)),
                gt::text(") "), over_rank() }),
      gt::seq({ gt::text("lag(x, "), gt::text(to_string(off)), gt::text(", "),
                gt::text(to_string(def)), gt::text(") "), over_basic() }),
      gt::seq({ gt::text("lead(x, "), gt::text(to_string(off)), gt::text(") "),
                over_basic() }),
      gt::seq({ gt::text("first_value(x) "), over_basic() }),
      gt::seq({ gt::text("last_value(x) "), over_basic() }),
      gt::seq({ gt::text("sum(x) "), over_basic() }),
      gt::seq({ gt::text("avg(x) "), over_basic() }),
      gt::seq({ gt::text("count(*) over ("),
                gt::optional(gt::text("partition by g"), 70),
                gt::text(")") }),
      gt::seq({ gt::text("ratio_to_report(x) over ("),
                gt::optional(gt::text("partition by g"), 70),
                gt::text(")") }),
      gt::seq({ gt::text("min(x) "), over_basic() }),
      gt::seq({ gt::text("max(x) "), over_basic() }),
  };
  int picks = official_int(2, 4);
  vector<tnode> selected = { gt::text("select x, y, g, s") };
  for (int i = 0; i < picks; ++i) {
    selected.push_back(gt::text(", "));
    selected.push_back(gt::choice(exprs));
    selected.push_back(gt::text(" "));
    selected.push_back(gt::text(gt::identifier("a")));
  }
  selected.push_back(gt::text(" from "));
  selected.push_back(src);
  selected.push_back(gt::text(" order by x, y, g, s"));
  return gt::seq(std::move(selected));
}

tnode official_fetch_offset()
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
  string alias = gt::identifier("q");
  tnode src = official_rows_source(rows, alias);
  int off = official_int(0, n - 1);
  int cnt = official_int(1, 3);
  auto row_word = []() -> tnode {
    return gt::choice({ gt::text(" row"), gt::text(" rows") });
  };
  tnode base = gt::seq({
      gt::text("select x, s from "), src,
      gt::text(" order by x, s"),
  });
  return gt::choice({
      gt::seq({ base, gt::text(" offset "), gt::text(to_string(off)),
                row_word(), gt::text(" fetch next "), gt::text(to_string(cnt)),
                row_word(), gt::text(" only") }),
      gt::seq({ base, gt::text(" fetch first "), gt::text(to_string(cnt)),
                row_word(), gt::text(" only") }),
      gt::seq({ base, gt::text(" offset "), gt::text(to_string(off)),
                row_word(), gt::text(" fetch next "), gt::text(to_string(cnt)),
                row_word(), gt::text(" with ties") }),
      gt::seq({ base, gt::text(" fetch first "),
                gt::text(to_string(official_int(10, 80))),
                gt::text(" percent rows only") }),
      gt::seq({ base, gt::text(" offset "), gt::text(to_string(off)),
                row_word(), gt::text(" fetch next "), gt::text(to_string(cnt)),
                gt::text(" percent rows with ties") }),
      gt::seq({ gt::text("select dummy from dual for update"),
                gt::optional(gt::choice({
                    gt::text(" nowait"), gt::text(" skip locked"),
                    gt::seq({ gt::text(" wait "),
                              gt::text(to_string(official_int(1, 10))) }),
                }), 55) }),
  });
}

tnode official_json_functions()
{
  long long a = official_number();
  long long b = official_int64(-100, 100);
  string tok = official_text(12);
  string tok2 = official_text(8);
  string key = official_bounded_text(8);
  string key2 = official_bounded_text(6);
  string j1 = "{\"a\":" + to_string(a) + ",\"b\":[" + to_string(a) + "," +
              to_string(a + official_int(1, 9)) + "]}";
  string j2 = "{\"k\":\"" + tok + "\",\"n\":" + to_string(a) + "}";
  return gt::choice({
      gt::seq({ gt::text("select json_object("),
                gt::text(official_sql_string(key)), gt::text(" value "),
                gt::text(to_string(a)), gt::text(", "),
                gt::text(official_sql_string(key2)), gt::text(" value "),
                gt::text(official_sql_string(tok)), gt::text(") from dual") }),
      gt::seq({ gt::text("select json_array("), gt::text(to_string(a)),
                gt::text(", "), gt::text(official_sql_string(tok)),
                gt::text(", "), gt::text(to_string(b)), gt::text(") from dual") }),
      gt::seq({ gt::text("select json_value(json_object("),
                gt::text(official_sql_string(key)), gt::text(" value "),
                gt::text(to_string(a)), gt::text("), '$."),
                gt::text(key), gt::text("' returning number) from dual") }),
      gt::seq({ gt::text("select json_query(json_object("),
                gt::text(official_sql_string(key)),
                gt::text(" value json_array("), gt::text(to_string(a)),
                gt::text(", "), gt::text(official_sql_string(tok)),
                gt::text(")), '$."), gt::text(key),
                gt::text("' returning json) from dual") }),
      gt::seq({ gt::text("select * from json_table("),
                gt::text(official_sql_string(j1)), gt::text(", '$' columns a number "
                "path '$.a', b varchar2(30) format json path '$.b')") }),
      gt::seq({ gt::text("select json_value("),
                gt::text(official_sql_string(j2)), gt::text(", '$.k' returning "
                "varchar2(30)) from dual") }),
  });
}

tnode official_xmltable()
{
  int n = official_int(2, 4);
  ostringstream xml;
  string tag = "i" + official_bounded_text(4);
  xml << "<root>";
  for (int i = 0; i < n; ++i) {
    xml << "<" << tag << " id=\"" << official_int(1, 999) << "\">"
        << official_int(-1000, 100000) << "</" << tag << ">";
  }
  xml << "</root>";
  string xlit = official_sql_string(xml.str());
  return gt::choice({
      gt::seq({ gt::text("select * from xmltable('/root/"), gt::text(tag),
                gt::text("' passing xmltype("), gt::text(xlit),
                gt::text(") columns val number path '.', attr varchar2(20) "
                         "path '@id')") }),
      gt::seq({ gt::text("select xmlquery('/root/"), gt::text(tag),
                gt::text("/text()' passing xmltype("), gt::text(xlit),
                gt::text(") returning content) from dual") }),
      gt::seq({ gt::text("select * from xmltable('/root/"), gt::text(tag),
                gt::text("[@id]' passing xmltype("), gt::text(xlit),
                gt::text(") columns id number path '@id', val varchar2(30) "
                         "path '.')") }),
  });
}

tnode official_model_clause()
{
  int measures = official_int(1, 3);
  vector<string> names;
  for (int i = 0; i < measures; ++i)
    names.push_back(gt::identifier("m"));
  vector<tnode> measure_list;
  vector<tnode> rule_list;
  auto arith = []() -> tnode {
    auto num = []() -> tnode {
      return gt::text(to_string(official_int64(-1000, 1000)));
    };
    return gt::choice({
        num(),
        gt::seq({ num(), gt::text(" + "), num() }),
        gt::seq({ num(), gt::text(" - "), num() }),
        gt::seq({ num(), gt::text(" * "), num() }),
        gt::seq({ gt::text("abs("), num(), gt::text(")") }),
        gt::seq({ gt::text("("), num(), gt::text(" + "), num(),
                  gt::text(") * "), num() }),
    });
  };
  for (size_t i = 0; i < names.size(); ++i) {
    if (i) {
      measure_list.push_back(gt::text(", "));
      rule_list.push_back(gt::text(", "));
    }
    measure_list.push_back(gt::seq({
        gt::text("cast("), gt::text(official_num_literal()),
        gt::text(" as number) "), gt::text(names[i]),
    }));
    rule_list.push_back(gt::seq({
        gt::text(names[i]), gt::text("[1] = "), arith(),
    }));
  }
  vector<tnode> select_names = { gt::text("select ") };
  for (size_t i = 0; i < names.size(); ++i) {
    if (i)
      select_names.push_back(gt::text(", "));
    select_names.push_back(gt::text(names[i]));
  }
  return gt::seq({
      gt::seq(std::move(select_names)),
      gt::text(" from dual model dimension by ("),
      gt::choice({ gt::text("1 d"), gt::text("1 d1") }),
      gt::text(") measures ("), gt::seq(std::move(measure_list)),
      gt::text(") rules ("), gt::seq(std::move(rule_list)), gt::text(")"),
  });
}

string official_unique_name(scope *s, const char *prefix)
{
  (void)s;
  return gt::identifier(prefix);
}

tnode official_create_table(scope *s)
{
  string name = official_unique_name(s, "sqlsmith_ora_tbl");
  string col = gt::identifier("c");
  string cst = gt::identifier("chk");
  long long a = official_number();
  int len = official_int(5, 100);
  string txt = official_text(12);
  long long lo = official_int64(-100, 0);
  int prec = official_int(5, 19);
  int scale = official_int(0, std::min(4, prec - 2));
  long long max_int = 1;
  for (int i = 0; i < prec - scale && max_int <= 9999; ++i)
    max_int *= 10;
  long long lim = std::min(9999LL, max_int - 1);
  long long hi_clamp = official_int64(0, lim);
  long long def = official_int64(-lim, hi_clamp);
  int yy = official_int(1900, 2099);
  int mo = official_int(1, 12);
  int dd = official_int(1, 28);
  char datebuf[32];
  std::snprintf(datebuf, sizeof(datebuf), "%04d-%02d-%02d", yy, mo, dd);

  vector<tnode> branches = {
      gt::seq({ gt::text("create table "), gt::text(name),
                gt::text("(id number primary key, "), gt::text(col),
                gt::text(" varchar2("), gt::text(to_string(len)),
                gt::text(") default "), gt::text(official_sql_string(txt)),
                gt::text(", created timestamp default systimestamp, "
                         "constraint "),
                gt::text(cst), gt::text(" check (id >= "),
                gt::text(to_string(lo)), gt::text("))") }),
      gt::seq({ gt::text("create table "), gt::text(name),
                gt::text(" as select x id, "),
                gt::text(official_sql_string(official_text(10))),
                gt::text(" name, s val from "),
                official_rows_source(official_rows(official_int(2, 4)),
                                     gt::identifier("src")) }),
      gt::seq({ gt::text("create global temporary table "), gt::text(name),
                gt::text("(id number, "), gt::text(col),
                gt::text(" varchar2("), gt::text(to_string(official_int(5, 80))),
                gt::text(")) on commit "),
                gt::choice({ gt::text("preserve rows"),
                             gt::text("delete rows") }) }),
      gt::seq({ gt::text("create table "), gt::text(name),
                gt::text("(id number("),
                gt::text(to_string(official_int(5, 19))),
                gt::text(") primary key, "), gt::text(col),
                gt::text(" number("), gt::text(to_string(prec)),
                gt::text(", "), gt::text(to_string(scale)),
                gt::text(") default "), gt::text(to_string(def)),
                gt::text(" check ("), gt::text(col), gt::text(" between "),
                gt::text(to_string(-lim)), gt::text(" and "),
                gt::text(to_string(lim)),
                gt::text("), amt number, created date default date '"),
                gt::text(datebuf), gt::text("')") }),
      gt::seq({ gt::text("create table "), gt::text(name),
                gt::text("(id number, "), gt::text(col),
                gt::text(" varchar2("), gt::text(to_string(official_int(5, 80))),
                gt::text(") unique, amt number default "),
                gt::text(to_string(a)), gt::text(", constraint "),
                gt::text(gt::identifier("pk")), gt::text(" primary key (id))") }),
  };
  return gt::choice(std::move(branches));
}

tnode official_create_view(scope *s)
{
  string name = official_unique_name(s, "sqlsmith_ora_vw");
  int n = official_int(2, 4);
  vector<official_row> rows = official_rows(n);
  string alias = gt::identifier("q");
  tnode q = gt::seq({
      gt::text("select x, s from "), official_rows_source(rows, alias),
      gt::text(" order by x"),
  });
  tnode head = gt::seq({
      gt::text("create "),
      gt::optional(gt::text("or replace "), 55),
      gt::optional(gt::choice({ gt::text("force "),
                                gt::text("noforce ") }), 50),
      gt::text("view "), gt::text(name),
  });
  return gt::choice({
      gt::seq({ head, gt::text(" as "), q }),
      gt::seq({ head, gt::text("(vx, vs) as "), q,
                gt::text(" with read only") }),
      gt::seq({ head,
                gt::text(" as select x, s from "),
                official_rows_source(rows, gt::identifier("q0")),
                gt::text(" where x > "),
                gt::text(to_string(official_int64(-100, 100))),
                gt::text(" with check option") }),
      gt::seq({ head, gt::text(" as select "),
                gt::text(official_num_literal()), gt::text(" x from dual") }),
  });
}

tnode official_create_sequence(scope *s)
{
  string name = official_unique_name(s, "sqlsmith_ora_seq");
  long long start = official_int64(1, 200);
  long long inc = official_int64(1, 10);
  if (official_chance(1, 5))
    inc = -inc;
  if (inc < 0 && start > 1000)
    start = 200;
  long long maxv = start + official_int64(1000, 1000000);
  long long minv = official_int64(-1000, 0);
  long long cache = official_int64(2, 20);
  return gt::seq({
      gt::text("create sequence "), gt::text(name),
      gt::optional(gt::seq({ gt::text(" start with "),
                             gt::text(to_string(start)) }), 75),
      gt::optional(gt::seq({ gt::text(" increment by "),
                             gt::text(to_string(inc)) }), 75),
      gt::optional(gt::seq({ gt::text(" minvalue "),
                             gt::text(to_string(minv)) }), 55),
      gt::optional(gt::seq({ gt::text(" maxvalue "),
                             gt::text(to_string(maxv)) }), 55),
      gt::choice({ gt::text(" cycle"), gt::text(" nocycle") }),
      gt::choice({
          gt::text(" nocache"),
          gt::seq({ gt::text(" cache "), gt::text(to_string(cache)) }),
      }),
      gt::optional(gt::text(" order"), 35),
  });
}

tnode official_datatypes()
{
  long long n1 = official_number();
  long long whole = official_int64(-99999, 99999);
  int cents = official_int(0, 99);
  char n2buf[64];
  std::snprintf(n2buf, sizeof(n2buf), "%lld.%02d", whole, cents);
  string n2 = n2buf;
  int yy = official_int(1900, 2099);
  int mo = official_int(1, 12);
  int dd = official_int(1, 28);
  char datebuf[32];
  std::snprintf(datebuf, sizeof(datebuf), "%04d-%02d-%02d", yy, mo, dd);
  string date = datebuf;
  int hh = official_int(0, 23), mi = official_int(0, 59),
      ss = official_int(0, 59);
  char tsbuf[64];
  std::snprintf(tsbuf, sizeof(tsbuf), "%s %02d:%02d:%02d.123", date.c_str(),
                hh, mi, ss);
  string ts = tsbuf;
  string tz = "timestamp '" + ts + " +0" + to_string(official_int(0, 9)) +
              ":00'";
  string ym = to_string(official_int(1, 9)) + "-" +
              to_string(official_int(0, 11));
  char dsbuf[64];
  std::snprintf(dsbuf, sizeof(dsbuf), "%d %02d:%02d:%02d",
                official_int(1, 9), hh, mi, ss);
  string ds = dsbuf;
  string txt = official_text(12);
  string ctxt = official_bounded_text(5);
  string ntxt = official_bounded_text(5);
  string rawhex = official_hex(2);
  long long pi = official_int64(-2000000000LL, 2000000000LL);
  long long si = official_int64(0, 2000000000LL);
  long long iv = official_int64(-1000000, 1000000);
  string xval = to_string(official_int(1, 9));

  vector<string> decls = {
      "n1 number := " + to_string(n1),
      "n2 number(10,2) := " + n2,
      "bf binary_float := cast(1.5 as binary_float)",
      "bd binary_double := cast(2.5 as binary_double)",
      "d date := date '" + date + "'",
      "ts timestamp := timestamp '" + ts + "'",
      "tstz timestamp with time zone := " + tz,
      "tsltz timestamp with local time zone := timestamp '" + ts + "'",
      "iym interval year to month := interval '" + ym + "' year to month",
      "ids interval day to second := interval '" + ds + "' day to second",
      "c char(5) := " + official_sql_string(ctxt),
      "v varchar2(20) := " + official_sql_string(txt),
      "nc nchar(5) := " + official_sql_string(ntxt),
      "nv nvarchar2(20) := " + official_sql_string(ntxt),
      "r raw(4) := hextoraw('" + rawhex + "')",
      "lr long raw",
      "cl clob := to_clob(" + official_sql_string(txt) + ")",
      "bl blob := to_blob(hextoraw('" + rawhex + "'))",
      "rid rowid",
      "urid urowid",
      "xt xmltype := xmltype('<a>" + xval + "</a>')",
      "flag boolean := true",
      "pi pls_integer := " + to_string(pi),
      "si simple_integer := " + to_string(si),
      "intv integer := " + to_string(iv),
  };
  vector<string> checks = {
      "n1 <> " + to_string(n1),
      "n2 <> " + n2,
      "abs(bf - 1.5) > 0.001",
      "abs(bd - 2.5) > 0.001",
      "d <> date '" + date + "'",
      "ts <> timestamp '" + ts + "'",
      "trim(c) <> " + official_sql_string(ctxt),
      "v <> " + official_sql_string(txt),
      "trim(nc) <> " + official_sql_string(ntxt),
      "nv <> " + official_sql_string(ntxt),
      "rawtohex(r) <> '" + rawhex + "'",
      "lr is null",
      "cl is null",
      "bl is null",
      "rid is null",
      "urid is null",
      "xt is null",
      "not flag",
      "pi <> " + to_string(pi),
      "si <> " + to_string(si),
      "intv <> " + to_string(iv),
      "iym <> interval '" + ym + "' year to month",
      "ids <> interval '" + ds + "' day to second",
      "tstz is null",
      "tsltz is null",
  };
  if (official_chance(1, 2)) {
    long long extra = official_int64(-100000, 100000);
    decls.push_back("extra number := " + to_string(extra));
    checks.push_back("extra <> " + to_string(extra));
  }
  for (size_t i = decls.size(); i > 1; --i) {
    size_t j = static_cast<size_t>(official_int(0, static_cast<int>(i) - 1));
    std::swap(decls[i - 1], decls[j]);
  }
  for (size_t i = checks.size(); i > 1; --i) {
    size_t j = static_cast<size_t>(official_int(0, static_cast<int>(i) - 1));
    std::swap(checks[i - 1], checks[j]);
  }
  vector<tnode> decl_nodes;
  for (size_t i = 0; i < decls.size(); ++i) {
    if (i)
      decl_nodes.push_back(gt::text(", "));
    decl_nodes.push_back(gt::text(decls[i]));
  }
  vector<tnode> check_nodes;
  for (size_t i = 0; i < checks.size(); ++i) {
    if (i)
      check_nodes.push_back(gt::text(" or "));
    check_nodes.push_back(gt::text(checks[i]));
  }
  return gt::seq({
      gt::text("declare "), gt::seq(std::move(decl_nodes)),
      gt::text("; begin select rowid into rid from dual; urid := rid; "
               "lr := hextoraw('"),
      gt::text(rawhex), gt::text("'); if "),
      gt::seq(std::move(check_nodes)),
      gt::text(" then raise_application_error(-20000, "
               "'datatype check'); end if; end; select 1 from dual"),
  });
}

tnode official_merge_dml(scope *s)
{
  string t = official_unique_name(s, "sqlsmith_ora_mrg");
  string u = official_unique_name(s, "sqlsmith_ora_src");
  long long add = official_int64(-100, 100);
  vector<long long> ids = { 1, 2, 3, 4, 5, 6 };
  for (size_t i = ids.size(); i > 1; --i) {
    size_t j = static_cast<size_t>(official_int(0, static_cast<int>(i) - 1));
    std::swap(ids[i - 1], ids[j]);
  }
  int tcount = official_int(1, 3);
  int scount = official_int(1, 4);
  map<long long, long long> target;
  map<long long, long long> source;
  for (int i = 0; i < tcount; ++i)
    target[ids[i]] = official_int64(-1000, 1000);
  for (int i = 0; i < scount; ++i)
    source[static_cast<long long>(ids[static_cast<size_t>(i % 6)])] =
        official_int64(-1000, 1000);
  map<long long, long long> final_rows = target;
  long long expected_count = static_cast<long long>(target.size());
  for (auto &kv : source) {
    if (!final_rows.count(kv.first))
      ++expected_count;
    long long nv = kv.second + add;
    final_rows[kv.first] = nv;
  }
  long long expected_sum = 0;
  for (auto &kv : final_rows)
    expected_sum += kv.second;
  string add_expr = add >= 0 ? "s.v + " + to_string(add)
                             : "s.v - " + to_string(-add);
  vector<tnode> parts = {
      gt::text("declare cnt number; sm number; begin "),
      gt::text("execute immediate 'create table " + t +
               " (id number primary key, v number)'; "),
      gt::text("execute immediate 'create table " + u +
               " (id number, v number)'; "),
  };
  for (auto &kv : target) {
    parts.push_back(gt::text("execute immediate 'insert into " + t +
                             " values (" + to_string(kv.first) + "," +
                             to_string(kv.second) + ")'; "));
  }
  for (auto &kv : source) {
    parts.push_back(gt::text("execute immediate 'insert into " + u +
                             " values (" + to_string(kv.first) + "," +
                             to_string(kv.second) + ")'; "));
  }
  parts.push_back(gt::text(
      "execute immediate 'merge into " + t + " d using " + u +
      " s on (d.id = s.id) when matched then update set d.v = " + add_expr +
      " when not matched then insert (d.id, d.v) values (s.id, " + add_expr +
      ")'; "));
  parts.push_back(gt::text(
      "execute immediate 'select count(*), nvl(sum(v),0) from " + t +
      "' into cnt, sm; "));
  parts.push_back(gt::text(
      "if cnt <> " + to_string(expected_count) + " or sm <> " +
      to_string(expected_sum) +
      " then raise_application_error(-20001, 'merge mismatch'); end if; "));
  parts.push_back(gt::text("execute immediate 'drop table " + t + "'; "));
  parts.push_back(gt::text("execute immediate 'drop table " + u + "'; "));
  parts.push_back(gt::text(
      "exception when others then "
      "begin execute immediate 'drop table " + u +
      "'; exception when others then null; end; "
      "begin execute immediate 'drop table " + t +
      "'; exception when others then null; end; raise; end; "
      "select 1 from dual"));
  return gt::seq(std::move(parts));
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
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_set_operators());
      } },
    { "oracle_official_cte_recursive", "SelectStmt",
      "Oracle WITH, recursive subquery factoring, SEARCH/CYCLE clauses",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_cte_recursive());
      } },
    { "oracle_official_hierarchical", "SelectStmt",
      "Oracle hierarchical START WITH/CONNECT BY/NOCYCLE/ORDER SIBLINGS BY",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_hierarchical());
      } },
    { "oracle_official_grouping_sets", "SelectStmt",
      "Oracle ROLLUP/CUBE/GROUPING SETS/GROUPING/GROUPING_ID",
      3, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_grouping_sets());
      } },
    { "oracle_official_analytic_functions", "SelectStmt",
      "Oracle analytic/window functions and RATIO_TO_REPORT",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_analytic_functions());
      } },
    { "oracle_official_fetch_offset", "SelectStmt",
      "Oracle OFFSET/FETCH FIRST/NEXT/WITH TIES/For Update",
      3, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_fetch_offset());
      } },
    { "oracle_official_json_functions", "SelectStmt",
      "Oracle SQL/JSON JSON_OBJECT/JSON_ARRAY/JSON_VALUE/JSON_QUERY/JSON_TABLE",
      4, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_json_functions());
      } },
    { "oracle_official_xmltable", "SelectStmt",
      "Oracle XMLTABLE/XMLQUERY with XMLTYPE",
      3, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_xmltable());
      } },
    { "oracle_official_model_clause", "SelectStmt",
      "Oracle MODEL clause with DIMENSION BY/MEASURES/RULES",
      2, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_model_clause());
      } },
    { "oracle_official_create_table", "CreateStmt",
      "Oracle CREATE TABLE with NUMBER/VARCHAR2/TIMESTAMP/constraints, CTAS and GTT",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_create_table(s));
      } },
    { "oracle_official_create_view", "ViewStmt",
      "Oracle CREATE [OR REPLACE] [FORCE] VIEW with READ ONLY",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_create_view(s));
      } },
    { "oracle_official_create_sequence", "CreateSeqStmt",
      "Oracle CREATE SEQUENCE START WITH/INCREMENT BY/CACHE",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_create_sequence(s));
      } },
    { "oracle_official_datatypes", "DoStmt",
      "Oracle PL/SQL declarations for Oracle-only types (NVARCHAR2/PLS_INTEGER/"
      "SIMPLE_INTEGER/ROWID/UROWID/XMLTYPE/INTERVAL/BFILE-free types)",
      1, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_datatypes(), true);
      } },
    { "oracle_official_merge_dml", "DoStmt",
      "Oracle MERGE INTO ... USING ... WHEN MATCHED/NOT MATCHED",
      2, true, [](struct scope *) { return true; },
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<official_grammar_stmt>((prod *)0, s,
                                                   official_merge_dml(s), true);
      } }
  };
  families.insert(families.end(), extra.begin(), extra.end());
  return families;
}