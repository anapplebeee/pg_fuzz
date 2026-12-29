/// @file
/// @brief Native C++ grammar extensions and unified statement registry.
///
/// All new statement families live in the SQLsmith C++ statement tree and are
/// dispatched from statement_factory() through statement_families().

#include <algorithm>
#include <cassert>
#include <cctype>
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
#include "opengauss.hh"
#include "keyword_manifest.hh"
#include "schema.hh"
#include "expr.hh"
#include "pg_builtin.hh"
#include "prod.hh"
#include "scenario_prods.hh"
#include "skip_filter.hh"
#include "query_budget.hh"
#include "family_scheduler.hh"

using namespace std;

// Registered in the coverage table for grammar completeness, but not emitted
// into live runs because the server lacks the required feature or fixture.
bool available_syntax_only(struct scope *) { return false; }

static bool parser_syntax_check_mode = false;
static bool parser_only_generation_mode = false;

void set_parser_syntax_check_active(bool active, bool parser_only)
{
  parser_syntax_check_mode = active;
  parser_only_generation_mode = active && parser_only;
}

bool parser_syntax_check_active() { return parser_syntax_check_mode; }
bool parser_only_generation_active() { return parser_only_generation_mode; }

namespace {

namespace gt = grammar_tree;

sqltype *pick_ddl_type(prod *p)
{
  auto types = p->scope->schema->common_types();
  if (types.empty())
    return p->scope->schema->inttype;
  return random_pick(types);
}

/// Disposable table used as the target of a DDL CREATE statement in
/// test_doing.  DDL-created objects do not exist in the system catalog yet,
/// so their table/column names are generated here instead of being selected
/// from pg_class/pg_attribute.  Column types still come from the live type
/// catalog via pick_ddl_type().  The table is created in the same statement
/// (and transaction) as the DDL that targets it, so no catalog fixture or
/// persistent side effect is required.
struct random_ddl_table {
  string name;
  vector<string> columns;
  string create_sql;
};

random_ddl_table make_random_ddl_table(prod *p, int min_cols, int max_cols,
                                        const string &prefix)
{
  random_ddl_table tab;
  tab.name = gt::identifier(prefix);
  int count = gt::random_int(min_cols, max_cols);
  vector<gt::node_ptr> col_nodes;
  for (int i = 0; i < count; ++i) {
    string cname = gt::identifier("c" + to_string(i), 55);
    tab.columns.push_back(cname);
    sqltype *type = pick_ddl_type(p);
    col_nodes.push_back(gt::seq({
      gt::text(cname), gt::text(" "), gt::text(type->name),
      gt::optional(gt::text(" not null"), 45),
    }));
  }
  vector<gt::node_ptr> parts = {
    gt::text("create table "), gt::text(tab.name), gt::text(" ("),
  };
  for (size_t i = 0; i < col_nodes.size(); ++i) {
    if (i)
      parts.push_back(gt::text(", "));
    parts.push_back(col_nodes[i]);
  }
  parts.push_back(gt::text(")"));
  tab.create_sql = gt::render(gt::seq(std::move(parts)));
  return tab;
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

bool catalog_identifier_safe(const string &name)
{
  if (name.empty())
    return false;
  if (!(isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_'))
    return false;
  for (char ch : name)
    if (!(isalnum(static_cast<unsigned char>(ch)) || ch == '_'))
      return false;
  return true;
}

string pick_catalog_from(vector<string> &values, const string &fallback,
                         bool user_schema = false)
{
  vector<string> candidates;
  for (const auto &value : values) {
    if (!catalog_identifier_safe(value))
      continue;
    if (user_schema && (value == "pg_catalog" || value == "sys" ||
                        value == "information_schema" ||
                        value.rfind("pg_toast", 0) == 0))
      continue;
    candidates.push_back(value);
  }
  if (candidates.empty())
    return fallback;
  return random_pick(candidates);
}

string pick_catalog_schema(struct scope *s, bool user_schema = true)
{
  if (!s || !s->schema)
    return "public";
  if (user_schema) {
    string picked = pick_catalog_from(s->schema->catalog_schemas, "",
                                      true);
    if (!picked.empty())
      return picked;
  }
  return pick_catalog_from(s->schema->catalog_schemas, "public", false);
}

/// Target schema for disposable schema-qualified DDL generated by grammar
/// families.  Use the pre_test isolation schema when available so post_test
/// cleanup can drop it with CASCADE; otherwise fall back to a safe schema from
/// pg_namespace (preferring public when present).
string ddl_target_schema(struct scope *s)
{
  if (s && s->schema && !s->schema->active_test_schema.empty())
    return s->schema->active_test_schema;
  if (s && s->schema) {
    const auto &schemas = s->schema->catalog_schemas;
    if (std::find(schemas.begin(), schemas.end(), "public") != schemas.end())
      return "public";
    string picked = pick_catalog_schema(s, true);
    if (!picked.empty() && picked != "public")
      return picked;
  }
  return "public";
}

string pick_catalog_database(struct scope *s)
{
  if (!s || !s->schema)
    return "postgres";
  return pick_catalog_from(s->schema->catalog_databases, "postgres");
}

string pick_catalog_tablespace(struct scope *s)
{
  if (!s || !s->schema)
    return "pg_default";
  return pick_catalog_from(s->schema->catalog_tablespaces, "pg_default");
}

string pick_catalog_role(struct scope *s)
{
  if (!s || !s->schema)
    return "current_user";
  return pick_catalog_from(s->schema->catalog_roles, "current_user");
}

/// Return a syntactically valid role identifier for dialects (openGauss) whose
/// ROLE positions accept a RoleId but not PostgreSQL's CURRENT_USER /
/// SESSION_USER / CURRENT_ROLE keywords.
string role_spec_identifier(struct scope *s)
{
  string role = pick_catalog_role(s);
  if (role == "current_user" || role == "session_user" ||
      role == "current_role")
    return "public";
  return role;
}

/// Pick a role reference for gram.y ROLE positions.  PostgreSQL-like dialects
/// keep the original keyword choices; openGauss uses a catalog-backed RoleId
/// identifier (optionally mixing public where the statement allows it).
string role_token(struct scope *s, const vector<const char *> &pg_choices,
                  bool allow_public)
{
  if (s && s->schema && s->schema->generator &&
      !s->schema->generator->allow_role_spec_keywords()) {
    if (allow_public && gt::probability(50))
      return "public";
    return role_spec_identifier(s);
  }
  vector<gt::node_ptr> choices;
  for (const char *c : pg_choices)
    choices.push_back(gt::text(c));
  return gt::render(gt::choice(std::move(choices)));
}

string make_limit_clause(bool have_order, struct scope *s = nullptr)
{
  bool allow_with_ties =
      !(s && s->schema && s->schema->generator) ||
      s->schema->generator->allow_fetch_with_ties();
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
    if (have_order && allow_with_ties)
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
    text = render_grammar(gt::seq({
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
  if (query_budget::enabled() && !query_budget::can_add_relation(1))
    throw runtime_error("relation budget exhausted");
  auto &cands = scope->schema->set_routines;
  if (cands.empty())
    throw runtime_error("no set-returning function in catalog");
  auto integer_like = [](sqltype *t) {
    if (!t)
      return false;
    std::string name = schema::base_type_name(t->name);
    for (char &ch : name)
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return name == "int2" || name == "int4" || name == "int8" ||
           name == "smallint" || name == "integer" || name == "bigint";
  };
  vector<routine *> usable;
  for (auto &r : cands) {
    if (!r.restype || r.restype->pseudo)
      continue;
    bool ok = true;
    for (auto a : r.argtypes)
      if (!a || a->pseudo)
        ok = false;
    if (!ok)
      continue;
    // generate_series over a huge random integer range can emit millions of
    // rows and dominates execution time.  Keep integer variants only and feed
    // them a bounded range below instead of unbounded literals.
    bool is_generate_series = r.name == "generate_series" ||
        (r.name.size() > 15 &&
         r.name.compare(r.name.size() - 15, 15, "generate_series") == 0);
    if (is_generate_series) {
      for (auto a : r.argtypes)
        if (!integer_like(a))
          ok = false;
    }
    if (ok)
      usable.push_back(&r);
  }
  if (usable.empty())
    throw runtime_error("no usable set-returning function");
  proc = random_pick(usable);
  bool is_generate_series = proc->name == "generate_series" ||
      (proc->name.size() > 15 &&
       proc->name.compare(proc->name.size() - 15, 15, "generate_series") == 0);
  if (is_generate_series) {
    int maxrows = query_budget::enabled() ? query_budget::max_srf_rows() : 200;
    if (maxrows < 2)
      maxrows = 2;
    long start = 1 + static_cast<long>(d100() % maxrows);
    long span = 1 + static_cast<long>(d100() % std::max(1, maxrows - 1));
    for (std::size_t i = 0; i < proc->argtypes.size(); ++i) {
      long value = i == 0 ? start : (i == 1 ? start + span
                                             : 1 + static_cast<long>(d100() % 5));
      args.push_back(make_shared<literal_expr>(
          this, proc->argtypes[i], std::to_string(value)));
    }
  } else {
    for (auto argtype : proc->argtypes)
      args.push_back(make_shared<const_expr>(this, argtype));
  }
  query_budget::note_relation();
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
  if (query_budget::enabled() && !query_budget::can_add_relation(1))
    throw runtime_error("relation budget exhausted");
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
  query_budget::note_relation();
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
    limit_clause = make_limit_clause(!order_by.empty(), scope);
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
  text = render_grammar(gt::choice({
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
    tail += make_limit_clause(have_order, scope);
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
  text = render_grammar(gt::choice({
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
  text = render_grammar(gt::choice({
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
    tail += make_limit_clause(have_order, scope);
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
  text = render_grammar(gt::choice({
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
  text = render_grammar(gt::seq(std::move(parts)));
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
  text = render_grammar(gt::choice({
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
  text = render_grammar(gt::seq(std::move(parts)));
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
    c.name = gt::identifier("c" + to_string(i), 55);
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
  string table_name;
  string create_table_sql;
  string name;
  bool unique = false;
  string where_clause;
  vector<string> cols;
  create_index_stmt(prod *p, struct scope *s);
  virtual void out(ostream &out) {
    out << create_table_sql << "; create ";
    if (unique) out << "unique ";
    out << "index " << name << " on " << table_name << " (";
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
  random_ddl_table tab = make_random_ddl_table(this, 1, 3,
                                                "sqlsmith_idx_tbl");
  table_name = tab.name;
  create_table_sql = tab.create_sql;
  name = gt::identifier("sqlsmith_idx");
  unique = (d6() > 4);
  int n = 1 + (d6() % 2);
  static const char *dirs[] = { "", " asc", " desc" };
  static const char *nulls[] = { "", " nulls first", " nulls last" };
  vector<string> remaining = tab.columns;
  for (int i = 0; i < n && !remaining.empty(); ++i) {
    int pick = gt::random_int(0, static_cast<int>(remaining.size()) - 1);
    string cname = s->schema->generator->render_column_name(
        remaining[static_cast<size_t>(pick)]);
    remaining.erase(remaining.begin() + pick);
    string item = cname;
    item += dirs[d6() % 3];
    item += nulls[d6() % 3];
    cols.push_back(item);
  }
  if (d6() > 3) {
    int pick = gt::random_int(0, static_cast<int>(tab.columns.size()) - 1);
    where_clause =
        s->schema->generator->render_column_name(
            tab.columns[static_cast<size_t>(pick)]) + " is not null";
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
  if (kind == 0 || kind == 1) {
    string name = gt::identifier("sqlsmith_drop");
    string col = gt::identifier("c");
    if (kind == 0) {
      text = render_grammar(prefixed_drop("table", name,
        "create table " + name + " (" + col + " integer)"));
    } else {
      text = render_grammar(prefixed_drop("view", name,
        "create view " + name + " as select 1 as " + col));
    }
  } else if (kind == 2) {
    random_ddl_table tab = make_random_ddl_table(this, 1, 2,
                                                  "sqlsmith_drop_tbl");
    string idx = gt::identifier("sqlsmith_drop_idx");
    text = render_grammar(gt::seq({
      gt::text(tab.create_sql), gt::text("; create index "), gt::text(idx),
      gt::text(" on "), gt::text(tab.name), gt::text(" ("),
      gt::text(s->schema->generator->render_column_name(tab.columns[0])),
      gt::text("); drop index "), gt::optional(gt::text("if exists "), 35),
      gt::text(idx),
      gt::optional(gt::choice({ gt::text(" cascade"),
                                gt::text(" restrict") }), 45),
    }));
  } else {
    string name = gt::identifier("sqlsmith_drop");
    if (kind == 3) {
      text = render_grammar(prefixed_drop("sequence", name,
        "create sequence " + name));
    } else if (kind == 4) {
      text = render_grammar(prefixed_drop("schema", name,
        "create schema " + name));
    } else {
      string label = gt::identifier("v");
      text = render_grammar(prefixed_drop("type", name,
        "create type " + name + " as enum ('" + label + "')"));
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
  text = render_grammar(gt::seq({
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
    text = render_grammar(gt::seq({
      gt::text("create schema "), gt::text(gt::identifier("sqlsmith_schema")),
      gt::optional(gt::seq({
        gt::text(" authorization "),
        gt::text(role_token(s, { "current_user", "current_role",
                                 "session_user" }, false)),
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
    text = render_grammar(gt::seq({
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
    gt::text("schema " + pick_catalog_schema(s, false)),
    gt::text("database " + pick_catalog_database(s)),
  };
  if (!tab->columns().empty()) {
    column &col = random_pick(tab->columns());
    targets.push_back(gt::seq({ gt::text("column "), gt::text(tab->ident()),
                                gt::text("."), gt::text(col.name) }));
  }
  text = render_grammar(gt::seq({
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
  text = render_grammar(gt::choice({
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
  text = render_grammar(gt::choice(std::move(forms)));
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
  text = render_grammar(gt::seq({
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
    string value = pick.value;
    if (string(pick.name) == "search_path") {
      string picked_schema = pick_catalog_from(
          s->schema->catalog_schemas, "public", true);
      value = (string(pick.value) == "public")
          ? picked_schema : ("pg_catalog, " + picked_schema);
    }
    text = render_grammar(gt::seq({
      gt::text("set local "), gt::text(pick.name), gt::text(" "),
      gt::choice({ gt::text("to "), gt::text("= ") }),
      gt::text(value),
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
    text = render_grammar(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct lock_stmt : prod {
  string text;
  lock_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    text = render_grammar(gt::seq({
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
    bool allow_options =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_analyze_options();
    if (allow_options && d6() > 3) {
      parts.push_back(gt::text("("));
      parts.push_back(gt::choice(opt));
      parts.push_back(gt::text(") "));
    }
    parts.push_back(gt::text(tab->ident()));
    text = render_grammar(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct vacuum_stmt : prod {
  string text;
  vacuum_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    vector<gt::node_ptr> parts = { gt::text("vacuum ") };
    bool allow_disable_page_skipping =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_vacuum_disable_page_skipping();
    if (d6() > 3) {
      vector<gt::node_ptr> opt = {
        gt::text("analyze"), gt::text("verbose"), gt::text("freeze"),
        gt::text("full"),
      };
      if (allow_disable_page_skipping)
        opt.push_back(gt::text("disable_page_skipping"));
      parts.push_back(gt::text("("));
      parts.push_back(gt::choice(std::move(opt)));
      parts.push_back(gt::text(") "));
    }
    parts.push_back(gt::text(tab->ident()));
    text = render_grammar(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct privilege_stmt : prod {
  string text;
  privilege_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    table *tab = pick_user_base_table(s);
    bool grant = (d6() > 3);
    string target = role_token(s, { "public", "current_user",
                                    "session_user" }, true);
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
    text = render_grammar(gt::seq(std::move(parts)));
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
    bool oracle = s && s->schema && s->schema->generator &&
                  s->schema->generator->oracle_mode();
    text = render_grammar(gt::seq({
      gt::text("listen "), gt::text(chan),
      gt::optional(gt::seq({ gt::text("; notify "), gt::text(chan),
                             gt::optional(gt::seq({
                               gt::text(", "),
                               gt::text(gt::quoted_text(oracle ? 1 : 0, 12,
                                                         !oracle)),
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
    text = render_grammar(gt::choice({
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
    bool oracle = s && s->schema && s->schema->generator &&
                  s->schema->generator->oracle_mode();
    text = render_grammar(gt::seq({
      gt::optional(gt::seq({ gt::text("listen "), gt::text(chan),
                             gt::text("; ") }), 35),
      gt::text("notify "), gt::text(chan),
      gt::optional(gt::seq({
        gt::text(", "), gt::text(gt::quoted_text(oracle ? 1 : 0, 20, !oracle)),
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
    text = render_grammar(gt::choice({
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
    bool sequences_ok =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_discard_sequences();
    vector<gt::node_ptr> choices = {
      gt::text("plans"),
    };
    if (sequences_ok)
      choices.push_back(gt::text("sequences"));
    choices.push_back(gt::text("temp"));
    if (!sequences_ok)
      choices.push_back(gt::text("all"));
    text = render_grammar(gt::seq({
      gt::text("discard "),
      gt::choice(std::move(choices)),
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
    text = render_grammar(gt::seq({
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
    text = render_grammar(gt::choice({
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
    text = render_grammar(gt::seq({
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
    random_ddl_table tab = make_random_ddl_table(this, 1, 2,
                                                  "sqlsmith_pol_tbl");
    string tab_name = tab.name;
    string cname = s->schema->generator->render_column_name(tab.columns[0]);
    auto using_expr = [cname]() -> gt::node_ptr {
      return gt::choice({
        gt::text("true"), gt::text("false"),
        gt::seq({ gt::text(cname), gt::text(" is not null") }),
        gt::seq({ gt::text(cname), gt::text(" is null") }),
        gt::seq({ gt::text(cname), gt::text(" = "), gt::text(cname) }),
      });
    };
    bool allow_insert =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_insert_policy();
    int mode;
    if (allow_insert) {
      mode = d6() % 5;
    } else {
      static const int modes[] = { 0, 1, 3, 4 };
      mode = modes[d6() % 4];
    }
    vector<gt::node_ptr> parts = {
      gt::text(tab.create_sql + "; create policy "),
      gt::text(gt::identifier("sqlsmith_pol")),
      gt::text(" on "), gt::text(tab_name),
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
    text = render_grammar(gt::seq(std::move(parts)));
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
    with_no_data = (d6() > 3) &&
        (!(s && s->schema && s->schema->generator) ||
         s->schema->generator->allow_matview_with_no_data());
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
    bool allow_no_data =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_refresh_matview_with_no_data();
    gt::node_ptr refresh_clause = allow_no_data
      ? gt::optional(gt::seq({
          gt::text(" with "),
          gt::choice({ gt::text("no data"), gt::text("data") }),
        }), 40)
      : gt::optional(gt::seq({
          gt::text(" with "),
          gt::text("data"),
        }), 40);
    vector<gt::node_ptr> body = {
      gt::text("create materialized view "), gt::text(name),
      gt::text(" as "),
      gt::choice({ gt::text("select 1 as x"),
                   gt::text("select 1 as x, 2 as y"),
                   gt::text("select 1 as x where false") }),
      allow_no_data ? gt::optional(gt::text(" with no data"), 45)
                    : gt::seq({}),
      gt::text("; refresh materialized view "),
      gt::text(name),
      refresh_clause,
    };
    text = render_grammar(gt::seq(std::move(body)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_stats_stmt : prod {
  string text;
  create_stats_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    random_ddl_table tab = make_random_ddl_table(this, 2, 4,
                                                  "sqlsmith_stats_tbl");
    int ncol = static_cast<int>(tab.columns.size());
    int c0 = d6() % ncol;
    int c1 = (c0 + 1 + (d6() % (ncol - 1))) % ncol;
    text = render_grammar(gt::seq({
      gt::text(tab.create_sql + "; create statistics "),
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
          tab.columns[static_cast<size_t>(c0)])),
      gt::text(", "),
      gt::text(s->schema->generator->render_column_name(
          tab.columns[static_cast<size_t>(c1)])),
      gt::text(" from "), gt::text(tab.name),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct create_trigger_stmt : prod {
  string text;
  create_trigger_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    random_ddl_table tab = make_random_ddl_table(this, 1, 2,
                                                  "sqlsmith_trg_tbl");
    string fn = gt::identifier("sqlsmith_trg_fn");
    string trg = gt::identifier("sqlsmith_trg");
    bool allow_or_replace =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_trigger_or_replace();
    text = render_grammar(gt::seq({
      gt::text(tab.create_sql + "; create "),
      gt::optional(gt::text("or replace "), allow_or_replace ? 45 : 0),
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
      gt::text(" on "), gt::text(tab.name),
      gt::optional(gt::text(" for each row"), 70),
      gt::text(s->schema->generator->trigger_uses_execute_procedure()
                   ? " execute procedure " : " execute function "),
      gt::text(fn), gt::text("()"),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct call_stmt : prod {
  string text;
  call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    // Call an existing procedure discovered by pre_test/catalog reload when
    // available; otherwise fall back to creating a disposable procedure.
    if (!s->schema->standalone_procedures.empty() && d6() > 2) {
      package_proc &pp = random_pick(s->schema->standalone_procedures);
      vector<string> args;
      bool usable = true;
      for (sqltype *at : pp.argtypes) {
        type_value::spec sp;
        if (!at || !type_value::builtin_spec(at->name, sp)) {
          usable = false;
          break;
        }
        string literal = type_value::literal(
            sp, smith::rng, type_value::pick_mode(smith::rng, false));
        if (literal.empty()) {
          usable = false;
          break;
        }
        args.push_back(literal);
      }
      if (usable) {
        ostringstream out;
        out << "call " << pp.ident() << "(";
        for (size_t i = 0; i < args.size(); ++i) {
          if (i)
            out << ", ";
          out << args[i];
        }
        out << ")";
        text = out.str();
        return;
      }
    }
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
    text = render_grammar(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct reindex_stmt : prod {
  string text;
  reindex_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    random_ddl_table tab = make_random_ddl_table(this, 1, 2,
                                                  "sqlsmith_idx_re_tbl");
    string idx = gt::identifier("sqlsmith_idx_re");
    string col = s->schema->generator->render_column_name(tab.columns[0]);
    text = render_grammar(gt::seq({
      gt::text(tab.create_sql + "; create "),
      gt::optional(gt::text("unique "), 30),
      gt::text("index "), gt::text(idx), gt::text(" on "),
      gt::text(tab.name), gt::text(" ("),
      gt::text(col),
      gt::text("); "),
      gt::choice({
        gt::seq({ gt::text("reindex index "), gt::text(idx) }),
        gt::seq({ gt::text("reindex table "), gt::text(tab.name) }),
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
    bool full_options =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_full_alter_sequence_options();
    gt::node_ptr alter_option = full_options
      ? gt::choice({
          gt::text(s->schema->generator->sequence_restart_clause()),
          gt::seq({ gt::text("increment by "),
                    gt::text(std::to_string(gt::random_int(1, 9))) }),
          gt::seq({ gt::text("minvalue "),
                    gt::text(std::to_string(gt::random_int(-20, 0))),
                    gt::text(" maxvalue "),
                    gt::text(std::to_string(gt::random_int(10, 1000))) }),
          gt::text("cycle"),
          gt::text(s->schema->generator->sequence_no_cycle_clause()),
        })
      : gt::choice({
          gt::seq({ gt::text("maxvalue "),
                    gt::text(std::to_string(gt::random_int(100, 1000))) }),
          gt::seq({ gt::text("cache "),
                    gt::text(std::to_string(gt::random_int(2, 50))) }),
        });
    text = render_grammar(gt::seq({
      gt::text("create sequence "), gt::text(seq),
      gt::optional(gt::seq({
        gt::text(" start with "), gt::text(std::to_string(gt::random_int(1, 50))),
        gt::text(" increment by "), gt::text(std::to_string(gt::random_int(1, 7))),
      }), 45),
      gt::text("; alter sequence "), gt::text(seq),
      gt::text(" "),
      alter_option,
    }));
  }
  virtual void out(ostream &out) { out << text; }
};


struct transaction_stmt : prod {
  string text;
  transaction_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string sp = gt::identifier("sqlsmith_sp");
    text = render_grammar(gt::choice({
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
    string col_b2 = gt::identifier("b2");
    text = render_grammar(gt::seq({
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
                  gt::text(" to "), gt::text(col_b2) }),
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
    text = render_grammar(gt::seq({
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
    text = render_grammar(gt::seq({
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
    text = render_grammar(gt::seq({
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
    text = render_grammar(gt::seq({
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
    text = render_grammar(gt::seq({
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
    text = render_grammar(gt::seq({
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
    random_ddl_table tab = make_random_ddl_table(this, 1, 2,
                                                  "sqlsmith_rule_tbl");
    string rule = gt::identifier("sqlsmith_rule");
    text = render_grammar(gt::seq({
      gt::text(tab.create_sql + "; create rule "), gt::text(rule),
      gt::text(" as on "),
      gt::choice({ gt::text("insert"), gt::text("update"),
                   gt::text("delete") }),
      gt::text(" to "), gt::text(tab.name), gt::text(" do "),
      gt::choice({ gt::text("instead nothing"), gt::text("nothing") }),
    }));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_policy_stmt : prod {
  string text;
  alter_policy_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    random_ddl_table tab = make_random_ddl_table(this, 1, 2,
                                                  "sqlsmith_pol_alt_tbl");
    string pol = gt::identifier("sqlsmith_pol_alt");
    string ident = tab.name;
    bool allow_insert =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_insert_policy();
    int role;
    if (allow_insert) {
      role = d6() % 5;
    } else {
      static const int roles[] = { 0, 1, 3, 4 };
      role = roles[d6() % 4];
    }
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
      gt::text(tab.create_sql + "; create policy "),
      gt::text(pol), gt::text(" on "),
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
    text = render_grammar(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_statistics_stmt : prod {
  string text;
  alter_statistics_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    random_ddl_table tab = make_random_ddl_table(this, 2, 4,
                                                  "sqlsmith_stats_alt_tbl");
    int ncol = static_cast<int>(tab.columns.size());
    int c0 = d6() % ncol;
    int c1 = (c0 + 1 + (d6() % (ncol - 1))) % ncol;
    string st = gt::identifier("sqlsmith_stats_alt");
    string c0name = s->schema->generator->render_column_name(
        tab.columns[static_cast<size_t>(c0)]);
    string c1name = s->schema->generator->render_column_name(
        tab.columns[static_cast<size_t>(c1)]);
    text = render_grammar(gt::seq({
      gt::text(tab.create_sql + "; create statistics "), gt::text(st),
      gt::text(" ("),
      gt::choice({ gt::text("ndistinct"), gt::text("dependencies"),
                   gt::text("mcv"),
                   gt::text("ndistinct, dependencies") }),
      gt::text(") on "), gt::text(c0name), gt::text(", "),
      gt::text(c1name), gt::text(" from "), gt::text(tab.name),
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
    string col = gt::identifier("c");
    text = render_grammar(gt::seq({
      gt::text("create table "), gt::text(obj), gt::text(" ("),
      gt::text(col), gt::text(" "),
      gt::choice({ gt::text("integer"), gt::text("text"),
                   gt::text("bigint"), gt::text("boolean") }),
      gt::text("); alter table "), gt::text(obj), gt::text(" owner to "),
      gt::text(role_token(s, { "current_user", "session_user" }, false)),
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
    string col = gt::identifier("c");
    text = render_grammar(gt::seq({
      gt::text("create schema "), gt::text(s1),
      gt::text("; create schema "), gt::text(s2),
      gt::text("; create table "), gt::text(s1), gt::text("."),
      gt::text(tbl), gt::text(" ("), gt::text(col),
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
    bool schemas_ok =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_default_privileges_on_schemas();
    int obj_kind = d6() % (schemas_ok ? 5 : 4);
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
    string target = role_token(s, { "public", "current_user",
                                    "session_user" }, true);
    parts.push_back(gt::text(target));
    if (grant && target != "public" && gt::probability(25))
      parts.push_back(gt::text(" with grant option"));
    text = render_grammar(gt::seq(std::move(parts)));
  }
  virtual void out(ostream &out) { out << text; }
};

struct grammar_stmt : prod {
  gt::node_ptr tree;
  string text;
  grammar_stmt(prod *p, struct scope *s, gt::node_ptr root)
    : prod(p), tree(std::move(root)) {
    scope = s;
    text = render_grammar(tree);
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

// openGauss password policy requires at least 8 characters and at least three
// character classes.  Use only characters accepted by its password checker.
string strong_password_literal()
{
  static const char upper[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";
  static const char lower[] = "abcdefghijkmnopqrstuvwxyz";
  static const char digits[] = "23456789";
  static const char special[] = "!@#%^*-_=+";
  static const char alphabet[] =
      "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789!@#%^*-_=+";
  string value;
  auto add_random = [&](const char *pool, size_t length) {
    value.push_back(pool[gt::random_int(0, (int)length - 1)]);
  };
  add_random(upper, sizeof(upper) - 1);
  add_random(lower, sizeof(lower) - 1);
  add_random(digits, sizeof(digits) - 1);
  add_random(special, sizeof(special) - 1);
  int target_length = gt::random_int(8, 16);
  while ((int)value.size() < target_length)
    add_random(alphabet, sizeof(alphabet) - 1);
  return "'" + value + "'";
}

// Build a role option list production using distinct option categories so
// contradictory alternatives (e.g. SUPERUSER NOSUPERUSER) are never combined.
gt::node_ptr random_role_option_tail(int min_options, int max_options,
                                     bool include_login,
                                     struct scope *s = nullptr)
{
  bool allow_superuser =
      !(s && s->schema && s->schema->generator) ||
      s->schema->generator->allow_role_superuser_options();
  vector<gt::node_ptr> categories;
  if (allow_superuser)
    categories.push_back(gt::choice({
      gt::text("superuser"), gt::text("nosuperuser") }));
  else
    categories.push_back(gt::choice({
      gt::text("sysadmin"), gt::text("nosysadmin") }));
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
  if (allow_superuser)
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
  bool require_password =
      s && s->schema && s->schema->generator &&
      s->schema->generator->role_requires_password();
  if (!require_password)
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
  if (count == 0 && !require_password)
    return gt::seq({});
  vector<gt::node_ptr> selected(categories.begin(), categories.begin() + count);
  if (require_password)
    selected.push_back(gt::seq({
      gt::text("password "), gt::text(strong_password_literal()),
    }));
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

string random_user_mapping_target(struct scope *s)
{
  if (s && s->schema && s->schema->generator &&
      !s->schema->generator->allow_role_spec_keywords()) {
    static const char *targets[] = { "current_user", "public", "user" };
    int pick = gt::random_int(0, 3);
    if (pick < 3)
      return targets[pick];
    return role_spec_identifier(s);
  }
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
    { "GB18030", "UTF8", "gb18030_to_utf8" },
    { "JOHAB", "UTF8", "johab_to_utf8" },
  };
  const auto &c = conversions[gt::random_int(0, (int)conversions.size() - 1)];
  return string(" for '") + c.src + "' to '" + c.dst +
         "' from pg_catalog." + c.proc;
}

bool allow_subscription_connect(struct scope *s)
{
  return !(s && s->schema && s->schema->generator) ||
         s->schema->generator->allow_subscription_connect_option();
}

gt::node_ptr random_subscription_options(struct scope *s, bool for_create,
                                         bool allow_connect = true)
{
  vector<gt::node_ptr> opts;
  if (for_create) {
    if (allow_connect)
      opts.push_back(gt::text("connect = false"));
    bool create_slot_ok =
        !(s && s->schema && s->schema->generator) ||
        s->schema->generator->allow_subscription_create_slot_option();
    if (create_slot_ok)
      opts.push_back(gt::text("create_slot = false"));
    opts.push_back(gt::text("enabled = false"));
    opts.push_back(gt::text("slot_name = 'none'"));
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

string random_literal_sql(struct scope *s, sqltype *type)
{
  if (!s || !s->schema || !type)
    return "null";
  const type_value::spec *sp = s->schema->find_type_spec(type);
  if (sp && (sp->kind != type_value::family::unknown || !sp->labels.empty())) {
    type_value::mode sample_mode = type_value::pick_mode(smith::rng, true);
    if (sample_mode == type_value::mode::failure &&
        sp->kind == type_value::family::floating && s->schema->generator &&
        !s->schema->generator->allow_float_overflow_literal())
      sample_mode = type_value::mode::boundary;
    string lit = type_value::literal(*sp, smith::rng, sample_mode);
    if (!lit.empty())
      return "cast(" + lit + " as " + type->name + ")";
  }
  if (type == s->schema->inttype)
    return to_string(d100());
  if (type == s->schema->booltype)
    return (d6() > 3) ? s->schema->true_literal : s->schema->false_literal;
  return "cast(null as " + type->name + ")";
}

string random_where_clause(const table &tab)
{
  const column &c = random_pick(const_cast<table &>(tab).columns());
  switch (d6() % 4) {
  case 0: return c.name + " is not null";
  case 1: return c.name + " is null";
  case 2: return "not (" + c.name + " is null)";
  default: return c.name + " is not distinct from " + c.name;
  }
}

shared_ptr<prod> make_transaction_dml_prod(struct scope *s)
{
  table *tab = pick_user_base_table(s);
  column &c1 = random_pick(tab->columns());
  column &c2 = random_pick(tab->columns());
  string lit = random_literal_sql(s, c1.type);
  string sp1 = gt::identifier("sp_a");
  string sp2 = gt::identifier("sp_b");
  string w1 = random_where_clause(*tab);
  string w2 = random_where_clause(*tab);
  string sql;
  switch (gt::random_int(0, 3)) {
  case 0:
    sql = "savepoint " + sp1 + "; update " + tab->ident() + " set " +
          c1.name + " = " + lit + " where " + w1 + "; savepoint " + sp2 +
          "; delete from " + tab->ident() + " where " + w2 +
          "; rollback to savepoint " + sp2 + "; select count(*) from " +
          tab->ident();
    break;
  case 1:
    sql = "savepoint " + sp1 + "; delete from " + tab->ident() +
          " where " + w1 + "; savepoint " + sp2 + "; update " +
          tab->ident() + " set " + c1.name + " = " + lit + " where " + w2 +
          "; rollback to savepoint " + sp2 + "; select count(*) from " +
          tab->ident();
    break;
  case 2:
    sql = "savepoint " + sp1 + "; update " + tab->ident() + " set " +
          c1.name + " = " + c1.name + " where " + w1 +
          "; rollback to savepoint " + sp1 + "; select count(*) from " +
          tab->ident();
    break;
  default:
    sql = "savepoint " + sp1 + "; insert into " + tab->ident() + " (" +
          c1.name + ") select " + lit + " where not exists (select 1 from " +
          tab->ident() + " where 1 = 0); savepoint " + sp2 + "; delete from " +
          tab->ident() + " where " + w2 + "; rollback to savepoint " + sp2 +
          "; select count(*) from " + tab->ident();
    break;
  }
  return make_grammar_stmt(s, gt::text(sql));
}

shared_ptr<prod> make_partitioned_lifecycle_prod(struct scope *s)
{
  string name = gt::identifier("sqlsmith_part");
  string p1 = name + "_p1";
  string p2 = name + "_p2";
  string schema_prefix;
  if (s && s->schema && !s->schema->active_test_schema.empty())
    schema_prefix = s->schema->active_test_schema + ".";
  string qualified = schema_prefix + name;
  vector<sqltype *> ddl_types = s->schema->common_types();
  string vtype = "text";
  if (!ddl_types.empty())
    vtype = random_pick(ddl_types)->name;
  int style = gt::random_int(0, 2);
  string part_clause;
  string child1;
  string child2;
  if (style == 0) {
    int split = 10 + gt::random_int(0, 40);
    part_clause = "partition by range (k)";
    child1 = "create table " + schema_prefix + p1 +
             " partition of " + qualified + " for values from (1) to (" +
             to_string(split) + ")";
    child2 = "create table " + schema_prefix + p2 +
             " partition of " + qualified + " for values from (" +
             to_string(split) + ") to (" + to_string(split + 50) + ")";
  } else if (style == 1) {
    int a = gt::random_int(1, 20);
    int b = gt::random_int(21, 50);
    part_clause = "partition by list (k)";
    child1 = "create table " + schema_prefix + p1 +
             " partition of " + qualified + " for values in (" +
             to_string(a) + ", " + to_string(b) + ")";
    child2 = "create table " + schema_prefix + p2 +
             " partition of " + qualified +
             " default";
  } else {
    part_clause = "partition by hash (k)";
    child1 = "create table " + schema_prefix + p1 +
             " partition of " + qualified + " for values with (modulus 2, remainder 0)";
    child2 = "create table " + schema_prefix + p2 +
             " partition of " + qualified + " for values with (modulus 2, remainder 1)";
  }
  string sql = "create table " + qualified + " (k integer not null, v " +
               vtype + ") " + part_clause + "; " + child1 + "; " + child2;
  int rows = 1 + gt::random_int(0, 3);
  for (int i = 0; i < rows; ++i) {
    string lit = random_literal_sql(s, sqltype::get(vtype));
    sql += "; insert into " + qualified + " (k, v) values (" +
           to_string(gt::random_int(1, 60)) + ", " + lit + ")";
  }
  if (gt::probability(35))
    sql += "; explain (analyze, buffers) select * from " + qualified +
           " where k > " + to_string(gt::random_int(0, 30));
  else
    sql += "; select count(*) from " + qualified +
           " where k > " + to_string(gt::random_int(0, 30));
  return make_grammar_stmt(s, gt::text(sql));
}

shared_ptr<prod> make_rls_lifecycle_prod(struct scope *s)
{
  string name = gt::identifier("sqlsmith_rls");
  string pol = gt::identifier("sqlsmith_pol");
  string schema_prefix;
  if (s && s->schema && !s->schema->active_test_schema.empty())
    schema_prefix = s->schema->active_test_schema + ".";
  string qualified = schema_prefix + name;
  string sql = "create table " + qualified +
               " (id integer, owner name, note text); alter table " +
               qualified + " enable row level security; alter table " +
               qualified + " force row level security; create policy " + pol +
               " on " + qualified + " using (owner = current_user) with check (owner = current_user); ";
  int rows = 1 + gt::random_int(0, 3);
  for (int i = 0; i < rows; ++i) {
    sql += "insert into " + qualified +
           " (id, owner, note) values (" +
           to_string(gt::random_int(1, 100)) +
           ", current_user, " + type_value::sql_quote("row " + to_string(i)) + "); ";
  }
  if (gt::probability(50))
    sql += "update " + qualified + " set note = note where id > " +
           to_string(gt::random_int(0, 50)) + "; ";
  sql += "select count(*) from " + qualified;
  return make_grammar_stmt(s, gt::text(sql));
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
      "CREATE TABLE + CREATE [UNIQUE] INDEX with randomized target objects",
      2, true, available_always,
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
      "CREATE TABLE + CREATE POLICY with randomized target objects",
      1, true, available_always,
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
      "CREATE TABLE + CREATE STATISTICS on randomized target columns",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_stats_stmt>((prod *)0, s); } },
    { "create_trigger", "CreateTrigStmt",
      "CREATE TABLE + CREATE FUNCTION + CREATE TRIGGER on randomized target table",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_trigger_stmt>((prod *)0, s); } },
    { "call", "CallStmt",
      "CREATE PROCEDURE ... CALL procedure()",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<call_stmt>((prod *)0, s); } },
    { "reindex", "ReindexStmt",
      "CREATE TABLE + CREATE INDEX + REINDEX INDEX/TABLE with randomized objects",
      1, true, available_always,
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
      "CREATE TABLE + CREATE RULE ... ON INSERT/UPDATE/DELETE DO INSTEAD NOTHING",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<create_rule_stmt>((prod *)0, s); } },
    { "alter_policy", "AlterPolicyStmt",
      "CREATE TABLE + CREATE POLICY + ALTER POLICY + DROP POLICY with randomized objects",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> { return make_shared<alter_policy_stmt>((prod *)0, s); } },
    { "alter_statistics", "AlterStatsStmt",
      "CREATE TABLE + CREATE STATISTICS + ALTER STATISTICS + DROP",
      1, true, available_always,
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
          random_role_option_tail(0, 3, true, s),
        }));
      } },
    { "create_user", "CreateUserStmt",
      "CREATE USER with randomized attribute production (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_user");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create user "), gt::text(r),
          random_role_option_tail(0, 2, true, s),
        }));
      } },
    { "create_group", "CreateGroupStmt",
      "CREATE GROUP with randomized role attributes (transactional, rolled back)",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string g = gt::identifier("sqlsmith_grp");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create group "), gt::text(g),
          random_role_option_tail(0, 2, false, s),
        }));
      } },
    { "alter_role", "AlterRoleStmt",
      "CREATE ROLE + ALTER ROLE with randomized option sequence",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_role_alt");
        return make_grammar_stmt(s, gt::seq({
          gt::text("create role "), gt::text(r),
          random_role_option_tail(0, 2, true, s),
          gt::text("; alter role "), gt::text(r),
          random_role_option_tail(1, 3, true, s),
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
          random_role_option_tail(0, 2, true, s),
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
          random_role_option_tail(0, 2, true, s),
          gt::text("; create role "), gt::text(r2),
          random_role_option_tail(0, 1, true, s),
          gt::text("; create group "), gt::text(g),
          random_role_option_tail(0, 1, false, s),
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
            random_role_option_tail(0, 2, true, s),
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
            random_role_option_tail(0, 1, true, s),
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
          random_role_option_tail(0, 1, true, s),
          gt::text("; create role "), gt::text(r2),
          random_role_option_tail(0, 1, true, s),
          gt::text("; create role "), gt::text(r3),
          random_role_option_tail(0, 1, true, s),
          grant, revoke,
        }));
      } },
    { "reassign_owned", "ReassignOwnedStmt",
      "CREATE ROLE + random tables owned by role + REASSIGN OWNED BY role TO role",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string r = gt::identifier("sqlsmith_owned_role");
        string ds = ddl_target_schema(s);
        int tables = gt::random_int(1, 2);
        vector<gt::node_ptr> parts;
        parts.push_back(gt::text("create role "));
        parts.push_back(gt::text(r));
        parts.push_back(random_role_option_tail(0, 2, true, s));
        for (int i = 0; i < tables; ++i) {
          string t = gt::identifier("sqlsmith_owned_tbl" + to_string(i));
          parts.push_back(gt::text("; "));
          parts.push_back(random_table_definition(ds + "." + t, 1, 4));
          parts.push_back(gt::text("; alter table " + ds + "."));
          parts.push_back(gt::text(t));
          parts.push_back(gt::text(" owner to "));
          parts.push_back(gt::text(r));
        }
        parts.push_back(gt::text("; reassign owned by "));
        parts.push_back(gt::text(r));
        parts.push_back(gt::text(" to "));
        parts.push_back(gt::text(role_token(
          s, { "current_user", "session_user", "current_role" }, false)));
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
          parts.push_back(gt::text(
              s->schema->generator->trigger_uses_execute_procedure()
                  ? " execute procedure " : " execute function "));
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
        bool allow_rename =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_event_trigger_rename();
        vector<gt::node_ptr> actions = {
          gt::text(" disable"),
          gt::text(" enable"),
          gt::text(" enable always"),
          gt::text(" enable replica"),
        };
        if (allow_rename)
          actions.push_back(
              gt::seq({ gt::text(" rename to "), gt::text(trg2) }));
        return make_grammar_stmt(s, gt::seq({
          gt::text("create function "), gt::text(fn),
          gt::text("() returns event_trigger language plpgsql as $$ begin return; end $$; "
                   "create event trigger "), gt::text(trg),
          gt::text(" on "),
          gt::choice({ gt::text("ddl_command_start"),
                       gt::text("ddl_command_end"),
                       gt::text("sql_drop") }),
          gt::text(s->schema->generator->trigger_uses_execute_procedure()
                       ? " execute procedure " : " execute function "),
          gt::text(fn),
          gt::text("(); alter event trigger "), gt::text(trg),
          gt::choice(std::move(actions)),
        }));
      } },
    { "create_publication", "CreatePublicationStmt",
      "CREATE PUBLICATION with random target (ALL TABLES/TABLE columns) and options",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string p = gt::identifier("sqlsmith_pub");
        auto publish_opt = [s]() -> gt::node_ptr {
          if (gt::probability(35))
            return gt::text("");
          bool allow_truncate =
              !(s && s->schema && s->schema->generator) ||
              s->schema->generator->allow_publication_truncate();
          vector<gt::node_ptr> subsets = {
            gt::text("'insert'"), gt::text("'update'"),
            gt::text("'delete'"),
            gt::text("'insert, update'"),
            gt::text("'insert, delete'"),
            gt::text("'insert, update, delete'"),
          };
          if (allow_truncate) {
            subsets.push_back(gt::text("'truncate'"));
            subsets.push_back(gt::text("'insert, update, delete, truncate'"));
          }
          return gt::seq({
            gt::text(" with (publish = "), gt::choice(subsets), gt::text(")"),
          });
        };
        string t = gt::identifier("sqlsmith_pub_tbl");
        string ds = ddl_target_schema(s);
        vector<string> cols;
        gt::node_ptr table_def = random_table_definition(ds + "." + t, 1, 3, &cols);
        bool allow_pub_columns =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_publication_columns();
        gt::node_ptr with_table = gt::seq({
          table_def,
          gt::text("; create publication "), gt::text(p),
          gt::text(" for table " + ds + "."), gt::text(t),
          gt::optional(gt::seq({
            gt::text(" ("), gt::text(cols.front()), gt::text(")"),
          }), allow_pub_columns ? 50 : 0),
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
        string ds = ddl_target_schema(s);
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
        bool allow_truncate =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_publication_truncate();
        vector<gt::node_ptr> publish_values = {
          gt::text("'insert'"), gt::text("'update'"),
          gt::text("'delete'"), gt::text("'insert, update'"),
        };
        if (allow_truncate)
          publish_values.push_back(gt::text("'truncate'"));
        gt::node_ptr set_publish = gt::seq({
          gt::text("; alter publication "), gt::text(p),
          gt::text(" set (publish = "),
          gt::choice(publish_values),
          gt::text(")"),
        });
        gt::node_ptr rename_pub = gt::seq({
          gt::text("; alter publication "), gt::text(p),
          gt::text(" rename to "), gt::text(p2),
        });
        gt::node_ptr add_table = gt::seq({
          random_table_definition(ds + "." + t, 1, 3),
          gt::text("; create publication "), gt::text(p),
          gt::text("; alter publication "), gt::text(p),
          gt::text(" add table " + ds + "."), gt::text(t),
        });
        gt::node_ptr drop_table = gt::seq({
          random_table_definition(ds + "." + t2, 1, 3),
          gt::text("; create publication "), gt::text(p),
          gt::text(" for table " + ds + "."), gt::text(t2),
          gt::text("; alter publication "), gt::text(p),
          gt::text(" drop table " + ds + "."), gt::text(t2),
        });
        bool allow_pub_rename =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_publication_rename();
        vector<gt::node_ptr> publication_actions = {
          gt::seq({ create_p, set_publish }),
          add_table,
          drop_table,
        };
        if (allow_pub_rename)
          publication_actions.insert(publication_actions.begin() + 1,
                                     gt::seq({ create_p, rename_pub }));
        return make_grammar_stmt(s, gt::choice(std::move(publication_actions)));
      } },
    { "create_am", "CreateAmStmt",
      "CREATE ACCESS METHOD TYPE INDEX/TABLE with matching built-in handler",
      1, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        string am = gt::identifier("sqlsmith_am");
        vector<gt::node_ptr> choices = {
          gt::seq({
            gt::text("create access method "), gt::text(am),
            gt::text(" type index handler bthandler"),
          }),
        };
        bool allow_table =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_create_table_am();
        if (allow_table)
          choices.push_back(gt::seq({
            gt::text("create access method "), gt::text(am),
            gt::text(" type table handler heap_tableam_handler"),
          }));
        return make_grammar_stmt(s, gt::choice(choices));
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
        bool cascade_ok =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_extension_cascade();
        gt::node_ptr cascade =
            gt::optional(gt::text(" cascade"), cascade_ok ? 45 : 0);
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
        string ds = ddl_target_schema(s);
        gt::node_ptr update = gt::seq({
          gt::text("create extension if not exists plpgsql; "
                   "alter extension plpgsql update"),
          gt::optional(gt::seq({ gt::text(" to '1.0'") }), 50),
        });
        gt::node_ptr add_drop_table = gt::seq({
          random_table_definition(ds + "." + t, 1, 3),
          gt::text("; alter extension plpgsql add table " + ds + "."), gt::text(t),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop table " + ds + "."),
            gt::text(t),
          }), 60),
        });
        gt::node_ptr add_drop_function = gt::seq({
          gt::text("create function " + ds + "."), gt::text(fn),
          gt::text("(a integer) returns integer language sql as $$ select a + "),
          gt::text(gt::int_literal(0, 99)), gt::text(" $$"),
          gt::text("; alter extension plpgsql add function " + ds + "."),
          gt::text(fn), gt::text("(integer)"),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop function " + ds + "."),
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
        string ds = ddl_target_schema(s);
        gt::node_ptr table_obj = gt::seq({
          random_table_definition(ds + "." + t, 1, 3),
          gt::text("; alter extension plpgsql add table " + ds + "."), gt::text(t),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop table " + ds + "."),
            gt::text(t),
          }), 55),
        });
        gt::node_ptr func_obj = gt::seq({
          gt::text("create function " + ds + "."), gt::text(fn),
          gt::text("(a integer) returns integer language sql as $$ select a $$"),
          gt::text("; alter extension plpgsql add function " + ds + "."),
          gt::text(fn), gt::text("(integer)"),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop function " + ds + "."),
            gt::text(fn), gt::text("(integer)"),
          }), 55),
        });
        gt::node_ptr seq_obj = gt::seq({
          gt::text("create sequence " + ds + "."), gt::text(seq),
          gt::text("; alter extension plpgsql add sequence " + ds + "."),
          gt::text(seq),
          gt::optional(gt::seq({
            gt::text("; alter extension plpgsql drop sequence " + ds + "."),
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
        string ds = ddl_target_schema(s);
        return make_grammar_stmt(s, gt::seq({
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text("; create foreign table "),
          gt::optional(gt::text("if not exists "), 35),
          gt::text(ds + "."), gt::text(t), gt::text(" ("),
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
        string who = named_role ? role : random_user_mapping_target(s);
        gt::node_ptr prefix = named_role
          ? gt::seq({ gt::text("create role "), gt::text(role),
                      gt::text("; ") })
          : gt::seq({});
        bool ine_ok =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_user_mapping_if_not_exists();
        return make_grammar_stmt(s, gt::seq({
          prefix,
          gt::text("create foreign data wrapper "), gt::text(f),
          gt::text("; create server "), gt::text(srv),
          gt::text(" foreign data wrapper "), gt::text(f),
          gt::text("; create user mapping "),
          gt::optional(gt::text("if not exists "), ine_ok ? 35 : 0),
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
        string who = random_user_mapping_target(s);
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
        string who = random_user_mapping_target(s);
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
        string ds = ddl_target_schema(s);
        int tables = gt::random_int(1, 2);
        vector<gt::node_ptr> parts;
        parts.push_back(gt::text("create role "));
        parts.push_back(gt::text(r));
        parts.push_back(random_role_option_tail(0, 2, true, s));
        for (int i = 0; i < tables; ++i) {
          string t = gt::identifier("sqlsmith_drop_owned_tbl" + to_string(i));
          parts.push_back(gt::text("; "));
          parts.push_back(random_table_definition(ds + "." + t, 1, 4));
          parts.push_back(gt::text("; alter table " + ds + "."));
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
        bool allow_connections =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_database_allow_connections();
        vector<gt::node_ptr> parts = {
          gt::text("alter database "),
          gt::choice({ gt::text("template1"), gt::text("template0") }),
          gt::optional(gt::text(" with"), 50),
          gt::text(" connection limit "),
          gt::choice({ gt::text("0"), gt::text("1"), gt::text("5"),
                       gt::text("10"), gt::text("25") }),
        };
        if (allow_connections)
          parts.push_back(gt::optional(gt::text(" allow_connections true"), 45));
        return make_grammar_stmt(s, gt::seq(std::move(parts)));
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
          gt::text("alter tablespace "),
          gt::text(pick_catalog_tablespace(s)), gt::text(" "),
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
        string ds = ddl_target_schema(s);
        int ncols = gt::random_int(1, 3);
        vector<string> column_names;
        gt::node_ptr table = random_table_definition(ds + "." + t, ncols, ncols,
                                                     &column_names);
        vector<gt::node_ptr> columns;
        for (const auto &name : column_names)
          columns.push_back(gt::text(name));
        return make_grammar_stmt(s, gt::seq({
          table,
          gt::text("; /*sqlsmith-statement-boundary*/ create index "),
          gt::text(idx), gt::text(" on " + ds + "."),
          gt::text(t), gt::text(" using btree"),
          gt::text(" ("), comma_join(std::move(columns)), gt::text(")"),
          gt::text("; /*sqlsmith-statement-boundary*/ cluster " + ds + "."),
          gt::text(t), gt::text(" using "),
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
          vector<gt::node_ptr> actions = {
            gt::text(" set (synchronous_commit = off)"),
            gt::text(" set (slot_name = 'none')"),
            gt::seq({ gt::text(" connection 'host=127.0.0.1 port="),
                      gt::text(to_string(gt::random_int(1, 65000))),
                      gt::text(" dbname=postgres'") }),
            gt::text(" disable"),
          };
          bool allow_refresh =
              !(s && s->schema && s->schema->generator) ||
              s->schema->generator->allow_alter_subscription_refresh();
          if (allow_refresh)
            actions.push_back(gt::seq({
              gt::text(" set publication "), gt::text(pub3),
              gt::text(" with (refresh = false)") }));
          return gt::choice(std::move(actions));
        };
        return make_grammar_stmt(s, gt::seq({
          gt::text("create subscription "), gt::text(sub),
          gt::text(" connection 'host=127.0.0.1 port="), gt::text(port),
          gt::text(" dbname=postgres' publication "), gt::text(pub1),
          gt::optional(gt::seq({ gt::text(", "), gt::text(pub2) }), 55),
          gt::text(" with ("), random_subscription_options(s, true, allow_subscription_connect(s)), gt::text(")"),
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
                    gt::choice({ gt::text("0"), gt::text("1000") }) }),
          gt::seq({ gt::text("set lock_timeout "),
                    gt::choice({ gt::text("= "), gt::text("to ") }),
                    gt::choice({ gt::text("0"), gt::text("2500") }) }),
        };
        bool allow_reset =
            !(s && s->schema && s->schema->generator) ||
            s->schema->generator->allow_alter_system_reset();
        if (allow_reset) {
          actions.push_back(gt::text("reset work_mem"));
          actions.push_back(gt::text("reset statement_timeout"));
          actions.push_back(gt::text("reset lock_timeout"));
        }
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
        bool oracle = s && s->schema && s->schema->generator &&
                      s->schema->generator->oracle_mode();
        return make_grammar_stmt(s, gt::seq({
          gt::text("copy ("), gt::text(query), gt::text(") to stdout"),
          gt::choice({
            gt::text(""),
            gt::text(" with (format text)"),
            gt::text(" with (format csv)"),
            gt::text(" with (format csv, header true)"),
            gt::text(" with (format csv, header false, delimiter ',', quote '\"')"),
            gt::text(" with (format text, null 'NULL')"),
            gt::text(oracle
                         ? " with (format csv, null 'NULL', delimiter ';')"
                         : " with (format csv, null '', delimiter ';')"),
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
          gt::text(" with ("), random_subscription_options(s, true, allow_subscription_connect(s)), gt::text(")"),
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
          gt::optional(gt::text(" with (force)"),
                         (!(s && s->schema && s->schema->generator) ||
                          s->schema->generator->allow_drop_database_force())
                             ? 55 : 0),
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
          random_subscription_options(s, true, allow_subscription_connect(s)),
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
          gt::optional(gt::text(" with (force)"),
                         (!(s && s->schema && s->schema->generator) ||
                          s->schema->generator->allow_drop_database_force())
                             ? 65 : 0),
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
          gt::choice({ gt::text("database " + pick_catalog_database(s)),
                       gt::text("role " + pick_catalog_role(s)),
                       gt::text("schema " + pick_catalog_schema(s, false)) }),
          gt::text(" is "), gt::text(random_sql_string(false)),
        }));
      } },
    { "transaction_dml_lifecycle", "TransactionStmt",
      "SAVEPOINT + random UPDATE/DELETE + ROLLBACK TO SAVEPOINT + SELECT count(*)",
      4, true, available_base_table,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_transaction_dml_prod(s);
      } },
    { "partitioned_table_lifecycle", "CreateTableStmt",
      "random partitioned table (range/list/hash) with child partitions, inserts and plan/count query",
      3, false, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_partitioned_lifecycle_prod(s);
      } },
    { "rls_policy_lifecycle", "CreatePolicyStmt",
      "row level security table, policy, inserts/update and filtered count",
      3, false, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_rls_lifecycle_prod(s);
      } },
    { "pg_builtin_function", "SelectStmt",
      "Target-driven PostgreSQL built-in function/aggregate/window/SRF call "
      "with typed arguments, result assertion and fair target rotation",
      3, false,
      [](struct scope *s) -> bool {
        return pg_builtin::available(s, (1 << 0) | (1 << 1) | (1 << 2) |
                                            (1 << 3));
      },
      [](struct scope *s) -> shared_ptr<prod> {
        const builtin_catalog::target *t = pg_builtin::pick(
            s, (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3));
        if (!t)
          throw runtime_error("no PostgreSQL built-in target available");
        return make_builtin_target_production(s, *t, true);
      } },
    { "select_norec_count_pair", "SelectStmt",
      "Host comparison of optimized WHERE count vs CASE scan count on run-owned integer fixtures",
      2, true, scenario_prods::count_oracle_available,
      scenario_prods::make_select_norec_count },
    { "select_tlp_count_pair", "SelectStmt",
      "Host comparison of total count vs TRUE/FALSE/UNKNOWN partition counts on run-owned integer fixtures",
      2, true, scenario_prods::count_oracle_available,
      scenario_prods::make_select_tlp_count },
    { "select_typed_literal", "SelectStmt",
      "Typed date/timestamp/time literal equality over ISO literals",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return scenario_prods::make_select_typed_literal(s);
      } },
    { "select_array_constructor", "SelectStmt",
      "ARRAY[...] / ARRAY(SELECT ...) constructor length/cardinality checks",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return scenario_prods::make_select_array_constructor(s);
      } },
    { "do_plpgsql_lifecycle", "DoStmt",
      "DO block with dynamic EXECUTE and randomized exception handler",
      2, false, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return scenario_prods::make_do_plpgsql_lifecycle(s);
      } },
    { "create_dependency_lifecycle", "CreateTableStmt",
      "Dependency lifecycle: table/index/view/insert/update/count/drop",
      2, true, available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return scenario_prods::make_create_dependency_lifecycle(s);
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
          gt::choice({ gt::text("10"), gt::text("25"),
                                gt::text("100") }),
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
bool include_ivory_unsupported_mode = false;
bool legacy_self_check_mode = false;
struct family_weight_override {
  std::string pattern;
  int weight;
};
std::vector<family_weight_override> family_weight_overrides;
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
  const char *base = starts_with(name, "og_") ? name + 3 : name;
  static const char *admin_names[] = {
    "create_role", "create_user", "create_group", "alter_role",
    "alter_role_set", "alter_group", "drop_role", "grant_role",
    "revoke_role", "drop_user", "drop_group", "alter_user",
    "alter_user_set", "reassign_owned", "create_plang", "create_event_trig",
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
    "checkpoint",
    // openGauss-specific administrative, security-policy and cluster objects.
    "create_audit_policy", "alter_audit_policy", "drop_audit_policy",
    "create_masking_policy", "alter_masking_policy", "drop_masking_policy",
    "create_policy_label", "alter_policy_label", "drop_policy_label",
    "create_resource_pool", "alter_resource_pool", "drop_resource_pool",
    "create_workload_group", "alter_workload_group", "drop_workload_group",
    "create_app_workload_group_mapping",
    "alter_app_workload_group_mapping",
    "drop_app_workload_group_mapping",
    "create_data_source", "alter_data_source", "drop_data_source",
    "create_directory", "drop_directory",
    "alter_global_config", "drop_global_config",
    "create_node", "alter_node", "drop_node",
    "create_node_group", "alter_node_group", "drop_node_group",
    "alter_coordinator", "barrier", "clean_conn", "exec_direct", "shutdown",
    "create_key", "create_model", "drop_model",
    "create_weak_password_dictionary", "drop_weak_password_dictionary",
    "snapshot", "timecapsule", "purge", "alter_schema"
  };
  for (const char *n : admin_names)
    if (strcmp(base, n) == 0)
      return true;
  return starts_with(base, "grant_") || starts_with(base, "revoke_") ||
         starts_with(base, "alter_role_");
}

} // namespace

const char *family_feature(const char *name)
{
  if (!name)
    return "misc";
  if (starts_with(name, "og_")) {
    const char *base = name + 3;
    if (strcmp(base, "anonymous_block") == 0 || strcmp(base, "compile") == 0 ||
        strcmp(base, "create_package") == 0 ||
        strcmp(base, "create_package_body") == 0 ||
        strcmp(base, "drop_package") == 0 ||
        strcmp(base, "create_procedure") == 0 ||
        strcmp(base, "alter_procedure") == 0 ||
        strcmp(base, "call") == 0)
      return "procedural";
    if (strcmp(base, "alter_session") == 0 ||
        strcmp(base, "variable_multiset") == 0 ||
        strcmp(base, "get_diag") == 0 || strcmp(base, "delimiter") == 0)
      return "session_control";
    if (starts_with(base, "grant_") || starts_with(base, "revoke_") ||
        strcmp(base, "alter_user") == 0 ||
        strcmp(base, "alter_user_set") == 0 ||
        strcmp(base, "drop_user") == 0 || strcmp(base, "drop_group") == 0)
      return "dcl";
    if (strcmp(base, "shrink") == 0 || strcmp(base, "verify") == 0)
      return "maintenance";
    return "ddl";
  }
  if (starts_with(name, "oracle_"))
    return "oracle";
  if (strcmp(name, "pg_builtin_function") == 0)
    return "builtin";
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
  if (strcmp(name, "do") == 0 || strcmp(name, "do_plpgsql_lifecycle") == 0 ||
      strcmp(name, "call") == 0 ||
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
  // openGauss-specific families can emit multi-statement self-contained
  // lifecycles (CREATE object, ALTER/DROP object); run them outside a
  // transaction so a failing cleanup or transaction-restricted DDL cannot
  // poison subsequent statements.
  if (starts_with(name, "og_"))
    return true;
  return strcmp(name, "vacuum") == 0 || strcmp(name, "cluster") == 0 ||
         strcmp(name, "alter_system") == 0 ||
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

void set_include_ivory_unsupported(bool enabled)
{
  include_ivory_unsupported_mode = enabled;
}

bool include_ivory_unsupported_enabled()
{
  return include_ivory_unsupported_mode;
}

bool oracle_family_legacy_selfcheck(const char *name)
{
  if (!name)
    return false;
  static const std::set<std::string> legacy = {
    "oracle_expr_selfcheck",
    "oracle_builtin_function_matrix",
    "oracle_pkg_raw_func",
    "oracle_sys_function_matrix",
    "oracle_func_sys_extra",
    "oracle_dual_select"
  };
  return legacy.count(name) != 0;
}

void set_legacy_self_check(bool enabled)
{
  legacy_self_check_mode = enabled;
}

bool legacy_self_check_enabled()
{
  return legacy_self_check_mode;
}

vector<string> ivorysql_unsupported_family_names()
{
  vector<string> names;
  for (auto &f : ivory_oracle_statement_families())
    if (f.name && !oracle_family_ivorysql_supported(f.name))
      names.push_back(f.name);
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}

string ivorysql_support_matrix_json()
{
  ostringstream os;
  auto unsupported = ivorysql_unsupported_family_names();
  vector<string> legacy;
  for (auto &f : ivory_oracle_statement_families())
    if (f.name && oracle_family_legacy_selfcheck(f.name))
      legacy.push_back(f.name);
  std::sort(legacy.begin(), legacy.end());
  legacy.erase(std::unique(legacy.begin(), legacy.end()), legacy.end());
  os << "{\"unsupported_family_count\": " << unsupported.size()
     << ", \"unsupported_families\": [";
  for (size_t i = 0; i < unsupported.size(); ++i)
    os << (i ? ", " : "") << "\"" << unsupported[i] << "\"";
  os << "], \"legacy_self_check_enabled\": "
     << (legacy_self_check_enabled() ? "true" : "false")
     << ", \"legacy_self_check_families\": [";
  for (size_t i = 0; i < legacy.size(); ++i)
    os << (i ? ", " : "") << "\"" << legacy[i] << "\"";
  os << "], \"include_ivory_unsupported\": "
     << (include_ivory_unsupported_enabled() ? "true" : "false")
     << "}";
  return os.str();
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

void set_family_weight_override(const std::string &pattern, int weight)
{
  if (pattern.empty() || weight < 1)
    return;
  for (auto &entry : family_weight_overrides) {
    if (entry.pattern == pattern) {
      entry.weight = weight;
      return;
    }
  }
  family_weight_overrides.push_back({pattern, weight});
}

namespace {

int family_effective_weight(const statement_family &family)
{
  int weight = family.weight;
  if (!family.name)
    return weight;
  for (const auto &entry : family_weight_overrides) {
    bool matched = entry.pattern == family.name;
    if (!matched && entry.pattern.size() > 1 && entry.pattern.back() == '*') {
      const std::string prefix = entry.pattern.substr(0, entry.pattern.size() - 1);
      matched = starts_with(family.name, prefix.c_str());
    }
    if (matched)
      weight = entry.weight;
  }
  return weight;
}

} // namespace

shared_ptr<prod> native_statement_factory(struct scope *s)
{
  vector<const statement_family *> candidates;
  meta_generator *generator = (s->schema && s->schema->generator)
      ? s->schema->generator.get() : nullptr;
  generator_kind kind = generator ? generator->kind() : generator_kind::pg;
  auto consider = [&](const statement_family &f) {
    if (generator && !generator->statement_allowed(f.oracle_ok))
      return;
    if (generator && !generator->statement_family_allowed(f.name))
      return;
    if (safe_only_mode && !family_safe_only(f.name))
      return;
    if (!legacy_self_check_mode && oracle_family_legacy_selfcheck(f.name))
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
    for (auto &f : oracle_families) {
      if (!include_ivory_unsupported_mode &&
          !oracle_family_ivorysql_supported(f.name))
        continue;
      consider(f);
    }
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

  // openGauss-specific gram.y productions (packages, procedures, synonyms,
  // resource policies, split DROP statements, etc.) are emitted by the
  // opengauss generator only.
  vector<statement_family> opengauss_families;
  if (kind == generator_kind::opengauss) {
    opengauss_families = opengauss_statement_families();
    for (auto &f : opengauss_families)
      consider(f);
  }

  if (candidates.empty())
    throw runtime_error("no statement family available for this database");

  std::map<std::string, const statement_family *> by_name;
  vector<family_scheduler::candidate> sched_candidates;
  sched_candidates.reserve(candidates.size());
  for (auto *f : candidates) {
    by_name[f->name] = f;
    sched_candidates.push_back({ f->name, family_effective_weight(*f) });
  }

  family_scheduler::scheduler &sched = family_scheduler::scheduler::global();
  for (int attempt = 0; attempt < 400; ++attempt) {
    s->new_stmt();
    query_budget::begin_statement();
    std::string picked = sched.pick(sched_candidates, smith::rng);
    auto it = by_name.find(picked);
    if (it == by_name.end())
      continue;
    const statement_family *chosen = it->second;
    try {
      grammar_tree::family_scope trace_scope(chosen->name);
      oracle_set_active_scope(s);
      shared_ptr<prod> generated = chosen->make(s);
      ostringstream rendered;
      generated->out(rendered);
      std::string sql = rendered.str();
      if (const skip_filter::list *skip = skip_filter::active()) {
        if (!skip->empty() && skip->sql_references_skipped(sql)) {
          sched.record_generation_failure(chosen->name);
          query_budget::note_retry();
          continue;
        }
      }
      if (query_budget::enabled() &&
          static_cast<int>(sql.size()) > query_budget::max_sql_bytes()) {
        query_budget::note_over_limit();
        sched.record_generation_failure(chosen->name);
        query_budget::note_retry();
        continue;
      }
      if (!sched.try_accept_shape(chosen->name, sql)) {
        query_budget::note_retry();
        continue;
      }
      query_budget::note_accepted_size(sql.size());
      last_family_name = chosen->name;
      last_family_autocommit = family_autocommit(chosen->name) ||
                               generated->requires_autocommit();
      last_family_safe = family_safe_only(chosen->name);
      generated->syntax_decisions = collect_syntax_decisions(*generated);
      grammar_tree::commit_rendered_branches(generated->syntax_decisions);
      return generated;
    } catch (runtime_error &e) {
      sched.record_generation_failure(chosen->name);
      query_budget::note_retry();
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
  std::set<std::string> opengauss_rule_storage;
  vector<statement_family> opengauss_families;
  for (auto f : pg_families) {
    if (!opengauss_family_allowed(f.name))
      continue;
    std::string mapped = opengauss_grammar_rule(f.name, f.grammar_rule);
    if (mapped != f.grammar_rule)
      f.grammar_rule = opengauss_rule_storage.insert(mapped).first->c_str();
    opengauss_families.push_back(f);
  }
  for (auto &f : opengauss_statement_families())
    opengauss_families.push_back(f);
  dedup(opengauss_families);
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
  set<string> opengauss_names = names_of(opengauss_families);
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
  add_union(opengauss_families);

  set<string> pg_productions(begin(PG_STMT_PRODUCTIONS), end(PG_STMT_PRODUCTIONS));
  set<string> ivory_productions = pg_productions;
  ivory_productions.erase("ClusterStmt");
  for (auto n : IVORY_STMT_EXTRA)
    ivory_productions.insert(n);
  set<string> oracle_productions = ivory_productions;
  for (auto n : ORACLE_STMT_EXTRA)
    oracle_productions.insert(n);
  set<string> opengauss_productions(begin(OPENGAUSS_STMT_PRODUCTIONS),
                                    end(OPENGAUSS_STMT_PRODUCTIONS));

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
  add_rule_generators(opengauss_families, "opengauss");
  add_rule_generators(ivory_families, "ivorysql_oracle");
  add_rule_generators(oracle_families, "oracle");

  size_t live_family_count = 0;
  for (auto &f : families) {
    if (f.available != available_syntax_only)
      ++live_family_count;
  }
  auto add_by_rule = [&](const vector<statement_family> &src) {
    for (auto &f : src) {
      auto &v = by_rule[f.grammar_rule];
      if (std::find(v.begin(), v.end(), f.name) == v.end())
        v.push_back(f.name);
      oracle_ok_rule[f.grammar_rule] =
        oracle_ok_rule[f.grammar_rule] || f.oracle_ok;
    }
  };
  add_by_rule(pg_families);
  add_by_rule(opengauss_families);
  add_by_rule(ivory_families);
  add_by_rule(oracle_families);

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

  auto count_ivory_unsupported = [](const vector<statement_family> &src) {
    size_t n = 0;
    for (auto &f : src)
      if (f.available != available_syntax_only &&
          !oracle_family_ivorysql_supported(f.name))
        ++n;
    return n;
  };
  auto count_ivory_legacy = [](const vector<statement_family> &src) {
    size_t n = 0;
    for (auto &f : src)
      if (f.available != available_syntax_only &&
          oracle_family_ivorysql_supported(f.name) &&
          oracle_family_legacy_selfcheck(f.name))
        ++n;
    return n;
  };
  auto emit_grammar_generator = [&](const char *name, const char *source,
                                    const char *denom_key, size_t denominator,
                                    const vector<statement_family> &src,
                                    const set<string> &denom_rules) {
    size_t live = live_count(src);
    size_t unsupported = strcmp(name, "ivorysql_oracle") == 0
                             ? count_ivory_unsupported(src) : 0;
    size_t legacy = strcmp(name, "ivorysql_oracle") == 0
                        ? count_ivory_legacy(src) : 0;
    size_t default_scheduled = live > unsupported + legacy
                                   ? live - unsupported - legacy : 0;
    out << "    \"" << name << "\": {\n";
    out << "      \"source_grammar\": \"" << source << "\",\n";
    out << "      \"denominator_key\": \"" << denom_key << "\",\n";
    out << "      \"statement_production_denominator\": " << denominator << ",\n";
    out << "      \"registered_families\": " << src.size() << ",\n";
    out << "      \"live_emittable_families\": " << live << ",\n";
    out << "      \"matrix_unsupported_families\": " << unsupported << ",\n";
    out << "      \"legacy_self_check_disabled_families\": " << legacy << ",\n";
    out << "      \"default_scheduled_families\": " << default_scheduled << ",\n";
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
         "opengauss uses openGauss gram.y (src/common/backend/parser/gram.y); "
         "ivorysql_oracle uses IvorySQL 6.0 ora_gram.y/pl_gram.y; oracle uses "
         "Oracle Database 21c official SQL/PLSQL syntax families (no in-tree "
         "Oracle yacc grammar)\",\n";
  out << "  \"denominators\": {\n";
  out << "    \"postgresql16_gram_y_stmt\": " << pg_productions.size() << ",\n";
  out << "    \"opengauss_gram_y_stmt\": " << opengauss_productions.size() << ",\n";
  out << "    \"ivorysql6_gram_y_stmt\": " << ivory_productions.size() << ",\n";
  out << "    \"ivorysql6_oracle_ora_gram_y_stmt\": " << oracle_productions.size() << "\n";
  out << "  },\n";
  out << "  \"generators\": {\n";
  emit_grammar_generator("pg", "PostgreSQL 16 gram.y",
                         "postgresql16_gram_y_stmt", pg_productions.size(),
                         pg_families, pg_productions);
  out << ",\n";
  emit_grammar_generator("opengauss",
                         "openGauss gram.y (src/common/backend/parser/gram.y)",
                         "opengauss_gram_y_stmt",
                         opengauss_productions.size(), opengauss_families,
                         opengauss_productions);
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
    if (opengauss_names.count(f.name)) {
      if (!first_gen) out << ", ";
      out << "\"opengauss\"";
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
    if (pg_names.count(f.name))
      out << ", \"default_scheduled_pg\": "
          << (f.available != available_syntax_only ? "true" : "false");
    if (opengauss_names.count(f.name))
      out << ", \"default_scheduled_opengauss\": "
          << (f.available != available_syntax_only ? "true" : "false");
    if (ivory_names.count(f.name)) {
      bool sup = oracle_family_ivorysql_supported(f.name);
      bool live = f.available != available_syntax_only;
      out << ", \"ivory_supported\": " << (sup ? "true" : "false")
          << ", \"ivory_legacy_self_check\": "
          << (oracle_family_legacy_selfcheck(f.name) ? "true" : "false")
          << ", \"default_scheduled_ivorysql_oracle\": "
          << (live && sup && !oracle_family_legacy_selfcheck(f.name)
                  ? "true" : "false");
    }
    if (oracle_names.count(f.name))
      out << ", \"default_scheduled_oracle\": "
          << (f.available != available_syntax_only ? "true" : "false");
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
  merged.insert(opengauss_productions.begin(), opengauss_productions.end());
  for (auto &kv : rule_generators)
    merged.insert(kv.first);
  all_rules.assign(merged.begin(), merged.end());
  for (size_t i = 0; i < all_rules.size(); ++i) {
    string rule = all_rules[i];
    auto &fl = by_rule[rule];
    out << "    {\"name\": \"" << rule << "\", \"postgresql16\": "
        << (pg_productions.count(rule) ? "true" : "false")
        << ", \"opengauss\": "
        << (opengauss_productions.count(rule) ? "true" : "false")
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
