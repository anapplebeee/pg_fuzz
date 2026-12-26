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
#include <climits>
#include <functional>
#include <iomanip>
#include <limits>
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

uint64_t oracle_u64()
{
  std::uniform_int_distribution<uint64_t> dist(
      0, std::numeric_limits<uint64_t>::max());
  return dist(smith::rng);
}

double oracle_unit_double()
{
  std::uniform_real_distribution<double> dist(0.0, 1.0);
  return dist(smith::rng);
}

long long oracle_i64()
{
  uint64_t raw = oracle_u64();
  long long value;
  static_assert(sizeof(value) == sizeof(raw), "64-bit long long");
  std::memcpy(&value, &raw, sizeof(value));
  return value;
}

long long oracle_int64_range(long long lo, long long hi)
{
  if (lo > hi)
    std::swap(lo, hi);
  if (lo == hi)
    return lo;
  if (lo == std::numeric_limits<long long>::min() &&
      hi == std::numeric_limits<long long>::max())
    return oracle_i64();
  unsigned __int128 span =
      static_cast<unsigned __int128>(hi) -
      static_cast<unsigned __int128>(lo) + 1u;
  unsigned __int128 r =
      (static_cast<unsigned __int128>(oracle_u64()) << 64) |
      oracle_u64();
  return static_cast<long long>(static_cast<unsigned __int128>(lo) +
                                (r % span));
}

bool oracle_chance(int numerator, int denominator)
{
  return oracle_int(1, denominator) <= numerator;
}

string oracle_random_digits(int len)
{
  string result;
  result.reserve(len);
  for (int i = 0; i < len; ++i)
    result += static_cast<char>('0' + oracle_int(0, 9));
  return result;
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

string oracle_date_literal_safe();
string oracle_timestamp_literal_safe();
bool oracle_add_ll(long long a, long long b, long long &out);
bool oracle_sub_ll(long long a, long long b, long long &out);
bool oracle_mul_ll(long long a, long long b, long long &out);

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

void oracle_append_utf8(string &out, unsigned int cp)
{
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

// Random UTF-8 string with a deliberate mix of empty, short, ordinary,
// punctuation-heavy, long and multibyte values.  The value is constructed
// from random code points instead of selecting from a fixed word list.
string oracle_random_text(bool allow_unicode = true, bool allow_empty = true)
{
  int len_kind = oracle_int(0, 9);
  int len;
  if (allow_empty && len_kind == 0)
    len = 0;
  else if (len_kind == 1)
    len = 1;
  else if (len_kind <= 6)
    len = oracle_int(2, 18);
  else if (len_kind <= 8)
    len = oracle_int(19, 80);
  else
    len = oracle_int(81, 160);
  string raw;
  raw.reserve(static_cast<size_t>(len) * 2);
  for (int i = 0; i < len; ++i) {
    int cls = oracle_int(0, 19);
    if (cls < 10) {
      raw += static_cast<char>('a' + oracle_int(0, 25));
    } else if (cls < 13) {
      raw += static_cast<char>('0' + oracle_int(0, 9));
    } else if (cls < 16) {
      static const char punct[] = " .,;:-_%+()[]{}";
      raw += punct[oracle_int(0, static_cast<int>(sizeof(punct)) - 2)];
    } else if (cls < 18) {
      raw += static_cast<char>('A' + oracle_int(0, 25));
    } else if (allow_unicode) {
      int ukind = oracle_int(0, 3);
      if (ukind == 0)
        oracle_append_utf8(raw, oracle_int(0xA0, 0x017F));
      else if (ukind == 1)
        oracle_append_utf8(raw, oracle_int(0x0391, 0x03C9));
      else if (ukind == 2)
        oracle_append_utf8(raw, oracle_int(0x4E00, 0x9FFF));
      else
        oracle_append_utf8(raw, oracle_int(0x1F600, 0x1F64F));
    } else {
      raw += static_cast<char>('a' + oracle_int(0, 25));
    }
  }
  return raw;
}

// Continuous numeric generator inspired by SQLsmith's expression factories:
// draw arbitrary integers across the whole 64-bit range, arbitrary precision
// decimals and scientific notation, while regularly probing boundary values.
string oracle_number_literal()
{
  if (oracle_chance(1, 10)) {
    static const long long edge_ints[] = {
      0LL, 1LL, -1LL, 127LL, -128LL, 32767LL, -32768LL,
      2147483647LL, -2147483648LL,
      std::numeric_limits<long long>::max(),
      std::numeric_limits<long long>::min()
    };
    return to_string(edge_ints[oracle_int(0, 10)]);
  }
  int kind = oracle_int(0, 9);
  if (kind <= 2) {
    return to_string(oracle_i64());
  }
  if (kind <= 6) {
    int int_digits = oracle_int(1, 12);
    int frac_digits = oracle_int(0, 10);
    string s;
    if (oracle_chance(1, 2))
      s += "-";
    s += oracle_random_digits(int_digits);
    if (frac_digits > 0) {
      s += ".";
      s += oracle_random_digits(frac_digits);
    }
    return s;
  }
  if (kind <= 8) {
    string mantissa;
    if (oracle_chance(1, 2))
      mantissa += "-";
    mantissa += oracle_random_digits(oracle_int(1, 4));
    int frac = oracle_int(1, 10);
    mantissa += ".";
    mantissa += oracle_random_digits(frac);
    int exp = oracle_int(-60, 60);
    ostringstream out;
    out << mantissa << "E" << (exp >= 0 ? "+" : "") << exp;
    return out.str();
  }
  int total_digits = oracle_int(1, 38);
  int point = oracle_int(0, total_digits);
  string digits = oracle_random_digits(total_digits);
  string s;
  if (oracle_chance(1, 2))
    s += "-";
  if (point == 0)
    s += "0." + digits;
  else if (point == total_digits)
    s += digits;
  else
    s += digits.substr(0, point) + "." + digits.substr(point);
  return s;
}

string oracle_small_number()
{
  int kind = oracle_int(0, 5);
  if (kind == 0)
    return to_string(oracle_int(-4, 4));
  if (kind == 1)
    return to_string(oracle_int(-100, 100));
  return to_string(oracle_int64_range(-1000000, 1000000));
}

string oracle_string_literal()
{
  return oracle_sql_string(oracle_random_text());
}

string oracle_string_literal_ascii()
{
  return oracle_sql_string(oracle_random_text(false));
}

string oracle_ascii_token()
{
  return oracle_random_text(false, false);
}

string oracle_random_hex(size_t nbytes, bool upper = true)
{
  const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  string out;
  out.reserve(nbytes * 2);
  for (size_t i = 0; i < nbytes; ++i) {
    unsigned int b = static_cast<unsigned int>(oracle_int(0, 255));
    out += digits[b >> 4];
    out += digits[b & 15];
  }
  return out;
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

string oracle_base64_encode(const string &raw)
{
  static const char table[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  string out;
  out.reserve(((raw.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 2 < raw.size()) {
    unsigned v = (static_cast<unsigned char>(raw[i]) << 16) |
                 (static_cast<unsigned char>(raw[i + 1]) << 8) |
                 static_cast<unsigned char>(raw[i + 2]);
    out += table[(v >> 18) & 63];
    out += table[(v >> 12) & 63];
    out += table[(v >> 6) & 63];
    out += table[v & 63];
    i += 3;
  }
  if (i < raw.size()) {
    unsigned v = static_cast<unsigned char>(raw[i]) << 16;
    if (i + 1 < raw.size())
      v |= static_cast<unsigned char>(raw[i + 1]) << 8;
    out += table[(v >> 18) & 63];
    out += table[(v >> 12) & 63];
    out += i + 1 < raw.size() ? table[(v >> 6) & 63] : '=';
    out += '=';
  }
  return out;
}

string oracle_base64_hex(const string &raw)
{
  return oracle_ascii_hex(oracle_base64_encode(raw));
}

int oracle_levenshtein(const string &a, const string &b);
string oracle_replace_digits(const string &s, const string &replacement);
string oracle_replace_digit_runs(const string &s, const string &replacement);
string oracle_first_digit_run(const string &s);
int oracle_first_digit_pos(const string &s);
string oracle_check_query_varied(const vector<string> &conditions);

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

bool oracle_date_literal_in_range(const string &date)
{
  oracle_date_parts p = oracle_parse_date(date);
  return p.y >= 1 && p.y <= 9999;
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
  // Oracle has no distinct empty string: '' is NULL, and string functions
  // which find no match return NULL.  Comparing with = '' would evaluate to
  // UNKNOWN even when the function result matches Oracle exactly.
  if (expected_raw.empty())
    return "(" + expr + ") is null";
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

string oracle_random_date_between(int min_year, int max_year)
{
  long long lo = oracle_days_from_civil(min_year, 1, 1);
  long long hi = oracle_days_from_civil(max_year, 12, 31);
  long long days;
  int edge = oracle_int(0, 9);
  if (edge == 0) {
    int y = oracle_int(min_year, max_year);
    int m = oracle_int(1, 12);
    if (oracle_chance(1, 2))
      days = oracle_days_from_civil(y, m, oracle_days_in_month(y, m));
    else
      days = oracle_days_from_civil(y, m, 1);
  } else if (edge == 1) {
    int y = oracle_int(min_year, max_year);
    if (oracle_is_leap(y))
      days = oracle_days_from_civil(y, 2, 29);
    else
      days = oracle_days_from_civil(y, oracle_int(1, 12), 1);
  } else {
    days = oracle_int64_range(lo, hi);
  }
  return oracle_format_date(oracle_civil_from_days(days));
}

string oracle_date_literal()
{
  if (oracle_chance(1, 20)) {
    long long lo = oracle_days_from_civil(1, 1, 1);
    long long hi = oracle_days_from_civil(1582, 10, 14);
    return oracle_format_date(
        oracle_civil_from_days(oracle_int64_range(lo, hi)));
  }
  return oracle_date_literal_safe();
}

string oracle_date_literal_safe()
{
  return oracle_random_date_between(1582, 9999);
}

string oracle_timestamp_literal_from(const string &date)
{
  int hh = oracle_int(0, 23);
  int mi = oracle_int(0, 59);
  int ss = oracle_int(0, 59);
  int edge = oracle_int(0, 9);
  if (edge == 0) { hh = 0; mi = 0; ss = 0; }
  else if (edge == 1) { hh = 23; mi = 59; ss = 59; }
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%s %02d:%02d:%02d",
                date.c_str(), hh, mi, ss);
  return buf;
}

string oracle_timestamp_literal()
{
  if (oracle_chance(1, 20)) {
    long long lo = oracle_days_from_civil(1, 1, 1);
    long long hi = oracle_days_from_civil(1582, 10, 14);
    return oracle_timestamp_literal_from(
        oracle_format_date(oracle_civil_from_days(
            oracle_int64_range(lo, hi))));
  }
  return oracle_timestamp_literal_safe();
}

string oracle_timestamp_literal_safe()
{
  return oracle_timestamp_literal_from(
      oracle_random_date_between(1582, 9999));
}

struct oracle_package_stmt : prod {
  string text;
  oracle_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    bool replace = oracle_chance(1, 2);
    int mode = oracle_int(0, 3);
    ostringstream out;
    out << "create " << (replace ? "or replace " : "") << "package "
        << name << (oracle_chance(1, 2) ? " as " : " is ");
    if (mode == 0) {
      out << "function f return number;";
    } else if (mode == 1) {
      out << "gv number := " << k
          << "; function f return number;";
    } else {
      out << "procedure p(x number); function f return number;";
    }
    out << " end;";
    out << " create or replace package body " << name << " is ";
    if (mode >= 2)
      out << "procedure p(x number) is begin null; end;";
    if (mode == 1)
      out << " function f return number is begin return gv; end; end;";
    else
      out << " function f return number is begin return " << k
          << "; end; end;";
    long long call_arg = oracle_int64_range(-1000000LL, 1000000LL);
    if (mode >= 2)
      out << " call " << name << ".p(" << call_arg << ");";
    out << " select case when " << name << ".f() = " << k
        << " then 1 else 0 end from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_body_stmt : prod {
  string text;
  oracle_package_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkgb");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long delta = oracle_int64_range(-1000000LL, 1000000LL);
    long long expected = k;
    bool with_arg = oracle_chance(1, 2);
    ostringstream out;
    out << "create or replace package " << name << " as ";
    if (with_arg)
      out << "function f(x number) return number; end;";
    else
      out << "gv number := " << k << "; function f return number; end;";
    out << " create or replace package body " << name
        << " as function f" << (with_arg ? "(x number)" : "")
        << " return number " << (oracle_chance(1, 2) ? "as" : "is")
        << " begin return ";
    if (with_arg)
      out << "x + " << delta << "; end; end;";
    else
      out << "gv; end; end;";
    if (with_arg) {
      long long arg = oracle_int64_range(-1000000LL, 1000000LL);
      if (!oracle_add_ll(arg, delta, expected))
        expected = arg;
      out << " select case when " << name << ".f(" << arg << ") = "
          << expected << " then 1 else 0 end from dual";
    } else {
      out << " select case when " << name << ".f() = " << expected
          << " then 1 else 0 end from dual";
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct alter_package_stmt : prod {
  string text;
  alter_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg_alt");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    out << "create or replace package " << name
        << " as function f return number; end;"
        << " create or replace package body " << name
        << " as function f return number is begin return " << k
        << "; end; end;";
    switch (oracle_int(0, 4)) {
    case 0:
      out << " alter package " << name << " compile;";
      break;
    case 1:
      out << " alter package " << name << " compile body;";
      break;
    case 2:
      out << " alter package " << name << " compile specification;";
      break;
    case 3:
      out << " alter package " << name << " noneditionable;";
      break;
    default:
      out << " alter package " << name << " editionable;";
      break;
    }
    out << " select case when " << name << ".f() = " << k
        << " then 1 else 0 end from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_type_body_stmt : prod {
  string text;
  oracle_type_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_objt");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    bool with_arg = oracle_chance(1, 2);
    bool replace = oracle_chance(1, 2);
    ostringstream out;
    out << "create " << (replace ? "or replace " : "") << "type " << name
        << " as object (v number";
    if (with_arg)
      out << ", member function f(x number) return number,"
          << " member procedure p";
    else
      out << ", member function f return number";
    out << ");";
    out << " create or replace type body " << name << " as ";
    if (with_arg)
      out << "member function f(x number) return number is"
          << " begin return v + x; end;"
          << " member procedure p is begin null; end; end;";
    else
      out << "member function f return number is begin return v; end; end;";
    if (with_arg) {
      long long x = oracle_int64_range(-1000000LL, 1000000LL);
      long long expected = k;
      if (!oracle_add_ll(k, x, expected))
        expected = k;
      out << " select case when " << name << "(" << k << ").f(" << x
          << ") = " << expected << " then 1 else 0 end from dual";
    } else {
      out << " select case when " << name << "(" << k << ").f() = " << k
          << " then 1 else 0 end from dual";
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

string oracle_random_float_literal(bool single_precision)
{
  if (oracle_chance(1, 12))
    return oracle_chance(1, 2) ? "0" : "-0";
  int scale = oracle_int(-30, 30);
  double mantissa = (oracle_unit_double() * 2.0 - 1.0);
  if (mantissa == 0.0)
    mantissa = 0.5;
  double value = std::ldexp(mantissa, scale / 3);
  ostringstream out;
  out << std::setprecision(single_precision ? 9 : 17)
      << std::scientific << value;
  return out.str();
}

string oracle_random_signed_int_for_type(int bits)
{
  long long lo = -(1LL << (bits - 1));
  long long hi = (1LL << (bits - 1)) - 1;
  if (bits >= 64) {
    lo = std::numeric_limits<long long>::min();
    hi = std::numeric_limits<long long>::max();
  }
  int mode = oracle_int(0, 9);
  if (mode == 0) {
    static const long long zero = 0;
    (void)zero;
    const long long edges[] = {lo, lo + 1, 0, 1, -1, hi - 1, hi};
    return to_string(edges[oracle_int(0, 6)]);
  }
  if (mode <= 3 && bits < 64)
    return to_string(oracle_int64_range(-(1LL << (bits - 2)),
                                        (1LL << (bits - 2)) - 1));
  return to_string(oracle_int64_range(lo, hi));
}

string oracle_call_arg_literal(sqltype *t)
{
  string n = t ? schema::base_type_name(t->name) : "";
  if (n.empty() && t)
    n = t->name;
  if (oracle_chance(1, 20))
    return "null";
  if (n == "int2")
    return oracle_random_signed_int_for_type(16);
  if (n == "int4")
    return oracle_random_signed_int_for_type(32);
  if (n == "int8" || n == "oid")
    return oracle_random_signed_int_for_type(64);
  if (n == "float4")
    return oracle_random_float_literal(true);
  if (n == "float8")
    return oracle_random_float_literal(false);
  if (n == "numeric" || n == "number")
    return oracle_number_literal();
  if (n == "bool" || n == "boolean")
    return oracle_chance(1, 2) ? "true" : "false";
  if (n == "date")
    return "date '" + oracle_date_literal_safe() + "'";
  if (n == "timestamp")
    return "timestamp '" + oracle_timestamp_literal_safe() + "'";
  if (n == "timestamptz") {
    int off_h = oracle_int(-12, 14);
    int off_m = oracle_int(0, 3) * 15;
    char offbuf[16];
    std::snprintf(offbuf, sizeof(offbuf), "%+03d:%02d", off_h, off_m);
    return "timestamptz '" + oracle_timestamp_literal_safe() + " " +
           offbuf + "'";
  }
  if (n == "interval")
    return "interval '" + to_string(oracle_int(-999, 999)) + " " +
           to_string(oracle_int(0, 23)) + ":" +
           to_string(oracle_int(0, 59)) + ":" +
           to_string(oracle_int(0, 59)) + "' day to second";
  if (n == "bytea" || n == "blob")
    return "utl_raw.cast_to_raw(" +
           oracle_sql_string(oracle_random_text(false, true)) + ")";
  if (n == "raw")
    return "hextoraw('" + oracle_random_hex(
        static_cast<size_t>(oracle_int(0, 24))) + "')";
  if (n == "text" || n == "varchar" || n == "bpchar" || n == "name" ||
      n == "varchar2" || n == "nvarchar2" || n == "char" || n == "clob" ||
      n == "nchar" || n == "oravarcharbyte" || n == "oravarchar" ||
      n.find("char") != string::npos || n.find("clob") != string::npos ||
      n.find("text") != string::npos)
    return oracle_string_literal();
  if (n.find("date") != string::npos)
    return "date '" + oracle_date_literal_safe() + "'";
  if (n.find("timestamp") != string::npos)
    return "timestamp '" + oracle_timestamp_literal_safe() + "'";
  if (n.find("int") != string::npos || n.find("number") != string::npos ||
      n.find("numeric") != string::npos)
    return oracle_number_literal();
  return oracle_string_literal();
}

// ---------------------------------------------------------------------------
// Random typed value / expression composition
//
// SQLsmith builds statements by recursively composing grammar productions.
// The previous Oracle compatibility families emitted fixed SQL skeletons with
// values selected from tiny literal arrays.  The helpers below provide the
// same recursive composition model for Oracle expressions: values are drawn
// continuously according to their SQL type, expressions are composed from
// random operators/functions with matching argument types, and the expected
// value is evaluated alongside the generated SQL so every family still
// performs deterministic result checking.
// ---------------------------------------------------------------------------

unsigned long long oracle_pow10_ull(int n)
{
  unsigned long long p = 1;
  for (int i = 0; i < n; ++i)
    p *= 10ULL;
  return p;
}

bool oracle_add_ll(long long a, long long b, long long &out)
{
  if (b > 0 && a > std::numeric_limits<long long>::max() - b)
    return false;
  if (b < 0 && a < std::numeric_limits<long long>::min() - b)
    return false;
  out = a + b;
  return true;
}

bool oracle_sub_ll(long long a, long long b, long long &out)
{
  if (b < 0 && a > std::numeric_limits<long long>::max() + b)
    return false;
  if (b > 0 && a < std::numeric_limits<long long>::min() + b)
    return false;
  out = a - b;
  return true;
}

bool oracle_mul_ll(long long a, long long b, long long &out)
{
  bool negative = (a < 0) != (b < 0);
  unsigned long long ua =
      a < 0 ? static_cast<unsigned long long>(-(a + 1)) + 1ULL
            : static_cast<unsigned long long>(a);
  unsigned long long ub =
      b < 0 ? static_cast<unsigned long long>(-(b + 1)) + 1ULL
            : static_cast<unsigned long long>(b);
  unsigned long long limit =
      negative ? (1ULL << 63)
               : static_cast<unsigned long long>(
                     std::numeric_limits<long long>::max());
  if (ua != 0 && ub > limit / ua)
    return false;
  unsigned long long p = ua * ub;
  out = negative ? static_cast<long long>(0ULL - p)
                 : static_cast<long long>(p);
  return true;
}

string oracle_num_literal(long long scaled, int scale)
{
  if (scale < 0)
    scale = 0;
  unsigned long long mag =
      scaled < 0 ? static_cast<unsigned long long>(-(scaled + 1)) + 1ULL
                 : static_cast<unsigned long long>(scaled);
  bool negative = scaled < 0;
  if (scale == 0)
    return (negative ? "-" : "") + to_string(mag);
  unsigned long long p = oracle_pow10_ull(scale);
  unsigned long long integer_part = mag / p;
  unsigned long long frac_part = mag % p;
  ostringstream out;
  if (negative && mag != 0)
    out << "-";
  out << integer_part << "." << std::setw(scale) << std::setfill('0')
      << frac_part;
  return out.str();
}

vector<string> oracle_utf8_chars(const string &s)
{
  vector<string> chars;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0)
      len = 2;
    else if ((c & 0xF0) == 0xE0)
      len = 3;
    else if ((c & 0xF8) == 0xF0)
      len = 4;
    if (i + len > s.size())
      len = 1;
    chars.push_back(s.substr(i, len));
    i += len;
  }
  return chars;
}

int oracle_utf8_length(const string &s)
{
  return static_cast<int>(oracle_utf8_chars(s).size());
}

string oracle_utf8_substr(const string &s, int start, int len)
{
  vector<string> chars = oracle_utf8_chars(s);
  int n = static_cast<int>(chars.size());
  if (start == 0)
    start = 1;
  int begin = start > 0 ? start - 1 : n + start;
  if (begin < 0)
    begin = 0;
  if (begin >= n || len <= 0)
    return "";
  int end = std::min(n, begin + len);
  string out;
  for (int i = begin; i < end; ++i)
    out += chars[static_cast<size_t>(i)];
  return out;
}

string oracle_ascii_lower(string s)
{
  for (char &c : s)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return s;
}

string oracle_ascii_upper(string s)
{
  for (char &c : s)
    if (c >= 'a' && c <= 'z')
      c = static_cast<char>(c - 'a' + 'A');
  return s;
}

string oracle_ascii_initcap(const string &s)
{
  string out = oracle_ascii_lower(s);
  bool start = true;
  for (char &c : out) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
      if (start && c >= 'a' && c <= 'z')
        c = static_cast<char>(c - 'a' + 'A');
      start = false;
    } else if (c >= '0' && c <= '9') {
      start = false;
    } else {
      start = true;
    }
  }
  return out;
}

string oracle_trim_chars(const string &s, bool left, bool right, char fill = ' ')
{
  size_t b = 0, e = s.size();
  if (left)
    while (b < e && s[b] == fill)
      ++b;
  if (right)
    while (e > b && s[e - 1] == fill)
      --e;
  return s.substr(b, e - b);
}

string oracle_replace_all_ascii(const string &s, const string &from,
                                const string &to)
{
  if (from.empty())
    return s;
  string out;
  size_t pos = 0;
  while (true) {
    size_t hit = s.find(from, pos);
    if (hit == string::npos) {
      out += s.substr(pos);
      break;
    }
    out += s.substr(pos, hit - pos);
    out += to;
    pos = hit + from.size();
  }
  return out;
}

string oracle_pad_ascii(const string &s, int width, const string &pad,
                        bool left)
{
  if (width <= 0)
    return "";
  if (static_cast<int>(s.size()) >= width)
    return s.substr(0, static_cast<size_t>(width));
  if (pad.empty())
    return s;
  int need = width - static_cast<int>(s.size());
  string fill;
  while (static_cast<int>(fill.size()) < need)
    fill += pad;
  fill.resize(static_cast<size_t>(need));
  return left ? fill + s : s + fill;
}

string oracle_last_day(const string &date)
{
  oracle_date_parts p = oracle_parse_date(date);
  return oracle_format_date({p.y, p.m, oracle_days_in_month(p.y, p.m)});
}

string oracle_hex_of_bytes(const string &bytes)
{
  return oracle_ascii_hex(bytes);
}

string oracle_raw_bytes_to_sql(const string &bytes)
{
  return "hextoraw('" + oracle_hex_of_bytes(bytes) + "')";
}

string oracle_date_to_sql(const string &date)
{
  return "date '" + date + "'";
}

enum class oracle_vkind { v_int, v_num, v_str, v_date, v_raw };

struct oracle_value {
  oracle_vkind kind = oracle_vkind::v_int;
  long long i = 0;
  long long scaled = 0;
  int scale = 0;
  string text;
};

struct oracle_rand_expr {
  string sql;
  oracle_value val;
};

oracle_rand_expr oracle_int_expr(int depth);

oracle_rand_expr oracle_int_leaf(bool safe)
{
  long long v;
  if (oracle_chance(1, 8)) {
    static const long long edges[] = {
      0LL, 1LL, -1LL, 127LL, -128LL, 32767LL, -32768LL,
      2147483647LL, -2147483648LL,
      std::numeric_limits<long long>::max(),
      std::numeric_limits<long long>::min()
    };
    v = edges[oracle_int(0, 10)];
  } else if (safe) {
    v = oracle_int64_range(-1000000000LL, 1000000000LL);
  } else {
    v = oracle_i64();
  }
  oracle_rand_expr e;
  e.sql = to_string(v);
  e.val.kind = oracle_vkind::v_int;
  e.val.i = v;
  return e;
}

oracle_rand_expr oracle_num_leaf(bool small)
{
  int scale = oracle_int(0, small ? 2 : 4);
  long long p = static_cast<long long>(oracle_pow10_ull(scale));
  long long int_part = small ? oracle_int(-9999, 9999)
                             : oracle_int64_range(-999999, 999999);
  long long frac = 0;
  if (scale > 0) {
    string digits = oracle_random_digits(scale);
    frac = 0;
    for (char c : digits)
      frac = frac * 10 + (c - '0');
  }
  long long mag = int_part * p + frac;
  long long scaled;
  if (!oracle_add_ll(0, mag, scaled))
    scaled = 0;
  oracle_rand_expr e;
  e.sql = oracle_num_literal(scaled, scale);
  e.val.kind = oracle_vkind::v_num;
  e.val.scaled = scaled;
  e.val.scale = scale;
  return e;
}

oracle_rand_expr oracle_str_leaf(bool ascii_only)
{
  string raw = oracle_random_text(!ascii_only, true);
  // Oracle maps '' to NULL; an empty literal used as a string leaf turns the
  // whole expression into NULL and breaks expected concatenation/padding.
  if (raw.empty())
    raw = ascii_only ? "a" : "x";
  oracle_rand_expr e;
  e.sql = oracle_sql_string(raw);
  e.val.kind = oracle_vkind::v_str;
  e.val.text = raw;
  return e;
}

oracle_rand_expr oracle_date_leaf()
{
  string date = oracle_date_literal_safe();
  oracle_rand_expr e;
  e.sql = "date '" + date + "'";
  e.val.kind = oracle_vkind::v_date;
  e.val.text = date;
  return e;
}

oracle_rand_expr oracle_raw_leaf()
{
  size_t n = static_cast<size_t>(oracle_int(1, 16));
  string bytes;
  bytes.reserve(n);
  for (size_t i = 0; i < n; ++i)
    bytes += static_cast<char>(oracle_int(0, 255));
  oracle_rand_expr e;
  e.sql = oracle_raw_bytes_to_sql(bytes);
  e.val.kind = oracle_vkind::v_raw;
  e.val.text = bytes;
  return e;
}

bool oracle_align_num(const oracle_value &v, int target_scale,
                      long long &out)
{
  long long scaled = v.kind == oracle_vkind::v_num
                         ? v.scaled
                         : v.i;
  int scale = v.kind == oracle_vkind::v_num ? v.scale : 0;
  if (scale > target_scale)
    return false;
  long long factor =
      static_cast<long long>(oracle_pow10_ull(target_scale - scale));
  return oracle_mul_ll(scaled, factor, out);
}

int oracle_compare_num(const oracle_value &a, const oracle_value &b)
{
  int scale = std::max(a.kind == oracle_vkind::v_num ? a.scale : 0,
                       b.kind == oracle_vkind::v_num ? b.scale : 0);
  long long av = 0, bv = 0;
  oracle_align_num(a, scale, av);
  oracle_align_num(b, scale, bv);
  return av < bv ? -1 : (av > bv ? 1 : 0);
}

oracle_rand_expr oracle_num_expr(int depth);

oracle_rand_expr oracle_int_expr(int depth)
{
  if (depth <= 0 || oracle_chance(1, 2))
    return oracle_int_leaf(depth > 0);
  int op = oracle_int(0, 9);
  switch (op) {
  case 0:
  case 1: {
    oracle_rand_expr a = oracle_int_expr(depth - 1);
    oracle_rand_expr b = oracle_int_expr(depth - 1);
    long long r;
    bool ok = op == 0 ? oracle_add_ll(a.val.i, b.val.i, r)
                      : oracle_sub_ll(a.val.i, b.val.i, r);
    if (!ok)
      return oracle_int_leaf(true);
    oracle_rand_expr e;
    e.sql = "(" + a.sql + (op == 0 ? " + " : " - ") + b.sql + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = r;
    return e;
  }
  case 2: {
    oracle_rand_expr a = oracle_int_expr(depth - 1);
    oracle_rand_expr b = oracle_int_expr(depth - 1);
    if (std::abs(a.val.i) > 1000000000LL)
      a = oracle_int_leaf(true);
    if (std::abs(b.val.i) > 1000000000LL)
      b = oracle_int_leaf(true);
    long long r;
    if (!oracle_mul_ll(a.val.i, b.val.i, r))
      return oracle_int_leaf(true);
    oracle_rand_expr e;
    e.sql = "(" + a.sql + " * " + b.sql + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = r;
    return e;
  }
  case 3: {
    oracle_rand_expr a = oracle_int_leaf(true);
    long long b = oracle_int64_range(-1000000LL, 1000000LL);
    if (b == 0)
      b = oracle_chance(1, 2) ? 1 : -1;
    if (a.val.i == std::numeric_limits<long long>::min() && b == -1)
      a.val.i = 0;
    oracle_rand_expr e;
    e.sql = "mod(" + a.sql + ", " + to_string(b) + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = a.val.i % b;
    return e;
  }
  case 4: {
    oracle_rand_expr a = oracle_int_expr(depth - 1);
    if (a.val.i == std::numeric_limits<long long>::min())
      a = oracle_int_leaf(true);
    oracle_rand_expr e;
    e.sql = "abs(" + a.sql + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = a.val.i < 0 ? -a.val.i : a.val.i;
    return e;
  }
  case 5: {
    int n = oracle_int(2, 3);
    vector<oracle_rand_expr> args;
    long long best = 0;
    for (int i = 0; i < n; ++i) {
      args.push_back(oracle_int_expr(depth - 1));
      if (i == 0 || args.back().val.i > best)
        best = args.back().val.i;
    }
    bool greatest = oracle_chance(1, 2);
    if (!greatest) {
      best = args[0].val.i;
      for (auto &a : args)
        best = std::min(best, a.val.i);
    }
    oracle_rand_expr e;
    e.sql = string(greatest ? "greatest(" : "least(");
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) e.sql += ", ";
      e.sql += args[i].sql;
    }
    e.sql += ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = best;
    return e;
  }
  case 6: {
    oracle_rand_expr a = oracle_int_expr(depth - 1);
    oracle_rand_expr b = oracle_int_expr(depth - 1);
    if (a.val.i < 0) {
      if (a.val.i == std::numeric_limits<long long>::min())
        a = oracle_int_leaf(true);
      else {
        a.sql = "abs(" + a.sql + ")";
        a.val.i = -a.val.i;
      }
    }
    if (b.val.i < 0) {
      if (b.val.i == std::numeric_limits<long long>::min())
        b = oracle_int_leaf(true);
      else {
        b.sql = "abs(" + b.sql + ")";
        b.val.i = -b.val.i;
      }
    }
    oracle_rand_expr e;
    e.sql = "bitand(" + a.sql + ", " + b.sql + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = static_cast<long long>(
        static_cast<unsigned long long>(a.val.i) &
        static_cast<unsigned long long>(b.val.i));
    return e;
  }
  case 7: {
    oracle_rand_expr a = oracle_int_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "sign(" + a.sql + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = a.val.i < 0 ? -1 : (a.val.i > 0 ? 1 : 0);
    return e;
  }
  case 8: {
    long long base = oracle_int64_range(-10, 10);
    long long exp = oracle_int64_range(0, 8);
    long long result = 1;
    for (long long i = 0; i < exp; ++i) {
      long long next;
      if (!oracle_mul_ll(result, base, next))
        return oracle_int_leaf(true);
      result = next;
    }
    oracle_rand_expr e;
    e.sql = "power(" + to_string(base) + ", " + to_string(exp) + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = result;
    return e;
  }
  default: {
    oracle_rand_expr a = oracle_int_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "nvl(cast(null as number), " + a.sql + ")";
    e.val.kind = oracle_vkind::v_int;
    e.val.i = a.val.i;
    return e;
  }
  }
}

oracle_rand_expr oracle_num_expr(int depth)
{
  if (depth <= 0 || oracle_chance(1, 2))
    return oracle_num_leaf(depth > 0);
  int op = oracle_int(0, 9);
  switch (op) {
  case 0:
  case 1: {
    oracle_rand_expr a = oracle_num_expr(depth - 1);
    oracle_rand_expr b = oracle_num_expr(depth - 1);
    int scale = std::max(a.val.scale, b.val.scale);
    long long av, bv, r;
    if (!oracle_align_num(a.val, scale, av) ||
        !oracle_align_num(b.val, scale, bv))
      return oracle_num_leaf(true);
    if (!(op == 0 ? oracle_add_ll(av, bv, r)
                  : oracle_sub_ll(av, bv, r)))
      return oracle_num_leaf(true);
    oracle_rand_expr e;
    e.sql = "(" + a.sql + (op == 0 ? " + " : " - ") + b.sql + ")";
    e.val.kind = oracle_vkind::v_num;
    e.val.scaled = r;
    e.val.scale = scale;
    return e;
  }
  case 2: {
    oracle_rand_expr a = oracle_num_leaf(true);
    oracle_rand_expr b = oracle_num_leaf(true);
    long long r;
    int scale = a.val.scale + b.val.scale;
    if (scale > 8 || !oracle_mul_ll(a.val.scaled, b.val.scaled, r))
      return oracle_num_leaf(true);
    oracle_rand_expr e;
    e.sql = "(" + a.sql + " * " + b.sql + ")";
    e.val.kind = oracle_vkind::v_num;
    e.val.scaled = r;
    e.val.scale = scale;
    return e;
  }
  case 3:
  case 4: {
    oracle_rand_expr a = oracle_num_expr(depth - 1);
    int digits = oracle_int(-2, 4);
    bool round_op = op == 3;
    long long scaled = a.val.scaled;
    int scale = a.val.scale;
    if (digits >= scale) {
      // Nothing to drop.
    } else {
      int drop = scale - digits;
      long long div = static_cast<long long>(oracle_pow10_ull(drop));
      long long q = scaled / div;
      long long r = scaled % div;
      if (round_op) {
        unsigned long long ar = r < 0
            ? static_cast<unsigned long long>(-(r + 1)) + 1ULL
            : static_cast<unsigned long long>(r);
        if (ar * 2ULL >= static_cast<unsigned long long>(div))
          q += scaled < 0 ? -1 : 1;
      }
      scaled = q;
      scale = digits;
      if (scale < 0) {
        long long factor = static_cast<long long>(oracle_pow10_ull(-scale));
        if (!oracle_mul_ll(scaled, factor, scaled))
          return oracle_num_leaf(true);
        scale = 0;
      }
    }
    oracle_rand_expr e;
    e.sql = string(round_op ? "round(" : "trunc(") + a.sql + ", " +
             to_string(digits) + ")";
    e.val.kind = oracle_vkind::v_num;
    e.val.scaled = scaled;
    e.val.scale = scale;
    return e;
  }
  case 5: {
    oracle_rand_expr a = oracle_num_expr(depth - 1);
    long long p = static_cast<long long>(oracle_pow10_ull(a.val.scale));
    long long q = a.val.scaled / p;
    long long r = a.val.scaled % p;
    bool ceil_op = oracle_chance(1, 2);
    long long result = q;
    if (r != 0)
      result += ceil_op ? (a.val.scaled > 0 ? 1 : 0)
                        : (a.val.scaled < 0 ? -1 : 0);
    oracle_rand_expr e;
    e.sql = string(ceil_op ? "ceil(" : "floor(") + a.sql + ")";
    e.val.kind = oracle_vkind::v_num;
    e.val.scaled = result;
    e.val.scale = 0;
    return e;
  }
  case 6: {
    oracle_rand_expr a = oracle_num_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "abs(" + a.sql + ")";
    e.val = a.val;
    if (e.val.scaled < 0)
      e.val.scaled = -e.val.scaled;
    return e;
  }
  case 7: {
    int n = oracle_int(2, 3);
    vector<oracle_rand_expr> args;
    for (int i = 0; i < n; ++i)
      args.push_back(oracle_num_expr(depth - 1));
    bool greatest = oracle_chance(1, 2);
    int chosen = 0;
    for (int i = 1; i < n; ++i) {
      int cmp = oracle_compare_num(args[static_cast<size_t>(i)].val,
                                   args[static_cast<size_t>(chosen)].val);
      if ((greatest && cmp > 0) || (!greatest && cmp < 0))
        chosen = i;
    }
    oracle_rand_expr e;
    e.sql = string(greatest ? "greatest(" : "least(");
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) e.sql += ", ";
      e.sql += args[i].sql;
    }
    e.sql += ")";
    e.val = args[static_cast<size_t>(chosen)].val;
    return e;
  }
  case 8: {
    oracle_rand_expr a = oracle_num_leaf(true);
    oracle_rand_expr e;
    e.sql = "to_number(" + oracle_sql_string(
        oracle_num_literal(a.val.scaled, a.val.scale)) + ")";
    e.val = a.val;
    return e;
  }
  default: {
    oracle_rand_expr a = oracle_num_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "nvl(cast(null as number), " + a.sql + ")";
    e.val = a.val;
    return e;
  }
  }
}

oracle_rand_expr oracle_str_expr(int depth, bool ascii_only = false)
{
  if (depth <= 0 || oracle_chance(2, 5))
    return oracle_str_leaf(ascii_only);
  int op = oracle_int(0, 11);
  switch (op) {
  case 0: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    oracle_rand_expr b = oracle_str_expr(depth - 1, ascii_only);
    oracle_rand_expr e;
    e.sql = "(" + a.sql + " || " + b.sql + ")";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = a.val.text + b.val.text;
    if (e.val.text.size() > 3000)
      return oracle_str_leaf(ascii_only);
    return e;
  }
  case 1: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, true);
    int which = oracle_int(0, 2);
    oracle_rand_expr e;
    e.val.kind = oracle_vkind::v_str;
    if (which == 0) {
      e.sql = "upper(" + a.sql + ")";
      e.val.text = oracle_ascii_upper(a.val.text);
    } else if (which == 1) {
      e.sql = "lower(" + a.sql + ")";
      e.val.text = oracle_ascii_lower(a.val.text);
    } else {
      e.sql = "initcap(" + a.sql + ")";
      e.val.text = oracle_ascii_initcap(a.val.text);
    }
    return e;
  }
  case 2: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    int n = oracle_utf8_length(a.val.text);
    int start = oracle_int(1, std::max(1, n + 1));
    int len = oracle_int(1, std::max(1, n + 2));
    oracle_rand_expr e;
    e.sql = "substr(" + a.sql + ", " + to_string(start) + ", " +
            to_string(len) + ")";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = oracle_utf8_substr(a.val.text, start, len);
    return e;
  }
  case 3: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    string from = oracle_random_text(false, false);
    if (from.empty())
      from = "a";
    string to = oracle_random_text(false, true);
    oracle_rand_expr e;
    e.sql = "replace(" + a.sql + ", " + oracle_sql_string(from) + ", " +
            oracle_sql_string(to) + ")";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = oracle_replace_all_ascii(a.val.text, from, to);
    if (e.val.text.size() > 3000)
      return oracle_str_leaf(ascii_only);
    return e;
  }
  case 4: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    int which = oracle_int(0, 2);
    oracle_rand_expr e;
    e.val.kind = oracle_vkind::v_str;
    if (which == 0) {
      e.sql = "ltrim(" + a.sql + ")";
      e.val.text = oracle_trim_chars(a.val.text, true, false);
    } else if (which == 1) {
      e.sql = "rtrim(" + a.sql + ")";
      e.val.text = oracle_trim_chars(a.val.text, false, true);
    } else {
      e.sql = "trim(" + a.sql + ")";
      e.val.text = oracle_trim_chars(a.val.text, true, true);
    }
    return e;
  }
  case 5: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, true);
    string pad = oracle_random_text(false, false);
    if (pad.empty())
      pad = "x";
    int width = oracle_int(1, 120);
    bool left = oracle_int(0, 1) != 0;
    oracle_rand_expr e;
    e.sql = string(left ? "lpad(" : "rpad(") + a.sql + ", " +
            to_string(width) + ", " + oracle_sql_string(pad) + ")";
    e.val.kind = oracle_vkind::v_str;
    if (a.val.text.empty())
      e.val.text.clear();  // NULL propagates through LPAD/RPAD in Oracle.
    else
      e.val.text = oracle_pad_ascii(a.val.text, width, pad, left);
    return e;
  }
  case 6: {
    unsigned int cp = static_cast<unsigned int>(oracle_int(32, 126));
    string raw;
    oracle_append_utf8(raw, cp);
    oracle_rand_expr e;
    e.sql = "chr(" + to_string(cp) + ")";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = raw;
    return e;
  }
  case 7: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    oracle_rand_expr e;
    if (oracle_chance(1, 2))
      e.sql = "nvl(cast(null as varchar2(4000)), " + a.sql + ")";
    else
      e.sql = "nvl2(cast(null as varchar2(4000)), 'x', " + a.sql + ")";
    e.val = a.val;
    return e;
  }
  case 8: {
    oracle_rand_expr d = oracle_date_leaf();
    oracle_rand_expr e;
    e.sql = "to_char(" + d.sql + ", 'YYYY-MM-DD')";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = d.val.text;
    return e;
  }
  case 9: {
    long long selector = oracle_int64_range(-1000, 1000);
    long long key1 = oracle_int64_range(-1000, 1000);
    long long key2 = oracle_int64_range(-1000, 1000);
    if (key2 == key1)
      key2 += 1;
    string v1 = oracle_random_text(false, true);
    string v2 = oracle_random_text(false, true);
    string vd = oracle_random_text(false, true);
    oracle_rand_expr e;
    e.sql = "decode(" + to_string(selector) + ", " + to_string(key1) + ", " +
            oracle_sql_string(v1) + ", " + to_string(key2) + ", " +
            oracle_sql_string(v2) + ", " + oracle_sql_string(vd) + ")";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = selector == key1 ? v1 : (selector == key2 ? v2 : vd);
    return e;
  }
  case 10: {
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    string raw = a.val.text;
    if (raw.empty())
      raw = "x";
    if (raw.size() > 1500)
      raw = "x";
    string bytes = raw;
    oracle_rand_expr e;
    e.sql = "utl_raw.cast_to_varchar2(hextoraw('" +
            oracle_hex_of_bytes(bytes) + "'))";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = raw;
    return e;
  }
  default: {
    oracle_rand_expr guard = oracle_int_expr(depth - 1);
    oracle_rand_expr a = oracle_str_expr(depth - 1, ascii_only);
    oracle_rand_expr b = oracle_str_expr(depth - 1, ascii_only);
    long long threshold = oracle_int64_range(-1000, 1000);
    bool ge = oracle_chance(1, 2);
    bool take_a = ge ? (guard.val.i >= threshold) : (guard.val.i < threshold);
    oracle_rand_expr e;
    e.sql = "case when (" + guard.sql + ") " + (ge ? ">= " : "< ") +
            to_string(threshold) + " then " + a.sql + " else " + b.sql +
            " end";
    e.val.kind = oracle_vkind::v_str;
    e.val.text = take_a ? a.val.text : b.val.text;
    return e;
  }
  }
}

oracle_rand_expr oracle_date_expr(int depth)
{
  if (depth <= 0 || oracle_chance(2, 5))
    return oracle_date_leaf();
  int op = oracle_int(0, 5);
  switch (op) {
  case 0: {
    oracle_rand_expr d = oracle_date_expr(depth - 1);
    int delta = oracle_int(0, 10000);
    bool add = oracle_chance(1, 2);
    string candidate = oracle_add_days(d.val.text, add ? delta : -delta);
    if (!oracle_date_literal_in_range(candidate))
      return oracle_date_leaf();
    oracle_rand_expr e;
    e.sql = "(" + d.sql + (add ? " + " : " - ") + to_string(delta) +
            ")";
    e.val.kind = oracle_vkind::v_date;
    e.val.text = candidate;
    return e;
  }
  case 1: {
    oracle_rand_expr d = oracle_date_expr(depth - 1);
    int delta = oracle_int(-36, 36);
    string candidate = oracle_add_months(d.val.text, delta);
    if (!oracle_date_literal_in_range(candidate))
      return oracle_date_leaf();
    oracle_rand_expr e;
    e.sql = "add_months(" + d.sql + ", " + to_string(delta) + ")";
    e.val.kind = oracle_vkind::v_date;
    e.val.text = candidate;
    return e;
  }
  case 2: {
    static const char *names[] = {"MONDAY", "TUESDAY", "WEDNESDAY",
                                  "THURSDAY", "FRIDAY", "SATURDAY",
                                  "SUNDAY"};
    oracle_rand_expr d = oracle_date_expr(depth - 1);
    int idx = oracle_int(0, 6);
    string candidate = oracle_next_day(d.val.text, idx);
    if (!oracle_date_literal_in_range(candidate))
      return oracle_date_leaf();
    oracle_rand_expr e;
    e.sql = "next_day(" + d.sql + ", '" + names[idx] + "')";
    e.val.kind = oracle_vkind::v_date;
    e.val.text = candidate;
    return e;
  }
  case 3: {
    oracle_rand_expr d = oracle_date_expr(depth - 1);
    oracle_date_parts p = oracle_parse_date(d.val.text);
    oracle_rand_expr e;
    e.sql = "trunc(" + d.sql + ", 'MM')";
    e.val.kind = oracle_vkind::v_date;
    e.val.text = oracle_format_date({p.y, p.m, 1});
    return e;
  }
  case 4: {
    oracle_rand_expr d = oracle_date_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "last_day(" + d.sql + ")";
    e.val.kind = oracle_vkind::v_date;
    e.val.text = oracle_last_day(d.val.text);
    return e;
  }
  default: {
    oracle_rand_expr d = oracle_date_leaf();
    oracle_rand_expr e;
    e.sql = "to_date('" + d.val.text + "', 'YYYY-MM-DD')";
    e.val = d.val;
    return e;
  }
  }
}

oracle_rand_expr oracle_raw_expr(int depth)
{
  if (depth <= 0 || oracle_chance(1, 2))
    return oracle_raw_leaf();
  int op = oracle_int(0, 3);
  switch (op) {
  case 0: {
    oracle_rand_expr a = oracle_raw_leaf();
    string ascii = oracle_random_text(false, false);
    if (ascii.empty())
      ascii = "a";
    oracle_rand_expr e;
    e.sql = "utl_raw.cast_to_raw(" + oracle_sql_string(ascii) + ")";
    e.val.kind = oracle_vkind::v_raw;
    e.val.text = ascii;
    return e;
  }
  case 1: {
    oracle_rand_expr a = oracle_raw_expr(depth - 1);
    int n = static_cast<int>(a.val.text.size());
    if (n <= 0)
      return a;
    int start = oracle_int(1, n);
    int len = oracle_int(1, n - start + 1);
    string part = a.val.text.substr(static_cast<size_t>(start - 1),
                                    static_cast<size_t>(len));
    oracle_rand_expr e;
    e.sql = "utl_raw.substr(" + a.sql + ", " + to_string(start) + ", " +
            to_string(len) + ")";
    e.val.kind = oracle_vkind::v_raw;
    e.val.text = part;
    return e;
  }
  case 2: {
    oracle_rand_expr a = oracle_raw_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "utl_encode.base64_decode(utl_encode.base64_encode(" + a.sql +
            "))";
    e.val = a.val;
    return e;
  }
  default: {
    oracle_rand_expr a = oracle_raw_expr(depth - 1);
    oracle_rand_expr b = oracle_raw_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "utl_raw.concat(" + a.sql + ", " + b.sql + ")";
    e.val.kind = oracle_vkind::v_raw;
    e.val.text = a.val.text + b.val.text;
    return e;
  }
  }
}

string oracle_expr_matches_value(const oracle_rand_expr &e)
{
  switch (e.val.kind) {
  case oracle_vkind::v_int:
    return "(" + e.sql + ") = " + to_string(e.val.i);
  case oracle_vkind::v_num:
    return "(" + e.sql + ") = " +
           oracle_num_literal(e.val.scaled, e.val.scale);
  case oracle_vkind::v_str:
    if (e.val.text.empty())
      return "(" + e.sql + ") is null";
    return "(" + e.sql + ") = " + oracle_sql_string(e.val.text);
  case oracle_vkind::v_date:
    return "(" + e.sql + ") = date '" + e.val.text + "'";
  case oracle_vkind::v_raw:
    if (e.val.text.empty())
      return "coalesce(utl_raw.length(" + e.sql + "), 0) = 0";
    return "rawtohex(" + e.sql + ") = '" + oracle_hex_of_bytes(e.val.text) +
           "'";
  }
  return "1 = 0";
}

oracle_rand_expr oracle_random_typed_expr(int depth, oracle_vkind kind)
{
  switch (kind) {
  case oracle_vkind::v_int:
    return oracle_int_expr(depth);
  case oracle_vkind::v_num:
    return oracle_num_expr(depth);
  case oracle_vkind::v_str:
    return oracle_str_expr(depth, false);
  case oracle_vkind::v_date:
    return oracle_date_expr(depth);
  case oracle_vkind::v_raw:
    return oracle_raw_expr(depth);
  }
  return oracle_int_leaf(true);
}

// Build a random assertion from composed expressions and helper predicates.
string oracle_random_expression_check()
{
  int kind = oracle_int(0, 12);
  int depth = oracle_int(1, 3);
  if (kind <= 1) {
    oracle_rand_expr e = oracle_int_expr(depth);
    return oracle_expr_matches_value(e);
  }
  if (kind <= 3) {
    oracle_rand_expr e = oracle_num_expr(depth);
    return oracle_expr_matches_value(e);
  }
  if (kind == 4) {
    oracle_rand_expr e = oracle_str_expr(depth, false);
    return oracle_expr_matches_value(e);
  }
  if (kind == 5) {
    oracle_rand_expr e = oracle_date_expr(depth);
    return oracle_expr_matches_value(e);
  }
  if (kind == 6) {
    oracle_rand_expr e = oracle_raw_expr(depth);
    return oracle_expr_matches_value(e);
  }
  if (kind == 7) {
    oracle_rand_expr e = oracle_str_expr(depth - 1, false);
    int which = oracle_int(0, 3);
    if (e.val.text.empty()) {
      const char *fn = which == 0 || which == 1 ? "length"
                       : which == 2 ? "lengthb" : "vsize";
      return string(fn) + "(" + e.sql + ") is null";
    }
    ostringstream cond;
    if (which == 0 || which == 1) {
      cond << "length(" << e.sql << ") = " << oracle_utf8_length(e.val.text);
    } else if (which == 2) {
      cond << "lengthb(" << e.sql << ") = " << e.val.text.size();
    } else {
      cond << "vsize(" << e.sql << ") = " << e.val.text.size();
    }
    return cond.str();
  }
  if (kind == 8) {
    oracle_rand_expr e = oracle_date_expr(depth - 1);
    oracle_date_parts p = oracle_parse_date(e.val.text);
    int which = oracle_int(0, 4);
    if (which == 0)
      return "extract(year from " + e.sql + ") = " + to_string(p.y);
    if (which == 1)
      return "extract(month from " + e.sql + ") = " + to_string(p.m);
    if (which == 2)
      return "extract(day from " + e.sql + ") = " + to_string(p.d);
    if (which == 3)
      return "to_char(" + e.sql + ", 'YYYY-MM-DD') = '" + e.val.text + "'";
    return oracle_expr_matches_value(e);
  }
  if (kind == 9) {
    oracle_rand_expr e = oracle_raw_expr(depth - 1);
    if (oracle_chance(1, 2))
      return "utl_raw.length(" + e.sql + ") = " +
             to_string(e.val.text.size());
    int which = oracle_int(0, 2);
    if (which == 0) {
      oracle_rand_expr a = oracle_str_expr(depth - 1, true);
      if (a.val.text.empty()) {
        a.sql = "nvl(" + a.sql + ", 'z')";
        a.val.text = "z";
      }
      string needle = oracle_random_text(false, false);
      if (needle.empty())
        needle = "x";
      int pos = static_cast<int>(a.val.text.find(needle));
      pos = pos == static_cast<int>(string::npos) ? 0 : pos + 1;
      return "instr(" + a.sql + ", " + oracle_sql_string(needle) + ") = " +
             to_string(pos);
    }
    if (which == 1) {
      oracle_rand_expr a = oracle_str_expr(depth - 1, true);
      if (a.val.text.empty()) {
        a.sql = "nvl(" + a.sql + ", 'z')";
        a.val.text = "z";
      }
      return "ascii(" + a.sql + ") = " +
             to_string(static_cast<unsigned char>(a.val.text[0]));
    }
    oracle_rand_expr a = oracle_str_expr(depth - 1, true);
    if (a.val.text.empty())
      a = oracle_str_leaf(true);
    int width = static_cast<int>(a.val.text.size()) + oracle_int(1, 5);
    string need = "lpad(" + a.sql + ", " + to_string(width) + ", 'x')";
    return "length(" + need + ") = " +
           to_string(static_cast<int>(
               oracle_pad_ascii(a.val.text, width, "x", true).size()));
  }
  if (kind == 10) {
    // Predicate composition: equality/inequality/between/in over generated
    // typed values, with the expected truth value evaluated in C++.
    oracle_vkind vk = static_cast<oracle_vkind>(oracle_int(0, 4));
    oracle_rand_expr e = oracle_random_typed_expr(depth - 1, vk);
    int form = oracle_int(0, 3);
    if (form == 0)
      return oracle_expr_matches_value(e);
    if (form == 1 && vk == oracle_vkind::v_int) {
      long long lo, hi;
      if (!oracle_sub_ll(e.val.i, oracle_int(0, 1000), lo) ||
          !oracle_add_ll(e.val.i, oracle_int(0, 1000), hi))
        return oracle_expr_matches_value(e);
      return "(" + e.sql + ") between " + to_string(lo) + " and " +
             to_string(hi);
    }
    if (form == 2 && vk == oracle_vkind::v_str) {
      if (e.val.text.empty())
        return oracle_expr_matches_value(e);
      string extra = oracle_random_text(false, true);
      if (extra.empty())
        extra = e.val.text;
      return "(" + e.sql + ") in (" + oracle_sql_string(e.val.text) + ", " +
             oracle_sql_string(extra) + ")";
    }
    if (form == 3) {
      string expected = oracle_expr_matches_value(e);
      return "(" + expected + ") or (" + e.sql + ") is not null";
    }
    return oracle_expr_matches_value(e);
  }
  if (kind == 11) {
    // Oracle CHR(n) is the minimal big-endian byte sequence of n, not the
    // UTF-8 encoding of Unicode code point n. Check it through RAW bytes so
    // the expectation is exact for every code point.
    unsigned int cp = static_cast<unsigned int>(oracle_int(0, 0x10FFFF));
    vector<unsigned char> bytes;
    if (cp == 0)
      bytes.push_back(0);
    for (unsigned int v = cp; v; v >>= 8)
      bytes.push_back(static_cast<unsigned char>(v & 0xff));
    std::reverse(bytes.begin(), bytes.end());
    string raw(bytes.begin(), bytes.end());
    return "rawtohex(utl_raw.cast_to_raw(chr(" + to_string(cp) +
           "))) = '" + oracle_ascii_hex(raw) + "'";
  }
  oracle_rand_expr e = oracle_str_expr(depth, false);
  return oracle_expr_matches_value(e);
}

bool oracle_available_always(struct scope *) { return true; }

bool available_package_proc(struct scope *s)
{
  return s && s->schema && !s->schema->package_procedures.empty();
}

string oracle_fixture_package(scope *s)
{
  if (!s || !s->schema)
    return "";
  for (auto &r : s->schema->routines) {
    if (r.name == "f_add" && r.argtypes.size() == 2 && !r.schema.empty())
      return r.schema;
  }
  return "";
}

struct oracle_package_call_stmt : prod {
  package_proc *pp = 0;
  vector<string> parms;
  bool checked = false;
  string pkg;
  long long state_value = 0;
  oracle_package_call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes)
      parms.push_back(oracle_call_arg_literal(at));
    pkg = oracle_fixture_package(s);
    if (!pkg.empty()) {
      checked = true;
      state_value = oracle_int64_range(-1000000000LL, 1000000000LL);
    }
  }
  bool result_checked() const override { return checked; }
  virtual void out(ostream &out) {
    out << "call " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << ")";
    if (checked) {
      out << "; call " << pkg << ".p_state_set(" << state_value
          << "); select case when " << pkg << ".f_state_get() = "
          << state_value << " then 1 else 0 end from dual";
    }
  }
};

struct oracle_plsql_block_stmt : prod {
  string text;
  oracle_plsql_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long init = oracle_int64_range(-1000000LL, 1000000LL);
    long long expected = init;
    ostringstream out;
    int nops = oracle_int(2, 5);
    for (int i = 0; i < nops; ++i) {
      long long cand = expected;
      switch (oracle_int(0, 7)) {
      case 0: {
        long long d = oracle_int64_range(-100000LL, 100000LL);
        if (oracle_add_ll(expected, d, cand)) {
          out << " v := v + " << d << ";";
          expected = cand;
        }
        break;
      }
      case 1: {
        long long d = oracle_int64_range(-100000LL, 100000LL);
        if (oracle_add_ll(expected, -d, cand)) {
          out << " v := v - " << d << ";";
          expected = cand;
        }
        break;
      }
      case 2: {
        long long d = oracle_int64_range(-5LL, 5LL);
        if (oracle_mul_ll(expected, d, cand)) {
          out << " v := v * " << d << ";";
          expected = cand;
        }
        break;
      }
      case 3: {
        long long d = oracle_int64_range(1, 1000);
        long long threshold = oracle_int64_range(expected - 100000LL,
                                                 expected + 100000LL);
        bool take = expected > threshold;
        long long nv;
        if (!oracle_add_ll(expected, take ? d : -d, nv))
          break;
        out << " if v > " << threshold << " then v := v + " << d
            << "; else v := v - " << d << "; end if;";
        expected = nv;
        break;
      }
      case 4: {
        int n = oracle_int(1, 8);
        long long d = oracle_int64_range(-10000LL, 10000LL);
        long long delta, nv;
        if (!oracle_mul_ll(n, d, delta) || !oracle_add_ll(expected, delta, nv))
          break;
        out << " for i_" << i << " in 1.." << n << " loop v := v + " << d
            << "; end loop;";
        expected = nv;
        break;
      }
      case 5: {
        int n = oracle_int(1, 6);
        long long step = oracle_int64_range(1, 1000);
        long long delta, threshold;
        if (!oracle_mul_ll(n, step, delta) ||
            !oracle_add_ll(expected, -delta, threshold))
          break;
        out << " while v > " << threshold << " loop v := v - " << step
            << "; end loop;";
        expected = threshold;
        break;
      }
      case 6: {
        long long d = oracle_int64_range(-1000LL, 1000LL);
        long long threshold = expected;
        long long nv;
        if (!oracle_add_ll(expected, d, nv) ||
            !oracle_add_ll(expected, -d, cand))
          break;
        out << " case when v = " << threshold << " then v := v + " << d
            << "; else v := v - " << d << "; end case;";
        expected = threshold == expected ? nv : cand;
        break;
      }
      default: {
        long long threshold = oracle_int64_range(expected - 100000LL,
                                                 expected + 100000LL);
        long long d = oracle_int64_range(1, 1000);
        bool take = expected > threshold;
        long long nv;
        if (!oracle_add_ll(expected, take ? -d : d, nv))
          break;
        out << " if v > " << threshold << " then v := v - " << d
            << "; else v := v + " << d << "; end if;";
        expected = nv;
        break;
      }
      }
    }
    ostringstream all;
    all << "declare v number := " << init
        << "; e exception; begin" << out.str() << " if v <> " << expected
        << " then raise e; end if; end; select 1 from dual";
    text = all.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_cursor_stmt : prod {
  string text;
  oracle_plsql_cursor_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-500000000LL, 500000000LL);
    long long k2 = k + oracle_int64_range(1, 1000);
    ostringstream cur;
    switch (oracle_int(0, 3)) {
    case 0:
      cur << "declare cursor c1 is select " << k
          << " as x from dual; e exception;"
          << " begin for r in c1 loop if r.x <> " << k
          << " then raise e; end if; end loop; end; select 1 from dual";
      break;
    case 1:
      cur << "declare cursor c1 is select " << k
          << " as x from dual union all select " << k2
          << " as x from dual; cnt integer := 0; sm number := 0; e exception;"
          << " begin for r in c1 loop cnt := cnt + 1; sm := sm + r.x;"
          << " end loop; if cnt <> 2 or sm <> " << (k + k2)
          << " then raise e; end if; end; select 1 from dual";
      break;
    case 2:
      cur << "declare cursor c1(p number) is select p as x from dual;"
          << " e exception; begin for r in c1(" << k
          << ") loop if r.x <> " << k
          << " then raise e; end if; end loop; end; select 1 from dual";
      break;
    default:
      cur << "declare c sys_refcursor; v number; e exception; begin"
          << " open c for select " << k << " as x from dual;"
          << " fetch c into v; close c; if v <> " << k
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    text = cur.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_function_stmt : prod {
  string text;
  oracle_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = oracle_name(s, "sqlsmith_ofn");
    string clause = oracle_chance(1, 2) ? "as" : "is";
    bool deterministic = oracle_chance(1, 4);
    int mode = oracle_int(0, 2);
    out << "create ";
    if (oracle_chance(1, 2))
      out << "or replace ";
    if (mode == 0) {
      long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
      out << "function " << name << " return number " << clause
          << " begin return " << k << "; end;";
      out << " select case when " << name << "() = " << k
          << " then 1 else 0 end from dual";
    } else if (mode == 1) {
      long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
      long long x = oracle_int64_range(-1000000LL, 1000000LL);
      long long expected;
      if (!oracle_add_ll(x, k, expected))
        expected = k;
      out << "function " << name << "(x number) return number "
          << (deterministic ? "deterministic " : "") << clause
          << " begin return x + " << k << "; end;";
      out << " select case when " << name << "(" << x << ") = " << expected
          << " then 1 else 0 end from dual";
    } else {
      long long k = oracle_int64_range(-1000000LL, 1000000LL);
      long long x = oracle_int64_range(-1000LL, 1000LL);
      long long y = oracle_int64_range(-1000LL, 1000LL);
      long long product, expected;
      if (!oracle_mul_ll(x, y, product) ||
          !oracle_add_ll(product, k, expected)) {
        product = 0;
        expected = k;
      }
      out << "function " << name
          << "(x number, y number) return number "
          << (deterministic ? "deterministic " : "") << clause
          << " begin return x * y + " << k << "; end;";
      out << " select case when " << name << "(" << x << ", " << y
          << ") = " << expected << " then 1 else 0 end from dual";
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_procedure_stmt : prod {
  string text;
  oracle_procedure_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = oracle_name(s, "sqlsmith_opro");
    out << "create or replace procedure " << name;
    string args;
    int mode = oracle_int(0, 2);
    if (mode == 0) {
      out << "(x number)";
      args = "(" + to_string(oracle_int64_range(-1000000LL, 1000000LL)) + ")";
    } else if (mode == 1) {
      out << "(x in number)";
      args = "(" + to_string(oracle_int64_range(-1000000LL, 1000000LL)) + ")";
    } else {
      string sarg = oracle_random_text(false, false);
      if (sarg.empty())
        sarg = "x";
      sarg = sarg.substr(0, static_cast<size_t>(oracle_int(1, 30)));
      out << "(x number, y varchar2)";
      args = "(" + to_string(oracle_int64_range(-1000000LL, 1000000LL)) +
             ", " + oracle_sql_string(sarg) + ")";
    }
    out << (oracle_chance(1, 2) ? " as" : " is") << " begin null; end;"
        << " call " << name << args << "; select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_overload_stmt : prod {
  string text;
  oracle_package_overload_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkgo");
    long long k = oracle_int64_range(-1000000LL, 1000000LL);
    long long x = oracle_int64_range(-1000000LL, 1000000LL);
    long long expected;
    if (!oracle_add_ll(x, k, expected))
      expected = k;
    string sarg = oracle_random_text(false, false);
    if (sarg.empty())
      sarg = "abc";
    sarg = sarg.substr(0, static_cast<size_t>(oracle_int(1, 30)));
    ostringstream out;
    out << "create or replace package " << name
        << " as function f(x number) return number;"
        << " function f(x varchar2) return varchar2;"
        << " procedure p(x number); end;"
        << " create or replace package body " << name
        << " as function f(x number) return number as begin return x + "
        << k << "; end;"
        << " function f(x varchar2) return varchar2 as begin return x; end;"
        << " procedure p(x number) as begin null; end; end;"
        << " select case when " << name << ".f(" << x << ") = " << expected
        << " and " << name << ".f(" << oracle_sql_string(sarg) << ") = "
        << oracle_sql_string(sarg) << " then 1 else 0 end from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_select_into_stmt : prod {
  string text;
  oracle_select_into_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "t";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 30)));
    string toks = oracle_sql_string(tok);
    bool no_row = oracle_chance(2, 3);
    if (oracle_chance(1, 2)) {
      out << "declare v number; e exception;";
      if (no_row) {
        out << " found boolean := false; begin begin select " << k
            << " into v from dual where 1 = 0"
            << "; exception when no_data_found then found := true; end;"
            << " if not found then raise e; end if; end; select 1 from dual";
      } else {
        out << " begin select " << k << " into v from dual; if v <> " << k
            << " then raise e; end if; end; select 1 from dual";
      }
    } else {
      out << "declare a number; b varchar2(100); e exception;";
      if (no_row) {
        out << " found boolean := false; begin begin select " << k << ", "
            << toks << " into a, b from dual where 1 = 0"
            << "; exception when no_data_found then found := true; end;"
            << " if not found then raise e; end if; end; select 1 from dual";
      } else {
        out << " begin select " << k << ", " << toks
            << " into a, b from dual; if a <> " << k << " or b <> " << toks
            << " then raise e; end if; end; select 1 from dual";
      }
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dual_select_stmt : prod {
  string text;
  oracle_dual_select_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<string> conds;
    int n = oracle_int(1, 2);
    for (int i = 0; i < n; ++i) {
      if (oracle_chance(3, 4)) {
        conds.push_back(oracle_random_expression_check());
        continue;
      }
      string cond;
      switch (oracle_int(0, 5)) {
      case 0: {
        int rows = oracle_int(1, 25);
        string src = "select 1 v from dual";
        for (int r = 1; r < rows; ++r)
          src += " union all select 1 from dual";
        cond = oracle_check_equal("(select count(*) from (" + src + "))",
                                  to_string(rows));
        break;
      }
      case 1: {
        long long k = oracle_int64_range(-1000000LL, 1000000LL);
        string small = to_string(oracle_int64_range(-1000000LL, 1000000LL));
        string num = oracle_num_literal(
            oracle_int64_range(-1000000LL, 1000000LL), oracle_int(0, 3));
        int which = oracle_int(0, 3);
        if (which == 0)
          cond = oracle_check_equal(
              "nvl(cast(null as number), " + small + ")", small);
        else if (which == 1)
          cond = oracle_check_string(
              "decode(" + to_string(k % 3) + ", 0, 'a', 1, 'b', 'c')",
              k % 3 == 0 ? "a" : (k % 3 == 1 ? "b" : "c"));
        else if (which == 2)
          cond = oracle_check_equal(
              "to_number(to_char(" + to_string(k) + "))", to_string(k));
        else
          cond = oracle_check_equal("to_number(" + oracle_sql_string(num) +
                                    ")", num);
        break;
      }
      case 2: {
        long long k = oracle_int64_range(-1000000LL, 1000000LL);
        string tok = oracle_random_text(false, false);
        if (tok.empty())
          tok = "s";
        tok = tok.substr(0, 20);
        cond = oracle_chance(1, 2)
                   ? oracle_check_equal(
                         "cast(" + to_string(k) + " as number)",
                         to_string(k))
                   : oracle_check_string(
                         "cast(" + oracle_sql_string(tok) +
                             " as varchar2(100))",
                         tok);
        break;
      }
      case 3: {
        long long k = oracle_int64_range(-1000000LL, 1000000LL);
        cond = oracle_check_equal(
            "(select count(*) from (select rownum from dual where exists"
            " (select " + to_string(k) + " from dual)))",
            "1");
        break;
      }
      case 4: {
        string date = oracle_date_literal_safe();
        oracle_date_parts pdate = oracle_parse_date(date);
        string ts = oracle_timestamp_literal_safe();
        if (oracle_chance(1, 2))
          cond = oracle_check_equal(
              "extract(year from date '" + date + "')",
              to_string(pdate.y));
        else
          cond = oracle_check_equal(
              "to_date('" + date + "', 'YYYY-MM-DD')",
              "date '" + date + "'");
        if (oracle_chance(1, 4))
          cond = oracle_check_equal(
              "to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS')",
              "timestamp '" + ts + "'");
        break;
      }
      default: {
        string tok = oracle_random_text(false, false);
        if (tok.empty())
          tok = "a";
        cond = oracle_check_equal("length(" + oracle_sql_string(tok) + ")",
                                  to_string(tok.size()));
        break;
      }
      }
      conds.push_back(cond);
    }
    string q = oracle_check_query(conds);
    switch (oracle_int(0, 2)) {
    case 0:
      text = q;
      break;
    case 1:
      text = "select * from (" + q + ") q";
      break;
    default:
      text = "with base as (select 1 x from dual) " +
             q.substr(0, q.rfind(" from dual")) + " from base";
      break;
    }
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_block_stmt : prod {
  package_proc *pp = 0;
  vector<string> parms;
  bool checked = false;
  string pkg;
  int state_value = 0;
  oracle_package_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes)
      parms.push_back(oracle_call_arg_literal(at));
    pkg = oracle_fixture_package(s);
    if (!pkg.empty()) {
      checked = true;
      state_value = oracle_int(-99, 99);
    }
  }
  bool result_checked() const override { return checked; }
  virtual void out(ostream &out) {
    out << "begin " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << ");";
    if (checked)
      out << " " << pkg << ".p_state_set(" << state_value << ");";
    out << " end;";
    if (checked)
      out << " select case when " << pkg << ".f_state_get() = " << state_value
          << " then 1 else 0 end from dual";
  }
};

struct oracle_pkg_random_func_stmt : prod {
  string text;
  oracle_pkg_random_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long a = oracle_int64_range(-1000000LL, 1000000LL);
    long long b = a + oracle_int64_range(1, 1000000LL);
    int len = oracle_int(1, 60);
    static const char opts[] = "ULAXP";
    string opt1(1, opts[oracle_int(0, static_cast<int>(sizeof(opts)) - 2)]);
    string cond;
    switch (oracle_int(0, 3)) {
    case 0: {
      int which = oracle_int(0, 2);
      if (which == 0)
        cond = "(select count(*) from (select dbms_random.normal() v from dual)"
               " where v is not null) = 1";
      else if (which == 1)
        cond = "(select count(*) from (select dbms_random.random() v from dual)"
               " where v is not null) = 1";
      else
        cond = "(select count(*) from (select dbms_random.value() v from dual)"
               " where v >= 0 and v <= 1) = 1";
      break;
    }
    case 1: {
      string lo = to_string(a), hi = to_string(b);
      if (oracle_chance(1, 2))
        cond = "(select count(*) from (select dbms_random.value(" + lo +
               ", " + hi + ") v from dual) where v >= " + lo + " and v <= " +
               hi + ") = 1";
      else
        cond = "(select count(*) from (select cast(dbms_random.value(" + lo +
               ", " + hi + ") as number(28,8)) v from dual) where v >= " +
               lo + " and v <= " + hi + ") = 1";
      break;
    }
    case 2:
      cond = oracle_check_equal(
          "length(dbms_random.string('" + opt1 + "', " + to_string(len) + "))",
          to_string(len));
      break;
    default: {
      int which = oracle_int(0, 2);
      if (which == 0)
        cond = oracle_check_equal(
            "length(dbms_random.string('" + opt1 + "', " + to_string(len) +
                "))",
            to_string(len));
      else if (which == 1)
        cond = "(select count(*) from (select dbms_random.normal() v from dual)"
               " where v is not null) = 1";
      else
        cond = "(select count(*) from (select dbms_random.random() v from dual)"
               " where v is not null) = 1";
      break;
    }
    }
    text = oracle_check_query_varied({cond});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_diag_func_stmt : prod {
  string text;
  oracle_pkg_diag_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string w1 = oracle_random_text(false, false);
    string w2 = oracle_random_text(false, false);
    if (w1.empty())
      w1 = "a";
    if (w2.empty())
      w2 = "b";
    w1 = w1.substr(0, static_cast<size_t>(oracle_int(1, 24)));
    w2 = w2.substr(0, static_cast<size_t>(oracle_int(1, 24)));
    string w1s = oracle_sql_string(w1);
    string w2s = oracle_sql_string(w2);
    int dist = oracle_levenshtein(w1, w2);
    int maxlen = static_cast<int>(std::max(w1.size(), w2.size()));
    int similarity = dist == 0 ? 100 : 100 - (100 * dist) / maxlen;
    const char alphabet[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ";
    int ulen = oracle_int(1, 20);
    string uraw, uesc;
    for (int i = 0; i < ulen; ++i) {
      char c = alphabet[oracle_int(0, static_cast<int>(sizeof(alphabet)) - 2)];
      if (c == ' ') {
        uraw += ' ';
        uesc += "%20";
      } else {
        uraw += c;
        uesc += c;
      }
    }
    string cond;
    switch (oracle_int(0, 6)) {
    case 0:
      cond = oracle_check_is_null("dbms_utility.format_error_backtrace()");
      break;
    case 1:
      cond = oracle_chance(1, 2)
                 ? oracle_check_equal("utl_match.edit_distance(" + w1s +
                                          ", " + w2s + ")",
                                      to_string(dist))
                 : oracle_check_equal(
                       "utl_match.edit_distance_similarity(" + w1s + ", " +
                           w2s + ")",
                       to_string(similarity));
      break;
    case 2:
      cond = oracle_chance(1, 2)
                 ? oracle_check_string("utl_url.escape(" +
                                           oracle_sql_string(uraw) + ")",
                                       uesc)
                 : oracle_check_string(
                       "utl_url.unescape(" + oracle_sql_string(uesc) +
                           ", 'UTF8')",
                       uraw);
      break;
    case 3:
      cond = oracle_check_is_null("dbms_utility.format_error_stack()");
      break;
    case 4:
      cond = oracle_check_equal("utl_match.edit_distance(" + w1s + ", " +
                                    w1s + ")",
                                "0");
      break;
    case 5:
      cond = oracle_check_string("to_char(utl_match.jaro_winkler('abc', 'abc'))",
                                 "1.0E+000");
      break;
    default:
      cond = oracle_chance(1, 2)
                 ? oracle_check_equal(
                       "utl_match.edit_distance_similarity(" + w1s + ", " +
                           w2s + ")",
                       to_string(similarity))
                 : oracle_check_string(
                       "utl_url.unescape(" + oracle_sql_string(uesc) +
                           ", 'UTF8')",
                       uraw);
      break;
    }
    text = oracle_check_query_varied({cond});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_raw_func_stmt : prod {
  string text;
  oracle_pkg_raw_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "abc";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 40)));
    string val = oracle_sql_string(tok);
    string raw = "utl_raw.cast_to_raw(" + val + ")";
    string hex = oracle_ascii_hex(tok);
    string cond;
    switch (oracle_int(0, 4)) {
    case 0:
      cond = oracle_chance(1, 2)
                 ? oracle_check_string("rawtohex(" + raw + ")", hex)
                 : oracle_check_string(
                       "utl_raw.cast_to_varchar2(" + raw + ")", tok);
      break;
    case 1:
      cond = oracle_check_string(
          "rawtohex(utl_encode.base64_encode(" + raw + "))",
          oracle_base64_hex(tok));
      break;
    case 2:
      cond = oracle_check_string(
          "rawtohex(utl_encode.base64_decode(utl_encode.base64_encode(" +
              raw + ")))",
          hex);
      break;
    case 3:
      cond = oracle_check_equal("utl_raw.length(" + raw + ")",
                                to_string(tok.size()));
      break;
    default:
      cond = oracle_check_string(
          "rawtohex(utl_raw.bit_and(" + raw + ", " + raw + "))", hex);
      break;
    }
    text = oracle_check_query_varied({cond});
  }
  bool result_checked() const override { return true; }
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
      "dbms_application_info.set_client_info('" + tok + "')",
      "dbms_application_info.set_action('" + tok + "')",
      "dbms_application_info.set_module('" + tok + "', 'act_" + tok + "')",
      "utl_file.fclose_all()"
    };
    text = "call " + oracle_pick(calls) + "; select 1 from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_state_block_stmt : prod {
  string text;
  oracle_pkg_state_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_ascii_token();
    if (tok.empty())
      tok = "x";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 20)));
    int hour = oracle_int(0, 23);
    long long k = oracle_int64_range(1, 100000);
    ostringstream out;
    switch (oracle_int(0, 5)) {
    case 0:
      out << "declare line varchar2(4000); st integer; begin dbms_output.enable("
          << k << "); dbms_output.put_line('" << tok
          << "'); dbms_output.get_line(line, st); dbms_output.disable(); end;";
      break;
    case 1:
      out << "declare l dbms_output.chararr; n integer := 2; begin"
          << " dbms_output.enable(" << k
          << "); dbms_output.put_line('" << tok
          << "'); dbms_output.put_line('" << tok
          << "_2'); dbms_output.get_lines(l, n); dbms_output.disable(); end;";
      break;
    case 2:
      out << "declare t1 number; t2 number; begin t1 := dbms_utility.get_time();"
          << " t2 := dbms_utility.get_time(); if t2 < t1 then "
          << "raise_application_error(-20000, 'utility time'); end if; end;";
      break;
    case 3:
      out << "declare d timestamp with time zone; begin "
          << "dbms_scheduler.evaluate_calendar_string("
          << "'FREQ=DAILY;BYHOUR=" << hour << "', "
          << "to_timestamp_tz('2024-01-01 00:00:00 +00:00',"
          << " 'YYYY-MM-DD HH24:MI:SS TZH:TZM'), "
          << "to_timestamp_tz('2024-01-01 00:00:00 +00:00',"
          << " 'YYYY-MM-DD HH24:MI:SS TZH:TZM'), d); end;";
      break;
    case 4:
      out << "declare f utl_file.file_type; b boolean; begin b := "
          << "utl_file.is_open(f); utl_file.fclose_all(); end;";
      break;
    default:
      out << "declare v number; begin dbms_random.initialize(" << k
          << "); v := dbms_random.random(); dbms_random.terminate(); "
          << "if v is null then raise_application_error(-20000, 'random'); "
          << "end if; end;";
      break;
    }
    text = out.str() + " select 1 from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_conversion_stmt : prod {
  string text;
  oracle_func_conversion_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000000LL, 1000000000000LL);
    string num = oracle_num_literal(k, oracle_int(0, 6));
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    string yyyymmdd = date.substr(0, 4) + date.substr(5, 2) + date.substr(8, 2);
    string rand_num = oracle_number_literal();
    vector<string> conds;
    switch (d6() % 5) {
    case 0:
      conds = {oracle_check_string(
                   "to_char(date '" + date + "', 'YYYY-MM-DD')", date),
               oracle_check_equal(
                   "to_number(to_char(cast(" + to_string(k) + " as number)))",
                   to_string(k)),
               oracle_check_string(
                   "to_char(timestamp '" + ts +
                       "', 'YYYY-MM-DD HH24:MI:SS')",
                   ts)};
      break;
    case 1:
      conds = {oracle_check_equal("to_number('" + num + "')", num),
               oracle_check_equal("to_number('" + rand_num + "')", rand_num),
               oracle_check_equal(
                   "to_number(cast(" + to_string(k) + " as number))",
                   to_string(k))};
      break;
    case 2:
      conds = {oracle_check_equal(
                   "to_date('" + date + "', 'YYYY-MM-DD')",
                   "date '" + date + "'"),
               oracle_check_equal(
                   "to_date('" + yyyymmdd + "', 'YYYYMMDD')",
                   "date '" + date + "'")};
      break;
    case 3:
      conds = {oracle_check_equal(
                   "to_timestamp('" + ts +
                       "', 'YYYY-MM-DD HH24:MI:SS')",
                   "timestamp '" + ts + "'"),
               oracle_check_string(
                   "to_char(sys_extract_utc(to_timestamp_tz('" + ts +
                       " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')),"
                       " 'YYYY-MM-DD HH24:MI:SS')",
                   ts)};
      break;
    default:
      conds = {oracle_check_equal(
                   "to_date('" + date + "', 'YYYY-MM-DD')",
                   "date '" + date + "'"),
               oracle_check_string(
                   "to_char(to_date('" + date + "', 'YYYY-MM-DD'), 'YYYY')",
                   date.substr(0, 4)),
               oracle_check_equal(
                   "to_timestamp('" + ts +
                       "', 'YYYY-MM-DD HH24:MI:SS')",
                   "timestamp '" + ts + "'")};
      break;
    }
    text = oracle_check_query_varied(conds);
  }
  bool result_checked() const override { return true; }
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
    oracle_date_parts pdate = oracle_parse_date(date);
    vector<string> conds;
    auto new_time_expected = [](const string &t) {
      string d = t.substr(0, 10);
      int hh = std::stoi(t.substr(11, 2));
      int mm = std::stoi(t.substr(14, 2));
      int ss = std::stoi(t.substr(17, 2));
      hh += 3;
      if (hh >= 24) {
        d = oracle_add_days(d, 1);
        hh -= 24;
      }
      char buf[16];
      std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hh, mm, ss);
      return d + " " + buf;
    };
    switch (d6() % 4) {
    case 0:
      conds = {
          oracle_check_equal("trunc(date '" + date + "')",
                             "date '" + date + "'"),
          oracle_check_string(
              "to_char(trunc(timestamp '" + ts +
                  "'), 'YYYY-MM-DD HH24:MI:SS')",
              ts.substr(0, 10) + " 00:00:00"),
          oracle_check_string(
              "to_char(next_day(date '" + nextdate +
                  "', 'MONDAY'), 'YYYY-MM-DD')",
              oracle_next_day(nextdate, 0)),
          oracle_check_string(
              "to_char(next_day(date '" + nextdate +
                  "', 1), 'YYYY-MM-DD')",
              // Oracle NLS_TERRITORY=AMERICA maps numeric day 1 to SUNDAY.
              oracle_next_day(nextdate, 6)),
          oracle_check_equal(
              "extract(year from date '" + date + "')",
              to_string(pdate.y)),
          oracle_check_equal(
              "extract(month from date '" + date + "')",
              to_string(pdate.m)),
          oracle_check_equal(
              "extract(day from date '" + date + "')",
              to_string(pdate.d))};
      break;
    case 1:
      conds = {
          oracle_check_string(
              "to_char(new_time(timestamp '" + sfts +
                  "', 'PST', 'EST'), 'YYYY-MM-DD HH24:MI:SS')",
              new_time_expected(sfts)),
          oracle_check_equal(
              "from_tz(timestamp '" + sfts + "', 'UTC')",
              "to_timestamp_tz('" + sfts +
                  " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')"),
          oracle_check_equal(
              "sys_extract_utc(to_timestamp_tz('" + sfts +
                  " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM'))",
              "timestamp '" + sfts + "'")};
      break;
    case 2: {
      int hour = (k2 % 23) + 1;
      char hbuf[8], mbuf[8];
      std::snprintf(hbuf, sizeof(hbuf), "%02d", hour);
      std::snprintf(mbuf, sizeof(mbuf), "%02d", k2);
      conds = {
          oracle_check_equal("to_yminterval('1-2')",
                             "numtoyminterval(14, 'MONTH')"),
          oracle_check_equal(
              "numtoyminterval(" + to_string(k1) + ", 'YEAR')",
              "to_yminterval('" + to_string(k1) + "-0')"),
          oracle_check_equal(
              "numtodsinterval(" + to_string(hour) + ", 'HOUR')",
              "to_dsinterval('0 " + string(hbuf) + ":00:00')"),
          oracle_check_equal(
              "numtodsinterval(" + to_string(k2) + ", 'MINUTE')",
              "to_dsinterval('0 00:" + string(mbuf) + ":00')")};
      break;
    }
    default: {
      string target = oracle_next_day(nextdate, 6); /* SUNDAY */
      string ym_suffix = k1 == 12 ? "1-0"
                             : "0-" + to_string(k1);
      conds = {
          oracle_check_equal("trunc(date '" + date + "')",
                             "date '" + date + "'"),
          oracle_check_string(
              "to_char(next_day(date '" + nextdate +
                  "', 'SUNDAY'), 'YYYY-MM-DD')",
              target),
          oracle_check_equal(
              "from_tz(timestamp '" + sfts + "', 'UTC')",
              "to_timestamp_tz('" + sfts +
                  " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')"),
          oracle_check_equal(
              "numtoyminterval(" + to_string(k1) + ", 'MONTH')",
              "to_yminterval('" + ym_suffix + "')")};
      break;
    }
    }
    text = oracle_check_query_varied(conds);
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_regexp_conditional_stmt : prod {
  string text;
  oracle_func_regexp_conditional_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-2000000000LL, 2000000000LL);
    string word = oracle_random_text(false, false);
    if (word.empty())
      word = "a";
    word = word.substr(0, static_cast<size_t>(oracle_int(1, 24)));
    string raw = oracle_ascii_token();
    string tok = raw;
    string wlit = oracle_sql_string(word);
    int digits = 0, lowers = 0, upper_a = 0;
    for (char c : word) {
      if (c >= '0' && c <= '9')
        ++digits;
      if (c >= 'a' && c <= 'z')
        ++lowers;
      if (c == 'a' || c == 'A')
        ++upper_a;
    }
    string replaced = oracle_replace_digit_runs(word, "X");
    string first_digits = oracle_first_digit_run(word);
    int first_digit_pos = oracle_first_digit_pos(word);
    string cond;
    switch (d6() % 3) {
    case 0:
      switch (oracle_int(0, 8)) {
      case 0:
        cond = oracle_check_equal(
            "case when regexp_like(" + wlit + ", '[0-9]+') then 1 else 0 end",
            digits > 0 ? "1" : "0");
        break;
      case 1:
        cond = oracle_check_equal(
            "case when regexp_like(" + wlit + ", 'A', 'i') then 1 else 0 end",
            upper_a > 0 ? "1" : "0");
        break;
      case 2:
        cond = oracle_check_string("regexp_substr(" + wlit + ", '[0-9]+')",
                                   first_digits);
        break;
      case 3:
        cond = oracle_check_string(
            "regexp_substr(" + wlit + ", '[0-9]+', 1, 1)", first_digits);
        break;
      case 4:
        cond = oracle_check_equal("regexp_instr(" + wlit + ", '[0-9]+')",
                                  to_string(first_digit_pos));
        break;
      case 5:
        cond = oracle_check_equal(
            "regexp_instr(" + wlit + ", '[0-9]+', 1, 1)",
            to_string(first_digit_pos));
        break;
      case 6:
        cond = oracle_check_string(
            "regexp_replace(" + wlit + ", '[0-9]+', 'X')", replaced);
        break;
      case 7:
        cond = oracle_check_string(
            "regexp_replace(" + wlit + ", '[0-9]+', 'X', 1, 0, 'i')", replaced);
        break;
      default:
        cond = oracle_check_equal("regexp_count(" + wlit + ", '[0-9]')",
                                  to_string(digits));
        break;
      }
      break;
    case 1:
      switch (oracle_int(0, 6)) {
      case 0: {
        string small = oracle_small_number();
        cond = oracle_check_equal(
            "nvl(cast(null as integer), " + small + ")", small);
        break;
      }
      case 1:
        cond = oracle_check_equal(
            "nvl(cast(" + to_string(k) + " as integer), 7)",
            to_string(k));
        break;
      case 2:
        cond = oracle_check_string("nvl2(cast(null as integer), 'a', 'b')",
                                   "b");
        break;
      case 3:
        cond = oracle_check_string(
            "nvl2(cast(" + to_string(k) + " as integer), 'a', 'b')", "a");
        break;
      case 4: {
        string expected = k == 0 ? "a" : (k == 1 ? "b" : "c");
        cond = oracle_check_string(
            "decode(" + to_string(k) + ", 0, 'a', 1, 'b', 'c')", expected);
        break;
      }
      case 5:
        cond = oracle_check_string("decode(null, 0, 'a', 'z')", "z");
        break;
      default:
        cond = oracle_check_equal("vsize(" + oracle_sql_string(tok) + ")",
                                  to_string(tok.size()));
        break;
      }
      break;
    default:
      if (oracle_int(0, 1))
        cond = oracle_check_equal("regexp_count(" + wlit + ", '[a-z]')",
                                  to_string(lowers));
      else
        cond = oracle_check_equal(
            "case when regexp_like(" + wlit + ", '[a-z]+') then 1 else 0 end",
            lowers > 0 ? "1" : "0");
      break;
    }
    text = oracle_check_query_varied({cond});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_sys_function_matrix_stmt : prod {
  string text;
  oracle_sys_function_matrix_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string w1 = oracle_random_text(false, false);
    string w2 = oracle_random_text(false, false);
    while (w1.size() < 4)
      w1 += static_cast<char>('a' + oracle_int(0, 25));
    if (w2.empty())
      w2 += static_cast<char>('a' + oracle_int(0, 25));
    w1 = w1.substr(0, 24);
    w2 = w2.substr(0, 24);
    string w1s = oracle_sql_string(w1);
    string w2s = oracle_sql_string(w2);
    string raw = "sys.utl_raw.cast_to_raw(" + w1s + ")";
    string cond;
    switch (oracle_int(0, 3)) {
    case 0: {
      string sub = w1.substr(1, 3);
      string rev = w1;
      std::reverse(rev.begin(), rev.end());
      switch (oracle_int(0, 4)) {
      case 0:
        cond = oracle_check_string("sys.utl_raw.cast_to_varchar2(" + raw + ")",
                                   w1);
        break;
      case 1:
        cond = oracle_check_equal("sys.utl_raw.length(" + raw + ")",
                                  to_string(w1.size()));
        break;
      case 2:
        cond = oracle_check_string(
            "rawtohex(sys.utl_raw.substr(" + raw + ", 2, 3))",
            oracle_ascii_hex(sub));
        break;
      case 3:
        cond = oracle_check_string("rawtohex(sys.utl_raw.reverse(" + raw + "))",
                                   oracle_ascii_hex(rev));
        break;
      default:
        cond = oracle_check_string("rawtohex(" + raw + ")",
                                   oracle_ascii_hex(w1));
        break;
      }
      break;
    }
    case 1: {
      int dist = oracle_levenshtein(w1, w2);
      int maxlen = static_cast<int>(std::max(w1.size(), w2.size()));
      int sim = dist == 0 ? 100 : std::max(0, 100 - (100 * dist) / maxlen);
      switch (oracle_int(0, 3)) {
      case 0:
        cond = oracle_check_equal(
            "sys.utl_match.edit_distance(" + w1s + ", " + w2s + ")",
            to_string(dist));
        break;
      case 1:
        cond = oracle_check_equal(
            "sys.utl_match.edit_distance_similarity(" + w1s + ", " + w2s + ")",
            to_string(sim));
        break;
      case 2:
        cond = "sys.utl_match.jaro_winkler(" + w1s + ", " + w2s +
               ") >= 0 and sys.utl_match.jaro_winkler(" + w1s + ", " + w2s +
               ") <= 1";
        break;
      default:
        cond = "sys.utl_match.jaro_winkler_similarity(" + w1s + ", " + w2s +
               ") >= 0 and sys.utl_match.jaro_winkler_similarity(" + w1s +
               ", " + w2s + ") <= 100";
        break;
      }
      break;
    }
    case 2: {
      string enc = oracle_base64_hex(w1);
      switch (oracle_int(0, 2)) {
      case 0:
        cond = oracle_check_string(
            "rawtohex(sys.utl_encode.base64_encode(" + raw + "))", enc);
        break;
      case 1:
        cond = oracle_check_string(
            "sys.utl_raw.cast_to_varchar2(sys.utl_encode.base64_decode("
            "sys.utl_encode.base64_encode(" +
                raw + ")))",
            w1);
        break;
      default:
        cond = oracle_check_string(
            "rawtohex(sys.utl_encode.base64_decode("
            "sys.utl_encode.base64_encode(" +
                raw + ")))",
            oracle_ascii_hex(w1));
        break;
      }
      break;
    }
    default: {
      int op = oracle_int(0, 3);
      int n = oracle_int(1, 8);
      string b1, b2, br;
      for (int i = 0; i < n; ++i) {
        unsigned char x = static_cast<unsigned char>(oracle_int(0, 255));
        unsigned char y = static_cast<unsigned char>(oracle_int(0, 255));
        unsigned char r = op == 0 ? (x & y) : (op == 1 ? (x | y) : (x ^ y));
        b1 += static_cast<char>(x);
        b2 += static_cast<char>(y);
        br += static_cast<char>(r);
      }
      string h1 = oracle_ascii_hex(b1);
      string h2 = oracle_ascii_hex(b2);
      string hx1 = "hextoraw('" + h1 + "')";
      string hx2 = "hextoraw('" + h2 + "')";
      if (op == 0)
        cond = oracle_check_string(
            "rawtohex(sys.utl_raw.bit_and(" + hx1 + ", " + hx2 + "))",
            oracle_ascii_hex(br));
      else if (op == 1)
        cond = oracle_check_string(
            "rawtohex(sys.utl_raw.bit_or(" + hx1 + ", " + hx2 + "))",
            oracle_ascii_hex(br));
      else if (op == 2)
        cond = oracle_check_string(
            "rawtohex(sys.utl_raw.bit_xor(" + hx1 + ", " + hx2 + "))",
            oracle_ascii_hex(br));
      else
        cond = oracle_check_string(
            "rawtohex(sys.utl_raw.convert(" + raw +
                ", 'US7ASCII', 'US7ASCII'))",
            oracle_ascii_hex(w1));
      break;
    }
    }
    text = oracle_check_query_varied({cond});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_sys_extra_stmt : prod {
  string text;
  oracle_func_sys_extra_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000000LL, 1000000000000LL);
    string word = oracle_random_text(false, false);
    if (word.empty())
      word = "a";
    word = word.substr(0, static_cast<size_t>(oracle_int(1, 24)));
    char needle = word[static_cast<size_t>(
        oracle_int(0, static_cast<int>(word.size()) - 1))];
    int pos = static_cast<int>(word.find(needle)) + 1;
    int pos2 = 0;
    if (word.find(needle, static_cast<size_t>(pos)) != string::npos)
      pos2 = static_cast<int>(word.find(needle, static_cast<size_t>(pos))) + 1;
    string ws = oracle_sql_string(word);
    string ns = oracle_sql_string(string(1, needle));
    string cond;
    switch (oracle_int(0, 4)) {
    case 0: {
      int start = oracle_int(1, static_cast<int>(word.size()));
      int len = oracle_int(1, 6);
      string sub = word.substr(static_cast<size_t>(start - 1),
                               static_cast<size_t>(len));
      switch (oracle_int(0, 2)) {
      case 0:
        cond = oracle_check_equal("instrb(" + ws + ", " + ns + ")",
                                  to_string(pos));
        break;
      case 1:
        cond = oracle_check_equal("instrb(" + ws + ", " + ns + ", 1, 2)",
                                  to_string(pos2));
        break;
      default:
        cond = oracle_check_string("substrb(" + ws + ", " + to_string(start) +
                                       ", " + to_string(len) + ")",
                                   sub);
        break;
      }
      break;
    }
    case 1: {
      switch (oracle_int(0, 3)) {
      case 0:
        cond = "(to_binary_double('" + to_string(k) + ".5')) = (" +
               to_string(k) + ".5)";
        break;
      case 1:
        cond = "(to_binary_double(cast(" + to_string(k) + " as number))) = (" +
               to_string(k) + ")";
        break;
      case 2:
        cond = "(to_binary_float('" + to_string(k) + ".25')) = (" +
               to_string(k) + ".25)";
        break;
      default: {
        int nh = oracle_int(1, 16);
        string hex;
        for (int i = 0; i < nh; ++i) {
          static const char hd[] = "0123456789ABCDEF";
          hex += hd[oracle_int(0, 15)];
        }
        string expected_hex = nh % 2 ? "0" + hex : hex;
        cond = oracle_check_string("rawtohex(hextoraw('" + hex + "'))",
                                   expected_hex);
        break;
      }
      }
      break;
    }
    case 2: {
      string date = oracle_date_literal_safe();
      int hh = oracle_int(0, 14);
      int mm = oracle_int(0, 3) * 15;
      char zbuf[16];
      std::snprintf(zbuf, sizeof(zbuf), "%c%02d:%02d",
                    (hh == 0 && mm == 0) || oracle_chance(1, 2) ? '+' : '-',
                    hh, mm);
      string tz(zbuf);
      switch (oracle_int(0, 3)) {
      case 0:
        cond = oracle_check_equal("months_between(date '" + date +
                                      "', date '" + date + "')",
                                  "0");
        break;
      case 1:
        cond = oracle_check_string("tz_offset('" + tz + "')", tz);
        break;
      case 2:
        cond = oracle_check_string("tz_offset('UTC')", "+00:00");
        break;
      default:
        cond = oracle_check_string(
            "to_char(months_between(date '2024-03-15',"
            " date '2024-02-14'))",
            "1.03225806451612903225806451612903225806");
        break;
      }
      break;
    }
    default: {
      string val = to_string(oracle_int(2, 999));
      if (oracle_int(0, 1)) {
        cond = oracle_check_string(
            "extractvalue(xmltype('<a><b>" + val + "</b></a>'), '/a/b')",
            val);
      } else {
        cond = oracle_check_string(
            "extractvalue(updatexml(xmltype('<a><b>1</b></a>'),"
            " '/a/b/text()', '" +
                val + "'), '/a/b')",
            val);
      }
      break;
    }
    }
    text = oracle_check_query_varied({cond});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pct_type_stmt : prod {
  string text;
  oracle_pct_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "declare v dual.dummy%type; r dual%rowtype; n integer := " << k
          << "; e exception; begin select dummy into v from dual;"
          << " select * into r from dual;"
          << " if v <> r.dummy or v <> 'X' or n <> " << k
          << " then raise e; end if; end; select 1 from dual";
      break;
    case 1:
      out << "declare r dual%rowtype; e exception; begin"
          << " select * into r from dual;"
          << " if r.dummy <> 'X' then raise e; end if; end;"
          << " select 1 from dual";
      break;
    default:
      out << "declare r dual%rowtype; v dual.dummy%type; e exception; begin"
          << " select * into r from dual; v := r.dummy;"
          << " if v <> 'X' or r.dummy <> 'X' then raise e; end if; end;"
          << " select 1 from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_record_type_stmt : prod {
  string text;
  oracle_record_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "r";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 20)));
    string toks = oracle_sql_string(tok);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "declare type rt is record (a integer, b varchar2(20)); r rt;"
          << " e exception; begin r.a := " << k << "; r.b := " << toks
          << "; if r.a <> " << k << " or r.b <> " << toks
          << " then raise e; end if; end; select 1 from dual";
      break;
    case 1: {
      string date = oracle_date_literal_safe();
      out << "declare type rt is record (a integer, b varchar2(20), c date);"
          << " r rt; e exception; begin r.a := " << k << "; r.b := " << toks
          << "; r.c := date '" << date << "'; if r.a <> " << k
          << " or r.b <> " << toks << " or r.c <> date '" << date
          << "' then raise e; end if; end; select 1 from dual";
      break;
    }
    default:
      out << "declare type rt is record (a integer, b varchar2(20));"
          << " r1 rt; r2 rt; e exception; begin r1.a := " << k
          << "; r1.b := " << toks << "; r2 := r1; if r2.a <> " << k
          << " or r2.b <> " << toks
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_exception_block_stmt : prod {
  string text;
  oracle_exception_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "msg";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 30)));
    string toks = oracle_sql_string(tok);
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    switch (oracle_int(0, 4)) {
    case 0:
      out << "declare e exception; flag integer := 0; begin begin raise e;"
          << " exception when e then flag := 1; end;"
          << " if flag <> 1 then raise_application_error(-20001, 'flag');"
          << " end if; end; select 1 from dual";
      break;
    case 1:
      out << "declare flag integer := 0; begin begin"
          << " raise_application_error(-20002, " << toks << ");"
          << " exception when others then flag := 1; end;"
          << " if flag <> 1 then raise_application_error(-20003, 'flag');"
          << " end if; end; select 1 from dual";
      break;
    case 2:
      out << "declare e exception; pragma exception_init(e, -20001);"
          << " flag integer := 0; begin begin"
          << " raise_application_error(-20001, 'mapped');"
          << " exception when e then flag := 1; end;"
          << " if flag <> 1 then raise_application_error(-20004, 'flag');"
          << " end if; end; select 1 from dual";
      break;
    case 3:
      out << "declare flag integer := 0; begin begin begin"
          << " raise_application_error(-20002, " << toks << ");"
          << " exception when others then raise; end;"
          << " exception when others then flag := 1; end;"
          << " if flag <> 1 then raise_application_error(-20005, 'flag');"
          << " end if; end; select 1 from dual";
      break;
    default:
      out << "declare v integer; flag integer := 0; begin begin select " << k
          << " into v from dual where 1 = 2;"
          << " exception when no_data_found then flag := 1; end;"
          << " if flag <> 1 then raise_application_error(-20006, 'flag');"
          << " end if; end; select 1 from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_control_stmt : prod {
  string text;
  oracle_plsql_control_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_chance(1, 4)
                      ? oracle_int64_range(-10LL, 10LL)
                      : oracle_int64_range(-1000000000LL, 1000000000LL);
    int n = oracle_int(1, 20);
    ostringstream out;
    switch (oracle_int(0, 3)) {
    case 0: {
      int expected = k == 0 ? 0 : (k == 1 ? 1 : (k == 2 ? 2 : 9));
      out << "declare v integer := " << k
          << "; res integer := 0; e exception; begin case v"
          << " when 0 then res := 0; when 1 then res := 1;"
          << " when 2 then res := 2; else res := 9; end case;"
          << " if res <> " << expected
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    case 1:
      out << "declare cnt integer := 0; e exception; begin"
          << " for i in reverse 1.." << n << " loop cnt := cnt + 1;"
          << " end loop; if cnt <> " << n
          << " then raise e; end if; end; select 1 from dual";
      break;
    case 2: {
      long long kk = oracle_int64_range(-1000000000LL, 1000000000LL);
      out << "declare v integer := " << kk
          << "; e exception; begin begin v := v + " << n << "; end;"
          << " if v <> " << (kk + n)
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    default: {
      long long v = oracle_chance(1, 4)
                        ? oracle_int64_range(-10LL, 10LL)
                        : oracle_int64_range(-1000000000LL, 1000000000LL);
      int expected = v < 0 ? -1 : (v == 0 ? 0 : (v < 5 ? 1 : 2));
      out << "declare v integer := " << v
          << "; res integer := 0; e exception; begin if v < 0 then res := -1;"
          << " elsif v = 0 then res := 0; elsif v < 5 then res := 1;"
          << " else res := 2; end if; if res <> " << expected
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_qrow {
  long long x = 0;
  long long y = 0;
  string s;
  long long g = 1;
  string d;
};

bool oracle_qrow_less(const oracle_qrow &a, const oracle_qrow &b)
{
  return std::tie(a.x, a.y, a.s, a.g, a.d) <
         std::tie(b.x, b.y, b.s, b.g, b.d);
}

bool oracle_qrow_equal(const oracle_qrow &a, const oracle_qrow &b)
{
  return std::tie(a.x, a.y, a.s, a.g, a.d) ==
         std::tie(b.x, b.y, b.s, b.g, b.d);
}

long long oracle_row_random_int()
{
  int mode = oracle_int(0, 9);
  if (mode == 0) {
    switch (oracle_int(0, 7)) {
    case 0: return 0;
    case 1: return 1;
    case 2: return -1;
    case 3: return std::numeric_limits<int>::max();
    case 4: return std::numeric_limits<int>::min();
    case 5: return 127;
    case 6: return -128;
    default: return 32767;
    }
  }
  if (mode <= 3)
    return oracle_int64_range(-1000, 1000);
  return oracle_int64_range(-1000000000LL, 1000000000LL);
}

vector<oracle_qrow> oracle_random_qrows(int n)
{
  vector<oracle_qrow> rows;
  rows.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) {
    oracle_qrow r;
    r.x = oracle_row_random_int();
    r.y = oracle_row_random_int();
    string s = oracle_random_text(true, false);
    if (s.empty())
      s = "x";
    int max_chars = oracle_int(1, 40);
    s = oracle_utf8_substr(s, 1, max_chars);
    while (!s.empty() && s.back() == ' ')
      s.pop_back();
    if (s.empty())
      s = "x";
    r.s = s;
    r.g = oracle_int64_range(1, oracle_int(1, 6));
    r.d = oracle_date_literal_safe();
    rows.push_back(r);
  }
  return rows;
}

string oracle_qrows_inline_sql(const vector<oracle_qrow> &rows)
{
  ostringstream out;
  if (rows.empty()) {
    out << "select cast(null as number) x, cast(null as number) y,"
        << " cast(null as varchar2(10)) s, cast(null as number) g,"
        << " cast(null as date) d from dual where 1 = 0";
    return out.str();
  }
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      out << " union all ";
    out << "select " << rows[i].x << " x, " << rows[i].y << " y, "
        << oracle_sql_string(rows[i].s) << " s, " << rows[i].g
        << " g, date '" << rows[i].d << "' d from dual";
  }
  return out.str();
}

long long oracle_row_col(const oracle_qrow &r, const string &col)
{
  if (col == "x")
    return r.x;
  if (col == "y")
    return r.y;
  return r.g;
}

bool oracle_qrow_cmp_col(const oracle_qrow &a, const oracle_qrow &b,
                         const string &col, int &cmp)
{
  if (col == "x")
    cmp = a.x < b.x ? -1 : (a.x > b.x ? 1 : 0);
  else if (col == "y")
    cmp = a.y < b.y ? -1 : (a.y > b.y ? 1 : 0);
  else if (col == "g")
    cmp = a.g < b.g ? -1 : (a.g > b.g ? 1 : 0);
  else if (col == "s")
    cmp = a.s < b.s ? -1 : (a.s > b.s ? 1 : 0);
  else
    cmp = a.d < b.d ? -1 : (a.d > b.d ? 1 : 0);
  return cmp != 0;
}

struct oracle_join_row {
  long long k = 0;
  long long v = 0;
};

string oracle_join_inline_sql(const vector<oracle_join_row> &rows)
{
  ostringstream out;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      out << " union all ";
    out << "select " << rows[i].k << " k, " << rows[i].v << " v from dual";
  }
  if (rows.empty())
    out << "select 1 k, 1 v from dual where 1 = 0";
  return out.str();
}

struct oracle_outer_join_stmt : prod {
  string text;
  oracle_outer_join_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string token = oracle_token();
    int nl = oracle_int(1, 6);
    int nr = oracle_int(1, 6);
    vector<oracle_join_row> left, right;
    vector<long long> keys;
    for (int i = 0; i < nl; ++i) {
      oracle_join_row r;
      if (!keys.empty() && oracle_chance(1, 4))
        r.k = keys[static_cast<size_t>(oracle_int(0, static_cast<int>(keys.size()) - 1))];
      else {
        r.k = oracle_row_random_int();
        keys.push_back(r.k);
      }
      r.v = oracle_row_random_int();
      left.push_back(r);
    }
    for (int i = 0; i < nr; ++i) {
      oracle_join_row r;
      if (!left.empty() && oracle_chance(2, 3))
        r.k = left[static_cast<size_t>(oracle_int(0, nl - 1))].k;
      else if (!keys.empty() && oracle_chance(1, 2))
        r.k = keys[static_cast<size_t>(oracle_int(0, static_cast<int>(keys.size()) - 1))];
      else
        r.k = oracle_row_random_int();
      r.v = oracle_row_random_int();
      right.push_back(r);
    }
    bool right_preserved = oracle_chance(1, 2);
    bool ansi_join = oracle_chance(1, 2);
    bool has_filter = oracle_chance(1, 3);
    long long threshold = oracle_row_random_int();
    string la = "l_" + token;
    string ra = "r_" + token;
    string left_sql = oracle_join_inline_sql(left);
    string right_sql = oracle_join_inline_sql(right);

    vector<pair<bool, bool> > null_flags;
    vector<pair<long long, long long> > joined;
    if (!right_preserved) {
      for (auto &l : left) {
        bool matched = false;
        for (auto &r : right) {
          if (l.k == r.k) {
            matched = true;
            joined.push_back({l.v, r.v});
            null_flags.push_back({false, false});
          }
        }
        if (!matched) {
          joined.push_back({l.v, 0});
          null_flags.push_back({false, true});
        }
      }
    } else {
      for (auto &r : right) {
        bool matched = false;
        for (auto &l : left) {
          if (l.k == r.k) {
            matched = true;
            joined.push_back({l.v, r.v});
            null_flags.push_back({false, false});
          }
        }
        if (!matched) {
          joined.push_back({0, r.v});
          null_flags.push_back({true, false});
        }
      }
    }
    if (has_filter) {
      vector<pair<long long, long long> > filtered;
      vector<pair<bool, bool> > fflags;
      for (size_t i = 0; i < joined.size(); ++i) {
        long long preserved = right_preserved ? joined[i].second : joined[i].first;
        if (preserved > threshold) {
          filtered.push_back(joined[i]);
          fflags.push_back(null_flags[i]);
        }
      }
      joined.swap(filtered);
      null_flags.swap(fflags);
    }

    ostringstream q;
    q << "select " << la << ".v lv, " << ra << ".v rv from ("
      << left_sql << ") " << la << ", (" << right_sql << ") " << ra;
    if (ansi_join) {
      q << (right_preserved ? " right join " : " left join ")
        << "(" << right_sql << ") " << ra << "x on " << la << ".k = " << ra
        << "x.k";
      // The duplicated inline table is kept in a derived view so the
      // ANSI and Oracle (+) shapes have identical aliases.
      q.str("");
      q.clear();
      q << "select " << la << ".v lv, " << ra << ".v rv from ("
        << left_sql << ") " << la << (right_preserved ? " right join " : " left join ")
        << "(" << right_sql << ") " << ra << " on " << la << ".k = "
        << ra << ".k";
      if (has_filter)
        q << " where " << (right_preserved ? ra : la) << ".v > "
          << threshold;
    } else {
      q.str("");
      q.clear();
      q << "select " << la << ".v lv, " << ra << ".v rv from ("
        << left_sql << ") " << la << ", (" << right_sql << ") " << ra
        << " where " << (right_preserved
                             ? la + ".k(+) = " + ra + ".k"
                             : la + ".k = " + ra + ".k(+)");
      if (has_filter)
        q << " and " << (right_preserved ? ra : la) << ".v > "
          << threshold;
    }

    long long sum_lv = 0, sum_rv = 0;
    long long count_lv = 0, count_rv = 0;
    long long sum_join = 0;
    for (size_t i = 0; i < joined.size(); ++i) {
      if (!null_flags[i].first) {
        sum_lv += joined[i].first;
        ++count_lv;
      }
      if (!null_flags[i].second) {
        sum_rv += joined[i].second;
        ++count_rv;
      }
      sum_join += joined[i].first + joined[i].second;
    }
    string cte = "j_" + token;
    vector<string> conds;
    conds.push_back("(select count(*) from " + cte + ") = " +
                    to_string(joined.size()));
    conds.push_back("(select coalesce(sum(lv), 0) from " + cte + ") = " +
                    to_string(sum_lv));
    conds.push_back("(select coalesce(sum(rv), 0) from " + cte + ") = " +
                    to_string(sum_rv));
    conds.push_back("(select count(lv) from " + cte + ") = " +
                    to_string(count_lv));
    conds.push_back("(select count(rv) from " + cte + ") = " +
                    to_string(count_rv));
    conds.push_back("(select coalesce(sum(coalesce(lv, 0) + coalesce(rv, 0)), 0) from " +
                    cte + ") = " + to_string(sum_join));
    text = "with " + cte + " as (" + q.str() + ") " +
           oracle_check_query(conds);
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_state_stmt : prod {
  string text;
  oracle_package_state_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg_st");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long k2 = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "create or replace package " << name
          << " as gv integer := " << k
          << "; function f return integer; end;"
          << " create or replace package body " << name
          << " as function f return integer is begin return gv; end;"
          << " begin gv := " << k2 << "; end;"
          << " select case when " << name << ".f() = " << k2
          << " then 1 else 0 end from dual";
      break;
    case 1: {
      string tok = oracle_random_text(false, false);
      if (tok.empty())
        tok = "p";
      tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 20)));
      out << "create or replace package " << name
          << " as type rt is record (a integer, b varchar2(20));"
          << " function f return integer; end;"
          << " create or replace package body " << name
          << " as function f return integer is r rt; begin r.a := " << k
          << "; r.b := " << oracle_sql_string(tok) << "; return r.a; end; end;"
          << " select case when " << name << ".f() = " << k
          << " then 1 else 0 end from dual";
      break;
    }
    default:
      out << "create or replace package " << name
          << " as procedure p_noarg; procedure p_int(i integer);"
          << " procedure p_txt(t varchar2); function f return integer; end;"
          << " create or replace package body " << name
          << " as procedure p_noarg is begin null; end;"
          << " procedure p_int(i integer) is begin null; end;"
          << " procedure p_txt(t varchar2) is begin null; end;"
          << " function f return integer is begin return " << k << "; end; end;"
          << " select case when " << name << ".f() = " << k
          << " then 1 else 0 end from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_connect_by_stmt : prod {
  string text;
  oracle_connect_by_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string token = oracle_token();
    if (oracle_chance(1, 4)) {
      int n = oracle_int(1, 10);
      long long mult = 1;
      string expr = "level";
      if (oracle_chance(1, 2)) {
        mult = oracle_int(2, 7);
        expr = "level * " + to_string(mult);
      }
      string q = "select level lvl, " + expr + " v from dual"
                 " connect by level <= " + to_string(n);
      string cte = "h_" + token;
      long long sumv = 0;
      for (int i = 1; i <= n; ++i)
        sumv += i * mult;
      vector<string> conds = {
        "(select count(*) from " + cte + ") = " + to_string(n),
        "(select max(lvl) from " + cte + ") = " + to_string(n),
        "(select coalesce(sum(v), 0) from " + cte + ") = " +
            to_string(sumv)
      };
      text = "with " + cte + " as (" + q + ") " +
             oracle_check_query(conds);
      return;
    }
    int n = oracle_int(1, 9);
    vector<int> parent(static_cast<size_t>(n), -1);
    vector<int> depth(static_cast<size_t>(n), 0);
    vector<long long> ids(static_cast<size_t>(n), 0);
    vector<string> labels(static_cast<size_t>(n));
    long long base_id = oracle_int64_range(-1000000LL, 1000000LL);
    long long step = oracle_int64_range(1, 9);
    for (int i = 0; i < n; ++i) {
      if (i > 0)
        parent[static_cast<size_t>(i)] =
            oracle_chance(1, 2) ? i - 1
                                : oracle_int(0, i - 1);
      depth[static_cast<size_t>(i)] =
          i == 0 ? 0 : depth[static_cast<size_t>(parent[static_cast<size_t>(i)])] + 1;
      ids[static_cast<size_t>(i)] = base_id + step * i;
      string lbl = oracle_random_text(false, false);
      if (lbl.empty())
        lbl = "n";
      lbl = lbl.substr(0, static_cast<size_t>(oracle_int(1, 8)));
      labels[static_cast<size_t>(i)] = lbl;
    }
    int max_depth = 0;
    for (int v : depth)
      max_depth = std::max(max_depth, v);
    int limit = oracle_int(1, max_depth + 2);
    static const char *safe_delims[] = { "~", "|", "^", "!", "#", "@" };
    string delim =
        safe_delims[oracle_int(0, static_cast<int>(sizeof(safe_delims) /
                                                    sizeof(safe_delims[0])) -
                                      1)];
    string tree_alias = "tr_" + token;
    ostringstream tree;
    for (int i = 0; i < n; ++i) {
      if (i)
        tree << " union all ";
      tree << "select " << ids[static_cast<size_t>(i)] << " id, ";
      if (i == 0)
        tree << "cast(null as number) pid";
      else
        tree << ids[static_cast<size_t>(parent[static_cast<size_t>(i)])];
      tree << ", " << oracle_sql_string(labels[static_cast<size_t>(i)])
           << " lbl from dual";
    }
    vector<string> paths(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      paths[static_cast<size_t>(i)] =
          i == 0 ? delim + labels[0]
                 : paths[static_cast<size_t>(parent[static_cast<size_t>(i)])] +
                       delim + labels[static_cast<size_t>(i)];
    }
    bool order_siblings = oracle_chance(1, 2);
    ostringstream hq;
    hq << "select level lvl, id, lbl, sys_connect_by_path(lbl, "
       << oracle_sql_string(delim) << ") path from (" << tree.str()
       << ") " << tree_alias << " start with pid is null"
       << " connect by prior id = pid and level <= " << limit;
    if (order_siblings)
      hq << " order siblings by lbl";
    long long expected_count = 0;
    long long expected_levels = 0;
    long long expected_id_sum = 0;
    string max_path;
    for (int i = 0; i < n; ++i) {
      int level = depth[static_cast<size_t>(i)] + 1;
      if (level <= limit) {
        ++expected_count;
        expected_levels = std::max(expected_levels, static_cast<long long>(level));
        expected_id_sum += ids[static_cast<size_t>(i)];
        if (max_path.empty() || paths[static_cast<size_t>(i)] > max_path)
          max_path = paths[static_cast<size_t>(i)];
      }
    }
    string cte = "h_" + token;
    vector<string> conds;
    conds.push_back("(select count(*) from " + cte + ") = " +
                    to_string(expected_count));
    conds.push_back("(select max(lvl) from " + cte + ") = " +
                    to_string(expected_levels));
    conds.push_back("(select coalesce(sum(id), 0) from " + cte + ") = " +
                    to_string(expected_id_sum));
    if (!max_path.empty())
      conds.push_back("(select max(path) from " + cte + ") = " +
                      oracle_sql_string(max_path));
    text = "with " + cte + " as (" + hq.str() + ") " +
           oracle_check_query(conds);
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_minus_stmt : prod {
  string text;
  oracle_minus_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string token = oracle_token();
    int nl = oracle_chance(1, 10) ? 0 : oracle_int(1, 6);
    int nr = oracle_chance(1, 10) ? 0 : oracle_int(1, 6);
    vector<oracle_qrow> left = oracle_random_qrows(nl);
    vector<oracle_qrow> right = oracle_random_qrows(nr);
    if (!left.empty() && oracle_chance(2, 3)) {
      int copies = oracle_int(1, static_cast<int>(left.size()));
      for (int i = 0; i < copies; ++i)
        right.push_back(left[static_cast<size_t>(oracle_int(
            0, static_cast<int>(left.size()) - 1))]);
    }
    if (!right.empty() && oracle_chance(1, 2)) {
      int copies = oracle_int(1, static_cast<int>(right.size()));
      for (int i = 0; i < copies; ++i)
        left.push_back(right[static_cast<size_t>(oracle_int(
            0, static_cast<int>(right.size()) - 1))]);
    }
    const vector<string> all_cols = {"x", "y", "s", "g", "d"};
    vector<int> chosen;
    int ncols = oracle_int(1, 4);
    while (static_cast<int>(chosen.size()) < ncols) {
      int idx = oracle_int(0, 4);
      if (std::find(chosen.begin(), chosen.end(), idx) == chosen.end())
        chosen.push_back(idx);
    }
    auto col_of = [&](const oracle_qrow &r, int idx) -> string {
      if (idx == 0) return to_string(r.x);
      if (idx == 1) return to_string(r.y);
      if (idx == 2) return r.s;
      if (idx == 3) return to_string(r.g);
      return r.d;
    };
    auto key_cmp = [&](const oracle_qrow &a, const oracle_qrow &b) {
      for (int idx : chosen) {
        int cmp = 0;
        if (oracle_qrow_cmp_col(a, b, all_cols[static_cast<size_t>(idx)], cmp))
          return cmp < 0;
      }
      return false;
    };
    auto key_eq = [&](const oracle_qrow &a, const oracle_qrow &b) {
      for (int idx : chosen) {
        int cmp = 0;
        if (oracle_qrow_cmp_col(a, b, all_cols[static_cast<size_t>(idx)], cmp))
          return false;
      }
      return true;
    };
    auto unique_rows = [&](vector<oracle_qrow> rows) {
      std::sort(rows.begin(), rows.end(), key_cmp);
      rows.erase(std::unique(rows.begin(), rows.end(), key_eq), rows.end());
      return rows;
    };
    vector<oracle_qrow> left_distinct = unique_rows(left);
    vector<oracle_qrow> right_distinct = unique_rows(right);
    vector<oracle_qrow> result;
    for (auto &r : left_distinct) {
      bool found = false;
      for (auto &q : right_distinct)
        if (key_eq(r, q)) {
          found = true;
          break;
        }
      if (!found)
        result.push_back(r);
    }
    ostringstream cols_sql;
    for (size_t i = 0; i < chosen.size(); ++i) {
      if (i)
        cols_sql << ", ";
      cols_sql << all_cols[static_cast<size_t>(chosen[i])];
    }
    string left_sql = oracle_qrows_inline_sql(left);
    string right_sql = oracle_qrows_inline_sql(right);
    string la = "la_" + token;
    string rb = "rb_" + token;
    string q = "select " + cols_sql.str() + " from (" + left_sql + ") " + la +
               " minus select " + cols_sql.str() + " from (" + right_sql +
               ") " + rb;
    if (oracle_chance(1, 2)) {
      int order_idx = oracle_int(0, static_cast<int>(chosen.size()) - 1);
      int col = chosen[static_cast<size_t>(order_idx)];
      bool desc = oracle_chance(1, 2);
      string colname = all_cols[static_cast<size_t>(col)];
      std::sort(result.begin(), result.end(),
                [&](const oracle_qrow &a, const oracle_qrow &b) {
        int cmp = 0;
        if (!oracle_qrow_cmp_col(a, b, colname, cmp))
          return false;
        return desc ? cmp > 0 : cmp < 0;
      });
      int fetch_n = oracle_int(1, std::max(1, static_cast<int>(result.size()) + 2));
      if (fetch_n < static_cast<int>(result.size()))
        result.resize(static_cast<size_t>(fetch_n));
      q += " order by " + colname + (desc ? " desc" : "") +
           " fetch first " + to_string(fetch_n) + " rows only";
    }
    string cte = "m_" + token;
    vector<string> conds;
    conds.push_back("(select count(*) from " + cte + ") = " +
                    to_string(result.size()));
    if (result.empty()) {
      conds.push_back("(select min(" +
                      all_cols[static_cast<size_t>(chosen[0])] + ") from " +
                      cte + ") is null");
    } else {
      int probe_idx = oracle_int(0, static_cast<int>(chosen.size()) - 1);
      int idx = chosen[static_cast<size_t>(probe_idx)];
      string colname = all_cols[static_cast<size_t>(idx)];
      if (idx == 0 || idx == 1 || idx == 3) {
        long long sum = 0;
        for (auto &r : result) {
          long long v = idx == 0 ? r.x : (idx == 1 ? r.y : r.g);
          if (!oracle_add_ll(sum, v, sum)) {
            sum = 0;
            break;
          }
        }
        conds.push_back("(select coalesce(sum(" + colname + "), 0) from " +
                        cte + ") = " + to_string(sum));
      } else if (idx == 2) {
        string mn, mx;
        for (auto &r : result) {
          string v = r.s;
          if (mn.empty() || v < mn)
            mn = v;
          if (mx.empty() || v > mx)
            mx = v;
        }
        conds.push_back("(select min(s) from " + cte + ") = " +
                        oracle_sql_string(mn));
        conds.push_back("(select max(s) from " + cte + ") = " +
                        oracle_sql_string(mx));
      } else {
        string mn, mx;
        for (auto &r : result) {
          string v = r.d;
          if (mn.empty() || v < mn)
            mn = v;
          if (mx.empty() || v > mx)
            mx = v;
        }
        conds.push_back("(select to_char(min(d), 'YYYY-MM-DD') from " + cte +
                        ") = '" + mn + "'");
        conds.push_back("(select to_char(max(d), 'YYYY-MM-DD') from " + cte +
                        ") = '" + mx + "'");
      }
      int extra_idx = chosen[static_cast<size_t>(oracle_int(
          0, static_cast<int>(chosen.size()) - 1))];
      string extra_col = all_cols[static_cast<size_t>(extra_idx)];
      string mn, mx;
      for (auto &r : result) {
        string v = col_of(r, extra_idx);
        if (mn.empty() || v < mn)
          mn = v;
        if (mx.empty() || v > mx)
          mx = v;
      }
      if (extra_idx == 2) {
        conds.push_back("(select min(" + extra_col + ") from " + cte +
                        ") = " + oracle_sql_string(mn));
        conds.push_back("(select max(" + extra_col + ") from " + cte +
                        ") = " + oracle_sql_string(mx));
      }
    }
    string check = oracle_check_query(conds);
    if (oracle_chance(1, 3))
      check = "select * from (" + check + ") chk_" + token;
    text = "with " + cte + " as (" + q + ") " + check;
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_create_synonym_stmt : prod {
  string text;
  oracle_create_synonym_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_syn");
    text = "create or replace synonym " + name + " for dual;"
           " select case when (select dummy from " + name +
           ") = 'X' then 1 else 0 end from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_insert_all_stmt : prod {
  string text;
  oracle_insert_all_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    string t1 = oracle_random_text(false, false);
    string t2 = oracle_random_text(false, false);
    if (t1.empty())
      t1 = "x";
    if (t2.empty())
      t2 = "y";
    t1 = t1.substr(0, static_cast<size_t>(oracle_int(1, 8)));
    t2 = t2.substr(0, static_cast<size_t>(oracle_int(1, 8)));
    string tbl = oracle_name(s, "sqlsmith_ins");
    string ddl = "create table " + tbl +
                 "(id number, name varchar2(10))";
    string dml;
    int expected = 1;
    switch (oracle_int(0, 2)) {
    case 0:
      dml = "insert all into " + tbl + "(id, name) values (" +
            to_string(k) + ", ''" + t1 + "'') into " + tbl +
            "(id, name) values (" + to_string(k + 1) +
            ", ''" + t2 + "'') select 1 from dual";
      expected = 2;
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
    text = "declare cnt integer; begin execute immediate '" + ddl +
           "'; execute immediate '" + dml +
           "'; execute immediate 'select count(*) from " + tbl +
           "' into cnt; if cnt <> " + to_string(expected) +
           " then raise_application_error(-20001, 'insert count'); end if;"
           " execute immediate '" + drop +
           "'; exception when others then begin execute immediate '" + drop +
           "'; exception when others then null; end; raise; end;"
           " select 1 from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_bulk_collect_stmt : prod {
  string text;
  oracle_bulk_collect_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(1, 8);
    long long num = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    out << "declare type t is table of integer; v t; e exception; begin select "
        << num << " bulk collect into v from (select 1 x from dual";
    for (int i = 1; i < n; ++i)
      out << " union all select " << (i + 1) << " from dual";
    out << "); if v.count <> " << n << " or v(1) <> " << num
        << " then raise e; end if; end; select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_forall_stmt : prod {
  string text;
  oracle_forall_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(1, 5);
    vector<long long> vals;
    ostringstream init;
    long long total = 0;
    init << "t(";
    for (int i = 0; i < n; ++i) {
      long long v = oracle_int64_range(-1000000000LL, 1000000000LL);
      vals.push_back(v);
      total += v;
      if (i)
        init << ", ";
      init << v;
    }
    init << ")";
    string tbl = oracle_name(s, "sqlsmith_fa");
    ostringstream out;
    out << "create table " << tbl
        << " (v integer); declare type t is table of integer; v t := "
        << init.str() << "; cnt number; total number; e exception; begin ";
    switch (oracle_int(0, 2)) {
    case 0:
      out << "forall i in 1 .. v.count insert into " << tbl
          << " (v) values (v(i));";
      break;
    case 1:
      out << "forall i in indices of v execute immediate 'insert into " << tbl
          << " (v) values (:1)' using v(i);";
      break;
    default:
      out << "forall i in 1 .. v.count execute immediate 'insert into " << tbl
          << " (v) values (:1)' using v(i);";
      break;
    }
    out << " execute immediate 'select count(*), coalesce(sum(v), 0) from "
        << tbl << "' into cnt, total;"
        << " if cnt <> " << n << " or total <> " << total
        << " then raise e; end if;"
        << " execute immediate 'drop table " << tbl << "';"
        << " exception when others then begin execute immediate 'drop table "
        << tbl << "'; exception when others then null; end; raise; end;"
        << " select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_varray_stmt : prod {
  string text;
  oracle_varray_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(2, 8);
    long long a = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long b = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    out << "declare type a is varray(" << n << ") of integer; v a := a("
        << a << ", " << b << "); e exception; begin if v.count <> 2 or v(1) <> "
        << a << " or v(2) <> " << b
        << " then raise e; end if; end; select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_nested_table_stmt : prod {
  string text;
  oracle_nested_table_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0: {
      long long a = oracle_int64_range(-1000000000LL, 1000000000LL);
      long long b = oracle_int64_range(-1000000000LL, 1000000000LL);
      out << "declare type a is table of integer; v a := a(" << a << ", "
          << b << "); e exception; begin if v.count <> 2 or v(1) <> " << a
          << " or v(2) <> " << b
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    case 1: {
      string tok = oracle_random_text(false, false);
      if (tok.empty())
        tok = "t";
      tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 20)));
      string ts = oracle_sql_string(tok);
      out << "declare type a is table of varchar2(20); v a := a(" << ts
          << "); e exception; begin if v.count <> 1 or v(1) <> " << ts
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    default: {
      long long a = oracle_int64_range(-1000000000LL, 1000000000LL);
      out << "declare type a is table of integer index by pls_integer;"
          << " v a; e exception; begin v(1) := " << a
          << "; if not v.exists(1) or v(1) <> " << a
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_execute_immediate_stmt : prod {
  string text;
  oracle_execute_immediate_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_chance(1, 4)
                      ? oracle_int64_range(-99LL, 99LL)
                      : oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    switch (oracle_int(0, 3)) {
    case 0:
      out << "declare v number; e exception; begin execute immediate 'select "
          << k << " from dual' into v; if v <> " << k
          << " then raise e; end if; end; select 1 from dual";
      break;
    case 1:
      out << "declare v number; e exception; begin execute immediate 'select ' || "
          << k << " || ' from dual' into v; if v <> " << k
          << " then raise e; end if; end; select 1 from dual";
      break;
    case 2:
      out << "declare v number; e exception; begin execute immediate"
          << " 'select :1 from dual' into v using " << k << "; if v <> " << k
          << " then raise e; end if; end; select 1 from dual";
      break;
    default:
      out << "declare type t is table of varchar2(1); v t; e exception;"
          << " begin execute immediate 'select dummy from dual'"
          << " bulk collect into v; if v.count <> 1 or v(1) <> 'X'"
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_goto_stmt : prod {
  string text;
  oracle_goto_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string lbl = "l_" + oracle_token();
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "declare flag integer := 0; e exception; begin goto " << lbl
          << "; <<" << lbl << ">> flag := 1; if flag <> 1 then raise e;"
          << " end if; end; select 1 from dual";
      break;
    case 1: {
      long long v = oracle_chance(1, 2)
                        ? oracle_int64_range(-9LL, 9LL)
                        : oracle_int64_range(-1000000000LL, 1000000000LL);
      int expected = v > 0 ? 10 : 12;
      out << "declare v number := " << v << "; flag integer := 0;"
          << " e exception; begin if v > 0 then goto " << lbl
          << "; end if; flag := 2; <<" << lbl
          << ">> flag := flag + 10; if flag <> " << expected
          << " then raise e; end if; end; select 1 from dual";
      break;
    }
    default:
      out << "declare flag integer := 0; e exception; begin goto " << lbl
          << "; flag := 2; <<" << lbl
          << ">> flag := 1; if flag <> 1 then raise e; end if; end;"
          << " select 1 from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_autonomous_tx_stmt : prod {
  string text;
  oracle_autonomous_tx_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_auto");
    text = "create or replace procedure " + name +
           " as pragma autonomous_transaction; begin null; end;"
           " call " + name + "(); select 1 from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_raise_exception_using_stmt : prod {
  string text;
  oracle_raise_exception_using_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "msg";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 30)));
    while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t'))
      tok.pop_back();
    if (tok.empty())
      tok = "msg";
    string toks = oracle_sql_string(tok);
    int num = -(20000 + oracle_int(1, 999));
    ostringstream out;
    out << "declare flag integer := 0; got integer := 0;"
        << " msg varchar2(4000); e exception; begin begin"
        << " raise_application_error(" << num << ", " << toks
        << "); exception when others then flag := 1;"
        << " got := sqlcode; msg := sqlerrm; end;"
        << " if flag <> 1 or got <> " << num
        << " or instr(msg, " << toks
        << ") = 0 then raise e; end if; end; select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_predefined_exceptions_stmt : prod {
  string text;
  oracle_predefined_exceptions_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    if (k == 0)
      k = 1;
    ostringstream out;
    string condname;
    string body;
    switch (oracle_int(0, 4)) {
    case 0:
      condname = "zero_divide";
      body = "v := " + to_string(k) + " / 0;";
      break;
    case 1:
      condname = "value_error";
      body = "v := cast('x" + to_string(k) + "' as integer);";
      break;
    case 2:
      condname = "too_many_rows";
      body = "select " + to_string(k) + " into v from dual union all select " +
             to_string(k + 1) + " from dual;";
      break;
    case 3:
      condname = "no_data_found";
      body = "select " + to_string(k) + " into v from dual where 1 = 2;";
      break;
    default:
      condname = "others";
      body = "v := 1 / 0;";
      break;
    }
    out << "declare v integer; flag integer := 0; begin begin " << body
        << " exception when " << condname << " then flag := 1; end;"
        << " if flag <> 1 then raise_application_error(-20020,"
        << " 'expected exception'); end if; end; select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_raise_application_error_stmt : prod {
  string text;
  oracle_raise_application_error_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int code = -20000 - oracle_int(0, 999);
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "err";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 50)));
    while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t'))
      tok.pop_back();
    if (tok.empty())
      tok = "err";
    string toks = oracle_sql_string(tok);
    ostringstream out;
    out << "declare flag integer := 0; got integer := 0;"
        << " msg varchar2(4000); e exception; begin begin"
        << " raise_application_error(" << code << ", " << toks
        << "); exception when others then flag := 1; got := sqlcode;"
        << " msg := sqlerrm; end; if flag <> 1 or got <> " << code
        << " or instr(msg, " << toks
        << ") = 0 then raise e; end if; end; select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_object_constructor_stmt : prod {
  string text;
  oracle_object_constructor_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_obj");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream out;
    switch (oracle_int(0, 2)) {
    case 0:
      out << "create or replace type " << name
          << " as object (v integer); select case when " << name << "(" << k
          << ").v = " << k << " then 1 else 0 end from dual";
      break;
    case 1:
      out << "create or replace type " << name
          << " as object (v integer); select case when " << name << "(" << k
          << ").v = " << k << " then 1 else 0 end from dual";
      break;
    default:
      out << "create or replace type " << name
          << " as object (v integer, member function get_v return integer);"
          << " create or replace type body " << name
          << " as member function get_v return integer is begin return v; end; end;"
          << " select case when " << name << "(" << k
          << ").get_v() = " << k << " then 1 else 0 end from dual";
      break;
    }
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dbms_transaction_savepoint_stmt : prod {
  string text;
  oracle_dbms_transaction_savepoint_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = "sp_" + oracle_token();
    ostringstream out;
    switch (oracle_int(0, 3)) {
    case 0:
      out << "begin dbms_transaction.savepoint('" << name << "'); end;";
      break;
    case 1:
      out << "begin dbms_transaction.savepoint('" << name
          << "'); dbms_transaction.rollback_savepoint('" << name << "'); end;";
      break;
    case 2:
      out << "begin dbms_transaction.savepoint('" << name
          << "'); dbms_transaction.rollback_savepoint('" << name << "'); end;";
      break;
    default:
      out << "begin dbms_transaction.savepoint('" << name << "'); end;";
      break;
    }
    out << " select 1 from dual";
    text = out.str();
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pivot_stmt : prod {
  string text;
  oracle_pivot_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string token = oracle_token();
    vector<string> conds;
    string cte = "pv_" + token;
    if (oracle_chance(3, 5)) {
      int nkeys = oracle_int(2, 4);
      vector<long long> keys;
      while (static_cast<int>(keys.size()) < nkeys) {
        long long k = oracle_int64_range(-1000000LL, 1000000LL);
        if (std::find(keys.begin(), keys.end(), k) == keys.end())
          keys.push_back(k);
      }
      vector<pair<long long, long long> > rows;
      for (auto k : keys) {
        int copies = oracle_int(1, 3);
        for (int j = 0; j < copies; ++j)
          rows.push_back({k, oracle_row_random_int()});
      }
      int agg_kind = oracle_int(0, 3);
      const char *agg = agg_kind == 0 ? "sum" :
                        (agg_kind == 1 ? "max" :
                         (agg_kind == 2 ? "min" : "count"));
      string base = "select k, v from (";
      ostringstream inline_rows;
      for (size_t i = 0; i < rows.size(); ++i) {
        if (i)
          inline_rows << " union all ";
        inline_rows << "select " << rows[i].first << " k, " << rows[i].second
                    << " v from dual";
      }
      base += inline_rows.str() + ")";
      ostringstream for_in;
      vector<pair<string, long long> > expected;
      for (size_t i = 0; i < keys.size(); ++i) {
        if (i)
          for_in << ", ";
        string alias = "p_" + token + "_" + to_string(i);
        for_in << keys[i] << " as " << alias;
        long long agg_val = agg_kind == 0 ? 0 : (agg_kind == 1 ?
            std::numeric_limits<long long>::min() :
            agg_kind == 2 ? std::numeric_limits<long long>::max() : 0);
        for (auto &r : rows) {
          if (r.first != keys[i])
            continue;
          if (agg_kind == 0) {
            long long next;
            if (!oracle_add_ll(agg_val, r.second, next))
              agg_val = 0;
            else
              agg_val = next;
          } else if (agg_kind == 1) {
            agg_val = std::max(agg_val, r.second);
          } else if (agg_kind == 2) {
            agg_val = std::min(agg_val, r.second);
          } else {
            ++agg_val;
          }
        }
        expected.push_back({alias, agg_val});
      }
      string q = "select * from (" + base + ") pivot(" + agg +
                 "(v) for k in (" + for_in.str() + "))";
      conds.push_back("(select count(*) from " + cte + ") = 1");
      for (auto &e : expected)
        conds.push_back("(select " + e.first + " from " + cte + ") = " +
                        to_string(e.second));
      text = "with " + cte + " as (" + q + ") " + oracle_check_query(conds);
    } else {
      int ncols = oracle_int(2, 4);
      vector<long long> vals;
      vector<string> cols;
      for (int i = 0; i < ncols; ++i) {
        vals.push_back(oracle_row_random_int());
        cols.push_back("c_" + token + "_" + to_string(i));
      }
      ostringstream sel;
      for (int i = 0; i < ncols; ++i) {
        if (i)
          sel << ", ";
        sel << vals[static_cast<size_t>(i)] << " " << cols[static_cast<size_t>(i)];
      }
      ostringstream for_in;
      for (int i = 0; i < ncols; ++i) {
        if (i)
          for_in << ", ";
        for_in << cols[static_cast<size_t>(i)];
      }
      string base = "select " + sel.str() + " from dual";
      string q = "select * from (" + base + ") unpivot(v for k in (" +
                 for_in.str() + "))";
      long long sum = 0, mx = vals[0], mn = vals[0];
      for (long long v : vals) {
        sum += v;
        mx = std::max(mx, v);
        mn = std::min(mn, v);
      }
      conds.push_back("(select count(*) from " + cte + ") = " +
                      to_string(ncols));
      conds.push_back("(select coalesce(sum(v), 0) from " + cte + ") = " +
                      to_string(sum));
      conds.push_back("(select max(v) from " + cte + ") = " + to_string(mx));
      conds.push_back("(select min(v) from " + cte + ") = " + to_string(mn));
      text = "with " + cte + " as (" + q + ") " + oracle_check_query(conds);
    }
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_keep_dense_rank_stmt : prod {
  string text;
  oracle_keep_dense_rank_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string token = oracle_token();
    int nrows = oracle_int(1, 7);
    vector<pair<long long, long long> > rows;
    for (int i = 0; i < nrows; ++i)
      rows.push_back({oracle_row_random_int(), oracle_row_random_int()});
    if (nrows >= 2 && oracle_chance(1, 2)) {
      rows[1].second = rows[0].second;
      if (nrows >= 3 && oracle_chance(1, 2))
        rows[2].second = rows[0].second;
    }
    ostringstream inline_rows;
    for (size_t i = 0; i < rows.size(); ++i) {
      if (i)
        inline_rows << " union all ";
      inline_rows << "select " << rows[i].first << " x, " << rows[i].second
                  << " y from dual";
    }
    bool first = oracle_chance(1, 2);
    bool asc = oracle_chance(1, 2);
    int agg_kind = oracle_int(0, 3);
    const char *agg = agg_kind == 0 ? "sum(x)" :
                      (agg_kind == 1 ? "max(x)" :
                       (agg_kind == 2 ? "min(x)" : "count(*)"));
    long long target_y = rows[0].second;
    bool take_min = first ? asc : !asc;
    for (auto &r : rows) {
      if (take_min)
        target_y = std::min(target_y, r.second);
      else
        target_y = std::max(target_y, r.second);
    }
    long long result = 0;
    if (agg_kind <= 2)
      result = agg_kind == 0 ? 0 : (agg_kind == 1 ?
          std::numeric_limits<long long>::min() :
          std::numeric_limits<long long>::max());
    for (auto &r : rows) {
      if (r.second != target_y)
        continue;
      if (agg_kind == 0) {
        long long next;
        if (!oracle_add_ll(result, r.first, next))
          result = 0;
        else
          result = next;
      } else if (agg_kind == 1)
        result = std::max(result, r.first);
      else if (agg_kind == 2)
        result = std::min(result, r.first);
      else
        ++result;
    }
    string q = string("select ") + agg +
               " keep(dense_rank " + (first ? "first" : "last") +
               " order by y " + (asc ? "asc" : "desc") + ") from (" +
               inline_rows.str() + ")";
    text = oracle_check_query_varied({oracle_check_equal(q, to_string(result))});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_xmlagg_getclobval_stmt : prod {
  string text;
  oracle_xmlagg_getclobval_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_ascii_token();
    string expr;
    switch (oracle_int(0, 1)) {
    case 0:
      expr = "xmlagg(xmlelement(e, to_char(" +
             to_string(oracle_int64_range(-1000000, 1000000)) +
             "))).getclobval()";
      break;
    default:
      expr = "xmlagg(xmlelement(e, " + oracle_sql_string(tok) +
             ")).getclobval()";
      break;
    }
    text = oracle_check_query_varied(
        {"length(" + expr + ") > 0"});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_utl_raw_cast_varchar2_stmt : prod {
  string text;
  oracle_utl_raw_cast_varchar2_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_ascii_token();
    string hex = oracle_ascii_hex(tok);
    vector<string> conds = {
      oracle_check_string(
          "utl_raw.cast_to_varchar2(utl_raw.cast_to_raw(" +
              oracle_sql_string(tok) + "))",
          tok),
      oracle_check_string(
          "utl_raw.cast_to_varchar2(hextoraw('" + hex + "'))", tok),
      oracle_check_string(
          "rawtohex(utl_raw.cast_to_raw(" + oracle_sql_string(tok) + "))",
          hex)
    };
    text = oracle_check_query_varied({oracle_pick(conds)});
  }
  bool result_checked() const override { return true; }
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

string oracle_replace_digit_runs(const string &s, const string &replacement)
{
  string out;
  bool in_run = false;
  for (char c : s) {
    if (c >= '0' && c <= '9') {
      if (!in_run)
        out += replacement;
      in_run = true;
    } else {
      in_run = false;
      out += c;
    }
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

string oracle_targeted_checked_condition();

string oracle_targeted_checked_condition()
{
  switch (oracle_int(0, 20)) {
  case 0: {
    long long a = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long b = oracle_int64_range(-100000LL, 100000LL);
    long long c = oracle_int64_range(-8LL, 8LL);
    long long sum = a + b;
    long long product;
    if (!oracle_mul_ll(sum, c, product)) {
      product = 0;
      c = 0;
    }
    string expr = "((" + to_string(a) + " + (" + to_string(b) + ")) * (" +
                  to_string(c) + "))";
    return oracle_check_equal(expr, to_string(product));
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
    string w = oracle_random_text(false, false);
    if (w.empty())
      w = "a";
    w = w.substr(0, static_cast<size_t>(oracle_int(1, 24)));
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
    long long k = oracle_int64_range(0, 999999999999LL);
    switch (oracle_int(0, 3)) {
    case 0:
      return oracle_check_string("to_char(" + to_string(k) + ", 'FM999999999999')",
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
    string date = oracle_date_literal_safe();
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
      int months = oracle_int(-60, 60);
      if (oracle_chance(1, 4)) {
        switch (oracle_int(0, 8)) {
        case 0: months = -12000; break;
        case 1: months = -1200; break;
        case 2: months = -12; break;
        case 3: months = -1; break;
        case 4: months = 0; break;
        case 5: months = 1; break;
        case 6: months = 12; break;
        case 7: months = 1200; break;
        default: months = 12000; break;
        }
      }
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
      int start = w.size() >= 2
                      ? oracle_int(2, static_cast<int>(w.size()))
                      : 1;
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
  case 12: {
    switch (oracle_int(0, 11)) {
    case 0:
      return oracle_check_string(
          "to_char(1 / 3)",
          ".333333333333333333333333333333333333333");
    case 1:
      return oracle_check_string("to_char(5 / 2)", "2.5");
    case 2:
      return oracle_check_string(
          "to_char(2 / 3)",
          ".666666666666666666666666666666666666667");
    case 3:
      return oracle_check_string(
          "to_char(-1 / 3)",
          "-.33333333333333333333333333333333333333");
    case 4:
      return oracle_check_string(
          "to_char(sqrt(2))",
          "1.41421356237309504880168872420969807857");
    case 5:
      return oracle_check_string(
          "to_char(exp(1))",
          "2.71828182845904523536028747135266249776");
    case 6:
      return oracle_check_string(
          "to_char(ln(2))",
          ".693147180559945309417232121458176568078");
    case 7:
      return oracle_check_string(
          "to_char(atan2(1, 1))",
          ".785398163397448309615660845819875721046");
    case 8:
      return oracle_check_string(
          "to_char(months_between(date '2024-03-15',"
          " date '2024-02-14'))",
          "1.03225806451612903225806451612903225806");
    case 9:
      return oracle_check_equal("remainder(7, 3)", "1");
    case 10:
      return oracle_check_equal("remainder(5, 3)", "-1");
    default:
      return oracle_check_equal("remainder(-5, 3)", "1");
    }
  }
  case 13: {
    switch (oracle_int(0, 6)) {
    case 0:
      return oracle_check_equal(
          "to_number('$1,234.50', '$9,999.99')", "1234.5");
    case 1:
      return oracle_check_string("to_char(1234.5, 'TM9')", "1234.5");
    case 2:
      return oracle_check_string("to_char(123, 'XXXX')", "   7B");
    case 3:
      return oracle_check_equal("to_number('123.45')", "123.45");
    case 4:
      return oracle_check_equal("to_number('  -42 ')", "-42");
    case 5:
      return oracle_check_string("to_char(round(2.5), 'FM9')", "3");
    default:
      return oracle_check_string("to_char(ceil(1.2), 'FM9')", "2");
    }
  }
  case 14: {
    switch (oracle_int(0, 12)) {
    case 0:
      return oracle_check_equal("length('中文测试')", "4");
    case 1:
      return oracle_check_equal("lengthb('中文测试')", "12");
    case 2:
      return oracle_check_equal("ascii('中')", "14989485");
    case 3:
      return oracle_check_string("asciistr('中')", "\\4E2D");
    case 4:
      return oracle_check_string("lower('ÄBC')", "äbc");
    case 5:
      return oracle_check_string("upper('äbc')", "ÄBC");
    case 6:
      return oracle_check_string("lpad('中', 3, '文')", "文文中");
    case 7:
      return oracle_check_string("rpad('中', 3, '文')", "中文文");
    case 8:
      return oracle_check_string("substrb('中文abc', 2, 3)", "   ");
    case 9:
      return oracle_check_equal("instrb('中文abc', 'a')", "7");
    case 10:
      return oracle_check_string("regexp_substr('中文abc', '[[:alpha:]]+')",
                                 "中文abc");
    case 11:
      return oracle_check_equal("vsize('中文测试')", "12");
    default:
      return oracle_check_string("substrb('中文abc', 7, 3)", "abc");
    }
  }
  case 15: {
    switch (oracle_int(0, 9)) {
    case 0:
      return oracle_check_string("rawtohex(hextoraw('0'))", "00");
    case 1:
      return oracle_check_string("rawtohex(hextoraw('abc'))", "0ABC");
    case 2:
      return oracle_check_string("rawtohex(hextoraw('616263'))", "616263");
    case 3:
      return oracle_check_string(
          "utl_raw.cast_to_varchar2(utl_raw.cast_to_raw('sqlsmith'))",
          "sqlsmith");
    case 4:
      return oracle_check_string(
          "rawtohex(utl_raw.cast_to_raw('中文'))", "E4B8ADE69687");
    case 5:
      return oracle_check_equal(
          "utl_raw.length(utl_raw.cast_to_raw('中文'))", "6");
    case 6:
      return oracle_check_equal("length(to_blob('abc'))", "3");
    case 7:
      return oracle_check_equal("length(to_blob('616263'))", "6");
    case 8:
      return oracle_check_string(
          "utl_raw.cast_to_varchar2(hextoraw('616263'))", "abc");
    default: {
      string tok = oracle_ascii_token();
      return oracle_check_string(
          "rawtohex(utl_encode.base64_encode(utl_raw.cast_to_raw('" + tok +
              "')))",
          oracle_base64_hex(tok));
    }
    }
  }
  case 16: {
    switch (oracle_int(0, 10)) {
    case 0:
      return oracle_check_string(
          "to_char(next_day(date '0001-01-01', 'MONDAY'), 'YYYY-MM-DD')",
          "0001-01-03");
    case 1:
      return oracle_check_string(
          "to_char(next_day(date '0001-01-01', 'SUNDAY'), 'YYYY-MM-DD')",
          "0001-01-02");
    case 2:
      return oracle_check_string(
          "to_char(date '0001-01-01', 'FMDAY')", "SATURDAY");
    case 3:
      return oracle_check_string(
          "to_char(date '1582-10-15', 'FMDAY')", "FRIDAY");
    case 4:
      return oracle_check_string(
          "to_char(next_day(date '1582-10-15', 'MONDAY'), 'YYYY-MM-DD')",
          "1582-10-18");
    case 5:
      return oracle_check_string(
          "to_char(add_months(date '2024-01-31', 1), 'YYYY-MM-DD')",
          "2024-02-29");
    case 6:
      return oracle_check_string(
          "to_char(add_months(date '2024-02-29', -1), 'YYYY-MM-DD')",
          "2024-01-31");
    case 7:
      return oracle_check_string(
          "to_char(add_months(date '2023-01-31', 1), 'YYYY-MM-DD')",
          "2023-02-28");
    case 8:
      return oracle_check_string(
          "to_char(months_between(date '2024-02-29',"
          " date '2024-01-31'))",
          "1");
    case 9:
      return oracle_check_string(
          "to_char(trunc(date '0001-01-01'), 'YYYY-MM-DD')",
          "0001-01-01");
    default:
      return oracle_check_equal("extract(year from date '0001-01-01')", "1");
    }
  }
  case 17: {
    switch (oracle_int(0, 6)) {
    case 0:
      return oracle_check_string(
          "to_char(to_date('0001-01-01', 'YYYY-MM-DD'), 'YYYY-MM-DD')",
          "0001-01-01");
    case 1:
      return oracle_check_equal("to_date('2024-02-29', 'YYYY-MM-DD')",
                                "date '2024-02-29'");
    case 2:
      return oracle_check_equal(
          "to_timestamp('2024-02-29 12:34:56',"
          " 'YYYY-MM-DD HH24:MI:SS')",
          "timestamp '2024-02-29 12:34:56'");
    case 3:
      return oracle_check_string(
          "to_char(to_date('2023-02-28', 'YYYY-MM-DD'), 'YYYY-MM-DD')",
          "2023-02-28");
    case 4:
      return oracle_check_equal("ceil(-1.5)", "-1");
    case 5:
      return oracle_check_equal("floor(-1.5)", "-2");
    default:
      return oracle_check_equal("round(-1.5)", "-2");
    }
  }
  case 18: {
    switch (oracle_int(0, 7)) {
    case 0: {
      string tok = oracle_ascii_token();
      return oracle_check_string(
          "rawtohex(utl_encode.base64_decode(utl_raw.cast_to_raw(" +
              oracle_sql_string(oracle_base64_encode(tok)) + ")))",
          oracle_ascii_hex(tok));
    }
    case 1:
      return oracle_check_equal("utl_match.edit_distance('kitten', 'sitting')",
                                "3");
    case 2:
      return oracle_check_equal("utl_match.edit_distance_similarity('abc', 'abc')",
                                "100");
    case 3:
      return oracle_check_string(
          "utl_url.unescape('%E4%B8%AD%E6%96%87%20a', 'UTF8')", "中文 a");
    case 4:
      return oracle_check_string("utl_url.unescape('a%20b%26c', 'UTF8')",
                                 "a b&c");
    case 5:
      return oracle_check_string("utl_url.escape('hello world')",
                                 "hello%20world");
    case 6:
      return oracle_check_string("utl_url.escape('http://x y/z?a=b')",
                                 "http://x%20y/z?a=b");
    default:
      return oracle_check_string(
          "utl_url.unescape(utl_url.escape('hello world'), 'UTF8')",
          "hello world");
    }
  }
  case 19: {
    switch (oracle_int(0, 15)) {
    case 0:
      return oracle_check_equal("bitand(6, 3)", "2");
    case 1:
      return oracle_check_equal("bitand(-1, 3)", "3");
    case 2:
      return oracle_check_equal("mod(-5, 3)", "-2");
    case 3:
      return oracle_check_equal("trunc(-1.5)", "-1");
    case 4:
      return oracle_check_equal("power(2, 3)", "8");
    case 5:
      return oracle_check_equal("log(10, 100)", "2");
    case 6:
      return oracle_check_equal("greatest(1, 2, 3)", "3");
    case 7:
      return oracle_check_equal("least(1, 2, 3)", "1");
    case 8:
      return oracle_check_string("initcap('hello_world foo-bar')",
                                 "Hello_World Foo-Bar");
    case 9:
      return oracle_check_string("replace('abc', 'b', null)", "ac");
    case 10:
      return oracle_check_is_null("translate('abc', '', 'x')");
    case 11:
      return oracle_check_string("to_single_byte('ＡＢＣ')", "ABC");
    case 12:
      return oracle_check_string("to_multi_byte('ABC')", "ＡＢＣ");
    case 13:
      return oracle_check_string("chr(65)", "A");
    case 14:
      return oracle_check_string("nvl('', 'fallback')", "fallback");
    default:
      return oracle_check_is_null("length('')");
    }
  }
  case 20: {
    switch (oracle_int(0, 3)) {
    case 0: {
      long long a = oracle_int(-99, 99);
      static const int divisors[] = {2, 4, 5, 8, 10};
      int b = divisors[oracle_int(0, 4)];
      return oracle_check_equal("((" + to_string(a) + " / " + to_string(b) +
                                    ") * " + to_string(b) + ")",
                                to_string(a));
    }
    case 1: {
      long long a = oracle_int(-99, 99);
      long long rem = a % 3;
      string label = rem == 0    ? "zero"
                     : rem == 1  ? "pos1"
                     : rem == -1 ? "neg1"
                     : rem == 2  ? "pos2"
                                 : "neg2";
      return oracle_check_string(
          "decode(mod(" + to_string(a) +
              ", 3), 0, 'zero', 1, 'pos1', -1, 'neg1', 2, 'pos2',"
              " -2, 'neg2', 'other')",
          label);
    }
    case 2: {
      string w = oracle_ascii_token();
      int start = oracle_int(1, max(1, static_cast<int>(w.size()) - 1));
      int len = oracle_int(1, 3);
      string part = w.substr(static_cast<size_t>(start - 1),
                             static_cast<size_t>(len));
      for (char &c : part)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      string low = w;
      for (char &c : low)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return oracle_check_string("upper(substr('" + w + "', " +
                                     to_string(start) + ", " + to_string(len) +
                                     ")) || ':' || lower('" + w + "')",
                                 part + ":" + low);
    }
    default: {
      long long a = oracle_int(-99, 99);
      long long b = oracle_int(-99, 99);
      long long c = oracle_int(-99, 99);
      long long mx = std::max({a, b, c});
      long long mn = std::min({a, b, c});
      return oracle_check_equal("greatest(" + to_string(a) + ", " +
                                    to_string(b) + ", " + to_string(c) +
                                    ") - least(" + to_string(a) + ", " +
                                    to_string(b) + ", " + to_string(c) + ")",
                                to_string(mx - mn));
    }
    }
  }
  default: {
    string ts = oracle_timestamp_literal();
    return oracle_check_string(
        "to_char(to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS'),"
        " 'YYYY-MM-DD HH24:MI:SS')", ts);
  }
  }
}

string oracle_make_checked_condition()
{
  if (oracle_chance(3, 4))
    return oracle_random_expression_check();
  return oracle_targeted_checked_condition();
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

struct oracle_failure_input_stmt : prod {
  string text;
  oracle_failure_input_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string type, expr;
    switch (oracle_int(0, 10)) {
    case 0:
      type = "number";
      expr = "to_number('not_a_number')";
      break;
    case 1:
      type = "date";
      expr = "to_date('2024-13-40', 'YYYY-MM-DD')";
      break;
    case 2:
      type = "timestamp";
      expr = "to_timestamp('bad', 'YYYY-MM-DD HH24:MI:SS')";
      break;
    case 3:
      type = "raw(2000)";
      expr = "hextoraw('xyz')";
      break;
    case 4:
      type = "integer";
      expr = "cast('not_integer' as integer)";
      break;
    case 5:
      type = "number";
      expr = "to_binary_double('not_a_double')";
      break;
    case 6:
      type = "date";
      expr = "trunc(date '2024-01-01', 'BADFMT')";
      break;
    case 7:
      type = "date";
      expr = "next_day(date '2024-01-01', 'NOTADAY')";
      break;
    case 8:
      type = "interval year to month";
      expr = "to_yminterval('bad')";
      break;
    case 9:
      type = "interval day to second";
      expr = "to_dsinterval('bad')";
      break;
    default:
      type = "number";
      expr = "to_number('$1,234.50', 'BADFMT')";
      break;
    }
    text = "declare v " + type +
           "; ok integer := 0; e exception; begin begin v := " + expr +
           "; exception when others then ok := 1; end;"
           " if ok = 0 then raise e; end if; end; select 1 from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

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

struct oracle_row_scalar {
  string sql;
  std::function<long long(const oracle_qrow &)> eval;
  bool valid = true;
};

oracle_row_scalar oracle_row_scalar_leaf()
{
  oracle_row_scalar e;
  int which = oracle_int(0, 3);
  if (which == 0) {
    e.sql = "x";
    e.eval = [](const oracle_qrow &r) { return r.x; };
  } else if (which == 1) {
    e.sql = "y";
    e.eval = [](const oracle_qrow &r) { return r.y; };
  } else if (which == 2) {
    e.sql = "g";
    e.eval = [](const oracle_qrow &r) { return r.g; };
  } else {
    long long literal = oracle_int64_range(-1000, 1000);
    e.sql = to_string(literal);
    e.eval = [literal](const oracle_qrow &) { return literal; };
  }
  return e;
}

oracle_row_scalar oracle_random_row_scalar(int depth,
                                           const vector<oracle_qrow> &rows)
{
  if (depth <= 0 || oracle_chance(1, 2))
    return oracle_row_scalar_leaf();
  oracle_row_scalar a = oracle_random_row_scalar(depth - 1, rows);
  oracle_row_scalar b = oracle_random_row_scalar(depth - 1, rows);
  int op = oracle_int(0, 5);
  oracle_row_scalar e;
  if (op <= 2) {
    const char *sqlop = op == 0 ? " + " : (op == 1 ? " - " : " * ");
    e.sql = "(" + a.sql + sqlop + b.sql + ")";
    bool all_ok = true;
    for (auto &r : rows) {
      long long av = a.eval(r), bv = b.eval(r), out;
      bool ok = op == 0 ? oracle_add_ll(av, bv, out)
                : op == 1 ? oracle_sub_ll(av, bv, out)
                          : oracle_mul_ll(av, bv, out);
      if (!ok) {
        all_ok = false;
        break;
      }
    }
    if (!all_ok) {
      e.valid = false;
      return e;
    }
    auto af = a.eval;
    auto bf = b.eval;
    e.eval = [op, af, bf](const oracle_qrow &r) {
      long long av = af(r), bv = bf(r), out = 0;
      if (op == 0)
        oracle_add_ll(av, bv, out);
      else if (op == 1)
        oracle_sub_ll(av, bv, out);
      else
        oracle_mul_ll(av, bv, out);
      return out;
    };
    return e;
  }
  if (op == 3) {
    e.sql = "abs(" + a.sql + ")";
    for (auto &r : rows)
      if (a.eval(r) == std::numeric_limits<long long>::min())
        return oracle_row_scalar_leaf();
    auto af = a.eval;
    e.eval = [af](const oracle_qrow &r) {
      long long v = af(r);
      return v < 0 ? -v : v;
    };
    return e;
  }
  if (op == 4) {
    long long divisor = oracle_int64_range(-1000000, 1000000);
    if (divisor == 0)
      divisor = oracle_int(2, 97) * (oracle_chance(1, 2) ? 1 : -1);
    e.sql = "mod(" + a.sql + ", " + to_string(divisor) + ")";
    for (auto &r : rows)
      if (a.eval(r) == std::numeric_limits<long long>::min() &&
          divisor == -1)
        return oracle_row_scalar_leaf();
    auto af = a.eval;
    e.eval = [af, divisor](const oracle_qrow &r) {
      return af(r) % divisor;
    };
    return e;
  }
  e.sql = "(" + a.sql + " + " + b.sql + " * 0)";
  auto af = a.eval;
  e.eval = [af](const oracle_qrow &r) { return af(r); };
  return e;
}

string oracle_structured_query_text()
{
  int nrows = oracle_int(1, 10);
  if (oracle_chance(1, 12))
    nrows = 0;
  vector<oracle_qrow> rows = oracle_random_qrows(nrows);
  string token = oracle_token();
  string qname = "q_" + token;
  string pname = "p_" + token;
  string base = oracle_qrows_inline_sql(rows);
  string cur;
  string prefix;
  if (oracle_chance(2, 3)) {
    cur = "select x, y, s, g, d from " + qname;
    prefix = "with " + qname + "(x, y, s, g, d) as (" + base +
             "), ";
  } else {
    string alias = "src_" + token;
    cur = "select x, y, s, g, d from (" + base + ") " + alias;
    prefix = "with ";
  }
  int alias = 0;
  int steps = oracle_int(2, 6);
  for (int step = 0; step < steps; ++step) {
    int kind = oracle_int(0, 16);
    // Correlated subqueries embed cur inside another copy of cur; keep the
    // statement size bounded when several such steps are stacked.
    if (kind == 16 && cur.size() > 2500)
      kind = 11;
    switch (kind) {
    case 0:
    case 1: {
      int col = oracle_int(0, 4);
      string colname = col == 0 ? "x" : (col == 1 ? "y" :
                        (col == 2 ? "s" : (col == 3 ? "g" : "d")));
      vector<oracle_qrow> kept;
      string a = "t" + token + to_string(++alias);
      if (col == 2) {
        string lit;
        if (!rows.empty() && oracle_chance(1, 3))
          lit = rows[static_cast<size_t>(oracle_int(
              0, static_cast<int>(rows.size()) - 1))].s;
        else {
          lit = oracle_random_text(false, false);
          if (lit.empty())
            lit = "x";
        }
        bool eq = oracle_chance(1, 2);
        for (auto &r : rows)
          if ((r.s == lit) == eq)
            kept.push_back(r);
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where " + a + ".s " + (eq ? " = " : " <> ") +
              oracle_sql_string(lit);
      } else if (col == 4) {
        string lit = oracle_date_literal_safe();
        static const char *ops[] = {" = ", " <> ", " < ", " <= ", " > ", " >= "};
        int op = oracle_int(0, 5);
        for (auto &r : rows) {
          bool ok = op == 0 ? r.d == lit : op == 1 ? r.d != lit :
                    op == 2 ? r.d < lit : op == 3 ? r.d <= lit :
                    op == 4 ? r.d > lit : r.d >= lit;
          if (ok)
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where " + a + ".d " + ops[op] + "date '" + lit + "'";
      } else {
        long long lit;
        if (!rows.empty() && oracle_chance(1, 3)) {
          const oracle_qrow &r = rows[static_cast<size_t>(oracle_int(
              0, static_cast<int>(rows.size()) - 1))];
          long long basev = oracle_row_col(r, colname);
          long long delta = oracle_int(-5, 5);
          if (!oracle_add_ll(basev, delta, lit))
            lit = basev;
        } else {
          lit = oracle_row_random_int();
        }
        static const char *ops[] = {" = ", " <> ", " < ", " <= ", " > ", " >= "};
        int op = oracle_int(0, 5);
        for (auto &r : rows) {
          long long v = oracle_row_col(r, colname);
          bool ok = op == 0 ? v == lit : op == 1 ? v != lit :
                    op == 2 ? v < lit : op == 3 ? v <= lit :
                    op == 4 ? v > lit : v >= lit;
          if (ok)
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where " + a + "." + colname + ops[op] + to_string(lit);
      }
      rows.swap(kept);
      break;
    }
    case 2: {
      int col = oracle_int(0, 2);
      string colname = col == 0 ? "x" : (col == 1 ? "y" : "g");
      int nv = oracle_int(1, 5);
      vector<long long> vals;
      for (int i = 0; i < nv; ++i) {
        if (!rows.empty() && oracle_chance(1, 3))
          vals.push_back(oracle_row_col(
              rows[static_cast<size_t>(oracle_int(
                  0, static_cast<int>(rows.size()) - 1))], colname));
        else
          vals.push_back(oracle_row_random_int());
      }
      ostringstream cond;
      for (size_t i = 0; i < vals.size(); ++i) {
        if (i)
          cond << ", ";
        cond << vals[i];
      }
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        long long v = oracle_row_col(r, colname);
        if (std::find(vals.begin(), vals.end(), v) != vals.end())
          kept.push_back(r);
      }
      string a = "t" + token + to_string(++alias);
      cur = "select x, y, s, g, d from (" + cur + ") " + a +
            " where " + a + "." + colname + " in (" + cond.str() + ")";
      rows.swap(kept);
      break;
    }
    case 3: {
      string a = "t" + token + to_string(++alias);
      cur = "select distinct x, y, s, g, d from (" + cur + ") " + a;
      std::sort(rows.begin(), rows.end(), oracle_qrow_less);
      rows.erase(std::unique(rows.begin(), rows.end(), oracle_qrow_equal),
                 rows.end());
      break;
    }
    case 4:
    case 5: {
      static const char *cols[] = {"x", "y", "s", "g", "d"};
      string order_col = cols[oracle_int(0, 4)];
      bool desc = oracle_chance(1, 2);
      std::sort(rows.begin(), rows.end(),
                [&](const oracle_qrow &a, const oracle_qrow &b) {
        int cmp = 0;
        if (!oracle_qrow_cmp_col(a, b, order_col, cmp))
          return oracle_qrow_less(a, b);
        return desc ? cmp > 0 : cmp < 0;
      });
      int fetch_n = oracle_int(1, std::max(1, static_cast<int>(rows.size()) + 2));
      string a = "t" + token + to_string(++alias);
      if (kind == 4) {
        if (fetch_n < static_cast<int>(rows.size()))
          rows.resize(static_cast<size_t>(fetch_n));
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " order by " + order_col + (desc ? " desc" : "") +
              ", x, y, s, g, d fetch first " + to_string(fetch_n) +
              " rows only";
      } else {
        int offset = oracle_int(0, std::max(0, static_cast<int>(rows.size())));
        if (offset >= static_cast<int>(rows.size()))
          rows.clear();
        else
          rows.erase(rows.begin(), rows.begin() + offset);
        if (fetch_n < static_cast<int>(rows.size()))
          rows.resize(static_cast<size_t>(fetch_n));
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " order by " + order_col + (desc ? " desc" : "") +
              ", x, y, s, g, d offset " + to_string(offset) +
              " rows fetch next " + to_string(fetch_n) + " rows only";
      }
      break;
    }
    case 6: {
      if (rows.size() <= 16) {
        int m = oracle_int(1, 5);
        vector<oracle_qrow> other = oracle_random_qrows(m);
        string other_sql = oracle_qrows_inline_sql(other);
        int op = oracle_int(0, 3);
        string a1 = "u" + token + to_string(++alias);
        string a2 = "u" + token + to_string(++alias);
        string opstr = op == 0 ? " union all " : (op == 1 ? " union " :
                        (op == 2 ? " intersect " : " minus "));
        cur = "select x, y, s, g, d from (" + cur + ") " + a1 + opstr +
              "select x, y, s, g, d from (" + other_sql + ") " + a2;
        if (op == 0) {
          rows.insert(rows.end(), other.begin(), other.end());
        } else {
          std::sort(rows.begin(), rows.end(), oracle_qrow_less);
          rows.erase(std::unique(rows.begin(), rows.end(), oracle_qrow_equal),
                     rows.end());
          std::sort(other.begin(), other.end(), oracle_qrow_less);
          other.erase(std::unique(other.begin(), other.end(),
                                  oracle_qrow_equal), other.end());
          vector<oracle_qrow> combined;
          if (op == 1) {
            combined = rows;
            combined.insert(combined.end(), other.begin(), other.end());
            std::sort(combined.begin(), combined.end(), oracle_qrow_less);
            combined.erase(std::unique(combined.begin(), combined.end(),
                                       oracle_qrow_equal), combined.end());
          } else if (op == 2) {
            for (auto &r : rows)
              if (std::binary_search(other.begin(), other.end(), r,
                                     oracle_qrow_less))
                combined.push_back(r);
          } else {
            for (auto &r : rows)
              if (!std::binary_search(other.begin(), other.end(), r,
                                      oracle_qrow_less))
                combined.push_back(r);
          }
          rows.swap(combined);
        }
      }
      break;
    }
    case 7: {
      vector<string> all_cols = {"x", "y", "s", "g", "d"};
      int ncols = oracle_int(1, 4);
      vector<string> order_cols;
      while (static_cast<int>(order_cols.size()) < ncols) {
        string c = all_cols[static_cast<size_t>(oracle_int(0, 4))];
        if (std::find(order_cols.begin(), order_cols.end(), c) ==
            order_cols.end())
          order_cols.push_back(c);
      }
      auto key_less = [&](const oracle_qrow &a, const oracle_qrow &b) {
        for (auto &col : order_cols) {
          int cmp = 0;
          if (oracle_qrow_cmp_col(a, b, col, cmp))
            return cmp < 0;
        }
        return oracle_qrow_less(a, b);
      };
      vector<oracle_qrow> uniq = rows;
      std::sort(uniq.begin(), uniq.end(), key_less);
      uniq.erase(std::unique(uniq.begin(), uniq.end(),
          [&](const oracle_qrow &a, const oracle_qrow &b) {
            for (auto &col : order_cols) {
              int cmp = 0;
              if (oracle_qrow_cmp_col(a, b, col, cmp))
                return false;
            }
            return true;
          }), uniq.end());
      int maxrank = static_cast<int>(uniq.size());
      int op = oracle_int(0, 2);
      int k = oracle_int(1, std::max(1, maxrank + 1));
      string cmp = op == 0 ? " <= " : (op == 1 ? " = " : " > ");
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        int rk = 1;
        for (size_t i = 0; i < uniq.size(); ++i)
          if (key_less(uniq[i], r))
            ++rk;
        bool ok = op == 0 ? rk <= k : (op == 1 ? rk == k : rk > k);
        if (ok)
          kept.push_back(r);
      }
      ostringstream cols_sql;
      for (size_t i = 0; i < order_cols.size(); ++i) {
        if (i)
          cols_sql << ", ";
        cols_sql << order_cols[i];
      }
      string a = "t" + token + to_string(++alias);
      cur = "select x, y, s, g, d from (select x, y, s, g, d, dense_rank() "
            "over(order by " + cols_sql.str() + ") rnk from (" + cur +
            ") " + a + ") w" + a + " where rnk" + cmp + to_string(k);
      rows.swap(kept);
      break;
    }
    case 8: {
      string a = "t" + token + to_string(++alias);
      if (oracle_chance(1, 2)) {
        vector<pair<long long, long long> > lookup;
        int nl = oracle_int(1, 4);
        for (int i = 0; i < nl; ++i)
          lookup.push_back({oracle_int64_range(0, 8),
                            oracle_row_random_int()});
        long long threshold = oracle_row_random_int();
        ostringstream lsql;
        for (size_t i = 0; i < lookup.size(); ++i) {
          if (i)
            lsql << " union all ";
          lsql << "select " << lookup[i].first << " g, "
               << lookup[i].second << " mult from dual";
        }
        vector<oracle_qrow> kept;
        for (auto &r : rows) {
          bool ok = false;
          for (auto &e : lookup)
            if (e.first == r.g && e.second >= threshold) {
              ok = true;
              break;
            }
          if (ok)
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where exists (select 1 from (" + lsql.str() +
              ") l where l.g = " + a + ".g and l.mult >= " +
              to_string(threshold) + ")";
        rows.swap(kept);
      } else {
        vector<long long> vals;
        int nv = oracle_int(1, 4);
        for (int i = 0; i < nv; ++i)
          vals.push_back(oracle_row_random_int());
        ostringstream vsql;
        for (size_t i = 0; i < vals.size(); ++i) {
          if (i)
            vsql << " union all ";
          vsql << "select " << vals[i] << " from dual";
        }
        vector<oracle_qrow> kept;
        for (auto &r : rows)
          if (std::find(vals.begin(), vals.end(), r.x) != vals.end())
            kept.push_back(r);
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where x in (select * from (" + vsql.str() + ") vv)";
        rows.swap(kept);
      }
      break;
    }
    case 9: {
      int col = oracle_int(0, 1);
      string colname = col == 0 ? "x" : "y";
      long long n = oracle_int64_range(-100000, 100000);
      if (n == 0)
        n = 7;
      long long rem = oracle_int64_range(-1000, 1000);
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        long long v = col == 0 ? r.x : r.y;
        if (v % n == rem)
          kept.push_back(r);
      }
      string a = "t" + token + to_string(++alias);
      cur = "select x, y, s, g, d from (" + cur + ") " + a +
            " where mod(" + a + "." + colname + ", " + to_string(n) +
            ") = " + to_string(rem);
      rows.swap(kept);
      break;
    }
    case 10: {
      string a = "t" + token + to_string(++alias);
      int submode = oracle_int(0, 2);
      if (submode == 0) {
        int k = oracle_int(0, 20);
        bool ge = oracle_chance(1, 2);
        vector<oracle_qrow> kept;
        for (auto &r : rows) {
          int l = oracle_utf8_length(r.s);
          if (ge ? (l >= k) : (l == k))
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where length(" + a + ".s) " + (ge ? " >= " : " = ") +
              to_string(k);
        rows.swap(kept);
      } else if (submode == 1) {
        static const char prefix_chars[] =
            "abcdefghijklmnopqrstuvwxyz0123456789";
        int plen = oracle_int(1, 3);
        string prefix;
        for (int i = 0; i < plen; ++i)
          prefix += prefix_chars[oracle_int(
              0, static_cast<int>(sizeof(prefix_chars)) - 2)];
        vector<oracle_qrow> kept;
        for (auto &r : rows)
          if (r.s.compare(0, prefix.size(), prefix) == 0)
            kept.push_back(r);
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where " + a + ".s like " + oracle_sql_string(prefix + "%");
        rows.swap(kept);
      } else {
        int col = oracle_int(0, 1);
        string colname = col == 0 ? "x" : "y";
        long long lo = oracle_int64_range(-1000, 1000);
        long long span = oracle_int64_range(0, 2000);
        long long hi = lo;
        if (!oracle_add_ll(lo, span, hi))
          hi = lo;
        vector<oracle_qrow> kept;
        for (auto &r : rows) {
          long long v = col == 0 ? r.x : r.y;
          if (v >= std::min(lo, hi) && v <= std::max(lo, hi))
            kept.push_back(r);
        }
        if (lo > hi)
          std::swap(lo, hi);
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where " + a + "." + colname + " between " + to_string(lo) +
              " and " + to_string(hi);
        rows.swap(kept);
      }
      break;
    }
    case 11: {
      long long threshold = oracle_row_random_int();
      bool gt = oracle_chance(1, 2);
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        long long v = r.x < 0 ? -r.x : r.x;
        if (gt ? v > threshold : v <= threshold)
          kept.push_back(r);
      }
      string a = "t" + token + to_string(++alias);
      cur = "select x, y, s, g, d from (" + cur + ") " + a +
            " where abs(" + a + ".x) " + (gt ? " > " : " <= ") +
            to_string(threshold);
      rows.swap(kept);
      break;
    }
    case 12: {
      static const char *all_cols[] = {"x", "y", "s", "g", "d"};
      string a = "t" + token + to_string(++alias);
      int mode = oracle_int(0, 2);
      if (mode == 0) {
        string fn = oracle_pick({"dense_rank", "rank", "row_number"});
        bool partition = oracle_chance(1, 2);
        int ncols = fn == "row_number" ? 5 : oracle_int(1, 3);
        vector<string> order_cols;
        vector<bool> order_desc;
        while (static_cast<int>(order_cols.size()) < ncols) {
          string c = all_cols[static_cast<size_t>(oracle_int(0, 4))];
          if (std::find(order_cols.begin(), order_cols.end(), c) ==
              order_cols.end()) {
            order_cols.push_back(c);
            order_desc.push_back(oracle_chance(1, 2));
          }
        }
        string order_sql;
        for (size_t i = 0; i < order_cols.size(); ++i) {
          if (i)
            order_sql += ", ";
          order_sql += order_cols[i] + (order_desc[i] ? " desc" : " asc");
        }
        string part_sql = partition ? "partition by g " : "";
        vector<int> ranks(rows.size(), 1);
        int maxrank = 1;
        for (size_t i = 0; i < rows.size(); ++i) {
          const oracle_qrow &r = rows[i];
          int less = 0;
          int equals_before = 0;
          vector<size_t> lesser_rows;
          for (size_t j = 0; j < rows.size(); ++j) {
            const oracle_qrow &q = rows[j];
            if (partition && q.g != r.g)
              continue;
            int cmp = 0;
            for (size_t k = 0; k < order_cols.size(); ++k) {
              int c = 0;
              if (oracle_qrow_cmp_col(q, r, order_cols[k], c)) {
                cmp = order_desc[k] ? -c : c;
                break;
              }
            }
            if (cmp < 0) {
              ++less;
              lesser_rows.push_back(j);
            } else if (cmp == 0 && j < i) {
              ++equals_before;
            }
          }
          int rk;
          if (fn == "rank") {
            rk = 1 + less;
          } else if (fn == "dense_rank") {
            vector<size_t> distinct_less;
            for (size_t j : lesser_rows) {
              bool dup = false;
              for (size_t x : distinct_less) {
                bool diff = false;
                for (size_t k = 0; k < order_cols.size(); ++k) {
                  int c = 0;
                  if (oracle_qrow_cmp_col(rows[j], rows[x], order_cols[k], c) &&
                      c != 0) {
                    diff = true;
                    break;
                  }
                }
                if (!diff) {
                  dup = true;
                  break;
                }
              }
              if (!dup)
                distinct_less.push_back(j);
            }
            rk = 1 + static_cast<int>(distinct_less.size());
          } else {
            rk = 1 + less + equals_before;
          }
          ranks[i] = rk;
          maxrank = std::max(maxrank, rk);
        }
        int k = oracle_int(1, std::max(1, maxrank + 1));
        int op = oracle_int(0, 2);
        string cmp = op == 0 ? " <= " : (op == 1 ? " = " : " > ");
        vector<oracle_qrow> kept;
        for (size_t i = 0; i < rows.size(); ++i) {
          int rk = ranks[i];
          bool ok = op == 0 ? rk <= k : (op == 1 ? rk == k : rk > k);
          if (ok)
            kept.push_back(rows[i]);
        }
        cur = "select x, y, s, g, d from (select x, y, s, g, d, " + fn +
              "() over(" + part_sql + "order by " + order_sql + ") rnk from (" +
              cur + ") " + a + ") w" + a + " where rnk" + cmp +
              to_string(k);
        rows.swap(kept);
      } else if (mode == 1) {
        int pm = oracle_int(0, 2);
        string part_sql;
        if (pm == 0)
          part_sql = "";
        else if (pm == 1)
          part_sql = "partition by g ";
        else
          part_sql = "partition by mod(g, 2) ";
        int agg = oracle_int(0, 4);
        string agg_sql = agg == 0 ? "count(*)"
                        : agg == 1 ? "sum(x)"
                        : agg == 2 ? "sum(y)"
                        : agg == 3 ? "max(x)"
                                   : "min(y)";
        auto part_key = [&](const oracle_qrow &r) -> long long {
          if (pm == 0)
            return 0;
          if (pm == 1)
            return r.g;
          return r.g % 2;
        };
        vector<long long> vals(rows.size(), 0);
        for (size_t i = 0; i < rows.size(); ++i) {
          long long pk = part_key(rows[i]);
          if (agg == 0) {
            long long cnt = 0;
            for (auto &q : rows)
              if (part_key(q) == pk)
                ++cnt;
            vals[i] = cnt;
          } else if (agg == 1 || agg == 2) {
            long long sum = 0;
            for (auto &q : rows) {
              if (part_key(q) != pk)
                continue;
              long long v = agg == 1 ? q.x : q.y;
              long long next = 0;
              if (!oracle_add_ll(sum, v, next))
                next = sum;
              sum = next;
            }
            vals[i] = sum;
          } else {
            bool first = true;
            long long best = agg == 3 ? std::numeric_limits<long long>::min()
                                      : std::numeric_limits<long long>::max();
            for (auto &q : rows) {
              if (part_key(q) != pk)
                continue;
              long long v = agg == 3 ? q.x : q.y;
              if (first) {
                best = v;
                first = false;
              } else {
                best = agg == 3 ? std::max(best, v) : std::min(best, v);
              }
            }
            vals[i] = best;
          }
        }
        long long threshold = 0;
        if (!vals.empty()) {
          long long base = vals[static_cast<size_t>(
              oracle_int(0, static_cast<int>(vals.size()) - 1))];
          if (!oracle_add_ll(base, oracle_int(-1, 1), threshold))
            threshold = base;
        }
        int op = oracle_int(0, 3);
        string cmp = op == 0 ? " >= " : (op == 1 ? " = " :
                       (op == 2 ? " > " : " <= "));
        vector<oracle_qrow> kept;
        for (size_t i = 0; i < rows.size(); ++i) {
          long long v = vals[i];
          bool ok = op == 0 ? v >= threshold
                    : op == 1 ? v == threshold
                    : op == 2 ? v > threshold
                               : v <= threshold;
          if (ok)
            kept.push_back(rows[i]);
        }
        cur = "select x, y, s, g, d from (select x, y, s, g, d, " +
              agg_sql + " over(" + part_sql + ") wv from (" + cur + ") " + a +
              ") w" + a + " where wv" + cmp + to_string(threshold);
        rows.swap(kept);
      } else {
        vector<string> order_cols = {"x", "y", "s", "g", "d"};
        vector<bool> order_desc;
        for (size_t i = 0; i < order_cols.size(); ++i)
          order_desc.push_back(oracle_chance(1, 2));
        string order_sql;
        for (size_t i = 0; i < order_cols.size(); ++i) {
          if (i)
            order_sql += ", ";
          order_sql += order_cols[i] + (order_desc[i] ? " desc" : " asc");
        }
        bool partition = oracle_chance(1, 2);
        int agg = oracle_int(0, 1);
        string agg_sql = agg == 0 ? "count(*)" : "sum(x)";
        auto col_cmp = [&](const oracle_qrow &q,
                           const oracle_qrow &r) -> int {
          for (size_t i = 0; i < order_cols.size(); ++i) {
            int c = 0;
            if (oracle_qrow_cmp_col(q, r, order_cols[i], c))
              return order_desc[i] ? -c : c;
          }
          return 0;
        };
        vector<vector<oracle_qrow>> groups;
        if (partition) {
          vector<long long> keys;
          for (auto &r : rows)
            if (std::find(keys.begin(), keys.end(), r.g) == keys.end())
              keys.push_back(r.g);
          for (long long key : keys) {
            vector<oracle_qrow> grp;
            for (auto &r : rows)
              if (r.g == key)
                grp.push_back(r);
            groups.push_back(grp);
          }
        } else {
          groups.push_back(rows);
        }
        vector<pair<oracle_qrow, long long>> scored;
        for (auto &grp : groups) {
          std::sort(grp.begin(), grp.end(),
                    [&](const oracle_qrow &q, const oracle_qrow &r) {
                      return col_cmp(q, r) < 0;
                    });
          long long running = 0;
          for (auto &r : grp) {
            if (agg == 0) {
              ++running;
            } else {
              long long next = 0;
              if (!oracle_add_ll(running, r.x, next))
                next = running;
              running = next;
            }
            scored.push_back({r, running});
          }
        }
        long long threshold = 0;
        if (!scored.empty()) {
          long long base = scored[static_cast<size_t>(oracle_int(
              0, static_cast<int>(scored.size()) - 1))].second;
          if (!oracle_add_ll(base, oracle_int(-1, 1), threshold))
            threshold = base;
        }
        int op = oracle_int(0, 2);
        string cmp = op == 0 ? " >= " : (op == 1 ? " = " : " <= ");
        vector<oracle_qrow> kept;
        for (auto &p : scored) {
          long long v = p.second;
          bool ok = op == 0 ? v >= threshold
                    : op == 1 ? v == threshold
                               : v <= threshold;
          if (ok)
            kept.push_back(p.first);
        }
        cur = "select x, y, s, g, d from (select x, y, s, g, d, " +
              agg_sql + " over(" + (partition ? "partition by g " : "") +
              "order by " + order_sql +
              " rows between unbounded preceding and current row) wv from (" +
              cur + ") " + a + ") w" + a + " where wv " + cmp +
              to_string(threshold);
        rows.swap(kept);
      }
      break;
    }
    case 13: {
      string a = "t" + token + to_string(++alias);
      string b = "l" + token + to_string(alias);
      vector<pair<long long, long long>> lookup;
      vector<long long> used_keys;
      int nl = oracle_int(1, 4);
      for (int tries = 0; static_cast<int>(lookup.size()) < nl && tries < 24;
           ++tries) {
        long long key;
        if (!rows.empty() && oracle_chance(2, 3))
          key = rows[static_cast<size_t>(
              oracle_int(0, static_cast<int>(rows.size()) - 1))].g;
        else
          key = oracle_int64_range(-1000, 1000);
        if (std::find(used_keys.begin(), used_keys.end(), key) !=
            used_keys.end())
          continue;
        used_keys.push_back(key);
        lookup.push_back({key, oracle_row_random_int()});
      }
      long long threshold = oracle_row_random_int();
      ostringstream lsql;
      for (size_t i = 0; i < lookup.size(); ++i) {
        if (i)
          lsql << " union all ";
        lsql << "select " << lookup[i].first << " g, " << lookup[i].second
             << " mult from dual";
      }
      auto qualifying = [&](const oracle_qrow &r) {
        for (auto &e : lookup)
          if (e.first == r.g && e.second >= threshold)
            return true;
        return false;
      };
      auto has_key = [&](const oracle_qrow &r) {
        for (auto &e : lookup)
          if (e.first == r.g)
            return true;
        return false;
      };
      int jmode = oracle_int(0, 3);
      vector<oracle_qrow> kept;
      for (auto &r : rows) {
        bool q = qualifying(r);
        bool h = has_key(r);
        bool ok = jmode == 0 ? q : (jmode == 1 ? !q :
                   (jmode == 2 ? q : !h));
        if (ok)
          kept.push_back(r);
      }
      string projection = a + ".x, " + a + ".y, " + a + ".s, " + a + ".g, " +
                          a + ".d";
      if (jmode == 0) {
        cur = "select " + projection + " from (" + cur + ") " + a +
              " join (" + lsql.str() + ") " + b + " on " + a + ".g = " + b +
              ".g and " + b + ".mult >= " + to_string(threshold);
      } else if (jmode == 1) {
        cur = "select " + projection + " from (" + cur + ") " + a +
              " left join (" + lsql.str() + ") " + b + " on " + a + ".g = " +
              b + ".g and " + b + ".mult >= " + to_string(threshold) +
              " where " + b + ".mult is null";
      } else if (jmode == 2) {
        cur = "select " + projection + " from (" + cur + ") " + a +
              " left join (" + lsql.str() + ") " + b + " on " + a + ".g = " +
              b + ".g where " + b + ".mult >= " + to_string(threshold);
      } else {
        cur = "select " + projection + " from (" + cur + ") " + a +
              " left join (" + lsql.str() + ") " + b + " on " + a + ".g = " +
              b + ".g where " + b + ".mult is null";
      }
      rows.swap(kept);
      break;
    }
    case 14: {
      string a = "t" + token + to_string(++alias);
      bool by_expr = oracle_chance(1, 2);
      string group_expr = by_expr ? "mod(x, 5)" : "g";
      auto group_key = [&](const oracle_qrow &r) -> long long {
        return by_expr ? r.x % 5 : r.g;
      };
      vector<long long> keys;
      for (auto &r : rows) {
        long long key = group_key(r);
        if (std::find(keys.begin(), keys.end(), key) == keys.end())
          keys.push_back(key);
      }
      struct oracle_group_out {
        long long key;
        long long cnt;
        long long sumy;
        string mins;
        string mind;
      };
      vector<oracle_group_out> groups;
      for (long long key : keys) {
        oracle_group_out g;
        g.key = key;
        g.cnt = 0;
        g.sumy = 0;
        bool first = true;
        for (auto &r : rows) {
          if (group_key(r) != key)
            continue;
          ++g.cnt;
          long long next = 0;
          if (!oracle_add_ll(g.sumy, r.y, next))
            next = g.sumy;
          g.sumy = next;
          if (first) {
            g.mins = r.s;
            g.mind = r.d;
            first = false;
          } else {
            g.mins = std::min(g.mins, r.s);
            g.mind = std::min(g.mind, r.d);
          }
        }
        groups.push_back(g);
      }
      int hv = oracle_int(0, 3);
      int need = oracle_int(1, 3);
      long long sum_threshold = 0;
      if (hv == 3 && !groups.empty()) {
        long long base = groups[static_cast<size_t>(
            oracle_int(0, static_cast<int>(groups.size()) - 1))].sumy;
        if (!oracle_add_ll(base, oracle_int(-2, 2), sum_threshold))
          sum_threshold = base;
      }
      string having_sql;
      if (hv == 1)
        having_sql = " having count(*) >= " + to_string(need);
      else if (hv == 2)
        having_sql = " having count(*) = " + to_string(need);
      else if (hv == 3)
        having_sql = " having sum(y) >= " + to_string(sum_threshold);
      vector<oracle_qrow> grouped;
      for (auto &g : groups) {
        bool pass = true;
        if (hv == 1)
          pass = g.cnt >= need;
        else if (hv == 2)
          pass = g.cnt == need;
        else if (hv == 3)
          pass = g.sumy >= sum_threshold;
        if (!pass)
          continue;
        oracle_qrow nr;
        nr.x = g.cnt;
        nr.y = g.sumy;
        nr.s = g.mins;
        nr.g = g.key;
        nr.d = g.mind;
        grouped.push_back(nr);
      }
      cur = "select count(*) x, coalesce(sum(y), 0) y, min(s) s, " +
            group_expr + " g, min(d) d from (" + cur + ") " + a +
            " group by " + group_expr + having_sql;
      rows.swap(grouped);
      break;
    }
    case 15: {
      static const char *all_cols[] = {"x", "y", "s", "g", "d"};
      int ncols = oracle_int(1, 3);
      vector<string> order_cols;
      vector<bool> order_desc;
      while (static_cast<int>(order_cols.size()) < ncols) {
        string c = all_cols[static_cast<size_t>(oracle_int(0, 4))];
        if (std::find(order_cols.begin(), order_cols.end(), c) ==
            order_cols.end()) {
          order_cols.push_back(c);
          order_desc.push_back(oracle_chance(1, 2));
        }
      }
      string order_sql;
      for (size_t i = 0; i < order_cols.size(); ++i) {
        if (i)
          order_sql += ", ";
        order_sql += order_cols[i] + (order_desc[i] ? " desc" : " asc");
      }
      auto cmp_order = [&](const oracle_qrow &q, const oracle_qrow &r) -> int {
        for (size_t i = 0; i < order_cols.size(); ++i) {
          int c = 0;
          if (oracle_qrow_cmp_col(q, r, order_cols[i], c))
            return order_desc[i] ? -c : c;
        }
        return 0;
      };
      auto cmp_full = [&](const oracle_qrow &q, const oracle_qrow &r) -> int {
        int c = cmp_order(q, r);
        if (c != 0)
          return c;
        if (oracle_qrow_less(q, r))
          return -1;
        if (oracle_qrow_less(r, q))
          return 1;
        return 0;
      };
      string a = "t" + token + to_string(++alias);
      int mode = oracle_int(0, 2);
      vector<oracle_qrow> kept;
      if (mode == 0) {
        int k = oracle_int(1, std::max(1, static_cast<int>(rows.size()) + 2));
        vector<oracle_qrow> sorted = rows;
        std::sort(sorted.begin(), sorted.end(),
                  [&](const oracle_qrow &a, const oracle_qrow &b) {
                    return cmp_full(a, b) < 0;
                  });
        if (k < static_cast<int>(sorted.size()))
          sorted.resize(static_cast<size_t>(k));
        kept = sorted;
        string inner = "select x, y, s, g, d from (" + cur + ") " + a +
                       " order by " + order_sql + ", x, y, s, g, d";
        cur = "select x, y, s, g, d from (" + inner + ") ro_" + a +
              " where rownum <= " + to_string(k);
      } else if (mode == 1) {
        int k = oracle_int(1, std::max(1, static_cast<int>(rows.size()) + 1));
        vector<oracle_qrow> sorted = rows;
        std::sort(sorted.begin(), sorted.end(),
                  [&](const oracle_qrow &a, const oracle_qrow &b) {
                    return cmp_full(a, b) < 0;
                  });
        if (k >= static_cast<int>(rows.size())) {
          kept = sorted;
        } else {
          const oracle_qrow &cut = sorted[static_cast<size_t>(k - 1)];
          for (auto &r : rows)
            if (cmp_order(r, cut) <= 0)
              kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a + " order by " +
              order_sql + " fetch first " + to_string(k) + " rows with ties";
      } else {
        vector<oracle_qrow> uniq = rows;
        std::sort(uniq.begin(), uniq.end(), oracle_qrow_less);
        uniq.erase(std::unique(uniq.begin(), uniq.end(), oracle_qrow_equal),
                   uniq.end());
        std::sort(uniq.begin(), uniq.end(),
                  [&](const oracle_qrow &a, const oracle_qrow &b) {
                    return cmp_full(a, b) < 0;
                  });
        int k = oracle_int(1, std::max(1, static_cast<int>(uniq.size()) + 2));
        if (k < static_cast<int>(uniq.size()))
          uniq.resize(static_cast<size_t>(k));
        kept = uniq;
        cur = "select distinct x, y, s, g, d from (" + cur + ") " + a +
              " order by " + order_sql + " fetch first " + to_string(k) +
              " rows only";
      }
      rows.swap(kept);
      break;
    }
    case 16: {
      string a = "t" + token + to_string(++alias);
      string sb = "sb" + token + to_string(alias);
      int mode = oracle_int(0, 2);
      vector<oracle_qrow> kept;
      if (mode == 0) {
        int k = oracle_int(1, std::max(1, static_cast<int>(rows.size()) + 1));
        for (auto &r : rows) {
          int cnt = 0;
          for (auto &q : rows)
            if (q.g == r.g)
              ++cnt;
          if (cnt >= k)
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where (select count(*) from (" + cur + ") " + sb + " where " +
              sb + ".g = " + a + ".g) >= " + to_string(k);
      } else if (mode == 1) {
        for (auto &r : rows) {
          bool found = false;
          for (auto &q : rows)
            if (q.g == r.g && q.x > r.x) {
              found = true;
              break;
            }
          if (found)
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where exists (select 1 from (" + cur + ") " + sb + " where " +
              sb + ".g = " + a + ".g and " + sb + ".x > " + a + ".x)";
      } else {
        for (auto &r : rows) {
          bool found = false;
          for (auto &q : rows)
            if (q.g == r.g && q.y < r.y) {
              found = true;
              break;
            }
          if (!found)
            kept.push_back(r);
        }
        cur = "select x, y, s, g, d from (" + cur + ") " + a +
              " where not exists (select 1 from (" + cur + ") " + sb +
              " where " + sb + ".g = " + a + ".g and " + sb + ".y < " + a +
              ".y)";
      }
      rows.swap(kept);
      break;
    }
    }
  }

  long long sumx = 0, sumy = 0, sumg = 0;
  for (auto &r : rows) {
    long long tmp;
    if (oracle_add_ll(sumx, r.x, tmp))
      sumx = tmp;
    if (oracle_add_ll(sumy, r.y, tmp))
      sumy = tmp;
    if (oracle_add_ll(sumg, r.g, tmp))
      sumg = tmp;
  }
  vector<string> conds;
  auto from_p = [&](const string &expr) {
    return "(select " + expr + " from " + pname + ")";
  };
  conds.push_back(from_p("count(*)") + " = " + to_string(rows.size()));
  conds.push_back(from_p("coalesce(sum(x), 0)") + " = " + to_string(sumx));
  conds.push_back(from_p("coalesce(sum(y), 0)") + " = " + to_string(sumy));
  conds.push_back(from_p("coalesce(sum(g), 0)") + " = " + to_string(sumg));
  if (rows.empty()) {
    conds.push_back(from_p("min(x)") + " is null");
    conds.push_back(from_p("max(s)") + " is null");
    conds.push_back(from_p("max(d)") + " is null");
  } else {
    long long minx = rows[0].x, maxx = rows[0].x;
    long long miny = rows[0].y, maxy = rows[0].y;
    long long minxy = rows[0].x + rows[0].y;
    string min_s = rows[0].s, max_s = rows[0].s;
    string min_d = rows[0].d, max_d = rows[0].d;
    std::set<long long> gs;
    for (auto &r : rows) {
      minx = std::min(minx, r.x);
      maxx = std::max(maxx, r.x);
      miny = std::min(miny, r.y);
      maxy = std::max(maxy, r.y);
      minxy = std::min(minxy, r.x + r.y);
      min_s = std::min(min_s, r.s);
      max_s = std::max(max_s, r.s);
      min_d = std::min(min_d, r.d);
      max_d = std::max(max_d, r.d);
      gs.insert(r.g);
    }
    conds.push_back(from_p("min(x)") + " = " + to_string(minx));
    conds.push_back(from_p("max(x)") + " = " + to_string(maxx));
    conds.push_back(from_p("min(y)") + " = " + to_string(miny));
    conds.push_back(from_p("max(y)") + " = " + to_string(maxy));
    conds.push_back(from_p("min(x + y)") + " = " + to_string(minxy));
    conds.push_back(from_p("min(s)") + " = " + oracle_sql_string(min_s));
    conds.push_back(from_p("max(s)") + " = " + oracle_sql_string(max_s));
    conds.push_back(from_p("to_char(min(d), 'YYYY-MM-DD')") + " = '" +
                    min_d + "'");
    conds.push_back(from_p("to_char(max(d), 'YYYY-MM-DD')") + " = '" +
                    max_d + "'");
    conds.push_back(from_p("count(distinct g)") + " = " +
                    to_string(gs.size()));
    size_t total_bytes = 0;
    for (auto &r : rows)
      total_bytes += r.s.size();
    if (rows.size() <= 20 && total_bytes <= 2500) {
      vector<oracle_qrow> sorted = rows;
      std::sort(sorted.begin(), sorted.end(),
                [](const oracle_qrow &a, const oracle_qrow &b) {
                  return std::tie(a.s, a.x, a.y, a.g, a.d) <
                         std::tie(b.s, b.x, b.y, b.g, b.d);
                });
      string joined;
      for (size_t i = 0; i < sorted.size(); ++i) {
        if (i)
          joined += ",";
        joined += sorted[i].s;
      }
      conds.push_back(from_p(
          "listagg(s, ',') within group(order by s, x, y, g, d)") + " = " +
          oracle_sql_string(joined));
    }
    for (int i = 0; i < oracle_int(1, 3); ++i) {
      oracle_row_scalar ex =
          oracle_random_row_scalar(oracle_int(1, 3), rows);
      if (!ex.valid)
        continue;
      long long sum = 0, mx = 0, mn = 0;
      bool first = true;
      bool all_ok = true;
      for (auto &r : rows) {
        long long v = ex.eval(r);
        if (!oracle_add_ll(sum, v, sum)) {
          all_ok = false;
          break;
        }
        if (first) {
          mx = mn = v;
          first = false;
        } else {
          mx = std::max(mx, v);
          mn = std::min(mn, v);
        }
      }
      if (!all_ok)
        continue;
      conds.push_back(from_p("coalesce(sum(" + ex.sql + "), 0)") + " = " +
                      to_string(sum));
      conds.push_back(from_p("min(" + ex.sql + ")") + " = " + to_string(mn));
      conds.push_back(from_p("max(" + ex.sql + ")") + " = " + to_string(mx));
    }
    string needle = oracle_random_text(false, false);
    if (needle.empty())
      needle = "a";
    needle = needle.substr(0, oracle_int(1, std::min<size_t>(2, needle.size())));
    long long contains = 0;
    for (auto &r : rows)
      if (r.s.find(needle) != string::npos)
        ++contains;
    conds.push_back(from_p("count(case when instr(s, " +
                           oracle_sql_string(needle) + ") > 0 then 1 end)") +
                    " = " + to_string(contains));
  }
  string check = oracle_check_query(conds);
  if (oracle_chance(1, 3))
    check = "select * from (" + check + ") chk_" + token;
  prefix += pname + " as (" + cur + ") ";
  return prefix + check;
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

string oracle_builtin_matrix_condition()
{
  switch (oracle_int(0, 6)) {
  case 0:
    return oracle_pick({
        oracle_check_equal("ascii('A')", "65"),
        oracle_check_string("asciistr('abc')", "abc"),
        oracle_check_string("asciistr('中')", "\\4E2D"),
        oracle_check_string("initcap('hello world')", "Hello World"),
        oracle_check_string("lower('ABC')", "abc"),
        oracle_check_string("upper('abc')", "ABC"),
        oracle_check_string("lower('ÄBC')", "äbc"),
        oracle_check_string("upper('äbc')", "ÄBC"),
        oracle_check_equal("ascii('中')", "14989485")});
  case 1:
    return oracle_pick({
        oracle_check_equal("length('abc')", "3"),
        oracle_check_equal("lengthb('abc')", "3"),
        oracle_check_equal("lengthb('中文')", "6"),
        oracle_check_equal("lengthc('abc')", "3"),
        oracle_check_string("lpad('a', 5, 'x')", "xxxxa"),
        oracle_check_string("rpad('a', 5, 'x')", "axxxx"),
        oracle_check_string("lpad('中', 3, '文')", "文文中"),
        oracle_check_string("rpad('中', 3, '文')", "中文文"),
        oracle_check_equal("vsize('中文')", "6")});
  case 2:
    return oracle_pick({
        oracle_check_string("ltrim('  x')", "x"),
        oracle_check_string("rtrim('x  ')", "x"),
        oracle_check_string("trim('  x  ')", "x"),
        oracle_check_string("replace('abc', 'b', 'X')", "aXc"),
        oracle_check_string("translate('abc', 'ab', 'XY')", "XYc"),
        oracle_check_string("replace('abc', 'b', null)", "ac"),
        oracle_check_is_null("translate('abc', '', 'x')")});
  case 3:
    return oracle_pick({
        oracle_check_string("compose('a')", "a"),
        oracle_check_string("decompose('abc')", "abc"),
        oracle_check_string("to_single_byte('abc')", "abc"),
        oracle_check_string("to_multi_byte('abc')", "ａｂｃ"),
        oracle_check_string("to_single_byte('ＡＢＣ')", "ABC"),
        oracle_check_string("to_multi_byte('ABC')", "ＡＢＣ")});
  case 4:
    return oracle_pick({
        oracle_check_equal("bitand(6, 3)", "2"),
        oracle_check_equal("bitand(-1, 3)", "3"),
        oracle_check_equal("nanvl(1, 2)", "1"),
        oracle_check_equal("round(1.234, 2)", "1.23"),
        oracle_check_equal("round(-1.5)", "-2"),
        oracle_check_equal("sign(-3)", "-1"),
        oracle_check_equal("power(2, 3)", "8"),
        oracle_check_string("to_char(exp(1))",
                            "2.71828182845904523536028747135266249776"),
        oracle_check_string("to_char(ln(2))",
                            ".693147180559945309417232121458176568078"),
        oracle_check_equal("log(10, 100)", "2"),
        oracle_check_equal("sqrt(4)", "2"),
        oracle_check_string("to_char(sqrt(2))",
                            "1.41421356237309504880168872420969807857"),
        oracle_check_equal("mod(7, 2)", "1"),
        oracle_check_equal("mod(-5, 3)", "-2"),
        oracle_check_equal("floor(1.2)", "1"),
        oracle_check_equal("ceil(1.2)", "2"),
        oracle_check_equal("greatest(1, 2)", "2"),
        oracle_check_equal("least(1, 2)", "1"),
        oracle_check_equal("remainder(7, 3)", "1"),
        oracle_check_equal("remainder(5, 3)", "-1"),
        oracle_check_string("soundex('Smith')", "S530"),
        oracle_check_equal("to_number('$1,234.50', '$9,999.99')", "1234.5"),
        oracle_check_string("to_char(1234.5, 'TM9')", "1234.5"),
        oracle_check_string("to_char(123, 'XXXX')", "   7B")});
  case 5:
    return oracle_pick({
        "user is not null",
        "uid is not null",
        "current_date is not null",
        "current_timestamp is not null",
        "localtimestamp is not null",
        "systimestamp is not null",
        "sessiontimezone is not null",
        "dbtimezone is not null",
        "sys_context('userenv', 'current_schema') is not null"});
  default:
    return oracle_pick({
        oracle_check_equal("length(to_clob('abc'))", "3"),
        oracle_check_equal("length(to_blob('abc'))", "3"),
        oracle_check_equal("length(to_blob('616263'))", "6"),
        oracle_check_string("to_char(to_clob('abc'))", "abc")});
  }
}

struct oracle_builtin_function_matrix_stmt : prod {
  string text;
  oracle_builtin_function_matrix_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<string> conditions;
    int n = oracle_int(1, 3);
    for (int i = 0; i < n; ++i)
      conditions.push_back(oracle_builtin_matrix_condition());
    text = oracle_check_query_varied(conditions);
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_datatype_declarations_stmt : prod {
  string text;
  oracle_datatype_declarations_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    // Keep each datatype family in its own random scenario.  Previously one
    // bundled block included every Oracle datatype, so an unsupported type
    // (for example ROWID/UROWID) prevented all other datatype paths from ever
    // executing or producing coverage evidence.
    switch (oracle_int(0, 8)) {
    case 0: {
      long long k = oracle_int64_range(-999999999LL, 999999999LL);
      out << "declare a number; b number(10,2); c binary_float; "
          << "d binary_double; y integer; exc exception; begin a := " << k
          << "; b := 2.5; c := 1.5; d := 2.5; y := " << k
          << "; if a <> " << k << " or b <> 2.5 or c <> 1.5 or d <> 2.5 "
          << "or y <> " << k << " then raise exc; end if; end;";
      break;
    }
    case 1: {
      string d = oracle_date_literal_safe();
      string ts = oracle_timestamp_literal_safe();
      out << "declare e date; f timestamp; g timestamp with time zone; "
          << "h timestamp with local time zone; "
          << "i interval year to month; j interval day to second; "
          << "exc exception; begin e := date '" << d << "'; f := timestamp '"
          << ts << "'; g := timestamp '" << ts << " +00:00'; h := timestamp '"
          << ts << "'; i := interval '2-3' year to month; "
          << "j := interval '2 03:04:05' day to second; if e <> date '" << d
          << "' or f <> timestamp '" << ts
          << "' or i <> interval '2-3' year to month "
          << "or j <> interval '2 03:04:05' day to second "
          << "or g is null or h is null then raise exc; end if; end;";
      break;
    }
    case 2: {
      string tok = oracle_ascii_token();
      if (tok.empty())
        tok = "ab";
      if (tok.size() > 4)
        tok.resize(4);
      string lit = oracle_sql_string(tok);
      out << "declare k char(5); l varchar2(10); m nchar(5); "
          << "u varchar2(10); exc exception; begin k := "
          << lit << "; l := " << lit << "; m := " << lit
          << "; u := '中文'; if trim(k) <> " << lit << " or l <> " << lit
          << " or trim(m) <> " << lit
          << " or u <> '中文' then raise exc; end if; end;";
      break;
    }
    case 3: {
      string tok = oracle_ascii_token();
      if (tok.empty())
        tok = "abc";
      if (tok.size() > 8)
        tok.resize(8);
      string lit = oracle_sql_string(tok);
      out << "declare o raw(4); p long raw; q clob; r blob; exc exception; "
          << "begin o := hextoraw('ABCD'); p := hextoraw('AB'); q := to_clob("
          << lit << "); r := to_blob(" << lit << "); if rawtohex(o) <> 'ABCD' "
          << "or p is null or q is null or r is null or length(q) <> "
          << tok.size() << " or length(r) <> " << tok.size()
          << " then raise exc; end if; end;";
      break;
    }
    case 4:
      out << "declare u xmltype; exc exception; begin "
          << "u := xmltype('<root><n>1</n></root>'); "
          << "if u is null then raise exc; end if; end;";
      break;
    case 5:
      out << "declare b boolean := true; c boolean; exc exception; begin "
          << "c := (1 = 1); if not b or not c then raise exc; end if; "
          << "c := false; if c then raise exc; end if; end;";
      break;
    case 6:
      out << "declare r rowid; u urowid; exc exception; begin "
          << "if r is not null or u is not null then raise exc; end if; end;";
      break;
    case 7: {
      long long pv = oracle_int64_range(-1000000LL, 1000000LL);
      long long qv = oracle_int64_range(0LL, 1000000LL);
      out << "declare p pls_integer; q simple_integer; exc exception; begin "
          << "p := " << pv << "; q := " << qv << "; if p <> " << pv
          << " or q <> " << qv << " then raise exc; end if; end;";
      break;
    }
    default: {
      string tok = oracle_ascii_token();
      if (tok.empty())
        tok = "ab";
      if (tok.size() > 4)
        tok.resize(4);
      string lit = oracle_sql_string(tok);
      out << "declare n nvarchar2(10); exc exception; begin n := " << lit
          << "; if n <> " << lit << " then raise exc; end if; end;";
      break;
    }
    }
    text = out.str() + " select 1 from dual";
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

// ---------------------------------------------------------------------------
// Built-in catalog target production
//
// Every targetable entry from schema::builtin gets a production that calls it
// with type-generated arguments and an executable result assertion.  The
// catalog entry id is exposed through coverage_target_ids() so coverage is
// based on real execution evidence, not on scanning SQL tokens.
// ---------------------------------------------------------------------------

string oracle_bc_lower(string s)
{
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

string oracle_bc_word(int min_len = 1, int max_len = 24)
{
  static const char alphabet[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  int len = oracle_int(min_len, max_len);
  string out;
  for (int i = 0; i < len; ++i)
    out += alphabet[oracle_int(0, static_cast<int>(sizeof(alphabet)) - 2)];
  return out;
}

string oracle_bc_lower_word(int min_len = 1, int max_len = 24)
{
  string out = oracle_bc_word(min_len, max_len);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

string oracle_bc_upper_name(const char *prefix)
{
  string out = prefix;
  out += "_";
  out += to_string(oracle_int(1, 999999999));
  out += "_";
  out += to_string(oracle_int(1, 999999));
  return out;
}

static bool oracle_bc_typical_inputs = false;

string oracle_bc_ts_tz_literal()
{
  int year = oracle_int(2020, 2030);
  int mon = oracle_int(1, 12);
  int day = oracle_int(1, 28);
  int hour = oracle_int(0, 23);
  int minute = oracle_int(0, 59);
  int second = oracle_int(0, 59);
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "to_timestamp_tz('%04d-%02d-%02d %02d:%02d:%02d +00:00', "
                "'YYYY-MM-DD HH24:MI:SS TZH:TZM')",
                year, mon, day, hour, minute, second);
  return buf;
}

string oracle_bc_plain_ts_literal()
{
  int year = oracle_int(2020, 2030);
  int mon = oracle_int(1, 12);
  int day = oracle_int(1, 28);
  int hour = oracle_int(0, 23);
  int minute = oracle_int(0, 59);
  int second = oracle_int(0, 59);
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "timestamp '%04d-%02d-%02d %02d:%02d:%02d'",
                year, mon, day, hour, minute, second);
  return buf;
}

string oracle_bc_sql_type(const string &canon_raw)
{
  string canon = oracle_bc_lower(canon_raw);
  if (canon == "utl_file.file_type")
    return "";
  if (canon.size() > 2 && canon.compare(canon.size() - 2, 2, "[]") == 0)
    return oracle_bc_sql_type(canon.substr(0, canon.size() - 2)) + "[]";
  if (!canon.empty() && canon[0] == '_') {
    string elem = canon.substr(1);
    if (elem == "char")
      return "\"char\"[]";
    return oracle_bc_sql_type(elem) + "[]";
  }
  if (canon == "interval")
    return "pg_catalog.interval";
  if (canon == "char")
    return "\"char\"";
  return canon;
}

string oracle_bc_cast_arg(const string &type, const string &expr)
{
  string canon = oracle_bc_lower(type);
  // IvorySQL Oracle mode folds quoted \"char\" to Oracle CHAR and cannot
  // name the internal PostgreSQL char type (OID 18) in CAST.  An untyped
  // string/null literal resolves to the unique internal-char overload.
  if (canon == "_char" || canon == "char")
    return expr;
  string sqltype = oracle_bc_sql_type(type);
  if (sqltype.empty())
    return expr;
  return "cast(" + expr + " as " + sqltype + ")";
}

string oracle_bc_literal(const string &canon_raw)
{
  string canon = oracle_bc_lower(canon_raw);
  if (canon.empty())
    return "null";
  bool typical = oracle_bc_typical_inputs;
  if (canon == "xid" || canon == "xid8" || canon == "cid")
    return oracle_sql_string(to_string(oracle_int(1, 1000)));
  if (canon == "\"char\"" || canon == "char")
    return oracle_sql_string(string(1,
        static_cast<char>('A' + oracle_int(0, 3))));
  if (canon == "int2" || canon == "int4" || canon == "int8" ||
      canon == "oid" || canon == "oid8") {
    if (typical)
      return to_string(oracle_int(1, 100));
    if (canon == "int2")
      return oracle_random_signed_int_for_type(16);
    if (canon == "int4")
      return oracle_random_signed_int_for_type(32);
    if (canon == "int8")
      return oracle_random_signed_int_for_type(64);
    return to_string(oracle_int(0, 1000000));
  }
  if (canon == "number") {
    if (typical)
      return to_string(oracle_int(1, 10000)) + "." +
             to_string(oracle_int(0, 99));
    return oracle_number_literal();
  }
  if (canon == "float4" || canon == "float8" || canon == "binary_float" ||
      canon == "binary_double") {
    if (typical) {
      int v = oracle_int(101, 10000);
      return to_string(v / 100.0);
    }
    return oracle_random_float_literal(canon == "float4" ||
                                        canon == "binary_float");
  }
  if (canon == "numeric") {
    if (typical)
      return to_string(oracle_int(1, 10000)) + "." +
             to_string(oracle_int(0, 99));
    return oracle_number_literal();
  }
  if (canon == "bool")
    return oracle_chance(1, 2) ? "true" : "false";
  if (canon == "text" || canon == "varchar" || canon == "varchar2" ||
      canon == "bpchar" || canon == "name" || canon == "oravarcharbyte" ||
      canon == "oravarcharchar" || canon == "oracharchar" ||
      canon == "oracharbyte")
    return oracle_sql_string(oracle_bc_word(1, 24));
  if (canon == "xml" || canon == "xmltype")
    return oracle_sql_string("<a>1</a>");
  if (canon == "json" || canon == "jsonb")
    return oracle_sql_string("{\"a\":1}");
  if (canon == "jsonpath")
    return oracle_sql_string("$.a == 1");
  if (canon == "tsvector")
    return oracle_sql_string("a:1");
  if (canon == "tsquery")
    return oracle_sql_string("a");
  if (canon == "uuid")
    return oracle_sql_string("11111111-1111-1111-1111-111111111111");
  if (canon == "inet")
    return oracle_sql_string("10.0.0.1");
  if (canon == "cidr")
    return oracle_sql_string("10.0.0.0/24");
  if (canon == "macaddr")
    return oracle_sql_string("08:00:2b:01:02:03");
  if (canon == "macaddr8")
    return oracle_sql_string("08:00:2b:ff:fe:01:02:03");
  if (canon == "money")
    return to_string(oracle_int(1, 99999)) + "." +
           to_string(oracle_int(0, 99));
  if (canon == "bit" || canon == "varbit") {
    string bits;
    int nb = oracle_int(1, 8);
    for (int i = 0; i < nb; ++i)
      bits += static_cast<char>('0' + oracle_int(0, 1));
    return "B'" + bits + "'";
  }
  if (canon == "date" || canon == "oradate")
    return "date '" + oracle_date_literal_safe() + "'";
  if (canon == "timestamp" || canon == "oratimestamp")
    return oracle_bc_plain_ts_literal();
  if (canon == "timestamptz" || canon == "oratimestamptz" ||
      canon == "oratimestampltz")
    return oracle_bc_ts_tz_literal();
  if (canon == "raw")
    return "hextoraw('" + oracle_random_hex(
        static_cast<size_t>(oracle_int(0, 24))) + "')";
  if (canon == "bytea" || canon == "blob")
    return "utl_raw.cast_to_raw(" + oracle_sql_string(oracle_bc_word(1, 24)) + ")";
  if (canon == "time" || canon == "timetz")
    return "'" + to_string(oracle_int(0, 23)) + ":" +
           to_string(oracle_int(0, 59)) + ":" +
           to_string(oracle_int(0, 59)) + "'";
  if (canon == "interval") {
    int days = typical ? oracle_int(1, 9) : oracle_int(-99, 99);
    if (days == 0)
      days = 1;
    return oracle_sql_string(
        to_string(days) + " days " + to_string(oracle_int(0, 23)) + ":" +
        to_string(oracle_int(0, 59)) + ":" +
        to_string(oracle_int(0, 59)));
  }
  return "null";
}

string oracle_bc_plsql_type(const string &canon_raw)
{
  string canon = oracle_bc_lower(canon_raw);
  if (canon == "text")
    return "text";
  if (canon == "varchar")
    return "varchar2(4000)";
  if (canon == "int2")
    return "smallint";
  if (canon == "int4")
    return "integer";
  if (canon == "int8")
    return "bigint";
  if (canon == "float4")
    return "real";
  if (canon == "float8")
    return "double precision";
  if (canon == "numeric")
    return "number";
  if (canon == "bool")
    return "boolean";
  if (canon == "date")
    return "date";
  if (canon == "timestamp")
    return "timestamp";
  if (canon == "timestamptz")
    return "timestamp with time zone";
  if (canon == "raw")
    return "raw(2000)";
  if (canon == "bytea" || canon == "blob")
    return "bytea";
  if (canon == "text[]")
    return "text[]";
  if (canon == "varchar[]")
    return "varchar2[]";
  if (canon == "int4[]")
    return "integer[]";
  if (canon == "numeric[]")
    return "number[]";
  if (canon == "bool[]")
    return "boolean[]";
  if (canon == "utl_file.file_type")
    return "utl_file.file_type";
  return canon;
}

string oracle_bc_join(const vector<string> &items, const string &sep)
{
  string out;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i)
      out += sep;
    out += items[i];
  }
  return out;
}

string oracle_bc_select_bool(const string &condition)
{
  return "select case when (" + condition + ") then 1 else 0 end from dual";
}

string oracle_bc_block(const string &decls, const string &body)
{
  ostringstream out;
  out << "declare exc exception; ";
  if (!decls.empty())
    out << decls << " ";
  out << "begin ";
  out << body << " ";
  out << "end; select 1 from dual";
  return out.str();
}

struct oracle_bc_call_plan {
  vector<string> decls;
  vector<string> inits;
  vector<string> call_args;
  vector<pair<string, string>> out_vars;
  bool has_out = false;
};

oracle_bc_call_plan oracle_bc_prepare_args(scope *s, const builtin_catalog::target &t)
{
  (void)s;
  oracle_bc_call_plan plan;
  for (size_t i = 0; i < t.params.size(); ++i) {
    const auto &p = t.params[i];
    string var = "v" + to_string(i);
    string ptype = oracle_bc_plsql_type(p.type_name);
    string dir = oracle_bc_lower(p.direction);
    string lit = oracle_bc_cast_arg(p.type_name,
                                    oracle_bc_literal(p.type_name));
    if (dir == "out") {
      plan.decls.push_back(var + " " + ptype + ";");
      plan.call_args.push_back(var);
      plan.out_vars.push_back({var, p.type_name});
      plan.has_out = true;
    } else if (dir == "inout") {
      plan.decls.push_back(var + " " + ptype + ";");
      plan.inits.push_back(var + " := " + lit + ";");
      plan.call_args.push_back(var);
      plan.out_vars.push_back({var, p.type_name});
      plan.has_out = true;
    } else {
      plan.call_args.push_back(lit);
    }
  }
  return plan;
}

string oracle_bc_pkg_call(const builtin_catalog::target &t,
                          const vector<string> &args)
{
  return t.package + "." + t.name + "(" + oracle_bc_join(args, ", ") + ")";
}

string oracle_bc_pkg_call0(const string &package, const string &member,
                           const vector<string> &args)
{
  return package + "." + member + "(" + oracle_bc_join(args, ", ") + ")";
}

bool oracle_bc_type_is_integer(const string &type)
{
  string c = oracle_bc_lower(type);
  return c == "int2" || c == "int4" || c == "int8" || c == "oid" ||
         c == "oid8" || c == "cid" || c == "xid" || c == "xid8";
}

bool oracle_bc_type_is_string(const string &type)
{
  string c = oracle_bc_lower(type);
  return c == "text" || c == "varchar" || c == "varchar2" ||
         c == "bpchar" || c == "name" || c == "oravarcharbyte" ||
         c == "oravarcharchar" || c == "oracharchar" ||
         c == "oracharbyte";
}

string oracle_bc_time_literal(int hour, int minute, int second)
{
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hour, minute, second);
  return "'" + string(buf) + "'";
}

bool oracle_bc_typical_arg(const builtin_catalog::target &t, size_t idx,
                           string &expr)
{
  const string &fn = t.name;
  string ty = oracle_bc_lower(t.params[idx].type_name);
  auto flag = [&]() {
    static const char *flags[] = {"[]", "[)", "(]", "()"};
    return oracle_sql_string(flags[oracle_int(0, 3)]);
  };
  bool temporal0 = !t.params.empty() &&
      (oracle_bc_lower(t.params[0].type_name) == "timestamp" ||
       oracle_bc_lower(t.params[0].type_name) == "timestamptz" ||
       oracle_bc_lower(t.params[0].type_name) == "date" ||
       oracle_bc_lower(t.params[0].type_name) == "oratimestamp" ||
       oracle_bc_lower(t.params[0].type_name) == "oratimestamptz" ||
       oracle_bc_lower(t.params[0].type_name) == "oratimestampltz" ||
       oracle_bc_lower(t.params[0].type_name) == "oradate");
  if (ty == "jsonb") {
    if (fn == "bool" || fn == "int2" || fn == "int4" || fn == "int8" ||
        fn == "float4" || fn == "float8" || fn == "numeric") {
      expr = oracle_sql_string(fn == "bool" ? "true" : "1");
      return true;
    }
    return false;
  }
  if ((fn == "varchar" || fn == "bpchar") && t.params.size() >= 3) {
    if (idx == 0)
      expr = oracle_sql_string("abc");
    else if (idx == 1 && oracle_bc_type_is_integer(ty))
      expr = "10";
    else if (idx == 2 && ty == "bool")
      expr = "false";
    else
      return false;
    return true;
  }
  if ((fn == "oravarcharchar" || fn == "oravarcharbyte" ||
       fn == "oracharchar" || fn == "oracharbyte") &&
      t.params.size() >= 2) {
    if (idx == 0)
      expr = oracle_sql_string("abc");
    else if (idx == 1 && oracle_bc_type_is_integer(ty))
      expr = "10";
    else if (idx == 2 && ty == "bool")
      expr = "false";
    else
      return false;
    return true;
  }
  if (fn == "orachar_to_long_with_typmod" ||
      fn == "orabytea_to_raw_with_typmod") {
    if (idx == 0)
      expr = fn == "orabytea_to_raw_with_typmod"
          ? "utl_raw.cast_to_raw('ab')"
          : oracle_sql_string("abc");
    else if (idx == 1 && oracle_bc_type_is_integer(ty))
      expr = "30";
    else if (idx == 2 && ty == "bool")
      expr = "false";
    else
      return false;
    return true;
  }
  if (fn == "setweight" && idx == 1 && ty == "\"char\"") {
    expr = oracle_sql_string("A");
    return true;
  }
  if (fn == "ts_filter" && idx == 1 && ty == "_char")
    return false;
  if (fn == "ts_rewrite" && idx == 1 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string(
        "select 'a'::tsquery, 'b'::tsquery");
    return true;
  }
  if ((fn == "similar_escape" || fn == "similar_to_escape") &&
      idx == 1 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("#");
    return true;
  }
  if (fn == "substring" && t.params.size() >= 3 && idx == 2 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("#");
    return true;
  }
  if (fn.find("regexp_") == 0 && oracle_bc_type_is_string(ty) && idx >= 2) {
    expr = oracle_sql_string("i");
    return true;
  }
  if (fn == "regexp_instr" && oracle_bc_type_is_integer(ty)) {
    if (idx == 4)
      expr = "0";
    else if (idx == 6)
      expr = "1";
    else
      return false;
    return true;
  }
  if (fn == "regexp_substr" && idx == 5 && oracle_bc_type_is_integer(ty)) {
    expr = "1";
    return true;
  }
  if (fn == "set_masklen" && idx == 1 && oracle_bc_type_is_integer(ty)) {
    expr = "24";
    return true;
  }
  if ((fn == "numeric" || fn == "number") && idx == 1 &&
      oracle_bc_type_is_integer(ty)) {
    // The second argument is a raw numeric typmod (-1 or encoded
    // precision/scale); 0 means no typmod coercion.
    expr = "0";
    return true;
  }
  if ((fn == "timestamp" || fn == "timestamptz") && idx == 1 &&
      oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(0, 6));
    return true;
  }
  if (fn == "interval" && idx == 1 && oracle_bc_type_is_integer(ty)) {
    expr = "-1";
    return true;
  }
  if (fn == "number_power") {
    expr = idx == 0 ? to_string(oracle_int(1, 9))
                    : to_string(oracle_int(1, 3));
    return true;
  }
  if ((fn == "is_normalized" || fn == "normalize") &&
      idx == 1 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("NFC");
    return true;
  }
  if (fn == "decompose" && idx == 1 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("canonical");
    return true;
  }
  if (fn == "tz_offset" && idx == 0 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("UTC");
    return true;
  }
  if ((fn == "convert" || fn == "length") &&
      idx >= 1 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("UTF8");
    return true;
  }
  if ((fn == "convert_from" || fn == "convert_to") && idx == 1 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("UTF8");
    return true;
  }
  if ((fn == "date_add" || fn == "date_subtract") && idx == 2 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("UTC");
    return true;
  }
  if (fn == "pg_size_bytes" && idx == 0 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("1 kB");
    return true;
  }
  if (fn == "pg_stat_have_stats" && idx == 0 &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("relation");
    return true;
  }
  if ((fn == "query_to_xml" || fn == "query_to_xmlschema" ||
       fn == "query_to_xml_and_xmlschema") &&
      idx == 0 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("select 1");
    return true;
  }
  if (fn == "hextoraw" && idx == 0 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string(oracle_random_hex(4));
    return true;
  }
  if ((fn == "bitand" || fn == "bitor" || fn == "bitxor") &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string(to_string(oracle_int(1, 1000)));
    return true;
  }
  if (t.schema == "sys" && (fn == "round" || fn == "text_text") &&
      oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string(to_string(oracle_int(1, 1000)));
    return true;
  }
  if (fn == "pg_collation_actual_version" && idx == 0) {
    expr = "(select oid::int4 from pg_collation "
           "where collname = 'default' limit 1)";
    return true;
  }
  if (fn == "pg_visible_in_snapshot" && ty == "pg_snapshot") {
    expr = "pg_current_snapshot()";
    return true;
  }
  if ((fn == "xmlexists" || fn == "xpath_exists" || fn == "xpath") &&
      idx == 0 && oracle_bc_type_is_string(ty)) {
    expr = oracle_sql_string("/a");
    return true;
  }
  if (t.schema == "sys" &&
      (fn == "appendchildxml" || fn == "deletexml" || fn == "existsnode" ||
       fn == "extractvalue" || fn == "insertchildxml" ||
       fn == "insertchildxmlafter" || fn == "insertchildxmlbefore" ||
       fn == "insertxmlafter" || fn == "insertxmlbefore")) {
    bool child_name_fn = (fn == "insertchildxml" ||
                          fn == "insertchildxmlafter" ||
                          fn == "insertchildxmlbefore");
    bool insert_xml = (fn == "insertxmlbefore" || fn == "insertxmlafter");
    if (idx == 0 && ty == "xmltype") {
      expr = oracle_sql_string(insert_xml ? "<a><b>1</b></a>" : "<a>1</a>");
      return true;
    }
    if (child_name_fn) {
      if (idx == 1 && oracle_bc_type_is_string(ty)) {
        expr = oracle_sql_string("/a");
        return true;
      }
      if (idx == 2 && oracle_bc_type_is_string(ty)) {
        expr = oracle_sql_string("b");
        return true;
      }
      if (idx == 3 && ty == "xmltype") {
        expr = oracle_sql_string("<b>2</b>");
        return true;
      }
      if (idx == 4 && oracle_bc_type_is_string(ty)) {
        expr = oracle_sql_string("");
        return true;
      }
    } else {
      if (idx == 1 && oracle_bc_type_is_string(ty)) {
        expr = oracle_sql_string(insert_xml
            ? "/a/b"
            : (fn == "extractvalue" ? "/a/text()" : "/a"));
        return true;
      }
      if (idx >= 2 && ty == "xmltype") {
        expr = oracle_sql_string("<b>2</b>");
        return true;
      }
      if (idx >= 2 && oracle_bc_type_is_string(ty)) {
        expr = oracle_sql_string("");
        return true;
      }
    }
    return false;
  }
  if (fn == "make_date" && t.params.size() == 3) {
    if (idx == 0)
      expr = to_string(oracle_int(2020, 2030));
    else if (idx == 1)
      expr = to_string(oracle_int(1, 12));
    else
      expr = to_string(oracle_int(1, 28));
    return true;
  }
  if (fn == "make_time" && t.params.size() == 3) {
    if (idx == 0)
      expr = to_string(oracle_int(0, 23));
    else if (idx == 1)
      expr = to_string(oracle_int(0, 59));
    else
      expr = to_string(oracle_int(0, 59)) + "." +
             to_string(oracle_int(0, 999999));
    return true;
  }
  if ((fn == "make_timestamp" || fn == "make_timestamptz") &&
      t.params.size() >= 6) {
    if (idx == 0)
      expr = to_string(oracle_int(2020, 2030));
    else if (idx == 1)
      expr = to_string(oracle_int(1, 12));
    else if (idx == 2)
      expr = to_string(oracle_int(1, 28));
    else if (idx == 3)
      expr = to_string(oracle_int(0, 23));
    else if (idx == 4)
      expr = to_string(oracle_int(0, 59));
    else if (idx == 5)
      expr = to_string(oracle_int(0, 59)) + "." +
             to_string(oracle_int(0, 999999));
    else
      expr = oracle_sql_string("UTC");
    return true;
  }
  if ((fn == "int4range" || fn == "int8range" || fn == "numrange") &&
      t.params.size() >= 2) {
    if (idx == 0)
      expr = to_string(oracle_int(1, 50));
    else if (idx == 1)
      expr = to_string(oracle_int(51, 100));
    else if (ty == "text")
      expr = flag();
    else
      return false;
    return true;
  }
  if (fn == "daterange" && t.params.size() >= 2) {
    if (idx == 0)
      expr = "date '2024-01-0" + to_string(oracle_int(1, 9)) + "'";
    else if (idx == 1)
      expr = "date '2024-01-" + to_string(oracle_int(10, 28)) + "'";
    else if (ty == "text")
      expr = flag();
    else
      return false;
    return true;
  }
  if ((fn == "tsrange" || fn == "tstzrange") && t.params.size() >= 2) {
    if (idx == 0)
      expr = "to_timestamp_tz('2024-01-0" +
             to_string(oracle_int(1, 9)) +
             " 00:00:00 +00:00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')";
    else if (idx == 1)
      expr = "to_timestamp_tz('2024-01-" +
             to_string(oracle_int(10, 28)) +
             " 00:00:00 +00:00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')";
    else if (ty == "text")
      expr = flag();
    else
      return false;
    return true;
  }
  if ((fn == "lag" || fn == "lead") && idx == 1 &&
      oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(1, 3));
    return true;
  }
  if (fn == "nth_value" && idx == 1 && oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(1, 2));
    return true;
  }
  if (fn == "ntile" && idx == 0 && oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(1, 3));
    return true;
  }
  if ((fn == "asin" || fn == "acos") && idx == 0) {
    expr = to_string(oracle_int(0, 100) / 100.0);
    return true;
  }
  if ((fn == "date_part" || fn == "date_trunc") && idx == 0 && ty == "text") {
    expr = oracle_sql_string("day");
    return true;
  }
  if (fn == "to_char" && idx == 1 && ty == "text") {
    expr = temporal0 ? oracle_sql_string("YYYY-MM-DD HH24:MI:SS")
                     : oracle_sql_string("999999");
    return true;
  }
  if (fn == "to_date" && t.params.size() >= 2) {
    expr = idx == 0 ? oracle_sql_string("2024-01-02")
                    : oracle_sql_string("YYYY-MM-DD");
    return true;
  }
  if (fn == "to_timestamp" && t.params.size() >= 2) {
    expr = idx == 0 ? oracle_sql_string("2024-01-02 03:04:05")
                    : oracle_sql_string("YYYY-MM-DD HH24:MI:SS");
    return true;
  }
  if (fn == "to_number" && t.params.size() >= 2) {
    expr = idx == 0 ? oracle_sql_string("123") : oracle_sql_string("999");
    return true;
  }
  if (fn == "timezone" && idx == 0 && ty == "text") {
    expr = oracle_sql_string("UTC");
    return true;
  }
  if (fn == "encode" && idx == 1 && ty == "text") {
    expr = oracle_sql_string("hex");
    return true;
  }
  if (fn == "decode" && t.params.size() >= 2 && ty == "text") {
    expr = idx == 0 ? oracle_sql_string("616263") : oracle_sql_string("hex");
    return true;
  }
  if ((fn == "convert_from" || fn == "convert_to") && idx == 1 &&
      ty == "text") {
    expr = oracle_sql_string("UTF8");
    return true;
  }
  if (fn == "current_setting" && idx == 0 && ty == "text") {
    expr = oracle_sql_string("search_path");
    return true;
  }
  if (fn == "set_config" && t.params.size() >= 3) {
    if (idx == 0 && ty == "text")
      expr = oracle_sql_string("application_name");
    else if (idx == 1 && ty == "text")
      expr = oracle_sql_string(oracle_bc_word(1, 16));
    else
      return false;
    return true;
  }
  if ((fn == "bit" || fn == "varbit") && t.params.size() >= 3) {
    if (idx == 0)
      expr = "B'0'";
    else if (idx == 1)
      expr = to_string(oracle_int(1, 8));
    else if (idx == 2)
      expr = "true";
    else
      return false;
    return true;
  }
  if (fn == "bit" && t.params.size() == 2 &&
      oracle_bc_type_is_integer(ty)) {
    expr = idx == 0 ? to_string(oracle_int(1, 1000))
                    : to_string(oracle_int(0, 7));
    return true;
  }
  if (fn == "chr" && idx == 0 && oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(65, 90));
    return true;
  }
  return false;
}

string oracle_bc_build_function(scope *s, const builtin_catalog::target &t,
                                string &check_kind)
{
  (void)s;
  string callee = t.schema + "." + t.name;
  vector<string> args;
  if (oracle_bc_typical_inputs && t.name == "generate_series" &&
      t.params.size() >= 2) {
    string ty0 = oracle_bc_lower(t.params[0].type_name);
    if (ty0 == "timestamp" || ty0 == "timestamptz" ||
        ty0 == "oratimestamp" || ty0 == "oratimestamptz" ||
        ty0 == "oratimestampltz") {
      int d = oracle_int(1, 10);
      int h = oracle_int(0, 10);
      string lo, hi;
      if (ty0 == "timestamptz" || ty0 == "oratimestamptz" ||
          ty0 == "oratimestampltz") {
        char b1[256], b2[256], b3[256];
        std::snprintf(b1, sizeof(b1),
                      "to_timestamp_tz('2024-01-%02d %02d:00:00 +00:00', "
                      "'YYYY-MM-DD HH24:MI:SS TZH:TZM')", d, h);
        std::snprintf(b2, sizeof(b2),
                      "to_timestamp_tz('2024-01-%02d %02d:00:00 +00:00', "
                      "'YYYY-MM-DD HH24:MI:SS TZH:TZM')", d, h + 1);
        std::snprintf(b3, sizeof(b3), "'1 hour'");
        lo = b1;
        hi = b2;
        args.push_back(oracle_bc_cast_arg(t.params[0].type_name, lo));
        args.push_back(oracle_bc_cast_arg(t.params[1].type_name, hi));
        args.push_back(oracle_bc_cast_arg(t.params[2].type_name, b3));
      } else {
        char b1[256], b2[256];
        std::snprintf(b1, sizeof(b1), "timestamp '2024-01-%02d %02d:00:00'",
                      d, h);
        std::snprintf(b2, sizeof(b2), "timestamp '2024-01-%02d %02d:00:00'",
                      d, h + 1);
        lo = b1;
        hi = b2;
        args.push_back(oracle_bc_cast_arg(t.params[0].type_name, lo));
        args.push_back(oracle_bc_cast_arg(t.params[1].type_name, hi));
        args.push_back(oracle_bc_cast_arg(t.params[2].type_name, "'1 hour'"));
      }
    } else {
      int lo = oracle_int(1, 10);
      int hi = lo + oracle_int(1, 10);
      args.push_back(oracle_bc_cast_arg(t.params[0].type_name,
                                        to_string(lo)));
      args.push_back(oracle_bc_cast_arg(t.params[1].type_name,
                                        to_string(hi)));
      if (t.params.size() >= 3)
        args.push_back(oracle_bc_cast_arg(
            t.params[2].type_name, to_string(oracle_int(1, 2))));
      for (size_t i = 3; i < t.params.size(); ++i)
        args.push_back(oracle_bc_cast_arg(
            t.params[i].type_name,
            oracle_bc_literal(t.params[i].type_name)));
    }
  } else {
    for (size_t i = 0; i < t.params.size(); ++i) {
      const auto &p = t.params[i];
      string expr;
      if (oracle_bc_typical_inputs && oracle_bc_typical_arg(t, i, expr))
        ;
      else
        expr = oracle_bc_literal(p.type_name);
      args.push_back(oracle_bc_cast_arg(p.type_name, expr));
    }
  }
  string call = callee + "(" + oracle_bc_join(args, ", ") + ")";
  if (t.target_kind == builtin_catalog::kind::aggregate && t.name == "count" &&
      t.params.empty())
    call = callee + "(*)";

  if (t.target_kind == builtin_catalog::kind::set_returning) {
    string rows = "(select count(*) from (select * from " + call +
                  " limit 1000) q)";
    if (t.deterministic) {
      check_kind = "determinism";
      return oracle_bc_select_bool(rows + " = " + rows);
    }
    check_kind = "row_shape";
    return oracle_bc_select_bool(rows + " >= 0");
  }
  string expr = call;
  if (t.target_kind == builtin_catalog::kind::window_function)
    expr += " over ()";

  if (t.deterministic) {
    check_kind = "determinism";
    string a = "cast((" + expr + ") as text)";
    string b = "cast((" + expr + ") as text)";
    return oracle_bc_select_bool(a + " is not distinct from " + b);
  }
  check_kind = "row_shape";
  return oracle_bc_select_bool(
      "(select count(*) from (select (" + expr + ") from dual) q) = 1");
}

// ----- Pure built-in package functions ------------------------------------

string oracle_bc_build_utl_match(const builtin_catalog::target &t,
                                 string &check_kind)
{
  string s1 = oracle_bc_lower_word(1, 24);
  string s2 = oracle_bc_lower_word(1, 24);
  string q1 = oracle_sql_string(s1);
  string q2 = oracle_sql_string(s2);
  check_kind = "binary_exact";
  if (t.name == "edit_distance") {
    int dist = oracle_levenshtein(s1, s2);
    return oracle_bc_select_bool(
        oracle_bc_pkg_call(t, {q1, q2}) + " = " + to_string(dist));
  }
  if (t.name == "edit_distance_similarity") {
    int dist = oracle_levenshtein(s1, s2);
    int maxlen = static_cast<int>(std::max(s1.size(), s2.size()));
    int sim = maxlen == 0
        ? 100
        : static_cast<int>(std::llround(
              100.0 * static_cast<double>(maxlen - dist) /
              static_cast<double>(maxlen)));
    if (sim < 0)
      sim = 0;
    return oracle_bc_select_bool(
        oracle_bc_pkg_call(t, {q1, q2}) + " = " + to_string(sim));
  }
  if (t.name == "jaro_winkler") {
    return oracle_bc_select_bool(
        oracle_bc_pkg_call(t, {q1, q1}) + " = 1.0e0 and " +
        oracle_bc_pkg_call(t, {q1, q2}) + " >= 0.0e0 and " +
        oracle_bc_pkg_call(t, {q1, q2}) + " <= 1.0e0");
  }
  // jaro_winkler_similarity
  return oracle_bc_select_bool(
      oracle_bc_pkg_call(t, {q1, q1}) + " = 100 and " +
      oracle_bc_pkg_call(t, {q1, q2}) + " between 0 and 100");
}

string oracle_bc_build_utl_encode(const builtin_catalog::target &t,
                                  string &check_kind)
{
  string tok = oracle_bc_lower_word(1, 20);
  string q = oracle_sql_string(tok);
  string raw = "utl_raw.cast_to_raw(" + q + ")";
  check_kind = "binary_exact";
  if (t.name == "base64_encode") {
    string enc = oracle_bc_pkg_call(t, {raw});
    string cond = "rawtohex(utl_encode.base64_decode(" + enc +
                  ")) = rawtohex(" + raw + ")";
    return oracle_bc_select_bool(cond);
  }
  // base64_decode
  string cond = "rawtohex(" + oracle_bc_pkg_call(
      t, {"utl_encode.base64_encode(" + raw + ")"}) + ") = " +
      oracle_sql_string(oracle_ascii_hex(tok));
  return oracle_bc_select_bool(cond);
}

string oracle_bc_build_utl_raw(const builtin_catalog::target &t,
                               string &check_kind)
{
  string tok = oracle_bc_lower_word(1, 32);
  string q = oracle_sql_string(tok);
  check_kind = "binary_exact";
  string cond = "rawtohex(" + oracle_bc_pkg_call(t, {q}) + ") = " +
                oracle_sql_string(oracle_ascii_hex(tok));
  return oracle_bc_select_bool(cond);
}

string oracle_bc_build_utl_url(const builtin_catalog::target &t,
                               string &check_kind)
{
  // Keep to lowercase/digits/space so the expected percent-encoding is
  // unambiguous for both Oracle's UTL_URL and IvorySQL's implementation.
  string raw = oracle_bc_lower_word(1, 16);
  int insert_space = oracle_int(0, static_cast<int>(raw.size()));
  if (oracle_chance(1, 2))
    raw.insert(static_cast<size_t>(insert_space), " ");
  string escaped;
  for (char c : raw) {
    if (c == ' ')
      escaped += "%20";
    else
      escaped += c;
  }
  string qraw = oracle_sql_string(raw);
  string qesc = oracle_sql_string(escaped);
  check_kind = "binary_exact";
  if (t.name == "escape") {
    string call = oracle_bc_pkg_call(
        t, {qraw, "false", oracle_sql_string("UTF8")});
    return oracle_bc_select_bool(call + " = " + qesc);
  }
  // unescape
  string call = oracle_bc_pkg_call(
      t, {qesc, oracle_sql_string("UTF8")});
  return oracle_bc_select_bool(call + " = " + qraw);
}

string oracle_bc_build_utl_diag(const builtin_catalog::target &t,
                                string &check_kind)
{
  check_kind = "domain";
  if (t.name == "format_error_backtrace" ||
      t.name == "format_error_stack" ||
      t.name == "format_call_stack") {
    return oracle_bc_select_bool(oracle_bc_pkg_call(t, {}) + " is null");
  }
  return oracle_bc_select_bool(oracle_bc_pkg_call(t, {}) + " is not null");
}

string oracle_bc_build_dbms_random_func(const builtin_catalog::target &t,
                                        string &check_kind)
{
  check_kind = "domain";
  if (t.name == "normal") {
    return oracle_bc_select_bool(
        "to_char(" + oracle_bc_pkg_call(t, {}) + ") is not null");
  }
  if (t.name == "random") {
    return oracle_bc_select_bool(
        oracle_bc_pkg_call(t, {}) + " is not null and " +
        oracle_bc_pkg_call(t, {}) + " between -2147483648 and 2147483647");
  }
  if (t.name == "value") {
    if (t.params.empty()) {
      check_kind = "domain";
      return oracle_bc_select_bool(
          oracle_bc_pkg_call(t, {}) + " between 0 and 1");
    }
    long long lo = oracle_int(-1000000, 1000000);
    long long hi = lo + oracle_int(1, 1000000);
    string l = to_string(lo), h = to_string(hi);
    check_kind = "range";
    return oracle_bc_select_bool(
        oracle_bc_pkg_call(t, {l, h}) + " >= " + l + " and " +
        oracle_bc_pkg_call(t, {l, h}) + " <= " + h);
  }
  if (t.name == "string") {
    static const char opts[] = "ULAXP";
    string opt(1, opts[oracle_int(0, static_cast<int>(sizeof(opts)) - 2)]);
    int len = oracle_int(1, 60);
    check_kind = "length";
    return oracle_bc_select_bool(
        "length(" + oracle_bc_pkg_call(
            t, {oracle_sql_string(opt), to_string(len)}) +
        ") = " + to_string(len));
  }
  return oracle_bc_select_bool(oracle_bc_pkg_call(t, {}) + " is not null");
}

// ----- dbms_output ---------------------------------------------------------

string oracle_bc_build_dbms_output(const builtin_catalog::target &t,
                                   string &check_kind)
{
  string tok = oracle_bc_word(1, 20);
  string qtok = oracle_sql_string(tok);
  int bufsize = oracle_int(1024, 100000);
  check_kind = "state";
  if (t.name == "enable") {
    ostringstream body;
    body << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put_line(" << qtok << "); "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "disable") {
    ostringstream body;
    body << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.disable();";
    return oracle_bc_block("", body.str());
  }
  if (t.name == "put_line") {
    ostringstream body;
    body << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put_line(" << qtok << "); "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok
         << " or st <> 0 then raise exc; end if; dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "put") {
    ostringstream body;
    body << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put(" << qtok << "); "
         << "dbms_output.new_line; "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok
         << " or st <> 0 then raise exc; end if; dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "new_line") {
    ostringstream body;
    body << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put(" << qtok << "); "
         << "dbms_output.new_line; "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok
         << " or st <> 0 then raise exc; end if; dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "get_line") {
    string line_type = "text";
    for (const auto &p : t.params) {
      if (p.direction == "out") {
        line_type = oracle_bc_plsql_type(p.type_name);
        break;
      }
    }
    ostringstream body;
    body << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put_line(" << qtok << "); "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok
         << " or st <> 0 then raise exc; end if; dbms_output.disable();";
    return oracle_bc_block("line " + line_type + "; st integer;", body.str());
  }
  // get_lines (both TEXT[] and VARCHAR2[] overloads)
  string arr_type = "text[]";
  for (const auto &p : t.params) {
    if (p.direction == "out") {
      arr_type = oracle_bc_plsql_type(p.type_name);
      break;
    }
  }
  string tok2 = oracle_bc_word(1, 20);
  ostringstream body;
  body << "dbms_output.enable(" << bufsize << "); "
       << "dbms_output.put_line(" << qtok << "); "
       << "dbms_output.put_line(" << oracle_sql_string(tok2) << "); "
       << "dbms_output.get_lines(lines, n); "
       << "if n < 2 or lines is null then raise exc; end if; "
       << "dbms_output.disable();";
  return oracle_bc_block("lines " + arr_type + "; n integer := 2;", body.str());
}

// ----- dbms_random procedures ---------------------------------------------

string oracle_bc_build_dbms_random_proc(const builtin_catalog::target &t,
                                        string &check_kind)
{
  check_kind = "state";
  if (t.name == "initialize") {
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    ostringstream body;
    body << "dbms_random.initialize(" << k << "); "
         << "v := dbms_random.random(); "
         << "if v is null then raise exc; end if;";
    return oracle_bc_block("v number;", body.str());
  }
  if (t.name == "seed") {
    bool varchar_arg = false;
    for (const auto &p : t.params)
      if (p.type_name == "varchar" || p.type_name == "text")
        varchar_arg = true;
    string seed = varchar_arg
        ? "cast(" + oracle_sql_string(oracle_bc_word(1, 16)) +
              " as varchar2(4000))"
        : "cast(" +
              to_string(oracle_int64_range(-1000000000LL, 1000000000LL)) +
              " as number)";
    ostringstream body;
    body << "dbms_random.seed(" << seed << "); "
         << "v1 := dbms_random.value(); "
         << "dbms_random.seed(" << seed << "); "
         << "v2 := dbms_random.value(); "
         << "if v1 is null or v2 is null or v1 <> v2 then raise exc; end if;";
    return oracle_bc_block("v1 number; v2 number;", body.str());
  }
  if (t.name == "terminate") {
    ostringstream body;
    body << "dbms_random.terminate(); "
         << "v := dbms_random.value(); "
         << "if v is null then raise exc; end if;";
    return oracle_bc_block("v number;", body.str());
  }
  // Other procedures (none besides initialize/seed/terminate currently).
  auto plan = oracle_bc_prepare_args(nullptr, t);
  ostringstream body;
  for (const auto &i : plan.inits)
    body << i << " ";
  body << oracle_bc_pkg_call(t, plan.call_args) << ";";
  return oracle_bc_block(oracle_bc_join(plan.decls, " "), body.str());
}

// ----- dbms_lock -----------------------------------------------------------

string oracle_bc_build_dbms_lock(const builtin_catalog::target &t,
                                 string &check_kind)
{
  check_kind = "state";
  string lockname = oracle_sql_string(oracle_bc_lower_word(4, 24));
  if (t.name == "sleep") {
    // Keep the sleep short enough for the 10s statement timeout while still
    // passing a non-fixed, random double-precision value.
    int millis = oracle_int(10, 150);
    string secs = to_string(millis / 1000.0);
    ostringstream body;
    body << oracle_bc_pkg_call(t, {secs}) << ";";
    return oracle_bc_block("", body.str());
  }
  if (t.name == "allocate_unique") {
    ostringstream body;
    body << oracle_bc_pkg_call(t, {lockname, "v"}) << "; "
         << "if v is null or length(v) = 0 then raise exc; end if;";
    return oracle_bc_block("v text;", body.str());
  }
  if (t.name == "request") {
    int mode = oracle_chance(1, 2) ? 4 : 6;
    int timeout = oracle_int(0, 100);
    ostringstream body;
    body << "dbms_lock.allocate_unique(" << lockname << ", v); "
         << "rc := " << oracle_bc_pkg_call(t, {"v", to_string(mode), to_string(timeout)}) << "; "
         << "if rc is null or rc < 0 or rc > 5 then raise exc; end if; "
         << "rc := dbms_lock.release(v); "
         << "if rc is null then raise exc; end if;";
    return oracle_bc_block("v text; rc integer;", body.str());
  }
  if (t.name == "release") {
    ostringstream body;
    body << "dbms_lock.allocate_unique(" << lockname << ", v); "
         << "rc := " << oracle_bc_pkg_call(t, {"v"}) << "; "
         << "if rc is null or rc < 0 or rc > 5 then raise exc; end if;";
    return oracle_bc_block("v text; rc integer;", body.str());
  }
  auto plan = oracle_bc_prepare_args(nullptr, t);
  ostringstream body;
  for (const auto &i : plan.inits)
    body << i << " ";
  body << oracle_bc_pkg_call(t, plan.call_args) << ";";
  return oracle_bc_block(oracle_bc_join(plan.decls, " "), body.str());
}

// ----- dbms_session --------------------------------------------------------

string oracle_bc_build_dbms_session(const builtin_catalog::target &t,
                                    string &check_kind)
{
  check_kind = "state";
  string ns = oracle_sql_string("SQLSMITH_CTX_" + oracle_bc_upper_name("NS"));
  string attr = oracle_sql_string("ATTR" + to_string(oracle_int(1, 99)));
  string val = oracle_sql_string(oracle_bc_word(1, 24));
  ostringstream body;
  if (t.name == "set_context") {
    body << "dbms_session.set_context(" << ns << ", " << attr << ", " << val << "); "
         << "if sys_context(" << ns << ", " << attr << ") is null or "
         << "sys_context(" << ns << ", " << attr << ") <> " << val
         << " then raise exc; end if; "
         << "dbms_session.clear_context(" << ns << ", " << attr << ");";
    return oracle_bc_block("", body.str());
  }
  if (t.name == "clear_context") {
    body << "dbms_session.set_context(" << ns << ", " << attr << ", " << val << "); ";
    // Exercise both the explicit attribute form and the DEFAULT NULL form.
    if (oracle_chance(1, 2))
      body << "dbms_session.clear_context(" << ns << ", " << attr << "); ";
    else
      body << "dbms_session.clear_context(" << ns << "); ";
    body << "if sys_context(" << ns << ", " << attr << ") is not null then raise exc; end if;";
    return oracle_bc_block("", body.str());
  }
  if (t.name == "clear_all_context") {
    string attr2 = oracle_sql_string("ATTR2" + to_string(oracle_int(1, 99)));
    body << "dbms_session.set_context(" << ns << ", " << attr << ", " << val << "); "
         << "dbms_session.set_context(" << ns << ", " << attr2 << ", " << val << "); "
         << "dbms_session.clear_all_context(" << ns << "); "
         << "if sys_context(" << ns << ", " << attr << ") is not null or "
         << "sys_context(" << ns << ", " << attr2 << ") is not null then raise exc; end if;";
    return oracle_bc_block("", body.str());
  }
  // reset_package
  body << "dbms_session.set_context(" << ns << ", " << attr << ", " << val << "); "
       << "dbms_session.reset_package(); "
       << "dbms_session.clear_context(" << ns << ", " << attr << ");";
  return oracle_bc_block("", body.str());
}

// ----- dbms_transaction ----------------------------------------------------

string oracle_bc_build_dbms_transaction(const builtin_catalog::target &t,
                                        string &check_kind)
{
  check_kind = "transaction";
  const string boundary = "/*sqlsmith-statement-boundary*/";
  if (t.name == "savepoint") {
    string sp = oracle_sql_string(oracle_bc_lower_word(4, 20));
    return "call dbms_transaction.savepoint(" + sp + ");\n" + boundary +
           "\nselect 1 from dual";
  }
  if (t.name == "rollback_savepoint") {
    string sp = oracle_sql_string(oracle_bc_lower_word(4, 20));
    return "call dbms_transaction.savepoint(" + sp + ");\n" + boundary +
           "\ncall dbms_transaction.rollback_savepoint(" + sp + ");\n" +
           boundary + "\nselect 1 from dual";
  }
  return "call " + oracle_bc_pkg_call(t, {}) + ";\n" + boundary +
         "\nselect 1 from dual";
}

// ----- dbms_scheduler ------------------------------------------------------

string oracle_bc_scheduler_prog(const string &name)
{
  return "'PLSQL_BLOCK', 'BEGIN NULL; END;'";
}

string oracle_bc_build_dbms_scheduler(const builtin_catalog::target &t,
                                      string &check_kind)
{
  check_kind = "resource";
  string name = oracle_bc_upper_name("SQLSMITH_SCH");
  string qname = oracle_sql_string(name);
  string comments = oracle_sql_string(oracle_bc_word(1, 20));
  string sem = "'STOP_ON_FIRST_ERROR'";
  ostringstream body;

  if (t.name == "create_program") {
    bool stored = oracle_chance(1, 2);
    int nargs = stored ? oracle_int(1, 3) : 0;
    bool enabled = stored ? false : oracle_chance(1, 2);
    string ptype = stored ? "'STORED_PROCEDURE'" : "'PLSQL_BLOCK'";
    string paction = stored ? "'sqlsmith_dummy_proc'" : "'BEGIN NULL; END;'";
    body << oracle_bc_pkg_call(t, {qname, ptype, paction, to_string(nargs),
                                   enabled ? "true" : "false", comments})
         << "; select count(*) into cnt from sys.scheduler_programs "
         << "where program_name = " << qname << "; "
         << "if cnt <> 1 then raise exc; end if; ";
    if (stored)
      body << "select number_of_arguments into cnt from sys.scheduler_programs "
           << "where program_name = " << qname << "; "
           << "if cnt <> " << nargs << " then raise exc; end if; ";
    body << "dbms_scheduler.drop_program(" << qname << "); "
         << "select count(*) into cnt from sys.scheduler_programs "
         << "where program_name = " << qname << "; if cnt <> 0 then raise exc; end if;";
    return oracle_bc_block("cnt integer;", body.str());
  }
  if (t.name == "create_schedule") {
    string start = oracle_bc_ts_tz_literal();
    string end = "null";
    string interval = oracle_chance(1, 2)
        ? "'FREQ=DAILY;INTERVAL=1'" : "null";
    body << oracle_bc_pkg_call(t, {qname, start, interval, end, comments})
         << "; select count(*) into cnt from sys.scheduler_schedules "
         << "where schedule_name = " << qname << "; "
         << "if cnt <> 1 then raise exc; end if; "
         << "dbms_scheduler.drop_schedule(" << qname << ", true); "
         << "select count(*) into cnt from sys.scheduler_schedules "
         << "where schedule_name = " << qname << "; if cnt <> 0 then raise exc; end if;";
    return oracle_bc_block("cnt integer;", body.str());
  }
  if (t.name == "drop_program") {
    bool force = oracle_chance(1, 2);
    ostringstream b;
    b << "dbms_scheduler.create_program(" << qname
      << ", 'PLSQL_BLOCK', 'BEGIN NULL; END;', 0, false, " << comments << "); "
      << oracle_bc_pkg_call(t, {qname, force ? "true" : "false"}) << "; "
      << "select count(*) into cnt from sys.scheduler_programs "
      << "where program_name = " << qname << "; if cnt <> 0 then raise exc; end if;";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "drop_schedule") {
    bool force = oracle_chance(1, 2);
    ostringstream b;
    b << "dbms_scheduler.create_schedule(" << qname << ", "
      << oracle_bc_ts_tz_literal() << ", 'FREQ=DAILY', null, " << comments << "); "
      << oracle_bc_pkg_call(t, {qname, force ? "true" : "false"}) << "; "
      << "select count(*) into cnt from sys.scheduler_schedules "
      << "where schedule_name = " << qname << "; if cnt <> 0 then raise exc; end if;";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "define_program_argument") {
    bool with_default = t.params.size() >= 6;
    bool out_arg = false;
    string arg_pos = "1";
    string arg_name = oracle_sql_string(oracle_chance(1, 2) ? "ARG1" : "SQLSMITH_ARG");
    string arg_type = oracle_chance(1, 2) ? "'VARCHAR2'" : "'NUMBER'";
    string arg_default = with_default
        ? oracle_sql_string(oracle_bc_word(1, 12)) : string();
    ostringstream b;
    b << "dbms_scheduler.create_program(" << qname
      << ", 'STORED_PROCEDURE', 'sqlsmith_dummy_proc', 1, false, " << comments << "); ";
    if (with_default) {
      b << oracle_bc_pkg_call(t, {qname, arg_pos, arg_name, arg_type,
                                  arg_default, out_arg ? "true" : "false"}) << "; ";
    } else {
      b << oracle_bc_pkg_call(t, {qname, arg_pos, arg_name, arg_type,
                                  out_arg ? "true" : "false"}) << "; ";
    }
    b << "select count(*) into cnt from sys.scheduler_program_args "
      << "where program_name = " << qname << "; if cnt <> 1 then raise exc; end if; "
      << "dbms_scheduler.drop_program(" << qname << ", true);";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "drop_program_argument") {
    bool by_position = !t.params.empty() &&
        (t.params.size() >= 2 && t.params[1].type_name == "int4");
    string arg2 = by_position ? "1" : oracle_sql_string("ARG1");
    ostringstream b;
    b << "dbms_scheduler.create_program(" << qname
      << ", 'STORED_PROCEDURE', 'sqlsmith_dummy_proc', 1, false, " << comments << "); "
      << "dbms_scheduler.define_program_argument(" << qname
      << ", 1, 'ARG1', 'VARCHAR2', false); "
      << oracle_bc_pkg_call(t, {qname, arg2}) << "; "
      << "select count(*) into cnt from sys.scheduler_program_args "
      << "where program_name = " << qname << "; if cnt <> 0 then raise exc; end if; "
      << "dbms_scheduler.drop_program(" << qname << ", true);";
    return oracle_bc_block("cnt integer;", b.str());
  }
  // Job-related members.
  string job = oracle_bc_upper_name("SQLSMITH_JOB");
  string qjob = oracle_sql_string(job);
  string prog = oracle_bc_upper_name("SQLSMITH_PRG");
  string qprog = oracle_sql_string(prog);
  string sched = oracle_bc_upper_name("SQLSMITH_SCH");
  string qsched = oracle_sql_string(sched);
  auto create_simple_job = [&]() {
    ostringstream s;
    s << "dbms_scheduler.create_job(" << qjob
      << ", 'PLSQL_BLOCK', 'BEGIN NULL; END;', 0, "
      << oracle_bc_ts_tz_literal()
      << ", 'FREQ=DAILY', null, 'DEFAULT_JOB_CLASS', false, false, "
      << comments << "); ";
    return s.str();
  };
  if (t.name == "create_job") {
    ostringstream b;
    if (t.params.size() >= 10) {
      // Overload 1: inline job action.
      int nargs = 0;
      bool enabled = oracle_chance(1, 2) ? false : true;
      bool auto_drop = oracle_chance(1, 2);
      string repeat = oracle_chance(1, 2) ? "'FREQ=DAILY'" : "null";
      b << oracle_bc_pkg_call(
             t, {qjob, "'PLSQL_BLOCK'", "'BEGIN NULL; END;'",
                 to_string(nargs), oracle_bc_ts_tz_literal(), repeat, "null",
                 "'DEFAULT_JOB_CLASS'", enabled ? "true" : "false",
                 auto_drop ? "true" : "false", comments})
        << "; select count(*) into cnt from sys.scheduler_jobs "
        << "where job_name = " << qjob << "; if cnt <> 1 then raise exc; end if; "
        << "dbms_scheduler.drop_job(" << qjob << ", true, false, " << sem << "); "
        << "select count(*) into cnt from sys.scheduler_jobs "
        << "where job_name = " << qjob << "; if cnt <> 0 then raise exc; end if;";
    } else {
      // Overload 2: program + schedule references.
      b << "dbms_scheduler.create_program(" << qprog
        << ", 'PLSQL_BLOCK', 'BEGIN NULL; END;', 0, false, " << comments << "); "
        << "dbms_scheduler.create_schedule(" << qsched << ", "
        << oracle_bc_ts_tz_literal() << ", 'FREQ=DAILY', null, " << comments << "); "
        << oracle_bc_pkg_call(t, {qjob, qprog, qsched, "'DEFAULT_JOB_CLASS'",
                                  "false", "false", comments}) << "; "
        << "select count(*) into cnt from sys.scheduler_jobs "
        << "where job_name = " << qjob << "; if cnt <> 1 then raise exc; end if; "
        << "dbms_scheduler.drop_job(" << qjob << ", true, false, " << sem << "); "
        << "dbms_scheduler.drop_program(" << qprog << ", true); "
        << "dbms_scheduler.drop_schedule(" << qsched << ", true);";
    }
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "drop_job") {
    bool force = oracle_chance(1, 2);
    bool defer = oracle_chance(1, 2);
    ostringstream b;
    b << create_simple_job()
      << oracle_bc_pkg_call(t, {qjob, force ? "true" : "false",
                                defer ? "true" : "false", sem}) << "; "
      << "select count(*) into cnt from sys.scheduler_jobs "
      << "where job_name = " << qjob << "; if cnt <> 0 then raise exc; end if;";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "enable") {
    // create disabled job then enable it
    ostringstream b;
    b << "dbms_scheduler.create_job(" << qjob
      << ", 'PLSQL_BLOCK', 'BEGIN NULL; END;', 0, "
      << oracle_bc_ts_tz_literal()
      << ", 'FREQ=DAILY', null, 'DEFAULT_JOB_CLASS', false, false, " << comments << "); "
      << oracle_bc_pkg_call(t, {qjob, sem}) << "; "
      << "select count(*) into cnt from sys.scheduler_jobs "
      << "where job_name = " << qjob << " and enabled; "
      << "if cnt <> 1 then raise exc; end if; "
      << "dbms_scheduler.drop_job(" << qjob << ", true, false, " << sem << ");";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "disable") {
    bool force = oracle_chance(1, 2);
    ostringstream b;
    b << "dbms_scheduler.create_job(" << qjob
      << ", 'PLSQL_BLOCK', 'BEGIN NULL; END;', 0, "
      << oracle_bc_ts_tz_literal()
      << ", 'FREQ=DAILY', null, 'DEFAULT_JOB_CLASS', true, false, " << comments << "); "
      << oracle_bc_pkg_call(t, {qjob, force ? "true" : "false", sem}) << "; "
      << "select count(*) into cnt from sys.scheduler_jobs "
      << "where job_name = " << qjob << " and not enabled; "
      << "if cnt <> 1 then raise exc; end if; "
      << "dbms_scheduler.drop_job(" << qjob << ", true, false, " << sem << ");";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "run_job" || t.name == "stop_job") {
    bool use_current = oracle_bc_typical_inputs ? true
                                                : oracle_chance(1, 2);
    bool force = oracle_chance(1, 2);
    ostringstream b;
    b << create_simple_job();
    if (t.name == "run_job") {
      b << oracle_bc_pkg_call(t, {qjob, use_current ? "true" : "false"}) << "; ";
    } else {
      b << "dbms_scheduler.run_job(" << qjob << ", true); "
        << oracle_bc_pkg_call(t, {qjob, force ? "true" : "false", sem}) << "; ";
    }
    b << "select count(*) into cnt from sys.scheduler_jobs "
      << "where job_name = " << qjob << "; if cnt <> 1 then raise exc; end if; "
      << "dbms_scheduler.drop_job(" << qjob << ", true, false, " << sem << ");";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "set_job_argument_value") {
    bool by_position = !t.params.empty() &&
        t.params.size() >= 2 && t.params[1].type_name == "int4";
    string arg = by_position ? "1" : oracle_sql_string("ARG1");
    string val = oracle_sql_string(oracle_bc_word(1, 16));
    ostringstream b;
    b << "dbms_scheduler.create_program(" << qprog
      << ", 'STORED_PROCEDURE', 'sqlsmith_dummy_proc', 1, false, " << comments << "); "
      << "dbms_scheduler.define_program_argument(" << qprog
      << ", 1, 'ARG1', 'VARCHAR2', false); "
      << "dbms_scheduler.enable(" << qprog << "); "
      << "dbms_scheduler.create_schedule(" << qsched << ", "
      << oracle_bc_ts_tz_literal() << ", 'FREQ=DAILY', null, " << comments << "); "
      << "dbms_scheduler.create_job(" << qjob << ", " << qprog << ", "
      << qsched << ", 'DEFAULT_JOB_CLASS', false, false, " << comments << "); "
      << oracle_bc_pkg_call(t, {qjob, arg, val}) << "; "
      << "select count(*) into cnt from sys.scheduler_job_args "
      << "where job_name = " << qjob << "; "
      << "if cnt < 1 then raise exc; end if; "
      << "dbms_scheduler.drop_job(" << qjob << ", true, false, " << sem << "); "
      << "dbms_scheduler.drop_program(" << qprog << ", true); "
      << "dbms_scheduler.drop_schedule(" << qsched << ", true);";
    return oracle_bc_block("cnt integer;", b.str());
  }
  if (t.name == "evaluate_calendar_string") {
    int hour = oracle_int(0, 23);
    string cal = oracle_sql_string(
        "FREQ=DAILY;BYHOUR=" + to_string(hour));
    string start = oracle_bc_ts_tz_literal();
    string after = oracle_bc_ts_tz_literal();
    ostringstream b;
    b << oracle_bc_pkg_call(t, {cal, start, after, "d"}) << "; "
      << "if d is null then raise exc; end if;";
    return oracle_bc_block("d timestamp with time zone;", b.str());
  }
  if (t.name == "purge_log") {
    int hist = oracle_int(0, 100000);
    string which = oracle_chance(1, 3)
        ? "'JOB_LOG'" : (oracle_chance(1, 2) ? "'WINDOW_LOG'"
                                            : "'JOB_AND_WINDOW_LOG'");
    string jobname = oracle_chance(1, 2)
        ? "null" : oracle_sql_string(oracle_bc_upper_name("SQLSMITH_JOB"));
    ostringstream b;
    b << oracle_bc_pkg_call(t, {to_string(hist), which, jobname}) << ";";
    return oracle_bc_block("", b.str());
  }
  // generic fallback (should not be reached for known members)
  auto plan = oracle_bc_prepare_args(nullptr, t);
  ostringstream b;
  for (const auto &i : plan.inits)
    b << i << " ";
  b << oracle_bc_pkg_call(t, plan.call_args) << ";";
  return oracle_bc_block(oracle_bc_join(plan.decls, " "), b.str());
}

// ----- utl_file ------------------------------------------------------------

string oracle_bc_utl_file_prefix()
{
  return "insert into sys.utl_file_directory(dirname, dir) "
         "select 'sqlsmith_pf_dir', current_setting('data_directory') "
         "where not exists (select 1 from sys.utl_file_directory "
         "where dirname = 'sqlsmith_pf_dir'); ";
}

string oracle_bc_build_utl_file(const builtin_catalog::target &t,
                                string &check_kind)
{
  check_kind = "resource";
  string dir = "'sqlsmith_pf_dir'";
  string fname = oracle_sql_string("sqlsmith_" + oracle_bc_lower_word(4, 16) + ".txt");
  string fname2 = oracle_sql_string("sqlsmith_" + oracle_bc_lower_word(4, 16) + ".txt");
  string tok = oracle_bc_word(1, 20);
  string qtok = oracle_sql_string(tok);
  string tok2 = oracle_bc_word(1, 20);
  string qtok2 = oracle_sql_string(tok2);
  int maxline = oracle_int(128, 4096);
  int lines = oracle_int(1, 3);
  ostringstream body;
  string decls;

  auto open_write = [&](const string &var, const string &f = "") {
    body << var << " := utl_file.fopen(" << dir << ", "
         << (f.empty() ? fname : f) << ", 'w', " << maxline << "); ";
  };
  auto open_read = [&](const string &var, const string &f = "") {
    body << var << " := utl_file.fopen(" << dir << ", "
         << (f.empty() ? fname : f) << ", 'r', " << maxline << "); ";
  };

  if (t.name == "fopen" || t.name == "fopen_nchar") {
    // Exercise open -> write -> close -> reopen read -> content assertion.
    decls = "f utl_file.file_type; line text;";
    string openfn = t.name;
    string putfn = t.name == "fopen_nchar" ? "put_line_nchar" : "put_line";
    string getfn = t.name == "fopen_nchar" ? "get_line_nchar" : "get_line";
    body << "f := utl_file." << openfn << "(" << dir << ", " << fname
         << ", 'w', " << maxline << "); "
         << "if not utl_file.is_open(f) then raise exc; end if; "
         << "utl_file." << putfn << "(f, " << qtok << "); "
         << "utl_file.fclose(f); "
         << "f := utl_file." << openfn << "(" << dir << ", " << fname
         << ", 'r', " << maxline << "); "
         << "utl_file." << getfn << "(f, line, null); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fclose") {
    decls = "f utl_file.file_type;";
    open_write("f");
    body << "utl_file.put_line(f, " << qtok << "); "
         << oracle_bc_pkg_call(t, {"f"}) << "; "
         << "if utl_file.is_open(f) then raise exc; end if; "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fclose_all") {
    decls = "f1 utl_file.file_type; f2 utl_file.file_type;";
    open_write("f1", fname);
    body << "f2 := utl_file.fopen(" << dir << ", " << fname2
         << ", 'w', " << maxline << "); "
         << "utl_file.put_line(f1, " << qtok << "); "
         << "utl_file.put_line(f2, " << qtok2 << "); "
         << oracle_bc_pkg_call(t, {}) << "; "
         << "if utl_file.is_open(f1) or utl_file.is_open(f2) then raise exc; end if; "
         << "utl_file.fremove(" << dir << ", " << fname << "); "
         << "utl_file.fremove(" << dir << ", " << fname2 << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fflush") {
    decls = "f utl_file.file_type;";
    open_write("f");
    body << "utl_file.put(f, " << qtok << "); "
         << oracle_bc_pkg_call(t, {"f"}) << "; "
         << "if not utl_file.is_open(f) then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fcopy") {
    int start_line = 1;
    int end_line = oracle_int(2, 100);
    decls = "f utl_file.file_type; line text;";
    open_write("f", fname);
    body << "utl_file.put_line(f, " << qtok << "); "
         << "utl_file.put_line(f, " << qtok2 << "); "
         << "utl_file.fclose(f); "
         << oracle_bc_pkg_call(t, {dir, fname, dir, fname2,
                                    to_string(start_line), to_string(end_line)})
         << "; "
         << "f := utl_file.fopen(" << dir << ", " << fname2
         << ", 'r', " << maxline << "); "
         << "utl_file.get_line(f, line); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << "); "
         << "utl_file.fremove(" << dir << ", " << fname2 << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fgetattr") {
    decls = "f utl_file.file_type; fexists boolean; flen number; bsz integer;";
    open_write("f");
    body << "utl_file.put(f, " << qtok << "); "
         << "utl_file.fclose(f); "
         << oracle_bc_pkg_call(t, {dir, fname, "fexists", "flen", "bsz"}) << "; "
         << "if fexists is null or not fexists or flen is null or "
         << "flen <> " << tok.size() << " then raise exc; end if; "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fremove") {
    decls = "f utl_file.file_type; fexists boolean; flen number; bsz integer;";
    open_write("f");
    body << "utl_file.put_line(f, " << qtok << "); "
         << "utl_file.fclose(f); "
         << oracle_bc_pkg_call(t, {dir, fname}) << "; "
         << "utl_file.fgetattr(" << dir << ", " << fname
         << ", fexists, flen, bsz); "
         << "if fexists then raise exc; end if;";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "frename") {
    bool overwrite = oracle_chance(1, 2);
    decls = "f utl_file.file_type; line text; fexists boolean; flen number; bsz integer;";
    open_write("f", fname);
    body << "utl_file.put_line(f, " << qtok << "); "
         << "utl_file.fclose(f); "
         << oracle_bc_pkg_call(t, {dir, fname, dir, fname2,
                                    overwrite ? "true" : "false"})
         << "; "
         << "f := utl_file.fopen(" << dir << ", " << fname2
         << ", 'r', " << maxline << "); "
         << "utl_file.get_line(f, line); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fgetattr(" << dir << ", " << fname
         << ", fexists, flen, bsz); if fexists then raise exc; end if; "
         << "utl_file.fremove(" << dir << ", " << fname2 << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fseek") {
    decls = "f utl_file.file_type; line text;";
    open_write("f");
    body << "utl_file.put_line(f, " << qtok << "); "
         << "utl_file.put_line(f, " << qtok2 << "); "
         << "utl_file.fclose(f); "
         << "f := utl_file.fopen(" << dir << ", " << fname
         << ", 'r', " << maxline << "); "
         << "utl_file.get_line(f, line); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << oracle_bc_pkg_call(t, {"f", "0", "null"}) << "; "
         << "utl_file.get_line(f, line); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "get_line" || t.name == "get_line_nchar") {
    decls = "f utl_file.file_type; line text;";
    string openfn = t.name == "get_line_nchar" ? "fopen_nchar" : "fopen";
    string putfn = t.name == "get_line_nchar" ? "put_line_nchar" : "put_line";
    open_write("f");
    body << "utl_file." << putfn << "(f, " << qtok << "); "
         << "utl_file.fclose(f); "
         << "f := utl_file." << openfn << "(" << dir << ", " << fname
         << ", 'r', " << maxline << "); "
         << oracle_bc_pkg_call(t, {"f", "line", "null"}) << "; "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "new_line") {
    decls = "f utl_file.file_type; line text;";
    open_write("f");
    body << "utl_file.put(f, " << qtok << "); "
         << oracle_bc_pkg_call(t, {"f", to_string(lines)}) << "; "
         << "utl_file.put(f, " << qtok2 << "); "
         << "utl_file.fclose(f); "
         << "f := utl_file.fopen(" << dir << ", " << fname
         << ", 'r', " << maxline << "); "
         << "utl_file.get_line(f, line); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "put" || t.name == "put_line" ||
      t.name == "put_line_nchar" || t.name == "put_raw") {
    decls = "f utl_file.file_type; line text;";
    string openfn = t.name == "put_line_nchar" ? "fopen_nchar" : "fopen";
    open_write("f");
    if (t.name == "put_raw") {
      // Raw bytes pass through put_raw; read back as text.
      string raw = "utl_raw.cast_to_raw(" + qtok + ")";
      body << oracle_bc_pkg_call(t, {"f", raw}) << "; ";
    } else {
      body << oracle_bc_pkg_call(t, {"f", qtok}) << "; ";
    }
    body << "utl_file.fclose(f); "
         << "f := utl_file." << (t.name == "put_line_nchar" ? "fopen_nchar" : "fopen")
         << "(" << dir << ", " << fname << ", 'r', " << maxline << "); "
         << "utl_file." << (t.name == "put_line_nchar" ? "get_line_nchar" : "get_line")
         << "(f, line, null); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "putf") {
    decls = "f utl_file.file_type; line text;";
    open_write("f");
    string fmt = oracle_chance(1, 2) ? "%s" : "%s-%s";
    string arg1 = oracle_sql_string(tok);
    string arg2 = oracle_sql_string(tok2);
    string expected = fmt == "%s" ? tok : tok + "-" + tok2;
    vector<string> args = {"f", oracle_sql_string(fmt), arg1,
                           fmt == "%s" ? "null" : arg2,
                           "null", "null", "null"};
    body << oracle_bc_pkg_call(t, args) << "; "
         << "utl_file.fclose(f); "
         << "f := utl_file.fopen(" << dir << ", " << fname
         << ", 'r', " << maxline << "); "
         << "utl_file.get_line(f, line); "
         << "if line is null or line <> " << oracle_sql_string(expected)
         << " then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "fgetpos") {
    decls = "f utl_file.file_type; line text; pos integer;";
    open_write("f");
    body << "utl_file.put_line(f, " << qtok << "); "
         << "utl_file.fclose(f); "
         << "f := utl_file.fopen(" << dir << ", " << fname
         << ", 'r', " << maxline << "); "
         << "utl_file.get_line(f, line); "
         << "pos := " << oracle_bc_pkg_call(t, {"f"}) << "; "
         << "if pos is null or pos < 0 then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  if (t.name == "is_open") {
    decls = "f utl_file.file_type; b boolean;";
    open_write("f");
    body << "b := " << oracle_bc_pkg_call(t, {"f"}) << "; "
         << "if b is null or not b then raise exc; end if; "
         << "utl_file.fclose(f); "
         << "b := " << oracle_bc_pkg_call(t, {"f"}) << "; "
         << "if b is null or b then raise exc; end if; "
         << "utl_file.fremove(" << dir << ", " << fname << ");";
    return oracle_bc_utl_file_prefix() + oracle_bc_block(decls, body.str());
  }
  // generic fallback
  auto plan = oracle_bc_prepare_args(nullptr, t);
  ostringstream b;
  for (const auto &i : plan.inits)
    b << i << " ";
  b << oracle_bc_pkg_call(t, plan.call_args) << ";";
  return oracle_bc_utl_file_prefix() +
         oracle_bc_block(oracle_bc_join(plan.decls, " "), b.str());
}

struct oracle_builtin_plan {
  string text;
  string check_kind = "none";
  bool checked = true;
};

oracle_builtin_plan oracle_bc_make_plan(scope *s,
                                        const builtin_catalog::target &t)
{
  oracle_builtin_plan plan;
  switch (t.target_kind) {
  case builtin_catalog::kind::scalar:
  case builtin_catalog::kind::aggregate:
  case builtin_catalog::kind::window_function:
  case builtin_catalog::kind::set_returning:
    plan.text = oracle_bc_build_function(s, t, plan.check_kind);
    plan.checked = true;
    return plan;
  case builtin_catalog::kind::standalone_procedure:
    plan.text = "select 1 from dual";
    plan.check_kind = "none";
    plan.checked = false;
    return plan;
  case builtin_catalog::kind::package_function:
  case builtin_catalog::kind::package_procedure:
    break;
  }

  const string &pkg = t.package;
  if (pkg == "dbms_output") {
    plan.text = oracle_bc_build_dbms_output(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "dbms_random") {
    if (t.target_kind == builtin_catalog::kind::package_function) {
      plan.text = oracle_bc_build_dbms_random_func(t, plan.check_kind);
    } else {
      plan.text = oracle_bc_build_dbms_random_proc(t, plan.check_kind);
    }
    plan.checked = true;
  } else if (pkg == "dbms_lock") {
    plan.text = oracle_bc_build_dbms_lock(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "dbms_session") {
    plan.text = oracle_bc_build_dbms_session(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "dbms_transaction") {
    plan.text = oracle_bc_build_dbms_transaction(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "dbms_scheduler") {
    plan.text = oracle_bc_build_dbms_scheduler(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "dbms_utility") {
    plan.text = oracle_bc_build_utl_diag(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "utl_encode") {
    plan.text = oracle_bc_build_utl_encode(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "utl_file") {
    plan.text = oracle_bc_build_utl_file(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "utl_match") {
    plan.text = oracle_bc_build_utl_match(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "utl_raw") {
    plan.text = oracle_bc_build_utl_raw(t, plan.check_kind);
    plan.checked = true;
  } else if (pkg == "utl_url") {
    plan.text = oracle_bc_build_utl_url(t, plan.check_kind);
    plan.checked = true;
  } else {
    // Unknown package: call with generated values and verify it executes;
    // never claim a result check we did not perform.
    auto call_plan = oracle_bc_prepare_args(s, t);
    ostringstream body;
    for (const auto &i : call_plan.inits)
      body << i << " ";
    body << oracle_bc_pkg_call(t, call_plan.call_args) << ";";
    if (t.target_kind == builtin_catalog::kind::package_function)
      plan.text = oracle_bc_select_bool(
          oracle_bc_pkg_call(t, call_plan.call_args) + " is not null");
    else
      plan.text = oracle_bc_block(
          oracle_bc_join(call_plan.decls, " "), body.str());
    plan.check_kind = "execution_only";
    plan.checked = false;
  }
  return plan;
}

struct oracle_builtin_target_prod : prod {
  string text;
  vector<string> target_ids;
  string kind;
  bool checked = true;

  oracle_builtin_target_prod(prod *p, struct scope *s,
                             const builtin_catalog::target &t,
                             bool typical_inputs) : prod(p) {
    scope = s;
    target_ids.push_back(t.id);
    bool prev_typical = oracle_bc_typical_inputs;
    oracle_bc_typical_inputs = typical_inputs;
    oracle_builtin_plan plan = oracle_bc_make_plan(s, t);
    oracle_bc_typical_inputs = prev_typical;
    text = plan.text;
    kind = plan.check_kind;
    checked = plan.checked;
    if (text.empty())
      text = "select 1 from dual";
  }
  bool result_checked() const override { return checked; }
  vector<string> coverage_target_ids() const override { return target_ids; }
  string check_kind() const override { return kind; }
  virtual void out(ostream &out) { out << text; }
};

bool oracle_builtin_has_kind(scope *s, int kind_mask)
{
  if (!s || !s->schema)
    return false;
  for (const auto &t : s->schema->builtin.targets) {
    if (!t.targetable)
      continue;
    int bit = 1 << static_cast<int>(t.target_kind);
    if (kind_mask & bit)
      return true;
  }
  return false;
}

const builtin_catalog::target *oracle_builtin_pick(scope *s, int kind_mask)
{
  if (!s || !s->schema)
    return nullptr;
  vector<const builtin_catalog::target *> choices;
  for (const auto &t : s->schema->builtin.targets) {
    if (!t.targetable)
      continue;
    int bit = 1 << static_cast<int>(t.target_kind);
    if (kind_mask & bit)
      choices.push_back(&t);
  }
  if (choices.empty())
    return nullptr;
  return choices[oracle_int(0, static_cast<int>(choices.size()) - 1)];
}

} // namespace

shared_ptr<prod> make_builtin_target_production(
    struct scope *s, const builtin_catalog::target &target, bool typical_inputs)
{
  return make_shared<oracle_builtin_target_prod>((prod *)0, s, target,
                                                typical_inputs);
}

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
    { "oracle_failure_input", "DoStmt",
      "Oracle invalid/boundary inputs that must raise an error",
      4, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_failure_input_stmt>((prod *)0, s);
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
      } },
    { "oracle_builtin_function", "SelectStmt",
      "Target-driven built-in catalog function/aggregate/window/SRF call with "
      "generated typed arguments and executable result assertion",
      3, true,
      [](struct scope *s) -> bool {
        return oracle_builtin_has_kind(s, (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3));
      },
      [](struct scope *s) -> shared_ptr<prod> {
        const builtin_catalog::target *t = oracle_builtin_pick(
            s, (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3));
        if (!t)
          throw runtime_error("no built-in function target available");
        return make_builtin_target_production(s, *t);
      } },
    { "oracle_builtin_pkg_func", "SelectStmt",
      "Target-driven built-in package function call (dbms_random/utl_*/"
      "dbms_utility) with generated typed arguments and result assertion",
      3, true,
      [](struct scope *s) -> bool { return oracle_builtin_has_kind(s, 1 << 4); },
      [](struct scope *s) -> shared_ptr<prod> {
        const builtin_catalog::target *t = oracle_builtin_pick(s, 1 << 4);
        if (!t)
          throw runtime_error("no built-in package function target available");
        return make_builtin_target_production(s, *t);
      } },
    { "oracle_builtin_pkg_proc", "DoStmt",
      "Target-driven built-in package procedure/PLSQL-block call "
      "(dbms_output/dbms_lock/dbms_session/dbms_transaction/dbms_scheduler/"
      "utl_file) with state or catalog assertion",
      3, true,
      [](struct scope *s) -> bool { return oracle_builtin_has_kind(s, 1 << 5); },
      [](struct scope *s) -> shared_ptr<prod> {
        const builtin_catalog::target *t = oracle_builtin_pick(s, 1 << 5);
        if (!t)
          throw runtime_error("no built-in package procedure target available");
        return make_builtin_target_production(s, *t);
      } },
    { "oracle_builtin_proc", "CallStmt",
      "Target-driven standalone built-in procedure call",
      1, true,
      [](struct scope *s) -> bool { return oracle_builtin_has_kind(s, 1 << 6); },
      [](struct scope *s) -> shared_ptr<prod> {
        const builtin_catalog::target *t = oracle_builtin_pick(s, 1 << 6);
        if (!t)
          throw runtime_error("no standalone built-in procedure target available");
        return make_builtin_target_production(s, *t);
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
  // Emit every Oracle statement family from the IvorySQL Oracle grammar,
  // including features IvorySQL currently rejects.  Silently filtering them
  // hid real compatibility gaps from the fuzzer.
  return oracle_statement_families();
}