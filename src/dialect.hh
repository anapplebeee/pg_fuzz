/// @file
/// @brief PostgreSQL generator policy and dialect generator hierarchy.
///
/// Statement productions stay shared.  Dialect-specific policy is expressed
/// through the meta_generator hierarchy:
///   meta_generator -> pg_generator -> ivory_oracle_generator
///   meta_generator -> oracle_official_generator
///
/// PostgreSQL generation is the base dialect implementation; IvorySQL Oracle
/// compatibility only overrides the points where its grammar or runtime
/// semantics differ.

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

#endif