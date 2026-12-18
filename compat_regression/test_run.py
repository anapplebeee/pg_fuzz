"""Structured synthetic receipts exercise the checker, not any database."""
from dataclasses import replace
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

if __package__:
    from . import run as fixed, verify_local
else:
    import run as fixed
    import verify_local


def metadata(profile):
    ivory = profile != "postgres"
    mode = {"postgres": None, "ivory-pg": "pg", "ivory-oracle": "oracle"}[profile]
    return {
        "engine": ("PostgreSQL 19.0 (IvorySQL 6.0) test fixture" if ivory
                   else "PostgreSQL 16.4 test fixture"),
        "database_mode": mode, "ivorysql_compatible_mode": mode,
        "empty_strings": {"postgres": None, "ivory-pg": "off", "ivory-oracle": "on"}[profile],
        "search_path": "sys, pg_catalog, pg_temp" if mode == "oracle" else "pg_catalog, pg_temp",
        "encoding": "UTF8", "tz": "UTC",
    }


def receipts(plan, omit=(), changed=None):
    result = {"__meta__": metadata(plan.profile), "__fixture__": plan.invariant}
    for c in plan.cases:
        result["__begin_" + c.case_id] = True
        result[c.case_id] = c.expected
    result.update({"__final__": plan.invariant, "__complete__": True})
    result.update(changed or {})
    return "\n".join(
        f"{fixed.MARKER}:{plan.fingerprint}:{tag}:{json.dumps(value)}"
        for tag, value in result.items() if tag not in omit
    )


class FixedTests(unittest.TestCase):
    def setUp(self):
        self.plan = fixed.make_plan(17)
        self.oracle = fixed.make_plan(17, "ivory-oracle")

    def test_seed_reproducible(self):
        duplicate = fixed.make_plan(17)
        self.assertEqual(duplicate, self.plan)
        self.assertEqual(fixed.emit_sql(duplicate), fixed.emit_sql(self.plan))
        self.assertEqual(len({fixed.make_plan(s).fingerprint for s in range(12)}), 12)

    def test_seed_varies_order_and_only_allowlisted_data(self):
        for profile in fixed.PROFILES:
            plans = [fixed.make_plan(s, profile) for s in (0, 4, 17)]
            self.assertGreater(len({tuple(c.case_id for c in p.cases) for p in plans}), 1)
            self.assertEqual({next(c.expected[0][1] for c in p.cases if c.case_id == "correlated_exists")
                              for p in plans}, {1, 11, 101})
            self.assertEqual(len({frozenset(c.case_id for c in p.cases) for p in plans}), 1)

    def test_profile_inventory(self):
        pg, ivory_pg, oracle = [fixed.make_plan(17, p) for p in fixed.PROFILES]
        ids = [{c.case_id for c in p.cases} for p in (pg, ivory_pg, oracle)]
        self.assertEqual(ids[0], ids[1])
        self.assertEqual((len(ids[0]), len(ids[2]), len(ids[0] & ids[2])), (47, 61, 39))
        self.assertEqual(len(set.union(*ids)), 69)
        self.assertEqual(len({p.fingerprint for p in (pg, ivory_pg, oracle)}), 3)
        self.assertIn("ora_cursor_sum", ids[2] - ids[0])
        self.assertIn("pg_cursor_sum", ids[0] - ids[2])

    def test_profile_rejects_unsupported_seed_or_mode(self):
        for arg in (-1, 2**32, True, "17"):
            with self.subTest(arg=arg), self.assertRaises(ValueError):
                fixed.make_plan(arg)
        with self.assertRaises(ValueError):
            fixed.make_plan(0, "oracle")

    def test_only_fixed_transacted_sql(self):
        for profile in fixed.PROFILES:
            plan = fixed.make_plan(17, profile)
            sql = fixed.emit_sql(plan)
            self.assertTrue(sql.startswith("BEGIN;\n"))
            self.assertIn("\nROLLBACK;\n", sql)
            self.assertNotRegex(sql, re.compile(
                r"\b(CREATE USER|CREATE ROLE|GRANT|REVOKE|CREATE SERVER|CREATE FOREIGN|COPY|"
                r"DROP DATABASE|COMMIT|CREATE TABLE)\b", re.I))
            self.assertEqual(sql.count("\nSAVEPOINT pgcr_case;"), len(plan.cases))
            self.assertEqual(sql.count("\nROLLBACK TO SAVEPOINT pgcr_case;"), len(plan.cases))
            self.assertEqual(sql.count("\nRELEASE SAVEPOINT pgcr_case;"), len(plan.cases))
            self.assertEqual(sql.count(plan.fingerprint), 2 * len(plan.cases) + 4)
            self.assertIn("\nWITH changed AS (UPDATE pg_temp.cr_update", sql)
            self.assertEqual("LANGUAGE plisql" in sql, profile == "ivory-oracle")
            self.assertEqual("sys, pg_catalog, pg_temp" in sql, profile == "ivory-oracle")

    def test_fingerprint_covers_wrapper_not_just_case_order(self):
        with mock.patch.object(fixed, "CLEANUP", "(FALSE)"):
            self.assertNotEqual(fixed.make_plan(17).fingerprint, self.plan.fingerprint)

    def test_plan_is_not_execution_or_grammar_coverage(self):
        report = fixed.post_test(self.plan)
        self.assertEqual(report["assessment"], "NOT_RUN")
        self.assertEqual(report["doing_test"]["observed"], 0)
        self.assertIsNone(report["post_test"]["success_rate"])
        self.assertEqual(report["post_test"]["grammar_production_coverage"]["status"], "NOT_MEASURED")

    def test_clean_receipts_for_each_profile(self):
        for profile in fixed.PROFILES:
            plan = fixed.make_plan(0, profile)
            report = fixed.post_test(plan, receipts(plan))
            self.assertEqual(report["assessment"], "PASS")
            self.assertEqual(report["post_test"]["oracle_database_runtime"], "NOT_RUN")
            self.assertTrue(report["post_test"]["profile_verified"])
            self.assertEqual(sum(g["matched"] for g in report["post_test"]["feature_counts"].values()),
                             len(plan.cases))

    def test_known_difference_is_not_silently_accepted(self):
        report = fixed.post_test(self.oracle, receipts(self.oracle, changed={"ora_topn_rownum": [2, 1]}))
        self.assertEqual(report["assessment"], "MISMATCH")
        self.assertEqual(report["post_test"]["success_rate"], {"matched": 60, "observed": 61})
        wrong = next(c for c in report["doing_test"]["cases"] if c["status"] == "MISMATCH")
        self.assertEqual(wrong["expected"], [3, 2])
        self.assertTrue(wrong["tracking_issue"].endswith("/3789"))

    def test_invalid_or_crossed_profiles(self):
        original = metadata("ivory-oracle")
        for key, value in (("engine", "PostgreSQL 19.0 fixture"), ("database_mode", "pg"),
                           ("ivorysql_compatible_mode", "pg"), ("empty_strings", "off"),
                           ("search_path", "pg_catalog, sys, pg_temp"), ("tz", "Asia/Shanghai"),
                           ("encoding", "SQL_ASCII")):
            with self.subTest(key=key):
                text = receipts(self.oracle, changed={"__meta__": {**original, key: value}})
                report = fixed.post_test(self.oracle, text)
                self.assertEqual(report["assessment"], "RECEIPT_INVALID")
                self.assertFalse(report["post_test"]["profile_verified"])
                self.assertIsNone(report["post_test"]["success_rate"])
        for profile in fixed.PROFILES:
            plan = fixed.make_plan(17, profile)
            for other in set(fixed.PROFILES) - {profile}:
                text = receipts(plan, changed={"__meta__": metadata(other)})
                self.assertEqual(fixed.post_test(plan, text)["assessment"], "RECEIPT_INVALID")

    def test_partial_and_no_completion_fail_closed(self):
        missing = ("not_in_null", "__begin_not_in_null", "__complete__")
        report = fixed.post_test(self.plan, receipts(self.plan, omit=missing))
        self.assertEqual(report["assessment"], "INCOMPLETE")
        self.assertEqual(report["doing_test"]["not_run"], 1)
        self.assertEqual(report["post_test"]["success_rate"], {"matched": 46, "observed": 46})
        self.assertEqual(fixed.post_test(self.plan, "")["assessment"], "INCOMPLETE")
        for missing in ("__meta__", "__fixture__", "__final__", "__complete__", "not_in_null"):
            report = fixed.post_test(self.plan, receipts(self.plan, omit=(missing,)))
            self.assertEqual(report["assessment"], "INCOMPLETE")
            self.assertEqual(report["doing_test"]["no_result"], int(missing == "not_in_null"))

    def test_database_error_and_continuing_cases(self):
        first = self.plan.cases[0].case_id
        text = receipts(self.plan, omit=(first,)).splitlines()
        text.insert(3, "backend> ERROR: simulated diagnostic")
        report = fixed.post_test(self.plan, "\n".join(text))
        self.assertEqual(report["assessment"], "EXECUTION_ERROR")
        self.assertEqual(report["doing_test"]["errors"], 1)
        self.assertEqual(report["doing_test"]["matched"], 46)
        self.assertEqual(report["post_test"]["database_diagnostics"][0]["case"], first)
        self.assertEqual(report["post_test"]["fixture_cleanup"], "MATCH")

    def test_invalid_receipts_and_checkpoints(self):
        valid = receipts(self.plan)
        for modified in (
            receipts(fixed.make_plan(18)), receipts(self.oracle),
            valid + "\n" + valid.splitlines()[0],
            valid.replace(":not_in_null:[]", ":not_in_null:[NaN]"),
            valid.replace('"tz": "UTC"', '"tz": "UTC", "tz": "UTC"'),
            valid.replace("pgcr-v2:", "pgcr-v1:"),
            receipts(self.plan, changed={"__fixture__": []}),
            receipts(self.plan, changed={"__final__": [1]}),
            receipts(self.plan, changed={"__meta__": "not metadata"}),
            receipts(self.plan, changed={"__complete__": False}),
            receipts(self.plan, omit=("__begin_not_in_null",)),
            "\n".join(reversed(valid.splitlines())),
        ):
            with self.subTest(modified=modified[-100:]):
                self.assertEqual(fixed.post_test(self.plan, modified)["assessment"], "RECEIPT_INVALID")

    def test_bool_decimal_string_are_not_integers(self):
        for v in (True, 1.0, "1"):
            text = receipts(self.plan, changed={"correlated_exists": [[v, 101]]})
            self.assertEqual(fixed.post_test(self.plan, text)["assessment"], "MISMATCH")

    def test_single_user_wrapped_receipt(self):
        wrapped = "\n".join(f'\t 1: receipt = "{r}" (typeid = 25, len = -1)'
                            for r in receipts(self.plan).splitlines())
        report = fixed.post_test(self.plan, wrapped)
        self.assertEqual(report["assessment"], "PASS")
        self.assertEqual(report["post_test"]["execution_coverage"], {"observed": 47, "planned": 47})

    def test_diagnostic_words_in_result_data_are_not_backend_errors(self):
        original, *rest = self.plan.cases
        plan = replace(self.plan, cases=(replace(
            original, expected=["ERROR: an order-status label", "FATAL: a text value",
                                "PANIC: another text value"]), *rest))
        raw = receipts(plan)
        wrapped = "\n".join(
            f'\t 1: receipt = "{line}" (typeid = 25, len = -1)'
            for line in raw.splitlines()
        )
        for receipt in (raw, wrapped):
            with self.subTest(wrapped=(receipt == wrapped)):
                report = fixed.post_test(plan, receipt)
                self.assertEqual(report["assessment"], "PASS")
                self.assertEqual(report["post_test"]["database_diagnostics"], [])

    def test_cli_acceptance_and_failing_exit(self):
        def call(*args):
            return subprocess.run([sys.executable, "-B", fixed.__file__, *args],
                                  capture_output=True, text=True, check=False)
        plan = call("plan", "--seed", "17")
        self.assertEqual(plan.returncode, 0)
        self.assertEqual(json.loads(plan.stdout)["assessment"], "NOT_RUN")
        self.assertEqual(call("sql", "--seed", "17").stdout, fixed.emit_sql(self.plan))
        with tempfile.TemporaryDirectory() as d:
            path = Path(d, "receipt.out")
            args = ("post_test", "--seed", "17", "--receipt", str(path))
            path.write_text(receipts(self.plan), encoding="utf-8")
            self.assertEqual(call(*args).returncode, 0)
            self.assertEqual(call(*args, "--profile", "ivory-oracle").returncode, 2)
            path.write_text(receipts(self.oracle, changed={"ora_topn_rownum": [2, 1]}), encoding="utf-8")
            self.assertEqual(call(*args, "--profile", "ivory-oracle").returncode, 2)
            path.write_bytes(b"x" * (fixed.MAX_RECEIPT_BYTES + 1))
            self.assertEqual(call(*args).returncode, 2)
        self.assertEqual(call("sql", "--seed", "-1").returncode, 2)


class LocalTests(unittest.TestCase):
    """Mock both child processes. Real native checks use verify_local.py separately."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.bindir = Path(tmp.name)
        for name in ("initdb", "postgres"):
            (self.bindir / name).touch(mode=0o700)
        self.plan = fixed.make_plan(4, "ivory-oracle")
        self.output = receipts(self.plan).encode()

    @mock.patch.object(subprocess, "run")
    def test_local_entry_is_disposable_and_replayable(self, call):
        call.side_effect = [subprocess.CompletedProcess([], 0, b""),
                            subprocess.CompletedProcess([], 0, self.output)]
        dest = self.bindir / "evidence"
        report = verify_local.execute(self.plan, self.bindir, dest)
        self.assertEqual(report["assessment"], "PASS")
        self.assertEqual((dest / "receipt.out").read_bytes(), self.output)
        self.assertEqual(json.loads((dest / "report.json").read_bytes()), report)
        init, db = call.call_args_list
        self.assertIn("oracle", init.args[0])
        self.assertIn("--single", db.args[0])
        self.assertEqual(db.kwargs["input"], fixed.emit_sql(self.plan).encode())
        self.assertFalse(any(k.startswith("PG") for k in db.kwargs["env"]))
        self.assertFalse(Path(db.kwargs["cwd"]).exists())
        with self.assertRaises(FileExistsError):
            verify_local.execute(self.plan, self.bindir, dest)
        self.assertEqual(call.call_count, 2)

    @mock.patch.object(subprocess, "run")
    def test_native_exit_cannot_be_overridden_by_passing_receipts(self, call):
        call.side_effect = [subprocess.CompletedProcess([], 0, b""),
                            subprocess.CompletedProcess([], 3, self.output)]
        report = verify_local.execute(self.plan, self.bindir, None)
        self.assertEqual(report["native"]["backend_exit"], 3)
        self.assertEqual(report["assessment"], "EXECUTION_ERROR")
        self.assertEqual(report["doing_test"]["matched"], len(self.plan.cases))
        self.assertIsNone(report["post_test"]["success_rate"])

    @mock.patch.object(subprocess, "run")
    def test_initdb_failure_or_timeout_never_runs_backend(self, call):
        call.side_effect = [subprocess.CompletedProcess([], 4, b"failed"),
                            subprocess.TimeoutExpired("initdb", 90)]
        for _ in range(2):
            report = verify_local.execute(self.plan, self.bindir, None)
            self.assertIsNone(report["native"]["backend_exit"])
            self.assertEqual(report["assessment"], "EXECUTION_ERROR")
        self.assertEqual(call.call_count, 2)


if __name__ == "__main__":
    unittest.main()
