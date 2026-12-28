/// @file
/// @brief Pure unit tests for the standalone Bison/Flex parser layer.

#include "config.h"

#include "parser/base_parser.hh"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

void require(bool ok, const std::string &message)
{
  if (!ok)
    throw std::runtime_error(message);
}

void test_pg_parser()
{
  std::unique_ptr<pgfuzz::base_parser> parser =
      pgfuzz::make_parser(pgfuzz::parser_dialect::pg);
  require(parser != nullptr, "pg parser factory");
  require(parser->dialect() == pgfuzz::parser_dialect::pg, "pg dialect");
  require(std::string(parser->name()) == "pg", "pg name");
#ifdef HAVE_PGFUZZ_PARSER
  require(pgfuzz::parser_support_available(), "parser support flag");
  require(parser->available(), "pg parser should be available");

  pgfuzz::parse_result valid = parser->parse("select 1;");
  require(valid.available && valid.valid, "pg accepts select 1");
  require(valid.sqlstate.empty(), "pg valid sqlstate empty");

  pgfuzz::parse_result invalid = parser->parse("select from;");
  require(invalid.available && !invalid.valid, "pg rejects select from");
  require(invalid.sqlstate == "42601", "pg syntax sqlstate");
  require(invalid.error_position > 0, "pg syntax position");
  require(!invalid.error_message.empty(), "pg syntax message");

  pgfuzz::parse_result package =
      parser->parse("create or replace package p as procedure x; end;");
  require(!package.valid, "pg rejects Oracle package syntax");
#else
  require(!pgfuzz::parser_support_available(), "parser support off");
  require(!parser->available(), "pg parser unavailable");
  pgfuzz::parse_result result = parser->parse("select 1;");
  require(!result.available && !result.valid, "pg unavailable parse result");
  require(!result.error_message.empty(), "pg unavailable message");
#endif
}

void test_ivory_oracle_parser()
{
  std::unique_ptr<pgfuzz::base_parser> parser =
      pgfuzz::make_parser(pgfuzz::parser_dialect::ivorysql_oracle);
  require(parser != nullptr, "ivory oracle parser factory");
  require(parser->dialect() == pgfuzz::parser_dialect::ivorysql_oracle,
          "ivory oracle dialect");
  require(std::string(parser->name()) == "ivorysql_oracle",
          "ivory oracle name");
#ifdef HAVE_PGFUZZ_PARSER
  require(pgfuzz::parser_support_available(), "parser support flag");
  require(parser->available(), "ivory oracle parser should be available");

  require(parser->parse("select 1 from dual;").valid,
          "ivory oracle accepts dual select");
  require(parser->parse("create or replace package p as procedure x; end;").valid,
          "ivory oracle accepts package spec");
  require(parser->parse("begin null; end;").valid,
          "ivory oracle accepts anonymous block");

  pgfuzz::parse_result invalid = parser->parse("alter package p compile;");
  require(invalid.available && !invalid.valid,
          "ivory oracle rejects alter package");
  require(invalid.sqlstate == "42601", "ivory oracle syntax sqlstate");
  require(invalid.error_position > 0, "ivory oracle syntax position");
  require(!invalid.error_message.empty(), "ivory oracle syntax message");
#else
  require(!pgfuzz::parser_support_available(), "parser support off");
  require(!parser->available(), "ivory oracle parser unavailable");
  pgfuzz::parse_result result = parser->parse("select 1 from dual;");
  require(!result.available && !result.valid, "ivory oracle unavailable result");
  require(!result.error_message.empty(), "ivory oracle unavailable message");
#endif
}

void test_opengauss_parser()
{
  std::unique_ptr<pgfuzz::base_parser> parser =
      pgfuzz::make_parser(pgfuzz::parser_dialect::opengauss);
  require(parser != nullptr, "opengauss parser factory");
  require(parser->dialect() == pgfuzz::parser_dialect::opengauss,
          "opengauss dialect");
  require(std::string(parser->name()) == "opengauss", "opengauss name");
#ifdef HAVE_PGFUZZ_OPENGAUSS_PARSER
  require(pgfuzz::parser_support_available(), "parser support flag");
  require(parser->available(), "opengauss parser should be available");

  pgfuzz::parse_result valid = parser->parse("select 1;");
  require(valid.available && valid.valid, "opengauss accepts select 1");

  pgfuzz::parse_result ddl =
      parser->parse("create table t(a int, b varchar(10));");
  require(ddl.available && ddl.valid, "opengauss accepts create table");

  pgfuzz::parse_result invalid = parser->parse("select from;");
  require(invalid.available && !invalid.valid,
          "opengauss rejects select from");
  require(invalid.sqlstate == "42601", "opengauss syntax sqlstate");
  require(invalid.error_position > 0, "opengauss syntax position");
  require(!invalid.error_message.empty(), "opengauss syntax message");
#else
  require(!parser->available(), "opengauss parser unavailable");
  pgfuzz::parse_result result = parser->parse("select 1;");
  require(!result.available && !result.valid,
          "opengauss unavailable parse result");
  require(!result.error_message.empty(), "opengauss unavailable message");
#endif
}

} // namespace

int main()
try {
  test_pg_parser();
  test_ivory_oracle_parser();
  test_opengauss_parser();
  return 0;
} catch (const std::exception &e) {
  std::cerr << "test_parser_layer failed: " << e.what() << std::endl;
  return 1;
}