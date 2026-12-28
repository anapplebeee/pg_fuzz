/// @file
/// @brief Cross-dialect generator plumbing and generator selection.

#include "meta_generator.hh"

#include "schema.hh"

#include <initializer_list>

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

} // namespace

bool dialect_cast_allowed(sqltype *from, sqltype *to, bool oracle)
{
  return can_cast(from, to, oracle);
}

bool meta_generator::cast_allowed_from_catalog(sqltype *from, sqltype *to,
                                               bool oracle) const
{
  if (bound_schema && bound_schema->cast_catalog_loaded) {
    // IvorySQL Oracle mode rejects an explicit timestamptz -> timestamp cast
    // even though the underlying PostgreSQL catalog exposes the cast.
    if (oracle) {
      string fn = schema::base_type_name(from ? from->name : "");
      string tn = schema::base_type_name(to ? to->name : "");
      if (fn == "timestamptz" && tn == "timestamp")
        return false;
    }
    return bound_schema->catalog_cast_allowed(from, to);
  }
  return dialect_cast_allowed(from, to, oracle);
}

const char *generator_kind_name(generator_kind kind)
{
  switch (kind) {
  case generator_kind::pg:
    return "pg";
  case generator_kind::ivorysql_oracle:
    return "ivorysql_oracle";
  case generator_kind::opengauss:
    return "opengauss";
  case generator_kind::oracle:
    return "oracle";
  }
  return "pg";
}

bool parse_generator_kind(const std::string &name, generator_kind &out)
{
  if (name == "pg") {
    out = generator_kind::pg;
    return true;
  }
  if (name == "ivorysql_oracle") {
    out = generator_kind::ivorysql_oracle;
    return true;
  }
  if (name == "opengauss") {
    out = generator_kind::opengauss;
    return true;
  }
  if (name == "oracle") {
    out = generator_kind::oracle;
    return true;
  }
  return false;
}