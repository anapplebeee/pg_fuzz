/// @file
/// @brief Pure unit tests for package spec parsing and deterministic pre-test
/// plan generation.  No database connection is required.

#include "builtin_catalog.hh"
#include "live_pretest.hh"
#include "package_meta.hh"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool ok, const std::string &message)
{
  if (!ok)
    throw std::runtime_error(message);
}

bool contains(const std::string &hay, const std::string &needle)
{
  return hay.find(needle) != std::string::npos;
}

const package_meta::member *find_member(
    const package_meta::package_spec &spec, const std::string &name)
{
  for (const auto &m : spec.members)
    if (m.name == name)
      return &m;
  return 0;
}

} // namespace

int main()
try {
  // --- pkgsrc parsing -----------------------------------------------------
  const std::string src =
    "gv integer; "
    "function f_int(x integer) return integer; "
    "function f_txt(x varchar) return varchar; "
    "function f_num(y number) return number; "
    "function g() return integer; "
    "function h(a integer, b varchar) return varchar; "
    "procedure p_noarg; "
    "end";

  auto spec = package_meta::parse_source(src, "pkg", "sc");
  require(spec.package_name == "pkg" && spec.schema_name == "sc",
          "package identity lost during parse");

  const auto *f_int = find_member(spec, "f_int");
  require(f_int && f_int->parsed && !f_int->is_procedure, "f_int not parsed");
  require(f_int->params.size() == 1 && f_int->params[0].name == "x" &&
          package_meta::canonical_type_name(f_int->params[0].type_name) == "int4",
          "f_int argument not parsed");
  require(package_meta::canonical_type_name(f_int->restype) == "int4",
          "f_int result not parsed");

  const auto *f_txt = find_member(spec, "f_txt");
  require(f_txt && f_txt->parsed && f_txt->params.size() == 1,
          "f_txt not parsed");
  require(package_meta::canonical_type_name(f_txt->params[0].type_name) == "varchar",
          "f_txt argument type not normalized");

  const auto *f_num = find_member(spec, "f_num");
  require(f_num && f_num->parsed && f_num->params.size() == 1,
          "f_num not parsed");
  require(package_meta::canonical_type_name(f_num->params[0].type_name) == "numeric",
          "f_num argument type not normalized");

  const auto *p_noarg = find_member(spec, "p_noarg");
  require(p_noarg && p_noarg->parsed && p_noarg->is_procedure,
          "p_noarg not parsed as procedure");
  require(p_noarg->params.empty() && p_noarg->restype.empty(),
          "parameterless procedure carries arguments or result");

  const auto *g = find_member(spec, "g");
  require(g && g->parsed && g->params.empty(), "parameterless function not parsed");
  require(package_meta::canonical_type_name(g->restype) == "int4",
          "parameterless function result not parsed");

  const auto *h = find_member(spec, "h");
  require(h && h->parsed && h->params.size() == 2, "multi-parameter function not parsed");
  require(h->params[0].name == "a" &&
          package_meta::canonical_type_name(h->params[0].type_name) == "int4",
          "h first argument not parsed");
  require(h->params[1].name == "b" &&
          package_meta::canonical_type_name(h->params[1].type_name) == "varchar",
          "h second argument not parsed");

  bool variable_skipped = false, end_skipped = false;
  for (const auto &m : spec.members) {
    if (!m.parsed) {
      if (m.name == "end")
        end_skipped = true;
      else if (contains(m.diagnostic, "declaration ignored"))
        variable_skipped = true;
    }
  }
  require(variable_skipped && end_skipped, "non-member declarations not ignored");

  // --- type name normalization -------------------------------------------
  require(package_meta::canonical_type_name("integer") == "int4", "integer map");
  require(package_meta::canonical_type_name("int") == "int4", "int map");
  require(package_meta::canonical_type_name("bigint") == "int8", "bigint map");
  require(package_meta::canonical_type_name("varchar2") == "varchar", "varchar2 map");
  require(package_meta::canonical_type_name("number") == "numeric", "number map");
  require(package_meta::canonical_type_name("clob") == "text", "clob map");
  require(package_meta::canonical_type_name("varchar(20)") == "varchar",
          "precision stripped");
  require(package_meta::canonical_type_name("sys.number") == "numeric",
          "schema qualifier stripped");

  // --- malformed input must not crash ------------------------------------
  auto bad = package_meta::parse_source("function ;;; garbage declaration;");
  for (const auto &m : bad.members)
    require(m.parsed || !m.diagnostic.empty(), "malformed member lacks diagnostic");

  // --- Oracle pre-test plan -----------------------------------------------
  auto ora = live_pretest::build_plan(1234, true);
  require(contains(ora.test_schema, "sqlsmith_pt_"), "isolated schema name");
  const live_pretest::created_object *pkg = 0;
  bool ora_table = false, ora_view = false, ora_seq = false, ora_index = false;
  bool ora_fn = false, ora_proc = false, ora_type = false, ora_rows = false;
  for (const auto &obj : ora.objects) {
    if (obj.kind == "package")
      pkg = &obj;
    else if (obj.kind == "table") {
      ora_table = true;
      require(contains(obj.ddl, "primary key") && contains(obj.ddl, "check"),
              "Oracle fixture table constraints");
    } else if (obj.kind == "view") ora_view = true;
    else if (obj.kind == "sequence") ora_seq = true;
    else if (obj.kind == "index") ora_index = true;
    else if (obj.kind == "function") ora_fn = true;
    else if (obj.kind == "procedure") ora_proc = true;
    else if (obj.kind == "type") ora_type = true;
    else if (obj.kind == "fixture_dml") ora_rows = true;
  }
  require(pkg != 0, "Oracle plan creates a package");
  require(ora_table && ora_view && ora_seq && ora_index && ora_rows,
          "Oracle plan creates table/view/sequence/index/rows scenarios");
  require(ora_fn && ora_proc && ora_type, "Oracle plan creates standalone routines/type");
  require(contains(pkg->ddl, "create or replace package "), "package spec DDL");
  require(contains(pkg->ddl, "create or replace package body "), "package body DDL");
  require(contains(pkg->ddl, "function f_"), "package function member");
  require(contains(pkg->ddl, "procedure p_noarg;"), "package procedure member");
  require(contains(pkg->ddl, "procedure p_int(i integer);"),
          "package integer-argument procedure member");
  require(contains(pkg->ddl, "procedure p_int(i integer) is begin null; end;"),
          "package integer-argument procedure body");
  require(contains(pkg->ddl, "procedure p_txt(i varchar2);"),
          "package text-argument procedure member");
  require(contains(pkg->ddl, "procedure p_txt(i varchar2) is begin null; end;"),
          "package text-argument procedure body");
  require(contains(pkg->ddl, "function f_add(x integer, y integer) return integer;"),
          "package multi-argument function member");
  require(contains(pkg->ddl, "function f_add(x integer, y integer) return integer is begin return x + y; end;"),
          "package multi-argument function body");
  require(contains(pkg->ddl, "function f_mul(x integer, y integer) return integer;"),
          "package multiply function member");
  require(contains(pkg->ddl, "gv integer := 7;"),
          "package state variable fixture");
  require(contains(pkg->ddl, "function f_state_get return integer;"),
          "package state getter member");
  require(contains(pkg->ddl, "procedure p_state_set(i integer);"),
          "package state setter member");
  require(contains(pkg->ddl, "procedure p_state_set(i integer) is begin gv := i; end;"),
          "package state setter body");
  std::string pkg_ddl = pkg->ddl;

  auto ora_drops = live_pretest::cleanup_sql(ora);
  bool drop_schema = false;
  for (const auto &d : ora_drops)
    if (contains(d, "drop schema if exists " + ora.test_schema + " cascade"))
      drop_schema = true;
  require(drop_schema, "cleanup drops the isolated schema");

  // --- PostgreSQL pre-test plan ------------------------------------------
  auto pg = live_pretest::build_plan(99, false);
  bool fn = false, proc = false, trigger = false, trigger_fn = false;
  for (const auto &obj : pg.objects) {
    if (obj.kind == "function") {
      fn = true;
      require(contains(obj.ddl, "create function "), "PG function DDL");
      require(contains(obj.ddl, "language plpgsql"), "PG function language");
      require(!contains(obj.ddl, " number("), "Oracle number leaked into PG DDL");
    } else if (obj.kind == "procedure") {
      proc = true;
      require(contains(obj.ddl, "create procedure "), "PG procedure DDL");
      require(contains(obj.ddl, "language plpgsql"), "PG procedure language");
    } else if (obj.kind == "trigger") {
      trigger = true;
      require(contains(obj.ddl, "create trigger "), "PG trigger DDL");
    } else if (obj.kind == "trigger_function") {
      trigger_fn = true;
      require(contains(obj.ddl, "returns trigger"), "PG trigger function");
    }
  }
  require(fn && proc && trigger && trigger_fn,
          "PG plan creates function/procedure/trigger scenarios");

  // --- seed determinism ---------------------------------------------------
  auto again = live_pretest::build_plan(1234, true);
  require(again.test_schema == ora.test_schema, "same seed: schema stable");
  const live_pretest::created_object *again_pkg = 0;
  for (const auto &obj : again.objects)
    if (obj.kind == "package")
      again_pkg = &obj;
  require(again_pkg && again_pkg->ddl == pkg_ddl, "same seed: DDL stable");
  auto other = live_pretest::build_plan(1235, true);
  require(other.test_schema != ora.test_schema, "different seed: schema differs");

  // --- schema override for concurrent runs ----------------
  auto over = live_pretest::build_plan(1234, true, "sqlsmith_pt_custom_42");
  require(over.test_schema == "sqlsmith_pt_custom_42", "schema override applied");
  require(contains(over.objects[1].ddl, "sqlsmith_pt_custom_42."),
          "override rewrites fixture identifiers");

  // --- CLI detection ------------------------------------------------------
  char *argv_pre[] = {(char *)"sqlsmith", (char *)"--pre-test"};
  require(live_pretest::requested(2, argv_pre), "--pre-test recognized");
  char *argv_pre_n[] = {(char *)"sqlsmith", (char *)"--pre-test=3"};
  require(live_pretest::requested(2, argv_pre_n), "--pre-test=3 recognized");
  require(live_pretest::option_value(2, argv_pre_n) == "3", "--pre-test value");
  char *argv_other[] = {(char *)"sqlsmith", (char *)"--seed=1"};
  require(!live_pretest::requested(2, argv_other), "other option not pre-test");

  // --- built-in catalog inventory ----------------------------------------
  require(builtin_catalog::make_target_id(
              builtin_catalog::kind::scalar, "pg_catalog", "",
              "length", "length(text)", 1, {"text"}) ==
          "fn:pg_catalog.length(text)",
          "builtin scalar target id");
  require(builtin_catalog::make_target_id(
              builtin_catalog::kind::package_function, "sys", "utl_raw",
              "cast_to_raw", "cast_to_raw(text)", 1, {"text"}) ==
          "pkgfn:sys.utl_raw.cast_to_raw(text)",
          "builtin package target id");
  require(builtin_catalog::classify_package_member(
              "dbms_transaction", "commit") ==
          builtin_catalog::risk::transaction,
          "package transaction risk");
  require(builtin_catalog::classify_package_member(
              "dbms_scheduler", "create_job") ==
          builtin_catalog::risk::resource,
          "package scheduler risk");
  require(builtin_catalog::classify_package_member(
              "utl_match", "edit_distance") == builtin_catalog::risk::pure,
          "package pure risk");
  require(builtin_catalog::classify_package_member(
              "unknown_pkg", "f") == builtin_catalog::risk::needs_review,
          "unknown package requires review");
  require(builtin_catalog::package_type_supported("int4") &&
          builtin_catalog::package_type_supported("varchar[]") &&
          !builtin_catalog::package_type_supported("record"),
          "package type support matrix");

  builtin_catalog::catalog cat;
  builtin_catalog::target t1;
  t1.id = "fn:pg_catalog.length(text)";
  t1.target_kind = builtin_catalog::kind::scalar;
  t1.schema = "pg_catalog";
  t1.name = "length";
  t1.signature = "length(text)";
  t1.restype = "int4";
  t1.risk_class = builtin_catalog::risk::pure;
  t1.targetable = true;
  cat.add(t1);
  cat.add(t1);
  require(cat.targets.size() == 2 && cat.targets[0].id == t1.id &&
          cat.targets[1].id == t1.id + "#2",
          "duplicate inventory target id disambiguated");
  require(cat.find(t1.id) && cat.find(t1.id + "#2") &&
          !cat.find("fn:pg_catalog.missing()"),
          "inventory id lookup");

  builtin_catalog::target filtered;
  filtered.id = "fn:pg_catalog.blocked()";
  filtered.targetable = false;
  filtered.filter_reason = "requires_config:track_commit_timestamp";
  cat.add(filtered);
  std::ostringstream inv;
  builtin_catalog::write_inventory_json(inv, cat, "ivorysql_oracle",
                                        "19.0", "oracle");
  require(contains(inv.str(), "\"format\": \"sqlsmith-builtin-inventory-v1\"") &&
          contains(inv.str(), "\"targetable\": false") &&
          contains(inv.str(), "requires_config:track_commit_timestamp"),
          "inventory JSON carries targetability and filter reason");

  std::cout << "PASS package parsing, type normalization, pre-test DDL, "
               "built-in inventory and seed determinism\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
