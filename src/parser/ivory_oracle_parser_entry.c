/*
 * Standalone parser entry wrapper for IvorySQL's Oracle-compatible grammar.
 *
 * IvorySQL keeps its Oracle parser in src/backend/oracle_parser and builds it
 * as a backend loadable module.  liboracle_parser.c defines the raw-parser
 * driver (including ora_base_yylex) with a file-static entry point.  Including
 * that upstream C file in this translation unit lets us expose a tiny hidden
 * wrapper around its static oracle_raw_parser without modifying upstream code.
 */
#include "postgres.h"
#include "parser/parser.h"

#include "liboracle_parser.c"

List *
pgfuzz_oracle_raw_parser(const char *str, RawParseMode mode)
{
	return oracle_raw_parser(str, mode);
}