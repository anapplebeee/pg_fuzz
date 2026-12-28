/// @file
/// @brief IvorySQL 6.0 Oracle compatibility generator, derived from
/// pg19_generator (IvorySQL 6.0 is based on PostgreSQL 19).

#ifndef IVORY_ORACLE_HH
#define IVORY_ORACLE_HH

#include "dialect.hh"

struct ivory6_oracle_generator : pg19_generator {
  generator_kind kind() const override { return generator_kind::ivorysql_oracle; }
  std::string version_tag() const override {
    const auto &v = server_version();
    if (v.has_ivorysql())
      return "ivorysql_oracle_" + std::to_string(v.ivorysql_major) + "." +
             std::to_string(v.ivorysql_minor);
    return "ivorysql_oracle";
  }
  bool oracle_mode() const override { return true; }
  bool supports_oracle_family() const override { return true; }
  bool supports_ivory_family() const override { return true; }
  bool statement_allowed(bool oracle_ok) const override { return oracle_ok; }

  bool allow_cast(sqltype *from, sqltype *to) const override;
  bool allow_coalesce(sqltype *type) const override;
  bool allow_operator(const op &o) const override;
  std::string render_column_name(const std::string &name) const override;

  bool allow_distinct_on() const override { return false; }
  bool allow_truncate_options() const override { return false; }
  bool allow_unlogged_table() const override { return false; }
  bool allow_temp_table_as() const override { return false; }
  bool allow_plpgsql_language() const override { return false; }
  bool use_oracle_procedure_syntax() const override { return true; }
  bool allow_multiple_merge_when() const override { return false; }
  bool allow_merge_when_condition() const override { return false; }
  bool allow_merge_delete_or_nothing() const override { return false; }
  bool merge_avoids_all_on_columns() const override { return true; }
  bool special_constant_needs_text_cast() const override { return true; }

  std::string type_load_query() const override;
  std::string routine_filter_sql() const override;
  std::string sequence_restart_clause() const override {
    return "restart start with 5";
  }
  std::string sequence_no_cycle_clause() const override {
    return "nocycle";
  }
};

#endif