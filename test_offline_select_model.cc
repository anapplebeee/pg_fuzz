// A test-only fixture: deliberately mutate the synthetic input to the binder.
// Uses exceptions, not assert(), so these checks are active in Release builds.
#include "offline_select_model.hh"

#include <algorithm>
#include <iostream>
#include <sstream>

using namespace offline_select_model;

namespace {
void require(bool ok, const std::string &message)
{
  if (!ok) throw std::runtime_error(message);
}

struct audit : prod_visitor {
  int roots = 0, comparisons = 0, outer_fields = 0, local_fields = 0;
  void visit(prod *node) override {
    require(node->scope && node->scope->schema, "production missing catalog");
    require(node->level == (node->pprod ? node->pprod->level + 1 : 0), "bad ancestry");
    if (dynamic_cast<bound_select *>(node)) ++roots;
    if (auto binary = dynamic_cast<bool_binop *>(node)) {
      require(binary->type == node->scope->schema->booltype, "bad binary result");
      require(binary->lhs->pprod == node && binary->rhs->pprod == node, "bad operand parent");
      if (dynamic_cast<comparison_op *>(node)) ++comparisons;
    }
    auto ref = dynamic_cast<column_reference *>(node);
    if (!ref) return;
    require(ref->type == node->scope->schema->inttype, "bad reference type");
    bool found = false;
    for (auto pair : node->scope->refs_of_type(ref->type))
      if (pair.first->ident() + "." + pair.second.name == ref->reference) found = true;
    require(found, "reference not visible");
    if (node->scope->refs.size() == 2 && ref->reference == "i.bucket") ++outer_fields;
    else ++local_fields;
  }
};

int positives = 0, negatives = 0;
void verify(family f, int n)
{
  sample_catalog cat;
  // Anonymous positions in the catalog may not select columns by accident.
  std::reverse(cat.tables.begin(), cat.tables.end());
  for (auto &t : cat.tables) std::reverse(t.columns().begin(), t.columns().end());
  scope root;
  cat.fill_scope(root);
  root.new_stmt();
  auto rng = smith::rng;
  bound_select q(nullptr, root, build(f, n));
  audit a;
  q.accept(&a);
  std::ostringstream out;
  out << q;
  require(rng == smith::rng, "offline path consumed the original RNG");
  require(root.refs.empty(), "scope leaked to parent");
  require(a.local_fields > 0, "no original column_reference production");
  const bool correlated = f == family::correlated_exists || f == family::correlated_not_exists ||
                          f == family::filtered_exists;
  const bool derived = f == family::grouped_count || f == family::derived_count;
  require(a.roots == 1 + (correlated || derived), "wrong SELECT count");
  require(a.outer_fields == int(correlated), "wrong correlated reference count");
  require((a.comparisons > 0) == (f != family::project), "missing SQLsmith binary production");
  if (correlated) require(out.str().find("b.bucket = i.bucket") != std::string::npos,
                          "incorrectly bound correlation key");
  if (derived) require(q.result.columns().back().type == &cat.bigint, "wrong COUNT type");
  if (f == family::grouped_count)
    require(q.result.columns().front().name == "bucket" &&
            q.result.columns().front().type == cat.inttype, "lost derived field");
  ++positives;
}

template<class Mutate>
void reject(const char *label, family f, const char *reason, Mutate change)
{
  sample_catalog cat;
  auto plan = build(f, has_threshold(f) ? 3 : -1);
  change(cat, plan);
  scope root;
  cat.fill_scope(root);
  root.new_stmt();
  try {
    bound_select bad(nullptr, root, plan);
    throw std::runtime_error(std::string("accepted mutation: ") + label);
  } catch (const binding_error &e) {
    require(e.what() == std::string(reason), std::string(label) + ": unexpected error: " + e.what());
    std::cout << "PASS " << label << ": " << e.what() << '\n';
    ++negatives;
  }
}
} // namespace

int main()
try {
  for (auto f : families) {
    if (has_threshold(f)) for (int n : thresholds) verify(f, n);
    else verify(f, -1);
  }
  reject("missing table", family::project, "missing sample table",
         [](sample_catalog &c, select_ast &) { c.tables.erase(c.tables.begin()); });
  reject("duplicate table", family::project, "ambiguous sample table",
         [](sample_catalog &c, select_ast &) { auto t = c.tables.front(); c.tables.push_back(t); });
  reject("renamed field", family::filter, "missing or ambiguous field",
         [](sample_catalog &c, select_ast &) { c.tables[0].columns()[1].name = "points"; });
  reject("duplicate field", family::project, "missing or ambiguous field",
         [](sample_catalog &c, select_ast &) { c.tables[0].columns().emplace_back("id", c.booltype); });
  reject("wrong field type", family::filter, "wrong field type",
         [](sample_catalog &c, select_ast &) { c.tables[0].columns()[1].type = c.booltype; });
  reject("hidden source", family::project, "invisible alias",
         [](sample_catalog &, select_ast &q) { q.project[0].field = slot::bucket; });
  reject("out-of-scope sort", family::project, "invisible alias",
         [](sample_catalog &, select_ast &q) { q.order = slot::weight; });
  reject("hidden inner alias", family::grouped_count, "invisible alias",
         [](sample_catalog &, select_ast &q) { q.group = slot::item_bucket; });
  reject("wrong derived field", family::grouped_count, "invalid derived projection",
         [](sample_catalog &, select_ast &q) { q.derived->project[0].field = slot::score; });
  reject("wrong outer type", family::correlated_exists, "wrong field type",
         [](sample_catalog &c, select_ast &) { c.tables[0].columns()[2].type = c.booltype; });
  reject("local alias replacing outer", family::correlated_exists, "missing correlation key",
         [](sample_catalog &, select_ast &q) { q.where.subquery->where.args[1].field = slot::bucket; });
  reject("missing correlated reference", family::correlated_exists, "invisible alias",
         [](sample_catalog &, select_ast &q) { q.where.subquery->where.args[1].field = slot::derived_bucket; });
  reject("wrong COUNT signature", family::derived_count, "invalid COUNT signature",
         [](sample_catalog &c, select_ast &) { c.aggregates[0].restype = c.inttype; });
  reject("absent operator", family::filter, "missing operator signature",
         [](sample_catalog &c, select_ast &) { c.index.clear(); });
  reject("wrong operator with same types", family::filter, "missing operator signature",
         [](sample_catalog &c, select_ast &) {
           c.index.clear(); op eq("=", c.inttype, c.inttype, c.booltype); c.register_operator(eq);
         });
  reject("ambiguous operator", family::filter, "ambiguous or inconsistent operator",
         [](sample_catalog &c, select_ast &) {
           op ge(">=", c.inttype, c.inttype, c.booltype); c.register_operator(ge);
         });
  reject("COUNT as int4", family::filter, "wrong comparison operand type",
         [](sample_catalog &, select_ast &q) { q.where.args[1] = expr(opcode::count); });
  reject("optional correlation", family::filtered_exists, "missing correlation key",
         [](sample_catalog &, select_ast &q) { q.where.subquery->where.kind = opcode::disjunction; });
  reject("wrong boolean input", family::null_filter, "logical operands must be boolean",
         [](sample_catalog &, select_ast &q) { q.where.args[0] = q.project[0]; });
  reject("non-boolean WHERE", family::filter, "predicate must be boolean",
         [](sample_catalog &, select_ast &q) { q.where = q.project[0]; });
  reject("join with absent ON", family::project, "no expression to bind",
         [](sample_catalog &, select_ast &q) { q.join = join_style::left; });
  reject("join with tautological key", family::project, "join lacks fixture key",
         [](sample_catalog &, select_ast &q) {
           q.join = join_style::inner;
           q.join_on = operation(opcode::eq, {field(slot::bucket), field(slot::bucket)});
         });
  reject("HAVING without group", family::project, "HAVING requires a fixture group",
         [](sample_catalog &, select_ast &q) { q.having = expr(opcode::count); });
  reject("nonboolean HAVING", family::grouped_count, "HAVING must be boolean",
         [](sample_catalog &, select_ast &q) { q.having = expr(opcode::count); });
  reject("wrong dialect NVL", family::project, "scalar choice not enabled in this profile",
         [](sample_catalog &, select_ast &q) {
           q.project[0] = operation(opcode::nvl_int, {field(slot::score), number(0)});
         });
  reject("wrong CASE argument", family::project, "invalid scalar choice type",
         [](sample_catalog &, select_ast &q) {
           q.project[0] = operation(opcode::choose_int, {number(1), number(3), number(0)});
         });
  reject("missing unique page order", family::project, "invalid ordered page",
         [](sample_catalog &, select_ast &q) {
           q.order = slot::none; q.limit = 2; q.pagination = limit_style::limit_offset;
         });
  reject("wrong dialect pagination", family::project, "invalid ordered page",
         [](sample_catalog &, select_ast &q) {
           q.profile = dialect::ivory_oracle; q.limit = 1; q.pagination = limit_style::limit_offset;
         });
  reject("CTE flag does not name subquery", family::project, "invalid CTE source",
         [](sample_catalog &, select_ast &q) { q.with_cte = true; });
  reject("outer row in non-correlated IN", family::project, "invisible alias",
         [](sample_catalog &, select_ast &q) {
           auto inner = std::make_shared<select_ast>();
           inner->from = source::buckets;
           inner->project = {field(slot::item_bucket)};
           q.where = operation(opcode::in_query, {field(slot::item_bucket)});
           q.where.subquery = inner;
         });
  reject("full join without stable sort", family::project, "full join needs a stable fixture order",
         [](sample_catalog &, select_ast &q) {
           q.join = join_style::full;
           q.join_on = operation(opcode::eq, {field(slot::bucket), field(slot::item_bucket)});
         });
  reject("window with excessive frame", family::project, "window frame outside fixture",
         [](sample_catalog &, select_ast &q) {
           expr x(opcode::moving_nonnull_count); x.number = 3; q.project.push_back(x);
         });
  reject("window with wrong aggregated type", family::project, "invalid bounded window signature",
         [](sample_catalog &c, select_ast &q) {
           c.routines.front().restype = c.inttype; q.project.push_back(expr(opcode::row_number));
         });
  reject("window on grouped source", family::grouped_count, "window needs a flat fixture projection ordered by ID",
         [](sample_catalog &, select_ast &q) { q.project.push_back(expr(opcode::row_number)); });
  require(positives == 18 && negatives == 34, "incomplete test matrix");
  std::cout << "PASS " << positives << " typed plans; " << negatives << " mutations rejected\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << "FAIL " << e.what() << '\n';
  return 1;
}
