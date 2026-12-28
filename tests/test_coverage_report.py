#!/usr/bin/env python3
"""Tests for execution-backed coverage_report.py (no database required)."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))
import coverage_report as cov


def manifest_fixture():
    return {
        "format": "sqlsmith-grammar-coverage-v3",
        "coverage_semantics": {
            "kind": "static_registry_manifest",
            "runtime_measured": False,
        },
        "generators": {
            "pg": {
                "denominator_key": "postgresql16_gram_y_stmt",
                "statement_production_denominator": 3,
                "registered_families": 3,
                "live_emittable_families": 2,
                "supported_statement_productions": 3,
                "live_emittable_statement_productions": 2,
            },
            "ivorysql_oracle": {
                "denominator_key": "ivorysql6_oracle_ora_gram_y_stmt",
                "statement_production_denominator": 4,
                "registered_families": 4,
                "live_emittable_families": 3,
                "supported_statement_productions": 4,
                "live_emittable_statement_productions": 3,
            },
        },
        "families": [
            {"name": "select_query", "grammar_rule": "SelectStmt",
             "feature": "query", "syntax_only": False,
             "generators": ["pg", "ivorysql_oracle"]},
            {"name": "insert_values", "grammar_rule": "InsertStmt",
             "feature": "dml", "syntax_only": False,
             "generators": ["pg", "ivorysql_oracle"]},
            {"name": "create_assertion", "grammar_rule": "CreateAssertionStmt",
             "feature": "ddl", "syntax_only": True,
             "generators": ["pg", "ivorysql_oracle"]},
            {"name": "oracle_package_call", "grammar_rule": "CreatePackageStmt",
             "feature": "oracle", "syntax_only": False,
             "generators": ["ivorysql_oracle"]},
        ],
        "productions": [
            {"name": "SelectStmt", "postgresql16": True,
             "ivorysql6_oracle": True, "generators": ["pg", "ivorysql_oracle"],
             "families": ["select_query"]},
            {"name": "InsertStmt", "postgresql16": True,
             "ivorysql6_oracle": True, "generators": ["pg", "ivorysql_oracle"],
             "families": ["insert_values"]},
            {"name": "CreateAssertionStmt", "postgresql16": True,
             "ivorysql6_oracle": True, "generators": ["pg", "ivorysql_oracle"],
             "families": ["create_assertion"]},
            {"name": "CreatePackageStmt", "postgresql16": False,
             "ivorysql6_oracle": True, "generators": ["ivorysql_oracle"],
             "families": ["oracle_package_call"]},
        ],
    }


def pg_snapshot_fixture():
    def scope(scope_name, names):
        return [{"scope": scope_name, "name": n} for n in names]

    return {
        "format": cov.CATALOG_FORMAT,
        "dialect": "pg",
        "server_version": "16.4",
        "compatible_mode": "",
        "source": "unit_fixture",
        "functions": scope("pg_catalog",
                           ["abs", "length", "upper", "count", "abs"]),
        "types": [
            {"scope": "pg_catalog", "name": n, "typtype": t}
            for n, t in (("int4", "b"), ("text", "b"), ("varchar", "b"),
                         ("timestamp", "b"), ("timestamptz", "b"),
                         ("char", "b"), ("pg_mcv_list", "b"),
                         ("int4range", "r"))
        ],
        "packages": [],
    }


def oracle_snapshot_fixture():
    return {
        "format": cov.CATALOG_FORMAT,
        "dialect": "ivorysql_oracle",
        "server_version": "16.4",
        "compatible_mode": "oracle",
        "source": "unit_fixture",
        "functions": [
            {"scope": "pg_catalog", "name": "length"},
            {"scope": "pg_catalog", "name": "upper"},
            {"scope": "sys", "name": "to_char"},
            {"scope": "sys", "name": "sysdate"},
        ],
        "types": [
            {"scope": "pg_catalog", "name": n, "typtype": t}
            for n, t in (("int4", "b"), ("text", "b"), ("date", "b"),
                         ("timestamp", "b"), ("interval", "b"))
        ] + [
            {"scope": "sys", "name": n, "typtype": t}
            for n, t in (("oravarcharchar", "b"), ("oravarcharbyte", "b"),
                         ("oradate", "b"), ("number", "b"),
                         ("blob", "d"), ("raw", "d"))
        ],
        "packages": [
            {"scope": "sys", "name": "dbms_output",
             "members": ["put_line", "new_line"]},
            {"scope": "sys", "name": "dbms_random",
             "members": ["value"]},
        ],
    }


def record(family, sql, status="ok", **extra):
    rec = {"family": family, "sql": sql, "status": status,
           "executed": status not in ("skipped", "parser_error", "parser_ok")}
    rec.update(extra)
    return rec


class RedactionTests(unittest.TestCase):
    def test_opaque_connection_redaction(self):
        for value in ("postgresql://u:fixture_password@host/db",
                      "postgresql://host/db?password=fixture_password",
                      "host=h password='fixture password' dbname=d",
                      "passfile=/tmp/private sslkey=/tmp/private"):
            self.assertEqual(cov.redact_conninfo(value), "[redacted]")


class TokenizerAndDetectionTests(unittest.TestCase):
    def test_comments_and_literals_are_not_sql_calls(self):
        sql = (
            "select length('fake_func()'), q'[fake_other()]', $$fake_dollar()$$, "
            "\"Upper\"(1) /* outer /* fake_block() */ fake_nested() */ "
            "from t -- fake_line()\nwhere x = E'it\\'s fake_escape()';"
        )
        toks = cov.tokenize(sql)
        funcs, _, _ = cov.detect_calls(
            toks, {"length", "fake_func", "fake_other", "fake_dollar",
                   "fake_block", "fake_nested", "fake_line", "fake_escape",
                   "upper"}, {}, {})
        self.assertEqual(funcs, {"length", "upper"})

    def test_type_contexts_and_aliases(self):
        snap = pg_snapshot_fixture()
        surfaces, aliases, _ = cov.build_type_inventory("pg", snap)
        self.assertIn("int4", surfaces)
        self.assertIn("text", surfaces)
        self.assertNotIn("char", surfaces)
        self.assertNotIn("pg_mcv_list", surfaces)
        toks = cov.tokenize(
            "select cast(x as integer), y::varchar, date '2024-01-01', "
            "interval '1 day' from t;"
        )
        found = cov.detect_types(toks, aliases)
        self.assertTrue({"int4", "varchar"} <= found, found)
        self.assertNotIn("int4range", found)
        toks2 = cov.tokenize(
            "create table t (a integer primary key, b timestamp with time zone, "
            "c text); alter table t add column d varchar;"
        )
        found2 = cov.detect_types(toks2, aliases)
        self.assertTrue({"int4", "timestamptz", "text", "varchar"} <= found2,
                        found2)

    def test_oracle_surface_aliases_and_package_calls(self):
        snap = oracle_snapshot_fixture()
        surfaces, aliases, _ = cov.build_type_inventory("ivorysql_oracle", snap)
        self.assertIn("varchar2", surfaces)
        self.assertNotIn("oravarcharchar", surfaces)
        toks = cov.tokenize(
            "begin dbms_output.put_line('x'); "
            "sys.dbms_output.new_line; end;"
        )
        funcs, pkgs, members = cov.detect_calls(
            toks, {"length", "put_line"}, {"dbms_output"},
            {"dbms_output": {"put_line", "new_line"}})
        self.assertEqual(funcs, set())
        self.assertEqual(pkgs, {"dbms_output"})
        self.assertEqual(members,
                         {"dbms_output.put_line", "dbms_output.new_line"})
        snap2 = oracle_snapshot_fixture()
        snap2["types"].extend([
            {"scope": "pg_catalog", "name": "numeric", "typtype": "b"},
            {"scope": "pg_catalog", "name": "varchar", "typtype": "b"},
        ])
        surfaces2, aliases2, scopes2 = cov.build_type_inventory(
            "ivorysql_oracle", snap2)
        self.assertNotIn("numeric", surfaces2)
        self.assertNotIn("varchar", surfaces2)
        self.assertNotIn("numeric", scopes2["pg_catalog"])
        self.assertEqual(scopes2["pg_catalog"].isdisjoint({"numeric", "varchar"}),
                         True)
        self.assertIn("number", surfaces2)
        self.assertIn("varchar2", surfaces2)
        self.assertEqual(aliases2["numeric"], "number")
        self.assertEqual(aliases2["varchar"], "varchar2")
        toks2 = cov.tokenize(
            "select cast(x as varchar2(10)), date '2024-01-01', "
            "sys.sysdate from dual;"
        )
        found = cov.detect_types(toks2, aliases)
        self.assertIn("varchar2", found)
        self.assertIn("date", found)
        funcs2, _, _ = cov.detect_calls(toks2, {"sysdate"}, {}, {})
        self.assertIn("sysdate", funcs2)

    def test_parse_package_members(self):
        src = """
        -- PROCEDURE commented_out;
        /* FUNCTION block_commented; */
        PROCEDURE enable(buffer_size INTEGER DEFAULT 20000);
        PROCEDURE disable;
        FUNCTION CAST_TO_RAW(c IN VARCHAR2) RETURN RAW;
        """
        self.assertEqual(cov.parse_package_members(src),
                         ["cast_to_raw", "disable", "enable"])


class ReportComputationTests(unittest.TestCase):
    def test_explicit_execution_and_independent_relation_tiers(self):
        rows = [
            record("select_query", "select 1 where false and length('x')=1"),
            record("select_query", "select 1", executed=False),
            {"family": "select_query", "sql": "select abs(1)", "status": "ok"},
            record("select_query", "select 1", result_checked=True,
                   check_kind="determinism"),
            record("select_query", "select 1,1", result_checked=True,
                   check_kind="norec_count_pair"),
            record("select_query", "select 1,2", status="result_mismatch",
                   result_checked=True, check_kind="tlp_count_pair"),
        ]
        report = cov.compute_report("pg", "pg", rows, manifest_fixture(),
                                    pg_snapshot_fixture())
        q = report["queries"]
        self.assertEqual(q["executed_records"], 4)
        self.assertEqual(q["executed_ok_records"], 3)
        self.assertEqual(q["checked_records"], 3)
        self.assertEqual(q["matched_records"], 2)
        self.assertEqual(q["verified_records"], 1)
        self.assertEqual(q["execution_flag_missing_records"], 1)
        f = report["dimensions"]["functions"]
        self.assertIn("length", f["covered_names"])
        self.assertNotIn("abs", f["covered_names"])
        self.assertEqual(f["independent_signature_verification"], "NOT_MEASURED")

    def test_pg_verified_and_accepted_tiers(self):
        records = [
            record("select_query",
                   "select length('abc'), count(*) from t where x::text = 'a';"),
            record("insert_values", "insert into t values (1);"),
            record("select_query", "select upper('a') from t;",
                   status="expected_error"),
            record("select_query", "select abs(1);", status="unexpected_error"),
            record("select_query", "select lower('a');", status="skipped"),
        ]
        snap = pg_snapshot_fixture()
        snap["functions"].append({"scope": "pg_catalog", "name": "lower"})
        report = cov.compute_report("pg", "pg", records, manifest_fixture(), snap)
        summary = report["summary"]

        self.assertEqual(summary["grammar"]["statement_productions"]["covered"], 2)
        self.assertEqual(summary["grammar"]["statement_productions"]["denominator"], 3)
        self.assertEqual(summary["grammar"]["statement_productions"]["live_covered"], 2)
        self.assertEqual(summary["grammar"]["statement_productions"]["live_denominator"], 2)
        self.assertEqual(summary["grammar"]["statement_families"]["covered"], 2)
        self.assertEqual(summary["grammar"]["statement_families"]["denominator"], 2)
        self.assertEqual(summary["features"]["covered"], 2)
        self.assertEqual(summary["features"]["denominator"], 2)

        # Verified functions: length, count. upper is accepted_only; abs/lower
        # were not accepted because their statuses are unexpected_error/skipped.
        fn = report["dimensions"]["functions"]
        self.assertEqual(fn["covered"], 2)
        self.assertEqual(fn["denominator"], 5)
        self.assertEqual(set(fn["covered_names"]), {"length", "count"})
        self.assertIn("upper", fn["missing"])
        self.assertEqual(fn["accepted_covered"], 3)
        self.assertIn("upper", fn["accepted_covered_names"])
        self.assertNotIn("abs", fn["accepted_covered_names"])
        self.assertNotIn("lower", fn["accepted_covered_names"])
        self.assertEqual(report["dimensions"]["functions"]["by_scope"]
                         ["pg_catalog"]["covered"], 2)

        ty = report["dimensions"]["types"]
        self.assertEqual(ty["covered"], 1)
        self.assertIn("text", ty["covered_types"])
        self.assertEqual(summary["packages"]["supported"], False)
        self.assertEqual(report["queries"]["executed_ok_records"], 2)
        self.assertEqual(report["queries"]["verified_records"], 0)
        self.assertEqual(report["queries"]["accepted_records"], 3)
        prod = report["dimensions"]["grammar"]["statement_productions"]
        self.assertIn("CreateAssertionStmt",
                      prod["syntax_only_only_rules"])
        self.assertIn("CreateAssertionStmt", prod["missing"])
        self.assertNotIn("CreateAssertionStmt", prod["live_missing"])

    def test_pg_dollar_body_constructs_are_detected(self):
        sql = ("do $sqlsmith$ declare v integer; begin "
               "execute 'select 1' into v; begin perform 1/0; "
               "exception when division_by_zero then null; end; "
               "end $sqlsmith$;")
        tokens = cov.tokenize(sql)
        probes = cov.compiled_construct_probes("pg")
        found = cov.detect_constructs(sql, tokens, probes)
        self.assertIn("plsql_block", found)
        self.assertIn("dynamic_sql", found)
        self.assertIn("exception_handler", found)

    def test_default_scheduled_family_denominator(self):
        manifest = manifest_fixture()
        # Mark one PG family as scheduled, add an Ivory-only scheduled family
        # and an Ivory matrix-unsupported family in the same manifest.
        for f in manifest["families"]:
            f["default_scheduled_pg"] = (f["name"] == "select_query")
            if "ivorysql_oracle" in f["generators"]:
                f["ivory_supported"] = f["name"] != "oracle_package_call"
                f["ivory_legacy_self_check"] = False
                f["default_scheduled_ivorysql_oracle"] = (
                    f["name"] == "select_query")
        manifest["generators"]["pg"]["default_scheduled_families"] = 1
        manifest["generators"]["ivorysql_oracle"][
            "default_scheduled_families"] = 1
        records = [record("select_query", "select 1")]
        report = cov.compute_report(
            "pg", "pg", records, manifest, pg_snapshot_fixture())
        fam = report["dimensions"]["grammar"]["statement_families"]
        self.assertEqual(fam["default_scheduled_denominator"], 1)
        self.assertEqual(fam["default_scheduled_covered"], 1)
        self.assertEqual(fam["excluded_from_default_schedule"],
                         {"insert_values": "manifest_disabled"})
        summary = report["summary"]["grammar"]["statement_families"]
        self.assertEqual(summary["default_scheduled_covered"], 1)
        self.assertEqual(summary["default_scheduled_denominator"], 1)
        # Ivory matrix-unsupported family is excluded for another reason.
        iv_report = cov.compute_report(
            "ivorysql_oracle", "ivorysql_oracle",
            [record("select_query", "select 1")], manifest,
            oracle_snapshot_fixture())
        iv_fam = iv_report["dimensions"]["grammar"]["statement_families"]
        self.assertEqual(iv_fam["excluded_from_default_schedule"].get(
            "oracle_package_call"), "matrix_unsupported")

    def test_oracle_packages_types_and_constructs(self):
        records = [
            record("oracle_package_call",
                   "begin dbms_output.put_line('x'); "
                   "sys.dbms_output.new_line; end;"),
            record("select_query",
                   "select cast(x as varchar2(10)), date '2024-01-02', "
                   "to_char(1), sys.sysdate from dual;"),
            record("select_query",
                   "select length('fake_pkg.fake_member()') "
                   "/* fake_func() */ from dual;"),
            record("oracle_package_call",
                   "create or replace package p as procedure x; end;"),
            record("select_query", "select upper(1) from dual;",
                   status="result_mismatch"),
        ]
        snap = oracle_snapshot_fixture()
        report = cov.compute_report("ivorysql_oracle", "ivorysql_oracle",
                                    records, manifest_fixture(), snap)
        summary = report["summary"]
        self.assertTrue(summary["packages"]["supported"])
        self.assertEqual(summary["packages"]["packages"]["covered"], 1)
        self.assertEqual(summary["packages"]["packages"]["denominator"], 2)
        self.assertEqual(summary["packages"]["members"]["covered"], 2)
        self.assertEqual(summary["packages"]["members"]["denominator"], 3)
        by_pkg = report["dimensions"]["packages"]["by_package"]
        self.assertTrue(by_pkg["dbms_output"]["covered"])
        self.assertFalse(by_pkg["dbms_random"]["covered"])
        self.assertEqual(by_pkg["dbms_output"]["members_missing"], [])

        funcs = report["dimensions"]["functions"]
        self.assertEqual(set(funcs["covered_names"]),
                         {"length", "to_char", "sysdate"})
        self.assertEqual(funcs["denominator"], 4)
        self.assertIn("upper", funcs["missing"])
        self.assertEqual(funcs["accepted_covered"], 4)

        types = report["dimensions"]["types"]
        self.assertIn("varchar2", types["covered_types"])
        self.assertIn("date", types["covered_types"])
        self.assertIn("number", types["missing"])

        constructs = report["dimensions"]["grammar"]["syntax_constructs"]
        self.assertIn("plsql_block", constructs["covered_constructs"])
        self.assertIn("package_ddl", constructs["covered_constructs"])
        self.assertIn("connect_by", constructs["missing"])

        # Grammar: CreatePackageStmt observed by package_call family; all
        # three live families/productions are covered (select, insert missing).
        prod = report["dimensions"]["grammar"]["statement_productions"]
        self.assertEqual(prod["live_covered"], 2)  # SelectStmt + CreatePackageStmt
        self.assertEqual(prod["live_denominator"], 3)  # InsertStmt missing
        self.assertIn("InsertStmt", prod["live_missing"])


class InventoryOverlayTests(unittest.TestCase):
    def test_inventory_requires_target_ids_and_checked_results(self):
        inventory = {
            "format": cov.INVENTORY_FORMAT,
            "dialect": "ivorysql_oracle",
            "server_version": "19.0",
            "compatible_mode": "oracle",
            "has_sys_package_table": True,
            "sys_packages_loaded": True,
            "targets": [
                {"id": "fn:pg_catalog.length(text)", "kind": "function",
                 "schema": "pg_catalog", "package": "", "name": "length",
                 "signature": "length(text)", "restype": "int4",
                 "risk": "pure", "targetable": True,
                 "filter_reason": "", "params": []},
                {"id": "pkgfn:sys.pkg.f()", "kind": "package_function",
                 "schema": "sys", "package": "pkg", "name": "f",
                 "signature": "f()", "restype": "int4",
                 "risk": "pure", "targetable": True,
                 "filter_reason": "", "params": []},
                {"id": "pkgproc:sys.pkg.p()", "kind": "package_procedure",
                 "schema": "sys", "package": "pkg", "name": "p",
                 "signature": "p()", "restype": "",
                 "risk": "session_state", "targetable": True,
                 "filter_reason": "", "params": []},
                {"id": "fn:pg_catalog.blocked()", "kind": "function",
                 "schema": "pg_catalog", "package": "", "name": "blocked",
                 "signature": "blocked()", "restype": "void",
                 "risk": "needs_review", "targetable": False,
                 "filter_reason": "generator_filter", "params": []},
            ],
        }
        records = [
            # Verified by target id, not by token matching in SQL text.
            {"status": "ok", "executed": True, "result_checked": True,
             "check_kind": "determinism",
             "target_ids": ["fn:pg_catalog.length(text)"],
             "sql": "select length('abc') from dual"},
            # Executed but no value assertion: counts as executed only.
            {"status": "ok", "executed": True, "result_checked": False,
             "check_kind": "execution_only",
             "target_ids": ["pkgfn:sys.pkg.f()"],
             "sql": "call sys.pkg.f()"},
            # A stale success flag on a nonexecuted row is not evidence.
            {"status": "ok", "executed": False, "result_checked": True,
             "check_kind": "determinism", "target_ids": ["pkgproc:sys.pkg.p()"],
             "sql": "select sys.pkg.p() from dual"},
            # A token-only mention must not count as execution.
            {"status": "ok", "executed": True, "result_checked": True,
             "check_kind": "determinism",
             "target_ids": [],
             "sql": "select sys.pkg.p() from dual"},
        ]
        ic = cov.inventory_coverage(inventory, records)
        self.assertEqual(ic["format"], cov.INVENTORY_REPORT_FORMAT)
        self.assertEqual(ic["catalog_surface"]["total_targets"], 4)
        self.assertEqual(ic["catalog_surface"]["targetable"], 3)
        self.assertEqual(
            ic["non_targetable_reasons"],
            {"generator_filter": 1})
        fn = ic["explicit_function_matrix"]
        self.assertEqual(fn["covered"], 1)
        self.assertEqual(fn["checked_covered"], 1)
        self.assertIsNone(fn["independent_verified_covered"])
        self.assertEqual(fn["denominator"], 1)
        self.assertEqual(fn["rate"], 1.0)
        self.assertEqual(ic["package_functions"]["covered"], 0)
        self.assertEqual(ic["package_functions"]["executed_covered"], 1)
        self.assertEqual(ic["package_functions"]["executed_unverified"],
                         ["pkgfn:sys.pkg.f()"])
        self.assertEqual(ic["package_procedures"]["executed_covered"], 0)
        self.assertEqual(ic["packages"]["denominator"], 1)
        self.assertFalse(ic["packages"]["by_package"]["pkg"]["fully_verified"])


class CliTests(unittest.TestCase):
    def test_cli_with_fixtures(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = root / "manifest.json"
            snapshot = root / "catalog.json"
            queries = root / "queries.jsonl"
            report_path = root / "report.json"
            manifest.write_text(json.dumps(manifest_fixture()), encoding="utf-8")
            snapshot.write_text(json.dumps(pg_snapshot_fixture()), encoding="utf-8")
            queries.write_text("\n".join(json.dumps(r) for r in [
                record("select_query", "select length('x')::text from t;"),
            ]) + "\n", encoding="utf-8")
            proc = subprocess.run(
                [sys.executable, str(Path(cov.__file__)),
                 "--dialect", "pg", "--queries", str(root),
                 "--manifest", str(manifest),
                 "--catalog-snapshot", str(snapshot),
                 "--report", str(report_path)],
                capture_output=True, text=True)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn("Dialect: pg", proc.stdout)
            self.assertIn("Grammar:", proc.stdout)
            data = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(data["format"], cov.REPORT_FORMAT)
            self.assertFalse(data["inputs"]["manifest_runtime_measured"])
            self.assertEqual(data["summary"]["functions"]["covered"], 1)
            self.assertEqual(data["summary"]["types"]["covered"], 1)

    def test_snapshot_dialect_mismatch_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manifest = root / "manifest.json"
            snapshot = root / "catalog.json"
            queries = root / "queries.jsonl"
            manifest.write_text(json.dumps(manifest_fixture()), encoding="utf-8")
            snapshot.write_text(json.dumps(pg_snapshot_fixture()), encoding="utf-8")
            queries.write_text("", encoding="utf-8")
            proc = subprocess.run(
                [sys.executable, str(Path(cov.__file__)),
                 "--dialect", "ivorysql_oracle", "--queries", str(queries),
                 "--manifest", str(manifest),
                 "--catalog-snapshot", str(snapshot)],
                capture_output=True, text=True)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("does not match", proc.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)