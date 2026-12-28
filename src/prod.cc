#include <set>
/// @file
/// @brief Base class for grammar productions
#include <typeinfo>
#include <stdexcept>
#include "prod.hh"
#include "run_report.hh"
#include "impedance.hh"

prod::prod(struct prod *parent)
  : pprod(parent)
{
    if (parent) {
      level = parent->level + 1;
      scope = parent->scope;
    } else {
      scope = 0;
      level = 0;
    }
}

void prod::indent(std::ostream &out)
{
  out << std::endl;
  for (int i = 0; i < level; i++)
    out << "  ";
}

void prod::retry()
{
  impedance::retry(this);
  if (retries++ <= retry_limit)
    return;
  
  impedance::limit(this);
  throw std::runtime_error(std::string("excessive retries in ")
			   + typeid(*this).name());
}

void prod::match()
{
  if (!impedance::matched(this))
    throw std::runtime_error("impedance mismatch");
}

void prod::fail(const char *reason)
{
  impedance::fail(this);
  throw std::runtime_error(reason);
}


grammar_tree::branch_trace collect_syntax_decisions(prod &root)
{
  struct visitor : prod_visitor {
    std::set<prod *> seen;
    grammar_tree::branch_trace trace;
    void visit(prod *p) override {
      if (!p || !seen.insert(p).second)
        return;
      trace.insert(trace.end(), p->syntax_decisions.begin(), p->syntax_decisions.end());
    }
  } v;
  root.accept(&v);
  return v.trace;
}

void attach_syntax_decisions(run_report::query_record &rec, const prod &gen)
{
  std::set<std::string> selected, candidates;
  for (const auto &event : gen.syntax_decisions) {
    selected.insert(event.selected);
    candidates.insert(event.candidates.begin(), event.candidates.end());
  }
  rec.syntax_selected.assign(selected.begin(), selected.end());
  rec.syntax_candidates.assign(candidates.begin(), candidates.end());
  if (rec.family == "select_query")
    rec.native_rhs_forms = gen.rendered_rhs_forms();
}
