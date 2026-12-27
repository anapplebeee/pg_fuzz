#!/usr/bin/env python3
"""Unit tests for oracle_diff.py helpers (no database required)."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))
import oracle_diff as od


class FilterAndParsingTests(unittest.TestCase):
    def test_candidate_filter(self):
        self.assertTrue(od.is_candidate_sql("select 1 from dual"))
        self.assertTrue(od.is_candidate_sql("  with q as (select 1 from dual) "
                                            "select * from q;"))
        self.assertTrue(od.is_candidate_sql(
            "select 'a;b' from dual"))
        self.assertFalse(od.is_candidate_sql("create table t(a int)"))
        self.assertFalse(od.is_candidate_sql(
            "select sysdate from dual"))
        self.assertFalse(od.is_candidate_sql(
            "select * from pg_catalog.pg_class"))
        self.assertFalse(od.is_candidate_sql(
            "select 1 from dual; select 2 from dual"))
        self.assertFalse(od.is_candidate_sql(
            "select dbms_random.value() from dual"))
        self.assertFalse(od.is_candidate_sql(
            "select dbms_utility.format_call_stack() from dual"))
        for env_sql in (
                "select user from dual",
                "select uid from dual",
                "select sessiontimezone from dual",
                "select dbtimezone from dual",
                "select sys_context('userenv', 'current_schema') from dual"):
            self.assertFalse(od.is_candidate_sql(env_sql), env_sql)
        self.assertIn("nls_date_format", od.IVORY_PREAMBLE)

    def test_top_level_order_by(self):
        self.assertTrue(od.has_top_level_order_by("select * from q order by 1"))
        self.assertTrue(od.has_top_level_order_by(
            "with q as (select 1 x from dual) select * from q order by x"))
        self.assertFalse(od.has_top_level_order_by(
            "select dense_rank() over(order by x) from q"))
        self.assertFalse(od.has_top_level_order_by(
            "select listagg(x, ',') within group(order by x) from q"))
        self.assertFalse(od.has_top_level_order_by(
            "select 'order by' from dual"))
        self.assertTrue(od.has_top_level_order_by(
            "select * from (select x from q order by x) d order by 1"))

    def test_oracle_script_batch_and_parse(self):
        cases = [
            od.QueryCase(0, "builtin_edge", "select 1 from dual"),
            od.QueryCase(1, "builtin_edge", "select 1/0 from dual"),
            od.QueryCase(2, "builtin_edge", "select 2 from dual"),
        ]
        script = od.build_oracle_script(cases)
        self.assertIn("set define off", script)
        self.assertIn("set markup csv on", script)
        self.assertIn("prompt @@@SQLSMITH_Q_0@@@", script)
        self.assertIn("nls_territory", script)
        self.assertLess(script.index("nls_territory"),
                        script.index("nls_date_format"))
        sample = (
            "@@@SQLSMITH_Q_0@@@\n"
            "1~\"x~y\"~\"@NULL@\"\n"
            "@@@SQLSMITH_Q_1@@@\n"
            "select 1/0 from dual\n*\nERROR at line 1:\n"
            "ORA-01476: divisor is equal to zero\n"
            "@@@SQLSMITH_Q_2@@@\n"
            "2\n"
        )
        results = od._parse_oracle_batch(sample, 3)
        self.assertEqual(len(results), 3)
        self.assertTrue(results[0].ok)
        self.assertEqual(results[0].rows, [["1", "x~y", None]])
        self.assertFalse(results[1].ok)
        self.assertIn("ORA-01476", results[1].error)
        self.assertTrue(results[2].ok)
        self.assertEqual(results[2].rows, [["2"]])

    def test_csv_parser_multiline_and_empty(self):
        rows = od._parse_csv_rows('"line1\nline2"~" sp "\n')
        self.assertEqual(rows, [["line1\nline2", " sp "]])
        self.assertEqual(od._parse_csv_rows(""), [])

    def test_wrap_sql_preserves_literal(self):
        sql = "select '" + ("x " * 12) + "' from dual where 1 = 1 and 2 = 2"
        wrapped = od._wrap_sql_for_sqlplus(sql, width=10)
        self.assertIn("\n", wrapped)
        self.assertIn("'x x x", wrapped)
        # No newline was inserted inside the quoted literal.
        start = wrapped.index("'")
        end = wrapped.index("'", start + 1)
        self.assertNotIn("\n", wrapped[start:end])

    def test_nonselect_candidate_and_splitter(self):
        self.assertTrue(od.is_nonselect_candidate_sql(
            "create or replace package p as function f return number; end; "
            "select 1 from dual"))
        self.assertTrue(od.is_nonselect_candidate_sql(
            "declare v number; begin v := 1; end; select 1 from dual"))
        self.assertTrue(od.is_nonselect_candidate_sql(
            "create table t(a int)"))
        self.assertTrue(od.is_nonselect_candidate_sql(
            "select 1 from dual; select 2 from dual"))
        self.assertFalse(od.is_nonselect_candidate_sql(
            "select sysdate from dual"))
        self.assertFalse(od.is_nonselect_candidate_sql(
            "select 1 from dual"))
        self.assertTrue(od.is_candidate_sql("select 1 from dual"))

        sql = ("create or replace package p as function f return number; "
               "end; create or replace package body p as function f return "
               "number is begin return 1; end; end; select 1 from dual")
        parts = od.split_oracle_statements(sql)
        self.assertEqual(len(parts), 3)
        self.assertTrue(parts[0].startswith("create or replace package p"))
        self.assertIn("package body p", parts[1])
        self.assertEqual(parts[2], "select 1 from dual")
        self.assertTrue(od.is_plsql_start(parts[0]))
        self.assertTrue(od.is_plsql_start(parts[1]))
        self.assertFalse(od.is_plsql_start(parts[2]))

        anon = "declare v number; begin v := 1; end; select 1 from dual"
        parts2 = od.split_oracle_statements(anon)
        self.assertEqual(len(parts2), 2)
        self.assertTrue(parts2[0].startswith("declare"))
        self.assertEqual(parts2[1], "select 1 from dual")

    def test_oracle_script_complex_cleanup_and_slash(self):
        cases = [
            od.QueryCase(0, "oracle_pkg", 
                         "declare v number; begin v := 1; end; "
                         "select 1 from dual"),
            od.QueryCase(1, "builtin_edge", "select 1 from dual"),
        ]
        script = od.build_oracle_script(cases)
        self.assertIn("user_objects", script)
        self.assertIn("declare v number; begin v := 1; end;\n/", script)
        self.assertIn("@@@SQLSMITH_Q_0@@@", script)
        self.assertIn("@@@SQLSMITH_Q_1@@@", script)
        # The simple query does not get a slash terminator.
        simple_body = script.split("@@@SQLSMITH_Q_1@@@", 1)[1]
        self.assertIn("select 1 from dual;", simple_body)
        self.assertNotIn("select 1 from dual;\n/", simple_body)
        self.assertIn("pg_package", od.IVORY_CLEANUP_SQL)
        self.assertIn("sqlsmith_%", od.IVORY_CLEANUP_SQL)


class NormalizationTests(unittest.TestCase):
    def test_numeric_date_interval_raw(self):
        self.assertTrue(od.cell_equal("1.2300", "1.23"))
        self.assertTrue(od.cell_equal(".000001", "0.000001"))
        self.assertTrue(od.cell_equal("1.0000E+10", "10000000000"))
        self.assertTrue(od.cell_equal("-1.0E+003", "-1000"))
        self.assertTrue(od.cell_equal("2024-02-29 00:00:00", "2024-02-29"))
        self.assertTrue(od.cell_equal(
            "2024-02-29 12:34:56.123456 +00:00",
            "2024-02-29 12:34:56.123456+00"))
        self.assertTrue(od.cell_equal(
            "2024-02-29 12:34:56.000000 +00:00",
            "2024-02-29 20:34:56.000000 +08:00"))
        self.assertTrue(od.cell_equal("+000000001-02", "+000000001-02"))
        self.assertTrue(od.cell_equal("+000000001-02", "P1Y2M"))
        self.assertTrue(od.cell_equal("+000000001 02:03:04.000000000",
                                      "P1DT2H3M4S"))
        self.assertTrue(od.cell_equal("E4B8ADE69687", "\\xe4b8ade69687"))
        self.assertTrue(od.cell_equal("<a><b/></a>", "<a>\n  <b/>\n</a>"))
        self.assertFalse(od.cell_equal("<a><b>1</b></a>",
                                       "<a><b>2</b></a>"))
        self.assertFalse(od.cell_equal("abc", "ABC"))
        self.assertFalse(od.cell_equal(None, ""))
        self.assertTrue(od.cell_equal(None, None))

    def test_compare_match_mismatch_order(self):
        good_o = od.ExecResult(True, [["2", "b"], ["1", "a"]])
        good_i = od.ExecResult(True, [["1", "a"], ["2", "b"]])
        unordered = od.QueryCase(0, "builtin_edge", "select x from q")
        rec = od.compare_results(unordered, good_o, good_i)
        self.assertEqual(rec.status, "match")

        ordered = od.QueryCase(1, "builtin_edge",
                               "select x from q order by x")
        rec = od.compare_results(ordered, good_o, good_i)
        self.assertEqual(rec.status, "value_mismatch")

        bad = od.ExecResult(True, [["1", "a"], ["2", "c"]])
        rec = od.compare_results(unordered, good_o, bad)
        self.assertEqual(rec.status, "value_mismatch")
        self.assertIn("no matching IvorySQL row", rec.detail)

        shape = od.ExecResult(True, [["1"]])
        rec = od.compare_results(unordered, good_o, shape)
        self.assertEqual(rec.status, "shape_mismatch")

        oerr = od.ExecResult(False, [], "ORA-00904: invalid identifier")
        rec = od.compare_results(unordered, oerr, good_i)
        self.assertEqual(rec.status, "oracle_error")
        rec = od.compare_results(unordered, good_o, oerr)
        self.assertEqual(rec.status, "ivory_error")
        rec = od.compare_results(unordered, oerr, oerr)
        self.assertEqual(rec.status, "both_error")

    def test_summary_counts(self):
        c = od.QueryCase(0, "f1", "select 1 from dual")
        ok = od.ExecResult(True, [["1"]])
        bad = od.ExecResult(True, [["2"]])
        records = [
            od.compare_results(c, ok, ok),
            od.compare_results(c, ok, bad),
            od.compare_results(c, ok, od.ExecResult(False, [], "x")),
        ]
        summary = od.summarize(records)
        self.assertEqual(summary["counts"]["total"], 3)
        self.assertEqual(summary["counts"]["match"], 1)
        self.assertEqual(summary["counts"]["value_mismatch"], 1)
        self.assertEqual(summary["counts"]["ivory_error"], 1)
        self.assertEqual(summary["counts"]["mismatches"], 2)
        self.assertEqual(summary["families"]["f1"]["total"], 3)


class LoadingTests(unittest.TestCase):
    def test_load_cases_filters_and_builtin(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "queries.jsonl"
            records = [
                {"family": "oracle_func_conversion",
                 "sql": "select 1 from dual", "status": "ok"},
                {"family": "oracle_func_conversion",
                 "sql": "select 1 from dual", "status": "ok"},
                {"family": "oracle_func_conversion",
                 "sql": "create table t(a int)", "status": "ok"},
                {"family": "oracle_dual_select",
                 "sql": "select sysdate from dual", "status": "ok"},
                {"family": "other", "sql": "select 2 from dual",
                 "status": "ok"},
            ]
            p.write_text("\n".join(json.dumps(r) for r in records) + "\n",
                         encoding="utf-8")
            cases = od.load_cases(
                [tmp], od.DEFAULT_FAMILIES, 0, 1, include_builtin=True)
            generated = [c for c in cases if c.family != "builtin_edge"]
            self.assertEqual(len(generated), 1)
            self.assertEqual(generated[0].sql, "select 1 from dual")
            builtin = [c for c in cases if c.family == "builtin_edge"]
            self.assertEqual(len(builtin), len(od.BUILTIN_EDGE_CASES))
            self.assertEqual([c.index for c in cases],
                             list(range(len(cases))))

            cases2 = od.load_cases(
                [str(p)], od.DEFAULT_FAMILIES, 0, 1, include_builtin=False)
            self.assertEqual(len(cases2), 1)
            cases3 = od.load_cases(
                [str(p)], None, 0, 1, include_builtin=False,
                include_nonselect=True)
            self.assertEqual(len(cases3), 3)
            self.assertIn("create table t(a int)",
                          [c.sql for c in cases3])
            self.assertIn("select 2 from dual", [c.sql for c in cases3])
            # Volatile single-statement SELECTs remain excluded from diffing.
            self.assertNotIn("select sysdate from dual",
                             [c.sql for c in cases3])

    def test_resolve_latest_run_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            old = root / "run-20260101-000000-1"
            new = root / "run-20260102-000000-2"
            old.mkdir()
            new.mkdir()
            (old / "queries.jsonl").write_text("", encoding="utf-8")
            (new / "queries.jsonl").write_text("", encoding="utf-8")
            self.assertEqual(od.resolve_queries_file(str(root)),
                             new / "queries.jsonl")


if __name__ == "__main__":
    unittest.main(verbosity=2)