/// @file
/// @brief Type-range metadata and literal generation shared by the random
/// grammar and the pre_test fixture generator.
///
/// PostgreSQL's pg_type describes type identity and storage, while concrete
/// value bounds come from a combination of pg_type metadata, column typmods,
/// enum labels, domain bases and the official type specifications.  This
/// module keeps that policy in one place so random expressions and fixture
/// rows sample the full domain instead of falling back to tiny hard-coded
/// ranges.

#ifndef TYPE_VALUE_HH
#define TYPE_VALUE_HH

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace type_value {

enum class family {
  unknown,
  boolean,
  integer,
  floating,
  numeric,
  text,
  date,
  time,
  timestamp,
  timestamptz,
  interval,
  bytea,
  uuid,
  json,
  bit_string,
  inet,
  macaddr,
  xml,
  enumeration
};

enum class mode {
  normal,
  boundary,
  failure
};

struct spec {
  family kind = family::unknown;
  std::string base;             ///< canonical base type name
  long long min_int = 0;
  long long max_int = 0;
  double min_float = 0.0;
  double max_float = 0.0;
  int default_length = 32;      ///< suggested upper bound without typmod
  int length = -1;              ///< typmod length for varchar/bpchar
  int precision = -1;           ///< typmod precision for numeric
  int scale = -1;               ///< typmod scale for numeric
  std::vector<std::string> labels; ///< enum labels (when non-empty)
};

/// Canonicalize PostgreSQL/IvorySQL/Oracle type spellings to a stable base name
/// (for example `number(10,2)` -> `numeric`, `varchar2` -> `varchar`).
std::string canonical_name(const std::string &type_name);

/// Populate the built-in type-range specification for a type name.  Returns
/// false when the type is not a scalar type with a known value domain.
bool builtin_spec(const std::string &type_name, spec &out);

/// Apply a column type declaration such as `varchar(20)` or `numeric(10,2)`.
void apply_type_declaration(const std::string &declaration, spec &out);

/// Pick normal/boundary/failure sampling mode.  Failure literals are only
/// emitted when allow_failure is true because some generators intentionally
/// treat class-22 data exceptions as unexpected defects.
mode pick_mode(std::mt19937_64 &rng, bool allow_failure);

/// Generate a SQL literal for the given type specification.  The returned
/// literal does not include an explicit cast.
std::string literal(const spec &spec, std::mt19937_64 &rng, mode sample_mode);

/// Convenience overload: build the type specification from a declaration and
/// generate a literal in one step.
std::string literal_for(const std::string &declaration,
                        std::mt19937_64 &rng, mode sample_mode);

/// SQL single-quoted string literal with embedded quotes escaped.
std::string sql_quote(const std::string &text);

/// True when builtin_spec understands the type name.
bool type_supported(const std::string &type_name);

} // namespace type_value

#endif