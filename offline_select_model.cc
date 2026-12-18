// Closed SELECT plans lowered to SQLsmith scopes, relations and expressions.
#include "offline_select_model.hh"

#include <algorithm>
#include <utility>

namespace offline_select_model {

std::uint64_t next_sample(std::uint64_t &state)
{
  // SplitMix64: deterministic arithmetic on fixed-width unsigned integers.
  std::uint64_t z = (state += UINT64_C(0x9e3779b97f4a7c15));
  z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
  return z ^ (z >> 31);
}

const char *name(family f)
{
  switch (f) {
  case family::project: return "project";
  case family::filter: return "filter";
  case family::null_filter: return "null_inclusive_filter";
  case family::derived_count: return "derived_count";
  case family::grouped_count: return "derived_group_count";
  case family::correlated_exists: return "correlated_exists";
  case family::correlated_not_exists: return "correlated_not_exists";
  case family::filtered_exists: return "correlated_exists_filtered";
  }
  throw std::logic_error("unknown offline structure");
}

bool has_threshold(family f)
{
  return f == family::filter || f == family::null_filter ||
    f == family::derived_count || f == family::grouped_count || f == family::filtered_exists;
}

expr field(slot col) { expr e(opcode::field); e.field = col; return e; }
expr number(int n) { expr e(opcode::number); e.number = n; return e; }
expr operation(opcode kind, std::initializer_list<expr> args)
{
  expr e(kind); e.args = args; return e;
}

select_ast build(family f, int bound)
{
  if (has_threshold(f) ? std::find(thresholds.begin(), thresholds.end(), bound) == thresholds.end()
                       : bound != -1)
    throw binding_error("unknown threshold");
  select_ast q;
  q.from = source::items;
  q.project = {field(slot::item_id), field(slot::score)};
  q.order = slot::item_id;
  if (f == family::project)
    return q;
  if (f == family::filter || f == family::null_filter ||
      f == family::derived_count || f == family::grouped_count) {
    const auto filter = operation(opcode::gte, {field(slot::score), number(bound)});
    if (f == family::filter || f == family::null_filter) {
      q.where = f == family::filter ? filter :
        operation(opcode::disjunction, {filter, operation(opcode::is_null, {field(slot::score)})});
      return q;
    }
    auto inner = std::make_shared<select_ast>();
    inner->from = source::items;
    inner->project = {field(slot::item_bucket)};
    inner->where = filter;
    q.from = source::derived;
    q.derived = inner;
    q.order = slot::none;
    q.project = {expr(opcode::count)};
    if (f == family::grouped_count) {
      q.project.insert(q.project.begin(), field(slot::derived_bucket));
      q.group = q.order = slot::derived_bucket;
    }
    return q;
  }
  auto inner = std::make_shared<select_ast>();
  inner->from = source::buckets;
  inner->project = {number(1)};
  inner->where = operation(opcode::eq, {field(slot::bucket), field(slot::item_bucket)});
  if (f == family::filtered_exists)
    inner->where = operation(opcode::conjunction, {inner->where,
                                  operation(opcode::gte, {field(slot::weight), number(bound)})});
  q.project = {field(slot::item_id)};
  q.where = expr(f == family::correlated_not_exists ? opcode::not_exists : opcode::exists);
  q.where.subquery = inner;
  return q;
}

const char *label(opcode operation)
{
  switch (operation) {
  case opcode::gte: return ">=";
  case opcode::eq: return "=";
  case opcode::conjunction: return "AND";
  case opcode::disjunction: return "OR";
  case opcode::is_null: return "IS NULL";
  case opcode::not_true: return "IS NOT TRUE";
  case opcode::lnnvl: return "sys.lnnvl";
  case opcode::exists: return "EXISTS";
  case opcode::not_exists: return "NOT EXISTS";
  case opcode::count: return "COUNT(*)";
  case opcode::in_query: return "IN";
  case opcode::not_in_query: return "NOT IN";
  case opcode::choose_int: return "CASE";
  case opcode::coalesce_int: return "COALESCE";
  case opcode::nvl_int: return "NVL";
  case opcode::nullif_int: return "NULLIF";
  case opcode::row_number: return "ROW_NUMBER";
  case opcode::moving_nonnull_count: return "COUNT_OVER_ROWS";
  default: throw std::logic_error("expected an offline operator");
  }
}

const char *label(set_style kind)
{
  switch (kind) {
  case set_style::union_distinct: return "UNION";
  case set_style::union_all: return "UNION ALL";
  case set_style::intersect_distinct: return "INTERSECT";
  case set_style::intersect_all: return "INTERSECT ALL";
  case set_style::except_distinct: return "EXCEPT";
  case set_style::except_all: return "EXCEPT ALL";
  }
  throw binding_error("unknown fixture set operator");
}

sample_catalog::sample_catalog()
{
  version = "offline-v1";
  version_num = 1;
  inttype = &integer;
  booltype = &boolean;
  internaltype = arraytype = nullptr; // Neither category is present here.
  types = {inttype, &bigint, booltype};
  tables.emplace_back("sample_items", "offline", false, true);
  tables.back().columns() = {{"id", inttype}, {"score", inttype}, {"bucket", inttype}};
  tables.emplace_back("sample_buckets", "offline", false, true);
  tables.back().columns() = {{"bucket", inttype}, {"weight", inttype}};
  for (auto symbol : {"=", ">="}) {
    op comparison(symbol, inttype, inttype, booltype);
    register_operator(comparison);
  }
  op count_compare(">=", &bigint, inttype, booltype);
  register_operator(count_compare);
  routine count("", "count_star", &bigint, "COUNT");
  register_aggregate(count);
  routine row_number("", "fixture_row_number", &bigint, "ROW_NUMBER");
  register_routine(row_number);
}

namespace {

struct field_id { const char *alias, *name; };
field_id describe(slot id)
{
  switch (id) {
  case slot::item_id: return {"i", "id"};
  case slot::score: return {"i", "score"};
  case slot::item_bucket: return {"i", "bucket"};
  case slot::bucket: return {"b", "bucket"};
  case slot::weight: return {"b", "weight"};
  case slot::derived_bucket: return {"d", "bucket"};
  default: throw binding_error("invalid field slot");
  }
}

// Preserve SQLsmith's typed candidate set. Pin the requested member instead
// of sampling a different same-typed field, e.g. b.bucket instead of i.bucket.
std::pair<named_relation *, column> resolve(::scope &s, field_id id)
{
  named_relation *owner = nullptr;
  for (auto ref : s.refs) {
    if (ref->ident() != id.alias) continue;
    if (owner) throw binding_error("ambiguous alias");
    owner = ref;
  }
  if (!owner) throw binding_error("invisible alias");
  const auto &cols = owner->columns();
  if (std::count_if(cols.begin(), cols.end(), [id](const column &c) {
        return c.name == id.name;
      }) != 1)
    throw binding_error("missing or ambiguous field");
  for (const auto &candidate : s.refs_of_type(s.schema->inttype))
    if (candidate.first == owner && candidate.second.name == id.name)
      return candidate;
  throw binding_error("wrong field type");
}

struct bound_column final : column_reference {
  slot key;
  bound_column(prod *p, slot id)
    : column_reference(p, resolve(*p->scope, describe(id))), key(id) {}
};

struct window_choice final : value_expr {
  opcode kind;
  int choice;
  bound_column order;
  std::unique_ptr<bound_column> partition, counted;
  window_choice(prod *p, const expr &e)
    : value_expr(p), kind(e.kind), choice(e.number), order(this, slot::item_id)
  {
    auto &catalog = *scope->schema;
    const auto &procedures = kind == opcode::row_number ? catalog.routines : catalog.aggregates;
    const char *entry = kind == opcode::row_number ? "ROW_NUMBER" : "COUNT";
    if (procedures.size() != 1 || procedures.front().name != entry || !procedures.front().restype ||
        procedures.front().restype->name != "int8")
      throw binding_error("invalid bounded window signature");
    type = procedures.front().restype;
    if (kind == opcode::row_number) {
      if (choice < 0 || choice > 1) throw binding_error("invalid window partition flag");
      if (choice) partition.reset(new bound_column(this, slot::item_bucket));
    } else {
      if (choice < 1 || choice > 2) throw binding_error("window frame outside fixture");
      counted.reset(new bound_column(this, slot::score));
    }
    if (!e.args.empty() || e.subquery) throw binding_error("unexpected window operand");
  }
  void out(std::ostream &out) override {
    if (counted) out << "COUNT(" << *counted << ')';
    else out << "ROW_NUMBER()";
    out << " OVER (";
    if (partition) out << "PARTITION BY " << *partition << ' ';
    out << "ORDER BY " << order;
    if (counted) out << " ROWS BETWEEN " << choice << " PRECEDING AND CURRENT ROW";
    out << ')';
  }
  void accept(prod_visitor *visitor) override {
    visitor->visit(this);
    order.accept(visitor);
    if (partition) partition->accept(visitor);
    if (counted) counted->accept(visitor);
  }
};

struct atom final : value_expr {
  std::string text;
  atom(prod *p, const expr &e) : value_expr(p) {
    if (e.kind == opcode::number) {
      if (e.number < 0 || e.number > 7) throw binding_error("unknown sample number");
      type = scope->schema->inttype;
      text = std::to_string(e.number);
    } else {
      auto &agg = scope->schema->aggregates;
      const auto &types = scope->schema->types;
      if (agg.size() != 1 || agg[0].name != "COUNT" || !agg[0].argtypes.empty() ||
          !agg[0].restype || agg[0].restype->name != "int8" ||
          std::find(types.begin(), types.end(), agg[0].restype) == types.end())
        throw binding_error("invalid COUNT signature");
      type = agg[0].restype;
      text = agg[0].name + "(*)";
    }
  }
  void out(std::ostream &o) override { o << text; }
};

// find_operator would randomly choose between = and >= (same signature).
// Pin an exact registered operator, then use SQLsmith's comparison production.
op &resolve_comparison(schema &catalog, opcode code, sqltype *left)
{
  auto *integer = catalog.inttype;
  auto range = catalog.index.equal_range({left, integer, catalog.booltype});
  op *selected = nullptr;
  for (auto it = range.first; it != range.second; ++it) {
    auto &entry = it->second;
    if (entry.name != label(code)) continue;
    if (selected || entry.left != left || entry.right != integer ||
        entry.result != catalog.booltype)
      throw binding_error("ambiguous or inconsistent operator");
    selected = &entry;
  }
  if (!selected) throw binding_error("missing operator signature");
  return *selected;
}

struct comparison final : comparison_op {
  comparison(prod *p, const expr &e)
    : comparison_op(p, resolve_comparison(*p->scope->schema, e.kind,
                     e.args[0].kind == opcode::count &&
                       p->scope->schema->aggregates.size() == 1
                       ? p->scope->schema->aggregates[0].restype
                       : p->scope->schema->inttype)) {}
  void out(std::ostream &o) override {
    o << '(';
    comparison_op::out(o);
    o << ')';
  }
};

struct logical final : bool_binop {
  opcode code;
  logical(prod *p, opcode kind) : bool_binop(p), code(kind) {}
  void out(std::ostream &o) override {
    o << '(' << *lhs << ' ' << label(code) << ' ' << *rhs << ')';
  }
};

// Check the bound WHERE, not a syntactic occurrence elsewhere in the tree:
// b.bucket = b.bucket is well typed but no longer correlates to the outer row.
bool requires_bucket_match(const value_expr *predicate)
{
  if (auto both = dynamic_cast<const logical *>(predicate))
    return both->code == opcode::conjunction &&
           (requires_bucket_match(both->lhs.get()) || requires_bucket_match(both->rhs.get()));
  auto cmp = dynamic_cast<const comparison_op *>(predicate);
  if (!cmp || cmp->oper->name != "=") return false;
  auto left = dynamic_cast<const bound_column *>(cmp->lhs.get());
  auto right = dynamic_cast<const bound_column *>(cmp->rhs.get());
  return left && right && left->key == slot::bucket && right->key == slot::item_bucket;
}

struct int_choice final : value_expr {
  opcode code;
  std::vector<std::shared_ptr<value_expr>> operands;
  int_choice(prod *p, opcode kind) : value_expr(p), code(kind) { type = scope->schema->inttype; }
  void out(std::ostream &o) override {
    if (code == opcode::choose_int)
      o << "CASE WHEN " << *operands[0] << " THEN " << *operands[1]
        << " ELSE " << *operands[2] << " END";
    else
      o << label(code) << '(' << *operands[0] << ", " << *operands[1] << ')';
  }
  void accept(prod_visitor *v) override {
    v->visit(this);
    for (auto &operand : operands) operand->accept(v);
  }
};

struct truth_check final : bool_expr {
  opcode code;
  std::shared_ptr<value_expr> operand;
  truth_check(prod *p, opcode kind) : bool_expr(p), code(kind) {}
  void out(std::ostream &o) override {
    if (code == opcode::lnnvl) o << label(code) << '(' << *operand << ')';
    else o << '(' << *operand << " IS NOT TRUE)";
  }
  void accept(prod_visitor *v) override { v->visit(this); operand->accept(v); }
};

struct null_check final : bool_expr {
  std::shared_ptr<value_expr> operand;
  explicit null_check(prod *p) : bool_expr(p) {}
  void out(std::ostream &o) override { o << '(' << *operand << " IS NULL)"; }
  void accept(prod_visitor *v) override { v->visit(this); operand->accept(v); }
};

struct membership final : bool_expr {
  const char *token;
  std::shared_ptr<value_expr> needle;
  bound_select child;
  membership(prod *p, const expr &e)
    : bool_expr(p), token(label(e.kind)), child(this, *scope, *e.subquery) {
    const auto &fields = child.result.columns();
    if (fields.size() != 1 || fields[0].name != "bucket" ||
        !scope->schema->inttype->consistent(fields[0].type))
      throw binding_error("invalid membership projection");
  }
  void out(std::ostream &o) override { o << '(' << *needle << ' ' << token << " (" << child << "))"; }
  void accept(prod_visitor *v) override { v->visit(this); needle->accept(v); child.accept(v); }
};

struct existence final : bool_expr {
  const char *token;
  bound_select child;
  existence(prod *p, const expr &e)
    : bool_expr(p), token(label(e.kind)), child(this, *scope, *e.subquery, true) {}
  void out(std::ostream &o) override { o << token << " (" << child << ')'; }
  void accept(prod_visitor *v) override { v->visit(this); child.accept(v); }
};

} // namespace

std::shared_ptr<value_expr> bound_select::bind_expr(prod *parent, const expr &e)
{
  switch (e.kind) {
  case opcode::field: return std::make_shared<bound_column>(parent, e.field);
  case opcode::number: case opcode::count: return std::make_shared<atom>(parent, e);
  case opcode::exists: case opcode::not_exists:
    if (!e.subquery || level != 0 || e.subquery->from != source::buckets)
      throw binding_error("invalid correlated source");
    return std::make_shared<existence>(parent, e);
  case opcode::in_query: case opcode::not_in_query: {
    if (e.args.size() != 1 || !e.subquery || level || e.subquery->from != source::buckets)
      throw binding_error("invalid membership source");
    auto test = std::make_shared<membership>(parent, e);
    test->needle = bind_expr(test.get(), e.args[0]);
    if (!visible.schema->inttype->consistent(test->needle->type))
      throw binding_error("invalid membership type");
    return test;
  }
  case opcode::not_true: case opcode::lnnvl: {
    if (e.args.size() != 1 || (e.kind == opcode::lnnvl) != (profile == dialect::ivory_oracle))
      throw binding_error("invalid boolean test or profile");
    auto pred = std::make_shared<truth_check>(parent, e.kind);
    pred->operand = bind_expr(pred.get(), e.args.front());
    if (!visible.schema->booltype->consistent(pred->operand->type))
      throw binding_error("boolean test requires a boolean operand");
    return pred;
  }
  case opcode::is_null: {
    if (e.args.size() != 1) throw binding_error("invalid null check");
    auto pred = std::make_shared<null_check>(parent);
    pred->operand = bind_expr(pred.get(), e.args.front());
    return pred;
  }
  case opcode::eq: case opcode::gte: {
    if (e.args.size() != 2) throw binding_error("invalid comparison");
    auto pred = std::make_shared<comparison>(parent, e);
    pred->lhs = bind_expr(pred.get(), e.args[0]);
    pred->rhs = bind_expr(pred.get(), e.args[1]);
    if (!pred->oper->left->consistent(pred->lhs->type) ||
        !pred->oper->right->consistent(pred->rhs->type))
      throw binding_error("wrong comparison operand type");
    return pred;
  }
  case opcode::conjunction: case opcode::disjunction: {
    if (e.args.size() != 2) throw binding_error("invalid logical expression");
    auto pred = std::make_shared<logical>(parent, e.kind);
    pred->lhs = bind_expr(pred.get(), e.args[0]);
    pred->rhs = bind_expr(pred.get(), e.args[1]);
    if (!pred->type->consistent(pred->lhs->type) || !pred->type->consistent(pred->rhs->type))
      throw binding_error("logical operands must be boolean");
    return pred;
  }
  case opcode::choose_int: case opcode::coalesce_int: case opcode::nvl_int: case opcode::nullif_int: {
    bool searched = e.kind == opcode::choose_int;
    if (e.args.size() != (searched ? 3u : 2u)) throw binding_error("invalid scalar choice arity");
    if ((e.kind == opcode::nvl_int && profile != dialect::ivory_oracle) ||
        (e.kind == opcode::coalesce_int && profile != dialect::postgres))
      throw binding_error("scalar choice not enabled in this profile");
    auto value = std::make_shared<int_choice>(parent, e.kind);
    for (std::size_t n = 0; n < e.args.size(); ++n) {
      auto operand = bind_expr(value.get(), e.args[n]);
      auto want = searched && n == 0 ? visible.schema->booltype : visible.schema->inttype;
      if (!want->consistent(operand->type)) throw binding_error("invalid scalar choice type");
      value->operands.push_back(operand);
    }
    return value;
  }
  default: throw binding_error("no expression to bind");
  }
}

std::shared_ptr<aliased_relation> bound_select::table_alias(source from, std::string &printed)
{
  if (from != source::items && from != source::buckets) throw binding_error("unknown source");
  bool items = from == source::items;
  const char *expected = items ? "sample_items" : "sample_buckets";
  table *resolved = nullptr;
  for (auto rel : visible.tables) {
    auto t = dynamic_cast<table *>(rel);
    if (!t || t->schema != "offline" || t->name != expected || !t->is_base_table) continue;
    if (resolved) throw binding_error("ambiguous sample table");
    resolved = t;
  }
  if (!resolved) throw binding_error("missing sample table");
  printed = resolved->name;
  return std::make_shared<aliased_relation>(items ? "i" : "b", resolved);
}

bound_select::bound_select(prod *parent, ::scope &outer, const select_ast &q, bool correlated)
  : prod(parent), visible(&outer), join(q.join), profile(q.profile),
    pagination(q.pagination), offset(q.offset), limit(q.limit), distinct(q.distinct), with_cte(q.with_cte)
{
  scope = &visible;
  // A regular FROM subquery can see the tables, not outer row aliases.
  // An EXISTS child inherits both, using SQLsmith's scope(parent) copy.
  if (!correlated) visible.refs.clear();
  if (with_cte && (level || q.from != source::derived)) throw binding_error("invalid CTE source");
  if (q.from == source::derived) {
    if (!q.derived || level != 0 || q.derived->from != source::items)
      throw binding_error("invalid derived source");
    derived = std::make_shared<bound_select>(this, visible, *q.derived);
    const auto &fields = derived->result.columns();
    if (fields.size() != 1 || fields.front().name != "bucket" ||
        !visible.schema->inttype->consistent(fields.front().type))
      throw binding_error("invalid derived projection");
    alias = std::make_shared<aliased_relation>("d", &derived->result);
  } else {
    alias = table_alias(q.from, table_name);
  }
  visible.refs.push_back(alias.get());
  if (join != join_style::none) {
    if (level || q.from != source::items || (join != join_style::inner && join != join_style::left && join != join_style::full))
      throw binding_error("invalid join source");
    joined = table_alias(source::buckets, joined_table_name);
    visible.refs.push_back(joined.get());
    join_condition = bind_expr(this, q.join_on);
    if (!requires_bucket_match(join_condition.get()))
      throw binding_error("join lacks fixture key");
  } else if (q.join_on.kind != opcode::none) {
    throw binding_error("join condition without join");
  }
  if (pagination != limit_style::none) {
    if (level || q.order != slot::item_id || offset < 0 || offset > 2 || limit < 1 || limit > 2 ||
        pagination != (profile == dialect::postgres ? limit_style::limit_offset : limit_style::offset_fetch))
      throw binding_error("invalid ordered page");
  } else if (offset || limit) {
    throw binding_error("page bounds without pagination");
  }
  if (q.project.empty()) throw binding_error("empty projection");
  for (const auto &e : q.project) {
    std::shared_ptr<value_expr> value;
    if (e.kind == opcode::row_number || e.kind == opcode::moving_nonnull_count) {
      if (level || q.from != source::items || join != join_style::none || q.order != slot::item_id ||
          q.group != slot::none || q.having.kind != opcode::none || q.distinct || q.pagination != limit_style::none)
        throw binding_error("window needs a flat fixture projection ordered by ID");
      value = std::make_shared<window_choice>(this, e);
    } else {
      value = bind_expr(this, e);
    }
    const char *id = e.kind == opcode::field ? describe(e.field).name :
                     e.kind == opcode::count ? "count" : "?column?";
    result.columns().emplace_back(id, value->type);
    projections.push_back(value);
  }
  if (q.where.kind != opcode::none) {
    predicate = bind_expr(this, q.where);
    if (!visible.schema->booltype->consistent(predicate->type))
      throw binding_error("predicate must be boolean");
  }
  if (correlated && !requires_bucket_match(predicate.get()))
    throw binding_error("missing correlation key");
  if (q.having.kind != opcode::none) {
    if (q.group == slot::none) throw binding_error("HAVING requires a fixture group");
    having_condition = bind_expr(this, q.having);
    if (!visible.schema->booltype->consistent(having_condition->type))
      throw binding_error("HAVING must be boolean");
  }
  if (q.group != slot::none) group_by = std::make_shared<bound_column>(this, q.group);
  if (q.order != slot::none) order_by = std::make_shared<bound_column>(this, q.order);
  if (q.secondary_order != slot::none) {
    if (join != join_style::full || q.order != slot::item_id || q.secondary_order != slot::bucket)
      throw binding_error("only a full fixture join may order by a second column");
    secondary_order = std::make_shared<bound_column>(this, q.secondary_order);
  } else if (join == join_style::full) {
    throw binding_error("full join needs a stable fixture order");
  }
}

void bound_select::out(std::ostream &stream)
{
  if (with_cte) stream << "WITH sample_groups AS (" << *derived << ") ";
  stream << "SELECT ";
  if (distinct) stream << "DISTINCT ";
  for (std::size_t i = 0; i < projections.size(); ++i) {
    if (i) stream << ", ";
    stream << *projections[i];
  }
  stream << " FROM ";
  if (with_cte) stream << "sample_groups";
  else if (derived) stream << '(' << *derived << ')';
  else stream << table_name;
  stream << " AS " << alias->ident();
  if (joined)
    stream << (join == join_style::inner ? " INNER JOIN " :
               join == join_style::left ? " LEFT JOIN " : " FULL OUTER JOIN ") << joined_table_name
           << " AS " << joined->ident() << " ON " << *join_condition;
  if (predicate) stream << " WHERE " << *predicate;
  if (group_by) stream << " GROUP BY " << *group_by;
  if (having_condition) stream << " HAVING " << *having_condition;
  if (order_by) stream << " ORDER BY " << *order_by << " NULLS LAST";
  if (secondary_order) stream << ", " << *secondary_order << " NULLS LAST";
  if (pagination == limit_style::limit_offset)
    stream << " LIMIT " << limit << " OFFSET " << offset;
  else if (pagination == limit_style::offset_fetch)
    stream << " OFFSET " << offset << " ROWS FETCH NEXT " << limit << " ROWS ONLY";
}

void bound_select::accept(prod_visitor *visitor)
{
  visitor->visit(this);
  for (auto &p : projections) p->accept(visitor);
  if (derived) derived->accept(visitor);
  if (join_condition) join_condition->accept(visitor);
  if (predicate) predicate->accept(visitor);
  if (group_by) group_by->accept(visitor);
  if (having_condition) having_condition->accept(visitor);
  if (order_by) order_by->accept(visitor);
  if (secondary_order) secondary_order->accept(visitor);
}

bound_set::bound_set(::scope &outer, set_style kind, const select_ast &lhs, const select_ast &rhs)
  : prod(nullptr), mode(kind), left(this, outer, lhs), right(this, outer, rhs)
{
  scope = &outer;
  auto valid = [](const select_ast &q, source from, slot col) {
    return q.from == from && q.project.size() == 1 && q.project.front().kind == opcode::field &&
           q.project.front().field == col && q.order == slot::none && q.where.kind == opcode::none &&
           q.group == slot::none && q.join == join_style::none && !q.distinct && q.pagination == limit_style::none;
  };
  if (!valid(lhs, source::items, slot::item_bucket) || !valid(rhs, source::buckets, slot::bucket) ||
      left.result.columns().size() != 1 || right.result.columns().size() != 1 ||
      !scope->schema->inttype->consistent(left.result.columns()[0].type) ||
      !scope->schema->inttype->consistent(right.result.columns()[0].type))
    throw binding_error("set operands must be the two int4 fixture projections");
}
void bound_set::out(std::ostream &stream)
{
  stream << left << ' ' << label(mode) << ' ' << right << " ORDER BY 1 NULLS LAST";
}
void bound_set::accept(prod_visitor *visitor)
{
  visitor->visit(this);
  left.accept(visitor);
  right.accept(visitor);
}

} // namespace offline_select_model
