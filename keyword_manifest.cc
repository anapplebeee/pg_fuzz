/// @file
/// @brief Embedded keyword catalogues for PostgreSQL 16.4, IvorySQL 6.0 PG mode
/// and IvorySQL 6.0 Oracle mode.
///
/// The tables mirror the PG_KEYWORD() lines of each dialect's kwlist.h, keeping
/// the source order (ASCII by keyword name) so keyword_manifest_delta() can use
/// a linear merge.  The static_asserts pin the declared totals and per-category
/// counts; regenerate this file if a dialect keyword list changes.
///
/// These catalogues are denominators only.  Keyword occurrences in generated SQL
/// text are never counted as grammar coverage.

#include "keyword_manifest.hh"

#include <cstring>

namespace {

constexpr std::size_t count_category(const keyword_entry *entries,
                                     std::size_t count,
                                     keyword_category category)
{
  std::size_t n = 0;
  for (std::size_t i = 0; i < count; ++i)
    if (entries[i].category == category)
      ++n;
  return n;
}

} // namespace

static constexpr keyword_entry postgresql16_keywords[] = {
  {"abort", KEYWORD_UNRESERVED}, {"absent", KEYWORD_UNRESERVED}, {"absolute", KEYWORD_UNRESERVED}, {"access", KEYWORD_UNRESERVED},
  {"action", KEYWORD_UNRESERVED}, {"add", KEYWORD_UNRESERVED}, {"admin", KEYWORD_UNRESERVED}, {"after", KEYWORD_UNRESERVED},
  {"aggregate", KEYWORD_UNRESERVED}, {"all", KEYWORD_RESERVED}, {"also", KEYWORD_UNRESERVED}, {"alter", KEYWORD_UNRESERVED},
  {"always", KEYWORD_UNRESERVED}, {"analyse", KEYWORD_RESERVED}, {"analyze", KEYWORD_RESERVED}, {"and", KEYWORD_RESERVED},
  {"any", KEYWORD_RESERVED}, {"array", KEYWORD_RESERVED}, {"as", KEYWORD_RESERVED}, {"asc", KEYWORD_RESERVED},
  {"asensitive", KEYWORD_UNRESERVED}, {"assertion", KEYWORD_UNRESERVED}, {"assignment", KEYWORD_UNRESERVED}, {"asymmetric", KEYWORD_RESERVED},
  {"at", KEYWORD_UNRESERVED}, {"atomic", KEYWORD_UNRESERVED}, {"attach", KEYWORD_UNRESERVED}, {"attribute", KEYWORD_UNRESERVED},
  {"authorization", KEYWORD_TYPE_FUNC_NAME}, {"backward", KEYWORD_UNRESERVED}, {"before", KEYWORD_UNRESERVED}, {"begin", KEYWORD_UNRESERVED},
  {"between", KEYWORD_COL_NAME}, {"bigint", KEYWORD_COL_NAME}, {"binary", KEYWORD_TYPE_FUNC_NAME}, {"bit", KEYWORD_COL_NAME},
  {"boolean", KEYWORD_COL_NAME}, {"both", KEYWORD_RESERVED}, {"breadth", KEYWORD_UNRESERVED}, {"by", KEYWORD_UNRESERVED},
  {"cache", KEYWORD_UNRESERVED}, {"call", KEYWORD_UNRESERVED}, {"called", KEYWORD_UNRESERVED}, {"cascade", KEYWORD_UNRESERVED},
  {"cascaded", KEYWORD_UNRESERVED}, {"case", KEYWORD_RESERVED}, {"cast", KEYWORD_RESERVED}, {"catalog", KEYWORD_UNRESERVED},
  {"chain", KEYWORD_UNRESERVED}, {"char", KEYWORD_COL_NAME}, {"character", KEYWORD_COL_NAME}, {"characteristics", KEYWORD_UNRESERVED},
  {"check", KEYWORD_RESERVED}, {"checkpoint", KEYWORD_UNRESERVED}, {"class", KEYWORD_UNRESERVED}, {"close", KEYWORD_UNRESERVED},
  {"cluster", KEYWORD_UNRESERVED}, {"coalesce", KEYWORD_COL_NAME}, {"collate", KEYWORD_RESERVED}, {"collation", KEYWORD_TYPE_FUNC_NAME},
  {"column", KEYWORD_RESERVED}, {"columns", KEYWORD_UNRESERVED}, {"comment", KEYWORD_UNRESERVED}, {"comments", KEYWORD_UNRESERVED},
  {"commit", KEYWORD_UNRESERVED}, {"committed", KEYWORD_UNRESERVED}, {"compression", KEYWORD_UNRESERVED}, {"concurrently", KEYWORD_TYPE_FUNC_NAME},
  {"configuration", KEYWORD_UNRESERVED}, {"conflict", KEYWORD_UNRESERVED}, {"connection", KEYWORD_UNRESERVED}, {"constraint", KEYWORD_RESERVED},
  {"constraints", KEYWORD_UNRESERVED}, {"content", KEYWORD_UNRESERVED}, {"continue", KEYWORD_UNRESERVED}, {"conversion", KEYWORD_UNRESERVED},
  {"copy", KEYWORD_UNRESERVED}, {"cost", KEYWORD_UNRESERVED}, {"create", KEYWORD_RESERVED}, {"cross", KEYWORD_TYPE_FUNC_NAME},
  {"csv", KEYWORD_UNRESERVED}, {"cube", KEYWORD_UNRESERVED}, {"current", KEYWORD_UNRESERVED}, {"current_catalog", KEYWORD_RESERVED},
  {"current_date", KEYWORD_RESERVED}, {"current_role", KEYWORD_RESERVED}, {"current_schema", KEYWORD_TYPE_FUNC_NAME}, {"current_time", KEYWORD_RESERVED},
  {"current_timestamp", KEYWORD_RESERVED}, {"current_user", KEYWORD_RESERVED}, {"cursor", KEYWORD_UNRESERVED}, {"cycle", KEYWORD_UNRESERVED},
  {"data", KEYWORD_UNRESERVED}, {"database", KEYWORD_UNRESERVED}, {"day", KEYWORD_UNRESERVED}, {"deallocate", KEYWORD_UNRESERVED},
  {"dec", KEYWORD_COL_NAME}, {"decimal", KEYWORD_COL_NAME}, {"declare", KEYWORD_UNRESERVED}, {"default", KEYWORD_RESERVED},
  {"defaults", KEYWORD_UNRESERVED}, {"deferrable", KEYWORD_RESERVED}, {"deferred", KEYWORD_UNRESERVED}, {"definer", KEYWORD_UNRESERVED},
  {"delete", KEYWORD_UNRESERVED}, {"delimiter", KEYWORD_UNRESERVED}, {"delimiters", KEYWORD_UNRESERVED}, {"depends", KEYWORD_UNRESERVED},
  {"depth", KEYWORD_UNRESERVED}, {"desc", KEYWORD_RESERVED}, {"detach", KEYWORD_UNRESERVED}, {"dictionary", KEYWORD_UNRESERVED},
  {"disable", KEYWORD_UNRESERVED}, {"discard", KEYWORD_UNRESERVED}, {"distinct", KEYWORD_RESERVED}, {"do", KEYWORD_RESERVED},
  {"document", KEYWORD_UNRESERVED}, {"domain", KEYWORD_UNRESERVED}, {"double", KEYWORD_UNRESERVED}, {"drop", KEYWORD_UNRESERVED},
  {"each", KEYWORD_UNRESERVED}, {"else", KEYWORD_RESERVED}, {"enable", KEYWORD_UNRESERVED}, {"encoding", KEYWORD_UNRESERVED},
  {"encrypted", KEYWORD_UNRESERVED}, {"end", KEYWORD_RESERVED}, {"enum", KEYWORD_UNRESERVED}, {"escape", KEYWORD_UNRESERVED},
  {"event", KEYWORD_UNRESERVED}, {"except", KEYWORD_RESERVED}, {"exclude", KEYWORD_UNRESERVED}, {"excluding", KEYWORD_UNRESERVED},
  {"exclusive", KEYWORD_UNRESERVED}, {"execute", KEYWORD_UNRESERVED}, {"exists", KEYWORD_COL_NAME}, {"explain", KEYWORD_UNRESERVED},
  {"expression", KEYWORD_UNRESERVED}, {"extension", KEYWORD_UNRESERVED}, {"external", KEYWORD_UNRESERVED}, {"extract", KEYWORD_COL_NAME},
  {"false", KEYWORD_RESERVED}, {"family", KEYWORD_UNRESERVED}, {"fetch", KEYWORD_RESERVED}, {"filter", KEYWORD_UNRESERVED},
  {"finalize", KEYWORD_UNRESERVED}, {"first", KEYWORD_UNRESERVED}, {"float", KEYWORD_COL_NAME}, {"following", KEYWORD_UNRESERVED},
  {"for", KEYWORD_RESERVED}, {"force", KEYWORD_UNRESERVED}, {"foreign", KEYWORD_RESERVED}, {"format", KEYWORD_UNRESERVED},
  {"forward", KEYWORD_UNRESERVED}, {"freeze", KEYWORD_TYPE_FUNC_NAME}, {"from", KEYWORD_RESERVED}, {"full", KEYWORD_TYPE_FUNC_NAME},
  {"function", KEYWORD_UNRESERVED}, {"functions", KEYWORD_UNRESERVED}, {"generated", KEYWORD_UNRESERVED}, {"global", KEYWORD_UNRESERVED},
  {"grant", KEYWORD_RESERVED}, {"granted", KEYWORD_UNRESERVED}, {"greatest", KEYWORD_COL_NAME}, {"group", KEYWORD_RESERVED},
  {"grouping", KEYWORD_COL_NAME}, {"groups", KEYWORD_UNRESERVED}, {"handler", KEYWORD_UNRESERVED}, {"having", KEYWORD_RESERVED},
  {"header", KEYWORD_UNRESERVED}, {"hold", KEYWORD_UNRESERVED}, {"hour", KEYWORD_UNRESERVED}, {"identity", KEYWORD_UNRESERVED},
  {"if", KEYWORD_UNRESERVED}, {"ilike", KEYWORD_TYPE_FUNC_NAME}, {"immediate", KEYWORD_UNRESERVED}, {"immutable", KEYWORD_UNRESERVED},
  {"implicit", KEYWORD_UNRESERVED}, {"import", KEYWORD_UNRESERVED}, {"in", KEYWORD_RESERVED}, {"include", KEYWORD_UNRESERVED},
  {"including", KEYWORD_UNRESERVED}, {"increment", KEYWORD_UNRESERVED}, {"indent", KEYWORD_UNRESERVED}, {"index", KEYWORD_UNRESERVED},
  {"indexes", KEYWORD_UNRESERVED}, {"inherit", KEYWORD_UNRESERVED}, {"inherits", KEYWORD_UNRESERVED}, {"initially", KEYWORD_RESERVED},
  {"inline", KEYWORD_UNRESERVED}, {"inner", KEYWORD_TYPE_FUNC_NAME}, {"inout", KEYWORD_COL_NAME}, {"input", KEYWORD_UNRESERVED},
  {"insensitive", KEYWORD_UNRESERVED}, {"insert", KEYWORD_UNRESERVED}, {"instead", KEYWORD_UNRESERVED}, {"int", KEYWORD_COL_NAME},
  {"integer", KEYWORD_COL_NAME}, {"intersect", KEYWORD_RESERVED}, {"interval", KEYWORD_COL_NAME}, {"into", KEYWORD_RESERVED},
  {"invoker", KEYWORD_UNRESERVED}, {"is", KEYWORD_TYPE_FUNC_NAME}, {"isnull", KEYWORD_TYPE_FUNC_NAME}, {"isolation", KEYWORD_UNRESERVED},
  {"join", KEYWORD_TYPE_FUNC_NAME}, {"json", KEYWORD_UNRESERVED}, {"json_array", KEYWORD_COL_NAME}, {"json_arrayagg", KEYWORD_COL_NAME},
  {"json_object", KEYWORD_COL_NAME}, {"json_objectagg", KEYWORD_COL_NAME}, {"key", KEYWORD_UNRESERVED}, {"keys", KEYWORD_UNRESERVED},
  {"label", KEYWORD_UNRESERVED}, {"language", KEYWORD_UNRESERVED}, {"large", KEYWORD_UNRESERVED}, {"last", KEYWORD_UNRESERVED},
  {"lateral", KEYWORD_RESERVED}, {"leading", KEYWORD_RESERVED}, {"leakproof", KEYWORD_UNRESERVED}, {"least", KEYWORD_COL_NAME},
  {"left", KEYWORD_TYPE_FUNC_NAME}, {"level", KEYWORD_UNRESERVED}, {"like", KEYWORD_TYPE_FUNC_NAME}, {"limit", KEYWORD_RESERVED},
  {"listen", KEYWORD_UNRESERVED}, {"load", KEYWORD_UNRESERVED}, {"local", KEYWORD_UNRESERVED}, {"localtime", KEYWORD_RESERVED},
  {"localtimestamp", KEYWORD_RESERVED}, {"location", KEYWORD_UNRESERVED}, {"lock", KEYWORD_UNRESERVED}, {"locked", KEYWORD_UNRESERVED},
  {"logged", KEYWORD_UNRESERVED}, {"mapping", KEYWORD_UNRESERVED}, {"match", KEYWORD_UNRESERVED}, {"matched", KEYWORD_UNRESERVED},
  {"materialized", KEYWORD_UNRESERVED}, {"maxvalue", KEYWORD_UNRESERVED}, {"merge", KEYWORD_UNRESERVED}, {"method", KEYWORD_UNRESERVED},
  {"minute", KEYWORD_UNRESERVED}, {"minvalue", KEYWORD_UNRESERVED}, {"mode", KEYWORD_UNRESERVED}, {"month", KEYWORD_UNRESERVED},
  {"move", KEYWORD_UNRESERVED}, {"name", KEYWORD_UNRESERVED}, {"names", KEYWORD_UNRESERVED}, {"national", KEYWORD_COL_NAME},
  {"natural", KEYWORD_TYPE_FUNC_NAME}, {"nchar", KEYWORD_COL_NAME}, {"new", KEYWORD_UNRESERVED}, {"next", KEYWORD_UNRESERVED},
  {"nfc", KEYWORD_UNRESERVED}, {"nfd", KEYWORD_UNRESERVED}, {"nfkc", KEYWORD_UNRESERVED}, {"nfkd", KEYWORD_UNRESERVED},
  {"no", KEYWORD_UNRESERVED}, {"none", KEYWORD_COL_NAME}, {"normalize", KEYWORD_COL_NAME}, {"normalized", KEYWORD_UNRESERVED},
  {"not", KEYWORD_RESERVED}, {"nothing", KEYWORD_UNRESERVED}, {"notify", KEYWORD_UNRESERVED}, {"notnull", KEYWORD_TYPE_FUNC_NAME},
  {"nowait", KEYWORD_UNRESERVED}, {"null", KEYWORD_RESERVED}, {"nullif", KEYWORD_COL_NAME}, {"nulls", KEYWORD_UNRESERVED},
  {"numeric", KEYWORD_COL_NAME}, {"object", KEYWORD_UNRESERVED}, {"of", KEYWORD_UNRESERVED}, {"off", KEYWORD_UNRESERVED},
  {"offset", KEYWORD_RESERVED}, {"oids", KEYWORD_UNRESERVED}, {"old", KEYWORD_UNRESERVED}, {"on", KEYWORD_RESERVED},
  {"only", KEYWORD_RESERVED}, {"operator", KEYWORD_UNRESERVED}, {"option", KEYWORD_UNRESERVED}, {"options", KEYWORD_UNRESERVED},
  {"or", KEYWORD_RESERVED}, {"order", KEYWORD_RESERVED}, {"ordinality", KEYWORD_UNRESERVED}, {"others", KEYWORD_UNRESERVED},
  {"out", KEYWORD_COL_NAME}, {"outer", KEYWORD_TYPE_FUNC_NAME}, {"over", KEYWORD_UNRESERVED}, {"overlaps", KEYWORD_TYPE_FUNC_NAME},
  {"overlay", KEYWORD_COL_NAME}, {"overriding", KEYWORD_UNRESERVED}, {"owned", KEYWORD_UNRESERVED}, {"owner", KEYWORD_UNRESERVED},
  {"parallel", KEYWORD_UNRESERVED}, {"parameter", KEYWORD_UNRESERVED}, {"parser", KEYWORD_UNRESERVED}, {"partial", KEYWORD_UNRESERVED},
  {"partition", KEYWORD_UNRESERVED}, {"passing", KEYWORD_UNRESERVED}, {"password", KEYWORD_UNRESERVED}, {"placing", KEYWORD_RESERVED},
  {"plans", KEYWORD_UNRESERVED}, {"policy", KEYWORD_UNRESERVED}, {"position", KEYWORD_COL_NAME}, {"preceding", KEYWORD_UNRESERVED},
  {"precision", KEYWORD_COL_NAME}, {"prepare", KEYWORD_UNRESERVED}, {"prepared", KEYWORD_UNRESERVED}, {"preserve", KEYWORD_UNRESERVED},
  {"primary", KEYWORD_RESERVED}, {"prior", KEYWORD_UNRESERVED}, {"privileges", KEYWORD_UNRESERVED}, {"procedural", KEYWORD_UNRESERVED},
  {"procedure", KEYWORD_UNRESERVED}, {"procedures", KEYWORD_UNRESERVED}, {"program", KEYWORD_UNRESERVED}, {"publication", KEYWORD_UNRESERVED},
  {"quote", KEYWORD_UNRESERVED}, {"range", KEYWORD_UNRESERVED}, {"read", KEYWORD_UNRESERVED}, {"real", KEYWORD_COL_NAME},
  {"reassign", KEYWORD_UNRESERVED}, {"recheck", KEYWORD_UNRESERVED}, {"recursive", KEYWORD_UNRESERVED}, {"ref", KEYWORD_UNRESERVED},
  {"references", KEYWORD_RESERVED}, {"referencing", KEYWORD_UNRESERVED}, {"refresh", KEYWORD_UNRESERVED}, {"reindex", KEYWORD_UNRESERVED},
  {"relative", KEYWORD_UNRESERVED}, {"release", KEYWORD_UNRESERVED}, {"rename", KEYWORD_UNRESERVED}, {"repeatable", KEYWORD_UNRESERVED},
  {"replace", KEYWORD_UNRESERVED}, {"replica", KEYWORD_UNRESERVED}, {"reset", KEYWORD_UNRESERVED}, {"restart", KEYWORD_UNRESERVED},
  {"restrict", KEYWORD_UNRESERVED}, {"return", KEYWORD_UNRESERVED}, {"returning", KEYWORD_RESERVED}, {"returns", KEYWORD_UNRESERVED},
  {"revoke", KEYWORD_UNRESERVED}, {"right", KEYWORD_TYPE_FUNC_NAME}, {"role", KEYWORD_UNRESERVED}, {"rollback", KEYWORD_UNRESERVED},
  {"rollup", KEYWORD_UNRESERVED}, {"routine", KEYWORD_UNRESERVED}, {"routines", KEYWORD_UNRESERVED}, {"row", KEYWORD_COL_NAME},
  {"rows", KEYWORD_UNRESERVED}, {"rule", KEYWORD_UNRESERVED}, {"savepoint", KEYWORD_UNRESERVED}, {"scalar", KEYWORD_UNRESERVED},
  {"schema", KEYWORD_UNRESERVED}, {"schemas", KEYWORD_UNRESERVED}, {"scroll", KEYWORD_UNRESERVED}, {"search", KEYWORD_UNRESERVED},
  {"second", KEYWORD_UNRESERVED}, {"security", KEYWORD_UNRESERVED}, {"select", KEYWORD_RESERVED}, {"sequence", KEYWORD_UNRESERVED},
  {"sequences", KEYWORD_UNRESERVED}, {"serializable", KEYWORD_UNRESERVED}, {"server", KEYWORD_UNRESERVED}, {"session", KEYWORD_UNRESERVED},
  {"session_user", KEYWORD_RESERVED}, {"set", KEYWORD_UNRESERVED}, {"setof", KEYWORD_COL_NAME}, {"sets", KEYWORD_UNRESERVED},
  {"share", KEYWORD_UNRESERVED}, {"show", KEYWORD_UNRESERVED}, {"similar", KEYWORD_TYPE_FUNC_NAME}, {"simple", KEYWORD_UNRESERVED},
  {"skip", KEYWORD_UNRESERVED}, {"smallint", KEYWORD_COL_NAME}, {"snapshot", KEYWORD_UNRESERVED}, {"some", KEYWORD_RESERVED},
  {"sql", KEYWORD_UNRESERVED}, {"stable", KEYWORD_UNRESERVED}, {"standalone", KEYWORD_UNRESERVED}, {"start", KEYWORD_UNRESERVED},
  {"statement", KEYWORD_UNRESERVED}, {"statistics", KEYWORD_UNRESERVED}, {"stdin", KEYWORD_UNRESERVED}, {"stdout", KEYWORD_UNRESERVED},
  {"storage", KEYWORD_UNRESERVED}, {"stored", KEYWORD_UNRESERVED}, {"strict", KEYWORD_UNRESERVED}, {"strip", KEYWORD_UNRESERVED},
  {"subscription", KEYWORD_UNRESERVED}, {"substring", KEYWORD_COL_NAME}, {"support", KEYWORD_UNRESERVED}, {"symmetric", KEYWORD_RESERVED},
  {"sysid", KEYWORD_UNRESERVED}, {"system", KEYWORD_UNRESERVED}, {"system_user", KEYWORD_RESERVED}, {"table", KEYWORD_RESERVED},
  {"tables", KEYWORD_UNRESERVED}, {"tablesample", KEYWORD_TYPE_FUNC_NAME}, {"tablespace", KEYWORD_UNRESERVED}, {"temp", KEYWORD_UNRESERVED},
  {"template", KEYWORD_UNRESERVED}, {"temporary", KEYWORD_UNRESERVED}, {"text", KEYWORD_UNRESERVED}, {"then", KEYWORD_RESERVED},
  {"ties", KEYWORD_UNRESERVED}, {"time", KEYWORD_COL_NAME}, {"timestamp", KEYWORD_COL_NAME}, {"to", KEYWORD_RESERVED},
  {"trailing", KEYWORD_RESERVED}, {"transaction", KEYWORD_UNRESERVED}, {"transform", KEYWORD_UNRESERVED}, {"treat", KEYWORD_COL_NAME},
  {"trigger", KEYWORD_UNRESERVED}, {"trim", KEYWORD_COL_NAME}, {"true", KEYWORD_RESERVED}, {"truncate", KEYWORD_UNRESERVED},
  {"trusted", KEYWORD_UNRESERVED}, {"type", KEYWORD_UNRESERVED}, {"types", KEYWORD_UNRESERVED}, {"uescape", KEYWORD_UNRESERVED},
  {"unbounded", KEYWORD_UNRESERVED}, {"uncommitted", KEYWORD_UNRESERVED}, {"unencrypted", KEYWORD_UNRESERVED}, {"union", KEYWORD_RESERVED},
  {"unique", KEYWORD_RESERVED}, {"unknown", KEYWORD_UNRESERVED}, {"unlisten", KEYWORD_UNRESERVED}, {"unlogged", KEYWORD_UNRESERVED},
  {"until", KEYWORD_UNRESERVED}, {"update", KEYWORD_UNRESERVED}, {"user", KEYWORD_RESERVED}, {"using", KEYWORD_RESERVED},
  {"vacuum", KEYWORD_UNRESERVED}, {"valid", KEYWORD_UNRESERVED}, {"validate", KEYWORD_UNRESERVED}, {"validator", KEYWORD_UNRESERVED},
  {"value", KEYWORD_UNRESERVED}, {"values", KEYWORD_COL_NAME}, {"varchar", KEYWORD_COL_NAME}, {"variadic", KEYWORD_RESERVED},
  {"varying", KEYWORD_UNRESERVED}, {"verbose", KEYWORD_TYPE_FUNC_NAME}, {"version", KEYWORD_UNRESERVED}, {"view", KEYWORD_UNRESERVED},
  {"views", KEYWORD_UNRESERVED}, {"volatile", KEYWORD_UNRESERVED}, {"when", KEYWORD_RESERVED}, {"where", KEYWORD_RESERVED},
  {"whitespace", KEYWORD_UNRESERVED}, {"window", KEYWORD_RESERVED}, {"with", KEYWORD_RESERVED}, {"within", KEYWORD_UNRESERVED},
  {"without", KEYWORD_UNRESERVED}, {"work", KEYWORD_UNRESERVED}, {"wrapper", KEYWORD_UNRESERVED}, {"write", KEYWORD_UNRESERVED},
  {"xml", KEYWORD_UNRESERVED}, {"xmlattributes", KEYWORD_COL_NAME}, {"xmlconcat", KEYWORD_COL_NAME}, {"xmlelement", KEYWORD_COL_NAME},
  {"xmlexists", KEYWORD_COL_NAME}, {"xmlforest", KEYWORD_COL_NAME}, {"xmlnamespaces", KEYWORD_COL_NAME}, {"xmlparse", KEYWORD_COL_NAME},
  {"xmlpi", KEYWORD_COL_NAME}, {"xmlroot", KEYWORD_COL_NAME}, {"xmlserialize", KEYWORD_COL_NAME}, {"xmltable", KEYWORD_COL_NAME},
  {"year", KEYWORD_UNRESERVED}, {"yes", KEYWORD_UNRESERVED}, {"zone", KEYWORD_UNRESERVED},
};
static_assert(sizeof(postgresql16_keywords) / sizeof(postgresql16_keywords[0]) == 471,
              "postgresql16 keyword count drifted from kwlist.h");
static_assert(count_category(postgresql16_keywords, 471, KEYWORD_UNRESERVED) == 315,
              "postgresql16 UNRESERVED_KEYWORD count drifted from kwlist.h");
static_assert(count_category(postgresql16_keywords, 471, KEYWORD_COL_NAME) == 55,
              "postgresql16 COL_NAME_KEYWORD count drifted from kwlist.h");
static_assert(count_category(postgresql16_keywords, 471, KEYWORD_TYPE_FUNC_NAME) == 23,
              "postgresql16 TYPE_FUNC_NAME_KEYWORD count drifted from kwlist.h");
static_assert(count_category(postgresql16_keywords, 471, KEYWORD_RESERVED) == 78,
              "postgresql16 RESERVED_KEYWORD count drifted from kwlist.h");

static constexpr keyword_entry ivorysql6_pg_keywords[] = {
  {"abort", KEYWORD_UNRESERVED}, {"absent", KEYWORD_UNRESERVED}, {"absolute", KEYWORD_UNRESERVED}, {"access", KEYWORD_UNRESERVED},
  {"action", KEYWORD_UNRESERVED}, {"add", KEYWORD_UNRESERVED}, {"admin", KEYWORD_UNRESERVED}, {"after", KEYWORD_UNRESERVED},
  {"aggregate", KEYWORD_UNRESERVED}, {"all", KEYWORD_RESERVED}, {"also", KEYWORD_UNRESERVED}, {"alter", KEYWORD_UNRESERVED},
  {"always", KEYWORD_UNRESERVED}, {"analyse", KEYWORD_RESERVED}, {"analyze", KEYWORD_RESERVED}, {"and", KEYWORD_RESERVED},
  {"any", KEYWORD_RESERVED}, {"array", KEYWORD_RESERVED}, {"as", KEYWORD_RESERVED}, {"asc", KEYWORD_RESERVED},
  {"asensitive", KEYWORD_UNRESERVED}, {"assertion", KEYWORD_UNRESERVED}, {"assignment", KEYWORD_UNRESERVED}, {"asymmetric", KEYWORD_RESERVED},
  {"at", KEYWORD_UNRESERVED}, {"atomic", KEYWORD_UNRESERVED}, {"attach", KEYWORD_UNRESERVED}, {"attribute", KEYWORD_UNRESERVED},
  {"authorization", KEYWORD_TYPE_FUNC_NAME}, {"backward", KEYWORD_UNRESERVED}, {"before", KEYWORD_UNRESERVED}, {"begin", KEYWORD_UNRESERVED},
  {"between", KEYWORD_COL_NAME}, {"bigint", KEYWORD_COL_NAME}, {"binary", KEYWORD_TYPE_FUNC_NAME}, {"bit", KEYWORD_COL_NAME},
  {"boolean", KEYWORD_COL_NAME}, {"both", KEYWORD_RESERVED}, {"breadth", KEYWORD_UNRESERVED}, {"by", KEYWORD_UNRESERVED},
  {"cache", KEYWORD_UNRESERVED}, {"call", KEYWORD_UNRESERVED}, {"called", KEYWORD_UNRESERVED}, {"cascade", KEYWORD_UNRESERVED},
  {"cascaded", KEYWORD_UNRESERVED}, {"case", KEYWORD_RESERVED}, {"cast", KEYWORD_RESERVED}, {"catalog", KEYWORD_UNRESERVED},
  {"chain", KEYWORD_UNRESERVED}, {"char", KEYWORD_COL_NAME}, {"character", KEYWORD_COL_NAME}, {"characteristics", KEYWORD_UNRESERVED},
  {"check", KEYWORD_RESERVED}, {"checkpoint", KEYWORD_UNRESERVED}, {"class", KEYWORD_UNRESERVED}, {"close", KEYWORD_UNRESERVED},
  {"cluster", KEYWORD_UNRESERVED}, {"coalesce", KEYWORD_COL_NAME}, {"collate", KEYWORD_RESERVED}, {"collation", KEYWORD_TYPE_FUNC_NAME},
  {"column", KEYWORD_RESERVED}, {"columns", KEYWORD_UNRESERVED}, {"comment", KEYWORD_UNRESERVED}, {"comments", KEYWORD_UNRESERVED},
  {"commit", KEYWORD_UNRESERVED}, {"committed", KEYWORD_UNRESERVED}, {"compression", KEYWORD_UNRESERVED}, {"concurrently", KEYWORD_TYPE_FUNC_NAME},
  {"conditional", KEYWORD_UNRESERVED}, {"configuration", KEYWORD_UNRESERVED}, {"conflict", KEYWORD_UNRESERVED}, {"connection", KEYWORD_UNRESERVED},
  {"constraint", KEYWORD_RESERVED}, {"constraints", KEYWORD_UNRESERVED}, {"content", KEYWORD_UNRESERVED}, {"continue", KEYWORD_UNRESERVED},
  {"conversion", KEYWORD_UNRESERVED}, {"copy", KEYWORD_UNRESERVED}, {"cost", KEYWORD_UNRESERVED}, {"create", KEYWORD_RESERVED},
  {"cross", KEYWORD_TYPE_FUNC_NAME}, {"csv", KEYWORD_UNRESERVED}, {"cube", KEYWORD_UNRESERVED}, {"current", KEYWORD_UNRESERVED},
  {"current_catalog", KEYWORD_RESERVED}, {"current_date", KEYWORD_RESERVED}, {"current_role", KEYWORD_RESERVED}, {"current_schema", KEYWORD_TYPE_FUNC_NAME},
  {"current_time", KEYWORD_RESERVED}, {"current_timestamp", KEYWORD_RESERVED}, {"current_user", KEYWORD_RESERVED}, {"cursor", KEYWORD_UNRESERVED},
  {"cycle", KEYWORD_UNRESERVED}, {"data", KEYWORD_UNRESERVED}, {"database", KEYWORD_UNRESERVED}, {"day", KEYWORD_UNRESERVED},
  {"deallocate", KEYWORD_UNRESERVED}, {"dec", KEYWORD_COL_NAME}, {"decimal", KEYWORD_COL_NAME}, {"declare", KEYWORD_UNRESERVED},
  {"default", KEYWORD_RESERVED}, {"defaults", KEYWORD_UNRESERVED}, {"deferrable", KEYWORD_RESERVED}, {"deferred", KEYWORD_UNRESERVED},
  {"definer", KEYWORD_UNRESERVED}, {"delete", KEYWORD_UNRESERVED}, {"delimiter", KEYWORD_UNRESERVED}, {"delimiters", KEYWORD_UNRESERVED},
  {"depends", KEYWORD_UNRESERVED}, {"depth", KEYWORD_UNRESERVED}, {"desc", KEYWORD_RESERVED}, {"destination", KEYWORD_UNRESERVED},
  {"detach", KEYWORD_UNRESERVED}, {"dictionary", KEYWORD_UNRESERVED}, {"disable", KEYWORD_UNRESERVED}, {"discard", KEYWORD_UNRESERVED},
  {"distinct", KEYWORD_RESERVED}, {"do", KEYWORD_RESERVED}, {"document", KEYWORD_UNRESERVED}, {"domain", KEYWORD_UNRESERVED},
  {"double", KEYWORD_UNRESERVED}, {"drop", KEYWORD_UNRESERVED}, {"each", KEYWORD_UNRESERVED}, {"edge", KEYWORD_UNRESERVED},
  {"else", KEYWORD_RESERVED}, {"empty", KEYWORD_UNRESERVED}, {"enable", KEYWORD_UNRESERVED}, {"encoding", KEYWORD_UNRESERVED},
  {"encrypted", KEYWORD_UNRESERVED}, {"end", KEYWORD_RESERVED}, {"enforced", KEYWORD_UNRESERVED}, {"enum", KEYWORD_UNRESERVED},
  {"error", KEYWORD_UNRESERVED}, {"escape", KEYWORD_UNRESERVED}, {"event", KEYWORD_UNRESERVED}, {"except", KEYWORD_RESERVED},
  {"exclude", KEYWORD_UNRESERVED}, {"excluding", KEYWORD_UNRESERVED}, {"exclusive", KEYWORD_UNRESERVED}, {"execute", KEYWORD_UNRESERVED},
  {"exists", KEYWORD_COL_NAME}, {"explain", KEYWORD_UNRESERVED}, {"expression", KEYWORD_UNRESERVED}, {"extension", KEYWORD_UNRESERVED},
  {"external", KEYWORD_UNRESERVED}, {"extract", KEYWORD_COL_NAME}, {"false", KEYWORD_RESERVED}, {"family", KEYWORD_UNRESERVED},
  {"fetch", KEYWORD_RESERVED}, {"filter", KEYWORD_UNRESERVED}, {"finalize", KEYWORD_UNRESERVED}, {"first", KEYWORD_UNRESERVED},
  {"float", KEYWORD_COL_NAME}, {"following", KEYWORD_UNRESERVED}, {"for", KEYWORD_RESERVED}, {"force", KEYWORD_UNRESERVED},
  {"foreign", KEYWORD_RESERVED}, {"format", KEYWORD_UNRESERVED}, {"forward", KEYWORD_UNRESERVED}, {"freeze", KEYWORD_TYPE_FUNC_NAME},
  {"from", KEYWORD_RESERVED}, {"full", KEYWORD_TYPE_FUNC_NAME}, {"function", KEYWORD_UNRESERVED}, {"functions", KEYWORD_UNRESERVED},
  {"generated", KEYWORD_UNRESERVED}, {"global", KEYWORD_UNRESERVED}, {"grant", KEYWORD_RESERVED}, {"granted", KEYWORD_UNRESERVED},
  {"graph", KEYWORD_UNRESERVED}, {"graph_table", KEYWORD_COL_NAME}, {"greatest", KEYWORD_COL_NAME}, {"group", KEYWORD_RESERVED},
  {"grouping", KEYWORD_COL_NAME}, {"groups", KEYWORD_UNRESERVED}, {"handler", KEYWORD_UNRESERVED}, {"having", KEYWORD_RESERVED},
  {"header", KEYWORD_UNRESERVED}, {"hold", KEYWORD_UNRESERVED}, {"hour", KEYWORD_UNRESERVED}, {"identity", KEYWORD_UNRESERVED},
  {"if", KEYWORD_UNRESERVED}, {"ignore", KEYWORD_UNRESERVED}, {"ilike", KEYWORD_TYPE_FUNC_NAME}, {"immediate", KEYWORD_UNRESERVED},
  {"immutable", KEYWORD_UNRESERVED}, {"implicit", KEYWORD_UNRESERVED}, {"import", KEYWORD_UNRESERVED}, {"in", KEYWORD_RESERVED},
  {"include", KEYWORD_UNRESERVED}, {"including", KEYWORD_UNRESERVED}, {"increment", KEYWORD_UNRESERVED}, {"indent", KEYWORD_UNRESERVED},
  {"index", KEYWORD_UNRESERVED}, {"indexes", KEYWORD_UNRESERVED}, {"inherit", KEYWORD_UNRESERVED}, {"inherits", KEYWORD_UNRESERVED},
  {"initially", KEYWORD_RESERVED}, {"inline", KEYWORD_UNRESERVED}, {"inner", KEYWORD_TYPE_FUNC_NAME}, {"inout", KEYWORD_COL_NAME},
  {"input", KEYWORD_UNRESERVED}, {"insensitive", KEYWORD_UNRESERVED}, {"insert", KEYWORD_UNRESERVED}, {"instead", KEYWORD_UNRESERVED},
  {"int", KEYWORD_COL_NAME}, {"integer", KEYWORD_COL_NAME}, {"intersect", KEYWORD_RESERVED}, {"interval", KEYWORD_COL_NAME},
  {"into", KEYWORD_RESERVED}, {"invoker", KEYWORD_UNRESERVED}, {"is", KEYWORD_TYPE_FUNC_NAME}, {"isnull", KEYWORD_TYPE_FUNC_NAME},
  {"isolation", KEYWORD_UNRESERVED}, {"join", KEYWORD_TYPE_FUNC_NAME}, {"json", KEYWORD_COL_NAME}, {"json_array", KEYWORD_COL_NAME},
  {"json_arrayagg", KEYWORD_COL_NAME}, {"json_exists", KEYWORD_COL_NAME}, {"json_object", KEYWORD_COL_NAME}, {"json_objectagg", KEYWORD_COL_NAME},
  {"json_query", KEYWORD_COL_NAME}, {"json_scalar", KEYWORD_COL_NAME}, {"json_serialize", KEYWORD_COL_NAME}, {"json_table", KEYWORD_COL_NAME},
  {"json_value", KEYWORD_COL_NAME}, {"keep", KEYWORD_UNRESERVED}, {"key", KEYWORD_UNRESERVED}, {"keys", KEYWORD_UNRESERVED},
  {"label", KEYWORD_UNRESERVED}, {"language", KEYWORD_UNRESERVED}, {"large", KEYWORD_UNRESERVED}, {"last", KEYWORD_UNRESERVED},
  {"lateral", KEYWORD_RESERVED}, {"leading", KEYWORD_RESERVED}, {"leakproof", KEYWORD_UNRESERVED}, {"least", KEYWORD_COL_NAME},
  {"left", KEYWORD_TYPE_FUNC_NAME}, {"level", KEYWORD_UNRESERVED}, {"like", KEYWORD_TYPE_FUNC_NAME}, {"limit", KEYWORD_RESERVED},
  {"listen", KEYWORD_UNRESERVED}, {"load", KEYWORD_UNRESERVED}, {"local", KEYWORD_UNRESERVED}, {"localtime", KEYWORD_RESERVED},
  {"localtimestamp", KEYWORD_RESERVED}, {"location", KEYWORD_UNRESERVED}, {"lock", KEYWORD_UNRESERVED}, {"locked", KEYWORD_UNRESERVED},
  {"logged", KEYWORD_UNRESERVED}, {"lsn", KEYWORD_UNRESERVED}, {"mapping", KEYWORD_UNRESERVED}, {"match", KEYWORD_UNRESERVED},
  {"matched", KEYWORD_UNRESERVED}, {"materialized", KEYWORD_UNRESERVED}, {"maxvalue", KEYWORD_UNRESERVED}, {"merge", KEYWORD_UNRESERVED},
  {"merge_action", KEYWORD_COL_NAME}, {"method", KEYWORD_UNRESERVED}, {"minute", KEYWORD_UNRESERVED}, {"minvalue", KEYWORD_UNRESERVED},
  {"mode", KEYWORD_UNRESERVED}, {"month", KEYWORD_UNRESERVED}, {"move", KEYWORD_UNRESERVED}, {"name", KEYWORD_UNRESERVED},
  {"names", KEYWORD_UNRESERVED}, {"national", KEYWORD_COL_NAME}, {"natural", KEYWORD_TYPE_FUNC_NAME}, {"nchar", KEYWORD_COL_NAME},
  {"nested", KEYWORD_UNRESERVED}, {"new", KEYWORD_UNRESERVED}, {"next", KEYWORD_UNRESERVED}, {"nfc", KEYWORD_UNRESERVED},
  {"nfd", KEYWORD_UNRESERVED}, {"nfkc", KEYWORD_UNRESERVED}, {"nfkd", KEYWORD_UNRESERVED}, {"no", KEYWORD_UNRESERVED},
  {"node", KEYWORD_UNRESERVED}, {"none", KEYWORD_COL_NAME}, {"normalize", KEYWORD_COL_NAME}, {"normalized", KEYWORD_UNRESERVED},
  {"not", KEYWORD_RESERVED}, {"nothing", KEYWORD_UNRESERVED}, {"notify", KEYWORD_UNRESERVED}, {"notnull", KEYWORD_TYPE_FUNC_NAME},
  {"nowait", KEYWORD_UNRESERVED}, {"null", KEYWORD_RESERVED}, {"nullif", KEYWORD_COL_NAME}, {"nulls", KEYWORD_UNRESERVED},
  {"numeric", KEYWORD_COL_NAME}, {"object", KEYWORD_UNRESERVED}, {"objects", KEYWORD_UNRESERVED}, {"of", KEYWORD_UNRESERVED},
  {"off", KEYWORD_UNRESERVED}, {"offset", KEYWORD_RESERVED}, {"oids", KEYWORD_UNRESERVED}, {"old", KEYWORD_UNRESERVED},
  {"omit", KEYWORD_UNRESERVED}, {"on", KEYWORD_RESERVED}, {"only", KEYWORD_RESERVED}, {"operator", KEYWORD_UNRESERVED},
  {"option", KEYWORD_UNRESERVED}, {"options", KEYWORD_UNRESERVED}, {"or", KEYWORD_RESERVED}, {"order", KEYWORD_RESERVED},
  {"ordinality", KEYWORD_UNRESERVED}, {"others", KEYWORD_UNRESERVED}, {"out", KEYWORD_COL_NAME}, {"outer", KEYWORD_TYPE_FUNC_NAME},
  {"over", KEYWORD_UNRESERVED}, {"overlaps", KEYWORD_TYPE_FUNC_NAME}, {"overlay", KEYWORD_COL_NAME}, {"overriding", KEYWORD_UNRESERVED},
  {"owned", KEYWORD_UNRESERVED}, {"owner", KEYWORD_UNRESERVED}, {"parallel", KEYWORD_UNRESERVED}, {"parameter", KEYWORD_UNRESERVED},
  {"parser", KEYWORD_UNRESERVED}, {"partial", KEYWORD_UNRESERVED}, {"partition", KEYWORD_UNRESERVED}, {"partitions", KEYWORD_UNRESERVED},
  {"passing", KEYWORD_UNRESERVED}, {"password", KEYWORD_UNRESERVED}, {"path", KEYWORD_UNRESERVED}, {"period", KEYWORD_UNRESERVED},
  {"placing", KEYWORD_RESERVED}, {"plan", KEYWORD_UNRESERVED}, {"plans", KEYWORD_UNRESERVED}, {"policy", KEYWORD_UNRESERVED},
  {"portion", KEYWORD_UNRESERVED}, {"position", KEYWORD_COL_NAME}, {"preceding", KEYWORD_UNRESERVED}, {"precision", KEYWORD_COL_NAME},
  {"prepare", KEYWORD_UNRESERVED}, {"prepared", KEYWORD_UNRESERVED}, {"preserve", KEYWORD_UNRESERVED}, {"primary", KEYWORD_RESERVED},
  {"prior", KEYWORD_UNRESERVED}, {"privileges", KEYWORD_UNRESERVED}, {"procedural", KEYWORD_UNRESERVED}, {"procedure", KEYWORD_UNRESERVED},
  {"procedures", KEYWORD_UNRESERVED}, {"program", KEYWORD_UNRESERVED}, {"properties", KEYWORD_UNRESERVED}, {"property", KEYWORD_UNRESERVED},
  {"publication", KEYWORD_UNRESERVED}, {"quote", KEYWORD_UNRESERVED}, {"quotes", KEYWORD_UNRESERVED}, {"range", KEYWORD_UNRESERVED},
  {"read", KEYWORD_UNRESERVED}, {"real", KEYWORD_COL_NAME}, {"reassign", KEYWORD_UNRESERVED}, {"recursive", KEYWORD_UNRESERVED},
  {"ref", KEYWORD_UNRESERVED}, {"references", KEYWORD_RESERVED}, {"referencing", KEYWORD_UNRESERVED}, {"refresh", KEYWORD_UNRESERVED},
  {"reindex", KEYWORD_UNRESERVED}, {"relationship", KEYWORD_UNRESERVED}, {"relative", KEYWORD_UNRESERVED}, {"release", KEYWORD_UNRESERVED},
  {"rename", KEYWORD_UNRESERVED}, {"repack", KEYWORD_UNRESERVED}, {"repeatable", KEYWORD_UNRESERVED}, {"replace", KEYWORD_UNRESERVED},
  {"replica", KEYWORD_UNRESERVED}, {"reset", KEYWORD_UNRESERVED}, {"respect", KEYWORD_UNRESERVED}, {"restart", KEYWORD_UNRESERVED},
  {"restrict", KEYWORD_UNRESERVED}, {"return", KEYWORD_UNRESERVED}, {"returning", KEYWORD_RESERVED}, {"returns", KEYWORD_UNRESERVED},
  {"revoke", KEYWORD_UNRESERVED}, {"right", KEYWORD_TYPE_FUNC_NAME}, {"role", KEYWORD_UNRESERVED}, {"rollback", KEYWORD_UNRESERVED},
  {"rollup", KEYWORD_UNRESERVED}, {"routine", KEYWORD_UNRESERVED}, {"routines", KEYWORD_UNRESERVED}, {"row", KEYWORD_COL_NAME},
  {"rows", KEYWORD_UNRESERVED}, {"rule", KEYWORD_UNRESERVED}, {"savepoint", KEYWORD_UNRESERVED}, {"scalar", KEYWORD_UNRESERVED},
  {"schema", KEYWORD_UNRESERVED}, {"schemas", KEYWORD_UNRESERVED}, {"scroll", KEYWORD_UNRESERVED}, {"search", KEYWORD_UNRESERVED},
  {"second", KEYWORD_UNRESERVED}, {"security", KEYWORD_UNRESERVED}, {"select", KEYWORD_RESERVED}, {"sequence", KEYWORD_UNRESERVED},
  {"sequences", KEYWORD_UNRESERVED}, {"serializable", KEYWORD_UNRESERVED}, {"server", KEYWORD_UNRESERVED}, {"session", KEYWORD_UNRESERVED},
  {"session_user", KEYWORD_RESERVED}, {"set", KEYWORD_UNRESERVED}, {"setof", KEYWORD_COL_NAME}, {"sets", KEYWORD_UNRESERVED},
  {"share", KEYWORD_UNRESERVED}, {"show", KEYWORD_UNRESERVED}, {"similar", KEYWORD_TYPE_FUNC_NAME}, {"simple", KEYWORD_UNRESERVED},
  {"skip", KEYWORD_UNRESERVED}, {"smallint", KEYWORD_COL_NAME}, {"snapshot", KEYWORD_UNRESERVED}, {"some", KEYWORD_RESERVED},
  {"source", KEYWORD_UNRESERVED}, {"split", KEYWORD_UNRESERVED}, {"sql", KEYWORD_UNRESERVED}, {"stable", KEYWORD_UNRESERVED},
  {"standalone", KEYWORD_UNRESERVED}, {"start", KEYWORD_UNRESERVED}, {"statement", KEYWORD_UNRESERVED}, {"statistics", KEYWORD_UNRESERVED},
  {"stdin", KEYWORD_UNRESERVED}, {"stdout", KEYWORD_UNRESERVED}, {"storage", KEYWORD_UNRESERVED}, {"stored", KEYWORD_UNRESERVED},
  {"strict", KEYWORD_UNRESERVED}, {"string", KEYWORD_UNRESERVED}, {"strip", KEYWORD_UNRESERVED}, {"subscription", KEYWORD_UNRESERVED},
  {"substring", KEYWORD_COL_NAME}, {"support", KEYWORD_UNRESERVED}, {"symmetric", KEYWORD_RESERVED}, {"sysid", KEYWORD_UNRESERVED},
  {"system", KEYWORD_UNRESERVED}, {"system_user", KEYWORD_RESERVED}, {"table", KEYWORD_RESERVED}, {"tables", KEYWORD_UNRESERVED},
  {"tablesample", KEYWORD_TYPE_FUNC_NAME}, {"tablespace", KEYWORD_UNRESERVED}, {"target", KEYWORD_UNRESERVED}, {"temp", KEYWORD_UNRESERVED},
  {"template", KEYWORD_UNRESERVED}, {"temporary", KEYWORD_UNRESERVED}, {"text", KEYWORD_UNRESERVED}, {"then", KEYWORD_RESERVED},
  {"ties", KEYWORD_UNRESERVED}, {"time", KEYWORD_COL_NAME}, {"timestamp", KEYWORD_COL_NAME}, {"to", KEYWORD_RESERVED},
  {"trailing", KEYWORD_RESERVED}, {"transaction", KEYWORD_UNRESERVED}, {"transform", KEYWORD_UNRESERVED}, {"treat", KEYWORD_COL_NAME},
  {"trigger", KEYWORD_UNRESERVED}, {"trim", KEYWORD_COL_NAME}, {"true", KEYWORD_RESERVED}, {"truncate", KEYWORD_UNRESERVED},
  {"trusted", KEYWORD_UNRESERVED}, {"type", KEYWORD_UNRESERVED}, {"types", KEYWORD_UNRESERVED}, {"uescape", KEYWORD_UNRESERVED},
  {"unbounded", KEYWORD_UNRESERVED}, {"uncommitted", KEYWORD_UNRESERVED}, {"unconditional", KEYWORD_UNRESERVED}, {"unencrypted", KEYWORD_UNRESERVED},
  {"union", KEYWORD_RESERVED}, {"unique", KEYWORD_RESERVED}, {"unknown", KEYWORD_UNRESERVED}, {"unlisten", KEYWORD_UNRESERVED},
  {"unlogged", KEYWORD_UNRESERVED}, {"until", KEYWORD_UNRESERVED}, {"update", KEYWORD_UNRESERVED}, {"user", KEYWORD_RESERVED},
  {"using", KEYWORD_RESERVED}, {"vacuum", KEYWORD_UNRESERVED}, {"valid", KEYWORD_UNRESERVED}, {"validate", KEYWORD_UNRESERVED},
  {"validator", KEYWORD_UNRESERVED}, {"value", KEYWORD_UNRESERVED}, {"values", KEYWORD_COL_NAME}, {"varchar", KEYWORD_COL_NAME},
  {"variadic", KEYWORD_RESERVED}, {"varying", KEYWORD_UNRESERVED}, {"verbose", KEYWORD_TYPE_FUNC_NAME}, {"version", KEYWORD_UNRESERVED},
  {"vertex", KEYWORD_UNRESERVED}, {"view", KEYWORD_UNRESERVED}, {"views", KEYWORD_UNRESERVED}, {"virtual", KEYWORD_UNRESERVED},
  {"volatile", KEYWORD_UNRESERVED}, {"wait", KEYWORD_UNRESERVED}, {"when", KEYWORD_RESERVED}, {"where", KEYWORD_RESERVED},
  {"whitespace", KEYWORD_UNRESERVED}, {"window", KEYWORD_RESERVED}, {"with", KEYWORD_RESERVED}, {"within", KEYWORD_UNRESERVED},
  {"without", KEYWORD_UNRESERVED}, {"work", KEYWORD_UNRESERVED}, {"wrapper", KEYWORD_UNRESERVED}, {"write", KEYWORD_UNRESERVED},
  {"xml", KEYWORD_UNRESERVED}, {"xmlattributes", KEYWORD_COL_NAME}, {"xmlconcat", KEYWORD_COL_NAME}, {"xmlelement", KEYWORD_COL_NAME},
  {"xmlexists", KEYWORD_COL_NAME}, {"xmlforest", KEYWORD_COL_NAME}, {"xmlnamespaces", KEYWORD_COL_NAME}, {"xmlparse", KEYWORD_COL_NAME},
  {"xmlpi", KEYWORD_COL_NAME}, {"xmlroot", KEYWORD_COL_NAME}, {"xmlserialize", KEYWORD_COL_NAME}, {"xmltable", KEYWORD_COL_NAME},
  {"year", KEYWORD_UNRESERVED}, {"yes", KEYWORD_UNRESERVED}, {"zone", KEYWORD_UNRESERVED},
};
static_assert(sizeof(ivorysql6_pg_keywords) / sizeof(ivorysql6_pg_keywords[0]) == 511,
              "ivorysql6_pg keyword count drifted from kwlist.h");
static_assert(count_category(ivorysql6_pg_keywords, 511, KEYWORD_UNRESERVED) == 346,
              "ivorysql6_pg UNRESERVED_KEYWORD count drifted from kwlist.h");
static_assert(count_category(ivorysql6_pg_keywords, 511, KEYWORD_COL_NAME) == 64,
              "ivorysql6_pg COL_NAME_KEYWORD count drifted from kwlist.h");
static_assert(count_category(ivorysql6_pg_keywords, 511, KEYWORD_TYPE_FUNC_NAME) == 23,
              "ivorysql6_pg TYPE_FUNC_NAME_KEYWORD count drifted from kwlist.h");
static_assert(count_category(ivorysql6_pg_keywords, 511, KEYWORD_RESERVED) == 78,
              "ivorysql6_pg RESERVED_KEYWORD count drifted from kwlist.h");

static constexpr keyword_entry ivorysql6_oracle_keywords[] = {
  {"abort", KEYWORD_UNRESERVED}, {"absent", KEYWORD_UNRESERVED}, {"absolute", KEYWORD_UNRESERVED}, {"access", KEYWORD_UNRESERVED},
  {"accessible", KEYWORD_UNRESERVED}, {"action", KEYWORD_UNRESERVED}, {"add", KEYWORD_UNRESERVED}, {"admin", KEYWORD_UNRESERVED},
  {"after", KEYWORD_UNRESERVED}, {"aggregate", KEYWORD_UNRESERVED}, {"all", KEYWORD_RESERVED}, {"also", KEYWORD_UNRESERVED},
  {"alter", KEYWORD_UNRESERVED}, {"always", KEYWORD_UNRESERVED}, {"analyse", KEYWORD_RESERVED}, {"analyze", KEYWORD_RESERVED},
  {"and", KEYWORD_RESERVED}, {"any", KEYWORD_RESERVED}, {"array", KEYWORD_RESERVED}, {"as", KEYWORD_RESERVED},
  {"asc", KEYWORD_RESERVED}, {"asensitive", KEYWORD_UNRESERVED}, {"assertion", KEYWORD_UNRESERVED}, {"assignment", KEYWORD_UNRESERVED},
  {"asymmetric", KEYWORD_RESERVED}, {"at", KEYWORD_UNRESERVED}, {"atomic", KEYWORD_UNRESERVED}, {"attach", KEYWORD_UNRESERVED},
  {"attribute", KEYWORD_UNRESERVED}, {"authid", KEYWORD_UNRESERVED}, {"authorization", KEYWORD_TYPE_FUNC_NAME}, {"backward", KEYWORD_UNRESERVED},
  {"before", KEYWORD_UNRESERVED}, {"begin", KEYWORD_UNRESERVED}, {"between", KEYWORD_COL_NAME}, {"bigint", KEYWORD_COL_NAME},
  {"binary", KEYWORD_TYPE_FUNC_NAME}, {"binary_double", KEYWORD_COL_NAME}, {"binary_double_infinity", KEYWORD_RESERVED}, {"binary_double_nan", KEYWORD_RESERVED},
  {"binary_float", KEYWORD_COL_NAME}, {"binary_float_infinity", KEYWORD_RESERVED}, {"binary_float_nan", KEYWORD_RESERVED}, {"bit", KEYWORD_COL_NAME},
  {"body", KEYWORD_UNRESERVED}, {"boolean", KEYWORD_COL_NAME}, {"both", KEYWORD_RESERVED}, {"breadth", KEYWORD_UNRESERVED},
  {"by", KEYWORD_UNRESERVED}, {"byte", KEYWORD_COL_NAME}, {"cache", KEYWORD_UNRESERVED}, {"call", KEYWORD_UNRESERVED},
  {"called", KEYWORD_UNRESERVED}, {"cascade", KEYWORD_UNRESERVED}, {"cascaded", KEYWORD_UNRESERVED}, {"case", KEYWORD_RESERVED},
  {"cast", KEYWORD_RESERVED}, {"catalog", KEYWORD_UNRESERVED}, {"chain", KEYWORD_UNRESERVED}, {"char", KEYWORD_COL_NAME},
  {"character", KEYWORD_COL_NAME}, {"characteristics", KEYWORD_UNRESERVED}, {"check", KEYWORD_RESERVED}, {"checkpoint", KEYWORD_UNRESERVED},
  {"class", KEYWORD_UNRESERVED}, {"close", KEYWORD_UNRESERVED}, {"cluster", KEYWORD_UNRESERVED}, {"coalesce", KEYWORD_COL_NAME},
  {"collate", KEYWORD_RESERVED}, {"collation", KEYWORD_TYPE_FUNC_NAME}, {"column", KEYWORD_RESERVED}, {"columns", KEYWORD_UNRESERVED},
  {"comment", KEYWORD_UNRESERVED}, {"comments", KEYWORD_UNRESERVED}, {"commit", KEYWORD_UNRESERVED}, {"committed", KEYWORD_UNRESERVED},
  {"compile", KEYWORD_UNRESERVED}, {"compression", KEYWORD_UNRESERVED}, {"concurrently", KEYWORD_TYPE_FUNC_NAME}, {"conditional", KEYWORD_UNRESERVED},
  {"configuration", KEYWORD_UNRESERVED}, {"conflict", KEYWORD_UNRESERVED}, {"connection", KEYWORD_UNRESERVED}, {"constraint", KEYWORD_RESERVED},
  {"constraints", KEYWORD_UNRESERVED}, {"content", KEYWORD_UNRESERVED}, {"continue", KEYWORD_UNRESERVED}, {"conversion", KEYWORD_UNRESERVED},
  {"copy", KEYWORD_UNRESERVED}, {"cost", KEYWORD_UNRESERVED}, {"create", KEYWORD_RESERVED}, {"cross", KEYWORD_TYPE_FUNC_NAME},
  {"csv", KEYWORD_UNRESERVED}, {"cube", KEYWORD_UNRESERVED}, {"current", KEYWORD_UNRESERVED}, {"current_catalog", KEYWORD_RESERVED},
  {"current_date", KEYWORD_RESERVED}, {"current_role", KEYWORD_RESERVED}, {"current_schema", KEYWORD_TYPE_FUNC_NAME}, {"current_time", KEYWORD_RESERVED},
  {"current_timestamp", KEYWORD_RESERVED}, {"current_user", KEYWORD_RESERVED}, {"cursor", KEYWORD_UNRESERVED}, {"cycle", KEYWORD_UNRESERVED},
  {"data", KEYWORD_UNRESERVED}, {"database", KEYWORD_UNRESERVED}, {"date", KEYWORD_COL_NAME}, {"day", KEYWORD_UNRESERVED},
  {"deallocate", KEYWORD_UNRESERVED}, {"debug", KEYWORD_UNRESERVED}, {"dec", KEYWORD_COL_NAME}, {"decimal", KEYWORD_COL_NAME},
  {"declare", KEYWORD_UNRESERVED}, {"decode", KEYWORD_COL_NAME}, {"default", KEYWORD_RESERVED}, {"defaults", KEYWORD_UNRESERVED},
  {"deferrable", KEYWORD_RESERVED}, {"deferred", KEYWORD_UNRESERVED}, {"definer", KEYWORD_UNRESERVED}, {"delete", KEYWORD_UNRESERVED},
  {"delimiter", KEYWORD_UNRESERVED}, {"delimiters", KEYWORD_UNRESERVED}, {"depends", KEYWORD_UNRESERVED}, {"depth", KEYWORD_UNRESERVED},
  {"desc", KEYWORD_RESERVED}, {"destination", KEYWORD_UNRESERVED}, {"detach", KEYWORD_UNRESERVED}, {"deterministic", KEYWORD_UNRESERVED},
  {"dictionary", KEYWORD_UNRESERVED}, {"disable", KEYWORD_UNRESERVED}, {"discard", KEYWORD_UNRESERVED}, {"distinct", KEYWORD_RESERVED},
  {"do", KEYWORD_RESERVED}, {"document", KEYWORD_UNRESERVED}, {"domain", KEYWORD_UNRESERVED}, {"double", KEYWORD_UNRESERVED},
  {"drop", KEYWORD_UNRESERVED}, {"each", KEYWORD_UNRESERVED}, {"edge", KEYWORD_UNRESERVED}, {"editionable", KEYWORD_UNRESERVED},
  {"else", KEYWORD_RESERVED}, {"empty", KEYWORD_UNRESERVED}, {"enable", KEYWORD_UNRESERVED}, {"encoding", KEYWORD_UNRESERVED},
  {"encrypted", KEYWORD_UNRESERVED}, {"end", KEYWORD_RESERVED}, {"enforced", KEYWORD_UNRESERVED}, {"enum", KEYWORD_UNRESERVED},
  {"error", KEYWORD_UNRESERVED}, {"escape", KEYWORD_UNRESERVED}, {"event", KEYWORD_UNRESERVED}, {"except", KEYWORD_RESERVED},
  {"exclude", KEYWORD_UNRESERVED}, {"excluding", KEYWORD_UNRESERVED}, {"exclusive", KEYWORD_UNRESERVED}, {"exec", KEYWORD_UNRESERVED},
  {"execute", KEYWORD_UNRESERVED}, {"exists", KEYWORD_COL_NAME}, {"explain", KEYWORD_UNRESERVED}, {"expression", KEYWORD_UNRESERVED},
  {"extend", KEYWORD_UNRESERVED}, {"extension", KEYWORD_UNRESERVED}, {"external", KEYWORD_UNRESERVED}, {"extract", KEYWORD_COL_NAME},
  {"false", KEYWORD_RESERVED}, {"family", KEYWORD_UNRESERVED}, {"fetch", KEYWORD_RESERVED}, {"filter", KEYWORD_UNRESERVED},
  {"finalize", KEYWORD_UNRESERVED}, {"first", KEYWORD_UNRESERVED}, {"float", KEYWORD_COL_NAME}, {"following", KEYWORD_UNRESERVED},
  {"for", KEYWORD_RESERVED}, {"force", KEYWORD_UNRESERVED}, {"foreign", KEYWORD_RESERVED}, {"format", KEYWORD_UNRESERVED},
  {"forward", KEYWORD_UNRESERVED}, {"freeze", KEYWORD_TYPE_FUNC_NAME}, {"from", KEYWORD_RESERVED}, {"full", KEYWORD_TYPE_FUNC_NAME},
  {"function", KEYWORD_UNRESERVED}, {"functions", KEYWORD_UNRESERVED}, {"generated", KEYWORD_UNRESERVED}, {"global", KEYWORD_UNRESERVED},
  {"grant", KEYWORD_RESERVED}, {"granted", KEYWORD_UNRESERVED}, {"graph", KEYWORD_UNRESERVED}, {"graph_table", KEYWORD_COL_NAME},
  {"greatest", KEYWORD_COL_NAME}, {"group", KEYWORD_RESERVED}, {"grouping", KEYWORD_COL_NAME}, {"groups", KEYWORD_UNRESERVED},
  {"handler", KEYWORD_UNRESERVED}, {"hash", KEYWORD_UNRESERVED}, {"having", KEYWORD_RESERVED}, {"header", KEYWORD_UNRESERVED},
  {"hold", KEYWORD_UNRESERVED}, {"hour", KEYWORD_UNRESERVED}, {"identity", KEYWORD_UNRESERVED}, {"if", KEYWORD_UNRESERVED},
  {"ignore", KEYWORD_UNRESERVED}, {"ilike", KEYWORD_TYPE_FUNC_NAME}, {"immediate", KEYWORD_UNRESERVED}, {"immutable", KEYWORD_UNRESERVED},
  {"implicit", KEYWORD_UNRESERVED}, {"import", KEYWORD_UNRESERVED}, {"in", KEYWORD_RESERVED}, {"include", KEYWORD_UNRESERVED},
  {"including", KEYWORD_UNRESERVED}, {"increment", KEYWORD_UNRESERVED}, {"indent", KEYWORD_UNRESERVED}, {"index", KEYWORD_UNRESERVED},
  {"indexes", KEYWORD_UNRESERVED}, {"infinite", KEYWORD_RESERVED}, {"inherit", KEYWORD_UNRESERVED}, {"inherits", KEYWORD_UNRESERVED},
  {"initially", KEYWORD_RESERVED}, {"inline", KEYWORD_UNRESERVED}, {"inner", KEYWORD_TYPE_FUNC_NAME}, {"inout", KEYWORD_COL_NAME},
  {"input", KEYWORD_UNRESERVED}, {"insensitive", KEYWORD_UNRESERVED}, {"insert", KEYWORD_UNRESERVED}, {"instead", KEYWORD_UNRESERVED},
  {"int", KEYWORD_COL_NAME}, {"integer", KEYWORD_COL_NAME}, {"intersect", KEYWORD_RESERVED}, {"interval", KEYWORD_COL_NAME},
  {"into", KEYWORD_RESERVED}, {"invisible", KEYWORD_UNRESERVED}, {"invoker", KEYWORD_UNRESERVED}, {"is", KEYWORD_TYPE_FUNC_NAME},
  {"isnull", KEYWORD_TYPE_FUNC_NAME}, {"isolation", KEYWORD_UNRESERVED}, {"ivysql", KEYWORD_UNRESERVED}, {"join", KEYWORD_TYPE_FUNC_NAME},
  {"json", KEYWORD_COL_NAME}, {"json_array", KEYWORD_COL_NAME}, {"json_arrayagg", KEYWORD_COL_NAME}, {"json_exists", KEYWORD_COL_NAME},
  {"json_object", KEYWORD_COL_NAME}, {"json_objectagg", KEYWORD_COL_NAME}, {"json_query", KEYWORD_COL_NAME}, {"json_scalar", KEYWORD_COL_NAME},
  {"json_serialize", KEYWORD_COL_NAME}, {"json_table", KEYWORD_COL_NAME}, {"json_value", KEYWORD_COL_NAME}, {"keep", KEYWORD_UNRESERVED},
  {"key", KEYWORD_UNRESERVED}, {"keys", KEYWORD_UNRESERVED}, {"label", KEYWORD_UNRESERVED}, {"language", KEYWORD_UNRESERVED},
  {"large", KEYWORD_UNRESERVED}, {"last", KEYWORD_UNRESERVED}, {"lateral", KEYWORD_RESERVED}, {"leading", KEYWORD_RESERVED},
  {"leakproof", KEYWORD_UNRESERVED}, {"least", KEYWORD_COL_NAME}, {"left", KEYWORD_TYPE_FUNC_NAME}, {"level", KEYWORD_UNRESERVED},
  {"like", KEYWORD_TYPE_FUNC_NAME}, {"limit", KEYWORD_RESERVED}, {"listagg", KEYWORD_RESERVED}, {"listen", KEYWORD_UNRESERVED},
  {"load", KEYWORD_UNRESERVED}, {"local", KEYWORD_UNRESERVED}, {"localtime", KEYWORD_RESERVED}, {"localtimestamp", KEYWORD_RESERVED},
  {"location", KEYWORD_UNRESERVED}, {"lock", KEYWORD_UNRESERVED}, {"locked", KEYWORD_UNRESERVED}, {"logged", KEYWORD_UNRESERVED},
  {"long", KEYWORD_UNRESERVED}, {"loop", KEYWORD_UNRESERVED}, {"lsn", KEYWORD_UNRESERVED}, {"mapping", KEYWORD_UNRESERVED},
  {"match", KEYWORD_UNRESERVED}, {"matched", KEYWORD_UNRESERVED}, {"materialized", KEYWORD_UNRESERVED}, {"maxvalue", KEYWORD_UNRESERVED},
  {"merge", KEYWORD_UNRESERVED}, {"merge_action", KEYWORD_COL_NAME}, {"metadata", KEYWORD_UNRESERVED}, {"method", KEYWORD_UNRESERVED},
  {"minute", KEYWORD_UNRESERVED}, {"minvalue", KEYWORD_UNRESERVED}, {"mode", KEYWORD_UNRESERVED}, {"modify", KEYWORD_UNRESERVED},
  {"month", KEYWORD_UNRESERVED}, {"move", KEYWORD_UNRESERVED}, {"name", KEYWORD_UNRESERVED}, {"names", KEYWORD_UNRESERVED},
  {"nan", KEYWORD_RESERVED}, {"national", KEYWORD_COL_NAME}, {"natural", KEYWORD_TYPE_FUNC_NAME}, {"nchar", KEYWORD_COL_NAME},
  {"nested", KEYWORD_UNRESERVED}, {"new", KEYWORD_UNRESERVED}, {"next", KEYWORD_UNRESERVED}, {"nfc", KEYWORD_UNRESERVED},
  {"nfd", KEYWORD_UNRESERVED}, {"nfkc", KEYWORD_UNRESERVED}, {"nfkd", KEYWORD_UNRESERVED}, {"no", KEYWORD_UNRESERVED},
  {"nocache", KEYWORD_UNRESERVED}, {"nocopy", KEYWORD_RESERVED}, {"nocycle", KEYWORD_RESERVED}, {"node", KEYWORD_UNRESERVED},
  {"noextend", KEYWORD_UNRESERVED}, {"nokeep", KEYWORD_UNRESERVED}, {"nomaxvalue", KEYWORD_UNRESERVED}, {"nominvalue", KEYWORD_UNRESERVED},
  {"none", KEYWORD_COL_NAME}, {"noneditionable", KEYWORD_UNRESERVED}, {"noorder", KEYWORD_UNRESERVED}, {"noparallel", KEYWORD_UNRESERVED},
  {"normalize", KEYWORD_COL_NAME}, {"normalized", KEYWORD_UNRESERVED}, {"noscale", KEYWORD_UNRESERVED}, {"noshard", KEYWORD_UNRESERVED},
  {"not", KEYWORD_RESERVED}, {"nothing", KEYWORD_UNRESERVED}, {"notify", KEYWORD_UNRESERVED}, {"notnull", KEYWORD_TYPE_FUNC_NAME},
  {"nowait", KEYWORD_UNRESERVED}, {"null", KEYWORD_RESERVED}, {"nullif", KEYWORD_COL_NAME}, {"nulls", KEYWORD_UNRESERVED},
  {"number", KEYWORD_COL_NAME}, {"numeric", KEYWORD_COL_NAME}, {"nvl", KEYWORD_COL_NAME}, {"nvl2", KEYWORD_COL_NAME},
  {"object", KEYWORD_UNRESERVED}, {"objects", KEYWORD_UNRESERVED}, {"of", KEYWORD_UNRESERVED}, {"off", KEYWORD_UNRESERVED},
  {"offset", KEYWORD_RESERVED}, {"oids", KEYWORD_UNRESERVED}, {"old", KEYWORD_UNRESERVED}, {"omit", KEYWORD_UNRESERVED},
  {"on", KEYWORD_RESERVED}, {"online", KEYWORD_UNRESERVED}, {"only", KEYWORD_RESERVED}, {"operator", KEYWORD_UNRESERVED},
  {"option", KEYWORD_UNRESERVED}, {"options", KEYWORD_UNRESERVED}, {"or", KEYWORD_RESERVED}, {"order", KEYWORD_RESERVED},
  {"ordinality", KEYWORD_UNRESERVED}, {"others", KEYWORD_UNRESERVED}, {"out", KEYWORD_COL_NAME}, {"outer", KEYWORD_TYPE_FUNC_NAME},
  {"over", KEYWORD_UNRESERVED}, {"overlaps", KEYWORD_TYPE_FUNC_NAME}, {"overlay", KEYWORD_COL_NAME}, {"overriding", KEYWORD_UNRESERVED},
  {"owned", KEYWORD_UNRESERVED}, {"owner", KEYWORD_UNRESERVED}, {"package", KEYWORD_UNRESERVED}, {"packages", KEYWORD_UNRESERVED},
  {"parallel", KEYWORD_UNRESERVED}, {"parallel_enable", KEYWORD_UNRESERVED}, {"parameter", KEYWORD_UNRESERVED}, {"paramslength", KEYWORD_UNRESERVED},
  {"parser", KEYWORD_UNRESERVED}, {"partial", KEYWORD_UNRESERVED}, {"partition", KEYWORD_UNRESERVED}, {"passing", KEYWORD_UNRESERVED},
  {"password", KEYWORD_UNRESERVED}, {"path", KEYWORD_UNRESERVED}, {"pgextract", KEYWORD_COL_NAME}, {"pipelined", KEYWORD_UNRESERVED},
  {"placing", KEYWORD_RESERVED}, {"plan", KEYWORD_UNRESERVED}, {"plans", KEYWORD_UNRESERVED}, {"policy", KEYWORD_UNRESERVED},
  {"polymorphic", KEYWORD_UNRESERVED}, {"portion", KEYWORD_UNRESERVED}, {"position", KEYWORD_COL_NAME}, {"preceding", KEYWORD_UNRESERVED},
  {"precision", KEYWORD_COL_NAME}, {"prepare", KEYWORD_UNRESERVED}, {"prepared", KEYWORD_UNRESERVED}, {"preserve", KEYWORD_UNRESERVED},
  {"primary", KEYWORD_RESERVED}, {"prior", KEYWORD_UNRESERVED}, {"privileges", KEYWORD_UNRESERVED}, {"procedural", KEYWORD_UNRESERVED},
  {"procedure", KEYWORD_UNRESERVED}, {"procedures", KEYWORD_UNRESERVED}, {"program", KEYWORD_UNRESERVED}, {"properties", KEYWORD_UNRESERVED},
  {"property", KEYWORD_UNRESERVED}, {"publication", KEYWORD_UNRESERVED}, {"quote", KEYWORD_UNRESERVED}, {"quotes", KEYWORD_UNRESERVED},
  {"range", KEYWORD_UNRESERVED}, {"raw", KEYWORD_UNRESERVED}, {"read", KEYWORD_UNRESERVED}, {"real", KEYWORD_COL_NAME},
  {"reassign", KEYWORD_UNRESERVED}, {"rebuild", KEYWORD_UNRESERVED}, {"recheck", KEYWORD_UNRESERVED}, {"recursive", KEYWORD_UNRESERVED},
  {"ref", KEYWORD_UNRESERVED}, {"references", KEYWORD_RESERVED}, {"referencing", KEYWORD_UNRESERVED}, {"refresh", KEYWORD_UNRESERVED},
  {"reindex", KEYWORD_UNRESERVED}, {"relationship", KEYWORD_UNRESERVED}, {"relative", KEYWORD_UNRESERVED}, {"release", KEYWORD_UNRESERVED},
  {"relies_on", KEYWORD_UNRESERVED}, {"rename", KEYWORD_UNRESERVED}, {"repack", KEYWORD_UNRESERVED}, {"repeatable", KEYWORD_UNRESERVED},
  {"replace", KEYWORD_UNRESERVED}, {"replica", KEYWORD_UNRESERVED}, {"reset", KEYWORD_UNRESERVED}, {"respect", KEYWORD_UNRESERVED},
  {"restart", KEYWORD_UNRESERVED}, {"restrict", KEYWORD_UNRESERVED}, {"result_cache", KEYWORD_UNRESERVED}, {"return", KEYWORD_UNRESERVED},
  {"returning", KEYWORD_RESERVED}, {"returns", KEYWORD_UNRESERVED}, {"reuse", KEYWORD_UNRESERVED}, {"revoke", KEYWORD_UNRESERVED},
  {"right", KEYWORD_TYPE_FUNC_NAME}, {"role", KEYWORD_UNRESERVED}, {"rollback", KEYWORD_UNRESERVED}, {"rollup", KEYWORD_UNRESERVED},
  {"routine", KEYWORD_UNRESERVED}, {"routines", KEYWORD_UNRESERVED}, {"row", KEYWORD_COL_NAME}, {"rowid", KEYWORD_UNRESERVED},
  {"rownum", KEYWORD_UNRESERVED}, {"rows", KEYWORD_UNRESERVED}, {"rowtype", KEYWORD_UNRESERVED}, {"rule", KEYWORD_UNRESERVED},
  {"savepoint", KEYWORD_UNRESERVED}, {"scalar", KEYWORD_UNRESERVED}, {"scale", KEYWORD_UNRESERVED}, {"schema", KEYWORD_UNRESERVED},
  {"schemas", KEYWORD_UNRESERVED}, {"scroll", KEYWORD_UNRESERVED}, {"search", KEYWORD_UNRESERVED}, {"second", KEYWORD_UNRESERVED},
  {"security", KEYWORD_UNRESERVED}, {"select", KEYWORD_RESERVED}, {"sequence", KEYWORD_UNRESERVED}, {"sequences", KEYWORD_UNRESERVED},
  {"serializable", KEYWORD_UNRESERVED}, {"server", KEYWORD_UNRESERVED}, {"session", KEYWORD_UNRESERVED}, {"session_user", KEYWORD_RESERVED},
  {"set", KEYWORD_UNRESERVED}, {"setof", KEYWORD_COL_NAME}, {"sets", KEYWORD_UNRESERVED}, {"settings", KEYWORD_UNRESERVED},
  {"shard", KEYWORD_UNRESERVED}, {"share", KEYWORD_UNRESERVED}, {"sharing", KEYWORD_UNRESERVED}, {"show", KEYWORD_UNRESERVED},
  {"similar", KEYWORD_TYPE_FUNC_NAME}, {"simple", KEYWORD_UNRESERVED}, {"skip", KEYWORD_UNRESERVED}, {"smallint", KEYWORD_COL_NAME},
  {"snapshot", KEYWORD_UNRESERVED}, {"some", KEYWORD_RESERVED}, {"source", KEYWORD_UNRESERVED}, {"specification", KEYWORD_UNRESERVED},
  {"sql", KEYWORD_UNRESERVED}, {"sql_macro", KEYWORD_UNRESERVED}, {"stable", KEYWORD_UNRESERVED}, {"standalone", KEYWORD_UNRESERVED},
  {"start", KEYWORD_UNRESERVED}, {"statement", KEYWORD_UNRESERVED}, {"statistics", KEYWORD_UNRESERVED}, {"stdin", KEYWORD_UNRESERVED},
  {"stdout", KEYWORD_UNRESERVED}, {"storage", KEYWORD_UNRESERVED}, {"stored", KEYWORD_UNRESERVED}, {"strict", KEYWORD_UNRESERVED},
  {"string", KEYWORD_UNRESERVED}, {"strip", KEYWORD_UNRESERVED}, {"subscription", KEYWORD_UNRESERVED}, {"substring", KEYWORD_COL_NAME},
  {"support", KEYWORD_UNRESERVED}, {"symmetric", KEYWORD_RESERVED}, {"sysdate", KEYWORD_TYPE_FUNC_NAME}, {"sysid", KEYWORD_UNRESERVED},
  {"system", KEYWORD_UNRESERVED}, {"system_user", KEYWORD_RESERVED}, {"systimestamp", KEYWORD_TYPE_FUNC_NAME}, {"table", KEYWORD_RESERVED},
  {"tables", KEYWORD_UNRESERVED}, {"tablesample", KEYWORD_TYPE_FUNC_NAME}, {"tablespace", KEYWORD_UNRESERVED}, {"target", KEYWORD_UNRESERVED},
  {"temp", KEYWORD_UNRESERVED}, {"template", KEYWORD_UNRESERVED}, {"temporary", KEYWORD_UNRESERVED}, {"text", KEYWORD_UNRESERVED},
  {"then", KEYWORD_RESERVED}, {"ties", KEYWORD_UNRESERVED}, {"time", KEYWORD_COL_NAME}, {"timestamp", KEYWORD_COL_NAME},
  {"to", KEYWORD_RESERVED}, {"trailing", KEYWORD_RESERVED}, {"transaction", KEYWORD_UNRESERVED}, {"transform", KEYWORD_UNRESERVED},
  {"treat", KEYWORD_COL_NAME}, {"trigger", KEYWORD_UNRESERVED}, {"trim", KEYWORD_COL_NAME}, {"true", KEYWORD_RESERVED},
  {"truncate", KEYWORD_UNRESERVED}, {"trusted", KEYWORD_UNRESERVED}, {"type", KEYWORD_UNRESERVED}, {"types", KEYWORD_UNRESERVED},
  {"uescape", KEYWORD_UNRESERVED}, {"unbounded", KEYWORD_UNRESERVED}, {"uncommitted", KEYWORD_UNRESERVED}, {"unconditional", KEYWORD_UNRESERVED},
  {"unencrypted", KEYWORD_UNRESERVED}, {"union", KEYWORD_RESERVED}, {"unique", KEYWORD_RESERVED}, {"unknown", KEYWORD_UNRESERVED},
  {"unlisten", KEYWORD_UNRESERVED}, {"unlogged", KEYWORD_UNRESERVED}, {"until", KEYWORD_UNRESERVED}, {"unusable", KEYWORD_UNRESERVED},
  {"update", KEYWORD_UNRESERVED}, {"updatexml", KEYWORD_COL_NAME}, {"user", KEYWORD_RESERVED}, {"userenv", KEYWORD_COL_NAME},
  {"using", KEYWORD_RESERVED}, {"using_nls_comp", KEYWORD_UNRESERVED}, {"vacuum", KEYWORD_UNRESERVED}, {"valid", KEYWORD_UNRESERVED},
  {"validate", KEYWORD_UNRESERVED}, {"validator", KEYWORD_UNRESERVED}, {"value", KEYWORD_UNRESERVED}, {"values", KEYWORD_RESERVED},
  {"varchar", KEYWORD_COL_NAME}, {"varchar2", KEYWORD_COL_NAME}, {"variadic", KEYWORD_RESERVED}, {"varying", KEYWORD_UNRESERVED},
  {"verbose", KEYWORD_TYPE_FUNC_NAME}, {"version", KEYWORD_UNRESERVED}, {"vertex", KEYWORD_UNRESERVED}, {"view", KEYWORD_UNRESERVED},
  {"views", KEYWORD_UNRESERVED}, {"virtual", KEYWORD_UNRESERVED}, {"visible", KEYWORD_UNRESERVED}, {"volatile", KEYWORD_UNRESERVED},
  {"wait", KEYWORD_UNRESERVED}, {"when", KEYWORD_RESERVED}, {"where", KEYWORD_RESERVED}, {"whitespace", KEYWORD_UNRESERVED},
  {"window", KEYWORD_RESERVED}, {"with", KEYWORD_RESERVED}, {"within", KEYWORD_UNRESERVED}, {"without", KEYWORD_UNRESERVED},
  {"work", KEYWORD_UNRESERVED}, {"wrapper", KEYWORD_UNRESERVED}, {"write", KEYWORD_UNRESERVED}, {"xml", KEYWORD_UNRESERVED},
  {"xmlattributes", KEYWORD_COL_NAME}, {"xmlconcat", KEYWORD_COL_NAME}, {"xmlelement", KEYWORD_COL_NAME}, {"xmlexists", KEYWORD_COL_NAME},
  {"xmlforest", KEYWORD_COL_NAME}, {"xmlnamespaces", KEYWORD_COL_NAME}, {"xmlparse", KEYWORD_COL_NAME}, {"xmlpi", KEYWORD_COL_NAME},
  {"xmlroot", KEYWORD_COL_NAME}, {"xmlserialize", KEYWORD_COL_NAME}, {"xmltable", KEYWORD_COL_NAME}, {"year", KEYWORD_UNRESERVED},
  {"yes", KEYWORD_UNRESERVED}, {"zone", KEYWORD_UNRESERVED},
};
static_assert(sizeof(ivorysql6_oracle_keywords) / sizeof(ivorysql6_oracle_keywords[0]) == 582,
              "ivorysql6_oracle keyword count drifted from kwlist.h");
static_assert(count_category(ivorysql6_oracle_keywords, 582, KEYWORD_UNRESERVED) == 394,
              "ivorysql6_oracle UNRESERVED_KEYWORD count drifted from kwlist.h");
static_assert(count_category(ivorysql6_oracle_keywords, 582, KEYWORD_COL_NAME) == 75,
              "ivorysql6_oracle COL_NAME_KEYWORD count drifted from kwlist.h");
static_assert(count_category(ivorysql6_oracle_keywords, 582, KEYWORD_TYPE_FUNC_NAME) == 25,
              "ivorysql6_oracle TYPE_FUNC_NAME_KEYWORD count drifted from kwlist.h");
static_assert(count_category(ivorysql6_oracle_keywords, 582, KEYWORD_RESERVED) == 88,
              "ivorysql6_oracle RESERVED_KEYWORD count drifted from kwlist.h");

const keyword_dialect_manifest &keyword_manifest(keyword_dialect dialect)
{
  static const keyword_dialect_manifest manifests[KEYWORD_DIALECT_COUNT] = {
    {"postgresql16", "postgres-REL_16_4/src/include/parser/kwlist.h", postgresql16_keywords, 471},
    {"ivorysql6_pg", "IvorySQL/src/include/parser/kwlist.h", ivorysql6_pg_keywords, 511},
    {"ivorysql6_oracle", "IvorySQL/src/include/oracle_parser/ora_kwlist.h", ivorysql6_oracle_keywords, 582},
  };
  return manifests[dialect];
}

keyword_category_counts keyword_manifest_counts(keyword_dialect dialect)
{
  const keyword_dialect_manifest &manifest = keyword_manifest(dialect);
  keyword_category_counts counts;
  counts.total = manifest.count;
  for (std::size_t i = 0; i < manifest.count; ++i)
    ++counts.by_category[manifest.entries[i].category];
  return counts;
}

const char *keyword_category_token(keyword_category category)
{
  switch (category) {
  case KEYWORD_UNRESERVED:
    return "UNRESERVED_KEYWORD";
  case KEYWORD_COL_NAME:
    return "COL_NAME_KEYWORD";
  case KEYWORD_TYPE_FUNC_NAME:
    return "TYPE_FUNC_NAME_KEYWORD";
  case KEYWORD_RESERVED:
    return "RESERVED_KEYWORD";
  case KEYWORD_CATEGORY_COUNT:
    break;
  }
  return "";
}

const char *keyword_category_key(keyword_category category)
{
  switch (category) {
  case KEYWORD_UNRESERVED:
    return "unreserved";
  case KEYWORD_COL_NAME:
    return "col_name";
  case KEYWORD_TYPE_FUNC_NAME:
    return "type_func_name";
  case KEYWORD_RESERVED:
    return "reserved";
  case KEYWORD_CATEGORY_COUNT:
    break;
  }
  return "";
}

keyword_delta keyword_manifest_delta(keyword_dialect from, keyword_dialect to)
{
  const keyword_dialect_manifest &a = keyword_manifest(from);
  const keyword_dialect_manifest &b = keyword_manifest(to);
  keyword_delta delta;
  std::size_t i = 0;
  std::size_t j = 0;
  while (i < a.count && j < b.count) {
    int cmp = std::strcmp(a.entries[i].word, b.entries[j].word);
    if (cmp == 0) {
      if (a.entries[i].category != b.entries[j].category)
        delta.recategorized.push_back(b.entries[j].word);
      ++i;
      ++j;
    } else if (cmp < 0) {
      delta.removed.push_back(a.entries[i].word);
      ++i;
    } else {
      delta.added.push_back(b.entries[j].word);
      ++j;
    }
  }
  while (i < a.count)
    delta.removed.push_back(a.entries[i++].word);
  while (j < b.count)
    delta.added.push_back(b.entries[j++].word);
  return delta;
}
