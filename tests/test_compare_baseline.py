#!/usr/bin/env python3
"""Exercise the real C++ report producer and strict baseline CLI without a DB."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

FIXTURE = Path(sys.argv.pop(1)).resolve()
COMPARE = Path(__file__).resolve().parents[1] / "ci" / "compare_baseline.py"


class BaselineEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def emit(self, variant):
        proc = subprocess.run([str(FIXTURE), str(self.root), variant],
                              check=True, capture_output=True, text=True)
        return Path(proc.stdout.strip())

    def compare(self, cur, base, code, contains=None):
        proc = subprocess.run([sys.executable, str(COMPARE), str(cur), str(base)],
                              capture_output=True, text=True)
        self.assertEqual(proc.returncode, code, proc.stdout + proc.stderr)
        if contains:
            self.assertIn(contains, proc.stdout + proc.stderr)

    def test_same_count_new_fingerprint_is_regression_and_mixed_classifications(self):
        base, cur = self.emit("baseline"), self.emit("regression")
        summary = json.loads(base.read_text())
        rows = [json.loads(line) for line in (base.parent / "errors.jsonl").read_text().splitlines()]
        self.assertEqual(rows, summary["errors"])
        self.assertEqual(rows[0]["classifications"], {"expected": 1, "unexpected": 1})
        self.assertEqual(summary["counts"]["unexpected_errors"], 1)
        self.compare(cur, base, 1, "new unexpected error fingerprints")
        self.compare(base, base, 0)

    def test_expected_errors_are_not_unexpected_regressions(self):
        self.compare(self.emit("expected"), self.emit("clean"), 0)

    def test_empty_jsonl_is_valid(self):
        p = self.emit("clean")
        self.assertEqual((p.parent / "errors.jsonl").read_text(), "")
        self.compare(p, p, 0)

    def test_corrupt_missing_or_inconsistent_sidecar_fails_closed(self):
        p, base = self.emit("baseline"), self.emit("baseline")
        sidecar = p.parent / "errors.jsonl"
        original = sidecar.read_text()
        sidecar.write_text("{broken\n")
        self.compare(p, base, 2, "INVALID EVIDENCE")
        sidecar.write_text("")
        self.compare(p, base, 2, "disagrees")
        sidecar.write_text(original)
        sidecar.unlink()
        self.compare(p, base, 2, "INVALID EVIDENCE")

    def test_missing_or_inconsistent_summary_groups_fail_closed(self):
        p, base = self.emit("baseline"), self.emit("baseline")
        doc = json.loads(p.read_text())
        del doc["errors"]
        p.write_text(json.dumps(doc))
        self.compare(p, base, 2, "errors array")
        doc["errors"] = []
        p.write_text(json.dumps(doc))
        self.compare(p, base, 2, "group count disagrees")

    def test_legacy_self_contained_summary_with_valid_groups(self):
        base = self.emit("clean")
        p = self.emit("expected")
        doc = json.loads(p.read_text())
        del doc["evidence"]["errors_format"]
        for group in doc["errors"]:
            del group["classifications"]
        p.write_text(json.dumps(doc))
        (p.parent / "errors.jsonl").write_text("{broken legacy format\n")
        self.compare(p, base, 0)

    def audit(self, directory, code, phrase):
        script = COMPARE.with_name("check_run_receipt.py")
        proc = subprocess.run([sys.executable, "-B", str(script), str(directory)],
                              capture_output=True, text=True)
        self.assertEqual(proc.returncode, code, proc.stdout + proc.stderr)
        self.assertIn(phrase, proc.stdout + proc.stderr)

    def test_portable_bundle_with_nonzero_mismatch_and_timeout(self):
        original = self.emit("outcomes").parent
        moved = self.root / "download"
        original.rename(moved)
        self.audit(moved, 0, "result_mismatches=1, unexpected_errors=2, timeouts=1")
        # Reuse the same path as a *different* bundle. A missing local sidecar
        # must not silently be filled from the original host's absolute path.
        shutil.copytree(moved, original)
        (moved / "errors.jsonl").unlink()
        self.audit(moved, 2, "errors.jsonl")

    def test_reject_inconsistent_verification_family_and_counts(self):
        p = self.emit("outcomes")
        pristine = p.read_text()
        for section, field in (("verification", "passed"), ("counts", "result_checked"),
                               ("counts", "result_mismatches"), ("family", "timeouts")):
            with self.subTest(section=section, field=field):
                doc = json.loads(pristine)
                obj = doc["families"]["fixture"] if section == "family" else doc[section]
                obj[field] += 1
                p.write_text(json.dumps(doc))
                self.audit(p.parent, 2, field)

    def test_row_gaps_duplicate_json_keys_and_boolean_index_fail(self):
        p = self.emit("clean").parent / "queries.jsonl"
        pristine = p.read_text()
        for row in [dict(json.loads(pristine), index=True), dict(json.loads(pristine), index=2)]:
            p.write_text(json.dumps(row) + "\n")
            self.audit(p.parent, 2, "index")
        p.write_text(pristine.replace('{"index":', '{"index":99,"index":', 1))
        self.audit(p.parent, 2, "line 1")

    def test_swapped_timeout_and_expected_classification_rejected(self):
        p = self.emit("outcomes")
        doc = json.loads(p.read_text())
        for group in doc["errors"]:
            if "timeout" in group["classifications"]:
                groups = group["classifications"]
                groups["expected"] = groups.pop("timeout")
                if group["classification"] == "timeout":
                    group["classification"] = "expected"
        p.write_text(json.dumps(doc))
        (p.parent / "errors.jsonl").write_text(
            "".join(json.dumps(g) + "\n" for g in doc["errors"]))
        self.audit(p.parent, 2, "classifications")

    def test_external_sidecar_is_not_followed(self):
        src = self.emit("clean").parent
        dst = self.root / "download"
        shutil.copytree(src, dst)
        p = dst / "queries.jsonl"
        p.unlink()
        try:
            p.symlink_to(src / p.name)
        except OSError as exc:
            self.skipTest("symlink creation unavailable: " + str(exc))
        self.audit(dst, 2, "queries.jsonl")

    def test_query_repeatability_is_not_an_independent_result_check(self):
        p = self.emit("clean")
        q = p.parent / "queries.jsonl"
        row = json.loads(q.read_text())
        row["repeatability_outcome"] = "matched"
        q.write_text(json.dumps(row) + "\n")
        doc = json.loads(p.read_text())
        doc["result_verification"] = dict(repeatability_attempted=1, repeatability_checked=1,
                                          repeatability_matched=1, repeatability_inconclusive=0,
                                          result_mismatches=0)
        p.write_text(json.dumps(doc))
        self.audit(p.parent, 0, "result_checked=0")
        doc["result_verification"]["repeatability_checked"] = 0
        p.write_text(json.dumps(doc))
        self.audit(p.parent, 2, "repeatability_checked")

    def test_unique_counts_split_and_reconcile(self):
        p = self.emit("unique_counts")
        pristine = json.loads(p.read_text())
        counts = pristine["counts"]
        self.assertEqual((counts["generated"], counts["executed"],
                          counts["unique_generated_sql"], counts["unique_executed_sql"],
                          counts["unique_sql"], counts["generation_failures"]),
                         (6, 2, 3, 2, 2, 1))
        self.audit(p.parent, 0, "generated=6")
        for key in ("unique_generated_sql", "unique_executed_sql", "unique_sql"):
            with self.subTest(key=key):
                doc = json.loads(json.dumps(pristine))
                doc["counts"][key] += 1
                p.write_text(json.dumps(doc))
                self.audit(p.parent, 2, key)
        doc = json.loads(json.dumps(pristine))
        del doc["counts"]["unique_generated_sql"]
        p.write_text(json.dumps(doc))
        self.audit(p.parent, 2, "incomplete unique SQL counts")
        # Old reports with neither field remain portable.
        del doc["counts"]["unique_executed_sql"]
        p.write_text(json.dumps(doc))
        self.audit(p.parent, 0, "generated=6")

    def test_unwritable_evidence_path_is_failure(self):
        p = self.root / "not-a-directory"
        p.write_text("fixture")
        proc = subprocess.run([str(FIXTURE), str(p), "baseline"],
                              capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)


if __name__ == "__main__":
    unittest.main()
