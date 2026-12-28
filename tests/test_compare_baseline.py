#!/usr/bin/env python3
"""Exercise the real C++ report producer and strict baseline CLI without a DB."""
import json
from pathlib import Path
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

    def test_unwritable_evidence_path_is_failure(self):
        p = self.root / "not-a-directory"
        p.write_text("fixture")
        proc = subprocess.run([str(FIXTURE), str(p), "baseline"],
                              capture_output=True, text=True)
        self.assertNotEqual(proc.returncode, 0)


if __name__ == "__main__":
    unittest.main()
