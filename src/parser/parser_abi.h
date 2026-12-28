/*
 * C ABI between pg_fuzz and its standalone SQL syntax parser libraries.
 *
 * Each dialect parser is built from the target database's own Bison grammar
 * and Flex scanner and exported by a separate shared library.  Keeping this
 * boundary as plain C makes the C++ generator independent of PostgreSQL
 * headers and avoids symbol clashes between the PG and IvorySQL parsers.
 */
#ifndef PGFUZZ_PARSER_ABI_H
#define PGFUZZ_PARSER_ABI_H

#if defined(_WIN32)
#define PGFUZZ_PARSER_API __declspec(dllexport)
#else
#define PGFUZZ_PARSER_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PgfuzzParserOutcome
{
	int available;			/* 1 when this parser library is built in */
	int ok;					/* 1 when SQL matched the dialect grammar */
	int error_code;			/* PostgreSQL internal error code, if !ok */
	char sqlstate[6];		/* five-character SQLSTATE, if !ok */
	int error_position;		/* 1-based character position, 0 if unknown */
	char error_message[4096]; /* primary error message, if !ok */
} PgfuzzParserOutcome;

/*
 * Exported entry points.  Each parser shared library defines exactly one of
 * these symbols; the other declaration is simply unused in that library.
 */
PGFUZZ_PARSER_API int pg_parser_parse(const char *sql,
									  PgfuzzParserOutcome *outcome);
PGFUZZ_PARSER_API int ivory_oracle_parser_parse(const char *sql,
												PgfuzzParserOutcome *outcome);

PGFUZZ_PARSER_API int opengauss_parser_parse(const char *sql,
											 PgfuzzParserOutcome *outcome);

#ifdef __cplusplus
}
#endif

#endif							/* PGFUZZ_PARSER_ABI_H */