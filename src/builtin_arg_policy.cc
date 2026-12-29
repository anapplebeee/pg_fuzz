/// @file
/// @brief Argument-domain policy for catalog routines whose text/oid inputs
/// name catalog objects rather than arbitrary values, and for targeted
/// routines whose inputs require a small valid domain.

#include "builtin_arg_policy.hh"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <set>
#include <sstream>

namespace builtin_arg_policy {

namespace {

std::string normalize_type(std::string value)
{
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  size_t begin = 0, end = value.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(value[begin])))
    ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1])))
    --end;
  value = value.substr(begin, end - begin);
  if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
    value = value.substr(1, value.size() - 2);
  size_t dot = value.rfind('.');
  if (dot != std::string::npos && dot + 1 < value.size())
    value = value.substr(dot + 1);
  return value;
}

bool is_text_type(const std::string &type)
{
  return type == "text" || type == "varchar" || type == "bpchar" ||
         type == "name" || type == "oravarcharbyte" ||
         type == "oravarcharchar" || type == "oracharchar" ||
         type == "oracharbyte";
}

bool is_integer_type(const std::string &type)
{
  return type == "int2" || type == "int4" || type == "int8" ||
         type == "oid" || type == "oid8" || type == "cid" ||
         type == "xid" || type == "xid8";
}

bool is_json_type(const std::string &type)
{
  return type == "json" || type == "jsonb";
}

} // namespace

special_argument argument_rule(const std::string &function, std::size_t index,
                               const std::string &arg_type_raw,
                               const std::vector<std::string> *param_types)
{
  const std::string function_lower = normalize_type(function);
  const std::string arg_type = normalize_type(arg_type_raw);

  // pg_input_is_valid(value, type_name) and to_regtypemod(type_name) parse
  // their text argument as a SQL type name.  Arbitrary generated words raise
  // "type does not exist" or a syntax error before the routine's real behavior
  // is exercised; random real catalog type names keep those paths useful.
  if ((function_lower == "pg_input_is_valid" && index == 1 &&
       arg_type == "text") ||
      (function_lower == "to_regtypemod" && index == 0 && arg_type == "text"))
    return special_argument::catalog_type_name;

  // pg_get_propgraphdef(oid) raises 42809 when given the oid of an existing
  // non-graph relation.  A generic random or catalog-derived oid lands on
  // fixture tables/sequences; without a property graph fixture, InvalidOid
  // exercises the function's null answer without turning that lookup into
  // fuzzer noise.
  if (function_lower == "pg_get_propgraphdef" && index == 0 &&
      arg_type == "oid")
    return special_argument::invalid_oid;

  // Date/time field selectors and formatting arguments must be valid domain
  // vocabulary.  The literal itself is chosen by the caller because time and
  // timetz do not accept the "day" field.
  if ((function_lower == "date_part" || function_lower == "extract") &&
      index == 0 && is_text_type(arg_type))
    return special_argument::date_part_field;
  if (function_lower == "date_trunc" && index == 0 &&
      is_text_type(arg_type))
    return special_argument::date_trunc_field;
  if (function_lower == "date_trunc" && index == 2 &&
      is_text_type(arg_type))
    return special_argument::timezone_name;
  if (function_lower == "timezone" && index == 0) {
    if (is_text_type(arg_type))
      return special_argument::timezone_name;
    if (arg_type == "interval")
      return special_argument::timezone_interval;
  }

  if ((function_lower == "convert_from" || function_lower == "convert_to") &&
      index == 1 && (arg_type == "name" || is_text_type(arg_type)))
    return special_argument::encoding_name;
  if (function_lower == "encode" && index == 1 && is_text_type(arg_type))
    return special_argument::encode_format;
  if (function_lower == "decode") {
    if (index == 0 && is_text_type(arg_type))
      return special_argument::hex_text;
    if (index == 1 && is_text_type(arg_type))
      return special_argument::encode_format;
  }

  if (function_lower == "regexp_match" ||
      function_lower == "regexp_matches" ||
      function_lower == "regexp_split_to_array") {
    if (index == 1 && is_text_type(arg_type))
      return special_argument::regex_pattern;
    if (index == 2 && is_text_type(arg_type))
      return special_argument::regex_flags;
  }
  if (function_lower == "regexp_replace") {
    if (index == 1 && is_text_type(arg_type))
      return special_argument::regex_pattern;
    if (index == 2 && is_text_type(arg_type))
      return special_argument::regex_replacement;
    if (index == 3 && is_text_type(arg_type))
      return special_argument::regex_flags;
    if (index == 3 && is_integer_type(arg_type))
      return special_argument::regex_position;
    if (index == 4 && is_integer_type(arg_type))
      return special_argument::regex_occurrence;
    if (index == 5 && is_text_type(arg_type))
      return special_argument::regex_flags;
  }

  // Math functions excluded from generic funcall() because arbitrary numeric
  // values leave their domain.  Return values from the valid domain so the
  // sweep exercises real computation instead of only NaN/domain errors.
  if (index == 0 && (function_lower == "acos" || function_lower == "acosd" ||
                     function_lower == "asin" || function_lower == "asind" ||
                     function_lower == "atanh") &&
      (arg_type == "float8" || arg_type == "float4" ||
       arg_type == "numeric"))
    return special_argument::angle_value;
  if (function_lower == "acosh" && index == 0 &&
      (arg_type == "float8" || arg_type == "float4" ||
       arg_type == "numeric"))
    return special_argument::acosh_value;
  if ((function_lower == "exp" || function_lower == "numeric_exp") &&
      index == 0 &&
      (arg_type == "float8" || arg_type == "numeric"))
    return special_argument::exp_value;
  if (function_lower == "log" && index == 0 &&
      (arg_type == "float8" || arg_type == "numeric")) {
    if (param_types && param_types->size() >= 2)
      return special_argument::log_base;
    return special_argument::positive_value;
  }
  if (function_lower == "numeric_log" && index == 0 &&
      arg_type == "numeric")
    return special_argument::log_base;
  if (function_lower == "numeric_log" && index == 1 &&
      arg_type == "numeric")
    return special_argument::positive_value;
  if ((function_lower == "log" || function_lower == "log10" ||
       function_lower == "ln" || function_lower == "numeric_ln" ||
       function_lower == "sqrt" || function_lower == "numeric_sqrt") &&
      index == 0 && (arg_type == "float8" || arg_type == "numeric"))
    return special_argument::positive_value;
  if ((function_lower == "power" || function_lower == "pow" ||
       function_lower == "numeric_power")) {
    if (index == 0 && (arg_type == "float8" || arg_type == "numeric"))
      return special_argument::power_base;
    if (index == 1 && (arg_type == "float8" || arg_type == "numeric"))
      return special_argument::power_exponent;
  }
  if (function_lower == "factorial" && index == 0 &&
      is_integer_type(arg_type))
    return special_argument::factorial_integer;
  if ((function_lower == "gamma" || function_lower == "lgamma") &&
      index == 0 && arg_type == "float8")
    return special_argument::positive_fraction;

  if ((function_lower == "get_byte" || function_lower == "get_bit" ||
       function_lower == "set_byte" || function_lower == "set_bit") &&
      index == 1 && is_integer_type(arg_type))
    return special_argument::zero_index;
  if (function_lower == "set_byte" && index == 2 &&
      is_integer_type(arg_type))
    return special_argument::byte_value;
  if (function_lower == "set_bit" && index == 2 &&
      is_integer_type(arg_type))
    return special_argument::bit_value;

  if (function_lower == "to_char" && index == 1 && is_text_type(arg_type))
    return special_argument::to_char_format;
  if (function_lower == "to_date") {
    if (index == 0 && is_text_type(arg_type))
      return special_argument::date_input_text;
    if (index == 1 && is_text_type(arg_type))
      return special_argument::date_format_text;
  }
  if (function_lower == "to_timestamp") {
    if (index == 0 && is_text_type(arg_type))
      return special_argument::timestamp_input_text;
    if (index == 1 && is_text_type(arg_type))
      return special_argument::timestamp_format_text;
  }
  if (function_lower == "to_number") {
    if (index == 0 && is_text_type(arg_type))
      return special_argument::number_input_text;
    if (index == 1 && is_text_type(arg_type))
      return special_argument::number_format_text;
  }

  if ((function_lower == "json_array_length" ||
       function_lower == "jsonb_array_length" ||
       function_lower == "json_array_elements" ||
       function_lower == "json_array_elements_text" ||
       function_lower == "jsonb_array_elements" ||
       function_lower == "jsonb_array_elements_text") &&
      index == 0 && is_json_type(arg_type))
    return special_argument::json_array_literal;
  if (function_lower == "jsonb_delete") {
    if (index == 0 && is_json_type(arg_type))
      return special_argument::json_array_literal;
    if (index == 1 && is_integer_type(arg_type))
      return special_argument::zero_index;
  }

  return special_argument::none;
}

bool target_only_routine(const std::string &schema_raw,
                         const std::string &name_raw,
                         const std::vector<std::string> &arg_types)
{
  static const std::set<std::string> allowed = {
    // Math functions with constrained input domains.
    "pg_catalog.acos(float8)",
    "pg_catalog.acosd(float8)",
    "pg_catalog.acosh(float8)",
    "pg_catalog.asin(float8)",
    "pg_catalog.asind(float8)",
    "pg_catalog.atanh(float8)",
    "pg_catalog.exp(float8)",
    "pg_catalog.exp(numeric)",
    "pg_catalog.factorial(int8)",
    "pg_catalog.gamma(float8)",
    "pg_catalog.lgamma(float8)",
    "pg_catalog.ln(float8)",
    "pg_catalog.ln(numeric)",
    "pg_catalog.log(float8)",
    "pg_catalog.log(numeric)",
    "pg_catalog.log(numeric,numeric)",
    "pg_catalog.log10(float8)",
    "pg_catalog.log10(numeric)",
    "pg_catalog.numeric_exp(numeric)",
    "pg_catalog.numeric_ln(numeric)",
    "pg_catalog.numeric_log(numeric,numeric)",
    "pg_catalog.numeric_power(numeric,numeric)",
    "pg_catalog.numeric_sqrt(numeric)",
    "pg_catalog.pow(float8,float8)",
    "pg_catalog.pow(numeric,numeric)",
    "pg_catalog.power(float8,float8)",
    "pg_catalog.power(numeric,numeric)",
    "pg_catalog.sqrt(float8)",
    "pg_catalog.sqrt(numeric)",

    // Date/time functions with field/format vocabulary.
    "pg_catalog.date_part(text,date)",
    "pg_catalog.date_part(text,time)",
    "pg_catalog.date_part(text,timetz)",
    "pg_catalog.date_part(text,timestamp)",
    "pg_catalog.date_part(text,timestamptz)",
    "pg_catalog.date_part(text,interval)",
    "pg_catalog.extract(text,date)",
    "pg_catalog.extract(text,time)",
    "pg_catalog.extract(text,timetz)",
    "pg_catalog.extract(text,timestamp)",
    "pg_catalog.extract(text,timestamptz)",
    "pg_catalog.extract(text,interval)",
    "pg_catalog.date_trunc(text,timestamp)",
    "pg_catalog.date_trunc(text,timestamptz)",
    "pg_catalog.date_trunc(text,interval)",
    "pg_catalog.date_trunc(text,timestamptz,text)",
    "pg_catalog.timezone(text,timestamp)",
    "pg_catalog.timezone(text,timestamptz)",
    "pg_catalog.timezone(text,timetz)",
    "pg_catalog.timezone(interval,timestamp)",
    "pg_catalog.timezone(interval,timestamptz)",
    "pg_catalog.timezone(interval,timetz)",
    "pg_catalog.to_char(interval,text)",
    "pg_catalog.to_char(timestamptz,text)",
    "pg_catalog.to_char(timestamp,text)",
    "pg_catalog.to_char(numeric,text)",
    "pg_catalog.to_char(int4,text)",
    "pg_catalog.to_char(int8,text)",
    "pg_catalog.to_char(float4,text)",
    "pg_catalog.to_char(float8,text)",
    "pg_catalog.to_date(text,text)",
    "pg_catalog.to_number(text,text)",
    "pg_catalog.to_timestamp(float8)",
    "pg_catalog.to_timestamp(text,text)",
    "sys.to_char(oradate,text)",
    "sys.to_char(oratimestamp,text)",
    "sys.to_char(oratimestamptz,text)",
    "sys.to_date(text,text)",
    "sys.to_timestamp(text,text)",
    "sys.to_number(text,text)",
    "sys.timezone(text,oratimestamp)",
    "sys.timezone(text,oratimestamptz)",
    "sys.timezone(interval,oratimestamp)",
    "sys.timezone(interval,oratimestamptz)",

    // Encoding and byte/bit helpers.
    "pg_catalog.encode(bytea,text)",
    "pg_catalog.decode(text,text)",
    "pg_catalog.convert_from(bytea,name)",
    "pg_catalog.convert_to(text,name)",
    "pg_catalog.get_byte(bytea,int4)",
    "pg_catalog.set_byte(bytea,int4,int4)",
    "pg_catalog.get_bit(bit,int4)",
    "pg_catalog.set_bit(bit,int4,int4)",
    "pg_catalog.get_bit(bytea,int8)",
    "pg_catalog.set_bit(bytea,int8,int4)",

    // Regular-expression helpers with valid patterns/flags.
    "pg_catalog.regexp_match(text,text)",
    "pg_catalog.regexp_match(text,text,text)",
    "pg_catalog.regexp_matches(text,text)",
    "pg_catalog.regexp_matches(text,text,text)",
    "pg_catalog.regexp_replace(text,text,text)",
    "pg_catalog.regexp_replace(text,text,text,text)",
    "pg_catalog.regexp_replace(text,text,text,int4)",
    "pg_catalog.regexp_replace(text,text,text,int4,int4)",
    "pg_catalog.regexp_replace(text,text,text,int4,int4,text)",
    "pg_catalog.regexp_split_to_array(text,text)",
    "pg_catalog.regexp_split_to_array(text,text,text)",

    // Simple JSON array helpers and text-search constructors.
    "pg_catalog.json_array_length(json)",
    "pg_catalog.jsonb_array_length(jsonb)",
    "pg_catalog.json_array_elements(json)",
    "pg_catalog.json_array_elements_text(json)",
    "pg_catalog.jsonb_array_elements(jsonb)",
    "pg_catalog.jsonb_array_elements_text(jsonb)",
    "pg_catalog.jsonb_delete(jsonb,int4)",
    "pg_catalog.to_tsquery(text)",
    "pg_catalog.plainto_tsquery(text)",
    "pg_catalog.phraseto_tsquery(text)",
    "pg_catalog.websearch_to_tsquery(text)"
  };

  const std::string schema = normalize_type(schema_raw);
  const std::string name = normalize_type(name_raw);
  std::ostringstream key;
  key << schema << "." << name << "(";
  for (size_t i = 0; i < arg_types.size(); ++i) {
    if (i)
      key << ",";
    key << normalize_type(arg_types[i]);
  }
  key << ")";
  return allowed.find(key.str()) != allowed.end();
}

} // namespace builtin_arg_policy