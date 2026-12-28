#!/usr/bin/env python3
"""Validate a four-mode live matrix receipt; no database connection here."""
import re
import sys
from pathlib import Path
from check_run_receipt import audit, same_json, strict_json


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


def main():
    try:
        path, mode, phase, count = sys.argv[1:]
        if phase not in ("preflight", "live"):
            raise ValueError("invalid phase")
        path = Path(path)
        report = strict_json(path.read_text(encoding="utf-8"))
        if phase == "live":
            run_id = report["run_id"]
            if not isinstance(run_id, str) or not re.fullmatch(r"run-[A-Za-z0-9_-]+", run_id):
                raise ValueError("invalid run_id")
            if mode not in ("postgres", "ivory-pg", "ivory-oracle", "opengauss"):
                raise ValueError("invalid mode")
            # run_live_matrix writes mode/run-id below the external report;
            # trust the supplied directory, never absolute paths inside JSON.
            mode_dir = path.parent / mode
            bundle = mode_dir / run_id
            if mode_dir.is_symlink() or bundle.is_symlink():
                raise ValueError("not a local run bundle")
            if not same_json(audit(bundle), report):
                raise ValueError("run summary and reported summary disagree")
        check(report, mode, phase, int(count))
    except (OSError, KeyError, ValueError, TypeError, AttributeError) as e:
        print(f"INCOMPLETE/FAIL: {e}", file=sys.stderr)
        return 2
    print(f"{mode}: {phase} receipt accepted")
    return 0


if __name__ == "__main__":
    sys.exit(main())
