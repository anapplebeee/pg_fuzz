#include <numeric>
#include <algorithm>
#include <stdexcept>
#include <memory>
#include <cassert>
#include <sstream>
#include <string>

#include "random.hh"
#include "builtin_arg_policy.hh"
#include "relmodel.hh"
#include "grammar.hh"
#include "schema.hh"
#include "impedance.hh"
#include "expr.hh"
#include "query_depth.hh"

using namespace std;
using impedance::matched;

namespace {

string render_expr(value_expr &e)
{
  std::ostringstream out;
  out << e;
  return out.str();
}

sqltype *pick_scalar_type(prod *p, sqltype *constraint = 0)
{
  if (constraint && !constraint->pseudo && constraint != p->scope->schema->internaltype &&
      constraint != p->scope->schema->arraytype)
    return constraint;
  auto types = p->scope->schema->common_types();
  if (types.empty())
    throw runtime_error("no scalar type available");
  return random_pick(types);
}

string catalog_type_name_literal(prod *p)
{
  auto types = p->scope->schema->common_types();
  if (types.empty())
    return "'int4'";
  string name = schema::base_type_name(random_pick(types)->name);
  if (name.empty())
    return "'int4'";
  return "'" + name + "'";
}

void find_table_column(prod *p, sqltype *type, table *&tab, column *&col)
{
  auto *s = p->scope->schema;
  for (int pass = 0; pass < 2; ++pass) {
    for (auto &t : s->tables) {
      if (pass == 0 &&
          (!t.is_base_table || t.schema == "pg_catalog" || t.schema == "information_schema"))
        continue;
      for (auto &c : t.columns()) {
        if (c.type && type->consistent(c.type)) {
          tab = &t;
          col = &c;
          return;
        }
      }
    }
  }
  throw runtime_error("no table column of matching type");
}

struct selected_column_ref : column_reference {
  selected_column_ref(prod *p, named_relation *r, const column &c)
    : column_reference(p, std::make_pair(r, c)) { }
};

bool type_is_window_comparable(sqltype *t)
{
  if (!t)
    return false;
  static const char *names[] = {
    "int2", "int4", "int8", "float4", "float8", "numeric", "text",
    "varchar", "bpchar", "bool", "date", "time", "timestamp",
    "timestamptz", "interval", "bytea", "uuid", "name", "oid"
  };
  for (auto n : names)
    if (schema::base_type_name(t->name) == n)
      return true;
  return false;
}

shared_ptr<column_reference> pick_window_column(prod *p)
{
  vector<pair<named_relation *, column> > candidates;
  for (auto *r : p->scope->refs)
    for (auto &c : r->columns())
      if (type_is_window_comparable(c.type))
        candidates.push_back(std::make_pair(r, c));
  if (candidates.empty())
    return nullptr;
  auto pc = random_pick(candidates);
  return make_shared<selected_column_ref>(p, pc.first, pc.second);
}

// schema_to_xml*() resolves its first argument as an existing namespace.
// Feeding it an arbitrary value of type name (for example an extension name)
// makes the server raise: schema "<value>" does not exist.  Pull a real
// schema name from pg_namespace while keeping the offset randomized.
struct catalog_schema_name_expr : value_expr {
  unsigned bucket;
  catalog_schema_name_expr(prod *p, sqltype *target)
    : value_expr(p), bucket(d6() - 1) {
    type = target;
  }
  virtual void out(std::ostream &out) {
    out << "(select nspname from pg_catalog.pg_namespace order by oid "
           "limit 1 offset ((select count(*) from pg_catalog.pg_namespace) * "
        << bucket << " / 6))";
  }
};

bool takes_schema_name_first(const routine *proc, size_t arg_index)
{
  if (!proc || arg_index != 0 || proc->argtypes.empty())
    return false;
  if (!proc->schema.empty() && proc->schema != "pg_catalog")
    return false;
  return proc->name == "schema_to_xml" ||
         proc->name == "schema_to_xmlschema" ||
         proc->name == "schema_to_xml_and_xmlschema";
}

} // namespace

bool type_supports_ordering(sqltype *t)
{
  return type_is_window_comparable(t);
}

shared_ptr<column_reference> pick_ordering_column(prod *p)
{
  return pick_window_column(p);
}

shared_ptr<value_expr> ensure_type(prod *p, shared_ptr<value_expr> e,
                                   sqltype *target)
{
  if (!target || target->pseudo)
    return e;
  if (e && e->type == target)
    return e;
  if (e && e->type &&
      p->scope->schema->generator->allow_cast(e->type, target))
    return make_shared<cast_wrapper>(p, e, target);
  /* The previous expression could not be coerced without an unsafe cast.
     Ask the factory for the exact type a few times, then fall back to a
     constant of the requested type. */
  for (int i = 0; i < 3; ++i) {
    try {
      auto r = value_expr::factory(p, target);
      if (!r)
        continue;
      if (r->type == target)
        return r;
      if (r->type &&
          p->scope->schema->generator->allow_cast(r->type, target))
        return make_shared<cast_wrapper>(p, r, target);
    } catch (runtime_error &) {
    }
  }
  try {
    return make_shared<const_expr>(p, target);
  } catch (runtime_error &) {
  }
  return e;
}

shared_ptr<value_expr> value_expr::factory(prod *p, sqltype *type_constraint)
{
  try {
    if (1 == d20() && p->level < d6() && window_function::allowed(p))
      return make_shared<window_function>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<coalesce>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<nullif>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<greatest_expr>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<least_expr>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<cast_expr>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<operator_expr>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<special_expr>(p, type_constraint);
    else if (1 == d42() && p->level < d6())
      return make_shared<simple_case_expr>(p, type_constraint);
    else if (p->level < d6() && d6() == 1)
      return make_shared<funcall>(p, type_constraint);
    else if (d12()==1 && query_depth::can_recurse())
      return make_shared<atomic_subselect>(p, type_constraint);
    else if (p->level< d6() && d9()==1)
      return make_shared<case_expr>(p, type_constraint);
    else if (p->scope->refs.size() && d20() > 1)
      return make_shared<column_reference>(p, type_constraint);
    else
      return make_shared<const_expr>(p, type_constraint);
  } catch (runtime_error &e) {
  }
  p->retry();
  return factory(p, type_constraint);
}

case_expr::case_expr(prod *p, sqltype *type_constraint)
  : value_expr(p)
{
  condition = bool_expr::factory(this);
  true_expr = value_expr::factory(this, type_constraint);
  false_expr = value_expr::factory(this, true_expr->type);

  if(false_expr->type != true_expr->type) {
       /* Types are consistent but not identical.  Try to find a more
	  concrete one for a better match. */
       if (true_expr->type->consistent(false_expr->type))
	    true_expr = value_expr::factory(this, false_expr->type);
       else 
	    false_expr = value_expr::factory(this, true_expr->type);
  }
  type = true_expr->type;
}

void case_expr::out(std::ostream &out)
{
  out << "case when " << *condition;
  out << " then " << *true_expr;
  out << " else " << *false_expr;
  out << " end";
  indent(out);
}

void case_expr::accept(prod_visitor *v)
{
  v->visit(this);
  condition->accept(v);
  true_expr->accept(v);
  false_expr->accept(v);
}

column_reference::column_reference(prod *p, sqltype *type_constraint) : value_expr(p)
{
  if (type_constraint) {
    auto pairs = scope->refs_of_type(type_constraint);
    auto picked = random_pick(pairs);
    assign_reference(*picked.first, picked.second);
    assert(type_constraint->consistent(type));
  } else {
    named_relation *r = random_pick(scope->refs);

    reference += r->ident() + ".";
    column &c = random_pick(r->columns());
    type = c.type;
    reference += column_reference_name(p, c.name);
  }
}

shared_ptr<bool_expr> bool_expr::factory(prod *p)
{
  try {
       if (p->level > d100())
	    return make_shared<truth_value>(p);
       if(d6() < 4)
	    return make_shared<comparison_op>(p);
       else if (d6() < 4)
	    return make_shared<bool_term>(p);
       else if (d6() < 4)
	    return make_shared<null_predicate>(p);
       else if (d6() < 4)
	    return make_shared<truth_pred>(p);
       else if (d6() < 4)
	    return make_shared<between_pred>(p);
       else if (d6() < 4)
	    return make_shared<like_pred>(p);
       else if (d6() < 4)
	    return make_shared<in_list_pred>(p);
       else if (d6() < 4)
	    return make_shared<distinct_pred>(p);
       else if (d6() < 4)
	    return make_shared<truth_value>(p);
       else if (d6() < 4 && query_depth::can_recurse())
	    return make_shared<exists_predicate>(p);
       else if (d6() < 4 && query_depth::can_recurse())
	    return make_shared<in_subquery_pred>(p);
       else if (d6() < 4 && query_depth::can_recurse())
	    return make_shared<quantified_subquery_pred>(p);
       else
	    return make_shared<truth_value>(p);
  } catch (runtime_error &e) {
  }
  p->retry();
  return factory(p);
}

exists_predicate::exists_predicate(prod *p) : bool_expr(p)
{
  query_depth::guard g;
  subquery = make_shared<query_spec>(this, scope);
}

void exists_predicate::accept(prod_visitor *v)
{
  v->visit(this);
  subquery->accept(v);
}

void exists_predicate::out(std::ostream &out)
{
  out << "EXISTS (";
  indent(out);
  out << *subquery << ")";
}

distinct_pred::distinct_pred(prod *p) : bool_binop(p)
{
  lhs = make_shared<column_reference>(this);
  if (!type_supports_ordering(lhs->type))
    fail("IS DISTINCT FROM needs an equality operator for the column type");
  rhs = make_shared<column_reference>(this, lhs->type);
}

comparison_op::comparison_op(prod *p) : bool_binop(p)
{
  auto &idx = p->scope->schema->operators_returning_type;

  auto iters = idx.equal_range(scope->schema->booltype);
  vector<op *> candidates;
  for (auto it = iters.first; it != iters.second; ++it) {
    for (auto *o : it->second) {
      if (!o || !o->left || !o->right || !o->result)
        continue;
      if (o->left->pseudo || o->right->pseudo || o->result->pseudo)
        continue;
      if (o->left == scope->schema->internaltype ||
          o->right == scope->schema->internaltype)
        continue;
      candidates.push_back(o);
    }
  }
  if (candidates.empty())
    fail("no concrete boolean operator available");
  oper = random_pick(candidates);

  lhs = value_expr::factory(this, oper->left);
  lhs = ensure_type(this, lhs, oper->left);
  rhs = value_expr::factory(this, oper->right);
  rhs = ensure_type(this, rhs, oper->right);
  string rn = oper->right ? schema::base_type_name(oper->right->name) : "";
  if ((oper->name == "~" || oper->name == "~*" ||
       oper->name == "!~" || oper->name == "!~*") &&
      (rn == "text" || rn == "varchar" || rn == "bpchar" || rn == "name")) {
    rhs = make_shared<literal_expr>(this, oper->right,
                                    "'k" + to_string(d100()) + "'");
  }
}

coalesce::coalesce(prod *p, sqltype *type_constraint, const char *abbrev)
     : value_expr(p), abbrev_(abbrev)
{
  auto first_expr = value_expr::factory(this, type_constraint);
  auto second_expr = value_expr::factory(this, first_expr->type);

  retry_limit = 20;
  while(first_expr->type != second_expr->type) {
    retry();
    if (first_expr->type->consistent(second_expr->type))
      first_expr = value_expr::factory(this, second_expr->type);
    else 
      second_expr = value_expr::factory(this, first_expr->type);
  }
  type = second_expr->type;
  if (!scope->schema->generator->allow_coalesce(type))
    fail("COALESCE does not support this type in this dialect");
  if (abbrev_ && string(abbrev_) == "nullif" &&
      !type_supports_ordering(type))
    fail("NULLIF needs an equality operator for the operand type");

  value_exprs.push_back(first_expr);
  value_exprs.push_back(second_expr);
}
 
void coalesce::out(std::ostream &out)
{
  out << "cast(" << abbrev_ << "(";
  for (auto expr = value_exprs.begin(); expr != value_exprs.end(); expr++) {
    out << **expr;
    if (expr+1 != value_exprs.end())
      out << ",", indent(out);
  }
  out << ")";
  out << " as " << type->name << ")";
}

const_expr::const_expr(prod *p, sqltype *type_constraint)
    : value_expr(p), expr("")
{
  type = type_constraint ? type_constraint : scope->schema->inttype;

  const type_value::spec *sp = scope->schema->find_type_spec(type);
  if (sp && (sp->kind != type_value::family::unknown || !sp->labels.empty())) {
    type_value::mode sample_mode = type_value::pick_mode(smith::rng, true);
    if (sample_mode == type_value::mode::failure &&
        sp->kind == type_value::family::floating && scope->schema->generator &&
        !scope->schema->generator->allow_float_overflow_literal())
      sample_mode = type_value::mode::boundary;
    string literal = type_value::literal(*sp, smith::rng, sample_mode);
    if (!literal.empty()) {
      expr = "cast(" + literal + " as " + type->name + ")";
      return;
    }
  }

  // Fallback for scalar backends that do not publish type metadata.
  if (type == scope->schema->inttype)
    expr = to_string(d100());
  else if (type == scope->schema->booltype)
    expr += (d6() > 3) ? scope->schema->true_literal : scope->schema->false_literal;
  else
    expr += "cast(null as " + type->name + ")";
}

funcall::funcall(prod *p, sqltype *type_constraint, bool agg)
  : value_expr(p), is_aggregate(agg)
{
  if (type_constraint == scope->schema->internaltype)
    fail("cannot call functions involving internal type");

  auto &idx = agg ? p->scope->schema->aggregates_returning_type
    : (4 < d6()) ?
    p->scope->schema->routines_returning_type
    : p->scope->schema->parameterless_routines_returning_type;

 retry:
  
  if (!type_constraint) {
    proc = random_pick(random_pick(idx.begin(), idx.end())->second);
  } else {
    auto iters = idx.equal_range(type_constraint);
    proc = random_pick(random_pick(iters)->second);
    if (proc && !type_constraint->consistent(proc->restype)) {
      retry();
      goto retry;
    }
  }

  if (!proc) {
    retry();
    goto retry;
  }

  // jsonb-to-number conversion functions only accept jsonb scalars and raise
  // a runtime error on jsonb arrays/objects; skip those signatures here.
  if (proc->name == "float4" || proc->name == "float8" ||
      proc->name == "int2" || proc->name == "int4" ||
      proc->name == "int8" || proc->name == "numeric") {
    for (auto *argtype : proc->argtypes)
      if (argtype && schema::base_type_name(argtype->name) == "jsonb") {
        retry();
        goto retry;
      }
  }
  // Precision-taking datetime/numeric constructors raise runtime errors for
  // arbitrary integer precision arguments.
  if ((proc->name == "timestamp" || proc->name == "timestamptz" ||
       proc->name == "time" || proc->name == "timetz" ||
       proc->name == "interval" || proc->name == "numeric") &&
      proc->argtypes.size() >= 2) {
    string last = schema::base_type_name(proc->argtypes.back()->name);
    if (last == "int2" || last == "int4" || last == "int8") {
      retry();
      goto retry;
    }
  }
  // Date/time constructors validate their numeric arguments and raise
  // out-of-range errors for arbitrary generated integers.
  if ((proc->name == "make_date" || proc->name == "make_time" ||
       proc->name == "make_timestamp" || proc->name == "make_timestamptz" ||
       proc->name == "make_interval") &&
      proc->argtypes.size() >= 2) {
    retry();
    goto retry;
  }
  // Three-argument range constructors reject a NULL flags argument at runtime.
  if ((proc->name == "int4range" || proc->name == "int8range" ||
       proc->name == "numrange" || proc->name == "tsrange" ||
       proc->name == "tstzrange" || proc->name == "daterange") &&
      proc->argtypes.size() >= 3) {
    retry();
    goto retry;
  }
  // These XML helpers execute their text argument as SQL or look up a named
  // object.  Generic random text arguments turn them into syntax/undefined
  // object noise ("QUERY: <random>") instead of exercising the catalog API.
  if (proc->name == "query_to_xml" || proc->name == "query_to_xmlschema" ||
      proc->name == "query_to_xml_and_xmlschema" ||
      proc->name == "table_to_xml" || proc->name == "table_to_xmlschema" ||
      proc->name == "table_to_xml_and_xmlschema" ||
      proc->name == "database_to_xml" ||
      proc->name == "database_to_xmlschema" ||
      proc->name == "database_to_xml_and_xmlschema" ||
      proc->name == "cursor_to_xml" || proc->name == "cursor_to_xmlschema") {
    retry();
    goto retry;
  }
  // The two-argument text form of ts_rewrite executes its second argument as
  // SQL; arbitrary generated text only produces syntax errors.
  if (proc->name == "ts_rewrite" && proc->argtypes.size() == 2 &&
      proc->argtypes[1] &&
      schema::base_type_name(proc->argtypes[1]->name) == "text") {
    retry();
    goto retry;
  }
  // Registry lookup helpers parse arbitrary text as a possibly-qualified
  // object name and raise syntax errors on random punctuation.
  if (proc->name == "to_regtype" || proc->name == "to_regclass" ||
      proc->name == "to_regproc" || proc->name == "to_regprocedure" ||
      proc->name == "to_regoper" || proc->name == "to_regoperator" ||
      proc->name == "to_regnamespace" || proc->name == "to_regrole" ||
      proc->name == "to_regdictionary" || proc->name == "to_regcollation") {
    retry();
    goto retry;
  }
  // Object-definition helpers, registry casts and qualified-name helpers parse
  // their textual argument as a relation/object name.  Feeding them arbitrary
  // random strings only produces invalid-name/undefined-object noise; keep
  // their oid/int overloads but skip the text/name overloads here.
  if (!proc->argtypes.empty() && proc->argtypes[0]) {
    string first_type = schema::base_type_name(proc->argtypes[0]->name);
    bool textual = first_type == "text" || first_type == "name" ||
                   first_type == "varchar";
    if (textual &&
        (proc->name == "pg_get_viewdef" ||
         proc->name == "pg_get_ruledef" ||
         proc->name == "pg_get_indexdef" ||
         proc->name == "pg_get_constraintdef" ||
         proc->name == "pg_get_expr" ||
         proc->name == "pg_get_serial_sequence" ||
         proc->name == "regclass" || proc->name == "regcollation" ||
         proc->name == "regconfig" || proc->name == "regdictionary" ||
         proc->name == "regnamespace" || proc->name == "regoper" ||
         proc->name == "regoperator" || proc->name == "regproc" ||
         proc->name == "regprocedure" || proc->name == "regrole" ||
         proc->name == "regtype")) {
      retry();
      goto retry;
    }
  }

  if (type_constraint)
    type = type_constraint;
  else
    type = proc->restype;

  if (type == scope->schema->internaltype) {
    retry();
    goto retry;
  }

  for (auto type : proc->argtypes)
    if (type == scope->schema->internaltype
	|| type == scope->schema->arraytype) {
      retry();
      goto retry;
    }
  
  for (size_t i = 0; i < proc->argtypes.size(); ++i) {
    sqltype *argtype = proc->argtypes[i];
    assert(argtype);
    shared_ptr<value_expr> expr;
    const auto rule = builtin_arg_policy::argument_rule(
        proc->name, i, schema::base_type_name(argtype->name));
    if (rule == builtin_arg_policy::special_argument::catalog_type_name)
      expr = make_shared<literal_expr>(this, argtype,
                                       catalog_type_name_literal(this));
    else if (rule == builtin_arg_policy::special_argument::invalid_oid)
      expr = make_shared<literal_expr>(this, argtype, "'0'");
    else if (proc->name == "setweight" && i == 1 &&
        schema::base_type_name(argtype->name) == "char")
      expr = make_shared<literal_expr>(this, argtype, "'A'");
    else if (takes_schema_name_first(proc, i))
      expr = make_shared<catalog_schema_name_expr>(this, argtype);
    else
      expr = value_expr::factory(this, argtype);
    parms.push_back(ensure_type(this, expr, argtype));
  }

  if (is_aggregate && !dynamic_cast<window_function*>(p) &&
      parms.size() == 1 && type_supports_ordering(proc->argtypes[0]) &&
      d6() > 3)
    distinct = true;
  if ((proc->name == "mod" || proc->name == "div") &&
      proc->argtypes.size() >= 2) {
    string t2 = schema::base_type_name(proc->argtypes[1]->name);
    if (t2 == "int2" || t2 == "int4" || t2 == "int8" ||
        t2 == "float4" || t2 == "float8" || t2 == "numeric")
      guard_second_zero = true;
  }
  if (is_aggregate && d6() > 3)
    filter = bool_expr::factory(this);
}

void funcall::accept(prod_visitor *v)
{
  v->visit(this);
  for (auto p : parms)
    p->accept(v);
  if (filter)
    filter->accept(v);
}

void funcall::out(std::ostream &out)
{
  out << proc->ident() << "(";
  if (is_aggregate && distinct)
    out << "distinct ";
  for (size_t i = 0; i < parms.size(); ++i) {
    indent(out);
    if (guard_second_zero && i == 1) {
      out << "nullif(cast(" << *parms[i] << " as "
          << proc->argtypes[1]->name << "), 0)";
    } else {
      string argname = (i < proc->argtypes.size() && proc->argtypes[i])
        ? proc->argtypes[i]->name : parms[i]->type->name;
      out << "cast(" << *parms[i] << " as " << argname << ")";
    }
    if (i + 1 != parms.size())
      out << ",";
  }

  if (is_aggregate && (parms.begin() == parms.end()))
    out << "*";
  out << ")";
  if (is_aggregate && filter)
    out << " filter (where " << *filter << ")";
}

atomic_subselect::atomic_subselect(prod *p, sqltype *type_constraint)
  : value_expr(p), offset((d6() == 6) ? d100() : d6())
{
  match();
  if (d6() < 3) {
    if (type_constraint) {
      auto idx = scope->schema->aggregates_returning_type;
      auto iters = idx.equal_range(type_constraint);
      agg = random_pick(random_pick(iters)->second);
    } else {
      agg = &random_pick<>(scope->schema->aggregates);
    }
    if (agg->argtypes.size() != 1)
      agg = 0;
    else
      type_constraint = agg->argtypes[0];
  } else {
    agg = 0;
  }

  if (type_constraint) {
    auto idx = scope->schema->tables_with_columns_of_type;
    col = 0;
    auto iters = idx.equal_range(type_constraint);
    tab = random_pick(random_pick(iters)->second);

    for (auto &cand : tab->columns()) {
      if (type_constraint->consistent(cand.type)) {
	col = &cand;
	break;
      }
    }
    assert(col);
  } else {
    tab = &random_pick<>(scope->schema->tables);
    col = &random_pick<>(tab->columns());
  }

  type = agg ? agg->restype : col->type;
}

void atomic_subselect::out(std::ostream &out)
{
  out << "(select ";

  if (agg)
    out << agg->ident() << "(" << column_reference_name(this, col->name) << ")";
  else
    out << column_reference_name(this, col->name);
  
  out << " from " << tab->ident();

  if (!agg)
    out << " limit 1 offset " << offset;

  out << ")";
  indent(out);
}

cast_wrapper::cast_wrapper(prod *p, shared_ptr<value_expr> operand_, sqltype *target_)
  : value_expr(p), operand(operand_), target(target_)
{
  if (!target)
    throw runtime_error("cast wrapper needs a target type");
  type = target;
}

cast_expr::cast_expr(prod *p, sqltype *type_constraint) : value_expr(p)
{
  target = (type_constraint && !type_constraint->pseudo &&
            type_constraint != scope->schema->internaltype &&
            type_constraint != scope->schema->arraytype)
    ? type_constraint : 0;
  if (!target)
    target = pick_scalar_type(this);
  operand = value_expr::factory(this, target);
  operand = ensure_type(this, operand, target);
  type = target;
}

operator_expr::operator_expr(prod *p, sqltype *type_constraint) : value_expr(p)
{
  vector<op *> candidates;
  auto *s = scope->schema;
  for (auto &o : s->operators) {
    if (!o.left || !o.right || !o.result)
      continue;
    if (o.left->pseudo || o.right->pseudo || o.result->pseudo)
      continue;
    if (o.result == s->internaltype || o.result == s->arraytype)
      continue;
    if (o.left == s->internaltype || o.right == s->internaltype)
      continue;
    if (type_constraint && (type_constraint->pseudo ||
                            !type_constraint->consistent(o.result)))
      continue;
    if (o.name.empty() || o.name.find(' ') != string::npos)
      continue;
    if (!s->generator->allow_operator(o))
      continue;
    candidates.push_back(&o);
  }
  if (candidates.empty())
    fail("no operator expression candidate");
  oper = random_pick(candidates);
  lhs = value_expr::factory(this, oper->left);
  lhs = ensure_type(this, lhs, oper->left);
  rhs = value_expr::factory(this, oper->right);
  rhs = ensure_type(this, rhs, oper->right);
  string rn = oper->right ? schema::base_type_name(oper->right->name) : "";
  if ((oper->name == "~" || oper->name == "~*" ||
       oper->name == "!~" || oper->name == "!~*") &&
      (rn == "text" || rn == "varchar" || rn == "bpchar" || rn == "name")) {
    // Arbitrary column values can be invalid regular expressions; emit a
    // deterministic regex literal so the operator itself is still covered.
    rhs = make_shared<literal_expr>(this, oper->right,
                                    "'k" + to_string(d100()) + "'");
  }
  if ((rn == "int2" || rn == "int4" || rn == "int8" ||
       rn == "float4" || rn == "float8" || rn == "numeric") &&
      (oper->name == "/" || oper->name == "%"))
    guard_zero = true;
  type = oper->result;
}

between_pred::between_pred(prod *p) : bool_expr(p)
{
  expr = value_expr::factory(this);
  if (!type_supports_ordering(expr->type))
    fail("BETWEEN needs an ordering operator for the operand type");
  low = value_expr::factory(this, expr->type);
  low = ensure_type(this, low, expr->type);
  high = value_expr::factory(this, expr->type);
  high = ensure_type(this, high, expr->type);
  negate = (d6() > 4);
  symmetric = (d6() > 5);
}

like_pred::like_pred(prod *p) : bool_expr(p)
{
  sqltype *texttype = scope->schema->find_type("text");
  if (!texttype)
    texttype = scope->schema->find_type("varchar");
  if (!texttype)
    fail("no text type for LIKE");
  lhs = value_expr::factory(this, texttype);
  pattern = value_expr::factory(this, texttype);
  negate = (d6() > 4);
  switch (d6()) {
  case 1: oper = "like"; break;
  case 2: case 3: oper = "ilike"; break;
  default: oper = "similar to"; break;
  }
  if (oper == "similar to")
    pattern = make_shared<literal_expr>(this, texttype,
                                        "'k" + to_string(d100()) + "'");
  if (d6() > 4)
    has_escape = true;
}

in_list_pred::in_list_pred(prod *p) : bool_expr(p)
{
  expr = value_expr::factory(this);
  if (!type_supports_ordering(expr->type))
    fail("IN list needs an equality operator for the operand type");
  int n = 2 + (d6() % 3);
  for (int i = 0; i < n; ++i) {
    auto item = value_expr::factory(this, expr->type);
    list.push_back(ensure_type(this, item, expr->type));
  }
  negate = (d6() > 4);
}

truth_pred::truth_pred(prod *p) : bool_expr(p)
{
  expr = value_expr::factory(this, scope->schema->booltype);
  expr = ensure_type(this, expr, scope->schema->booltype);
  negate = (d6() > 4);
  static const char *whats[] = { "true", "false", "unknown" };
  what = whats[d6() % 3];
}

simple_case_expr::simple_case_expr(prod *p, sqltype *type_constraint)
  : value_expr(p)
{
  sqltype *result_type = (type_constraint && !type_constraint->pseudo)
    ? type_constraint : nullptr;
  operand = value_expr::factory(this);
  if (!type_supports_ordering(operand->type))
    fail("simple CASE needs an equality operator for the operand type");
  when_value = value_expr::factory(this, operand->type);
  when_value = ensure_type(this, when_value, operand->type);
  if (!result_type) {
    true_expr = value_expr::factory(this, nullptr);
    result_type = (true_expr->type && !true_expr->type->pseudo)
      ? true_expr->type : scope->schema->inttype;
  } else {
    true_expr = value_expr::factory(this, result_type);
  }
  true_expr = ensure_type(this, true_expr, result_type);
  false_expr = value_expr::factory(this, result_type);
  false_expr = ensure_type(this, false_expr, result_type);
  type = result_type;
}

extremum_expr::extremum_expr(prod *p, sqltype *type_constraint, const char *oper_)
  : value_expr(p), oper(oper_)
{
  type = pick_scalar_type(this, type_constraint);
  if (!type_supports_ordering(type))
    fail("GREATEST/LEAST needs a comparison operator for the argument type");
  int n = 2 + (d6() % 2);
  for (int i = 0; i < n; ++i) {
    auto e = value_expr::factory(this, type);
    args.push_back(ensure_type(this, e, type));
  }
}

special_expr::special_expr(prod *p, sqltype *type_constraint) : value_expr(p)
{
  auto *s = scope->schema;
  auto texttype = s->find_type("text");
  if (!texttype)
    texttype = s->find_type("varchar");
  auto timestamp = s->find_type("timestamp");
  auto date = s->find_type("date");
  auto time = s->find_type("time");
  auto interval = s->find_type("interval");
  auto timestamptz = s->find_type("timestamptz");
  auto numeric = s->find_type("numeric");
  int choices = d6();
  bool made = false;

  auto choose_temp = [&](std::initializer_list<sqltype *> options) -> sqltype * {
    vector<sqltype *> available;
    for (auto t : options)
      if (t)
        available.push_back(t);
    if (available.empty())
      return 0;
    return random_pick(available);
  };

  if (choices <= 2) {
    sqltype *argtype = choose_temp({timestamp, timestamptz, date, time, interval});
    if (argtype) {
      string an = schema::base_type_name(argtype->name);
      vector<const char *> fields;
      if (an == "interval") {
        fields = {"year", "month", "day", "epoch", "hour", "minute", "second"};
      } else if (an == "time" || an == "timetz") {
        fields = {"hour", "minute", "second"};
      } else {
        fields = {"year", "month", "day", "epoch", "dow", "doy",
                  "quarter", "week"};
        if (an != "date") {
          fields.push_back("hour");
          fields.push_back("minute");
          fields.push_back("second");
        }
      }
      auto arg = value_expr::factory(this, argtype);
      arg = ensure_type(this, arg, argtype);
      args.push_back(arg);
      text = std::string("extract(") +
             fields[d6() % fields.size()] + " from " + render_expr(*arg) + ")";
      type = numeric ? numeric : s->inttype;
      made = true;
    }
  } else if (choices == 3 && texttype) {
    auto a = value_expr::factory(this, texttype);
    auto b = value_expr::factory(this, texttype);
    args = {a, b};
    text = "position(" + render_expr(*a) + " in " + render_expr(*b) + ")";
    type = s->inttype;
    made = true;
  } else if (choices == 4 && texttype) {
    auto str = value_expr::factory(this, texttype);
    auto start = value_expr::factory(this, s->inttype);
    auto len = value_expr::factory(this, s->inttype);
    args = {str, start, len};
    text = "substring(" + render_expr(*str) + " from " + render_expr(*start) +
           " for " + render_expr(*len) + ")";
    type = texttype;
    made = true;
  } else if (choices == 5 && texttype) {
    auto str = value_expr::factory(this, texttype);
    static const char *modes[] = { "leading", "trailing", "both" };
    std::string mode = modes[d6() % 3];
    if (d6() > 3) {
      auto chars = value_expr::factory(this, texttype);
      args = {chars, str};
      text = "trim(" + mode + " " + render_expr(*chars) + " from " + render_expr(*str) + ")";
    } else {
      args = {str};
      text = "trim(" + mode + " from " + render_expr(*str) + ")";
    }
    type = texttype;
    made = true;
  } else {
    static const char *names[] = { "current_date", "current_time", "current_timestamp",
                                   "localtime", "localtimestamp", "current_user",
                                   "session_user", "user", "current_role",
                                   "current_schema", "current_catalog" };
    int idx = d6() % 11;
    switch (idx) {
    case 0: type = date; text = "current_date"; break;
    case 1:
      type = s->find_type("timetz");
      if (!type) type = time;
      text = "current_time";
      break;
    case 2:
      type = timestamptz;
      if (!type) type = timestamp;
      text = "current_timestamp";
      break;
    case 3: type = time; text = "localtime"; break;
    case 4: type = timestamp; text = "localtimestamp"; break;
    default:
      if (s->generator->special_constant_needs_text_cast() &&
          idx >= 5 && texttype) {
        type = texttype;
        text = string("cast(") + names[idx] + " as " + texttype->name + ")";
      } else {
        type = choose_temp({s->find_type("name"), texttype});
        text = names[idx];
      }
      break;
    }
    if (type)
      made = true;
  }

  if (!made || !type)
    fail("no special expression available");
  if (type_constraint && !type_constraint->pseudo &&
      type_constraint != type && !type_constraint->consistent(type))
    fail("special expression type mismatch");
}

in_subquery_pred::in_subquery_pred(prod *p) : bool_expr(p)
{
  lhs = value_expr::factory(this);
  find_table_column(this, lhs->type, tab, col);
  negate = (d6() > 4);
}

quantified_subquery_pred::quantified_subquery_pred(prod *p) : bool_expr(p)
{
  lhs = value_expr::factory(this);
  struct candidate { op *o; table *t; column *c; };
  vector<candidate> candidates;
  auto *s = scope->schema;
  for (auto &o : s->operators) {
    if (!o.left || !o.right || !o.result || o.result != s->booltype)
      continue;
    if (o.left->pseudo || o.right->pseudo)
      continue;
    if (!o.left->consistent(lhs->type))
      continue;
    for (auto &t : s->tables) {
      if (!t.is_base_table)
        continue;
      bool found = false;
      for (auto &c : t.columns()) {
        if (c.type && o.right->consistent(c.type)) {
          candidates.push_back({ &o, &t, &c });
          found = true;
          break;
        }
      }
      if (found)
        break;
    }
  }
  if (candidates.empty())
    fail("no quantified comparison candidate");
  auto pick = random_pick(candidates);
  oper = pick.o;
  tab = pick.t;
  col = pick.c;
  negate = (d6() > 5);
  switch (d6() % 3) {
  case 0: quantifier = "any"; break;
  case 1: quantifier = "some"; break;
  default: quantifier = "all"; break;
  }
}

void window_function::out(std::ostream &out)
{
  indent(out);
  if (wproc) {
    out << wproc->ident() << "(";
    for (size_t i = 0; i < wparms.size(); ++i) {
      if (i) out << ", ";
      if (i < wproc->argtypes.size() && wproc->argtypes[i])
        out << "cast((" << *wparms[i] << ") as "
            << wproc->argtypes[i]->name << ")";
      else
        out << *wparms[i];
    }
    out << ")";
  } else {
    out << *aggregate;
  }
  out << " over (";
  bool need_space = false;
  if (!partition_by.empty()) {
    out << "partition by ";
    for (auto ref = partition_by.begin(); ref != partition_by.end(); ref++) {
      out << **ref;
      if (ref+1 != partition_by.end())
        out << ",";
    }
    need_space = true;
  }
  if (!order_by.empty()) {
    if (need_space) out << " ";
    out << "order by ";
    for (auto ref = order_by.begin(); ref != order_by.end(); ref++) {
      out << **ref;
      if (ref+1 != order_by.end())
        out << ",";
    }
    need_space = true;
  }
  if (!frame.empty()) {
    if (need_space) out << " ";
    out << frame;
  }
  out << ")";
}

window_function::window_function(prod *p, sqltype *type_constraint)
  : value_expr(p)
{
  match();
  if (!scope->schema->window_functions.empty() && d6() > 3) {
    vector<routine *> candidates;
    for (auto &proc : scope->schema->window_functions) {
      if (!proc.restype || proc.restype->pseudo)
        continue;
      if (type_constraint && !type_constraint->consistent(proc.restype))
        continue;
      candidates.push_back(&proc);
    }
    if (!candidates.empty()) {
      wproc = random_pick(candidates);
      type = type_constraint ? type_constraint : wproc->restype;
      for (auto argtype : wproc->argtypes) {
        if (wproc->name == "ntile") {
          wparms.push_back(make_shared<literal_expr>(
              this, argtype, std::to_string(1 + d6() % 5)));
          continue;
        }
        auto arg = value_expr::factory(this, argtype);
        wparms.push_back(ensure_type(this, arg, argtype));
      }
    }
  }
  if (!wproc) {
    aggregate = make_shared<funcall>(this, type_constraint, true);
    type = aggregate->type;
  }
  if (!scope->refs.empty()) {
    if (d6() > 1) {
      auto c = pick_window_column(this);
      if (c)
        partition_by.push_back(c);
    }
    while (d6() > 5 && partition_by.size() < 3) {
      auto c = pick_window_column(this);
      if (c) partition_by.push_back(c);
    }

    if (d6() > 1) {
      auto c = pick_window_column(this);
      if (c)
        order_by.push_back(c);
      while (d6() > 5 && order_by.size() < 3) {
        auto c = pick_window_column(this);
        if (c) order_by.push_back(c);
      }
    }
    if (aggregate && !order_by.empty() && d6() > 2) {
      static const char *frames[] = {
        "rows between unbounded preceding and current row",
        "rows between 1 preceding and current row",
        "rows between 2 preceding and 1 following",
        "range between unbounded preceding and current row",
        "rows between current row and unbounded following",
        "groups between unbounded preceding and current row"
      };
      bool allow_groups =
          !scope->schema->generator ||
          scope->schema->generator->allow_window_frame_groups();
      frame = frames[d6() % (allow_groups ? 6 : 5)];
    }
  }
}

bool window_function::allowed(prod *p)
{
  if (dynamic_cast<select_list *>(p))
    return dynamic_cast<query_spec *>(p->pprod) ? true : false;
  if (dynamic_cast<window_function *>(p))
    return false;
  if (dynamic_cast<value_expr *>(p))
    return allowed(p->pprod);
  return false;
}
