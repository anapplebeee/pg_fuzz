/// @file
/// @brief openGauss generator policy, derived from pg_generator.
///
/// openGauss forked PostgreSQL 9.2 and kept the PostgreSQL-compatible catalog
/// and statement families, but diverged in parser grammar, catalog columns
/// and runtime behavior more than IvorySQL does.  It therefore derives
/// directly from pg_generator and overrides only its own differences.

#ifndef OPENGAUSS_HH
#define OPENGAUSS_HH

#include <string>
#include <vector>

#include "dialect.hh"
#include "grammar_ext.hh"

/// True when a shared PostgreSQL base family is accepted by openGauss'
/// gram.y and can be emitted without PostgreSQL-only syntax.
bool opengauss_family_allowed(const std::string &family);

/// openGauss-specific statement families derived from openGauss gram.y
/// top-level `stmt:` productions (packages, procedures, synonyms, policies,
/// resource objects, split DROP statements and syntax-only registrations).
std::vector<statement_family> opengauss_statement_families();

/// Map a shared family's PostgreSQL grammar rule to openGauss' equivalent
/// top-level `stmt:` production name where it differs.
std::string opengauss_grammar_rule(const std::string &family,
                                   const std::string &pg_rule);

struct opengauss_generator : pg_generator {
  generator_kind kind() const override;
  std::string version_tag() const override;
  bool statement_family_allowed(const std::string &family) const override;

  /// openGauss MERGE accepts one WHEN MATCHED UPDATE or WHEN NOT MATCHED INSERT
/// clause without an AND condition (openGauss uses a trailing WHERE instead).
  bool allow_multiple_merge_when() const override { return false; }
  bool allow_merge_when_condition() const override { return false; }
  bool allow_merge_delete_or_nothing() const override { return false; }

  bool allow_analyze_options() const override { return false; }
  bool allow_vacuum_disable_page_skipping() const override { return false; }
  bool allow_event_trigger_rename() const override { return false; }
  bool allow_publication_truncate() const override { return false; }
  bool allow_create_table_am() const override { return false; }
  bool allow_publication_columns() const override { return false; }
  bool allow_publication_rename() const override { return false; }
  bool allow_alter_system_reset() const override { return false; }
  bool allow_database_allow_connections() const override { return false; }
  bool allow_alter_subscription_refresh() const override { return false; }
  bool allow_subscription_connect_option() const override { return false; }
  bool allow_role_superuser_options() const override { return false; }
  bool allow_drop_database_force() const override { return false; }
  bool allow_trigger_or_replace() const override { return false; }
  bool allow_role_spec_keywords() const override { return false; }
  bool allow_default_privileges_on_schemas() const override { return false; }
  bool allow_discard_sequences() const override { return false; }
  bool allow_extension_cascade() const override { return false; }
  bool allow_refresh_matview_with_no_data() const override { return false; }
  bool allow_window_frame_groups() const override { return false; }
  bool allow_float_overflow_literal() const override { return false; }
  bool allow_user_mapping_if_not_exists() const override { return false; }
  bool allow_subscription_create_slot_option() const override { return false; }
  bool allow_insert_policy() const override { return false; }
  bool role_requires_password() const override { return true; }
  bool trigger_uses_execute_procedure() const override { return true; }
  bool allow_fetch_with_ties() const override { return false; }
  bool allow_lateral_subquery() const override { return false; }
  bool allow_matview_with_no_data() const override { return false; }
  bool allow_full_alter_sequence_options() const override { return false; }
  bool exclude_system_schema_table(const std::string &schema) const override;
  bool exclude_catalog_type(const std::string &name) const override;

  /// openGauss 9.2-based pg_attribute has attidentity but not attgenerated.
  bool supports_attgenerated_column() const override { return false; }
  /// openGauss stores package members in pg_proc with propackage=true.
  bool excludes_package_owned_routines() const override { return true; }
  /// openGauss is PostgreSQL 9.2-based: no LATERAL function scans and no
  /// WITH ORDINALITY in catalog metadata queries.
  bool supports_lateral_unnest() const override { return false; }
  bool supports_unnest_with_ordinality() const override { return false; }

  std::string type_load_query() const override;
  std::string routine_filter_sql() const override;
  std::string render_column_name(const std::string &name) const override;
};

#endif