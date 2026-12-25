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
  virtual bool supports_ivory_family() const { return false; }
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
  virtual std::string sequence_restart_clause() const {
    return "restart with 5";
  }
};

struct pg_generator : grammar_generator {
};

/// IvorySQL PostgreSQL-compatibility mode: same policy as PostgreSQL, plus
/// IvorySQL-only top-level grammar families (REPACK and WAIT).
struct ivory_pg_generator : pg_generator {
  bool supports_ivory_family() const override { return true; }
};

/// Shared cast policy used by pg_generator and the derived Oracle generator.
bool dialect_cast_allowed(sqltype *from, sqltype *to, bool oracle);

std::shared_ptr<grammar_generator> make_oracle_grammar_generator();
std::shared_ptr<grammar_generator> make_ivory_pg_grammar_generator();

#endif