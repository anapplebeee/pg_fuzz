/// @file
/// @brief Directed high-risk scenario/lifecycle productions.
///
/// Kept separate from grammar_ext.cc and oracle_grammar.cc so long-lived
/// lifecycle scenarios do not inflate the statement-family tables.

#ifndef SCENARIO_PRODS_HH
#define SCENARIO_PRODS_HH

#include <memory>

struct prod;
struct scope;

namespace scenario_prods {

bool count_oracle_available(struct scope *s);
std::shared_ptr<prod> make_select_norec_count(struct scope *s);
std::shared_ptr<prod> make_select_tlp_count(struct scope *s);

std::shared_ptr<prod> make_select_typed_literal(struct scope *s);
std::shared_ptr<prod> make_select_array_constructor(struct scope *s);
std::shared_ptr<prod> make_do_plpgsql_lifecycle(struct scope *s);
std::shared_ptr<prod> make_create_dependency_lifecycle(struct scope *s);
std::shared_ptr<prod> make_oracle_lob_raw_type_lifecycle(struct scope *s);

} // namespace scenario_prods

#endif