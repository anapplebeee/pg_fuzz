#include "grammar_tree.hh"
#include "random.hh"

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>

namespace gt = grammar_tree;

void require(bool ok, const char *message) {
  if (!ok) throw std::runtime_error(message);
}

int main() try {
  auto root = gt::seq({
      gt::choice({gt::text("A"), gt::text("B"), gt::text("C")}),
      gt::optional(gt::text("!"), 4),
      gt::optional(gt::text("never"), 0),
      gt::repeat(gt::text("R"), ",", 0, 5)
  });
  gt::family_scope family("test_family");
  gt::configure_branch_balance(false);
  smith::rng.seed(23);
  auto plain = gt::render(root);
  auto state_after_plain = smith::rng;
  smith::rng.seed(23);
  gt::branch_trace trace;
  auto traced = gt::render_traced(root, trace);
  require(plain == traced && smith::rng == state_after_plain,
          "measurement-only trace must not alter original RNG stream");
  require(!trace.empty(), "retained trace");
  for (const auto &d : trace) {
    require(std::find(d.candidates.begin(), d.candidates.end(), d.selected) != d.candidates.end(),
            "selected outcome must exist in candidates");
    require(gt::branch_hits(d.selected) == 0, "uncommitted decision not counted");
  }
  gt::commit_rendered_branches(trace);
  require(gt::branch_hits(trace.front().selected) > 0, "accepted branch counted");

  gt::configure_branch_balance(true);
  smith::rng.seed(73);
  std::set<std::string> discovered, selected;
  for (int i=0; i<100; ++i) {
    gt::render_traced(root, trace);
    gt::choose_ast_branch("query_spec/depth=0/where",
                          {"omitted","included"}, 0, trace);
    for (const auto &d : trace) {
      discovered.insert(d.candidates.begin(), d.candidates.end());
      selected.insert(d.selected);
    }
    gt::commit_rendered_branches(trace);
  }
  require(discovered.size() == 11, "three choices, two/one optionals, three repetition buckets, two AST outcomes");
  require(selected == discovered, "coverage-driven selection hits all finite discovered outcomes");

  gt::configure_branch_balance(false);
  gt::branch_trace ast;
  require(gt::choose_ast_branch("query_spec/depth=0/where",
                                {"omitted","included"}, 1, ast) == 1,
          "original AST branch unchanged in default mode");
  require(ast.size() == 1, "explicit AST trace recorded");
  std::cout << "PASS: retained grammar tree/AST decisions, seed preservation, balanced coverage\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << "\n";
  return 1;
}
