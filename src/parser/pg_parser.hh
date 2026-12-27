/// @file
/// @brief PostgreSQL syntax parser built from PostgreSQL's own gram.y/scan.l.

#ifndef PGFUZZ_PARSER_PG_PARSER_HH
#define PGFUZZ_PARSER_PG_PARSER_HH

#include "parser/base_parser.hh"

namespace pgfuzz {

class pg_parser : public base_parser {
public:
  parser_dialect dialect() const override { return parser_dialect::pg; }
  const char *name() const override { return "pg"; }
  bool available() const override;

protected:
  parse_result parse_impl(std::string_view sql) const override;
};

} // namespace pgfuzz

#endif