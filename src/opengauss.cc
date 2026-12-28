/// @file
/// @brief openGauss generator policy and catalog compatibility overrides.

#include "opengauss.hh"

#include <set>

namespace {

bool is_open_gauss_filtered_family(const std::string &family)
{
  static const std::set<std::string> filtered = {
    // openGauss gram.y does not have these top-level productions; emitting
    // their PostgreSQL syntax produces guaranteed syntax errors.
    "alter_collation",
    "alter_object_depends",
    "alter_operator",
    "alter_statistics",
    "alter_tablespace",
    "alter_type_set",
    "create_policy",
    "alter_policy",
    "rls_policy_lifecycle",
    "create_statistics",
    "create_transform",
    "drop_transform",
    "import_foreign_schema",
    // openGauss partitions use its own syntax rather than PostgreSQL 11+
    // PARTITION OF ... FOR VALUES.
    "partitioned_table_lifecycle",
    // The shared family emits a PostgreSQL-style CREATE PROCEDURE ... LANGUAGE
    // ... AS $$...$$ statement, while openGauss' CreateProcedureStmt requires
    // an openGauss/PL/pgSQL subprogram body.
    "call",
  };
  return filtered.count(family) != 0;
}

} // namespace

bool opengauss_family_allowed(const std::string &family)
{
  return !is_open_gauss_filtered_family(family);
}

std::string opengauss_grammar_rule(const std::string &family,
                                   const std::string &pg_rule)
{
  if (family == "create_assertion")
    return "CreateAssertStmt";
  if (family == "create_dependency_lifecycle")
    return "CreateStmt";
  return pg_rule;
}

generator_kind opengauss_generator::kind() const
{
  return generator_kind::opengauss;
}

std::string opengauss_generator::version_tag() const
{
  const auto &v = server_version();
  if (v.has_opengauss() && v.opengauss_major > 0)
    return "opengauss_" + std::to_string(v.opengauss_major) + "." +
           std::to_string(v.opengauss_minor);
  return "opengauss";
}

bool opengauss_generator::statement_family_allowed(
    const std::string &family) const
{
  return opengauss_family_allowed(family);
}

std::string opengauss_generator::type_load_query() const
{
  // openGauss is based on PostgreSQL 9.2 and has no regnamespace type nor
  // PG9.3+ format(); resolve schema-qualified names with a join instead.
  return "select case when n.nspname = 'pg_catalog' then quote_ident(t.typname) "
         "else quote_ident(n.nspname) || '.' || quote_ident(t.typname) end, "
         "t.oid, t.typdelim, t.typrelid, t.typelem, t.typarray, t.typtype "
         "from pg_catalog.pg_type t "
         "join pg_catalog.pg_namespace n on n.oid = t.typnamespace ";
}

std::string opengauss_generator::routine_filter_sql() const
{
  // Package subprograms live in pg_proc with propackage=true.  Loading them
  // as ordinary standalone functions would generate invalid direct calls.
  return "and not propackage ";
}

bool opengauss_generator::exclude_system_schema_table(
    const std::string &schema) const
{
  // openGauss catalog relations use ustore while generated fixtures are astore;
  // mixing them in joins/DML raises "ustore relations cannot be used with
  // other storage". Keep all system schemas out of the random table pool.
  if (schema == "pg_catalog" || schema == "information_schema")
    return true;
  static const std::set<std::string> system_schemas = {
    "blockchain", "cstore", "db4ai", "prvt_ilm", "resource_manager",
    "snapshot", "sqladvisor", "sys",
  };
  if (system_schemas.count(schema) != 0)
    return true;
  return schema.rfind("dbe_", 0) == 0 || schema.rfind("pkg_", 0) == 0 ||
         schema.rfind("pg_toast", 0) == 0;
}

bool opengauss_generator::exclude_catalog_type(
    const std::string &name) const
{
  std::string bare;
  for (char c : name) {
    if (c != '"')
      bare.push_back(c);
  }
  auto dot = bare.find_last_of('.');
  if (dot != std::string::npos)
    bare = bare.substr(dot + 1);
  // Unsigned types require B-format and year is rejected in the current
  // database compatibility mode; keep both out of generated user SQL.
  static const std::set<std::string> unsupported = {
    "uint1", "uint2", "uint4", "uint8",
    "_uint1", "_uint2", "_uint4", "_uint8",
    "year", "_year", "line", "_line",
  };
  return unsupported.count(bare) != 0;
}

std::string opengauss_generator::render_column_name(
    const std::string &name) const
{
  // openGauss reserves additional keywords (for example COLLATION) and keeps
  // PostgreSQL's lowercase folding.  Double-quote catalog column references so
  // reserved or mixed-case names remain valid while preserving their case.
  std::string quoted = "\"";
  for (char ch : name) {
    if (ch == '"')
      quoted += "\"\"";
    else
      quoted += ch;
  }
  quoted += "\"";
  return quoted;
}