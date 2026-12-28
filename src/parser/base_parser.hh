/// @file
/// @brief Abstract interface for local SQL syntax validation parsers.

#ifndef PGFUZZ_PARSER_BASE_PARSER_HH
#define PGFUZZ_PARSER_BASE_PARSER_HH

#include <memory>
#include <string>
#include <string_view>

namespace pgfuzz {

enum class parser_dialect {
  pg,               ///< PostgreSQL grammar/scanner
  ivorysql_oracle,  ///< IvorySQL Oracle-compatible grammar/scanner
  opengauss,        ///< openGauss grammar/scanner
};

const char *parser_dialect_name(parser_dialect dialect);

struct parse_result {
  /// False when the parser library was not compiled into this build.
  bool available = false;
  /// True when the complete input string parsed without a syntax error.
  bool valid = false;
  /// PostgreSQL internal error code (0 when valid or unavailable).
  int error_code = 0;
  /// Five-character SQLSTATE (e.g. "42601") when invalid.
  std::string sqlstate;
  /// 1-based character position reported by the parser, or 0 if unknown.
  int error_position = 0;
  /// Primary parser error message when invalid.
  std::string error_message;
};

/// Abstract parser layer.  Concrete parsers wrap one database's own
/// Bison/Flex parser library and never send SQL to a server.
class base_parser {
public:
  virtual ~base_parser() = default;

  virtual parser_dialect dialect() const = 0;
  virtual const char *name() const = 0;

  /// True when the dialect parser library is present in this build and can
  /// load its shared object.
  virtual bool available() const = 0;

  /// Validate a single SQL statement.  Thread-safe for a given dialect.
  parse_result parse(std::string_view sql) const;

protected:
  virtual parse_result parse_impl(std::string_view sql) const = 0;
};

/// Create the parser for a generator dialect.  Returns nullptr for dialects
/// without a parser (for example the official Oracle generator).
std::unique_ptr<base_parser> make_parser(parser_dialect dialect);

/// True when at least the parser libraries were compiled into this build.
bool parser_support_available();

} // namespace pgfuzz

#endif