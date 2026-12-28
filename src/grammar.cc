#include <typeinfo>
#include <numeric>
#include <algorithm>
#include <stdexcept>
#include <cassert>
#include <set>

#include "random.hh"
#include "relmodel.hh"
#include "grammar.hh"
#include "grammar_ext.hh"
#include "schema.hh"
#include "impedance.hh"
#include "query_depth.hh"
#include "query_budget.hh"

using namespace std;

shared_ptr<table_ref> table_ref::factory(prod *p) {
  if (query_budget::enabled() && !query_budget::can_add_relation(1))
    throw runtime_error("relation budget exhausted");
  try {
    if (p->level < 3 + d6()) {
      if (d6() > 3 && p->level < d6() && query_depth::can_recurse())
	return make_shared<table_subquery>(p);
      if (d6() > 3)
	return make_shared<joined_table>(p);
    }
    if (d6() > 4)
      return make_table_func_ref(p);
    if (d6() > 5)
      return make_values_table_ref(p);
    if (d6() > 3)
      return make_shared<table_or_query_name>(p);
    else
      return make_shared<table_sample>(p);
  } catch (runtime_error &e) {
    p->retry();
  }
  return factory(p);
}

table_or_query_name::table_or_query_name(prod *p) : table_ref(p) {
  t = random_pick(scope->tables);
  query_budget::note_relation();
  refs.push_back(make_shared<aliased_relation>(scope->stmt_uid("ref"), t));
}

void table_or_query_name::out(std::ostream &out) {
  out << t->ident() << " as " << refs[0]->ident();
}

target_table::target_table(prod *p, table *victim) : table_ref(p)
{
  while (! victim
	 || victim->schema == "pg_catalog"
	 || !victim->is_base_table
	 || !victim->columns().size()) {
    struct named_relation *pick = random_pick(scope->tables);
    victim = dynamic_cast<table *>(pick);
    retry();
  }
  victim_ = victim;
  refs.push_back(make_shared<aliased_relation>(scope->stmt_uid("target"), victim));
}

void target_table::out(std::ostream &out) {
  out << victim_->ident() << " as " << refs[0]->ident();
}

table_sample::table_sample(prod *p) : table_ref(p) {
  match();
  retry_limit = 1000; /* retries are cheap here */
  do {
    auto pick = random_pick(scope->schema->base_tables);
    t = dynamic_cast<struct table*>(pick);
    retry();
  } while (!t || !t->is_base_table);
  
  refs.push_back(make_shared<aliased_relation>(scope->stmt_uid("sample"), t));
  query_budget::note_relation();
  // Keep sampled row counts bounded on large tables; percentage still varies.
  percent = 0.1 * (1 + d100() % 100);
  method = (d6() > 2) ? "system" : "bernoulli";
}

void table_sample::out(std::ostream &out) {
  out << t->ident() <<
    " as " << refs[0]->ident() <<
    " tablesample " << method <<
    " (" << percent << ") ";
}

table_subquery::table_subquery(prod *p, bool lateral)
  : table_ref(p), is_lateral(lateral) {
  query_budget::note_relation();
  query_depth::guard g;
  query = make_shared<query_spec>(this, scope, lateral);
  string alias = scope->stmt_uid("subq");
  auto *aliased_rel = &query->select_list->derived_table;
  refs.push_back(make_shared<aliased_relation>(alias, aliased_rel));
}

table_subquery::~table_subquery() { }

void table_subquery::accept(prod_visitor *v) {
  query->accept(v);
  v->visit(this);
}

shared_ptr<join_cond> join_cond::factory(prod *p, table_ref &lhs, table_ref &rhs)
{
     try {
	  if (d6() < 6)
	       return make_shared<expr_join_cond>(p, lhs, rhs);
	  else
	       return make_shared<simple_join_cond>(p, lhs, rhs);
     } catch (runtime_error &e) {
	  p->retry();
     }
     return factory(p, lhs, rhs);
}

simple_join_cond::simple_join_cond(prod *p, table_ref &lhs, table_ref &rhs)
     : join_cond(p, lhs, rhs)
{
retry:
  named_relation *left_rel = &*random_pick(lhs.refs);
  
  if (!left_rel->columns().size())
    { retry(); goto retry; }

  named_relation *right_rel = &*random_pick(rhs.refs);

  column &c1 = random_pick(left_rel->columns());

  for (auto c2 : right_rel->columns()) {
    if (c1.type == c2.type && type_supports_ordering(c1.type)) {
      condition +=
	left_rel->ident() + "." + c1.name + " = " + right_rel->ident() + "." + c2.name + " ";
      lhs_column = c1.name;
      break;
    }
  }
  if (condition == "") {
    retry(); goto retry;
  }
}

void simple_join_cond::out(std::ostream &out) {
     out << condition;
}

expr_join_cond::expr_join_cond(prod *p, table_ref &lhs, table_ref &rhs)
     : join_cond(p, lhs, rhs), joinscope(p->scope)
{
     scope = &joinscope;
     joinscope.refs.clear();
     for (auto ref: lhs.refs)
	  joinscope.refs.push_back(&*ref);
     for (auto ref: rhs.refs)
	  joinscope.refs.push_back(&*ref);
     search = bool_expr::factory(this);
}

void expr_join_cond::out(std::ostream &out) {
     out << *search;
}

using_join_cond::using_join_cond(prod *p, table_ref &lhs, table_ref &rhs)
     : join_cond(p, lhs, rhs)
{
  vector<string> common;
  for (auto &lr : lhs.refs) {
    for (auto &lc : lr->columns()) {
      for (auto &rr : rhs.refs) {
        for (auto &rc : rr->columns()) {
          if (lc.name == rc.name && lc.type == rc.type &&
              type_supports_ordering(lc.type)) {
            if (std::find(common.begin(), common.end(), lc.name) == common.end())
              common.push_back(lc.name);
          }
        }
      }
    }
  }
  if (common.empty())
    fail("no common column for USING join");
  for (size_t i = 0; i < common.size() && i < 2; ++i) {
    if (i) columns += ", ";
    columns += common[i];
  }
}

static bool table_side_unique_names(table_ref &side)
{
  std::set<string> seen;
  for (auto &ref : side.refs)
    for (auto &c : ref->columns()) {
      if (!c.type || c.type->pseudo)
        return false;
      if (!seen.insert(c.name).second)
        return false;
    }
  return true;
}

static bool full_join_side_safe(table_ref &side)
{
  if (side.refs.empty())
    return false;
  for (auto &ref : side.refs) {
    auto *ar = dynamic_cast<aliased_relation *>(ref.get());
    if (!ar)
      return false;
    auto *tab = dynamic_cast<table *>(ar->rel);
    if (!tab || !tab->is_base_table || tab->columns().empty())
      return false;
  }
  return true;
}

static bool can_natural_join(table_ref &lhs, table_ref &rhs)
{
  if (!table_side_unique_names(lhs) || !table_side_unique_names(rhs))
    return false;
  // PostgreSQL catalogs contain an unmodelled "oid" column (the schema
  // loader skips it), which makes NATURAL JOIN output column tracking
  // unreliable. Restrict NATURAL JOIN to user tables and derived relations.
  auto uses_catalog_table = [](table_ref &side) {
    for (auto &ref : side.refs) {
      auto *ar = dynamic_cast<aliased_relation *>(ref.get());
      if (!ar)
        continue;
      auto *tab = dynamic_cast<table *>(ar->rel);
      if (tab && (tab->schema == "pg_catalog" ||
                  tab->schema == "information_schema"))
        return true;
    }
    return false;
  };
  if (uses_catalog_table(lhs) || uses_catalog_table(rhs))
    return false;
  // Common column names must have identical types, otherwise PostgreSQL
  // cannot find the equality operator for the implicit join condition.
  for (auto &lref : lhs.refs)
    for (auto &lc : lref->columns())
      for (auto &rref : rhs.refs)
        for (auto &rc : rref->columns())
          if (lc.name == rc.name &&
              (lc.type != rc.type || !type_supports_ordering(lc.type)))
            return false;
  return true;
}

joined_table::joined_table(prod *p) : table_ref(p) {
  lhs = table_ref::factory(this);
  rhs = table_ref::factory(this);

  int style = d6();
  if (style <= 2) {
    type = "inner";
  } else if (style <= 3) {
    type = "left";
  } else if (style == 4) {
    type = "right";
  } else if (style == 5) {
    type = "full";
  } else {
    if (d6() <= 2) {
      type = "cross";
    } else if (can_natural_join(*lhs, *rhs)) {
      type = "inner";
      natural = true;
    } else {
      type = "inner";
    }
  }

  if (type == "full" &&
      !(full_join_side_safe(*lhs) && full_join_side_safe(*rhs)))
    type = "inner";

  if (type == "cross" || natural) {
    condition = nullptr;
  } else if (type == "full") {
    bool use_using = false;
    if (d6() > 4 && table_side_unique_names(*lhs) &&
        table_side_unique_names(*rhs)) {
      try {
        condition = make_shared<using_join_cond>(this, *lhs, *rhs);
        use_using = true;
      } catch (runtime_error &e) {
        use_using = false;
      }
    }
    if (!use_using)
      condition = make_shared<simple_join_cond>(this, *lhs, *rhs);
  } else {
    bool use_using = false;
    if (d6() > 4 && table_side_unique_names(*lhs) &&
        table_side_unique_names(*rhs)) {
      try {
        condition = make_shared<using_join_cond>(this, *lhs, *rhs);
        use_using = true;
      } catch (runtime_error &e) {
        use_using = false;
      }
    }
    if (!use_using) {
      if (type == "inner")
        condition = join_cond::factory(this, *lhs, *rhs);
      else {
        try {
          condition = make_shared<simple_join_cond>(this, *lhs, *rhs);
        } catch (runtime_error &e) {
          condition = join_cond::factory(this, *lhs, *rhs);
        }
      }
    }
  }

  for (auto ref: lhs->refs)
    refs.push_back(ref);
  for (auto ref: rhs->refs)
    refs.push_back(ref);
}

void joined_table::out(std::ostream &out) {
  auto print_side = [&out](table_ref &side) {
    if (dynamic_cast<joined_table*>(&side))
      out << "(" << side << ")";
    else
      out << side;
  };
  print_side(*lhs);
  indent(out);
  if (type == "cross") {
    out << "cross join ";
    print_side(*rhs);
  } else if (natural) {
    out << "natural " << type << " join ";
    print_side(*rhs);
  } else if (dynamic_cast<using_join_cond*>(condition.get())) {
    out << type << " join ";
    print_side(*rhs);
    indent(out);
    out << *condition;
  } else {
    out << type << " join ";
    print_side(*rhs);
    indent(out);
    out << "on (" << *condition << ")";
  }
}

void table_subquery::out(std::ostream &out) {
  if (is_lateral)
    out << "lateral ";
  out << "(" << *query << ") as " << refs[0]->ident();
}

void from_clause::out(std::ostream &out) {
  if (! reflist.size())
    return;
  out << "from ";

  for (auto r = reflist.begin(); r < reflist.end(); r++) {
    indent(out);
    out << **r;
    if (r + 1 != reflist.end())
      out << ",";
  }
}

from_clause::from_clause(prod *p) : prod(p) {
  reflist.push_back(table_ref::factory(this));
  for (auto r : reflist.back()->refs)
    scope->refs.push_back(&*r);

  const std::size_t max_items =
      query_budget::enabled()
          ? static_cast<std::size_t>(query_budget::max_from_items())
          : static_cast<std::size_t>(-1);
  while (reflist.size() < max_items && d6() > 4) {
    if (!impedance::matched(typeid(lateral_subquery)))
      break;
    // add another FROM item (comma separated / implicit cross join)
    bool allow_lateral =
        !(scope->schema && scope->schema->generator) ||
        scope->schema->generator->allow_lateral_subquery();
    if (d6() > 3 && query_depth::can_recurse() && allow_lateral) {
      reflist.push_back(make_shared<lateral_subquery>(this));
    } else {
      reflist.push_back(table_ref::factory(this));
    }
    for (auto r : reflist.back()->refs)
      scope->refs.push_back(&*r);
  }
}

select_list::select_list(prod *p) : prod(p)
{
  const std::size_t max_items =
      query_budget::enabled()
          ? static_cast<std::size_t>(query_budget::max_select_items())
          : static_cast<std::size_t>(-1);
  do {
    shared_ptr<value_expr> e = value_expr::factory(this);
    value_exprs.push_back(e);
    ostringstream name;
    name << "c" << columns++;
    sqltype *t=e->type;
    assert(t);
    derived_table.columns().push_back(column(name.str(), t));
  } while (value_exprs.size() < max_items && d6() > 1);
}

select_list::select_list(prod *p, const std::vector<sqltype*> *target_types)
  : prod(p)
{
  for (auto t : *target_types) {
    shared_ptr<value_expr> e = value_expr::factory(this, t);
    e = ensure_type(this, e, t);
    value_exprs.push_back(e);
    ostringstream name;
    name << "c" << columns++;
    derived_table.columns().push_back(column(name.str(), t));
  }
}

void select_list::out(std::ostream &out)
{
  int i = 0;
  for (auto expr = value_exprs.begin(); expr != value_exprs.end(); expr++) {
    indent(out);
    out << **expr << " as " << derived_table.columns()[i].name;
    i++;
    if (expr+1 != value_exprs.end())
      out << ", ";
  }
}

void query_spec::out(std::ostream &out) {
  rendered_rhs_forms_.clear();
  out << "select " << set_quantifier;
  if (!distinct_on.empty()) {
    out << " on (";
    for (size_t i = 0; i < distinct_on.size(); ++i) {
      if (i) out << ", ";
      out << *distinct_on[i];
    }
    out << ")";
  }
  out << " " << *select_list;
  indent(out);
  out << *from_clause;
  if (search) {
    indent(out);
    out << "where ";
    out << *search;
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
  if (limit_clause.length()) {
    indent(out);
    out << limit_clause;
  }
  // Only the exact, unwrapped root query_spec currently has reviewed source
  // RHS mappings. Record from the emitted AST, not a keyword scan and not the
  // pre-render choice list from speculative or nested nodes.
  if (out.good() && !pprod && myscope.subquery_depth == 0 &&
      typeid(*this) == typeid(query_spec)) {
    rendered_rhs_forms_.push_back(search ? "query_spec.root.where.included"
                                        : "query_spec.root.where.omitted");
    if (!chosen_limit_form_.empty() && !limit_clause.empty() &&
        chosen_limit_text_ == limit_clause)
      rendered_rhs_forms_.push_back("query_spec.root.limit." +
                                    chosen_limit_form_);
  }
}

struct for_update_verify : prod_visitor {
  virtual void visit(prod *p) {
    if (dynamic_cast<window_function*>(p))
      throw("window function");
    joined_table* join = dynamic_cast<joined_table*>(p);
    if (join && (join->type != "inner" || join->natural))
      throw("outer join");
    query_spec* subquery = dynamic_cast<query_spec*>(p);
    if (subquery) {
      subquery->set_quantifier = "";
      subquery->distinct_on.clear();
    }
    table_or_query_name* tab = dynamic_cast<table_or_query_name*>(p);
    if (tab) {
      table *actual_table = dynamic_cast<table*>(tab->t);
      if (actual_table && !actual_table->is_insertable)
	throw("read only");
      if (actual_table->name.find("pg_"))
	throw("catalog");
    }
    table_sample* sample = dynamic_cast<table_sample*>(p);
    if (sample) {
      table *actual_table = dynamic_cast<table*>(sample->t);
      if (actual_table && !actual_table->is_insertable)
	throw("read only");
      if (actual_table->name.find("pg_"))
	throw("catalog");
    }
  } ;
};


select_for_update::select_for_update(prod *p, struct scope *s, bool lateral)
  : query_spec(p,s,lateral)
{
  static const char *modes[] = {
    "update",
    "share",
    "no key update",
    "key share",
  };

  try {
    for_update_verify v1;
    this->accept(&v1);

  } catch (const char* reason) {
    lockmode = 0;
    return;
  }
  lockmode = modes[d6()%(sizeof(modes)/sizeof(*modes))];
  set_quantifier = ""; // disallow distinct
  distinct_on.clear();
}

void select_for_update::out(std::ostream &out) {
  query_spec::out(out);
  if (lockmode) {
    indent(out);
    out << " for " << lockmode;
  }
}

query_spec::query_spec(prod *p, struct scope *s, bool lateral,
                       const std::vector<sqltype*> *target_types) :
  prod(p), myscope(s)
{
  scope = &myscope;
  scope->subquery_depth = query_depth::current();
  scope->tables = s->tables;

  if (lateral)
    scope->refs = s->refs;
  else
    scope->refs.clear();
  
  from_clause = make_shared<struct from_clause>(this);
  if (target_types)
    select_list = make_shared<struct select_list>(this, target_types);
  else
    select_list = make_shared<struct select_list>(this);
  
  set_quantifier = "";
  if (d6() == 1 && !select_list->value_exprs.empty()) {
    bool all_orderable = true;
    for (auto &e : select_list->value_exprs)
      if (!e->type || !type_supports_ordering(e->type)) {
        all_orderable = false;
        break;
      }
    if (all_orderable)
      set_quantifier = "distinct";
  }

  // DISTINCT ON is PostgreSQL/IvorySQL-PG syntax, not Oracle syntax.
  if (set_quantifier == "distinct" &&
      scope->schema->generator->allow_distinct_on() &&
      !scope->refs.empty() && d6() > 2) {
    int n = 1 + (d6() % 2);
    for (int i = 0; i < n; ++i) {
      auto c = pick_ordering_column(this);
      if (c)
        distinct_on.push_back(c);
    }
  }

  if (d6() > 2 && select_list->value_exprs.size()) {
    if (!distinct_on.empty()) {
      // PostgreSQL requires DISTINCT ON expressions to match the initial
      // ORDER BY expressions.
      if (order_by.empty()) {
        for (auto &e : distinct_on) {
          sort_item item;
          item.expr = e;
          if (d6() == 1) item.direction = "asc";
          else if (d6() == 1) item.direction = "desc";
          if (d6() > 5) item.nulls = (d6() > 3) ? "first" : "last";
          order_by.push_back(item);
        }
      }
    } else {
      vector<size_t> orderable;
      for (size_t i = 0; i < select_list->value_exprs.size(); ++i)
        if (select_list->value_exprs[i]->type &&
            type_supports_ordering(select_list->value_exprs[i]->type))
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
  }

  const string depth_tag = "query_spec/depth=" + to_string(scope->subquery_depth);
  int where_choice = grammar_tree::choose_ast_branch(
      depth_tag + "/where", {"omitted", "included"}, d6() > 1 ? 1 : 0,
      syntax_decisions);
  if (where_choice == 1)
    search = bool_expr::factory(this);
  else
    search = nullptr;

  int has_limit = grammar_tree::choose_ast_branch(
      depth_tag + "/limit", {"omitted", "included"}, d6() > 2 ? 1 : 0,
      syntax_decisions);
  if (has_limit == 1) {
    ostringstream cons;
    int old_choice = d6() - 1;
    bool allow_ties = !order_by.empty() && set_quantifier != "distinct";
    if (allow_ties && scope && scope->schema && scope->schema->generator)
      allow_ties = scope->schema->generator->allow_fetch_with_ties();
    vector<string> forms = {"limit", "limit_offset", "offset_rows", "fetch_only", "offset_fetch"};
    if (allow_ties)
      forms.push_back("fetch_with_ties");
    if (old_choice == 5 && !allow_ties)
      old_choice = 0;
    int choice = grammar_tree::choose_ast_branch(
        depth_tag + "/limit_form", forms, old_choice, syntax_decisions);
    if (choice == 0) {
      cons << "limit " << d100() + d100();
    } else if (choice == 1) {
      cons << "limit " << d100() + d100() << " offset " << (d6() % 10);
    } else if (choice == 2) {
      cons << "offset " << (d6() % 10) << " rows";
    } else if (choice == 3) {
      cons << "fetch first " << (1 + d6() % 10) << " "
           << ((d6() > 3) ? "rows" : "row") << " only";
    } else if (choice == 4) {
      cons << "offset " << (d6() % 5) << " rows fetch next "
           << (1 + d6() % 10) << " rows only";
    } else {
      cons << "fetch first " << (1 + d6() % 10) << " rows with ties";
    }
    limit_clause = cons.str();
    chosen_limit_form_ = forms.at(static_cast<size_t>(choice));
    chosen_limit_text_ = limit_clause;
  }
}

long prepare_stmt::seq;

void modifying_stmt::pick_victim(bool avoid_referenced)
{
  vector<table *> candidates;
  for (auto *rel : scope->tables) {
    auto *tab = dynamic_cast<table *>(rel);
    if (tab && tab->schema != "pg_catalog" &&
        tab->schema != "information_schema" && tab->schema != "sys" &&
        tab->is_base_table && !tab->columns().empty())
      candidates.push_back(tab);
  }
  if (avoid_referenced) {
    vector<table *> unreferenced;
    for (auto *tab : candidates)
      if (!tab->referenced_by_fk)
        unreferenced.push_back(tab);
    if (!unreferenced.empty())
      candidates.swap(unreferenced);
  }
  if (candidates.empty())
    throw runtime_error("no base table available for modifying statement");
  victim = random_pick(candidates);
}

modifying_stmt::modifying_stmt(prod *p, struct scope *s, table *victim,
                               bool avoid_referenced)
  : prod(p), myscope(s)
{
  scope = &myscope;
  scope->tables = s->tables;

  /* the parameter shadows the member */
  if (victim)
    this->victim = victim;
  else
    pick_victim(avoid_referenced);
}


delete_stmt::delete_stmt(prod *p, struct scope *s, table *v)
  : modifying_stmt(p, s, v, true) {
  scope->refs.push_back(victim);
  search = bool_expr::factory(this);
}

delete_returning::delete_returning(prod *p, struct scope *s, table *victim)
  : delete_stmt(p, s, victim) {
  match();
  select_list = make_shared<struct select_list>(this);
}

static bool is_unique_key_column(table *t, const string &col)
{
  for (auto &key : t->unique_keys)
    if (std::find(key.begin(), key.end(), col) != key.end())
      return true;
  return false;
}

static shared_ptr<value_expr> make_key_expr(prod *p, column &col)
{
  sqltype *t = col.type;
  if (!t)
    return ensure_type(p, value_expr::factory(p, t), t);
  int n = 1 + d100() * 10000 + d100() * 100 + d100();
  string s = to_string(n);
  const string nm = schema::base_type_name(t->name);
  if (nm == "int2" || nm == "int4" || nm == "int8" ||
      nm == "numeric" || nm == "float4" || nm == "float8")
    return make_shared<literal_expr>(p, t, s);
  if (nm == "text" || nm == "varchar" || nm == "bpchar" || nm == "name")
    return make_shared<literal_expr>(p, t, "'k" + s + "'");
  if (nm == "uuid") {
    string hex = "000000000000";
    for (int i = 11; i >= 0 && n; --i) {
      hex[i] = "0123456789abcdef"[n % 16];
      n /= 16;
    }
    return make_shared<literal_expr>(p, t,
      "'00000000-0000-0000-0000-" + hex + "'");
  }
  if (nm == "date")
    return make_shared<literal_expr>(p, t, "'2020-01-15'");
  if (nm == "timestamp" || nm == "timestamptz")
    return make_shared<literal_expr>(p, t, "'2020-01-15 12:34:56'");
  if (nm == "time")
    return make_shared<literal_expr>(p, t, "'12:34:56'");
  if (nm == "bool")
    return make_shared<literal_expr>(p, t, (n % 2) ? "true" : "false");
  return ensure_type(p, value_expr::factory(p, t), t);
}

insert_stmt::insert_stmt(prod *p, struct scope *s, table *v,
                         bool full_columns, bool default_values)
  : modifying_stmt(p, s, v)
{
  match();
  if (default_values)
    return;

  auto &cols = victim->columns();
  auto needs_value = [&](column &col) {
    return is_unique_key_column(victim, col.name) ||
           (col.not_null && !col.has_default);
  };
  auto make_typed_literal = [&](column &col) -> shared_ptr<value_expr> {
      const type_value::spec *base_sp = scope->schema->find_type_spec(col.type);
      if (!base_sp)
        return shared_ptr<value_expr>();
      type_value::spec sp = *base_sp;
      if (!col.type_decl.empty())
        type_value::apply_type_declaration(col.type_decl, sp);
      if (sp.kind == type_value::family::unknown && sp.labels.empty())
        return shared_ptr<value_expr>();
      // Keep rows valid: boundary and normal values only; failure literals are
      // exercised by value expressions, not table fixtures.
      type_value::mode m = (d6() > 3) ? type_value::mode::boundary
                                      : type_value::mode::normal;
      string literal = type_value::literal(sp, smith::rng, m);
      if (literal.empty())
        return shared_ptr<value_expr>();
      return make_shared<literal_expr>(this, col.type,
        "cast(" + literal + " as " + col.type->name + ")");
    };
    auto make_value = [&](column &col) -> shared_ptr<value_expr> {
    if (col.is_foreign_key && !col.not_null)
      return make_shared<literal_expr>(this, col.type,
                                       "cast(null as " + col.type->name + ")");
    if (is_unique_key_column(victim, col.name) ||
        (col.not_null && !col.has_default))
      return make_key_expr(this, col);
    if (d6() > 3) {
      auto typed = make_typed_literal(col);
      if (typed)
        return typed;
    }
    auto expr = value_expr::factory(this, col.type);
    return ensure_type(this, expr, col.type);
  };
  if (full_columns || d6() <= 3) {
    for (auto &col : cols) {
      value_exprs.push_back(make_value(col));
      column_names.push_back(col.name);
    }
  } else {
    for (auto &col : cols) {
      if (!needs_value(col) && d6() <= 2)
        continue;
      value_exprs.push_back(make_value(col));
      column_names.push_back(col.name);
    }
    if (value_exprs.empty()) {
      auto &col = random_pick(cols);
      value_exprs.push_back(make_value(col));
      column_names.push_back(col.name);
    }
    explicit_columns = true;
  }
  if (allow_returning && d6() > 5)
    returning = true;
}

void insert_stmt::out(std::ostream &out)
{
  out << "insert into " << victim->ident() << " ";

  if (!value_exprs.size()) {
    out << "default values";
    if (returning)
      out << " returning *";
    return;
  }

  if (explicit_columns) {
    out << "(";
    for (size_t i = 0; i < column_names.size(); ++i) {
      if (i) out << ", ";
      out << column_names[i];
    }
    out << ") ";
  }

  out << "values (";
  
  for (auto expr = value_exprs.begin();
       expr != value_exprs.end();
       expr++) {
    indent(out);
    out << **expr;
    if (expr+1 != value_exprs.end())
      out << ", ";
  }
  out << ")";
  if (returning)
    out << " returning *";
}

set_list::set_list(prod *p, table *target, const vector<string> &avoid) : prod(p)
{
  auto avoided = [&](const string &name) {
    return std::find(avoid.begin(), avoid.end(), name) != avoid.end();
  };
  vector<column *> candidates;
  for (auto &col : target->columns())
    if (!avoided(col.name) && !col.is_foreign_key &&
        !is_unique_key_column(target, col.name))
      candidates.push_back(&col);
  if (candidates.empty())
    for (auto &col : target->columns())
      if (!avoided(col.name))
        candidates.push_back(&col);
  if (candidates.empty())
    fail("no updatable column available for SET list");
  do {
    for (auto colp : candidates) {
      if (d6() < 4)
	continue;
      column &col = *colp;
      auto expr = value_expr::factory(this, col.type);
      expr = ensure_type(this, expr, col.type);
      value_exprs.push_back(expr);
      names.push_back(col.name);
    }
  } while (!names.size());
}

void set_list::out(std::ostream &out)
{
  assert(names.size());
  out << " set ";
  for (size_t i = 0; i < names.size(); i++) {
    indent(out);
    out << names[i] << " = " << *value_exprs[i];
    if (i+1 != names.size())
      out << ", ";
  }
}

update_stmt::update_stmt(prod *p, struct scope *s, table *v)
  : modifying_stmt(p, s, v) {
  scope->refs.push_back(victim);
  if (d6() > 3) {
    try {
      from_table = table_ref::factory(this);
      for (auto r : from_table->refs)
        scope->refs.push_back(&*r);
    } catch (runtime_error &e) {
      from_table.reset();
    }
  }
  search = bool_expr::factory(this);
  set_list = make_shared<struct set_list>(this, victim);
}

void update_stmt::out(std::ostream &out)
{
  out << "update " << victim->ident() << *set_list;
  if (from_table) {
    indent(out);
    out << "from " << *from_table;
  }
  indent(out);
  out << "where " << *search;
}

update_returning::update_returning(prod *p, struct scope *s, table *v)
  : update_stmt(p, s, v) {
  match();

  select_list = make_shared<struct select_list>(this);
}


upsert_stmt::upsert_stmt(prod *p, struct scope *s, table *v)
  : insert_stmt(p,s,v,true)
{
  match();
  allow_returning = false;
  returning = false;

  if (victim->constraints.empty() && victim->unique_keys.empty())
    fail("need table w/ constraint for upsert");

  scope->refs.push_back(victim);
  set_list = std::make_shared<struct set_list>(this, victim);
  search = bool_expr::factory(this);
  do_nothing = (d6() > 4);
  if (!victim->unique_keys.empty() && d6() > 3) {
    conflict_columns = true;
    conflict_cols = random_pick(victim->unique_keys);
  } else {
    if (victim->constraints.empty()) {
      conflict_columns = true;
      conflict_cols = random_pick(victim->unique_keys);
    } else {
      constraint = random_pick(victim->constraints);
    }
  }
}

void upsert_stmt::out(std::ostream &out)
{
  insert_stmt::out(out);
  out << " on conflict ";
  if (conflict_columns) {
    out << "(";
    for (size_t i = 0; i < conflict_cols.size(); ++i) {
      if (i) out << ", ";
      out << conflict_cols[i];
    }
    out << ")";
  } else {
    out << "on constraint " << constraint;
  }
  if (do_nothing) {
    out << " do nothing";
  } else {
    out << " do update " << *set_list << " where " << *search;
  }
}

void common_table_expression::accept(prod_visitor *v)
{
  v->visit(this);
  for(auto q : with_queries)
    q->accept(v);
  query->accept(v);
}

common_table_expression::common_table_expression(prod *parent, struct scope *s)
  : prod(parent), myscope(s)
{
  scope = &myscope;
  {
    query_depth::guard g;
    do {
      shared_ptr<query_spec> query = make_shared<query_spec>(this, s);
      with_queries.push_back(query);
      string alias = scope->stmt_uid("jennifer");
      auto *relation = &query->select_list->derived_table;
      auto aliased_rel = make_shared<aliased_relation>(alias, relation);
      refs.push_back(aliased_rel);
      scope->tables.push_back(&*aliased_rel);
      int style = d6();
      if (style == 1)
        materialized.push_back("materialized ");
      else if (style == 2)
        materialized.push_back("not materialized ");
      else
        materialized.push_back("");
      with_column_list.push_back(d6() > 3);
    } while (d6() > 2);
  }

 retry:
  do {
    auto pick = random_pick(s->tables);
    scope->tables.push_back(pick);
  } while (d6() > 3);
  try {
    query = make_shared<query_spec>(this, scope);
  } catch (runtime_error &e) {
    retry();
    goto retry;
  }

}

void common_table_expression::out(std::ostream &out)
{
  out << "WITH " ;
  for (size_t i = 0; i < with_queries.size(); i++) {
    indent(out);
    out << refs[i]->ident();
    auto q = dynamic_pointer_cast<query_spec>(with_queries[i]);
    if (i < with_column_list.size() && with_column_list[i] && q) {
      out << "(";
      auto &cols = q->select_list->derived_table.columns();
      for (size_t j = 0; j < cols.size(); ++j) {
        if (j) out << ", ";
        out << cols[j].name;
      }
      out << ")";
    }
    out << " AS ";
    if (i < materialized.size())
      out << materialized[i];
    out << "(" << *with_queries[i] << ")";
    if (i+1 != with_queries.size())
      out << ", ";
    indent(out);
  }
  out << *query;
  indent(out);
}

struct merge_single_source : table_ref {
  table *t;
  string alias;
  merge_single_source(prod *p) : table_ref(p) {
    vector<table *> candidates;
    for (auto *cand : scope->schema->base_tables) {
      if (!cand || !cand->is_base_table || cand->columns().empty())
        continue;
      if (cand->schema == "pg_catalog" || cand->schema == "information_schema" ||
          cand->schema == "sys")
        continue;
      candidates.push_back(cand);
    }
    if (candidates.empty())
      fail("no source table available for MERGE");
    t = random_pick(candidates);
    alias = scope->stmt_uid("src");
    refs.push_back(make_shared<aliased_relation>(alias, t));
  }
  virtual void out(std::ostream &out) override {
    out << "(select * from " << t->ident() << " limit 1) as " << alias;
  }
};

merge_stmt::merge_stmt(prod *p, struct scope *s, table *v)
     : modifying_stmt(p,s,v) {
  match();
  // Multiple source rows matching the same target can insert identical
  // constant key values; pick a table without unique keys for MERGE.
  if (!victim->unique_keys.empty()) {
    vector<table *> alt;
    for (auto *rel : scope->tables) {
      auto *t = dynamic_cast<table *>(rel);
      if (t && t->schema != "pg_catalog" && t->schema != "information_schema" &&
          t->schema != "sys" && t->is_base_table && !t->columns().empty() &&
          t->unique_keys.empty())
        alt.push_back(t);
    }
    if (alt.empty())
      fail("no table without unique keys available for MERGE");
    victim = random_pick(alt);
  }
  target_table_ = make_shared<target_table>(this, victim);
  data_source = make_shared<merge_single_source>(this);
//   join_condition = join_cond::factory(this, *target_table_, *data_source);
  join_condition = make_shared<simple_join_cond>(this, *target_table_, *data_source);


  /* Put data_source into scope but not target_table.  Visibility of
     the latter varies depending on kind of when clause. */
//   for (auto r : data_source->refs)
//     scope->refs.push_back(&*r);

  clauselist.push_back(when_clause::factory(this));
  if (scope->schema->generator->allow_multiple_merge_when())
    while (d6()>4)
      clauselist.push_back(when_clause::factory(this));
}

void merge_stmt::out(std::ostream &out)
{
     out << "MERGE INTO " << *target_table_;
     indent(out);
     out << "USING " << *data_source;
     indent(out);
     out << "ON " << *join_condition;
     indent(out);
     for (auto p : clauselist) {
       out << *p;
       indent(out);
     }
}

void merge_stmt::accept(prod_visitor *v)
{
  v->visit(this);
  target_table_->accept(v);
  data_source->accept(v);
  join_condition->accept(v);
  for (auto p : clauselist)
    p->accept(v);
    
}

when_clause::when_clause(merge_stmt *p)
  : prod(p)
{
  condition = bool_expr::factory(this);
  matched = d6() > 3;
  emit_condition = scope->schema->generator->allow_merge_when_condition();
  avoid_all_on_columns =
    scope->schema->generator->merge_avoids_all_on_columns();
}

void when_clause::out(std::ostream &out)
{
  out << (matched ? "WHEN MATCHED " : "WHEN NOT MATCHED");
  indent(out);
  if (emit_condition)
    out << "AND " << *condition;
  indent(out);
  out << " THEN ";
  out << (matched ? "DELETE" : "DO NOTHING");
}

void when_clause::accept(prod_visitor *v)
{
  v->visit(this);
  condition->accept(v);
}

when_clause_update::when_clause_update(merge_stmt *p)
  : when_clause(p), myscope(p->scope)
{
  myscope.tables = scope->tables;
  myscope.refs = scope->refs;
  scope = &myscope;
  scope->refs.push_back(&*(p->target_table_->refs[0]));
  
  vector<string> avoid_columns;
  if (auto *sjc = dynamic_cast<simple_join_cond *>(p->join_condition.get())) {
    if (!sjc->lhs_column.empty())
      avoid_columns.push_back(sjc->lhs_column);
    if (avoid_all_on_columns) {
      // Oracle also rejects updating a target column whose name appears
      // anywhere in the ON clause text.
      for (auto &col : p->victim->columns()) {
        if (sjc->condition.find("." + col.name) != string::npos &&
            std::find(avoid_columns.begin(), avoid_columns.end(), col.name) ==
                avoid_columns.end())
          avoid_columns.push_back(col.name);
      }
    }
  }
  set_list = std::make_shared<struct set_list>(this, p->victim, avoid_columns);
}

void when_clause_update::out(std::ostream &out) {
  out << "WHEN MATCHED";
  if (emit_condition)
    out << " AND " << *condition;
  indent(out);
  out << " THEN UPDATE " << *set_list;
}

void when_clause_update::accept(prod_visitor *v)
{
  v->visit(this);
  set_list->accept(v);
}


when_clause_insert::when_clause_insert(struct merge_stmt *p)
  : when_clause(p)
{
  for (auto col : p->victim->columns()) {
    auto expr = value_expr::factory(this, col.type);
    assert(expr->type == col.type);
    exprs.push_back(expr);
  }
}

void when_clause_insert::out(std::ostream &out) {
  out << "WHEN NOT MATCHED";
  if (emit_condition)
    out << " AND " << *condition;
  indent(out);
  out << " THEN INSERT VALUES ( ";

  for (auto expr = exprs.begin();
       expr != exprs.end();
       expr++) {
    out << **expr;
    if (expr+1 != exprs.end())
      out << ", ";
  }
  out << ")";

}

void when_clause_insert::accept(prod_visitor *v)
{
  v->visit(this);
  for (auto p : exprs)
    p->accept(v);
}

shared_ptr<when_clause> when_clause::factory(struct merge_stmt *p)
{
  try {
    switch(d6()) {
    case 1:
    case 2:
      return make_shared<when_clause_insert>(p);
    case 3:
    case 4:
      return make_shared<when_clause_update>(p);
    default:
      if (!p->scope->schema->generator->allow_merge_delete_or_nothing()) {
        shared_ptr<when_clause> wc;
        if (d6() > 3)
          wc = make_shared<when_clause_update>(p);
        else
          wc = make_shared<when_clause_insert>(p);
        return wc;
      }
      return make_shared<when_clause>(p);
    }
  } catch (runtime_error &e) {
    p->retry();
  }
  return factory(p);
}

