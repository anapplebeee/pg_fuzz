"""Real CLI tests for the native three phases. Never opens a database."""
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest

EXE = Path(sys.argv.pop(1)).resolve()
PROFILES = ("postgres", "ivory-oracle")
FIXTURES = ("baseline", "duplicate-null", "empty-buckets", "empty-items")
ENV = dict(os.environ, PGHOST="/sqlsmith-no-db", PGPORT="1", PGCONNECT_TIMEOUT="1")


def cli(*args):
    return subprocess.run([EXE, "--offline-select", *args], env=ENV, timeout=5,
                          capture_output=True, text=True, check=False)


def report(*args):
    tmp = cli(*args)
    if tmp.returncode or tmp.stderr:
        raise AssertionError((tmp.returncode, tmp.stderr))
    return json.loads(tmp.stdout)


def pipeline(d, k, selector, *extra):
    return report("--pipeline", f"--profile={d}", f"--kind={k}", selector, *extra)


class PipelineCli(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.full = {(d,k):pipeline(d,k,"--all") for d in PROFILES for k in ("select","procedure")}

    def test_phases_recount_observed_cases(self):
        for (d,k), data in self.full.items():
            with self.subTest(profile=d, kind=k):
                self.assertEqual(data["format"], "sqlsmith-offline-pipeline-v3")
                self.assertIsNone(data["seed"])
                self.assertEqual(data["phase_order"], ["pre_test","doing_test","post_test"])
                self.assertEqual([data[p]["status"] for p in data["phase_order"]], ["PASS"] * 3)
                cases = data["doing_test"]["cases"]
                count = len(cases)
                post = data["post_test"]
                observations = {(c["fixture"],c["family"],c["variant"]) for c in cases}
                variant_count = len({(c["family"],c["variant"]) for c in cases})
                self.assertEqual(len(observations), count)
                self.assertEqual(count, 148 if k == "select" else 24)
                self.assertEqual(variant_count, 37 if k == "select" else 24)
                self.assertEqual(post["variants_generated"], variant_count)
                self.assertEqual(post["families_generated"], len({c["family"] for c in cases}))
                self.assertEqual(post["distinct_shapes"], len({c["shape"] for c in cases}))
                self.assertEqual(post["trials_planned"], count)
                self.assertEqual(post["trials_matched"], sum(c["model_match"] for c in cases))
                self.assertEqual(post["trial_pass_rate"], {"matched":count,"observed":count})
                self.assertEqual(post["trials_mismatched"], 0)
                self.assertEqual(post["exit_code"], 0)
                self.assertIsNone(post["error"])
                self.assertEqual(post["parser_validation"], "NOT_RUN")
                self.assertEqual(post["database_validation"], "NOT_RUN")
                self.assertFalse(post["database_connected"])
                self.assertFalse(post["database_executed"])
                self.assertFalse(post["fixed_regression_counted"])
                self.assertIsNone(post["syntax_production_coverage"])

    def test_fixture_rows_and_edge_semantics(self):
        for d in PROFILES:
            data = self.full[d, "select"]
            pre, cases = data["pre_test"], data["doing_test"]["cases"]
            self.assertEqual([x["table"] for x in pre["catalog"]], ["sample_items","sample_buckets"])
            self.assertTrue(all(col["type"] == "int4" for table in pre["catalog"] for col in table["columns"]))
            fs = {f["id"]: f for f in pre["fixtures"]}
            self.assertEqual(tuple(fs), FIXTURES)
            self.assertEqual(fs["duplicate-null"]["sample_buckets"].count([10,3]), 2)
            self.assertEqual(fs["duplicate-null"]["duplicate_rows"], 1)
            self.assertEqual(fs["duplicate-null"]["null_values"], 3)
            self.assertEqual(fs["empty-buckets"]["sample_buckets"], [])
            self.assertEqual(fs["empty-items"]["sample_items"], [])
            self.assertTrue(all("sql" not in f for f in fs.values()))
            table = {(c["fixture"],c["family"],c["variant"]): c["model_rows"] for c in cases}
            self.assertEqual(table["duplicate-null","inner_join",0], [[2,3],[2,3],[3,3],[3,3],[4,7]])
            self.assertEqual(table["duplicate-null","membership",3], [])
            self.assertEqual(table["empty-buckets","membership",3], [[1],[2],[3],[4],[5]])
            self.assertEqual(table["empty-buckets","inner_join",0], [])
            self.assertEqual(table["empty-buckets","left_join",2], [[1,None],[2,None],[3,None],[4,None],[5,None]])
            self.assertTrue(all(not rows for key, rows in table.items() if key[0] == "empty-items"))

    def test_same_existing_generator_and_input_schedule(self):
        for d in PROFILES:
            for k in ("select","procedure"):
                old = report(f"--profile={d}", f"--kind={k}", "--all")
                actual = self.full[d,k]
                if k == "select":
                    subset = [c for c in actual["doing_test"]["cases"] if c["fixture"] == "baseline"]
                else:
                    subset = actual["doing_test"]["cases"]
                    self.assertIsNone(actual["pre_test"]["catalog"])
                    self.assertEqual(actual["pre_test"]["fixtures"], [{"id":"local-int","initial_locals":[0,1,2,3]}])
                self.assertEqual([{k:v for k,v in c.items() if k != "fixture"} for c in subset], old["cases"])
            fixed = pipeline(d,"select","--all","--fixture=empty-items")
            self.assertEqual(fixed["post_test"]["trials_planned"], 37)
            self.assertEqual(len(fixed["pre_test"]["fixtures"]), 1)

    def test_seed_replay_and_fixture_choice_does_not_change_ast(self):
        for d in PROFILES:
            observed = set()
            for seed in range(64):
                args = ("--pipeline",f"--profile={d}","--kind=select",f"--seed={seed}")
                x = cli(*args)
                y = cli(*reversed(args))
                self.assertEqual((x.returncode,x.stdout,x.stderr),(y.returncode,y.stdout,y.stderr))
                data = json.loads(x.stdout)
                self.assertEqual(data["seed"], seed)
                c, = data["doing_test"]["cases"]
                observed.add(c["fixture"])
                old = report(f"--profile={d}", f"--seed={seed}")["cases"][0]
                self.assertEqual((c["family"],c["variant"],c["shape"],c["sql"]),
                                 (old["family"],old["variant"],old["shape"],old["sql"]))
                if seed < 4:
                    fixed = pipeline(d,"select",f"--seed={seed}", "--fixture=empty-buckets")
                    chosen, = fixed["doing_test"]["cases"]
                    self.assertEqual((chosen["fixture"],chosen["sql"]), ("empty-buckets",c["sql"]))
            self.assertEqual(observed, set(FIXTURES))

    def test_invalid_pipeline_and_connectivity_inputs_reject(self):
        common = ("--pipeline","--profile=postgres","--all")
        bad = [
            ("--pipeline","--all"),
            ("--fixture=baseline","--profile=postgres","--all"),
            (*common,"--kind=procedure","--fixture=empty-items"),
            (*common,"--fixture=baseline","--fixture=empty-items"),
            (*common,"--pipeline"),
            (*common,"--fixture=private-path"),
            (*common,"--seed=1"),
        ]
        bad.extend((*common,arg) for arg in
                   ("--target=private-path","--port=5432","--schema=private-path","--sqlite=private-path",
                    "--log-to=private-path","--execute","--sql=private-path","--grammar=private-path",
                    "--dsn=private-path","--pre-test=private-path"))
        for args in bad:
            with self.subTest(args=args):
                failure = cli(*args)
                self.assertEqual(failure.returncode, 2)
                self.assertEqual(failure.stdout, "")
                self.assertNotIn("private-path", failure.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
