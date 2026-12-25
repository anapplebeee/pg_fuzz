/// @file
/// @brief Native C++ statement-family registry and extended grammar productions.

#ifndef GRAMMAR_EXT_HH
#define GRAMMAR_EXT_HH

#include <iosfwd>
#include <memory>
#include <vector>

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

std::shared_ptr<prod> native_statement_factory(struct scope *s);
/// Oracle-only statement families live in oracle_grammar.cc and are appended
/// only by ivory_oracle_generator, layered on top of the PostgreSQL families.
std::vector<statement_family> oracle_statement_families();
std::shared_ptr<table_ref> make_table_func_ref(struct prod *p);
std::shared_ptr<table_ref> make_values_table_ref(struct prod *p);
std::shared_ptr<prod> make_delete_using_stmt(struct prod *p, struct scope *s,
                                             table *v = 0);
void dump_grammar_coverage(std::ostream &out);

#endif