/// @file
/// @brief Dialect-independent generator interface and generator selection.
///
/// Generator ownership hierarchy:
///   meta_generator
///     ├── pg_generator ── ivory_oracle_generator
///     └── oracle_official_generator
///
/// meta_generator owns only cross-dialect plumbing (catalog binding, cast
/// policy dispatch and conservative defaults).  PostgreSQL policy lives in
/// pg_generator; Oracle dialect policy lives in each Oracle generator.

#ifndef META_GENERATOR_HH
#define META_GENERATOR_HH

#include <memory>
#include <string>

struct sqltype;
struct op;
struct schema;

enum class generator_kind { pg, ivorysql_oracle, oracle };

const char *generator_kind_name(generator_kind kind);
bool parse_generator_kind(const std::string &name, generator_kind &out);

struct meta_generator {
  virtual ~meta_generator() = default;

  /// The catalog that owns this generator.  Set by schema construction so
  /// cast policy can consult live pg_cast data without coupling every call
  /// site to the schema.
  const schema *bound_schema = nullptr;
  void bind_schema(const schema *s) { bound_schema = s; }

  virtual generator_kind kind() const = 0;
  virtual bool include_base_families() const { return true; }
  virtual bool oracle_mode() const { return false; }
  virtual bool supports_oracle_family() const { return false; }
  virtual bool supports_ivory_family() const { return false; }
  virtual bool statement_allowed(bool oracle_ok) const {
    (void)oracle_ok;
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

  virtual std::string type_load_query() const = 0;
  virtual std::string routine_filter_sql() const { return ""; }
  virtual std::string sequence_restart_clause() const {
    return "restart with 5";
  }
  virtual std::string sequence_no_cycle_clause() const {
    return "no cycle";
  }
};

/// Shared cast policy used by pg_generator and the Oracle generators.
bool dialect_cast_allowed(sqltype *from, sqltype *to, bool oracle);

std::shared_ptr<meta_generator> make_generator(generator_kind kind);

#endif