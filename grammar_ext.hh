/// @file
/// @brief Native C++ statement-family registry and extended grammar productions.

#ifndef GRAMMAR_EXT_HH
#define GRAMMAR_EXT_HH

#include <iosfwd>
#include <memory>

struct prod;
struct scope;
struct table_ref;
struct table;

std::shared_ptr<prod> native_statement_factory(struct scope *s);
std::shared_ptr<table_ref> make_table_func_ref(struct prod *p);
std::shared_ptr<table_ref> make_values_table_ref(struct prod *p);
std::shared_ptr<prod> make_delete_using_stmt(struct prod *p, struct scope *s,
                                             table *v = 0);
void dump_grammar_coverage(std::ostream &out);

#endif