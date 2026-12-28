/// @file
/// @brief Dialect-independent generator interface and generator selection.
///
/// Generator ownership hierarchy:
///   meta_generator
///     ├── pg_generator
///     │     ├── pg16_generator
///     │     │     └── pg17_generator
///     │     │           └── pg18_generator
///     │     │                 └── pg19_generator
///     │     │                       └── ivory6_oracle_generator
///     │     └── opengauss_generator
///     └── oracle_official_generator
///
/// Higher PostgreSQL versions inherit from lower versions because newer
/// releases keep older syntax; they override only version-specific behavior.
/// IvorySQL 6.0 is based on PostgreSQL 19, so ivory6_oracle_generator derives
/// from pg19_generator.  openGauss forked PostgreSQL 9.2 and diverged more
/// heavily, so opengauss_generator derives directly from pg_generator and
/// overrides openGauss-specific policies and grammar support.  Selection
/// uses the server version parsed from `select version()`.
///
/// meta_generator owns only cross-dialect plumbing (catalog binding, cast
/// policy dispatch and conservative defaults).  PostgreSQL policy lives in
/// pg_generator; Oracle dialect policy lives in each Oracle generator.

#ifndef META_GENERATOR_HH
#define META_GENERATOR_HH

#include <memory>
#include <string>

#include "server_version.hh"

struct sqltype;
struct op;
struct schema;

enum class generator_kind { pg, ivorysql_oracle, opengauss, oracle };

const char *generator_kind_name(generator_kind kind);
bool parse_generator_kind(const std::string &name, generator_kind &out);

struct meta_generator {
  virtual ~meta_generator() = default;

  /// The catalog that owns this generator.  Set by schema construction so
  /// cast policy can consult live pg_cast data without coupling every call
  /// site to the schema.
  const schema *bound_schema = nullptr;
  void bind_schema(const schema *s) { bound_schema = s; }

  /// Parsed `select version()` data used for versioned generator selection
  /// and for version-aware behavior inside the generator hierarchy.
  void set_server_version(const server_version_info &version) {
    server_version_ = version;
  }
  const server_version_info &server_version() const { return server_version_; }

  virtual generator_kind kind() const = 0;
  /// Version family label reported in run metadata, e.g. "pg16",
  /// "opengauss_8.0" or "ivorysql_oracle_6.0".  Generic fallback generators
  /// return the dialect kind name.
  virtual std::string version_tag() const {
    return generator_kind_name(kind());
  }
  virtual bool include_base_families() const { return true; }
  virtual bool oracle_mode() const { return false; }
  virtual bool supports_oracle_family() const { return false; }
  virtual bool supports_ivory_family() const { return false; }
  virtual bool statement_allowed(bool oracle_ok) const {
    (void)oracle_ok;
    return true;
  }
  /// Dialect-specific family gate applied on top of statement_allowed().
  virtual bool statement_family_allowed(const std::string &family) const {
    (void)family;
    return true;
  }

  virtual bool allow_cast(sqltype *from, sqltype *to) const = 0;
  /// Catalog-backed cast policy with the dialect family fallback retained
  /// only for backends that do not expose pg_cast.
  bool cast_allowed_from_catalog(sqltype *from, sqltype *to,
                                 bool oracle) const;
  virtual bool allow_coalesce(sqltype *type) const {
    (void)type;
    return true;
  }
  virtual bool allow_operator(const op &o) const {
    (void)o;
    return true;
  }
  virtual std::string render_column_name(const std::string &name) const {
    return name;
  }

  virtual bool allow_distinct_on() const { return false; }
  virtual bool allow_truncate_options() const { return false; }
  virtual bool allow_unlogged_table() const { return false; }
  virtual bool allow_temp_table_as() const { return false; }
  virtual bool allow_plpgsql_language() const { return false; }
  virtual bool use_oracle_procedure_syntax() const { return false; }
  virtual bool allow_multiple_merge_when() const { return false; }
  virtual bool allow_merge_when_condition() const { return false; }
  virtual bool allow_merge_delete_or_nothing() const { return false; }
  virtual bool merge_avoids_all_on_columns() const { return false; }
  virtual bool special_constant_needs_text_cast() const { return false; }
  virtual bool allow_analyze_options() const { return false; }
  virtual bool allow_vacuum_disable_page_skipping() const { return false; }
  virtual bool allow_event_trigger_rename() const { return false; }
  virtual bool allow_publication_truncate() const { return false; }
  virtual bool allow_create_table_am() const { return false; }
  virtual bool allow_publication_columns() const { return false; }
  virtual bool allow_publication_rename() const { return false; }
  virtual bool allow_alter_system_reset() const { return false; }
  virtual bool allow_database_allow_connections() const { return false; }
  virtual bool allow_alter_subscription_refresh() const { return false; }
  virtual bool allow_subscription_connect_option() const { return false; }
  virtual bool allow_role_superuser_options() const { return false; }
  virtual bool allow_drop_database_force() const { return false; }
  virtual bool allow_trigger_or_replace() const { return false; }
  /// PostgreSQL accepts CURRENT_USER/SESSION_USER/CURRENT_ROLE in ROLE
  /// positions where openGauss only accepts a RoleId identifier.
  virtual bool allow_role_spec_keywords() const { return false; }
  /// openGauss gram.y does not accept SCHEMAS in ALTER DEFAULT PRIVILEGES.
  virtual bool allow_default_privileges_on_schemas() const { return false; }
  /// PostgreSQL DISCARD SEQUENCES is absent from openGauss.
  virtual bool allow_discard_sequences() const { return false; }
  /// openGauss CREATE EXTENSION has no CASCADE clause.
  virtual bool allow_extension_cascade() const { return false; }
  /// openGauss rejects REFRESH MATERIALIZED VIEW ... WITH NO DATA.
  virtual bool allow_refresh_matview_with_no_data() const { return false; }
  /// openGauss window frames only support ROWS and RANGE, not GROUPS.
  virtual bool allow_window_frame_groups() const { return false; }
  /// openGauss's scanner rejects out-of-range float literals (for example
  /// 1e400) at lex time, so callers must avoid PostgreSQL-only failure values.
  virtual bool allow_float_overflow_literal() const { return false; }
  /// openGauss CREATE USER MAPPING has no IF NOT EXISTS clause.
  virtual bool allow_user_mapping_if_not_exists() const { return false; }
  /// PostgreSQL supports CREATE SUBSCRIPTION ... create_slot = false;
  /// openGauss 9.2-derived subscription options do not.
  virtual bool allow_subscription_create_slot_option() const { return false; }
  /// openGauss rejects RLS policies FOR INSERT (and MERGE) in gram.y.
  virtual bool allow_insert_policy() const { return false; }
  /// openGauss requires an explicit PASSWORD clause when creating roles,
  /// users and groups; omitting it fails with "The password could not be NULL".
  virtual bool role_requires_password() const { return false; }
  /// openGauss CREATE TRIGGER uses EXECUTE PROCEDURE instead of the
  /// PostgreSQL EXECUTE FUNCTION spelling.
  virtual bool trigger_uses_execute_procedure() const { return false; }
  /// openGauss has no FETCH FIRST ... WITH TIES clause.
  virtual bool allow_fetch_with_ties() const { return true; }
  /// openGauss 507 parser rejects FROM ... LATERAL (subquery ...).
  virtual bool allow_lateral_subquery() const { return true; }
  /// openGauss rejects CREATE/REFRESH MATERIALIZED VIEW ... WITH NO DATA.
  virtual bool allow_matview_with_no_data() const { return true; }
  /// openGauss ALTER SEQUENCE only supports MAXVALUE, CACHE and OWNER.
  virtual bool allow_full_alter_sequence_options() const { return true; }
  /// openGauss exposes system schemas (snapshot, dbe_*, db4ai, ...) whose
  /// tables must not enter the random user-table pool.
  virtual bool exclude_system_schema_table(const std::string &schema) const {
    (void)schema;
    return false;
  }
  /// Catalog types that exist on the server but cannot be used in ordinary
  /// user SQL on this dialect (for example openGauss unsigned types in
  /// non-B-format databases).
  virtual bool exclude_catalog_type(const std::string &name) const {
    (void)name;
    return false;
  }
  /// openGauss 9.2-based pg_attribute has attidentity but not attgenerated.
  virtual bool supports_attgenerated_column() const { return true; }
  /// openGauss stores package members in pg_proc with propackage=true.
  virtual bool excludes_package_owned_routines() const { return false; }
  /// Older PostgreSQL forks (e.g. openGauss 9.2-based builds) do not
  /// support LATERAL function scans or WITH ORDINALITY in catalog queries.
  virtual bool supports_lateral_unnest() const { return true; }
  virtual bool supports_unnest_with_ordinality() const { return true; }

  virtual std::string type_load_query() const = 0;
  virtual std::string routine_filter_sql() const { return ""; }
  virtual std::string sequence_restart_clause() const {
    return "restart with 5";
  }
  virtual std::string sequence_no_cycle_clause() const {
    return "no cycle";
  }

private:
  server_version_info server_version_;
};

/// Shared cast policy used by pg_generator and the Oracle generators.
bool dialect_cast_allowed(sqltype *from, sqltype *to, bool oracle);

/// Factory selecting a versioned generator from `select version()` info.
/// `pg` dispatches to pg19/pg18/pg17/pg16 (older/unknown major falls back to
/// pg16); other kinds ignore the version for dispatch but still receive it.
std::shared_ptr<meta_generator> make_generator(generator_kind kind,
                                               const server_version_info &version);

#endif