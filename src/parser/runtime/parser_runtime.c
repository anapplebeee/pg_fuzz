/*
 * Minimal standalone runtime for validating SQL syntax with an unmodified
 * PostgreSQL / IvorySQL Bison grammar and Flex scanner.
 *
 * The grammar and scanner are the database's own sources.  They normally run
 * inside a backend and expect memory allocation, node constructors, scanner
 * helpers and ereport() error unwinding.  This file provides only those
 * services, backed by a per-parse arena, so a generated SQL string can be
 * checked without connecting to or modifying a server.
 */
#include "postgres.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "access/htup_details.h"
#include "catalog/pg_type.h"
#include "commands/defrem.h"
#include "fmgr.h"
#include "funcapi.h"
#include "mb/pg_wchar.h"
#include "nodes/makefuncs.h"
#include "nodes/miscnodes.h"
#include "nodes/nodeFuncs.h"
#include "nodes/parsenodes.h"
#include "nodes/value.h"
#include "parser/parser.h"
#include "utils/builtins.h"
#include "utils/elog.h"
#include "utils/guc.h"
#include "utils/memutils.h"
#ifdef PGFUZZ_ORACLE_PARSER
#include "access/xact.h"
#include "oracle_parser/ora_parser_hook.h"
#include "parser/parse_param.h"
#endif

/* C ABI shared with the C++ parser wrappers. */
#include "parser_abi.h"

/* PostgreSQL's port.h redirects stdio formatting to these port wrappers. */
#undef snprintf
#undef vsnprintf
#undef fprintf
#undef vfprintf

int
pg_vfprintf(FILE *stream, const char *fmt, va_list args)
{
	return vfprintf(stream, fmt, args);
}

int
pg_vsnprintf(char *str, size_t count, const char *fmt, va_list args)
{
	return vsnprintf(str, count, fmt, args);
}

int
pg_snprintf(char *str, size_t count, const char *fmt, ...)
{
	va_list ap;
	int rc;

	va_start(ap, fmt);
	rc = vsnprintf(str, count, fmt, ap);
	va_end(ap);
	return rc;
}

int
pg_fprintf(FILE *stream, const char *fmt, ...)
{
	va_list ap;
	int rc;

	va_start(ap, fmt);
	rc = vfprintf(stream, fmt, ap);
	va_end(ap);
	return rc;
}

/* ------------------------------------------------------------------------- */
/* Error state and longjmp unwind                                            */
/* ------------------------------------------------------------------------- */

static jmp_buf pgfuzz_parser_jmp;
static bool pgfuzz_parser_active = false;
static char pgfuzz_error_message[4096];
static bool pgfuzz_error_message_set = false;
static int pgfuzz_error_code = 0;
static int pgfuzz_error_position = 0;

static void
pgfuzz_error_clear(void)
{
	pgfuzz_error_message[0] = '\0';
	pgfuzz_error_message_set = false;
	pgfuzz_error_code = 0;
	pgfuzz_error_position = 0;
}

static void
pgfuzz_error_append(const char *fmt, va_list ap)
{
	char buf[2048];
	size_t used;

	vsnprintf(buf, sizeof(buf), fmt, ap);
	used = strlen(pgfuzz_error_message);
	if (pgfuzz_error_message_set && used + 2 < sizeof(pgfuzz_error_message))
	{
		pgfuzz_error_message[used++] = ';';
		pgfuzz_error_message[used++] = ' ';
		pgfuzz_error_message[used] = '\0';
	}
	if (!pgfuzz_error_message_set)
	{
		used = 0;
		pgfuzz_error_message[0] = '\0';
	}
	strncat(pgfuzz_error_message, buf,
			sizeof(pgfuzz_error_message) - strlen(pgfuzz_error_message) - 1);
	pgfuzz_error_message_set = true;
}

/*
 * PG16/IvorySQL declaration:
 *   bool errstart(int elevel, const char *domain);
 * Older variants took (elevel, filename, lineno, funcname); including the
 * database headers selects the exact prototype for this dialect.
 */
bool
errstart(int elevel, const char *domain)
{
	(void) domain;
	if (elevel < ERROR)
		return false;
	pgfuzz_error_clear();
	return true;
}

bool
errstart_cold(int elevel, const char *domain)
{
	return errstart(elevel, domain);
}

void
errfinish(const char *filename, int lineno, const char *funcname)
{
	(void) filename;
	(void) lineno;
	(void) funcname;
	if (pgfuzz_parser_active)
		longjmp(pgfuzz_parser_jmp, 1);
	/* Should never be reached outside a parse call. */
	fprintf(stderr, "pg_fuzz parser runtime: unreported ERROR outside parse\n");
	abort();
}

int
errcode(int sqlerrcode)
{
	pgfuzz_error_code = sqlerrcode;
	return 0;
}

int
errmsg(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	pgfuzz_error_append(fmt, ap);
	va_end(ap);
	return 0;
}

int
errmsg_internal(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	pgfuzz_error_append(fmt, ap);
	va_end(ap);
	return 0;
}

int
errdetail(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	pgfuzz_error_append(fmt, ap);
	va_end(ap);
	return 0;
}

int
errhint(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	pgfuzz_error_append(fmt, ap);
	va_end(ap);
	return 0;
}

int
errposition(int cursorpos)
{
	if (cursorpos > 0)
		pgfuzz_error_position = cursorpos;
	return 0;
}

int
geterrcode(void)
{
	return pgfuzz_error_code;
}

ErrorContextCallback *error_context_stack = NULL;

/* ------------------------------------------------------------------------- */
/* Per-parse arena and memory allocation                                     */
/* ------------------------------------------------------------------------- */

typedef union PgfuzzAllocHeader
{
	long double align;
	void *ptr_align;
	struct
	{
		size_t size;
		union PgfuzzAllocHeader *next;
	} h;
} PgfuzzAllocHeader;

static PgfuzzAllocHeader *pgfuzz_allocs = NULL;
static char pgfuzz_dummy_context_storage[1];
MemoryContext CurrentMemoryContext =
	(MemoryContext) &pgfuzz_dummy_context_storage;

static void
pgfuzz_arena_reset(void)
{
	PgfuzzAllocHeader *p = pgfuzz_allocs;

	while (p)
	{
		PgfuzzAllocHeader *next = p->h.next;
		free(p);
		p = next;
	}
	pgfuzz_allocs = NULL;
}

static void *
pgfuzz_alloc(size_t size, bool zero)
{
	PgfuzzAllocHeader *h;

	if (size == 0)
		size = 1;
	if (size > SIZE_MAX - sizeof(PgfuzzAllocHeader))
		return NULL;
	h = (PgfuzzAllocHeader *) malloc(sizeof(PgfuzzAllocHeader) + size);
	if (!h)
		return NULL;
	h->h.size = size;
	h->h.next = pgfuzz_allocs;
	pgfuzz_allocs = h;
	if (zero)
		memset(h + 1, 0, size);
	return (void *) (h + 1);
}

void *
palloc(Size size)
{
	void *p = pgfuzz_alloc(size, false);

	if (!p)
		abort();
	return p;
}

void *
palloc0(Size size)
{
	void *p = pgfuzz_alloc(size, true);

	if (!p)
		abort();
	return p;
}

void *
MemoryContextAlloc(MemoryContext context, Size size)
{
	(void) context;
	return palloc(size);
}

void *
MemoryContextAllocZero(MemoryContext context, Size size)
{
	(void) context;
	return palloc0(size);
}

void *
MemoryContextAllocZeroAligned(MemoryContext context, Size size)
{
	(void) context;
	return palloc0(size);
}

MemoryContext
GetMemoryChunkContext(void *pointer)
{
	(void) pointer;
	return CurrentMemoryContext;
}

void *
repalloc(void *pointer, Size size)
{
	PgfuzzAllocHeader *old;
	void *fresh;

	if (!pointer)
		return palloc(size);
	old = ((PgfuzzAllocHeader *) pointer) - 1;
	fresh = palloc(size);
	memcpy(fresh, pointer, old->h.size < size ? old->h.size : size);
	return fresh;
}

void
pfree(void *pointer)
{
	/* Freed in bulk by pgfuzz_arena_reset(). */
	(void) pointer;
}

char *
pstrdup(const char *in)
{
	size_t len = strlen(in) + 1;
	char *out = (char *) palloc(len);

	memcpy(out, in, len);
	return out;
}

char *
psprintf(const char *fmt, ...)
{
	va_list ap;
	va_list ap_copy;
	int needed;
	char *out;

	va_start(ap, fmt);
	va_copy(ap_copy, ap);
	needed = vsnprintf(NULL, 0, fmt, ap_copy);
	va_end(ap_copy);
	if (needed < 0)
	{
		va_end(ap);
		return pstrdup("");
	}
	out = (char *) palloc((Size) needed + 1);
	vsnprintf(out, (size_t) needed + 1, fmt, ap);
	va_end(ap);
	return out;
}

void *
copyObjectImpl(const void *from)
{
	return (void *) from;
}

/* ------------------------------------------------------------------------- */
/* Node helpers used by the grammar actions                                  */
/* ------------------------------------------------------------------------- */

static bool
pgfuzz_string_list_equal(List *a, List *b)
{
	ListCell *lc1;
	ListCell *lc2;

	if (list_length(a) != list_length(b))
		return false;
	forboth(lc1, a, lc2, b)
	{
		Node *na = (Node *) lfirst(lc1);
		Node *nb = (Node *) lfirst(lc2);
		if (!na || !nb || !IsA(na, String) || !IsA(nb, String) ||
			strcmp(strVal(na), strVal(nb)) != 0)
			return false;
	}
	return true;
}

bool
equal(const void *a, const void *b)
{
	if (a == b)
		return true;
	if (!a || !b)
		return false;
	if (IsA((const Node *) a, TypeName) && IsA((const Node *) b, TypeName))
	{
		const TypeName *ta = (const TypeName *) a;
		const TypeName *tb = (const TypeName *) b;
		if (!pgfuzz_string_list_equal(ta->names, tb->names))
			return false;
		if (list_length(ta->typmods) != list_length(tb->typmods))
			return false;
		return true;
	}
	return false;
}

char *
NameListToString(List *names)
{
	size_t len = 1;
	char *out;
	char *p;
	ListCell *lc;
	ListCell *lc2;

	foreach(lc, names)
	{
		Node *n = (Node *) lfirst(lc);
		len += (n && IsA(n, String)) ? strlen(strVal(n)) : 1;
	}
	len += list_length(names) > 0 ? (size_t) list_length(names) - 1 : 0;
	out = (char *) palloc(len);
	p = out;
	foreach(lc2, names)
	{
		Node *n = (Node *) lfirst(lc2);

		if (p != out)
			*p++ = '.';
		if (n && IsA(n, String))
		{
			size_t nlen = strlen(strVal(n));
			memcpy(p, strVal(n), nlen);
			p += nlen;
		}
		else
			*p++ = '?';
	}
	*p = '\0';
	return out;
}

int32
defGetInt32(DefElem *def)
{
	Node *arg = def ? def->arg : NULL;

	if (arg && IsA(arg, Integer))
		return (int32) intVal(arg);
	if (arg && IsA(arg, String))
	{
		ErrorSaveContext escontext;
		int32 val;

		memset(&escontext, 0, sizeof(escontext));
		escontext.type = T_ErrorSaveContext;
		val = pg_strtoint32_safe(strVal(arg), (Node *) &escontext);
		if (!escontext.error_occurred)
			return val;
	}
	ereport(ERROR,
			(errcode(ERRCODE_INVALID_PARAMETER_VALUE),
			 errmsg("integer value required for \"%s\"",
					def && def->defname ? def->defname : "option")));
	return 0;
}

char *
defGetString(DefElem *def)
{
	Node *arg = def ? def->arg : NULL;

	if (!arg)
		ereport(ERROR,
				(errcode(ERRCODE_SYNTAX_ERROR),
				 errmsg("%s requires a parameter",
						def && def->defname ? def->defname : "option")));
	if (IsA(arg, Integer))
		return psprintf("%d", intVal(arg));
	if (IsA(arg, Float))
		return ((Float *) arg)->fval;
	if (IsA(arg, Boolean))
		return boolVal(arg) ? "true" : "false";
	if (IsA(arg, String))
		return strVal(arg);
	if (IsA(arg, List))
		return NameListToString((List *) arg);
	return pstrdup("");
}

bool
defGetBoolean(DefElem *def)
{
	Node *arg = def ? def->arg : NULL;

	if (!arg)
		return true;
	if (IsA(arg, Integer))
	{
		int v = intVal(arg);
		if (v == 0)
			return false;
		if (v == 1)
			return true;
	}
	else if (IsA(arg, String))
	{
		const char *v = strVal(arg);
		if (pg_strcasecmp(v, "true") == 0 || pg_strcasecmp(v, "on") == 0 ||
			strcmp(v, "1") == 0)
			return true;
		if (pg_strcasecmp(v, "false") == 0 || pg_strcasecmp(v, "off") == 0 ||
			strcmp(v, "0") == 0)
			return false;
	}
	else if (IsA(arg, Boolean))
		return boolVal(arg);
	ereport(ERROR,
			(errcode(ERRCODE_SYNTAX_ERROR),
			 errmsg("invalid value for boolean option \"%s\"",
					def && def->defname ? def->defname : "option")));
	return false;
}

/* ------------------------------------------------------------------------- */
/* Backend helpers referenced by parser actions / node helpers               */
/* ------------------------------------------------------------------------- */

Oid
exprType(const Node *expr)
{
	(void) expr;
	return UNKNOWNOID;
}

int32
exprTypmod(const Node *expr)
{
	(void) expr;
	return -1;
}

Oid
exprCollation(const Node *expr)
{
	(void) expr;
	return InvalidOid;
}

int
exprLocation(const Node *expr)
{
	(void) expr;
	return -1;
}

bool
type_is_rowtype(Oid typid)
{
	(void) typid;
	return false;
}

char *
get_rel_name(Oid relid)
{
	(void) relid;
	return NULL;
}

Oid
get_rel_type_id(Oid relid)
{
	(void) relid;
	return InvalidOid;
}

void
get_typlenbyval(Oid typid, int16 *typlen, bool *typbyval)
{
	(void) typid;
	if (typlen)
		*typlen = -1;
	if (typbyval)
		*typbyval = false;
}

struct varlena *
pg_detoast_datum(struct varlena *datum)
{
	return datum;
}

char *
pnstrdup(const char *in, Size len)
{
	size_t n = strnlen(in, len);
	char *out = (char *) palloc(n + 1);

	memcpy(out, in, n);
	out[n] = '\0';
	return out;
}

int
pg_mblen(const char *mbstr)
{
	unsigned char c = (unsigned char) *mbstr;

	if ((c & 0x80) == 0)
		return 1;
	if ((c & 0xE0) == 0xC0)
		return 2;
	if ((c & 0xF0) == 0xE0)
		return 3;
	if ((c & 0xF8) == 0xF0)
		return 4;
	return 1;
}

bool
is_all_upper(const char *src, int len)
{
	int i;

	for (i = 0; i < len; i++)
	{
		unsigned char c = (unsigned char) src[i];

		if (c >= 'a' && c <= 'z')
			return false;
	}
	return true;
}

bool
raw_expression_tree_walker_impl(Node *node, tree_walker_callback walker,
								void *context)
{
	(void) node;
	(void) walker;
	(void) context;
	return false;
}

/* ------------------------------------------------------------------------- */
/* IvorySQL Oracle-parser runtime support                                    */
/* ------------------------------------------------------------------------- */

#ifdef PGFUZZ_ORACLE_PARSER
/* IvorySQL's tableam.h inline checks these backend globals; the syntax-only
 * runtime never starts a table scan, so inert values are sufficient. */
TransactionId CheckXidAlive = InvalidTransactionId;
bool bsysscan = false;

int compatible_db = 1;
raw_parser_hook_type ora_raw_parser = NULL;
int identifier_case_switch = 0;
bool identifier_case_from_pg_dump = false;
bool enable_case_switch = false;
bool enable_emptystring_to_NULL = false;
int nls_length_semantics = 0;
int backslash_quote = BACKSLASH_QUOTE_SAFE_ENCODING;
bool quote_all_identifiers = false;
get_keywords_hook_type get_keywords_hook = NULL;
fill_in_constant_lengths_hook_type fill_in_constant_lengths_hook = NULL;
quote_identifier_hook_type quote_identifier_hook = NULL;

bool
calculate_oraparamnumbers(List *parsetree_list)
{
	(void) parsetree_list;
	return false;
}

int
calculate_oraparamnumber(const char *name)
{
	(void) name;
	return 1;
}

bool
get_bindByName(void)
{
	return false;
}

FuncCallContext *
init_MultiFuncCall(PG_FUNCTION_ARGS)
{
	(void) fcinfo;
	return NULL;
}

FuncCallContext *
per_MultiFuncCall(PG_FUNCTION_ARGS)
{
	(void) fcinfo;
	return NULL;
}

void
end_MultiFuncCall(PG_FUNCTION_ARGS, FuncCallContext *funcctx)
{
	(void) fcinfo;
	(void) funcctx;
}

Datum
HeapTupleHeaderGetDatum(HeapTupleHeader tuple)
{
	(void) tuple;
	return (Datum) 0;
}

TupleDesc
CreateTemplateTupleDesc(int natts)
{
	(void) natts;
	return NULL;
}

void
TupleDescInitEntry(TupleDesc desc, AttrNumber attributeNumber,
				   const char *attributeName, Oid oidtypeid, int32 typmod,
				   int attdim)
{
	(void) desc;
	(void) attributeNumber;
	(void) attributeName;
	(void) oidtypeid;
	(void) typmod;
	(void) attdim;
}

void
TupleDescFinalize(TupleDesc desc)
{
	(void) desc;
}

AttInMetadata *
TupleDescGetAttInMetadata(TupleDesc tupdesc)
{
	(void) tupdesc;
	return NULL;
}

HeapTuple
BuildTupleFromCStrings(AttInMetadata *attinmeta, char **values)
{
	(void) attinmeta;
	(void) values;
	return NULL;
}
#endif

/* ------------------------------------------------------------------------- */
/* Scanner helpers                                                           */
/* ------------------------------------------------------------------------- */

int
pg_get_client_encoding(void)
{
	return PG_UTF8;
}

int
pg_database_encoding_max_length(void)
{
	return 4;
}

int
pg_mbstrlen_with_len(const char *mbstr, int limit)
{
	int len = 0;
	int bytes = 0;

	while (bytes < limit)
	{
		unsigned char c = (unsigned char) mbstr[bytes];

		bytes++;
		if ((c & 0xC0) != 0x80)
			len++;
	}
	return len;
}

int
pg_mbcliplen(const char *mbstr, int len, int limit)
{
	int chars = 0;
	int bytes = 0;

	if (limit < 0)
		limit = 0;
	while (bytes < len)
	{
		unsigned char c = (unsigned char) mbstr[bytes];

		if ((c & 0xC0) != 0x80)
		{
			if (chars >= limit)
				break;
			chars++;
		}
		bytes++;
	}
	return bytes;
}

static bool
pgfuzz_utf8_valid(const char *s, int len)
{
	int i = 0;

	while (i < len)
	{
		unsigned char c = (unsigned char) s[i];
		int extra;
		uint32 cp;
		int j;

		if (c < 0x80)
		{
			i++;
			continue;
		}
		if (c >= 0xC2 && c <= 0xDF)
		{
			extra = 1;
			cp = c & 0x1F;
		}
		else if (c >= 0xE0 && c <= 0xEF)
		{
			extra = 2;
			cp = c & 0x0F;
		}
		else if (c >= 0xF0 && c <= 0xF4)
		{
			extra = 3;
			cp = c & 0x07;
		}
		else
			return false;
		if (i + extra >= len)
			return false;
		for (j = 1; j <= extra; j++)
		{
			unsigned char cc = (unsigned char) s[i + j];
			if ((cc & 0xC0) != 0x80)
				return false;
			cp = (cp << 6) | (cc & 0x3F);
		}
		if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
			(cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF)
			return false;
		i += extra + 1;
	}
	return true;
}

bool
pg_verifymbstr(const char *mbstr, int len, bool noError)
{
	if (pgfuzz_utf8_valid(mbstr, len))
		return true;
	if (!noError)
		ereport(ERROR,
				(errcode(ERRCODE_CHARACTER_NOT_IN_REPERTOIRE),
				 errmsg("invalid byte sequence for encoding \"UTF8\"")));
	return false;
}

void
pg_unicode_to_server(pg_wchar c, unsigned char *s)
{
	uint32 cp = (uint32) c;

	if (cp <= 0x7F)
	{
		s[0] = (unsigned char) cp;
		s[1] = '\0';
	}
	else if (cp <= 0x7FF)
	{
		s[0] = (unsigned char) (0xC0 | (cp >> 6));
		s[1] = (unsigned char) (0x80 | (cp & 0x3F));
		s[2] = '\0';
	}
	else if (cp <= 0xFFFF)
	{
		s[0] = (unsigned char) (0xE0 | (cp >> 12));
		s[1] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
		s[2] = (unsigned char) (0x80 | (cp & 0x3F));
		s[3] = '\0';
	}
	else
	{
		s[0] = (unsigned char) (0xF0 | (cp >> 18));
		s[1] = (unsigned char) (0x80 | ((cp >> 12) & 0x3F));
		s[2] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
		s[3] = (unsigned char) (0x80 | (cp & 0x3F));
		s[4] = '\0';
	}
}

int32
pg_strtoint32_safe(const char *s, Node *escontext)
{
	char *end = NULL;
	long long value;
	bool soft_error = escontext && IsA(escontext, ErrorSaveContext);

	errno = 0;
	value = strtoll(s, &end, 10);
	if (end == s || *end != '\0' || errno == ERANGE ||
		value < INT32_MIN || value > INT32_MAX)
	{
		if (soft_error)
		{
			((ErrorSaveContext *) escontext)->error_occurred = true;
			return 0;
		}
		ereport(ERROR,
				(errcode(ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE),
				 errmsg("invalid integer value: \"%s\"", s)));
	}
	return (int32) value;
}

int
pg_strcasecmp(const char *s1, const char *s2)
{
	while (*s1 && *s2)
	{
		unsigned char a = (unsigned char) *s1++;
		unsigned char b = (unsigned char) *s2++;

		if (a >= 'A' && a <= 'Z')
			a += 'a' - 'A';
		if (b >= 'A' && b <= 'Z')
			b += 'a' - 'A';
		if (a != b)
			return (int) a - (int) b;
	}
	return (int) (unsigned char) *s1 - (int) (unsigned char) *s2;
}

void
pg_qsort(void *base, size_t nel, size_t elsize,
		 int (*cmp) (const void *, const void *))
{
	qsort(base, nel, elsize, cmp);
}

/* ------------------------------------------------------------------------- */
/* Validation API                                                            */
/* ------------------------------------------------------------------------- */

static void
pgfuzz_decode_sqlstate(int code, char out[6])
{
	int i;

	/* PostgreSQL packs five 6-bit characters; PGSIXBIT('0') == 0. */
	for (i = 0; i < 5; i++)
		out[i] = (char) (((code >> (6 * i)) & 0x3F) + '0');
	out[5] = '\0';
}

#ifdef PGFUZZ_ORACLE_PARSER
extern List *pgfuzz_oracle_raw_parser(const char *str, RawParseMode mode);
#endif

#ifndef PGFUZZ_PARSER_EXPORT
#define PGFUZZ_PARSER_EXPORT pgfuzz_dialect_parse
#endif

PGFUZZ_PARSER_API int
PGFUZZ_PARSER_EXPORT(const char *sql, PgfuzzParserOutcome *outcome)
{
	RawParseMode mode = RAW_PARSE_DEFAULT;
	List *result = NIL;

	if (!outcome)
		return 0;
	memset(outcome, 0, sizeof(*outcome));
	outcome->available = 1;
	if (!sql)
		sql = "";
	pgfuzz_error_clear();
	pgfuzz_arena_reset();
	pgfuzz_parser_active = true;
	if (setjmp(pgfuzz_parser_jmp) != 0)
	{
		pgfuzz_parser_active = false;
		outcome->ok = 0;
		outcome->error_code = pgfuzz_error_code;
		pgfuzz_decode_sqlstate(pgfuzz_error_code, outcome->sqlstate);
		outcome->error_position = pgfuzz_error_position;
		snprintf(outcome->error_message, sizeof(outcome->error_message),
				 "%s", pgfuzz_error_message);
		pgfuzz_arena_reset();
		return 1;
	}
	#ifdef PGFUZZ_ORACLE_PARSER
	result = pgfuzz_oracle_raw_parser(sql, mode);
#else
	result = raw_parser(sql, mode);
#endif
	(void) result;
	pgfuzz_parser_active = false;
	outcome->ok = 1;
	pgfuzz_arena_reset();
	return 1;
}