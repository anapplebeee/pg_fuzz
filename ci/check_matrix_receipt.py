#!/usr/bin/env python3
"""Validate a four-mode live matrix receipt; no database connection here."""
import json
import sys
from pathlib import Path
from collections import Counter
from compare_baseline import load_summary


def check(report, mode, phase, required):
    if report.get("format") != "sqlsmith-run-report-v1":
        raise ValueError("invalid run report format")
    db = report["database"]
    banner = db["server_banner"].lower()
    compat = db["compatible_mode"].lower()
    actual = report["dialect"]
    is_ivory = "ivorysql" in banner
    is_open_gauss = actual == "opengauss"
    expected = {
        "postgres": actual == "postgres" and not is_ivory
                    and not is_open_gauss and "postgresql" in banner,
        "ivory-pg": actual == "postgres" and is_ivory and compat == "pg",
        "ivory-oracle": actual == "ivory-oracle" and is_ivory and compat == "oracle",
        "opengauss": is_open_gauss and bool(compat),
    }
    if not expected[mode]:
        raise ValueError(f"wrong database/dialect/compatibility mode for {mode}")
    c = report["counts"]
    if phase == "preflight":
        if c["generated"] != 0 or c["executed"] != 0 or report["pre_test"]["enabled"]:
            raise ValueError("preflight did not remain metadata-only")
        return
    if type(c["generated"]) is not int or type(c["executed"]) is not int:
        raise ValueError("invalid execution counts")
    if c["generated"] != required or c["executed"] != required:
        raise ValueError(f"incomplete workload: {c['generated']}/{c['executed']}, required {required}")
    for key in ("unexpected_errors", "environmental_errors", "timeouts",
                "broken_connections", "result_mismatches", "skipped"):
        if type(c[key]) is not int or c[key] != 0:
            raise ValueError(f"nonzero or invalid {key}: {c[key]}")
    pre, post = report["pre_test"], report["post_test"]
    if pre["enabled"] is not True or pre["ok"] is not True or pre["created"] <= 0 or pre["failures"]:
        raise ValueError("pre_test missing or incomplete")
    if post["cleanup_ok"] is not True or post["schema_exists"] is not False or post["residual_objects"] != 0:
        raise ValueError("post_test cleanup not verified")
    v = report["verification"]
    if type(v["total"]) is not int or v["total"] <= 0 or v["failed"] != 0 or v["passed"] != v["total"]:
        raise ValueError("independent fixture verification missing or failed")
    adaptive = report["adaptive_runtime"]
    for key in ("metadata_refresh_failures", "fixture_reset_failures", "concurrent_errors"):
        if adaptive[key] != 0:
            raise ValueError(f"nonzero {key}")
    # The report has an evidence directory. A declared file must exist, even
    # when zero errors make JSONL legitimately empty.
    for name in ("manifest", "queries", "errors", "summary"):
        if not report["evidence"][name] or not Path(report["evidence"][name]).is_file():
            raise ValueError(f"missing {name} evidence")
    queries = Path(report["evidence"]["queries"])
    rows = [json.loads(line) for line in queries.read_text(encoding="utf-8").splitlines()]
    if len(rows) != required or sum(r.get("executed") is True for r in rows) != required:
        raise ValueError("query evidence does not reconcile to generated/executed counts")
    statuses = Counter(r.get("status") for r in rows)
    if set(statuses) - {"ok", "expected_error"} or statuses["ok"] != c["ok"] or \
            statuses["expected_error"] != c["expected_errors"]:
        raise ValueError("query evidence status counts disagree with summary")
    if json.loads(Path(report["evidence"]["summary"]).read_text(encoding="utf-8")) != report:
        raise ValueError("run summary and reported summary disagree")
    manifest = json.loads(Path(report["evidence"]["manifest"]).read_text(encoding="utf-8"))
    for key, expected in (("version", report["version"]), ("seed", report["seed"]),
                          ("dialect", actual), ("server_banner", db["server_banner"]),
                          ("generator_version", db["generator_version"])):
        if manifest.get(key) != expected:
            raise ValueError(f"manifest {key} disagrees with summary")


def main():
    try:
        path, mode, phase, count = sys.argv[1:]
        if phase not in ("preflight", "live"):
            raise ValueError("invalid phase")
        report = (load_summary(path)[0] if phase == "live" else
                  json.loads(Path(path).read_text(encoding="utf-8")))
        check(report, mode, phase, int(count))
    except (OSError, KeyError, ValueError, TypeError, AttributeError) as e:
        print(f"INCOMPLETE/FAIL: {e}", file=sys.stderr)
        return 2
    print(f"{mode}: {phase} receipt accepted")
    return 0


if __name__ == "__main__":
    sys.exit(main())
