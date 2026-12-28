#!/usr/bin/env python3
"""Test matrix gating with a fake runner; no real database or network access."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

MATRIX = Path(__file__).resolve().parents[1] / "ci" / "run_live_matrix.sh"

FAKE = r"""#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
args = dict(x[2:].split("=",1) if "=" in x else (x[2:],"") for x in sys.argv[1:])
target = args["target"]
phase = "preflight" if "dry-run" in args else "live"
with open(os.environ["CALL_LOG"],"a") as log:
    log.write(phase+":"+target+"\n")
parts = target.split("_",1)
engine = parts[0]
variant = parts[1] if len(parts) > 1 else ""
if variant == "wrong":
    engine = "pg"
mapping = {
    "pg": ("postgres", "PostgreSQL 16.4", "", "pg16"),
    "ivpg": ("postgres", "PostgreSQL 19.0 (IvorySQL 6.0)", "pg", "pg19"),
    "ivora": ("ivory-oracle", "PostgreSQL 19.0 (IvorySQL 6.0)", "oracle", "ivorysql_oracle_6.0"),
    "og": ("opengauss", "PostgreSQL 9.2.4 (openGauss 5.0.7)", "A", "opengauss_5.0")}
dialect,banner,compat,generator = mapping[engine]
n = 0 if phase == "preflight" else int(args["max-queries"])
if phase == "live" and variant == "short": n -= 1
doc = dict(format="sqlsmith-run-report-v1", run_id="run-fixture", version="fake", seed=17, tool="SQLsmith", started_at="start", target="[redacted]",
    dialect=dialect, database=dict(name="test",server_version="1",server_banner=banner, compatible_mode=compat,
    generator_version=generator),
    counts=dict(generated=n,executed=n,ok=n,expected_errors=0,
        unexpected_errors=0,environmental_errors=0,timeouts=0,
        broken_connections=0,result_mismatches=0,result_checked=0,skipped=0,unique_errors=0),
    families={"case":dict(generated=n,ok=n,expected_errors=0,environmental_errors=0,
        unexpected_errors=0,timeouts=0,skipped=0,result_checked=0,result_mismatches=0)},
    pre_test=dict(enabled=phase=="live",ok=True,created=1,failures=[]),
    post_test=dict(cleanup_ok=True,schema_exists=False,residual_objects=0),
    verification=dict(total=1 if phase=="live" else 0,
                      passed=1 if phase=="live" else 0,failed=0,cases=[{"passed": True}] if phase=="live" else []),
    adaptive_runtime=dict(metadata_refresh_failures=0,fixture_reset_failures=0,
                          concurrent_errors=0),errors=[],evidence={})
if phase == "live":
    if variant == "missing": sys.exit(0)
    root = Path(args["evidence-dir"])/doc["run_id"]
    root.mkdir(parents=True,exist_ok=True)
    ev = {key:str(root/filename) for key,filename in
          (("queries","queries.jsonl"),("errors","errors.jsonl"),
           ("manifest","manifest.json"),("summary","summary.json"))}
    ev["run_dir"]=str(root)
    ev["errors_format"]="jsonl-v2"
    doc["evidence"]=ev
    Path(ev["queries"]).write_text("".join(json.dumps({"index":1 if variant=="duplicate" else i+1,
        "executed":True,"status":"ok","family":"case","result_checked":False,"repeatability_outcome":"not_checked"})+"\n" for i in range(n)))
    Path(ev["errors"]).write_text("")
    Path(ev["manifest"]).write_text(json.dumps(dict(format="sqlsmith-run-manifest-v1",
        run_id="run-other" if variant=="mixed" else doc["run_id"],version="fake",seed=17,
        started_at="start",tool="SQLsmith",database="test",server_version="1",compatible_mode=compat,
        target_sanitized="[redacted]",dialect=dialect,server_banner=banner,generator_version=generator)))
    Path(ev["summary"]).write_text(json.dumps(doc))
Path(args["report"]).write_text(json.dumps(doc))
"""


class MatrixTests(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.root = Path(t.name)
        self.runner = self.root / "fake-sqlsmith"
        self.runner.write_text(FAKE)
        self.runner.chmod(0o700)
        self.env = os.environ.copy()
        self.env.update(SQLSMITH_BIN=str(self.runner), SQLSMITH_QUERIES="2",
                        SQLSMITH_EVIDENCE_ROOT=str(self.root/"evidence"),
                        SQLSMITH_MAX_SECONDS="0", SQLSMITH_SEED="17",
                        PG_TARGET="pg", IVORY_PG_TARGET="ivpg",
                        IVORY_ORACLE_TARGET="ivora", OPENGAUSS_TARGET="og",
                        CALL_LOG=str(self.root/"calls"))

    def run_matrix(self, **change):
        env = dict(self.env, **change)
        return subprocess.run(["bash", str(MATRIX)], env=env,
                              text=True,capture_output=True,timeout=20)

    def calls(self):
        p = self.root / "calls"
        return p.read_text().splitlines() if p.exists() else []

    def test_missing_target_cannot_pass(self):
        r = self.run_matrix(OPENGAUSS_TARGET="")
        self.assertEqual(r.returncode, 2, r.stdout+r.stderr)
        self.assertEqual(self.calls(), [])

    def test_wrong_mode_stops_before_any_live_ddl(self):
        r = self.run_matrix(OPENGAUSS_TARGET="og_wrong")
        self.assertEqual(r.returncode, 2, r.stdout+r.stderr)
        self.assertFalse(any(x.startswith("live:") for x in self.calls()))

    def test_missing_and_incomplete_receipts_fail(self):
        for variant in ("og_short","og_missing"):
            r = self.run_matrix(OPENGAUSS_TARGET=variant)
            self.assertNotEqual(r.returncode, 0, r.stdout+r.stderr)

    def test_same_counts_do_not_certify_duplicate_queries_or_mixed_runs(self):
        for variant in ("duplicate", "mixed"):
            with self.subTest(variant=variant):
                r = self.run_matrix(OPENGAUSS_TARGET="og_" + variant)
                self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_all_four_pass_and_evidence_is_not_overwritten(self):
        for _ in range(2):
            r = self.run_matrix()
            self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
        dirs=list((self.root/"evidence").glob("matrix-*"))
        self.assertEqual(len(dirs), 2)
        for d in dirs:
            self.assertEqual(len(list(d.glob("*-report.json"))),4)
            self.assertEqual(len(list(d.glob("*-preflight.json"))),4)
        self.assertEqual(sum(x.startswith("live:") for x in self.calls()),8)


if __name__=="__main__":
    unittest.main()
