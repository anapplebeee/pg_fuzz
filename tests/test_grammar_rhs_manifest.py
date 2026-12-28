#!/usr/bin/env python3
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
import grammar_rhs_manifest as m


SOURCE = r'''%{
/* This declaration is not a rule: fake : X | Y ; */
%}
%token A B
%%
root:
    A[name] { const char *s = "| : ; }"; /* { */ if (1) { x(); } }
        node %prec A
  | %empty { /* ^ | */ }
  | '|' ':' ';' "\\" { auto x = R"(} | : ; {)"; }
  ;
node: A { use(); }
  ; ; | B %dprec 2
  | { start(); } A { finish(); }
  | node '[x]'
another: B
%%
void epilogue() { /* rules here must not count */ }
'''


class GrammarRhsManifestTest(unittest.TestCase):
    def fixture(self, directory):
        p = Path(directory)
        data = SOURCE.encode()
        entry = dict(id="synthetic", commit="1" * 40, sha256=m.sha(data),
                     start="root", engine="test", mode="test", component="sql")
        (p / "synthetic.y").write_bytes(data)
        rows, counts, digest = m.derive_inventory(entry, p)
        entry.update(counts=counts, inventory_sha256=digest)
        lock = p / "lock.json"
        lock.write_text(json.dumps({"format": m.FORMAT, "sources": [entry]}))
        return p, lock, entry, rows, counts

    def test_actual_symbols_and_alternatives(self):
        with tempfile.TemporaryDirectory() as d:
            p, lock, entry, rows, counts = self.fixture(d)
            self.assertEqual([x["rule"] for x in rows],
                             ["root"] * 3 + ["node"] * 4 + ["another"])
            self.assertEqual(rows[0]["rhs"], ["A", "node"])
            self.assertEqual(rows[0]["action_positions"], [1])
            self.assertEqual(rows[0]["directives"], [["%prec", "A"]])
            self.assertEqual(rows[1]["rhs"], [])
            self.assertEqual(rows[2]["rhs"], ["'|'", "':'", "';'", '"\\\\"'])
            self.assertEqual(rows[4]["directives"], [["%dprec", "2"]])
            self.assertEqual(rows[5]["action_positions"], [0, 1])
            self.assertFalse(rows[-1]["syntactically_reachable"])
            self.assertEqual(counts, dict(rules=3, alternatives=8, reachable_alternatives=7,
                                         empty_alternatives=1, mapped_alternatives=0,
                                         unmapped_alternatives=8))
            self.assertEqual(len({row["id"] for row in rows}), 8)
            self.assertTrue(all(row["mapping_status"] == "UNMAPPED" for row in rows))
            self.assertEqual(m.inventory(entry, p)["runtime_coverage_status"], "NOT_MEASURED")

    def test_locked_inputs_and_digest(self):
        with tempfile.TemporaryDirectory() as d:
            p, lock, entry, rows, counts = self.fixture(d)
            broken = copy.deepcopy(entry)
            broken["counts"]["alternatives"] += 1
            with self.assertRaisesRegex(m.GrammarError, "count mismatch"):
                m.inventory(broken, p)
            broken = dict(entry, inventory_sha256="0" * 64)
            with self.assertRaisesRegex(m.GrammarError, "digest mismatch"):
                m.inventory(broken, p)
            (p / "synthetic.y").write_text(SOURCE + "\n")
            with self.assertRaisesRegex(m.GrammarError, "source SHA256 mismatch"):
                m.inventory(entry, p)

    def test_reject_unsupported_or_malformed_syntax(self):
        for source in [
            "%%\nroot: A %unknown B;\n%%\n",
            "%%\nroot: A { broken();\n%%\n",
            "%%\nroot: A %prec ;\n%%\n",
            "%%\nroot: A #ifdef X;\n%%\n",
            "%start node\n%%\nroot: A; node: B;\n%%\n",
            "%%\nroot: 'x;\n%%\n",
            "%%\nroot A;\n%%\n",
            "%%\n%%\n",
        ]:
            with self.subTest(source=source):
                with self.assertRaises(m.GrammarError):
                    m.alternatives(source, "bad")

    def test_cli_success_determinism_and_failure_closed(self):
        with tempfile.TemporaryDirectory() as d:
            p, lock, entry, rows, counts = self.fixture(d)
            cmd = [sys.executable, str(ROOT / "tools/grammar_rhs_manifest.py"),
                   "--lock", str(lock), "--source-dir", str(p)]
            out1 = p / "out1.json"
            out2 = p / "out2.json"
            for out in (out1, out2):
                r = subprocess.run(cmd + ["--out", str(out)], capture_output=True)
                self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(out1.read_bytes(), out2.read_bytes())
            original = out1.read_bytes()
            r = subprocess.run(cmd + ["--out", str(out1)], capture_output=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertEqual(out1.read_bytes(), original)
            # Second source missing: no partial output of first valid source.
            lock.write_text(json.dumps({"format": m.FORMAT, "sources": [
                entry, dict(entry, id="missing")]}))
            bad = p / "partial.json"
            r = subprocess.run(cmd + ["--out", str(bad)], capture_output=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertFalse(bad.exists())

    def test_committed_lock_is_complete_and_explicitly_unmapped(self):
        lock = json.loads((ROOT / "data/grammar_rhs_lock.json").read_text())
        expected = {"pg-sql": 3282, "pg-pl": 250, "ivory-pg-sql": 3476,
                    "ivory-pg-pl": 252, "ivory-ora-sql": 4012, "ivory-ora-pl": 467,
                    "og-sql": 4412, "og-pl": 415}
        self.assertEqual(lock["format"], m.FORMAT)
        self.assertEqual({e["id"]: e["counts"]["alternatives"] for e in lock["sources"]}, expected)
        for entry in lock["sources"]:
            self.assertRegex(entry["commit"], r"^[a-f0-9]{40}$")
            self.assertRegex(entry["sha256"], r"^[a-f0-9]{64}$")
            self.assertRegex(entry["inventory_sha256"], r"^[a-f0-9]{64}$")
            self.assertEqual(entry["counts"]["unmapped_alternatives"], expected[entry["id"]])
            self.assertEqual(entry["counts"]["mapped_alternatives"], 0)


@unittest.skipUnless(os.environ.get("PGFUZZ_RHS_SOURCE_DIR"), "no locked upstream sources supplied")
class OfficialSourceInventoryTest(unittest.TestCase):
    def test_all_official_sources(self):
        lock = json.loads((ROOT / "data/grammar_rhs_lock.json").read_text())
        source_dir = Path(os.environ["PGFUZZ_RHS_SOURCE_DIR"])
        for entry in lock["sources"]:
            with self.subTest(source=entry["id"]):
                receipt = m.inventory(entry, source_dir)
                rows = receipt["alternatives"]
                self.assertEqual(len(rows), entry["counts"]["alternatives"])
                self.assertEqual(len({row["id"] for row in rows}), len(rows))
                self.assertTrue(all(row["mapping_status"] == "UNMAPPED" for row in rows))
                self.assertEqual(receipt["runtime_coverage_status"], "NOT_MEASURED")
                # Separate first-level consistency check for Bison RHS source
                # alternatives: each rule head introduces one; each pipe one.
                source = (source_dir / (entry["id"] + ".y")).read_text()
                start, end = list(m.SEPARATOR.finditer(source))
                tokens = list(m.lex(source[start.end():end.start()]))
                self.assertEqual(len(rows), sum(t.kind == ":" or t.kind == "|" for t in tokens))
                self.assertEqual(len({r["rule"] for r in rows}), entry["counts"]["rules"])


if __name__ == "__main__":
    unittest.main()
