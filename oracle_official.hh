/// @file
/// @brief Oracle Database official-syntax generator.
///
/// Unlike PG and IvorySQL Oracle generators, this generator does not use
/// PostgreSQL or IvorySQL gram.y statement families as a coverage claim. It
/// emits only Oracle SQL/PLSQL families authored from Oracle Database 21c SQL
/// Language Reference categories.

#ifndef ORACLE_OFFICIAL_HH
#define ORACLE_OFFICIAL_HH

#include "meta_generator.hh"

struct oracle_official_generator : meta_generator {
  generator_kind kind() const override;
  bool include_base_families() const override;
  bool oracle_mode() const override;
  bool supports_oracle_family() const override;
  bool supports_ivory_family() const override;
  bool statement_allowed(bool oracle_ok) const override;

  bool allow_cast(sqltype *from, sqltype *to) const override;
  bool allow_coalesce(sqltype *type) const override;
  bool allow_operator(const op &o) const override;
  std::string render_column_name(const std::string &name) const override;

  bool allow_distinct_on() const override;
  bool allow_truncate_options() const override;
  bool allow_unlogged_table() const override;
  bool allow_temp_table_as() const override;
  bool allow_plpgsql_language() const override;
  bool use_oracle_procedure_syntax() const override;
  bool allow_multiple_merge_when() const override;
  bool allow_merge_when_condition() const override;
  bool allow_merge_delete_or_nothing() const override;
  bool merge_avoids_all_on_columns() const override;
  bool special_constant_needs_text_cast() const override;

  std::string type_load_query() const override;
  std::string routine_filter_sql() const override;
  std::string sequence_restart_clause() const override;
  std::string sequence_no_cycle_clause() const override {
    return "nocycle";
  }
};

#endif