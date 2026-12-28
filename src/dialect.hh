/// @file
/// @brief PostgreSQL generator policy and dialect generator hierarchy.
///
/// Statement productions stay shared.  Dialect-specific policy is expressed
/// through the meta_generator hierarchy:
///   meta_generator -> pg_generator -> pg16_generator -> pg17_generator
///     -> pg18_generator -> pg19_generator -> ivory6_oracle_generator
///   meta_generator -> pg_generator -> opengauss_generator
///   meta_generator -> oracle_official_generator
///
/// PostgreSQL generation is the base dialect implementation.  Higher server
/// versions inherit from lower version generators because newer PostgreSQL
/// releases support the older syntax; a higher version overrides only the
/// behavior it needs to change or extend.  IvorySQL 6.0 is based on
/// PostgreSQL 19, so ivory6_oracle_generator derives from pg19_generator and
/// only overrides the points where its Oracle compatibility grammar or
/// runtime semantics differ.  openGauss forked PostgreSQL 9.2 and has a much
/// larger divergence, so opengauss_generator derives directly from
/// pg_generator and overrides its own grammar/catalog policy.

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
  bool allow_analyze_options() const override { return true; }
  bool allow_vacuum_disable_page_skipping() const override { return true; }
  bool allow_event_trigger_rename() const override { return true; }
  bool allow_publication_truncate() const override { return true; }
  bool allow_create_table_am() const override { return true; }
  bool allow_publication_columns() const override { return true; }
  bool allow_publication_rename() const override { return true; }
  bool allow_alter_system_reset() const override { return true; }
  bool allow_database_allow_connections() const override { return true; }
  bool allow_alter_subscription_refresh() const override { return true; }
  bool allow_subscription_connect_option() const override { return true; }
  bool allow_role_superuser_options() const override { return true; }
  bool allow_drop_database_force() const override { return true; }
  bool allow_trigger_or_replace() const override { return true; }
  bool allow_role_spec_keywords() const override { return true; }
  bool allow_default_privileges_on_schemas() const override { return true; }
  bool allow_discard_sequences() const override { return true; }
  bool allow_extension_cascade() const override { return true; }
  bool allow_refresh_matview_with_no_data() const override { return true; }
  bool allow_window_frame_groups() const override { return true; }
  bool allow_float_overflow_literal() const override { return true; }
  bool allow_user_mapping_if_not_exists() const override { return true; }
  bool allow_subscription_create_slot_option() const override { return true; }
  bool allow_insert_policy() const override { return true; }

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