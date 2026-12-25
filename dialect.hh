/// @file
/// @brief Dialect generators: PostgreSQL base and IvorySQL Oracle override.
///
/// Statement productions stay shared.  Dialect-specific policy is expressed
/// through this small hierarchy so PostgreSQL generation remains the base
/// implementation and IvorySQL Oracle compatibility only overrides the points
/// where its grammar or runtime semantics differ.

#ifndef DIALECT_HH
#define DIALECT_HH

#include <memory>
#include <string>

struct sqltype;
struct op;

struct grammar_generator {
  virtual ~grammar_generator() { }

  virtual bool oracle_mode() const { return false; }
  virtual bool supports_oracle_family() const { return false; }
  virtual bool statement_allowed(bool oracle_ok) const { return true; }

  virtual bool allow_cast(sqltype *from, sqltype *to) const;
  virtual bool allow_coalesce(sqltype *type) const { (void)type; return true; }
  virtual bool allow_operator(const op &o) const { (void)o; return true; }
  virtual std::string render_column_name(const std::string &name) const {
    return name;
  }

  virtual bool allow_distinct_on() const { return true; }
  virtual bool allow_truncate_options() const { return true; }
  virtual bool allow_unlogged_table() const { return true; }
  virtual bool allow_temp_table_as() const { return true; }
  virtual bool allow_plpgsql_language() const { return true; }
  virtual bool use_oracle_procedure_syntax() const { return false; }
  virtual bool allow_multiple_merge_when() const { return true; }
  virtual bool allow_merge_when_condition() const { return true; }
  virtual bool allow_merge_delete_or_nothing() const { return true; }
  virtual bool merge_avoids_all_on_columns() const { return false; }
  virtual bool special_constant_needs_text_cast() const { return false; }

  virtual std::string type_load_query() const;
  virtual std::string routine_filter_sql() const { return ""; }
  virtual std::string session_setup_sql() const { return ""; }
};

struct pg_generator : grammar_generator {
};

struct ivory_oracle_generator : pg_generator {
  bool oracle_mode() const override { return true; }
  bool supports_oracle_family() const override { return true; }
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
  std::string session_setup_sql() const override;
};

std::shared_ptr<grammar_generator> make_grammar_generator();

#endif