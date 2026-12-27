/// @file
/// @brief Type-range metadata and SQL literal generation.

#include "type_value.hh"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>

namespace type_value {

namespace {

std::string trim(std::string s)
{
  size_t first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return "";
  size_t last = s.find_last_not_of(" \t\r\n");
  return s.substr(first, last - first + 1);
}

std::string lower_ascii(std::string s)
{
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string strip_schema_and_quotes(std::string name)
{
  name = trim(name);
  // Strip a type modifier such as varchar(20), numeric(10, 2) or
  // timestamp(3) with time zone, preserving any trailing timezone phrase.
  size_t lparen = name.find('(');
  if (lparen != std::string::npos) {
    size_t rparen = name.find(')', lparen + 1);
    if (rparen != std::string::npos) {
      std::string before = trim(name.substr(0, lparen));
      std::string after = trim(name.substr(rparen + 1));
      name = after.empty() ? before : before + " " + after;
    }
  }
  size_t dot = name.rfind('.');
  if (dot != std::string::npos && dot + 1 < name.size())
    name = name.substr(dot + 1);
  if (name.size() >= 2 && name.front() == '"' && name.back() == '"') {
    std::string out;
    for (std::string::size_type i = 1; i + 1 < name.size(); ++i) {
      out.push_back(name[i]);
      if (name[i] == '"' && i + 2 < name.size() && name[i + 1] == '"')
        ++i;
    }
    name = out;
  }
  return lower_ascii(trim(name));
}

std::string canonicalize_normalized(const std::string &n)
{
  if (n == "boolean" || n == "bool")
    return "bool";
  if (n == "smallint" || n == "int2" || n == "tinyint")
    return "int2";
  if (n == "integer" || n == "int" || n == "int4" ||
      n == "pls_integer" || n == "binary_integer" || n == "simple_integer")
    return "int4";
  if (n == "bigint" || n == "int8")
    return "int8";
  if (n == "real" || n == "float4" || n == "binary_float")
    return "float4";
  if (n == "double precision" || n == "double" || n == "float8" ||
      n == "float" || n == "binary_double")
    return "float8";
  if (n == "numeric" || n == "decimal" || n == "dec" || n == "number" ||
      n == "decimal_double")
    return "numeric";
  if (n == "varchar" || n == "varchar2" || n == "nvarchar2" ||
      n == "character varying" || n == "char varying" || n == "nvarchar")
    return "varchar";
  if (n == "char" || n == "character" || n == "bpchar" || n == "nchar" ||
      n == "national character")
    return "bpchar";
  if (n == "text" || n == "clob" || n == "nclob" || n == "long" ||
      n == "string")
    return "text";
  if (n == "date")
    return "date";
  if (n == "time" || n == "time without time zone")
    return "time";
  if (n == "timetz" || n == "time with time zone")
    return "timetz";
  if (n == "timestamp" || n == "timestamp without time zone")
    return "timestamp";
  if (n == "timestamptz" || n == "timestamp with time zone")
    return "timestamptz";
  if (n == "interval")
    return "interval";
  if (n == "bytea" || n == "blob" || n == "raw" || n == "long raw")
    return "bytea";
  if (n == "uuid")
    return "uuid";
  if (n == "json" || n == "jsonb")
    return "json";
  if (n == "bit varying" || n == "varbit")
    return "varbit";
  if (n == "bit")
    return "bit";
  if (n == "xml")
    return "xml";
  if (n == "name")
    return "name";
  return n;
}

uint64_t next_u64(std::mt19937_64 &rng)
{
  return static_cast<uint64_t>(rng());
}

long long random_int(std::mt19937_64 &rng, long long lo, long long hi)
{
  if (lo >= hi)
    return lo;
  std::uniform_int_distribution<long long> dist(lo, hi);
  return dist(rng);
}

double random_double(std::mt19937_64 &rng, double lo, double hi)
{
  if (!(lo < hi))
    return lo;
  std::uniform_real_distribution<double> dist(lo, hi);
  return dist(rng);
}

int random_at_most(std::mt19937_64 &rng, int upper)
{
  if (upper <= 0)
    return 0;
  return static_cast<int>(next_u64(rng) % static_cast<uint64_t>(upper + 1));
}

std::string random_ascii(std::mt19937_64 &rng, int len)
{
  static const char alphabet[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
      " _-.,/;:'";
  std::string out;
  out.reserve(static_cast<size_t>(std::max(0, len)));
  for (int i = 0; i < len; ++i)
    out.push_back(alphabet[next_u64(rng) % (sizeof(alphabet) - 1)]);
  return out;
}

std::string random_text(std::mt19937_64 &rng, int max_len, bool exact)
{
  if (max_len < 0)
    max_len = 0;
  if (exact)
    return random_ascii(rng, max_len);
  int upper = std::min(max_len, 64);
  int len = random_at_most(rng, upper);
  return random_ascii(rng, len);
}

std::string random_digits(std::mt19937_64 &rng, int count)
{
  if (count <= 0)
    return "";
  std::string out;
  out.reserve(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i)
    out.push_back(static_cast<char>('0' + (next_u64(rng) % 10)));
  return out;
}

std::string numeric_literal(const spec &sp, std::mt19937_64 &rng, mode m)
{
  int precision = sp.precision;
  int scale = sp.scale;
  if (precision > 0 && scale < 0)
    scale = 0;
  if (precision > 0 && scale > precision)
    scale = precision;

  bool negative = (next_u64(rng) & 1) != 0;
  if (precision > 0) {
    if (m == mode::failure) {
      // One more integer digit than the column precision can hold.
      std::string out = random_digits(rng, precision + 1);
      if (scale > 0)
        out += "." + random_digits(rng, scale);
      return (negative ? "-" : "") + out;
    }
    int int_digits = std::max(0, precision - scale);
    if (m == mode::boundary) {
      std::string out;
      if (int_digits > 0)
        out = std::string(static_cast<size_t>(int_digits), '9');
      if (scale > 0)
        out += std::string(1, '.') + std::string(static_cast<size_t>(scale), '9');
      if (out.empty())
        out = "0";
      return (negative ? "-" : "") + out;
    }
    std::string int_part;
    if (int_digits > 0) {
      int len = 1 + static_cast<int>(next_u64(rng) %
          static_cast<uint64_t>(std::max(1, int_digits)));
      int_part = random_digits(rng, len);
      size_t nz = int_part.find_first_not_of('0');
      if (nz == std::string::npos)
        int_part = "0";
      else if (nz > 0)
        int_part.erase(0, nz);
    } else {
      int_part = "0";
    }
    std::string out = int_part;
    if (scale > 0) {
      int frac_len = random_at_most(rng, scale);
      if (frac_len > 0)
        out += "." + random_digits(rng, frac_len);
    }
    return (negative ? "-" : "") + out;
  }

  if (m == mode::failure) {
    // Unrestricted numeric accepts arbitrary precision: an invalid text
    // literal is the only portable way to exercise the cast failure path.
    return sql_quote("__sqlsmith_invalid_numeric__");
  }
  if (m == mode::boundary) {
    static const char *bounds[] = {
      "0",
      "-999999999999999999.999999",
      "999999999999999999.999999",
      "999999999999999999999999999999.999999999",
      "-0.000000000000000000000001",
      "0.000000000000000000000001"
    };
    return bounds[next_u64(rng) %
                  (sizeof(bounds) / sizeof(bounds[0]))];
  }
  if ((next_u64(rng) % 5) == 0) {
    int int_digits = 1 + random_at_most(rng, 30);
    int frac_digits = random_at_most(rng, 12);
    std::string digits = random_digits(rng, int_digits);
    size_t nz = digits.find_first_not_of('0');
    if (nz == std::string::npos)
      digits = "0";
    else if (nz > 0)
      digits.erase(0, nz);
    std::string out = digits;
    if (frac_digits > 0)
      out += "." + random_digits(rng, frac_digits);
    return (negative ? "-" : "") + out;
  }
  long long whole = random_int(rng, -99999999LL, 99999999LL);
  int frac_len = random_at_most(rng, 6);
  std::ostringstream out;
  if (negative && whole > 0)
    out << "-";
  out << std::llabs(whole);
  if (frac_len > 0)
    out << "." << random_digits(rng, frac_len);
  return out.str();
}

std::string text_literal(const spec &sp, std::mt19937_64 &rng, mode m)
{
  int max_len = sp.length >= 0 ? sp.length : std::max(0, sp.default_length);
  std::string value;
  if (m == mode::failure) {
    int extra = std::min(8, std::max(1, max_len / 4 + 1));
    value = random_ascii(rng, max_len + extra);
  } else if (m == mode::boundary) {
    unsigned pick = static_cast<unsigned>(next_u64(rng) % 3);
    if (pick == 0)
      value = "";
    else if (pick == 1 && sp.length < 0)
      value = random_ascii(rng, 1024); // long text / TOAST-scale value
    else
      value = random_text(rng, max_len, true);
  } else {
    // Occasionally emit a long value for unbounded text columns so TOAST and
    // length-sensitive paths are exercised, while most rows stay small.
    if (sp.length < 0 && (next_u64(rng) % 25) == 0) {
      value = random_ascii(rng, 256 + static_cast<int>(next_u64(rng) % 768));
    } else {
      value = random_text(rng, max_len, false);
    }
  }
  return sql_quote(value);
}

std::string format_bound_double(const spec &sp, double value)
{
  std::ostringstream out;
  out << std::setprecision(sp.base == "float4" ? 9 : 17) << value;
  return out.str();
}

struct ymd_value {
  int year;
  int month;
  int day;
};

bool is_leap_year(int year)
{
  return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int days_in_month(int year, int month)
{
  static const int month_days[] = {31, 28, 31, 30, 31, 30,
                                   31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12)
    return 1;
  if (month == 2 && is_leap_year(year))
    return 29;
  return month_days[month - 1];
}

ymd_value random_ymd(std::mt19937_64 &rng)
{
  ymd_value out;
  out.year = 1900 + random_at_most(rng, 200);
  out.month = 1 + random_at_most(rng, 11);
  out.day = 1 + random_at_most(rng, days_in_month(out.year, out.month) - 1);
  return out;
}

std::string date_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure) {
    static const char *bad[] = {
      "2023-02-30", "2023-13-01", "not-a-date"
    };
    return sql_quote(bad[next_u64(rng) % 3]);
  }
  static const char *boundaries[] = {
    "'0001-01-01'", "'9999-12-31'", "'2024-02-29'", "'1970-01-01'"
  };
  if (m == mode::boundary)
    return boundaries[next_u64(rng) %
                      (sizeof(boundaries) / sizeof(boundaries[0]))];
  ymd_value d = random_ymd(rng);
  std::ostringstream out;
  out << std::setfill('0') << "'" << std::setw(4) << d.year << "-"
      << std::setw(2) << d.month << "-" << std::setw(2) << d.day << "'";
  return out.str();
}

std::string time_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("25:61:61");
  if (m == mode::boundary)
    return (next_u64(rng) & 1) ? "'00:00:00'" : "'23:59:59.999999'";
  std::ostringstream out;
  out << std::setfill('0') << "'" << std::setw(2) << random_at_most(rng, 23)
      << ":" << std::setw(2) << random_at_most(rng, 59)
      << ":" << std::setw(2) << random_at_most(rng, 59) << "'";
  return out.str();
}

std::string timestamp_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("2023-02-30 25:61:61");
  if (m == mode::boundary)
    return (next_u64(rng) & 1) ? "'0001-01-01 00:00:00'"
                               : "'9999-12-31 23:59:59.999999'";
  ymd_value d = random_ymd(rng);
  std::ostringstream out;
  out << std::setfill('0') << "'" << std::setw(4) << d.year << "-"
      << std::setw(2) << d.month << "-" << std::setw(2) << d.day << " "
      << std::setw(2) << random_at_most(rng, 23) << ":"
      << std::setw(2) << random_at_most(rng, 59) << ":"
      << std::setw(2) << random_at_most(rng, 59) << "'";
  return out.str();
}

std::string interval_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("not an interval");
  if (m == mode::boundary)
    return (next_u64(rng) & 1) ? "'0 days'" : "'100000 days'";
  static const char *units[] = {"days", "hours", "minutes", "seconds",
                                "months", "years"};
  long long n = random_int(rng, -1000, 1000);
  std::string text = std::to_string(n) + " " +
      units[next_u64(rng) % (sizeof(units) / sizeof(units[0]))];
  return sql_quote(text);
}

std::string bytea_literal(std::mt19937_64 &rng, mode m)
{
  int len = m == mode::boundary
      ? ((next_u64(rng) & 1) ? 0 : 16)
      : static_cast<int>(next_u64(rng) % 17);
  std::string hex;
  hex.reserve(static_cast<size_t>(len * 2));
  static const char digits[] = "0123456789ABCDEF";
  for (int i = 0; i < len; ++i) {
    unsigned char b = static_cast<unsigned char>(next_u64(rng) & 0xff);
    hex.push_back(digits[b >> 4]);
    hex.push_back(digits[b & 0x0f]);
  }
  if (m == mode::failure) {
    hex = "A"; // odd number of hex digits: invalid bytea input
  }
  return "'\\x" + hex + "'";
}

std::string uuid_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("not-a-uuid");
  if (m == mode::boundary)
    return "'00000000-0000-0000-0000-000000000000'";
  auto hexblock = [&](int n) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < n; ++i)
      out.push_back(digits[next_u64(rng) & 0x0f]);
    return out;
  };
  std::string out = hexblock(8) + "-" + hexblock(4) + "-4" +
      hexblock(3) + "-";
  // RFC 4122 variant nibble 8..b.
  static const char variant[] = "89ab";
  out.push_back(variant[next_u64(rng) % 4]);
  out += hexblock(3) + "-" + hexblock(12);
  return sql_quote(out);
}

std::string json_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("{\"k\":");
  if (m == mode::boundary)
    return (next_u64(rng) & 1) ? sql_quote("null")
                               : sql_quote("[]");
  int kind = static_cast<int>(next_u64(rng) % 3);
  std::ostringstream out;
  if (kind == 0) {
    std::string text = random_ascii(rng, 1 + random_at_most(rng, 8));
    std::string json_text = "\"";
    for (unsigned char ch : text) {
      switch (ch) {
      case '"':
        json_text += "\\\"";
        break;
      case '\\':
        json_text += "\\\\";
        break;
      case '\b':
        json_text += "\\b";
        break;
      case '\f':
        json_text += "\\f";
        break;
      case '\n':
        json_text += "\\n";
        break;
      case '\r':
        json_text += "\\r";
        break;
      case '\t':
        json_text += "\\t";
        break;
      default:
        if (ch < 0x20) {
          static const char hex[] = "0123456789abcdef";
          json_text += "\\u00";
          json_text.push_back(hex[(ch >> 4) & 0xf]);
          json_text.push_back(hex[ch & 0xf]);
        } else {
          json_text.push_back(static_cast<char>(ch));
        }
        break;
      }
    }
    json_text += "\"";
    out << "{\"a\": " << random_int(rng, -1000, 1000)
        << ", \"s\": " << json_text << "}";
  } else if (kind == 1) {
    out << "[" << random_int(rng, -100, 100) << ", "
        << random_int(rng, -100, 100) << "]";
  } else {
    out << "true";
  }
  return sql_quote(out.str());
}

std::string bit_literal(const spec &sp, std::mt19937_64 &rng, mode m)
{
  int max_len = sp.length >= 0 ? sp.length : 32;
  if (m == mode::failure)
    return "B'2'";
  int len = max_len;
  if (sp.base == "varbit" && m != mode::boundary)
    len = random_at_most(rng, max_len);
  std::string bits;
  bits.reserve(static_cast<size_t>(len));
  if (m == mode::boundary) {
    bool zero = (next_u64(rng) & 1) != 0;
    bits.assign(static_cast<size_t>(std::max(0, len)), zero ? '0' : '1');
  } else {
    for (int i = 0; i < len; ++i)
      bits.push_back((next_u64(rng) & 1) ? '1' : '0');
  }
  return "B'" + bits + "'";
}

std::string inet_literal(const spec &sp, std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("999.999.999.999/99");
  if (m == mode::boundary)
    return (sp.base == "cidr")
        ? ((next_u64(rng) & 1) ? "'0.0.0.0/0'" : "'255.255.255.255/32'")
        : ((next_u64(rng) & 1) ? "'0.0.0.0'" : "'::1'");
  if (sp.base != "cidr" && (next_u64(rng) % 4) == 0) {
    std::ostringstream out;
    out << "'2001:db8::" << std::hex << (next_u64(rng) & 0xffff) << "'";
    return out.str();
  }
  std::ostringstream out;
  unsigned int a = 1 + static_cast<unsigned int>(random_at_most(rng, 223));
  unsigned int b = static_cast<unsigned int>(random_at_most(rng, 255));
  unsigned int c = static_cast<unsigned int>(random_at_most(rng, 255));
  unsigned int d = static_cast<unsigned int>(random_at_most(rng, 255));
  if (sp.base == "cidr") {
    int prefix = 8 + random_at_most(rng, 22); // 8..30
    unsigned int ip = (a << 24) | (b << 16) | (c << 8) | d;
    unsigned int mask = (~0u) << (32 - prefix);
    ip &= mask;
    out << "'" << ((ip >> 24) & 0xff) << "." << ((ip >> 16) & 0xff) << "."
        << ((ip >> 8) & 0xff) << "." << (ip & 0xff) << "/" << prefix << "'";
    return out.str();
  }
  out << "'" << a << "." << b << "." << c << "." << d << "'";
  return out.str();
}

std::string macaddr_literal(const spec &sp, std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("zz:zz:zz");
  int groups = sp.base == "macaddr8" ? 8 : 6;
  if (m == mode::boundary) {
    std::string out;
    for (int i = 0; i < groups; ++i) {
      if (i)
        out += ":";
      out += (next_u64(rng) & 1) ? "00" : "ff";
    }
    return sql_quote(out);
  }
  static const char hex[] = "0123456789abcdef";
  std::string out;
  for (int i = 0; i < groups; ++i) {
    if (i)
      out += ":";
    out.push_back(hex[next_u64(rng) & 0xf]);
    out.push_back(hex[next_u64(rng) & 0xf]);
  }
  return sql_quote(out);
}

std::string xml_literal(std::mt19937_64 &rng, mode m)
{
  if (m == mode::failure)
    return sql_quote("<root><child></root>");
  if (m == mode::boundary)
    return (next_u64(rng) & 1) ? sql_quote("<root/>")
                               : sql_quote("<?xml version=\"1.0\"?><a>1</a>");
  std::ostringstream out;
  out << "<row id=\"" << random_int(rng, -1000, 1000) << "\">"
      << random_ascii(rng, 1 + random_at_most(rng, 12))
      << "<n>" << random_int(rng, -100, 100) << "</n></row>";
  return sql_quote(out.str());
}

} // namespace

std::string canonical_name(const std::string &type_name)
{
  std::string n = strip_schema_and_quotes(type_name);
  // Collapse repeated internal whitespace for phrases like "double precision".
  std::string collapsed;
  bool space = false;
  for (char c : n) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      space = true;
      continue;
    }
    if (space && !collapsed.empty())
      collapsed.push_back(' ');
    space = false;
    collapsed.push_back(c);
  }
  return canonicalize_normalized(collapsed);
}

std::string sql_quote(const std::string &text)
{
  std::string out = "'";
  for (char c : text) {
    if (c == '\'')
      out += "''";
    else
      out.push_back(c);
  }
  out += "'";
  return out;
}

bool builtin_spec(const std::string &type_name, spec &out)
{
  out = spec();
  std::string n = canonical_name(type_name);
  out.base = n;
  if (n == "bool") {
    out.kind = family::boolean;
    return true;
  }
  if (n == "int2") {
    out.kind = family::integer;
    out.min_int = -32768;
    out.max_int = 32767;
    return true;
  }
  if (n == "int4") {
    out.kind = family::integer;
    out.min_int = std::numeric_limits<int32_t>::min();
    out.max_int = std::numeric_limits<int32_t>::max();
    return true;
  }
  if (n == "int8") {
    out.kind = family::integer;
    out.min_int = std::numeric_limits<int64_t>::min();
    out.max_int = std::numeric_limits<int64_t>::max();
    return true;
  }
  if (n == "float4") {
    out.kind = family::floating;
    out.min_float = -3.402823466e38;
    out.max_float = 3.402823466e38;
    return true;
  }
  if (n == "float8") {
    out.kind = family::floating;
    out.min_float = -1.7976931348623157e308;
    out.max_float = 1.7976931348623157e308;
    return true;
  }
  if (n == "numeric") {
    out.kind = family::numeric;
    out.default_length = 32;
    return true;
  }
  if (n == "varchar" || n == "bpchar" || n == "text" || n == "name") {
    out.kind = family::text;
    out.default_length = 32;
    return true;
  }
  if (n == "date") {
    out.kind = family::date;
    return true;
  }
  if (n == "time" || n == "timetz") {
    out.kind = family::time;
    return true;
  }
  if (n == "timestamp") {
    out.kind = family::timestamp;
    return true;
  }
  if (n == "timestamptz") {
    out.kind = family::timestamptz;
    return true;
  }
  if (n == "interval") {
    out.kind = family::interval;
    return true;
  }
  if (n == "bytea") {
    out.kind = family::bytea;
    return true;
  }
  if (n == "uuid") {
    out.kind = family::uuid;
    return true;
  }
  if (n == "json") {
    out.kind = family::json;
    return true;
  }
  if (n == "bit" || n == "varbit") {
    out.kind = family::bit_string;
    out.default_length = n == "bit" ? 1 : 32;
    out.length = out.default_length;
    return true;
  }
  if (n == "inet" || n == "cidr") {
    out.kind = family::inet;
    return true;
  }
  if (n == "macaddr" || n == "macaddr8") {
    out.kind = family::macaddr;
    return true;
  }
  if (n == "xml") {
    out.kind = family::xml;
    return true;
  }
  return false;
}

bool type_supported(const std::string &type_name)
{
  spec unused;
  return builtin_spec(type_name, unused);
}

void apply_type_declaration(const std::string &declaration, spec &out)
{
  std::string base = canonical_name(declaration);
  if (out.base.empty())
    out.base = base;
  size_t lparen = declaration.find('(');
  size_t rparen = declaration.find(')', lparen == std::string::npos ? 0 : lparen);
  if (lparen == std::string::npos || rparen == std::string::npos)
    return;
  std::string inside = declaration.substr(lparen + 1, rparen - lparen - 1);
  for (char &c : inside)
    if (c == ',')
      c = ' ';
  std::istringstream in(inside);
  int p = -1, s = -1;
  in >> p;
  if (!in)
    return;
  in >> s;
  if (base == "varchar" || base == "bpchar") {
    out.length = std::max(0, p);
  } else if (base == "bit" || base == "varbit") {
    out.length = std::max(0, p);
  } else if (base == "numeric") {
    out.precision = std::max(0, p);
    if (s >= 0 && s <= p)
      out.scale = s;
    else if (s < 0)
      out.scale = 0;
    else
      out.scale = 0;
  }
}

mode pick_mode(std::mt19937_64 &rng, bool allow_failure)
{
  uint64_t roll = next_u64(rng) % 100;
  if (allow_failure && roll < 5)
    return mode::failure;
  if (roll < 35)
    return mode::boundary;
  return mode::normal;
}

std::string literal(const spec &sp, std::mt19937_64 &rng, mode sample_mode)
{
  if (!sp.labels.empty()) {
    if (sample_mode == mode::failure)
      return sql_quote("__sqlsmith_invalid_enum_value__");
    if (sample_mode == mode::boundary)
      return sql_quote((next_u64(rng) & 1) ? sp.labels.front()
                                           : sp.labels.back());
    return sql_quote(sp.labels[next_u64(rng) % sp.labels.size()]);
  }

  switch (sp.kind) {
  case family::boolean:
    return (next_u64(rng) & 1) ? "true" : "false";
  case family::integer: {
    if (sample_mode == mode::failure) {
      if (sp.max_int < 32767LL) {
        // int2 overflow: still a valid numeric literal, but out of range for
        // the target type when cast/assigned.
        return "32768";
      }
      if (sp.max_int < 2147483647LL)
        return "2147483648";
      return "9223372036854775808";
    }
    if (sample_mode == mode::boundary) {
      switch (next_u64(rng) % 4) {
      case 0: return std::to_string(sp.min_int);
      case 1: return std::to_string(sp.max_int);
      case 2: return std::to_string(sp.min_int + 1);
      default: return std::to_string(sp.max_int - 1);
      }
    }
    return std::to_string(random_int(rng, sp.min_int, sp.max_int));
  }
  case family::floating: {
    if (sample_mode == mode::failure)
      return "1e400";
    if (sample_mode == mode::boundary) {
      int pick = static_cast<int>(next_u64(rng) % 5);
      if (pick == 0)
        return "-0";
      if (pick == 1)
        return format_bound_double(sp, sp.min_float);
      if (pick == 2)
        return format_bound_double(sp, sp.max_float);
      if (pick == 3)
        return "0";
      return format_bound_double(sp, sp.min_float * 0.5);
    }
    double max_abs = std::max(std::fabs(sp.min_float),
                              std::fabs(sp.max_float));
    double value = 0.0;
    if (max_abs > 0) {
      double sign = (next_u64(rng) & 1) ? -1.0 : 1.0;
      // Log-uniform magnitude covers the whole finite range (tiny fractions
      // through large magnitudes) without spending nearly all samples at the
      // extreme end of a linear uniform distribution.
      double lo_exp = std::log10(1e-6);
      double hi_exp = std::log10(max_abs * 0.9);
      if (!(hi_exp > lo_exp))
        hi_exp = lo_exp + 1e-9;
      double mag = std::pow(10.0, random_double(rng, lo_exp, hi_exp));
      value = sign * mag;
      if (value > sp.max_float)
        value = sp.max_float;
      if (value < sp.min_float)
        value = sp.min_float;
    }
    std::ostringstream out;
    out << std::setprecision(sp.base == "float4" ? 9 : 17) << value;
    return out.str();
  }
  case family::numeric:
    return numeric_literal(sp, rng, sample_mode);
  case family::text:
    return text_literal(sp, rng, sample_mode);
  case family::date:
    return date_literal(rng, sample_mode);
  case family::time:
    return time_literal(rng, sample_mode);
  case family::timestamp:
  case family::timestamptz:
    return timestamp_literal(rng, sample_mode);
  case family::interval:
    return interval_literal(rng, sample_mode);
  case family::bytea:
    return bytea_literal(rng, sample_mode);
  case family::uuid:
    return uuid_literal(rng, sample_mode);
  case family::json:
    return json_literal(rng, sample_mode);
  case family::bit_string:
    return bit_literal(sp, rng, sample_mode);
  case family::inet:
    return inet_literal(sp, rng, sample_mode);
  case family::macaddr:
    return macaddr_literal(sp, rng, sample_mode);
  case family::xml:
    return xml_literal(rng, sample_mode);
  case family::enumeration:
    return sql_quote("__sqlsmith_unknown_enum__");
  case family::unknown:
    break;
  }
  return "";
}

std::string literal_for(const std::string &declaration,
                        std::mt19937_64 &rng, mode sample_mode)
{
  spec sp;
  if (!builtin_spec(declaration, sp))
    return "";
  apply_type_declaration(declaration, sp);
  return literal(sp, rng, sample_mode);
}

} // namespace type_value