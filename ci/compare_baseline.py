#!/usr/bin/env python3
"""Compare a sqlsmith JSON run report against a baseline report.

Usage: compare_baseline.py current.json baseline.json

Fails when verification regressed or when a run introduces a new unexpected
error fingerprint (or a higher unexpected-error count).  Exit codes: 0 same or
better, 1 regression, 2 usage/parse error.
"""

import json
import sys

if len(sys.argv) != 3:
    print(__doc__, file=sys.stderr)
    sys.exit(2)

try:
    cur = json.load(open(sys.argv[1]))
    base = json.load(open(sys.argv[2]))
except Exception as e:
    print(f"cannot read report: {e}", file=sys.stderr)
    sys.exit(2)


def errors(report):
    out = {}
    ev = report.get("evidence", {})
    run_dir = ev.get("run_dir")
    if not run_dir:
        return out
    try:
        raw = open(run_dir + "/errors.jsonl").read().strip()
        if not raw:
            return out
        try:
            data = json.loads(raw)
        except json.JSONDecodeError:
            data = None
        if isinstance(data, dict) and isinstance(data.get("errors"), dict):
            for fp, info in data["errors"].items():
                out[fp] = info.get("count", 1) if isinstance(info, dict) else 1
        else:
            for line in raw.splitlines():
                rec = json.loads(line)
                fp = rec.get("fingerprint") or rec.get("sqlstate", "")
                out[fp] = rec.get("count", 1)
    except (OSError, ValueError):
        pass
    for rec in ev.get("unique_errors", []) if isinstance(ev, dict) else []:
        if isinstance(rec, dict):
            fp = rec.get("fingerprint") or rec.get("sqlstate", "")
            out[fp] = rec.get("count", 1)
    return out


c_counts = cur.get("counts", {})
b_counts = base.get("counts", {})
c_ver = cur.get("verification", {})
b_ver = base.get("verification", {})
problems = []

if c_ver.get("failed", 0) > b_ver.get("failed", 0):
    problems.append(
        f"verification failures increased {b_ver.get('failed', 0)} -> "
        f"{c_ver.get('failed', 0)}")
if c_counts.get("unexpected_errors", 0) > b_counts.get("unexpected_errors", 0):
    problems.append(
        f"unexpected errors increased {b_counts.get('unexpected_errors', 0)} -> "
        f"{c_counts.get('unexpected_errors', 0)}")
c_err = errors(cur)
b_err = errors(base)
new = sorted(set(c_err) - set(b_err))
if new:
    problems.append("new unexpected error fingerprints: " + ", ".join(new))
if cur.get("post_test", {}).get("cleanup_ok") is False:
    problems.append("post_test cleanup failed")

for p in problems:
    print("REGRESSION:", p)
if not problems:
    print("OK: no regression vs baseline "
          f"(unexpected {c_counts.get('unexpected_errors', 0)}, "
          f"verify {c_ver.get('passed', 0)}/{c_ver.get('total', 0)})")
sys.exit(1 if problems else 0)