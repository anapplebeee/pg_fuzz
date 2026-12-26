/// @file
/// @brief Pure parser for IvorySQL Oracle package specification source.
///
/// pg_package.pkgsrc stores the package specification declarations, e.g.
///   gv integer; function f_int(x integer) return integer;
///   function f_txt(x varchar) return varchar; procedure p_noarg; end
///
/// This module parses that source into a neutral intermediate representation
/// without touching any database catalog or pqxx object, so it can be unit
/// tested without a database.  The database-side loader maps the parsed type
/// names onto sqltype* objects and records members whose types cannot be
/// resolved.

#ifndef PACKAGE_META_HH
#define PACKAGE_META_HH

#include <string>
#include <vector>

namespace package_meta {

struct param {
  std::string name;
  /// Type as written in the specification, before catalog normalization.
  std::string type_name;
  /// in / out / inout; defaults to "in" when omitted.
  std::string direction = "in";
  /// True when the declaration supplies := or DEFAULT expression.
  bool has_default = false;
};

struct member {
  std::string name;
  bool is_procedure = false;
  std::vector<param> params;
  /// Empty for procedures; filled for functions.
  std::string restype;
  /// Stable signature built from normalized parameter type names.  Overloads
  /// with identical type lists are disambiguated with #2, #3, ...
  std::string signature;
  /// 1-based position among same-name members of the same kind.
  int overload_index = 1;
  /// False when the declaration could not be parsed or is a declaration
  /// (package variable, end clause, ...) that is not a callable member.
  bool parsed = false;
  std::string diagnostic;
};

struct package_spec {
  std::string package_name;
  std::string schema_name;
  std::vector<member> members;
};

/// Parse a package specification source.  Tolerant by design: unknown or
/// malformed declarations are retained with parsed == false and a diagnostic;
/// this function never throws on bad input.
package_spec parse_source(const std::string &pkgsrc,
                          const std::string &package_name = "",
                          const std::string &schema_name = "");

/// Normalize an Oracle type name to the catalog type name used for lookup.
/// Strips schema qualification, quoting and precision parentheses, then
/// maps Oracle synonyms (varchar2, number, bigint, ...) onto the catalog
/// spelling.  Array suffixes are preserved.  Unrecognized names are returned
/// in lower case, unquoted.
std::string canonical_type_name(const std::string &oracle_type);

} // namespace package_meta

#endif