/// @file
/// @brief Random grammar-production tree shared by native statement families.
///
/// SQLsmith's original core generates statements by recursively composing
/// grammar-production objects.  The dialect extensions historically assembled
/// SQL with literal strings.  This module provides the same recursive
/// composition model for those extensions: a statement family describes a
/// grammar tree made of sequence, choice, optional, repetition and terminal
/// nodes, and the tree is sampled once to produce the final SQL text.

#ifndef GRAMMAR_TREE_HH
#define GRAMMAR_TREE_HH

#include <initializer_list>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace grammar_tree {

struct node;
using node_ptr = std::shared_ptr<node>;

enum class kind {
  terminal,   // literal keyword / punctuation / pre-generated token
  sequence,   // ordered concatenation of child productions
  choice,     // uniformly choose one child production
  optional,   // emit child with probability `percent`
  repetition, // emit child [min_count, max_count] times with separator
};

// C++17-compatible call-site provenance on GCC/Clang. Other compilers
// fall back to structural paths. Scope IDs to the exact build/version.
#if defined(__GNUC__) || defined(__clang__)
#define PGFUZZ_TREE_SITE_ARGS const char *file = __builtin_FILE(), int line = __builtin_LINE()
#else
#define PGFUZZ_TREE_SITE_ARGS const char *file = "", int line = 0
#endif

struct branch_decision {
  std::vector<std::string> candidates;
  std::string selected;
};
using branch_trace = std::vector<branch_decision>;

struct node {
  kind type;
  std::string site;
  std::string text;
  std::string separator;
  int min_count = 1;
  int max_count = 1;
  int percent = 50;
  std::vector<node_ptr> children;
};

node_ptr text(const std::string &value, PGFUZZ_TREE_SITE_ARGS);
node_ptr seq(std::vector<node_ptr> children, PGFUZZ_TREE_SITE_ARGS);
node_ptr seq(std::initializer_list<node_ptr> children, PGFUZZ_TREE_SITE_ARGS);
node_ptr choice(std::vector<node_ptr> alternatives, PGFUZZ_TREE_SITE_ARGS);
node_ptr choice(std::initializer_list<node_ptr> alternatives, PGFUZZ_TREE_SITE_ARGS);
node_ptr optional(node_ptr child, int percent = 50, PGFUZZ_TREE_SITE_ARGS);
node_ptr repeat(node_ptr child, const std::string &separator,
                int min_count, int max_count, PGFUZZ_TREE_SITE_ARGS);
#undef PGFUZZ_TREE_SITE_ARGS

/// Render a grammar tree.  Alternatives, optional clauses and repetition
/// counts are sampled from SQLsmith's global random generator.
std::string render(const node_ptr &root);

// Trace an actual final rendered tree. Plain render() remains for intermediate
// string fragments: their decisions cannot be attributed to emitted SQL.
std::string render_traced(const node_ptr &root, branch_trace &trace);

// Family scope is set while a candidate native statement is constructed;
// only accepted candidates commit hit counts, so rejected shapes do not
// falsely influence branch coverage.
class family_scope {
public:
  explicit family_scope(const std::string &family);
  ~family_scope();
private:
  std::string previous_;
};
void configure_branch_balance(bool enabled);
void commit_rendered_branches(const branch_trace &trace);
// Explicit decision in the original typed AST. The default selection is
// computed by the original caller so disabled balance preserves its RNG.
int choose_ast_branch(const std::string &site,
                      const std::vector<std::string> &labels,
                      int default_index, branch_trace &trace);

std::uint64_t branch_hits(const std::string &id);

// Random terminal helpers used by grammar trees and their constructors.
int random_int(int low, int high);
bool probability(int percent);
std::string random_suffix();
std::string identifier(const std::string &prefix, int max_length = 63);
std::string quoted_text(int min_length = 1, int max_length = 16,
                        bool allow_empty = true);
std::string int_literal(int low, int high);
std::string bool_literal();

} // namespace grammar_tree

#endif