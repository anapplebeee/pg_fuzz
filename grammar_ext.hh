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

std::shared_ptr<prod> native_statement_factory(struct scope *s);
/// Oracle-only statement families live in oracle_grammar.cc and are appended
/// only by ivory_oracle_generator, layered on top of the PostgreSQL families.
std::vector<statement_family> oracle_statement_families();
/// IvorySQL PostgreSQL-compatibility mode extras (REPACK and WAIT).
std::vector<statement_family> ivory_statement_families();
std::shared_ptr<table_ref> make_table_func_ref(struct prod *p);
std::shared_ptr<table_ref> make_values_table_ref(struct prod *p);
std::shared_ptr<prod> make_delete_using_stmt(struct prod *p, struct scope *s,
                                             table *v = 0);
void dump_grammar_coverage(std::ostream &out);

#endif