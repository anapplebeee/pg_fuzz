/// @file
/// @brief Native C++ grammar extensions and unified statement registry.
///
/// All new statement families live in the SQLsmith C++ statement tree and are
/// dispatched from statement_factory() through statement_families().

#include <algorithm>
#include <cassert>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "random.hh"
#include "relmodel.hh"
#include "grammar.hh"
#include "grammar_ext.hh"
#include "grammar_manifest.hh"
#include "grammar_tree.hh"
#include "keyword_manifest.hh"
#include "schema.hh"
#include "expr.hh"
#include "prod.hh"
#include "skip_filter.hh"

using namespace std;

namespace {

namespace gt = grammar_tree;

sqltype *pick_ddl_type(prod *p)
{
  auto types = p->scope->schema->common_types();
  if (types.empty())
    return p->scope->schema->inttype;
  return random_pick(types);
}

string render_prod(prod &p)
{
  ostringstream out;
  out << p;
  return out.str();
}

table *pick_user_base_table(struct scope *s)
{
  vector<table *> candidates;
  for (auto *t : s->schema->base_tables) {
    if (!t || !t->is_base_table || t->columns().empty())
      continue;
    if (t->schema == "pg_catalog" || t->schema == "information_schema" ||
        t->schema == "sys")
      continue;
    candidates.push_back(t);
  }
  if (candidates.empty())
    throw runtime_error("no user base table available");
  return random_pick(candidates);
}

string make_limit_clause(bool have_order)
{
  ostringstream cons;
  int choice = d6();
  if (choice == 1) {
    cons << "limit " << d100() + d100();
  } else if (choice == 2) {
    cons << "limit " << d100() + d100() << " offset " << (d6() % 10);
  } else if (choice == 3) {
    cons << "offset " << (d6() % 10) << " rows";
  } else if (choice == 4) {
    cons << "fetch first " << (1 + d6() % 10) << " "
         << ((d6() > 3) ? "rows" : "row") << " only";
  } else if (choice == 5) {
    cons << "offset " << (d6() % 5) << " rows fetch next "
         << (1 + d6() % 10) << " rows only";
  } else {
    if (have_order)
      cons << "fetch first " << (1 + d6() % 10) << " rows with ties";
    else
      cons << "limit " << d100() + d100();
  }
  return cons.str();
}

struct fixed_column_ref : column_reference {
  fixed_column_ref(prod *p, named_relation *r, const column &c)
    : column_reference(p, std::make_pair(r, c)) { }
};

struct agg_having_pred : bool_expr {
  shared_ptr<value_expr> lhs, rhs;
  op *oper;
  string text;
  agg_having_pred(prod *p, shared_ptr<value_expr> l, op *o,
                  shared_ptr<value_expr> r)
    : bool_expr(p), lhs(l), rhs(r), oper(o) {
    text = gt::render(gt::seq({
      gt::text("("), gt::text(render_prod(*lhs)), gt::text(" "),
      gt::text(oper->name),
      gt::text(" "), gt::text(render_prod(*rhs)), gt::text(")"),
    }));
  }
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
    rhs->accept(v);
  }
};

/* ------------------------------------------------------------------ */
/* FROM items                                                          */
/* ------------------------------------------------------------------ */

struct table_func_ref : table_ref {
  routine *proc = 0;
  struct relation rel;
  vector<shared_ptr<value_expr> > args;
  table_func_ref(prod *p);
  virtual void out(ostream &out) {
    out << proc->ident() << "(";
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) out << ", ";
      out << *args[i];
    }
    out << ") as " << refs[0]->ident() << "(" << rel.columns()[0].name << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &a : args)
      a->accept(v);
  }
};

table_func_ref::table_func_ref(prod *p) : table_ref(p)
{
  auto &cands = scope->schema->set_routines;
  if (cands.empty())
    throw runtime_error("no set-returning function in catalog");
  vector<routine *> usable;
  for (auto &r : cands) {
    if (!r.restype || r.restype->pseudo)
      continue;
    bool ok = true;
    for (auto a : r.argtypes)
      if (!a || a->pseudo)
        ok = false;
    if (ok)
      usable.push_back(&r);
  }
  if (usable.empty())
    throw runtime_error("no usable set-returning function");
  proc = random_pick(usable);
  for (auto argtype : proc->argtypes)
    args.push_back(make_shared<const_expr>(this, argtype));
  rel.columns().push_back(column("v", proc->restype));
  refs.push_back(make_shared<aliased_relation>(gt::identifier("tf"), &rel));
}

struct values_table_ref : table_ref {
  struct relation rel;
  vector<vector<shared_ptr<value_expr> > > rows;
  values_table_ref(prod *p);
  virtual void out(ostream &out) {
    out << "(values ";
    for (size_t r = 0; r < rows.size(); ++r) {
      if (r) out << ", ";
      out << "(";
      for (size_t c = 0; c < rows[r].size(); ++c) {
        if (c) out << ", ";
        out << *rows[r][c];
      }
      out << ")";
    }
    out << ") as " << refs[0]->ident() << "(";
    for (size_t c = 0; c < rel.columns().size(); ++c) {
      if (c) out << ", ";
      out << rel.columns()[c].name;
    }
    out << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &row : rows)
      for (auto &e : row)
        e->accept(v);
  }
};

values_table_ref::values_table_ref(prod *p) : table_ref(p)
{
  vector<sqltype *> types;
  int ncols = 1 + (d6() % 3);
  for (int i = 0; i < ncols; ++i) {
    sqltype *t = pick_ddl_type(this);
    types.push_back(t);
    ostringstream name;
    name << "c" << i;
    rel.columns().push_back(column(name.str(), t));
  }
  int nrows = 1 + (d6() % 3);
  for (int r = 0; r < nrows; ++r) {
    vector<shared_ptr<value_expr> > row;
    for (int c = 0; c < ncols; ++c)
      row.push_back(make_shared<const_expr>(this, types[c]));
    rows.push_back(row);
  }
  refs.push_back(make_shared<aliased_relation>(gt::identifier("vals"), &rel));
}

/* ------------------------------------------------------------------ */
/* SELECT family extensions                                            */
/* ------------------------------------------------------------------ */

struct grouped_select : prod {
  struct scope myscope;
  shared_ptr<struct from_clause> from;
  shared_ptr<struct select_list> proj;
  shared_ptr<bool_expr> search;
  shared_ptr<bool_expr> having;
  vector<shared_ptr<column_reference> > group_cols;
  string group_clause;
  vector<sort_item> order_by;
  string limit_clause;
  string text;
  grouped_select(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    proj->accept(v);
    from->accept(v);
    for (auto &c : group_cols)
      c->accept(v);
    if (search) search->accept(v);
    if (having) having->accept(v);
    for (auto &o : order_by)
      if (o.expr) o.expr->accept(v);
  }
};

grouped_select::grouped_select(prod *p, struct scope *s) : prod(p), myscope(s)
{
  scope = &myscope;
  scope->tables = s->tables;
  scope->refs.clear();
  from = make_shared<struct from_clause>(this);

  vector<pair<named_relation *, column *> > candidates;
  for (auto r : scope->refs)
    for (auto &c : r->columns())
      if (c.type && type_supports_ordering(c.type))
        candidates.push_back(std::make_pair(r, &c));
  if (candidates.empty())
    fail("grouped select needs a FROM table with orderable columns");

  int ngroup = 1 + (d6() % 2);
  for (int i = 0; i < ngroup; ++i) {
    auto pick = random_pick(candidates);
    group_cols.push_back(make_shared<fixed_column_ref>(this, pick.first, *pick.second));
  }

  proj = make_shared<struct select_list>(this, select_list_empty_tag());
  for (auto &gc : group_cols) {
    proj->value_exprs.push_back(gc);
    ostringstream name;
    name << "c" << proj->columns++;
    proj->derived_table.columns().push_back(column(name.str(), gc->type));
  }
  int naggs = 1 + (d6() % 2);
  for (int i = 0; i < naggs; ++i) {
    auto agg = make_shared<funcall>(this, nullptr, true);
    if (!agg->type || agg->type->pseudo)
      fail("no usable aggregate for grouped query");
    proj->value_exprs.push_back(agg);
    ostringstream name;
    name << "c" << proj->columns++;
    proj->derived_table.columns().push_back(column(name.str(), agg->type));
  }

  vector<string> group_names;
  for (auto &gc : group_cols)
    group_names.push_back(render_prod(*gc));

  vector<gt::node_ptr> group_variants;
  if (group_names.size() >= 2) {
    group_variants.push_back(gt::seq({
      gt::text("group by rollup("), gt::text(group_names[0]), gt::text(", "),
      gt::text(group_names[1]), gt::text(")") }));
    group_variants.push_back(gt::seq({
      gt::text("group by cube("), gt::text(group_names[0]), gt::text(", "),
      gt::text(group_names[1]), gt::text(")") }));
    group_variants.push_back(gt::seq({
      gt::text("group by grouping sets (("), gt::text(group_names[0]),
      gt::text("), ("), gt::text(group_names[1]), gt::text("))") }));
  }
  vector<gt::node_ptr> plain_group = { gt::text("group by "),
                                       gt::text(group_names[0]) };
  for (size_t i = 1; i < group_names.size(); ++i) {
    plain_group.push_back(gt::text(", "));
    plain_group.push_back(gt::text(group_names[i]));
  }
  group_variants.push_back(gt::seq(std::move(plain_group)));
  if (group_names.size() == 1)
    group_variants.push_back(gt::seq({
      gt::text("group by rollup("), gt::text(group_names[0]), gt::text(")") }));
  group_clause = gt::render(gt::choice(std::move(group_variants)));

  if (d6() > 2) {
    auto agg = make_shared<funcall>(this, nullptr, true);
    sqltype *t = agg->type;
    vector<op *> candidates;
    for (auto &o : scope->schema->operators) {
      if (!o.left || !o.right || !o.result || o.result != scope->schema->booltype)
        continue;
      if (o.left->pseudo || o.right->pseudo)
        continue;
      if (!o.left->consistent(t))
        continue;
      candidates.push_back(&o);
    }
    if (!candidates.empty()) {
      op *o = random_pick(candidates);
      auto rhs = make_shared<const_expr>(this, o->right);
      having = make_shared<agg_having_pred>(this, agg, o, rhs);
    }
  }

  if (d6() > 1)
    search = bool_expr::factory(this);
  else
    search = nullptr;

  if (d6() > 2 && proj->value_exprs.size()) {
    vector<size_t> orderable;
    for (size_t i = 0; i < proj->value_exprs.size(); ++i)
      if (proj->value_exprs[i]->type &&
          type_supports_ordering(proj->value_exprs[i]->type))
        orderable.push_back(i);
    if (!orderable.empty()) {
      int n = 1 + (d6() % 2);
      for (int i = 0; i < n; ++i) {
        sort_item item;
        item.ordinal = 1 + random_pick(orderable);
        if (d6() == 1) item.direction = "asc";
        else if (d6() == 1) item.direction = "desc";
        if (d6() > 5) item.nulls = (d6() > 3) ? "first" : "last";
        order_by.push_back(item);
      }
    }
  }
  if (d6() > 2)
    limit_clause = make_limit_clause(!order_by.empty());
  vector<gt::node_ptr> parts = {
    gt::text("select "), gt::text(render_prod(*proj)),
    gt::text(" "), gt::text(render_prod(*from)),
  };
  if (search)
    parts.push_back(gt::seq({ gt::text(" where "),
                              gt::text(render_prod(*search)) }));
  parts.push_back(gt::text(" "));
  parts.push_back(gt::text(group_clause));
  if (having)
    parts.push_back(gt::seq({ gt::text(" having "),
                              gt::text(render_prod(*having)) }));
  if (!order_by.empty()) {
    vector<gt::node_ptr> ob = { gt::text(" order by ") };
    for (size_t i = 0; i < order_by.size(); ++i) {
      if (i)
        ob.push_back(gt::text(", "));
      if (order_by[i].ordinal > 0)
        ob.push_back(gt::text(std::to_string(order_by[i].ordinal)));
      else
        ob.push_back(gt::text(render_prod(*order_by[i].expr)));
      if (!order_by[i].direction.empty()) {
        ob.push_back(gt::text(" "));
        ob.push_back(gt::text(order_by[i].direction));
      }
      if (!order_by[i].nulls.empty()) {
        ob.push_back(gt::text(" nulls "));
        ob.push_back(gt::text(order_by[i].nulls));
      }
    }
    parts.push_back(gt::seq(std::move(ob)));
  }
  if (!limit_clause.empty()) {
    parts.push_back(gt::text(" "));
    parts.push_back(gt::text(limit_clause));
  }
  gt::node_ptr base = gt::seq(std::move(parts));
  text = gt::render(gt::choice({
    base,
    gt::seq({ gt::text("select * from ("), base,
              gt::text(") grp_") }),
    gt::seq({ gt::text("select * from (select * from ("), base,
              gt::text(") g0) g1") }),
  }));
}

struct set_query : prod {
  shared_ptr<query_spec> lhs, rhs;
  string oper;
  string tail;
  string text;
  set_query(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
    rhs->accept(v);
  }
};

set_query::set_query(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  lhs = make_shared<query_spec>(this, s);
  vector<sqltype *> types;
  for (auto &c : lhs->select_list->derived_table.columns())
    types.push_back(c.type);
  if (types.empty())
    fail("set query needs projection columns");
  rhs = make_shared<query_spec>(this, s, false, &types);
  bool all_orderable = true;
  for (auto *t : types)
    if (!t || !type_supports_ordering(t))
      all_orderable = false;
  if (!all_orderable) {
    oper = "union all";
  } else {
    oper = gt::render(gt::choice({
      gt::text("union"), gt::text("union all"),
      gt::text("intersect"), gt::text("intersect all"),
      gt::text("except"), gt::text("except all"),
    }));
  }
  bool have_order = false;
  if (all_orderable && d6() > 2) {
    tail += "order by 1";
    if (d6() == 1) tail += " asc";
    else if (d6() == 1) tail += " desc";
    if (d6() > 5) tail += (d6() > 3) ? " nulls first" : " nulls last";
    have_order = true;
  }
  if (d6() > 2) {
    if (!tail.empty()) tail += " ";
    tail += make_limit_clause(have_order);
  }
  vector<gt::node_ptr> parts = {
    gt::text("("), gt::text(render_prod(*lhs)), gt::text(") "),
    gt::text(oper), gt::text(" ("), gt::text(render_prod(*rhs)), gt::text(")"),
  };
  if (!tail.empty()) {
    parts.push_back(gt::text(" "));
    parts.push_back(gt::text(tail));
  }
  gt::node_ptr base = gt::seq(std::move(parts));
  text = gt::render(gt::choice({
    base,
    gt::seq({ gt::text("select * from ("), base, gt::text(") sq") }),
    gt::seq({ gt::text("select * from (select * from ("), base,
              gt::text(") s0) s1") }),
  }));
}

struct recursive_cte_stmt : prod {
  struct scope myscope;
  struct relation cte_rel;
  shared_ptr<aliased_relation> cte_alias;
  shared_ptr<query_spec> query;
  int bound = 5;
  string text;
  recursive_cte_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

recursive_cte_stmt::recursive_cte_stmt(prod *p, struct scope *s)
  : prod(p), myscope(s)
{
  scope = &myscope;
  myscope.tables = s->tables;
  myscope.refs.clear();
  sqltype *int4type = s->schema->find_type("int4");
  if (!int4type)
    int4type = s->schema->inttype;
  cte_rel.columns().push_back(column("n", int4type));
  cte_alias = make_shared<aliased_relation>("rec", &cte_rel);
  myscope.tables.push_back(&*cte_alias);
  bound = 1 + (d6() % 10);
  query = make_shared<query_spec>(this, scope);
  gt::node_ptr cte = gt::seq({
    gt::text("with recursive rec(n) as ("),
    gt::choice({
      gt::text("select cast(1 as int4)"),
      gt::text("select 1::int4"),
      gt::text("select cast(1 as bigint)"),
    }),
    gt::text(" union all select rec.n + 1 from rec where rec.n < "),
    gt::text(std::to_string(bound)), gt::text(") "),
    gt::text(render_prod(*query)),
  });
  text = gt::render(gt::choice({
    cte,
    gt::seq({ gt::text("select * from ("), cte, gt::text(") recq") }),
  }));
}

struct values_stmt : prod {
  vector<vector<shared_ptr<value_expr> > > rows;
  bool have_order = false;
  string tail;
  string text;
  values_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &row : rows)
      for (auto &e : row)
        e->accept(v);
  }
};

values_stmt::values_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  int ncols = 1 + (d6() % 3);
  vector<sqltype *> types;
  for (int i = 0; i < ncols; ++i)
    types.push_back(pick_ddl_type(this));
  int nrows = 1 + (d6() % 3);
  for (int r = 0; r < nrows; ++r) {
    vector<shared_ptr<value_expr> > row;
    for (int c = 0; c < ncols; ++c)
      row.push_back(make_shared<const_expr>(this, types[c]));
    rows.push_back(row);
  }
  if (d6() > 3) {
    tail += "order by 1";
    have_order = true;
  }
  if (d6() > 3) {
    if (!tail.empty()) tail += " ";
    tail += make_limit_clause(have_order);
  }
  vector<gt::node_ptr> row_nodes;
  for (size_t r = 0; r < rows.size(); ++r) {
    if (r)
      row_nodes.push_back(gt::text(", "));
    vector<gt::node_ptr> cols = { gt::text("(") };
    for (size_t c = 0; c < rows[r].size(); ++c) {
      if (c)
        cols.push_back(gt::text(", "));
      cols.push_back(gt::text(render_prod(*rows[r][c])));
    }
    cols.push_back(gt::text(")"));
    row_nodes.push_back(gt::seq(std::move(cols)));
  }
  vector<gt::node_ptr> base_parts = {
    gt::text("values "), gt::seq(std::move(row_nodes)),
  };
  if (!tail.empty()) {
    base_parts.push_back(gt::text(" "));
    base_parts.push_back(gt::text(tail));
  }
  gt::node_ptr base = gt::seq(std::move(base_parts));
  text = gt::render(gt::choice({
    base,
    gt::seq({ gt::text("select * from ("), base, gt::text(") vrows") }),
  }));
}

struct insert_select_stmt : modifying_stmt {
  vector<string> columns;
  shared_ptr<query_spec> query;
  bool returning = false;
  string text;
  insert_select_stmt(prod *p, struct scope *s, table *v = 0);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

insert_select_stmt::insert_select_stmt(prod *p, struct scope *s, table *v)
  : modifying_stmt(p, s, v)
{
  auto in_unique_key = [&](table *tab, const string &name) {
    for (auto &key : tab->unique_keys)
      for (auto &k : key)
        if (k == name)
          return true;
    return false;
  };
  auto has_required = [&](table *tab) {
    for (auto &col : tab->columns())
      if (in_unique_key(tab, col.name) ||
          (col.not_null && !col.has_default))
        return true;
    return false;
  };
  if (has_required(victim)) {
    vector<table *> alt;
    for (auto *t : scope->schema->base_tables) {
      if (!t || !t->is_base_table || t->columns().empty())
        continue;
      if (t->schema == "pg_catalog" || t->schema == "information_schema" ||
          t->schema == "sys")
        continue;
      if (!has_required(t))
        alt.push_back(t);
    }
    if (alt.empty())
      fail("no table without required columns for INSERT ... SELECT");
    victim = random_pick(alt);
  }
  auto &cols = victim->columns();
  vector<sqltype *> types;
  for (auto &col : cols) {
    // Omit nullable foreign-key columns from INSERT ... SELECT so they take
    // their NULL default instead of a random value that violates the FK.
    if (col.is_foreign_key && !col.not_null)
      continue;
    bool required = in_unique_key(victim, col.name) ||
                    (col.not_null && !col.has_default);
    if (required || d6() > 2) {
      columns.push_back(col.name);
      types.push_back(col.type);
    }
  }
  if (columns.empty()) {
    for (auto &col : cols) {
      if (col.is_foreign_key && !col.not_null)
        continue;
      columns.push_back(col.name);
      types.push_back(col.type);
      break;
    }
  }
  if (columns.empty())
    fail("no non-FK column for INSERT ... SELECT");
  query = make_shared<query_spec>(this, scope, false, &types);
  // A single inserted row cannot collide with itself on a unique key; the
  // fixture rows are rolled back independently per generated statement.
  query->limit_clause = " limit 1";
  returning = (d6() > 5);
  vector<gt::node_ptr> col_nodes;
  for (size_t i = 0; i < columns.size(); ++i) {
    if (i)
      col_nodes.push_back(gt::text(", "));
    col_nodes.push_back(gt::text(columns[i]));
  }
  vector<gt::node_ptr> parts = {
    gt::text("insert into "), gt::text(victim->ident()),
    gt::text(" ("), gt::seq(std::move(col_nodes)), gt::text(") "),
    gt::text(render_prod(*query)),
  };
  if (returning)
    parts.push_back(gt::text(" returning *"));
  text = gt::render(gt::seq(std::move(parts)));
}

struct insert_default_stmt : insert_stmt {
  insert_default_stmt(prod *p, struct scope *s, table *v = 0)
    : insert_stmt(p, s, v, false, true) {
    if (v)
      return;
    // DEFAULT VALUES only succeeds when every NOT NULL column has a default
    // (or identity) value.
    vector<table *> candidates;
    for (auto *t : scope->schema->base_tables) {
      if (!t || !t->is_base_table || t->columns().empty())
        continue;
      if (t->schema == "pg_catalog" || t->schema == "information_schema" ||
          t->schema == "sys")
        continue;
      bool ok = true;
      for (auto &c : t->columns())
        if (c.not_null && !c.has_default) {
          ok = false;
          break;
        }
      if (ok)
        candidates.push_back(t);
    }
    if (candidates.empty())
      fail("no table accepts DEFAULT VALUES");
    victim = random_pick(candidates);
    returning = (d6() > 5);
  }
};

/* ------------------------------------------------------------------ */
/* DML family extensions                                               */
/* ------------------------------------------------------------------ */

struct delete_using_stmt : modifying_stmt {
  shared_ptr<bool_expr> search;
  shared_ptr<table_ref> using_table;
  string text;
  delete_using_stmt(prod *p, struct scope *s, table *v = 0);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    if (using_table) using_table->accept(v);
    if (search) search->accept(v);
  }
};

delete_using_stmt::delete_using_stmt(prod *p, struct scope *s, table *v)
  : modifying_stmt(p, s, v, true)
{
  scope->refs.push_back(victim);
  if (d6() > 2) {
    try {
      using_table = table_ref::factory(this);
      for (auto r : using_table->refs)
        scope->refs.push_back(&*r);
    } catch (runtime_error &e) {
      using_table.reset();
    }
  }
  search = bool_expr::factory(this);
  vector<gt::node_ptr> parts = {
    gt::text("delete from "), gt::text(victim->ident()),
  };
  if (using_table)
    parts.push_back(gt::seq({
      gt::text(" using "), gt::text(render_prod(*using_table)),
    }));
  parts.push_back(gt::text(" where "));
  parts.push_back(gt::text(render_prod(*search)));
  gt::node_ptr base = gt::seq(std::move(parts));
  text = gt::render(gt::choice({
    base,
    gt::seq({ gt::text("with target as (select 1 as k) "), base }),
  }));
}

struct truncate_stmt : modifying_stmt {
  bool restart = false;
  bool cascade = false;
  bool only = false;
  string text;
  truncate_stmt(prod *p, struct scope *s, table *v = 0);
  virtual void out(ostream &out) { out << text; }
};

truncate_stmt::truncate_stmt(prod *p, struct scope *s, table *v)
  : modifying_stmt(p, s, v, true)
{
  if (scope->schema->generator->allow_truncate_options()) {
    restart = (d6() > 4);
    cascade = (d6() > 3);
    only = (d6() > 5);
  }
  vector<gt::node_ptr> parts = { gt::text("truncate table ") };
  if (only)
    parts.push_back(gt::text("only "));
  parts.push_back(gt::text(victim->ident()));
  if (restart)
    parts.push_back(gt::text(" restart identity"));
  if (cascade)
    parts.push_back(gt::text(" cascade"));
  text = gt::render(gt::seq(std::move(parts)));
}

/* ------------------------------------------------------------------ */
/* DDL family                                                          */
/* ------------------------------------------------------------------ */

struct create_table_stmt : prod {
  struct coldef {
    string name;
    sqltype *type;
    bool not_null = false;
    shared_ptr<value_expr> def;
  };
  string name;
  string modifier;
  bool if_not_exists = false;
  vector<coldef> cols;
  string table_constraint;
  create_table_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "create " << modifier << "table ";
    if (if_not_exists)
      out << "if not exists ";
    out << name << " (";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) out << ", ";
      out << cols[i].name << " " << cols[i].type->name;
      if (cols[i].not_null) out << " not null";
      if (cols[i].def) out << " default " << *cols[i].def;
    }
    if (!table_constraint.empty())
      out << ", " << table_constraint;
    out << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &c : cols)
      if (c.def) c.def->accept(v);
  }
};

create_table_stmt::create_table_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  if (d6() == 1)
    modifier = "temp ";
  else if (d6() == 1 && s->schema->generator->allow_unlogged_table())
    modifier = "unlogged ";
  name = gt::identifier("sqlsmith_tbl");
  if_not_exists = (d6() > 4);
  int ncols = 1 + (d6() % 4);
  for (int i = 0; i < ncols; ++i) {
    coldef c;
    ostringstream cname;
    cname << "c" << i;
    c.name = cname.str();
    c.type = pick_ddl_type(this);
    c.not_null = (d6() > 3);
    if (d6() > 3)
      c.def = make_shared<const_expr>(this, c.type);
    cols.push_back(c);
  }
  int ckind = d6() % 5;
  if (ckind == 1) {
    table_constraint = "primary key (" + cols[0].name + ")";
  } else if (ckind == 2) {
    table_constraint = "unique (" + cols[0].name;
    if (cols.size() > 1)
      table_constraint += ", " + cols[1].name;
    table_constraint += ")";
  } else if (ckind == 3) {
    table_constraint = "check (" + cols[0].name + " is not null)";
  } else if (ckind == 4 && cols.size() > 1) {
    table_constraint = "check (" + cols[0].name + " is not null or " +
                       cols[1].name + " is not null)";
  }
}

struct create_table_as_stmt : prod {
  string name;
  string modifier;
  bool no_data = false;
  shared_ptr<query_spec> query;
  create_table_as_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "create " << modifier << "table " << name << " as " << *query;
    if (no_data)
      out << " with no data";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

create_table_as_stmt::create_table_as_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  if (s->schema->generator->allow_temp_table_as() && d6() == 1)
    modifier = "temp ";
  name = gt::identifier("sqlsmith_ctas");
  query = make_shared<query_spec>(this, s);
  no_data = (d6() > 4);
}

struct create_view_stmt : prod {
  string name;
  bool or_replace = false;
  shared_ptr<query_spec> query;
  create_view_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "create ";
    if (or_replace)
      out << "or replace ";
    out << "view " << name << " as " << *query;
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

create_view_stmt::create_view_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  name = gt::identifier("sqlsmith_view");
  or_replace = (d6() > 4);
  query = make_shared<query_spec>(this, s);
}

struct create_index_stmt : prod {
  struct scope myscope;
  table *tab = 0;
  string name;
  bool unique = false;
  string where_clause;
  vector<string> cols;
  create_index_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "create ";
    if (unique) out << "unique ";
    out << "index " << name << " on " << tab->ident() << " (";
    for (size_t i = 0; i < cols.size(); ++i) {
      if (i) out << ", ";
      out << cols[i];
    }
    out << ")";
    if (!where_clause.empty())
      out << " where " << where_clause;
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
  }
};

create_index_stmt::create_index_stmt(prod *p, struct scope *s)
  : prod(p), myscope(s)
{
  scope = &myscope;
  myscope.tables = s->tables;
  myscope.refs.clear();
  tab = pick_user_base_table(s);
  name = gt::identifier("sqlsmith_idx");
  unique = (d6() > 4);
  int n = 1 + (d6() % 2);
  static const char *dirs[] = { "", " asc", " desc" };
  static const char *nulls[] = { "", " nulls first", " nulls last" };
  for (int i = 0; i < n; ++i) {
    column &c = random_pick(tab->columns());
    string item = c.name;
    item += dirs[d6() % 3];
    item += nulls[d6() % 3];
    cols.push_back(item);
  }
  if (d6() > 3) {
    column &c = random_pick(tab->columns());
    where_clause = c.name + " is not null";
  }
}

struct alter_table_stmt : prod {
  vector<shared_ptr<value_expr> > exprs;
  string text;
  alter_table_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &e : exprs)
      e->accept(v);
  }
};

alter_table_stmt::alter_table_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  table *tab = pick_user_base_table(s);
  column &col = random_pick(tab->columns());
  string tname = tab->ident();
  ostringstream out;
  int kind = 1 + (d6() % 6);
  switch (kind) {
  case 1: {
    sqltype *t = pick_ddl_type(this);
    out << "alter table " << tname << " add column ";
    if (d6() > 4) out << "if not exists ";
    out << gt::identifier("c") << " " << t->name;
    if (d6() > 3) {
      auto def = make_shared<const_expr>(this, t);
      exprs.push_back(def);
      out << " default " << *def;
    }
    break;
  }
  case 2:
    // Do not destructively alter the shared fixture schema.
    out << "alter table " << tname << " drop column if exists "
        << gt::identifier("sqlsmith_missing");
    break;
  case 3:
    out << "alter table " << tname << " alter column " << col.name
        << " set statistics " << (1 + d6() % 100);
    break;
  case 4: {
    // Keep the column type/values intact; exercise the ALTER TYPE syntax
    // with a no-op cast to the same type.
    out << "alter table " << tname << " alter column " << col.name
        << " type " << col.type->name << " using cast(" << col.name
        << " as " << col.type->name << ")";
    break;
  }
  case 5:
    if (d6() > 2) {
      sqltype *t = col.type;
      auto def = make_shared<const_expr>(this, t);
      exprs.push_back(def);
      out << "alter table " << tname << " alter column " << col.name
          << " set default " << *def;
    } else {
      out << "alter table " << tname << " alter column " << col.name
          << " drop default";
    }
    break;
  default: {
    // NOT NULL / validated CHECK constraints can fail on existing rows, so
    // exercise validation-safe forms instead.
    if (d6() > 2)
      out << "alter table " << tname << " alter column " << col.name
          << " set statistics " << (1 + d6() % 100);
    else
      out << "alter table " << tname << " add constraint "
          << gt::identifier("sqlsmith_chk") << " check ("
          << col.name << " is null or " << col.name << " is not null)";
    break;
  }
  }
  text = out.str();
}

struct drop_stmt : prod {
  string text;
  drop_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
};

drop_stmt::drop_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  auto prefixed_drop = [](const string &kind, const string &name,
                          const string &create_sql) -> gt::node_ptr {
    return gt::choice({
      gt::seq({
        gt::text("drop "), gt::text(kind), gt::text(" if exists "),
        gt::text(name),
        gt::optional(gt::choice({ gt::text(" cascade"),
                                  gt::text(" restrict") }), 45),
      }),
      gt::seq({
        gt::text(create_sql), gt::text("; drop "), gt::text(kind),
        gt::text(" "), gt::optional(gt::text("if exists "), 35),
        gt::text(name),
        gt::optional(gt::choice({ gt::text(" cascade"),
                                  gt::text(" restrict") }), 45),
      }),
    });
  };
  int kind = gt::random_int(0, 5);
  if (kind == 0 || kind == 1 || kind == 2) {
    table *tab = pick_user_base_table(s);
    column *col = 0;
    for (auto &c : tab->columns())
      if (c.type && type_supports_ordering(c.type)) {
        col = &c;
        break;
      }
    if (!col)
      col = &tab->columns()[0];
    string name = gt::identifier("sqlsmith_drop");
    if (kind == 0) {
      text = gt::render(prefixed_drop("table", name,
        "create table " + name + " (c integer)"));
    } else if (kind == 1) {
      text = gt::render(prefixed_drop("view", name,
        "create view " + name + " as select 1 as c"));
    } else {
      text = gt::render(gt::seq({
        gt::text("create index "), gt::text(name), gt::text(" on "),
        gt::text(tab->ident()), gt::text(" ("),
        gt::text(s->schema->generator->render_column_name(col->name)),
        gt::text("); drop index "), gt::optional(gt::text("if exists "), 35),
        gt::text(tab->schema + "." + name),
        gt::optional(gt::choice({ gt::text(" cascade"),
                                  gt::text(" restrict") }), 45),
      }));
    }
  } else {
    string name = gt::identifier("sqlsmith_drop");
    if (kind == 3) {
      text = gt::render(prefixed_drop("sequence", name,
        "create sequence " + name));
    } else if (kind == 4) {
      text = gt::render(prefixed_drop("schema", name,
        "create schema " + name));
    } else {
      text = gt::render(prefixed_drop("type", name,
        "create type " + name + " as enum ('x')"));
    }
  }
}

struct create_sequence_stmt : prod {
  string text;
  create_sequence_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
};

create_sequence_stmt::create_sequence_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  text = gt::render(gt::seq({
    gt::text("create sequence "), gt::text(gt::identifier("sqlsmith_seq")),
    gt::optional(gt::seq({ gt::text(" start with "),
                           gt::text(gt::int_literal(1, 500)) }), 70),
    gt::optional(gt::seq({ gt::text(" increment by "),
                           gt::text(gt::int_literal(1, 10)) }), 75),
    gt::optional(gt::seq({ gt::text(" minvalue "),
                           gt::text(gt::int_literal(-100, 1)) }), 45),
    gt::optional(gt::seq({ gt::text(" maxvalue "),
                           gt::text(gt::int_literal(500, 10000)) }), 45),
    gt::optional(gt::seq({ gt::text(" cache "),
                           gt::text(gt::int_literal(2, 20)) }), 50),
    gt::optional(gt::text(" cycle"), 40),
  }));
}

struct create_schema_stmt : prod {
  string text;
  create_schema_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = gt::render(gt::seq({
      gt::text("create schema "), gt::text(gt::identifier("sqlsmith_schema")),
      gt::optional(gt::seq({
        gt::text(" authorization "),
        gt::choice({ gt::text("current_user"), gt::text("current_role"),
                     gt::text("session_user") }),
      }), 45),
      gt::optional(gt::seq({
        gt::text(" create table "), gt::text(gt::identifier("sqlsmith_sc_t")),
        gt::text(" (c integer)"),
      }), 35),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_enum_stmt : prod {
  string text;
  create_enum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int n = gt::random_int(2, 5);
    vector<gt::node_ptr> labels;
    for (int i = 0; i < n; ++i) {
      if (i)
        labels.push_back(gt::text(", "));
      labels.push_back(gt::text(gt::quoted_text(1, 8, false)));
    }
    text = gt::render(gt::seq({
      gt::text("create type "), gt::text(gt::identifier("sqlsmith_enum")),
      gt::text(" as enum ("), gt::seq(std::move(labels)), gt::text(")"),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct comment_stmt : prod {
  string text;
  comment_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
};

comment_stmt::comment_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  table *tab = pick_user_base_table(s);
  vector<gt::node_ptr> targets = {
    gt::seq({ gt::text("table "), gt::text(tab->ident()) }),
    gt::text("schema public"),
    gt::seq({ gt::text("database "), gt::text("postgres") }),
  };
  if (!tab->columns().empty()) {
    column &col = random_pick(tab->columns());
    targets.push_back(gt::seq({ gt::text("column "), gt::text(tab->ident()),
                                gt::text("."), gt::text(col.name) }));
  }
  text = gt::render(gt::seq({
    gt::text("comment on "), gt::choice(std::move(targets)),
    gt::text(" is "),
    gt::choice({ gt::text(gt::quoted_text(0, 24, true)),
                 gt::text("null") }),
  }));
}

/* ------------------------------------------------------------------ */
/* Utility / procedural family                                         */
/* ------------------------------------------------------------------ */

struct explain_stmt : prod {
  string prefix;
  shared_ptr<query_spec> query;
  string text;
  explain_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

explain_stmt::explain_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  prefix = gt::render(gt::choice({
    gt::text("explain "),
    gt::text("explain (analyze, verbose) "),
    gt::text("explain (format json) "),
    gt::text("explain (costs off) "),
  }));
  query = make_shared<query_spec>(this, s);
  text = gt::render(gt::choice({
    gt::seq({ gt::text(prefix), gt::text(render_prod(*query)) }),
    gt::seq({ gt::text("explain (format yaml) "),
              gt::text(render_prod(*query)) }),
  }));
}

struct do_stmt : prod {
  string text;
  do_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
};

do_stmt::do_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  bool plpgsql = s->schema->generator->allow_plpgsql_language();
  vector<gt::node_ptr> bodies = {
    gt::seq({ gt::text("begin "),
              gt::choice({ gt::text("null;"), gt::text("perform 1;"),
                           gt::text("raise notice 'sqlsmith';") }),
              gt::text(" end;") }),
    gt::seq({ gt::text("declare x integer := "),
              gt::text(gt::int_literal(-100, 100)),
              gt::text("; begin x := x + "),
              gt::text(gt::int_literal(-10, 10)),
              gt::text("; end;") }),
    gt::seq({ gt::text("begin for i in 1.."),
              gt::text(gt::int_literal(1, 8)),
              gt::text(" loop "),
              gt::choice({ gt::text("null;"), gt::text("perform 1;") }),
              gt::text(" end loop; end;") }),
  };
  vector<gt::node_ptr> forms = {
    gt::seq({ gt::text("do $$ "), gt::choice(bodies), gt::text(" $$") }),
  };
  if (plpgsql)
    forms.push_back(gt::seq({
      gt::text("do language plpgsql $$ "), gt::choice(bodies), gt::text(" $$"),
    }));
  text = gt::render(gt::choice(std::move(forms)));
}

struct create_function_stmt : prod {
  string text;
  create_function_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
};

create_function_stmt::create_function_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  sqltype *t = pick_ddl_type(this);
  string name = gt::identifier("sqlsmith_fn");
  string tname = t->name;
  bool plpgsql = s->schema->generator->allow_plpgsql_language();
  vector<gt::node_ptr> bodies = {
    gt::text("language sql as $$ select x $$"),
    gt::seq({ gt::text("language sql immutable as $$ select x $$") }),
    gt::seq({ gt::text("language sql strict as $$ select x $$") }),
  };
  if (plpgsql) {
    bodies.push_back(gt::text("language plpgsql as $$ begin return x; end; $$"));
    bodies.push_back(gt::text("language plpgsql immutable as $$ begin return x; end; $$"));
  }
  text = gt::render(gt::seq({
    gt::text("create "), gt::optional(gt::text("or replace "), 45),
    gt::text("function "), gt::text(name),
    gt::text("("), gt::text("x "), gt::text(tname),
    gt::text(") returns "), gt::text(tname), gt::text(" "),
    gt::choice(std::move(bodies)),
  }));
}

struct set_local_stmt : prod {
  string text;
  set_local_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    struct setting { const char *name; const char *value; };
    static const setting settings[] = {
      { "work_mem", "'4MB'" }, { "work_mem", "'8MB'" },
      { "work_mem", "'16MB'" }, { "statement_timeout", "0" },
      { "statement_timeout", "1000" }, { "statement_timeout", "'2s'" },
      { "lock_timeout", "0" }, { "lock_timeout", "100" },
      { "client_min_messages", "warning" },
      { "client_min_messages", "notice" },
      { "extra_float_digits", "0" }, { "extra_float_digits", "1" },
      { "application_name", "'sqlsmith_native'" },
      { "application_name", "''" },
      { "enable_seqscan", "on" }, { "enable_seqscan", "off" },
      { "enable_indexscan", "off" }, { "enable_indexscan", "on" },
      { "enable_hashjoin", "off" }, { "enable_hashjoin", "on" },
      { "enable_nestloop", "off" }, { "enable_nestloop", "on" },
      { "enable_mergejoin", "off" }, { "enable_mergejoin", "on" },
      { "search_path", "public" }, { "search_path", "pg_catalog, public" },
    };
    const setting &pick = settings[d6() % 26];
    text = gt::render(gt::seq({
      gt::text("set local "), gt::text(pick.name), gt::text(" "),
      gt::choice({ gt::text("to "), gt::text("= ") }),
      gt::text(pick.value),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct show_stmt : prod {
  string text;
  show_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    static const char *params[] = {
      "server_version", "server_version_num", "search_path",
      "transaction_isolation", "work_mem", "statement_timeout",
      "timezone", "client_min_messages", "standard_conforming_strings",
      "server_encoding", "max_connections", "all"
    };
    string p1 = params[d6() % 12];
    vector<gt::node_ptr> parts = {
      gt::text("show "), gt::text(p1),
    };
    if (d6() > 4 && string(p1) != "all")
      parts.push_back(gt::seq({ gt::text("; show "), gt::text(p1) }));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct lock_stmt : prod {
  string text;
  lock_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    text = gt::render(gt::seq({
      gt::text("lock table "),
      gt::optional(gt::text("only "), 35),
      gt::text(tab->ident()),
      gt::text(" in "),
      gt::choice({
        gt::text("access share"), gt::text("row share"),
        gt::text("row exclusive"), gt::text("share"),
        gt::text("share row exclusive"), gt::text("exclusive"),
        gt::text("access exclusive"),
      }),
      gt::text(" mode"), gt::optional(gt::text(" nowait"), 55),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct analyze_stmt : prod {
  string text;
  analyze_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    vector<gt::node_ptr> opt = {
      gt::text("verbose"), gt::text("skip_locked"),
    };
    vector<gt::node_ptr> parts = { gt::text("analyze ") };
    if (d6() > 3) {
      parts.push_back(gt::text("("));
      parts.push_back(gt::choice(opt));
      parts.push_back(gt::text(") "));
    }
    parts.push_back(gt::text(tab->ident()));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct vacuum_stmt : prod {
  string text;
  vacuum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    vector<gt::node_ptr> parts = { gt::text("vacuum ") };
    if (d6() > 3) {
      vector<gt::node_ptr> opt = {
        gt::text("analyze"), gt::text("verbose"), gt::text("freeze"),
        gt::text("disable_page_skipping"), gt::text("full"),
      };
      parts.push_back(gt::text("("));
      parts.push_back(gt::choice(std::move(opt)));
      parts.push_back(gt::text(") "));
    }
    parts.push_back(gt::text(tab->ident()));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct privilege_stmt : prod {
  string text;
  privilege_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    bool grant = (d6() > 3);
    string target = gt::render(gt::choice({
      gt::text("public"), gt::text("current_user"),
      gt::text("session_user"),
    }));
    vector<gt::node_ptr> parts = {
      gt::text(grant ? "grant " : "revoke "),
      gt::choice({
        gt::text("select"), gt::text("insert"), gt::text("update"),
        gt::text("delete"), gt::text("all privileges"),
        gt::text("select, insert"),
      }),
      gt::text(" on table "), gt::text(tab->ident()),
      gt::text(grant ? " to " : " from "), gt::text(target),
    };
    if (grant && target != "public" && gt::probability(20))
      parts.push_back(gt::text(" with grant option"));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

/* ------------------------------------------------------------------ */
/* Utility / DCL / DDL additions                                       */
/* ------------------------------------------------------------------ */

struct listen_stmt : prod {
  string text;
  listen_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string chan = gt::identifier("sqlsmith_chan");
    text = gt::render(gt::seq({
      gt::text("listen "), gt::text(chan),
      gt::optional(gt::seq({ gt::text("; notify "), gt::text(chan),
                             gt::optional(gt::seq({
                               gt::text(", "),
                               gt::text(gt::quoted_text(0, 12, true)),
                             }), 5) }), 45),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct unlisten_stmt : prod {
  string text;
  unlisten_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string chan = gt::identifier("sqlsmith_chan");
    text = gt::render(gt::choice({
      gt::seq({ gt::text("unlisten "), gt::text(chan) }),
      gt::seq({ gt::text("unlisten *") }),
      gt::seq({ gt::text("listen "), gt::text(chan),
                gt::text("; unlisten "), gt::text(chan) }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct notify_stmt : prod {
  string text;
  notify_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string chan = gt::identifier("sqlsmith_chan");
    text = gt::render(gt::seq({
      gt::optional(gt::seq({ gt::text("listen "), gt::text(chan),
                             gt::text("; ") }), 35),
      gt::text("notify "), gt::text(chan),
      gt::optional(gt::seq({
        gt::text(", "), gt::text(gt::quoted_text(0, 20, true)),
      }), 65),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct deallocate_stmt : prod {
  string text;
  deallocate_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_prep");
    text = gt::render(gt::choice({
      gt::text("deallocate all"),
      gt::text("deallocate prepare all"),
      gt::seq({ gt::text("prepare "), gt::text(name),
                gt::text(" as select 1; deallocate prepare "),
                gt::text(name) }),
      gt::seq({ gt::text("prepare "), gt::text(name),
                gt::text(" as select 1; deallocate "),
                gt::text(name) }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct discard_stmt : prod {
  string text;
  discard_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = gt::render(gt::seq({
      gt::text("discard "),
      gt::choice({ gt::text("plans"), gt::text("sequences"),
                   gt::text("temp") }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct variable_reset_stmt : prod {
  string text;
  variable_reset_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    static const char *params[] = {
      "work_mem", "statement_timeout", "lock_timeout",
      "enable_seqscan", "enable_indexscan", "application_name",
      "all", "search_path", "client_min_messages"
    };
    string p1 = params[d6() % 9];
    text = gt::render(gt::seq({
      gt::text("reset "), gt::text(p1),
      gt::optional(gt::seq({ gt::text("; show "), gt::text(p1) }), 35),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct constraints_set_stmt : prod {
  string text;
  constraints_set_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    auto one = []() -> gt::node_ptr {
      return gt::seq({
        gt::text("set constraints "),
        gt::choice({ gt::text("all") }),
        gt::text(" "),
        gt::choice({ gt::text("deferred"), gt::text("immediate") }),
      });
    };
    text = gt::render(gt::choice({
      one(),
      gt::seq({ one(), gt::text("; "), one() }),
      gt::seq({ one(), gt::text("; "), one(), gt::text("; "), one() }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_domain_stmt : prod {
  string text;
  create_domain_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = gt::render(gt::seq({
      gt::text("create domain "), gt::text(gt::identifier("sqlsmith_dom")),
      gt::text(" as "),
      gt::choice({ gt::text("integer"), gt::text("bigint"),
                   gt::text("text"), gt::text("numeric(8,2)") }),
      gt::optional(gt::seq({
        gt::text(" constraint "), gt::text(gt::identifier("sqlsmith_dom_chk")),
        gt::text(" check (value is not null)"),
      }), 35),
      gt::optional(gt::text(" not null"), 35),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_policy_stmt : prod {
  string text;
  create_policy_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    column &col = random_pick(tab->columns());
    string cname = s->schema->generator->render_column_name(col.name);
    auto using_expr = [cname]() -> gt::node_ptr {
      return gt::choice({
        gt::text("true"), gt::text("false"),
        gt::seq({ gt::text(cname), gt::text(" is not null") }),
        gt::seq({ gt::text(cname), gt::text(" is null") }),
        gt::seq({ gt::text(cname), gt::text(" = "), gt::text(cname) }),
      });
    };
    int mode = d6() % 5;
    vector<gt::node_ptr> parts = {
      gt::text("create policy "), gt::text(gt::identifier("sqlsmith_pol")),
      gt::text(" on "), gt::text(tab->ident()),
      gt::optional(gt::text(" as restrictive"), 35),
      gt::text(" for "),
    };
    if (mode == 0) {
      parts.push_back(gt::text("all"));
    } else if (mode == 1) {
      parts.push_back(gt::text("select"));
    } else if (mode == 2) {
      parts.push_back(gt::text("insert"));
    } else if (mode == 3) {
      parts.push_back(gt::text("update"));
    } else {
      parts.push_back(gt::text("delete"));
    }
    if (mode != 2) {
      parts.push_back(gt::text(" using ("));
      parts.push_back(using_expr());
      parts.push_back(gt::text(")"));
    }
    if (mode == 0 || mode == 2 || mode == 3) {
      if (gt::probability(55)) {
        parts.push_back(gt::text(" with check ("));
        parts.push_back(using_expr());
        parts.push_back(gt::text(")"));
      }
    }
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_matview_stmt : prod {
  shared_ptr<query_spec> query;
  string name;
  bool with_no_data;
  create_matview_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    name = gt::identifier("sqlsmith_mv");
    query = make_shared<query_spec>(this, s);
    with_no_data = (d6() > 3);
  }
  virtual void out(ostream &out) {
    out << "create materialized view " << name << " as " << *query;
    if (with_no_data)
      out << " with no data";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

struct refresh_matview_stmt : prod {
  string text;
  refresh_matview_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = gt::identifier("sqlsmith_mv_ref");
    vector<gt::node_ptr> body = {
      gt::text("create materialized view "), gt::text(name),
      gt::text(" as "),
      gt::choice({ gt::text("select 1 as x"),
                   gt::text("select 1 as x, 2 as y"),
                   gt::text("select 1 as x where false") }),
      gt::optional(gt::text(" with no data"), 45),
      gt::text("; refresh materialized view "),
      gt::text(name),
      gt::optional(gt::seq({
        gt::text(" with "),
        gt::choice({ gt::text("no data"), gt::text("data") }),
      }), 40),
    };
    text = gt::render(gt::seq(std::move(body)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_stats_stmt : prod {
  string text;
  create_stats_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<table *> candidates;
    for (auto *t : s->schema->base_tables)
      if (t && t->is_base_table && t->schema != "pg_catalog" &&
          t->schema != "information_schema" && t->columns().size() >= 2)
        candidates.push_back(t);
    if (candidates.empty())
      fail("no table with two columns for CREATE STATISTICS");
    table *tab = random_pick(candidates);
    int ncol = static_cast<int>(tab->columns().size());
    int c0 = d6() % ncol;
    int c1 = (c0 + 1 + (d6() % (ncol - 1))) % ncol;
    text = gt::render(gt::seq({
      gt::text("create statistics "),
      gt::optional(gt::text("if not exists "), 40),
      gt::text(gt::identifier("sqlsmith_stats")), gt::text(" "),
      gt::optional(gt::seq({
        gt::text(" ("),
        gt::choice({
          gt::text("ndistinct"), gt::text("dependencies"), gt::text("mcv"),
          gt::text("ndistinct, dependencies"),
          gt::text("ndistinct, dependencies, mcv"),
        }),
        gt::text(")"),
      }), 70),
      gt::text(" on "),
      gt::text(s->schema->generator->render_column_name(
          tab->columns()[c0].name)),
      gt::text(", "),
      gt::text(s->schema->generator->render_column_name(
          tab->columns()[c1].name)),
      gt::text(" from "), gt::text(tab->ident()),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_trigger_stmt : prod {
  string text;
  create_trigger_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    string fn = gt::identifier("sqlsmith_trg_fn");
    string trg = gt::identifier("sqlsmith_trg");
    text = gt::render(gt::seq({
      gt::text("create "), gt::optional(gt::text("or replace "), 45),
      gt::text("function "), gt::text(fn),
      gt::text("() returns trigger language plpgsql as $$ begin return "),
      gt::choice({ gt::text("new"), gt::text("old") }),
      gt::text("; end $$; create trigger "), gt::text(trg), gt::text(" "),
      gt::choice({ gt::text("before"), gt::text("after") }),
      gt::text(" "),
      gt::choice({
        gt::text("insert"), gt::text("update"), gt::text("delete"),
        gt::text("insert or update"), gt::text("update or delete"),
        gt::text("insert or update or delete"),
      }),
      gt::text(" on "), gt::text(tab->ident()),
      gt::optional(gt::text(" for each row"), 70),
      gt::text(" execute function "), gt::text(fn), gt::text("()"),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct call_stmt : prod {
  string text;
  call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string fn = gt::identifier("sqlsmith_proc");
    vector<gt::node_ptr> parts = { gt::text("create ") };
    if (s->schema->generator->use_oracle_procedure_syntax()) {
      parts.push_back(gt::optional(gt::text("or replace "), 45));
      parts.push_back(gt::text("procedure "));
      parts.push_back(gt::text(fn));
      parts.push_back(gt::text(" as begin null; end;"));
    } else {
      parts.push_back(gt::optional(gt::text("or replace "), 45));
      parts.push_back(gt::text("procedure "));
      parts.push_back(gt::text(fn));
      parts.push_back(gt::text("() language plpgsql as $$ begin null; end $$;"));
    }
    parts.push_back(gt::text("; call "));
    parts.push_back(gt::text(fn));
    parts.push_back(gt::text("()"));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct reindex_stmt : prod {
  string text;
  reindex_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    column *col = 0;
    for (auto &c : tab->columns())
      if (c.type && type_supports_ordering(c.type)) {
        col = &c;
        break;
      }
    if (!col)
      fail("no btree-indexable column for REINDEX");
    string idx = gt::identifier("sqlsmith_idx_re");
    string qualified_idx = tab->schema + "." + idx;
    text = gt::render(gt::seq({
      gt::text("create "), gt::optional(gt::text("unique "), 30),
      gt::text("index "), gt::text(idx), gt::text(" on "),
      gt::text(tab->ident()), gt::text(" ("),
      gt::text(s->schema->generator->render_column_name(col->name)),
      gt::text("); "),
      gt::choice({
        gt::seq({ gt::text("reindex index "), gt::text(qualified_idx) }),
        gt::seq({ gt::text("reindex table "), gt::text(tab->ident()) }),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_sequence_stmt : prod {
  string text;
  alter_sequence_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string seq = gt::identifier("sqlsmith_seq_alt");
    text = gt::render(gt::seq({
      gt::text("create sequence "), gt::text(seq),
      gt::optional(gt::seq({
        gt::text(" start with "), gt::text(std::to_string(gt::random_int(1, 50))),
        gt::text(" increment by "), gt::text(std::to_string(gt::random_int(1, 7))),
      }), 45),
      gt::text("; alter sequence "), gt::text(seq),
      gt::text(" "),
      gt::choice({
        gt::text(s->schema->generator->sequence_restart_clause()),
        gt::seq({ gt::text("increment by "),
                  gt::text(std::to_string(gt::random_int(1, 9))) }),
        gt::seq({ gt::text("minvalue "),
                  gt::text(std::to_string(gt::random_int(-20, 0))),
                  gt::text(" maxvalue "),
                  gt::text(std::to_string(gt::random_int(10, 1000))) }),
        gt::text("cycle"),
        gt::text("no cycle"),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};


struct transaction_stmt : prod {
  string text;
  transaction_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string sp = gt::identifier("sqlsmith_sp");
    text = gt::render(gt::choice({
      gt::seq({ gt::text("savepoint "), gt::text(sp) }),
      gt::seq({ gt::text("savepoint "), gt::text(sp),
                gt::text("; release savepoint "), gt::text(sp) }),
      gt::seq({ gt::text("savepoint "), gt::text(sp),
                gt::text("; rollback to savepoint "), gt::text(sp),
                gt::text("; release savepoint "), gt::text(sp) }),
      gt::seq({
        gt::text("set transaction isolation level "),
        gt::choice({ gt::text("read committed"),
                     gt::text("repeatable read"),
                     gt::text("serializable"),
                     gt::text("read uncommitted") }),
      }),
      gt::seq({
        gt::text("set transaction "),
        gt::choice({ gt::text("read only"), gt::text("read write") }),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct declare_cursor_stmt : prod {
  string name;
  bool with_hold;
  shared_ptr<query_spec> query;
  declare_cursor_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "declare " << name << " cursor ";
    if (with_hold)
      out << "with hold ";
    out << "for " << *query;
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

declare_cursor_stmt::declare_cursor_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  name = gt::identifier("sqlsmith_cur");
  query = make_shared<query_spec>(this, s);
  with_hold = d6() > 3;
}

struct fetch_cursor_stmt : prod {
  string name;
  string direction;
  shared_ptr<query_spec> query;
  fetch_cursor_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "declare " << name << " cursor for " << *query
        << "; fetch " << direction << " from " << name
        << "; close " << name;
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

fetch_cursor_stmt::fetch_cursor_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  name = gt::identifier("sqlsmith_cur");
  query = make_shared<query_spec>(this, s);
  static const char *directions[] = {
    "next", "first", "forward 1"
  };
  direction = directions[d6() % 3];
}

struct close_portal_stmt : prod {
  string name;
  shared_ptr<query_spec> query;
  close_portal_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "declare " << name << " cursor for " << *query
        << "; close " << name;
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

close_portal_stmt::close_portal_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  name = gt::identifier("sqlsmith_cur");
  query = make_shared<query_spec>(this, s);
}

struct execute_prepared_stmt : prod {
  string name;
  shared_ptr<query_spec> query;
  execute_prepared_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "prepare " << name << " as " << *query
        << "; execute " << name << "; deallocate " << name;
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

execute_prepared_stmt::execute_prepared_stmt(prod *p, struct scope *s)
  : prod(p)
{
  scope = s;
  name = gt::identifier("sqlsmith_prep");
  query = make_shared<query_spec>(this, s);
}

struct rename_stmt : prod {
  string text;
  rename_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string old_name = gt::identifier("sqlsmith_ren");
    string new_name = gt::identifier("sqlsmith_ren2");
    string col_a = gt::identifier("a");
    string col_b = gt::identifier("b");
    string col_a2 = gt::identifier("a2");
    text = gt::render(gt::seq({
      gt::text("create table "), gt::text(old_name), gt::text(" ("),
      gt::text(col_a), gt::text(" "),
      gt::choice({ gt::text("integer"), gt::text("bigint"),
                   gt::text("text"), gt::text("numeric(6,2)") }),
      gt::text(", "), gt::text(col_b), gt::text(" "),
      gt::choice({ gt::text("text"), gt::text("integer"),
                   gt::text("varchar(16)"), gt::text("boolean") }),
      gt::text("); alter table "), gt::text(old_name),
      gt::choice({
        gt::seq({ gt::text(" rename to "), gt::text(new_name) }),
        gt::seq({ gt::text(" rename column "), gt::text(col_a),
                  gt::text(" to "), gt::text(col_a2) }),
        gt::seq({ gt::text(" rename column "), gt::text(col_b),
                  gt::text(" to "), gt::text(gt::identifier("b2")) }),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_domain_stmt : prod {
  string text;
  alter_domain_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string dom = gt::identifier("sqlsmith_dom_alt");
    string ck = gt::identifier("sqlsmith_dom_ck");
    string base = gt::render(gt::choice({
      gt::text("integer"), gt::text("bigint"), gt::text("numeric(10,2)"),
    }));
    text = gt::render(gt::seq({
      gt::text("create domain "), gt::text(dom), gt::text(" as "),
      gt::text(base),
      gt::optional(gt::text(" check (value > -1000000)"), 45),
      gt::text("; alter domain "), gt::text(dom),
      gt::choice({
        gt::seq({
          gt::text(" set default "),
          gt::text(std::to_string(gt::random_int(-20, 100))),
        }),
        gt::seq({
          gt::text(" add constraint "), gt::text(ck),
          gt::text(" check (value is not null); alter domain "),
          gt::text(dom), gt::text(" drop constraint "), gt::text(ck),
        }),
        gt::seq({
          gt::text(" set not null; alter domain "), gt::text(dom),
          gt::text(" drop not null"),
        }),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_enum_stmt : prod {
  string text;
  alter_enum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string en = gt::identifier("sqlsmith_enum_alt");
    string v1 = gt::identifier("v");
    string v2 = gt::identifier("v");
    string v3 = gt::identifier("v");
    text = gt::render(gt::seq({
      gt::text("create type "), gt::text(en), gt::text(" as enum ('"),
      gt::text(v1), gt::text("', '"), gt::text(v2), gt::text("');"),
      gt::text(" alter type "), gt::text(en), gt::text(" "),
      gt::choice({
        gt::seq({ gt::text("rename value '"), gt::text(v1),
                  gt::text("' to '"), gt::text(gt::identifier("renamed")),
                  gt::text("'") }),
        gt::seq({ gt::text("add value '"), gt::text(v3), gt::text("'") }),
        gt::seq({ gt::text("add value if not exists '"), gt::text(v3),
                  gt::text("'") }),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_composite_type_stmt : prod {
  string text;
  alter_composite_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string t = gt::identifier("sqlsmith_comp_alt");
    string a = gt::identifier("a");
    string b = gt::identifier("b");
    text = gt::render(gt::seq({
      gt::text("create type "), gt::text(t), gt::text(" as ("),
      gt::text(a), gt::text(" "),
      gt::choice({ gt::text("integer"), gt::text("text"),
                   gt::text("numeric(8,2)") }),
      gt::text("); alter type "), gt::text(t), gt::text(" "),
      gt::choice({
        gt::seq({ gt::text("alter attribute "), gt::text(a),
                  gt::text(" type "),
                  gt::choice({ gt::text("bigint"), gt::text("text"),
                               gt::text("double precision") }) }),
        gt::seq({ gt::text("add attribute "), gt::text(b),
                  gt::text(" "),
                  gt::choice({ gt::text("text"), gt::text("integer"),
                               gt::text("boolean") }) }),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_function_stmt : prod {
  string text;
  alter_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string fn = gt::identifier("sqlsmith_fn_alt");
    text = gt::render(gt::seq({
      gt::text("create function "), gt::text(fn),
      gt::text("(x integer) returns integer language sql as $$ select x $$;"),
      gt::text(" alter function "), gt::text(fn), gt::text("(integer) "),
      gt::choice({
        gt::text("strict"), gt::text("immutable"), gt::text("stable"),
        gt::text("volatile"), gt::seq({ gt::text("cost "),
          gt::text(std::to_string(gt::random_int(1, 500))) }),
        gt::text("leakproof"),
      }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct drop_function_stmt : prod {
  string text;
  drop_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string fn = gt::identifier("sqlsmith_fn_drop");
    text = gt::render(gt::seq({
      gt::text("create function "), gt::text(fn),
      gt::text("(x integer) returns integer language sql as $$ select x $$;"),
      gt::text(" drop function "), gt::text(fn), gt::text("(integer)"),
      gt::optional(gt::text(" cascade"), 30),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct drop_aggregate_stmt : prod {
  string text;
  drop_aggregate_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string sf = gt::identifier("sqlsmith_ag_sf");
    string ag = gt::identifier("sqlsmith_ag");
    string ty = gt::render(gt::choice({
      gt::text("integer"), gt::text("bigint"), gt::text("numeric"),
    }));
    text = gt::render(gt::seq({
      gt::text("create function "), gt::text(sf),
      gt::text("(x "), gt::text(ty), gt::text(", y "), gt::text(ty),
      gt::text(") returns "), gt::text(ty),
      gt::text(" language sql as $$ select x + y $$;"),
      gt::text(" create aggregate "), gt::text(ag),
      gt::text("("), gt::text(ty), gt::text(") (sfunc = "), gt::text(sf),
      gt::text(", stype = "), gt::text(ty),
      gt::text(", initcond = '0'); drop aggregate "),
      gt::text(ag), gt::text("("), gt::text(ty),
      gt::text("); drop function "), gt::text(sf),
      gt::text("("), gt::text(ty), gt::text(", "), gt::text(ty),
      gt::text(")"),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_rule_stmt : prod {
  string text;
  create_rule_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    string rule = gt::identifier("sqlsmith_rule");
    text = gt::render(gt::seq({
      gt::text("create rule "), gt::text(rule), gt::text(" as on "),
      gt::choice({ gt::text("insert"), gt::text("update"),
                   gt::text("delete") }),
      gt::text(" to "), gt::text(tab->ident()), gt::text(" do "),
      gt::choice({ gt::text("instead nothing"), gt::text("nothing") }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_policy_stmt : prod {
  string text;
  alter_policy_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    string pol = gt::identifier("sqlsmith_pol_alt");
    string ident = tab->ident();
    int role = d6() % 5;
    string role_sql;
    if (role == 0) role_sql = "all";
    else if (role == 1) role_sql = "select";
    else if (role == 2) role_sql = "insert";
    else if (role == 3) role_sql = "update";
    else role_sql = "delete";
    string cond0 = gt::render(gt::choice({
      gt::text("true"), gt::text("false"),
      gt::text("1 = 1"), gt::text("1 <> 1"),
    }));
    string cond1 = gt::render(gt::choice({
      gt::text("true"), gt::text("false"),
      gt::text("1 = 1"), gt::text("1 <> 1"),
    }));
    string role_target = gt::render(gt::choice({
      gt::text("public"), gt::text("current_user"), gt::text("session_user"),
    }));
    vector<gt::node_ptr> parts = {
      gt::text("create policy "), gt::text(pol), gt::text(" on "),
      gt::text(ident), gt::text(" for "), gt::text(role_sql),
      gt::text(" to "), gt::text(role_target),
    };
    if (role == 2) {
      parts.push_back(gt::text(" with check ("));
      parts.push_back(gt::text(cond0));
      parts.push_back(gt::text(")"));
    } else if (role == 1 || role == 4) {
      parts.push_back(gt::text(" using ("));
      parts.push_back(gt::text(cond0));
      parts.push_back(gt::text(")"));
    } else {
      parts.push_back(gt::text(" using ("));
      parts.push_back(gt::text(cond0));
      parts.push_back(gt::text(") with check ("));
      parts.push_back(gt::text(cond1));
      parts.push_back(gt::text(")"));
    }
    parts.push_back(gt::text("; alter policy "));
    parts.push_back(gt::text(pol));
    parts.push_back(gt::text(" on "));
    parts.push_back(gt::text(ident));
    parts.push_back(gt::text(" to "));
    parts.push_back(gt::text(role_target));
    if (role == 2) {
      parts.push_back(gt::text(" with check (true)"));
    } else {
      parts.push_back(gt::text(" using (true)"));
    }
    parts.push_back(gt::text("; drop policy "));
    parts.push_back(gt::text(pol));
    parts.push_back(gt::text(" on "));
    parts.push_back(gt::text(ident));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_statistics_stmt : prod {
  string text;
  alter_statistics_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    vector<table *> candidates;
    for (auto *t : s->schema->base_tables)
      if (t && t->is_base_table && t->columns().size() >= 2 &&
          t->schema != "pg_catalog" && t->schema != "information_schema" &&
          t->schema != "sys")
        candidates.push_back(t);
    if (candidates.empty())
      fail("no table with two columns for ALTER STATISTICS");
    table *tab = random_pick(candidates);
    int ncol = static_cast<int>(tab->columns().size());
    int c0 = d6() % ncol;
    int c1 = (c0 + 1 + (d6() % (ncol - 1))) % ncol;
    string st = gt::identifier("sqlsmith_stats_alt");
    string c0name = s->schema->generator->render_column_name(
        tab->columns()[c0].name);
    string c1name = s->schema->generator->render_column_name(
        tab->columns()[c1].name);
    text = gt::render(gt::seq({
      gt::text("create statistics "), gt::text(st), gt::text(" ("),
      gt::choice({ gt::text("ndistinct"), gt::text("dependencies"),
                   gt::text("mcv"),
                   gt::text("ndistinct, dependencies") }),
      gt::text(") on "), gt::text(c0name), gt::text(", "),
      gt::text(c1name), gt::text(" from "), gt::text(tab->ident()),
      gt::text("; alter statistics "), gt::text(st),
      gt::text(" set statistics "),
      gt::text(std::to_string(gt::random_int(1, 1000))),
      gt::text("; drop statistics "), gt::text(st),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_owner_stmt : prod {
  string text;
  alter_owner_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string obj = gt::identifier("sqlsmith_owner");
    text = gt::render(gt::seq({
      gt::text("create table "), gt::text(obj), gt::text(" ("),
      gt::text(gt::identifier("c")), gt::text(" "),
      gt::choice({ gt::text("integer"), gt::text("text"),
                   gt::text("bigint"), gt::text("boolean") }),
      gt::text("); alter table "), gt::text(obj), gt::text(" owner to "),
      gt::choice({ gt::text("current_user"), gt::text("session_user") }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_object_schema_stmt : prod {
  string text;
  alter_object_schema_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string s1 = gt::identifier("sqlsmith_ns1");
    string s2 = gt::identifier("sqlsmith_ns2");
    string tbl = gt::identifier("sqlsmith_nst");
    text = gt::render(gt::seq({
      gt::text("create schema "), gt::text(s1),
      gt::text("; create schema "), gt::text(s2),
      gt::text("; create table "), gt::text(s1), gt::text("."),
      gt::text(tbl), gt::text(" ("), gt::text(gt::identifier("c")),
      gt::text(" "),
      gt::choice({ gt::text("integer"), gt::text("text"),
                   gt::text("bigint") }),
      gt::text("); alter table "), gt::text(s1), gt::text("."),
      gt::text(tbl), gt::text(" set schema "), gt::text(s2),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_default_privileges_stmt : prod {
  string text;
  alter_default_privileges_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    bool grant = (d6() > 2);
    int obj_kind = d6() % 5;
    bool use_in_schema = (obj_kind != 4);
    vector<gt::node_ptr> privs;
    string obj;
    switch (obj_kind) {
    case 0:
      obj = "tables";
      privs = { gt::text("select"), gt::text("insert"), gt::text("update"),
                gt::text("delete"), gt::text("truncate"), gt::text("references"),
                gt::text("trigger"), gt::text("all privileges"),
                gt::text("select, insert") };
      break;
    case 1:
      obj = "sequences";
      privs = { gt::text("usage"), gt::text("select"), gt::text("update"),
                gt::text("all privileges") };
      break;
    case 2:
      obj = "functions";
      privs = { gt::text("execute"), gt::text("all privileges") };
      break;
    case 3:
      obj = "types";
      privs = { gt::text("usage"), gt::text("all privileges") };
      break;
    default:
      obj = "schemas";
      privs = { gt::text("create"), gt::text("usage"),
                gt::text("all privileges") };
      break;
    }
    vector<gt::node_ptr> parts = {
      gt::text("alter default privileges "),
    };
    if (use_in_schema)
      parts.push_back(gt::text("in schema public "));
    parts.push_back(gt::text(grant ? "grant " : "revoke "));
    parts.push_back(gt::choice(std::move(privs)));
    parts.push_back(gt::text(" on "));
    parts.push_back(gt::text(obj));
    parts.push_back(gt::text(grant ? " to " : " from "));
    string target = gt::render(gt::choice({
      gt::text("public"), gt::text("current_user"),
      gt::text("session_user"),
    }));
    parts.push_back(gt::text(target));
    if (grant && target != "public" && gt::probability(25))
      parts.push_back(gt::text(" with grant option"));
    text = gt::render(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct grammar_stmt : prod {
  gt::node_ptr tree;
  string text;
  grammar_stmt(prod *p, struct scope *s, gt::node_ptr root)
    : prod(p), tree(std::move(root)) {
    scope = s;
    text = gt::render(tree);
  }
  virtual void out(ostream &out) { out << text; }
};

shared_ptr<prod> make_grammar_stmt(struct scope *s, gt::node_ptr tree)
{
  return make_shared<grammar_stmt>((prod *)0, s, std::move(tree));
}

struct random_type_desc {
  string sql;
  vector<string> defaults;
};

random_type_desc pick_simple_type()
{
  static const vector<random_type_desc> types = {
    { "integer", { "0", "1", "-7", "2147483647" } },
    { "bigint", { "0", "42", "-9223372036854775808" } },
    { "text", { "''", "'alpha'", "'x y'" } },
    { "varchar(32)", { "''", "'beta'" } },
    { "numeric(8,2)", { "0", "12.50", "-3.25" } },
    { "boolean", { "true", "false" } },
    { "date", { "'2024-01-01'", "'2030-12-31'" } },
    { "timestamp", { "'2024-01-01 12:34:56'", "'2030-06-15 00:00:00'" } },
    { "bytea", { "'\\x00'" } },
    { "double precision", { "0.0", "1.5", "-2.25" } },
  };
  return types[gt::random_int(0, (int)types.size() - 1)];
}

// Build a randomized column list production.  Each column is an independent
// grammar subtree with a fresh identifier, randomized type, constraints and
// default value chosen from values valid for that type.
vector<gt::node_ptr> random_column_defs(int min_cols, int max_cols,
                                        vector<string> *column_names = nullptr)
{
  int count = gt::random_int(min_cols, max_cols);
  vector<gt::node_ptr> columns;
  for (int i = 0; i < count; ++i) {
    string cname = gt::identifier("c" + to_string(i), 55);
    if (column_names)
      column_names->push_back(cname);
    random_type_desc td = pick_simple_type();
    string defval = td.defaults[gt::random_int(0, (int)td.defaults.size() - 1)];
    gt::node_ptr constraints = gt::seq({
      gt::optional(gt::choice({ gt::text(" not null"), gt::text(" null") }), 55),
      gt::optional(gt::seq({ gt::text(" default "), gt::text(defval) }), 65),
    });
    columns.push_back(gt::seq({
      gt::text(cname), gt::text(" "), gt::text(td.sql), constraints,
    }));
  }
  return columns;
}

gt::node_ptr comma_join(vector<gt::node_ptr> items)
{
  vector<gt::node_ptr> parts;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i)
      parts.push_back(gt::text(", "));
    parts.push_back(items[i]);
  }
  return gt::seq(std::move(parts));
}

gt::node_ptr space_join(vector<gt::node_ptr> items)
{
  vector<gt::node_ptr> parts;
  for (size_t i = 0; i < items.size(); ++i) {
    if (i)
      parts.push_back(gt::text(" "));
    parts.push_back(items[i]);
  }
  return gt::seq(std::move(parts));
}

gt::node_ptr random_table_definition(const string &table_name,
                                     int min_cols = 1, int max_cols = 4,
                                     vector<string> *column_names = nullptr)
{
  vector<string> local_names;
  auto cols = random_column_defs(min_cols, max_cols,
                                 column_names ? column_names : &local_names);
  const string &first_col = column_names ? column_names->front()
                                         : local_names.front();
  auto cols_node = comma_join(std::move(cols));
  gt::node_ptr table_constraint = gt::seq({});
  if (gt::probability(55)) {
    table_constraint = gt::seq({
      gt::text(", "),
      gt::choice({
        gt::seq({ gt::text("primary key ("), gt::text(first_col), gt::text(")") }),
        gt::seq({ gt::text("unique ("), gt::text(first_col), gt::text(")") }),
      }),
    });
  }
  return gt::seq({
    gt::text("create table "), gt::text(table_name), gt::text(" ("),
    cols_node, table_constraint, gt::text(")"),
  });
}

// Build a role option list production using distinct option categories so
// contradictory alternatives (e.g. SUPERUSER NOSUPERUSER) are never combined.
gt::node_ptr random_role_option_tail(int min_options, int max_options,
                                     bool include_login = true)
{
  vector<gt::node_ptr> categories;
  categories.push_back(gt::choice({
    gt::text("superuser"), gt::text("nosuperuser") }));
  categories.push_back(gt::choice({
    gt::text("createdb"), gt::text("nocreatedb") }));
  categories.push_back(gt::choice({
    gt::text("createrole"), gt::text("nocreaterole") }));
  categories.push_back(gt::choice({
    gt::text("inherit"), gt::text("noinherit") }));
  if (include_login)
    categories.push_back(gt::choice({
      gt::text("login"), gt::text("nologin") }));
  categories.push_back(gt::choice({
    gt::text("replication"), gt::text("noreplication") }));
  categories.push_back(gt::choice({
    gt::text("bypassrls"), gt::text("nobypassrls") }));
  categories.push_back(gt::seq({
    gt::text("connection limit "),
    gt::choice({
      gt::text("-1"), gt::text("0"), gt::text("1"), gt::text("5"),
      gt::text("10"), gt::text("32"),
    }),
  }));
  categories.push_back(gt::seq({
    gt::text("valid until "),
    gt::choice({
      gt::text("'infinity'"),
      gt::text("'2030-01-01'"),
      gt::text("'2035-06-15 12:00:00+00'"),
    }),
  }));
  categories.push_back(gt::seq({
    gt::text("password "), gt::text(gt::quoted_text(4, 12, false)),
  }));

  // Fisher-Yates on production categories, then take a random prefix length.
  for (size_t i = categories.size(); i > 1; --i) {
    size_t j = (size_t)gt::random_int(0, (int)i - 1);
    swap(categories[i - 1], categories[j]);
  }
  int count = gt::random_int(min_options,
                             min(max_options, (int)categories.size()));
  if (count == 0)
    return gt::seq({});
  vector<gt::node_ptr> selected(categories.begin(), categories.begin() + count);
  return gt::seq({
    gt::text(" "),
    gt::optional(gt::text("with "), 50),
    space_join(std::move(selected)),
  });
}

string random_sql_string(bool allow_empty = false)
{
  return gt::quoted_text(allow_empty ? 0 : 1, 12, allow_empty);
}

string random_user_mapping_target()
{
  static const char *targets[] = {
    "current_user", "session_user", "public", "user",
  };
  return targets[gt::random_int(0, 3)];
}

vector<gt::node_ptr> random_foreign_table_columns(int min_cols, int max_cols)
{
  int count = gt::random_int(min_cols, max_cols);
  vector<gt::node_ptr> columns;
  for (int i = 0; i < count; ++i) {
    string cname = gt::identifier("c" + to_string(i), 55);
    random_type_desc td = pick_simple_type();
    gt::node_ptr col = gt::seq({
      gt::text(cname), gt::text(" "), gt::text(td.sql),
      gt::optional(gt::seq({
        gt::text(" options ("),
        gt::text(gt::identifier("colopt", 30)), gt::text(" "),
        gt::text(random_sql_string()), gt::text(")"),
      }), 45),
    });
    columns.push_back(col);
  }
  return columns;
}

gt::node_ptr random_fdw_options(int min_options, int max_options,
                                const string &prefix = "opt")
{
  int count = gt::random_int(min_options, max_options);
  vector<gt::node_ptr> opts;
  for (int i = 0; i < count; ++i) {
    string name = gt::identifier(prefix + to_string(i), 40);
    opts.push_back(gt::seq({
      gt::text(name), gt::text(" "), gt::text(random_sql_string()),
    }));
  }
  return comma_join(std::move(opts));
}

string random_conversion_pair_clause()
{
  struct conv_info {
    const char *src;
    const char *dst;
    const char *proc;
  };
  static const vector<conv_info> conversions = {
    { "EUC_CN", "UTF8", "euc_cn_to_utf8" },
    { "EUC_JP", "UTF8", "euc_jp_to_utf8" },
    { "EUC_KR", "UTF8", "euc_kr_to_utf8" },
    { "GBK", "UTF8", "gbk_to_utf8" },
    { "BIG5", "UTF8", "big5_to_utf8" },
    { "LATIN1", "UTF8", "iso8859_1_to_utf8" },
    { "KOI8R", "UTF8", "koi8r_to_utf8" },
    { "EUC_CN", "MULE_INTERNAL", "euc_cn_to_mic" },
    { "GB18030", "UTF8", "gb18030_to_utf8" },
    { "JOHAB", "UTF8", "johab_to_utf8" },
  };
  const auto &c = conversions[gt::random_int(0, (int)conversions.size() - 1)];
  return string(" for '") + c.src + "' to '" + c.dst +
         "' from pg_catalog." + c.proc;
}

gt::node_ptr random_subscription_options(bool for_create)
{
  vector<gt::node_ptr> opts;
  if (for_create) {
    opts.push_back(gt::text("connect = false"));
    opts.push_back(gt::text("create_slot = false"));
    opts.push_back(gt::text("enabled = false"));
    opts.push_back(gt::text("slot_name = NONE"));
  }
  if (gt::probability(55))
    opts.push_back(gt::text("copy_data = false"));
  if (gt::probability(50))
    opts.push_back(gt::text("synchronous_commit = off"));
  return comma_join(std::move(opts));
}

/* ------------------------------------------------------------------ */
/* Family registry                                                     */
/* ------------------------------------------------------------------ */

bool available_always(struct scope *) { return true; }

// Registered in the coverage table for grammar completeness, but not emitted
// into live runs because the server lacks the required feature or fixture.
bool available_syntax_only(struct scope *) { return false; }

bool available_pg_only(struct scope *s)
{
  return s && s->schema && s->schema->generator &&
         !s->schema->generator->supports_ivory_family();
}

bool available_base_table(struct scope *s)
{
  for (auto *t : s->schema->base_tables)
    if (t && t->is_base_table && !t->columns().empty() &&
        t->schema != "pg_catalog" && t->schema != "information_schema")
      return true;
  return false;
}

bool available_upsert(struct scope *s)
{
  for (auto *t : s->schema->base_tables)
    if (t && t->is_base_table && !t->columns().empty() &&
        (!t->constraints.empty() || !t->unique_keys.empty()))
      return true;
  return false;
}

bool available_set_routines(struct scope *s)
{
  return !s->schema->set_routines.empty();
}

template <typename T>
shared_ptr<prod> make_select_family(struct scope *s)
{
  return make_shared<T>((prod *)0, s);
}

const vector<statement_family> &base_family_table()
{
  static const vector<statement_family> families = {
    { "select_query", "SelectStmt",
      "SELECT with FROM, joins, WHERE, DISTINCT [ON], ORDER BY, LIMIT/OFFSET/FETCH, table functions and VALUES",
      24, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<query_spec>((prod *)0, s); } },
    { "select_grouped", "SelectStmt",
      "GROUP BY columns/ROLLUP/CUBE/GROUPING SETS with aggregates and HAVING",
      10, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<grouped_select>((prod *)0, s); } },
    { "select_set_ops", "SelectStmt",
      "UNION/INTERSECT/EXCEPT [ALL] set operations with ORDER BY/LIMIT",
      10, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<set_query>((prod *)0, s); } },
    { "select_cte", "SelectStmt",
      "WITH common table expression, column lists and MATERIALIZED hints",
      4, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<common_table_expression>((prod *)0, s); } },
    { "select_recursive_cte", "SelectStmt",
      "WITH RECURSIVE bounded recursive CTE",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<recursive_cte_stmt>((prod *)0, s); } },
    { "select_for_update", "SelectStmt",
      "SELECT ... FOR UPDATE/SHARE/NOWAIT",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<select_for_update>((prod *)0, s); } },
    { "values_statement", "SelectStmt",
      "Top-level VALUES statement with ORDER BY/LIMIT",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<values_stmt>((prod *)0, s); } },
    { "insert_values", "InsertStmt",
      "INSERT with full/subset column lists, DEFAULT VALUES and RETURNING",
      7, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<insert_stmt>((prod *)0, s); } },
    { "insert_default_values", "InsertStmt",
      "INSERT ... DEFAULT VALUES",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<insert_default_stmt>((prod *)0, s); } },
    { "insert_select", "InsertStmt",
      "INSERT INTO ... SELECT with target column list",
      5, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<insert_select_stmt>((prod *)0, s); } },
    { "upsert", "InsertStmt",
      "INSERT ... ON CONFLICT ON CONSTRAINT / (columns) DO UPDATE or DO NOTHING",
      3, true, available_upsert,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<upsert_stmt>((prod *)0, s); } },
    { "update", "UpdateStmt",
      "UPDATE with SET list, FROM, WHERE and RETURNING variants",
      7, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<update_stmt>((prod *)0, s); } },
    { "update_returning", "UpdateStmt",
      "UPDATE ... RETURNING projection",
      3, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<update_returning>((prod *)0, s); } },
    { "delete", "DeleteStmt",
      "DELETE FROM ... WHERE",
      5, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<delete_stmt>((prod *)0, s, (table *)0); } },
    { "delete_returning", "DeleteStmt",
      "DELETE ... RETURNING projection",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<delete_returning>((prod *)0, s); } },
    { "delete_using", "DeleteStmt",
      "DELETE ... USING ... WHERE",
      3, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_delete_using_stmt((prod *)0, s, 0); } },
    { "merge", "MergeStmt",
      "MERGE INTO ... USING ... ON ... WHEN [NOT] MATCHED",
      3, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<merge_stmt>((prod *)0, s); } },
    { "truncate", "TruncateStmt",
      "TRUNCATE TABLE with identity/cascade options",
      2, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<truncate_stmt>((prod *)0, s, (table *)0); } },
    { "create_table", "CreateStmt",
      "CREATE [TEMP|UNLOGGED] TABLE with columns, defaults and constraints",
      4, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_table_stmt>((prod *)0, s); } },
    { "create_table_as", "CreateAsStmt",
      "CREATE TABLE AS SELECT [WITH NO DATA]",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_table_as_stmt>((prod *)0, s); } },
    { "create_view", "ViewStmt",
      "CREATE [OR REPLACE] VIEW ... AS SELECT",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_view_stmt>((prod *)0, s); } },
    { "create_index", "IndexStmt",
      "CREATE [UNIQUE] INDEX ... ON table (cols) [WHERE ...]",
      2, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_index_stmt>((prod *)0, s); } },
    { "create_sequence", "CreateSeqStmt",
      "CREATE SEQUENCE with options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_sequence_stmt>((prod *)0, s); } },
    { "create_schema", "CreateSchemaStmt",
      "CREATE SCHEMA",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_schema_stmt>((prod *)0, s); } },
    { "create_enum_type", "DefineStmt",
      "CREATE TYPE ... AS ENUM",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_enum_stmt>((prod *)0, s); } },
    { "alter_table", "AlterTableStmt",
      "ALTER TABLE ADD/DROP/RENAME COLUMN, ALTER TYPE, SET/DROP DEFAULT, constraints",
      3, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_table_stmt>((prod *)0, s); } },
    { "drop", "DropStmt",
      "DROP TABLE/VIEW/INDEX/SEQUENCE/SCHEMA/TYPE IF EXISTS",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<drop_stmt>((prod *)0, s); } },
    { "comment", "CommentStmt",
      "COMMENT ON TABLE/COLUMN",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<comment_stmt>((prod *)0, s); } },
    { "explain", "ExplainStmt",
      "EXPLAIN with option list and SELECT query",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<explain_stmt>((prod *)0, s); } },
    { "prepare", "PrepareStmt",
      "PREPARE name AS SELECT",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<prepare_stmt>((prod *)0, s); } },
    { "do", "DoStmt",
      "DO anonymous PL/pgSQL or PL/iSQL block",
      3, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<do_stmt>((prod *)0, s); } },
    { "create_function", "CreateFunctionStmt",
      "CREATE [OR REPLACE] FUNCTION ... LANGUAGE sql/plpgsql",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_function_stmt>((prod *)0, s); } },
    { "set_local", "VariableSetStmt",
      "SET LOCAL runtime parameter",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<set_local_stmt>((prod *)0, s); } },
    { "show", "VariableShowStmt",
      "SHOW configuration parameter",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<show_stmt>((prod *)0, s); } },
    { "lock_table", "LockStmt",
      "LOCK TABLE ... IN ... MODE",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<lock_stmt>((prod *)0, s); } },
    { "analyze", "AnalyzeStmt",
      "ANALYZE table",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<analyze_stmt>((prod *)0, s); } },
    { "grant", "GrantStmt",
      "GRANT SELECT ON TABLE ... TO PUBLIC (transactional, rolled back)",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<privilege_stmt>((prod *)0, s); } },
    { "revoke", "RevokeStmt",
      "REVOKE SELECT ON TABLE ... FROM PUBLIC (transactional, rolled back)",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<privilege_stmt>((prod *)0, s); } },
    { "listen", "ListenStmt",
      "LISTEN channel",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<listen_stmt>((prod *)0, s); } },
    { "unlisten", "UnlistenStmt",
      "UNLISTEN channel or *",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<unlisten_stmt>((prod *)0, s); } },
    { "notify", "NotifyStmt",
      "NOTIFY channel [, payload]",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<notify_stmt>((prod *)0, s); } },
    { "deallocate", "DeallocateStmt",
      "DEALLOCATE ALL",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<deallocate_stmt>((prod *)0, s); } },
    { "discard", "DiscardStmt",
      "DISCARD PLANS/SEQUENCES/TEMP",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<discard_stmt>((prod *)0, s); } },
    { "variable_reset", "VariableResetStmt",
      "RESET runtime parameter",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<variable_reset_stmt>((prod *)0, s); } },
    { "constraints_set", "ConstraintsSetStmt",
      "SET CONSTRAINTS ALL DEFERRED/IMMEDIATE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<constraints_set_stmt>((prod *)0, s); } },
    { "create_domain", "CreateDomainStmt",
      "CREATE DOMAIN with CHECK/NOT NULL",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_domain_stmt>((prod *)0, s); } },
    { "create_policy", "CreatePolicyStmt",
      "CREATE POLICY ... ON table FOR SELECT/INSERT/UPDATE/DELETE",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_policy_stmt>((prod *)0, s); } },
    { "create_matview", "CreateMatViewStmt",
      "CREATE MATERIALIZED VIEW ... AS SELECT [WITH NO DATA]",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_matview_stmt>((prod *)0, s); } },
    { "refresh_matview", "RefreshMatViewStmt",
      "CREATE MATERIALIZED VIEW then REFRESH MATERIALIZED VIEW",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<refresh_matview_stmt>((prod *)0, s); } },
    { "create_statistics", "CreateStatsStmt",
      "CREATE STATISTICS with ndistinct/dependencies on two columns",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_stats_stmt>((prod *)0, s); } },
    { "create_trigger", "CreateTrigStmt",
      "CREATE FUNCTION + CREATE TRIGGER BEFORE INSERT",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_trigger_stmt>((prod *)0, s); } },
    { "call", "CallStmt",
      "CREATE PROCEDURE ... CALL procedure()",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<call_stmt>((prod *)0, s); } },
    { "reindex", "ReindexStmt",
      "CREATE INDEX then REINDEX INDEX",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<reindex_stmt>((prod *)0, s); } },
    { "alter_sequence", "AlterSeqStmt",
      "CREATE SEQUENCE then ALTER SEQUENCE restart/increment/minmax",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_sequence_stmt>((prod *)0, s); } },
    { "transaction_savepoint", "TransactionStmt",
      "SAVEPOINT / ROLLBACK TO SAVEPOINT / RELEASE SAVEPOINT and SET TRANSACTION",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<transaction_stmt>((prod *)0, s); } },
    { "declare_cursor", "DeclareCursorStmt",
      "DECLARE [WITH HOLD] CURSOR FOR SELECT",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<declare_cursor_stmt>((prod *)0, s); } },
    { "fetch_cursor", "FetchStmt",
      "DECLARE CURSOR + FETCH NEXT/FIRST/ABSOLUTE/RELATIVE/PRIOR/FORWARD + CLOSE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<fetch_cursor_stmt>((prod *)0, s); } },
    { "close_portal", "ClosePortalStmt",
      "DECLARE CURSOR + CLOSE portal",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<close_portal_stmt>((prod *)0, s); } },
    { "execute_prepared", "ExecuteStmt",
      "PREPARE AS SELECT + EXECUTE prepared statement + DEALLOCATE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<execute_prepared_stmt>((prod *)0, s); } },
    { "rename", "RenameStmt",
      "CREATE TABLE then ALTER TABLE RENAME TO or RENAME COLUMN",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<rename_stmt>((prod *)0, s); } },
    { "alter_domain", "AlterDomainStmt",
      "CREATE DOMAIN then ALTER DOMAIN default/constraint/not null",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_domain_stmt>((prod *)0, s); } },
    { "alter_enum", "AlterEnumStmt",
      "CREATE TYPE AS ENUM then ALTER TYPE ADD VALUE or RENAME VALUE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_enum_stmt>((prod *)0, s); } },
    { "alter_composite_type", "AlterCompositeTypeStmt",
      "CREATE TYPE AS composite then ALTER TYPE ADD/ALTER ATTRIBUTE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_composite_type_stmt>((prod *)0, s); } },
    { "alter_function", "AlterFunctionStmt",
      "CREATE FUNCTION then ALTER FUNCTION STRICT/IMMUTABLE/COST",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_function_stmt>((prod *)0, s); } },
    { "drop_function", "RemoveFuncStmt",
      "CREATE FUNCTION then DROP FUNCTION",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<drop_function_stmt>((prod *)0, s); } },
    { "drop_aggregate", "RemoveAggrStmt",
      "CREATE transition function and AGGREGATE then DROP AGGREGATE/FUNCTION",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<drop_aggregate_stmt>((prod *)0, s); } },
    { "create_rule", "RuleStmt",
      "CREATE RULE ... ON INSERT DO INSTEAD NOTHING",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_rule_stmt>((prod *)0, s); } },
    { "alter_policy", "AlterPolicyStmt",
      "CREATE POLICY + ALTER POLICY + DROP POLICY",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_policy_stmt>((prod *)0, s); } },
    { "alter_statistics", "AlterStatsStmt",
      "CREATE STATISTICS + ALTER STATISTICS SET STATISTICS + DROP",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_statistics_stmt>((prod *)0, s); } },
    { "alter_owner", "AlterOwnerStmt",
      "CREATE TABLE + ALTER TABLE OWNER TO CURRENT_USER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_owner_stmt>((prod *)0, s); } },
    { "alter_object_schema", "AlterObjectSchemaStmt",
      "CREATE SCHEMA x2 + CREATE TABLE + ALTER TABLE SET SCHEMA",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_object_schema_stmt>((prod *)0, s); } },
    { "alter_default_privileges", "AlterDefaultPrivilegesStmt",
      "ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT/REVOKE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_default_privileges_stmt>((prod *)0, s); } },
    { "create_role", "CreateRoleStmt",
      "CREATE ROLE with randomized attributes (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_role");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create role "), gt::text(r),
          random_role_option_tail(0, 3, true),
        }));
      } },
    { "create_user", "CreateUserStmt",
      "CREATE USER with randomized attribute production (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_user");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create user "), gt::text(r),
          random_role_option_tail(0, 2, true),
        }));
      } },
    { "create_group", "CreateGroupStmt",
      "CREATE GROUP with randomized role attributes (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string g = gt::identifier("sqlsmith_grp");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create group "), gt::text(g),
          random_role_option_tail(0, 2, false),
        }));
      } },
    { "alter_role", "AlterRoleStmt",
      "CREATE ROLE + ALTER ROLE with randomized option sequence",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_role_alt");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create role "), gt::text(r),
          random_role_option_tail(0, 2, true),
          gt::text("; alter role "), gt::text(r),
          random_role_option_tail(1, 3, true),
        }));
      } },
    { "alter_role_set", "AlterRoleSetStmt",
      "CREATE ROLE + ALTER ROLE SET/RESET random configuration parameter",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_role_set");
        vector<gt::node_ptr> settings = {
          gt::seq({ gt::text("set statement_timeout to "),
                    gt::choice({ gt::text("0"), gt::text("100"),
                                          gt::text("1000"), gt::text("5000") }) }),
          gt::seq({ gt::text("set work_mem to "),
                    gt::choice({ gt::text("'1MB'"), gt::text("'4MB'"),
                                          gt::text("'16MB'") }) }),
          gt::seq({ gt::text("set search_path to "),
                    gt::choice({ gt::text("public"),
                                          gt::text("pg_catalog, public") }) }),
          gt::seq({ gt::text("set lock_timeout = "),
                    gt::choice({ gt::text("0"), gt::text("1000") }) }),
          gt::seq({ gt::text("reset statement_timeout") }),
          gt::seq({ gt::text("reset search_path") }),
        };
        return make_grammar_stmt(s, gt::seq({
          gt::text("create role "), gt::text(r),
          random_role_option_tail(0, 2, true),
          gt::text("; alter role "), gt::text(r), gt::text(" "),
          gt::choice(settings),
        }));
      } },
    { "alter_group", "AlterGroupStmt",
      "CREATE ROLE/GROUP + ALTER GROUP ADD/DROP USER with random membership",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r1 = gt::identifier("sqlsmith_member");
        string r2 = gt::identifier("sqlsmith_member2");
        string g = gt::identifier("sqlsmith_group");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create role "), gt::text(r1),
          random_role_option_tail(0, 2, true),
          gt::text("; create role "), gt::text(r2),
          random_role_option_tail(0, 1, true),
          gt::text("; create group "), gt::text(g),
          random_role_option_tail(0, 1, false),
          gt::text("; alter group "), gt::text(g),
          gt::choice({
            gt::seq({ gt::text(" add user "), gt::text(r1) }),
            gt::seq({ gt::text(" add user "), gt::text(r1), gt::text(", "),
                      gt::text(r2) }),
            gt::seq({ gt::text(" add user "), gt::text(r2) }),
          }),
          gt::optional(gt::seq({
            gt::text("; alter group "), gt::text(g),
            gt::choice({
              gt::seq({ gt::text(" drop user "), gt::text(r1) }),
              gt::seq({ gt::text(" add user "), gt::text(r2) }),
            }),
          }), 60),
        }));
      } },
    { "drop_role", "DropRoleStmt",
      "CREATE ROLE list + DROP ROLE list with random role count and options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        int count = gt::random_int(1, 3);
        vector<gt::node_ptr> creates;
        vector<gt::node_ptr> drops;
        for (int i = 0; i < count; ++i) {
          string r = gt::identifier("sqlsmith_role_drop" + to_string(i));
          if (i)
            creates.push_back(gt::text("; "));
          creates.push_back(gt::seq({
            gt::text("create role "), gt::text(r),
            random_role_option_tail(0, 2, true),
          }));
          drops.push_back(gt::text(r));
        }
        return make_grammar_stmt(s, gt::seq({
          gt::seq(std::move(creates)),
          gt::text("; drop role "),
          gt::optional(gt::text("if exists "), 35),
          comma_join(std::move(drops)),
        }));
      } },
    { "grant_role", "GrantRoleStmt",
      "CREATE ROLE list + GRANT random role list TO role [WITH ADMIN OPTION]",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        int count = gt::random_int(3, 4);
        vector<string> roles;
        vector<gt::node_ptr> creates;
        for (int i = 0; i < count; ++i) {
          roles.push_back(gt::identifier("sqlsmith_grant" + to_string(i)));
          if (i)
            creates.push_back(gt::text("; "));
          creates.push_back(gt::seq({
            gt::text("create role "), gt::text(roles.back()),
            random_role_option_tail(0, 1, true),
          }));
        }
        int grant_count = gt::random_int(1, count - 1);
        vector<gt::node_ptr> granted;
        for (int i = 0; i < grant_count; ++i)
          granted.push_back(gt::text(roles[i]));
        return make_grammar_stmt(s, gt::seq({
          gt::seq(std::move(creates)),
          gt::text("; grant "), comma_join(std::move(granted)),
          gt::text(" to "), gt::text(roles[count - 1]),
          gt::optional(gt::text(" with admin option"), 55),
        }));
      } },
    { "revoke_role", "RevokeRoleStmt",
      "CREATE ROLE list + GRANT role + REVOKE with randomized grant options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r1 = gt::identifier("sqlsmith_revoker");
        string r2 = gt::identifier("sqlsmith_revokee");
        string r3 = gt::identifier("sqlsmith_revoker2");
        bool admin = gt::probability(45);
        gt::node_ptr grant = gt::seq({
          gt::text("; grant "), gt::text(r1),
          gt::optional(gt::seq({ gt::text(", "), gt::text(r3) }), 50),
          gt::text(" to "), gt::text(r2),
          gt::optional(gt::text(" with admin option"), admin ? 100 : 55),
        });
        gt::node_ptr revoke = gt::seq({
          gt::text("; revoke "),
          gt::optional(gt::text("admin option for "), admin ? 100 : 0),
          gt::text(r1), gt::optional(gt::seq({ gt::text(", "),
                                              gt::text(r3) }), 40),
          gt::text(" from "), gt::text(r2),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 60),
        });
        return make_grammar_stmt(s, gt::seq({
          gt::text("create role "), gt::text(r1),
          random_role_option_tail(0, 1, true),
          gt::text("; create role "), gt::text(r2),
          random_role_option_tail(0, 1, true),
          gt::text("; create role "), gt::text(r3),
          random_role_option_tail(0, 1, true),
          grant, revoke,
        }));
      } },
    { "reassign_owned", "ReassignOwnedStmt",
      "CREATE ROLE + random tables owned by role + REASSIGN OWNED BY role TO role",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_owned_role");
        int tables = gt::random_int(1, 2);
        vector<gt::node_ptr> parts;
        parts.push_back(gt::text("create role "));
        parts.push_back(gt::text(r));
        parts.push_back(random_role_option_tail(0, 2, true));
        for (int i = 0; i < tables; ++i) {
          string t = gt::identifier("sqlsmith_owned_tbl" + to_string(i));
          parts.push_back(gt::text("; "));
          parts.push_back(random_table_definition("public." + t, 1, 4));
          parts.push_back(gt::text("; alter table public."));
          parts.push_back(gt::text(t));
          parts.push_back(gt::text(" owner to "));
          parts.push_back(gt::text(r));
        }
        parts.push_back(gt::text("; reassign owned by "));
        parts.push_back(gt::text(r));
        parts.push_back(gt::text(" to "));
        parts.push_back(gt::choice({ gt::text("current_user"),
                                     gt::text("session_user"),
                                     gt::text("current_role") }));
        return make_grammar_stmt(s, gt::seq(std::move(parts)));
      } },
    { "alter_collation", "AlterCollationStmt",
      "CREATE COLLATION + ALTER COLLATION REFRESH VERSION with random locale",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = gt::identifier("sqlsmith_coll");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create collation "),
          gt::optional(gt::text("if not exists "), 35),
          gt::text(c), gt::text(" (provider = "),
          gt::choice({ gt::text("libc"), gt::text("libc") }),
          gt::text(", locale = "),
          gt::choice({ gt::text("'C'"), gt::text("'POSIX'") }),
          gt::text("); alter collation "), gt::text(c),
          gt::text(" refresh version"),
        }));
      } },
    { "create_cast", "CreateCastStmt",
      "CREATE DOMAIN pair + CREATE CAST with INOUT and random cast context",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string d1 = gt::identifier("sqlsmith_cast_src");
        string d2 = gt::identifier("sqlsmith_cast_dst");
        random_type_desc t1 = pick_simple_type();
        random_type_desc t2 = pick_simple_type();
        gt::node_ptr context = gt::choice({
          gt::text(""), gt::text(" as assignment"), gt::text(" as implicit"),
        });
        return make_grammar_stmt(s, gt::seq({
          gt::text("create domain "), gt::text(d1), gt::text(" as "),
          gt::text(t1.sql), gt::text("; create domain "), gt::text(d2),
          gt::text(" as "), gt::text(t2.sql),
          gt::text("; create cast ("), gt::text(d1), gt::text(" as "),
          gt::text(d2), gt::text(") with inout"), context,
        }));
      } },
    { "drop_cast", "DropCastStmt",
      "CREATE DOMAIN pair + CREATE CAST + DROP CAST with random options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string d1 = gt::identifier("sqlsmith_dropcast_src");
        string d2 = gt::identifier("sqlsmith_dropcast_dst");
        random_type_desc t1 = pick_simple_type();
        random_type_desc t2 = pick_simple_type();
        return make_grammar_stmt(s, gt::seq({
          gt::text("create domain "), gt::text(d1), gt::text(" as "),
          gt::text(t1.sql), gt::text("; create domain "), gt::text(d2),
          gt::text(" as "), gt::text(t2.sql),
          gt::text("; create cast ("), gt::text(d1), gt::text(" as "),
          gt::text(d2), gt::text(") with inout"),
          gt::choice({ gt::text(""), gt::text(" as assignment"),
                       gt::text(" as implicit") }),
          gt::text("; drop cast "),
          gt::optional(gt::text("if exists "), 35),
          gt::text("("), gt::text(d1), gt::text(" as "), gt::text(d2),
          gt::text(")"),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 55),
        }));
      } },
    { "create_opfamily", "CreateOpFamilyStmt",
      "CREATE OPERATOR FAMILY using randomized access method",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_opfam");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create operator family "), gt::text(f),
          gt::text(" using "),
          gt::choice({ gt::text("btree"), gt::text("hash"),
                       gt::text("gist"), gt::text("gin"),
                       gt::text("spgist"), gt::text("brin") }),
        }));
      } },
    { "alter_opfamily", "AlterOpFamilyStmt",
      "CREATE OPERATOR FAMILY + ALTER ... ADD/DROP random operator items",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_opfam_alt");
        struct op_item { const char *strategy; const char *op; };
        static const vector<op_item> items = {
          { "1", "<" }, { "2", "<=" }, { "3", "=" }, { "4", ">=" }, { "5", ">" },
        };
        auto chosen = items[gt::random_int(0, (int)items.size() - 1)];
        auto other = items[gt::random_int(0, (int)items.size() - 1)];
        while (string(other.strategy) == chosen.strategy)
          other = items[gt::random_int(0, (int)items.size() - 1)];
        string add1 = string("add operator ") + chosen.strategy + " " +
                      chosen.op + " (text, text)";
        string add2 = string("operator ") + other.strategy + " " +
                      other.op + " (text, text)";
        string drop1 = string("drop operator ") + chosen.strategy +
                       " (text, text)";
        gt::node_ptr second_add = gt::seq({
          gt::text(", "), gt::text(add2),
        });
        return make_grammar_stmt(s, gt::seq({
          gt::text("create operator family "), gt::text(f),
          gt::text(" using btree; alter operator family "), gt::text(f),
          gt::text(" using btree "), gt::text(add1),
          gt::optional(second_add, 45),
          gt::optional(gt::seq({
            gt::text("; alter operator family "), gt::text(f),
            gt::text(" using btree "), gt::text(drop1),
          }), 55),
        }));
      } },
    { "drop_opfamily", "DropOpFamilyStmt",
      "CREATE OPERATOR FAMILY using random method + DROP OPERATOR FAMILY",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_opfam_drop");
        // Pick the method once at tree construction so create/drop agree.
        static const char *methods[] = {
          "btree", "hash", "gist", "gin", "spgist", "brin" };
        string method = methods[gt::random_int(0, 5)];
        return make_grammar_stmt(s, gt::seq({
          gt::text("create operator family "), gt::text(f),
          gt::text(" using "), gt::text(method),
          gt::text("; drop operator family "), gt::text(f),
          gt::text(" using "), gt::text(method),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 45),
        }));
      } },
    { "create_opclass", "CreateOpClassStmt",
      "CREATE OPERATOR CLASS with random extra operator strategy items",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = gt::identifier("sqlsmith_opcls");
        vector<gt::node_ptr> optional_items;
        static const char *extras[] = {
          "operator 2 <= (text, text)", "operator 3 = (text, text)",
          "operator 4 >= (text, text)", "operator 5 > (text, text)",
        };
        for (int i = 0; i < 4; ++i) {
          if (gt::probability(35))
            optional_items.push_back(gt::seq({
              gt::text(", "), gt::text(extras[i]),
            }));
        }
        vector<gt::node_ptr> parts = {
          gt::text("create operator class "), gt::text(c),
          gt::text(" for type text using btree as operator 1 < (text, text), "
                   "function 1 bttextcmp(text, text)"),
        };
        if (!optional_items.empty())
          parts.push_back(gt::seq(std::move(optional_items)));
        return make_grammar_stmt(s, gt::seq(std::move(parts)));
      } },
    { "drop_opclass", "DropOpClassStmt",
      "CREATE OPERATOR CLASS + DROP OPERATOR CLASS with random operators/options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = gt::identifier("sqlsmith_opcls_drop");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create operator class "), gt::text(c),
          gt::text(" for type text using btree as operator 1 < (text, text), "),
          gt::optional(gt::text("operator 2 <= (text, text), "), 50),
          gt::text("function 1 bttextcmp(text, text)"),
          gt::text("; drop operator class "),
          gt::optional(gt::text("if exists "), 35),
          gt::text(c), gt::text(" using btree"),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 50),
        }));
      } },
    { "alter_operator", "AlterOperatorStmt",
      "CREATE FUNCTION + random operator + ALTER OPERATOR SET selectivity",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_opfn_alt");
        static const char *symbols[] = { "#?#", "@?@", "%?%", "~?~", "!?!", "^?^" };
        string sym = symbols[gt::random_int(0, 5)];
        static const char *ops[] = { "<", "<=", ">", ">=", "=" };
        string op = ops[gt::random_int(0, 4)];
        gt::node_ptr actions = gt::choice({
          gt::text("set (restrict = eqsel)"),
          gt::text("set (join = eqjoinsel)"),
          gt::text("set (restrict = eqsel, join = eqjoinsel)"),
        });
        static const char *argtypes[] = { "integer", "bigint" };
        string arg_type = argtypes[gt::random_int(0, 1)];
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("(a "), gt::text(arg_type), gt::text(", b "),
          gt::text(arg_type), gt::text(") returns boolean language sql immutable as $$ select $1 "),
          gt::text(op), gt::text(" $2 $$; create operator "), gt::text(sym),
          gt::text(" (leftarg = "), gt::text(arg_type),
          gt::text(", rightarg = "), gt::text(arg_type),
          gt::text(", function = "), gt::text(fn),
          gt::text("); alter operator "), gt::text(sym), gt::text(" ("),
          gt::text(arg_type), gt::text(", "), gt::text(arg_type),
          gt::text(") "), actions,
        }));
      } },
    { "remove_oper", "RemoveOperStmt",
      "CREATE FUNCTION + random operator + DROP OPERATOR with random options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_opfn_drop");
        static const char *symbols[] = { "#?#", "@?@", "%?%", "~?~", "!?!", "^?^" };
        string sym = symbols[gt::random_int(0, 5)];
        static const char *ops[] = { "<", "<=", ">", ">=", "=" };
        string op = ops[gt::random_int(0, 4)];
        static const char *argtypes[] = { "integer", "bigint" };
        string arg_type = argtypes[gt::random_int(0, 1)];
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("(a "), gt::text(arg_type), gt::text(", b "),
          gt::text(arg_type), gt::text(") returns boolean language sql immutable as $$ select $1 "),
          gt::text(op), gt::text(" $2 $$; create operator "), gt::text(sym),
          gt::text(" (leftarg = "), gt::text(arg_type),
          gt::text(", rightarg = "), gt::text(arg_type),
          gt::text(", function = "), gt::text(fn),
          gt::text("); drop operator "),
          gt::optional(gt::text("if exists "), 35),
          gt::text(sym), gt::text(" ("), gt::text(arg_type),
          gt::text(", "), gt::text(arg_type), gt::text(")"),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 50),
        }));
      } },
    { "create_plang", "CreatePLangStmt",
      "CREATE LANGUAGE with randomized TRUSTED/PROCEDURAL/INLINE/VALIDATOR options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string l = gt::identifier("sqlsmith_lang");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create "),
          gt::optional(gt::text("or replace "), 35),
          gt::optional(gt::text("trusted "), 50),
          gt::optional(gt::text("procedural "), 50),
          gt::text("language "), gt::text(l),
          gt::text(" handler plpgsql_call_handler"),
          gt::optional(gt::text(" inline plpgsql_inline_handler"), 55),
          gt::optional(gt::text(" validator plpgsql_validator"), 55),
        }));
      } },
    { "create_event_trig", "CreateEventTrigStmt",
      "CREATE FUNCTION + CREATE EVENT TRIGGER with random event/WHEN filter",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_evfn");
        string trg = gt::identifier("sqlsmith_evtrg");
        auto trigger = [&](const string &event, gt::node_ptr when) -> gt::node_ptr {
          vector<gt::node_ptr> parts = {
            gt::text("create function "), gt::text(fn),
            gt::text("() returns event_trigger language plpgsql as $$ begin "),
            gt::choice({ gt::text("return;"), gt::text("null; return;") }),
            gt::text(" end $$; create event trigger "), gt::text(trg),
            gt::text(" on "), gt::text(event),
          };
          if (when)
            parts.push_back(when);
          parts.push_back(gt::text(" execute function "));
          parts.push_back(gt::text(fn));
          parts.push_back(gt::text("()"));
          return gt::seq(std::move(parts));
        };
        auto tags_when = [&]() -> gt::node_ptr {
          static const char *all_tags[] = {
            "'CREATE TABLE'", "'ALTER TABLE'", "'CREATE INDEX'", "'CREATE SEQUENCE'",
          };
          int ntags = gt::random_int(1, 2);
          vector<gt::node_ptr> tags;
          for (int i = 0; i < ntags; ++i)
            tags.push_back(gt::text(all_tags[gt::random_int(0, 3)]));
          return gt::seq({
            gt::text(" when tag in ("), comma_join(std::move(tags)),
            gt::text(")"),
          });
        };
        return make_grammar_stmt(s, gt::choice({
          trigger("ddl_command_start",
                  gt::optional(tags_when(), 60)),
          trigger("ddl_command_end",
                  gt::optional(tags_when(), 60)),
          trigger("sql_drop", nullptr),
        }));
      } },
    { "alter_event_trig", "AlterEventTrigStmt",
      "CREATE EVENT TRIGGER + ALTER EVENT TRIGGER enable/disable/rename",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_evfn_alt");
        string trg = gt::identifier("sqlsmith_evtrg_alt");
        string trg2 = gt::identifier("sqlsmith_evtrg_ren");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("() returns event_trigger language plpgsql as $$ begin return; end $$; "
                   "create event trigger "), gt::text(trg),
          gt::text(" on "),
          gt::choice({ gt::text("ddl_command_start"),
                       gt::text("ddl_command_end"),
                       gt::text("sql_drop") }),
          gt::text(" execute function "), gt::text(fn),
          gt::text("(); alter event trigger "), gt::text(trg),
          gt::choice({
            gt::text(" disable"),
            gt::text(" enable"),
            gt::text(" enable always"),
            gt::text(" enable replica"),
            gt::seq({ gt::text(" rename to "), gt::text(trg2) }),
          }),
        }));
      } },
    { "create_publication", "CreatePublicationStmt",
      "CREATE PUBLICATION with random target (ALL TABLES/TABLE columns) and options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string p = gt::identifier("sqlsmith_pub");
        auto publish_opt = []() -> gt::node_ptr {
          if (gt::probability(35))
            return gt::text("");
          vector<gt::node_ptr> subsets = {
            gt::text("'insert'"), gt::text("'update'"),
            gt::text("'delete'"), gt::text("'truncate'"),
            gt::text("'insert, update'"),
            gt::text("'insert, delete'"),
            gt::text("'insert, update, delete'"),
            gt::text("'insert, update, delete, truncate'"),
          };
          return gt::seq({
            gt::text(" with (publish = "), gt::choice(subsets), gt::text(")"),
          });
        };
        string t = gt::identifier("sqlsmith_pub_tbl");
        vector<string> cols;
        gt::node_ptr table_def = random_table_definition("public." + t, 1, 3, &cols);
        gt::node_ptr with_table = gt::seq({
          table_def,
          gt::text("; create publication "), gt::text(p),
          gt::text(" for table public."), gt::text(t),
          gt::optional(gt::seq({
            gt::text(" ("), gt::text(cols.front()), gt::text(")"),
          }), 50),
          publish_opt(),
        });
        return make_grammar_stmt(s, gt::choice({
          gt::seq({ gt::text("create publication "), gt::text(p), publish_opt() }),
          gt::seq({ gt::text("create publication "), gt::text(p),
                    gt::text(" for all tables"), publish_opt() }),
          with_table,
        }));
      } },
    { "alter_publication", "AlterPublicationStmt",
      "CREATE PUBLICATION + ALTER PUBLICATION SET/ADD/DROP/RENAME random action",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string p = gt::identifier("sqlsmith_pub_alt");
        string p2 = gt::identifier("sqlsmith_pub_ren");
        string t = gt::identifier("sqlsmith_pub_alt_tbl");
        string t2 = gt::identifier("sqlsmith_pub_alt_tbl2");
        gt::node_ptr create_p = gt::seq({
          gt::text("create publication "), gt::text(p),
          gt::optional(gt::seq({
            gt::text(" with (publish = "),
            gt::choice({ gt::text("'insert'"),
                                  gt::text("'update'"),
                                  gt::text("'delete'"),
                                  gt::text("'insert, update'") }),
            gt::text(")"),
          }), 45),
        });
        gt::node_ptr set_publish = gt::seq({
          gt::text("; alter publication "), gt::text(p),
          gt::text(" set (publish = "),
          gt::choice({ gt::text("'insert'"), gt::text("'update'"),
                                gt::text("'delete'"),
                                gt::text("'insert, update'"),
                                gt::text("'truncate'") }),
          gt::text(")"),
        });
        gt::node_ptr rename_pub = gt::seq({
          gt::text("; alter publication "), gt::text(p),
          gt::text(" rename to "), gt::text(p2),
        });
        gt::node_ptr add_table = gt::seq({
          random_table_definition("public." + t, 1, 3),
          gt::text("; create publication "), gt::text(p),
          gt::text("; alter publication "), gt::text(p),
          gt::text(" add table public."), gt::text(t),
        });
        gt::node_ptr drop_table = gt::seq({
          random_table_definition("public." + t2, 1, 3),
          gt::text("; create publication "), gt::text(p),
          gt::text(" for table public."), gt::text(t2),
          gt::text("; alter publication "), gt::text(p),
          gt::text(" drop table public."), gt::text(t2),
        });
        return make_grammar_stmt(s, gt::choice({
          gt::seq({ create_p, set_publish }),
          gt::seq({ create_p, rename_pub }),
          add_table,
          drop_table,
        }));
      } },
    { "create_am", "CreateAmStmt",
      "CREATE ACCESS METHOD TYPE INDEX/TABLE with matching built-in handler",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string am = gt::identifier("sqlsmith_am");
        return make_grammar_stmt(s, gt::choice({
          gt::seq({
            gt::text("create access method "), gt::text(am),
            gt::text(" type index handler bthandler"),
          }),
          gt::seq({
            gt::text("create access method "), gt::text(am),
            gt::text(" type table handler heap_tableam_handler"),
          }),
        }));
      } },
    { "alter_object_depends", "AlterObjectDependsStmt",
      "CREATE FUNCTION + ALTER FUNCTION [NO] DEPENDS ON EXTENSION plpgsql",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_depfn");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("() returns integer language sql as $$ select "),
          gt::text(gt::int_literal(-100, 100)),
          gt::text(" $$; alter function "), gt::text(fn),
          gt::text("() "),
          gt::optional(gt::text("no "), 45),
          gt::text("depends on extension plpgsql"),
        }));
      } },
    { "alter_tsdictionary", "AlterTSDictionaryStmt",
      "CREATE TEXT SEARCH DICTIONARY + ALTER dictionary option with random language",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string d = gt::identifier("sqlsmith_tsdict");
        static const char *langs[] = {
          "english", "french", "german", "spanish", "russian",
        };
        string lang1 = langs[gt::random_int(0, 4)];
        string lang2 = langs[gt::random_int(0, 4)];
        return make_grammar_stmt(s, gt::seq({
          gt::text("create text search dictionary "), gt::text(d),
          gt::text(" (template = snowball, language = "), gt::text(lang1),
          gt::text(", stopwords = "), gt::text(lang1),
          gt::text("); alter text search dictionary "), gt::text(d),
          gt::text(" ("),
          gt::choice({
            gt::seq({ gt::text("language = "), gt::text(lang2) }),
            gt::seq({ gt::text("stopwords = "), gt::text(lang2) }),
            gt::seq({ gt::text("language = "), gt::text(lang2),
                      gt::text(", stopwords = "), gt::text(lang1) }),
          }),
          gt::text(")"),
        }));
      } },
    { "alter_tsconfiguration", "AlterTSConfigurationStmt",
      "CREATE TEXT SEARCH CONFIGURATION + ALTER MAPPING random token list",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = gt::identifier("sqlsmith_tscfg");
        static const char *tokens[] = {
          "asciiword", "word", "numword", "email", "url", "host",
          "uint", "int", "float", "hword", "asciihword",
        };
        int ntokens = gt::random_int(1, 2);
        vector<gt::node_ptr> token_nodes;
        for (int i = 0; i < ntokens; ++i)
          token_nodes.push_back(gt::text(tokens[gt::random_int(0, 10)]));
        int ndicts = gt::random_int(1, 2);
        vector<gt::node_ptr> dicts;
        for (int i = 0; i < ndicts; ++i)
          dicts.push_back(gt::choice({ gt::text("simple"),
                                       gt::text("english_stem") }));
        return make_grammar_stmt(s, gt::seq({
          gt::text("create text search configuration "), gt::text(c),
          gt::text(" (copy = pg_catalog.english); alter text search configuration "),
          gt::text(c), gt::text(" alter mapping for "),
          comma_join(std::move(token_nodes)), gt::text(" with "),
          comma_join(std::move(dicts)),
        }));
      } },
    { "create_conversion", "CreateConversionStmt",
      "CREATE CONVERSION with random built-in encoding conversion pair",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = gt::identifier("sqlsmith_conv");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create conversion "), gt::text(c),
          gt::text(random_conversion_pair_clause()),
        }));
      } },
    { "checkpoint", "CheckPointStmt",
      "CHECKPOINT on the disposable test cluster (single-production grammar rule)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::text("checkpoint"));
      } },
    { "load_library", "LoadStmt",
      "LOAD plpgsql shared library with randomized library reference",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::seq({
          gt::text("load "),
          gt::choice({ gt::text("'plpgsql'"),
                       gt::text("'$libdir/plpgsql'") }),
        }));
      } },
    { "create_extension", "CreateExtensionStmt",
      "CREATE EXTENSION IF NOT EXISTS plpgsql with randomized optional clauses",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        gt::node_ptr schema = gt::optional(gt::seq({
          gt::text("schema public"),
        }), 55);
        gt::node_ptr with_kw = gt::optional(gt::text("with "), 50);
        gt::node_ptr version = gt::optional(gt::seq({
          gt::text(" version '1.0'"),
        }), 35);
        gt::node_ptr cascade = gt::optional(gt::text(" cascade"), 45);
        return make_grammar_stmt(s, gt::seq({
          gt::text("create extension if not exists plpgsql "),
          gt::choice({
            gt::seq({ with_kw, schema, version, cascade }),
            gt::seq({ schema, version, cascade }),
            gt::seq({ version, cascade }),
            gt::seq({ cascade }),
          }),
        }));
      } },
    { "alter_extension", "AlterExtensionStmt",
      "CREATE EXTENSION + ALTER EXTENSION UPDATE/ADD/DROP randomized action",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string t = gt::identifier("sqlsmith_ext_tbl");
        string fn = gt::identifier("sqlsmith_ext_fn");
        gt::node_ptr update = gt::seq({
          gt::text("create extension if not exists plpgsql; "
                   "alter extension plpgsql update"),
          gt::optional(gt::seq({ gt::text(" to '1.0'") }), 50),
        });
        gt::node_ptr add_drop_table = gt::seq({
          random_table_definition("public." + t, 1, 3),
          gt::text("; alter extension plpgsql add table public."), gt::text(t),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop table public."),
            gt::text(t),
          }), 60),
        });
        gt::node_ptr add_drop_function = gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("(a integer) returns integer language sql as $$ select a + "),
          gt::text(gt::int_literal(0, 99)), gt::text(" $$"),
          gt::text("; alter extension plpgsql add function public."),
          gt::text(fn), gt::text("(integer)"),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop function public."),
            gt::text(fn), gt::text("(integer)"),
          }), 55),
        });
        return make_grammar_stmt(s, gt::choice({
          update, add_drop_table, add_drop_function,
        }));
      } },
    { "alter_extension_contents", "AlterExtensionContentsStmt",
      "CREATE EXTENSION + ALTER EXTENSION ADD/DROP random object",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string t = gt::identifier("sqlsmith_ext_tbl");
        string fn = gt::identifier("sqlsmith_ext_fn");
        string seq = gt::identifier("sqlsmith_ext_seq");
        gt::node_ptr table_obj = gt::seq({
          random_table_definition("public." + t, 1, 3),
          gt::text("; alter extension plpgsql add table public."), gt::text(t),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop table public."),
            gt::text(t),
          }), 55),
        });
        gt::node_ptr func_obj = gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("(a integer) returns integer language sql as $$ select a $$"),
          gt::text("; alter extension plpgsql add function public."),
          gt::text(fn), gt::text("(integer)"),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop function public."),
            gt::text(fn), gt::text("(integer)"),
          }), 55),
        });
        gt::node_ptr seq_obj = gt::seq({
          gt::text("create sequence public."), gt::text(seq),
          gt::text("; alter extension plpgsql add sequence public."),
          gt::text(seq),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop sequence public."),
            gt::text(seq),
          }), 55),
        });
        return make_grammar_stmt(s, gt::seq({
          gt::text("create extension if not exists plpgsql; "),
          gt::choice({ table_obj, func_obj, seq_obj }),
        }));
      } },
    { "create_fdw", "CreateFdwStmt",
      "CREATE FOREIGN DATA WRAPPER with random handler/validator/options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_fdw");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::optional(gt::text(" no handler"), 55),
          gt::optional(gt::text(" no validator"), 55),
          gt::optional(gt::seq({
            gt::text(" options ("),
            random_fdw_options(1, 3, "opt"), gt::text(")"),
          }), 65),
        }));
      } },
    { "alter_fdw", "AlterFdwStmt",
      "CREATE FOREIGN DATA WRAPPER + ALTER ... random OPTIONS/NO HANDLER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_fdw_alt");
        string o0 = gt::identifier("x0", 35);
        string o1 = gt::identifier("x1", 35);
        string o2 = gt::identifier("x2", 35);
        gt::node_ptr alter_options = gt::seq({
          gt::text("; alter foreign data wrapper "), gt::text(f),
          gt::text(" options ("),
          gt::choice({
            gt::seq({ gt::text("add "), gt::text(o2), gt::text(" "),
                      gt::text(random_sql_string()) }),
            gt::seq({ gt::text("set "), gt::text(o0), gt::text(" "),
                      gt::text(random_sql_string()) }),
            gt::seq({ gt::text("drop "), gt::text(o1) }),
            gt::seq({ gt::text("add "), gt::text(o2), gt::text(" "),
                      gt::text(random_sql_string()), gt::text(", set "),
                      gt::text(o0), gt::text(" "),
                      gt::text(random_sql_string()), gt::text(", drop "),
                      gt::text(o1) }),
          }),
          gt::text(")"),
        });
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text(" options ("),
          gt::text(o0), gt::text(" "), gt::text(random_sql_string()),
          gt::text(", "), gt::text(o1), gt::text(" "),
          gt::text(random_sql_string()), gt::text(")"),
          gt::choice({
            alter_options,
            gt::seq({ gt::text("; alter foreign data wrapper "), gt::text(f),
                      gt::choice({ gt::text(" no handler"),
                                   gt::text(" no validator") }) }),
            gt::seq({ alter_options,
                      gt::text("; alter foreign data wrapper "), gt::text(f),
                      gt::choice({ gt::text(" no handler"),
                                   gt::text(" no validator") }) }),
          }),
        }));
      } },
    { "create_foreign_server", "CreateForeignServerStmt",
      "CREATE FDW + CREATE SERVER with random TYPE/VERSION/OPTIONS",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_srv_fdw");
        string srv = gt::identifier("sqlsmith_srv");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::optional(gt::text(" no validator"), 50),
          gt::text("; create server "), gt::text(srv),
          gt::optional(gt::seq({
            gt::text(" type "), gt::text(random_sql_string()),
          }), 55),
          gt::optional(gt::seq({
            gt::text(" version "), gt::text(random_sql_string()),
          }), 55),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::optional(gt::seq({
            gt::text(" options ("), random_fdw_options(1, 3, "sopt"),
            gt::text(")"),
          }), 65),
        }));
      } },
    { "alter_foreign_server", "AlterForeignServerStmt",
      "CREATE SERVER + ALTER SERVER with random VERSION/OPTIONS changes",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_asrv_fdw");
        string srv = gt::identifier("sqlsmith_asrv");
        string o0 = gt::identifier("a0", 35);
        string o1 = gt::identifier("a1", 35);
        string o2 = gt::identifier("a2", 35);
        gt::node_ptr opts = gt::seq({
          gt::text("; alter server "), gt::text(srv),
          gt::text(" options ("),
          gt::choice({
            gt::seq({ gt::text("add "), gt::text(o2), gt::text(" "),
                      gt::text(random_sql_string()) }),
            gt::seq({ gt::text("set "), gt::text(o0), gt::text(" "),
                      gt::text(random_sql_string()) }),
            gt::seq({ gt::text("drop "), gt::text(o1) }),
            gt::seq({ gt::text("add "), gt::text(o2), gt::text(" "),
                      gt::text(random_sql_string()), gt::text(", set "),
                      gt::text(o0), gt::text(" "),
                      gt::text(random_sql_string()), gt::text(", drop "),
                      gt::text(o1) }),
          }),
          gt::text(")"),
        });
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text(" options ("), gt::text(o0), gt::text(" "),
          gt::text(random_sql_string()), gt::text(", "), gt::text(o1),
          gt::text(" "), gt::text(random_sql_string()), gt::text(")"),
          gt::choice({
            opts,
            gt::seq({ gt::text("; alter server "), gt::text(srv),
                      gt::text(" version "), gt::text(random_sql_string()) }),
            gt::seq({
              gt::text("; alter server "), gt::text(srv),
              gt::text(" version "), gt::text(random_sql_string()), opts,
            }),
          }),
        }));
      } },
    { "create_foreign_table", "CreateForeignTableStmt",
      "CREATE FDW + SERVER + FOREIGN TABLE with random columns/options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_ft_fdw");
        string srv = gt::identifier("sqlsmith_ft_srv");
        string t = gt::identifier("sqlsmith_ft");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text("; create foreign table "),
          gt::optional(gt::text("if not exists "), 35),
          gt::text("public."), gt::text(t), gt::text(" ("),
          comma_join(random_foreign_table_columns(1, 4)),
          gt::text(") server "), gt::text(srv),
          gt::optional(gt::seq({
            gt::text(" options ("), random_fdw_options(1, 2, "topt"),
            gt::text(")"),
          }), 60),
        }));
      } },
    { "create_user_mapping", "CreateUserMappingStmt",
      "CREATE FDW + SERVER + USER MAPPING with random user/options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_um_fdw");
        string srv = gt::identifier("sqlsmith_um_srv");
        string role = gt::identifier("sqlsmith_um_role");
        bool named_role = gt::probability(45);
        string who = named_role ? role : random_user_mapping_target();
        gt::node_ptr prefix = named_role
          ? gt::seq({ gt::text("create role "), gt::text(role),
                      gt::text("; ") })
          : gt::seq({});
        return make_grammar_stmt(s, gt::seq({
          prefix,
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text("; create user mapping "),
          gt::optional(gt::text("if not exists "), 35),
          gt::text("for "), gt::text(who), gt::text(" server "), gt::text(srv),
          gt::optional(gt::seq({
            gt::text(" options ("), random_fdw_options(1, 3, "mopt"),
            gt::text(")"),
          }), 70),
        }));
      } },
    { "alter_user_mapping", "AlterUserMappingStmt",
      "CREATE USER MAPPING + ALTER ... random OPTIONS list",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_aum_fdw");
        string srv = gt::identifier("sqlsmith_aum_srv");
        string o0 = gt::identifier("u0", 35);
        string o1 = gt::identifier("u1", 35);
        string o2 = gt::identifier("u2", 35);
        string who = random_user_mapping_target();
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text("; create user mapping for "), gt::text(who),
          gt::text(" server "), gt::text(srv),
          gt::text(" options ("), gt::text(o0), gt::text(" "),
          gt::text(random_sql_string()), gt::text(", "), gt::text(o1),
          gt::text(" "), gt::text(random_sql_string()), gt::text(")"),
          gt::text("; alter user mapping for "), gt::text(who),
          gt::text(" server "), gt::text(srv), gt::text(" options ("),
          gt::choice({
            gt::seq({ gt::text("add "), gt::text(o2), gt::text(" "),
                      gt::text(random_sql_string()) }),
            gt::seq({ gt::text("set "), gt::text(o0), gt::text(" "),
                      gt::text(random_sql_string()) }),
            gt::seq({ gt::text("drop "), gt::text(o1) }),
            gt::seq({ gt::text("add "), gt::text(o2), gt::text(" "),
                      gt::text(random_sql_string()), gt::text(", set "),
                      gt::text(o0), gt::text(" "),
                      gt::text(random_sql_string()), gt::text(", drop "),
                      gt::text(o1) }),
          }),
          gt::text(")"),
        }));
      } },
    { "drop_user_mapping", "DropUserMappingStmt",
      "CREATE USER MAPPING + DROP USER MAPPING with random target/options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = gt::identifier("sqlsmith_dum_fdw");
        string srv = gt::identifier("sqlsmith_dum_srv");
        string who = random_user_mapping_target();
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text("; create user mapping for "), gt::text(who),
          gt::text(" server "), gt::text(srv),
          gt::text("; drop user mapping "),
          gt::optional(gt::text("if exists "), 45),
          gt::text("for "), gt::text(who), gt::text(" server "), gt::text(srv),
        }));
      } },
    { "drop_owned", "DropOwnedStmt",
      "CREATE ROLE + owned tables + DROP OWNED BY role [CASCADE|RESTRICT]",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_drop_owned_role");
        int tables = gt::random_int(1, 2);
        vector<gt::node_ptr> parts;
        parts.push_back(gt::text("create role "));
        parts.push_back(gt::text(r));
        parts.push_back(random_role_option_tail(0, 2, true));
        for (int i = 0; i < tables; ++i) {
          string t = gt::identifier("sqlsmith_drop_owned_tbl" + to_string(i));
          parts.push_back(gt::text("; "));
          parts.push_back(random_table_definition("public." + t, 1, 4));
          parts.push_back(gt::text("; alter table public."));
          parts.push_back(gt::text(t));
          parts.push_back(gt::text(" owner to "));
          parts.push_back(gt::text(r));
        }
        parts.push_back(gt::text("; drop owned by "));
        parts.push_back(gt::text(r));
        parts.push_back(gt::optional(gt::choice({
          gt::text(" cascade"), gt::text(" restrict"),
        }), 65));
        return make_grammar_stmt(s, gt::seq(std::move(parts)));
      } },
    { "alter_database", "AlterDatabaseStmt",
      "ALTER DATABASE template0/template1 with random connection limit clauses",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::seq({
          gt::text("alter database "),
          gt::choice({ gt::text("template1"), gt::text("template0") }),
          gt::optional(gt::text(" with"), 50),
          gt::text(" connection limit "),
          gt::choice({ gt::text("0"), gt::text("1"), gt::text("5"),
                                gt::text("10"), gt::text("25") }),
          gt::optional(gt::text(" allow_connections true"), 45),
        }));
      } },
    { "alter_database_set", "AlterDatabaseSetStmt",
      "ALTER DATABASE SET/RESET random configuration parameter/value",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        static const char *dbs[] = { "template1", "template0" };
        string target = dbs[gt::random_int(0, 1)];
        vector<gt::node_ptr> actions = {
          gt::seq({ gt::text("set search_path to "),
                    gt::choice({ gt::text("public"),
                                          gt::text("pg_catalog, public") }) }),
          gt::seq({ gt::text("set statement_timeout = "),
                    gt::choice({ gt::text("0"), gt::text("1000"),
                                          gt::text("'5s'") }) }),
          gt::seq({ gt::text("set work_mem to "),
                    gt::choice({ gt::text("'2MB'"),
                                          gt::text("'8MB'") }) }),
          gt::seq({ gt::text("set lock_timeout = "),
                    gt::choice({ gt::text("0"),
                                          gt::text("1000") }) }),
          gt::seq({ gt::text("reset search_path") }),
          gt::seq({ gt::text("reset all") }),
        };
        return make_grammar_stmt(s, gt::seq({
          gt::text("alter database "), gt::text(target), gt::text(" "),
          gt::choice(actions),
        }));
      } },
    { "alter_tablespace", "AlterTblSpcStmt",
      "ALTER TABLESPACE pg_default SET/RESET random reloptions",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        vector<gt::node_ptr> set_items = {
          gt::seq({ gt::text("random_page_cost = "),
                    gt::choice({ gt::text("0.5"),
                                          gt::text("1.5"),
                                          gt::text("4.0") }) }),
          gt::seq({ gt::text("seq_page_cost = "),
                    gt::choice({ gt::text("1.0"),
                                          gt::text("2.0") }) }),
          gt::seq({ gt::text("effective_io_concurrency = "),
                    gt::choice({ gt::text("0"),
                                          gt::text("4"),
                                          gt::text("16") }) }),
        };
        for (size_t i = set_items.size(); i > 1; --i) {
          size_t j = (size_t)gt::random_int(0, (int)i - 1);
          swap(set_items[i - 1], set_items[j]);
        }
        int n = gt::random_int(1, (int)set_items.size());
        vector<gt::node_ptr> chosen(set_items.begin(), set_items.begin() + n);
        return make_grammar_stmt(s, gt::seq({
          gt::text("alter tablespace pg_default "),
          gt::choice({
            gt::seq({ gt::text("set ("), comma_join(std::move(chosen)),
                      gt::text(")") }),
            gt::text("reset (random_page_cost)"),
            gt::text("reset (seq_page_cost)"),
            gt::text("reset (effective_io_concurrency)"),
          }),
        }));
      } },
    { "alter_type_set", "AlterTypeStmt",
      "ALTER TYPE ... SET with random type and SEND/RECEIVE property subset",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        struct type_pair { const char *type; const char *send; const char *recv; };
        static const vector<type_pair> pairs = {
          { "pg_catalog.int4", "pg_catalog.int4send", "pg_catalog.int4recv" },
          { "pg_catalog.int8", "pg_catalog.int8send", "pg_catalog.int8recv" },
          { "pg_catalog.float4", "pg_catalog.float4send", "pg_catalog.float4recv" },
          { "pg_catalog.float8", "pg_catalog.float8send", "pg_catalog.float8recv" },
          { "pg_catalog.text", "pg_catalog.textsend", "pg_catalog.textrecv" },
        };
        const auto &p = pairs[gt::random_int(0, (int)pairs.size() - 1)];
        vector<gt::node_ptr> props = {
          gt::seq({ gt::text("send = "), gt::text(p.send) }),
          gt::seq({ gt::text("receive = "), gt::text(p.recv) }),
        };
        if (gt::probability(50))
          swap(props[0], props[1]);
        if (gt::probability(35))
          props.pop_back();
        return make_grammar_stmt(s, gt::seq({
          gt::text("alter type "), gt::text(p.type), gt::text(" set ("),
          comma_join(std::move(props)), gt::text(")"),
        }));
      } },
    { "vacuum", "VacuumStmt",
      "VACUUM table (executed outside a transaction block)",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<vacuum_stmt>((prod *)0, s); } },
    { "cluster", "ClusterStmt",
      "CREATE TABLE + random index + CLUSTER table USING index (PostgreSQL only)",
      1, true, available_pg_only,
      [](struct scope *s) -> shared_ptr<prod> {
        string t = gt::identifier("sqlsmith_cluster_tbl");
        string idx = gt::identifier("sqlsmith_cluster_idx");
        int ncols = gt::random_int(1, 3);
        vector<string> column_names;
        gt::node_ptr table = random_table_definition("public." + t, ncols, ncols,
                                                     &column_names);
        vector<gt::node_ptr> columns;
        for (const auto &name : column_names)
          columns.push_back(gt::text(name));
        return make_grammar_stmt(s, gt::seq({
          table,
          gt::text("; create index "), gt::text(idx), gt::text(" on public."),
          gt::text(t), gt::text(" using btree"),
          gt::text(" ("), comma_join(std::move(columns)), gt::text(")"),
          gt::text("; cluster public."), gt::text(t), gt::text(" using "),
          gt::text(idx),
        }));
      } },
    { "alter_subscription", "AlterSubscriptionStmt",
      "CREATE SUBSCRIPTION (connect=false) + ALTER with random options/action",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string sub = gt::identifier("sqlsmith_sub_alt");
        string pub1 = gt::identifier("sqlsmith_pub_alt1");
        string pub2 = gt::identifier("sqlsmith_pub_alt2");
        string pub3 = gt::identifier("sqlsmith_pub_alt3");
        string port = to_string(gt::random_int(1, 65000));
        auto alter_action = [&]() -> gt::node_ptr {
          return gt::choice({
            gt::text(" set (synchronous_commit = off)"),
            gt::text(" set (slot_name = none)"),
            gt::seq({ gt::text(" connection 'host=127.0.0.1 port="),
                      gt::text(to_string(gt::random_int(1, 65000))),
                      gt::text(" dbname=postgres'") }),
            gt::seq({ gt::text(" set publication "), gt::text(pub3),
                      gt::text(" with (refresh = false)") }),
            gt::text(" disable"),
          });
        };
        return make_grammar_stmt(s, gt::seq({
          gt::text("create subscription "), gt::text(sub),
          gt::text(" connection 'host=127.0.0.1 port="), gt::text(port),
          gt::text(" dbname=postgres' publication "), gt::text(pub1),
          gt::optional(gt::seq({ gt::text(", "), gt::text(pub2) }), 55),
          gt::text(" with ("), random_subscription_options(true), gt::text(")"),
          gt::text("; alter subscription "), gt::text(sub),
          alter_action(),
        }));
      } },
    { "alter_system", "AlterSystemStmt",
      "ALTER SYSTEM SET/RESET random parameter (autocommit on disposable cluster)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        vector<gt::node_ptr> actions = {
          gt::seq({ gt::text("set work_mem "),
                    gt::choice({ gt::text("= "), gt::text("to ") }),
                    gt::choice({ gt::text("'1MB'"),
                                          gt::text("'8MB'"),
                                          gt::text("'32MB'") }) }),
          gt::seq({ gt::text("set statement_timeout "),
                    gt::choice({ gt::text("= "), gt::text("to ") }),
                    gt::choice({ gt::text("0"),
                                          gt::text("1000") }) }),
          gt::seq({ gt::text("set lock_timeout "),
                    gt::choice({ gt::text("= "), gt::text("to ") }),
                    gt::choice({ gt::text("0"),
                                          gt::text("2500") }) }),
          gt::text("reset work_mem"),
          gt::text("reset statement_timeout"),
          gt::text("reset lock_timeout"),
        };
        return make_grammar_stmt(s, gt::seq({
          gt::text("alter system "), gt::choice(actions),
        }));
      } },
    { "copy", "CopyStmt",
      "COPY (random SELECT) TO STDOUT with random COPY options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        query_spec q((prod *)0, s);
        string query = render_prod(q);
        return make_grammar_stmt(s, gt::seq({
          gt::text("copy ("), gt::text(query), gt::text(") to stdout"),
          gt::choice({
            gt::text(""),
            gt::text(" with (format text)"),
            gt::text(" with (format csv)"),
            gt::text(" with (format csv, header true)"),
            gt::text(" with (format csv, header false, delimiter ',', quote '\"')"),
            gt::text(" with (format text, null 'NULL')"),
            gt::text(" with (format csv, null '', delimiter ';')"),
          }),
        }));
      } },
    { "create_assertion", "CreateAssertionStmt",
      "CREATE ASSERTION (syntax registered; PostgreSQL reports not yet implemented)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::seq({
          gt::text("create assertion "),
          gt::text(gt::identifier("sqlsmith_assertion")),
          gt::text(" check ("),
          gt::choice({ gt::text("true"), gt::text("false"),
                       gt::text("1 = 1"), gt::text("1 < 0") }),
          gt::text(")"),
        }));
      } },
    { "create_subscription", "CreateSubscriptionStmt",
      "CREATE SUBSCRIPTION with randomized publications/options (connect=false)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string sub = gt::identifier("sqlsmith_sub");
        int npubs = gt::random_int(1, 3);
        vector<gt::node_ptr> pubs;
        for (int i = 0; i < npubs; ++i)
          pubs.push_back(gt::text(gt::identifier("sqlsmith_pub_sub" + to_string(i))));
        string port = to_string(gt::random_int(1, 65000));
        return make_grammar_stmt(s, gt::seq({
          gt::text("create subscription "), gt::text(sub),
          gt::text(" connection 'host=127.0.0.1 port="), gt::text(port),
          gt::text(" dbname=postgres' publication "),
          comma_join(std::move(pubs)),
          gt::text(" with ("), random_subscription_options(true), gt::text(")"),
        }));
      } },
    { "create_tablespace", "CreateTableSpaceStmt",
      "CREATE TABLESPACE (syntax registered; needs a pre-provisioned empty directory)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::seq({
          gt::text("create tablespace "),
          gt::text(gt::identifier("sqlsmith_ts")),
          gt::text(" location '/tmp/sqlsmith_ts'"),
          gt::optional(gt::seq({
            gt::text(" with (random_page_cost = "),
            gt::choice({ gt::text("1.0"), gt::text("2.5"),
                                  gt::text("4.0") }),
            gt::text(")"),
          }), 50),
        }));
      } },
    { "create_transform", "CreateTransformStmt",
      "CREATE FUNCTION internal + CREATE TRANSFORM with random names/options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_tf_fn");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("(internal) returns internal language internal immutable as 'int4send'; "
                   "create transform "),
          gt::text("for int4 language plpgsql (from sql with function "),
          gt::text(fn), gt::text("(internal))"),
        }));
      } },
    { "createdb", "CreatedbStmt",
      "CREATE DATABASE + DROP DATABASE (autocommit pair) with random clauses",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string db = gt::identifier("sqlsmith_db");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create database "), gt::text(db),
          gt::optional(gt::text(" with"), 50),
          gt::choice({
            gt::text(""),
            gt::text(" template template1"),
            gt::text(" template template0"),
            gt::seq({ gt::text(" connection limit "),
                      gt::choice({ gt::text("1"), gt::text("5"),
                                            gt::text("20") }) }),
          }),
          gt::text("; drop database "), gt::text(db),
          gt::optional(gt::text(" with (force)"), 55),
        }));
      } },
    { "drop_subscription", "DropSubscriptionStmt",
      "CREATE SUBSCRIPTION slot_name=NONE + DROP SUBSCRIPTION with random options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string sub = gt::identifier("sqlsmith_sub_drop");
        string pub = gt::identifier("sqlsmith_pub_drop");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create subscription "), gt::text(sub),
          gt::text(" connection 'host=/nonexistent' publication "),
          gt::text(pub), gt::text(" with ("),
          random_subscription_options(true),
          gt::text("); /*sqlsmith-statement-boundary*/ drop subscription "),
          gt::optional(gt::text("if exists "), 40),
          gt::text(sub),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 55),
        }));
      } },
    { "drop_tablespace", "DropTableSpaceStmt",
      "DROP TABLESPACE IF EXISTS (autocommit no-op)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::seq({
          gt::text("drop tablespace if exists "),
          gt::text(gt::identifier("sqlsmith_ts_drop")),
        }));
      } },
    { "drop_transform", "DropTransformStmt",
      "CREATE FUNCTION + CREATE TRANSFORM + DROP TRANSFORM with random options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = gt::identifier("sqlsmith_tf_drop_fn");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("(internal) returns internal language internal immutable as 'int4send'; "
                   "create transform for int4 language plpgsql (from sql with function "),
          gt::text(fn), gt::text("(internal)); drop transform "),
          gt::optional(gt::text("if exists "), 40),
          gt::text("for int4 language plpgsql"),
          gt::optional(gt::choice({ gt::text(" cascade"),
                                    gt::text(" restrict") }), 55),
        }));
      } },
    { "dropdb", "DropdbStmt",
      "CREATE DATABASE + DROP DATABASE WITH (FORCE) (autocommit) with random clauses",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string db = gt::identifier("sqlsmith_db_drop");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create database "), gt::text(db),
          gt::optional(gt::text(" with"), 45),
          gt::choice({
            gt::text(""),
            gt::text(" template template1"),
            gt::text(" template template0"),
          }),
          gt::text("; drop database "), gt::text(db),
          gt::optional(gt::text(" with (force)"), 65),
        }));
      } },
    { "import_foreign_schema", "ImportForeignSchemaStmt",
      "IMPORT FOREIGN SCHEMA (syntax registered; needs a configured FDW handler)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        string srv = gt::identifier("sqlsmith_fdw_srv");
        string t1 = gt::identifier("sqlsmith_imp_t1");
        string t2 = gt::identifier("sqlsmith_imp_t2");
        return make_grammar_stmt(s, gt::seq({
          gt::text("import foreign schema "), gt::text(random_sql_string(false)),
          gt::choice({
            gt::seq({ gt::text(" limit to ("), gt::text(t1),
                      gt::text(", "), gt::text(t2), gt::text(")") }),
            gt::seq({ gt::text(" except ("), gt::text(t1), gt::text(")") }),
            gt::text(""),
          }),
          gt::text(" from server "), gt::text(srv),
          gt::text(" into "), gt::text(gt::identifier("sqlsmith_imp_schema")),
          gt::optional(gt::seq({
            gt::text(" options ("), random_fdw_options(1, 2, "iopt"),
            gt::text(")"),
          }), 45),
        }));
      } },
    { "sec_label", "SecLabelStmt",
      "SECURITY LABEL (syntax registered; no security label provider is loaded)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_grammar_stmt(s, gt::seq({
          gt::text("security label "),
          gt::optional(gt::seq({
            gt::text("for "), gt::text(gt::identifier("sqlsmith_sec_provider")),
          }), 35),
          gt::text(" on "),
          gt::choice({ gt::text("database postgres"),
                       gt::text("role current_user"),
                       gt::text("table public.t"),
                       gt::text("column public.t.c") }),
          gt::text(" is "), gt::text(random_sql_string(false)),
        }));
      } },
  };
  return families;
}

} // namespace

shared_ptr<table_ref> make_table_func_ref(prod *p)
{
  return make_shared<table_func_ref>(p);
}

vector<statement_family> ivory_statement_families()
{
  static const vector<statement_family> families = {
    { "repack", "RepackStmt",
      "REPACK table on IvorySQL",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> {
        table *t = pick_user_base_table(s);
        return make_grammar_stmt(s, gt::seq({
          gt::text("repack "), gt::text(t->ident()),
        }));
      } },
    { "wait", "WaitStmt",
      "WAIT FOR LSN with primary_flush/standby_replay completion mode",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        const char *mode = (s->schema && s->schema->in_recovery)
          ? "standby_replay" : "primary_flush";
        return make_grammar_stmt(s, gt::seq({
          gt::text("wait for lsn "),
          gt::choice({ gt::text("'0/0'"), gt::text("'0/1'"),
                                gt::text("'1/A'") }),
          gt::text(" with (mode "), gt::text(mode),
          gt::text(", timeout "),
          gt::choice({ gt::text("10"), gt::text("100"),
                                gt::text("1000"), gt::text("5000") }),
          gt::text(", no_throw "),
          gt::choice({ gt::text("true"), gt::text("false") }),
          gt::text(")"),
        }));
      } }
  };
  return families;
}

shared_ptr<table_ref> make_values_table_ref(prod *p)
{
  return make_shared<values_table_ref>(p);
}

shared_ptr<prod> make_delete_using_stmt(prod *p, struct scope *s, table *v)
{
  return make_shared<delete_using_stmt>(p, s, v);
}

shared_ptr<prod> statement_factory(struct scope *s)
{
  return native_statement_factory(s);
}

namespace {

bool safe_only_mode = false;
bool skip_ivory_unsupported_mode = false;
std::string last_family_name;
bool last_family_autocommit = false;
bool last_family_safe = true;

bool starts_with(const char *name, const char *prefix)
{
  if (!name || !prefix)
    return false;
  size_t n = strlen(prefix);
  return strncmp(name, prefix, n) == 0;
}

bool is_admin_family(const char *name)
{
  if (!name)
    return false;
  static const char *admin_names[] = {
    "create_role", "create_user", "create_group", "alter_role",
    "alter_role_set", "alter_group", "drop_role", "grant_role",
    "revoke_role", "reassign_owned", "create_plang", "create_event_trig",
    "alter_event_trig", "create_publication", "alter_publication",
    "create_am", "alter_object_depends", "alter_tsdictionary",
    "alter_tsconfiguration", "create_conversion", "load_library",
    "create_extension", "alter_extension", "alter_extension_contents",
    "create_fdw", "alter_fdw", "create_foreign_server", "alter_foreign_server",
    "create_foreign_table", "create_user_mapping", "alter_user_mapping",
    "drop_user_mapping", "drop_owned", "alter_database",
    "alter_database_set", "alter_tablespace", "vacuum", "cluster",
    "alter_subscription", "alter_system", "copy", "create_assertion",
    "create_subscription", "create_tablespace", "create_transform",
    "createdb", "drop_subscription", "drop_tablespace", "drop_transform",
    "dropdb", "import_foreign_schema", "sec_label", "repack", "wait",
    "checkpoint"
  };
  for (const char *n : admin_names)
    if (strcmp(name, n) == 0)
      return true;
  return starts_with(name, "grant_") || starts_with(name, "revoke_") ||
         starts_with(name, "alter_role_");
}

} // namespace

const char *family_feature(const char *name)
{
  if (!name)
    return "misc";
  if (starts_with(name, "oracle_"))
    return "oracle";
  if (strcmp(name, "repack") == 0 || strcmp(name, "wait") == 0)
    return "ivory";
  if (starts_with(name, "select_") || starts_with(name, "values_") ||
      starts_with(name, "table_"))
    return "query";
  if (starts_with(name, "insert_") || starts_with(name, "update") ||
      starts_with(name, "delete") || starts_with(name, "merge"))
    return "dml";
  if (starts_with(name, "transaction") || starts_with(name, "declare_cursor") ||
      starts_with(name, "fetch_") || starts_with(name, "close_") ||
      starts_with(name, "execute_") || strcmp(name, "prepare") == 0 ||
      strcmp(name, "deallocate") == 0 || strcmp(name, "listen") == 0 ||
      starts_with(name, "set_") || strcmp(name, "reset") == 0)
    return "session_control";
  if (strcmp(name, "do") == 0 || strcmp(name, "call") == 0 ||
      starts_with(name, "create_function") ||
      starts_with(name, "alter_function") ||
      starts_with(name, "drop_function") ||
      starts_with(name, "create_procedure") ||
      starts_with(name, "drop_procedure") ||
      starts_with(name, "create_aggregate") ||
      starts_with(name, "drop_aggregate"))
    return "procedural";
  if (starts_with(name, "grant_") || starts_with(name, "revoke_") ||
      starts_with(name, "create_role") || starts_with(name, "create_user") ||
      starts_with(name, "create_group") || starts_with(name, "alter_role") ||
      starts_with(name, "alter_group") || starts_with(name, "drop_role") ||
      starts_with(name, "reassign_owned") || starts_with(name, "drop_owned"))
    return "dcl";
  if (strcmp(name, "copy") == 0)
    return "bulk";
  if (strcmp(name, "vacuum") == 0 || strcmp(name, "cluster") == 0 ||
      strcmp(name, "checkpoint") == 0 || strcmp(name, "reindex") == 0 ||
      starts_with(name, "analyze"))
    return "maintenance";
  if (starts_with(name, "create_") || starts_with(name, "alter_") ||
      starts_with(name, "drop_") || strcmp(name, "rename") == 0 ||
      strcmp(name, "comment") == 0 || strcmp(name, "refresh_matview") == 0)
    return "ddl";
  return "misc";
}

bool family_privileged(const char *name)
{
  return is_admin_family(name);
}

bool family_autocommit(const char *name)
{
  if (!name)
    return false;
  return strcmp(name, "vacuum") == 0 || strcmp(name, "alter_system") == 0 ||
         strcmp(name, "createdb") == 0 || strcmp(name, "dropdb") == 0 ||
         strcmp(name, "drop_tablespace") == 0 ||
         strcmp(name, "drop_subscription") == 0 ||
         strcmp(name, "create_tablespace") == 0 ||
         strcmp(name, "alter_database") == 0 ||
         strcmp(name, "alter_database_set") == 0 ||
         strcmp(name, "alter_tablespace") == 0;
}

bool family_safe_only(const char *name)
{
  return !is_admin_family(name);
}

const char *family_risk(const char *name)
{
  if (!family_safe_only(name))
    return "high";
  if (family_autocommit(name))
    return "medium";
  return "low";
}

void set_safe_only(bool enabled)
{
  safe_only_mode = enabled;
}

bool safe_only_enabled()
{
  return safe_only_mode;
}

void set_skip_ivory_unsupported(bool enabled)
{
  skip_ivory_unsupported_mode = enabled;
}

bool skip_ivory_unsupported_enabled()
{
  return skip_ivory_unsupported_mode;
}

const std::string &last_statement_family()
{
  return last_family_name;
}

bool last_statement_autocommit()
{
  return last_family_autocommit;
}

bool last_statement_safe_only()
{
  return last_family_safe;
}

void set_last_statement_meta(const std::string &family, bool autocommit,
                             bool safe_only)
{
  last_family_name = family;
  last_family_autocommit = autocommit;
  last_family_safe = safe_only;
}

shared_ptr<prod> native_statement_factory(struct scope *s)
{
  vector<const statement_family *> candidates;
  grammar_generator *generator = (s->schema && s->schema->generator)
      ? s->schema->generator.get() : nullptr;
  generator_kind kind = generator ? generator->kind() : generator_kind::pg;
  auto consider = [&](const statement_family &f) {
    if (generator && !generator->statement_allowed(f.oracle_ok))
      return;
    if (safe_only_mode && !family_safe_only(f.name))
      return;
    if (const skip_filter::list *skip = skip_filter::active()) {
      if (skip->matches_family(f.name) ||
          skip->matches_family(family_feature(f.name)))
        return;
    }
    if (f.available && !f.available(s))
      return;
    candidates.push_back(&f);
  };
  if (!generator || generator->include_base_families())
    for (auto &f : base_family_table())
      consider(f);

  // Two Oracle family tables are intentionally distinct:
  //  * ivorysql_oracle: only features accepted by IvorySQL's grammars/packages
  //  * oracle: complete official Oracle syntax set, optionally filtered by
  //    --skip-ivory-unsupported for comparable Oracle/IvorySQL differentials.
  vector<statement_family> oracle_families;
  if (kind == generator_kind::ivorysql_oracle) {
    oracle_families = ivory_oracle_statement_families();
    for (auto &f : oracle_families)
      consider(f);
  } else if (kind == generator_kind::oracle) {
    oracle_families = oracle_official_statement_families();
    for (auto &f : oracle_families) {
      if (skip_ivory_unsupported_mode &&
          !oracle_family_ivorysql_supported(f.name))
        continue;
      consider(f);
    }
  }

  // IvorySQL-specific ora_gram.y extras (REPACK, WAIT) live in ora_gram.y,
  // not in upstream PostgreSQL. They are emitted by ivorysql_oracle only.
  vector<statement_family> ivory_families;
  if (kind == generator_kind::ivorysql_oracle) {
    ivory_families = ivory_statement_families();
    for (auto &f : ivory_families)
      consider(f);
  }

  if (candidates.empty())
    throw runtime_error("no statement family available for this database");

  long total_weight = 0;
  for (auto *f : candidates)
    total_weight += f->weight;

  for (int attempt = 0; attempt < 200; ++attempt) {
    s->new_stmt();
    long pickv = std::uniform_int_distribution<long>(1, total_weight)(smith::rng);
    const statement_family *chosen = candidates.back();
    long acc = 0;
    for (auto *f : candidates) {
      acc += f->weight;
      if (pickv <= acc) {
        chosen = f;
        break;
      }
    }
    try {
      oracle_set_active_scope(s);
      shared_ptr<prod> generated = chosen->make(s);
      if (const skip_filter::list *skip = skip_filter::active()) {
        if (!skip->empty()) {
          ostringstream rendered;
          generated->out(rendered);
          if (skip->sql_references_skipped(rendered.str()))
            continue;
        }
      }
      last_family_name = chosen->name;
      last_family_autocommit = family_autocommit(chosen->name);
      last_family_safe = family_safe_only(chosen->name);
      return generated;
    } catch (runtime_error &e) {
      // Try another statement family.
    }
  }
  throw runtime_error("could not generate a statement after retries");
}

void dump_grammar_coverage(ostream &out)
{
  auto dedup = [](vector<statement_family> &v) {
    set<string> seen;
    vector<statement_family> outv;
    for (auto &f : v)
      if (seen.insert(f.name).second)
        outv.push_back(f);
    v.swap(outv);
  };

  vector<statement_family> pg_families = base_family_table();
  vector<statement_family> ivory_families;
  for (auto &f : base_family_table())
    if (f.oracle_ok)
      ivory_families.push_back(f);
  for (auto &f : ivory_oracle_statement_families())
    ivory_families.push_back(f);
  for (auto &f : ivory_statement_families())
    ivory_families.push_back(f);
  dedup(ivory_families);

  vector<statement_family> oracle_families = oracle_official_statement_families();
  vector<statement_family> oracle_skip_families;
  for (auto &f : oracle_families)
    if (oracle_family_ivorysql_supported(f.name))
      oracle_skip_families.push_back(f);

  auto names_of = [](const vector<statement_family> &src) {
    set<string> names;
    for (auto &f : src)
      names.insert(f.name);
    return names;
  };
  set<string> pg_names = names_of(pg_families);
  set<string> ivory_names = names_of(ivory_families);
  set<string> oracle_names = names_of(oracle_families);
  set<string> oracle_skip_names = names_of(oracle_skip_families);

  vector<statement_family> families;
  set<string> seen_names;
  auto add_union = [&](const vector<statement_family> &src) {
    for (auto &f : src)
      if (seen_names.insert(f.name).second)
        families.push_back(f);
  };
  add_union(pg_families);
  add_union(ivory_families);
  add_union(oracle_families);

  set<string> pg_productions(begin(PG_STMT_PRODUCTIONS), end(PG_STMT_PRODUCTIONS));
  set<string> ivory_productions = pg_productions;
  ivory_productions.erase("ClusterStmt");
  for (auto n : IVORY_STMT_EXTRA)
    ivory_productions.insert(n);
  set<string> oracle_productions = ivory_productions;
  for (auto n : ORACLE_STMT_EXTRA)
    oracle_productions.insert(n);

  map<string, vector<string> > by_rule;
  map<string, bool> oracle_ok_rule;
  map<string, vector<string> > rule_generators;
  auto add_rule_generators = [&](const vector<statement_family> &src,
                                 const char *gen) {
    set<string> rules;
    for (auto &f : src)
      rules.insert(f.grammar_rule);
    for (auto &r : rules)
      rule_generators[r].push_back(gen);
  };
  add_rule_generators(pg_families, "pg");
  add_rule_generators(ivory_families, "ivorysql_oracle");
  add_rule_generators(oracle_families, "oracle");

  size_t live_family_count = 0;
  for (auto &f : families) {
    by_rule[f.grammar_rule].push_back(f.name);
    oracle_ok_rule[f.grammar_rule] =
      oracle_ok_rule[f.grammar_rule] || f.oracle_ok;
    if (f.available != available_syntax_only)
      ++live_family_count;
  }

  auto live_count = [](const vector<statement_family> &src) {
    size_t n = 0;
    for (auto &f : src)
      if (f.available != available_syntax_only)
        ++n;
    return n;
  };
  auto count_rules = [](const vector<statement_family> &src,
                        const set<string> &denominator,
                        bool live_only) {
    set<string> rules;
    for (auto &f : src) {
      if (!denominator.count(f.grammar_rule))
        continue;
      if (live_only && f.available == available_syntax_only)
        continue;
      rules.insert(f.grammar_rule);
    }
    return rules.size();
  };

  auto emit_grammar_generator = [&](const char *name, const char *source,
                                    const char *denom_key, size_t denominator,
                                    const vector<statement_family> &src,
                                    const set<string> &denom_rules) {
    out << "    \"" << name << "\": {\n";
    out << "      \"source_grammar\": \"" << source << "\",\n";
    out << "      \"denominator_key\": \"" << denom_key << "\",\n";
    out << "      \"statement_production_denominator\": " << denominator << ",\n";
    out << "      \"registered_families\": " << src.size() << ",\n";
    out << "      \"live_emittable_families\": " << live_count(src) << ",\n";
    out << "      \"supported_statement_productions\": "
        << count_rules(src, denom_rules, false) << ",\n";
    out << "      \"live_emittable_statement_productions\": "
        << count_rules(src, denom_rules, true) << ",\n";
    out << "      \"coverage_scope\": \"top-level statement productions only; "
           "sub-productions and expressions are NOT_MEASURED\",\n";
    out << "      \"runtime_coverage\": \"NOT_MEASURED\"\n";
    out << "    }";
  };

  out << "{\n";
  out << "  \"format\": \"sqlsmith-grammar-coverage-v3\",\n";
  out << "  \"coverage_semantics\": {\n";
  out << "    \"kind\": \"static_registry_manifest\",\n";
  out << "    \"runtime_measured\": false,\n";
  out << "    \"explanation\": \"statement production and family counts only describe registered generator metadata mapped to in-tree grammar rules; they are not measured from generated or executed SQL. Use coverage_report.py with an evidence run directory and a live catalog snapshot to measure execution-backed grammar/function/feature/package/type coverage.\"\n";
  out << "  },\n";
  out << "  \"scope\": \"per-generator coverage: pg uses PostgreSQL 16 gram.y; "
         "ivorysql_oracle uses IvorySQL 6.0 ora_gram.y/pl_gram.y; oracle uses "
         "Oracle Database 21c official SQL/PLSQL syntax families (no in-tree "
         "Oracle yacc grammar)\",\n";
  out << "  \"denominators\": {\n";
  out << "    \"postgresql16_gram_y_stmt\": " << pg_productions.size() << ",\n";
  out << "    \"ivorysql6_gram_y_stmt\": " << ivory_productions.size() << ",\n";
  out << "    \"ivorysql6_oracle_ora_gram_y_stmt\": " << oracle_productions.size() << "\n";
  out << "  },\n";
  out << "  \"generators\": {\n";
  emit_grammar_generator("pg", "PostgreSQL 16 gram.y",
                         "postgresql16_gram_y_stmt", pg_productions.size(),
                         pg_families, pg_productions);
  out << ",\n";
  emit_grammar_generator("ivorysql_oracle",
                         "IvorySQL 6.0 ora_gram.y + pl_gram.y + ivorysql_ora",
                         "ivorysql6_oracle_ora_gram_y_stmt",
                         oracle_productions.size(), ivory_families,
                         oracle_productions);
  out << ",\n";
  size_t official_additions = 0;
  map<string, size_t> oracle_features;
  for (auto &f : oracle_families) {
    if (strncmp(f.name, "oracle_official_", 16) == 0)
      ++official_additions;
    oracle_features[family_feature(f.name)]++;
  }
  out << "    \"oracle\": {\n";
  out << "      \"source_grammar\": \"Oracle Database 21c SQL Language Reference "
         "(official-syntax family catalogue; no in-tree Oracle yacc grammar)\",\n";
  out << "      \"statement_production_coverage\": "
         "\"NOT_MEASURED_NO_IN_TREE_ORACLE_GRAMMAR\",\n";
  out << "      \"registered_families\": " << oracle_families.size() << ",\n";
  out << "      \"live_emittable_families\": " << live_count(oracle_families) << ",\n";
  out << "      \"official_syntax_additions\": " << official_additions << ",\n";
  out << "      \"skip_ivory_unsupported_families\": "
      << oracle_skip_families.size() << ",\n";
  out << "      \"feature_areas\": {";
  size_t fidx = 0;
  for (auto &kv : oracle_features) {
    if (fidx++)
      out << ", ";
    out << "\"" << kv.first << "\": " << kv.second;
  }
  out << "},\n";
  out << "      \"coverage_scope\": \"official syntax categories only; "
         "accuracy against Oracle is validated by live differential execution, "
         "not by claiming an in-tree grammar denominator\"\n";
  out << "    }\n";
  out << "  },\n";
  out << "  \"registered_families\": " << families.size() << ",\n";
  out << "  \"live_emittable_families\": " << live_family_count << ",\n";
  // Declared keyword denominators only: keyword occurrences in generated SQL
  // text are never counted as grammar coverage, so coverage stays NOT_MEASURED.
  out << "  \"keywords\": {\n";
  out << "    \"scope\": \"declared keyword catalogues embedded from each dialect's kwlist.h; keyword occurrences in generated SQL text are never used to infer grammar coverage\",\n";
  out << "    \"grammar_coverage\": \"NOT_MEASURED\",\n";
  out << "    \"dialects\": {\n";
  for (int d = 0; d < KEYWORD_DIALECT_COUNT; ++d) {
    keyword_dialect dialect = static_cast<keyword_dialect>(d);
    const keyword_dialect_manifest &manifest = keyword_manifest(dialect);
    keyword_category_counts counts = keyword_manifest_counts(dialect);
    out << "      \"" << manifest.name << "\": {\n";
    out << "        \"source\": \"" << manifest.source << "\",\n";
    out << "        \"declared_total\": " << counts.total << ",\n";
    out << "        \"categories\": {";
    for (int c = 0; c < KEYWORD_CATEGORY_COUNT; ++c) {
      if (c)
        out << ", ";
      out << "\"" << keyword_category_key(static_cast<keyword_category>(c))
          << "\": " << counts.by_category[c];
    }
    out << "},\n";
    out << "        \"grammar_coverage\": \"NOT_MEASURED\"\n";
    out << "      }" << (d + 1 == KEYWORD_DIALECT_COUNT ? "\n" : ",\n");
  }
  out << "    },\n";
  out << "    \"deltas\": {\n";
  struct keyword_dialect_pair {
    const char *name;
    keyword_dialect from;
    keyword_dialect to;
  };
  const keyword_dialect_pair pairs[] = {
    {"postgresql16_to_ivorysql6_pg", KEYWORD_DIALECT_POSTGRESQL16,
     KEYWORD_DIALECT_IVORYSQL6_PG},
    {"ivorysql6_pg_to_ivorysql6_oracle", KEYWORD_DIALECT_IVORYSQL6_PG,
     KEYWORD_DIALECT_IVORYSQL6_ORACLE},
    {"postgresql16_to_ivorysql6_oracle", KEYWORD_DIALECT_POSTGRESQL16,
     KEYWORD_DIALECT_IVORYSQL6_ORACLE},
  };
  const size_t pair_count = sizeof(pairs) / sizeof(pairs[0]);
  for (size_t i = 0; i < pair_count; ++i) {
    keyword_delta delta = keyword_manifest_delta(pairs[i].from, pairs[i].to);
    out << "      \"" << pairs[i].name << "\": {\"added\": "
        << delta.added.size() << ", \"removed\": " << delta.removed.size()
        << ", \"recategorized\": " << delta.recategorized.size() << "}"
        << (i + 1 == pair_count ? "\n" : ",\n");
  }
  out << "    }\n";
  out << "  },\n";
  out << "  \"families\": [\n";
  for (size_t i = 0; i < families.size(); ++i) {
    auto &f = families[i];
    out << "    {\"name\": \"" << f.name
        << "\", \"grammar_rule\": \"" << f.grammar_rule
        << "\", \"weight\": " << f.weight
        << ", \"oracle_ok\": " << (f.oracle_ok ? "true" : "false")
        << ", \"syntax_only\": "
        << (f.available == available_syntax_only ? "true" : "false")
        << ", \"feature\": \"" << family_feature(f.name)
        << "\", \"risk\": \"" << family_risk(f.name)
        << "\", \"autocommit\": " << (family_autocommit(f.name) ? "true" : "false")
        << ", \"privileged\": " << (family_privileged(f.name) ? "true" : "false")
        << ", \"safe_only\": " << (family_safe_only(f.name) ? "true" : "false")
        << ", \"generators\": [";
    bool first_gen = true;
    if (pg_names.count(f.name)) {
      out << "\"pg\"";
      first_gen = false;
    }
    if (ivory_names.count(f.name)) {
      if (!first_gen) out << ", ";
      out << "\"ivorysql_oracle\"";
      first_gen = false;
    }
    if (oracle_names.count(f.name)) {
      if (!first_gen) out << ", ";
      out << "\"oracle\"";
      first_gen = false;
    }
    out << "]";
    if (oracle_names.count(f.name))
      out << ", \"oracle_skip_ivory_unsupported\": "
          << (oracle_skip_names.count(f.name) ? "true" : "false");
    out << ", \"description\": \"" << f.description << "\"}"
        << (i + 1 == families.size() ? "\n" : ",\n");
  }
  out << "  ],\n";
  // Feature matrix groups families by coarse feature area; it is a registry
  // summary, not a claim that every gram.y sub-production was exercised.
  out << "  \"feature_matrix\": {\n";
  {
    map<string, vector<string>> by_feature;
    map<string, int> live_by_feature;
    for (auto &f : families) {
      by_feature[family_feature(f.name)].push_back(f.name);
      if (f.available != available_syntax_only)
        live_by_feature[family_feature(f.name)]++;
    }
    size_t idx = 0;
    for (auto &kv : by_feature) {
      out << "    \"" << kv.first << "\": {\"families\": " << kv.second.size()
          << ", \"live_emittable\": " << live_by_feature[kv.first]
          << ", \"names\": [";
      for (size_t j = 0; j < kv.second.size(); ++j) {
        if (j) out << ", ";
        out << "\"" << kv.second[j] << "\"";
      }
      out << "]}" << (++idx == by_feature.size() ? "\n" : ",\n");
    }
  }
  out << "  },\n";
  out << "  \"risk_summary\": {\n";
  {
    map<string, int> risk_counts;
    for (auto &f : families)
      risk_counts[family_risk(f.name)]++;
    size_t idx = 0;
    for (auto &kv : risk_counts) {
      out << "    \"" << kv.first << "\": " << kv.second
          << (++idx == risk_counts.size() ? "\n" : ",\n");
    }
  }
  out << "  },\n";
  out << "  \"productions\": [\n";
  vector<string> all_rules;
  set<string> merged = oracle_productions;
  merged.insert(pg_productions.begin(), pg_productions.end());
  for (auto &kv : rule_generators)
    merged.insert(kv.first);
  all_rules.assign(merged.begin(), merged.end());
  for (size_t i = 0; i < all_rules.size(); ++i) {
    string rule = all_rules[i];
    auto &fl = by_rule[rule];
    out << "    {\"name\": \"" << rule << "\", \"postgresql16\": "
        << (pg_productions.count(rule) ? "true" : "false")
        << ", \"ivorysql6\": "
        << (ivory_productions.count(rule) ? "true" : "false")
        << ", \"ivorysql6_oracle\": "
        << (oracle_productions.count(rule) ? "true" : "false")
        << ", \"oracle_ok\": "
        << (oracle_ok_rule[rule] ? "true" : "false")
        << ", \"generators\": [";
    auto &gens = rule_generators[rule];
    for (size_t j = 0; j < gens.size(); ++j) {
      if (j) out << ", ";
      out << "\"" << gens[j] << "\"";
    }
    out << "], \"families\": [";
    for (size_t j = 0; j < fl.size(); ++j) {
      if (j) out << ", ";
      out << "\"" << fl[j] << "\"";
    }
    out << "]}" << (i + 1 == all_rules.size() ? "\n" : ",\n");
  }
  out << "  ]\n";
  out << "}\n";
}