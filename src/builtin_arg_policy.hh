/// @file
/// @brief Argument-domain policy for catalog routines whose text/oid inputs
/// name catalog objects rather than arbitrary values, and for targeted
/// routines whose inputs require a small valid domain.

#ifndef PGFUZZ_BUILTIN_ARG_POLICY_HH
#define PGFUZZ_BUILTIN_ARG_POLICY_HH

#include <cstddef>
#include <string>
#include <vector>

namespace builtin_arg_policy {

enum class special_argument {
  none,
  /// Emit a real type name from the loaded catalog types as a text literal.
  catalog_type_name,
  /// Emit InvalidOid (0) for catalog lookup helpers with no graph fixture.
  invalid_oid,
  date_part_field,
  date_trunc_field,
  timezone_name,
  timezone_interval,
  encoding_name,
  encode_format,
  hex_text,
  regex_pattern,
  regex_replacement,
  regex_flags,
  regex_position,
  regex_occurrence,
  angle_value,
  acosh_value,
  positive_value,
  exp_value,
  log_base,
  power_base,
  power_exponent,
  factorial_integer,
  positive_fraction,
  zero_index,
  byte_value,
  bit_value,
  date_input_text,
  date_format_text,
  timestamp_input_text,
  timestamp_format_text,
  to_char_format,
  number_input_text,
  number_format_text,
  json_array_literal
};

/// Return the argument-domain rule for a routine parameter.  `arg_type` is a
/// canonical, lower-case base type name without schema qualification.
/// `param_types`, when supplied, contains the normalized types of all
/// parameters and lets rules distinguish overloads (for example one- vs
/// two-argument log() or time-valued date_part()).
special_argument argument_rule(
    const std::string &function, std::size_t index,
    const std::string &arg_type,
    const std::vector<std::string> *param_types = nullptr);

/// True when a catalog routine that the generic random expression loader
/// intentionally skips is still safe and useful as a builtin-sweep target.
/// The argument builders for both pg_builtin and oracle_grammar implement the
/// matching argument_rule() domains for every signature allowed here.
bool target_only_routine(const std::string &schema, const std::string &name,
                         const std::vector<std::string> &arg_types);

} // namespace builtin_arg_policy

#endif