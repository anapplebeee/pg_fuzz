/// @file
/// @brief PostgreSQL built-in target picker and directed call productions.

#include "pg_builtin.hh"

#include <algorithm>
#include <cctype>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "prod.hh"
#include "random.hh"
#include "builtin_arg_policy.hh"
#include "relmodel.hh"
#include "schema.hh"
#include "target_rotation.hh"

using namespace std;

namespace pg_builtin {
namespace {

int rnd_int(int lo, int hi)
{
  if (lo >= hi)
    return lo;
  std::uniform_int_distribution<int> dist(lo, hi);
  return dist(smith::rng);
}

bool rnd_chance(int num, int den)
{
  return rnd_int(1, den) <= num;
}

string lower_copy(string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

string trim_copy(const string &s)
{
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  return s.substr(a, b - a);
}

string quote_literal(const string &s)
{
  string out = "'";
  for (char c : s) {
    if (c == '\'')
      out += "''";
    else
      out += c;
  }
  out += "'";
  return out;
}

string random_word(int min_len = 1, int max_len = 8)
{
  int len = rnd_int(min_len, max_len);
  string out;
  for (int i = 0; i < len; ++i)
    out += static_cast<char>('a' + rnd_int(0, 25));
  return out;
}

string pad2(int value)
{
  return (value < 10 ? "0" : "") + to_string(value);
}

/// Normalize catalog type spellings (``_int4`` -> ``int4[]``) and emit a
/// valid SQL type name.  Unknown internal names still resolve if they are
/// simple identifiers; the caller falls back to a typed NULL.
string sql_type_name(string raw)
{
  raw = trim_copy(lower_copy(raw));
  if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"')
    raw = raw.substr(1, raw.size() - 2);
  string suffix;
  while (!raw.empty() && raw[0] == '_') {
    raw.erase(raw.begin());
    suffix += "[]";
  }
  if (raw == "char")
    return "\"char\"" + suffix;
  if (raw == "timestamp with local time zone")
    raw = "timestamptz";
  return raw + suffix;
}

bool simple_type_identifier(const string &t)
{
  if (t.empty())
    return false;
  for (size_t i = 0; i < t.size(); ++i) {
    char c = t[i];
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
      continue;
    if (i > 0 && (std::isdigit(static_cast<unsigned char>(c)) || c == '.'))
      continue;
    return false;
  }
  return true;
}

string cast_to(const string &type, const string &literal)
{
  return "cast(" + literal + " as " + type + ")";
}

string scalar_literal(const string &type, bool quoted_char)
{
  if (type == "int2" || type == "smallint")
    return to_string(rnd_int(-20, 20));
  if (type == "int4" || type == "integer")
    return to_string(rnd_int(-1000, 1000));
  if (type == "int8" || type == "bigint")
    return to_string(static_cast<long long>(rnd_int(-100000, 100000)));
  if (type == "regclass")
    return quote_literal("pg_class");
  if (type == "regtype")
    return quote_literal("int4");
  if (type == "regnamespace")
    return quote_literal("pg_catalog");
  if (type == "regproc")
    return quote_literal("now");
  if (type == "regprocedure")
    return quote_literal("now()");
  if (type == "xid" || type == "cid")
    return quote_literal("1");
  if (type == "tid")
    return quote_literal("(1,2)");
  if (type == "oid" || type == "xid8" || type == "regrole" ||
      type == "regoper" || type == "regoperator" || type == "regcollation")
    return string();
  if (type == "float4" || type == "real")
    return to_string(rnd_int(-20, 20)) + "." + to_string(rnd_int(0, 9));
  if (type == "float8" || type == "double precision")
    return to_string(rnd_int(-100, 100)) + "." + to_string(rnd_int(0, 99));
  if (type == "numeric")
    return to_string(rnd_int(-999, 999)) + "." + to_string(rnd_int(0, 99));
  if (type == "money")
    return to_string(rnd_int(0, 1000)) + "." + to_string(rnd_int(0, 99));
  if (type == "bool" || type == "boolean")
    return rnd_chance(1, 2) ? "true" : "false";
  if (type == "\"char\"")
    return quote_literal(string(1, static_cast<char>('a' + rnd_int(0, 25))));
  if (type == "text" || type == "varchar" || type == "bpchar" ||
      type == "name" || type == "cstring")
    return quote_literal(random_word());
  if (type == "bytea")
    return quote_literal(random_word(2, 12));
  if (type == "date")
    return quote_literal("2024-01-" + pad2(rnd_int(1, 28)));
  if (type == "time")
    return quote_literal(pad2(rnd_int(0, 23)) + ":" +
                         pad2(rnd_int(0, 59)) + ":00");
  if (type == "timetz")
    return quote_literal(pad2(rnd_int(0, 23)) + ":" +
                         pad2(rnd_int(0, 59)) + ":00+00");
  if (type == "timestamp")
    return quote_literal("2024-01-" + pad2(rnd_int(1, 28)) + " 03:04:05");
  if (type == "timestamptz")
    return quote_literal("2024-01-" + pad2(rnd_int(1, 28)) +
                         " 03:04:05+00");
  if (type == "interval")
    return quote_literal(to_string(rnd_int(1, 5)) + " days " +
                         to_string(rnd_int(0, 12)) + " hours");
  if (type == "uuid")
    return quote_literal("00000000-0000-0000-0000-000000000000");
  if (type == "json")
    return quote_literal("{\"a\": " + to_string(rnd_int(1, 9)) + "}");
  if (type == "jsonb")
    return quote_literal("{\"a\": " + to_string(rnd_int(1, 9)) + "}");
  if (type == "jsonpath")
    return quote_literal("$.a");
  if (type == "xml")
    return quote_literal("<a>" + to_string(rnd_int(1, 9)) + "</a>");
  if (type == "inet" || type == "cidr")
    return quote_literal("127.0.0." + to_string(rnd_int(1, 200)) + "/32");
  if (type == "macaddr" || type == "macaddr8")
    return quote_literal("08:00:2b:01:02:03");
  if (type == "bit")
    return quote_literal("101");
  if (type == "varbit")
    return quote_literal("1011");
  if (type == "int4range")
    return quote_literal("[1,3)");
  if (type == "int8range")
    return quote_literal("[1,3)");
  if (type == "numrange")
    return quote_literal("[1.5,3.5)");
  if (type == "daterange")
    return quote_literal("[2024-01-01,2024-02-01)");
  if (type == "tsrange")
    return quote_literal("[2024-01-01 00:00:00,2024-01-02 00:00:00)");
  if (type == "tstzrange")
    return quote_literal("[2024-01-01 00:00:00+00,2024-01-02 00:00:00+00)");
  if (type == "point")
    return quote_literal("(1,2)");
  if (quoted_char)
    return quote_literal(random_word());
  return string();
}

string typed_argument(const string &raw_type, int force_array_len = 0)
{
  string type = sql_type_name(raw_type);
  if (type.empty())
    return "cast(null as text)";

  string suffix;
  string base = type;
  while (base.size() > 2 && base.compare(base.size() - 2, 2, "[]") == 0) {
    suffix += "[]";
    base = base.substr(0, base.size() - 2);
  }
  int dims = static_cast<int>(suffix.size() / 2);
  if (dims == 1) {
    string elem;
    if (base == "text" || base == "varchar" || base == "bpchar" ||
        base == "name")
      elem = quote_literal(random_word());
    else
      elem = scalar_literal(base, false);
    if (!elem.empty()) {
      vector<string> vals;
      int n = force_array_len > 0 ? force_array_len : rnd_int(1, 3);
      for (int i = 0; i < n; ++i)
        vals.push_back(elem);
      string arr = "array[";
      for (size_t i = 0; i < vals.size(); ++i) {
        if (i)
          arr += ", ";
        arr += cast_to(base, vals[i]);
      }
      arr += "]";
      return cast_to(base + "[]", arr);
    }
  }
  if (dims > 0)
    return "cast(null as " + base + suffix + ")";

  if (base == "\"char\"") {
    string lit = scalar_literal(base, true);
    return cast_to(base, lit);
  }
  string lit = scalar_literal(base, false);
  if (!lit.empty())
    return cast_to(base, lit);
  if (!simple_type_identifier(base) && base.find(' ') == string::npos)
    return "cast(null as text)";
  return "cast(null as " + base + ")";
}

string qualified_call(const builtin_catalog::target &t)
{
  string schema = lower_copy(t.schema);
  if (schema.empty())
    schema = "pg_catalog";
  return schema + "." + lower_copy(t.name);
}

int fixed_state_array_len(const string &name)
{
  static const std::set<string> len3 = {
    "float4_accum", "float4_combine", "float8_accum", "float8_combine",
    "float8_avg", "float8_stddev_pop", "float8_stddev_samp",
    "float8_var_pop", "float8_var_samp"
  };
  static const std::set<string> len6 = {
    "float8_corr", "float8_covar_pop", "float8_covar_samp",
    "float8_regr_accum", "float8_regr_avgx", "float8_regr_avgy",
    "float8_regr_combine", "float8_regr_intercept", "float8_regr_r2",
    "float8_regr_slope", "float8_regr_sxx", "float8_regr_sxy",
    "float8_regr_syy"
  };
  static const std::set<string> len2 = {
    "int2_avg_accum", "int2_avg_accum_inv", "int2int4_sum",
    "int4_avg_accum", "int4_avg_accum_inv", "int8_avg", "interval_accum",
    "interval_accum_inv", "interval_avg", "interval_combine"
  };
  if (len3.count(name))
    return 3;
  if (len6.count(name))
    return 6;
  if (len2.count(name))
    return 2;
  return 0;
}

bool is_range_constructor(const string &name)
{
  return name == "daterange" || name == "tsrange" || name == "tstzrange" ||
         name == "numrange" || name == "int4range" || name == "int8range";
}

string range_bound_literal(const string &type, bool upper)
{
  if (type == "date")
    return quote_literal(upper ? "2024-01-16" : "2024-01-01");
  if (type == "timestamp")
    return quote_literal(upper ? "2024-01-02 00:00:00" : "2024-01-01 00:00:00");
  if (type == "timestamptz")
    return quote_literal(upper ? "2024-01-02 00:00:00+00"
                               : "2024-01-01 00:00:00+00");
  if (type == "numeric")
    return to_string(upper ? rnd_int(2, 100) : 0) + ".5";
  if (type == "int2" || type == "int4" || type == "int8")
    return to_string(upper ? rnd_int(2, 100) : rnd_int(0, 1));
  return string();
}

string catalog_type_literal(scope *s)
{
  if (s && s->schema) {
    auto types = s->schema->common_types();
    if (!types.empty()) {
      sqltype *picked = types[rnd_int(0, static_cast<int>(types.size()) - 1)];
      string name = schema::base_type_name(picked->name);
      if (!name.empty())
        return quote_literal(name);
    }
  }
  return "'int4'";
}

bool is_temporal_or_interval_type(const string &type)
{
  return type == "date" || type == "time" || type == "timetz" ||
         type == "timestamp" || type == "timestamptz" ||
         type == "interval" || type == "oradate" ||
         type == "oratimestamp" || type == "oratimestamptz" ||
         type == "oratimestampltz" || type == "dsinterval" ||
         type == "yminterval";
}

string special_literal(const builtin_arg_policy::special_argument rule,
                       const builtin_catalog::target &t, size_t index,
                       const vector<string> &arg_types)
{
  using builtin_arg_policy::special_argument;
  switch (rule) {
  case special_argument::catalog_type_name:
    return catalog_type_literal(nullptr);
  case special_argument::invalid_oid:
    return quote_literal("0");
  case special_argument::date_part_field: {
    string field = "day";
    if (index + 1 < arg_types.size() &&
        (arg_types[index + 1] == "time" || arg_types[index + 1] == "timetz" ||
         arg_types[index + 1] == "oratime" ||
         arg_types[index + 1] == "oratimetz"))
      field = "hour";
    return quote_literal(field);
  }
  case special_argument::date_trunc_field:
    return quote_literal("day");
  case special_argument::timezone_name:
    return quote_literal("UTC");
  case special_argument::timezone_interval:
    return quote_literal("01:02:03");
  case special_argument::encoding_name:
    return quote_literal("UTF8");
  case special_argument::encode_format:
    return quote_literal("hex");
  case special_argument::hex_text:
    return quote_literal("616263");
  case special_argument::regex_pattern:
    return quote_literal("[a-z]+");
  case special_argument::regex_replacement:
    return quote_literal("x");
  case special_argument::regex_flags:
    return quote_literal("i");
  case special_argument::regex_position:
    return "1";
  case special_argument::regex_occurrence:
    return "1";
  case special_argument::angle_value:
    return to_string(rnd_int(-99, 99) / 100.0);
  case special_argument::acosh_value:
    return to_string((100 + rnd_int(1, 500)) / 100.0);
  case special_argument::positive_value:
    return to_string(rnd_int(1, 500) / 100.0);
  case special_argument::exp_value:
    return to_string(rnd_int(-300, 300) / 100.0);
  case special_argument::log_base:
    return to_string(rnd_int(2, 10)) + ".0";
  case special_argument::power_base:
    return to_string(rnd_int(50, 500) / 100.0);
  case special_argument::power_exponent:
    return to_string(rnd_int(-200, 300) / 100.0);
  case special_argument::factorial_integer:
    return to_string(rnd_int(1, 10));
  case special_argument::positive_fraction:
    return to_string(rnd_int(50, 500) / 100.0);
  case special_argument::zero_index:
    return "0";
  case special_argument::byte_value:
    return to_string(rnd_int(0, 255));
  case special_argument::bit_value:
    return rnd_int(0, 1) ? "1" : "0";
  case special_argument::date_input_text:
    return quote_literal("2024-01-02");
  case special_argument::date_format_text:
    return quote_literal("YYYY-MM-DD");
  case special_argument::timestamp_input_text:
    return quote_literal("2024-01-02 03:04:05");
  case special_argument::timestamp_format_text:
    return quote_literal("YYYY-MM-DD HH24:MI:SS");
  case special_argument::to_char_format: {
    string first = arg_types.empty() ? "" : arg_types[0];
    if (first == "interval" || first == "dsinterval" ||
        first == "yminterval")
      return quote_literal("HH24:MI:SS");
    if (is_temporal_or_interval_type(first))
      return quote_literal("YYYY-MM-DD HH24:MI:SS");
    return quote_literal("999999");
  }
  case special_argument::number_input_text:
    return quote_literal("123");
  case special_argument::number_format_text:
    return quote_literal("999");
  case special_argument::json_array_literal:
    return quote_literal("[1,2,3]");
  case special_argument::none:
    break;
  }
  return quote_literal("1");
}

string build_call(scope *s, const builtin_catalog::target &t,
                  bool typical_inputs)
{
  (void)typical_inputs;
  string call = qualified_call(t);
  string args;
  vector<string> arg_types;
  for (const auto &p : t.params)
    arg_types.push_back(lower_copy(trim_copy(p.type_name)));
  int state_len = fixed_state_array_len(t.name);
  bool range = is_range_constructor(t.name) &&
               (t.params.size() == 2 || t.params.size() == 3);
  for (size_t i = 0; i < t.params.size(); ++i) {
    if (i)
      args += ", ";
    string expr;
    string ptype = sql_type_name(t.params[i].type_name);
    const auto rule = builtin_arg_policy::argument_rule(
        t.name, i, ptype, &arg_types);
    if (rule != builtin_arg_policy::special_argument::none) {
      string lit = rule == builtin_arg_policy::special_argument::catalog_type_name
                       ? catalog_type_literal(s)
                       : special_literal(rule, t, i, arg_types);
      expr = cast_to(ptype, lit);
    } else if (i == 0 && (t.name == "query_to_xml" ||
                   t.name == "query_to_xmlschema" ||
                   t.name == "query_to_xml_and_xmlschema")) {
      expr = "cast('select 1' as text)";
    } else if (i == 0 && t.name.rfind("schema_to_xml", 0) == 0) {
      expr = cast_to(ptype, quote_literal("public"));
    } else if (range && i == 2) {
      static const char *flags[] = { "[]", "[)", "(]", "()" };
      expr = ptype.size() >= 2 && ptype.compare(ptype.size() - 2, 2, "[]") == 0
                 ? cast_to(ptype, quote_literal("{}"))
                 : cast_to(ptype, quote_literal(flags[rnd_int(0, 3)]));
    } else if (range && (i == 0 || i == 1)) {
      string lit = range_bound_literal(ptype, i == 1);
      expr = lit.empty() ? typed_argument(t.params[i].type_name)
                         : cast_to(ptype, lit);
    } else if (state_len > 0) {
      expr = ptype.size() >= 2 && ptype.compare(ptype.size() - 2, 2, "[]") == 0
                 ? typed_argument(t.params[i].type_name, state_len)
                 : typed_argument(t.params[i].type_name);
    } else if (t.name == "xpath" || t.name == "xpath_exists" ||
               t.name == "xmlexists") {
      if (i == 0 && (ptype == "text" || ptype == "varchar" ||
                     ptype == "bpchar" || ptype == "name"))
        expr = cast_to(ptype, quote_literal("/a"));
      else if (i == 1 && ptype == "xml")
        expr = cast_to(ptype, quote_literal("<a>1</a>"));
      else if (i >= 2 && ptype.size() >= 2 &&
               ptype.compare(ptype.size() - 2, 2, "[]") == 0)
        expr = cast_to(ptype, quote_literal("{}"));
      else
        expr = typed_argument(t.params[i].type_name);
    } else {
      expr = typed_argument(t.params[i].type_name);
    }
    args += expr;
  }
  if (t.target_kind == builtin_catalog::kind::aggregate &&
      t.name == "count" && t.params.empty())
    return call + "(*)";
  return call + "(" + args + ")";
}

bool is_pg_target(const builtin_catalog::target &t)
{
  return t.family == "pg_builtin_function";
}

} // namespace

const builtin_catalog::target *pick(struct scope *s, int kind_mask)
{
  if (!s || !s->schema)
    return nullptr;
  vector<const builtin_catalog::target *> choices;
  for (const auto &t : s->schema->builtin.targets) {
    if (!t.targetable || !is_pg_target(t))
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
    return choices[rnd_int(0, static_cast<int>(choices.size()) - 1)];
  string picked = rot.pick(entries, smith::rng);
  for (const auto *t : choices)
    if (t->id == picked)
      return t;
  return choices[rnd_int(0, static_cast<int>(choices.size()) - 1)];
}

bool available(struct scope *s, int kind_mask)
{
  if (!s || !s->schema)
    return false;
  for (const auto &t : s->schema->builtin.targets) {
    if (!t.targetable || !is_pg_target(t))
      continue;
    int bit = 1 << static_cast<int>(t.target_kind);
    if (kind_mask & bit)
      return true;
  }
  return false;
}

namespace {

struct pg_builtin_target_prod : prod {
  string text;
  vector<string> target_ids;
  string kind = "none";
  bool checked = false;

  pg_builtin_target_prod(prod *p, struct scope *s,
                         const builtin_catalog::target &t,
                         bool typical_inputs) : prod(p) {
    scope = s;
    target_ids.push_back(t.id);
    string call = build_call(s, t, typical_inputs);
    switch (t.target_kind) {
    case builtin_catalog::kind::set_returning: {
      string rows = "(select count(*) from (select * from " + call +
                    " limit 1000) q)";
      kind = t.deterministic ? "determinism" : "row_shape";
      text = "select case when " + rows + " = " + rows +
             " then 1 else 0 end";
      checked = true;
      break;
    }
    case builtin_catalog::kind::scalar:
    case builtin_catalog::kind::aggregate:
    case builtin_catalog::kind::window_function: {
      string expr = call;
      if (t.target_kind == builtin_catalog::kind::window_function)
        expr += " over ()";
      if (t.deterministic) {
        kind = "determinism";
        string a = "cast((" + expr + ") as text)";
        string b = "cast((" + expr + ") as text)";
        text = "select case when " + a + " is not distinct from " + b +
               " then 1 else 0 end";
      } else {
        kind = "row_shape";
        text = "select case when (select count(*) from (select (" + expr +
               ")) q) = 1 then 1 else 0 end";
      }
      checked = true;
      break;
    }
    default:
      text = "select 1";
      kind = "none";
      checked = false;
      break;
    }
  }
  bool result_checked() const override { return checked; }
  vector<string> coverage_target_ids() const override { return target_ids; }
  string check_kind() const override { return kind; }
  void out(ostream &out) override { out << text; }
};

} // namespace

shared_ptr<prod> make_target_production(struct scope *s,
                                        const builtin_catalog::target &target,
                                        bool typical_inputs)
{
  return make_shared<pg_builtin_target_prod>((prod *)0, s, target,
                                             typical_inputs);
}

} // namespace pg_builtin