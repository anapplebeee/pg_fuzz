#!/usr/bin/env python3
"""CLI/contract checks for the online lifecycle, coverage metadata and reports.

Always runs (no database required):
  * help advertises the online lifecycle flags and no longer advertises the
    removed offline pipeline;
  * --grammar-coverage exposes feature/risk/safe_only/autocommit metadata and
    a feature_matrix with declared-scope wording;
  * mutually exclusive/invalid option combinations are rejected.

When SQLSMITH_TARGET is set, also exercises --dry-run evidence/report output,
run-directory uniqueness, safe-only metadata and the --require-test-db gate.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
TARGET = os.environ.get("SQLSMITH_TARGET")
ALLOW_DB = os.environ.get("SQLSMITH_TEST_DB_NAME", "postgres")


def run(*args, timeout=90):
    return subprocess.run([str(BINARY), *args], capture_output=True, text=True,
                          timeout=timeout, check=False)


class StaticChecks(unittest.TestCase):
    def test_help_flags_and_no_offline(self):
        proc = run("--help")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        help_text = proc.stdout + proc.stderr
        for flag in ("--no-connect", "--pre-test", "--pre-test-schema=NAME", "--branch-balance", "--evidence-dir", "--report", "--verify",
                     "--fail-on-unexpected", "--safe-only",
                     "--require-test-db", "--allow-database",
                     "--statement-timeout-ms", "--minimize", "--max-seconds",
                     "--generator=NAME", "--skip-ivory-unsupported",
                     "--include-ivory-unsupported", "--legacy-self-check",
                     "--skip-file=PATH", "--max-sql-bytes=N",
                     "--max-relations=N", "--max-from-items=N",
                     "--max-select-items=N", "--max-srf-rows=N",
                     "--max-family-shape=N", "--weight-cap=N",
                     "--family-weight=NAME=N",
                     "--result-check=MODE", "--metadata-refresh-every=N",
                     "--fixture-reset-every=N", "--target-rotate=0|1",
                     "--concurrent-sessions=N", "--concurrent-every=N",
                     "--parser=off|check|only"):
            self.assertIn(flag, help_text, flag)
        self.assertNotIn("--offline-select", help_text)

    def test_no_connect_guard_precedes_all_backend_dispatch(self):
        for args in (("--help",), ("--version",), ("--grammar-coverage",)):
            proc = run("--no-connect", *args)
            self.assertEqual(proc.returncode, 0, proc.stderr)
        # No connection strings from a real service; these intentionally
        # invalid tokens must be rejected before any backend gets them.
        for args in ((), ("--dry-run",), ("--parser=only",),
                     ("--target=invalid-schema-fixture", "--dry-run"),
                     ("--target=redis://invalid-schema-fixture/0",),
                     ("--sqlite=invalid-schema-fixture",),
                     ("--monetdb=invalid-schema-fixture",),
                     ("--log-to=invalid-schema-fixture",),
                     ("--grammar-coverage", "--target=invalid-schema-fixture"),
                     ("--not-an-option",), ("--no-connect=0", "--version")):
            with self.subTest(args=args):
                proc = run("--no-connect", *args)
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertIn("refuses database-backed generation", proc.stderr)

    def test_grammar_coverage_feature_metadata(self):
        proc = run("--grammar-coverage")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        data = json.loads(proc.stdout)
        families = data["families"]
        self.assertTrue(families)
        for fam in families:
            self.assertIn("feature", fam)
            self.assertIn("risk", fam)
            self.assertIn("safe_only", fam)
            self.assertIn("autocommit", fam)
            self.assertIn("privileged", fam)
            self.assertIn(fam["risk"], ("low", "medium", "high"))
        self.assertIn("feature_matrix", data)
        matrix = data["feature_matrix"]
        self.assertTrue(matrix)
        total = sum(v["families"] for v in matrix.values())
        self.assertEqual(total, len(families))
        for feature, entry in matrix.items():
            self.assertTrue(entry.get("names"), feature)
            self.assertEqual(entry["families"], len(entry["names"]))
        self.assertIn("risk_summary", data)
        self.assertEqual(sum(data["risk_summary"].values()), len(families))
        syntax_only = {f["name"] for f in families if f["syntax_only"]}
        self.assertEqual(syntax_only, {
            "create_assertion", "create_tablespace", "import_foreign_schema",
            "sec_label",
            "og_variable_multiset", "og_create_event", "og_alter_event",
            "og_drop_event", "og_show_event", "og_get_diag", "og_delimiter",
            "og_drop_assertion", "og_create_node", "og_alter_node",
            "og_drop_node", "og_create_node_group", "og_alter_node_group",
            "og_drop_node_group", "og_alter_coordinator", "og_barrier",
            "og_clean_conn", "og_exec_direct", "og_shutdown",
            "og_alter_global_config", "og_drop_global_config", "og_create_key",
            "og_create_model", "og_drop_model",
            "og_create_weak_password_dictionary",
            "og_drop_weak_password_dictionary", "og_snapshot",
            "og_timecapsule", "og_purge",
        })
        # Known high-risk/admin families must be excluded from safe-only.
        by_name = {f["name"]: f for f in families}
        for name in ("vacuum", "createdb", "dropdb", "alter_system",
                     "create_role", "create_extension", "copy", "repack"):
            self.assertFalse(by_name[name]["safe_only"], name)
            self.assertEqual(by_name[name]["risk"], "high", name)
        self.assertTrue(by_name["vacuum"]["autocommit"])
        self.assertTrue(by_name["cluster"]["autocommit"])
        self.assertTrue(by_name["select_query"]["safe_only"])
        self.assertEqual(by_name["select_query"]["risk"], "low")

    def test_invalid_combinations(self):
        self.assertEqual(run("--pre-test", "--dry-run").returncode, 1)
        self.assertEqual(run("--verify", "--dry-run").returncode, 1)
        self.assertEqual(run("--pre-test-schema=public").returncode, 1)
        self.assertEqual(run("--pre-test-schema=sqlsmith_pt_repro;drop").returncode, 1)
        self.assertEqual(run("--pre-test=0", "--pre-test-schema=sqlsmith_pt_repro").returncode, 1)
        self.assertEqual(run("--minimize=missing.sql").returncode, 1)
        self.assertEqual(run("--max-queries=-1").returncode, 1)
        self.assertEqual(run("--statement-timeout-ms=0").returncode, 1)
        self.assertEqual(run("--generator=bogus").returncode, 1)
        self.assertEqual(run("--skip-ivory-unsupported").returncode, 1)
        self.assertEqual(run("--parser=bogus").returncode, 1)
        self.assertEqual(run("--parser=only", "--pre-test").returncode, 1)
        self.assertEqual(run("--parser=only", "--verify").returncode, 1)
        self.assertEqual(run("--parser=only",
                             "--concurrent-sessions=1").returncode, 1)
        self.assertEqual(run("--generator=opengauss",
                             "--parser=only").returncode, 1)
        self.assertEqual(run("--generator=oracle",
                             "--parser=only").returncode, 1)
        for bad in (
            "--result-check=bogus",
            "--max-sql-bytes=-1",
            "--max-relations=0",
            "--max-from-items=0",
            "--max-select-items=0",
            "--max-srf-rows=0",
            "--max-family-shape=-1",
            "--weight-cap=0",
            "--family-weight=",
            "--family-weight=create_table",
            "--family-weight=create_table=0",
            "--family-weight=create_table=1001",
            "--family-weight=create_table=4,bogus",
            "--metadata-refresh-every=-1",
            "--fixture-reset-every=-1",
            "--concurrent-sessions=-1",
            "--concurrent-sessions=33",
            "--concurrent-every=0",
            "--target-rotate=maybe",
        ):
            self.assertEqual(run(bad).returncode, 1, bad)
        self.assertEqual(run("--generator=ivorysql_oracle",
                             "--skip-ivory-unsupported").returncode, 1)
        self.assertEqual(run("--skip-file=missing-skip-list.txt").returncode, 1)
        with tempfile.NamedTemporaryFile("w", suffix=".list", delete=False) as f:
            f.write("bogus_name foo\n")
            bad_path = f.name
        try:
            proc = run("--skip-file=" + bad_path)
            self.assertEqual(proc.returncode, 1, proc.stderr)
            self.assertIn("unknown category", proc.stderr)
            self.assertIn(":1", proc.stderr)
        finally:
            os.unlink(bad_path)


if TARGET:
    class LiveDryRunChecks(unittest.TestCase):
        def setUp(self):
            self.tmp = Path(tempfile.mkdtemp(prefix="sqlsmith_cli_"))

        def tearDown(self):
            shutil.rmtree(self.tmp, ignore_errors=True)

        def _dry_run(self, *extra):
            report = self.tmp / "report.json"
            evidence = self.tmp / "evidence"
            args = ["--target=" + TARGET, "--dry-run", "--seed=42",
                    "--max-queries=8", "--report=" + str(report),
                    "--evidence-dir=" + str(evidence), *extra]
            proc = subprocess.run([str(BINARY), *args], capture_output=True,
                                  text=True, timeout=180, check=False)
            return proc, report, evidence

        def test_dry_run_report_and_evidence(self):
            proc, report, evidence = self._dry_run()
            self.assertEqual(proc.returncode, 0, proc.stderr)
            data = json.loads(report.read_text())
            self.assertEqual(data["format"], "sqlsmith-run-report-v1")
            self.assertEqual(data["counts"]["generated"], 8)
            self.assertEqual(data["counts"]["skipped"], 8)
            self.assertEqual(data["counts"]["executed"], 0)
            self.assertEqual(data["seed"], 42)
            self.assertTrue(data["pre_test"]["enabled"] is False)
            self.assertEqual(data["post_test"]["cleanup_ok"], True)
            self.assertIn("NOT_MEASURED", data["coverage_scope"])
            run_dir = Path(data["evidence"]["run_dir"])
            self.assertTrue(run_dir.is_dir())
            for name in ("summary.json", "manifest.json", "queries.jsonl",
                         "errors.jsonl"):
                self.assertTrue((run_dir / name).exists(), name)
            lines = (run_dir / "queries.jsonl").read_text().strip().splitlines()
            self.assertEqual(len(lines), 8)
            for line in lines:
                rec = json.loads(line)
                self.assertFalse(rec["executed"])
                self.assertEqual(rec["status"], "skipped")
                self.assertIn("family", rec)
            self.assertEqual(json.loads((run_dir / "summary.json").read_text())
                             ["counts"]["generated"], 8)

        def test_runs_keep_distinct_evidence_dirs(self):
            proc1, report1, evidence = self._dry_run()
            self.assertEqual(proc1.returncode, 0, proc1.stderr)
            dir1 = json.loads(report1.read_text())["evidence"]["run_dir"]
            report2 = self.tmp / "report2.json"
            proc2 = subprocess.run(
                [str(BINARY), "--target=" + TARGET, "--dry-run", "--seed=43",
                 "--max-queries=3", "--report=" + str(report2),
                 "--evidence-dir=" + str(evidence)],
                capture_output=True, text=True, timeout=180, check=False)
            self.assertEqual(proc2.returncode, 0, proc2.stderr)
            dir2 = json.loads(report2.read_text())["evidence"]["run_dir"]
            self.assertNotEqual(dir1, dir2)
            self.assertTrue(Path(dir1).is_dir() and Path(dir2).is_dir())

        def test_safe_only_filters_admin_families(self):
            proc, report, _ = self._dry_run("--safe-only", "--max-queries=60")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            data = json.loads(report.read_text())
            self.assertTrue(data["options"]["safe_only"])
            cov = json.loads(run("--grammar-coverage").stdout)
            safe = {f["name"] for f in cov["families"] if f["safe_only"]}
            produced = set(data["families"].keys())
            self.assertTrue(produced)
            self.assertTrue(produced <= safe,
                            f"unsafe families generated: {produced - safe}")

        def test_require_test_db_gate(self):
            proc = run("--target=" + TARGET, "--dry-run", "--max-queries=1",
                       "--require-test-db", "--allow-database=__no_such_db__")
            self.assertEqual(proc.returncode, 2, proc.stderr)
            self.assertIn("refusing", proc.stderr)
            proc2 = run("--target=" + TARGET, "--dry-run", "--max-queries=1",
                        "--require-test-db", "--allow-database=" + ALLOW_DB)
            self.assertEqual(proc2.returncode, 0, proc2.stderr)
else:
    LiveDryRunChecks = None


def main():
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(StaticChecks)
    if LiveDryRunChecks is not None:
        suite.addTests(
            unittest.defaultTestLoader.loadTestsFromTestCase(LiveDryRunChecks))
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())