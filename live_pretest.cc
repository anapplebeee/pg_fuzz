/// @file
/// @brief Live pre-test phase: deterministic plan generation and execution.
///
/// The plan creates an isolated schema containing scenario fixtures (base
/// table with constraints, view, sequence, index, fixture rows, functions,
/// procedures, trigger and -- in Oracle mode -- package/type objects) plus
/// random callable members.  All identifiers derive from the seed and the
/// isolated schema is dropped by post_test cleanup.

#include "live_pretest.hh"

#include <algorithm>
#include <iomanip>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>

namespace live_pretest {

namespace {

struct planned_member {
  std::string name;
  std::string arg_type;
  std::string restype;
  bool is_procedure = false;
};

std::string hex_seed(std::uint64_t seed)
{
  std::ostringstream out;
  out << std::hex << std::setw(8) << std::setfill('0') << (seed & 0xffffffffULL);
  return out.str();
}

std::string pg_type_name(const std::string &oracle_type)
{
  if (oracle_type == "number")
    return "numeric";
  return oracle_type;
}

std::string oracle_package_ddl(const std::string &schema,
                               const std::string &pkg,
                               const std::vector<planned_member> &members)
{
  std::ostringstream spec, body;
  spec << "create or replace package " << schema << "." << pkg << " as";
  body << "create or replace package body " << schema << "." << pkg << " as";
  for (const auto &m : members) {
    if (m.is_procedure) {
      std::string sig = m.name;
      if (!m.arg_type.empty())
        sig += "(i " + m.arg_type + ")";
      spec << " procedure " << sig << ";";
      body << " procedure " << sig << " is begin null; end;";
    } else {
      spec << " function " << m.name << "(x " << m.arg_type << ") return "
           << m.restype << ";";
      body << " function " << m.name << "(x " << m.arg_type << ") return "
           << m.restype << " is begin return x; end;";
    }
  }
  // Fixed deterministic helpers make package calls value-checkable instead of
  // only exercising empty "begin null; end;" procedure bodies.
  spec << " gv integer := 7;"
          " function f_add(x integer, y integer) return integer;"
          " function f_mul(x integer, y integer) return integer;"
          " function f_state_get return integer;"
          " procedure p_state_set(i integer);";
  body << " function f_add(x integer, y integer) return integer"
          " is begin return x + y; end;"
          " function f_mul(x integer, y integer) return integer"
          " is begin return x * y; end;"
          " function f_state_get return integer"
          " is begin return gv; end;"
          " procedure p_state_set(i integer)"
          " is begin gv := i; end;";
  spec << " end;";
  body << " end;";
  return spec.str() + " " + body.str();
}

std::string pg_function_ddl(const std::string &ident,
                           const std::string &arg_type,
                           const std::string &restype)
{
  std::ostringstream out;
  out << "create function " << ident << "(" << pg_type_name(arg_type)
      << ") returns " << pg_type_name(restype)
      << " language plpgsql as $$ begin return $1; end $$;";
  return out.str();
}

std::string pg_procedure_ddl(const std::string &ident,
                            const std::string &arg_type)
{
  std::ostringstream out;
  out << "create procedure " << ident << "(" << arg_type
      << ") language plpgsql as $$ begin null; end $$;";
  return out.str();
}

void add_schema_and_table(plan &p, bool oracle, const std::string &h)
{
  created_object schema_obj;
  schema_obj.kind = "schema";
  schema_obj.ident = p.test_schema;
  schema_obj.ddl = "create schema if not exists " + p.test_schema;
  schema_obj.drop_sql = "drop schema if exists " + p.test_schema + " cascade";
  p.objects.push_back(schema_obj);

  std::string tbl = "pt" + h + "_tbl";
  created_object table_obj;
  table_obj.kind = "table";
  table_obj.ident = p.test_schema + "." + tbl;
  if (oracle)
    table_obj.ddl = "create table " + table_obj.ident +
      " (id number primary key, v integer not null, "
      "txt varchar2(50) default 'x', n number(10,2) check (n >= 0))";
  else
    table_obj.ddl = "create table " + table_obj.ident +
      " (id integer primary key, v integer not null, "
      "txt varchar(50) default 'x', n numeric check (n >= 0))";
  table_obj.drop_sql = "drop table if exists " + table_obj.ident + " cascade";
  p.objects.push_back(table_obj);

  created_object rows;
  rows.kind = "fixture_dml";
  rows.ident = table_obj.ident;
  rows.ddl = "insert into " + table_obj.ident +
    " (id, v, txt, n) values (1, 10, 'alpha', 1.5), (2, 25, 'beta', 2.5)";
  rows.drop_sql = "";
  p.objects.push_back(rows);

  created_object view_obj;
  view_obj.kind = "view";
  view_obj.ident = p.test_schema + ".pt" + h + "_vw";
  view_obj.ddl = "create view " + view_obj.ident + " as select id, v, txt, n from " +
                 table_obj.ident;
  view_obj.drop_sql = "drop view if exists " + view_obj.ident;
  p.objects.push_back(view_obj);

  created_object seq_obj;
  seq_obj.kind = "sequence";
  seq_obj.ident = p.test_schema + ".pt" + h + "_seq";
  seq_obj.ddl = "create sequence " + seq_obj.ident +
                " start with 1 increment by 1";
  seq_obj.drop_sql = "drop sequence if exists " + seq_obj.ident;
  p.objects.push_back(seq_obj);

  created_object idx_obj;
  idx_obj.kind = "index";
  idx_obj.ident = p.test_schema + ".pt" + h + "_idx";
  idx_obj.ddl = "create index pt" + h + "_idx on " +
                table_obj.ident + " (v)";
  idx_obj.drop_sql = "drop index if exists " + idx_obj.ident;
  p.objects.push_back(idx_obj);
}

} // namespace

plan build_plan(std::uint64_t seed, bool oracle_mode,
                const std::string &test_schema)
{
  plan p;
  p.oracle_mode = oracle_mode;
  const std::string h = hex_seed(seed);
  p.test_schema = test_schema.empty() ? "sqlsmith_pt_" + h : test_schema;

  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> fn_count(1, 2);

  const std::vector<planned_member> fn_menu = {
    {"f_int", "integer", "integer", false},
    {"f_txt", "varchar", "varchar", false},
    {"f_num", "number", "number", false}
  };

  std::vector<planned_member> members;
  int nfn = fn_count(rng);
  std::vector<size_t> order(fn_menu.size());
  std::iota(order.begin(), order.end(), 0);
  std::shuffle(order.begin(), order.end(), rng);
  for (int i = 0; i < nfn && i < static_cast<int>(order.size()); ++i)
    members.push_back(fn_menu[order[i]]);
  members.push_back({"p_noarg", "", "", true});
  members.push_back({"p_int", "integer", "", true});
  members.push_back({"p_txt", "varchar2", "", true});

  add_schema_and_table(p, oracle_mode, h);
  std::string table_ident = p.objects[1].ident;
  std::string prefix = "pt" + h;

  if (oracle_mode) {
    created_object fn;
    fn.kind = "function";
    fn.ident = p.test_schema + "." + prefix + "_sf";
    fn.ddl = "create or replace function " + fn.ident +
             "(x integer) return integer as begin return x; end;";
    fn.drop_sql = "drop function if exists " + fn.ident;
    p.objects.push_back(fn);

    created_object proc;
    proc.kind = "procedure";
    proc.ident = p.test_schema + "." + prefix + "_sp";
    proc.ddl = "create or replace procedure " + proc.ident +
               "(x integer) as begin null; end;";
    proc.drop_sql = "drop procedure if exists " + proc.ident;
    p.objects.push_back(proc);
  } else {
    std::string fn_ident = p.test_schema + "." + prefix + "_sf";
    created_object fn;
    fn.kind = "function";
    fn.ident = fn_ident;
    fn.ddl = pg_function_ddl(fn_ident, "integer", "integer");
    fn.drop_sql = "drop function if exists " + fn_ident;
    p.objects.push_back(fn);

    std::string proc_ident = p.test_schema + "." + prefix + "_sp";
    created_object proc;
    proc.kind = "procedure";
    proc.ident = proc_ident;
    proc.ddl = pg_procedure_ddl(proc_ident, "integer");
    proc.drop_sql = "drop procedure if exists " + proc_ident;
    p.objects.push_back(proc);
  }

  if (oracle_mode) {
    std::string pkg = prefix + "_pkg";
    created_object obj;
    obj.kind = "package";
    obj.ident = p.test_schema + "." + pkg;
    obj.ddl = oracle_package_ddl(p.test_schema, pkg, members);
    obj.drop_sql = "drop package if exists " + obj.ident;
    p.objects.push_back(obj);

    created_object typ;
    typ.kind = "type";
    typ.ident = p.test_schema + "." + prefix + "_obj";
    typ.ddl = "create or replace type " + typ.ident +
              " as object (v integer);"
              " create or replace type body " + typ.ident +
              " as member function f return integer is begin return v; end; end;";
    typ.drop_sql = "drop type if exists " + typ.ident;
    p.objects.push_back(typ);
  } else {
    std::string trgf = p.test_schema + "." + prefix + "_trgf";
    created_object tf;
    tf.kind = "trigger_function";
    tf.ident = trgf;
    tf.ddl = "create function " + trgf +
             "() returns trigger language plpgsql as $$ "
             "begin new.v := new.v + 1; return new; end $$;";
    tf.drop_sql = "drop function if exists " + trgf;
    p.objects.push_back(tf);

    created_object trg;
    trg.kind = "trigger";
    trg.ident = p.test_schema + "." + prefix + "_trg";
    trg.ddl = "create trigger " + prefix + "_trg before insert on " +
              table_ident + " for each row execute function " + trgf + "()";
    trg.drop_sql = "drop trigger if exists " + prefix + "_trg on " + table_ident;
    p.objects.push_back(trg);
  }

  return p;
}

std::vector<std::string> cleanup_sql(const plan &p)
{
  std::vector<std::string> drops;
  for (const auto &obj : p.objects)
    if (obj.kind != "schema")
      drops.push_back(obj.drop_sql);
  drops.push_back("drop schema if exists " + p.test_schema + " cascade");
  return drops;
}

bool requested(int argc, char *argv[])
{
  for (int i = 1; i < argc; ++i) {
    std::string opt = argv[i];
    if (opt.rfind("--pre-test", 0) == 0)
      return true;
  }
  return false;
}

std::string option_value(int argc, char *argv[])
{
  for (int i = 1; i < argc; ++i) {
    std::string opt = argv[i];
    if (opt.rfind("--pre-test", 0) == 0 && opt.size() > 10 && opt[10] == '=')
      return opt.substr(11);
  }
  return "";
}

result run(std::uint64_t seed, bool oracle_mode,
           const std::string &test_schema,
           const std::function<void(const std::string &stmt)> &execute,
           const std::function<void(const std::string &nsp)> &refresh)
{
  result res;
  res.seed = seed;
  plan p = build_plan(seed, oracle_mode, test_schema);
  res.test_schema = p.test_schema;

  try {
    execute("drop schema if exists " + res.test_schema + " cascade");
  } catch (const std::exception &) {
    /* best effort; CREATE SCHEMA IF NOT EXISTS / CREATE OR REPLACE follows */
  }

  for (auto &obj : p.objects) {
    std::string stmt = obj.ddl;
    if (obj.kind == "schema")
      stmt = "create schema if not exists " + res.test_schema;
    try {
      execute(stmt);
      res.created.push_back(obj);
    } catch (const std::exception &e) {
      res.failures.push_back("DDL: " + stmt + " :: " + e.what());
    }
  }

  if (refresh) {
    try {
      refresh(res.test_schema);
    } catch (const std::exception &e) {
      res.failures.push_back("refresh: " + res.test_schema + " :: " + e.what());
    }
  }
  res.active = true;
  return res;
}

void cleanup(const result &r,
             const std::function<void(const std::string &stmt)> &execute)
{
  if (!r.active)
    return;
  try {
    execute("drop schema if exists " + r.test_schema + " cascade");
  } catch (const std::exception &) {
    /* cleanup is best-effort; the disposable test DB owns leftovers. */
  }
}

} // namespace live_pretest