/// @file
/// @brief Unit tests for catalog routine argument-domain rules.

#include "builtin_arg_policy.hh"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool ok, const char *message)
{
  if (!ok)
    throw std::runtime_error(message);
}

using builtin_arg_policy::argument_rule;
using builtin_arg_policy::special_argument;
using builtin_arg_policy::target_only_routine;

} // namespace

int main()
try {
  require(argument_rule("pg_input_is_valid", 1, "text") ==
              special_argument::catalog_type_name,
          "pg_input_is_valid second text argument must be a real type name");
  require(argument_rule("pg_input_is_valid", 0, "text") ==
              special_argument::none,
          "pg_input_is_valid first argument keeps random text values");
  require(argument_rule("to_regtypemod", 0, "text") ==
              special_argument::catalog_type_name,
          "to_regtypemod text argument must be a real type name");
  require(argument_rule("to_regtype", 0, "text") ==
              special_argument::none,
          "unrelated registry helpers keep existing generic filtering");
  require(argument_rule("pg_get_propgraphdef", 0, "oid") ==
              special_argument::invalid_oid,
          "pg_get_propgraphdef needs InvalidOid without a graph fixture");
  require(argument_rule("pg_get_propgraphdef", 0, "text") ==
              special_argument::none,
          "argument policy is signature-specific");
  require(argument_rule("lower", 0, "text") == special_argument::none,
          "ordinary text functions remain unrestricted");
  require(argument_rule("date_part", 0, "text") ==
              special_argument::date_part_field,
          "date_part field name is domain constrained");
  require(argument_rule("to_char", 1, "text") ==
              special_argument::to_char_format,
          "to_char format is domain constrained");
  require(argument_rule("date_trunc", 2, "text") ==
              special_argument::timezone_name,
          "three-argument date_trunc timezone must be a valid zone name");
  const std::vector<std::string> tz_interval = {"interval", "timestamptz"};
  require(argument_rule("timezone", 0, "interval", &tz_interval) ==
              special_argument::timezone_interval,
          "interval timezone must not contain months or days");
  require(argument_rule("timezone", 0, "text", &tz_interval) ==
              special_argument::timezone_name,
          "text timezone overload still gets a valid zone name");
  const std::vector<std::string> extract_time = {"text", "time"};
  require(argument_rule("date_part", 0, "text", &extract_time) ==
              special_argument::date_part_field,
          "time-valued date_part is recognized by its parameter types");
  require(argument_rule("encode", 1, "text") ==
              special_argument::encode_format,
          "encode format is domain constrained");
  require(argument_rule("decode", 0, "text") ==
              special_argument::hex_text,
          "decode hex input is domain constrained");
  require(argument_rule("regexp_replace", 1, "text") ==
              special_argument::regex_pattern,
          "regexp pattern gets a valid regular expression");
  require(argument_rule("regexp_replace", 3, "int4") ==
              special_argument::regex_position,
          "regexp_replace integer fourth parameter is a start position");
  require(argument_rule("regexp_replace", 3, "text") ==
              special_argument::regex_flags,
          "regexp_replace text fourth parameter is a flag string");
  require(argument_rule("asin", 0, "float8") ==
              special_argument::angle_value,
          "inverse trig input stays inside [-1,1]");
  const std::vector<std::string> log_two = {"numeric", "numeric"};
  require(argument_rule("log", 0, "numeric", &log_two) ==
              special_argument::log_base,
          "two-argument log gets a valid base");
  const std::vector<std::string> log_one = {"numeric"};
  require(argument_rule("log", 0, "numeric", &log_one) ==
              special_argument::positive_value,
          "one-argument log gets a positive value");
  require(argument_rule("sqrt", 0, "float8") ==
              special_argument::positive_value,
          "sqrt input is non-negative");
  require(argument_rule("json_array_length", 0, "json") ==
              special_argument::json_array_literal,
          "JSON array helpers receive an actual JSON array");
  require(argument_rule("jsonb_delete", 1, "int4") ==
              special_argument::zero_index,
          "jsonb_delete index stays in the array bounds");

  require(target_only_routine("pg_catalog", "date_part",
                              {"text", "timestamp"}),
          "date_part is a targeted filtered routine");
  require(target_only_routine("pg_catalog", "timezone",
                              {"interval", "timestamptz"}),
          "interval timezone overload is a targeted filtered routine");
  require(target_only_routine("pg_catalog", "date_trunc",
                              {"text", "timestamptz", "text"}),
          "three-argument date_trunc is a targeted filtered routine");
  require(target_only_routine("pg_catalog", "to_char",
                              {"interval", "text"}),
          "to_char interval overload is a targeted filtered routine");
  require(target_only_routine("pg_catalog", "regexp_replace",
                              {"text", "text", "text", "int4", "int4", "text"}),
          "six-argument regexp_replace is a targeted filtered routine");
  require(target_only_routine("sys", "to_char",
                              {"oradate", "text"}),
          "IvorySQL sys.to_char date overload is a targeted filtered routine");
  require(!target_only_routine("pg_catalog", "date_part",
                               {"text", "xml"}),
          "unknown date_part signature is not unlocked");
  require(!target_only_routine("pg_catalog", "pg_read_file",
                               {"text"}),
          "unsafe filtered routines stay excluded");
  require(!target_only_routine("pg_catalog", "pg_stat_reset", {}),
          "administrative filtered routines stay excluded");
  std::cout << "builtin_arg_policy tests passed\n";
  return 0;
}
catch (const std::exception &e) {
  std::cerr << "test failed: " << e.what() << "\n";
  return 1;
}