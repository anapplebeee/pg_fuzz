#!/usr/bin/env python3
"""Audit a copied SQLsmith run directory offline, never opening paths from JSON.

Exit 0: evidence is internally consistent, *not* a database pass.
Exit 2: incomplete/unsupported/inconsistent evidence.
"""
import json
import sys
from collections import Counter
from pathlib import Path

from compare_baseline import error_counts, integer

LIVE = {"ok": "ok", "expected_error": "expected_errors",
        "unexpected_error": "unexpected_errors", "environmental_error": "environmental_errors",
        "timeout": "timeouts", "result_mismatch": "unexpected_errors"}
OFFLINE = {"skipped": "skipped", "parser_ok": "skipped", "parser_error": "unexpected_errors"}
FIELDS = ("generated", "executed", "ok", "expected_errors", "environmental_errors",
          "unexpected_errors", "timeouts", "skipped", "result_checked", "result_mismatches")
FILES = ("summary.json", "manifest.json", "errors.jsonl", "queries.jsonl")
CLASS = {"expected_error": "expected", "unexpected_error": "unexpected",
         "environmental_error": "environmental"}


def strict_json(s):
    def no_duplicate(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise ValueError("duplicate JSON object key")
            result[key] = value
        return result

    def nonfinite(_):
        raise ValueError("invalid JSON number")
    return json.loads(s, object_pairs_hook=no_duplicate, parse_constant=nonfinite)


def same_json(left, right):
    # Python normally equates true with 1 (and false with 0).
    if type(left) is not type(right):
        return False
    if isinstance(left, dict):
        return left.keys() == right.keys() and all(same_json(v, right[k]) for k, v in left.items())
    if isinstance(left, list):
        return len(left) == len(right) and all(same_json(a, b) for a, b in zip(left, right))
    return left == right


def rows(path):
    with path.open(encoding="utf-8") as source:
        for i, line in enumerate(source, 1):
            try:
                value = strict_json(line)
                if not isinstance(value, dict):
                    raise ValueError("not a JSON object")
            except ValueError as exc:
                raise ValueError(f"{path.name} line {i}: invalid JSON object") from exc
            yield i, value


def reconcile(expected, observed, keys, name):
    for k in keys:
        if integer(expected, k) != observed[k]:
            raise ValueError(f"{name}: inconsistent {k}")


def audit(directory):
    directory = Path(directory)
    for filename in FILES:
        p = directory / filename
        if p.is_symlink() or not p.is_file():
            raise ValueError(f"missing or non-regular {filename}")
    report, manifest = (strict_json((directory / name).read_text(encoding="utf-8"))
                        for name in FILES[:2])
    if report["format"] != "sqlsmith-run-report-v1" or manifest["format"] != "sqlsmith-run-manifest-v1":
        raise ValueError("unsupported report or manifest format")
    if not isinstance(report["run_id"], str) or not report["run_id"]:
        raise ValueError("missing run identity")
    if type(report["seed"]) is not int:
        raise ValueError("invalid seed")
    identity = {k: report[k] for k in ("run_id", "started_at", "tool", "version", "seed", "dialect")}
    db = report["database"]
    identity.update({k: db[k] for k in ("server_version", "server_banner", "generator_version", "compatible_mode")})
    identity.update(database=db["name"], target_sanitized=report["target"])
    for key, value in identity.items():
        if ((key != "seed" and not isinstance(value, str))
                or type(manifest[key]) is not type(value) or manifest[key] != value):
            raise ValueError(f"manifest {key} disagrees with summary")

    # This command expects a complete v2 bundle. A path embedded in a downloaded
    # summary is metadata, never authority to open a file outside that bundle.
    if report["evidence"].get("errors_format") != "jsonl-v2":
        raise ValueError("v2 errors sidecar required")
    # Check the producer's declared layout without dereferencing it. Old
    # absolute prefixes may legitimately no longer exist after a transfer.
    evidence = report["evidence"]
    declared = evidence["run_dir"].replace("\\", "/")
    if declared.rsplit("/", 1)[-1] != report["run_id"]:
        raise ValueError("declared directory disagrees with run_id")
    for name in FILES:
        if evidence[name.split(".")[0]].replace("\\", "/") != declared + "/" + name:
            raise ValueError(f"invalid declared location for {name}")
    groups = report["errors"]
    unexpected = error_counts(groups)
    observed_groups = 0
    for i, group in rows(directory / "errors.jsonl"):
        if i > len(groups) or not same_json(group, groups[i - 1]):
            raise ValueError(f"errors.jsonl line {i} disagrees with summary")
        observed_groups = i
    counts = report["counts"]
    if observed_groups != len(groups) or observed_groups != integer(counts, "unique_errors"):
        raise ValueError("error group counts disagree")
    if sum(unexpected.values()) != integer(counts, "unexpected_errors"):
        raise ValueError("unexpected error groups disagree")

    totals, by_family, repeat = Counter(), {}, Counter()
    # Older receipts lacked explicit generation/execution cardinalities.
    # Only opt in to the new two-field contract when either is present.
    unique_fields = {"unique_generated_sql", "unique_executed_sql"}
    verify_unique = bool(unique_fields & counts.keys())
    if verify_unique and not unique_fields <= counts.keys():
        raise ValueError("incomplete unique SQL counts")
    sql_seen = {}
    synthetic = report.get("synthetic_fixture")
    root_forms = set()
    if ("synthetic_fixture" in report or report.get("version") in {
            "native-ast-fixture", "native-ast-fixture-v2"}) and not isinstance(synthetic, dict):
        raise ValueError("invalid synthetic fixture provenance")
    grouped, logged = Counter(), Counter()
    for group in groups:
        grouped.update(group.get("classifications", {group["classification"]: group["count"]}))
    for i, row in rows(directory / "queries.jsonl"):
        if type(row["index"]) is not int or row["index"] != i:
            raise ValueError(f"queries.jsonl line {i}: missing, repeated or reordered index")
        family, status = row["family"], row["status"]
        if (not isinstance(family, str) or not isinstance(status, str)
                or type(row["executed"]) is not bool or type(row["result_checked"]) is not bool):
            raise ValueError(f"queries.jsonl line {i}: invalid record type")
        executed, checked = row["executed"], row["result_checked"]
        if verify_unique:
            sql = row.get("sql")
            if not isinstance(sql, str):
                raise ValueError(f"queries.jsonl line {i}: missing SQL text")
            if sql or executed:
                sql_seen[sql] = sql_seen.get(sql, False) or executed
        if checked and not executed:
            raise ValueError(f"queries.jsonl line {i}: non-executed result check")
        if synthetic is not None:
            forms = row.get("native_rhs_forms")
            if not isinstance(forms, list) or any(not isinstance(f, str) for f in forms):
                raise ValueError(f"queries.jsonl line {i}: invalid synthetic form evidence")
            root_forms.update(forms)
            if status != "skipped" or executed:
                raise ValueError("synthetic fixture contains a non-generation outcome")
        bucket = (LIVE if executed else OFFLINE).get(status)
        if bucket is None:
            raise ValueError(f"queries.jsonl line {i}: status/executed mismatch")
        # The C++ reporter exits early for skipped/parser-only success rows.
        # A checked contract mismatch is grouped as "result_mismatch", while
        # its statement contributes to the wider unexpected_errors bucket.
        if (executed or status == "parser_error") and (status != "ok" or row.get("sqlstate")):
            logged[CLASS.get(status, status)] += 1
        for tally in (totals, by_family.setdefault(family, Counter())):
            tally["generated"] += 1
            tally["executed"] += int(executed)
            tally[bucket] += 1
            tally["result_checked"] += int(checked)
            tally["result_mismatches"] += int(status == "result_mismatch")
        outcome = row["repeatability_outcome"]
        if outcome not in ("not_checked", "matched", "mismatched", "inconclusive"):
            raise ValueError(f"queries.jsonl line {i}: invalid repeatability outcome")
        if (outcome != "not_checked" and not executed) or (outcome == "mismatched" and status != "result_mismatch"):
            raise ValueError(f"queries.jsonl line {i}: inconsistent repeatability outcome")
        repeat[outcome] += 1
    if not totals["generated"]:
        raise ValueError("no query records (metadata-only is not a workload)")
    reconcile(counts, totals, FIELDS, "counts")
    if verify_unique:
        executed_unique = sum(sql_seen.values())
        unique = {"unique_generated_sql": len(sql_seen) - int("" in sql_seen),
                  "unique_executed_sql": executed_unique, "unique_sql": executed_unique}
        reconcile(counts, unique, unique, "unique SQL counts")
    if synthetic is not None:
        if synthetic.get("catalog_origin") != "CPU_ONLY_SYNTHETIC" or report["version"] not in {
                "native-ast-fixture", "native-ast-fixture-v2"}:
            raise ValueError("invalid synthetic fixture identity")
        if report["version"] == "native-ast-fixture-v2":
            if (synthetic.get("catalog_profile") != "pg16-basic-synthetic-v2" or
                    synthetic.get("catalog_validation") != "SYNTHETIC_REFERENCE_ONLY" or
                    synthetic.get("count_signature") != {"argument": "int4", "result": "int8"} or
                    integer(synthetic, "catalog_version_num") != 160004):
                raise ValueError("synthetic reference catalog contract disagrees")
        elif {"catalog_profile", "catalog_validation", "count_signature"} & synthetic.keys():
            raise ValueError("legacy synthetic receipt cannot claim the v2 profile")
        attempts = integer(synthetic, "attempts")
        if (attempts > integer(synthetic, "attempt_limit") or
                attempts != totals["generated"] + integer(counts, "generation_failures")):
            raise ValueError("synthetic fixture attempt count disagrees")
        reasons = synthetic.get("construction_failure_reasons")
        if (not isinstance(reasons, dict)
                or any(not isinstance(k, str) or type(v) is not int or v <= 0
                       for k, v in reasons.items())
                or sum(reasons.values()) != integer(counts, "generation_failures")):
            raise ValueError("synthetic fixture construction failure reasons disagree")
        if (len(root_forms) != integer(synthetic, "accepted_root_forms") or
                len(root_forms) != integer(synthetic, "expected_root_forms")):
            raise ValueError("synthetic fixture root form counts disagree")
    if logged != grouped:
        raise ValueError("error classifications disagree with query evidence")
    if set(report["families"]) != set(by_family):
        raise ValueError("family inventory disagrees with query evidence")
    for family, tally in by_family.items():
        reconcile(report["families"][family], tally, (x for x in FIELDS if x != "executed"), "family counts")

    cases = report["verification"]["cases"]
    if not isinstance(cases, list) or any(type(case["passed"]) is not bool for case in cases):
        raise ValueError("invalid verification cases")
    passed = sum(case["passed"] for case in cases)
    v = {"total": len(cases), "passed": passed, "failed": len(cases) - passed}
    reconcile(report["verification"], v, v, "verification")
    attempted = repeat["matched"] + repeat["mismatched"] + repeat["inconclusive"]
    if "result_verification" in report or attempted:
        checked = repeat["matched"] + repeat["mismatched"]
        r = {"repeatability_attempted": attempted, "repeatability_checked": checked,
             "repeatability_matched": repeat["matched"], "repeatability_inconclusive": repeat["inconclusive"],
             "result_mismatches": repeat["mismatched"]}
        reconcile(report["result_verification"], r, r, "repeatability")
    return report


def main(argv):
    if len(argv) != 1:
        print("usage: check_run_receipt.py RUN_DIRECTORY", file=sys.stderr)
        return 2
    try:
        doc = audit(argv[0])
    except (OSError, AttributeError, KeyError, ValueError, TypeError, RecursionError) as exc:
        print(f"INCOMPLETE/INVALID: {exc}", file=sys.stderr)
        return 2
    # Do not print raw SQL, credentials, rows, messages, or other payloads.
    counts = doc["counts"]
    print("EVIDENCE_CONSISTENT (not a database pass): " + ", ".join(
        f"{k}={counts[k]}" for k in ("generated", "executed", "result_checked", "result_mismatches",
                                      "unexpected_errors", "timeouts")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
