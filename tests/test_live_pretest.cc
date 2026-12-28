/// @file
/// @brief Pure unit tests for package spec parsing and deterministic pre-test
/// plan generation.  No database connection is required.

#include "builtin_catalog.hh"
#include "live_pretest.hh"
#include "package_meta.hh"
#include "skip_filter.hh"
#include "type_value.hh"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <random>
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

  auto extras = package_meta::parse_source(
      "function fdet(x integer) return integer deterministic; "
      "procedure pout(x out nocopy integer); end",
      "ext", "sc");
  const auto *fdet = find_member(extras, "fdet");
  require(fdet && fdet->parsed &&
          package_meta::canonical_type_name(fdet->restype) == "int4",
          "trailing function clause stripped from return type");
  const auto *pout = find_member(extras, "pout");
  require(pout && pout->parsed && pout->params.size() == 1 &&
          pout->params[0].direction == "out" &&
          package_meta::canonical_type_name(pout->params[0].type_name) == "int4",
          "NOCOPY stripped from OUT parameter type");

  // A schema collision must never adopt existing objects or delete them.
  // Use only callbacks here; no database is contacted by this unit test.
  for (bool og_mode : {false, true}) {
    std::vector<std::string> calls;
    bool refreshed = false;
    auto collision = live_pretest::run(7, false, "sqlsmith_pt_conflict",
        [&](const std::string &sql) {
          calls.push_back(sql);
          throw std::runtime_error("schema already exists");
        }, [&](const std::string &) { refreshed = true; }, nullptr, og_mode);
    require(!collision.ok() && !collision.active && collision.created.empty()
            && !refreshed && calls.size() == 1 &&
            calls[0] == "create schema sqlsmith_pt_conflict",
            "collision refuses all further DDL");
    auto cr = live_pretest::cleanup_checked(collision,
        [&](const std::string &sql) { calls.push_back(sql); });
    require(!cr.attempted && calls.size() == 1, "collision is never cleaned");

    calls.clear();
    auto partial = live_pretest::run(7, false, "sqlsmith_pt_owned",
        [&](const std::string &sql) {
          calls.push_back(sql);
          if (calls.size() == 2) throw std::runtime_error("fixture failure");
        }, {}, nullptr, og_mode);
    require(!partial.ok() && partial.active && calls.size() == 2 &&
            partial.created.size() == 1, "owned partial fixture stops immediately");
    cr = live_pretest::cleanup_checked(partial,
        [&](const std::string &sql) { calls.push_back(sql); });
    require(cr.attempted && cr.drop_ok && calls.size() == 3 &&
            calls.back() == "drop schema if exists sqlsmith_pt_owned cascade",
            "only a freshly created schema is cleaned");
  }
  require(live_pretest::valid_test_schema("sqlsmith_pt_ok") &&
          !live_pretest::valid_test_schema("sqlsmith_pt_") &&
          !live_pretest::valid_test_schema("sqlsmith_pt_Uppercase") &&
          !live_pretest::valid_test_schema("sqlsmith_pt_" + std::string(65, 'x')),
          "invalid/truncated overrides rejected");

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

  // --- openGauss pre-test plan -------------------------------------------
  auto og = live_pretest::build_plan(99, false, "", nullptr, true);
  bool og_proc = false, og_fn = false, og_trigger = false, og_trigger_fn = false;
  bool og_schema = false;
  for (const auto &obj : og.objects) {
    if (obj.kind == "schema") {
      og_schema = true;
      require(contains(obj.ddl, "create schema "),
              "openGauss schema DDL");
      require(!contains(obj.ddl, "if not exists"),
              "openGauss does not support CREATE SCHEMA IF NOT EXISTS");
    } else if (obj.kind == "procedure") {
      og_proc = true;
      require(contains(obj.ddl, "create procedure "), "openGauss procedure DDL");
      require(contains(obj.ddl, "as begin null; end;"),
              "openGauss procedure must use subprogram body syntax");
      require(!contains(obj.ddl, "language plpgsql"),
              "PG procedure LANGUAGE clause leaked into openGauss DDL");
      require(contains(obj.drop_sql, "(integer)"),
              "openGauss procedure drop must carry argument types");
    } else if (obj.kind == "function") {
      og_fn = true;
      require(contains(obj.drop_sql, "(integer)"),
              "openGauss function drop must carry argument types");
    } else if (obj.kind == "trigger_function") {
      og_trigger_fn = true;
      require(contains(obj.drop_sql, "()"),
              "openGauss trigger function drop must carry empty argument list");
    } else if (obj.kind == "trigger") {
      og_trigger = true;
      require(contains(obj.ddl, "create trigger "), "openGauss trigger DDL");
      require(contains(obj.ddl, "execute procedure "),
              "openGauss trigger must use EXECUTE PROCEDURE");
      require(!contains(obj.ddl, "execute function "),
              "PG EXECUTE FUNCTION leaked into openGauss trigger DDL");
    }
  }
  require(og_schema && og_fn && og_proc && og_trigger && og_trigger_fn,
          "openGauss plan creates schema/function/procedure/trigger scenarios");
  for (const auto &obj : og.objects) {
    require(!contains(obj.ddl, "date '"),
            "openGauss A-mode date literal must avoid direct DATE cast");
    require(!contains(obj.ddl, " as date)") ||
                contains(obj.ddl, "as timestamp) as date)"),
            "openGauss date literal must cast through timestamp");
  }

  // --- type value domains and fixtures ------------------------------------
  require(type_value::canonical_name("character varying(20)") == "varchar",
          "varchar typmod canonicalization");
  require(type_value::canonical_name("number(10,2)") == "numeric",
          "Oracle number canonicalization");
  require(type_value::canonical_name("timestamp(3) with time zone") ==
              "timestamptz",
          "timestamp typmod preserves time-zone suffix");
  type_value::spec int2;
  require(type_value::builtin_spec("smallint", int2) &&
          int2.kind == type_value::family::integer &&
          int2.min_int == -32768 && int2.max_int == 32767,
          "int2 domain from builtin specification");
  type_value::spec num;
  require(type_value::builtin_spec("numeric", num), "numeric spec");
  type_value::apply_type_declaration("numeric(8,3)", num);
  require(num.precision == 8 && num.scale == 3,
          "numeric typmod parsed");
  type_value::spec vc;
  require(type_value::builtin_spec("varchar", vc), "varchar spec");
  type_value::apply_type_declaration("varchar2(12)", vc);
  require(vc.length == 12, "varchar2 length parsed");
  std::mt19937_64 trng(20261227);
  std::string int_min = type_value::literal(int2, trng,
                                            type_value::mode::boundary);
  require(int_min == "-32768" || int_min == "32767" ||
              int_min == "-32767" || int_min == "32766",
          "integer boundary comes from domain bounds");
  std::string num_bound = type_value::literal(num, trng,
                                               type_value::mode::boundary);
  require(contains(num_bound, "."), "numeric boundary respects scale");
  std::string vc_bound = type_value::literal(vc, trng,
                                             type_value::mode::boundary);
  size_t decoded = 0;
  require(vc_bound.size() >= 2 && vc_bound.front() == '\'' &&
              vc_bound.back() == '\'',
          "bounded varchar literal is quoted");
  for (size_t i = 1; i + 1 < vc_bound.size(); ++i) {
    ++decoded;
    if (vc_bound[i] == '\'' && i + 2 < vc_bound.size() &&
        vc_bound[i + 1] == '\'')
      ++i;
  }
  require(decoded <= 12, "bounded varchar boundary fits typmod");
  type_value::spec dat;
  require(type_value::builtin_spec("date", dat), "date spec");
  std::string date_bad = type_value::literal(dat, trng,
                                             type_value::mode::failure);
  require(contains(date_bad, "2023-02-30") || contains(date_bad, "2023-13-01") ||
              contains(date_bad, "not-a-date"),
          "date failure literal is invalid");
  type_value::spec ts_spec;
  require(type_value::builtin_spec("timestamp", ts_spec), "timestamp spec");
  auto valid_ymd = [](const std::string &lit) {
    int y = 0, m = 0, d = 0;
    if (lit.size() < 12 || lit.front() != '\'' || lit[1] == '-' ||
        sscanf(lit.c_str() + 1, "%4d-%2d-%2d", &y, &m, &d) != 3)
      return false;
    static const int md[] = {31, 28, 31, 30, 31, 30,
                             31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12)
      return false;
    int dim = md[m - 1];
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
      dim = 29;
    return d >= 1 && d <= dim;
  };
  for (int i = 0; i < 2000; ++i) {
    std::string d = type_value::literal(dat, trng, type_value::mode::normal);
    std::string t = type_value::literal(ts_spec, trng, type_value::mode::normal);
    require(valid_ymd(d), "date normal literal has a valid calendar date");
    require(valid_ymd(t), "timestamp normal literal has a valid calendar date");
    int h = 0, mi = 0, se = 0;
    size_t space = t.find(' ');
    require(space != std::string::npos &&
                sscanf(t.c_str() + space + 1, "%2d:%2d:%2d", &h, &mi, &se) == 3 &&
                h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && se >= 0 && se <= 59,
            "timestamp normal literal has a valid time");
  }
  type_value::spec api;
  require(type_value::builtin_spec("json", api), "json spec");
  require(type_value::builtin_spec("jsonb", api), "jsonb spec");
  auto decode_sql_string = [](const std::string &lit) {
    std::string decoded;
    if (lit.size() < 2 || lit.front() != '\'' || lit.back() != '\'')
      return decoded;
    for (size_t i = 1; i + 1 < lit.size(); ++i) {
      if (lit[i] == '\'' && i + 2 < lit.size() && lit[i + 1] == '\'') {
        decoded.push_back('\'');
        ++i;
      } else {
        decoded.push_back(lit[i]);
      }
    }
    return decoded;
  };
  for (int i = 0; i < 300; ++i) {
    type_value::mode jm = (i % 2 == 0) ? type_value::mode::normal
                                       : type_value::mode::boundary;
    std::string jlit = type_value::literal(api, trng, jm);
    std::string decoded = decode_sql_string(jlit);
    bool shape_ok =
        decoded == "null" || decoded == "[]" || decoded == "true" ||
        (decoded.size() >= 2 && decoded.front() == '[' &&
         decoded.back() == ']') ||
        (decoded.compare(0, 6, "{\"a\": ") == 0 &&
         contains(decoded, ", \"s\": \"") && decoded.back() == '}');
    require(shape_ok, "json literal is valid JSON-shaped text");
  }

  type_value::spec en;
  en.kind = type_value::family::enumeration;
  en.labels = {"alpha", "beta"};
  std::string label = type_value::literal(en, trng, type_value::mode::normal);
  require(contains(label, "alpha") || contains(label, "beta"),
          "enum literal uses live labels");

  // --- catalog-driven pre_test fixtures -----------------------------------
  live_pretest::catalog_snapshot snap;
  live_pretest::catalog_type cty;
  cty.ddl_name = "integer";
  cty.base = "int4";
  type_value::builtin_spec("int4", cty.spec);
  snap.types.push_back(cty);
  live_pretest::catalog_type cty_text;
  cty_text.ddl_name = "text";
  cty_text.base = "text";
  type_value::builtin_spec("text", cty_text.spec);
  snap.types.push_back(cty_text);
  auto with_catalog = live_pretest::build_plan(4321, false, "", &snap);
  bool has_tpcc_tables = false, has_random_table = false,
       has_random_dml = false;
  for (const auto &obj : with_catalog.objects) {
    if (obj.kind == "table" && contains(obj.ident, "_warehouse"))
      has_tpcc_tables = true;
    if (obj.kind == "table" && contains(obj.ident, "_rt")) {
      has_random_table = true;
      require(contains(obj.ddl, "primary key") && contains(obj.ddl, "check"),
              "random fixture table has key and check constraints");
    }
    if (obj.kind == "fixture_dml" && contains(obj.ident, "_rt")) {
      has_random_dml = true;
      require(contains(obj.ddl, "insert into "), "random fixture rows");
    }
  }
  require(has_tpcc_tables, "pre_test includes TPC-C style tables");
  require(has_random_table && has_random_dml,
          "pre_test includes catalog-driven random tables and rows");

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
  builtin_catalog::target control_char;
  control_char.id = "fn:pg_catalog.control()";
  control_char.target_kind = builtin_catalog::kind::scalar;
  control_char.schema = "pg_catalog";
  control_char.name = std::string("c\x01");
  control_char.targetable = false;
  control_char.filter_reason = std::string("bad\x01");
  cat.add(control_char);
  std::ostringstream inv;
  builtin_catalog::write_inventory_json(inv, cat, "ivorysql_oracle",
                                        "19.0", "oracle");
  require(contains(inv.str(), "\"format\": \"sqlsmith-builtin-inventory-v1\"") &&
          contains(inv.str(), "\"targetable\": false") &&
          contains(inv.str(), "requires_config:track_commit_timestamp"),
          "inventory JSON carries targetability and filter reason");
  require(contains(inv.str(), "\\u0001"),
          "inventory JSON pads control escapes to four hex digits");

  // --- skip list parsing and matching ------------------------------------
  skip_filter::list skip;
  {
    std::istringstream in(
        "\xEF\xBB\xBF# known-bad targets\r\n"
        "package_function dbms_utility.format_error_stack() # inline\r\n"
        "function sys.ora_format_error_stack\r\n"
        "feature oracle_exception_block\r\n"
        "package utl_file\r\n"
        "fn:pg_catalog.abs(int4)\r\n"
        "fn:pg_catalog.length(text)#2\r\n"
        "// comment\r\n"
        "-- sql comment\r\n");
    skip.parse(in, "unit-list");
  }
  require(skip.size() == 6, "skip list rule count");
  require(skip.matches_family("oracle_exception_block"),
          "skip feature family name");
  require(!skip.matches_family("oracle_plsql_block"),
          "skip feature does not affect other families");
  require(skip.sql_references_skipped(
              "select dbms_utility.format_error_stack() from dual"),
          "SQL guard detects package function call");
  require(!skip.sql_references_skipped(
              "select dbms_utility.format_error_stack_extra() from dual"),
          "SQL guard checks identifier boundary");
  require(skip.sql_references_skipped(
              "select utl_file.fclose_all() from dual"),
          "SQL guard detects skipped package member access");
  require(skip.sql_references_skipped(
              "select sys.ora_format_error_stack() from dual") &&
          skip.sql_references_skipped(
              "select ora_format_error_stack() from dual"),
          "SQL guard detects qualified and unqualified calls");

  builtin_catalog::target ora_stack;
  ora_stack.id = "fn:sys.ora_format_error_stack()";
  ora_stack.target_kind = builtin_catalog::kind::scalar;
  ora_stack.schema = "sys";
  ora_stack.name = "ora_format_error_stack";
  ora_stack.signature = "ora_format_error_stack()";
  require(skip.matches_target(ora_stack), "skip scalar target");
  require(skip.sql_references_skipped(
              "select ora_format_error_stack() from dual"),
          "skip scalar function SQL guard");

  builtin_catalog::target diag_noarg;
  diag_noarg.id = "pkgfn:sys.dbms_utility.format_error_stack()";
  diag_noarg.target_kind = builtin_catalog::kind::package_function;
  diag_noarg.schema = "sys";
  diag_noarg.package = "dbms_utility";
  diag_noarg.name = "format_error_stack";
  diag_noarg.signature = "format_error_stack()";
  diag_noarg.params = {};
  require(skip.matches_target(diag_noarg),
          "skip package function by zero-argument signature");

  builtin_catalog::target diag_arg = diag_noarg;
  diag_arg.id = "pkgfn:sys.dbms_utility.format_error_stack(int4)";
  diag_arg.signature = "format_error_stack(int4)";
  builtin_catalog::param p;
  p.type_name = "int4";
  diag_arg.params.push_back(p);
  require(!skip.matches_target(diag_arg),
          "signature-qualified rule must not match another overload");

  builtin_catalog::target abs_int;
  abs_int.id = "fn:pg_catalog.abs(int4)";
  abs_int.target_kind = builtin_catalog::kind::scalar;
  abs_int.schema = "pg_catalog";
  abs_int.name = "abs";
  abs_int.signature = "abs(int4)";
  abs_int.params.push_back(p);
  require(skip.matches_target(abs_int), "skip target by canonical target id");
  require(skip.matches_callable(builtin_catalog::kind::scalar, "pg_catalog",
                                "", "abs", {"integer"}),
          "skip routine matches canonicalized type alias");
  require(!skip.matches_callable(builtin_catalog::kind::scalar, "pg_catalog",
                                 "", "abs", {"numeric"}),
          "skip routine rejects different overload");
  require(skip.matches_callable(builtin_catalog::kind::scalar, "pg_catalog",
                                "", "length", {"text"}),
          "skip target id also filters corresponding routine");

  builtin_catalog::target length_first = abs_int;
  length_first.id = "fn:pg_catalog.length(text)";
  length_first.name = "length";
  length_first.signature = "length(text)";
  length_first.params = {p};
  length_first.params[0].type_name = "text";
  require(!skip.matches_target(length_first),
          "duplicate-suffix target id matches only the named overload");
  builtin_catalog::target length_second = length_first;
  length_second.id = "fn:pg_catalog.length(text)#2";
  require(skip.matches_target(length_second),
          "duplicate-suffix target id matches exact duplicate");

  require(skip.skips_package("utl_file") &&
          skip.skips_package_function("utl_file", "fclose_all") &&
          !skip.skips_function("sys", "fclose_all"),
          "package rule filters all package members");

  skip_filter::list generic;
  {
    std::istringstream in(
        "dbms_utility.format_error_backtrace\n"
        "oracle_plsql_block\n"
        "sys.dbms_utility\n");
    generic.parse(in, "generic-list");
  }
  require(generic.size() == 3, "generic rule count");
  require(generic.matches_callable(
              builtin_catalog::kind::package_function, "sys", "dbms_utility",
              "format_error_backtrace", {}),
          "generic rule matches package member");
  require(generic.matches_family("oracle_plsql_block"),
          "generic rule matches family");
  require(generic.skips_package("dbms_utility"),
          "generic two-part and package entries match package");
  require(generic.sql_references_skipped(
              "select dbms_utility.format_error_backtrace() from dual") &&
          generic.sql_references_skipped(
              "select dbms_utility.get_time() from dual"),
          "generic SQL guard covers member and package access");

  skip_filter::list feature_any;
  {
    std::istringstream in("feature oracle\n");
    feature_any.parse(in);
  }
  require(feature_any.matches_family("oracle") &&
          !feature_any.matches_family("oracle_pkg_diag_func"),
          "feature-group rule matches the group token");

  skip_filter::list proc_skip;
  {
    std::istringstream in(
        "proc sys.p_legacy\n"
        "package_proc dbms_output.put_line\n");
    proc_skip.parse(in, "proc-list");
  }
  require(proc_skip.matches_callable(
              builtin_catalog::kind::standalone_procedure, "sys", "",
              "p_legacy", {}) &&
          !proc_skip.matches_callable(
              builtin_catalog::kind::standalone_procedure, "sys", "",
              "p_other", {}),
          "procedure rule matches standalone procedure");
  require(proc_skip.matches_callable(
              builtin_catalog::kind::package_procedure, "sys",
              "dbms_output", "put_line", {}) &&
          !proc_skip.matches_callable(
              builtin_catalog::kind::package_function, "sys",
              "dbms_output", "put_line", {}),
          "package procedure rule filters package procedure");

  bool rejected_unknown = false;
  try {
    std::istringstream in("bogus_name foo\n");
    skip_filter::list bad;
    bad.parse(in, "bad-list");
  } catch (const skip_filter::parse_error &e) {
    rejected_unknown = e.line == 1 && contains(e.what(), "unknown category");
  }
  require(rejected_unknown, "unknown skip-list category rejected with line");
  bool rejected_sig = false;
  try {
    std::istringstream in("\nfunction foo(int4\n");
    skip_filter::list bad;
    bad.parse(in, "bad-list");
  } catch (const skip_filter::parse_error &e) {
    rejected_sig = e.line == 2 && contains(e.what(), "unterminated signature");
  }
  require(rejected_sig, "malformed signature rejected with line number");

  skip_filter::list reloaded;
  {
    std::istringstream first("function foo\n");
    reloaded.parse(first, "first-list");
    std::istringstream second("function bar\n");
    reloaded.parse(second, "second-list");
  }
  require(reloaded.size() == 1 &&
          reloaded.matches_callable(builtin_catalog::kind::scalar, "public",
                                    "", "bar", {}) &&
          !reloaded.matches_callable(builtin_catalog::kind::scalar, "public",
                                     "", "foo", {}),
          "reload replaces previous skip rules");
  bool failed_parse_preserved = false;
  try {
    std::istringstream invalid("bogus foo\n");
    reloaded.parse(invalid, "invalid-list");
  } catch (const skip_filter::parse_error &) {
    failed_parse_preserved = reloaded.size() == 1;
  }
  require(failed_parse_preserved, "failed parse preserves previous rules");

  skip_filter::list spaced_id;
  {
    std::istringstream in("fn:pg_catalog.foo(int4, text)\n");
    spaced_id.parse(in, "spaced-id");
  }
  builtin_catalog::target spaced_target;
  spaced_target.id = "fn:pg_catalog.foo(int4,text)";
  spaced_target.target_kind = builtin_catalog::kind::scalar;
  spaced_target.schema = "pg_catalog";
  spaced_target.name = "foo";
  spaced_target.signature = "foo(int4,text)";
  builtin_catalog::param sp1, sp2;
  sp1.type_name = "int4";
  sp2.type_name = "text";
  spaced_target.params = {sp1, sp2};
  require(spaced_id.matches_target(spaced_target),
          "target id with spaces in signature parsed");
  bool rejected_target_tail = false;
  try {
    std::istringstream in("fn:pg_catalog.foo extra\n");
    skip_filter::list bad;
    bad.parse(in, "bad-id");
  } catch (const skip_filter::parse_error &) {
    rejected_target_tail = true;
  }
  require(rejected_target_tail, "target id rejects stray trailing text");

  // --- P1/P2 additions: type domains, cidr validity, large fixture, reset ---
  {
    type_value::spec cidr;
    require(type_value::builtin_spec("cidr", cidr), "cidr spec available");
    std::mt19937_64 trng(777);
    for (int i = 0; i < 300; ++i) {
      std::string lit = type_value::literal(cidr, trng,
                                             type_value::mode::normal);
      require(lit.size() >= 5 && lit.front() == '\'' && lit.back() == '\'',
              "cidr literal is quoted");
      std::string body = lit.substr(1, lit.size() - 2);
      std::size_t slash = body.find('/');
      require(slash != std::string::npos, "cidr literal has prefix length");
      int prefix = std::stoi(body.substr(slash + 1));
      require(prefix >= 0 && prefix <= 32, "cidr prefix in IPv4 range");
      std::istringstream octets(body.substr(0, slash));
      std::string part;
      unsigned int ip = 0;
      int count = 0;
      while (std::getline(octets, part, '.')) {
        unsigned int value = static_cast<unsigned int>(std::stoul(part));
        require(value <= 255, "cidr octet in range");
        ip = (ip << 8) | value;
        ++count;
      }
      require(count == 4, "cidr has four octets");
      unsigned int mask = prefix == 0 ? 0u : (~0u << (32 - prefix));
      require((ip & ~mask) == 0, "cidr has zero host bits");
    }
    type_value::spec bits;
    require(type_value::builtin_spec("varbit", bits), "varbit spec available");
    bits.length = 9;
    for (int i = 0; i < 20; ++i) {
      std::string lit = type_value::literal(bits, trng,
                                             type_value::mode::normal);
      require(lit.rfind("B'", 0) == 0 && lit.back() == '\'' &&
              lit.size() >= 3 && lit.size() <= 12,
              "bit varying literal length");
      for (std::size_t k = 2; k + 1 < lit.size(); ++k)
        require(lit[k] == '0' || lit[k] == '1', "bit literal only 0/1");
    }
  }
  {
    auto pg = live_pretest::build_plan(4242, false);
    bool big_table = false, big_rows = false;
    std::vector<live_pretest::created_object> fixtures;
    for (const auto &obj : pg.objects) {
      if (obj.kind == "table" && contains(obj.ident, "_big"))
        big_table = true;
      if (obj.kind == "fixture_dml" && contains(obj.ddl, "generate_series(1, 2000)")) {
        big_rows = true;
      }
      if (obj.kind == "fixture_dml")
        fixtures.push_back(obj);
    }
    require(big_table && big_rows,
            "PG pre_test plan includes large fixture table and rows");

    live_pretest::result rr;
    rr.active = true;
    rr.test_schema = pg.test_schema;
    rr.created = fixtures;
    auto stmts = live_pretest::reset_fixture_sql(rr);
    require(!stmts.empty(), "reset_fixture_sql produces replay statements");
    // Deletes come first, in reverse creation order, then inserts in original
    // order.
    std::size_t delete_count = 0;
    for (const auto &obj : fixtures)
      if (obj.kind == "fixture_dml" && !obj.ident.empty())
        ++delete_count;
    require(delete_count > 0 && stmts.size() >= delete_count,
            "reset fixture has delete + insert statements");
    for (std::size_t i = 0; i < delete_count; ++i)
      require(stmts[i].rfind("delete from ", 0) == 0,
              "reset starts with deletes");
    for (std::size_t i = delete_count; i < stmts.size(); ++i)
      require(stmts[i].rfind("insert into ", 0) == 0,
              "reset replays inserts after deletes");

    std::vector<std::string> executed;
    auto report = live_pretest::reset_fixtures(
        rr, [&](const std::string &stmt) { executed.push_back(stmt); });
    require(report.attempted && report.ok && executed == stmts,
            "reset_fixtures executes every statement");
    bool stopped = false;
    auto failed = live_pretest::reset_fixtures(
        rr, [&](const std::string &) {
          if (!stopped) {
            stopped = true;
            throw std::runtime_error("boom");
          }
        });
    require(failed.attempted && !failed.ok && failed.statements == 1 &&
                failed.error == "boom",
            "reset_fixtures records first failure and stops");
  }

  std::cout << "PASS package parsing, type normalization, pre-test DDL, "
               "built-in inventory, reset fixtures and seed determinism\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
