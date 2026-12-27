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

struct node {
  kind type;
  std::string text;
  std::string separator;
  int min_count = 1;
  int max_count = 1;
  int percent = 50;
  std::vector<node_ptr> children;
};

node_ptr text(const std::string &value);
node_ptr seq(std::vector<node_ptr> children);
node_ptr seq(std::initializer_list<node_ptr> children);
node_ptr choice(std::vector<node_ptr> alternatives);
node_ptr choice(std::initializer_list<node_ptr> alternatives);
node_ptr optional(node_ptr child, int percent = 50);
node_ptr repeat(node_ptr child, const std::string &separator,
                int min_count, int max_count);

/// Render a grammar tree.  Alternatives, optional clauses and repetition
/// counts are sampled from SQLsmith's global random generator.
std::string render(const node_ptr &root);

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