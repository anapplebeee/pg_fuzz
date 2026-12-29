#!/usr/bin/env python3
"""Real native AST/call-chain fixtures and source mapping evidence tests."""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import grammar_rhs_report as rhs
from grammar_rhs_manifest import inventory, GrammarError

MODES = {"pg": "pg-sql", "ivory-pg": "ivory-pg-sql",
         "ivory-oracle": "ivory-ora-sql", "og": "og-sql"}
LOCK = json.loads((ROOT / "data/grammar_rhs_lock.json").read_text())
MAPPINGS = json.loads((ROOT / "data/grammar_rhs_mappings.json").read_text())


def make_fixture(binary, output, mode, alternate=False):
    args = [binary, str(output), mode]
    if alternate:
        args.append("alternate")
    run = subprocess.run(args, text=True, capture_output=True,
                         timeout=45, check=False)
    if run.returncode:
        raise AssertionError(f"native fixture failed {mode}: {run.stderr[-3000:]}")
    report_path = Path(run.stdout.splitlines()[-1])
    summary = json.loads(report_path.read_text())
    queries_path = Path(summary["evidence"]["queries"])
    rows = [json.loads(x) for x in queries_path.read_text().splitlines()]
    return report_path, queries_path, summary, rows


def mapping_record(source_id):
    return next(x for x in MAPPINGS["sources"] if x["source_id"] == source_id)


def synthetic_inventory_for_unit_test(source_id):
    # Unit tests of evidence join without requiring network or upstream files.
    # This intentionally incomplete fixture is not an official denominator.
    mapping = mapping_record(source_id)
    alternatives = {x["id"]: x for rows in mapping["proofs"].values() for x in rows}
    return {"id": source_id, "commit": "fixture", "sha256": "fixture",
            "inventory_sha256": mapping["inventory_sha256"],
            "alternatives": [*alternatives.values(),
                             {"id": "unmapped-test-only", "rule": "not_mapped", "rhs": ["X"]}]}


class NativeRhsEvidenceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.runs = {mode: make_fixture(BINARY, Path(cls.temp.name), mode) for mode in MODES}

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_actual_native_generation_and_conservative_context(self):
        for mode, source_id in MODES.items():
            with self.subTest(mode=mode):
                _, _, summary, rows = self.runs[mode]
                self.assertTrue(rows)
                self.assertEqual(summary["version"], "native-ast-fixture-v2")
                self.assertEqual(summary["counts"]["executed"], 0)
                forms = {f for row in rows for f in rhs.validate_query(row)}
                self.assertEqual(forms, set(rhs.reviewed_shapes(source_id)))
                result = rhs.aggregate(synthetic_inventory_for_unit_test(source_id),
                                       mapping_record(source_id), summary, rows)
                self.assertEqual(result["generated_reference_alternatives"],
                                 result["mapped_alternatives"])
                self.assertEqual(result["mapped_alternatives"], 12 if mode == "og" else 13)
                self.assertEqual(result["live_context_status"], "NOT_MEASURED")
                self.assertEqual(result["actual_parser_reductions_status"], "NOT_MEASURED")
                self.assertEqual(result["independent_rhs_behavior_status"], "NOT_MEASURED")
                for row in result["alternatives"]:
                    if row["mapping_status"] == "MAPPED":
                        self.assertGreater(row["generated"], 0)
                        self.assertIsNone(row["live_attempted_context"])
                        self.assertIsNone(row["checked_context"])
                        self.assertIsNone(row["local_parser_ok_context"])
                    else:
                        self.assertIsNone(row["generated"])

    def test_truthful_cpu_fixture_receipts_and_seed_regression(self):
        for mode, source_id in MODES.items():
            with self.subTest(mode=mode):
                _, _, first, rows = self.runs[mode]
                _, _, repeat, same_rows = make_fixture(BINARY, Path(self.temp.name), mode)
                _, _, alternate, different_rows = make_fixture(
                    BINARY, Path(self.temp.name), mode, alternate=True)
                self.assertEqual(rows, same_rows)
                self.assertNotEqual([r["sql"] for r in rows], [r["sql"] for r in different_rows])
                for receipt, observed, seed in ((first, rows, 20261228),
                                                (repeat, same_rows, 20261228),
                                                (alternate, different_rows, 20261229)):
                    self.assertEqual(receipt["seed"], seed)
                    self.assertTrue(receipt["database"]["generator_version"])
                    self.assertEqual(receipt["options"]["subquery_depth"], 1)
                    self.assertTrue(receipt["options"]["branch_balance"])
                    self.assertEqual(receipt["database"]["compatible_mode"],
                                     "NOT_MEASURED" if mode == "og" else
                                     "oracle" if mode == "ivory-oracle" else "pg")
                    fixture = receipt["synthetic_fixture"]
                    self.assertEqual(fixture["mode"], mode)
                    self.assertEqual(fixture["catalog_origin"], "CPU_ONLY_SYNTHETIC")
                    self.assertEqual(fixture["catalog_version_num"], 160004)
                    self.assertEqual(fixture["catalog_profile"], "pg16-basic-synthetic-v2")
                    self.assertEqual(fixture["catalog_validation"], "SYNTHETIC_REFERENCE_ONLY")
                    self.assertEqual(fixture["count_signature"], {"argument": "int4",
                                                                   "result": "int8"})
                    self.assertLessEqual(fixture["attempts"], fixture["attempt_limit"])
                    c = receipt["counts"]
                    self.assertEqual(fixture["attempts"], c["generated"] + c["generation_failures"])
                    self.assertEqual(sum(fixture["construction_failure_reasons"].values()),
                                     c["generation_failures"])
                    self.assertEqual(c["executed"], 0)
                    self.assertEqual(c["unique_sql"], 0)
                    self.assertEqual(c["unique_executed_sql"], 0)
                    self.assertEqual(c["unique_generated_sql"], len({r["sql"] for r in observed}))
                    self.assertTrue(all(r["executed"] is False for r in observed))
                self.assertEqual(set(rhs.reviewed_shapes(source_id)),
                                 {f for r in different_rows for f in rhs.validate_query(r)})
        for args in (("no-such-mode",), ("pg", "unreviewed-seed")):
            run = subprocess.run([BINARY, self.temp.name, *args], capture_output=True,
                                 timeout=5)
            self.assertEqual(run.returncode, 2)

    def test_cpu_fixture_receipt_rejects_false_attempt_evidence(self):
        p, _, doc, _ = make_fixture(BINARY, Path(self.temp.name), "pg")
        audit = ROOT / "ci" / "check_run_receipt.py"

        def check(code, detail):
            proc = subprocess.run([sys.executable, "-B", str(audit), str(p.parent)],
                                  capture_output=True, text=True, timeout=10)
            self.assertEqual(proc.returncode, code, proc.stdout + proc.stderr)
            self.assertIn(detail, proc.stdout + proc.stderr)

        check(0, "EVIDENCE_CONSISTENT")
        doc["synthetic_fixture"]["attempts"] += 1
        p.write_text(json.dumps(doc))
        check(2, "attempt count disagrees")
        doc["synthetic_fixture"]["attempts"] -= 1
        doc["synthetic_fixture"]["accepted_root_forms"] += 1
        p.write_text(json.dumps(doc))
        check(2, "root form counts disagree")

    def test_cpu_fixture_receipt_rejects_narrowed_and_unverified_catalog(self):
        p, _, doc, _ = make_fixture(BINARY, Path(self.temp.name), "pg")
        audit = ROOT / "ci" / "check_run_receipt.py"

        def check(expected, data):
            p.write_text(json.dumps(data))
            proc = subprocess.run([sys.executable, "-B", str(audit), str(p.parent)],
                                  capture_output=True, text=True, timeout=10)
            self.assertEqual(proc.returncode, expected, proc.stdout + proc.stderr)
            if expected:
                self.assertRegex(proc.stdout + proc.stderr,
                                 r"synthetic (reference catalog contract|fixture provenance)")

        check(0, doc)
        for key, bad_value in (
                ("count_signature", {"argument": "int4", "result": "int4"}),
                ("catalog_validation", "SERVER_VERIFIED"),
                ("catalog_profile", "real-postgresql16"),
                ("catalog_version_num", 190000)):
            with self.subTest(key=key):
                bad = copy.deepcopy(doc)
                bad["synthetic_fixture"][key] = bad_value
                check(2, bad)
        bad = copy.deepcopy(doc)
        del bad["synthetic_fixture"]["count_signature"]
        check(2, bad)
        bad = copy.deepcopy(doc)
        del bad["synthetic_fixture"]
        check(2, bad)

    def test_missing_inconsistent_and_forced_wrong_mapping(self):
        _, _, summary, rows = self.runs["pg"]
        source = synthetic_inventory_for_unit_test("pg-sql")
        mapping = mapping_record("pg-sql")
        bad = copy.deepcopy(mapping)
        bad["proofs"][rhs.PREFIX + "where.included"] = bad["proofs"][rhs.PREFIX + "where.omitted"]
        with self.assertRaisesRegex(GrammarError, "wrong reviewed RHS shape"):
            rhs.aggregate(source, bad, summary, rows)
        bad = copy.deepcopy(rows)
        del bad[0]["native_rhs_forms"]
        with self.assertRaisesRegex(GrammarError, "old receipts"):
            rhs.aggregate(source, mapping, summary, bad)
        bad = copy.deepcopy(rows)
        bad[0]["syntax_selected"] = []
        with self.assertRaisesRegex(GrammarError, "trace disagreement"):
            rhs.aggregate(source, mapping, summary, bad)
        with self.assertRaisesRegex(GrammarError, "evidence mismatch"):
            rhs.aggregate(source, mapping, summary, rows[:-1])
        bad = copy.deepcopy(rows)
        bad[0]["executed"] = True
        with self.assertRaisesRegex(GrammarError, "contradictory"):
            rhs.aggregate(source, mapping, summary, bad)
        # The same SQL text and legacy constructor decisions, without the
        # retained rendered proof, cannot claim a generated official branch.
        without = [dict(row, native_rhs_forms=[]) for row in rows]
        result = rhs.aggregate(source, mapping, summary, without)
        self.assertEqual(result["generated_reference_alternatives"], 0)

    def test_mock_execution_is_context_not_independent_rhs_verification(self):
        _, _, summary, rows = self.runs["pg"]
        source = synthetic_inventory_for_unit_test("pg-sql")
        row = dict(rows[0], executed=True, status="result_mismatch", result_checked=True)
        receipt = copy.deepcopy(summary)
        receipt["counts"] = dict(generated=1, executed=1, ok=0, result_checked=1)
        receipt["database"]["server_banner"] = "PostgreSQL 16.4 (MOCK, NOT LIVE)"
        result = rhs.aggregate(source, mapping_record("pg-sql"), receipt, [row])
        touched = [x for x in result["alternatives"] if x.get("generated") == 1]
        self.assertTrue(touched)
        for alt in touched:
            self.assertEqual((alt["live_attempted_context"], alt["checked_context"],
                              alt["matched_context"]), (1, 1, 0))
            self.assertEqual(alt["independent_rhs_behavior"], "NOT_MEASURED")
        receipt["database"]["server_banner"] = "PostgreSQL 19 (IvorySQL 6.0) (MOCK)"
        result = rhs.aggregate(source, mapping_record("pg-sql"), receipt, [row])
        self.assertEqual(result["live_context_status"], "NOT_MEASURED")
        self.assertFalse(result["source_mode_compatible"])


@unittest.skipUnless(os.environ.get("PGFUZZ_RHS_SOURCE_DIR"),
                     "actual locked official source files not supplied")
class OfficialMappedSourceTest(unittest.TestCase):
    def test_all_four_real_source_mappings_against_native_fixture(self):
        source_dir = Path(os.environ["PGFUZZ_RHS_SOURCE_DIR"])
        with tempfile.TemporaryDirectory() as d:
            directory = Path(d)
            expected = {"pg-sql": (3282, 13), "ivory-pg-sql": (3476, 13),
                        "ivory-ora-sql": (4012, 13), "og-sql": (4412, 12)}
            for mode, source_id in MODES.items():
                with self.subTest(source_id=source_id):
                    summary_path, queries_path, _, _ = make_fixture(BINARY, directory, mode)
                    source_lock = next(e for e in LOCK["sources"] if e["id"] == source_id)
                    source = inventory(source_lock, source_dir)
                    rhs.validate_mapping(source, mapping_record(source_id))
                    out = directory / (source_id + ".json")
                    cmd = [sys.executable, str(ROOT / "tools/grammar_rhs_report.py"),
                           "--lock", str(ROOT / "data/grammar_rhs_lock.json"),
                           "--mapping", str(ROOT / "data/grammar_rhs_mappings.json"),
                           "--source-dir", str(source_dir), "--source-id", source_id,
                           "--summary", str(summary_path), "--queries", str(queries_path),
                           "--out", str(out)]
                    completed = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
                    self.assertEqual(completed.returncode, 0, completed.stderr)
                    result = json.loads(out.read_text())
                    self.assertEqual((result["denominator_alternatives"], result["mapped_alternatives"]),
                                     expected[source_id])
                    self.assertEqual(result["generated_reference_alternatives"], expected[source_id][1])
                    self.assertTrue(all(x["actual_parser_reduction"] == "NOT_MEASURED"
                                        for x in result["alternatives"]))
                    self.assertEqual(result["live_context_status"], "NOT_MEASURED")
                    self.assertEqual(result["independent_rhs_behavior_status"], "NOT_MEASURED")


if __name__ == "__main__":
    BINARY = sys.argv.pop(1)
    unittest.main()
