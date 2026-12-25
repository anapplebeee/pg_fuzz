#include "dialect.hh"
#include "schema.hh"

#include <cstdlib>

namespace {

bool can_cast(sqltype *from, sqltype *to, bool oracle)
{
  if (!from || !to)
    return false;
  string fn = schema::base_type_name(from->name);
  string tn = schema::base_type_name(to->name);
  if (from == to || fn == tn)
    return true;
  auto in_family = [](const string &n, std::initializer_list<const char *> fam) {
    for (auto f : fam)
      if (n == f)
        return true;
    return false;
  };

  static const std::initializer_list<const char *> numeric = {
    "int2", "int4", "int8", "float4", "float8", "numeric"
  };
  static const std::initializer_list<const char *> textual = {
    "text", "varchar", "bpchar", "name"
  };
  if (in_family(fn, numeric) && in_family(tn, numeric)) {
    // Avoid narrowing/float-to-integer casts on arbitrary generated values:
    // they routinely overflow at runtime. Widening is safe.
    if (tn == "int2")
      return fn == "int2";
    if (tn == "int4")
      return fn == "int4" || fn == "int2";
    if (tn == "int8")
      return fn == "int8" || fn == "int2" || fn == "int4";
    return true;
  }
  if (in_family(fn, textual) && in_family(tn, textual))
    return true;
  static const std::initializer_list<const char *> datetimes = {
    "date", "timestamp", "timestamptz"
  };
  if (in_family(fn, datetimes) && in_family(tn, datetimes)) {
    // IvorySQL Oracle mode rejects an explicit timestamptz -> timestamp cast.
    if (oracle && fn == "timestamptz" && tn == "timestamp")
      return false;
    return true;
  }
  return false;
}

bool is_textual(sqltype *t)
{
  if (!t)
    return false;
  string n = schema::base_type_name(t->name);
  return n == "text" || n == "varchar" || n == "bpchar" ||
         n == "name" || n == "varchar2" || n == "nvarchar2" ||
         n == "char" || n == "clob";
}

} // namespace

bool grammar_generator::allow_cast(sqltype *from, sqltype *to) const
{
  return can_cast(from, to, false);
}

std::string grammar_generator::type_load_query() const
{
  return "select case typnamespace when 'pg_catalog'::regnamespace then quote_ident(typname) "
         "else format('%I.%I', typnamespace::regnamespace, typname) end, "
         "oid, typdelim, typrelid, typelem, typarray, typtype "
         "from pg_type ";
}

bool ivory_oracle_generator::allow_cast(sqltype *from, sqltype *to) const
{
  return can_cast(from, to, true);
}

bool ivory_oracle_generator::allow_coalesce(sqltype *type) const
{
  if (!type)
    return true;
  const auto nm = schema::base_type_name(type->name);
  return !(nm == "oid8" || nm == "money" || nm.compare(0, 3, "reg") == 0);
}

bool ivory_oracle_generator::allow_operator(const op &o) const
{
  if (o.name != "-")
    return true;
  // IvorySQL Oracle supplies text - text via implicit numeric conversion;
  // arbitrary column text would fail at run time.
  return !is_textual(o.left) && !is_textual(o.right);
}

std::string ivory_oracle_generator::render_column_name(const std::string &name) const
{
  std::string quoted = "\"";
  for (char ch : name) {
    if (ch >= 'a' && ch <= 'z')
      ch = static_cast<char>(ch - 'a' + 'A');
    quoted += ch;
  }
  quoted += "\"";
  return quoted;
}

std::string ivory_oracle_generator::type_load_query() const
{
  // Oracle-compatible identifiers are case-folded and reject quoted
  // lower-case catalog names, so load type names unquoted.
  return "select case typnamespace when 'pg_catalog'::regnamespace then 'pg_catalog.' || typname "
         "else (select nspname from pg_namespace where oid = typnamespace) || '.' || typname end, "
         "oid, typdelim, typrelid, typelem, typarray, typtype "
         "from pg_type ";
}

std::string ivory_oracle_generator::routine_filter_sql() const
{
  return "and not (pronamespace = (select oid from pg_namespace where nspname = 'sys') "
         "and (proname ~ '^regexp_' or proname in ('from_tz', 'timezone', "
         "'ora_dbms_random_string') "
         "or proname ~ '^(ora_utl_|utl_)')) ";
}

std::string ivory_oracle_generator::session_setup_sql() const
{
  return "set ivorysql.compatible_mode to oracle";
}

std::shared_ptr<grammar_generator> make_grammar_generator()
{
  const char *ivory_oracle_env = getenv("SQLSMITH_IVORYSQL_ORACLE");
  if (ivory_oracle_env && *ivory_oracle_env && *ivory_oracle_env != '0')
    return std::make_shared<ivory_oracle_generator>();
  return std::make_shared<pg_generator>();
}