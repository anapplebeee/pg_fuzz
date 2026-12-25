/// @file
/// @brief Oracle-only statement families, appended by ivory_oracle_generator.

#include "grammar_ext.hh"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "expr.hh"
#include "prod.hh"
#include "random.hh"
#include "schema.hh"

using namespace std;

namespace {

struct oracle_package_stmt : prod {
  string text;
  oracle_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = s->stmt_uid("sqlsmith_pkg");
    ostringstream out;
    out << "create ";
    if (d6() > 2)
      out << "or replace ";
    out << "package " << name
        << " as function f return number; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_body_stmt : prod {
  string text;
  oracle_package_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = s->stmt_uid("sqlsmith_pkgb");
    ostringstream out;
    out << "create or replace package " << name
        << " as function f return number; end;"
        << " create or replace package body " << name
        << " as function f return number as begin return 1; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_package_stmt : prod {
  string text;
  alter_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = s->stmt_uid("sqlsmith_pkg_alt");
    ostringstream out;
    out << "create package " << name
        << " as function f return number; end;";
    if (d6() > 2)
      out << " alter package " << name << " noneditionable";
    else
      out << " alter package " << name << " rename to "
          << s->stmt_uid("sqlsmith_pkg_ren");
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_type_body_stmt : prod {
  string text;
  oracle_type_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = s->stmt_uid("sqlsmith_objt");
    ostringstream out;
    out << "create type " << name << " as object (v integer);"
        << " create type body " << name
        << " as member function f return integer is begin return v; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

bool oracle_available_always(struct scope *) { return true; }

bool available_package_proc(struct scope *s)
{
  return s && s->schema && !s->schema->package_procedures.empty();
}

struct oracle_package_call_stmt : prod {
  package_proc *pp = 0;
  vector<shared_ptr<value_expr>> parms;
  oracle_package_call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes) {
      auto expr = value_expr::factory(this, at);
      parms.push_back(ensure_type(this, expr, at));
    }
  }
  virtual void out(ostream &out) {
    out << "call " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << *parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << ")";
  }
};

struct oracle_plsql_block_stmt : prod {
  string text;
  oracle_plsql_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int a = d6(), b = d6();
    if (d6() > 2) {
      out << "declare v integer := " << a
          << "; begin v := v + " << b
          << "; if v > 3 then v := v - 1; else v := v + 1; end if;"
          << " exception when others then null; end;";
    } else if (d6() > 2) {
      out << "begin for i in 1.." << (b + 1)
          << " loop null; end loop; end;";
    } else {
      out << "declare v integer := " << a
          << "; begin while v > 0 loop v := v - 1; end loop; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_cursor_stmt : prod {
  string text;
  oracle_plsql_cursor_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream cur;
    if (d6() % 2)
      cur << "declare cursor c1 is select " << (d6() + 1)
          << " as x from dual; begin for r in c1 loop null; end loop; end;";
    else
      cur << "declare cursor c1 is select " << (d6() + 1)
          << " as x from dual union all select " << (d6() + 12)
          << " as x from dual; begin for r in c1 loop null; end loop; end;";
    text = cur.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_function_stmt : prod {
  string text;
  oracle_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = s->stmt_uid("sqlsmith_ofn");
    int k = d6();
    if (d6() > 2) {
      out << "create ";
      if (d6() > 2)
        out << "or replace ";
      out << "function " << name << " return integer as begin return "
          << k << "; end;";
    } else if (d6() > 2) {
      out << "create or replace function " << name
          << "(x integer) return integer as begin return x + " << k
          << "; end;";
    } else {
      out << "create or replace function " << name
          << "(x integer, y integer) return integer as begin return x * y + "
          << k << "; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_procedure_stmt : prod {
  string text;
  oracle_procedure_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = s->stmt_uid("sqlsmith_opro");
    out << "create or replace procedure " << name;
    if (d6() > 2)
      out << "(x integer)";
    else if (d6() > 2)
      out << "(x in integer)";
    else
      out << "(x integer, y varchar2)";
    out << " as begin null; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_overload_stmt : prod {
  string text;
  oracle_package_overload_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = s->stmt_uid("sqlsmith_pkgo");
    ostringstream out;
    out << "create or replace package " << name
        << " as function f(x integer) return integer;"
        << " function f(x varchar2) return varchar2;"
        << " procedure p(x integer); end;"
        << " create or replace package body " << name
        << " as function f(x integer) return integer as begin return x; end;"
        << " function f(x varchar2) return varchar2 as begin return x; end;"
        << " procedure p(x integer) as begin null; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_select_into_stmt : prod {
  string text;
  oracle_select_into_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int k = d6();
    out << "declare v integer; begin select " << k
        << " into v from dual";
    if (d6() > 2)
      out << " where " << k << " = " << (k + 1);
    out << "; exception when no_data_found then null; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dual_select_stmt : prod {
  string text;
  oracle_dual_select_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int k = d6();
    switch (d6() % 4) {
    case 0:
      out << "select rownum, sysdate, systimestamp from dual"
          << " where rownum <= " << (k + 1);
      break;
    case 1:
      out << "select nvl(cast(null as integer), " << k
          << "), decode(" << k << ", 0, 'a', 'b'), to_char(" << k
          << "), to_number('" << k << "') from dual";
      break;
    case 2:
      out << "select cast(" << k << " as number(10,2)),"
          << " cast('x' as varchar2(10)) from dual";
      break;
    default:
      out << "select rownum from dual where exists"
          << " (select " << k << " from dual)";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_block_stmt : prod {
  package_proc *pp = 0;
  vector<shared_ptr<value_expr>> parms;
  oracle_package_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes) {
      auto expr = value_expr::factory(this, at);
      parms.push_back(ensure_type(this, expr, at));
    }
  }
  virtual void out(ostream &out) {
    out << "begin " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << *parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << "); end;";
  }
};

} // namespace

vector<statement_family> oracle_statement_families()
{
  return {
    { "oracle_package", "CreatePackageStmt",
      "Oracle CREATE [OR REPLACE] PACKAGE specification",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_stmt>((prod *)0, s);
      } },
    { "oracle_package_body", "CreatePackageBodyStmt",
      "Oracle CREATE PACKAGE specification + body",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_body_stmt>((prod *)0, s);
      } },
    { "oracle_alter_package", "AlterPackageStmt",
      "Oracle ALTER PACKAGE editionable/rename",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<alter_package_stmt>((prod *)0, s);
      } },
    { "oracle_type_body", "CreateTypeBodyStmt",
      "Oracle CREATE TYPE AS OBJECT + CREATE TYPE BODY",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_type_body_stmt>((prod *)0, s);
      } },
    { "oracle_package_call", "CallStmt",
      "Oracle CALL package.procedure",
      1, true, available_package_proc,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_call_stmt>((prod *)0, s);
      } },
    { "oracle_package_block", "DoStmt",
      "Oracle anonymous block calling a package procedure",
      1, true, available_package_proc,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_block", "DoStmt",
      "Oracle anonymous PL/SQL block with declare/if/loop/exception",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_cursor", "DoStmt",
      "Oracle anonymous PL/SQL cursor FOR loop over dual",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_cursor_stmt>((prod *)0, s);
      } },
    { "oracle_function", "CreateFunctionStmt",
      "Oracle CREATE [OR REPLACE] FUNCTION with RETURN",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_function_stmt>((prod *)0, s);
      } },
    { "oracle_procedure", "CreateFunctionStmt",
      "Oracle CREATE OR REPLACE PROCEDURE with IN/varchar2 args",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_procedure_stmt>((prod *)0, s);
      } },
    { "oracle_package_overload", "CreatePackageStmt",
      "Oracle package with overloaded function/procedure spec and body",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_overload_stmt>((prod *)0, s);
      } },
    { "oracle_select_into", "DoStmt",
      "Oracle anonymous block SELECT INTO with NO_DATA_FOUND handler",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_select_into_stmt>((prod *)0, s);
      } },
    { "oracle_dual_select", "SelectStmt",
      "Oracle SELECT from dual with rownum/sysdate/NVL/DECODE/TO_CHAR/NUMBER",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_dual_select_stmt>((prod *)0, s);
      } }
  };
}