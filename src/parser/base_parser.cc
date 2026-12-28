/// @file
/// @brief Shared parser-layer factory and helpers.

#include "config.h"

#include "parser/base_parser.hh"

#include "parser/ivory_oracle_parser.hh"
#include "parser/opengauss_parser.hh"
#include "parser/pg_parser.hh"

namespace pgfuzz {

const char *parser_dialect_name(parser_dialect dialect)
{
  switch (dialect) {
  case parser_dialect::pg:
    return "pg";
  case parser_dialect::ivorysql_oracle:
    return "ivorysql_oracle";
  case parser_dialect::opengauss:
    return "opengauss";
  }
  return "unknown";
}

parse_result base_parser::parse(std::string_view sql) const
{
  return parse_impl(sql);
}

std::unique_ptr<base_parser> make_parser(parser_dialect dialect)
{
  switch (dialect) {
  case parser_dialect::pg:
    return std::make_unique<pg_parser>();
  case parser_dialect::ivorysql_oracle:
    return std::make_unique<ivory_oracle_parser>();
  case parser_dialect::opengauss:
    return std::make_unique<opengauss_parser>();
  }
  return nullptr;
}

bool parser_support_available()
{
#if defined(HAVE_PGFUZZ_PARSER) || defined(HAVE_PGFUZZ_OPENGAUSS_PARSER)
  return true;
#else
  return false;
#endif
}

} // namespace pgfuzz