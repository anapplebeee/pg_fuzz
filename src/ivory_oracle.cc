/// @file
/// @brief IvorySQL Oracle compatibility policy.  Only overrides dialect
/// differences; statement generation and AST are shared with the PostgreSQL
/// generator chain (pg19_generator base for IvorySQL 6.0 on PostgreSQL 19).

#include "ivory_oracle.hh"

#include "schema.hh"

namespace {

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

bool ivory6_oracle_generator::allow_cast(sqltype *from, sqltype *to) const
{
  return cast_allowed_from_catalog(from, to, true);
}

bool ivory6_oracle_generator::allow_coalesce(sqltype *type) const
{
  if (!type)
    return true;
  const auto nm = schema::base_type_name(type->name);
  return !(nm == "oid8" || nm == "money" || nm.compare(0, 3, "reg") == 0);
}

bool ivory6_oracle_generator::allow_operator(const op &o) const
{
  if (o.name != "-")
    return true;
  // IvorySQL Oracle supplies text - text via implicit numeric conversion;
  // arbitrary column text would fail at run time.
  return !is_textual(o.left) && !is_textual(o.right);
}

std::string ivory6_oracle_generator::render_column_name(const std::string &name) const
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

std::string ivory6_oracle_generator::type_load_query() const
{
  // Oracle-compatible identifiers are case-folded and reject quoted
  // lower-case catalog names, so load type names unquoted.
  return "select case typnamespace when 'pg_catalog'::regnamespace then 'pg_catalog.' || typname "
         "else (select nspname from pg_namespace where oid = typnamespace) || '.' || typname end, "
         "oid, typdelim, typrelid, typelem, typarray, typtype "
         "from pg_type ";
}

std::string ivory6_oracle_generator::routine_filter_sql() const
{
  return "and not (pronamespace = (select oid from pg_namespace where nspname = 'sys') "
         "and (proname ~ '^regexp_' or proname in ('from_tz', 'timezone', "
         "'ora_dbms_random_string', 'to_timestamp_tz', 'to_timestamp', 'to_date', "
         "'to_number', 'numtoyminterval', 'numtodsinterval', "
         "'to_yminterval', 'to_dsinterval', 'next_day', 'new_time', 'trunc', "
         "'dbms_lock_request', 'ora_dbms_scheduler_evaluate_calendar_string', "
         "'number_int2', 'yminterval', 'decompose', 'oravarcharchar', "
         "'oravarcharbyte', 'oracharchar', 'oracharbyte', "
         "'orachar_to_long_with_typmod', 'orabytea_to_raw_with_typmod') "
         "or proname ~ 'reg(class|proc|procedure|oper|operator|namespace|type|role|database|config|dictionary)$' "
         "or proname ~ '^(ora_utl_|utl_)')) ";
}

