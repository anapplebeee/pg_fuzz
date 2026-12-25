/// @file
/// @brief Oracle-only statement families, appended by ivory_oracle_generator.

#include "grammar_ext.hh"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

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
      } }
  };
}