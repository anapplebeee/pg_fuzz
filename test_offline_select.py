"""Offline integration tests; no PostgreSQL service or credentials are needed."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
ENV = os.environ | {"PGHOST": "/sqlsmith-offline-does-not-exist",
                    "PGPORT": "1", "PGCONNECT_TIMEOUT": "1"}

EXPECTED = {
    ("project",None): [[1,0],[2,3],[3,7],[4,3],[5,None]],
    ("filter",0): [[1,0],[2,3],[3,7],[4,3]],
    ("filter",3): [[2,3],[3,7],[4,3]],
    ("filter",7): [[3,7]],
    ("null_inclusive_filter",0): [[1,0],[2,3],[3,7],[4,3],[5,None]],
    ("null_inclusive_filter",3): [[2,3],[3,7],[4,3],[5,None]],
    ("null_inclusive_filter",7): [[3,7],[5,None]],
    ("derived_count",0): [[4]],
    ("derived_count",3): [[3]],
    ("derived_count",7): [[1]],
    ("derived_group_count",0): [[10,2],[20,1],[None,1]],
    ("derived_group_count",3): [[10,2],[20,1]],
    ("derived_group_count",7): [[10,1]],
    ("correlated_exists",None): [[2],[3],[5]],
    ("correlated_not_exists",None): [[1],[4]],
    ("correlated_exists_filtered",0): [[2],[3],[5]],
    ("correlated_exists_filtered",3): [[2],[3],[5]],
    ("correlated_exists_filtered",7): [[5]],
}


def run(*args):
    return subprocess.run([BINARY, *args], text=True, capture_output=True, env=ENV,
                          check=False, timeout=5)


class OfflineSelectCli(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        runall = run("--offline-select", "--all")
        if runall.returncode:
            raise AssertionError(runall.stderr)
        cls.report = json.loads(runall.stdout)
        cls.cases = cls.report["doing_test"]["cases"]

    def test_real_cli_all_three_phases(self):
        self.assertEqual(self.report["format"], "sqlsmith-offline-select-v1")
        self.assertEqual(self.report["pre_test"],
                         {"item_rows":5, "bucket_rows":3, "database_connected":False})
        self.assertEqual(self.report["post_test"],
                         {"variants_planned":18, "variants_matched":18,
                          "shapes_matched":8, "shapes_declared":8,
                          "database_executed":False, "syntax_production_coverage":None,
                          "status":"PASS"})

    def test_independent_golden_values_and_exact_finite_space(self):
        actual = {(c["family"], c["threshold"]): c["model_rows"] for c in self.cases}
        self.assertEqual(len(self.cases), 18)
        self.assertEqual(actual, EXPECTED)
        self.assertTrue(all(c["model_match"] for c in self.cases))

    def test_structure_not_a_number_substitution(self):
        self.assertEqual(len({c["shape"] for c in self.cases}), 8)
        scrubbed = {re.sub(r"\b[0-9]+\b", "INT", c["sql"]) for c in self.cases}
        self.assertEqual(len(scrubbed), 8)
        for family in {c["family"] for c in self.cases}:
            with self.subTest(family=family):
                subset = [c for c in self.cases if c["family"] == family]
                self.assertEqual(len({c["shape"] for c in subset}), 1)
                self.assertEqual(len({c["sql"] for c in subset}), len(subset))

    def test_binding_reaches_rendered_sql(self):
        for c in self.cases:
            sql = c["sql"]
            if c["family"].startswith("correlated_"):
                self.assertIn("FROM sample_buckets AS b WHERE ", sql)
                self.assertIn("(b.bucket = i.bucket)", sql)
                self.assertNotIn("(b.bucket = b.bucket)", sql)
            if c["family"].startswith("derived_"):
                self.assertIn("(SELECT i.bucket FROM sample_items AS i WHERE ", sql)
                self.assertIn(") AS d", sql)
            if c["family"] == "derived_group_count":
                self.assertIn("GROUP BY d.bucket ORDER BY d.bucket NULLS LAST", sql)
            if c["threshold"] is not None:
                source = "b.weight" if c["family"] == "correlated_exists_filtered" else "i.score"
                self.assertIn(f"({source} >= {c['threshold']})", sql)

    def test_no_sql_outside_fixed_read_only_subset(self):
        for c in self.cases:
            sql = c["sql"]
            self.assertTrue(sql.startswith("SELECT "), sql)
            self.assertEqual(sql.count(";"), 1, sql)
            self.assertIn(len(re.findall(r"\bSELECT\b", sql)), (1,2), sql)
            self.assertNotRegex(sql, r"\b(GRANT|REVOKE|DROP|CREATE|ALTER|COPY|INSERT|UPDATE|DELETE|DO|CALL)\b")
            self.assertLess(len(sql), 300)

    def test_seed_replay_and_selects_different_trees(self):
        first = run("--offline-select", "--seed=0")
        self.assertEqual(first.returncode, 0)
        self.assertEqual(first.stdout, run("--seed=0", "--offline-select").stdout)
        shapes = set()
        for seed in range(64):
            made = run("--offline-select", f"--seed={seed}")
            self.assertEqual(made.returncode, 0, made.stderr)
            report = json.loads(made.stdout)
            self.assertEqual(report["seed"], seed)
            self.assertEqual(report["post_test"]["variants_planned"], 1)
            self.assertEqual(report["post_test"]["shapes_matched"], 1)
            shapes.add(report["doing_test"]["cases"][0]["shape"])
        self.assertEqual(len(shapes), 8)
        self.assertEqual(run("--offline-select", "--seed=4294967295").returncode, 0)

    def test_mixed_and_malformed_invocations_fail_closed(self):
        bad = (
            ("--offline-select=bad", "--target=private-data"),
            ("--target=private-data", "--offline-select", "--all"),
            ("--offline-select", "--all", "--log-to=private-data"),
            ("--offline-select", "--all", "--sqlite=private-data"),
            ("--offline-select", "--all", "--monetdb=private-data"),
            ("--offline-select", "--all", "--dry-run"),
            ("--offline-select", "--all", "--target=private-data"),
            ("--offline-select", "--all", "--schema=private-data"),
            ("--offline-select", "--all", "--catalog=private-data"),
            ("--offline-select", "--all", "--execute"),
            ("--offline-select", "--all", "--grammar=gram.y"),
            ("--offline-select", "--all", "--sql=SELECT 1"),
            ("--offline-select", "--all", "--seed=3"),
            ("--offline-select", "--all", "--all"),
            ("--offline-select", "--seed=1", "--seed=2"),
            ("--offline-select", "--help", "--seed=1"),
            ("--offline-select", "--seed"),
            ("--offline-select", "--seed=-1"),
            ("--offline-select", "--seed=+1"),
            ("--offline-select", "--seed=4294967296"),
            ("--offline-select",),
        )
        for args in bad:
            with self.subTest(args=args):
                rejected = run(*args)
                self.assertEqual(rejected.returncode, 2, rejected.stderr)
                self.assertEqual(rejected.stdout, "")
                self.assertNotIn("private-data", rejected.stderr)

    def test_original_help_and_version_still_available(self):
        help_out = run("--help")
        self.assertEqual(help_out.returncode, 0)
        self.assertIn("--target=connstr", help_out.stderr)
        self.assertIn("--offline-select", help_out.stderr)
        self.assertEqual(run("--version").returncode, 0)
        standalone_help = run("--offline-select", "--help")
        self.assertEqual(standalone_help.returncode, 0)
        self.assertIn("never contacts any database", standalone_help.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
