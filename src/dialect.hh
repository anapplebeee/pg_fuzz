/// @file
/// @brief PostgreSQL generator policy and dialect generator hierarchy.
///
/// Statement productions stay shared.  Dialect-specific policy is expressed
/// through the meta_generator hierarchy:
///   meta_generator -> pg_generator -> pg16_generator -> pg17_generator
///     -> pg18_generator -> pg19_generator -> ivory6_oracle_generator
///   meta_generator -> oracle_official_generator
///
/// PostgreSQL generation is the base dialect implementation.  Higher server
/// versions inherit from lower version generators because newer PostgreSQL
/// releases support the older syntax; a higher version overrides only the
/// behavior it needs to change or extend.  IvorySQL 6.0 is based on
/// PostgreSQL 19, so ivory6_oracle_generator derives from pg19_generator and
/// only overrides the points where its Oracle compatibility grammar or
/// runtime semantics differ.

#ifndef DIALECT_HH
#define DIALECT_HH

#include "meta_generator.hh"

struct pg_generator : meta_generator {
  generator_kind kind() const override { return generator_kind::pg; }
  bool allow_cast(sqltype *from, sqltype *to) const override;

  bool allow_distinct_on() const override { return true; }
  bool allow_truncate_options() const override { return true; }
  bool allow_unlogged_table() const override { return true; }
  bool allow_temp_table_as() const override { return true; }
  bool allow_plpgsql_language() const override { return true; }
  bool allow_multiple_merge_when() const override { return true; }
  bool allow_merge_when_condition() const override { return true; }
  bool allow_merge_delete_or_nothing() const override { return true; }

  std::string type_load_query() const override;
};

/// PostgreSQL version families.  Higher versions inherit from lower versions:
/// pg19 -> pg18 -> pg17 -> pg16 -> pg_generator.  Newer PostgreSQL releases
/// support all older syntax, so each higher family inherits the lower family
/// policy and overrides/adds only version-specific behavior.
struct pg16_generator : pg_generator {
  std::string version_tag() const override { return "pg16"; }
};

struct pg17_generator : pg16_generator {
  std::string version_tag() const override { return "pg17"; }
};

struct pg18_generator : pg17_generator {
  std::string version_tag() const override { return "pg18"; }
};

struct pg19_generator : pg18_generator {
  std::string version_tag() const override { return "pg19"; }
};

#endif