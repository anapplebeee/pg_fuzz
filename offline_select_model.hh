// Private model shared by the native offline entry point and its C++ tests.
// No source names, schemas or expressions are accepted from the command line.
#ifndef SQLSMITH_OFFLINE_SELECT_MODEL_HH
#define SQLSMITH_OFFLINE_SELECT_MODEL_HH

#include "schema.hh"
#include "expr.hh"
#include <array>
#include <cstdint>
#include <stdexcept>
#include <initializer_list>

namespace offline_select_model {

enum class slot { none, item_id, score, item_bucket, bucket, weight, derived_bucket };
enum class source { items, buckets, derived };
enum class dialect { postgres, ivory_oracle };
enum class join_style { none, inner, left, full };
enum class set_style { union_distinct, union_all, intersect_distinct, intersect_all, except_distinct, except_all };
enum class limit_style { none, limit_offset, offset_fetch };
enum class opcode { none, field, number, gte, eq, conjunction, disjunction, is_null, not_true, lnnvl,
                    exists, not_exists, in_query, not_in_query, count, choose_int, coalesce_int, nvl_int, nullif_int, row_number, moving_nonnull_count };
enum class family { project, filter, null_filter, derived_count, grouped_count,
                    correlated_exists, correlated_not_exists, filtered_exists };
const std::array<family, 8> families{{
  family::project, family::filter, family::null_filter, family::derived_count,
  family::grouped_count, family::correlated_exists, family::correlated_not_exists,
  family::filtered_exists
}};
const std::array<int, 3> thresholds{{0, 3, 7}};

struct select_ast;

struct expr {
  opcode kind;
  slot field;
  int number;
  std::vector<expr> args;
  std::shared_ptr<select_ast> subquery;
  explicit expr(opcode k = opcode::none) : kind(k), field(slot::none), number(0) {}
};

struct select_ast {
  source from = source::items;
  std::shared_ptr<select_ast> derived;
  std::vector<expr> project;
  expr where, join_on, having;
  dialect profile = dialect::postgres;
  join_style join = join_style::none;
  limit_style pagination = limit_style::none;
  int offset = 0, limit = 0;
  bool distinct = false, with_cte = false;
  slot group = slot::none;
  slot order = slot::none, secondary_order = slot::none;
};

const char *name(family f);
bool has_threshold(family f);
expr field(slot col);
expr number(int n);
expr operation(opcode kind, std::initializer_list<expr> args);
select_ast build(family f, int bound);
const char *label(opcode operation);
const char *label(set_style operation);
std::uint64_t next_sample(std::uint64_t &state);

struct binding_error : std::logic_error {
  using std::logic_error::logic_error;
};

// The SQLsmith catalog stores non-owning pointers. This object owns the types;
// never copy or relocate it while any scope or production is using them.
struct sample_catalog final : schema {
  sqltype integer{"int4"}, bigint{"int8"}, boolean{"bool"};
  sample_catalog();
  sample_catalog(const sample_catalog &) = delete;
  sample_catalog &operator=(const sample_catalog &) = delete;
  std::string quote_name(const std::string &id) override { return id; }
};

class bound_select final : public prod {
  ::scope visible;
  std::shared_ptr<bound_select> derived;
  std::shared_ptr<aliased_relation> alias, joined;
  std::string table_name, joined_table_name;
  std::vector<std::shared_ptr<value_expr>> projections;
  std::shared_ptr<value_expr> predicate, group_by, order_by, secondary_order, join_condition, having_condition;
  join_style join;
  dialect profile;
  limit_style pagination;
  int offset, limit;
  bool distinct, with_cte;
  std::shared_ptr<aliased_relation> table_alias(source, std::string &name);
  std::shared_ptr<value_expr> bind_expr(prod *parent, const expr &e);
public:
  relation result;
  bound_select(prod *parent, ::scope &outer, const select_ast &q, bool correlated = false);
  bound_select(const bound_select &) = delete;
  bound_select &operator=(const bound_select &) = delete;
  void out(std::ostream &stream) override;
  void accept(prod_visitor *visitor) override;
};
// Compound queries only combine the two closed one-column, int4 fixture projections.
class bound_set final : public prod {
  set_style mode;
  bound_select left, right;
public:
  bound_set(::scope &outer, set_style kind, const select_ast &lhs, const select_ast &rhs);
  void out(std::ostream &stream) override;
  void accept(prod_visitor *visitor) override;
};
} // namespace offline_select_model
#endif
