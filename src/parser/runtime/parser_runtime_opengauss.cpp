/*
 * Standalone syntax-validation runtime for openGauss's own Bison/Flex parser.
 *
 * Compiles openGauss gram.y/scan.l (via parser.cpp) without a database
 * backend.  All memory allocations are arena-backed and released after each
 * parse; error reporting unwinds with longjmp.  This file intentionally does
 * not modify upstream parser sources.
 */
#include "postgres.h"
#include "knl/knl_variable.h"
#include "miscadmin.h"
#include "storage/proc.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "access/htup.h"
#include "catalog/pg_type.h"
#include "commands/defrem.h"
#include "fmgr.h"
#include "funcapi.h"
#include "lib/stringinfo.h"
#include "mb/pg_wchar.h"
#include "nodes/makefuncs.h"
#include "nodes/nodeFuncs.h"
#include "nodes/parsenodes.h"
#include "nodes/value.h"
#include "parser/parser.h"
#include "utils/builtins.h"
#include "utils/elog.h"
#include "utils/guc.h"
#include "utils/memutils.h"
#include "utils/palloc.h"
#include "utils/date.h"
#include "utils/datetime.h"
#include "utils/rel.h"
#include "utils/syscache.h"
#include "utils/xml.h"
#include "catalog/namespace.h"
#include "commands/trigger.h"
#include "commands/typecmds.h"
#include "optimizer/planner.h"
#include "pgxc/pgxc.h"
#include "storage/lmgr.h"
#include "storage/tcap.h"
#include "storage/lock/waitpolicy.h"
#include "utils/memgroup.h"
#include "lib/dllist.h"
#include "utils/knl_globalsysdbcache.h"
#include "utils/knl_globaldbstatmanager.h"

#include "parser_abi.h"

/* PostgreSQL/openGauss port.h may redirect stdio names. */
#undef snprintf
#undef vsnprintf
#undef fprintf
#undef vfprintf
#undef sprintf
#undef printf

/* ------------------------------------------------------------------------- */
/* Globals normally initialized by a database backend                        */
/* ------------------------------------------------------------------------- */
static knl_session_context pgfuzz_session;
THR_LOCAL knl_session_context *u_sess = &pgfuzz_session;
THR_LOCAL knl_thrd_context t_thrd;
knl_instance_context g_instance;
THR_LOCAL bool IsInitdb = false;
THR_LOCAL int log_min_messages = 0;
THR_LOCAL int client_min_messages = 0;
THR_LOCAL MemoryContext CurrentMemoryContext = NULL;
THR_LOCAL MemoryContext SelfMemoryContext = NULL;
THR_LOCAL MemoryContext TopMemoryContext = NULL;
bool isRestoreMode = false;
bool isSecurityMode = false;
bool bsysscan = false;
bool enable_out_param_override(void) { return false; }

const uint32 CHARBYTE_SEMANTIC_VERSION_NUMBER = 93001;
const uint32 CURSOR_EXPRESSION_VERSION_NUMBER = 92935;
const uint32 FLOAT_VERSION_NUMBER = 92938;
const uint32 INPLACE_UPDATE_VERSION_NUM = 92350;
const uint32 INSERT_ON_CONFLICT_VERSION_NUMBER = 93094;
const uint32 PG_IDENTITY_VERSION_NUM = 93101;

/* ------------------------------------------------------------------------- */
/* Error state and longjmp unwind                                            */
/* ------------------------------------------------------------------------- */
static jmp_buf pgfuzz_parser_jmp;
static bool pgfuzz_parser_active = false;
static char pgfuzz_error_message[4096];
static bool pgfuzz_error_message_set = false;
static int pgfuzz_error_code = 0;
static int pgfuzz_error_position = 0;

static void pgfuzz_error_clear(void)
{
    pgfuzz_error_message[0] = '\0';
    pgfuzz_error_message_set = false;
    pgfuzz_error_code = 0;
    pgfuzz_error_position = 0;
}

static void pgfuzz_error_append(const char *fmt, va_list ap)
{
    char buf[2048];
    size_t used;
    vsnprintf(buf, sizeof(buf), fmt, ap);
    used = strlen(pgfuzz_error_message);
    if (pgfuzz_error_message_set && used + 2 < sizeof(pgfuzz_error_message)) {
        pgfuzz_error_message[used++] = ';';
        pgfuzz_error_message[used++] = ' ';
        pgfuzz_error_message[used] = '\0';
    }
    if (!pgfuzz_error_message_set) {
        used = 0;
        pgfuzz_error_message[0] = '\0';
    }
    strncat(pgfuzz_error_message, buf,
            sizeof(pgfuzz_error_message) - strlen(pgfuzz_error_message) - 1);
    pgfuzz_error_message_set = true;
}

bool errstart(int elevel, const char *filename, int lineno,
              const char *funcname, const char *domain)
{
    (void) filename; (void) lineno; (void) funcname; (void) domain;
    if (elevel < ERROR)
        return false;
    pgfuzz_error_clear();
    return true;
}

void errfinish(int dummy, ...)
{
    (void) dummy;
    if (pgfuzz_parser_active)
        longjmp(pgfuzz_parser_jmp, 1);
    fprintf(stderr, "pg_fuzz opengauss parser runtime: ERROR outside parse\n");
    abort();
}

int errcode(int sqlerrcode) { pgfuzz_error_code = sqlerrcode; return 0; }
int errmodule(ModuleId id) { (void) id; return 0; }
int errmsg(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int errmsg_internal(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int errdetail(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int errdetail_internal(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int errhint(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int errcause(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int erraction(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); pgfuzz_error_append(fmt, ap); va_end(ap);
    return 0;
}
int errposition(int cursorpos)
{
    if (cursorpos > 0)
        pgfuzz_error_position = cursorpos;
    return 0;
}
int geterrcode(void) { return pgfuzz_error_code; }
int geterrposition(void) { return pgfuzz_error_position; }
int getinternalerrposition(void) { return 0; }
int errhidestmt(bool hide_stmt) { (void) hide_stmt; return 0; }
int errhideprefix(bool hide_prefix) { (void) hide_prefix; return 0; }
int ErreportNotUsed(void) { return 0; }
int ErrOutToClient(bool outToClient) { (void) outToClient; return 0; }
int handle_in_client(bool handle) { (void) handle; return 0; }
int ignore_interrupt(bool ignore) { (void) ignore; return 0; }
int onlyfrontmsg(bool onlyfront) { (void) onlyfront; return 0; }
int signal_is_warnings_throw(bool is_warning_throw) { (void) is_warning_throw; return 0; }
int signal_returnd_sqlstate(const char *s) { (void) s; return 0; }
int signal_class_origin(const char *s) { (void) s; return 0; }
int signal_subclass_origin(const char *s) { (void) s; return 0; }
int signal_constraint_catalog(const char *s) { (void) s; return 0; }
int signal_constraint_schema(const char *s) { (void) s; return 0; }
int signal_constraint_name(const char *s) { (void) s; return 0; }
int signal_catalog_name(const char *s) { (void) s; return 0; }
int signal_schema_name(const char *s) { (void) s; return 0; }
int signal_table_name(const char *s) { (void) s; return 0; }
int signal_column_name(const char *s) { (void) s; return 0; }
int signal_cursor_name(const char *s) { (void) s; return 0; }
int signal_mysql_errno(const char *s) { (void) s; return 0; }
int signal_is_signal(int is_signal) { (void) is_signal; return 0; }
int internalerrposition(int cursorpos) { (void) cursorpos; return 0; }
int internalerrquery(const char *query) { (void) query; return 0; }
void save_error_message(void) {}
ErrorContextCallback *error_context_stack = NULL;

void elog_start(const char *filename, int lineno, const char *funcname)
{
    pgfuzz_error_clear();
    (void) filename; (void) lineno; (void) funcname;
}
void elog_finish(int elevel, const char *fmt, ...)
{
    va_list ap;
    if (elevel < ERROR)
        return;
    va_start(ap, fmt);
    pgfuzz_error_append(fmt, ap);
    va_end(ap);
    if (pgfuzz_parser_active)
        longjmp(pgfuzz_parser_jmp, 1);
}

/* ------------------------------------------------------------------------- */
/* Arena-backed memory context                                               */
/* ------------------------------------------------------------------------- */
typedef union PgfuzzAllocHeader {
    long double align;
    void *ptr_align;
    struct { size_t size; union PgfuzzAllocHeader *next; } h;
} PgfuzzAllocHeader;

static PgfuzzAllocHeader *pgfuzz_allocs = NULL;

static void pgfuzz_arena_reset(void)
{
    PgfuzzAllocHeader *p = pgfuzz_allocs;
    while (p) {
        PgfuzzAllocHeader *next = p->h.next;
        free(p);
        p = next;
    }
    pgfuzz_allocs = NULL;
}

static void *pgfuzz_alloc(size_t size, bool zero)
{
    PgfuzzAllocHeader *h;
    if (size == 0) size = 1;
    if (size > SIZE_MAX - sizeof(PgfuzzAllocHeader)) return NULL;
    h = (PgfuzzAllocHeader *) malloc(sizeof(PgfuzzAllocHeader) + size);
    if (!h) return NULL;
    h->h.size = size;
    h->h.next = pgfuzz_allocs;
    pgfuzz_allocs = h;
    if (zero) memset(h + 1, 0, size);
    return (void *) (h + 1);
}

static void *og_alloc_from_context(MemoryContext, Size size, const char *, int)
{
    void *p = pgfuzz_alloc(size, false);
    if (!p) abort();
    return p;
}
static void *og_alloc_extend_from_context(MemoryContext, Size size, int, const char *, int)
{
    void *p = pgfuzz_alloc(size, false);
    if (!p) abort();
    return p;
}
static void *og_alloc_zero_context(MemoryContext, Size size, const char *, int)
{
    void *p = pgfuzz_alloc(size, true);
    if (!p) abort();
    return p;
}
static void *og_alloc_zero_aligned_context(MemoryContext c, Size size, const char *f, int l)
{
    return og_alloc_zero_context(c, size, f, l);
}
static char *og_strdup_from_context(MemoryContext, const char *str, const char *, int)
{
    if (!str) return NULL;
    size_t len = strlen(str) + 1;
    char *out = (char *) pgfuzz_alloc(len, false);
    if (!out) abort();
    memcpy(out, str, len);
    return out;
}
static void *og_alloc_extend(Size size, int)
{
    void *p = pgfuzz_alloc(size, false);
    if (!p) abort();
    return p;
}
static void *og_alloc_noexcept(Size size)
{
    return pgfuzz_alloc(size, false);
}

static McxtAllocationMethods pgfuzz_alloc_methods;
static MemoryContextData pgfuzz_fake_context;

void *palloc_func(size_t size)
{
    void *p = pgfuzz_alloc(size, false);
    if (!p) abort();
    return p;
}

void pfree(void *pointer) { (void) pointer; }

void *repallocDebug(void *pointer, Size size, const char *, int)
{
    PgfuzzAllocHeader *old;
    void *fresh;
    if (!pointer) return palloc_func(size);
    old = ((PgfuzzAllocHeader *) pointer) - 1;
    fresh = pgfuzz_alloc(size, false);
    if (!fresh) abort();
    memcpy(fresh, pointer, old->h.size < size ? old->h.size : size);
    return fresh;
}
void *repallocHugeDebug(void *p, Size size, const char *f, int l)
{
    return repallocDebug(p, size, f, l);
}
void *opt_repallocDebug(void *p, Size size, const char *f, int l)
{
    return repallocDebug(p, size, f, l);
}
void *opt_repalloc_noexcept_Debug(void *p, Size size, const char *f, int l)
{
    return repallocDebug(p, size, f, l);
}
void *repalloc_noexcept_Debug(void *p, Size size, const char *f, int l)
{
    return repallocDebug(p, size, f, l);
}
char *pnstrdupDebug(const char *in, Size len, const char *, int)
{
    size_t n = strnlen(in ? in : "", len);
    char *out = (char *) palloc_func(n + 1);
    memcpy(out, in ? in : "", n);
    out[n] = '\0';
    return out;
}

static void pgfuzz_init_memory(void)
{
    memset(&pgfuzz_alloc_methods, 0, sizeof(pgfuzz_alloc_methods));
    memset(&pgfuzz_fake_context, 0, sizeof(pgfuzz_fake_context));
    pgfuzz_alloc_methods.alloc_from_context = og_alloc_from_context;
    pgfuzz_alloc_methods.alloc_from_context_debug = og_alloc_from_context;
    pgfuzz_alloc_methods.alloc_zero_from_context_debug = og_alloc_zero_context;
    pgfuzz_alloc_methods.alloc_zero_aligned_from_context_debug = og_alloc_zero_aligned_context;
    pgfuzz_alloc_methods.alloc_huge_from_context_debug = og_alloc_from_context;
    pgfuzz_alloc_methods.alloc_huge_zero_from_context_debug = og_alloc_zero_context;
    pgfuzz_alloc_methods.alloc_extend_from_context_debug = og_alloc_extend_from_context;
    pgfuzz_alloc_methods.strdup_from_context_debug = og_strdup_from_context;
    pgfuzz_alloc_methods.alloc_extend = og_alloc_extend;
    pgfuzz_alloc_methods.alloc_noexcept = og_alloc_noexcept;
    pgfuzz_fake_context.alloc_methods = &pgfuzz_alloc_methods;
    CurrentMemoryContext = &pgfuzz_fake_context;
    SelfMemoryContext = &pgfuzz_fake_context;
    TopMemoryContext = &pgfuzz_fake_context;
}

/* ------------------------------------------------------------------------- */
/* StringInfo helpers                                                         */
/* ------------------------------------------------------------------------- */
void initStringInfo(StringInfo str)
{
    str->data = (char *) palloc_func(1024);
    str->maxlen = 1024;
    str->len = 0;
    str->cursor = 0;
    str->data[0] = '\0';
}
static void pgfuzz_si_ensure(StringInfo str, size_t need)
{
    if (str->len + need + 1 <= (size_t) str->maxlen)
        return;
    int newlen = str->maxlen > 0 ? str->maxlen : 1024;
    while ((size_t) newlen < str->len + need + 1)
        newlen *= 2;
    char *nd = (char *) palloc_func(newlen);
    if (str->data && str->len)
        memcpy(nd, str->data, str->len);
    str->data = nd;
    str->maxlen = newlen;
    str->data[str->len] = '\0';
}
void appendStringInfoChar(StringInfo str, char ch)
{
    pgfuzz_si_ensure(str, 1);
    str->data[str->len++] = ch;
    str->data[str->len] = '\0';
}
void appendStringInfoString(StringInfo str, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    pgfuzz_si_ensure(str, n);
    if (n) memcpy(str->data + str->len, s, n);
    str->len += n;
    str->data[str->len] = '\0';
}
void appendBinaryStringInfo(StringInfo str, const char *data, int datalen)
{
    if (datalen <= 0) return;
    pgfuzz_si_ensure(str, (size_t) datalen);
    memcpy(str->data + str->len, data, datalen);
    str->len += datalen;
    str->data[str->len] = '\0';
}
void appendStringInfo(StringInfo str, const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t) n < sizeof(buf)) {
        appendStringInfoString(str, buf);
    } else {
        char *big = (char *) palloc_func((size_t) n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t) n + 1, fmt, ap);
        va_end(ap);
        appendStringInfoString(str, big);
    }
}
void FreeStringInfo(StringInfo str) { (void) str; }

/* ------------------------------------------------------------------------- */
/* Node helpers and minimal semantic stubs                                    */
/* ------------------------------------------------------------------------- */
static bool pgfuzz_string_list_equal(List *a, List *b)
{
    ListCell *lc1, *lc2;
    if (list_length(a) != list_length(b)) return false;
    forboth(lc1, a, lc2, b) {
        Node *na = (Node *) lfirst(lc1);
        Node *nb = (Node *) lfirst(lc2);
        if (!na || !nb || !IsA(na, String) || !IsA(nb, String) ||
            strcmp(strVal(na), strVal(nb)) != 0)
            return false;
    }
    return true;
}

bool equal(const void *a, const void *b)
{
    if (a == b) return true;
    if (!a || !b) return false;
    if (IsA((const Node *) a, TypeName) && IsA((const Node *) b, TypeName)) {
        const TypeName *ta = (const TypeName *) a;
        const TypeName *tb = (const TypeName *) b;
        if (!pgfuzz_string_list_equal(ta->names, tb->names)) return false;
        if (list_length(ta->typmods) != list_length(tb->typmods)) return false;
        return true;
    }
    return false;
}

void *copyObject(const void *from) { return (void *) from; }

char *NameListToString(const List *names)
{
    size_t len = 1;
    ListCell *lc;
    foreach(lc, names)
        len += (lfirst(lc) && IsA((Node *) lfirst(lc), String)) ? strlen(strVal(lfirst(lc))) : 1;
    len += list_length(names) > 0 ? (size_t) list_length(names) - 1 : 0;
    char *out = (char *) palloc_func(len);
    char *p = out;
    foreach(lc, names) {
        Node *n = (Node *) lfirst(lc);
        if (p != out) *p++ = '.';
        if (n && IsA(n, String)) {
            size_t nlen = strlen(strVal(n));
            memcpy(p, strVal(n), nlen);
            p += nlen;
        } else *p++ = '?';
    }
    *p = '\0';
    return out;
}

char *psprintf(const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return pstrdup("");
    if ((size_t) n < sizeof(buf))
        return pnstrdup(buf, (Size) n);
    char *out = (char *) palloc_func((size_t) n + 1);
    va_start(ap, fmt);
    vsnprintf(out, (size_t) n + 1, fmt, ap);
    va_end(ap);
    return out;
}

int32 defGetInt32(DefElem *def)
{
    Node *arg = def ? def->arg : NULL;
    if (arg && IsA(arg, Integer)) return (int32) intVal(arg);
    if (arg && IsA(arg, String)) return (int32) atoi(strVal(arg));
    return 0;
}
char *defGetString(DefElem *def)
{
    Node *arg = def ? def->arg : NULL;
    if (!arg) return pstrdup("");
    if (IsA(arg, Integer)) return psprintf("%d", intVal(arg));
    if (IsA(arg, Float) || IsA(arg, String)) return strVal(arg);
    return pstrdup("");
}
bool defGetBoolean(DefElem *def)
{
    Node *arg = def ? def->arg : NULL;
    if (!arg) return true;
    if (IsA(arg, Integer)) return intVal(arg) != 0;
    if (IsA(arg, String) || IsA(arg, Float)) {
        const char *v = strVal(arg);
        if (pg_strcasecmp(v, "true") == 0 || pg_strcasecmp(v, "on") == 0) return true;
        if (pg_strcasecmp(v, "false") == 0 || pg_strcasecmp(v, "off") == 0) return false;
    }
    return false;
}

Oid exprType(const Node *) { return UNKNOWNOID; }
int32 exprTypmod(const Node *) { return -1; }
Oid exprCollation(const Node *) { return InvalidOid; }
int exprLocation(const Node *) { return -1; }
bool type_is_rowtype(Oid) { return false; }
char *get_rel_name(Oid) { return NULL; }
Oid get_rel_type_id(Oid) { return InvalidOid; }
void get_typlenbyval(Oid, int16 *typlen, bool *typbyval)
{
    if (typlen) *typlen = -1;
    if (typbyval) *typbyval = false;
}
bool raw_expression_tree_walker(Node *, bool (*)(), void *) { return false; }

int pg_get_client_encoding(void) { return PG_UTF8; }
int pg_database_encoding_max_length(void) { return 4; }
int GetDatabaseEncoding(void) { return PG_UTF8; }
int pg_valid_server_encoding(const char *) { return 1; }
const char *pg_encoding_to_char(int) { return "UTF8"; }
int pg_char_to_encoding(const char *) { return PG_UTF8; }
char *pg_server_to_client(const char *s, int len) { return (char *) s; }
char *pg_server_to_any(const char *s, int len, int encoding, void *) { (void) len; (void) encoding; return (char *) s; }
unsigned char *unicode_to_utf8(pg_wchar c, unsigned char *s)
{
    if (c <= 0x7F) { s[0] = (unsigned char) c; s[1] = '\0'; }
    else if (c <= 0x7FF) { s[0] = 0xC0 | (c >> 6); s[1] = 0x80 | (c & 0x3F); s[2] = 0; }
    else if (c <= 0xFFFF) { s[0] = 0xE0 | (c >> 12); s[1] = 0x80 | ((c >> 6) & 0x3F); s[2] = 0x80 | (c & 0x3F); s[3] = 0; }
    else { s[0] = 0xF0 | (c >> 18); s[1] = 0x80 | ((c >> 12) & 0x3F); s[2] = 0x80 | ((c >> 6) & 0x3F); s[3] = 0x80 | (c & 0x3F); s[4] = 0; }
    return s;
}
int pg_mblen(const char *mbstr)
{
    unsigned char c = (unsigned char) *mbstr;
    if ((c & 0x80) == 0) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}
int pg_mbstrlen_with_len(const char *mbstr, int limit)
{
    int len = 0, bytes = 0;
    while (bytes < limit) {
        unsigned char c = (unsigned char) mbstr[bytes++];
        if ((c & 0xC0) != 0x80) len++;
    }
    return len;
}
int pg_mbcliplen(const char *mbstr, int len, int limit)
{
    int chars = 0, bytes = 0;
    if (limit < 0) limit = 0;
    while (bytes < len) {
        unsigned char c = (unsigned char) mbstr[bytes];
        if ((c & 0xC0) != 0x80) {
            if (chars >= limit) break;
            chars++;
        }
        bytes++;
    }
    return bytes;
}
bool pg_verifymbstr(const char *, int, bool) { return true; }
int pg_strcasecmp(const char *s1, const char *s2)
{
    while (*s1 && *s2) {
        unsigned char a = (unsigned char) *s1++, b = (unsigned char) *s2++;
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return (int) a - (int) b;
    }
    return (int) (unsigned char) *s1 - (int) (unsigned char) *s2;
}
int pg_strncasecmp(const char *s1, const char *s2, size_t n)
{
    while (n && *s1 && *s2) {
        unsigned char a = (unsigned char) *s1++, b = (unsigned char) *s2++;
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return (int) a - (int) b;
        n--;
    }
    if (!n) return 0;
    return (int) (unsigned char) *s1 - (int) (unsigned char) *s2;
}
char *pg_strtolower(char *s) { for (char *p = s; *p; p++) *p = (char) tolower((unsigned char) *p); return s; }
void pg_qsort(void *base, size_t nel, size_t elsize, int (*cmp)(const void *, const void *))
{
    qsort(base, nel, elsize, cmp);
}
void pg_itoa(short i, char *a) { sprintf(a, "%d", (int) i); }
void pg_ltoa(int i, char *a) { sprintf(a, "%d", i); }
uint32 hash_any(const unsigned char *k, int keylen)
{
    uint32 h = 2166136261u;
    for (int i = 0; i < keylen; i++) { h ^= k[i]; h *= 16777619u; }
    return h;
}
static int pgfuzz_popcount64_impl(uint64 x) { return __builtin_popcountll(x); }
static int pgfuzz_popcount32_impl(uint32 x) { return __builtin_popcount(x); }
int (*pg_popcount64)(uint64) = pgfuzz_popcount64_impl;
int (*pg_popcount32)(uint32) = pgfuzz_popcount32_impl;
extern "C" const uint8 pg_rightmost_one_pos[256] = {
    0,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    4,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    5,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    4,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    6,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    4,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    5,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0,
    4,0,1,0,2,0,1,0,3,0,1,0,2,0,1,0
};
int pg_leftmost_one_pos64(uint64 x) { return x ? 63 - __builtin_clzll(x) : 0; }

/* Huawei securec wrappers used by openGauss headers/grammar actions. */
extern "C" int memcpy_s(void *dest, size_t destMax, const void *src, size_t count)
{
    if (!dest || !src || count > destMax) return -1;
    memcpy(dest, src, count);
    return 0;
}
extern "C" int memset_s(void *dest, size_t destMax, int c, size_t count)
{
    if (!dest || count > destMax) return -1;
    memset(dest, c, count);
    return 0;
}
extern "C" int strcpy_s(char *dest, size_t destMax, const char *src)
{
    if (!dest || !src || strlen(src) + 1 > destMax) return -1;
    strcpy(dest, src);
    return 0;
}
extern "C" int strncpy_s(char *dest, size_t destMax, const char *src, size_t count)
{
    if (!dest || !src || count >= destMax) return -1;
    strncpy(dest, src, count);
    dest[count] = '\0';
    return 0;
}
extern "C" int strcat_s(char *dest, size_t destMax, const char *src)
{
    if (!dest || !src || strlen(dest) + strlen(src) + 1 > destMax) return -1;
    strcat(dest, src);
    return 0;
}
extern "C" int sprintf_s(char *buf, size_t bufsz, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, bufsz, fmt, ap);
    va_end(ap);
    return (n < 0 || (size_t) n >= bufsz) ? -1 : 0;
}
extern "C" int snprintf_s(char *buf, size_t bufsz, size_t count, const char *fmt, ...)
{
    va_list ap;
    size_t lim = count < bufsz ? count : bufsz;
    va_start(ap, fmt);
    int n = vsnprintf(buf, lim, fmt, ap);
    va_end(ap);
    return (n < 0 || (size_t) n >= lim) ? -1 : 0;
}

/* Remaining semantic-action helpers: syntax-only mode returns benign values. */
void resetOperatorPlusFlag(void) {}
bool getOperatorPlusFlag(void) { return false; }
bool get_bindByName(void) { return false; }
int CompileWhich(void) { return 0; }
void set_create_plsql_type_start(void) {}
void set_function_style_a(void) {}
void set_function_style_pg(void) {}
bool set_is_create_plsql_type(void) { return false; }
bool enable_plpgsql_gsdependency(void) { return false; }
bool enable_plpgsql_gsdependency_guc(void) { return false; }
bool in_error_recursion_trouble(void) { return false; }
DefElem *defWithOids(bool value) { return makeDefElem(pstrdup("with_oids"), (Node *) makeInteger(value ? 1 : 0)); }
int GetCharsetConnection(void) { return PG_UTF8; }
char *GetLineNumber(const char *, int) { return NULL; }
int GetProcedureLineNumberInPackage(const char *, int) { return 0; }
bool IsPackageFunction(List *) { return false; }
bool IsPackageSchemaOid(Oid) { return false; }
bool checkCompArgs(const char *) { return true; }
bool CheckExecDirectPrivilege(const char *) { return true; }
bool check_func_can_cache_result(CreateFunctionStmt *, bool) { return false; }
void freeSecurityFuncSpace(const char *, ...) {}
void InsertErrorMessage(const char *, int, bool, int) {}
void InstanceTypeNameDependExtend(TypeDependExtend **) {}
void CopyCursorInfoData(Cursor_Data *, Cursor_Data *) {}
void DeconstructQualifiedName(List const *, char **a, char **b, char **c, char **d)
{
    if (a) *a = NULL;
    if (b) *b = NULL;
    if (c) *c = NULL;
    if (d) *d = NULL;
}
void ReleaseSysCache(HeapTuple) {}
void ReleaseSysCacheList(struct catclist *cl) { (void) cl; }
Oid SchemaNameGetSchemaOid(const char *, bool) { return InvalidOid; }
Oid get_am_oid(const char *, bool) { return InvalidOid; }
Oid get_func_oid(const char *, Oid, Expr *, bool) { return InvalidOid; }
int get_func_arg_info(HeapTuple, Oid **p_argtypes, char ***p_argnames, char **p_argmodes)
{
    if (p_argtypes) *p_argtypes = NULL;
    if (p_argnames) *p_argnames = NULL;
    if (p_argmodes) *p_argmodes = NULL;
    return 0;
}
Oid LookupTypeName(ParseState *, const TypeName *, int *, bool, TypeDependExtend *) { return InvalidOid; }
Oid typeTypeId(HeapTuple) { return InvalidOid; }
HeapTuple SearchSysCache(int, Datum, Datum, Datum, Datum, int) { return NULL; }
struct catclist *SearchSysCacheList(int, int, Datum, Datum, Datum, Datum) { return NULL; }
Datum SysCacheGetAttr(int, HeapTuple, AttrNumber, bool *isNull)
{
    if (isNull) *isNull = true;
    return (Datum) 0;
}
char *format_type_be(Oid) { return pstrdup("text"); }
void relation_close(Relation, int) {}
Relation HeapOpenrvExtended(RangeVar const *, LOCKMODE, bool, bool, StringInfo) { return NULL; }
void create_hintstate(const char *) {}
FuncCandidateList FuncnameGetCandidates(List *, int, List *, bool, bool, bool, bool, char)
{
    return NULL;
}
Datum bit_in(FunctionCallInfo) { return (Datum) 0; }
int32 bittoint4(FunctionCallInfo) { return 0; }
Datum DirectFunctionCall1Coll(PGFunction, Oid, Datum, bool) { return (Datum) 0; }
Datum DirectFunctionCall3Coll(PGFunction, Oid, Datum, Datum, Datum, bool) { return (Datum) 0; }

MemoryContext const MemoryContextGroup::GetMemCxtGroup(MemoryGroupType)
{
    return &pgfuzz_fake_context;
}
DllistWithLock::DllistWithLock() {}
DllistWithLock::~DllistWithLock() {}
GlobalSysDBCache::GlobalSysDBCache() {}
GlobalDBStatManager::GlobalDBStatManager() {}

/* ------------------------------------------------------------------------- */
/* Validation API                                                            */
/* ------------------------------------------------------------------------- */
static void pgfuzz_decode_sqlstate(int code, char out[6])
{
    int i;
    for (i = 0; i < 5; i++)
        out[i] = (char) (((code >> (6 * i)) & 0x3F) + '0');
    out[5] = '\0';
}

extern "C" PGFUZZ_PARSER_API int
opengauss_parser_parse(const char *sql, PgfuzzParserOutcome *outcome)
{
    if (!outcome)
        return 0;
    memset(outcome, 0, sizeof(*outcome));
    outcome->available = 1;
    if (!sql)
        sql = "";

    pgfuzz_init_memory();
    pgfuzz_error_clear();
    pgfuzz_arena_reset();

    /* Initialize the minimal backend session/thread state needed by grammar
     * actions.  openGauss default compatibility is A (Oracle-compatible). */
    memset(&pgfuzz_session, 0, sizeof(pgfuzz_session));
    memset(&t_thrd, 0, sizeof(t_thrd));
    memset(&g_instance, 0, sizeof(g_instance));
    static PGPROC pgfuzz_fake_proc;
    memset(&pgfuzz_fake_proc, 0, sizeof(pgfuzz_fake_proc));
    pgfuzz_fake_proc.workingVersionNum = 93101;
    t_thrd.proc = &pgfuzz_fake_proc;
    u_sess->attr.attr_sql.sql_compatibility = A_FORMAT;
    IsInitdb = false;

    pgfuzz_parser_active = true;
    if (setjmp(pgfuzz_parser_jmp) != 0) {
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

    List *result = raw_parser(sql, NULL);
    (void) result;
    pgfuzz_parser_active = false;
    outcome->ok = 1;
    pgfuzz_arena_reset();
    return 1;
}