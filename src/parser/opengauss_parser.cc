/// @file
/// @brief openGauss parser wrapper around libpgfuzz_opengauss_parser.

#include "config.h"

#include "parser/opengauss_parser.hh"

#include <cstring>
#include <mutex>

#ifdef HAVE_PGFUZZ_OPENGAUSS_PARSER
#include "parser/parser_abi.h"
#endif

namespace pgfuzz {

namespace {

#ifdef HAVE_PGFUZZ_OPENGAUSS_PARSER
parse_result convert_outcome(const PgfuzzParserOutcome &out)
{
  parse_result result;
  result.available = out.available != 0;
  result.valid = out.ok != 0;
  result.error_code = out.error_code;
  result.sqlstate = out.sqlstate;
  result.error_position = out.error_position;
  result.error_message = out.error_message;
  return result;
}
#endif

} // namespace

bool opengauss_parser::available() const
{
#ifdef HAVE_PGFUZZ_OPENGAUSS_PARSER
  return true;
#else
  return false;
#endif
}

parse_result opengauss_parser::parse_impl(std::string_view sql) const
{
  parse_result result;
  if (!available()) {
    result.error_message =
        "openGauss parser layer was not built (HAVE_PGFUZZ_OPENGAUSS_PARSER off)";
    return result;
  }
#ifdef HAVE_PGFUZZ_OPENGAUSS_PARSER
  static std::mutex runtime_mutex;
  std::lock_guard<std::mutex> lock(runtime_mutex);
  std::string text(sql);
  PgfuzzParserOutcome out;
  std::memset(&out, 0, sizeof(out));
  if (!opengauss_parser_parse(text.c_str(), &out)) {
    result.error_message = "openGauss parser runtime call failed";
    return result;
  }
  return convert_outcome(out);
#else
  return result;
#endif
}

} // namespace pgfuzz