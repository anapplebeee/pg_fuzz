/// @file
/// @brief Oracle Database official-syntax generator policy.
///
/// This class is independent from ivory6_oracle_generator so Oracle official
/// syntax generation and IvorySQL Oracle compatibility generation can evolve
/// and be maintained in separate translation units.

#include "oracle_official.hh"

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

generator_kind oracle_official_generator::kind() const
{
  return generator_kind::oracle;
}

bool oracle_official_generator::include_base_families() const
{
  return false;
}

bool oracle_official_generator::oracle_mode() const
{
  return true;
}

bool oracle_official_generator::supports_oracle_family() const
{
  return true;
}

bool oracle_official_generator::supports_ivory_family() const
{
  return false;
}

bool oracle_official_generator::statement_allowed(bool oracle_ok) const
{
  return oracle_ok;
}

bool oracle_official_generator::allow_cast(sqltype *from, sqltype *to) const
{
  return cast_allowed_from_catalog(from, to, true);
}

bool oracle_official_generator::allow_coalesce(sqltype *type) const
{
  if (!type)
    return true;
  const auto nm = schema::base_type_name(type->name);
  return !(nm == "oid8" || nm == "money" || nm.compare(0, 3, "reg") == 0);
}

bool oracle_official_generator::allow_operator(const op &o) const
{
  if (o.name != "-")
    return true;
  // Oracle implicit text-to-number conversion is not reliable for arbitrary
  // text columns at run time.
  return !is_textual(o.left) && !is_textual(o.right);
}

std::string oracle_official_generator::render_column_name(const std::string &name) const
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

bool oracle_official_generator::allow_distinct_on() const
{
  return false;
}

bool oracle_official_generator::allow_truncate_options() const
{
  return false;
}

bool oracle_official_generator::allow_unlogged_table() const
{
  return false;
}

bool oracle_official_generator::allow_temp_table_as() const
{
  return false;
}

bool oracle_official_generator::allow_plpgsql_language() const
{
  return false;
}

bool oracle_official_generator::use_oracle_procedure_syntax() const
{
  return true;
}

bool oracle_official_generator::allow_multiple_merge_when() const
{
  return false;
}

bool oracle_official_generator::allow_merge_when_condition() const
{
  return false;
}

bool oracle_official_generator::allow_merge_delete_or_nothing() const
{
  return false;
}

bool oracle_official_generator::merge_avoids_all_on_columns() const
{
  return true;
}

bool oracle_official_generator::special_constant_needs_text_cast() const
{
  return true;
}

std::string oracle_official_generator::type_load_query() const
{
  // Oracle-compatible identifiers are case-folded and reject quoted
  // lower-case catalog names, so load type names unquoted.
  return "select case typnamespace when 'pg_catalog'::regnamespace then 'pg_catalog.' || typname "
         "else (select nspname from pg_namespace where oid = typnamespace) || '.' || typname end, "
         "oid, typdelim, typrelid, typelem, typarray, typtype "
         "from pg_type ";
}

std::string oracle_official_generator::routine_filter_sql() const
{
  return "and not (pronamespace = (select oid from pg_namespace where nspname = 'sys') "
         "and (proname ~ '^regexp_' or proname in ('from_tz', 'timezone', "
         "'ora_dbms_random_string', 'to_timestamp_tz', 'to_timestamp', 'to_date', "
         "'to_number', 'numtoyminterval', 'numtodsinterval', "
         "'to_yminterval', 'to_dsinterval', 'next_day', 'new_time', 'trunc', "
         "'dbms_lock_request', 'ora_dbms_scheduler_evaluate_calendar_string', "
         "'number_int2', 'yminterval') "
         "or proname ~ 'reg(class|proc|procedure|oper|operator|namespace|type|role|database|config|dictionary)$' "
         "or proname ~ '^(ora_utl_|utl_)')) ";
}

std::string oracle_official_generator::sequence_restart_clause() const
{
  return "restart start with 5";
}