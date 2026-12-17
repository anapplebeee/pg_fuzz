"""Exercise the delivered CLI and count the emitted finite AST variants."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest

BINARY = Path(sys.argv.pop(1)).resolve()
ENV = dict(os.environ, PGHOST="/sqlsmith-no-db", PGPORT="1", PGCONNECT_TIMEOUT="1")
PROFILES = ("postgres", "ivory-oracle")
EXPECTED = {
    "select": {
        "inner_join": 3, "left_join": 3, "null_default": 3, "searched_case": 6,
        "distinct_bucket": 4, "grouped_having": 3, "ordered_page": 6,
        "cte_group": 3, "membership": 6,
    },
    "procedure": {
        "assign_return": 4, "if_else": 4, "if_elsif_else": 4,
        "searched_case": 4, "nested_block": 4, "early_return": 4,
    },
}
SAMPLES = range(512)


def invoke(*args):
    return subprocess.run([BINARY, "--offline-select", *args], env=ENV, timeout=5,
                          capture_output=True, text=True, check=False)


def collect(d, k, selector):
    result = invoke(f"--profile={d}", f"--kind={k}", selector)
    if result.returncode or result.stderr:
        raise AssertionError(f"CLI exits {result.returncode}, stderr={result.stderr!r}")
    return json.loads(result.stdout)


class DialectCli(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.full = {(d, k): collect(d, k, "--all") for d in PROFILES for k in EXPECTED}

    def test_full_generated_reports(self):
        for (dialect, kind), data in self.full.items():
            with self.subTest(dialect=dialect, kind=kind):
                expected = EXPECTED[kind]
                self.assertIsNone(data["seed"])
                self.assertEqual((data["format"], data["profile"], data["kind"]),
                                 ("sqlsmith-offline-dialects-v2", dialect, kind))
                post = data["post_test"]
                self.assertEqual(post["variants_generated"], sum(expected.values()))
                self.assertEqual(post["variants_matched"], post["variants_generated"])
                self.assertEqual(post["variants_declared"], post["variants_generated"])
                self.assertEqual(post["families_generated"], len(expected))
                self.assertEqual(post["families_declared"], len(expected))
                self.assertEqual(post["status"], "PASS")
                self.assertFalse(post["database_connected"])
                self.assertFalse(post["database_executed"])
                self.assertEqual(post["parser_validation"], "NOT_RUN")
                self.assertIsNone(post["syntax_production_coverage"])
                actual = {(c["family"], c["variant"]) for c in data["cases"]}
                self.assertEqual(actual, {(f, i) for f, n in expected.items() for i in range(n)})
                self.assertEqual(len(actual), len(data["cases"]))
                self.assertEqual(post["distinct_shapes"], 11 if kind == "select" else 6)
                self.assertEqual(post["distinct_shapes"], len({c["shape"] for c in data["cases"]}))
                key = "sql" if kind == "select" else "body"
                self.assertEqual(len({c[key] for c in data["cases"]}), len(actual))

    def test_sql_structures_and_dialect_preference(self):
        for d in PROFILES:
            queries = self.full[d, "select"]["cases"]
            pg = d == "postgres"
            for c in queries:
                sql = c["sql"]
                self.assertLess(len(sql), 450)
                self.assertTrue(sql.startswith(("SELECT ", "WITH sample_groups AS (SELECT ")))
                self.assertEqual(sql.count(";"), 1)
                self.assertNotRegex(sql, r"\b(CREATE|ALTER|DROP|UPDATE|INSERT|DELETE|GRANT|CALL|DO|EXECUTE|COPY)\b")
                self.assertEqual(c["model_rows"], c["expected_rows"])
                family = c["family"]
                if family == "null_default":
                    self.assertIn("COALESCE(" if pg else "NVL(", sql)
                    self.assertNotIn("NVL(" if pg else "COALESCE(", sql)
                if family == "ordered_page":
                    self.assertIn(" LIMIT " if pg else " ROWS FETCH NEXT ", sql)
                    self.assertNotIn("FETCH" if pg else "LIMIT", sql)
                    self.assertEqual(c["model_rows"][0][0], c["variant"] // 2 + 1)
                if family.endswith("_join"):
                    self.assertIn("b.bucket = i.bucket", sql)
                    self.assertIn("LEFT JOIN" if family == "left_join" else "INNER JOIN", sql)
                if family == "grouped_having":
                    self.assertIn("HAVING (COUNT(*) >=", sql)
                if family == "membership":
                    self.assertIn("i.bucket IN (" if c["variant"] < 3 else "i.bucket NOT IN (", sql)
                    self.assertNotIn([1], c["model_rows"], "NULL must not pass either predicate")
            by_index = {(c["family"], c["variant"]): c["model_rows"] for c in queries}
            self.assertEqual(by_index["left_join", 2], [[1,None],[2,None],[3,None],[4,None],[5,7]])
            self.assertEqual(by_index["membership", 5], [[2],[3],[4]])
            self.assertEqual(by_index["grouped_having", 2], [])
            self.assertEqual(by_index["cte_group", 0], [[10,2],[20,1],[None,1]])

    def test_procedure_body_is_not_a_statement_installer(self):
        common = self.full["postgres", "procedure"]["cases"]
        self.assertEqual(common, self.full["ivory-oracle", "procedure"]["cases"])
        by_index = {(c["family"], c["variant"]): c for c in common}
        values = [by_index["early_return", n]["model_local"] for n in range(4)]
        self.assertEqual(values, [5, 6, 3, 4])
        for c in common:
            body = c["body"]
            self.assertNotIn("sql", c)
            self.assertEqual(c["model_local"], c["expected_local"])
            self.assertTrue(body.startswith(f'DECLARE\n  v_count INTEGER := {c["variant"]};\nBEGIN\n'))
            self.assertTrue(body.endswith("RETURN;\nEND;"))
            self.assertNotRegex(body, r"\b(SELECT|CREATE|ALTER|DROP|UPDATE|INSERT|DELETE|CALL|DO|EXECUTE|COPY|LOOP|COMMIT)\b")
            self.assertNotRegex(body, r"\bRETURN\s+\w")
        self.assertIn("ELSIF v_count", by_index["if_elsif_else", 2]["body"])
        self.assertIn("END CASE;", by_index["searched_case", 2]["body"])
        self.assertEqual(by_index["nested_block", 2]["body"].count("BEGIN"), 2)

    def test_every_variant_reachable_by_seed_in_each_profile(self):
        for (d, k), full in self.full.items():
            all_cases = {(c["family"], c["variant"]): c for c in full["cases"]}
            seen = set()
            for n in SAMPLES:
                one = collect(d, k, f"--seed={n}")
                self.assertEqual(one["seed"], n)
                self.assertEqual(one["post_test"]["variants_generated"], 1)
                c, = one["cases"]
                key = (c["family"], c["variant"])
                self.assertEqual(all_cases[key], c)
                seen.add(key)
            self.assertEqual(seen, set(all_cases))

    def test_seed_is_byte_reproducible(self):
        a = invoke("--profile=ivory-oracle", "--kind=select", "--seed=4294967295")
        b = invoke("--seed=4294967295", "--kind=select", "--profile=ivory-oracle")
        self.assertEqual(a.returncode, 0)
        self.assertEqual((a.returncode, a.stdout, a.stderr), (b.returncode, b.stdout, b.stderr))
        self.assertEqual(json.loads(a.stdout)["seed"], 4294967295)

    def test_wrong_arguments_reject_without_output(self):
        invalid = [
            ("--kind=procedure", "--all"),
            ("--profile=ivory", "--all"),
            ("--profile=postgres", "--profile=ivory-oracle", "--all"),
            ("--profile=postgres", "--kind=body", "--all"),
            ("--profile=postgres", "--kind=select", "--kind=procedure", "--all"),
            ("--profile=postgres", "--kind=procedure", "--help"),
            ("--profile=postgres", "--all", "--seed=0"),
            ("--profile=postgres", "--seed=4294967296"),
        ]
        invalid.extend(("--profile=ivory-oracle", "--kind=procedure", "--all", arg)
                       for arg in ("--target=sentinel", "--sqlite=sentinel", "--log-to=sentinel",
                                   "--execute", "--catalog=sentinel", "--grammar=sentinel",
                                   "--pl-grammar=sentinel", "--sql=sentinel", "--depth=15"))
        for args in invalid:
            with self.subTest(args=args):
                rejected = invoke(*args)
                self.assertEqual(rejected.returncode, 2)
                self.assertFalse(rejected.stdout)
                self.assertNotIn("sentinel", rejected.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
