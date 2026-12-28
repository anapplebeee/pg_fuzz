/// @file
/// @brief Base class for grammar productions

#include <string>
#include <vector>
#include <iostream>
#include "grammar_tree.hh"

#ifndef PROD_HH
#define PROD_HH

/// Base class for walking the AST
struct prod_visitor {
  virtual void visit(struct prod *p) = 0;
  virtual ~prod_visitor() { }
};

/// Result assertions evaluated by the host, not by SQL text inspection.
enum class result_contract_kind {
  scalar_one,             // legacy assertion: exactly one non-null cell = 1
  equivalent_counts       // two non-null, nonnegative integral counts agree
};

/// Base class for AST nodes
struct prod {
  /// Decisions taken in this production's final rendered grammar tree.
  /// Intermediate string fragments and uninstrumented AST nodes are excluded.
  grammar_tree::branch_trace syntax_decisions;
  std::string render_grammar(const grammar_tree::node_ptr &root) {
    return grammar_tree::render_traced(root, syntax_decisions);
  }
  /// Parent production that instanciated this one.  May be NULL for
  /// top-level productions.
  struct prod *pprod;
  /// Scope object to model column/table reference visibility.
  struct scope *scope;
  /// Level of this production in the AST.  0 for root node.
  int level;
  /// Number of retries in this production.  Child productions are
  /// generated speculatively and may fail.
  long retries = 0;
  /// Maximum number of retries allowed before reporting a failure to
  /// the Parent prod.
  long retry_limit = 100;
  prod(prod *parent);
  /// Newline and indent according to tree level.
  virtual void indent(std::ostream &out);
  /// Emit SQL for this production.
  virtual void out(std::ostream &out) = 0;
  /// Check with the impedance matching code whether this production
  /// has been blacklisted and throw an exception.
  virtual void match();
  /// Visitor pattern for walking the AST.  Make sure you visit all
  /// child production when deriving classes.
  virtual void accept(prod_visitor *v) { v->visit(this); }
  /// Optional result oracle.  When true, the emitted SQL must return exactly
  /// one row and one integer column equal to 1 when the engine's computed
  /// result matches the generator's independent expectation, and 0 (or NULL)
  /// otherwise.  The runner validates the returned value, not just whether
  /// the statement raised an error.
  virtual bool result_checked() const { return false; }
  virtual result_contract_kind result_contract() const {
    return result_contract_kind::scalar_one;
  }
  /// Built-in catalog target ids covered by this production, if any.  The
  /// runner records them in the evidence log so coverage_report.py can verify
  /// actual execution instead of inferring coverage from SQL tokens.
  virtual std::vector<std::string> coverage_target_ids() const { return {}; }
  /// Source-independent, structurally proven forms from this production's
  /// final SQL render. Only specifically reviewed AST classes opt in.
  virtual std::vector<std::string> rendered_rhs_forms() const { return {}; }
  /// Result check category: binary_exact, domain, state, transaction, resource,
  /// differential, none, ...
  virtual std::string check_kind() const { return ""; }
  /// True when the statement must run outside an explicit transaction block
  /// (for example CALL dbms_transaction.commit).  The runner combines this
  /// with the family-level autocommit policy.
  virtual bool requires_autocommit() const { return false; }
  /// Report a "failed to generate" error.
  virtual void fail(const char *reason);
  /// Increase the retry count and throw an exception when retry_limit
  /// is exceeded.
  void retry();
};

/// Aggregates instrumented decisions from visited nodes of the retained AST.
/// Legacy visitors that do not expose a child remain an explicit trace gap.
grammar_tree::branch_trace collect_syntax_decisions(prod &root);
namespace run_report { struct query_record; }
/// Same final retained-AST evidence attachment in the runner and CPU fixture.
void attach_syntax_decisions(run_report::query_record &record, const prod &root);

inline std::ostream& operator<<(std::ostream& s, prod& p)
{
  p.out(s); return s;
}

#endif
