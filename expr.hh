/// @file
/// @brief grammar: Value expression productions

#ifndef EXPR_HH
#define EXPR_HH

#include "prod.hh"
#include "schema.hh"
#include <string>

using std::shared_ptr;
using std::vector;
using std::string;

struct value_expr: prod {
  sqltype *type;
  virtual void out(std::ostream &out) = 0;
  virtual ~value_expr() { }
  value_expr(prod *p) : prod(p) { }
  static shared_ptr<value_expr> factory(prod *p, sqltype *type_constraint = 0);
};

struct column_reference;
inline std::string column_reference_name(prod *p, const std::string &name)
{
  if (!p || !p->scope || !p->scope->schema || !p->scope->schema->generator)
    return name;
  return p->scope->schema->generator->render_column_name(name);
}
bool type_supports_ordering(sqltype *t);
std::shared_ptr<column_reference> pick_ordering_column(prod *p);
std::shared_ptr<value_expr> ensure_type(prod *p,
                                        std::shared_ptr<value_expr> e,
                                        sqltype *target);

struct literal_expr : value_expr {
  std::string literal;
  literal_expr(prod *p, sqltype *t, const std::string &lit)
    : value_expr(p), literal(lit) { type = t; }
  virtual void out(std::ostream &out) { out << literal; }
  virtual void accept(prod_visitor *v) { v->visit(this); }
};

struct case_expr : value_expr {
  shared_ptr<value_expr> condition;
  shared_ptr<value_expr> true_expr;
  shared_ptr<value_expr> false_expr;
  case_expr(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out);
  virtual void accept(prod_visitor *v);
};

struct bool_expr;

struct funcall : value_expr {
  routine *proc;
  bool is_aggregate;
  bool distinct = false;
  bool guard_second_zero = false;
  vector<shared_ptr<value_expr> > parms;
  shared_ptr<bool_expr> filter;
  virtual void out(std::ostream &out);
  virtual ~funcall() { }
  funcall(prod *p, sqltype *type_constraint = 0, bool agg = 0);
  virtual void accept(prod_visitor *v);
};

struct atomic_subselect : value_expr {
  table *tab;
  column *col;
  int offset;
  routine *agg;
  atomic_subselect(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out);
};

struct const_expr: value_expr {
  std::string expr;
  const_expr(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out) { out << expr; }
  virtual ~const_expr() { }
};

struct column_reference: value_expr {
  column_reference(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out) { out << reference; }
  std::string reference;
  virtual ~column_reference() { }

protected:
  // A closed production may already have selected a visible, typed pair.
  // Share the spelling and type assignment with the random constructor.
  column_reference(prod *p, const std::pair<named_relation *, column> &picked)
    : value_expr(p) { assign_reference(*picked.first, picked.second); }
  void assign_reference(named_relation &r, const column &c) {
    reference = r.ident() + "." + column_reference_name(this, c.name);
    type = c.type;
  }
};

struct coalesce : value_expr {
  const char *abbrev_;
  vector<shared_ptr<value_expr> > value_exprs;
  virtual ~coalesce() { };
  coalesce(prod *p, sqltype *type_constraint = 0, const char *abbrev = "coalesce");
  virtual void out(std::ostream &out);
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto p : value_exprs)
      p->accept(v);
  }
};

struct nullif : coalesce {
 virtual ~nullif() { };
     nullif(prod *p, sqltype *type_constraint = 0)
	  : coalesce(p, type_constraint, "nullif")
	  { };
};

struct bool_expr : value_expr {
  virtual ~bool_expr() { }
  bool_expr(prod *p) : value_expr(p) { type = scope->schema->booltype; }
  static shared_ptr<bool_expr> factory(prod *p);
};

struct truth_value : bool_expr {
  virtual ~truth_value() { }
  const char *op;
  virtual void out(std::ostream &out) { out << op; }
  truth_value(prod *p) : bool_expr(p) {
    op = ( (d6() < 4) ? scope->schema->true_literal : scope->schema->false_literal);
  }
};

struct null_predicate : bool_expr {
  virtual ~null_predicate() { }
  const char *negate;
  shared_ptr<value_expr> expr;
  null_predicate(prod *p) : bool_expr(p) {
    negate = ((d6()<4) ? "not " : "");
    expr = value_expr::factory(this);
  }
  virtual void out(std::ostream &out) {
    out << *expr << " is " << negate << "NULL";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    expr->accept(v);
  }
};

struct exists_predicate : bool_expr {
  shared_ptr<struct query_spec> subquery;
  virtual ~exists_predicate() { }
  exists_predicate(prod *p);
  virtual void out(std::ostream &out);
  virtual void accept(prod_visitor *v);
};

struct bool_binop : bool_expr {
  shared_ptr<value_expr> lhs, rhs;
  bool_binop(prod *p) : bool_expr(p) { }
  virtual void out(std::ostream &out) = 0;
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
    rhs->accept(v);
  }
};

struct bool_term : bool_binop {
  virtual ~bool_term() { }
  const char *op;
  virtual void out(std::ostream &out) {
    out << "(" << *lhs << ") ";
    indent(out);
    out << op << " (" << *rhs << ")";
  }
  bool_term(prod *p) : bool_binop(p)
  {
    op = ((d6()<4) ? "or" : "and");
    lhs = bool_expr::factory(this);
    rhs = bool_expr::factory(this);
  }
};

struct distinct_pred : bool_binop {
  distinct_pred(prod *p);
  virtual ~distinct_pred() { };
  virtual void out(std::ostream &o) {
    o << *lhs << " is distinct from " << *rhs;
  }
};

struct comparison_op : bool_binop {
  op *oper;
  comparison_op(prod *p);
  virtual ~comparison_op() { };
  virtual void out(std::ostream &o) {
    o << *lhs << " " << oper->name << " " << *rhs;
  }

protected:
  // A fixed production resolves the signature before building its operands.
  comparison_op(prod *p, op &selected) : bool_binop(p), oper(&selected) {}
};

struct window_function : value_expr {
  virtual void out(std::ostream &out);
  virtual ~window_function() { }
  window_function(prod *p, sqltype *type_constraint);
  // Either a real window function (row_number, rank, ...) or an aggregate
  // function used with OVER (...).
  routine *wproc = 0;
  vector<shared_ptr<value_expr> > wparms;
  vector<shared_ptr<column_reference> > partition_by;
  vector<shared_ptr<column_reference> > order_by;
  shared_ptr<funcall> aggregate;
  std::string frame;
  static bool allowed(prod *pprod);
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    if (aggregate)
      aggregate->accept(v);
    for (auto p : wparms)
      p->accept(v);
    for (auto p : partition_by)
      p->accept(v);
    for (auto p : order_by)
      p->accept(v);
  }
};

struct cast_wrapper : value_expr {
  shared_ptr<value_expr> operand;
  sqltype *target;
  cast_wrapper(prod *p, shared_ptr<value_expr> operand, sqltype *target);
  virtual void out(std::ostream &out) {
    out << "cast((" << *operand << ") as " << target->name << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    operand->accept(v);
  }
};

struct cast_expr : value_expr {
  shared_ptr<value_expr> operand;
  sqltype *target;
  cast_expr(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out) {
    out << "cast((" << *operand << ") as " << target->name << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    operand->accept(v);
  }
};

struct operator_expr : value_expr {
  op *oper;
  shared_ptr<value_expr> lhs, rhs;
  bool guard_zero = false;
  operator_expr(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out) {
    out << "(" << *lhs << " " << oper->name << " ";
    if (guard_zero)
      out << "nullif(" << *rhs << ", 0)";
    else
      out << *rhs;
    out << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
    rhs->accept(v);
  }
};

struct between_pred : bool_expr {
  shared_ptr<value_expr> expr, low, high;
  bool negate = false;
  bool symmetric = false;
  between_pred(prod *p);
  virtual void out(std::ostream &out) {
    out << "(" << *expr << (negate ? " not between " : " between ")
        << (symmetric ? "symmetric " : "") << *low << " and " << *high << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    expr->accept(v);
    low->accept(v);
    high->accept(v);
  }
};

struct like_pred : bool_expr {
  const char *oper = "like";
  bool negate = false;
  bool has_escape = false;
  shared_ptr<value_expr> lhs, pattern;
  like_pred(prod *p);
  virtual void out(std::ostream &out) {
    out << "(" << *lhs << (negate ? " not " : " ") << oper << " " << *pattern;
    if (has_escape)
      out << " escape '!'";
    out << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
    pattern->accept(v);
  }
};

struct in_list_pred : bool_expr {
  bool negate = false;
  shared_ptr<value_expr> expr;
  vector<shared_ptr<value_expr> > list;
  in_list_pred(prod *p);
  virtual void out(std::ostream &out) {
    out << "(" << *expr << (negate ? " not in (" : " in (");
    for (size_t i = 0; i < list.size(); ++i) {
      if (i) out << ", ";
      out << *list[i];
    }
    out << "))";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    expr->accept(v);
    for (auto &e : list)
      e->accept(v);
  }
};

struct truth_pred : bool_expr {
  bool negate = false;
  const char *what = "true";
  shared_ptr<value_expr> expr;
  truth_pred(prod *p);
  virtual void out(std::ostream &out) {
    out << "(" << *expr << " is " << (negate ? "not " : "") << what << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    expr->accept(v);
  }
};

struct simple_case_expr : value_expr {
  shared_ptr<value_expr> operand, when_value, true_expr, false_expr;
  simple_case_expr(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out) {
    out << "case " << *operand << " when " << *when_value << " then "
        << *true_expr << " else " << *false_expr << " end";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    operand->accept(v);
    when_value->accept(v);
    true_expr->accept(v);
    false_expr->accept(v);
  }
};

struct special_expr : value_expr {
  std::string text;
  vector<shared_ptr<value_expr> > args;
  special_expr(prod *p, sqltype *type_constraint = 0);
  virtual void out(std::ostream &out) { out << text; }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &e : args)
      e->accept(v);
  }
};

struct in_subquery_pred : bool_expr {
  bool negate = false;
  shared_ptr<value_expr> lhs;
  table *tab = 0;
  column *col = 0;
  in_subquery_pred(prod *p);
  virtual void out(std::ostream &out) {
    out << "(" << *lhs << (negate ? " not in (select " : " in (select ")
        << col->name << " from " << tab->ident() << "))";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
  }
};

struct quantified_subquery_pred : bool_expr {
  bool negate = false;
  const char *quantifier = "any";
  op *oper = 0;
  shared_ptr<value_expr> lhs;
  table *tab = 0;
  column *col = 0;
  quantified_subquery_pred(prod *p);
  virtual void out(std::ostream &out) {
    out << "(" << *lhs << " " << oper->name << " " << quantifier
        << " (select " << col->name << " from " << tab->ident() << "))";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    lhs->accept(v);
  }
};

struct extremum_expr : value_expr {
  const char *oper;
  vector<shared_ptr<value_expr> > args;
  extremum_expr(prod *p, sqltype *type_constraint, const char *oper);
  virtual void out(std::ostream &out) {
    out << "cast(" << oper << "(";
    for (size_t i = 0; i < args.size(); ++i) {
      if (i) out << ", ";
      out << *args[i];
    }
    out << ") as " << type->name << ")";
  }
  virtual void accept(prod_visitor *v) {
    v->visit(this);
    for (auto &e : args)
      e->accept(v);
  }
};

struct greatest_expr : extremum_expr {
  greatest_expr(prod *p, sqltype *type_constraint = 0)
    : extremum_expr(p, type_constraint, "greatest") { }
};

struct least_expr : extremum_expr {
  least_expr(prod *p, sqltype *type_constraint = 0)
    : extremum_expr(p, type_constraint, "least") { }
};

#endif
