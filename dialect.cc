/// @file
/// @brief PostgreSQL generator policy and dialect generator selection.

#include "dialect.hh"
#include "ivory_oracle.hh"
#include "oracle_official.hh"
#include "schema.hh"

#include <type_traits>

static_assert(std::is_base_of_v<meta_generator, pg_generator>,
              "pg_generator must derive from meta_generator");
static_assert(std::is_base_of_v<pg_generator, ivory_oracle_generator>,
              "ivory_oracle_generator must derive from pg_generator");
static_assert(std::is_base_of_v<meta_generator, oracle_official_generator>,
              "oracle_official_generator must derive from meta_generator");
static_assert(!std::is_base_of_v<pg_generator, oracle_official_generator>,
              "oracle_official_generator must not inherit PostgreSQL policy");

bool pg_generator::allow_cast(sqltype *from, sqltype *to) const
{
  return cast_allowed_from_catalog(from, to, false);
}

std::string pg_generator::type_load_query() const
{
  return "select case typnamespace when 'pg_catalog'::regnamespace then quote_ident(typname) "
         "else format('%I.%I', typnamespace::regnamespace, typname) end, "
         "oid, typdelim, typrelid, typelem, typarray, typtype "
         "from pg_type ";
}

std::shared_ptr<meta_generator> make_generator(generator_kind kind)
{
  switch (kind) {
  case generator_kind::pg:
    return std::make_shared<pg_generator>();
  case generator_kind::ivorysql_oracle:
    return std::make_shared<ivory_oracle_generator>();
  case generator_kind::oracle:
    return std::make_shared<oracle_official_generator>();
  }
  return std::make_shared<pg_generator>();
}