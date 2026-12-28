#!/usr/bin/env python3
"""Compare two sqlsmith run summaries, failing closed on invalid evidence.

Usage: compare_baseline.py current.json baseline.json

The summary errors[] array is authoritative, including for older reports whose
errors.jsonl was malformed. New JSONL evidence is cross-checked when declared.
Exit: 0 no regression, 1 regression, 2 invalid/incomplete evidence.
"""

import json
from pathlib import Path
import sys

UNEXPECTED = {"unexpected", "result_mismatch", "parser_error"}
CLASSES = UNEXPECTED | {"expected", "environmental", "timeout", "skipped", "ok"}


def integer(obj, name):
    value = obj.get(name)
    if type(value) is not int or value < 0:
        raise ValueError(f"invalid nonnegative integer: {name}")
    return value


def error_counts(records):
    if not isinstance(records, list):
        raise ValueError("missing or invalid errors array")
    out = {}
    seen = set()
    for group in records:
        if not isinstance(group, dict):
            raise ValueError("invalid error group")
        fp = group.get("fingerprint")
        if not isinstance(fp, str) or not fp or fp in seen:
            raise ValueError("missing or duplicate error fingerprint")
        seen.add(fp)
        count = integer(group, "count")
        if not count:
            raise ValueError("empty error group")
        cls = group.get("classification")
        if cls not in CLASSES:
            raise ValueError("invalid error classification")
        classes = group.get("classifications", {cls: count})
        if not isinstance(classes, dict) or not classes or set(classes) - CLASSES:
            raise ValueError("invalid classifications map")
        if cls not in classes or any(type(n) is not int or n <= 0
                                     for n in classes.values()):
            raise ValueError("invalid classification counts")
        if sum(classes.values()) != count:
            raise ValueError("classification counts do not sum to error group count")
        unexpected = sum(classes.get(name, 0) for name in UNEXPECTED)
        if unexpected:
            out[fp] = unexpected
    return out


def load_summary(filename):
    path = Path(filename)
    report = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(report, dict) or report.get("format") != "sqlsmith-run-report-v1":
        raise ValueError("invalid run report format")
    counts = report.get("counts")
    verification = report.get("verification")
    if not isinstance(counts, dict) or not isinstance(verification, dict):
        raise ValueError("missing counts or verification")
    for key in ("generated", "executed", "unexpected_errors", "unique_errors"):
        integer(counts, key)
    for key in ("total", "passed", "failed"):
        integer(verification, key)
    if verification["total"] != verification["passed"] + verification["failed"]:
        raise ValueError("inconsistent verification counts")
    if counts["executed"] > counts["generated"]:
        raise ValueError("executed count exceeds generated count")
    records = report.get("errors")
    unexpected = error_counts(records)
    if len(records) != counts["unique_errors"]:
        raise ValueError("error group count disagrees with summary")
    if sum(unexpected.values()) != counts["unexpected_errors"]:
        raise ValueError("unexpected error counts disagree with fingerprint groups")

    evidence = report.get("evidence", {})
    if not isinstance(evidence, dict):
        raise ValueError("invalid evidence object")
    if evidence.get("errors_format") == "jsonl-v2" and evidence.get("errors"):
        # A moved evidence directory is still portable if its summary and
        # sidecar are adjacent; external report files retain the declared path.
        sibling = path.parent / "errors.jsonl"
        sidecar = sibling if path.name == "summary.json" and sibling.is_file() \
                  else Path(evidence["errors"])
        rows = [json.loads(line) for line in sidecar.read_text(encoding="utf-8").splitlines()]
        error_counts(rows)
        if rows != records:
            raise ValueError("errors.jsonl disagrees with the summary errors array")
    elif evidence.get("errors_format") not in (None, "jsonl-v2"):
        raise ValueError("unknown error evidence format")

    parser = report.get("parser", {})
    if not isinstance(parser, dict):
        raise ValueError("invalid parser summary")
    parsed = integer(parser, "checked") if "checked" in parser else 0
    if not (counts["executed"] or verification["total"] or parsed):
        raise ValueError("run has no executed, verified or parsed cases")
    return report, unexpected


def main(argv):
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        cur, c_err = load_summary(argv[0])
        base, b_err = load_summary(argv[1])
    except (OSError, ValueError, TypeError, KeyError) as exc:
        print(f"INVALID EVIDENCE: {exc}", file=sys.stderr)
        return 2

    c_counts, b_counts = cur["counts"], base["counts"]
    c_ver, b_ver = cur["verification"], base["verification"]
    problems = []
    if c_ver["failed"] > b_ver["failed"]:
        problems.append(f"verification failures increased {b_ver['failed']} -> {c_ver['failed']}")
    if c_ver["total"] < b_ver["total"]:
        problems.append(f"verification cases decreased {b_ver['total']} -> {c_ver['total']}")
    if c_counts["unexpected_errors"] > b_counts["unexpected_errors"]:
        problems.append(f"unexpected errors increased {b_counts['unexpected_errors']} -> "
                        f"{c_counts['unexpected_errors']}")
    new = sorted(set(c_err) - set(b_err))
    if new:
        problems.append("new unexpected error fingerprints: " + ", ".join(new))
    increased = sorted(fp for fp in c_err.keys() & b_err.keys() if c_err[fp] > b_err[fp])
    for fp in increased:
        problems.append(f"unexpected error fingerprint increased {b_err[fp]} -> {c_err[fp]}: {fp}")
    if cur.get("post_test", {}).get("cleanup_ok") is False:
        problems.append("post_test cleanup failed")
    if problems:
        for problem in problems:
            print("REGRESSION:", problem)
        return 1
    print(f"OK: no regression vs baseline (unexpected {c_counts['unexpected_errors']}, "
          f"verify {c_ver['passed']}/{c_ver['total']})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
