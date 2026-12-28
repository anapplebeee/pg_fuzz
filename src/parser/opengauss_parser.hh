/// @file
/// @brief openGauss syntax parser built from openGauss's own gram.y/scan.l.

#ifndef PGFUZZ_PARSER_OPENGAUSS_PARSER_HH
#define PGFUZZ_PARSER_OPENGAUSS_PARSER_HH

#include "parser/base_parser.hh"

namespace pgfuzz {

class opengauss_parser : public base_parser {
public:
  parser_dialect dialect() const override {
    return parser_dialect::opengauss;
  }
  const char *name() const override { return "opengauss"; }
  bool available() const override;

protected:
  parse_result parse_impl(std::string_view sql) const override;
};

} // namespace pgfuzz

#endif