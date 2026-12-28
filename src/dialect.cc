/// @file
/// @brief PostgreSQL generator policy and dialect generator selection.

#include "dialect.hh"
#include "ivory_oracle.hh"
#include "opengauss.hh"
#include "oracle_official.hh"
#include "schema.hh"

#include <type_traits>

static_assert(std::is_base_of_v<meta_generator, pg_generator>,
              "pg_generator must derive from meta_generator");
static_assert(std::is_base_of_v<pg_generator, pg16_generator>,
              "pg16_generator must derive from pg_generator");
static_assert(std::is_base_of_v<pg16_generator, pg17_generator>,
              "pg17_generator must derive from pg16_generator");
static_assert(std::is_base_of_v<pg17_generator, pg18_generator>,
              "pg18_generator must derive from pg17_generator");
static_assert(std::is_base_of_v<pg18_generator, pg19_generator>,
              "pg19_generator must derive from pg18_generator");
static_assert(std::is_base_of_v<pg19_generator, ivory6_oracle_generator>,
              "ivory6_oracle_generator must derive from pg19_generator");
static_assert(std::is_base_of_v<pg_generator, opengauss_generator>,
              "opengauss_generator must derive from pg_generator");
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

std::shared_ptr<meta_generator> make_generator(generator_kind kind,
                                               const server_version_info &version)
{
  std::shared_ptr<meta_generator> generator;
  switch (kind) {
  case generator_kind::pg:
    switch (select_pg_generator_version(version)) {
    case pg_generator_version::pg19:
      generator = std::make_shared<pg19_generator>();
      break;
    case pg_generator_version::pg18:
      generator = std::make_shared<pg18_generator>();
      break;
    case pg_generator_version::pg17:
      generator = std::make_shared<pg17_generator>();
      break;
    case pg_generator_version::pg16:
      generator = std::make_shared<pg16_generator>();
      break;
    case pg_generator_version::generic:
      generator = std::make_shared<pg_generator>();
      break;
    }
    break;
  case generator_kind::ivorysql_oracle:
    generator = std::make_shared<ivory6_oracle_generator>();
    break;
  case generator_kind::opengauss:
    generator = std::make_shared<opengauss_generator>();
    break;
  case generator_kind::oracle:
    generator = std::make_shared<oracle_official_generator>();
    break;
  }
  if (!generator)
    generator = std::make_shared<pg_generator>();
  generator->set_server_version(version);
  return generator;
}