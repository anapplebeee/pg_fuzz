/// @file
/// @brief openGauss-specific statement families derived from openGauss gram.y.
///
/// openGauss' top-level `stmt:` production differs substantially from
/// PostgreSQL: packages, procedures, anonymous blocks, synonyms, resource
/// policy objects, RLS policies, split DROP statements and distributed
/// statements are distinct grammar rules.  This module keeps those grammar
/// productions in openGauss' own family table instead of trying to force them
/// through the shared PostgreSQL family list.

#include "opengauss.hh"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "grammar_ext.hh"
#include "grammar_tree.hh"
#include "prod.hh"
#include "random.hh"
#include "relmodel.hh"
#include "schema.hh"
#include "type_value.hh"

namespace {

namespace gt = grammar_tree;

bool og_always(struct scope *) { return true; }

// openGauss' CALL grammar action resolves the routine against pg_proc while
// parsing.  The standalone Bison/Flex parser runtime intentionally stubs out
// catalog lookups, so a syntactically valid CALL always fails there; keep CALL
// live for real runs but skip it while parser validation is active.
bool og_call_available(struct scope *s)
{
  if (parser_syntax_check_active())
    return false;
  if (!s || !s->schema)
    return false;
  return !s->schema->routines.empty() ||
         !s->schema->standalone_procedures.empty();
}

bool og_call_types_usable(const std::vector<sqltype *> &argtypes)
{
  for (sqltype *t : argtypes) {
    type_value::spec sp;
    if (!t || !type_value::builtin_spec(t->name, sp))
      return false;
  }
  return true;
}

std::string og_call_arg_literal(sqltype *t)
{
  type_value::spec sp;
  if (!t || !type_value::builtin_spec(t->name, sp))
    return "null";
  return type_value::literal(sp, smith::rng,
                             type_value::pick_mode(smith::rng, false));
}

bool og_is_system_schema(const std::string &schema)
{
  return schema == "pg_catalog" || schema == "information_schema" ||
         schema == "sys";
}

table *og_pick_user_base_table(struct scope *s)
{
  if (!s || !s->schema)
    return 0;
  std::vector<table *> active;
  std::vector<table *> others;
  for (table *t : s->schema->base_tables) {
    if (!t || !t->is_base_table || t->name.empty() ||
        og_is_system_schema(t->schema))
      continue;
    if (!s->schema->active_test_schema.empty() &&
        t->schema == s->schema->active_test_schema)
      active.push_back(t);
    else
      others.push_back(t);
  }
  std::vector<table *> &pool = !active.empty() ? active : others;
  if (pool.empty())
    return 0;
  return pool[static_cast<size_t>(
      gt::random_int(0, static_cast<int>(pool.size()) - 1))];
}

// openGauss rejects VERIFY inside a multi-command string.  For live runs we
// target an existing user table in a single statement, even with parser=check.
// Only parser=only permits the non-executing lifecycle form.
bool og_verify_available(struct scope *s)
{
  if (parser_only_generation_active())
    return true;
  return og_pick_user_base_table(s) != 0;
}

std::string og_pick(const std::vector<std::string> &values)
{
  const int idx = gt::random_int(0, static_cast<int>(values.size()) - 1);
  return values[static_cast<size_t>(idx)];
}

std::string og_schema(struct scope *s)
{
  if (s && s->schema && !s->schema->active_test_schema.empty())
    return s->schema->active_test_schema;
  return "";
}

std::string og_qual(struct scope *s, const std::string &name)
{
  std::string schema = og_schema(s);
  return schema.empty() ? name : schema + "." + name;
}

std::string og_type(struct scope *s)
{
  if (s && s->schema) {
    auto types = s->schema->common_types();
    if (!types.empty()) {
      const int idx = gt::random_int(0, static_cast<int>(types.size()) - 1);
      sqltype *t = types[static_cast<size_t>(idx)];
      if (t && !t->name.empty())
        return t->name;
    }
  }
  return og_pick({ "integer", "bigint", "text", "varchar(32)",
                   "numeric(8,2)", "boolean", "date",
                   "timestamp with time zone", "double precision" });
}

std::string og_password()
{
  return "'Sqlsmith_" + std::to_string(gt::random_int(0, 999999)) + "'";
}

std::string og_text_literal(const std::string &prefix)
{
  return "'" + prefix + "_" + std::to_string(gt::random_int(0, 999999)) + "'";
}

struct og_table_def {
  std::string name;
  std::string schema;
  std::string col0;
  std::vector<std::string> columns;
  std::vector<std::string> types;
  std::string create_sql;
};

og_table_def og_make_table(struct scope *s, const char *prefix, int min_cols = 1,
                           int max_cols = 3)
{
  og_table_def tab;
  const std::string simple = gt::identifier(prefix);
  tab.name = og_qual(s, simple);
  tab.schema = og_schema(s);
  const int count = gt::random_int(min_cols, max_cols);
  std::ostringstream sql;
  sql << "create table " << tab.name << " (";
  for (int i = 0; i < count; ++i) {
    const std::string col = "c" + std::to_string(i);
    const std::string type = og_type(s);
    tab.columns.push_back(col);
    tab.types.push_back(type);
    if (i)
      sql << ", ";
    sql << col << " " << type;
    if (gt::probability(30))
      sql << " not null";
  }
  sql << ")";
  tab.col0 = tab.columns.front();
  tab.create_sql = sql.str();
  return tab;
}

std::string og_drop_table_sql(const og_table_def &tab)
{
  return "drop table if exists " + tab.name;
}

std::string og_filter_expr_sql(struct scope *s)
{
  std::vector<std::string> choices;
  if (s && s->schema && !s->schema->catalog_roles.empty()) {
    const std::vector<std::string> &roles = s->schema->catalog_roles;
    const size_t idx = static_cast<size_t>(
        gt::random_int(0, static_cast<int>(roles.size()) - 1));
    if (!roles[idx].empty())
      choices.push_back("ROLES(" + type_value::sql_quote(roles[idx]) + ")");
  }
  choices.push_back("IP('127.0.0.1')");
  choices.push_back("APP('sqlsmith_og')");
  return og_pick(choices);
}

std::string og_pl_statement()
{
  const std::string n = std::to_string(gt::random_int(0, 99));
  switch (gt::random_int(0, 4)) {
  case 0:
    return "null";
  case 1:
    return "perform " + n;
  case 2:
    return "raise notice 'sqlsmith_og %', " + n;
  case 3:
    return "if " + n + " > 0 then\n    null;\n  else\n    perform " + n +
           ";\n  end if";
  default:
    return "for i in 1 .. " + std::to_string(gt::random_int(1, 3)) +
           " loop\n    null;\n  end loop";
  }
}

struct og_proc_param {
  std::string name;
  std::string mode;
  std::string type;
};

std::vector<og_proc_param> og_make_params(struct scope *s, bool allow_modes,
                                          int min_count, int max_count)
{
  std::vector<og_proc_param> result;
  const int count = gt::random_int(min_count, max_count);
  for (int i = 0; i < count; ++i) {
    og_proc_param p;
    p.name = "a" + std::to_string(i);
    p.type = og_pick({ "integer", "bigint", "text" });
    if (allow_modes && gt::probability(55))
      p.mode = og_pick({ "in ", "out ", "in out " });
    result.push_back(p);
  }
  return result;
}

std::string og_param_decl_sql(const std::vector<og_proc_param> &params)
{
  std::ostringstream out;
  out << "(";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i)
      out << ", ";
    out << params[i].name << " " << params[i].mode << params[i].type;
  }
  out << ")";
  return out.str();
}

std::string og_param_type_sql(const std::vector<og_proc_param> &params)
{
  std::ostringstream out;
  out << "(";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i)
      out << ", ";
    out << params[i].type;
  }
  out << ")";
  return out.str();
}

std::string og_literal_for_type(const std::string &type)
{
  if (type == "text")
    return og_text_literal("sqlsmith");
  if (type == "bigint")
    return std::to_string(gt::random_int(-1000, 1000));
  return std::to_string(gt::random_int(-1000, 1000));
}

std::string og_create_procedure_sql(struct scope *s, const std::string &name,
                                    const std::vector<og_proc_param> &params,
                                    bool with_authid)
{
  std::ostringstream out;
  out << "create or replace procedure " << name
      << og_param_decl_sql(params);
  if (with_authid && gt::probability(55)) {
    out << " authid " << (gt::probability(50) ? "definer" : "current_user");
  }
  out << " as\nbegin\n  " << og_pl_statement() << ";\nend";
  return out.str();
}

struct og_subprogram {
  bool is_function;
  std::string name;
  bool has_arg;
};

std::vector<og_subprogram> og_make_package_subprograms()
{
  std::vector<og_subprogram> subs;
  const int count = gt::random_int(1, 2);
  for (int i = 0; i < count; ++i) {
    og_subprogram sub;
    sub.is_function = gt::probability(50);
    sub.name = gt::identifier(sub.is_function ? "og_fn" : "og_pr");
    sub.has_arg = gt::probability(55);
    subs.push_back(sub);
  }
  return subs;
}

std::string og_package_spec_sql(const std::string &qualified_name,
                                const std::string &simple_name,
                                const std::vector<og_subprogram> &subs,
                                bool or_replace, bool with_authid)
{
  std::ostringstream out;
  out << "create " << (or_replace ? "or replace " : "") << "package "
      << qualified_name;
  if (with_authid && gt::probability(60))
    out << " authid " << (gt::probability(50) ? "definer" : "current_user");
  out << " " << og_pick({ "as", "is" });
  for (const auto &sub : subs) {
    out << "\n  ";
    if (sub.is_function)
      out << "function " << sub.name << "("
          << (sub.has_arg ? "a integer" : "") << ") return integer;";
    else
      out << "procedure " << sub.name << "("
          << (sub.has_arg ? "a in integer" : "") << ");";
  }
  if (gt::probability(45))
    out << "\n  v_constant integer := " << gt::random_int(-10, 100) << ";";
  out << "\nend " << simple_name;
  return out.str();
}

std::string og_package_body_sql(const std::string &qualified_name,
                                const std::string &simple_name,
                                const std::vector<og_subprogram> &subs)
{
  std::ostringstream out;
  out << "create or replace package body " << qualified_name << " as";
  for (const auto &sub : subs) {
    out << "\n  ";
    if (sub.is_function) {
      out << "function " << sub.name << "("
          << (sub.has_arg ? "a integer" : "")
          << ") return integer is\n  begin\n    return ";
      if (sub.has_arg)
        out << "a + " << gt::random_int(0, 99);
      else
        out << gt::random_int(0, 99);
      out << ";\n  end;";
    } else {
      out << "procedure " << sub.name << "("
          << (sub.has_arg ? "a in integer" : "")
          << ") is\n  begin\n    " << og_pl_statement() << ";\n  end;";
    }
  }
  out << "\nend " << simple_name;
  return out.str();
}

struct og_stmt : prod {
  std::string text;
  og_stmt(prod *p, struct scope *s, gt::node_ptr tree) : prod(p)
  {
    scope = s;
    text = render_grammar(tree);
  }
  void out(std::ostream &o) override { o << text; }
};

std::shared_ptr<prod> og_make(struct scope *s, gt::node_ptr tree)
{
  return std::make_shared<og_stmt>((prod *)0, s, std::move(tree));
}

// ---------------------------------------------------------------------------
// Synonyms and PL/SQL objects

gt::node_ptr og_synonym_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "sqlsmith_og_syn_tbl", 1, 2);
  const bool as_public = gt::probability(30);
  const std::string simple = gt::identifier(as_public ? "og_pub_syn"
                                                       : "og_syn");
  const std::string syn = as_public ? simple : og_qual(s, simple);
  const std::string qualifier = as_public ? "public " : "";
  return gt::seq({
    gt::text(tab.create_sql + "; create "),
    gt::optional(gt::text("or replace "), 70),
    gt::text(qualifier), gt::text("synonym "), gt::text(syn),
    gt::text(" for "), gt::text(tab.name),
    gt::text("; drop "), gt::text(qualifier), gt::text("synonym "),
    gt::optional(gt::text("if exists "), 55), gt::text(syn),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 40),
    gt::text("; "), gt::text(og_drop_table_sql(tab) + ";"),
  });
}

gt::node_ptr og_create_package_tree(struct scope *s)
{
  const std::string simple = gt::identifier("og_pkg");
  const std::string qual = og_qual(s, simple);
  auto subs = og_make_package_subprograms();
  const std::string spec =
      og_package_spec_sql(qual, simple, subs, gt::probability(70),
                          gt::probability(70));
  return gt::seq({
    gt::text(spec),
    gt::text("; drop package if exists " + qual + ";"),
  });
}

gt::node_ptr og_create_package_body_tree(struct scope *s)
{
  const std::string simple = gt::identifier("og_pkg_body");
  const std::string qual = og_qual(s, simple);
  auto subs = og_make_package_subprograms();
  const std::string spec =
      og_package_spec_sql(qual, simple, subs, true, gt::probability(55));
  const std::string body = og_package_body_sql(qual, simple, subs);
  return gt::seq({
    gt::text(spec), gt::text(";\n"), gt::text(body),
    gt::text("; drop package if exists " + qual + ";"),
  });
}

gt::node_ptr og_drop_package_tree(struct scope *s)
{
  const std::string simple = gt::identifier("og_pkg_drop");
  const std::string qual = og_qual(s, simple);
  auto subs = og_make_package_subprograms();
  const std::string spec =
      og_package_spec_sql(qual, simple, subs, true, false);
  const std::string body = og_package_body_sql(qual, simple, subs);
  const bool drop_body = gt::probability(35);
  return gt::seq({
    gt::text(spec), gt::text(";\n"), gt::text(body), gt::text("; "),
    drop_body ? gt::text("drop package body ")
              : gt::text("drop package "),
    gt::optional(gt::text("if exists "), 60),
    gt::text(qual), gt::text(";"),
    drop_body ? gt::text(" drop package if exists " + qual + ";")
              : gt::text(""),
  });
}

gt::node_ptr og_create_procedure_tree(struct scope *s)
{
  const std::string simple = gt::identifier("og_proc");
  const std::string qual = og_qual(s, simple);
  auto params = og_make_params(s, true, 0, 2);
  const std::string sig = og_param_type_sql(params);
  return gt::seq({
    gt::text(og_create_procedure_sql(s, qual, params, true)),
    gt::text("; drop procedure if exists "), gt::text(qual), gt::text(sig),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 35),
    gt::text(";"),
  });
}

gt::node_ptr og_alter_procedure_tree(struct scope *s)
{
  const std::string simple = gt::identifier("og_proc_alt");
  const std::string qual = og_qual(s, simple);
  auto params = og_make_params(s, false, 1, 1);
  params[0].mode.clear();
  const std::string sig = og_param_type_sql(params);
  gt::node_ptr option = gt::choice({
    gt::text("immutable"), gt::text("stable"), gt::text("volatile"),
    gt::text("strict"), gt::text("called on null input"),
    gt::text("returns null on null input"), gt::text("security invoker"),
    gt::text("security definer"),
    gt::seq({ gt::text("cost "), gt::text(gt::int_literal(1, 1000)) }),
    gt::seq({ gt::text("rows "), gt::text(gt::int_literal(1, 1000)) }),
    gt::text("set search_path to " +
             (og_schema(s).empty() ? std::string("public")
                                   : og_schema(s) + ", public")),
  });
  return gt::seq({
    gt::text(og_create_procedure_sql(s, qual, params, true)),
    gt::text("; alter procedure "), gt::text(qual), gt::text(sig),
    gt::text(" "), option,
    gt::optional(gt::text(" restrict"), 30),
    gt::text("; drop procedure if exists "), gt::text(qual), gt::text(sig),
    gt::text(";"),
  });
}

gt::node_ptr og_compile_tree(struct scope *s)
{
  if (gt::probability(50)) {
    const std::string simple = gt::identifier("og_pkg_compile");
    const std::string qual = og_qual(s, simple);
    auto subs = og_make_package_subprograms();
    const std::string spec =
        og_package_spec_sql(qual, simple, subs, true, false);
    const std::string body = og_package_body_sql(qual, simple, subs);
    gt::node_ptr opt = gt::choice({
      gt::text("package"), gt::text("specification"), gt::text("body"),
      gt::text(""),
    });
    return gt::seq({
      gt::text(spec), gt::text(";\n"), gt::text(body),
      gt::text("; alter package "), gt::text(qual),
      gt::text(" compile "), opt,
      gt::text("; drop package if exists "), gt::text(qual), gt::text(";"),
    });
  }
  const std::string simple = gt::identifier("og_proc_compile");
  const std::string qual = og_qual(s, simple);
  auto params = og_make_params(s, false, 1, 1);
  params[0].mode.clear();
  const std::string sig = og_param_type_sql(params);
  return gt::seq({
    gt::text(og_create_procedure_sql(s, qual, params, false)),
    gt::text("; alter procedure "), gt::text(qual), gt::text(sig),
    gt::text(" compile; drop procedure if exists "), gt::text(qual),
    gt::text(sig), gt::text(";"),
  });
}

gt::node_ptr og_call_tree(struct scope *s)
{
  std::string target;
  std::vector<sqltype *> argtypes;
  bool found = false;
  if (s && s->schema) {
    std::vector<package_proc *> procs;
    for (auto &pp : s->schema->standalone_procedures) {
      if (pp.argtypes.size() <= 2 && og_call_types_usable(pp.argtypes))
        procs.push_back(&pp);
    }
    std::set<std::string> pure_sys;
    for (const auto &t : s->schema->builtin.targets) {
      if (t.target_kind != builtin_catalog::kind::scalar)
        continue;
      if (t.schema != "pg_catalog")
        continue;
      if (!t.targetable || !t.deterministic ||
          t.risk_class != builtin_catalog::risk::pure)
        continue;
      pure_sys.insert(t.schema + "|" + t.name + "|" +
                      std::to_string(t.params.size()));
    }
    std::vector<routine *> zero_arg;
    for (auto &r : s->schema->routines) {
      if (!r.schema.empty() && r.schema.find('.') != std::string::npos)
        continue;
      // One/two-argument pg_catalog entries include internal operator and
      // conversion functions whose arguments need domain-specific values.
      // Keep CALL on zero-argument catalog functions and user procedures.
      if (!r.argtypes.empty() || !og_call_types_usable(r.argtypes))
        continue;
      if (!r.restype || r.restype->pseudo)
        continue;
      type_value::spec return_spec;
      if (!type_value::builtin_spec(r.restype->name, return_spec))
        continue;
      const std::string return_base =
          schema::base_type_name(r.restype->name);
      if (return_base == "blob" || return_base == "clob" ||
          return_base == "raw")
        continue;
      if (r.name.compare(0, 3, "gs_") == 0 ||
          r.name.compare(0, 3, "pg_") == 0 ||
          r.name.compare(0, 6, "bucket") == 0 ||
          r.name == "last_insert_id")
        continue;
      const std::string key = r.schema + "|" + r.name + "|" +
                              std::to_string(r.argtypes.size());
      if (!pure_sys.count(key))
        continue;
      zero_arg.push_back(&r);
    }
    if (!procs.empty() && gt::probability(50)) {
      package_proc *pp = procs[static_cast<size_t>(
          gt::random_int(0, static_cast<int>(procs.size()) - 1))];
      target = pp->ident();
      argtypes = pp->argtypes;
      found = true;
    } else if (!zero_arg.empty()) {
      routine *r = zero_arg[static_cast<size_t>(
          gt::random_int(0, static_cast<int>(zero_arg.size()) - 1))];
      target = r->ident();
      argtypes = r->argtypes;
      found = true;
    } else if (!procs.empty()) {
      package_proc *pp = procs[static_cast<size_t>(
          gt::random_int(0, static_cast<int>(procs.size()) - 1))];
      target = pp->ident();
      argtypes = pp->argtypes;
      found = true;
    }
  }
  std::ostringstream sql;
  if (!found)
    sql << "call current_database()";
  else {
    sql << "call " << target << "(";
    for (size_t i = 0; i < argtypes.size(); ++i) {
      if (i)
        sql << ", ";
      sql << og_call_arg_literal(argtypes[i]);
    }
    sql << ")";
  }
  return gt::text(sql.str());
}

gt::node_ptr og_anonymous_block_tree(struct scope *s)
{
  const std::string v = "v_" + std::to_string(gt::random_int(0, 999));
  const std::string n = std::to_string(gt::random_int(0, 99));
  gt::node_ptr body = gt::choice({
    gt::text("begin\n  " + og_pl_statement() + ";\nend;"),
    gt::text("declare\n  " + v + " integer := " + n +
             ";\nbegin\n  perform " + v + ";\nend;"),
    gt::text("declare\n  " + v + " integer := " + n +
             ";\nbegin\n  if " + v + " >= 0 then\n    perform " + v +
             ";\n  else\n    null;\n  end if;\nend;"),
  });
  return body;
}

// ---------------------------------------------------------------------------
// Schema, session, user and trigger DDL

gt::node_ptr og_alter_schema_tree(struct scope *s)
{
  const std::string name = gt::identifier("og_schema");
  // WITH BLOCKCHAIN requires enable_ledger=on at runtime.  Keep both
  // alternatives under parser=only, but only emit the runnable
  // WITHOUT BLOCKCHAIN form against a live target.
  gt::node_ptr alter =
      parser_only_generation_active()
          ? gt::choice({ gt::text("alter schema " + name + " with blockchain;"),
                         gt::text("alter schema " + name + " without blockchain;") })
          : gt::text("alter schema " + name + " without blockchain;");
  return gt::seq({
    gt::text("create schema " + name), gt::text("; "), alter,
    gt::text(" drop schema if exists " + name + " cascade;"),
  });
}

gt::node_ptr og_alter_session_tree(struct scope *s)
{
  (void)s;
  const std::string param = og_pick({ "enable_seqscan", "enable_indexscan",
                                      "enable_nestloop", "enable_hashjoin",
                                      "enable_mergejoin" });
  const std::string value = og_pick({ "on", "off" });
  const std::string op = og_pick({ " to ", " = " });
  return gt::seq({
    gt::text("alter session set " + param + op + value),
    gt::text("; alter session set " + param + " = on;"),
  });
}

gt::node_ptr og_create_user_sql_for_tree(const std::string &name)
{
  return gt::text("create user " + name + " password " + og_password());
}

gt::node_ptr og_alter_user_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_user");
  gt::node_ptr alter = gt::choice({
    gt::text("alter user " + name + " account lock;"),
    gt::text("alter user " + name + " with password " + og_password() + ";"),
    gt::text("alter user " + name + " with encrypted password " +
             og_password() + ";"),
    gt::seq({ gt::text("alter user " + name + " with connection limit "),
              gt::text(gt::int_literal(-1, 100)), gt::text(";") }),
    gt::text("alter user " + name + " account unlock;"),
  });
  return gt::seq({
    og_create_user_sql_for_tree(name), gt::text("; "), alter,
    gt::text(" drop user if exists "), gt::text(name), gt::text(";"),
  });
}

gt::node_ptr og_alter_user_set_tree(struct scope *s)
{
  const std::string name = gt::identifier("og_user_set");
  std::string db = "postgres";
  if (s && s->schema && !s->schema->catalog_databases.empty()) {
    const int idx = gt::random_int(
        0, static_cast<int>(s->schema->catalog_databases.size()) - 1);
    db = s->schema->catalog_databases[static_cast<size_t>(idx)];
  }
  const std::string schema = og_schema(s).empty() ? "public" : og_schema(s);
  gt::node_ptr clause = gt::choice({
    gt::text("set search_path to " + schema + ", public;"),
    gt::text("set work_mem = '4MB';"),
    gt::text("set statement_timeout = " + std::to_string(gt::random_int(0, 1000)) +
             ";"),
    gt::text("set enable_seqscan = " + std::string(gt::probability(50) ? "on" : "off") +
             ";"),
    gt::text("reset search_path;"),
    gt::text("reset work_mem;"),
    gt::text("reset all;"),
  });
  return gt::seq({
    og_create_user_sql_for_tree(name),
    gt::text("; alter user "), gt::text(name), gt::text(" "),
    gt::optional(gt::text("in database " + db + " "), 40), clause,
    gt::text(" drop user if exists "), gt::text(name), gt::text(";"),
  });
}

gt::node_ptr og_drop_user_tree(struct scope *s)
{
  (void)s;
  const int count = gt::random_int(1, 2);
  std::vector<std::string> names;
  std::vector<gt::node_ptr> parts;
  for (int i = 0; i < count; ++i) {
    names.push_back(gt::identifier("og_drop_user"));
    if (i)
      parts.push_back(gt::text("; "));
    parts.push_back(og_create_user_sql_for_tree(names.back()));
  }
  std::ostringstream users;
  for (size_t i = 0; i < names.size(); ++i) {
    if (i)
      users << ", ";
    users << names[i];
  }
  parts.push_back(gt::text("; drop user "));
  parts.push_back(gt::optional(gt::text("if exists "), 55));
  parts.push_back(gt::text(users.str()));
  parts.push_back(gt::optional(
      gt::choice({ gt::text(" cascade"), gt::text(" restrict") }), 45));
  parts.push_back(gt::text(";"));
  return gt::seq(std::move(parts));
}

gt::node_ptr og_drop_group_tree(struct scope *s)
{
  (void)s;
  const int count = gt::random_int(1, 2);
  std::vector<std::string> names;
  std::vector<gt::node_ptr> parts;
  for (int i = 0; i < count; ++i) {
    names.push_back(gt::identifier("og_group"));
    if (i)
      parts.push_back(gt::text("; "));
    parts.push_back(gt::text("create group " + names.back() + " password " +
                             og_password()));
  }
  std::ostringstream users;
  for (size_t i = 0; i < names.size(); ++i) {
    if (i)
      users << ", ";
    users << names[i];
  }
  parts.push_back(gt::text("; drop group "));
  parts.push_back(gt::optional(gt::text("if exists "), 55));
  parts.push_back(gt::text(users.str()));
  parts.push_back(gt::text(";"));
  return gt::seq(std::move(parts));
}

gt::node_ptr og_alter_trigger_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_trg_tbl", 1, 2);
  const std::string fn = gt::identifier("og_trg_fn");
  const std::string trg = gt::identifier("og_trg");
  gt::node_ptr action = gt::choice({
    gt::text("enable"), gt::text("disable"), gt::text("enable replica"),
    gt::text("enable always"),
  });
  return gt::seq({
    gt::text(tab.create_sql + "; create function " + og_qual(s, fn) +
             "() returns trigger language plpgsql as $$ begin return new; end $$; "
             "create trigger " + trg + " before insert on " + tab.name +
             " for each row execute procedure " + fn + "(); alter trigger " +
             trg + " "),
    action,
    gt::text("; drop table if exists " + tab.name +
             " cascade; drop function if exists " + og_qual(s, fn) +
             "() cascade;"),
  });
}

gt::node_ptr og_drop_trigger_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_drop_trg_tbl", 1, 2);
  const std::string fn = gt::identifier("og_drop_trg_fn");
  const std::string trg = gt::identifier("og_drop_trg");
  return gt::seq({
    gt::text(tab.create_sql + "; create function " + og_qual(s, fn) +
             "() returns trigger language plpgsql as $$ begin return new; end $$; "
             "create trigger " + trg + " before insert on " + tab.name +
             " for each row execute procedure " + fn + "(); drop trigger "),
    gt::optional(gt::text("if exists "), 55), gt::text(trg),
    gt::text(" on "), gt::text(tab.name),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 45),
    gt::text("; drop table if exists " + tab.name +
             " cascade; drop function if exists " + og_qual(s, fn) +
             "() cascade;"),
  });
}

gt::node_ptr og_drop_rule_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_rule_tbl", 1, 2);
  const std::string rule = gt::identifier("og_rule");
  return gt::seq({
    gt::text(tab.create_sql + "; create rule " + rule + " as on "),
    gt::choice({ gt::text("insert"), gt::text("update"),
                 gt::text("delete") }),
    gt::text(" to "), gt::text(tab.name), gt::text(" do instead nothing; "
             "drop rule "),
    gt::optional(gt::text("if exists "), 55), gt::text(rule), gt::text(" on "),
    gt::text(tab.name),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 45),
    gt::text("; drop table if exists " + tab.name + " cascade;"),
  });
}

gt::node_ptr og_drop_fdw_tree(struct scope *s)
{
  (void)s;
  const std::string fdw = gt::identifier("og_fdw");
  return gt::seq({
    gt::text("create foreign data wrapper " + fdw + "; drop foreign data wrapper "),
    gt::optional(gt::text("if exists "), 55), gt::text(fdw),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 45),
    gt::text(";"),
  });
}

gt::node_ptr og_drop_foreign_server_tree(struct scope *s)
{
  (void)s;
  const std::string fdw = gt::identifier("og_srv_fdw");
  const std::string srv = gt::identifier("og_server");
  return gt::seq({
    gt::text("create foreign data wrapper " + fdw + "; create server " + srv +
             " foreign data wrapper " + fdw + "; drop server "),
    gt::optional(gt::text("if exists "), 55), gt::text(srv),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 45),
    gt::text("; drop foreign data wrapper if exists " + fdw + ";"),
  });
}

gt::node_ptr og_drop_plang_tree(struct scope *s)
{
  (void)s;
  const std::string lang = gt::identifier("og_lang");
  return gt::seq({
    gt::text("drop "), gt::optional(gt::text("procedural "), 50),
    gt::text("language if exists "), gt::text(lang),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 45),
    gt::text(";"),
  });
}

gt::node_ptr og_alter_foreign_table_tree(struct scope *s)
{
  const std::string fdw = gt::identifier("og_ft_fdw");
  const std::string srv = gt::identifier("og_ft_srv");
  const std::string ft = gt::identifier("og_ft_tbl");
  const std::string qft = og_qual(s, ft);
  const std::string new_col = "c_" + std::to_string(gt::random_int(0, 999));
  gt::node_ptr alter = gt::choice({
    gt::seq({
      gt::text("alter foreign table "),
      gt::optional(gt::text("if exists "), 40),
      gt::text(qft + " add column " + new_col + " " + og_type(s) +
               "; alter foreign table " + qft + " modify (" + new_col + " " +
               og_type(s) + ");"),
    }),
    gt::seq({
      gt::text("alter foreign table "),
      gt::optional(gt::text("if exists "), 40),
      gt::text(qft + " modify (a bigint);"),
    }),
    gt::seq({
      gt::text("alter foreign table "),
      gt::optional(gt::text("if exists "), 40),
      gt::text(qft + " modify (a null);"),
    }),
    gt::seq({
      gt::text("alter foreign table "),
      gt::optional(gt::text("if exists "), 40),
      gt::text(qft + " modify (a not null);"),
    }),
  });
  return gt::seq({
    gt::text("create foreign data wrapper " + fdw +
             "; create server " + srv +
             " foreign data wrapper " + fdw +
             "; create foreign table " + qft + " (a integer) server " + srv +
             "; "),
    alter,
    gt::text(" drop foreign table if exists " + qft +
             "; drop server if exists " + srv +
             "; drop foreign data wrapper if exists " + fdw + ";"),
  });
}

// ---------------------------------------------------------------------------
// Resource pool, workload group, application mappings

std::string og_pool_opts_sql()
{
  if (gt::probability(25))
    return "";
  return " with (mem_percent = " + std::to_string(gt::random_int(1, 100)) + ")";
}

std::string og_group_opts_sql()
{
  if (gt::probability(25))
    return "";
  return " with (act_statements = " + std::to_string(gt::random_int(1, 20)) +
         ")";
}

gt::node_ptr og_create_resource_pool_tree(struct scope *s)
{
  (void)s;
  const std::string pool = gt::identifier("og_pool");
  return gt::seq({
    gt::text("create resource pool " + pool + og_pool_opts_sql()),
    gt::text("; drop resource pool if exists " + pool + ";"),
  });
}

gt::node_ptr og_alter_resource_pool_tree(struct scope *s)
{
  (void)s;
  const std::string pool = gt::identifier("og_pool_alt");
  return gt::text(
      "create resource pool " + pool + " with (mem_percent = " +
      std::to_string(gt::random_int(1, 100)) + "); alter resource pool " +
      pool + " with (mem_percent = " + std::to_string(gt::random_int(1, 100)) +
      "); drop resource pool if exists " + pool + ";");
}

gt::node_ptr og_drop_resource_pool_tree(struct scope *s)
{
  (void)s;
  const std::string pool = gt::identifier("og_pool_drop");
  return gt::seq({
    gt::text("create resource pool " + pool),
    gt::text("; drop resource pool "),
    gt::optional(gt::text("if exists "), 55), gt::text(pool), gt::text(";"),
  });
}

gt::node_ptr og_create_workload_group_tree(struct scope *s)
{
  (void)s;
  const std::string pool = gt::identifier("og_wg_pool");
  const std::string grp = gt::identifier("og_wg");
  const bool use_pool = gt::probability(60);
  std::vector<gt::node_ptr> parts;
  if (use_pool)
    parts.push_back(gt::text("create resource pool " + pool + "; "));
  parts.push_back(gt::text("create workload group " + grp));
  if (use_pool)
    parts.push_back(gt::text(" using resource pool " + pool));
  parts.push_back(gt::text(og_group_opts_sql()));
  parts.push_back(gt::text("; drop workload group if exists " + grp + ";"));
  if (use_pool)
    parts.push_back(gt::text(" drop resource pool if exists " + pool + ";"));
  return gt::seq(std::move(parts));
}

gt::node_ptr og_alter_workload_group_tree(struct scope *s)
{
  (void)s;
  const std::string pool1 = gt::identifier("og_wg_pool1");
  const std::string pool2 = gt::identifier("og_wg_pool2");
  const std::string grp = gt::identifier("og_wg_alt");
  return gt::text(
      "create resource pool " + pool1 + "; create resource pool " + pool2 +
      "; create workload group " + grp + " using resource pool " + pool1 +
      og_group_opts_sql() + "; alter workload group " + grp +
      " using resource pool " + (gt::probability(50) ? pool1 : pool2) +
      og_group_opts_sql() + "; drop workload group if exists " + grp +
      "; drop resource pool if exists " + pool1 +
      "; drop resource pool if exists " + pool2 + ";");
}

gt::node_ptr og_drop_workload_group_tree(struct scope *s)
{
  (void)s;
  const std::string pool = gt::identifier("og_wg_drop_pool");
  const std::string grp = gt::identifier("og_wg_drop");
  return gt::seq({
    gt::text("create resource pool " + pool + "; create workload group " + grp +
             " using resource pool " + pool +
             og_group_opts_sql() + "; drop workload group "),
    gt::optional(gt::text("if exists "), 55), gt::text(grp),
    gt::text("; drop resource pool if exists " + pool + ";"),
  });
}

gt::node_ptr og_create_app_mapping_tree(struct scope *s)
{
  (void)s;
  const std::string grp = gt::identifier("og_app_grp");
  const std::string app = gt::identifier("og_app");
  return gt::seq({
    gt::text("create workload group " + grp + og_group_opts_sql() +
             "; create app workload group mapping " + app),
    gt::optional(gt::text(" with (workload_gpname = '" + grp + "')"), 75),
    gt::text("; drop app workload group mapping if exists " + app +
             "; drop workload group if exists " + grp + ";"),
  });
}

gt::node_ptr og_alter_app_mapping_tree(struct scope *s)
{
  (void)s;
  const std::string grp1 = gt::identifier("og_app_grp1");
  const std::string grp2 = gt::identifier("og_app_grp2");
  const std::string app = gt::identifier("og_app_alt");
  return gt::seq({
    gt::text("create workload group " + grp1 + "; create workload group " +
             grp2 + "; create app workload group mapping " + app +
             " with (workload_gpname = '" + grp1 +
             "'); alter app workload group mapping " + app +
             " with (workload_gpname = '" + grp2 +
             "'); drop app workload group mapping if exists " + app +
             "; drop workload group if exists " + grp1 +
             "; drop workload group if exists " + grp2 + ";"),
  });
}

gt::node_ptr og_drop_app_mapping_tree(struct scope *s)
{
  (void)s;
  const std::string grp = gt::identifier("og_app_drop_grp");
  const std::string app = gt::identifier("og_app_drop");
  return gt::seq({
    gt::text("create workload group " + grp +
             "; create app workload group mapping " + app +
             " with (workload_gpname = '" + grp +
             "'); drop app workload group mapping "),
    gt::optional(gt::text("if exists "), 55), gt::text(app),
    gt::text("; drop workload group if exists " + grp + ";"),
  });
}

// ---------------------------------------------------------------------------
// Audit policies, masking policies and resource labels

std::string og_audit_privileges_sql()
{
  static const char *values[] = {
    "all", "alter", "analyze", "comment", "create", "drop",
    "grant", "revoke", "set", "show", "login_any", "login_failure",
    "login_success", "logout",
  };
  const int count = gt::random_int(1, 2);
  std::vector<std::string> picked;
  for (int i = 0; i < count; ++i) {
    std::string v = values[gt::random_int(
        0, static_cast<int>(sizeof(values) / sizeof(values[0])) - 1)];
    if (std::find(picked.begin(), picked.end(), v) == picked.end())
      picked.push_back(v);
  }
  if (std::find(picked.begin(), picked.end(), "all") != picked.end())
    picked.assign(1, "all");
  std::ostringstream out;
  for (size_t i = 0; i < picked.size(); ++i) {
    if (i)
      out << ", ";
    out << picked[i];
  }
  return out.str();
}

std::string og_audit_access_sql()
{
  static const char *values[] = {
    "all", "copy", "deallocate", "delete", "execute", "insert",
    "prepare", "reindex", "select", "truncate", "update",
  };
  const int count = gt::random_int(1, 2);
  std::vector<std::string> picked;
  for (int i = 0; i < count; ++i) {
    std::string v = values[gt::random_int(
        0, static_cast<int>(sizeof(values) / sizeof(values[0])) - 1)];
    if (std::find(picked.begin(), picked.end(), v) == picked.end())
      picked.push_back(v);
  }
  if (std::find(picked.begin(), picked.end(), "all") != picked.end())
    picked.assign(1, "all");
  std::ostringstream out;
  for (size_t i = 0; i < picked.size(); ++i) {
    if (i)
      out << ", ";
    out << picked[i];
  }
  return out.str();
}

std::string og_create_audit_policy_sql(const std::string &pol,
                                      struct scope *s)
{
  std::ostringstream out;
  out << "create audit policy " << pol;
  if (gt::probability(50)) {
    out << " privileges " << og_audit_privileges_sql();
  } else {
    out << " access " << og_audit_access_sql();
  }
  if (gt::probability(55))
    out << " filter on " << og_filter_expr_sql(s);
  if (gt::probability(60))
    out << " " << (gt::probability(50) ? "enable" : "disable");
  return out.str();
}

gt::node_ptr og_create_audit_policy_tree(struct scope *s)
{
  const std::string pol = gt::identifier("og_audit_pol");
  return gt::seq({
    gt::text(og_create_audit_policy_sql(pol, s)),
    gt::text("; drop audit policy if exists " + pol + ";"),
  });
}

gt::node_ptr og_alter_audit_policy_tree(struct scope *s)
{
  (void)s;
  const std::string pol = gt::identifier("og_audit_alt");
  // openGauss rejects mixing PRIVILEGES and ACCESS clauses on one policy;
  // pair ACCESS alter branches with an ACCESS setup and keep PRIVILEGES
  // branches on a PRIVILEGES setup.
  const int mode = gt::random_int(0, 7);
  std::string setup;
  if (mode == 2)
    setup = "create audit policy " + pol + " privileges create, drop; ";
  else if (mode == 3)
    setup = "create audit policy " + pol + " access select; ";
  else if (mode == 4)
    setup = "create audit policy " + pol + " access select, insert; ";
  else
    setup = "create audit policy " + pol + " privileges create; ";
  std::string alter;
  switch (mode) {
  case 0:
    alter = "alter audit policy " + pol + " comments " +
            og_text_literal("comment") + ";";
    break;
  case 1:
    alter = "alter audit policy " + pol + " add privileges (show, set);";
    break;
  case 2:
    alter = "alter audit policy " + pol + " remove privileges (create);";
    break;
  case 3:
    alter = "alter audit policy " + pol + " add access (insert, select);";
    break;
  case 4:
    alter = "alter audit policy " + pol + " remove access (select);";
    break;
  case 5:
    alter = "alter audit policy " + pol +
            " modify (filter on ip('127.0.0.1'));";
    break;
  case 6:
    alter = "alter audit policy " + pol + " drop filter;";
    break;
  default:
    alter = gt::probability(50)
                ? "alter audit policy " + pol + " enable;"
                : "alter audit policy if exists " + pol + " disable;";
    break;
  }
  return gt::seq({
    gt::text(setup + alter),
    gt::text(" drop audit policy if exists " + pol + ";"),
  });
}

gt::node_ptr og_drop_audit_policy_tree(struct scope *s)
{
  (void)s;
  const std::string pol = gt::identifier("og_audit_drop");
  return gt::seq({
    gt::text("create audit policy " + pol + " privileges create; drop audit policy "),
    gt::optional(gt::text("if exists "), 55), gt::text(pol), gt::text(";"),
  });
}

struct og_masking_setup {
  og_table_def tab;
  std::string label;
  std::string label2;
  std::string pol;
  std::string func;
  std::string func2;
  bool two_actions = false;
};

std::string og_masking_func()
{
  return og_pick({ "maskall", "randommasking", "basicemailmasking",
                   "fullemailmasking", "creditcardmasking",
                   "alldigitsmasking", "shufflemasking" });
}

std::string og_masking_func_excluding(const std::string &a,
                                      const std::string &b)
{
  for (int tries = 0; tries < 16; ++tries) {
    std::string f = og_masking_func();
    if (f != a && f != b)
      return f;
  }
  return (a != "maskall" && b != "maskall") ? "maskall" : "randommasking";
}

og_masking_setup og_make_masking_setup(struct scope *s, const char *pol_prefix,
                                       bool two_actions = false)
{
  og_masking_setup m;
  const std::string table = og_qual(s, gt::identifier("og_mask_tbl"));
  m.tab.name = table;
  m.tab.schema = og_schema(s);
  m.tab.columns = { "c0", "c1" };
  m.tab.types = { "text", "text" };
  m.tab.col0 = "c0";
  m.tab.create_sql = "create table " + table + " (c0 text, c1 text)";
  m.label = gt::identifier("og_mask_label");
  m.label2 = gt::identifier("og_mask_label2");
  m.pol = gt::identifier(pol_prefix);
  m.func = og_masking_func();
  m.two_actions = two_actions;
  if (two_actions)
    m.func2 = og_masking_func_excluding(m.func, "");
  return m;
}

std::string og_masking_setup_sql(const og_masking_setup &m)
{
  std::ostringstream out;
  out << m.tab.create_sql << "; create resource label " << m.label
      << " add column(" << m.tab.name << "." << m.tab.col0 << ");";
  if (m.two_actions) {
    out << " create resource label " << m.label2 << " add column("
        << m.tab.name << ".c1);";
  }
  out << " create masking policy " << m.pol << " " << m.func << " on label("
      << m.label << ")";
  if (m.two_actions)
    out << ", " << m.func2 << " on label(" << m.label2 << ")";
  return out.str();
}

std::string og_masking_cleanup_sql(const og_masking_setup &m)
{
  std::ostringstream out;
  out << " drop masking policy if exists " << m.pol
      << "; drop resource label if exists " << m.label << ";";
  if (m.two_actions)
    out << " drop resource label if exists " << m.label2 << ";";
  out << " drop table if exists " << m.tab.name << ";";
  return out.str();
}

gt::node_ptr og_create_masking_policy_tree(struct scope *s)
{
  og_masking_setup m =
      og_make_masking_setup(s, "og_mask_pol", gt::probability(45));
  std::vector<gt::node_ptr> parts;
  parts.push_back(gt::text(og_masking_setup_sql(m)));
  if (gt::probability(50))
    parts.push_back(gt::text(" filter on " + og_filter_expr_sql(s)));
  if (gt::probability(65))
    parts.push_back(gt::text(gt::probability(55) ? " enable" : " disable"));
  parts.push_back(gt::text(";"));
  parts.push_back(gt::text(og_masking_cleanup_sql(m)));
  return gt::seq(std::move(parts));
}

gt::node_ptr og_alter_masking_policy_tree(struct scope *s)
{
  og_masking_setup m = og_make_masking_setup(s, "og_mask_alt", true);
  const std::string other = og_masking_func_excluding(m.func, m.func2);
  gt::node_ptr alter = gt::choice({
    gt::text("alter masking policy " + m.pol + " comments " +
             og_text_literal("comment") + ";"),
    gt::text("alter masking policy " + m.pol + " enable;"),
    gt::text("alter masking policy " + m.pol + " disable;"),
    gt::text("alter masking policy " + m.pol + " modify " + m.func +
             " on label(" + m.label + ");"),
    gt::text("alter masking policy " + m.pol + " add " + other +
             " on label(" + m.label + ");"),
    gt::text("alter masking policy " + m.pol + " remove " + m.func +
             " on label(" + m.label + ");"),
    gt::text("alter masking policy " + m.pol +
             " modify (filter on ip('127.0.0.1'));"),
    gt::text("alter masking policy " + m.pol + " drop filter;"),
  });
  return gt::seq({
    gt::text(og_masking_setup_sql(m)), gt::text("; "), alter,
    gt::text(og_masking_cleanup_sql(m)),
  });
}

gt::node_ptr og_drop_masking_policy_tree(struct scope *s)
{
  og_masking_setup m = og_make_masking_setup(s, "og_mask_drop", false);
  return gt::seq({
    gt::text(og_masking_setup_sql(m)), gt::text("; drop masking policy "),
    gt::optional(gt::text("if exists "), 55), gt::text(m.pol), gt::text(";"),
    gt::text(og_masking_cleanup_sql(m)),
  });
}

gt::node_ptr og_create_policy_label_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_label_tbl", 2, 2);
  const std::string label = gt::identifier("og_resource_label");
  return gt::seq({
    gt::text(tab.create_sql + "; create resource label "),
    gt::optional(gt::text("if not exists "), 35), gt::text(label),
    gt::text(" add "),
    gt::choice({
      gt::text("table(" + tab.name + ")"),
      gt::text("column(" + tab.name + "." + tab.col0 + ")"),
      gt::text("column(" + tab.name + "." + tab.columns[1] + ")"),
    }),
    gt::text("; drop resource label if exists " + label +
             "; drop table if exists " + tab.name + ";"),
  });
}

gt::node_ptr og_alter_policy_label_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_label_alt_tbl", 2, 2);
  const std::string label = gt::identifier("og_resource_label_alt");
  gt::node_ptr alter = gt::choice({
    gt::text("add column(" + tab.name + "." + tab.columns[1] + ")"),
    gt::text("add table(" + tab.name + ")"),
    gt::text("remove column(" + tab.name + "." + tab.col0 + ")"),
  });
  return gt::seq({
    gt::text(tab.create_sql + "; create resource label " + label +
             " add column(" + tab.name + "." + tab.col0 +
             "); alter resource label " + label + " "),
    alter,
    gt::text("; drop resource label if exists " + label +
             "; drop table if exists " + tab.name + ";"),
  });
}

gt::node_ptr og_drop_policy_label_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_label_drop_tbl", 1, 2);
  const std::string label = gt::identifier("og_resource_label_drop");
  return gt::seq({
    gt::text(tab.create_sql + "; create resource label " + label +
             " add column(" + tab.name + "." + tab.col0 + "); drop resource label "),
    gt::optional(gt::text("if exists "), 55), gt::text(label),
    gt::text("; drop table if exists " + tab.name + ";"),
  });
}

// ---------------------------------------------------------------------------
// RLS policies

std::string og_rls_expr(const og_table_def &tab)
{
  const std::string n = std::to_string(gt::random_int(0, 100));
  std::string base =
      tab.types.empty() ? std::string() : schema::base_type_name(tab.types.front());
  std::transform(base.begin(), base.end(), base.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const bool numeric =
      base == "int2" || base == "int4" || base == "int8" ||
      base == "smallint" || base == "integer" || base == "bigint" ||
      base == "float4" || base == "float8" || base == "real" ||
      base == "double precision" || base == "numeric" || base == "decimal";
  const bool textual =
      base == "text" || base == "varchar" || base == "bpchar" ||
      base == "char" || base == "character" ||
      base == "character varying" || base == "name";
  if (numeric)
    return og_pick({
      tab.col0 + " > " + n,
      tab.col0 + " >= " + n,
      tab.col0 + " = " + n,
      tab.col0 + " <= " + n,
      tab.col0 + " is null",
      tab.col0 + " is not null",
      "true",
      "false",
    });
  if (textual) {
    const std::string q = og_text_literal("s");
    return og_pick({
      tab.col0 + " = " + q,
      tab.col0 + " > " + q,
      tab.col0 + " is null",
      tab.col0 + " is not null",
      "true",
      "false",
    });
  }
  return og_pick({
    tab.col0 + " is null",
    tab.col0 + " is not null",
    "true",
    "false",
  });
}

std::string og_create_rls_sql(const og_table_def &tab, const std::string &pol)
{
  std::ostringstream out;
  out << "create ";
  if (gt::probability(55))
    out << "row level security ";
  out << "policy " << pol << " on " << tab.name;
  if (gt::probability(55))
    out << " as " << (gt::probability(50) ? "permissive" : "restrictive");
  if (gt::probability(60))
    out << " for " << og_pick({ "all", "select", "update", "delete" });
  if (gt::probability(60))
    out << " to " << og_pick({ "public", "current_user" });
  // openGauss rejects CREATE POLICY when neither USING nor WITH CHECK is
  // specified, and does not support FOR INSERT/MERGE RLS policies.
  out << " using (" << og_rls_expr(tab) << ")";
  return out.str();
}

gt::node_ptr og_create_rls_policy_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_rls_tbl", 1, 2);
  const std::string pol = gt::identifier("og_rls_pol");
  return gt::seq({
    gt::text(tab.create_sql + "; " + og_create_rls_sql(tab, pol)),
    gt::text("; drop table if exists " + tab.name + " cascade;"),
  });
}

gt::node_ptr og_alter_rls_policy_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_rls_alt_tbl", 1, 2);
  const std::string pol = gt::identifier("og_rls_alt_pol");
  std::vector<gt::node_ptr> alter_parts;
  alter_parts.push_back(gt::text("alter "));
  if (gt::probability(55))
    alter_parts.push_back(gt::text("row level security "));
  alter_parts.push_back(gt::text("policy " + pol + " on " + tab.name));
  if (gt::probability(55))
    alter_parts.push_back(gt::text(" to " +
                                   std::string(gt::probability(50)
                                                   ? "public"
                                                   : "current_user")));
  alter_parts.push_back(gt::text(" using (" + og_rls_expr(tab) + ")"));
  alter_parts.push_back(gt::text("; drop table if exists " + tab.name +
                                 " cascade;"));
  return gt::seq({
    gt::text(tab.create_sql + "; " + og_create_rls_sql(tab, pol) + "; "),
    gt::seq(std::move(alter_parts)),
  });
}

gt::node_ptr og_drop_rls_policy_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_rls_drop_tbl", 1, 2);
  const std::string pol = gt::identifier("og_rls_drop_pol");
  std::vector<gt::node_ptr> drop_parts;
  drop_parts.push_back(gt::text("drop "));
  if (gt::probability(50))
    drop_parts.push_back(gt::text("row level security "));
  drop_parts.push_back(gt::text("policy "));
  drop_parts.push_back(gt::optional(gt::text("if exists "), 55));
  drop_parts.push_back(gt::text(pol + " on " + tab.name));
  drop_parts.push_back(gt::optional(
      gt::choice({ gt::text(" cascade"), gt::text(" restrict") }), 45));
  drop_parts.push_back(gt::text("; drop table if exists " + tab.name +
                                " cascade;"));
  return gt::seq({
    gt::text(tab.create_sql + "; " + og_create_rls_sql(tab, pol) + "; "),
    gt::seq(std::move(drop_parts)),
  });
}

// ---------------------------------------------------------------------------
// Data sources and directories

std::string og_generic_options_sql(bool alter_form)
{
  const std::string key = og_pick({ "host", "port", "dbname", "username" });
  const std::string val = og_pick({ "'127.0.0.1'", "'1521'", "'sqlsmith'",
                                    "'sqlsmith_user'" });
  if (!alter_form || gt::probability(50))
    return "options (" + key + " " + val + ")";
  return "options (" + og_pick({ "set ", "add " }) + key + " " + val + ")";
}

gt::node_ptr og_create_data_source_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_data_source");
  std::vector<gt::node_ptr> parts;
  parts.push_back(gt::text("create data source " + name));
  if (gt::probability(65))
    parts.push_back(gt::text(" type " + og_text_literal("oracle")));
  if (gt::probability(65))
    parts.push_back(gt::text(" version " +
                             std::string(gt::probability(80)
                                             ? og_text_literal("12c")
                                             : "null")));
  if (gt::probability(80))
    parts.push_back(gt::text(" " + og_generic_options_sql(false)));
  parts.push_back(gt::text("; drop data source if exists " + name +
                           " cascade;"));
  return gt::seq(std::move(parts));
}

gt::node_ptr og_alter_data_source_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_data_source_alt");
  std::vector<gt::node_ptr> alter;
  alter.push_back(gt::text("alter data source " + name + " "));
  const int mode = gt::random_int(0, 3);
  if (mode == 0)
    alter.push_back(gt::text("type " + og_text_literal("oracle") + " " +
                             og_generic_options_sql(true)));
  else if (mode == 1)
    alter.push_back(gt::text("version " + og_text_literal("19c") + " " +
                             og_generic_options_sql(true)));
  else if (mode == 2)
    alter.push_back(gt::text(og_generic_options_sql(true)));
  else
    alter.push_back(gt::text("type " + og_text_literal("postgresql") +
                             " version null " +
                             og_generic_options_sql(true)));
  alter.push_back(gt::text("; drop data source if exists " + name +
                           " cascade;"));
  return gt::seq({
    gt::text("create data source " + name + " type 'oracle' version '12c' "
             "options (host '127.0.0.1'); "),
    gt::seq(std::move(alter)),
  });
}

gt::node_ptr og_drop_data_source_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_data_source_drop");
  return gt::seq({
    gt::text("create data source " + name + " options (host '127.0.0.1'); "
             "drop data source "),
    gt::optional(gt::text("if exists "), 55), gt::text(name),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 45),
    gt::text(";"),
  });
}

gt::node_ptr og_create_directory_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_directory");
  return gt::seq({
    gt::text("create "), gt::optional(gt::text("or replace "), 60),
    gt::text("directory " + name + " as '/tmp/sqlsmith_og_directory'; "
             "drop directory if exists " + name + ";"),
  });
}

gt::node_ptr og_drop_directory_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_directory_drop");
  return gt::seq({
    gt::text("create directory " + name + " as '/tmp/sqlsmith_og_directory'; "
             "drop directory "),
    gt::optional(gt::text("if exists "), 55), gt::text(name), gt::text(";"),
  });
}

// ---------------------------------------------------------------------------
// Materialized view log, contview and stream

gt::node_ptr og_create_matview_log_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_mvlog_tbl", 1, 2);
  return gt::seq({
    gt::text(tab.create_sql + "; create materialized view log on " + tab.name +
             "; drop materialized view log on " + tab.name + "; " +
             og_drop_table_sql(tab) + ";"),
  });
}

gt::node_ptr og_drop_matview_log_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_mvlog_drop_tbl", 1, 2);
  return gt::text(tab.create_sql + "; create materialized view log on " +
                  tab.name + "; drop materialized view log on " + tab.name +
                  "; " + og_drop_table_sql(tab) + ";");
}

gt::node_ptr og_create_contview_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_contview_tbl", 1, 2);
  const std::string cv = gt::identifier("og_contview");
  return gt::seq({
    gt::text(tab.create_sql + "; create "),
    gt::optional(gt::text("or replace "), 55),
    gt::text("contview " + og_qual(s, cv) + " as select " + tab.col0 +
             " from " + tab.name + "; drop contview if exists " +
             og_qual(s, cv) + "; " + og_drop_table_sql(tab) + ";"),
  });
}

gt::node_ptr og_create_stream_tree(struct scope *s)
{
  const std::string name = og_qual(s, gt::identifier("og_stream"));
  return gt::seq({
    gt::text("create "), gt::text("stream "),
    gt::optional(gt::text("if not exists "), 55), gt::text(name),
    gt::text(" (c0 integer, c1 text); drop stream if exists "), gt::text(name),
    gt::text(";"),
  });
}

// ---------------------------------------------------------------------------
// User/role grants (openGauss database-level GrantDbStmt/RevokeDbStmt)

std::string og_db_privilege_sql()
{
  return og_pick({
    "create any table", "alter any table", "drop any table",
    "select any table", "insert any table", "update any table",
    "delete any table", "create any sequence", "create any index",
    "create any function", "execute any function", "create any package",
    "execute any package", "create any type", "create any synonym",
    "create any trigger", "alter any trigger", "drop any trigger",
  });
}

gt::node_ptr og_grant_db_tree(struct scope *s)
{
  (void)s;
  const std::string user = gt::identifier("og_grantee");
  const std::string p1 = og_db_privilege_sql();
  std::string p2 = og_db_privilege_sql();
  if (p2 == p1)
    p2 = p1 == "create any package" ? "create any table"
                                     : "create any package";
  const bool admin_opt = gt::probability(55);
  const std::string privs = p1 + ", " + p2;
  return gt::seq({
    og_create_user_sql_for_tree(user),
    gt::text("; grant " + privs + " to " + user),
    gt::optional(gt::text(" with admin option"), admin_opt ? 100 : 0),
    gt::text(";"),
    gt::text(admin_opt ? " revoke admin option for " + privs + " from " + user +
                             "; revoke " + privs + " from " + user + ";"
                       : " revoke " + privs + " from " + user + ";"),
    gt::text(" drop user if exists " + user + ";"),
  });
}

gt::node_ptr og_revoke_db_tree(struct scope *s)
{
  (void)s;
  const std::string user = gt::identifier("og_revoke_user");
  const std::string privs = og_db_privilege_sql();
  const bool admin_revoke = gt::probability(40);
  gt::node_ptr revoke =
      admin_revoke
          ? gt::text("revoke admin option for " + privs + " from " + user +
                     "; revoke " + privs + " from " + user + ";")
          : gt::text("revoke " + privs + " from " + user + ";");
  return gt::seq({
    og_create_user_sql_for_tree(user),
    gt::text("; grant " + privs + " to " + user +
             (admin_revoke ? " with admin option" : "") + "; "),
    revoke,
    gt::text(" drop user if exists " + user + ";"),
  });
}

// ---------------------------------------------------------------------------
// Shrink / verify / session variable multi-set

gt::node_ptr og_shrink_tree(struct scope *s)
{
  og_table_def tab = og_make_table(s, "og_shrink_tbl", 1, 2);
  return gt::seq({
    gt::text(tab.create_sql + "; shrink table "),
    gt::text(tab.name), gt::optional(gt::text(" nowait"), 50),
    gt::text("; " + og_drop_table_sql(tab) + ";"),
  });
}

gt::node_ptr og_verify_tree(struct scope *s)
{
  if (!parser_only_generation_active()) {
    table *tab = og_pick_user_base_table(s);
    if (tab) {
      std::string sql = og_pick({ "analyze verify ", "analyse verify " });
      sql += og_pick({ "fast ", "complete " });
      sql += tab->ident();
      if (gt::probability(45))
        sql += " cascade";
      return gt::text(sql);
    }
    throw std::runtime_error("openGauss VERIFY requires a live user table");
  }
  og_table_def tab = og_make_table(s, "og_verify_tbl", 1, 2);
  return gt::seq({
    gt::text(tab.create_sql + "; "), 
    gt::choice({ gt::text("analyze"), gt::text("analyse") }),
    gt::text(" verify "),
    gt::choice({ gt::text("fast"), gt::text("complete") }),
    gt::text(" "), gt::text(tab.name),
    gt::optional(gt::text(" cascade"), 45),
    gt::text("; " + og_drop_table_sql(tab) + ";"),
  });
}

gt::node_ptr og_variable_multiset_tree(struct scope *s)
{
  (void)s;
  const std::string v1 = "@og_v" + std::to_string(gt::random_int(0, 9999));
  const std::string v2 = "@og_v" + std::to_string(gt::random_int(0, 9999));
  return gt::seq({
    gt::text("set " + v1 + " = " + std::to_string(gt::random_int(-100, 100))),
    gt::text(", " + v2 + " " + og_pick({ ":=", "=" }) + " " +
             og_text_literal("sqlsmith") + ";"),
  });
}

// ---------------------------------------------------------------------------
// Syntax-only families: B-format compatibility, cluster-wide or destructive

gt::node_ptr og_create_event_tree(struct scope *s)
{
  (void)s;
  const std::string ev = gt::identifier("og_event");
  return gt::choice({
    gt::text("create event " + ev +
             " on schedule every 1 day starts current_timestamp enable "
             "comment 'sqlsmith' do begin null; end;"),
    gt::text("create or replace event " + ev +
             " on schedule at current_timestamp + interval '1' day "
             "disable do begin null; end;"),
    gt::text("create event " + ev + " on schedule every 1 hour "
             "on completion preserve enable do begin null; end;"),
  });
}

gt::node_ptr og_alter_event_tree(struct scope *s)
{
  (void)s;
  const std::string ev = gt::identifier("og_event_alt");
  return gt::choice({
    gt::text("alter event " + ev + " enable;"),
    gt::text("alter event " + ev + " rename to " + ev + "_new;"),
    gt::text("alter event " + ev + " comment 'sqlsmith_alt';"),
    gt::text("alter event " + ev + " on schedule at current_timestamp;"),
  });
}

gt::node_ptr og_drop_event_tree(struct scope *s)
{
  (void)s;
  const std::string ev = og_qual(s, gt::identifier("og_event_drop"));
  return gt::seq({
    gt::text("drop event "), gt::optional(gt::text("if exists "), 55),
    gt::text(ev + ";"),
  });
}

gt::node_ptr og_show_event_tree(struct scope *s)
{
  (void)s;
  return gt::choice({
    gt::text("show events from public;"),
    gt::text("show events like 'sqlsmith%';"),
    gt::text("show events from public like 'sqlsmith%';"),
  });
}

gt::node_ptr og_get_diag_tree(struct scope *s)
{
  (void)s;
  const std::string var = "@og_diag_" + std::to_string(gt::random_int(0, 999));
  if (gt::probability(50)) {
    std::string prefix;
    if (gt::probability(35))
      prefix = gt::probability(50) ? "current " : "stacked ";
    return gt::text("get " + prefix + "diagnostics " + var + " = row_count;");
  }
  const std::string num = std::to_string(gt::random_int(1, 5));
  const std::string item = og_pick({ "message_text", "returned_sqlstate",
                                     "mysql_errno", "class_origin" });
  return gt::text("get diagnostics condition " + num + " " + var + " = " +
                  item + ";");
}

gt::node_ptr og_delimiter_tree(struct scope *s)
{
  (void)s;
  return gt::text("delimiter '//'\n");
}

gt::node_ptr og_drop_assertion_tree(struct scope *s)
{
  (void)s;
  const std::string name = gt::identifier("og_assertion");
  return gt::seq({
    gt::text("drop assertion " + name),
    gt::optional(gt::choice({ gt::text(" cascade"), gt::text(" restrict") }),
                 50),
    gt::text(";"),
  });
}

gt::node_ptr og_create_node_tree(struct scope *s)
{
  (void)s;
  const std::string node = gt::identifier("og_node");
  return gt::seq({
    gt::text("create node " + node + " with (type = 'coordinator', host = "
             "'127.0.0.1', port = " + std::to_string(gt::random_int(10000, 65000)) +
             ");"),
  });
}

gt::node_ptr og_alter_node_tree(struct scope *s)
{
  (void)s;
  const std::string node = gt::identifier("og_node_alt");
  return gt::text("alter node " + node + " with (host = '127.0.0.1', port = " +
                  std::to_string(gt::random_int(10000, 65000)) + ");");
}

gt::node_ptr og_drop_node_tree(struct scope *s)
{
  (void)s;
  const std::string node = gt::identifier("og_node_drop");
  return gt::seq({
    gt::text("drop node "), gt::optional(gt::text("if exists "), 55),
    gt::text(node), gt::optional(
        gt::text(" with (" + gt::identifier("og_node_peer") + ")"), 40),
    gt::text(";"),
  });
}

gt::node_ptr og_create_node_group_tree(struct scope *s)
{
  (void)s;
  const std::string grp = gt::identifier("og_node_group");
  return gt::text(
      "create node group " + grp + " with (" + gt::identifier("og_dn1") +
      ", " + gt::identifier("og_dn2") + ") buckets (0, 1) bucketcnt " +
      std::to_string(gt::random_int(1, 32)) + ";");
}

gt::node_ptr og_alter_node_group_tree(struct scope *s)
{
  (void)s;
  const std::string grp = gt::identifier("og_node_group_alt");
  const std::string grp2 = gt::identifier("og_node_group_alt2");
  const std::string node = gt::identifier("og_node_member");
  return gt::choice({
    gt::text("alter node group " + grp + " set default;"),
    gt::text("alter node group " + grp + " set not vcgroup;"),
    gt::text("alter node group " + grp + " rename to " + grp2 + ";"),
    gt::text("alter node group " + grp + " add node (" + node + ");"),
    gt::text("alter node group " + grp + " delete node (" + node + ");"),
    gt::text("alter node group " + grp + " set sequence to all node;"),
    gt::text("alter node group " + grp + " set table group " + grp2 + ";"),
  });
}

gt::node_ptr og_drop_node_group_tree(struct scope *s)
{
  (void)s;
  const std::string grp = gt::identifier("og_node_group_drop");
  return gt::choice({
    gt::text("drop node group " + grp + ";"),
    gt::text("drop node group " + grp + " distribute from " +
             gt::identifier("og_node_group_src") + ";"),
    gt::text("drop node group " + grp + " to elastic group;"),
  });
}

gt::node_ptr og_alter_coordinator_tree(struct scope *s)
{
  (void)s;
  const std::string coord = gt::identifier("og_coordinator");
  const std::string value = og_pick({ "true", "false", "on", "'sqlsmith'" });
  return gt::text("alter coordinator " + coord + " set " + value +
                  " with (" + gt::identifier("og_coord_peer") + ", " +
                  gt::identifier("og_coord_peer2") + ");");
}

gt::node_ptr og_barrier_tree(struct scope *s)
{
  (void)s;
  return gt::seq({
    gt::text("create barrier"),
    gt::optional(gt::text(" " + og_text_literal("barrier")), 70),
    gt::text(";"),
  });
}

gt::node_ptr og_clean_connection_tree(struct scope *s)
{
  (void)s;
  return gt::choice({
    gt::text("clean connection to all force for database postgres to user public;"),
    gt::text("clean connection to all check for database postgres;"),
    gt::text("clean connection to node (" + gt::identifier("og_dn1") +
             ") for database postgres;"),
  });
}

gt::node_ptr og_exec_direct_tree(struct scope *s)
{
  (void)s;
  return gt::choice({
    gt::text("execute direct on coordinators 'select 1';"),
    gt::text("execute direct on datanodes 'select 1';"),
    gt::text("execute direct on all 'select 1';"),
    gt::text("execute direct on (" + gt::identifier("og_dn1") +
             ") 'select 1';"),
  });
}

gt::node_ptr og_shutdown_tree(struct scope *s)
{
  (void)s;
  return gt::choice({ gt::text("shutdown;"),
                      gt::text("shutdown immediate;") });
}

gt::node_ptr og_alter_global_config_tree(struct scope *s)
{
  (void)s;
  return gt::text("alter global configuration with (sqlsmith_param = '1');");
}

gt::node_ptr og_drop_global_config_tree(struct scope *s)
{
  (void)s;
  return gt::text("drop global configuration " +
                  gt::identifier("og_global_param") + ";");
}

gt::node_ptr og_create_key_tree(struct scope *s)
{
  (void)s;
  const std::string key = gt::identifier("og_master_key");
  if (gt::probability(50)) {
    return gt::text(
        "create client master key " + key +
        " with (key_store = gs_ktool, key_path = '/tmp/sqlsmith_key', "
        "algorithm = aes_256_cbc);");
  }
  return gt::text(
      "create column encryption key " + gt::identifier("og_column_key") +
      " with values (client_master_key = " + key +
      ", algorithm = aead_aes_256_cbc, encrypted_value = 'sqlsmith');");
}

gt::node_ptr og_create_model_tree(struct scope *s)
{
  (void)s;
  const std::string model = gt::identifier("og_model");
  const std::string algo = gt::identifier("logistic_regression");
  gt::node_ptr features =
      gt::optional(gt::text(" features (c0, c1)"), 70);
  gt::node_ptr target = gt::optional(gt::text(" target c0"), 70);
  gt::node_ptr from = gt::optional(gt::text(" from public.pg_class"), 70);
  gt::node_ptr hyper = gt::optional(
      gt::text(" with (learning_rate = 0.01, max_iterations = 10)"), 60);
  return gt::seq({
    gt::text("create model " + model + " using " + algo),
    features, target, from, hyper, gt::text(";"),
  });
}

gt::node_ptr og_drop_model_tree(struct scope *s)
{
  (void)s;
  return gt::text("drop model " + gt::identifier("og_model_drop") +
                  og_pick({ " cascade;", " restrict;", ";" }));
}

gt::node_ptr og_create_weak_password_dictionary_tree(struct scope *s)
{
  (void)s;
  return gt::seq({
    gt::text("create weak password dictionary "),
    gt::optional(gt::text("with values "), 55),
    gt::text("('Sqlsmith_1'), (" +
             og_text_literal("Sqlsmith_2") + ");"),
  });
}

gt::node_ptr og_drop_weak_password_dictionary_tree(struct scope *s)
{
  (void)s;
  return gt::text("drop weak password dictionary;");
}

gt::node_ptr og_snapshot_tree(struct scope *s)
{
  const std::string snap = og_qual(s, gt::identifier("og_snapshot"));
  const std::string ver = "@ " + std::to_string(gt::random_int(1, 100));
  return gt::choice({
    gt::text("create " + og_pick({ "", "temp " }) + "snapshot " + snap + " " +
             ver + " comment is 'sqlsmith' as select 1;"),
    gt::text("sample snapshot " + snap + " " + ver +
             " as s at ratio 0.5;"),
    gt::text("archive snapshot " + snap + " " + ver + ";"),
    gt::text("publish snapshot " + snap + " " + ver + ";"),
    gt::text("purge snapshot " + snap + " " + ver + ";"),
  });
}

gt::node_ptr og_timecapsule_tree(struct scope *s)
{
  const std::string tab = og_qual(s, gt::identifier("og_timecapsule_tbl"));
  return gt::choice({
    gt::text("timecapsule table " + tab + " to before drop;"),
    gt::text("timecapsule table " + tab + " to before truncate;"),
    gt::text("timecapsule table " + tab + " to timestamp current_timestamp;"),
  });
}

gt::node_ptr og_purge_tree(struct scope *s)
{
  const std::string name = og_qual(s, gt::identifier("og_purge_obj"));
  return gt::choice({
    gt::text("purge table " + name + ";"),
    gt::text("purge index " + name + ";"),
    gt::text("purge tablespace pg_default;"),
    gt::text("purge recyclebin;"),
  });
}

} // namespace

std::vector<statement_family> opengauss_statement_families()
{
  return {
    { "og_create_synonym", "CreateSynonymStmt",
      "openGauss CREATE [OR REPLACE] [PUBLIC] SYNONYM lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_synonym_tree(s));
      } },
    { "og_drop_synonym", "DropSynonymStmt",
      "openGauss DROP [PUBLIC] SYNONYM lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_synonym_tree(s));
      } },
    { "og_create_package", "CreatePackageStmt",
      "openGauss Oracle-style CREATE PACKAGE specification",
      2, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_package_tree(s));
      } },
    { "og_create_package_body", "CreatePackageBodyStmt",
      "openGauss CREATE PACKAGE specification + BODY lifecycle",
      2, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_package_body_tree(s));
      } },
    { "og_drop_package", "RemovePackageStmt",
      "openGauss DROP PACKAGE / DROP PACKAGE BODY lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_package_tree(s));
      } },
    { "og_create_procedure", "CreateProcedureStmt",
      "openGauss Oracle-style CREATE OR REPLACE PROCEDURE",
      2, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_procedure_tree(s));
      } },
    { "og_alter_procedure", "AlterProcedureStmt",
      "openGauss CREATE PROCEDURE + ALTER PROCEDURE options",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_procedure_tree(s));
      } },
    { "og_compile", "CompileStmt",
      "openGauss ALTER PROCEDURE/PACKAGE ... COMPILE lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_compile_tree(s));
      } },
    { "og_call", "CallFuncStmt",
      "openGauss CALL procedure(...) lifecycle (skipped during parser-only validation)",
      1, true, og_call_available,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_call_tree(s));
      } },
    { "og_anonymous_block", "AnonyBlockStmt",
      "openGauss DECLARE/BEGIN anonymous PL/SQL block",
      2, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_anonymous_block_tree(s));
      } },
    { "og_alter_schema", "AlterSchemaStmt",
      "openGauss ALTER SCHEMA blockchain/charset/collate on disposable schema",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_schema_tree(s));
      } },
    { "og_alter_session", "AlterSessionStmt",
      "openGauss ALTER SESSION SET with restoration",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_session_tree(s));
      } },
    { "og_alter_user", "AlterUserStmt",
      "openGauss CREATE USER + ALTER USER account/password/limit",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_user_tree(s));
      } },
    { "og_alter_user_set", "AlterUserSetStmt",
      "openGauss ALTER USER [IN DATABASE] SET/RESET parameter",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_user_set_tree(s));
      } },
    { "og_drop_user", "DropUserStmt",
      "openGauss CREATE USER + DROP USER lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_user_tree(s));
      } },
    { "og_drop_group", "DropGroupStmt",
      "openGauss CREATE GROUP + DROP GROUP lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_group_tree(s));
      } },
    { "og_alter_trigger", "AlterTriggerStmt",
      "openGauss ALTER TRIGGER enable/disable variants",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_trigger_tree(s));
      } },
    { "og_drop_trigger", "DropTrigStmt",
      "openGauss DROP TRIGGER lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_trigger_tree(s));
      } },
    { "og_drop_rule", "DropRuleStmt",
      "openGauss DROP RULE lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_rule_tree(s));
      } },
    { "og_drop_fdw", "DropFdwStmt",
      "openGauss DROP FOREIGN DATA WRAPPER lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_fdw_tree(s));
      } },
    { "og_drop_foreign_server", "DropForeignServerStmt",
      "openGauss DROP SERVER lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_foreign_server_tree(s));
      } },
    { "og_drop_plang", "DropPLangStmt",
      "openGauss DROP [PROCEDURAL] LANGUAGE IF EXISTS",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_plang_tree(s));
      } },
    { "og_alter_foreign_table", "AlterForeignTableStmt",
      "openGauss ALTER FOREIGN TABLE ADD COLUMN / MODIFY (column ...)",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_foreign_table_tree(s));
      } },
    { "og_create_resource_pool", "CreateResourcePoolStmt",
      "openGauss CREATE RESOURCE POOL with mem_percent options",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_resource_pool_tree(s));
      } },
    { "og_alter_resource_pool", "AlterResourcePoolStmt",
      "openGauss CREATE + ALTER RESOURCE POOL options",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_resource_pool_tree(s));
      } },
    { "og_drop_resource_pool", "DropResourcePoolStmt",
      "openGauss CREATE + DROP RESOURCE POOL lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_resource_pool_tree(s));
      } },
    { "og_create_workload_group", "CreateWorkloadGroupStmt",
      "openGauss CREATE WORKLOAD GROUP [USING RESOURCE POOL]",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_workload_group_tree(s));
      } },
    { "og_alter_workload_group", "AlterWorkloadGroupStmt",
      "openGauss ALTER WORKLOAD GROUP [USING RESOURCE POOL]",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_workload_group_tree(s));
      } },
    { "og_drop_workload_group", "DropWorkloadGroupStmt",
      "openGauss DROP WORKLOAD GROUP lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_workload_group_tree(s));
      } },
    { "og_create_app_workload_group_mapping", "CreateAppWorkloadGroupMappingStmt",
      "openGauss CREATE APP WORKLOAD GROUP MAPPING",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_app_mapping_tree(s));
      } },
    { "og_alter_app_workload_group_mapping", "AlterAppWorkloadGroupMappingStmt",
      "openGauss ALTER APP WORKLOAD GROUP MAPPING",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_app_mapping_tree(s));
      } },
    { "og_drop_app_workload_group_mapping", "DropAppWorkloadGroupMappingStmt",
      "openGauss DROP APP WORKLOAD GROUP MAPPING lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_app_mapping_tree(s));
      } },
    { "og_create_audit_policy", "CreateAuditPolicyStmt",
      "openGauss CREATE AUDIT POLICY PRIVILEGES/ACCESS + FILTER + status",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_audit_policy_tree(s));
      } },
    { "og_alter_audit_policy", "AlterAuditPolicyStmt",
      "openGauss ALTER AUDIT POLICY comments/actions/filter/status",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_audit_policy_tree(s));
      } },
    { "og_drop_audit_policy", "DropAuditPolicyStmt",
      "openGauss CREATE + DROP AUDIT POLICY lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_audit_policy_tree(s));
      } },
    { "og_create_masking_policy", "CreateMaskingPolicyStmt",
      "openGauss CREATE MASKING POLICY on a resource label",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_masking_policy_tree(s));
      } },
    { "og_alter_masking_policy", "AlterMaskingPolicyStmt",
      "openGauss ALTER MASKING POLICY actions/filter/status",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_masking_policy_tree(s));
      } },
    { "og_drop_masking_policy", "DropMaskingPolicyStmt",
      "openGauss CREATE + DROP MASKING POLICY lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_masking_policy_tree(s));
      } },
    { "og_create_policy_label", "CreatePolicyLabelStmt",
      "openGauss CREATE RESOURCE LABEL on table/column",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_policy_label_tree(s));
      } },
    { "og_alter_policy_label", "AlterPolicyLabelStmt",
      "openGauss ALTER RESOURCE LABEL add/remove resources",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_policy_label_tree(s));
      } },
    { "og_drop_policy_label", "DropPolicyLabelStmt",
      "openGauss CREATE + DROP RESOURCE LABEL lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_policy_label_tree(s));
      } },
    { "og_create_rls_policy", "CreateRlsPolicyStmt",
      "openGauss CREATE ROW LEVEL SECURITY POLICY",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_rls_policy_tree(s));
      } },
    { "og_alter_rls_policy", "AlterRlsPolicyStmt",
      "openGauss ALTER ROW LEVEL SECURITY POLICY",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_rls_policy_tree(s));
      } },
    { "og_drop_rls_policy", "DropRlsPolicyStmt",
      "openGauss DROP ROW LEVEL SECURITY POLICY lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_rls_policy_tree(s));
      } },
    { "og_create_data_source", "CreateDataSourceStmt",
      "openGauss CREATE DATA SOURCE TYPE/VERSION/OPTIONS",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_data_source_tree(s));
      } },
    { "og_alter_data_source", "AlterDataSourceStmt",
      "openGauss CREATE + ALTER DATA SOURCE TYPE/VERSION/OPTIONS",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_data_source_tree(s));
      } },
    { "og_drop_data_source", "DropDataSourceStmt",
      "openGauss CREATE + DROP DATA SOURCE lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_data_source_tree(s));
      } },
    { "og_create_directory", "CreateDirectoryStmt",
      "openGauss CREATE [OR REPLACE] DIRECTORY lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_directory_tree(s));
      } },
    { "og_drop_directory", "DropDirectoryStmt",
      "openGauss CREATE + DROP DIRECTORY lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_directory_tree(s));
      } },
    { "og_create_matview_log", "CreateMatViewLogStmt",
      "openGauss CREATE MATERIALIZED VIEW LOG on table",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_matview_log_tree(s));
      } },
    { "og_drop_matview_log", "DropMatViewLogStmt",
      "openGauss DROP MATERIALIZED VIEW LOG on table",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_matview_log_tree(s));
      } },
    { "og_create_contview", "CreateContQueryStmt",
      "openGauss CREATE [OR REPLACE] CONTVIEW ... AS SELECT",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_contview_tree(s));
      } },
    { "og_create_stream", "CreateStreamStmt",
      "openGauss CREATE STREAM [IF NOT EXISTS] name (columns)",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_stream_tree(s));
      } },
    { "og_grant_db_privileges", "GrantDbStmt",
      "openGauss database-level GRANT ... TO with admin option",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_grant_db_tree(s));
      } },
    { "og_revoke_db_privileges", "RevokeDbStmt",
      "openGauss database-level REVOKE [ADMIN OPTION FOR]",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_revoke_db_tree(s));
      } },
    { "og_shrink", "ShrinkStmt",
      "openGauss SHRINK TABLE lifecycle",
      1, true, og_always,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_shrink_tree(s));
      } },
    { "og_verify", "VerifyStmt",
      "openGauss ANALYZE VERIFY FAST/COMPLETE on an existing table",
      1, true, og_verify_available,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_verify_tree(s));
      } },
    { "og_variable_multiset", "VariableMultiSetStmt",
      "openGauss SET @var = expr, @var := expr (B-format only; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_variable_multiset_tree(s));
      } },

    // Syntax-only registrations: parse-time format checks (B-format events
    // and GET DIAGNOSTICS), cluster-wide destructive statements, distributed
    // topology changes and admin-only global stores are registered for grammar
    // accounting but are not emitted against a live database.
    { "og_create_event", "CreateEventStmt",
      "openGauss CREATE EVENT (B-format only; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_event_tree(s));
      } },
    { "og_alter_event", "AlterEventStmt",
      "openGauss ALTER EVENT (B-format only; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_event_tree(s));
      } },
    { "og_drop_event", "DropEventStmt",
      "openGauss DROP EVENT (B-format only; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_event_tree(s));
      } },
    { "og_show_event", "ShowEventStmt",
      "openGauss SHOW EVENTS (B-format only; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_show_event_tree(s));
      } },
    { "og_get_diag", "GetDiagStmt",
      "openGauss GET DIAGNOSTICS (B-format only; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_get_diag_tree(s));
      } },
    { "og_delimiter", "DelimiterStmt",
      "openGauss/MySQL DELIMITER client statement (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_delimiter_tree(s));
      } },
    { "og_drop_assertion", "DropAssertStmt",
      "openGauss DROP ASSERTION (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_assertion_tree(s));
      } },
    { "og_create_node", "CreateNodeStmt",
      "openGauss CREATE NODE (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_node_tree(s));
      } },
    { "og_alter_node", "AlterNodeStmt",
      "openGauss ALTER NODE (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_node_tree(s));
      } },
    { "og_drop_node", "DropNodeStmt",
      "openGauss DROP NODE (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_node_tree(s));
      } },
    { "og_create_node_group", "CreateNodeGroupStmt",
      "openGauss CREATE NODE GROUP (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_node_group_tree(s));
      } },
    { "og_alter_node_group", "AlterNodeGroupStmt",
      "openGauss ALTER NODE GROUP (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_node_group_tree(s));
      } },
    { "og_drop_node_group", "DropNodeGroupStmt",
      "openGauss DROP NODE GROUP (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_node_group_tree(s));
      } },
    { "og_alter_coordinator", "AlterCoordinatorStmt",
      "openGauss ALTER COORDINATOR (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_coordinator_tree(s));
      } },
    { "og_barrier", "BarrierStmt",
      "openGauss CREATE BARRIER (distributed cluster; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_barrier_tree(s));
      } },
    { "og_clean_conn", "CleanConnStmt",
      "openGauss CLEAN CONNECTION (session disruption; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_clean_connection_tree(s));
      } },
    { "og_exec_direct", "ExecDirectStmt",
      "openGauss EXECUTE DIRECT (distributed arbitrary SQL; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_exec_direct_tree(s));
      } },
    { "og_shutdown", "ShutdownStmt",
      "openGauss SHUTDOWN (instance stop; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_shutdown_tree(s));
      } },
    { "og_alter_global_config", "AlterGlobalConfigStmt",
      "openGauss ALTER GLOBAL CONFIGURATION (cluster-wide; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_alter_global_config_tree(s));
      } },
    { "og_drop_global_config", "DropGlobalConfigStmt",
      "openGauss DROP GLOBAL CONFIGURATION (cluster-wide; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_global_config_tree(s));
      } },
    { "og_create_key", "CreateKeyStmt",
      "openGauss CREATE CLIENT MASTER KEY / COLUMN ENCRYPTION KEY (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_key_tree(s));
      } },
    { "og_create_model", "CreateModelStmt",
      "openGauss DB4AI CREATE MODEL (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_model_tree(s));
      } },
    { "og_drop_model", "DropModelStmt",
      "openGauss DROP MODEL (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_model_tree(s));
      } },
    { "og_create_weak_password_dictionary", "CreateWeakPasswordDictionaryStmt",
      "openGauss CREATE WEAK PASSWORD DICTIONARY (global; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_create_weak_password_dictionary_tree(s));
      } },
    { "og_drop_weak_password_dictionary", "DropWeakPasswordDictionaryStmt",
      "openGauss DROP WEAK PASSWORD DICTIONARY (global; syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_drop_weak_password_dictionary_tree(s));
      } },
    { "og_snapshot", "SnapshotStmt",
      "openGauss SNAPSHOT create/sample/archive/publish/purge (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_snapshot_tree(s));
      } },
    { "og_timecapsule", "TimeCapsuleStmt",
      "openGauss TIMECAPSULE TABLE ... TO ... (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_timecapsule_tree(s));
      } },
    { "og_purge", "PurgeStmt",
      "openGauss PURGE TABLE/INDEX/TABLESPACE/RECYCLEBIN (syntax-only)",
      1, true, available_syntax_only,
      [](struct scope *s) -> std::shared_ptr<prod> {
        return og_make(s, og_purge_tree(s));
      } },
  };
}