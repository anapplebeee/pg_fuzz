/// @file
/// @brief Native C++ statement-family registry and extended grammar productions.

#ifndef GRAMMAR_EXT_HH
#define GRAMMAR_EXT_HH

#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

#include "builtin_catalog.hh"

struct prod;
struct scope;
struct table_ref;
struct table;

/// One registered statement family in the native SQLsmith generator.
struct statement_family {
  const char *name;
  const char *grammar_rule;
  const char *description;
  int weight;
  bool oracle_ok;
  bool (*available)(struct scope *);
  std::shared_ptr<prod> (*make)(struct scope *);
};

/// Optional metadata helpers shared by coverage output and the live runner.
/// They derive feature/risk/safety/autocommit from the family name and rule so
/// every registered family (including future additions) gets a consistent
/// classification without repeating literals in 140+ initializers.
const char *family_feature(const char *name);
const char *family_risk(const char *name);
bool family_autocommit(const char *name);
bool family_privileged(const char *name);
bool family_safe_only(const char *name);

/// Enable safe-only filtering for subsequent statement_factory() calls.
void set_safe_only(bool enabled);
bool safe_only_enabled();

/// Name and execution metadata of the most recently generated statement.
const std::string &last_statement_family();
bool last_statement_autocommit();
bool last_statement_safe_only();

/// Availability predicate for families registered only in the grammar
/// coverage catalogue (never emitted into live runs).
bool available_syntax_only(struct scope *s);
/// Standalone parser validation is active in check and only modes. Some
/// actions (notably openGauss CALL) require a live catalog, so keep those
/// parser-incompatible families excluded in both modes.
void set_parser_syntax_check_active(bool active, bool parser_only);
bool parser_syntax_check_active();
/// Syntax-only shapes with no live execution contract are eligible only in
/// parser=only, never parser=check (which must still execute the same SQL).
bool parser_only_generation_active();

std::shared_ptr<prod> native_statement_factory(struct scope *s);
/// Build a production that calls one specific built-in catalog target
/// (function, package member or standalone procedure) with its own result
/// check.  Used by the target-directed built-in sweep.
std::shared_ptr<prod> make_builtin_target_production(
    struct scope *s, const builtin_catalog::target &target,
    bool typical_inputs = false);
/// Update the execution metadata for a directly constructed production.
void set_last_statement_meta(const std::string &family, bool autocommit,
                             bool safe_only);
/// Oracle families in oracle_grammar.cc are the Oracle-compatible subset.
std::vector<statement_family> oracle_statement_families();
/// Oracle families that IvorySQL's SQL/PLiSQL grammars and built-in packages
/// actually accept. This is the only Oracle-family set emitted by the
/// ivorysql_oracle generator.
std::vector<statement_family> ivory_oracle_statement_families();
/// Complete Oracle Database official-syntax family table (existing Oracle
/// families plus Oracle-official-only additions).
std::vector<statement_family> oracle_official_statement_families();
/// Record the active scope so static Oracle expression helpers can consult the
/// live built-in catalog when deciding which packages/functions/types exist.
void oracle_set_active_scope(struct scope *s);
/// True when an Oracle family is supported by IvorySQL rather than requiring
/// the official Oracle-only generator. Used by --skip-ivory-unsupported.
bool oracle_family_ivorysql_supported(const char *name);
/// Fixed-expectation self-check families that generated mostly repeated
/// expectation noise in long runs.  Kept behind --legacy-self-check.
bool oracle_family_legacy_selfcheck(const char *name);
void set_legacy_self_check(bool enabled);
bool legacy_self_check_enabled();
std::vector<std::string> ivorysql_unsupported_family_names();
/// JSON object recording the IvorySQL support matrix decisions and the
/// legacy self-check family list; written into the run report summary.
std::string ivorysql_support_matrix_json();
void set_skip_ivory_unsupported(bool enabled);
bool skip_ivory_unsupported_enabled();
/// Include families marked unsupported by the IvorySQL support matrix in the
/// ivorysql_oracle generator (for explicitly probing known gaps).
void set_include_ivory_unsupported(bool enabled);
bool include_ivory_unsupported_enabled();
/// Override the scheduling weight of matching statement families for this
/// process.  `pattern` is either an exact family name or a prefix ending in
/// `*` (for example `oracle_*`).  Later matching rules win.
void set_family_weight_override(const std::string &pattern, int weight);
/// IvorySQL-specific gram.y extras (REPACK and WAIT, present in ora_gram.y).
std::vector<statement_family> ivory_statement_families();
std::shared_ptr<table_ref> make_table_func_ref(struct prod *p);
std::shared_ptr<table_ref> make_values_table_ref(struct prod *p);
std::shared_ptr<prod> make_delete_using_stmt(struct prod *p, struct scope *s,
                                             table *v = 0);
void dump_grammar_coverage(std::ostream &out);

#endif