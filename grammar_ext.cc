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
#include "keyword_manifest.hh"
#include "schema.hh"
#include "expr.hh"
#include "prod.hh"
#include "skip_filter.hh"

using namespace std;

namespace {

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
  agg_having_pred(prod *p, shared_ptr<value_expr> l, op *o,
                  shared_ptr<value_expr> r)
    : bool_expr(p), lhs(l), rhs(r), oper(o) { }
  virtual void out(ostream &out) {
    out << "(" << *lhs << " " << oper->name << " " << *rhs << ")";
  }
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
  refs.push_back(make_shared<aliased_relation>(scope->stmt_uid("tf"), &rel));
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
  refs.push_back(make_shared<aliased_relation>(scope->stmt_uid("vals"), &rel));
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
  grouped_select(prod *p, struct scope *s);
  virtual void out(ostream &out);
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

  if (group_names.size() >= 2 && d6() > 2) {
    switch (d6() % 3) {
    case 0:
      group_clause = "group by rollup(" + group_names[0] + ", " + group_names[1] + ")";
      break;
    case 1:
      group_clause = "group by cube(" + group_names[0] + ", " + group_names[1] + ")";
      break;
    default:
      group_clause = "group by grouping sets ((" + group_names[0] + "), (" +
                     group_names[1] + "))";
      break;
    }
  } else if (group_names.size() == 1 && d6() > 4) {
    group_clause = "group by rollup(" + group_names[0] + ")";
  } else {
    group_clause = "group by " + group_names[0];
    for (size_t i = 1; i < group_names.size(); ++i)
      group_clause += ", " + group_names[i];
  }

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
}

void grouped_select::out(ostream &out)
{
  out << "select " << *proj;
  indent(out);
  out << *from;
  if (search) {
    indent(out);
    out << "where " << *search;
  }
  indent(out);
  out << group_clause;
  if (having) {
    indent(out);
    out << "having " << *having;
  }
  if (!order_by.empty()) {
    indent(out);
    out << "order by ";
    for (size_t i = 0; i < order_by.size(); ++i) {
      if (i) out << ", ";
      if (order_by[i].ordinal > 0)
        out << order_by[i].ordinal;
      else
        out << *order_by[i].expr;
      if (!order_by[i].direction.empty())
        out << " " << order_by[i].direction;
      if (!order_by[i].nulls.empty())
        out << " nulls " << order_by[i].nulls;
    }
  }
  if (!limit_clause.empty()) {
    indent(out);
    out << limit_clause;
  }
}

struct set_query : prod {
  shared_ptr<query_spec> lhs, rhs;
  string oper;
  string tail;
  set_query(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "(" << *lhs << ") " << oper << " (" << *rhs << ")";
    if (!tail.empty())
      out << " " << tail;
  }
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
    switch (d6() % 6) {
    case 0: oper = "union"; break;
    case 1: oper = "union all"; break;
    case 2: oper = "intersect"; break;
    case 3: oper = "intersect all"; break;
    case 4: oper = "except"; break;
    default: oper = "except all"; break;
    }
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
}

struct recursive_cte_stmt : prod {
  struct scope myscope;
  struct relation cte_rel;
  shared_ptr<aliased_relation> cte_alias;
  shared_ptr<query_spec> query;
  int bound = 5;
  recursive_cte_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "with recursive rec(n) as (select cast(1 as int4) union all "
           "select rec.n + 1 from rec where rec.n < " << bound << ") "
        << *query;
  }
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
}

struct values_stmt : prod {
  vector<vector<shared_ptr<value_expr> > > rows;
  bool have_order = false;
  string tail;
  values_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << "values ";
    for (size_t r = 0; r < rows.size(); ++r) {
      if (r) out << ", ";
      out << "(";
      for (size_t c = 0; c < rows[r].size(); ++c) {
        if (c) out << ", ";
        out << *rows[r][c];
      }
      out << ")";
    }
    if (!tail.empty())
      out << " " << tail;
  }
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
}

struct insert_select_stmt : modifying_stmt {
  vector<string> columns;
  shared_ptr<query_spec> query;
  bool returning = false;
  insert_select_stmt(prod *p, struct scope *s, table *v = 0);
  virtual void out(ostream &out) {
    out << "insert into " << victim->ident() << " (";
    for (size_t i = 0; i < columns.size(); ++i) {
      if (i) out << ", ";
      out << columns[i];
    }
    out << ") " << *query;
    if (returning)
      out << " returning *";
  }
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
  }
};

/* ------------------------------------------------------------------ */
/* DML family extensions                                               */
/* ------------------------------------------------------------------ */

struct delete_using_stmt : modifying_stmt {
  shared_ptr<bool_expr> search;
  shared_ptr<table_ref> using_table;
  delete_using_stmt(prod *p, struct scope *s, table *v = 0);
  virtual void out(ostream &out) {
    out << "delete from " << victim->ident();
    if (using_table)
      out << " using " << *using_table;
    indent(out);
    out << "where " << *search;
  }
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
}

struct truncate_stmt : modifying_stmt {
  bool restart = false;
  bool cascade = false;
  bool only = false;
  truncate_stmt(prod *p, struct scope *s, table *v = 0);
  virtual void out(ostream &out) {
    out << "truncate table ";
    if (only) out << "only ";
    out << victim->ident();
    if (restart) out << " restart identity";
    if (cascade) out << " cascade";
  }
};

truncate_stmt::truncate_stmt(prod *p, struct scope *s, table *v)
  : modifying_stmt(p, s, v, true)
{
  if (scope->schema->generator->allow_truncate_options()) {
    restart = (d6() > 4);
    cascade = (d6() > 3);
    only = (d6() > 5);
  }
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
  name = scope->stmt_uid("sqlsmith_tbl");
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
  name = scope->stmt_uid("sqlsmith_ctas");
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
  name = scope->stmt_uid("sqlsmith_view");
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
  name = scope->stmt_uid("sqlsmith_idx");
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
    out << scope->stmt_uid("c") << " " << t->name;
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
        << scope->stmt_uid("sqlsmith_missing");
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
          << scope->stmt_uid("sqlsmith_chk") << " check ("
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
  static const char *kinds[] = { "table", "view", "index", "sequence", "schema", "type" };
  string kind = kinds[d6() % 6];
  ostringstream out;
  out << "drop " << kind << " if exists " << scope->stmt_uid("sqlsmith_drop");
  if (d6() > 3)
    out << (d6() > 3 ? " cascade" : " restrict");
  text = out.str();
}

struct create_sequence_stmt : prod {
  string text;
  create_sequence_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << text; }
};

create_sequence_stmt::create_sequence_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  ostringstream out;
  out << "create sequence " << scope->stmt_uid("sqlsmith_seq")
      << " start with 1 increment by 1 minvalue 1 maxvalue 1000";
  if (d6() > 3)
    out << " cache 2";
  if (d6() > 4)
    out << " cycle";
  text = out.str();
}

struct create_schema_stmt : prod {
  string text;
  create_schema_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = "create schema " + scope->stmt_uid("sqlsmith_schema");
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_enum_stmt : prod {
  string text;
  create_enum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = "create type " + scope->stmt_uid("sqlsmith_enum") +
           " as enum ('a', 'b', 'c')";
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
  ostringstream out;
  if (d6() > 3 && !tab->columns().empty()) {
    column &col = random_pick(tab->columns());
    out << "comment on column " << tab->ident() << "." << col.name
        << " is 'sqlsmith comment'";
  } else {
    out << "comment on table " << tab->ident() << " is 'sqlsmith comment'";
  }
  text = out.str();
}

/* ------------------------------------------------------------------ */
/* Utility / procedural family                                         */
/* ------------------------------------------------------------------ */

struct explain_stmt : prod {
  string prefix;
  shared_ptr<query_spec> query;
  explain_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) { out << prefix << *query; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    query->accept(v);
  }
};

explain_stmt::explain_stmt(prod *p, struct scope *s) : prod(p)
{
  scope = s;
  switch (d6() % 4) {
  case 0: prefix = "explain "; break;
  case 1: prefix = "explain (analyze, verbose) "; break;
  case 2: prefix = "explain (format json) "; break;
  default: prefix = "explain (costs off) "; break;
  }
  query = make_shared<query_spec>(this, s);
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
  switch (d6() % 4) {
  case 0:
    text = "do $$ begin null; end; $$";
    break;
  case 1:
    if (!plpgsql)
      text = "do $$ begin null; end; $$";
    else
      text = "do language plpgsql $$ begin null; end; $$";
    break;
  case 2:
    text = "do $$ declare x int := 0; begin x := x + 1; end; $$";
    break;
  default:
    text = "do $$ begin for i in 1..3 loop null; end loop; end; $$";
    break;
  }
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
  string name = scope->stmt_uid("sqlsmith_fn");
  string tname = t->name;
  ostringstream out;
  out << "create ";
  if (d6() > 4) out << "or replace ";
  out << "function " << name << "(x " << tname << ") returns " << tname << " ";
  if (s->schema->generator->allow_plpgsql_language() && d6() > 3) {
    out << "language plpgsql as $$ begin return x; end; $$";
  } else {
    out << "language sql as $$ select x $$";
  }
  text = out.str();
}

struct set_local_stmt : prod {
  string text;
  set_local_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    struct setting { const char *name; const char *value; };
    static const setting settings[] = {
      { "work_mem", "'4MB'" }, { "work_mem", "'8MB'" },
      { "statement_timeout", "0" }, { "statement_timeout", "1000" },
      { "lock_timeout", "0" }, { "lock_timeout", "100" },
      { "client_min_messages", "warning" }, { "extra_float_digits", "0" },
      { "application_name", "'sqlsmith_native'" },
      { "enable_seqscan", "on" }, { "enable_seqscan", "off" },
      { "enable_indexscan", "off" }, { "enable_hashjoin", "off" },
      { "enable_nestloop", "off" }, { "enable_mergejoin", "off" }
    };
    const setting &pick = settings[d6() % 15];
    text = string("set local ") + pick.name + " to " + pick.value;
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
    text = string("show ") + params[d6() % 12];
  }
  virtual void out(ostream &out) { out << text; }
};

struct lock_stmt : prod {
  string text;
  lock_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    static const char *modes[] = {
      "access share", "row share", "row exclusive", "share"
    };
    ostringstream out;
    out << "lock table " << tab->ident() << " in "
        << modes[d6() % 4] << " mode";
    if (d6() > 4)
      out << " nowait";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct analyze_stmt : prod {
  string text;
  analyze_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    ostringstream out;
    out << "analyze ";
    if (d6() > 4)
      out << "verbose ";
    out << tab->ident();
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct vacuum_stmt : prod {
  string text;
  vacuum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    ostringstream out;
    out << "vacuum ";
    if (d6() > 4)
      out << "(analyze) ";
    out << tab->ident();
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct privilege_stmt : prod {
  string text;
  privilege_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    bool grant = (d6() > 3);
    ostringstream out;
    out << (grant ? "grant " : "revoke ")
        << "select on table " << tab->ident()
        << (grant ? " to public" : " from public");
    text = out.str();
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
    text = "listen " + scope->stmt_uid("sqlsmith_chan");
  }
  virtual void out(ostream &out) { out << text; }
};

struct unlisten_stmt : prod {
  string text;
  unlisten_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (d6() > 2)
      text = "unlisten " + scope->stmt_uid("sqlsmith_chan");
    else
      text = "unlisten *";
  }
  virtual void out(ostream &out) { out << text; }
};

struct notify_stmt : prod {
  string text;
  notify_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = "notify " + scope->stmt_uid("sqlsmith_chan");
    if (d6() > 2)
      text += ", 'sqlsmith'";
  }
  virtual void out(ostream &out) { out << text; }
};

struct deallocate_stmt : prod {
  string text;
  deallocate_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    text = (d6() > 2) ? "deallocate all" : "deallocate prepare all";
  }
  virtual void out(ostream &out) { out << text; }
};

struct discard_stmt : prod {
  string text;
  discard_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    static const char *what[] = { "plans", "sequences", "temp" };
    text = string("discard ") + what[d6() % 3];
  }
  virtual void out(ostream &out) { out << text; }
};

struct variable_reset_stmt : prod {
  string text;
  variable_reset_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    static const char *params[] = {
      "work_mem", "statement_timeout", "lock_timeout",
      "enable_seqscan", "enable_indexscan", "application_name"
    };
    text = string("reset ") + params[d6() % 6];
  }
  virtual void out(ostream &out) { out << text; }
};

struct constraints_set_stmt : prod {
  string text;
  constraints_set_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    static const char *modes[] = { "deferred", "immediate" };
    text = string("set constraints all ") + modes[d6() % 2];
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_domain_stmt : prod {
  string text;
  create_domain_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    out << "create domain " << scope->stmt_uid("sqlsmith_dom")
        << " as integer";
    if (d6() > 2)
      out << " check (value > -1000000)";
    if (d6() > 4)
      out << " not null";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_policy_stmt : prod {
  string text;
  create_policy_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    column &col = random_pick(tab->columns());
    ostringstream out;
    out << "create policy " << scope->stmt_uid("sqlsmith_pol")
        << " on " << tab->ident();
    switch (d6() % 4) {
    case 0: out << " for select to public using (true)"; break;
    case 1: out << " for insert to public with check (true)"; break;
    case 2: out << " for update to public using ("
                << s->schema->generator->render_column_name(col.name)
                << " is not null)"; break;
    default: out << " for delete to public using ("
                 << s->schema->generator->render_column_name(col.name)
                 << " is not null or true)"; break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_matview_stmt : prod {
  shared_ptr<query_spec> query;
  string name;
  bool with_no_data;
  create_matview_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    name = s->stmt_uid("sqlsmith_mv");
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
    string name = s->stmt_uid("sqlsmith_mv_ref");
    ostringstream out;
    out << "create materialized view " << name << " as select 1 as x";
    if (d6() > 3)
      out << " with no data";
    out << "; refresh materialized view " << name;
    text = out.str();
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
    ostringstream out;
    out << "create statistics " << s->stmt_uid("sqlsmith_stats")
        << " (ndistinct, dependencies) on "
        << s->schema->generator->render_column_name(tab->columns()[0].name)
        << ", "
        << s->schema->generator->render_column_name(tab->columns()[1].name)
        << " from " << tab->ident();
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_trigger_stmt : prod {
  string text;
  create_trigger_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    string fn = s->stmt_uid("sqlsmith_trg_fn");
    string trg = s->stmt_uid("sqlsmith_trg");
    ostringstream out;
    out << "create function " << fn
        << "() returns trigger language plpgsql as $$ begin return new; end $$;"
        << " create trigger " << trg << " before insert on " << tab->ident()
        << " for each row execute function " << fn << "()";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct call_stmt : prod {
  string text;
  call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string fn = s->stmt_uid("sqlsmith_proc");
    ostringstream out;
    if (s->schema->generator->use_oracle_procedure_syntax())
      out << "create or replace procedure " << fn
          << " as begin null; end;";
    else
      out << "create procedure " << fn
          << "() language plpgsql as $$ begin null; end $$;";
    out << "; call " << fn << "()";
    text = out.str();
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
    string idx = s->stmt_uid("sqlsmith_idx_re");
    string qualified_idx = tab->schema + "." + idx;
    ostringstream out;
    out << "create index " << idx << " on " << tab->ident() << " ("
        << s->schema->generator->render_column_name(col->name)
        << "); reindex index " << qualified_idx;
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_sequence_stmt : prod {
  string text;
  alter_sequence_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string seq = s->stmt_uid("sqlsmith_seq_alt");
    ostringstream out;
    out << "create sequence " << seq << "; alter sequence " << seq;
    switch (d6() % 3) {
    case 0: out << " " << s->schema->generator->sequence_restart_clause(); break;
    case 1: out << " increment by 2"; break;
    default: out << " minvalue 1 maxvalue 500"; break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};


struct transaction_stmt : prod {
  string text;
  transaction_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string sp = s->stmt_uid("sqlsmith_sp");
    switch (d6() % 4) {
    case 0:
      text = "savepoint " + sp;
      break;
    case 1:
      text = "savepoint " + sp + "; release savepoint " + sp;
      break;
    case 2:
      text = "savepoint " + sp + "; rollback to savepoint " + sp +
             "; release savepoint " + sp;
      break;
    default:
      text = "set transaction isolation level read committed";
      break;
    }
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
  name = s->stmt_uid("sqlsmith_cur");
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
  name = s->stmt_uid("sqlsmith_cur");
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
  name = s->stmt_uid("sqlsmith_cur");
  query = make_shared<query_spec>(this, s);
}

struct execute_prepared_stmt : prod {
  string name;
  static long seq;
  long id;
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
  id = seq++;
  name = "sqlsmith_prep_" + to_string(id);
  query = make_shared<query_spec>(this, s);
}

long execute_prepared_stmt::seq;

struct rename_stmt : prod {
  string text;
  rename_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string old_name = s->stmt_uid("sqlsmith_ren");
    string new_name = s->stmt_uid("sqlsmith_ren2");
    ostringstream out;
    out << "create table " << old_name << " (a integer, b text);";
    if (d6() > 3)
      out << " alter table " << old_name << " rename to " << new_name;
    else
      out << " alter table " << old_name << " rename column a to a2";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_domain_stmt : prod {
  string text;
  alter_domain_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string dom = s->stmt_uid("sqlsmith_dom_alt");
    string ck = s->stmt_uid("sqlsmith_dom_ck");
    ostringstream out;
    out << "create domain " << dom
        << " as integer check (value > -1000000);";
    switch (d6() % 3) {
    case 0:
      out << " alter domain " << dom << " set default 1";
      break;
    case 1:
      out << " alter domain " << dom << " add constraint " << ck
          << " check (value > -100); alter domain " << dom
          << " drop constraint " << ck;
      break;
    default:
      out << " alter domain " << dom << " set not null; alter domain "
          << dom << " drop not null";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_enum_stmt : prod {
  string text;
  alter_enum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string en = s->stmt_uid("sqlsmith_enum_alt");
    ostringstream out;
    out << "create type " << en << " as enum ('a', 'b');";
    if (d6() > 3)
      out << " alter type " << en << " rename value 'a' to 'aa'";
    else
      out << " alter type " << en << " add value 'c'";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_composite_type_stmt : prod {
  string text;
  alter_composite_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string t = s->stmt_uid("sqlsmith_comp_alt");
    ostringstream out;
    out << "create type " << t << " as (a integer); alter type " << t;
    if (d6() > 3)
      out << " alter attribute a type bigint";
    else
      out << " add attribute b text";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_function_stmt : prod {
  string text;
  alter_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string fn = s->stmt_uid("sqlsmith_fn_alt");
    ostringstream out;
    out << "create function " << fn
        << "(x integer) returns integer language sql as $$ select x $$;"
        << " alter function " << fn << "(integer) ";
    switch (d6() % 3) {
    case 0:
      out << "strict";
      break;
    case 1:
      out << "immutable";
      break;
    default:
      out << "cost 100";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct drop_function_stmt : prod {
  string text;
  drop_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string fn = s->stmt_uid("sqlsmith_fn_drop");
    ostringstream out;
    out << "create function " << fn
        << "(x integer) returns integer language sql as $$ select x $$;"
        << " drop function " << fn << "(integer)";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct drop_aggregate_stmt : prod {
  string text;
  drop_aggregate_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string sf = s->stmt_uid("sqlsmith_ag_sf");
    string ag = s->stmt_uid("sqlsmith_ag");
    ostringstream out;
    out << "create function " << sf
        << "(x integer, y integer) returns integer language sql as $$ select x + y $$;"
        << " create aggregate " << ag
        << "(integer) (sfunc = " << sf
        << ", stype = integer, initcond = '0');"
        << " drop aggregate " << ag << "(integer);"
        << " drop function " << sf << "(integer, integer)";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_rule_stmt : prod {
  string text;
  create_rule_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    string rule = s->stmt_uid("sqlsmith_rule");
    ostringstream out;
    out << "create rule " << rule << " as on insert to " << tab->ident()
        << " do instead nothing";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_policy_stmt : prod {
  string text;
  alter_policy_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    string pol = s->stmt_uid("sqlsmith_pol_alt");
    ostringstream out;
    out << "create policy " << pol << " on " << tab->ident()
        << " for select to public using (true);"
        << " alter policy " << pol << " on " << tab->ident()
        << " to public using (true);"
        << " drop policy " << pol << " on " << tab->ident();
    text = out.str();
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
    string st = s->stmt_uid("sqlsmith_stats_alt");
    ostringstream out;
    out << "create statistics " << st << " (ndistinct) on "
        << s->schema->generator->render_column_name(tab->columns()[0].name)
        << ", "
        << s->schema->generator->render_column_name(tab->columns()[1].name)
        << " from " << tab->ident()
        << "; alter statistics " << st << " set statistics 50"
        << "; drop statistics " << st;
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_owner_stmt : prod {
  string text;
  alter_owner_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string obj = s->stmt_uid("sqlsmith_owner");
    ostringstream out;
    out << "create table " << obj << " (c integer);"
        << " alter table " << obj << " owner to current_user";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_object_schema_stmt : prod {
  string text;
  alter_object_schema_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string s1 = s->stmt_uid("sqlsmith_ns1");
    string s2 = s->stmt_uid("sqlsmith_ns2");
    ostringstream out;
    out << "create schema " << s1 << "; create schema " << s2
        << "; create table " << s1 << ".t(c integer)"
        << "; alter table " << s1 << ".t set schema " << s2;
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_default_privileges_stmt : prod {
  string text;
  alter_default_privileges_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (d6() > 2)
      text = "alter default privileges in schema public "
             "grant select on tables to public";
    else
      text = "alter default privileges in schema public "
             "revoke select on tables from public";
  }
  virtual void out(ostream &out) { out << text; }
};

struct text_stmt : prod {
  string text;
  text_stmt(prod *p, struct scope *s, const string &t) : prod(p), text(t) {
    scope = s;
  }
  virtual void out(ostream &out) { out << text; }
};

shared_ptr<prod> make_text_stmt(struct scope *s, const string &text)
{
  return make_shared<text_stmt>((prod *)0, s, text);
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
      "CREATE ROLE ... NOLOGIN (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_role");
        return make_text_stmt(s, "create role " + r + " nologin");
      } },
    { "create_user", "CreateUserStmt",
      "CREATE USER (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_user");
        return make_text_stmt(s, "create user " + r);
      } },
    { "create_group", "CreateGroupStmt",
      "CREATE GROUP (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_grp");
        return make_text_stmt(s, "create group " + r);
      } },
    { "alter_role", "AlterRoleStmt",
      "CREATE ROLE + ALTER ROLE ... CONNECTION LIMIT",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_role_alt");
        return make_text_stmt(s, "create role " + r +
                              "; alter role " + r + " connection limit 5");
      } },
    { "alter_role_set", "AlterRoleSetStmt",
      "CREATE ROLE + ALTER ROLE ... SET statement_timeout",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_role_set");
        return make_text_stmt(s, "create role " + r +
                              "; alter role " + r +
                              " set statement_timeout to 1000");
      } },
    { "alter_group", "AlterGroupStmt",
      "CREATE ROLE/GROUP + ALTER GROUP ... ADD USER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_member");
        string g = s->stmt_uid("sqlsmith_group");
        return make_text_stmt(s, "create role " + r + "; create group " + g +
                              "; alter group " + g + " add user " + r);
      } },
    { "drop_role", "DropRoleStmt",
      "CREATE ROLE + DROP ROLE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_role_drop");
        return make_text_stmt(s, "create role " + r + "; drop role " + r);
      } },
    { "grant_role", "GrantRoleStmt",
      "CREATE ROLE x2 + GRANT role TO role [WITH ADMIN OPTION]",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r1 = s->stmt_uid("sqlsmith_grantor");
        string r2 = s->stmt_uid("sqlsmith_grantee");
        string sql = "create role " + r1 + "; create role " + r2 +
                     "; grant " + r1 + " to " + r2;
        if (d6() > 3)
          sql += " with admin option";
        return make_text_stmt(s, sql);
      } },
    { "revoke_role", "RevokeRoleStmt",
      "CREATE ROLE x2 + GRANT role + REVOKE role FROM role",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r1 = s->stmt_uid("sqlsmith_revoker");
        string r2 = s->stmt_uid("sqlsmith_revokee");
        return make_text_stmt(s, "create role " + r1 + "; create role " + r2 +
                              "; grant " + r1 + " to " + r2 +
                              "; revoke " + r1 + " from " + r2);
      } },
    { "reassign_owned", "ReassignOwnedStmt",
      "CREATE ROLE + table owner + REASSIGN OWNED BY role TO CURRENT_USER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_owned_role");
        string t = s->stmt_uid("sqlsmith_owned_tbl");
        return make_text_stmt(s, "create role " + r + "; create table " + t +
                              " (a integer); alter table " + t + " owner to " +
                              r + "; reassign owned by " + r +
                              " to current_user");
      } },
    { "alter_collation", "AlterCollationStmt",
      "CREATE COLLATION + ALTER COLLATION ... REFRESH VERSION",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = s->stmt_uid("sqlsmith_coll");
        return make_text_stmt(s, "create collation " + c +
                              " (provider = libc, locale = 'C')"
                              "; alter collation " + c + " refresh version");
      } },
    { "create_cast", "CreateCastStmt",
      "CREATE DOMAIN x2 + CREATE CAST ... WITH INOUT [AS ASSIGNMENT|IMPLICIT]",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string d1 = s->stmt_uid("sqlsmith_cast_src");
        string d2 = s->stmt_uid("sqlsmith_cast_dst");
        string sql = "create domain " + d1 + " as text; create domain " + d2 +
                     " as text; create cast (" + d1 + " as " + d2 +
                     ") with inout";
        switch (d6() % 3) {
        case 1: sql += " as assignment"; break;
        case 2: sql += " as implicit"; break;
        default: break;
        }
        return make_text_stmt(s, sql);
      } },
    { "drop_cast", "DropCastStmt",
      "CREATE DOMAIN x2 + CREATE CAST + DROP CAST",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string d1 = s->stmt_uid("sqlsmith_dropcast_src");
        string d2 = s->stmt_uid("sqlsmith_dropcast_dst");
        return make_text_stmt(s, "create domain " + d1 +
                              " as text; create domain " + d2 +
                              " as text; create cast (" + d1 + " as " + d2 +
                              ") with inout; drop cast (" + d1 + " as " + d2 +
                              ")");
      } },
    { "create_opfamily", "CreateOpFamilyStmt",
      "CREATE OPERATOR FAMILY ... USING btree",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_opfam");
        return make_text_stmt(s, "create operator family " + f + " using btree");
      } },
    { "alter_opfamily", "AlterOpFamilyStmt",
      "CREATE OPERATOR FAMILY + ALTER ... ADD/DROP OPERATOR",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_opfam_alt");
        string sql = "create operator family " + f +
                     " using btree; alter operator family " + f +
                     " using btree add operator 1 < (text, text)";
        if (d6() > 3)
          sql += "; alter operator family " + f +
                 " using btree drop operator 1 (text, text)";
        return make_text_stmt(s, sql);
      } },
    { "drop_opfamily", "DropOpFamilyStmt",
      "CREATE OPERATOR FAMILY + DROP OPERATOR FAMILY",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_opfam_drop");
        return make_text_stmt(s, "create operator family " + f +
                              " using btree; drop operator family " + f +
                              " using btree");
      } },
    { "create_opclass", "CreateOpClassStmt",
      "CREATE OPERATOR CLASS FOR TYPE text USING btree (operator/function)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = s->stmt_uid("sqlsmith_opcls");
        return make_text_stmt(s, "create operator class " + c +
                              " for type text using btree as operator 1 <, "
                              "function 1 bttextcmp(text, text)");
      } },
    { "drop_opclass", "DropOpClassStmt",
      "CREATE OPERATOR CLASS + DROP OPERATOR CLASS",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = s->stmt_uid("sqlsmith_opcls_drop");
        string sql = "create operator class " + c +
                     " for type text using btree as operator 1 <, "
                     "function 1 bttextcmp(text, text); drop operator class " +
                     c + " using btree";
        return make_text_stmt(s, sql);
      } },
    { "alter_operator", "AlterOperatorStmt",
      "CREATE FUNCTION + CREATE OPERATOR + ALTER OPERATOR SET (RESTRICT)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_opfn_alt");
        return make_text_stmt(s, "create function " + fn +
                              "(a integer, b integer) returns boolean "
                              "language sql immutable as $$ select $1 < $2 $$; "
                              "create operator #?# (leftarg = integer, "
                              "rightarg = integer, function = " + fn + "); "
                              "alter operator #?# (integer, integer) "
                              "set (restrict = eqsel)");
      } },
    { "remove_oper", "RemoveOperStmt",
      "CREATE FUNCTION + CREATE OPERATOR + DROP OPERATOR",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_opfn_drop");
        return make_text_stmt(s, "create function " + fn +
                              "(a integer, b integer) returns boolean "
                              "language sql immutable as $$ select $1 < $2 $$; "
                              "create operator #?# (leftarg = integer, "
                              "rightarg = integer, function = " + fn + "); "
                              "drop operator #?# (integer, integer)");
      } },
    { "create_plang", "CreatePLangStmt",
      "CREATE LANGUAGE ... HANDLER/INLINE/VALIDATOR",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string l = s->stmt_uid("sqlsmith_lang");
        return make_text_stmt(s, "create language " + l +
                              " handler plpgsql_call_handler "
                              "inline plpgsql_inline_handler "
                              "validator plpgsql_validator");
      } },
    { "create_event_trig", "CreateEventTrigStmt",
      "CREATE FUNCTION + CREATE EVENT TRIGGER ON ddl_command_end",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_evfn");
        string trg = s->stmt_uid("sqlsmith_evtrg");
        return make_text_stmt(s, "create function " + fn +
                              "() returns event_trigger language plpgsql "
                              "as $$ begin return; end $$; "
                              "create event trigger " + trg +
                              " on ddl_command_end execute function " + fn +
                              "()");
      } },
    { "alter_event_trig", "AlterEventTrigStmt",
      "CREATE EVENT TRIGGER + ALTER EVENT TRIGGER ... DISABLE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_evfn_alt");
        string trg = s->stmt_uid("sqlsmith_evtrg_alt");
        return make_text_stmt(s, "create function " + fn +
                              "() returns event_trigger language plpgsql "
                              "as $$ begin return; end $$; "
                              "create event trigger " + trg +
                              " on ddl_command_end execute function " + fn +
                              "(); alter event trigger " + trg + " disable");
      } },
    { "create_publication", "CreatePublicationStmt",
      "CREATE PUBLICATION or CREATE PUBLICATION ... FOR ALL TABLES",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string p = s->stmt_uid("sqlsmith_pub");
        if (d6() > 3)
          return make_text_stmt(s, "create publication " + p +
                                " for all tables");
        return make_text_stmt(s, "create publication " + p);
      } },
    { "alter_publication", "AlterPublicationStmt",
      "CREATE PUBLICATION + ALTER PUBLICATION SET (publish = 'insert')",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string p = s->stmt_uid("sqlsmith_pub_alt");
        return make_text_stmt(s, "create publication " + p +
                              "; alter publication " + p +
                              " set (publish = 'insert')");
      } },
    { "create_am", "CreateAmStmt",
      "CREATE ACCESS METHOD TYPE TABLE/INDEX HANDLER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string am = s->stmt_uid("sqlsmith_am");
        if (d6() > 3)
          return make_text_stmt(s, "create access method " + am +
                                " type index handler bthandler");
        return make_text_stmt(s, "create access method " + am +
                              " type table handler heap_tableam_handler");
      } },
    { "alter_object_depends", "AlterObjectDependsStmt",
      "CREATE FUNCTION + ALTER FUNCTION ... DEPENDS ON EXTENSION plpgsql",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_depfn");
        return make_text_stmt(s, "create function " + fn +
                              "() returns integer language sql "
                              "as $$ select 1 $$; alter function " + fn +
                              "() depends on extension plpgsql");
      } },
    { "alter_tsdictionary", "AlterTSDictionaryStmt",
      "CREATE TEXT SEARCH DICTIONARY + ALTER TEXT SEARCH DICTIONARY",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string d = s->stmt_uid("sqlsmith_tsdict");
        return make_text_stmt(s, "create text search dictionary " + d +
                              " (template = snowball, language = english, "
                              "stopwords = english); alter text search "
                              "dictionary " + d + " (stopwords = 'english')");
      } },
    { "alter_tsconfiguration", "AlterTSConfigurationStmt",
      "CREATE TEXT SEARCH CONFIGURATION + ALTER MAPPING",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = s->stmt_uid("sqlsmith_tscfg");
        return make_text_stmt(s, "create text search configuration " + c +
                              " (copy = pg_catalog.english); alter text "
                              "search configuration " + c +
                              " alter mapping for asciiword with simple");
      } },
    { "create_conversion", "CreateConversionStmt",
      "CREATE CONVERSION FOR 'EUC_CN' TO 'UTF8' FROM pg_catalog.euc_cn_to_utf8",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string c = s->stmt_uid("sqlsmith_conv");
        return make_text_stmt(s, "create conversion " + c +
                              " for 'EUC_CN' to 'UTF8' from "
                              "pg_catalog.euc_cn_to_utf8");
      } },
    { "checkpoint", "CheckPointStmt",
      "CHECKPOINT on the disposable test cluster",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "checkpoint");
      } },
    { "load_library", "LoadStmt",
      "LOAD 'plpgsql'",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "load 'plpgsql'");
      } },
    { "create_extension", "CreateExtensionStmt",
      "CREATE EXTENSION IF NOT EXISTS plpgsql",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "create extension if not exists plpgsql");
      } },
    { "alter_extension", "AlterExtensionStmt",
      "CREATE EXTENSION + ALTER EXTENSION plpgsql UPDATE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "create extension if not exists plpgsql; "
                              "alter extension plpgsql update");
      } },
    { "alter_extension_contents", "AlterExtensionContentsStmt",
      "CREATE TABLE + ALTER EXTENSION plpgsql ADD TABLE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string t = s->stmt_uid("sqlsmith_ext_tbl");
        return make_text_stmt(s, "create extension if not exists plpgsql; "
                              "create table public." + t + " (a integer); "
                              "alter extension plpgsql add table public." + t);
      } },
    { "create_fdw", "CreateFdwStmt",
      "CREATE FOREIGN DATA WRAPPER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_fdw");
        return make_text_stmt(s, "create foreign data wrapper " + f);
      } },
    { "alter_fdw", "AlterFdwStmt",
      "CREATE FOREIGN DATA WRAPPER + ALTER ... OPTIONS (ADD ...)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_fdw_alt");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; alter foreign data wrapper " + f +
                              " options (add x '1')");
      } },
    { "create_foreign_server", "CreateForeignServerStmt",
      "CREATE FOREIGN DATA WRAPPER + CREATE SERVER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_srv_fdw");
        string srv = s->stmt_uid("sqlsmith_srv");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; create server " + srv +
                              " foreign data wrapper " + f);
      } },
    { "alter_foreign_server", "AlterForeignServerStmt",
      "CREATE SERVER + ALTER SERVER OPTIONS (ADD ...)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_asrv_fdw");
        string srv = s->stmt_uid("sqlsmith_asrv");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; create server " + srv +
                              " foreign data wrapper " + f +
                              "; alter server " + srv + " options (add x '1')");
      } },
    { "create_foreign_table", "CreateForeignTableStmt",
      "CREATE FOREIGN DATA WRAPPER + SERVER + FOREIGN TABLE",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_ft_fdw");
        string srv = s->stmt_uid("sqlsmith_ft_srv");
        string t = s->stmt_uid("sqlsmith_ft");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; create server " + srv +
                              " foreign data wrapper " + f +
                              "; create foreign table public." + t +
                              " (a integer) server " + srv);
      } },
    { "create_user_mapping", "CreateUserMappingStmt",
      "CREATE SERVER + CREATE USER MAPPING FOR CURRENT_USER",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_um_fdw");
        string srv = s->stmt_uid("sqlsmith_um_srv");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; create server " + srv +
                              " foreign data wrapper " + f +
                              "; create user mapping for current_user server " + srv);
      } },
    { "alter_user_mapping", "AlterUserMappingStmt",
      "CREATE USER MAPPING + ALTER USER MAPPING OPTIONS (ADD ...)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_aum_fdw");
        string srv = s->stmt_uid("sqlsmith_aum_srv");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; create server " + srv +
                              " foreign data wrapper " + f +
                              "; create user mapping for current_user server " + srv +
                              "; alter user mapping for current_user server " + srv +
                              " options (add x '1')");
      } },
    { "drop_user_mapping", "DropUserMappingStmt",
      "CREATE USER MAPPING + DROP USER MAPPING",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string f = s->stmt_uid("sqlsmith_dum_fdw");
        string srv = s->stmt_uid("sqlsmith_dum_srv");
        return make_text_stmt(s, "create foreign data wrapper " + f +
                              "; create server " + srv +
                              " foreign data wrapper " + f +
                              "; create user mapping for current_user server " + srv +
                              "; drop user mapping for current_user server " + srv);
      } },
    { "drop_owned", "DropOwnedStmt",
      "CREATE ROLE + owned table + DROP OWNED BY role",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = s->stmt_uid("sqlsmith_drop_owned_role");
        string t = s->stmt_uid("sqlsmith_drop_owned_tbl");
        return make_text_stmt(s, "create role " + r +
                              "; create table public." + t +
                              " (a integer); alter table public." + t +
                              " owner to " + r + "; drop owned by " + r);
      } },
    { "alter_database", "AlterDatabaseStmt",
      "ALTER DATABASE template1 WITH CONNECTION LIMIT",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "alter database template1 with connection limit 5");
      } },
    { "alter_database_set", "AlterDatabaseSetStmt",
      "ALTER DATABASE template1 SET search_path",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "alter database template1 set search_path to public");
      } },
    { "alter_tablespace", "AlterTblSpcStmt",
      "ALTER TABLESPACE pg_default SET (random_page_cost = 1)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s,
                              "alter tablespace pg_default set (random_page_cost = 1)");
      } },
    { "alter_type_set", "AlterTypeStmt",
      "ALTER TYPE pg_catalog.int4 SET (SEND, RECEIVE)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "alter type pg_catalog.int4 set "
                              "(send = pg_catalog.int4send, "
                              "receive = pg_catalog.int4recv)");
      } },
    { "vacuum", "VacuumStmt",
      "VACUUM table (executed outside a transaction block)",
      1, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<vacuum_stmt>((prod *)0, s); } },
    { "cluster", "ClusterStmt",
      "CREATE TABLE + INDEX + CLUSTER table USING index (PostgreSQL only)",
      1, true, available_pg_only,
      [](struct scope *s) -> shared_ptr<prod> {
        string t = s->stmt_uid("sqlsmith_cluster_tbl");
        string idx = s->stmt_uid("sqlsmith_cluster_idx");
        return make_text_stmt(s, "create table " + t +
                              " (a integer); create index " + idx +
                              " on " + t + " (a); cluster " + t +
                              " using " + idx);
      } },
    { "alter_subscription", "AlterSubscriptionStmt",
      "CREATE SUBSCRIPTION ... WITH (connect = false) + ALTER SUBSCRIPTION",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string sub = s->stmt_uid("sqlsmith_sub_alt");
        string pub = s->stmt_uid("sqlsmith_pub_alt");
        string sql = "create subscription " + sub +
                     " connection 'host=127.0.0.1 port=1 dbname=postgres'"
                     " publication " + pub +
                     " with (connect = false); alter subscription " + sub;
        switch (d6() % 3) {
        case 0: sql += " set (synchronous_commit = off)"; break;
        case 1: sql += " set (slot_name = none)"; break;
        default:
          sql += " connection 'host=127.0.0.1 port=2 dbname=postgres'";
          break;
        }
        return make_text_stmt(s, sql);
      } },
    { "alter_system", "AlterSystemStmt",
      "ALTER SYSTEM RESET work_mem (autocommit on the disposable test cluster)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "alter system reset work_mem");
      } },
    { "copy", "CopyStmt",
      "COPY (SELECT 1) TO STDOUT (libpq COPY OUT stream is drained)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "copy (select 1) to stdout");
      } },
    { "create_assertion", "CreateAssertionStmt",
      "CREATE ASSERTION (syntax registered; PostgreSQL reports not yet implemented)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "create assertion " +
                              s->stmt_uid("sqlsmith_assertion") +
                              " check (true)");
      } },
    { "create_subscription", "CreateSubscriptionStmt",
      "CREATE SUBSCRIPTION ... WITH (connect = false, create_slot = false, enabled = false)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string sub = s->stmt_uid("sqlsmith_sub");
        string pub = s->stmt_uid("sqlsmith_pub_sub");
        return make_text_stmt(s, "create subscription " + sub +
                              " connection 'host=127.0.0.1 port=1 dbname=postgres'"
                              " publication " + pub +
                              " with (connect = false, create_slot = false, "
                              "enabled = false)");
      } },
    { "create_tablespace", "CreateTableSpaceStmt",
      "CREATE TABLESPACE (syntax registered; needs a pre-provisioned empty directory)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "create tablespace " +
                              s->stmt_uid("sqlsmith_ts") +
                              " location '/tmp/sqlsmith_ts'");
      } },
    { "create_transform", "CreateTransformStmt",
      "CREATE FUNCTION internal IMMUTABLE + CREATE TRANSFORM ... FROM SQL",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_tf_fn");
        return make_text_stmt(s, "create function " + fn +
                              "(internal) returns internal language internal "
                              "immutable as 'int4send'; create transform for int4 "
                              "language plpgsql (from sql with function " + fn +
                              "(internal))");
      } },
    { "createdb", "CreatedbStmt",
      "CREATE DATABASE followed by DROP DATABASE (autocommit pair)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string db = s->stmt_uid("sqlsmith_db");
        return make_text_stmt(s, "create database " + db +
                              "; drop database " + db);
      } },
    { "drop_subscription", "DropSubscriptionStmt",
      "CREATE SUBSCRIPTION with slot_name=NONE + DROP SUBSCRIPTION",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string sub = s->stmt_uid("sqlsmith_sub_drop");
        string pub = s->stmt_uid("sqlsmith_pub_drop");
        return make_text_stmt(s, "create subscription " + sub +
                              " connection 'host=/nonexistent' publication " +
                              pub + " with (connect = false, enabled = false, "
                              "create_slot = false, slot_name = NONE); "
                              "drop subscription " + sub);
      } },
    { "drop_tablespace", "DropTableSpaceStmt",
      "DROP TABLESPACE IF EXISTS (autocommit no-op)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "drop tablespace if exists " +
                              s->stmt_uid("sqlsmith_ts_drop"));
      } },
    { "drop_transform", "DropTransformStmt",
      "CREATE FUNCTION + CREATE TRANSFORM + DROP TRANSFORM",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string fn = s->stmt_uid("sqlsmith_tf_drop_fn");
        return make_text_stmt(s, "create function " + fn +
                              "(internal) returns internal language internal "
                              "immutable as 'int4send'; create transform for int4 "
                              "language plpgsql (from sql with function " + fn +
                              "(internal)); drop transform for int4 language plpgsql");
      } },
    { "dropdb", "DropdbStmt",
      "CREATE DATABASE + DROP DATABASE WITH (FORCE) (autocommit)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string db = s->stmt_uid("sqlsmith_db_drop");
        return make_text_stmt(s, "create database " + db +
                              "; drop database " + db + " with (force)");
      } },
    { "import_foreign_schema", "ImportForeignSchemaStmt",
      "IMPORT FOREIGN SCHEMA (syntax registered; needs a configured FDW handler)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s, "import foreign schema public from server " +
                              s->stmt_uid("sqlsmith_fdw_srv") +
                              " into public");
      } },
    { "sec_label", "SecLabelStmt",
      "SECURITY LABEL (syntax registered; no security label provider is loaded)",
      1, true, available_syntax_only,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_text_stmt(s,
                              "security label on database postgres is 'sqlsmith'");
      } }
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
        return make_text_stmt(s, "repack " + t->ident());
      } },
    { "wait", "WaitStmt",
      "WAIT FOR LSN with primary_flush/standby_replay completion mode",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        const char *mode = (s->schema && s->schema->in_recovery)
          ? "standby_replay" : "primary_flush";
        return make_text_stmt(s, "wait for lsn '0/0' with (mode " +
                              string(mode) +
                              ", timeout 1000, no_throw true)");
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