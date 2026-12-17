import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

import run as fixed


def receipts(plan, omit=(), changed=None):
    result = {
        "__meta__": {"engine": "fixture metadata, not a real server", "ivorysql_compatible_mode": None},
        "__fixture__": [3, 3, 6, 2, 2, 2],
        **{c.case_id: c.expected for c in plan.cases},
        "__complete__": True,
    }
    result.update(changed or {})
    return "\n".join(
        f"pgcr-v1:{plan.fingerprint}:{tag}:{json.dumps(value)}"
        for tag, value in result.items() if tag not in omit
    )


class FixedTests(unittest.TestCase):
    def setUp(self):
        self.plan = fixed.make_plan(17)

    def test_seed_reproducible(self):
        p = fixed.make_plan(17)
        self.assertEqual(p, self.plan)
        self.assertEqual(fixed.emit_sql(p), fixed.emit_sql(self.plan))
        self.assertEqual(len({fixed.make_plan(s).fingerprint for s in range(12)}), 12)

    def test_seed_varies_order_and_only_allowlisted_data(self):
        plans = [fixed.make_plan(s) for s in range(12)]
        self.assertGreater(len({tuple(c.case_id for c in p.cases) for p in plans}), 1)
        self.assertEqual({next(c.expected[0][1] for c in p.cases if c.case_id == "correlated_exists") for p in plans}, {1, 11, 101})
        self.assertEqual(len({frozenset(c.case_id for c in p.cases) for p in plans}), 1)

    def test_only_fixed_transacted_sql(self):
        sql = fixed.emit_sql(self.plan)
        self.assertTrue(sql.startswith("BEGIN;\n"))
        self.assertIn("\nROLLBACK;\n", sql)
        self.assertNotRegex(sql, re.compile(r"\b(CREATE USER|CREATE ROLE|GRANT|REVOKE|CREATE SERVER|CREATE FOREIGN|COPY|DROP DATABASE)\b", re.I))
        self.assertEqual(sql.count(self.plan.fingerprint), 13)
        self.assertIn(" AS receipt FROM changed;", sql)

    def test_plan_does_not_count_as_run_or_grammar_coverage(self):
        report = fixed.post_test(self.plan)
        self.assertEqual(report["assessment"], "NOT_RUN")
        self.assertEqual(report["doing_test"]["observed"], 0)
        self.assertIsNone(report["post_test"]["success_rate"])
        self.assertEqual(report["post_test"]["grammar_production_coverage"]["status"], "NOT_MEASURED")

    def test_match_and_execution_are_separate(self):
        report = fixed.post_test(self.plan, receipts(self.plan, changed={"trigger_audit": [[1,0]]}))
        self.assertEqual(report["assessment"], "MISMATCH")
        self.assertEqual(report["doing_test"]["observed"], 10)
        self.assertEqual(report["post_test"]["success_rate"], {"matched":9,"observed":10})

    def test_partial_and_no_completion_fail_closed(self):
        report = fixed.post_test(self.plan, receipts(self.plan, omit=("not_in_null", "__complete__")))
        self.assertEqual(report["assessment"], "INCOMPLETE")
        self.assertEqual(report["doing_test"]["not_run"], 1)
        self.assertEqual(report["post_test"]["success_rate"], {"matched":9,"observed":9})
        self.assertEqual(fixed.post_test(self.plan, "")["assessment"], "INCOMPLETE")

    def test_invalid_wrong_seed_duplicates_and_diagnostic(self):
        for modified in (
            receipts(fixed.make_plan(18)),
            receipts(self.plan) + "\n" + receipts(self.plan).splitlines()[0],
            receipts(self.plan) + "\nERROR: fake local test diagnostic",
            receipts(self.plan).replace(":not_in_null:[]", ":not_in_null:[NaN]"),
            receipts(self.plan, changed={"__fixture__": [3,3,6,2,1,2]}),
            receipts(self.plan, changed={"__meta__": "this is not metadata"}),
            receipts(self.plan, changed={"__complete__": False}),
            "\n".join(reversed(receipts(self.plan).splitlines())),
        ):
            with self.subTest(modified=modified[-100:]):
                self.assertEqual(fixed.post_test(self.plan, modified)["assessment"], "RECEIPT_INVALID")

    def test_bool_is_not_integer(self):
        c = next(c for c in self.plan.cases if c.case_id == "correlated_exists")
        self.assertEqual(fixed.post_test(self.plan, receipts(self.plan, changed={c.case_id:[[True,c.expected[0][1]]]}))["assessment"], "MISMATCH")

    def test_single_user_wrapped_receipt(self):
        wrapped = "\n".join(f'\t 1: receipt = "{item}" (typeid = 25, len = -1)' for item in receipts(self.plan).splitlines())
        report = fixed.post_test(self.plan, wrapped)
        self.assertEqual(report["assessment"], "PASS")
        self.assertEqual(report["post_test"]["execution_coverage"], {"observed":10,"planned":10})

    def test_seed_bounds(self):
        for arg in (-1, 2**32, True, "17"):
            with self.subTest(arg=arg):
                with self.assertRaises(ValueError):
                    fixed.make_plan(arg)

    def test_cli_acceptance_and_failing_exit(self):
        script = Path(fixed.__file__)
        def call(*args):
            return subprocess.run([sys.executable, str(script), *args], capture_output=True, text=True, check=False)
        plan_run = call("plan", "--seed", "17")
        self.assertEqual(plan_run.returncode, 0)
        self.assertEqual(json.loads(plan_run.stdout)["assessment"], "NOT_RUN")
        self.assertEqual(call("sql", "--seed", "17").stdout, fixed.emit_sql(self.plan))
        with tempfile.TemporaryDirectory() as d:
            filename = Path(d, "receipt.out")
            filename.write_text(receipts(self.plan), encoding="utf-8")
            self.assertEqual(call("post_test", "--seed", "17", "--receipt", str(filename)).returncode, 0)
            self.assertEqual(call("post_test", "--seed", "18", "--receipt", str(filename)).returncode, 2)
        self.assertEqual(call("sql", "--seed", "-1").returncode, 2)


if __name__ == "__main__":
    unittest.main()
