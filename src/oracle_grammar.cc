/// @file
/// @brief Oracle-only statement families, appended by ivory6_oracle_generator.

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

#include "builtin_arg_policy.hh"
#include "expr.hh"
#include "grammar_tree.hh"
#include "pg_builtin.hh"
#include "prod.hh"
#include "random.hh"
#include "scenario_prods.hh"
#include "schema.hh"
#include "target_rotation.hh"

using namespace std;

namespace {

namespace gt = grammar_tree;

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

scope *oracle_active_scope = nullptr;

string oracle_lower(string s)
{
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool oracle_live_catalog_active(scope *s = nullptr)
{
  scope *act = s ? s : oracle_active_scope;
  if (!act || !act->schema || !act->schema->generator)
    return false;
  generator_kind kind = act->schema->generator->kind();
  if (kind == generator_kind::ivorysql_oracle)
    return true;
  if (kind == generator_kind::oracle && skip_ivory_unsupported_enabled())
    return true;
  return false;
}

bool oracle_generator_is_ivory(scope *s = nullptr)
{
  scope *act = s ? s : oracle_active_scope;
  return act && act->schema && act->schema->generator &&
         act->schema->generator->kind() == generator_kind::ivorysql_oracle;
}

bool oracle_pkg_member_available(scope *s, const string &pkg,
                                 const string &member)
{
  if (!oracle_live_catalog_active(s))
    return true;
  scope *act = s ? s : oracle_active_scope;
  if (!act || !act->schema)
    return true;
  string p = oracle_lower(pkg);
  string m = oracle_lower(member);
  for (const auto &t : act->schema->builtin.targets) {
    if (!t.targetable)
      continue;
    if (oracle_lower(t.package) == p && oracle_lower(t.name) == m)
      return true;
  }
  return false;
}

bool oracle_package_available(scope *s, const string &pkg)
{
  if (!oracle_live_catalog_active(s))
    return true;
  scope *act = s ? s : oracle_active_scope;
  if (!act || !act->schema)
    return true;
  string p = oracle_lower(pkg);
  for (const auto &t : act->schema->builtin.targets) {
    if (!t.targetable)
      continue;
    if (oracle_lower(t.package) == p)
      return true;
  }
  return false;
}

bool oracle_builtin_function_available(scope *s, const string &name)
{
  if (!oracle_live_catalog_active(s))
    return true;
  scope *act = s ? s : oracle_active_scope;
  if (!act || !act->schema)
    return true;
  string n = oracle_lower(name);
  for (const auto &t : act->schema->builtin.targets) {
    if (!t.package.empty())
      continue;
    if (!t.targetable)
      continue;
    if (oracle_lower(t.name) == n)
      return true;
  }
  for (const auto &r : act->schema->routines)
    if (oracle_lower(r.name) == n)
      return true;
  for (const auto &r : act->schema->set_routines)
    if (oracle_lower(r.name) == n)
      return true;
  return false;
}

bool oracle_type_available(scope *s, const string &name)
{
  if (!oracle_live_catalog_active(s))
    return true;
  scope *act = s ? s : oracle_active_scope;
  if (!act || !act->schema)
    return true;
  return act->schema->find_type(name) != nullptr;
}

bool oracle_sql_references_unavailable_function(const string &sql,
                                                scope *s = nullptr)
{
  if (!oracle_live_catalog_active(s))
    return false;
  string low = oracle_lower(sql);
  for (const char *fn : {"remainder", "soundex", "raise_application_error",
                         "dblink_exec"}) {
    string needle = string(fn) + "(";
    if (low.find(needle) != string::npos &&
        !oracle_builtin_function_available(s, fn))
      return true;
  }
  static const char *pkgs[] = {
    "utl_raw", "utl_encode", "utl_match", "utl_url", "dbms_utility",
    "dbms_output", "dbms_random", "dbms_application_info", "dbms_scheduler",
    "utl_file", "dbms_transaction", "dbms_lock", "dbms_session"
  };
  for (const char *pkg : pkgs) {
    string needle = string(pkg) + ".";
    size_t pos = 0;
    while ((pos = low.find(needle, pos)) != string::npos) {
      size_t start = pos + needle.size();
      size_t end = start;
      while (end < low.size() &&
             (std::isalnum(static_cast<unsigned char>(low[end])) ||
              low[end] == '_'))
        ++end;
      if (end > start) {
        string member = low.substr(start, end - start);
        if (!oracle_pkg_member_available(s, pkg, member))
          return true;
      }
      pos = start;
    }
  }
  return false;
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
  // Verified on Oracle 21c AL32UTF8: UTL_ENCODE.BASE64_ENCODE emits 64-char
  // lines separated by CRLF, with no trailing newline after the final line.
  string b64 = oracle_base64_encode(raw);
  string wrapped;
  for (size_t i = 0; i < b64.size(); i += 64) {
    if (i)
      wrapped += "\r\n";
    wrapped.append(b64, i, 64);
  }
  return oracle_ascii_hex(wrapped);
}

int oracle_levenshtein(const string &a, const string &b);
int oracle_edit_distance_similarity(const string &a, const string &b);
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

gt::node_ptr oracle_condition_node(const string &condition)
{
  return gt::seq({
    gt::text("("), gt::text(condition), gt::text(")"),
  });
}

gt::node_ptr oracle_conditions_node(const vector<string> &conditions)
{
  vector<gt::node_ptr> parts;
  for (size_t i = 0; i < conditions.size(); ++i) {
    if (i)
      parts.push_back(gt::text(" and "));
    parts.push_back(gt::seq({
      gt::text("("), gt::text(conditions[i]), gt::text(")"),
    }));
  }
  return gt::seq(std::move(parts));
}

gt::node_ptr oracle_condition_tree(const vector<string> &conditions)
{
  gt::node_ptr conds = oracle_conditions_node(conditions);
  gt::node_ptr core = gt::seq({
    gt::text("select case when "), conds,
    gt::text(" then 1 else 0 end from dual"),
  });
  return gt::choice({
    core,
    gt::seq({ gt::text("select * from ("), core, gt::text(") q") }),
    gt::seq({ gt::text("select * from ("), core,
              gt::text(" where 1 = 1) q") }),
    gt::seq({ gt::text("select * from ("), core,
              gt::text(" where rownum <= "),
              gt::text(gt::int_literal(1, 5)), gt::text(") q") }),
  });
}

string oracle_check_query(const vector<string> &conditions)
{
  return gt::render(oracle_condition_tree(conditions));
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
  vector<gt::node_ptr> parts;
  for (size_t i = 0; i < exprs.size(); ++i) {
    if (i)
      parts.push_back(gt::text(", "));
    parts.push_back(gt::seq({
      gt::text(exprs[i]), gt::text(" as c" + std::to_string(i)),
    }));
  }
  gt::node_ptr list = gt::seq(std::move(parts));
  gt::node_ptr base = gt::seq({
    gt::text("select "), list, gt::text(" from dual"),
  });
  return gt::render(gt::choice({
    base,
    gt::seq({ base, gt::text(" where rownum <= "),
              gt::text(gt::int_literal(1, 5)) }),
    gt::seq({ gt::text("select * from ("), base, gt::text(") q") }),
    gt::seq({ gt::text("with q as (select 1 as anchor from dual) select "),
              list, gt::text(" from q") }),
    gt::seq({ gt::text("select * from (select "), list,
              gt::text(" from dual) q") }),
    gt::seq({ base, gt::text(" where 1 = 1") }),
    gt::seq({ gt::text("select * from ("), base,
              gt::text(") q where rownum <= "),
              gt::text(gt::int_literal(1, 3)) }),
  }));
}

string oracle_vary_select(const string &base, bool allow_union = false)
{
  vector<gt::node_ptr> alternatives = {
    gt::text(base),
    gt::seq({ gt::text("select * from ("), gt::text(base),
              gt::text(") q") }),
    gt::seq({ gt::text("select * from ("), gt::text(base),
              gt::text(") q where rownum <= "),
              gt::text(gt::int_literal(1, 5)) }),
    gt::seq({ gt::text("select * from (select * from ("),
              gt::text(base), gt::text(") q0) q1") }),
  };
  bool has_with = base.rfind("with ", 0) == 0;
  if (!has_with) {
    alternatives.push_back(gt::seq({
      gt::text("with q as ("), gt::text(base), gt::text(") select * from q"),
    }));
  }
  if (allow_union && !has_with)
    alternatives.push_back(gt::seq({
      gt::text(base), gt::text(" union all "), gt::text(base),
    }));
  return gt::render(gt::choice(std::move(alternatives)));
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

// Compose a grammar tree for a self-check query returning 1 on success.
gt::node_ptr oracle_select_one_tree()
{
  gt::node_ptr base = gt::text("select 1 from dual");
  return gt::choice({
    base,
    gt::seq({ gt::text("select * from ("), base, gt::text(") q") }),
    gt::seq({ gt::text("select * from (select * from ("), base,
              gt::text(") q0) q1") }),
    gt::seq({ gt::text("select 1 from dual where rownum <= "),
              gt::text(gt::int_literal(1, 3)) }),
    gt::seq({ gt::text("with q as (select 1 x from dual) select 1 from dual") }),
  });
}

gt::node_ptr oracle_check_tree(const string &condition)
{
  auto core = gt::seq({
    gt::text("select case when ("), gt::text(condition),
    gt::text(") then 1 else 0 end from dual"),
  });
  return gt::choice({
    core,
    gt::seq({ gt::text("select * from ("), core, gt::text(") q") }),
    gt::seq({ gt::text("with q as ("), core, gt::text(") select * from q") }),
    gt::seq({ gt::text("select * from ("), core,
              gt::text(") q where 1 = 1") }),
    gt::seq({ gt::text("select * from ("), core,
              gt::text(") q where rownum <= "),
              gt::text(gt::int_literal(1, 5)) }),
  });
}

struct oracle_package_stmt : prod {
  string text;
  oracle_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_pkg");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    bool replace = oracle_chance(1, 2);
    int mode = oracle_int(0, 3);
    string as_is = oracle_chance(1, 2) ? " as " : " is ";
    vector<gt::node_ptr> spec_body;
    if (mode == 0) {
      spec_body = {
        gt::text("function f return number;"),
      };
    } else if (mode == 1) {
      spec_body = {
        gt::text("gv number := "), gt::text(std::to_string(k)),
        gt::text("; function f return number;"),
      };
    } else {
      spec_body = {
        gt::text("procedure p(x number); function f return number;"),
      };
    }
    vector<gt::node_ptr> body_items;
    if (mode >= 2)
      body_items.push_back(
          gt::text("procedure p(x number) is begin null; end;"));
    if (mode == 1)
      body_items.push_back(gt::text(
          "function f return number is begin return gv; end;"));
    else
      body_items.push_back(gt::seq({
        gt::text("function f return number is begin return "),
        gt::text(std::to_string(k)), gt::text("; end;"),
      }));
    vector<gt::node_ptr> parts = {
      gt::text("create "),
      gt::text(replace ? "or replace " : ""),
      gt::text("package "), gt::text(name), gt::text(as_is),
      gt::seq(std::move(spec_body)),
      gt::text(" end;"),
      gt::text(" create or replace package body "),
      gt::text(name), gt::text(" is "),
      gt::seq(std::move(body_items)),
      gt::text(" end;"),
    };
    if (mode >= 2) {
      long long call_arg = oracle_int64_range(-1000000LL, 1000000LL);
      parts.push_back(gt::seq({
        gt::text(" call "), gt::text(name), gt::text(".p("),
        gt::text(std::to_string(call_arg)), gt::text(");"),
      }));
    }
    parts.push_back(oracle_check_tree(
        name + ".f() = " + std::to_string(k)));
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_body_stmt : prod {
  string text;
  oracle_package_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_pkgb");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long delta = oracle_int64_range(-1000000LL, 1000000LL);
    long long expected = k;
    bool with_arg = oracle_chance(1, 2);
    string as_is = oracle_chance(1, 2) ? "as" : "is";
    vector<gt::node_ptr> body_items;
    if (with_arg)
      body_items.push_back(gt::seq({
        gt::text("function f(x number) return number "),
        gt::text(as_is), gt::text(" begin return x + "),
        gt::text(std::to_string(delta)), gt::text("; end;"),
      }));
    else
      body_items.push_back(gt::seq({
        gt::text("function f return number "),
        gt::text(as_is), gt::text(" begin return gv; end;"),
      }));
    vector<gt::node_ptr> parts = {
      gt::text("create or replace package "), gt::text(name),
      gt::text(" as "),
    };
    if (with_arg)
      parts.push_back(gt::text("function f(x number) return number;"));
    else
      parts.push_back(gt::seq({
        gt::text("gv number := "), gt::text(std::to_string(k)),
        gt::text("; function f return number;"),
      }));
    parts.push_back(gt::text(" end; create or replace package body "));
    parts.push_back(gt::text(name));
    parts.push_back(gt::text(" as "));
    parts.push_back(gt::seq(std::move(body_items)));
    parts.push_back(gt::text(" end;"));
    if (with_arg) {
      long long arg = oracle_int64_range(-1000000LL, 1000000LL);
      if (!oracle_add_ll(arg, delta, expected))
        expected = arg;
      parts.push_back(oracle_check_tree(
          name + ".f(" + std::to_string(arg) + ") = " +
          std::to_string(expected)));
    } else {
      parts.push_back(oracle_check_tree(
          name + ".f() = " + std::to_string(expected)));
    }
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct alter_package_stmt : prod {
  string text;
  alter_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_pkg_alt");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    vector<gt::node_ptr> alter_choices = {
      gt::text("noneditionable"),
      gt::text("editionable"),
    };
    // IvorySQL's ora_gram.y accepts editionable/noneditionable but rejects
    // ALTER PACKAGE ... COMPILE forms (42601), even though real Oracle accepts
    // them.  Keep compile variants in the official Oracle generator only.
    if (!oracle_live_catalog_active(s)) {
      alter_choices.push_back(gt::text("compile"));
      alter_choices.push_back(gt::text("compile body"));
      alter_choices.push_back(gt::text("compile specification"));
    }
    vector<gt::node_ptr> parts = {
      gt::text("create or replace package "), gt::text(name),
      gt::text(" as function f return number; end;"),
      gt::text(" create or replace package body "), gt::text(name),
      gt::text(" as function f return number is begin return "),
      gt::text(std::to_string(k)), gt::text("; end; end;"),
      gt::text(" alter package "), gt::text(name), gt::text(" "),
      gt::choice(std::move(alter_choices)),
      gt::text(";"),
      oracle_check_tree(name + ".f() = " + std::to_string(k)),
    };
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_type_body_stmt : prod {
  string text;
  oracle_type_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_objt");
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    bool with_arg = oracle_chance(1, 2);
    bool replace = oracle_chance(1, 2);
    vector<gt::node_ptr> spec_items = {
      gt::text("v number"),
    };
    if (with_arg) {
      spec_items.push_back(gt::text(
          ", member function f(x number) return number"));
      spec_items.push_back(gt::text(", member procedure p"));
    } else {
      spec_items.push_back(gt::text(", member function f return number"));
    }
    vector<gt::node_ptr> body_items;
    if (with_arg) {
      body_items.push_back(gt::text(
          "member function f(x number) return number is"
          " begin return v + x; end;"));
      body_items.push_back(gt::text(
          " member procedure p is begin null; end; end;"));
    } else {
      body_items.push_back(gt::text(
          "member function f return number is begin return v; end; end;"));
    }
    vector<gt::node_ptr> parts = {
      gt::text("create "),
      gt::text(replace ? "or replace " : ""),
      gt::text("type "), gt::text(name), gt::text(" as object ("),
      gt::seq(std::move(spec_items)),
      gt::text("); create or replace type body "),
      gt::text(name), gt::text(" as "),
      gt::seq(std::move(body_items)),
    };
    if (with_arg) {
      long long x = oracle_int64_range(-1000000LL, 1000000LL);
      long long expected = k;
      if (!oracle_add_ll(k, x, expected))
        expected = k;
      parts.push_back(oracle_check_tree(
          name + "(" + std::to_string(k) + ").f(" +
          std::to_string(x) + ") = " + std::to_string(expected)));
    } else {
      parts.push_back(oracle_check_tree(
          name + "(" + std::to_string(k) + ").f() = " +
          std::to_string(k)));
    }
    text = render_grammar(gt::seq(std::move(parts)));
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
  if (n == "bytea" || n == "blob") {
    if (oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_raw"))
      return "utl_raw.cast_to_raw(" +
             oracle_sql_string(oracle_random_text(false, true)) + ")";
    return "hextoraw('" + oracle_random_hex(
        static_cast<size_t>(oracle_int(1, 24))) + "')";
  }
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
    if (!oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_varchar2"))
      return oracle_str_leaf(ascii_only);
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
    if (!oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_raw"))
      return oracle_raw_leaf();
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
    if (!oracle_pkg_member_available(nullptr, "utl_raw", "substr"))
      return oracle_raw_leaf();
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
    if (!oracle_pkg_member_available(nullptr, "utl_encode", "base64_encode") ||
        !oracle_pkg_member_available(nullptr, "utl_encode", "base64_decode"))
      return oracle_raw_leaf();
    oracle_rand_expr a = oracle_raw_expr(depth - 1);
    oracle_rand_expr e;
    e.sql = "utl_encode.base64_decode(utl_encode.base64_encode(" + a.sql +
            "))";
    e.val = a.val;
    return e;
  }
  default: {
    if (!oracle_pkg_member_available(nullptr, "utl_raw", "concat"))
      return oracle_raw_leaf();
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
    if (e.val.text.empty()) {
      if (oracle_pkg_member_available(nullptr, "utl_raw", "length"))
        return "coalesce(utl_raw.length(" + e.sql + "), 0) = 0";
      return "coalesce(length(rawtohex(" + e.sql + ")), 0) = 0";
    }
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
    if (oracle_pkg_member_available(nullptr, "utl_raw", "length") &&
        oracle_chance(1, 2))
      return "utl_raw.length(" + e.sql + ") = " +
             to_string(e.val.text.size());
    if (oracle_chance(1, 2))
      return "length(rawtohex(" + e.sql + ")) = " +
             to_string(2 * e.val.text.size());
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
    if (!oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_raw")) {
      oracle_rand_expr e = oracle_str_expr(depth - 1, false);
      return oracle_expr_matches_value(e);
    }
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
  string text;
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
    vector<gt::node_ptr> args;
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        args.push_back(gt::text(", "));
      gt::node_ptr raw = gt::text(parms[i]);
      gt::node_ptr cast = gt::seq({
        gt::text("cast("), raw, gt::text(" as "),
        gt::text(pp->argtypes[i]->name), gt::text(")"),
      });
      args.push_back(gt::choice({ raw, cast, cast }));
    }
    vector<gt::node_ptr> parts = {
      gt::text("call "), gt::text(pp->ident()), gt::text("("),
      gt::seq(std::move(args)), gt::text(")"),
    };
    if (checked) {
      parts.push_back(gt::seq({
        gt::text("; call "), gt::text(pkg), gt::text(".p_state_set("),
        gt::text(std::to_string(state_value)), gt::text(");"),
      }));
      parts.push_back(oracle_check_tree(
          pkg + ".f_state_get() = " + std::to_string(state_value)));
    }
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return checked; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_block_stmt : prod {
  string text;
  oracle_plsql_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long init = oracle_int64_range(-1000000LL, 1000000LL);
    long long expected = init;
    vector<gt::node_ptr> op_nodes;
    int nops = oracle_int(2, 5);
    for (int i = 0; i < nops; ++i) {
      long long cand = expected;
      switch (oracle_int(0, 7)) {
      case 0: {
        long long d = oracle_int64_range(-100000LL, 100000LL);
        if (oracle_add_ll(expected, d, cand)) {
          op_nodes.push_back(gt::seq({
            gt::text(" v := v + "), gt::text(std::to_string(d)),
            gt::text(";"),
          }));
          expected = cand;
        }
        break;
      }
      case 1: {
        long long d = oracle_int64_range(-100000LL, 100000LL);
        if (oracle_add_ll(expected, -d, cand)) {
          op_nodes.push_back(gt::seq({
            gt::text(" v := v - "), gt::text(std::to_string(d)),
            gt::text(";"),
          }));
          expected = cand;
        }
        break;
      }
      case 2: {
        long long d = oracle_int64_range(-5LL, 5LL);
        if (oracle_mul_ll(expected, d, cand)) {
          op_nodes.push_back(gt::seq({
            gt::text(" v := v * "), gt::text(std::to_string(d)),
            gt::text(";"),
          }));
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
        op_nodes.push_back(gt::choice({
          gt::seq({
            gt::text(" if v > "), gt::text(std::to_string(threshold)),
            gt::text(" then v := v + "), gt::text(std::to_string(d)),
            gt::text("; else v := v - "), gt::text(std::to_string(d)),
            gt::text("; end if;"),
          }),
          gt::seq({
            gt::text(" if "), gt::text(std::to_string(threshold)),
            gt::text(" < v then v := v + "), gt::text(std::to_string(d)),
            gt::text("; else v := v - "), gt::text(std::to_string(d)),
            gt::text("; end if;"),
          }),
        }));
        expected = nv;
        break;
      }
      case 4: {
        int n = oracle_int(1, 8);
        long long d = oracle_int64_range(-10000LL, 10000LL);
        long long delta, nv;
        if (!oracle_mul_ll(n, d, delta) || !oracle_add_ll(expected, delta, nv))
          break;
        op_nodes.push_back(gt::seq({
          gt::text(" for "), gt::text(gt::identifier("i", 8)),
          gt::text(" in 1.."), gt::text(std::to_string(n)),
          gt::text(" loop v := v + "), gt::text(std::to_string(d)),
          gt::text("; end loop;"),
        }));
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
        op_nodes.push_back(gt::seq({
          gt::text(" while v > "), gt::text(std::to_string(threshold)),
          gt::text(" loop v := v - "), gt::text(std::to_string(step)),
          gt::text("; end loop;"),
        }));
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
        op_nodes.push_back(gt::seq({
          gt::text(" case when v = "), gt::text(std::to_string(threshold)),
          gt::text(" then v := v + "), gt::text(std::to_string(d)),
          gt::text("; else v := v - "), gt::text(std::to_string(d)),
          gt::text("; end case;"),
        }));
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
        op_nodes.push_back(gt::seq({
          gt::text(" if v > "), gt::text(std::to_string(threshold)),
          gt::text(" then v := v - "), gt::text(std::to_string(d)),
          gt::text("; else v := v + "), gt::text(std::to_string(d)),
          gt::text("; end if;"),
        }));
        expected = nv;
        break;
      }
      }
    }
    vector<gt::node_ptr> decls = {
      gt::text("declare v number := "), gt::text(std::to_string(init)),
      gt::text("; e exception;"),
    };
    if (oracle_chance(1, 3)) {
      decls.push_back(gt::seq({
        gt::text(gt::identifier("n", 10)),
        gt::text(" number := "),
        gt::text(std::to_string(oracle_int64_range(-1000, 1000))),
        gt::text(";"),
      }));
    }
    decls.push_back(gt::text(" begin"));
    for (auto &op : op_nodes)
      decls.push_back(op);
    decls.push_back(gt::text(" if v <> "));
    decls.push_back(gt::text(std::to_string(expected)));
    decls.push_back(gt::text(" then raise e; end if; end;"));
    decls.push_back(oracle_select_one_tree());
    text = render_grammar(gt::seq(std::move(decls)));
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
    string cur = gt::identifier("c", 12);
    string rec = gt::identifier("r", 12);
    string par = gt::identifier("p", 12);
    string lit = std::to_string(k);
    string lit2 = std::to_string(k2);
    int total = (int)(k + k2);
    gt::node_ptr branch0 = gt::seq({
      gt::text("declare cursor "), gt::text(cur),
      gt::text(" is select "), gt::text(lit), gt::text(" as x from dual; e exception;"),
      gt::text(" begin for "), gt::text(rec), gt::text(" in "),
      gt::text(cur), gt::text(" loop if "), gt::text(rec),
      gt::text(".x <> "), gt::text(lit),
      gt::text(" then raise e; end if; end loop; end;"),
      oracle_select_one_tree(),
    });
    gt::node_ptr branch1 = gt::seq({
      gt::text("declare cursor "), gt::text(cur),
      gt::text(" is select "), gt::text(lit), gt::text(" as x from dual"),
      gt::text(" union all select "), gt::text(lit2),
      gt::text(" as x from dual; cnt integer := 0; sm number := 0; e exception;"),
      gt::text(" begin for "), gt::text(rec), gt::text(" in "),
      gt::text(cur), gt::text(" loop cnt := cnt + 1; sm := sm + "),
      gt::text(rec), gt::text(".x; end loop; if cnt <> 2 or sm <> "),
      gt::text(std::to_string(total)),
      gt::text(" then raise e; end if; end;"),
      oracle_select_one_tree(),
    });
    gt::node_ptr branch2 = gt::seq({
      gt::text("declare cursor "), gt::text(cur),
      gt::text("("), gt::text(par), gt::text(" number) is select "),
      gt::text(par), gt::text(" as x from dual; e exception; begin for "),
      gt::text(rec), gt::text(" in "), gt::text(cur), gt::text("("),
      gt::text(lit), gt::text(") loop if "), gt::text(rec),
      gt::text(".x <> "), gt::text(lit),
      gt::text(" then raise e; end if; end loop; end;"),
      oracle_select_one_tree(),
    });
    gt::node_ptr branch3 = gt::seq({
      gt::text("declare "), gt::text(cur),
      gt::text(" sys_refcursor; v number; e exception; begin open "),
      gt::text(cur), gt::text(" for select "), gt::text(lit),
      gt::text(" as x from dual; fetch "), gt::text(cur),
      gt::text(" into v; close "), gt::text(cur),
      gt::text("; if v <> "), gt::text(lit),
      gt::text(" then raise e; end if; end;"),
      oracle_select_one_tree(),
    });
    vector<gt::node_ptr> branches = { branch0, branch1, branch2 };
    if (oracle_type_available(s, "sys_refcursor"))
      branches.push_back(branch3);
    text = render_grammar(gt::choice(std::move(branches)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_function_stmt : prod {
  string text;
  oracle_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_ofn");
    string clause = oracle_chance(1, 2) ? " as " : " is ";
    bool deterministic = oracle_chance(1, 4);
    int mode = oracle_int(0, 2);
    vector<gt::node_ptr> parts = {
      gt::text("create "),
      gt::text(oracle_chance(1, 2) ? "or replace " : ""),
    };
    if (mode == 0) {
      long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
      parts.push_back(gt::seq({
        gt::text("function "), gt::text(name), gt::text(" return number"),
        gt::text(clause), gt::text("begin return "),
        gt::text(std::to_string(k)), gt::text("; end;"),
      }));
      parts.push_back(oracle_check_tree(
          name + "() = " + std::to_string(k)));
    } else if (mode == 1) {
      long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
      long long x = oracle_int64_range(-1000000LL, 1000000LL);
      long long expected;
      if (!oracle_add_ll(x, k, expected))
        expected = k;
      parts.push_back(gt::seq({
        gt::text("function "), gt::text(name),
        gt::text("(x number) return number "),
        gt::text(deterministic ? "deterministic " : ""),
        gt::text(clause), gt::text("begin return x + "),
        gt::text(std::to_string(k)), gt::text("; end;"),
      }));
      parts.push_back(oracle_check_tree(
          name + "(" + std::to_string(x) + ") = " +
          std::to_string(expected)));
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
      parts.push_back(gt::seq({
        gt::text("function "), gt::text(name),
        gt::text("(x number, y number) return number "),
        gt::text(deterministic ? "deterministic " : ""),
        gt::text(clause), gt::text("begin return x * y + "),
        gt::text(std::to_string(k)), gt::text("; end;"),
      }));
      parts.push_back(oracle_check_tree(
          name + "(" + std::to_string(x) + ", " +
          std::to_string(y) + ") = " + std::to_string(expected)));
    }
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_procedure_stmt : prod {
  string text;
  oracle_procedure_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_opro");
    int nargs = oracle_int(1, 2);
    vector<gt::node_ptr> param_nodes, value_nodes;
    string var1 = gt::identifier("x", 12);
    if (nargs == 1) {
      int kind = oracle_int(0, 1);
      if (kind == 0) {
        param_nodes.push_back(gt::seq({
          gt::text(var1),
          gt::text(oracle_chance(1, 2) ? " in number" : " number"),
        }));
        value_nodes.push_back(gt::text(
            std::to_string(oracle_int64_range(-1000000LL, 1000000LL))));
      } else {
        param_nodes.push_back(gt::seq({
          gt::text(var1),
          gt::text(oracle_chance(1, 2) ? " in varchar2" : " varchar2"),
        }));
        value_nodes.push_back(gt::text(oracle_sql_string(
            oracle_random_text(false, false))));
      }
    } else {
      string var2 = gt::identifier("y", 12);
      param_nodes.push_back(gt::seq({
        gt::text(var1),
        gt::text(oracle_chance(1, 2) ? " in number" : " number"),
      }));
      param_nodes.push_back(gt::text(", "));
      param_nodes.push_back(gt::seq({
        gt::text(var2),
        gt::text(oracle_chance(1, 2) ? " in varchar2" : " varchar2"),
      }));
      value_nodes.push_back(gt::text(
          std::to_string(oracle_int64_range(-1000000LL, 1000000LL))));
      value_nodes.push_back(gt::text(", "));
      value_nodes.push_back(gt::text(oracle_sql_string(
          oracle_random_text(false, false))));
    }
    vector<gt::node_ptr> body_choices = {
      gt::text(" as begin null; end;"),
      gt::text(" is begin null; end;"),
      gt::text(" as begin null; exception when others then null; end;"),
      gt::text(" is begin null; exception when others then null; end;"),
    };
    vector<gt::node_ptr> parts = {
      gt::text("create "),
      gt::text(oracle_chance(1, 2) ? "or replace " : ""),
      gt::text("procedure "), gt::text(name),
      gt::text("("), gt::seq(std::move(param_nodes)), gt::text(") "),
      gt::choice(std::move(body_choices)),
      gt::text(" call "), gt::text(name), gt::text("("),
      gt::seq(std::move(value_nodes)), gt::text(");"),
      oracle_select_one_tree(),
    };
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_overload_stmt : prod {
  string text;
  oracle_package_overload_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_pkgo");
    long long k = oracle_int64_range(-1000000LL, 1000000LL);
    long long x = oracle_int64_range(-1000000LL, 1000000LL);
    long long expected;
    if (!oracle_add_ll(x, k, expected))
      expected = k;
    string sarg = oracle_random_text(false, false);
    if (sarg.empty())
      sarg = "abc";
    sarg = sarg.substr(0, static_cast<size_t>(oracle_int(1, 30)));
    string sarg_sql = oracle_sql_string(sarg);
    vector<gt::node_ptr> spec_items = {
      gt::text("function f(x number) return number;"),
      gt::text("function f(x varchar2) return varchar2;"),
      gt::text("procedure p(x number);"),
    };
    vector<gt::node_ptr> body_items = {
      gt::seq({
        gt::text("function f(x number) return number as begin return x + "),
        gt::text(std::to_string(k)), gt::text("; end;"),
      }),
      gt::text("function f(x varchar2) return varchar2 as begin return x; end;"),
      gt::text("procedure p(x number) as begin null; end;"),
    };
    vector<gt::node_ptr> parts = {
      gt::text("create or replace package "), gt::text(name),
      gt::text(" as "), gt::seq(std::move(spec_items)), gt::text(" end;"),
      gt::text(" create or replace package body "), gt::text(name),
      gt::text(" as "), gt::seq(std::move(body_items)), gt::text(" end;"),
      oracle_check_tree(
          name + ".f(" + std::to_string(x) + ") = " +
          std::to_string(expected) + " and " + name + ".f(" +
          sarg_sql + ") = " + sarg_sql),
    };
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_select_into_stmt : prod {
  string text;
  oracle_select_into_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "t";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 30)));
    string toks = oracle_sql_string(tok);
    bool no_row = oracle_chance(2, 3);
    bool two_cols = oracle_chance(1, 2);
    string var1 = gt::identifier("v", 12);
    string var2 = gt::identifier("a", 12);
    string var3 = gt::identifier("b", 12);
    string exc = gt::identifier("e", 12);
    string found = gt::identifier("found", 12);
    string false_cond = oracle_pick({ "1 = 0", "2 < 1", "1 = 2",
                                      "rownum > 1" });
    string true_cond = oracle_pick({ "", " where 1 = 1",
                                     " where rownum <= 1" });
    vector<gt::node_ptr> parts = { gt::text("declare ") };
    if (two_cols) {
      parts.push_back(gt::seq({
        gt::text(var2), gt::text(" number; "), gt::text(var3),
        gt::text(" varchar2(100); "),
      }));
    } else {
      parts.push_back(gt::seq({
        gt::text(var1), gt::text(" number; "),
      }));
    }
    parts.push_back(gt::seq({
      gt::text(exc), gt::text(" exception; "),
    }));
    if (no_row)
      parts.push_back(gt::seq({
        gt::text(found), gt::text(" boolean := false; "),
      }));
    parts.push_back(gt::text("begin "));
    if (no_row) {
      parts.push_back(gt::text("begin select "));
      parts.push_back(gt::text(std::to_string(k)));
      if (two_cols)
        parts.push_back(gt::seq({ gt::text(", "), gt::text(toks) }));
      parts.push_back(gt::text(" into "));
      parts.push_back(gt::text(two_cols ? var2 : var1));
      if (two_cols)
        parts.push_back(gt::seq({ gt::text(", "), gt::text(var3) }));
      parts.push_back(gt::text(" from dual where "));
      parts.push_back(gt::text(false_cond));
      parts.push_back(gt::seq({
        gt::text("; exception when no_data_found then "),
        gt::text(found), gt::text(" := true; end; if not "),
        gt::text(found), gt::text(" then raise "), gt::text(exc),
        gt::text("; end if; end; "),
      }));
      parts.push_back(oracle_select_one_tree());
    } else {
      parts.push_back(gt::text("begin select "));
      parts.push_back(gt::text(std::to_string(k)));
      if (two_cols)
        parts.push_back(gt::seq({ gt::text(", "), gt::text(toks) }));
      parts.push_back(gt::text(" into "));
      parts.push_back(gt::text(two_cols ? var2 : var1));
      if (two_cols)
        parts.push_back(gt::seq({ gt::text(", "), gt::text(var3) }));
      parts.push_back(gt::text(" from dual"));
      parts.push_back(gt::text(true_cond));
      parts.push_back(gt::text("; if "));
      parts.push_back(gt::text(two_cols ? var2 : var1));
      parts.push_back(gt::text(" <> "));
      parts.push_back(gt::text(std::to_string(k)));
      if (two_cols) {
        parts.push_back(gt::seq({
          gt::text(" or "), gt::text(var3), gt::text(" <> "),
          gt::text(toks),
        }));
      }
      parts.push_back(gt::seq({
        gt::text(" then raise "), gt::text(exc),
        gt::text("; end if; end; end; "),
      }));
      parts.push_back(oracle_select_one_tree());
    }
    text = render_grammar(gt::seq(std::move(parts)));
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
        gt::node_ptr row = gt::choice({
          gt::text("select 1 v from dual"),
          gt::text("select 1 from dual"),
          gt::text("select 1 as v from dual where 1 = 1"),
        });
        string src = gt::render(gt::repeat(row, " union all ", rows, rows));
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
    // Self-check queries must return exactly one row; a UNION ALL wrapper would
    // duplicate the row and turn a passing check into a spurious mismatch.
    text = oracle_vary_select(q, false);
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
  string text;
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
    vector<gt::node_ptr> args;
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        args.push_back(gt::text(", "));
      gt::node_ptr raw = gt::text(parms[i]);
      gt::node_ptr cast = gt::seq({
        gt::text("cast("), raw, gt::text(" as "),
        gt::text(pp->argtypes[i]->name), gt::text(")"),
      });
      args.push_back(gt::choice({ raw, cast, cast }));
    }
    vector<gt::node_ptr> parts = {
      gt::text("begin "), gt::text(pp->ident()), gt::text("("),
      gt::seq(std::move(args)), gt::text(");"),
    };
    if (checked) {
      parts.push_back(gt::seq({
        gt::text(" "), gt::text(pkg), gt::text(".p_state_set("),
        gt::text(std::to_string(state_value)), gt::text(");"),
      }));
    }
    parts.push_back(gt::text(" end; "));
    if (checked) {
      parts.push_back(oracle_check_tree(
          pkg + ".f_state_get() = " + std::to_string(state_value)));
    } else {
      parts.push_back(oracle_select_one_tree());
    }
    text = render_grammar(gt::seq(std::move(parts)));
  }
  bool result_checked() const override { return checked; }
  virtual void out(ostream &out) { out << text; }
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
    string lo = std::to_string(a), hi = std::to_string(b);
    string lens = std::to_string(len);
    struct random_item {
      const char *member;
      gt::node_ptr expr;
      int kind;
    };
    vector<random_item> items = {
      { "normal", gt::text("dbms_random.normal()"), 0 },
      { "random", gt::text("dbms_random.random()"), 0 },
      { "value", gt::text("dbms_random.value()"), 2 },
      { "value",
        gt::seq({ gt::text("dbms_random.value("), gt::text(lo), gt::text(", "),
                  gt::text(hi), gt::text(")") }), 3 },
      { "value",
        gt::seq({ gt::text("cast(dbms_random.value("), gt::text(lo),
                  gt::text(", "), gt::text(hi),
                  gt::text(") as number(28,8))") }), 3 },
      { "string",
        gt::seq({ gt::text("dbms_random.string('"), gt::text(opt1),
                  gt::text("', "), gt::text(lens), gt::text(")") }), 4 },
    };
    vector<gt::node_ptr> conds;
    for (auto &item : items) {
      if (!oracle_pkg_member_available(s, "dbms_random", item.member))
        continue;
      if (item.kind == 0) {
        conds.push_back(gt::seq({
          gt::text("(select count(*) from (select "), item.expr,
          gt::text(" v from dual) where v is not null) = 1"),
        }));
      } else if (item.kind == 2) {
        conds.push_back(gt::seq({
          gt::text("(select count(*) from (select "), item.expr,
          gt::text(" v from dual) where v >= 0 and v <= 1) = 1"),
        }));
      } else if (item.kind == 3) {
        conds.push_back(gt::seq({
          gt::text("(select count(*) from (select "), item.expr,
          gt::text(" v from dual) where v >= "), gt::text(lo),
          gt::text(" and v <= "), gt::text(hi), gt::text(") = 1"),
        }));
      } else {
        conds.push_back(gt::seq({
          gt::text("length("), item.expr, gt::text(") = "), gt::text(lens),
        }));
      }
    }
    if (conds.empty())
      throw runtime_error("dbms_random has no callable members");
    string cond = gt::render(gt::choice(std::move(conds)));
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
    int similarity = oracle_edit_distance_similarity(w1, w2);
    int dist = oracle_levenshtein(w1, w2);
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
    bool has_bt = oracle_pkg_member_available(
        s, "dbms_utility", "format_error_backtrace");
    bool has_stack = oracle_pkg_member_available(
        s, "dbms_utility", "format_error_stack");
    bool has_edit =
        oracle_pkg_member_available(s, "utl_match", "edit_distance");
    bool has_sim = oracle_pkg_member_available(
        s, "utl_match", "edit_distance_similarity");
    bool has_jaro =
        oracle_pkg_member_available(s, "utl_match", "jaro_winkler");
    bool has_escape = oracle_pkg_member_available(s, "utl_url", "escape");
    bool has_unescape = oracle_pkg_member_available(s, "utl_url", "unescape");
    vector<gt::node_ptr> cond_nodes;
    if (has_bt)
      cond_nodes.push_back(
          gt::text(oracle_check_is_null("dbms_utility.format_error_backtrace()")));
    if (has_edit && has_sim)
      cond_nodes.push_back(gt::choice({
        gt::text(oracle_check_equal(
            "utl_match.edit_distance(" + w1s + ", " + w2s + ")",
            std::to_string(dist))),
        gt::text(oracle_check_equal(
            "utl_match.edit_distance_similarity(" + w1s + ", " + w2s + ")",
            std::to_string(similarity))),
      }));
    else if (has_edit)
      cond_nodes.push_back(gt::text(oracle_check_equal(
          "utl_match.edit_distance(" + w1s + ", " + w2s + ")",
          std::to_string(dist))));
    if (has_escape && has_unescape)
      cond_nodes.push_back(gt::choice({
        gt::text(oracle_check_string(
            "utl_url.escape(" + oracle_sql_string(uraw) + ")", uesc)),
        gt::text(oracle_check_string(
            "utl_url.unescape(" + oracle_sql_string(uesc) + ", 'UTF8')",
            uraw)),
      }));
    else if (has_escape)
      cond_nodes.push_back(gt::text(oracle_check_string(
          "utl_url.escape(" + oracle_sql_string(uraw) + ")", uesc)));
    else if (has_unescape)
      cond_nodes.push_back(gt::text(oracle_check_string(
          "utl_url.unescape(" + oracle_sql_string(uesc) + ", 'UTF8')",
          uraw)));
    if (has_stack)
      cond_nodes.push_back(
          gt::text(oracle_check_is_null("dbms_utility.format_error_stack()")));
    if (has_edit)
      cond_nodes.push_back(gt::text(oracle_check_equal(
          "utl_match.edit_distance(" + w1s + ", " + w1s + ")", "0")));
    if (has_jaro)
      cond_nodes.push_back(gt::text(oracle_check_string(
          "to_char(utl_match.jaro_winkler('abc', 'abc'))", "1.0E+000")));
    if (has_sim && has_unescape)
      cond_nodes.push_back(gt::choice({
        gt::text(oracle_check_equal(
            "utl_match.edit_distance_similarity(" + w1s + ", " + w2s + ")",
            std::to_string(similarity))),
        gt::text(oracle_check_string(
            "utl_url.unescape(" + oracle_sql_string(uesc) + ", 'UTF8')",
            uraw)),
      }));
    if (cond_nodes.empty())
      throw runtime_error("diagnostic package members are unavailable");
    gt::node_ptr pick_cond = gt::choice(std::move(cond_nodes));
    vector<gt::node_ptr> composed;
    composed.push_back(pick_cond);
    if (has_edit && has_stack)
      composed.push_back(gt::seq({
        gt::text(oracle_check_equal(
            "utl_match.edit_distance(" + w1s + ", " + w2s + ")",
            std::to_string(dist))),
        gt::text(" and "),
        gt::text(oracle_check_is_null("dbms_utility.format_error_stack()")),
      }));
    if (has_escape && has_edit)
      composed.push_back(gt::seq({
        gt::text(oracle_check_string(
            "utl_url.escape(" + oracle_sql_string(uraw) + ")", uesc)),
        gt::text(" and "),
        gt::text(oracle_check_equal(
            "utl_match.edit_distance(" + w1s + ", " + w1s + ")", "0")),
      }));
    string cond = gt::render(gt::choice(std::move(composed)));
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
    string hex = oracle_ascii_hex(tok);
    bool can_cast_raw =
        oracle_pkg_member_available(s, "utl_raw", "cast_to_raw");
    bool can_cast_varchar2 =
        oracle_pkg_member_available(s, "utl_raw", "cast_to_varchar2");
    bool can_b64_encode =
        oracle_pkg_member_available(s, "utl_encode", "base64_encode");
    bool can_b64_decode =
        oracle_pkg_member_available(s, "utl_encode", "base64_decode");
    bool can_raw_length =
        oracle_pkg_member_available(s, "utl_raw", "length");
    bool can_bit_and =
        oracle_pkg_member_available(s, "utl_raw", "bit_and");
    vector<gt::node_ptr> raw_choices;
    if (can_cast_raw)
      raw_choices.push_back(
          gt::seq({ gt::text("utl_raw.cast_to_raw("), gt::text(val),
                    gt::text(")") }));
    raw_choices.push_back(
        gt::seq({ gt::text("hextoraw('"), gt::text(hex), gt::text("')") }));
    gt::node_ptr raw = gt::choice(std::move(raw_choices));
    vector<gt::node_ptr> conds;
    conds.push_back(gt::seq({
      gt::text("rawtohex("), raw, gt::text(") = '"), gt::text(hex),
      gt::text("'"),
    }));
    if (can_cast_varchar2)
      conds.push_back(gt::seq({
        gt::text("utl_raw.cast_to_varchar2("), raw, gt::text(") = "),
        gt::text(val),
      }));
    if (can_b64_encode)
      conds.push_back(gt::seq({
        gt::text("rawtohex(utl_encode.base64_encode("), raw,
        gt::text(")) = '"), gt::text(oracle_base64_hex(tok)), gt::text("'"),
      }));
    if (can_b64_encode && can_b64_decode)
      conds.push_back(gt::seq({
        gt::text("rawtohex(utl_encode.base64_decode(utl_encode.base64_encode("),
        raw, gt::text("))) = '"), gt::text(hex), gt::text("'"),
      }));
    if (can_raw_length)
      conds.push_back(gt::seq({
        gt::text("utl_raw.length("), raw, gt::text(") = "),
        gt::text(std::to_string(tok.size())),
      }));
    if (can_bit_and)
      conds.push_back(gt::seq({
        gt::text("rawtohex(utl_raw.bit_and("), raw, gt::text(", "), raw,
        gt::text(")) = '"), gt::text(hex), gt::text("'"),
      }));
    string cond = gt::render(gt::choice(std::move(conds)));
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
    string ks = std::to_string(k);
    string ts = oracle_sql_string(tok);
    vector<gt::node_ptr> calls;
    auto add_call = [&](const char *pkg, const char *member,
                        gt::node_ptr node) {
      if (oracle_pkg_member_available(s, pkg, member))
        calls.push_back(std::move(node));
    };
    add_call("dbms_output", "enable",
             gt::seq({ gt::text("dbms_output.enable("), gt::text(ks),
                       gt::text(")") }));
    add_call("dbms_output", "disable", gt::text("dbms_output.disable()"));
    add_call("dbms_output", "put_line",
             gt::seq({ gt::text("dbms_output.put_line("), gt::text(ts),
                       gt::text(")") }));
    add_call("dbms_output", "put",
             gt::seq({ gt::text("dbms_output.put("), gt::text(ts),
                       gt::text(")") }));
    add_call("dbms_output", "new_line", gt::text("dbms_output.new_line()"));
    add_call("dbms_random", "initialize",
             gt::seq({ gt::text("dbms_random.initialize("), gt::text(ks),
                       gt::text(")") }));
    add_call("dbms_random", "seed",
             gt::seq({ gt::text("dbms_random.seed(cast("), gt::text(ks),
                       gt::text(" as number))") }));
    add_call("dbms_random", "seed",
             gt::seq({ gt::text("dbms_random.seed(cast("), gt::text(ts),
                       gt::text(" as varchar2(12)))") }));
    add_call("dbms_random", "terminate",
             gt::text("dbms_random.terminate()"));
    add_call("dbms_application_info", "set_client_info",
             gt::seq({ gt::text("dbms_application_info.set_client_info("),
                       gt::text(ts), gt::text(")") }));
    add_call("dbms_application_info", "set_action",
             gt::seq({ gt::text("dbms_application_info.set_action("),
                       gt::text(ts), gt::text(")") }));
    add_call("dbms_application_info", "set_module",
             gt::seq({ gt::text("dbms_application_info.set_module("),
                       gt::text(ts), gt::text(", "),
                       gt::text(oracle_sql_string("act_" + tok)),
                       gt::text(")") }));
    add_call("utl_file", "fclose_all", gt::text("utl_file.fclose_all()"));
    if (calls.empty())
      throw runtime_error("no callable safe package members");
    gt::node_ptr chosen = gt::choice(std::move(calls));
    gt::node_ptr call_sql = gt::seq({
      gt::text("call "), chosen, gt::text(";"), oracle_select_one_tree(),
    });
    gt::node_ptr block_sql = gt::seq({
      gt::text("begin "), chosen, gt::text("; end;"), oracle_select_one_tree(),
    });
    text = render_grammar(gt::choice({ call_sql, block_sql }));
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
    string toks = oracle_sql_string(tok);
    string tok2s = oracle_sql_string(tok + "_2");
    int hour = oracle_int(0, 23);
    long long k = oracle_int64_range(1, 100000);
    vector<gt::node_ptr> blocks;
    auto has_members = [&](const char *pkg,
                           std::initializer_list<const char *> members) {
      for (const char *m : members)
        if (!oracle_pkg_member_available(s, pkg, m))
          return false;
      return true;
    };
    if (has_members("dbms_output",
                    { "enable", "put_line", "get_line", "disable" }))
      blocks.push_back(gt::seq({
        gt::text("declare line varchar2(4000); st integer; begin dbms_output.enable("),
        gt::text(std::to_string(k)), gt::text("); dbms_output.put_line("),
        gt::text(toks), gt::text("); dbms_output.get_line(line, st); dbms_output.disable(); end;"),
      }));
    if (oracle_type_available(s, "chararr") &&
        has_members("dbms_output",
                    { "enable", "put_line", "get_lines", "disable" }))
      blocks.push_back(gt::seq({
        gt::text("declare l dbms_output.chararr; n integer := 2; begin dbms_output.enable("),
        gt::text(std::to_string(k)), gt::text("); dbms_output.put_line("),
        gt::text(toks), gt::text("); dbms_output.put_line("), gt::text(tok2s),
        gt::text("); dbms_output.get_lines(l, n); dbms_output.disable(); end;"),
      }));
    if (oracle_pkg_member_available(s, "dbms_utility", "get_time")) {
      bool has_rae =
          oracle_builtin_function_available(s, "raise_application_error");
      blocks.push_back(gt::seq({
        gt::text("declare t1 number; t2 number; exc exception; begin t1 := dbms_utility.get_time();"),
        gt::text(" t2 := dbms_utility.get_time(); if t2 < t1 then "),
        gt::text(has_rae ? "raise_application_error(-20000, 'utility time');"
                         : "raise exc;"),
        gt::text(" end if; end;"),
      }));
    }
    if (oracle_pkg_member_available(s, "dbms_scheduler",
                                    "evaluate_calendar_string"))
      blocks.push_back(gt::seq({
        gt::text("declare d timestamp with time zone; begin dbms_scheduler.evaluate_calendar_string("),
        gt::text("'FREQ=DAILY;BYHOUR="), gt::text(std::to_string(hour)),
        gt::text("', to_timestamp_tz('2024-01-01 00:00:00 +00:00',"),
        gt::text(" 'YYYY-MM-DD HH24:MI:SS TZH:TZM'), "),
        gt::text("to_timestamp_tz('2024-01-01 00:00:00 +00:00',"),
        gt::text(" 'YYYY-MM-DD HH24:MI:SS TZH:TZM'), d); end;"),
      }));
    if (has_members("utl_file", { "is_open", "fclose_all" }))
      blocks.push_back(gt::seq({
        gt::text("declare f utl_file.file_type; b boolean; begin b := "),
        gt::text("utl_file.is_open(f); utl_file.fclose_all(); end;"),
      }));
    if (has_members("dbms_random", { "initialize", "random", "terminate" })) {
      bool has_rae =
          oracle_builtin_function_available(s, "raise_application_error");
      blocks.push_back(gt::seq({
        gt::text("declare v number; exc exception; begin dbms_random.initialize("),
        gt::text(std::to_string(k)),
        gt::text("); v := dbms_random.random(); dbms_random.terminate(); "),
        gt::text(has_rae
                     ? "if v is null then raise_application_error(-20000, 'random'); "
                     : "if v is null then raise exc; "),
        gt::text("end if; end;"),
      }));
    }
    vector<gt::node_ptr> variants;
    if (!blocks.empty())
      variants.push_back(gt::seq({ gt::choice(std::move(blocks)),
                                   gt::text(" "), oracle_select_one_tree() }));
    variants.push_back(gt::seq({
      gt::text("declare dummy number := "), gt::text(gt::int_literal(0, 99)),
      gt::text("; begin null; end; "), oracle_select_one_tree(),
    }));
    text = render_grammar(gt::choice(std::move(variants)));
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
    vector<gt::node_ptr> variants;
    variants.push_back(oracle_conditions_node({
        oracle_check_string(
            "to_char(date '" + date + "', 'YYYY-MM-DD')", date),
        oracle_check_equal(
            "to_number(to_char(cast(" + to_string(k) + " as number)))",
            to_string(k)),
        oracle_check_string(
            "to_char(timestamp '" + ts +
                "', 'YYYY-MM-DD HH24:MI:SS')",
            ts)}));
    variants.push_back(oracle_conditions_node({
        oracle_check_equal("to_number('" + num + "')", num),
        oracle_check_equal("to_number('" + rand_num + "')", rand_num),
        oracle_check_equal(
            "to_number(cast(" + to_string(k) + " as number))",
            to_string(k))}));
    variants.push_back(oracle_conditions_node({
        oracle_check_equal(
            "to_date('" + date + "', 'YYYY-MM-DD')",
            "date '" + date + "'"),
        oracle_check_equal(
            "to_date('" + yyyymmdd + "', 'YYYYMMDD')",
            "date '" + date + "'")}));
    variants.push_back(oracle_conditions_node({
        oracle_check_equal(
            "to_timestamp('" + ts +
                "', 'YYYY-MM-DD HH24:MI:SS')",
            "timestamp '" + ts + "'"),
        oracle_check_string(
            "to_char(sys_extract_utc(to_timestamp_tz('" + ts +
                " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')),"
                " 'YYYY-MM-DD HH24:MI:SS')",
            ts)}));
    variants.push_back(oracle_conditions_node({
        oracle_check_equal(
            "to_date('" + date + "', 'YYYY-MM-DD')",
            "date '" + date + "'"),
        oracle_check_string(
            "to_char(to_date('" + date + "', 'YYYY-MM-DD'), 'YYYY')",
            date.substr(0, 4)),
        oracle_check_equal(
            "to_timestamp('" + ts +
                "', 'YYYY-MM-DD HH24:MI:SS')",
            "timestamp '" + ts + "'")}));
    string cond = gt::render(gt::choice(std::move(variants)));
    text = oracle_check_query_varied({cond});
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
    vector<gt::node_ptr> variants;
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
    variants.push_back(oracle_conditions_node({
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
            to_string(pdate.d))}));
    variants.push_back(oracle_conditions_node({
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
            "timestamp '" + sfts + "'")}));
    {
      int hour = (k2 % 23) + 1;
      char hbuf[8], mbuf[8];
      std::snprintf(hbuf, sizeof(hbuf), "%02d", hour);
      std::snprintf(mbuf, sizeof(mbuf), "%02d", k2);
      variants.push_back(oracle_conditions_node({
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
              "to_dsinterval('0 00:" + string(mbuf) + ":00')")}));
    }
    {
      string target = oracle_next_day(nextdate, 6); /* SUNDAY */
      string ym_suffix = k1 == 12 ? "1-0" : "0-" + to_string(k1);
      variants.push_back(oracle_conditions_node({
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
              "to_yminterval('" + ym_suffix + "')")}));
    }
    string cond = gt::render(gt::choice(std::move(variants)));
    text = oracle_check_query_varied({cond});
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
    vector<gt::node_ptr> variants;
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "case when regexp_like(" + wlit + ", '[0-9]+') then 1 else 0 end",
        digits > 0 ? "1" : "0")}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "case when regexp_like(" + wlit + ", 'A', 'i') then 1 else 0 end",
        upper_a > 0 ? "1" : "0")}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "regexp_substr(" + wlit + ", '[0-9]+')", first_digits)}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "regexp_substr(" + wlit + ", '[0-9]+', 1, 1)", first_digits)}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "regexp_instr(" + wlit + ", '[0-9]+')",
        to_string(first_digit_pos))}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "regexp_instr(" + wlit + ", '[0-9]+', 1, 1)",
        to_string(first_digit_pos))}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "regexp_replace(" + wlit + ", '[0-9]+', 'X')", replaced)}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "regexp_replace(" + wlit + ", '[0-9]+', 'X', 1, 0, 'i')", replaced)}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "regexp_count(" + wlit + ", '[0-9]')", to_string(digits))}));
    string small = oracle_small_number();
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "nvl(cast(null as integer), " + small + ")", small)}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "nvl(cast(" + to_string(k) + " as integer), 7)", to_string(k))}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "nvl2(cast(null as integer), 'a', 'b')", "b")}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "nvl2(cast(" + to_string(k) + " as integer), 'a', 'b')", "a")}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "decode(" + to_string(k) + ", 0, 'a', 1, 'b', 'c')",
        k == 0 ? "a" : (k == 1 ? "b" : "c"))}));
    variants.push_back(oracle_conditions_node({oracle_check_string(
        "decode(null, 0, 'a', 'z')", "z")}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "vsize(" + oracle_sql_string(tok) + ")", to_string(tok.size()))}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "regexp_count(" + wlit + ", '[a-z]')", to_string(lowers))}));
    variants.push_back(oracle_conditions_node({oracle_check_equal(
        "case when regexp_like(" + wlit + ", '[a-z]+') then 1 else 0 end",
        lowers > 0 ? "1" : "0")}));
    string cond = gt::render(gt::choice(std::move(variants)));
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
    bool can_cast_raw =
        oracle_pkg_member_available(s, "utl_raw", "cast_to_raw");
    if (!can_cast_raw)
      throw runtime_error("utl_raw.cast_to_raw is unavailable");
    string raw = "sys.utl_raw.cast_to_raw(" + w1s + ")";
    vector<gt::node_ptr> variants;
    {
      string sub = w1.substr(1, 3);
      string rev = w1;
      std::reverse(rev.begin(), rev.end());
      if (oracle_pkg_member_available(s, "utl_raw", "cast_to_varchar2"))
        variants.push_back(oracle_conditions_node({oracle_check_string(
            "sys.utl_raw.cast_to_varchar2(" + raw + ")", w1)}));
      if (oracle_pkg_member_available(s, "utl_raw", "length"))
        variants.push_back(oracle_conditions_node({oracle_check_equal(
            "sys.utl_raw.length(" + raw + ")", to_string(w1.size()))}));
      if (oracle_pkg_member_available(s, "utl_raw", "substr"))
        variants.push_back(oracle_conditions_node({oracle_check_string(
            "rawtohex(sys.utl_raw.substr(" + raw + ", 2, 3))",
            oracle_ascii_hex(sub))}));
      if (oracle_pkg_member_available(s, "utl_raw", "reverse"))
        variants.push_back(oracle_conditions_node({oracle_check_string(
            "rawtohex(sys.utl_raw.reverse(" + raw + "))",
            oracle_ascii_hex(rev))}));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "rawtohex(" + raw + ")", oracle_ascii_hex(w1))}));
    }
    {
      int dist = oracle_levenshtein(w1, w2);
      int sim = oracle_edit_distance_similarity(w1, w2);
      if (oracle_pkg_member_available(s, "utl_match", "edit_distance"))
        variants.push_back(oracle_conditions_node({oracle_check_equal(
            "sys.utl_match.edit_distance(" + w1s + ", " + w2s + ")",
            to_string(dist))}));
      if (oracle_pkg_member_available(s, "utl_match",
                                      "edit_distance_similarity"))
        variants.push_back(oracle_conditions_node({oracle_check_equal(
            "sys.utl_match.edit_distance_similarity(" + w1s + ", " + w2s + ")",
            to_string(sim))}));
      if (oracle_pkg_member_available(s, "utl_match", "jaro_winkler"))
        variants.push_back(oracle_condition_node(
            "sys.utl_match.jaro_winkler(" + w1s + ", " + w2s +
            ") >= 0 and sys.utl_match.jaro_winkler(" + w1s + ", " + w2s +
            ") <= 1"));
      if (oracle_pkg_member_available(s, "utl_match",
                                      "jaro_winkler_similarity"))
        variants.push_back(oracle_condition_node(
            "sys.utl_match.jaro_winkler_similarity(" + w1s + ", " + w2s +
            ") >= 0 and sys.utl_match.jaro_winkler_similarity(" + w1s +
            ", " + w2s + ") <= 100"));
    }
    {
      bool has_b64e =
          oracle_pkg_member_available(s, "utl_encode", "base64_encode");
      bool has_b64d =
          oracle_pkg_member_available(s, "utl_encode", "base64_decode");
      string enc = oracle_base64_hex(w1);
      if (has_b64e)
        variants.push_back(oracle_conditions_node({oracle_check_string(
            "rawtohex(sys.utl_encode.base64_encode(" + raw + "))", enc)}));
      if (has_b64e && has_b64d &&
          oracle_pkg_member_available(s, "utl_raw", "cast_to_varchar2"))
        variants.push_back(oracle_conditions_node({oracle_check_string(
            "sys.utl_raw.cast_to_varchar2(sys.utl_encode.base64_decode("
            "sys.utl_encode.base64_encode(" + raw + ")))", w1)}));
      if (has_b64e && has_b64d)
        variants.push_back(oracle_conditions_node({oracle_check_string(
            "rawtohex(sys.utl_encode.base64_decode("
            "sys.utl_encode.base64_encode(" + raw + ")))",
            oracle_ascii_hex(w1))}));
    }
    {
      static const char *members[] = { "bit_and", "bit_or", "bit_xor",
                                       "convert" };
      int n = oracle_int(1, 8);
      for (int op = 0; op < 4; ++op) {
        if (!oracle_pkg_member_available(s, "utl_raw", members[op]))
          continue;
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
          variants.push_back(oracle_conditions_node({oracle_check_string(
              "rawtohex(sys.utl_raw.bit_and(" + hx1 + ", " + hx2 + "))",
              oracle_ascii_hex(br))}));
        else if (op == 1)
          variants.push_back(oracle_conditions_node({oracle_check_string(
              "rawtohex(sys.utl_raw.bit_or(" + hx1 + ", " + hx2 + "))",
              oracle_ascii_hex(br))}));
        else if (op == 2)
          variants.push_back(oracle_conditions_node({oracle_check_string(
              "rawtohex(sys.utl_raw.bit_xor(" + hx1 + ", " + hx2 + "))",
              oracle_ascii_hex(br))}));
        else
          variants.push_back(oracle_conditions_node({oracle_check_string(
              "rawtohex(sys.utl_raw.convert(" + raw +
              ", 'US7ASCII', 'US7ASCII'))", oracle_ascii_hex(w1))}));
      }
    }
    string cond = gt::render(gt::choice(std::move(variants)));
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
    vector<gt::node_ptr> variants;
    {
      int start = oracle_int(1, static_cast<int>(word.size()));
      int len = oracle_int(1, 6);
      string sub = word.substr(static_cast<size_t>(start - 1),
                               static_cast<size_t>(len));
      variants.push_back(oracle_conditions_node({oracle_check_equal(
          "instrb(" + ws + ", " + ns + ")", to_string(pos))}));
      variants.push_back(oracle_conditions_node({oracle_check_equal(
          "instrb(" + ws + ", " + ns + ", 1, 2)", to_string(pos2))}));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "substrb(" + ws + ", " + to_string(start) + ", " +
          to_string(len) + ")", sub)}));
    }
    {
      variants.push_back(oracle_condition_node(
          "(to_binary_double('" + to_string(k) + ".5')) = (" +
          to_string(k) + ".5)"));
      variants.push_back(oracle_condition_node(
          "(to_binary_double(cast(" + to_string(k) + " as number))) = (" +
          to_string(k) + ")"));
      variants.push_back(oracle_condition_node(
          "(to_binary_float('" + to_string(k) + ".25')) = (" +
          to_string(k) + ".25)"));
      int nh = oracle_int(1, 16);
      string hex;
      for (int i = 0; i < nh; ++i) {
        static const char hd[] = "0123456789ABCDEF";
        hex += hd[oracle_int(0, 15)];
      }
      string expected_hex = nh % 2 ? "0" + hex : hex;
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "rawtohex(hextoraw('" + hex + "'))", expected_hex)}));
    }
    {
      string date = oracle_date_literal_safe();
      int hh = oracle_int(0, 14);
      int mm = oracle_int(0, 3) * 15;
      char zbuf[16];
      std::snprintf(zbuf, sizeof(zbuf), "%c%02d:%02d",
                    (hh == 0 && mm == 0) || oracle_chance(1, 2) ? '+' : '-',
                    hh, mm);
      string tz(zbuf);
      variants.push_back(oracle_conditions_node({oracle_check_equal(
          "months_between(date '" + date + "', date '" + date + "')",
          "0")}));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "tz_offset('" + tz + "')", tz)}));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "tz_offset('UTC')", "+00:00")}));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "to_char(months_between(date '2024-03-15',"
          " date '2024-02-14'))",
          "1.03225806451612903225806451612903225806")}));
    }
    {
      string val = to_string(oracle_int(2, 999));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "extractvalue(xmltype('<a><b>" + val + "</b></a>'), '/a/b')",
          val)}));
      variants.push_back(oracle_conditions_node({oracle_check_string(
          "extractvalue(updatexml(xmltype('<a><b>1</b></a>'),"
          " '/a/b/text()', '" + val + "'), '/a/b')", val)}));
    }
    string cond = gt::render(gt::choice(std::move(variants)));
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
    string ks = std::to_string(k);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare v dual.dummy%type; r dual%rowtype; n integer := "),
        gt::text(ks), gt::text("; e exception; begin select dummy into v from dual;"),
        gt::text(" select * into r from dual; if v <> r.dummy or v <> 'X' or n <> "),
        gt::text(ks), gt::text(" then raise e; end if; end;"),
      }),
      gt::text("declare r dual%rowtype; e exception; begin select * into r from dual;"
               " if r.dummy <> 'X' then raise e; end if; end;"),
      gt::text("declare r dual%rowtype; v dual.dummy%type; e exception; begin"
               " select * into r from dual; v := r.dummy;"
               " if v <> 'X' or r.dummy <> 'X' then raise e; end if; end;"),
    };
    gt::node_ptr block_choice = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block_choice, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare dummy number := "), gt::text(gt::int_literal(0, 99)),
        gt::text("; begin null; end; "), block_choice, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    string ks = std::to_string(k);
    string date = oracle_date_literal_safe();
    string rt = gt::identifier("rt", 20);
    string rname = gt::identifier("r", 20);
    string r2name = gt::identifier("r2", 20);
    string dt = gt::identifier("d", 16);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare type "), gt::text(rt),
        gt::text(" is record (a integer, b varchar2(20)); "),
        gt::text(rname), gt::text(" "), gt::text(rt),
        gt::text("; e exception; begin "), gt::text(rname), gt::text(".a := "),
        gt::text(ks), gt::text("; "), gt::text(rname), gt::text(".b := "),
        gt::text(toks), gt::text("; if "), gt::text(rname), gt::text(".a <> "),
        gt::text(ks), gt::text(" or "), gt::text(rname), gt::text(".b <> "),
        gt::text(toks), gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare type "), gt::text(rt),
        gt::text(" is record (a integer, b varchar2(20), c date); "),
        gt::text(rname), gt::text(" "), gt::text(rt),
        gt::text("; e exception; begin "), gt::text(rname), gt::text(".a := "),
        gt::text(ks), gt::text("; "), gt::text(rname), gt::text(".b := "),
        gt::text(toks), gt::text("; "), gt::text(rname), gt::text(".c := date '"),
        gt::text(date), gt::text("'; if "), gt::text(rname), gt::text(".a <> "),
        gt::text(ks), gt::text(" or "), gt::text(rname), gt::text(".b <> "),
        gt::text(toks), gt::text(" or "), gt::text(rname),
        gt::text(".c <> date '"), gt::text(date), gt::text("' then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare type "), gt::text(rt),
        gt::text(" is record (a integer, b varchar2(20)); "),
        gt::text(rname), gt::text(" "), gt::text(rt), gt::text("; "),
        gt::text(r2name), gt::text(" "), gt::text(rt),
        gt::text("; e exception; begin "), gt::text(rname), gt::text(".a := "),
        gt::text(ks), gt::text("; "), gt::text(rname), gt::text(".b := "),
        gt::text(toks), gt::text("; "), gt::text(r2name), gt::text(" := "),
        gt::text(rname), gt::text("; if "), gt::text(r2name), gt::text(".a <> "),
        gt::text(ks), gt::text(" or "), gt::text(r2name), gt::text(".b <> "),
        gt::text(toks), gt::text(" then raise e; end if; end;"),
      }),
    };
    text = render_grammar(gt::seq({
      gt::choice(std::move(blocks)), gt::text(" "),
      oracle_select_one_tree(),
    }));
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
    int err1 = oracle_int(-20999, -20200);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare e exception; flag integer := 0; begin begin raise e;"),
        gt::text(" exception when e then flag := 1; end;"),
        gt::text(" if flag <> 1 then raise_application_error(-20001, 'flag');"),
        gt::text(" end if; end;"),
      }),
      gt::seq({
        gt::text("declare flag integer := 0; begin begin raise_application_error("),
        gt::text(std::to_string(err1)), gt::text(", "), gt::text(toks),
        gt::text("); exception when others then flag := 1; end;"),
        gt::text(" if flag <> 1 then raise_application_error(-20003, 'flag');"),
        gt::text(" end if; end;"),
      }),
      gt::seq({
        gt::text("declare e exception; pragma exception_init(e, "),
        gt::text(std::to_string(err1)), gt::text("); flag integer := 0;"),
        gt::text(" begin begin raise_application_error("),
        gt::text(std::to_string(err1)), gt::text(", "), gt::text(toks),
        gt::text("); exception when e then flag := 1; end;"),
        gt::text(" if flag <> 1 then raise_application_error(-20004, 'flag');"),
        gt::text(" end if; end;"),
      }),
      gt::seq({
        gt::text("declare flag integer := 0; begin begin begin"),
        gt::text(" raise_application_error("), gt::text(std::to_string(err1)),
        gt::text(", "), gt::text(toks),
        gt::text("); exception when others then raise; end;"),
        gt::text(" exception when others then flag := 1; end;"),
        gt::text(" if flag <> 1 then raise_application_error(-20005, 'flag');"),
        gt::text(" end if; end;"),
      }),
      gt::seq({
        gt::text("declare v integer; flag integer := 0; begin begin select "),
        gt::text(std::to_string(k)),
        gt::text(" into v from dual where 1 = 2;"),
        gt::text(" exception when no_data_found then flag := 1; end;"),
        gt::text(" if flag <> 1 then raise_application_error(-20006, 'flag');"),
        gt::text(" end if; end;"),
      }),
    };
    gt::node_ptr block_choice = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block_choice, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare dummy number := "), gt::text(gt::int_literal(0, 99)),
        gt::text("; begin null; end; "), block_choice, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    int expected = k == 0 ? 0 : (k == 1 ? 1 : (k == 2 ? 2 : 9));
    long long kk = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long delta = oracle_int(1, 20);
    long long v = oracle_chance(1, 4)
                      ? oracle_int64_range(-10LL, 10LL)
                      : oracle_int64_range(-1000000000LL, 1000000000LL);
    int vexp = v < 0 ? -1 : (v == 0 ? 0 : (v < 5 ? 1 : 2));
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare v integer := "), gt::text(std::to_string(k)),
        gt::text("; res integer := 0; e exception; begin case v"),
        gt::text(" when 0 then res := 0; when 1 then res := 1;"),
        gt::text(" when 2 then res := 2; else res := 9; end case;"),
        gt::text(" if res <> "), gt::text(std::to_string(expected)),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare v integer := "), gt::text(std::to_string(kk)),
        gt::text("; e exception; begin begin v := v + "),
        gt::text(std::to_string(delta)), gt::text("; end; if v <> "),
        gt::text(std::to_string(kk + delta)),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare v integer := "), gt::text(std::to_string(v)),
        gt::text("; res integer := 0; e exception; begin if v < 0 then res := -1;"),
        gt::text(" elsif v = 0 then res := 0; elsif v < 5 then res := 1;"),
        gt::text(" else res := 2; end if; if res <> "),
        gt::text(std::to_string(vexp)),
        gt::text(" then raise e; end if; end;"),
      }),
    };
    gt::node_ptr block_choice = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block_choice, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare side number := "), gt::text(gt::int_literal(-9, 9)),
        gt::text("; begin null; end; "), block_choice, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_reverse_loop_stmt : prod {
  string text;
  oracle_plsql_reverse_loop_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = oracle_int(1, 20);
    gt::node_ptr block = gt::seq({
      gt::text("declare cnt integer := 0; e exception; begin"),
      gt::text(" for i in reverse 1.."), gt::text(std::to_string(n)),
      gt::text(" loop cnt := cnt + 1; end loop; if cnt <> "),
      gt::text(std::to_string(n)), gt::text(" then raise e; end if; end;"),
    });
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare side number := "), gt::text(gt::int_literal(-9, 9)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
  if (rows.empty()) {
    return gt::render(gt::choice({
      gt::text("select cast(null as number) x, cast(null as number) y,"
               " cast(null as varchar2(10)) s, cast(null as number) g,"
               " cast(null as date) d from dual where 1 = 0"),
      gt::text("select cast(null as number) x, cast(null as number) y,"
               " cast(null as varchar2(10)) s, cast(null as number) g,"
               " cast(null as date) d from dual where 1 = 2"),
    }));
  }
  vector<gt::node_ptr> parts;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      parts.push_back(gt::text(" union all "));
    parts.push_back(gt::seq({
      gt::text("select cast("), gt::text(std::to_string(rows[i].x)),
      gt::text(" as number) x, cast("), gt::text(std::to_string(rows[i].y)),
      gt::text(" as number) y, "), gt::text(oracle_sql_string(rows[i].s)),
      gt::text(" s, "), gt::text(std::to_string(rows[i].g)),
      gt::text(" g, date '"), gt::text(rows[i].d), gt::text("' d from dual"),
    }));
  }
  return gt::render(gt::seq(std::move(parts)));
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
  if (rows.empty())
    return gt::render(gt::choice({
      gt::text("select 1 k, 1 v from dual where 1 = 0"),
      gt::text("select 1 k, 1 v from dual where 1 = 2"),
    }));
  vector<gt::node_ptr> parts;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i)
      parts.push_back(gt::text(" union all "));
    parts.push_back(gt::choice({
      gt::seq({ gt::text("select "), gt::text(std::to_string(rows[i].k)),
                gt::text(" k, "), gt::text(std::to_string(rows[i].v)),
                gt::text(" v from dual") }),
      gt::seq({ gt::text("select "), gt::text(std::to_string(rows[i].k)),
                gt::text(" as k, "), gt::text(std::to_string(rows[i].v)),
                gt::text(" as v from dual") }),
    }));
  }
  return gt::render(gt::seq(std::move(parts)));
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

    vector<gt::node_ptr> projections = {
      gt::seq({ gt::text(la), gt::text(".v lv, "), gt::text(ra),
                gt::text(".v rv") }),
      gt::seq({ gt::text(la), gt::text(".v as lv, "), gt::text(ra),
                gt::text(".v as rv") }),
    };
    string jtype = right_preserved ? " right join " : " left join ";
    string on_side = right_preserved ? ra : la;
    gt::node_ptr ansi_node = gt::seq({
      gt::text("select "), gt::choice(std::move(projections)),
      gt::text(" from ("), gt::text(left_sql), gt::text(") "),
      gt::text(la), gt::text(jtype), gt::text("("), gt::text(right_sql),
      gt::text(") "), gt::text(ra), gt::text(" on "), gt::text(la),
      gt::text(".k = "), gt::text(ra), gt::text(".k"),
      gt::optional(gt::seq({
        gt::text(" where "), gt::text(on_side), gt::text(".v > "),
        gt::text(std::to_string(threshold)),
      }), has_filter ? 100 : 0),
    });
    gt::node_ptr plus_node = gt::seq({
      gt::text("select "), gt::text(la), gt::text(".v lv, "),
      gt::text(ra), gt::text(".v rv from ("), gt::text(left_sql),
      gt::text(") "), gt::text(la), gt::text(", ("), gt::text(right_sql),
      gt::text(") "), gt::text(ra), gt::text(" where "),
      gt::text(right_preserved ? la + ".k(+) = " + ra + ".k"
                                : la + ".k = " + ra + ".k(+)"),
      gt::text(" and "), gt::text(on_side), gt::text(".v > "),
      gt::text(std::to_string(threshold)),
    });
    if (!has_filter) {
      // Remove the filter clause from the grammar when disabled.
      plus_node = gt::seq({
        gt::text("select "), gt::text(la), gt::text(".v lv, "),
        gt::text(ra), gt::text(".v rv from ("), gt::text(left_sql),
        gt::text(") "), gt::text(la), gt::text(", ("), gt::text(right_sql),
        gt::text(") "), gt::text(ra), gt::text(" where "),
        gt::text(right_preserved ? la + ".k(+) = " + ra + ".k"
                                  : la + ".k = " + ra + ".k(+)"),
      });
    }
    gt::node_ptr core_q = gt::choice({ ansi_node, plus_node });
    string q = gt::render(gt::choice({
      core_q,
      gt::seq({ gt::text("select * from ("), core_q, gt::text(") jq") }),
    }));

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
    text = render_grammar(gt::seq({
      gt::text("with " + cte + " as ("), gt::text(q), gt::text(") "),
      oracle_condition_tree(conds),
    }));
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
    string ks = std::to_string(k);
    string k2s = std::to_string(k2);
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "p";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 20)));
    string toks = oracle_sql_string(tok);
    string fn = gt::identifier("f", 20);
    string pkg_param = gt::identifier("i", 20);
    auto cond_for = [&](const string &val) {
      vector<string> conds = { "(" + name + "." + fn + "()) = " + val };
      return oracle_condition_tree(conds);
    };
    vector<gt::node_ptr> variants = {
      gt::seq({
        gt::text("create or replace package "), gt::text(name),
        gt::text(" as gv integer := "), gt::text(ks),
        gt::text("; function "), gt::text(fn),
        gt::text(" return integer; end; create or replace package body "),
        gt::text(name), gt::text(" as function "), gt::text(fn),
        gt::text(" return integer is begin return gv; end; begin gv := "),
        gt::text(k2s), gt::text("; end; "), cond_for(k2s),
      }),
      gt::seq({
        gt::text("create or replace package "), gt::text(name),
        gt::text(" as type rt is record (a integer, b varchar2(20));"
                 " function "),
        gt::text(fn),
        gt::text(" return integer; end; create or replace package body "),
        gt::text(name), gt::text(" as function "), gt::text(fn),
        gt::text(" return integer is r rt; begin r.a := "), gt::text(ks),
        gt::text("; r.b := "), gt::text(toks),
        gt::text("; return r.a; end; end; "), cond_for(ks),
      }),
      gt::seq({
        gt::text("create or replace package "), gt::text(name),
        gt::text(" as procedure p_noarg; procedure p_int("),
        gt::text(pkg_param),
        gt::text(" integer); procedure p_txt(t varchar2); function "),
        gt::text(fn),
        gt::text(" return integer; end; create or replace package body "),
        gt::text(name), gt::text(" as procedure p_noarg is begin null; end;"
                 " procedure p_int("),
        gt::text(pkg_param), gt::text(" integer) is begin null; end;"
                 " procedure p_txt(t varchar2) is begin null; end;"
                 " function "),
        gt::text(fn),
        gt::text(" return integer is begin return "), gt::text(ks),
        gt::text("; end; end; "), cond_for(ks),
      }),
    };
    text = render_grammar(gt::choice(std::move(variants)));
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
      int mode = oracle_int(0, 2);
      long long mult = mode == 0 ? 1 : oracle_int(2, 7);
      string ns = std::to_string(n);
      string expr = gt::render(
          mode == 0 ? gt::text("level")
                    : (mode == 1 ? gt::seq({ gt::text("level * "),
                                             gt::text(std::to_string(mult)) })
                                 : gt::seq({ gt::text("level + "),
                                             gt::text(std::to_string(mult)) })));
      string q = gt::render(gt::choice({
        gt::seq({
          gt::text("select level lvl, "), gt::text(expr),
          gt::text(" v from dual connect by level <= "), gt::text(ns),
        }),
        gt::seq({
          gt::text("select level lvl, "), gt::text(expr),
          gt::text(" v from dual start with 1 = 1 connect by level <= "),
          gt::text(ns),
        }),
        gt::seq({
          gt::text("select level lvl, "), gt::text(expr),
          gt::text(" v from dual connect by prior level = level - 1"
                   " and level <= "), gt::text(ns),
        }),
      }));
      long long sumv = 0;
      for (int i = 1; i <= n; ++i) {
        if (expr == "level")
          sumv += i;
        else if (expr.rfind("level * ", 0) == 0)
          sumv += i * mult;
        else
          sumv += i + mult;
      }
      string cte = "h_" + token;
      vector<string> conds = {
        "(select count(*) from " + cte + ") = " + to_string(n),
        "(select max(lvl) from " + cte + ") = " + to_string(n),
        "(select coalesce(sum(v), 0) from " + cte + ") = " +
            to_string(sumv)
      };
      text = render_grammar(gt::seq({
        gt::text("with " + cte + " as ("), gt::text(q), gt::text(") "),
        oracle_condition_tree(conds),
      }));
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
    vector<gt::node_ptr> tree_nodes;
    for (int i = 0; i < n; ++i) {
      if (i)
        tree_nodes.push_back(gt::text(" union all "));
      vector<gt::node_ptr> row = {
        gt::text("select "), gt::text(std::to_string(ids[static_cast<size_t>(i)])),
        gt::text(" id, "),
      };
      if (i == 0)
        row.push_back(gt::text("cast(null as number) pid"));
      else
        row.push_back(gt::text(std::to_string(
            ids[static_cast<size_t>(parent[static_cast<size_t>(i)])])));
      row.push_back(gt::text(", "));
      row.push_back(gt::text(oracle_sql_string(labels[static_cast<size_t>(i)])));
      row.push_back(gt::text(" lbl from dual"));
      tree_nodes.push_back(gt::choice({
        gt::seq(std::move(row)),
        gt::seq({
          gt::text("select "),
          gt::text(std::to_string(ids[static_cast<size_t>(i)])),
          gt::text(" as id, "),
          gt::text(i == 0 ? "cast(null as number) as pid"
                          : std::to_string(ids[static_cast<size_t>(
                                parent[static_cast<size_t>(i)])]) + " as pid"),
          gt::text(", "),
          gt::text(oracle_sql_string(labels[static_cast<size_t>(i)])),
          gt::text(" as lbl from dual"),
        }),
      }));
    }
    string tree_sql = gt::render(gt::seq(std::move(tree_nodes)));
    vector<string> paths(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      paths[static_cast<size_t>(i)] =
          i == 0 ? delim + labels[0]
                 : paths[static_cast<size_t>(parent[static_cast<size_t>(i)])] +
                       delim + labels[static_cast<size_t>(i)];
    }
    bool order_siblings = oracle_chance(1, 2);
    gt::node_ptr core_hq = gt::seq({
      gt::text("select level lvl, id, lbl, sys_connect_by_path(lbl, "),
      gt::text(oracle_sql_string(delim)), gt::text(") path from ("),
      gt::text(tree_sql), gt::text(") "), gt::text(tree_alias),
      gt::text(" start with pid is null connect by prior id = pid and level <= "),
      gt::text(std::to_string(limit)),
      gt::optional(gt::text(" order siblings by lbl"), order_siblings ? 100 : 0),
    });
    string hq = gt::render(gt::choice({
      core_hq,
      gt::seq({ gt::text("select * from ("), core_hq, gt::text(") hq") }),
      gt::seq({ gt::text("select lvl, id, lbl, path from ("), core_hq,
                gt::text(") hq") }),
    }));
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
    text = render_grammar(gt::seq({
      gt::text("with " + cte + " as ("), gt::text(hq), gt::text(") "),
      oracle_condition_tree(conds),
    }));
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
    vector<gt::node_ptr> col_nodes;
    for (size_t i = 0; i < chosen.size(); ++i) {
      if (i)
        col_nodes.push_back(gt::text(", "));
      col_nodes.push_back(gt::text(all_cols[static_cast<size_t>(chosen[i])]));
    }
    string cols_sql = gt::render(gt::seq(std::move(col_nodes)));
    string left_sql = oracle_qrows_inline_sql(left);
    string right_sql = oracle_qrows_inline_sql(right);
    string la = gt::identifier("la", 30);
    string rb = gt::identifier("rb", 30);
    bool do_order = oracle_chance(1, 2);
    string order_clause;
    if (do_order) {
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
      order_clause = gt::render(gt::seq({
        gt::text(" order by "), gt::text(colname),
        gt::optional(gt::text(" desc"), desc ? 100 : 0),
        gt::text(" fetch first "), gt::text(std::to_string(fetch_n)),
        gt::text(" rows only"),
      }));
    }
    gt::node_ptr minus_core = gt::seq({
      gt::text("select "), gt::text(cols_sql), gt::text(" from ("),
      gt::text(left_sql), gt::text(") "), gt::text(la),
      gt::text(" minus select "), gt::text(cols_sql), gt::text(" from ("),
      gt::text(right_sql), gt::text(") "), gt::text(rb),
      gt::text(order_clause),
    });
    gt::node_ptr minus_with = gt::seq({
      gt::text("with l as ("), gt::text(left_sql), gt::text("), r as ("),
      gt::text(right_sql), gt::text(") select "), gt::text(cols_sql),
      gt::text(" from l minus select "), gt::text(cols_sql), gt::text(" from r"),
      gt::text(order_clause),
    });
    string q = gt::render(gt::choice({
      minus_core,
      gt::seq({ gt::text("select * from ("), minus_core, gt::text(") mq"),
                gt::text(order_clause) }),
      minus_with,
    }));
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
    gt::node_ptr base_check = oracle_condition_tree(conds);
    string check = gt::render(gt::choice({
      base_check,
      gt::seq({ gt::text("select * from ("), base_check,
                gt::text(") chk") }),
    }));
    text = render_grammar(gt::seq({
      gt::text("with " + cte + " as ("), gt::text(q), gt::text(") "),
      gt::text(check),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_create_synonym_stmt : prod {
  string text;
  oracle_create_synonym_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_syn");
    vector<gt::node_ptr> targets = {
      gt::text("dual"),
      gt::text("sys.dual"),
    };
    vector<gt::node_ptr> creates = {
      gt::seq({
        gt::text("create "), gt::optional(gt::text("or replace "), 70),
        gt::text("synonym "), gt::text(name), gt::text(" for "),
        gt::choice(std::move(targets)), gt::text("; "),
      }),
      gt::seq({
        gt::text("create or replace synonym "), gt::text(name),
        gt::text(" for dual; "),
      }),
    };
    vector<string> conds = { "(select dummy from " + name + ") = 'X'" };
    text = render_grammar(gt::seq({
      gt::choice(std::move(creates)), oracle_condition_tree(conds),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_insert_all_stmt : prod {
  string text;
  oracle_insert_all_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    long long k = oracle_int64_range(-1000000000LL, 1000000000LL);
    string tbl = oracle_name(s, "sqlsmith_ins");
    long long v1 = oracle_int64_range(-1000000LL, 1000000LL);
    long long v2 = oracle_int64_range(-1000000LL, 1000000LL);
    string ts1 = oracle_sql_string(oracle_token());
    string ts2 = oracle_sql_string(oracle_token());
    string ddl = gt::render(gt::seq({
      gt::text("create table "), gt::text(tbl),
      gt::text("(id number, name varchar2(16))"),
    }));
    int expected = 2;
    vector<gt::node_ptr> modes = {
      gt::seq({
        gt::text("insert all into "), gt::text(tbl),
        gt::text("(id, name) values ("), gt::text(std::to_string(k)),
        gt::text(", "), gt::text(ts1), gt::text(") into "), gt::text(tbl),
        gt::text("(id, name) values ("), gt::text(std::to_string(v1)),
        gt::text(", "), gt::text(ts2), gt::text(") select 1 from dual"),
      }),
      gt::seq({
        gt::text("insert all when 1 = 1 then into "), gt::text(tbl),
        gt::text("(id, name) values (id, "),
        gt::text(oracle_sql_string("pos")), gt::text(") select "),
        gt::text(std::to_string(k)), gt::text(" id from dual"),
      }),
      gt::seq({
        gt::text("insert first when 1 = 1 then into "), gt::text(tbl),
        gt::text("(id, name) values (id, "),
        gt::text(oracle_sql_string("first")), gt::text(") select "),
        gt::text(std::to_string(k)), gt::text(" id from dual"),
      }),
      gt::seq({
        gt::text("insert all into "), gt::text(tbl),
        gt::text("(id, name) values ("), gt::text(std::to_string(k)),
        gt::text(", "), gt::text(ts1), gt::text(") into "), gt::text(tbl),
        gt::text("(id, name) values ("), gt::text(std::to_string(v2)),
        gt::text(", "), gt::text(ts2), gt::text(") select 1 from dual"),
      }),
    };
    string dml = gt::render(gt::choice(std::move(modes)));
    auto esc = [](const string &in) {
      string out;
      for (char c : in) {
        out += c;
        if (c == '\'')
          out += '\'';
      }
      return out;
    };
    string eddl = esc(ddl);
    string edml = esc(dml);
    string drop = esc("drop table " + tbl);
    bool has_rae =
        oracle_builtin_function_available(s, "raise_application_error");
    string fail1 =
        has_rae ? "raise_application_error(-20001, 'insert count');"
                : "raise exc;";
    string fail2 =
        has_rae ? "raise_application_error(-20001, 'row count');"
                : "raise exc;";
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare cnt integer; exc exception; begin execute immediate '"),
        gt::text(eddl),
        gt::text("'; execute immediate '"), gt::text(edml),
        gt::text("'; execute immediate 'select count(*) from "), gt::text(tbl),
        gt::text("' into cnt; if cnt <> "), gt::text(std::to_string(expected)),
        gt::text(" then "), gt::text(fail1),
        gt::text(" end if; execute immediate '"), gt::text(drop),
        gt::text("'; exception when others then begin execute immediate '"),
        gt::text(drop),
        gt::text("'; exception when others then null; end; raise; end;"),
      }),
      gt::seq({
        gt::text("declare n number; exc exception; begin execute immediate '"),
        gt::text(eddl),
        gt::text("'; execute immediate '"), gt::text(edml),
        gt::text("'; execute immediate 'select count(*) from "), gt::text(tbl),
        gt::text("' into n; if n = "), gt::text(std::to_string(expected)),
        gt::text(" then null; else "), gt::text(fail2),
        gt::text(" end if; execute immediate '"), gt::text(drop),
        gt::text("'; exception when others then begin execute immediate '"),
        gt::text(drop),
        gt::text("'; exception when others then null; end; raise; end;"),
      }),
    };
    text = render_grammar(gt::seq({
      gt::choice(std::move(blocks)), gt::text(" "), oracle_select_one_tree(),
    }));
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
    string typ = gt::identifier("t", 20);
    string var = gt::identifier("v", 20);
    vector<gt::node_ptr> rows;
    for (int i = 0; i < n; ++i) {
      if (i)
        rows.push_back(gt::text(" union all "));
      string v = std::to_string(i == 0 ? num
                                       : oracle_int64_range(-1000LL, 1000LL));
      rows.push_back(gt::choice({
        gt::seq({ gt::text("select "), gt::text(v), gt::text(" from dual") }),
        gt::seq({ gt::text("select cast("), gt::text(v),
                  gt::text(" as integer) from dual") }),
        gt::seq({ gt::text("select "), gt::text(v), gt::text(" + 0 from dual") }),
      }));
    }
    gt::node_ptr query = gt::seq({
      gt::text("select "), gt::text(std::to_string(num)),
      gt::text(" bulk collect into "), gt::text(var),
      gt::text(" from ("), gt::seq(std::move(rows)), gt::text(") q"),
    });
    gt::node_ptr block = gt::seq({
      gt::text("declare type "), gt::text(typ),
      gt::text(" is table of integer; "), gt::text(var), gt::text(" "),
      gt::text(typ), gt::text("; e exception; begin "), query,
      gt::text("; if "), gt::text(var), gt::text(".count <> "),
      gt::text(std::to_string(n)), gt::text(" or "), gt::text(var),
      gt::text("(1) <> "), gt::text(std::to_string(num)),
      gt::text(" then raise e; end if; end;"),
    });
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare prefix number := "), gt::text(gt::int_literal(0, 9)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    vector<gt::node_ptr> init;
    long long total = 0;
    for (int i = 0; i < n; ++i) {
      long long v = oracle_int64_range(-1000000000LL, 1000000000LL);
      vals.push_back(v);
      total += v;
      if (i)
        init.push_back(gt::text(", "));
      init.push_back(gt::text(std::to_string(v)));
    }
    string tbl = oracle_name(s, "sqlsmith_fa");
    string typ = gt::identifier("t", 20);
    string var = gt::identifier("v", 20);
    vector<gt::node_ptr> forall_forms = {
      gt::seq({
        gt::text("forall i in 1 .. "), gt::text(var), gt::text(".count insert into "),
        gt::text(tbl), gt::text(" (v) values ("), gt::text(var), gt::text("(i));"),
      }),
      gt::seq({
        gt::text("forall i in indices of "), gt::text(var),
        gt::text(" execute immediate 'insert into "), gt::text(tbl),
        gt::text(" (v) values (:1)' using "), gt::text(var), gt::text("(i);"),
      }),
      gt::seq({
        gt::text("forall i in 1 .. "), gt::text(var),
        gt::text(".count execute immediate 'insert into "), gt::text(tbl),
        gt::text(" (v) values (:1)' using "), gt::text(var), gt::text("(i);"),
      }),
    };
    gt::node_ptr ddl = gt::seq({
      gt::text("create table "), gt::text(tbl), gt::text(" (v integer);"),
    });
    gt::node_ptr body = gt::seq({
      gt::text("declare type "), gt::text(typ),
      gt::text(" is table of integer; "), gt::text(var), gt::text(" "),
      gt::text(typ), gt::text(" := "), gt::text(typ), gt::text("("),
      gt::seq(std::move(init)),
      gt::text("); cnt number; total number; e exception; begin "),
      gt::choice(std::move(forall_forms)),
      gt::text(" execute immediate 'select count(*), coalesce(sum(v), 0) from "),
      gt::text(tbl), gt::text("' into cnt, total; if cnt <> "),
      gt::text(std::to_string(n)), gt::text(" or total <> "),
      gt::text(std::to_string(total)), gt::text(" then raise e; end if;"),
      gt::text(" execute immediate 'drop table "), gt::text(tbl),
      gt::text("'; exception when others then begin execute immediate 'drop table "),
      gt::text(tbl),
      gt::text("'; exception when others then null; end; raise; end;"),
    });
    text = render_grammar(gt::choice({
      gt::seq({ ddl, gt::text(" "), body, gt::text(" "),
                oracle_select_one_tree() }),
      gt::seq({
        ddl, gt::text(" declare pad number := "), gt::text(gt::int_literal(0, 9)),
        gt::text("; begin null; end; "), body, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_varray_stmt : prod {
  string text;
  oracle_varray_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int cap = oracle_int(2, 8);
    int m = oracle_int(1, std::min(cap, 4));
    vector<long long> vals;
    vector<gt::node_ptr> ctor;
    vector<gt::node_ptr> checks;
    for (int i = 0; i < m; ++i) {
      long long v = oracle_int64_range(-1000000000LL, 1000000000LL);
      vals.push_back(v);
      if (i) {
        ctor.push_back(gt::text(", "));
        checks.push_back(gt::text(" or "));
      }
      ctor.push_back(gt::text(std::to_string(v)));
      checks.push_back(gt::seq({
        gt::text("v("), gt::text(std::to_string(i + 1)), gt::text(") <> "),
        gt::text(std::to_string(v)),
      }));
    }
    string typ = gt::identifier("a", 20);
    string var = gt::identifier("v", 20);
    gt::node_ptr block = gt::seq({
      gt::text("declare type "), gt::text(typ), gt::text(" is varray("),
      gt::text(std::to_string(cap)), gt::text(") of integer; "),
      gt::text(var), gt::text(" "), gt::text(typ), gt::text(" := "),
      gt::text(typ), gt::text("("), gt::seq(std::move(ctor)),
      gt::text("); e exception; begin if "), gt::text(var),
      gt::text(".count <> "), gt::text(std::to_string(m)), gt::text(" or "),
      gt::seq(std::move(checks)), gt::text(" then raise e; end if; end;"),
    });
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare pad number := "), gt::text(gt::int_literal(0, 9)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_nested_table_stmt : prod {
  string text;
  oracle_nested_table_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string typ = gt::identifier("a", 20);
    string var = gt::identifier("v", 20);
    long long a = oracle_int64_range(-1000000000LL, 1000000000LL);
    long long b = oracle_int64_range(-1000000000LL, 1000000000LL);
    string tok = oracle_random_text(false, false);
    if (tok.empty())
      tok = "t";
    tok = tok.substr(0, static_cast<size_t>(oracle_int(1, 20)));
    string ts = oracle_sql_string(tok);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare type "), gt::text(typ),
        gt::text(" is table of integer; "), gt::text(var), gt::text(" "),
        gt::text(typ), gt::text(" := "), gt::text(typ), gt::text("("),
        gt::text(std::to_string(a)), gt::text(", "), gt::text(std::to_string(b)),
        gt::text("); e exception; begin if "), gt::text(var),
        gt::text(".count <> 2 or "), gt::text(var), gt::text("(1) <> "),
        gt::text(std::to_string(a)), gt::text(" or "), gt::text(var),
        gt::text("(2) <> "), gt::text(std::to_string(b)),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare type "), gt::text(typ),
        gt::text(" is table of varchar2(20); "), gt::text(var), gt::text(" "),
        gt::text(typ), gt::text(" := "), gt::text(typ), gt::text("("),
        gt::text(ts), gt::text("); e exception; begin if "), gt::text(var),
        gt::text(".count <> 1 or "), gt::text(var), gt::text("(1) <> "),
        gt::text(ts), gt::text(" then raise e; end if; end;"),
      }),
    };
    if (oracle_type_available(s, "pls_integer"))
      blocks.push_back(gt::seq({
        gt::text("declare type "), gt::text(typ),
        gt::text(" is table of integer index by pls_integer; "),
        gt::text(var), gt::text(" "), gt::text(typ),
        gt::text("; e exception; begin "), gt::text(var), gt::text("(1) := "),
        gt::text(std::to_string(a)), gt::text("; if not "), gt::text(var),
        gt::text(".exists(1) or "), gt::text(var), gt::text("(1) <> "),
        gt::text(std::to_string(a)),
        gt::text(" then raise e; end if; end;"),
      }));
    gt::node_ptr block_choice = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block_choice, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare pad number := "), gt::text(gt::int_literal(0, 9)),
        gt::text("; begin null; end; "), block_choice, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    string v = gt::identifier("v", 20);
    string typ = gt::identifier("t", 20);
    string ks = std::to_string(k);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare "), gt::text(v),
        gt::text(" number; e exception; begin execute immediate 'select "),
        gt::text(ks), gt::text(" from dual' into "), gt::text(v),
        gt::text("; if "), gt::text(v), gt::text(" <> "), gt::text(ks),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare "), gt::text(v),
        gt::text(" number; e exception; begin execute immediate 'select ' || "),
        gt::text(ks), gt::text(" || ' from dual' into "), gt::text(v),
        gt::text("; if "), gt::text(v), gt::text(" <> "), gt::text(ks),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare "), gt::text(v),
        gt::text(" number; e exception; begin execute immediate"
                 " 'select :1 from dual' into "),
        gt::text(v), gt::text(" using "), gt::text(ks), gt::text("; if "),
        gt::text(v), gt::text(" <> "), gt::text(ks),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare type "), gt::text(typ),
        gt::text(" is table of varchar2(1); "), gt::text(v),
        gt::text(" "), gt::text(typ),
        gt::text("; e exception; begin execute immediate 'select dummy from dual'"
                 " bulk collect into "),
        gt::text(v), gt::text("; if "), gt::text(v), gt::text(".count <> 1 or "),
        gt::text(v), gt::text("(1) <> 'X' then raise e; end if; end;"),
      }),
    };
    gt::node_ptr block = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare pad number := "), gt::text(gt::int_literal(0, 9)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_goto_stmt : prod {
  string text;
  oracle_goto_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string lbl = gt::identifier("l", 30);
    long long v = oracle_chance(1, 2)
                      ? oracle_int64_range(-9LL, 9LL)
                      : oracle_int64_range(-1000000000LL, 1000000000LL);
    long long w = oracle_int64_range(-1000LL, 1000LL);
    int expected = v > 0 ? 10 : 12;
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare flag integer := 0; e exception; begin goto "),
        gt::text(lbl), gt::text("; <<"), gt::text(lbl),
        gt::text(">> flag := 1; if flag <> 1 then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare v number := "), gt::text(std::to_string(v)),
        gt::text("; flag integer := 0; e exception; begin if v > 0 then goto "),
        gt::text(lbl), gt::text("; end if; flag := 2; <<"), gt::text(lbl),
        gt::text(">> flag := flag + 10; if flag <> "),
        gt::text(std::to_string(expected)),
        gt::text(" then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare w number := "), gt::text(std::to_string(w)),
        gt::text("; flag integer := 0; e exception; begin goto "),
        gt::text(lbl), gt::text("; flag := 2; <<"), gt::text(lbl),
        gt::text(">> flag := 1; if flag <> 1 then raise e; end if; end;"),
      }),
    };
    gt::node_ptr block = gt::choice(std::move(blocks));
    text = render_grammar(gt::seq({
      gt::choice({
        block,
        gt::seq({
          gt::text("declare pad number := "), gt::text(gt::int_literal(0, 9)),
          gt::text("; begin null; end; "), block,
        }),
      }),
      gt::text(" "), oracle_select_one_tree(),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_autonomous_tx_stmt : prod {
  string text;
  oracle_autonomous_tx_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_auto");
    gt::node_ptr proc = gt::seq({
      gt::text("create or replace procedure "), gt::text(name),
      gt::text(" as pragma autonomous_transaction; begin "),
      gt::choice({
        gt::text("null;"),
        gt::text("commit;"),
        gt::text("rollback;"),
        gt::text("null; commit;"),
      }),
      gt::text(" end;"),
    });
    vector<gt::node_ptr> calls = {
      gt::seq({ gt::text("call "), gt::text(name), gt::text("();") }),
      gt::seq({ gt::text("begin "), gt::text(name), gt::text("(); end;") }),
      gt::seq({ gt::text("call "), gt::text(name), gt::text(";") }),
    };
    text = render_grammar(gt::seq({
      proc, gt::text(" "), gt::choice(std::move(calls)), gt::text(" "),
      oracle_select_one_tree(),
    }));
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
    string ns = std::to_string(num);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare flag integer := 0; got integer := 0;"
                 " msg varchar2(4000); e exception; begin begin"
                 " raise_application_error("),
        gt::text(ns), gt::text(", "), gt::text(toks),
        gt::text("); exception when others then flag := 1;"
                 " got := sqlcode; msg := sqlerrm; end;"
                 " if flag <> 1 or got <> "),
        gt::text(ns), gt::text(" or instr(msg, "), gt::text(toks),
        gt::text(") = 0 then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare flag integer := 0; got integer := 0;"
                 " msg varchar2(4000); e exception; begin begin begin"
                 " raise_application_error("),
        gt::text(ns), gt::text(", "), gt::text(toks),
        gt::text("); exception when others then raise; end;"
                 " exception when others then flag := 1; got := sqlcode;"
                 " msg := sqlerrm; end; if flag <> 1 or got <> "),
        gt::text(ns), gt::text(" or instr(msg, "), gt::text(toks),
        gt::text(") = 0 then raise e; end if; end;"),
      }),
    };
    gt::node_ptr block = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare v number := "), gt::text(gt::int_literal(0, 999)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    string ks = std::to_string(k);
    string v = gt::identifier("v", 20);
    bool has_rae =
        oracle_builtin_function_available(s, "raise_application_error");
    vector<gt::node_ptr> bodies = {
      gt::seq({
        gt::text(v), gt::text(" := "), gt::text(ks), gt::text(" / 0;"),
      }),
      gt::seq({
        gt::text(v), gt::text(" := cast('x"), gt::text(ks),
        gt::text("' as integer);"),
      }),
      gt::seq({
        gt::text("select "), gt::text(ks), gt::text(" into "),
        gt::text(v), gt::text(" from dual union all select "),
        gt::text(std::to_string(k + 1)), gt::text(" from dual;"),
      }),
      gt::seq({
        gt::text("select "), gt::text(ks), gt::text(" into "),
        gt::text(v), gt::text(" from dual where 1 = 2;"),
      }),
      gt::seq({ gt::text(v), gt::text(" := 1 / 0;") }),
    };
    vector<const char *> conds = {
      "zero_divide", "value_error", "too_many_rows", "no_data_found", "others",
    };
    int pick = oracle_int(0, 4);
    string body = gt::render(bodies[static_cast<size_t>(pick)]);
    string fail1 =
        has_rae ? "raise_application_error(-20020, 'expected exception');"
                : "raise exc;";
    string fail2 =
        has_rae ? "raise_application_error(-20021, 'wrapped exception');"
                : "raise exc;";
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare "), gt::text(v),
        gt::text(" integer; flag integer := 0; exc exception; begin begin "),
        gt::text(body), gt::text(" exception when "),
        gt::text(conds[static_cast<size_t>(pick)]),
        gt::text(" then flag := 1; end;"),
        gt::text(" if flag <> 1 then "), gt::text(fail1),
        gt::text(" end if; end;"),
      }),
      gt::seq({
        gt::text("declare "), gt::text(v),
        gt::text(" number; seen integer := 0; exc exception; begin begin begin "),
        gt::text(body), gt::text(" exception when "),
        gt::text(conds[static_cast<size_t>(pick)]),
        gt::text(" then raise; end; exception when others then seen := 1; end;"),
        gt::text(" if seen <> 1 then "), gt::text(fail2),
        gt::text(" end if; end;"),
      }),
    };
    gt::node_ptr block = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare pad number := "), gt::text(gt::int_literal(0, 9)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    string cs = std::to_string(code);
    vector<gt::node_ptr> blocks = {
      gt::seq({
        gt::text("declare flag integer := 0; got integer := 0;"
                 " msg varchar2(4000); e exception; begin begin"
                 " raise_application_error("),
        gt::text(cs), gt::text(", "), gt::text(toks),
        gt::text("); exception when others then flag := 1; got := sqlcode;"
                 " msg := sqlerrm; end; if flag <> 1 or got <> "),
        gt::text(cs), gt::text(" or instr(msg, "), gt::text(toks),
        gt::text(") = 0 then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare ok boolean := false; e exception; begin begin"
                 " raise_application_error("),
        gt::text(cs), gt::text(", "), gt::text(toks),
        gt::text("); exception when others then ok := (sqlcode = "),
        gt::text(cs), gt::text("); end; if not ok then raise e; end if; end;"),
      }),
      gt::seq({
        gt::text("declare msg varchar2(4000); e exception; begin begin"
                 " raise_application_error("),
        gt::text(cs), gt::text(", "), gt::text(toks),
        gt::text("); exception when others then msg := sqlerrm; end;"
                 " if instr(msg, "),
        gt::text(toks), gt::text(") = 0 then raise e; end if; end;"),
      }),
    };
    gt::node_ptr block = gt::choice(std::move(blocks));
    text = render_grammar(gt::choice({
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare pad number := "), gt::text(gt::int_literal(0, 999)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    }));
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
    long long k2 = oracle_int64_range(-1000000000LL, 1000000000LL);
    string ks = std::to_string(k);
    string ks2 = std::to_string(k2);
    vector<gt::node_ptr> object_queries = {
      gt::seq({
        gt::text("create or replace type "), gt::text(name),
        gt::text(" as object (v integer); "),
      }),
      gt::seq({
        gt::text("create or replace type "), gt::text(name),
        gt::text(" as object (v integer, w integer); "),
      }),
      gt::seq({
        gt::text("create or replace type "), gt::text(name),
        gt::text(" as object (v integer, member function get_v return integer);"),
        gt::text(" create or replace type body "), gt::text(name),
        gt::text(" as member function get_v return integer is begin return v; end; end; "),
      }),
    };
    int kind = oracle_int(0, 2);
    string ddl = gt::render(object_queries[static_cast<size_t>(kind)]);
    vector<gt::node_ptr> queries = {
      gt::seq({
        gt::text("select case when "), gt::text(name), gt::text("("),
        gt::text(ks), gt::text(").v = "), gt::text(ks),
        gt::text(" then 1 else 0 end from dual"),
      }),
      gt::seq({
        gt::text("select case when "), gt::text(name), gt::text("("),
        gt::text(ks), gt::text(", "), gt::text(ks2), gt::text(").v = "),
        gt::text(ks), gt::text(" then 1 else 0 end from dual"),
      }),
      gt::seq({
        gt::text("select case when "), gt::text(name), gt::text("("),
        gt::text(ks), gt::text(").get_v() = "), gt::text(ks),
        gt::text(" then 1 else 0 end from dual"),
      }),
    };
    string query_sql = oracle_vary_select(
        gt::render(queries[static_cast<size_t>(kind)]));
    text = render_grammar(gt::seq({
      gt::text(ddl), gt::text(query_sql),
    }));
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dbms_transaction_savepoint_stmt : prod {
  string text;
  oracle_dbms_transaction_savepoint_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sp", 30);
    string nl = oracle_sql_string(name);
    vector<gt::node_ptr> bodies = {
      gt::seq({
        gt::text("begin dbms_transaction.savepoint("), gt::text(nl),
        gt::text("); end;"),
      }),
      gt::seq({
        gt::text("begin dbms_transaction.savepoint("), gt::text(nl),
        gt::text("); dbms_transaction.rollback_savepoint("), gt::text(nl),
        gt::text("); end;"),
      }),
      gt::seq({
        gt::text("declare s varchar2(128) := "), gt::text(nl),
        gt::text("; begin dbms_transaction.savepoint(s); "),
        gt::text("dbms_transaction.rollback_savepoint(s); end;"),
      }),
      gt::seq({
        gt::text("begin savepoint "), gt::text(name), gt::text("; end;"),
      }),
    };
    gt::node_ptr body = gt::choice(std::move(bodies));
    text = render_grammar(gt::choice({
      gt::seq({ body, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("begin savepoint "), gt::text(name), gt::text("; end; "),
        body, gt::text(" "), oracle_select_one_tree(),
      }),
    }));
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
      vector<gt::node_ptr> inline_nodes;
      for (size_t i = 0; i < rows.size(); ++i) {
        if (i)
          inline_nodes.push_back(gt::text(" union all "));
        inline_nodes.push_back(gt::seq({
          gt::text("select "), gt::text(std::to_string(rows[i].first)),
          gt::text(" k, "), gt::text(std::to_string(rows[i].second)),
          gt::text(" v from dual"),
        }));
      }
      base += gt::render(gt::seq(std::move(inline_nodes))) + ")";
      vector<gt::node_ptr> for_in_nodes;
      vector<pair<string, long long> > expected;
      for (size_t i = 0; i < keys.size(); ++i) {
        if (i)
          for_in_nodes.push_back(gt::text(", "));
        string alias = "p_" + token + "_" + to_string(i);
        for_in_nodes.push_back(gt::seq({
          gt::text(std::to_string(keys[i])), gt::text(" as "),
          gt::text(alias),
        }));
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
      string for_in_sql = gt::render(gt::seq(std::move(for_in_nodes)));
      string agg_expr = string(agg) + "(v)";
      string q = gt::render(gt::choice({
        gt::seq({
          gt::text("select * from ("), gt::text(base), gt::text(") pivot("),
          gt::text(agg_expr), gt::text(" for k in ("), gt::text(for_in_sql),
          gt::text("))"),
        }),
        gt::seq({
          gt::text("select * from (select * from ("), gt::text(base),
          gt::text(") b) pivot("), gt::text(agg_expr),
          gt::text(" for k in ("), gt::text(for_in_sql), gt::text("))"),
        }),
        gt::seq({
          gt::text("select p.* from ("), gt::text(base), gt::text(") pivot("),
          gt::text(agg_expr), gt::text(" for k in ("), gt::text(for_in_sql),
          gt::text(")) p"),
        }),
      }));
      conds.push_back("(select count(*) from " + cte + ") = 1");
      for (auto &e : expected)
        conds.push_back("(select " + e.first + " from " + cte + ") = " +
                        to_string(e.second));
      text = render_grammar(gt::seq({
        gt::text("with " + cte + " as ("), gt::text(q), gt::text(") "),
        oracle_condition_tree(conds),
      }));
    } else {
      int ncols = oracle_int(2, 4);
      vector<long long> vals;
      vector<string> cols;
      vector<gt::node_ptr> sel_nodes;
      vector<gt::node_ptr> for_in_nodes;
      for (int i = 0; i < ncols; ++i) {
        vals.push_back(oracle_row_random_int());
        cols.push_back("c_" + token + "_" + std::to_string(i));
        if (i) {
          sel_nodes.push_back(gt::text(", "));
          for_in_nodes.push_back(gt::text(", "));
        }
        sel_nodes.push_back(gt::choice({
          gt::seq({ gt::text(std::to_string(vals.back())), gt::text(" "),
                    gt::text(cols.back()) }),
          gt::seq({ gt::text("cast("),
                    gt::text(std::to_string(vals.back())),
                    gt::text(" as number) "), gt::text(cols.back()) }),
        }));
        for_in_nodes.push_back(gt::text(cols.back()));
      }
      string base = gt::render(gt::seq({
        gt::text("select "), gt::seq(std::move(sel_nodes)),
        gt::text(" from dual"),
      }));
      string for_in_sql = gt::render(gt::seq(std::move(for_in_nodes)));
      string q = gt::render(gt::choice({
        gt::seq({
          gt::text("select * from ("), gt::text(base),
          gt::text(") unpivot(v for k in ("), gt::text(for_in_sql), gt::text("))"),
        }),
        gt::seq({
          gt::text("select * from (select * from ("), gt::text(base),
          gt::text(") b) unpivot(v for k in ("), gt::text(for_in_sql), gt::text("))"),
        }),
      }));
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
      text = render_grammar(gt::seq({
        gt::text("with " + cte + " as ("), gt::text(q), gt::text(") "),
        oracle_condition_tree(conds),
      }));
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
    vector<gt::node_ptr> inline_nodes;
    for (size_t i = 0; i < rows.size(); ++i) {
      if (i)
        inline_nodes.push_back(gt::text(" union all "));
      inline_nodes.push_back(gt::seq({
        gt::text("select "), gt::text(std::to_string(rows[i].first)),
        gt::text(" x, "), gt::text(std::to_string(rows[i].second)),
        gt::text(" y from dual"),
      }));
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
    string inline_sql = gt::render(gt::seq(std::move(inline_nodes)));
    string q = gt::render(gt::choice({
      gt::seq({
        gt::text("select "), gt::text(agg), gt::text(" keep(dense_rank "),
        gt::text(first ? "first" : "last"), gt::text(" order by y "),
        gt::text(asc ? "asc" : "desc"), gt::text(") from ("),
        gt::text(inline_sql), gt::text(")"),
      }),
      gt::seq({
        gt::text("select "), gt::text(agg), gt::text(" keep(dense_rank "),
        gt::text(first ? "first" : "last"), gt::text(" order by y "),
        gt::text(asc ? "asc" : "desc"), gt::text(") from (select * from ("),
        gt::text(inline_sql), gt::text(") b)"),
      }),
    }));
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
    string tag = gt::identifier("e", 20);
    long long k = oracle_int64_range(-1000000LL, 1000000LL);
    gt::node_ptr content = gt::choice({
      gt::seq({ gt::text("to_char("), gt::text(std::to_string(k)),
                gt::text(")") }),
      gt::text(oracle_sql_string(tok)),
      gt::seq({ gt::text("cast("), gt::text(std::to_string(k)),
                gt::text(" as varchar2(40))") }),
    });
    gt::node_ptr expr = gt::choice({
      gt::seq({ gt::text("xmlagg(xmlelement("), gt::text(tag),
                gt::text(", "), content, gt::text(")).getclobval()") }),
      gt::seq({ gt::text("xmlagg(xmlelement("), gt::text(tag),
                gt::text(", "), content, gt::text(", "), content,
                gt::text(")).getclobval()") }),
      gt::seq({ gt::text("xmlagg(xmlelement("), gt::text(tag),
                gt::text(", cast("), gt::text(std::to_string(k)),
                gt::text(" as varchar2(40)))).getclobval()") }),
    });
    string expr_sql = gt::render(expr);
    vector<gt::node_ptr> cond_nodes = {
      gt::seq({ gt::text("length("), gt::text(expr_sql), gt::text(") > 0") }),
      gt::seq({ gt::text(expr_sql), gt::text(" is not null") }),
      gt::seq({ gt::text("length("), gt::text(expr_sql),
                gt::text(") >= 1") }),
    };
    text = oracle_check_query_varied({gt::render(gt::choice(std::move(cond_nodes)))});
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_utl_raw_cast_varchar2_stmt : prod {
  string text;
  oracle_utl_raw_cast_varchar2_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    bool has_cast_varchar2 =
        oracle_pkg_member_available(s, "utl_raw", "cast_to_varchar2");
    if (!has_cast_varchar2)
      throw runtime_error("utl_raw.cast_to_varchar2 is unavailable");
    bool can_cast_raw =
        oracle_pkg_member_available(s, "utl_raw", "cast_to_raw");
    string tok = oracle_ascii_token();
    string hex = oracle_ascii_hex(tok);
    string toks = oracle_sql_string(tok);
    vector<gt::node_ptr> raw_choices;
    if (can_cast_raw) {
      raw_choices.push_back(gt::seq({ gt::text("utl_raw.cast_to_raw("),
                                      gt::text(toks), gt::text(")") }));
      raw_choices.push_back(gt::seq({
          gt::text("utl_raw.cast_to_raw(cast("), gt::text(toks),
          gt::text(" as varchar2(4000)))") }));
    }
    raw_choices.push_back(gt::seq(
        { gt::text("hextoraw('"), gt::text(hex), gt::text("')") }));
    string raw_tok = gt::render(gt::choice(std::move(raw_choices)));
    vector<gt::node_ptr> conds;
    conds.push_back(gt::seq({
      gt::text("(utl_raw.cast_to_varchar2("), gt::text(raw_tok),
      gt::text(")) = "), gt::text(toks),
    }));
    if (can_cast_raw) {
      conds.push_back(gt::seq({
        gt::text("(utl_raw.cast_to_varchar2(utl_raw.cast_to_raw("),
        gt::text(toks), gt::text("))) = "), gt::text(toks),
      }));
      conds.push_back(gt::seq({
        gt::text("(rawtohex(utl_raw.cast_to_raw("), gt::text(toks),
        gt::text("))) = '"), gt::text(hex), gt::text("'"),
      }));
      if (oracle_pkg_member_available(s, "utl_raw", "length"))
        conds.push_back(gt::seq({
          gt::text("(utl_raw.length(utl_raw.cast_to_raw("), gt::text(toks),
          gt::text("))) > 0"),
        }));
    }
    conds.push_back(gt::seq({
      gt::text("(utl_raw.cast_to_varchar2(hextoraw('"), gt::text(hex),
      gt::text("'))) = "), gt::text(toks),
    }));
    string cond = gt::render(gt::choice(std::move(conds)));
    vector<gt::node_ptr> all_conds = { gt::text(cond) };
    if (can_cast_raw) {
      vector<gt::node_ptr> sanity = {
        gt::seq({ gt::text("length(utl_raw.cast_to_raw("),
                  gt::text(toks), gt::text(")) > 0") }),
      };
      if (oracle_pkg_member_available(s, "utl_raw", "length"))
        sanity.push_back(gt::seq({
          gt::text("utl_raw.length(utl_raw.cast_to_raw("), gt::text(toks),
          gt::text(")) > 0") }));
      all_conds.push_back(gt::seq({
        gt::text(cond), gt::text(" and "),
        gt::text(gt::render(gt::choice(std::move(sanity)))),
      }));
    }
    text = oracle_check_query_varied({gt::render(gt::choice(std::move(all_conds)))});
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

int oracle_edit_distance_similarity(const string &a, const string &b)
{
  size_t maxlen = std::max(a.size(), b.size());
  if (maxlen == 0)
    return 100;
  int dist = oracle_levenshtein(a, b);
  // Verified on IvorySQL: UTL_MATCH.EDIT_DISTANCE_SIMILARITY rounds
  // 100 * (maxlen - dist) / maxlen half-up (e.g. 2/17 -> 12, 7/8 -> 88).
  return (100 * (static_cast<int>(maxlen) - dist) +
          static_cast<int>(maxlen) / 2) /
         static_cast<int>(maxlen);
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

string oracle_targeted_checked_condition_impl();
string oracle_targeted_checked_condition();

string oracle_targeted_checked_condition()
{
  for (int attempt = 0; attempt < 12; ++attempt) {
    string cond = oracle_targeted_checked_condition_impl();
    if (!oracle_sql_references_unavailable_function(cond))
      return cond;
  }
  long long a = oracle_int64_range(-1000000LL, 1000000LL);
  long long b = oracle_int64_range(-1000000LL, 1000000LL);
  return oracle_check_equal("(" + to_string(a) + " + " + to_string(b) + ")",
                            to_string(a + b));
}

string oracle_targeted_checked_condition_impl()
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
          "0001-01-08");
    case 1:
      return oracle_check_string(
          "to_char(next_day(date '0001-01-01', 'SUNDAY'), 'YYYY-MM-DD')",
          "0001-01-07");
    case 2:
      return oracle_check_string(
          "to_char(date '0001-01-01', 'FMDAY')", "MONDAY");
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
  string with_base = base;
  size_t pos = with_base.rfind(" from dual");
  if (pos != string::npos)
    with_base.replace(pos, string(" from dual").size(), " from base");
  return gt::render(gt::choice({
    gt::text(base),
    gt::seq({ gt::text("select * from ("), gt::text(base),
              gt::text(") q") }),
    gt::seq({ gt::text("with base as (select 1 x from dual) "),
              gt::text(with_base) }),
    gt::seq({ gt::text("select * from (select * from ("), gt::text(base),
              gt::text(") q0) q1") }),
  }));
}

struct oracle_failure_input_stmt : prod {
  string text;
  oracle_failure_input_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<pair<string, string> > cases = {
      {"number", "to_number('not_a_number')"},
      {"date", "to_date('2024-13-40', 'YYYY-MM-DD')"},
      {"timestamp", "to_timestamp('bad', 'YYYY-MM-DD HH24:MI:SS')"},
      {"raw(2000)", "hextoraw('xyz')"},
      {"integer", "cast('not_integer' as integer)"},
      {"number", "to_binary_double('not_a_double')"},
      {"date", "trunc(date '2024-01-01', 'BADFMT')"},
      {"date", "next_day(date '2024-01-01', 'NOTADAY')"},
      {"interval year to month", "to_yminterval('bad')"},
      {"interval day to second", "to_dsinterval('bad')"},
      {"number", "to_number('$1,234.50', 'BADFMT')"},
    };
    vector<gt::node_ptr> variants;
    for (size_t i = 0; i < cases.size(); ++i) {
      string v = gt::identifier("v", 20);
      string ok = gt::identifier("ok", 20);
      vector<gt::node_ptr> checks = {
        gt::seq({
          gt::text("declare "), gt::text(v), gt::text(" "), gt::text(cases[i].first),
          gt::text("; "), gt::text(ok),
          gt::text(" integer := 0; e exception; begin begin "), gt::text(v),
          gt::text(" := "), gt::text(cases[i].second),
          gt::text("; exception when others then "), gt::text(ok),
          gt::text(" := 1; end; if "), gt::text(ok),
          gt::text(" = 0 then raise e; end if; end;"),
        }),
        gt::seq({
          gt::text("declare "), gt::text(v), gt::text(" "), gt::text(cases[i].first),
          gt::text("; "), gt::text(ok),
          gt::text(" integer := 0; e exception; begin begin begin "),
          gt::text(v), gt::text(" := "), gt::text(cases[i].second),
          gt::text("; exception when others then raise; end;"),
          gt::text(" exception when others then "), gt::text(ok),
          gt::text(" := 1; end; if "), gt::text(ok),
          gt::text(" = 0 then raise e; end if; end;"),
        }),
      };
      variants.push_back(gt::seq({
        gt::choice(std::move(checks)), gt::text(" "), oracle_select_one_tree(),
      }));
    }
    text = render_grammar(gt::choice(std::move(variants)));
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
    e.sql = "greatest(" + a.sql + ", -(" + a.sql + "))";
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
    e.sql = "mod(cast(" + a.sql + " as number), " + to_string(divisor) + ")";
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

string oracle_structured_query_text(bool ivory_oracle = false)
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
                        (op == 2 ? " intersect " :
                         (ivory_oracle ? " except " : " minus ")));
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
        // Dense-rank compares only the selected ORDER BY columns; falling
        // back to full-row order would make equal keys compare unequal.
        return false;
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
  gt::node_ptr base_check = oracle_condition_tree(conds);
  string check = gt::render(gt::choice({
    base_check,
    gt::seq({ gt::text("select * from ("), base_check,
              gt::text(") chk") }),
    gt::seq({ gt::text("select * from ("), base_check,
              gt::text(") chk where 1 = 1") }),
  }));
  prefix += gt::render(gt::seq({
    gt::text(pname), gt::text(" as ("), gt::text(cur), gt::text(") "),
  }));
  return prefix + check;
}

struct oracle_structured_query_stmt : prod {
  string text;
  oracle_structured_query_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    bool ivory_oracle =
        s && s->schema && s->schema->generator &&
        s->schema->generator->kind() == generator_kind::ivorysql_oracle;
    text = oracle_structured_query_text(ivory_oracle);
  }
  bool result_checked() const override { return true; }
  virtual void out(ostream &out) { out << text; }
};

string oracle_builtin_matrix_condition()
{
  vector<gt::node_ptr> groups;
  auto add = [&](std::initializer_list<string> vals) {
    vector<gt::node_ptr> nodes;
    for (auto &v : vals)
      nodes.push_back(gt::text(v));
    groups.push_back(gt::choice(std::move(nodes)));
  };
  add({
        oracle_check_equal("ascii('A')", "65"),
        oracle_check_string("asciistr('abc')", "abc"),
        oracle_check_string("asciistr('中')", "\\4E2D"),
        oracle_check_string("initcap('hello world')", "Hello World"),
        oracle_check_string("lower('ABC')", "abc"),
        oracle_check_string("upper('abc')", "ABC"),
        oracle_check_string("lower('ÄBC')", "äbc"),
        oracle_check_string("upper('äbc')", "ÄBC"),
        oracle_check_equal("ascii('中')", "14989485")});
  add({
        oracle_check_equal("length('abc')", "3"),
        oracle_check_equal("lengthb('abc')", "3"),
        oracle_check_equal("lengthb('中文')", "6"),
        oracle_check_equal("lengthc('abc')", "3"),
        oracle_check_string("lpad('a', 5, 'x')", "xxxxa"),
        oracle_check_string("rpad('a', 5, 'x')", "axxxx"),
        oracle_check_string("lpad('中', 3, '文')", "文文中"),
        oracle_check_string("rpad('中', 3, '文')", "中文文"),
        oracle_check_equal("vsize('中文')", "6")});
  add({
        oracle_check_string("ltrim('  x')", "x"),
        oracle_check_string("rtrim('x  ')", "x"),
        oracle_check_string("trim('  x  ')", "x"),
        oracle_check_string("replace('abc', 'b', 'X')", "aXc"),
        oracle_check_string("translate('abc', 'ab', 'XY')", "XYc"),
        oracle_check_string("replace('abc', 'b', null)", "ac"),
        oracle_check_is_null("translate('abc', '', 'x')")});
  add({
        oracle_check_string("compose('a')", "a"),
        oracle_check_string("decompose('abc')", "abc"),
        oracle_check_string("to_single_byte('abc')", "abc"),
        oracle_check_string("to_multi_byte('abc')", "ａｂｃ"),
        oracle_check_string("to_single_byte('ＡＢＣ')", "ABC"),
        oracle_check_string("to_multi_byte('ABC')", "ＡＢＣ")});
  vector<string> num_conds = {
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
        oracle_check_equal("to_number('$1,234.50', '$9,999.99')", "1234.5"),
        oracle_check_string("to_char(1234.5, 'TM9')", "1234.5"),
        oracle_check_string("to_char(123, 'XXXX')", "   7B")};
  if (oracle_builtin_function_available(nullptr, "remainder")) {
    num_conds.push_back(oracle_check_equal("remainder(7, 3)", "1"));
    num_conds.push_back(oracle_check_equal("remainder(5, 3)", "-1"));
  }
  if (oracle_builtin_function_available(nullptr, "soundex"))
    num_conds.push_back(oracle_check_string("soundex('Smith')", "S530"));
  {
    vector<gt::node_ptr> nodes;
    for (auto &v : num_conds)
      nodes.push_back(gt::text(v));
    groups.push_back(gt::choice(std::move(nodes)));
  }
  add({
        "user is not null",
        "uid is not null",
        "current_date is not null",
        "current_timestamp is not null",
        "localtimestamp is not null",
        "systimestamp is not null",
        "sessiontimezone is not null",
        "dbtimezone is not null",
        "sys_context('userenv', 'current_schema') is not null"});
  add({
        oracle_check_equal("length(to_clob('abc'))", "3"),
        oracle_check_equal("length(to_blob('abc'))", "3"),
        oracle_check_equal("length(to_blob('616263'))", "6"),
        oracle_check_string("to_char(to_clob('abc'))", "abc")});
  return gt::render(gt::choice(std::move(groups)));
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
    vector<gt::node_ptr> blocks;
    long long k = oracle_int64_range(-999999999LL, 999999999LL);
    string ks = std::to_string(k);
    blocks.push_back(gt::seq({
      gt::text("declare a number; b number(10,2); c binary_float;"
               " d binary_double; y integer; exc exception; begin a := "),
      gt::text(ks),
      gt::text("; b := 2.5; c := 1.5; d := 2.5; y := "), gt::text(ks),
      gt::text("; if a <> "), gt::text(ks),
      gt::text(" or b <> 2.5 or c <> 1.5 or d <> 2.5 or y <> "), gt::text(ks),
      gt::text(" then raise exc; end if; end;"),
    }));
    string d = oracle_date_literal_safe();
    string ts = oracle_timestamp_literal_safe();
    blocks.push_back(gt::seq({
      gt::text("declare e date; f timestamp; g timestamp with time zone;"
               " h timestamp with local time zone; i interval year to month;"
               " j interval day to second; exc exception; begin e := date '"),
      gt::text(d), gt::text("'; f := timestamp '"), gt::text(ts),
      gt::text("'; g := timestamp '"), gt::text(ts),
      gt::text(" +00:00'; h := timestamp '"), gt::text(ts),
      gt::text("'; i := interval '2-3' year to month;"
               " j := interval '2 03:04:05' day to second; if e <> date '"),
      gt::text(d), gt::text("' or f <> timestamp '"), gt::text(ts),
      gt::text("' or i <> interval '2-3' year to month"
               " or j <> interval '2 03:04:05' day to second"
               " or g is null or h is null then raise exc; end if; end;"),
    }));
    string tok = oracle_ascii_token();
    if (tok.empty())
      tok = "ab";
    if (tok.size() > 4)
      tok.resize(4);
    string lit = oracle_sql_string(tok);
    blocks.push_back(gt::seq({
      gt::text("declare k char(5); l varchar2(10); m nchar(5);"
               " u varchar2(10); exc exception; begin k := "),
      gt::text(lit), gt::text("; l := "), gt::text(lit), gt::text("; m := "),
      gt::text(lit), gt::text("; u := '中文'; if trim(k) <> trim("),
      gt::text(lit), gt::text(") or l <> "), gt::text(lit),
      gt::text(" or trim(m) <> trim("), gt::text(lit),
      gt::text(") or u <> '中文' then raise exc; end if; end;"),
    }));
    string tok2 = oracle_ascii_token();
    if (tok2.empty())
      tok2 = "abc";
    if (tok2.size() > 8)
      tok2.resize(8);
    string lit2 = oracle_sql_string(tok2);
    blocks.push_back(gt::seq({
      gt::text("declare o raw(4); p long raw; q clob; r blob; exc exception;"
               " begin o := hextoraw('ABCD'); p := hextoraw('AB');"
               " q := to_clob("),
      gt::text(lit2), gt::text("); r := to_blob("), gt::text(lit2),
      gt::text("); if rawtohex(o) <> 'ABCD' or p is null or q is null"
               " or r is null or length(q) <> "),
      gt::text(std::to_string(tok2.size())), gt::text(" or length(r) <> "),
      gt::text(std::to_string(tok2.size())),
      gt::text(" then raise exc; end if; end;"),
    }));
    blocks.push_back(gt::seq({
      gt::text("declare u xmltype; exc exception; begin"
               " u := xmltype('<root><n>1</n></root>');"
               " if u is null then raise exc; end if; end;"),
    }));
    blocks.push_back(gt::seq({
      gt::text("declare b boolean := true; c boolean; exc exception; begin"
               " c := (1 = 1); if not b or not c then raise exc; end if;"
               " c := false; if c then raise exc; end if; end;"),
    }));
    blocks.push_back(gt::seq({
      gt::text("declare r rowid; u urowid; exc exception; begin"
               " if r is not null or u is not null then raise exc; end if; end;"),
    }));
    long long pv = oracle_int64_range(-1000000LL, 1000000LL);
    long long qv = oracle_int64_range(0LL, 1000000LL);
    if (oracle_type_available(s, "pls_integer") &&
        oracle_type_available(s, "simple_integer"))
      blocks.push_back(gt::seq({
        gt::text("declare p pls_integer; q simple_integer; exc exception; begin"
                 " p := "),
        gt::text(std::to_string(pv)), gt::text("; q := "),
        gt::text(std::to_string(qv)), gt::text("; if p <> "),
        gt::text(std::to_string(pv)), gt::text(" or q <> "),
        gt::text(std::to_string(qv)),
        gt::text(" then raise exc; end if; end;"),
      }));
    if (oracle_type_available(s, "nvarchar2"))
      blocks.push_back(gt::seq({
        gt::text("declare n nvarchar2(10); exc exception; begin n := "),
        gt::text(lit), gt::text("; if n <> "), gt::text(lit),
        gt::text(" then raise exc; end if; end;"),
      }));
    gt::node_ptr block = gt::choice(std::move(blocks));
    vector<gt::node_ptr> wrappers = {
      gt::seq({ block, gt::text(" "), oracle_select_one_tree() }),
      gt::seq({
        gt::text("declare pad number := "), gt::text(gt::int_literal(0, 99)),
        gt::text("; begin null; end; "), block, gt::text(" "),
        oracle_select_one_tree(),
      }),
    };
    text = render_grammar(gt::choice(std::move(wrappers)));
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
  if (canon == "bytea" || canon == "blob") {
    if (oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_raw"))
      return "utl_raw.cast_to_raw(" +
             oracle_sql_string(oracle_bc_word(1, 24)) + ")";
    return "hextoraw('" + oracle_random_hex(
        static_cast<size_t>(oracle_int(1, 24))) + "')";
  }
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
          ? (oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_raw")
                 ? "utl_raw.cast_to_raw('ab')"
                 : "hextoraw('6162')")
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
  if (fn.find("regexp_") == 0 && oracle_bc_type_is_integer(ty)) {
    // Keep start/nth/subexpr positions in valid ranges while preserving
    // randomized match patterns and flags.
    expr = (fn == "regexp_instr" && idx == 4) ? "0" : "1";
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
  if (fn == "make_interval") {
    if (t.params.size() >= 7 && idx == 6) {
      expr = "1.5";
      return true;
    }
    if (idx < 6 && oracle_bc_type_is_integer(ty)) {
      expr = to_string(oracle_int(0, 2));
      return true;
    }
    return false;
  }
  if ((fn == "lpad" || fn == "rpad") && t.params.size() >= 2) {
    if (idx == 1 && oracle_bc_type_is_integer(ty)) {
      expr = to_string(oracle_int(1, 12));
      return true;
    }
    if (idx == 2 && oracle_bc_type_is_string(ty)) {
      expr = oracle_sql_string("ab");
      return true;
    }
    return false;
  }
  if (fn == "repeat" && t.params.size() >= 2 && idx == 1 &&
      oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(1, 4));
    return true;
  }
  if ((fn == "left" || fn == "right") && t.params.size() >= 2 &&
      idx == 1 && oracle_bc_type_is_integer(ty)) {
    expr = to_string(oracle_int(1, 12));
    return true;
  }
  if (fn == "overlay" && t.params.size() >= 3) {
    if (idx == 2 && oracle_bc_type_is_integer(ty)) {
      expr = to_string(oracle_int(1, 5));
      return true;
    }
    if (idx == 3 && oracle_bc_type_is_integer(ty)) {
      expr = to_string(oracle_int(1, 5));
      return true;
    }
    return false;
  }
  if (fn == "instr" && t.params.size() >= 3) {
    if (idx == 2 && oracle_bc_type_is_integer(ty)) {
      expr = "1";
      return true;
    }
    if (idx == 3 && oracle_bc_type_is_integer(ty)) {
      expr = "1";
      return true;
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

string oracle_bc_catalog_type_name(scope *s)
{
  if (s && s->schema) {
    auto types = s->schema->common_types();
    if (!types.empty()) {
      sqltype *picked =
          types[oracle_int(0, static_cast<int>(types.size()) - 1)];
      string name = schema::base_type_name(picked->name);
      if (!name.empty())
        return name;
    }
  }
  return "int4";
}

bool oracle_bc_is_temporal_type(const string &type)
{
  return type == "date" || type == "time" || type == "timetz" ||
         type == "timestamp" || type == "timestamptz" ||
         type == "oradate" || type == "oratimestamp" ||
         type == "oratimestamptz" || type == "oratimestampltz" ||
         type == "interval" || type == "dsinterval" ||
         type == "yminterval";
}

string oracle_bc_special_argument_literal(
    scope *s, const builtin_arg_policy::special_argument rule,
    const builtin_catalog::target &t, size_t index,
    const vector<string> &arg_types)
{
  using builtin_arg_policy::special_argument;
  (void)t;
  switch (rule) {
  case special_argument::catalog_type_name:
    return oracle_sql_string(oracle_bc_catalog_type_name(s));
  case special_argument::invalid_oid:
    return "0";
  case special_argument::date_part_field: {
    string field = "day";
    if (index + 1 < arg_types.size() &&
        (arg_types[index + 1] == "time" ||
         arg_types[index + 1] == "timetz"))
      field = "hour";
    return oracle_sql_string(field);
  }
  case special_argument::date_trunc_field:
    return oracle_sql_string("day");
  case special_argument::timezone_name:
    return oracle_sql_string("UTC");
  case special_argument::timezone_interval:
    return oracle_sql_string("01:02:03");
  case special_argument::encoding_name:
    return oracle_sql_string("UTF8");
  case special_argument::encode_format:
    return oracle_sql_string("hex");
  case special_argument::hex_text:
    return oracle_sql_string("616263");
  case special_argument::regex_pattern:
    return oracle_sql_string("[a-z]+");
  case special_argument::regex_replacement:
    return oracle_sql_string("x");
  case special_argument::regex_flags:
    return oracle_sql_string("i");
  case special_argument::regex_position:
    return "1";
  case special_argument::regex_occurrence:
    return "1";
  case special_argument::angle_value:
    return to_string(oracle_int(-99, 99) / 100.0);
  case special_argument::acosh_value:
    return to_string((100 + oracle_int(1, 500)) / 100.0);
  case special_argument::positive_value:
    return to_string(oracle_int(1, 500) / 100.0);
  case special_argument::exp_value:
    return to_string(oracle_int(-300, 300) / 100.0);
  case special_argument::log_base:
    return to_string(oracle_int(2, 10)) + ".0";
  case special_argument::power_base:
    return to_string(oracle_int(50, 500) / 100.0);
  case special_argument::power_exponent:
    return to_string(oracle_int(-200, 300) / 100.0);
  case special_argument::factorial_integer:
    return to_string(oracle_int(1, 10));
  case special_argument::positive_fraction:
    return to_string(oracle_int(50, 500) / 100.0);
  case special_argument::zero_index:
    return "0";
  case special_argument::byte_value:
    return to_string(oracle_int(0, 255));
  case special_argument::bit_value:
    return oracle_chance(1, 2) ? "1" : "0";
  case special_argument::date_input_text:
    return oracle_sql_string("2024-01-02");
  case special_argument::date_format_text:
    return oracle_sql_string("YYYY-MM-DD");
  case special_argument::timestamp_input_text:
    return oracle_sql_string("2024-01-02 03:04:05");
  case special_argument::timestamp_format_text:
    return oracle_sql_string("YYYY-MM-DD HH24:MI:SS");
  case special_argument::to_char_format: {
    string first = arg_types.empty() ? "" : arg_types[0];
    if (first == "interval" || first == "dsinterval" ||
        first == "yminterval")
      return oracle_sql_string("HH24:MI:SS");
    if (oracle_bc_is_temporal_type(first))
      return oracle_sql_string("YYYY-MM-DD HH24:MI:SS");
    return oracle_sql_string("999999");
  }
  case special_argument::number_input_text:
    return oracle_sql_string("123");
  case special_argument::number_format_text:
    return oracle_sql_string("999");
  case special_argument::json_array_literal:
    return oracle_sql_string("[1,2,3]");
  case special_argument::none:
    break;
  }
  return "1";
}

string oracle_bc_build_function(scope *s, const builtin_catalog::target &t,
                                string &check_kind)
{
  string callee = t.schema + "." + t.name;
  vector<string> args;
  vector<string> arg_types;
  for (const auto &p : t.params)
    arg_types.push_back(oracle_bc_lower(schema::base_type_name(p.type_name)));
  if (t.name == "generate_series" &&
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
      const auto rule = builtin_arg_policy::argument_rule(
          t.name, i, arg_types[i], &arg_types);
      if (rule != builtin_arg_policy::special_argument::none)
        expr = oracle_bc_special_argument_literal(s, rule, t, i, arg_types);
      else if (!oracle_bc_typical_arg(t, i, expr))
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
    int sim = oracle_edit_distance_similarity(s1, s2);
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
  string raw = oracle_pkg_member_available(nullptr, "utl_raw", "cast_to_raw")
                   ? "utl_raw.cast_to_raw(" + q + ")"
                   : "hextoraw('" + oracle_ascii_hex(tok) + "')";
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
    body << "dbms_output.disable(); "
         << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put_line(" << qtok << "); "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok << " then raise exc; end if; "
         << "dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "disable") {
    ostringstream body;
    body << "dbms_output.disable(); "
         << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.disable();";
    return oracle_bc_block("", body.str());
  }
  if (t.name == "put_line") {
    ostringstream body;
    body << "dbms_output.disable(); "
         << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put_line(" << qtok << "); "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok
         << " or st <> 0 then raise exc; end if; dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "put") {
    ostringstream body;
    body << "dbms_output.disable(); "
         << "dbms_output.enable(" << bufsize << "); "
         << "dbms_output.put(" << qtok << "); "
         << "dbms_output.new_line; "
         << "dbms_output.get_line(line, st); "
         << "if line is null or line <> " << qtok
         << " or st <> 0 then raise exc; end if; dbms_output.disable();";
    return oracle_bc_block("line varchar2(4000); st integer;", body.str());
  }
  if (t.name == "new_line") {
    ostringstream body;
    body << "dbms_output.disable(); "
         << "dbms_output.enable(" << bufsize << "); "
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
    body << "dbms_output.disable(); "
         << "dbms_output.enable(" << bufsize << "); "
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
  body << "dbms_output.disable(); "
       << "dbms_output.enable(" << bufsize << "); "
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
  if (t.name == "commit" || t.name == "rollback") {
    // COMMIT/ROLLBACK must be the entire statement so the runner executes it
    // in autocommit mode; wrapping it in a block or sending a second statement
    // fails on a closed transaction.
    check_kind = "transaction";
    return "call " + oracle_bc_pkg_call(t, {}) + ";";
  }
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
    bool use_current = oracle_generator_is_ivory()
                           ? true
                           : (oracle_bc_typical_inputs
                                  ? true
                                  : oracle_chance(1, 2));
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
      string raw = oracle_pkg_member_available(nullptr, "utl_raw",
                                              "cast_to_raw")
                       ? "utl_raw.cast_to_raw(" + qtok + ")"
                       : "hextoraw('" + oracle_ascii_hex(tok) + "')";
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
    plan.checked = !(t.name == "commit" || t.name == "rollback");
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
  bool force_autocommit = false;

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
    force_autocommit = (t.package == "dbms_transaction" &&
                        (t.name == "commit" || t.name == "rollback"));
    if (text.empty())
      text = "select 1 from dual";
  }
  bool result_checked() const override { return checked; }
  bool requires_autocommit() const override { return force_autocommit; }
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
  vector<target_rotation::target_entry> entries;
  entries.reserve(choices.size());
  for (const auto *t : choices)
    entries.push_back({ t->id, 1 });
  target_rotation::rotator &rot = target_rotation::rotator::global();
  if (!rot.enabled())
    return choices[oracle_int(0, static_cast<int>(choices.size()) - 1)];
  std::string picked = rot.pick(entries, smith::rng);
  for (const auto *t : choices)
    if (t->id == picked)
      return t;
  return choices[oracle_int(0, static_cast<int>(choices.size()) - 1)];
}

} // namespace

void oracle_set_active_scope(struct scope *s)
{
  oracle_active_scope = s;
}

bool oracle_available_pkg_random(scope *s)
{
  return oracle_pkg_member_available(s, "dbms_random", "normal") ||
         oracle_pkg_member_available(s, "dbms_random", "random") ||
         oracle_pkg_member_available(s, "dbms_random", "value") ||
         oracle_pkg_member_available(s, "dbms_random", "string");
}

bool oracle_available_pkg_diag(scope *s)
{
  return oracle_pkg_member_available(s, "dbms_utility",
                                     "format_error_backtrace") ||
         oracle_pkg_member_available(s, "dbms_utility", "format_error_stack") ||
         oracle_pkg_member_available(s, "utl_match", "edit_distance") ||
         oracle_pkg_member_available(s, "utl_match",
                                     "edit_distance_similarity") ||
         oracle_pkg_member_available(s, "utl_match", "jaro_winkler") ||
         oracle_pkg_member_available(s, "utl_url", "escape") ||
         oracle_pkg_member_available(s, "utl_url", "unescape");
}

bool oracle_available_pkg_safe(scope *s)
{
  return oracle_pkg_member_available(s, "dbms_output", "enable") ||
         oracle_pkg_member_available(s, "dbms_output", "disable") ||
         oracle_pkg_member_available(s, "dbms_output", "put_line") ||
         oracle_pkg_member_available(s, "dbms_output", "put") ||
         oracle_pkg_member_available(s, "dbms_output", "new_line") ||
         oracle_pkg_member_available(s, "dbms_random", "initialize") ||
         oracle_pkg_member_available(s, "dbms_random", "seed") ||
         oracle_pkg_member_available(s, "dbms_random", "terminate") ||
         oracle_pkg_member_available(s, "dbms_application_info",
                                     "set_client_info") ||
         oracle_pkg_member_available(s, "dbms_application_info", "set_action") ||
         oracle_pkg_member_available(s, "dbms_application_info", "set_module") ||
         oracle_pkg_member_available(s, "utl_file", "fclose_all");
}

bool oracle_available_sys_matrix(scope *s)
{
  return oracle_pkg_member_available(s, "utl_raw", "cast_to_raw");
}

bool oracle_available_utl_raw_cast_varchar2(scope *s)
{
  return oracle_pkg_member_available(s, "utl_raw", "cast_to_varchar2");
}

bool oracle_available_raise_application_error(scope *s)
{
  return oracle_builtin_function_available(s, "raise_application_error");
}

bool oracle_available_autonomous_tx(scope *s)
{
  return oracle_builtin_function_available(s, "dblink_exec");
}

shared_ptr<prod> make_builtin_target_production(
    struct scope *s, const builtin_catalog::target &target, bool typical_inputs)
{
  if (target.family == "pg_builtin_function")
    return pg_builtin::make_target_production(s, target, typical_inputs);
  oracle_set_active_scope(s);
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
      2, true, oracle_available_pkg_random,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_random_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_diag_func", "SelectStmt",
      "Oracle SELECT DBMS_UTILITY/UTL_MATCH/UTL_URL functions",
      2, true, oracle_available_pkg_diag,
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
      2, true, oracle_available_pkg_safe,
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
      1, true, oracle_available_sys_matrix,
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
      1, true, oracle_available_raise_application_error,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_exception_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_control", "DoStmt",
      "Oracle PL/SQL CASE/nested block/ELSIF control flow",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_control_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_reverse_loop", "DoStmt",
      "Oracle PL/SQL REVERSE FOR loop count assertion",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_reverse_loop_stmt>((prod *)0, s);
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
      1, true, oracle_available_autonomous_tx,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_autonomous_tx_stmt>((prod *)0, s);
      } },
    { "oracle_raise_exception_using", "DoStmt",
      "Oracle RAISE EXCEPTION USING message/errnum",
      1, true, oracle_available_raise_application_error,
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
      1, true, oracle_available_raise_application_error,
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
      2, true, oracle_available_utl_raw_cast_varchar2,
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
    { "oracle_lob_raw_type_lifecycle", "DoStmt",
      "Oracle RAW/LONG RAW/BLOB/NCLOB/TIMESTAMP WITH LOCAL TIME ZONE "
      "PL/SQL assignment and exception-path lifecycle",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return scenario_prods::make_oracle_lob_raw_type_lifecycle(s);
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
        return make_builtin_target_production(s, *t, true);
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
    "oracle_sys_function_matrix",
    // Observed zero-OK in a 10-minute IvorySQL Oracle run (2026-12-27):
    // package overload calls fail with XX000 "more than one functions or
    // procedures match this call"; type body syntax is rejected.
    "oracle_package_overload",
    "oracle_type_body"
  };
  return unsupported.count(name) == 0;
}

vector<statement_family> ivory_oracle_statement_families()
{
  // The registry keeps the full Oracle-compatible family table; the
  // ivorysql_oracle factory applies oracle_family_ivorysql_supported() as its
  // support matrix (unless --include-ivory-unsupported is set for probing).
  return oracle_statement_families();
}