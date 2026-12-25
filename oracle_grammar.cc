/// @file
/// @brief Oracle-only statement families, appended by ivory_oracle_generator.

#include "grammar_ext.hh"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "expr.hh"
#include "prod.hh"
#include "random.hh"
#include "schema.hh"

using namespace std;

namespace {

int oracle_int(int lo, int hi)
{
  std::uniform_int_distribution<int> dist(lo, hi);
  return dist(smith::rng);
}

string oracle_token()
{
  static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  string result;
  int len = oracle_int(4, 8);
  for (int i = 0; i < len; ++i)
    result += alphabet[oracle_int(0, static_cast<int>(sizeof(alphabet)) - 2)];
  return result;
}

string oracle_name(scope *s, const char *prefix)
{
  return s->stmt_uid(prefix) + "_" + to_string(oracle_int(0, 999999));
}

string oracle_pick(const vector<string> &choices)
{
  return choices[oracle_int(0, static_cast<int>(choices.size()) - 1)];
}

string oracle_sql_string(const string &raw)
{
  string out = "'";
  for (char c : raw) {
    if (c == '\'')
      out += "''";
    else
      out += c;
  }
  out += "'";
  return out;
}

// Edge-valued numeric literals deliberately include zero, negatives,
// int32/int64 boundaries, high-precision decimals, scientific notation and
// out-of-range integer values instead of only small positive operands.
string oracle_number_literal()
{
  static const char *values[] = {
    "0", "1", "-1", "2", "-2", "7", "-7", "10", "-10", "42", "99",
    "127", "-128", "255", "32767", "-32768", "2147483647", "-2147483648",
    "9223372036854775807", "-9223372036854775808", "123456789012345678901234567890",
    "0.5", "-0.25", "1.2300", "0.000001", "999999999999999999999999.99",
    "1e10", "-1e-5"
  };
  const int n = static_cast<int>(sizeof(values) / sizeof(values[0]));
  return values[oracle_int(0, n - 1)];
}

string oracle_small_number()
{
  static const char *values[] = {
    "0", "1", "-1", "2", "-2", "5", "-5", "10", "-10", "37", "-37", "99"
  };
  const int n = static_cast<int>(sizeof(values) / sizeof(values[0]));
  return values[oracle_int(0, n - 1)];
}

string oracle_string_literal()
{
  static const char *raw[] = {
    "", " ", "a", "abc", "Hello World", "  spaced  ", "it's", "a'b'c",
    "%_test_%", "0", "42", "null", "NULL", "ABC", "a,b;c",
    "中文测试", "αβγ", "emoji😀", "0123456789",
    "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
  };
  const int n = static_cast<int>(sizeof(raw) / sizeof(raw[0]));
  return oracle_sql_string(raw[oracle_int(0, n - 1)]);
}

string oracle_ascii_token()
{
  static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  string result;
  int len = oracle_int(4, 8);
  for (int i = 0; i < len; ++i)
    result += alphabet[oracle_int(0, static_cast<int>(sizeof(alphabet)) - 2)];
  return result;
}

string oracle_ascii_hex(const string &s)
{
  static const char digits[] = "0123456789ABCDEF";
  string out;
  out.reserve(s.size() * 2);
  for (unsigned char c : s) {
    out += digits[c >> 4];
    out += digits[c & 0x0f];
  }
  return out;
}

struct oracle_date_parts { int y = 1970, m = 1, d = 1; };

long long oracle_days_from_civil(int y, int m, int d)
{
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153u * (static_cast<unsigned>(m) +
                                (m > 2 ? -3 : 9)) + 2u) / 5u +
                       static_cast<unsigned>(d) - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  return static_cast<long long>(era) * 146097LL +
         static_cast<long long>(doe) - 719468LL;
}

oracle_date_parts oracle_civil_from_days(long long z)
{
  z += 719468;
  const long long era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe =
      (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
  oracle_date_parts out;
  out.y = static_cast<int>(yoe) + static_cast<int>(era * 400);
  const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
  const unsigned mp = (5u * doy + 2u) / 153u;
  out.d = static_cast<int>(doy - (153u * mp + 2u) / 5u + 1u);
  out.m = static_cast<int>(mp) + (mp < 10u ? 3 : -9);
  if (out.m <= 2)
    ++out.y;
  return out;
}

bool oracle_is_leap(int y)
{
  return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

int oracle_days_in_month(int y, int m)
{
  static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  if (m == 2 && oracle_is_leap(y))
    return 29;
  return days[(m - 1) % 12];
}

string oracle_format_date(const oracle_date_parts &p)
{
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", p.y, p.m, p.d);
  return buf;
}

oracle_date_parts oracle_parse_date(const string &s)
{
  oracle_date_parts p;
  if (std::sscanf(s.c_str(), "%d-%d-%d", &p.y, &p.m, &p.d) != 3)
    { p.y = 1970; p.m = 1; p.d = 1; }
  return p;
}

string oracle_add_days(const string &date, int delta)
{
  oracle_date_parts p = oracle_parse_date(date);
  long long days = oracle_days_from_civil(p.y, p.m, p.d) + delta;
  return oracle_format_date(oracle_civil_from_days(days));
}

string oracle_add_months(const string &date, int delta)
{
  oracle_date_parts p = oracle_parse_date(date);
  long long total = static_cast<long long>(p.y) * 12 + (p.m - 1) + delta;
  int ny = static_cast<int>(total / 12);
  int nm = static_cast<int>(total % 12);
  if (nm < 0) { nm += 12; --ny; }
  oracle_date_parts r;
  r.y = ny;
  r.m = nm + 1;
  int target_days = oracle_days_in_month(ny, r.m);
  // Oracle ADD_MONTHS preserves last-day-of-month semantics: if the input
  // is the last day of its month, the result is the last day of the target.
  if (p.d == oracle_days_in_month(p.y, p.m))
    r.d = target_days;
  else
    r.d = std::min(p.d, target_days);
  return oracle_format_date(r);
}

int oracle_weekday_mon0(const string &date)
{
  oracle_date_parts p = oracle_parse_date(date);
  long long days = oracle_days_from_civil(p.y, p.m, p.d);
  int wd = static_cast<int>((days + 3) % 7);
  if (wd < 0)
    wd += 7;
  return wd;
}

string oracle_next_day(const string &date, int target_mon0)
{
  int cur = oracle_weekday_mon0(date);
  int delta = (target_mon0 - cur + 7) % 7;
  if (delta == 0)
    delta = 7;
  return oracle_add_days(date, delta);
}

string oracle_check_query(const vector<string> &conditions)
{
  ostringstream out;
  out << "select case when ";
  for (size_t i = 0; i < conditions.size(); ++i) {
    if (i)
      out << " and ";
    out << "(" << conditions[i] << ")";
  }
  out << " then 1 else 0 end from dual";
  return out.str();
}

string oracle_check_equal(const string &expr, const string &expected)
{
  return "(" + expr + ") = (" + expected + ")";
}

string oracle_check_string(const string &expr, const string &expected_raw)
{
  return "(" + expr + ") = " + oracle_sql_string(expected_raw);
}

string oracle_check_is_null(const string &expr)
{
  return "(" + expr + ") is null";
}

string oracle_select(const vector<string> &exprs)
{
  ostringstream list;
  for (size_t i = 0; i < exprs.size(); ++i) {
    if (i)
      list << ", ";
    // Unique aliases keep generated SELECTs valid when wrapped in an inline
    // view; Oracle rejects duplicate derived-column names (ORA-00918).
    list << exprs[i] << " as c" << i;
  }
  string l = list.str();
  switch (oracle_int(0, 5)) {
  case 0:
    return "select " + l + " from dual";
  case 1:
    return "select " + l + " from dual where rownum <= 1";
  case 2:
    return "select " + l + " from (select 1 as anchor from dual) q";
  case 3:
    return "with q as (select 1 as anchor from dual) select " + l + " from q";
  case 4:
    return "select * from (select " + l + " from dual) q";
  default:
    return "select " + l + " from dual where 1 = 1";
  }
}

string oracle_vary_select(const string &base, bool allow_union = true)
{
  int variant = oracle_int(0, allow_union ? 5 : 4);
  switch (variant) {
  case 0:
    return base;
  case 1:
    return "select * from (" + base + ") q";
  case 2: {
    // Oracle rejects WITH directly inside another WITH subquery body.
    if (base.rfind("with ", 0) == 0)
      return "select * from (" + base + ") q";
    return "with q as (" + base + ") select * from q";
  }
  case 3:
    return "select * from (" + base + ") q where rownum <= " +
           to_string(oracle_int(1, 5));
  case 4:
    return "select * from (select * from (" + base + ") q0) q1";
  default:
    // A top-level WITH cannot follow UNION ALL without a derived wrapper.
    if (base.rfind("with ", 0) == 0)
      return base;
    return base + " union all " + base;
  }
}

string oracle_date_literal()
{
  return oracle_pick({"0001-01-01", "1582-10-15", "1900-02-28", "1970-01-01",
                      "2000-02-29", "2023-02-28", "2024-02-29", "2024-12-31",
                      "2025-01-01", "2038-01-19", "9999-12-31"});
}

string oracle_date_literal_safe()
{
  return oracle_pick({"0001-01-01", "1582-10-15", "1900-02-28", "1970-01-01",
                      "2000-02-29", "2023-02-28", "2024-02-29", "2024-12-31",
                      "2025-01-01", "2038-01-19"});
}

string oracle_timestamp_literal()
{
  return oracle_pick({"0001-01-01 00:00:00", "1970-01-01 00:00:00",
                      "2000-02-29 12:34:56", "2024-02-29 23:59:59",
                      "2024-12-31 23:59:59", "2025-06-15 11:22:33",
                      "9999-12-31 23:59:59"});
}

string oracle_timestamp_literal_safe()
{
  return oracle_pick({"1970-01-01 00:00:00", "2000-02-29 12:34:56",
                      "2024-02-29 23:59:59", "2024-12-31 23:59:59",
                      "2025-06-15 11:22:33"});
}

struct oracle_package_stmt : prod {
  string text;
  oracle_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg");
    int k = oracle_int(1, 99);
    ostringstream out;
    out << "create ";
    if (d6() > 2)
      out << "or replace ";
    out << "package " << name << " as ";
    switch (d6() % 3) {
    case 0:
      out << "function f return number;";
      break;
    case 1:
      out << "gv integer := " << k << "; function f return integer;";
      break;
    default:
      out << "procedure p(x integer); function f return integer;";
      break;
    }
    out << " end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_body_stmt : prod {
  string text;
  oracle_package_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkgb");
    int k = oracle_int(1, 99);
    ostringstream out;
    out << "create or replace package " << name
        << " as function f return integer; end;";
    out << " create or replace package body " << name
        << " as function f return integer " << (d6() % 2 ? "as" : "is")
        << " begin return " << k << "; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_package_stmt : prod {
  string text;
  alter_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg_alt");
    ostringstream out;
    out << "create package " << name
        << " as function f return number; end;";
    if (d6() > 2)
      out << " alter package " << name << " noneditionable";
    else
      out << " alter package " << name << " rename to "
          << oracle_name(s, "sqlsmith_pkg_ren");
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_type_body_stmt : prod {
  string text;
  oracle_type_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_objt");
    ostringstream out;
    out << "create ";
    if (d6() > 2)
      out << "or replace ";
    out << "type " << name;
    if (d6() % 2) {
      out << " as object (v integer);"
          << " create ";
      if (d6() > 2)
        out << "or replace ";
      out << "type body " << name
          << " as member function f return integer is begin return v; end; end;";
    } else {
      out << " as object (v integer, member function f(x integer) return integer,"
          << " member procedure p);"
          << " create ";
      if (d6() > 2)
        out << "or replace ";
      out << "type body " << name
          << " as member function f(x integer) return integer is"
          << " begin return v + x; end;"
          << " member procedure p is begin null; end; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

string oracle_call_arg_literal(sqltype *t)
{
  string n = t ? schema::base_type_name(t->name) : "";
  if (n == "int2" || n == "int4" || n == "int8" || n == "float4" ||
      n == "float8" || n == "numeric" || n == "number" || n == "oid")
    return oracle_number_literal();
  if (n == "bool")
    return d6() % 2 ? "true" : "false";
  if (n == "date")
    return "date '" + oracle_date_literal() + "'";
  if (n == "timestamp")
    return "timestamp '" + oracle_timestamp_literal() + "'";
  if (n == "timestamptz")
    return "timestamptz '" + oracle_timestamp_literal() + " +00'";
  if (n == "bytea" || n == "raw" || n == "blob")
    return "utl_raw.cast_to_raw(" + oracle_string_literal() + ")";
  if (n == "text" || n == "varchar" || n == "bpchar" || n == "name" ||
      n == "varchar2" || n == "nvarchar2" || n == "char" || n == "clob" ||
      n == "oravarcharbyte" || n == "oravarchar")
    return oracle_string_literal();
  return "null";
}

bool oracle_available_always(struct scope *) { return true; }

bool available_package_proc(struct scope *s)
{
  return s && s->schema && !s->schema->package_procedures.empty();
}

struct oracle_package_call_stmt : prod {
  package_proc *pp = 0;
  vector<string> parms;
  oracle_package_call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes)
      parms.push_back(oracle_call_arg_literal(at));
  }
  virtual void out(ostream &out) {
    out << "call " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << ")";
  }
};

struct oracle_plsql_block_stmt : prod {
  string text;
  oracle_plsql_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int a = oracle_int(0, 20), b = oracle_int(1, 13);
    if (d6() > 2) {
      out << "declare v integer := " << a
          << "; begin v := v + " << b
          << "; if v > 3 then v := v - 1; elsif v = 0 then v := 1;"
          << " else v := v + 1; end if;"
          << " exception when others then null; end;";
    } else if (d6() > 2) {
      out << "begin for i in 1.." << (b % 5 + 1)
          << " loop null; end loop; end;";
    } else {
      out << "declare v integer := " << a
          << "; begin while v > 0 loop v := v - 1; end loop; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_cursor_stmt : prod {
  string text;
  oracle_plsql_cursor_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    ostringstream cur;
    switch (d6() % 4) {
    case 0:
      cur << "declare cursor c1 is select " << k
          << " as x from dual; begin for r in c1 loop null; end loop; end;";
      break;
    case 1:
      cur << "declare cursor c1 is select " << k
          << " as x from dual union all select " << (k + 12)
          << " as x from dual; begin for r in c1 loop null; end loop; end;";
      break;
    case 2:
      cur << "declare cursor c1(p integer) is select p as x from dual;"
          << " begin for r in c1(" << k << ") loop null; end loop; end;";
      break;
    default:
      cur << "declare c cursor is select " << k
          << " as x from dual; v integer; begin open c; fetch c into v;"
          << " close c; end;";
      break;
    }
    text = cur.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_function_stmt : prod {
  string text;
  oracle_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = oracle_name(s, "sqlsmith_ofn");
    int k = oracle_int(0, 99);
    string clause = d6() % 2 ? "as" : "is";
    if (d6() > 2) {
      out << "create ";
      if (d6() > 2)
        out << "or replace ";
      out << "function " << name << " return integer " << clause
          << " begin return " << k << "; end;";
    } else if (d6() > 2) {
      out << "create or replace function " << name
          << "(x integer) return integer " << clause << " begin return x + "
          << k << "; end;";
    } else {
      out << "create or replace function " << name
          << "(x integer, y integer) return integer " << clause
          << " begin return x * y + " << k << "; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_procedure_stmt : prod {
  string text;
  oracle_procedure_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = oracle_name(s, "sqlsmith_opro");
    out << "create or replace procedure " << name;
    switch (d6() % 3) {
    case 0:
      out << "(x integer)";
      break;
    case 1:
      out << "(x in integer)";
      break;
    default:
      out << "(x integer, y varchar2)";
      break;
    }
    out << (d6() % 2 ? " as" : " is") << " begin null; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_overload_stmt : prod {
  string text;
  oracle_package_overload_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkgo");
    int k = oracle_int(0, 99);
    ostringstream out;
    out << "create or replace package " << name
        << " as function f(x integer) return integer;"
        << " function f(x varchar2) return varchar2;"
        << " procedure p(x integer); end;"
        << " create or replace package body " << name
        << " as function f(x integer) return integer as begin return x + "
        << k << "; end;"
        << " function f(x varchar2) return varchar2 as begin return x; end;"
        << " procedure p(x integer) as begin null; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_select_into_stmt : prod {
  string text;
  oracle_select_into_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int k = oracle_int(0, 99);
    string tok = oracle_token();
    if (d6() % 2) {
      out << "declare v integer; begin select " << k
          << " into v from dual";
      if (d6() > 2)
        out << " where " << k << " = " << (k + 1);
      out << "; exception when no_data_found then null; end;";
    } else {
      out << "declare a integer; b varchar2(20); begin select " << k
          << ", '" << tok << "' into a, b from dual";
      if (d6() > 2)
        out << " where " << k << " = " << (k + 1);
      out << "; exception when no_data_found then null; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dual_select_stmt : prod {
  string text;
  oracle_dual_select_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int k = oracle_int(0, 99);
    string tok = oracle_ascii_token();
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    string num = oracle_number_literal();
    switch (d6() % 6) {
    case 0:
      out << "select rownum, sysdate, systimestamp from dual"
          << " where rownum <= " << (k % 5 + 1);
      break;
    case 1:
      out << "select nvl(cast(null as integer), " << oracle_small_number()
          << "), decode(" << oracle_small_number() << ", 0, 'a', 'b'), to_char("
          << oracle_small_number() << "), to_number('" << num
          << "') from dual";
      break;
    case 2:
      out << "select cast(" << oracle_small_number() << " as number(10,2)),"
          << " cast(" << oracle_string_literal() << " as varchar2(100)) from dual";
      break;
    case 3:
      out << "select rownum from dual where exists"
          << " (select " << num << " from dual)";
      break;
    case 4:
      out << "select nvl2(cast(null as integer), 'a', 'b'),"
          << " case when regexp_like('abc" << k
          << "', '[0-9]+') then 1 else 0 end,"
          << " extract(year from date '" << date << "'), vsize("
          << oracle_string_literal() << ") from dual";
      break;
    default:
      out << "select to_date('" << date << "', 'YYYY-MM-DD'),"
          << " to_timestamp('" << ts << "', 'YYYY-MM-DD HH24:MI:SS'),"
          << " from_tz(timestamp '" << ts << "', 'UTC') from dual";
      break;
    }
    text = oracle_vary_select(out.str());
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_block_stmt : prod {
  package_proc *pp = 0;
  vector<string> parms;
  oracle_package_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes)
      parms.push_back(oracle_call_arg_literal(at));
  }
  virtual void out(ostream &out) {
    out << "begin " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << "); end;";
  }
};

struct oracle_pkg_random_func_stmt : prod {
  string text;
  oracle_pkg_random_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int a = oracle_int(1, 500);
    int b = oracle_int(a + 1, a + 500);
    int len = oracle_int(1, 24);
    string opt1 = oracle_pick({"U", "L", "X", "A"});
    string opt2 = oracle_pick({"U", "L", "X", "A"});
    vector<string> exprs;
    switch (d6() % 5) {
    case 0:
      exprs = {"dbms_random.normal()", "dbms_random.random()",
               "dbms_random.value()"};
      break;
    case 1:
      exprs = {"dbms_random.value(" + to_string(a) + ", " + to_string(b) + ")",
               "cast(dbms_random.value(" + to_string(a) + ", " + to_string(b) +
                 ") as number(10,2))"};
      break;
    case 2:
      exprs = {"dbms_random.string('" + opt1 + "', " + to_string(len) + ")",
               "dbms_random.string('" + opt2 + "', " +
                 to_string(oracle_int(1, 24)) + ")"};
      break;
    case 3:
      exprs = {"dbms_random.normal()",
               "dbms_random.string('" + opt1 + "', " + to_string(len) + ")",
               "dbms_random.value(" + to_string(a) + ", " + to_string(b) + ")"};
      break;
    default:
      exprs = {"dbms_random.random()", "dbms_random.value()",
               "dbms_random.value(" + to_string(a) + ", " + to_string(b) + ")"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_diag_func_stmt : prod {
  string text;
  oracle_pkg_diag_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string w1 = oracle_pick({"alpha", "beta", "gamma", "sqlsmith", "oracle",
                             "  spaced  ", "it's", "中文", "a'b'c", ""});
    string w2 = oracle_pick({"delta", "eps", "zeta", "omega", "theta",
                             "中文测试", "42", " ", "x'y"});
    string w1s = oracle_sql_string(w1);
    string w2s = oracle_sql_string(w2);
    string url = oracle_pick({"http://x y/z?a=b&c=d",
                              "https://a b/c?k=v&m=n",
                              "http://example.test/a b?x=1",
                              "http://x/a?q=中文 空格",
                              "http://it's/a b?q=1"});
    string esc = oracle_pick({"http://x%20y/z%3Fa%3Db", "a%2Fb",
                              "hello%20world", "a%20b%26c",
                              "%E4%B8%AD%E6%96%87"});
    string urls = oracle_sql_string(url);
    string escs = oracle_sql_string(esc);
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"dbms_utility.format_error_backtrace()",
               "dbms_utility.format_error_stack()",
               "dbms_utility.format_call_stack()"};
      break;
    case 1:
      exprs = {"utl_match.edit_distance(" + w1s + ", " + w2s + ")",
               "utl_match.edit_distance_similarity(" + w1s + ", " + w2s + ")",
               "utl_match.jaro_winkler(" + w1s + ", " + w2s + ")",
               "utl_match.jaro_winkler_similarity(" + w1s + ", " + w2s + ")"};
      break;
    case 2:
      // Oracle SQL cannot pass a PL/SQL BOOLEAN literal to UTL_URL.ESCAPE;
      // use the one-argument default-boolean overload in SELECT statements.
      exprs = {"utl_url.escape(" + urls + ")",
               "utl_url.unescape(" + escs + ", 'UTF8')",
               "utl_url.unescape(" + escs + ")"};
      break;
    default:
      exprs = {"dbms_utility.format_error_backtrace()",
               "utl_match.edit_distance(" + w1s + ", " + w2s + ")",
               "utl_match.jaro_winkler(" + w1s + ", " + w2s + ")",
               "utl_url.escape(" + urls + ")",
               "utl_url.unescape(" + escs + ", 'UTF8')"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_raw_func_stmt : prod {
  string text;
  oracle_pkg_raw_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string val = oracle_sql_string(oracle_pick(
        {"abc", "sqlsmith", "oracle", "raw_value", "", " ", "it's",
         "中文", "0123456789"}));
    vector<string> exprs;
    switch (d6() % 3) {
    case 0:
      exprs = {"utl_raw.cast_to_raw(" + val + ")"};
      break;
    case 1:
      exprs = {"utl_encode.base64_encode(utl_raw.cast_to_raw(" + val + "))"};
      break;
    default:
      exprs = {"utl_raw.cast_to_raw(" + val + ")",
               "utl_encode.base64_encode(utl_raw.cast_to_raw(" + val + "))",
               "utl_encode.base64_decode(utl_encode.base64_encode("
               "utl_raw.cast_to_raw(" + val + ")))"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_safe_call_stmt : prod {
  string text;
  oracle_pkg_safe_call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_token();
    int k = oracle_int(1, 10000);
    vector<string> calls = {
      "dbms_output.enable(" + to_string(k) + ")",
      "dbms_output.disable()",
      "dbms_output.put_line('" + tok + "')",
      "dbms_output.put('" + tok + "')",
      "dbms_output.new_line()",
      "dbms_random.initialize(" + to_string(k) + ")",
      "dbms_random.seed(cast(" + to_string(k) + " as number))",
      "dbms_random.seed(cast('" + tok + "' as varchar2(12)))",
      "dbms_random.terminate()",
      "dbms_session.set_context('sqlsmith_ns', 'attr_" + tok + "', '" + tok + "')",
      "dbms_session.clear_context('sqlsmith_ns', 'attr_" + tok + "')",
      "dbms_session.clear_all_context('sqlsmith_ns')",
      "dbms_session.reset_package()",
      "dbms_lock.sleep(0)",
      "utl_file.fclose_all()",
      "dbms_scheduler.purge_log(0)",
      "dbms_transaction.read_only()",
      "dbms_transaction.read_write()"
    };
    text = "call " + oracle_pick(calls);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_state_block_stmt : prod {
  string text;
  oracle_pkg_state_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_token();
    int hour = oracle_int(0, 23);
    int k = oracle_int(100, 5000);
    ostringstream out;
    switch (d6() % 6) {
    case 0:
      out << "declare line text; st integer; begin dbms_output.enable(" << k
          << "); dbms_output.put_line('" << tok
          << "'); dbms_output.get_line(line, st); dbms_output.disable(); end;";
      break;
    case 1:
      out << "declare l text[]; n integer := 2; begin dbms_output.enable(" << k
          << "); dbms_output.put_line('" << tok
          << "'); dbms_output.put_line('" << tok
          << "_2'); dbms_output.get_lines(l, n); dbms_output.disable(); end;";
      break;
    case 2:
      out << "declare h text; r int; begin dbms_lock.allocate_unique("
          << "'sqlsmith_lock_" << tok << "', h); r := dbms_lock.request(h, 4, 0);"
          << " r := dbms_lock.release(h); end;";
      break;
    case 3:
      out << "declare d timestamptz; begin "
          << "dbms_scheduler.evaluate_calendar_string("
          << "'FREQ=DAILY;BYHOUR=" << hour << "', "
          << "timestamptz '2024-01-01 00:00:00+00', "
          << "timestamptz '2024-01-01 00:00:00+00', d); end;";
      break;
    case 4:
      out << "declare f utl_file.file_type; b boolean; begin b := "
          << "utl_file.is_open(f); utl_file.fclose_all(); end;";
      break;
    default:
      out << "begin dbms_session.set_context('sqlsmith_ns', 'attr_" << tok
          << "', '" << tok << "'); dbms_session.clear_context('sqlsmith_ns',"
          << " 'attr_" << tok << "'); dbms_session.reset_package(); end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_conversion_stmt : prod {
  string text;
  oracle_func_conversion_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(0, 9999);
    string num = oracle_number_literal();
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    vector<string> exprs;
    switch (d6() % 5) {
    case 0:
      exprs = {"to_char(date '" + date + "', 'YYYY-MM-DD')",
               "to_char(cast(" + oracle_small_number() + " as number))",
               "to_char(timestamp '" + ts + "', 'YYYY-MM-DD HH24:MI:SS')"};
      break;
    case 1:
      exprs = {"to_number('" + num + "')", "to_number('3.14')",
               "to_number(cast(" + to_string(k) + " as number))"};
      break;
    case 2:
      exprs = {"to_date('" + date + "', 'YYYY-MM-DD')",
               "to_date('" + date.substr(0, 4) + date.substr(5, 2) +
                 date.substr(8, 2) + "', 'YYYYMMDD')"};
      break;
    case 3:
      exprs = {"to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS')",
               "to_timestamp_tz('" + ts +
                 " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')"};
      break;
    default:
      exprs = {"to_date('" + date + "', 'YYYY-MM-DD')",
               "to_char(to_date('" + date + "', 'YYYY-MM-DD'), 'YYYY')",
               "to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS')"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_datetime_tz_stmt : prod {
  string text;
  oracle_func_datetime_tz_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k1 = oracle_int(1, 12);
    int k2 = oracle_int(1, 24);
    string date = oracle_date_literal();
    string nextdate = oracle_date_literal_safe();
    string ts = oracle_timestamp_literal();
    string sfts = oracle_timestamp_literal_safe();
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"trunc(date '" + date + "')",
               "trunc(timestamp '" + ts + "')",
               "next_day(date '" + nextdate + "', 'MONDAY')",
               "next_day(date '" + nextdate + "', 1)",
               "extract(year from date '" + date + "')",
               "extract(month from date '" + date + "')",
               "extract(day from date '" + date + "')"};
      break;
    case 1:
      exprs = {"new_time(timestamp '" + sfts + "', 'PST', 'EST')",
               "from_tz(timestamp '" + sfts + "', 'UTC')",
               "sys_extract_utc(to_timestamp_tz('" + sfts +
                 " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM'))"};
      break;
    case 2:
      exprs = {"to_yminterval('1-2')",
               "numtoyminterval(" + to_string(k1) + ", 'YEAR')",
               "to_dsinterval('1 02:03:04')",
               "numtodsinterval(" + to_string(k2) + ", 'DAY')",
               "numtodsinterval(" + to_string(k2) + ", 'HOUR')"};
      break;
    default:
      exprs = {"trunc(date '" + date + "')",
               "next_day(date '" + nextdate + "', 'SUNDAY')",
               "from_tz(timestamp '" + sfts + "', 'UTC')",
               "numtoyminterval(" + to_string(k1) + ", 'MONTH')",
               "numtodsinterval(" + to_string(k2) + ", 'MINUTE')"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_regexp_conditional_stmt : prod {
  string text;
  oracle_func_regexp_conditional_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(-99, 99);
    string word = oracle_pick({"abc123", "xy9z8", "a1b2c3", "hello42",
                               "", "  a1 b2  ", "it's 42", "中文42"});
    string raw = oracle_ascii_token();
    string tok = raw;
    string wlit = oracle_sql_string(word);
    vector<string> exprs;
    switch (d6() % 3) {
    case 0:
      exprs = {"case when regexp_like(" + wlit + ", '[0-9]+') then 1 else 0 end",
               "case when regexp_like(" + wlit + ", 'A', 'i') then 1 else 0 end",
               "regexp_substr(" + wlit + ", '[0-9]+')",
               "regexp_substr(" + wlit + ", '[0-9]+', 1, 1)",
               "regexp_instr(" + wlit + ", '[0-9]+')",
               "regexp_instr(" + wlit + ", '[0-9]+', 1, 1)",
               "regexp_replace(" + wlit + ", '[0-9]+', 'X')",
               "regexp_replace(" + wlit + ", '[0-9]+', 'X', 1, 0, 'i')",
               "regexp_count(" + wlit + ", '[0-9]')",
               "regexp_count(" + wlit + ", '[0-9]', 1, 'i')"};
      break;
    case 1:
      exprs = {"nvl(cast(null as integer), " + oracle_small_number() + ")",
               "nvl(cast(" + to_string(k) + " as integer), 7)",
               "nvl2(cast(null as integer), 'a', 'b')",
               "nvl2(cast(" + to_string(k) + " as integer), 'a', 'b')",
               "decode(" + to_string(k) + ", 0, 'a', 1, 'b', 'c')",
               "decode(null, 0, 'a', 'z')",
               "vsize(" + oracle_sql_string(tok) + ")"};
      break;
    default:
      exprs = {"case when regexp_like(" + wlit + ", '[a-z]+') then 1 else 0 end",
               "regexp_count(" + wlit + ", '[a-z]')",
               "nvl(cast(null as integer), " + oracle_small_number() + ")",
               "nvl2(cast(" + to_string(k) + " as integer), " +
                 oracle_sql_string(tok) + ", 'b')",
               "decode(" + to_string(k) + ", 0, 'a', 'b')"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_sys_function_matrix_stmt : prod {
  string text;
  oracle_sys_function_matrix_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string w1 = oracle_pick({"abc123", "xy9z8", "a1b2c3", "hello42", "raw_value"});
    string w2 = oracle_pick({"abc124", "xy9z9", "a1b2c4", "hello43", "raw_value"});
    string w1s = oracle_sql_string(w1);
    string w2s = oracle_sql_string(w2);
    string raw = "sys.utl_raw.cast_to_raw(" + w1s + ")";
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"sys.utl_raw.cast_to_varchar2(" + raw + ")",
               "sys.utl_raw.length(" + raw + ")",
               "sys.utl_raw.substr(" + raw + ", 2, 3)",
               "sys.utl_raw.reverse(" + raw + ")",
               "rawtohex(" + raw + ")"};
      break;
    case 1:
      exprs = {"sys.utl_match.edit_distance(" + w1s + ", " + w2s + ")",
               "sys.utl_match.edit_distance_similarity(" + w1s + ", " + w2s + ")",
               "sys.utl_match.jaro_winkler(" + w1s + ", " + w2s + ")",
               "sys.utl_match.jaro_winkler_similarity(" + w1s + ", " + w2s + ")"};
      break;
    case 2:
      exprs = {"rawtohex(sys.utl_encode.base64_encode(" + raw + "))",
               "sys.utl_raw.cast_to_varchar2(sys.utl_encode.base64_decode("
               "sys.utl_encode.base64_encode(" + raw + ")))",
               "rawtohex(sys.utl_encode.base64_decode(hextoraw('59574A6A')))",
               "rawtohex(sys.utl_encode.base64_decode("
               "sys.utl_encode.base64_encode(" + raw + ")))"};
      break;
    default:
      exprs = {"rawtohex(sys.utl_raw.bit_and(" + raw +
                   ", sys.utl_raw.cast_to_raw('0F')))",
               "rawtohex(sys.utl_raw.bit_or(" + raw +
                   ", sys.utl_raw.cast_to_raw('0F')))",
               "rawtohex(sys.utl_raw.bit_xor(" + raw +
                   ", sys.utl_raw.cast_to_raw('0F')))",
               "rawtohex(sys.utl_raw.convert(" + raw +
                   ", 'US7ASCII', 'US7ASCII'))"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs));
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_sys_extra_stmt : prod {
  string text;
  oracle_func_sys_extra_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(-999, 999);
    string word = oracle_pick({"abcdef", "xyz123", "sqlsmith", "oracle",
                               "abc def", "a'b", "中文abc"});
    string pattern = oracle_pick({"a", "b", "1", "x", "'", "中"});
    string hex = oracle_pick({"616263", "4142", "deadbeef", "00ff10",
                              "aBcD", "0", "616263646566"});
    string date1 = oracle_date_literal();
    string date2 = oracle_date_literal();
    string ws = oracle_sql_string(word);
    string ps = oracle_sql_string(pattern);
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"instrb(" + ws + ", " + ps + ")",
               "instrb(" + ws + ", " + ps + ", 2)",
               "instrb(" + ws + ", " + ps + ", 1, 2)",
               "substrb(" + ws + ", 2)",
               "substrb(" + ws + ", 2, 3)"};
      break;
    case 1:
      exprs = {"to_binary_double('" + to_string(k) + ".5')",
               "to_binary_double(cast(" + to_string(k) + " as number))",
               "to_binary_float('" + to_string(k) + ".25')",
               "to_binary_float(cast(" + to_string(k) + " as number))",
               "hextoraw('" + hex + "')"};
      break;
    case 2:
      exprs = {"months_between(date '" + date1 + "', date '" + date2 + "')",
               "months_between(date '" + date2 + "', date '" + date1 + "')",
               "tz_offset('UTC')", "tz_offset('+08:00')",
               "tz_offset('-05:30')"};
      break;
    default:
      exprs = {"extractvalue(xmltype('<a><b>1</b></a>'), '/a/b')",
               "appendchildxml(xmltype('<a/>'), '/a', xmltype('<b/>'))",
               "deletexml(xmltype('<a><b/></a>'), '/a/b')",
               "updatexml(xmltype('<a><b>1</b></a>'), '/a/b/text()', '2')",
               "insertchildxml(xmltype('<a><b/></a>'), '/a', 'c', xmltype('<c/>'))",
               "insertchildxmlafter(xmltype('<a><b/></a>'), '/a/b', 'c', xmltype('<c/>'))",
               "insertxmlbefore(xmltype('<a><b/></a>'), '/a/b', xmltype('<c/>'))"};
      break;
    }
    text = oracle_vary_select(oracle_select(exprs), false);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pct_type_stmt : prod {
  string text;
  oracle_pct_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "declare v dual.dummy%type; r dual%rowtype; n integer := " << k
          << "; begin select dummy into v from dual; select * into r from dual; end;";
      break;
    case 1:
      out << "declare r dual%rowtype; begin select * into r from dual;"
          << " exception when no_data_found then null; end;";
      break;
    default:
      out << "declare r dual%rowtype; v dual.dummy%type; begin"
          << " select * into r from dual; v := r.dummy; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_record_type_stmt : prod {
  string text;
  oracle_record_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    string tok = oracle_token();
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "declare type rt is record (a integer, b text); r rt; begin"
          << " r.a := " << k << "; r.b := '" << tok << "'; end;";
      break;
    case 1:
      out << "declare type rt is record (a integer, b varchar2(20), c date);"
          << " r rt; begin r.a := " << k << "; r.b := '" << tok
          << "'; r.c := date '" << oracle_date_literal() << "'; end;";
      break;
    default:
      out << "declare type rt is record (a integer, b varchar2(20));"
          << " r1 rt; r2 rt; begin r1.a := " << k << "; r1.b := '" << tok
          << "'; r2 := r1; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_exception_block_stmt : prod {
  string text;
  oracle_exception_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_token();
    int k = oracle_int(0, 99);
    ostringstream out;
    switch (d6() % 5) {
    case 0:
      out << "declare e exception; begin raise e; exception when e then null; end;";
      break;
    case 1:
      out << "begin raise exception '" << tok
          << "'; exception when others then null; end;";
      break;
    case 2:
      out << "declare e exception; pragma exception_init(e, -20001); begin"
          << " raise e; exception when e then null; end;";
      break;
    case 3:
      out << "begin begin raise exception '" << tok
          << "'; exception when others then raise; end;"
          << " exception when others then null; end;";
      break;
    default:
      out << "declare v integer; begin select " << k
          << " into v from dual where 1 = 2; exception when no_data_found then null; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_control_stmt : prod {
  string text;
  oracle_plsql_control_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(0, 9);
    int n = oracle_int(2, 5);
    ostringstream out;
    switch (d6() % 4) {
    case 0:
      out << "declare v integer := " << (k % 3)
          << "; begin case v when 0 then null; when 1 then null;"
          << " when 2 then null; else null; end case; end;";
      break;
    case 1:
      out << "begin for i in reverse 1.." << n << " loop null; end loop; end;";
      break;
    case 2:
      out << "begin begin declare v integer := " << k
          << "; begin v := v + " << n << "; end;"
          << " exception when others then null; end; end;";
      break;
    default:
      out << "declare v integer := " << k
          << "; begin if v < 0 then null; elsif v = 0 then null;"
          << " elsif v < 5 then null; else null; end if; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_outer_join_stmt : prod {
  string text;
  oracle_outer_join_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 5);
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "select t1.dummy d1, t2.dummy d2 from dual t1, dual t2"
          << " where t1.dummy = t2.dummy(+) and rownum <= " << k;
      break;
    case 1:
      out << "select t1.dummy d1, t2.v d2 from dual t1, "
          << "(select 'X' v from dual union all select 'Y' from dual) t2"
          << " where t1.dummy = t2.v(+) and rownum <= " << k;
      break;
    default:
      out << "select t1.x, t2.y from (select 1 x from dual) t1, "
          << "(select 1 y from dual union all select 2 from dual) t2"
          << " where t1.x = t2.y(+) and rownum <= " << k;
      break;
    }
    text = oracle_vary_select(out.str());
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_state_stmt : prod {
  string text;
  oracle_package_state_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg_st");
    int k = oracle_int(1, 99);
    int k2 = oracle_int(1, 99);
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "create or replace package " << name
          << " as gv integer := " << k
          << "; function f return integer; end;"
          << " create or replace package body " << name
          << " as function f return integer is begin return gv; end;"
          << " begin gv := " << k2 << "; end;";
      break;
    case 1:
      out << "create or replace package " << name
          << " as type rt is record (a integer, b varchar2(20));"
          << " function f return integer; end;"
          << " create or replace package body " << name
          << " as function f return integer is r rt; begin r.a := " << k
          << "; r.b := '" << oracle_token() << "'; return r.a; end; end;";
      break;
    default:
      out << "create or replace package " << name
          << " as procedure p_noarg; procedure p_int(i integer);"
          << " procedure p_txt(t varchar2); function f return integer; end;"
          << " create or replace package body " << name
          << " as procedure p_noarg is begin null; end;"
          << " procedure p_int(i integer) is begin null; end;"
          << " procedure p_txt(t varchar2) is begin null; end;"
          << " function f return integer is begin return " << k << "; end; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_connect_by_stmt : prod {
  string text;
  oracle_connect_by_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(1, 5);
    ostringstream out;
    switch (oracle_int(0, 3)) {
    case 0:
      out << "select level, dummy from dual connect by level <= " << n;
      break;
    case 1:
      out << "select level, x from (select 'A' x, cast(null as varchar2(10)) p"
          << " from dual union all select 'B','A' from dual union all"
          << " select 'C','B' from dual) start with p is null"
          << " connect by prior x = p and level <= " << n;
      break;
    case 2:
      out << "select level, sys_connect_by_path(x, '/') from"
          << " (select 'A' x, cast(null as varchar2(10)) p from dual"
          << " union all select 'B','A' from dual union all"
          << " select 'C','B' from dual) start with p is null"
          << " connect by prior x = p and level <= " << n;
      break;
    default:
      out << "select level from (select 1 p, 2 c from dual union all"
          << " select 2, 3 from dual) start with p = 1"
          << " connect by prior c = p and level <= " << n;
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_minus_stmt : prod {
  string text;
  oracle_minus_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "select " << oracle_small_number() << " from dual minus select "
          << oracle_small_number() << " from dual";
      break;
    case 1:
      out << "select " << oracle_small_number() << " from dual minus select "
          << oracle_small_number() << " from dual order by 1";
      break;
    default:
      out << "select dummy from dual minus select 'X' from dual";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_create_synonym_stmt : prod {
  string text;
  oracle_create_synonym_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_syn");
    text = string("create or replace synonym ") + name + " for dual";
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_insert_all_stmt : prod {
  string text;
  oracle_insert_all_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    string tbl = oracle_name(s, "sqlsmith_ins");
    string ddl = "create table " + tbl +
                 "(id number, name varchar2(10))";
    string dml;
    switch (oracle_int(0, 2)) {
    case 0:
      dml = "insert all into " + tbl + "(id, name) values (" +
            to_string(k) + ", ''x'') into " + tbl +
            "(id, name) values (" + to_string(k + 1) +
            ", ''y'') select 1 from dual";
      break;
    case 1:
      dml = "insert all when 1 = 1 then into " + tbl +
            "(id, name) values (id, ''pos'') select " +
            to_string(k) + " id from dual";
      break;
    default:
      dml = "insert first when 1 = 1 then into " + tbl +
            "(id, name) values (id, ''first'') select " +
            to_string(k) + " id from dual";
      break;
    }
    string drop = "drop table " + tbl;
    text = "begin execute immediate '" + ddl + "'; execute immediate '" +
           dml + "'; execute immediate '" + drop +
           "'; exception when others then begin execute immediate '" + drop +
           "'; exception when others then null; end; end;";
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_bulk_collect_stmt : prod {
  string text;
  oracle_bulk_collect_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(1, 4);
    ostringstream out;
    out << "declare type t is table of integer; v t; begin select "
        << oracle_small_number() << " bulk collect into v from (select 1 x from dual";
    for (int i = 1; i < n; ++i)
      out << " union all select " << (i + 1) << " from dual";
    out << "); end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_forall_stmt : prod {
  string text;
  oracle_forall_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int a = oracle_int(-9, 9), b = oracle_int(-9, 9);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "declare type t is table of integer; v t := t(" << a << ", "
          << b << "); begin forall i in 1 .. v.count null; end;";
      break;
    case 1:
      out << "declare type t is table of integer; v t := t(" << a << ");"
          << " begin forall i in indices of v null; end;";
      break;
    default:
      out << "declare type t is table of integer; v t := t(" << a << ", "
          << b << "); begin forall i in 1 .. v.count execute immediate"
          << " 'select 1 from dual'; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_varray_stmt : prod {
  string text;
  oracle_varray_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(1, 4);
    ostringstream out;
    out << "declare type a is varray(" << n << ") of integer; v a := a("
        << oracle_small_number() << ", " << oracle_small_number()
        << "); begin null; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_nested_table_stmt : prod {
  string text;
  oracle_nested_table_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "declare type a is table of integer; v a := a("
          << oracle_small_number() << ", " << oracle_small_number()
          << "); begin null; end;";
      break;
    case 1:
      out << "declare type a is table of varchar2(20); v a := a('"
          << oracle_ascii_token() << "'); begin null; end;";
      break;
    default:
      out << "declare type a is table of integer index by pls_integer;"
          << " v a; begin v(1) := " << oracle_small_number() << "; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_execute_immediate_stmt : prod {
  string text;
  oracle_execute_immediate_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    ostringstream out;
    switch (oracle_int(0, 3)) {
    case 0:
      out << "begin execute immediate 'select " << k << " from dual'; end;";
      break;
    case 1:
      out << "declare v integer; begin execute immediate 'select " << k
          << " from dual' into v; end;";
      break;
    case 2:
      out << "declare v integer; begin execute immediate 'select :1 from dual'"
          << " into v using " << k << "; end;";
      break;
    default:
      out << "declare type t is table of varchar2(1); v t; begin execute"
          << " immediate 'select dummy from dual' bulk collect into v; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_goto_stmt : prod {
  string text;
  oracle_goto_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string lbl = "l_" + oracle_ascii_token();
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "begin goto " << lbl << "; <<" << lbl << ">> null; end;";
      break;
    case 1:
      out << "declare v integer := " << oracle_int(0, 9) << "; begin if v > 0 then"
          << " goto " << lbl << "; end if; <<" << lbl << ">> null; end;";
      break;
    default:
      out << "begin <<" << lbl << ">> null; goto " << lbl << "; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_autonomous_tx_stmt : prod {
  string text;
  oracle_autonomous_tx_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_auto");
    text = "create or replace procedure " + name +
           " as pragma autonomous_transaction; begin null; end;";
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_raise_exception_using_stmt : prod {
  string text;
  oracle_raise_exception_using_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_ascii_token();
    if (oracle_int(0, 1))
      text = "begin raise exception using message = '" + tok + "'; end;";
    else
      text = "begin raise exception using errnum = -20" +
             to_string(oracle_int(1, 99)) + ", message = '" + tok + "'; end;";
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_predefined_exceptions_stmt : prod {
  string text;
  oracle_predefined_exceptions_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 9);
    ostringstream out;
    switch (oracle_int(0, 4)) {
    case 0:
      out << "begin declare v integer; begin v := " << k
          << " / 0; exception when zero_divide then null; end; end;";
      break;
    case 1:
      out << "begin declare v integer; begin v := cast('x" << k
          << "' as integer); exception when value_error then null; end; end;";
      break;
    case 2:
      out << "begin declare v integer; begin select " << k
          << " into v from dual union all select " << (k + 1)
          << " from dual; exception when too_many_rows then null; end; end;";
      break;
    case 3:
      out << "begin declare v integer; begin select " << k
          << " into v from dual where 1 = 2; exception when no_data_found then null; end; end;";
      break;
    default:
      out << "begin declare v integer; begin v := 1 / 0; exception when others then null; end; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_raise_application_error_stmt : prod {
  string text;
  oracle_raise_application_error_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int code = -20000 - oracle_int(0, 99);
    string tok = oracle_ascii_token();
    if (oracle_int(0, 1))
      text = "begin raise_application_error(" + to_string(code) + ", '" + tok +
             "'); end;";
    else
      text = "begin raise_application_error(" + to_string(code) + ", '" + tok +
             "'); exception when others then null; end;";
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_object_constructor_stmt : prod {
  string text;
  oracle_object_constructor_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_obj");
    int k = oracle_int(-99, 99);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "create or replace type " << name
          << " as object (v integer); select " << name << "(" << k
          << ").v from dual;";
      break;
    case 1:
      out << "select " << name << "(" << k << ").v from dual;";
      break;
    default:
      out << "create or replace type " << name
          << " as object (v integer, member function get_v return integer);"
          << " create or replace type body " << name
          << " as member function get_v return integer is begin return v; end; end;"
          << " select " << name << "(" << k << ").get_v() from dual;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dbms_transaction_savepoint_stmt : prod {
  string text;
  oracle_dbms_transaction_savepoint_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = "sp_" + oracle_ascii_token();
    ostringstream out;
    switch (oracle_int(0, 3)) {
    case 0:
      out << "call dbms_transaction.savepoint('" << name << "')";
      break;
    case 1:
      out << "call dbms_transaction.rollback_savepoint('" << name << "')";
      break;
    case 2:
      out << "begin dbms_transaction.savepoint('" << name
          << "'); dbms_transaction.rollback_savepoint('" << name << "'); end;";
      break;
    default:
      out << "begin dbms_transaction.savepoint('" << name << "'); end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pivot_stmt : prod {
  string text;
  oracle_pivot_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int a = oracle_int(1, 4), b = oracle_int(1, 4);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "select * from (select 1 k, " << a << " v from dual union all"
          << " select 2 k, " << b << " v from dual) pivot(sum(v) for k in (1, 2))";
      break;
    case 1:
      out << "select * from (select " << a << " a, " << b
          << " b from dual) unpivot(v for k in (a, b))";
      break;
    default:
      out << "select * from (select 1 k, " << a << " v, " << b
          << " w from dual) pivot(sum(v) for k in (1))";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_keep_dense_rank_stmt : prod {
  string text;
  oracle_keep_dense_rank_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int a = oracle_int(-99, 99), b = oracle_int(-99, 99);
    ostringstream out;
    out << "select max(x) keep(dense_rank first order by y) from (select "
        << a << " x, " << b << " y from dual union all select " << (a + 1)
        << " x, " << (b - 1) << " y from dual)";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_xmlagg_getclobval_stmt : prod {
  string text;
  oracle_xmlagg_getclobval_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_ascii_token();
    ostringstream out;
    switch (oracle_int(0, 1)) {
    case 0:
      out << "select xmlagg(xmlelement(e, dummy)).getclobval() from dual";
      break;
    default:
      out << "select xmlagg(xmlelement(e, '" << tok
          << "')).getclobval() from dual";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_utl_raw_cast_varchar2_stmt : prod {
  string text;
  oracle_utl_raw_cast_varchar2_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_ascii_token();
    string hex = oracle_ascii_hex(tok);
    vector<string> exprs = {
      "utl_raw.cast_to_varchar2(utl_raw.cast_to_raw(" +
          oracle_sql_string(tok) + "))",
      "utl_raw.cast_to_varchar2(hextoraw('" + hex + "'))",
      "utl_raw.cast_to_raw(" + oracle_sql_string(tok) + ")"
    };
    text = oracle_vary_select(oracle_select(exprs), false);
  }
  virtual void out(ostream &out) { out << text; }
};

int oracle_levenshtein(const string &a, const string &b)
{
  std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
  for (size_t j = 0; j <= b.size(); ++j)
    prev[j] = static_cast<int>(j);
  for (size_t i = 1; i <= a.size(); ++i) {
    cur[0] = static_cast<int>(i);
    for (size_t j = 1; j <= b.size(); ++j) {
      int cost = a[i - 1] == b[j - 1] ? 0 : 1;
      cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
    }
    prev.swap(cur);
  }
  return prev[b.size()];
}

int oracle_count_digits(const string &s)
{
  int n = 0;
  for (char c : s)
    if (c >= '0' && c <= '9')
      ++n;
  return n;
}

string oracle_replace_digits(const string &s, const string &replacement)
{
  string out;
  for (char c : s) {
    if (c >= '0' && c <= '9')
      out += replacement;
    else
      out += c;
  }
  return out;
}

string oracle_first_digit_run(const string &s)
{
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] >= '0' && s[i] <= '9') {
      size_t j = i;
      while (j < s.size() && s[j] >= '0' && s[j] <= '9')
        ++j;
      return s.substr(i, j - i);
    }
  }
  return "";
}

int oracle_first_digit_pos(const string &s)
{
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] >= '0' && s[i] <= '9')
      return static_cast<int>(i) + 1;
  return 0;
}

string oracle_make_checked_condition()
{
  switch (oracle_int(0, 12)) {
  case 0: {
    long long a = oracle_int(-99, 99);
    long long b = oracle_int(-20, 20);
    long long c = oracle_int(0, 9);
    string expr = "((" + to_string(a) + " + (" + to_string(b) + ")) * (" +
                  to_string(c) + "))";
    return oracle_check_equal(expr, to_string((a + b) * c));
  }
  case 1: {
    string k = oracle_small_number();
    switch (oracle_int(0, 5)) {
    case 0:
      return oracle_check_equal("nvl(cast(null as integer), " + k + ")", k);
    case 1:
      return oracle_check_equal("nvl(" + k + ", 7)", k);
    case 2:
      return oracle_check_string("nvl2(cast(null as integer), 'a', 'b')",
                                 "b");
    case 3:
      return oracle_check_string("nvl2(" + k + ", 'a', 'b')", "a");
    case 4:
      return oracle_check_string("decode(" + k +
                                 ", 0, 'a', 1, 'b', 'z')",
                                 k == "0" ? "a" : (k == "1" ? "b" : "z"));
    default:
      return oracle_check_string("decode(cast(null as integer), 0, 'a', 'z')",
                                 "z");
    }
  }
  case 2: {
    string w = oracle_ascii_token();
    string op = oracle_pick({"length", "upper", "lower", "vsize"});
    if (op == "upper") {
      string up = w;
      for (char &c : up) c = static_cast<char>(std::toupper(
          static_cast<unsigned char>(c)));
      return oracle_check_string("upper('" + w + "')", up);
    }
    if (op == "lower") {
      string up = w;
      for (char &c : up) c = static_cast<char>(std::toupper(
          static_cast<unsigned char>(c)));
      string low = up;
      for (char &c : low) c = static_cast<char>(std::tolower(
          static_cast<unsigned char>(c)));
      return oracle_check_string("lower('" + up + "')", low);
    }
    return oracle_check_equal(op + "('" + w + "')",
                              to_string(w.size()));
  }
  case 3: {
    string w = oracle_ascii_token();
    int start = oracle_int(1, max(1, static_cast<int>(w.size()) - 1));
    int len = oracle_int(1, 4);
    string got = w.substr(static_cast<size_t>(start - 1),
                          static_cast<size_t>(len));
    return oracle_check_string("substr('" + w + "', " + to_string(start) +
                               ", " + to_string(len) + ")", got);
  }
  case 4: {
    string w = oracle_ascii_token();
    char needle = w[static_cast<size_t>(oracle_int(0,
        static_cast<int>(w.size()) - 1))];
    int pos = static_cast<int>(w.find(needle)) + 1;
    return oracle_check_equal("instr('" + w + "', '" + string(1, needle) +
                              "')", to_string(pos));
  }
  case 5: {
    string w = oracle_pick({"abc123", "xy9z8", "a1b2c3", "hello42", "A12b34"});
    switch (oracle_int(0, 4)) {
    case 0:
      return oracle_check_equal("regexp_count('" + w + "', '[0-9]')",
                                to_string(oracle_count_digits(w)));
    case 1:
      return oracle_check_string("regexp_replace('" + w + "', '[0-9]', 'X')",
                                 oracle_replace_digits(w, "X"));
    case 2:
      return oracle_check_string("regexp_substr('" + w + "', '[0-9]+')",
                                 oracle_first_digit_run(w));
    case 3:
      return oracle_check_equal("regexp_instr('" + w + "', '[0-9]+')",
                                to_string(oracle_first_digit_pos(w)));
    default:
      return "regexp_like('" + w + "', '[0-9]+')";
    }
  }
  case 6: {
    int k = oracle_int(1, 9999);
    switch (oracle_int(0, 3)) {
    case 0:
      return oracle_check_string("to_char(" + to_string(k) + ", 'FM9999')",
                                 to_string(k));
    case 1:
      return oracle_check_equal("to_number('" + to_string(k) + "')",
                                to_string(k));
    case 2:
      return oracle_check_equal("to_number(' " + to_string(k) + " ')",
                                to_string(k));
    default: {
      string date = oracle_date_literal();
      return oracle_check_equal("to_date('" + date + "', 'YYYY-MM-DD')",
                                "date '" + date + "'");
    }
    }
  }
  case 7: {
    static const char *dates[] = {"1970-01-01", "2000-02-29",
                                  "2023-02-28", "2024-01-31",
                                  "2024-02-29", "2024-12-31",
                                  "2025-06-15"};
    string date = oracle_pick(std::vector<string>(std::begin(dates),
                                                  std::end(dates)));
    oracle_date_parts p = oracle_parse_date(date);
    switch (oracle_int(0, 5)) {
    case 0:
      return oracle_check_string(
          "to_char(trunc(date '" + date + "'), 'YYYY-MM-DD')", date);
    case 1:
      return oracle_check_string(
          "to_char(trunc(date '" + date + "', 'MM'), 'YYYY-MM-DD')",
          oracle_format_date({p.y, p.m, 1}));
    case 2:
      return oracle_check_string(
          "to_char(trunc(date '" + date + "', 'YYYY'), 'YYYY-MM-DD')",
          oracle_format_date({p.y, 1, 1}));
    case 3: {
      static const char *names[] = {"MONDAY", "TUESDAY", "WEDNESDAY",
                                    "THURSDAY", "FRIDAY", "SATURDAY", "SUNDAY"};
      int idx = oracle_int(0, 6);
      return oracle_check_string(
          "to_char(next_day(date '" + date + "', '" + names[idx] +
          "'), 'YYYY-MM-DD')", oracle_next_day(date, idx));
    }
    case 4: {
      static const int month_choices[] = {-12, -1, 0, 1, 2, 12};
      int months = month_choices[oracle_int(0, 5)];
      return oracle_check_string(
          "to_char(add_months(date '" + date + "', " + to_string(months) +
          "), 'YYYY-MM-DD')", oracle_add_months(date, months));
    }
    default:
      return oracle_check_equal(
          "extract(year from date '" + date + "')", to_string(p.y));
    }
  }
  case 8: {
    string a = oracle_ascii_token();
    string b = oracle_ascii_token();
    return oracle_check_equal(
        "utl_match.edit_distance('" + a + "', '" + b + "')",
        to_string(oracle_levenshtein(a, b)));
  }
  case 9: {
    string w = oracle_ascii_token();
    char needle = w[static_cast<size_t>(oracle_int(0,
        static_cast<int>(w.size()) - 1))];
    int pos = static_cast<int>(w.find(needle)) + 1;
    switch (oracle_int(0, 2)) {
    case 0:
      return oracle_check_equal("instrb('" + w + "', '" +
                                string(1, needle) + "')", to_string(pos));
    case 1: {
      int start = oracle_int(2, static_cast<int>(w.size()));
      int len = oracle_int(1, 3);
      return oracle_check_string("substrb('" + w + "', " + to_string(start) +
                                 ", " + to_string(len) + ")",
                                 w.substr(static_cast<size_t>(start - 1),
                                          static_cast<size_t>(len)));
    }
    default:
      return oracle_check_equal("vsize('" + w + "')",
                                to_string(w.size()));
    }
  }
  case 10: {
    string k = oracle_small_number();
    return oracle_check_is_null("nullif(" + k + ", " + k + ")");
  }
  case 11: {
    string tok = oracle_ascii_token();
    return oracle_check_string("rawtohex(utl_raw.cast_to_raw('" + tok + "'))",
                               oracle_ascii_hex(tok));
  }
  default: {
    string ts = oracle_timestamp_literal();
    return oracle_check_string(
        "to_char(to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS'),"
        " 'YYYY-MM-DD HH24:MI:SS')", ts);
  }
  }
}

string oracle_check_query_varied(const vector<string> &conditions)
{
  string base = oracle_check_query(conditions);
  switch (oracle_int(0, 2)) {
  case 0:
    return base;
  case 1:
    return "select * from (" + base + ") q";
  default: {
    size_t pos = base.rfind(" from dual");
    if (pos != string::npos)
      base.replace(pos, string(" from dual").size(), " from base");
    return "with base as (select 1 x from dual) " + base;
  }
  }
}

struct oracle_expr_selfcheck_stmt : prod {
  string text;
  oracle_expr_selfcheck_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<string> conditions;
    int n = oracle_int(1, 4);
    for (int i = 0; i < n; ++i)
      conditions.push_back(oracle_make_checked_condition());
    text = oracle_check_query_varied(conditions);
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_qrow {
  long long x = 0;
  long long y = 0;
  string s;
  long long g = 1;
};

bool oracle_row_less(const oracle_qrow &a, const oracle_qrow &b)
{
  return std::tie(a.x, a.y, a.s, a.g) < std::tie(b.x, b.y, b.s, b.g);
}

string oracle_structured_query_text()
{
  static const long long xs[] = {-1000000, -2147, -42, -1, 0, 1, 2, 7,
                                 42, 997, 1000000};
  static const char *ss[] = {"alpha", "beta", "gamma", "delta", "epsilon",
                             "zeta", "sqlsmith", "oracle", "x1", "zz9"};
  int nrows = oracle_int(2, 6);
  vector<oracle_qrow> rows;
  for (int i = 0; i < nrows; ++i) {
    oracle_qrow r;
    r.x = xs[oracle_int(0, static_cast<int>(sizeof(xs) / sizeof(xs[0])) - 1)];
    r.y = xs[oracle_int(0, static_cast<int>(sizeof(xs) / sizeof(xs[0])) - 1)];
    r.s = ss[oracle_int(0, static_cast<int>(sizeof(ss) / sizeof(ss[0])) - 1)];
    r.g = oracle_int(1, 3);
    rows.push_back(r);
  }
  ostringstream base;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      base << " union all ";
    base << "select " << rows[i].x << ", " << rows[i].y << ", '"
         << rows[i].s << "', " << rows[i].g << " from dual";
  }
  string cur = "select x, y, s, g from q";
  int alias = 0;
  int unions = 0;
  int steps = oracle_int(1, 4);
  for (int step = 0; step < steps; ++step) {
    int kind = oracle_int(0, 8);
    switch (kind) {
    case 0:
    case 1: {
      // Predicate filter with random column/operator/literal.
      int col = oracle_int(0, 3);
      long long lit = xs[oracle_int(0, static_cast<int>(
          sizeof(xs) / sizeof(xs[0])) - 1)];
      int op = oracle_int(0, 5);
      static const char *ops[] = {" = ", " <> ", " < ", " <= ", " > ", " >= "};
      string opstr = ops[op];
      string colname = col == 0 ? "x" : col == 1 ? "y" :
                       col == 2 ? "s" : "g";
      if (col == 2) {
        string slit = ss[oracle_int(0, static_cast<int>(
            sizeof(ss) / sizeof(ss[0])) - 1)];
        string cond = "t" + to_string(++alias) + ".s " +
                      (op % 2 ? " = " : " <> ") + oracle_sql_string(slit);
        vector<oracle_qrow> kept;
        for (auto &r : rows)
          if (op % 2 ? (r.s == slit) : (r.s != slit))
            kept.push_back(r);
        cur = "select x, y, s, g from (" + cur + ") t" +
              to_string(alias) + " where " + cond;
        rows.swap(kept);
      } else {
        string cond = "t" + to_string(++alias) + "." + colname + opstr +
                      to_string(lit);
        vector<oracle_qrow> kept;
        for (auto &r : rows) {
          long long v = col == 0 ? r.x : col == 1 ? r.y : r.g;
          bool ok = op == 0 ? v == lit : op == 1 ? v != lit :
                    op == 2 ? v < lit : op == 3 ? v <= lit :
                    op == 4 ? v > lit : v >= lit;
          if (ok)
            kept.push_back(r);
        }
        cur = "select x, y, s, g from (" + cur + ") t" +
              to_string(alias) + " where " + cond;
        rows.swap(kept);
      }
      break;
    }
    case 2: {
      int col = oracle_int(0, 2);
      string colname = col == 0 ? "x" : col == 1 ? "y" : "g";
      long long a = xs[oracle_int(0, static_cast<int>(
          sizeof(xs) / sizeof(xs[0])) - 1)];
      long long b = xs[oracle_int(0, static_cast<int>(
          sizeof(xs) / sizeof(xs[0])) - 1)];
      if (a > b)
        std::swap(a, b);
      vector<long long> vals = {a, b,
          xs[oracle_int(0, static_cast<int>(sizeof(xs) / sizeof(xs[0])) - 1)]};
      ostringstream cond;
      for (size_t i = 0; i < vals.size(); ++i) {
        if (i) cond << ", ";
        cond << vals[i];
      }
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        long long v = col == 0 ? r.x : col == 1 ? r.y : r.g;
        if (std::find(vals.begin(), vals.end(), v) != vals.end())
          kept.push_back(r);
      }
      int in_alias = ++alias;
      cur = "select x, y, s, g from (" + cur + ") t" + to_string(in_alias) +
            " where t" + to_string(in_alias) + "." + colname + " in (" +
            cond.str() + ")";
      rows.swap(kept);
      break;
    }
    case 3: {
      cur = "select distinct x, y, s, g from (" + cur + ") t" +
            to_string(++alias);
      std::sort(rows.begin(), rows.end(), oracle_row_less);
      rows.erase(std::unique(rows.begin(), rows.end(),
          [](const oracle_qrow &a, const oracle_qrow &b) {
            return std::tie(a.x, a.y, a.s, a.g) ==
                   std::tie(b.x, b.y, b.s, b.g);
          }), rows.end());
      break;
    }
    case 4:
    case 5: {
      int col = oracle_int(0, 3);
      string colname = col == 0 ? "x" : col == 1 ? "y" :
                       col == 2 ? "s" : "g";
      bool desc = oracle_int(0, 1) != 0;
      std::sort(rows.begin(), rows.end(),
          [&](const oracle_qrow &a, const oracle_qrow &b) {
        int cmp = 0;
        if (col == 0) cmp = a.x < b.x ? -1 : (a.x > b.x ? 1 : 0);
        else if (col == 1) cmp = a.y < b.y ? -1 : (a.y > b.y ? 1 : 0);
        else if (col == 2) cmp = a.s < b.s ? -1 : (a.s > b.s ? 1 : 0);
        else cmp = a.g < b.g ? -1 : (a.g > b.g ? 1 : 0);
        if (cmp == 0)
          return oracle_row_less(a, b);
        return desc ? cmp > 0 : cmp < 0;
      });
      int fetch_n = oracle_int(1, max(1, static_cast<int>(rows.size()) + 2));
      int a = ++alias;
      if (kind == 4) {
        if (fetch_n < static_cast<int>(rows.size()))
          rows.resize(static_cast<size_t>(fetch_n));
        cur = "select x, y, s, g from (" + cur + ") t" + to_string(a) +
              " order by " + colname + (desc ? " desc" : "") +
              ", x, y, s, g fetch first " + to_string(fetch_n) +
              " rows only";
      } else {
        int offset = oracle_int(0, max(0, static_cast<int>(rows.size())));
        if (offset >= static_cast<int>(rows.size()))
          rows.clear();
        else
          rows.erase(rows.begin(), rows.begin() + offset);
        if (fetch_n < static_cast<int>(rows.size()))
          rows.resize(static_cast<size_t>(fetch_n));
        cur = "select x, y, s, g from (" + cur + ") t" + to_string(a) +
              " order by " + colname + (desc ? " desc" : "") +
              ", x, y, s, g offset " + to_string(offset) +
              " rows fetch next " + to_string(fetch_n) + " rows only";
      }
      break;
    }
    case 6: {
      if (unions == 0 && rows.size() <= 12) {
        ++unions;
        cur = "select x, y, s, g from (" + cur + ") u1 union all "
              "select x, y, s, g from (" + cur + ") u2";
        vector<oracle_qrow> copy = rows;
        rows.insert(rows.end(), copy.begin(), copy.end());
      }
      break;
    }
    case 7: {
      // Window dense_rank filter (deterministic across duplicate rows).
      std::vector<oracle_qrow> uniq = rows;
      std::sort(uniq.begin(), uniq.end(), oracle_row_less);
      uniq.erase(std::unique(uniq.begin(), uniq.end(),
          [](const oracle_qrow &a, const oracle_qrow &b) {
            return std::tie(a.x, a.y, a.s, a.g) ==
                   std::tie(b.x, b.y, b.s, b.g);
          }), uniq.end());
      int maxrank = static_cast<int>(uniq.size());
      int op = oracle_int(0, 2);
      int k = oracle_int(1, max(1, maxrank + 1));
      string cmp = op == 0 ? " <= " : op == 1 ? " = " : " > ";
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        int rk = static_cast<int>(std::lower_bound(uniq.begin(), uniq.end(),
            r, oracle_row_less) - uniq.begin()) + 1;
        bool ok = op == 0 ? rk <= k : op == 1 ? rk == k : rk > k;
        if (ok)
          kept.push_back(r);
      }
      int a = ++alias;
      cur = "select x, y, s, g from (select x, y, s, g, dense_rank() "
            "over(order by x, y, s, g) rnk from (" + cur + ") t" +
            to_string(a) + ") w" + to_string(a) + " where rnk" +
            cmp + to_string(k);
      rows.swap(kept);
      break;
    }
    default: {
      // Correlated EXISTS/IN subquery filter.
      if (oracle_int(0, 1) == 0) {
        vector<pair<int,int>> lookup;
        int nl = oracle_int(1, 3);
        for (int i = 0; i < nl; ++i)
          lookup.push_back({oracle_int(1, 3), oracle_int(-3, 7)});
        int threshold = oracle_int(-2, 6);
        ostringstream lsql;
        for (size_t i = 0; i < lookup.size(); ++i) {
          if (i) lsql << " union all ";
          lsql << "select " << lookup[i].first << " g, " << lookup[i].second
               << " mult from dual";
        }
        vector<oracle_qrow> kept;
        for (auto &r : rows) {
          bool ok = false;
          for (auto &e : lookup)
            if (e.first == r.g && e.second >= threshold) { ok = true; break; }
          if (ok)
            kept.push_back(r);
        }
        int a = ++alias;
        cur = "select x, y, s, g from (" + cur + ") t" + to_string(a) +
              " where exists (select 1 from (" + lsql.str() +
              ") l where l.g = t" + to_string(a) +
              ".g and l.mult >= " + to_string(threshold) + ")";
        rows.swap(kept);
      } else {
        vector<long long> vals;
        int nv = oracle_int(1, 3);
        for (int i = 0; i < nv; ++i)
          vals.push_back(xs[oracle_int(0, static_cast<int>(
              sizeof(xs) / sizeof(xs[0])) - 1)]);
        ostringstream vsql;
        for (size_t i = 0; i < vals.size(); ++i) {
          if (i) vsql << " union all ";
          vsql << "select " << vals[i] << " from dual";
        }
        vector<oracle_qrow> kept;
        for (auto &r : rows)
          if (std::find(vals.begin(), vals.end(), r.x) != vals.end())
            kept.push_back(r);
        int a = ++alias;
        cur = "select x, y, s, g from (" + cur + ") t" + to_string(a) +
              " where x in (select * from (" + vsql.str() + ") vv)";
        rows.swap(kept);
      }
      break;
    }
    }
  }

  long long sumx = 0, sumy = 0;
  for (auto &r : rows) {
    sumx += r.x;
    sumy += r.y;
  }
  vector<string> conds;
  conds.push_back("(select count(*) from p) = " + to_string(rows.size()));
  conds.push_back("(select coalesce(sum(x), 0) from p) = " +
                  to_string(sumx));
  conds.push_back("(select coalesce(sum(y), 0) from p) = " +
                  to_string(sumy));
  if (rows.empty()) {
    conds.push_back("(select min(x) from p) is null");
    conds.push_back("(select max(s) from p) is null");
  } else {
    long long minx = rows[0].x, maxx = rows[0].x;
    long long miny = rows[0].y, maxy = rows[0].y;
    long long minxy = rows[0].x + rows[0].y;
    string min_s = rows[0].s, max_s = rows[0].s;
    std::set<long long> gs;
    for (auto &r : rows) {
      minx = std::min(minx, r.x);
      maxx = std::max(maxx, r.x);
      miny = std::min(miny, r.y);
      maxy = std::max(maxy, r.y);
      minxy = std::min(minxy, r.x + r.y);
      min_s = std::min(min_s, r.s);
      max_s = std::max(max_s, r.s);
      gs.insert(r.g);
    }
    conds.push_back("(select min(x) from p) = " + to_string(minx));
    conds.push_back("(select max(x) from p) = " + to_string(maxx));
    conds.push_back("(select min(y) from p) = " + to_string(miny));
    conds.push_back("(select max(y) from p) = " + to_string(maxy));
    conds.push_back("(select min(x + y) from p) = " + to_string(minxy));
    conds.push_back("(select min(s) from p) = " + oracle_sql_string(min_s));
    conds.push_back("(select max(s) from p) = " + oracle_sql_string(max_s));
    conds.push_back("(select count(distinct g) from p) = " +
                    to_string(gs.size()));
    if (rows.size() <= 20) {
      vector<oracle_qrow> sorted = rows;
      std::sort(sorted.begin(), sorted.end(),
          [](const oracle_qrow &a, const oracle_qrow &b) {
        return std::tie(a.s, a.x, a.y, a.g) <
               std::tie(b.s, b.x, b.y, b.g);
      });
      string joined;
      for (size_t i = 0; i < sorted.size(); ++i) {
        if (i) joined += ",";
        joined += sorted[i].s;
      }
      conds.push_back(
          "(select listagg(s, ',') within group(order by s, x, y, g) "
          "from p) = " + oracle_sql_string(joined));
    }
  }
  return "with q(x, y, s, g) as (" + base.str() + "), p as (" + cur + ") " +
         oracle_check_query(conds);
}

struct oracle_structured_query_stmt : prod {
  string text;
  oracle_structured_query_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = oracle_structured_query_text();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_builtin_function_matrix_stmt : prod {
  string text;
  oracle_builtin_function_matrix_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<vector<string> > groups = {
      { "ascii('A')", "asciistr('abc')", "initcap('hello world')",
        "lower('ABC')", "upper('abc')" },
      { "length('abc')", "lengthb('abc')", "lengthc('abc')",
        "lpad('a', 5, 'x')", "rpad('a', 5, 'x')" },
      { "ltrim('  x')", "rtrim('x  ')", "trim('  x  ')",
        "replace('abc', 'b', 'X')", "translate('abc', 'ab', 'XY')" },
      { "compose('a')", "decompose('abc')", "to_single_byte('abc')",
        "to_multi_byte('abc')" },
      { "bitand(6, 3)", "nanvl(1, 2)", "round(1.234, 2)", "sign(-3)",
        "power(2, 3)", "exp(1)", "ln(2)", "log(10, 100)", "sqrt(4)",
        "mod(7, 2)", "floor(1.2)", "ceil(1.2)", "greatest(1, 2)",
        "least(1, 2)" },
      { "uid", "user", "current_date", "current_timestamp",
        "localtimestamp", "systimestamp", "sessiontimezone", "dbtimezone",
        "sys_context('userenv', 'current_schema')" },
      { "to_blob('abc')", "to_clob('abc')" }
    };
    ostringstream out;
    out << "select ";
    bool first = true;
    for (size_t gi = 0; gi < groups.size(); ++gi) {
      // Session/environment functions are excluded from cross-engine value
      // comparison; keep them in the matrix probabilistically so the
      // remaining rows still compare pure built-ins against real Oracle.
      if (gi == 5 && oracle_int(0, 2) != 0)
        continue;
      if (!first)
        out << ", ";
      first = false;
      out << oracle_pick(groups[gi]);
    }
    out << " from dual";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_datatype_declarations_stmt : prod {
  string text;
  oracle_datatype_declarations_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    // Types accepted by IvorySQL Oracle PL/SQL declarations and Oracle 21c.
    text = "declare a number; b number(10,2); c binary_float; "
           "d binary_double; e date; f timestamp; "
           "g timestamp with time zone; h timestamp with local time zone; "
           "i interval year to month; j interval day to second; "
           "k char(5); l varchar2(10); m nchar(5); o raw(4); p long raw; "
           "q clob; r blob; s rowid; t urowid; u xmltype; v boolean; "
           "y integer; begin null; end;";
  }
  virtual void out(ostream &out) { out << text; }
};

} // namespace

vector<statement_family> oracle_statement_families()
{
  return {
    { "oracle_package", "CreatePackageStmt",
      "Oracle CREATE [OR REPLACE] PACKAGE specification",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_stmt>((prod *)0, s);
      } },
    { "oracle_package_body", "CreatePackageBodyStmt",
      "Oracle CREATE PACKAGE specification + body",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_body_stmt>((prod *)0, s);
      } },
    { "oracle_alter_package", "AlterPackageStmt",
      "Oracle ALTER PACKAGE editionable/rename",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<alter_package_stmt>((prod *)0, s);
      } },
    { "oracle_type_body", "CreateTypeBodyStmt",
      "Oracle CREATE TYPE AS OBJECT + CREATE TYPE BODY",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_type_body_stmt>((prod *)0, s);
      } },
    { "oracle_package_call", "CallStmt",
      "Oracle CALL package.procedure",
      1, true, available_package_proc,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_call_stmt>((prod *)0, s);
      } },
    { "oracle_package_block", "DoStmt",
      "Oracle anonymous block calling a package procedure",
      1, true, available_package_proc,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_block", "DoStmt",
      "Oracle anonymous PL/SQL block with declare/if/loop/exception",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_cursor", "DoStmt",
      "Oracle anonymous PL/SQL cursor FOR loop / OPEN-FETCH-CLOSE over dual",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_cursor_stmt>((prod *)0, s);
      } },
    { "oracle_function", "CreateFunctionStmt",
      "Oracle CREATE [OR REPLACE] FUNCTION with RETURN",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_function_stmt>((prod *)0, s);
      } },
    { "oracle_procedure", "CreateFunctionStmt",
      "Oracle CREATE OR REPLACE PROCEDURE with IN/varchar2 args",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_procedure_stmt>((prod *)0, s);
      } },
    { "oracle_package_overload", "CreatePackageStmt",
      "Oracle package with overloaded function/procedure spec and body",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_overload_stmt>((prod *)0, s);
      } },
    { "oracle_select_into", "DoStmt",
      "Oracle anonymous block SELECT INTO with NO_DATA_FOUND handler",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_select_into_stmt>((prod *)0, s);
      } },
    { "oracle_dual_select", "SelectStmt",
      "Oracle SELECT from dual with rownum/sysdate/NVL/DECODE/TO_CHAR/NUMBER",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_dual_select_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_random_func", "SelectStmt",
      "Oracle SELECT built-in DBMS_RANDOM functions",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_random_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_diag_func", "SelectStmt",
      "Oracle SELECT DBMS_UTILITY/UTL_MATCH/UTL_URL functions",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_diag_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_raw_func", "SelectStmt",
      "Oracle SELECT UTL_RAW/UTL_ENCODE conversions",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_raw_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_safe_call", "CallStmt",
      "Oracle CALL safe built-in package procedures",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_safe_call_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_state_block", "DoStmt",
      "Oracle PL/SQL blocks for built-in package OUT params and state",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_state_block_stmt>((prod *)0, s);
      } },
    { "oracle_func_conversion", "SelectStmt",
      "Oracle TO_CHAR/TO_NUMBER/TO_DATE/TO_TIMESTAMP(_TZ) matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_conversion_stmt>((prod *)0, s);
      } },
    { "oracle_func_datetime_tz", "SelectStmt",
      "Oracle TRUNC/NEXT_DAY/NEW_TIME/FROM_TZ/SYS_EXTRACT_UTC/interval/extract matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_datetime_tz_stmt>((prod *)0, s);
      } },
    { "oracle_func_regexp_conditional", "SelectStmt",
      "Oracle REGEXP_* and NVL/NVL2/DECODE/VSIZE matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_regexp_conditional_stmt>((prod *)0, s);
      } },
    { "oracle_sys_function_matrix", "SelectStmt",
      "Oracle schema-qualified sys.utl_raw/utl_match/utl_encode function matrix",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_sys_function_matrix_stmt>((prod *)0, s);
      } },
    { "oracle_func_sys_extra", "SelectStmt",
      "Oracle INSTRB/SUBSTRB/months_between/TZ_OFFSET/binary/HEXTORAW/XML matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_sys_extra_stmt>((prod *)0, s);
      } },
    { "oracle_pct_type", "DoStmt",
      "Oracle PL/SQL %TYPE and %ROWTYPE declarations",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pct_type_stmt>((prod *)0, s);
      } },
    { "oracle_record_type", "DoStmt",
      "Oracle PL/SQL local TYPE ... IS RECORD and field assignment",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_record_type_stmt>((prod *)0, s);
      } },
    { "oracle_exception_block", "DoStmt",
      "Oracle PL/SQL RAISE/user exception/PRAGMA EXCEPTION_INIT/NO_DATA_FOUND",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_exception_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_control", "DoStmt",
      "Oracle PL/SQL CASE/REVERSE/nested block/ELSIF control flow",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_control_stmt>((prod *)0, s);
      } },
    { "oracle_outer_join", "SelectStmt",
      "Oracle (+) outer join syntax over dual and system catalogs",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_outer_join_stmt>((prod *)0, s);
      } },
    { "oracle_package_state", "CreatePackageStmt",
      "Oracle package variables/init block/package record/member procedures",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_state_stmt>((prod *)0, s);
      } },
    { "oracle_expr_selfcheck", "SelectStmt",
      "Oracle edge-valued expression oracle with independent C++ expected values",
      10, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_expr_selfcheck_stmt>((prod *)0, s);
      } },
    { "oracle_structured_query", "SelectStmt",
      "Oracle compositional CTE/filter/join/subquery/window/set-op queries with value oracle",
      8, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_structured_query_stmt>((prod *)0, s);
      } },
    { "oracle_connect_by", "SelectStmt",
      "Oracle hierarchical CONNECT BY/START WITH/SYS_CONNECT_BY_PATH",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_connect_by_stmt>((prod *)0, s);
      } },
    { "oracle_minus", "SelectStmt",
      "Oracle MINUS set operator",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_minus_stmt>((prod *)0, s);
      } },
    { "oracle_create_synonym", "CreateStmt",
      "Oracle CREATE [OR REPLACE] SYNONYM ... FOR ...",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_create_synonym_stmt>((prod *)0, s);
      } },
    { "oracle_insert_all", "InsertStmt",
      "Oracle INSERT ALL/FIRST multi-table insert",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_insert_all_stmt>((prod *)0, s);
      } },
    { "oracle_bulk_collect", "DoStmt",
      "Oracle PL/SQL BULK COLLECT INTO collection",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_bulk_collect_stmt>((prod *)0, s);
      } },
    { "oracle_forall", "DoStmt",
      "Oracle PL/SQL FORALL loop variants",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_forall_stmt>((prod *)0, s);
      } },
    { "oracle_varray", "DoStmt",
      "Oracle PL/SQL VARRAY declaration and constructor",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_varray_stmt>((prod *)0, s);
      } },
    { "oracle_nested_table", "DoStmt",
      "Oracle PL/SQL nested table/associative array declarations",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_nested_table_stmt>((prod *)0, s);
      } },
    { "oracle_execute_immediate", "DoStmt",
      "Oracle EXECUTE IMMEDIATE with INTO/USING/BULK COLLECT",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_execute_immediate_stmt>((prod *)0, s);
      } },
    { "oracle_goto", "DoStmt",
      "Oracle PL/SQL GOTO and labels",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_goto_stmt>((prod *)0, s);
      } },
    { "oracle_autonomous_tx", "CreateFunctionStmt",
      "Oracle PRAGMA AUTONOMOUS_TRANSACTION routine",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_autonomous_tx_stmt>((prod *)0, s);
      } },
    { "oracle_raise_exception_using", "DoStmt",
      "Oracle RAISE EXCEPTION USING message/errnum",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_raise_exception_using_stmt>((prod *)0, s);
      } },
    { "oracle_predefined_exceptions", "DoStmt",
      "Oracle predefined ZERO_DIVIDE/VALUE_ERROR/TOO_MANY_ROWS/NO_DATA_FOUND",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_predefined_exceptions_stmt>((prod *)0, s);
      } },
    { "oracle_raise_application_error", "DoStmt",
      "Oracle RAISE_APPLICATION_ERROR with error code and message",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_raise_application_error_stmt>((prod *)0, s);
      } },
    { "oracle_object_constructor", "CreateFunctionStmt",
      "Oracle object type constructor, field access and member function",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_object_constructor_stmt>((prod *)0, s);
      } },
    { "oracle_dbms_transaction_savepoint", "CallStmt",
      "Oracle DBMS_TRANSACTION.SAVEPOINT/ROLLBACK_SAVEPOINT on explicit txn",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_dbms_transaction_savepoint_stmt>((prod *)0, s);
      } },
    { "oracle_pivot", "SelectStmt",
      "Oracle PIVOT/UNPIVOT row-to-column transforms",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pivot_stmt>((prod *)0, s);
      } },
    { "oracle_keep_dense_rank", "SelectStmt",
      "Oracle KEEP (DENSE_RANK FIRST ORDER BY ...) aggregate",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_keep_dense_rank_stmt>((prod *)0, s);
      } },
    { "oracle_xmlagg_getclobval", "SelectStmt",
      "Oracle XMLAGG(XMLELEMENT(...)).getClobVal()",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_xmlagg_getclobval_stmt>((prod *)0, s);
      } },
    { "oracle_utl_raw_cast_varchar2", "SelectStmt",
      "Oracle UTL_RAW.CAST_TO_VARCHAR2/CAST_TO_RAW round trip",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_utl_raw_cast_varchar2_stmt>((prod *)0, s);
      } },
    { "oracle_builtin_function_matrix", "SelectStmt",
      "Oracle string/numeric/context/LOB built-in function matrix",
      4, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_builtin_function_matrix_stmt>((prod *)0, s);
      } },
    { "oracle_datatype_declarations", "DoStmt",
      "Oracle PL/SQL declarations across NUMBER/BINARY/DATE/TIMESTAMP/"
      "INTERVAL/CHAR/VARCHAR2/NCHAR/RAW/LOB/ROWID/XMLTYPE/BOOLEAN types",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_datatype_declarations_stmt>((prod *)0, s);
      } }
  };
}

bool oracle_family_ivorysql_supported(const char *name)
{
  if (!name)
    return false;
  // Oracle-only additions live in oracle_official_grammar.cc and are named
  // with this prefix; they are deliberately not emitted by the IvorySQL
  // generator unless later proven supported by ora_gram.y/pl_gram.y.
  static const char official_prefix[] = "oracle_official_";
  if (strncmp(name, official_prefix, sizeof(official_prefix) - 1) == 0)
    return false;

  // Observed on IvorySQL 6.0: these Oracle features are rejected by
  // IvorySQL's ora_gram.y/pl_gram.y or call package members not installed by
  // contrib/ivorysql_ora. Keep them in the official Oracle generator only.
  static const std::set<string> unsupported = {
    "oracle_create_synonym",
    "oracle_insert_all",
    "oracle_bulk_collect",
    "oracle_forall",
    "oracle_varray",
    "oracle_nested_table",
    "oracle_execute_immediate",
    "oracle_goto",
    "oracle_raise_exception_using",
    "oracle_raise_application_error",
    "oracle_object_constructor",
    "oracle_dbms_transaction_savepoint",
    "oracle_connect_by",
    "oracle_minus",
    "oracle_pivot",
    "oracle_keep_dense_rank",
    "oracle_xmlagg_getclobval",
    "oracle_utl_raw_cast_varchar2",
    "oracle_sys_function_matrix"
  };
  return unsupported.count(name) == 0;
}

vector<statement_family> ivory_oracle_statement_families()
{
  vector<statement_family> out;
  for (auto &family : oracle_statement_families()) {
    if (oracle_family_ivorysql_supported(family.name))
      out.push_back(family);
  }
  return out;
}