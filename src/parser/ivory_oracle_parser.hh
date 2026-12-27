/// @file
/// @brief IvorySQL Oracle-compatible syntax parser.

#ifndef PGFUZZ_PARSER_IVORY_ORACLE_PARSER_HH
#define PGFUZZ_PARSER_IVORY_ORACLE_PARSER_HH

#include "parser/base_parser.hh"

namespace pgfuzz {

class ivory_oracle_parser : public base_parser {
public:
  parser_dialect dialect() const override {
    return parser_dialect::ivorysql_oracle;
  }
  const char *name() const override { return "ivorysql_oracle"; }
  bool available() const override;

protected:
  parse_result parse_impl(std::string_view sql) const override;
};

} // namespace pgfuzz

#endif