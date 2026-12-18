"""Offline tests for the generated suite and strict result checker; no database required."""
import json
from pathlib import Path
import subprocess
import sys
import unittest

import verify_generated_nulls as v

EXE = Path(sys.argv.pop(1)).resolve()


def generated(profile, *args, suite="null-branches"):
    return subprocess.run([EXE, "--offline-select", "--pipeline", "--"+suite, "--profile="+profile, *args],
                          capture_output=True, timeout=10, check=False)


KEY = ("baseline", "nullif_filter", 0)
RAW = "backend> NG:VERSION:PostgreSQL 16.4 fixture\nbackend> NG:BEGIN:0\nbackend> 40\t0\nbackend> NG:END:0\nbackend> NG:DONE\n"


class Nulls(unittest.TestCase):
    def test_complete(self):
        for p in ("postgres", "ivory-oracle"):
            gen = generated(p, "--all")
            self.assertEqual(gen.returncode, 0)
            report = json.loads(gen.stdout)
            keys = v.validate_generated(report, p, None)
            self.assertEqual(len(keys), 48)
            self.assertEqual(report["post_test"]["distinct_shapes"], 4)
            for k, c in zip(keys, report["doing_test"]["cases"]):
                self.assertEqual(c["expected_rows"], v.oracle(k))
            report["doing_test"]["cases"][0]["sql"] = "SELECT 1;"
            with self.assertRaisesRegex(ValueError, "unrecognized SQL"):
                v.validate_generated(report, p, None)

    def test_seeded(self):
        observed = set()
        for n in range(96):
            p = "ivory-oracle" if n % 2 else "postgres"
            a, b = generated(p, "--seed="+str(n)), generated(p, "--seed="+str(n))
            self.assertEqual(a.returncode, 0)
            self.assertEqual(a.stdout, b.stdout)
            key, = v.validate_generated(json.loads(a.stdout), p, n)
            observed.add(key[1:])
        self.assertEqual(len(observed), 12)

    def test_old_modes_are_not_repurposed(self):
        for arg in ("--breadth", "--kind=procedure", "--null-branches"):
            self.assertEqual(generated("postgres", "--all", arg).returncode, 2)

    def test_boolean_branch_truth_table(self):
        for p in ("postgres", "ivory-oracle"):
            gen = generated(p, "--all", suite="truth-branches")
            self.assertEqual(gen.returncode, 0, gen.stderr)
            raw = json.loads(gen.stdout)
            keys = v.validate_generated(raw, p, None, "truth-branches")
            self.assertEqual((len(keys), raw["post_test"]["distinct_shapes"]), (48, 4))
            cases = {k: c for k, c in zip(keys, raw["doing_test"]["cases"])}
            actual = cases["baseline", "truth_projection", 1]
            self.assertEqual(actual["expected_rows"], [[1, 1], [2, 0], [3, 0], [4, 0], [5, 1]])
            for k, c in cases.items():
                self.assertEqual(c["expected_rows"], v.oracle(k))
                self.assertIn("sys.lnnvl" if p == "ivory-oracle" else " IS NOT TRUE", c["sql"])
            report = json.loads(generated(p, "--seed=17", suite="truth-branches").stdout)
            self.assertEqual(len(v.validate_generated(report, p, 17, "truth-branches")), 1)
            actual["sql"] = actual["sql"].replace("FROM sample_items", "FROM pg_catalog.pg_proc")
            with self.assertRaisesRegex(ValueError, "unrecognized SQL"):
                v.validate_generated(raw, p, None, "truth-branches")

    def test_catalog_counts_identity_not_names(self):
        prefix = "NG:PROC\tsys\t"
        rows = [prefix + "lnnvl\tboolean\tboolean\tf\ti\tf\tivorysql_ora\t20000\t16",
                prefix + "abs\tnumeric\tnumeric\tf\ti\tf\tivorysql_ora\t20001\t1700",
                prefix + "abs\tnumeric\tnumeric\tf\ti\tf\tivorysql_ora\t20002\t1701",
                prefix + "example\tinteger\t\\N\tp\tv\tt\t-\t20003\t23"]
        c = v.catalog(rows)
        self.assertEqual((c["ordinary_function_names"], c["ordinary_function_signatures"]), (2, 3))
        self.assertEqual(c["by_kind"]["p"], 1)
        with self.assertRaisesRegex(ValueError, "exactly one"):
            v.catalog(rows[1:])
        with self.assertRaisesRegex(ValueError, "duplicate"):
            v.catalog(rows + [rows[1]])

    def test_bad_values_and_truncated_receipts(self):
        self.assertEqual(v.check(RAW, [KEY], "postgres")["assessment"], "PASS")
        for damaged in [RAW.replace("40\t0", r"40" + "\t" + r"\N"), RAW.replace("40\t0", "40\t0\n40\t0"),
                        RAW.replace("40\t0", "")]:
            bad = v.check(damaged, [KEY], "postgres")
            self.assertEqual((bad["assessment"], bad["cases_matched"]), ("MISMATCH", 0))
        for damaged in [RAW.replace("NG:DONE", ""), RAW.replace("NG:BEGIN:0", "NG:BEGIN:1"), RAW + "ERROR: synthetic"]:
            with self.assertRaises(ValueError):
                v.check(damaged, [KEY], "postgres")
        with self.assertRaises(ValueError):
            v.check(RAW, [KEY], "ivory-oracle")


if __name__ == "__main__":
    unittest.main()
