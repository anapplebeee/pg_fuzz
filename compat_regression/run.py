#!/usr/bin/env python3
"""Plan, emit or check fixed compatibility examples. This command never opens a DB."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import Any

if __package__:
    from . import corpus
else:
    import corpus

MARKER = "pgcr-v2"
MAX_RECEIPT_BYTES = 1 << 20
OFFSETS = (0, 10, 100)
PROFILES = ("postgres", "ivory-pg", "ivory-oracle")
CLEANUP = (
    "(NOT EXISTS (SELECT 1 FROM pg_catalog.pg_class WHERE relnamespace=pg_catalog.pg_my_temp_schema() "
    "AND left(relname::text,3)='cr_') AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_proc "
    "WHERE pronamespace=pg_catalog.pg_my_temp_schema() AND left(proname::text,3)='cr_'))"
)
METADATA = (
    "jsonb_build_object('engine',version(),"
    "'database_mode',current_setting('ivorysql.database_mode',true),"
    "'ivorysql_compatible_mode',current_setting('ivorysql.compatible_mode',true),"
    "'empty_strings',current_setting('ivorysql.enable_emptystring_to_null',true),"
    "'search_path',current_setting('search_path'),"
    "'encoding',current_setting('server_encoding'),'tz',current_setting('TimeZone'))"
)
GAPS = {
    "grammar_production_trace": "not instrumented; case counts are not .y coverage",
    "oracle_database": "no Oracle Database execution or differential comparison",
    "oracle_inline_trigger": "not included; the trigger uses EXECUTE FUNCTION",
    "external_tables_and_foreign_servers": "excluded; no external resources",
    "concurrency": "single session only",
    "random_sql": "no random SQL, privileges or unreviewed statements",
}


@dataclass(frozen=True)
class Plan:
    seed: int
    profile: str
    fixtures: tuple[str, ...]
    invariant: list[int]
    cases: tuple[corpus.Case, ...]
    fingerprint: str


def key(seed: int, label: str) -> bytes:
    # Preserve the v1 fixture pairs and relative order of unchanged cases.
    return hashlib.sha256(f"pgcr-v1|{seed}|{label}".encode("ascii")).digest()


def search_path(profile: str) -> str:
    # Putting pg_catalog first in Oracle mode changes overload resolution.
    return "sys, pg_catalog, pg_temp" if profile == "ivory-oracle" else "pg_catalog, pg_temp"


def make_plan(seed: int, profile: str = "postgres") -> Plan:
    if type(seed) is not int or not 0 <= seed <= 2**32 - 1:
        raise ValueError("seed must be an unsigned 32-bit integer")
    if profile not in PROFILES:
        raise ValueError("unknown compatibility profile")
    offset = OFFSETS[key(seed, "finite_data_values")[0] % len(OFFSETS)]
    a, b = offset + 1, offset + 2
    oracle = profile == "ivory-oracle"
    fixtures = corpus.setup(a, b, oracle)
    invariant = corpus.fixture_expected(a, b)
    cases = corpus.relational(a, b) + corpus.storage(a, b) + (
        corpus.oracle_cases(a, b) if oracle else corpus.postgres_cases(a, b)
    )
    if len({c.case_id for c in cases}) != len(cases) or not all(
        re.fullmatch("[a-z][a-z_]*", c.case_id) for c in cases
    ):
        raise ValueError("invalid or duplicate case identifier")
    ordered = tuple(sorted(cases, key=lambda c: key(seed, c.case_id)))
    # Hash the complete rendered script, with an empty fingerprint placeholder,
    # plus the assertion contract. Changes to wrappers also invalidate receipts.
    template = Plan(seed, profile, fixtures, invariant, ordered, "")
    manifest = [MARKER, seed, profile, emit_sql(template), invariant,
                [(c.case_id, c.feature, c.expected, c.reference, c.tracking_issue) for c in ordered]]
    fingerprint = hashlib.sha256(
        json.dumps(manifest, ensure_ascii=True, separators=(",", ":")).encode("ascii")
    ).hexdigest()
    return Plan(seed, profile, fixtures, invariant, ordered, fingerprint)


def mark(plan: Plan, tag: str) -> str:
    return f"'{MARKER}:{plan.fingerprint}:{tag}:'"


def checkpoint(plan: Plan, tag: str, expression: str) -> str:
    return f"SELECT {mark(plan, tag)} || ({expression})::text AS receipt;"


def report_query(plan: Plan, case: corpus.Case) -> str:
    # Keep data-changing WITH at the top level, without parsing SQL strings.
    prefix = f"WITH changed AS ({case.change}) " if case.change else ""
    return (f"{prefix}SELECT {mark(plan, case.case_id)} || observed::text AS receipt "
            f"FROM ({case.query}) checked;")


def emit_sql(plan: Plan) -> str:
    lines = ["BEGIN;"]
    if plan.profile == "ivory-oracle":
        lines.append("SET LOCAL ivorysql.compatible_mode TO oracle;")
    lines.extend((
        f"SET LOCAL search_path = {search_path(plan.profile)};",
        "SET LOCAL TIME ZONE 'UTC';",
        checkpoint(plan, "__meta__", METADATA),
        *plan.fixtures,
        checkpoint(plan, "__fixture__", corpus.FIXTURE_SQL),
    ))
    for case in plan.cases:
        lines.extend((
            checkpoint(plan, "__begin_" + case.case_id, "TRUE"),
            "SAVEPOINT pgcr_case;",
            *case.before,
            report_query(plan, case),
            "ROLLBACK TO SAVEPOINT pgcr_case;",
            "RELEASE SAVEPOINT pgcr_case;",
        ))
    lines.extend((
        checkpoint(plan, "__final__", corpus.FIXTURE_SQL),
        "ROLLBACK;",
        checkpoint(plan, "__complete__", CLEANUP),
    ))
    if any("\n" in line or "\r" in line for line in lines):
        raise ValueError("each single-user command must occupy one line")
    return "\n".join(lines) + "\n"


SINGLE_ROW = re.compile(r'^\s*1:\s+receipt\s*=\s*"(.*)"(?:\s+\(.*\))?\s*$')
RECORD = re.compile(rf"^{MARKER}:([a-f0-9]{{64}}):([a-z_]+):(.*)$")
DIAGNOSTIC = re.compile(r"\b(ERROR|FATAL|PANIC):\s*(.*)")


def reject_constant(value: str) -> None:
    raise ValueError(f"invalid JSON constant: {value}")


def unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("duplicate JSON key")
    return obj


def extract_receipts(plan: Plan, text: str) -> tuple[dict[str, Any], list[str], list[dict]]:
    receipts: dict[str, Any] = {}
    issues: list[str] = []
    diagnostics: list[dict] = []
    tags = ["__meta__", "__fixture__"]
    for case in plan.cases:
        tags.extend(("__begin_" + case.case_id, case.case_id))
    tags.extend(("__final__", "__complete__"))
    ordering = {tag: i for i, tag in enumerate(tags)}
    prior = -1
    active = None
    for line_no, raw_line in enumerate(text.splitlines(), 1):
        line = raw_line.strip()
        wrapped = SINGLE_ROW.fullmatch(line)
        if wrapped:
            line = wrapped[1]
        if not line.startswith("pgcr-"):
            # A wrapped row is data, even when a malformed marker prevents replay.
            if not wrapped and (diagnostic := DIAGNOSTIC.search(raw_line)):
                diagnostics.append({"line": line_no, "case": active,
                                    "severity": diagnostic[1], "message": diagnostic[2][:240]})
            continue
        parsed = RECORD.fullmatch(line)
        if not parsed:
            issues.append(f"invalid or unsupported receipt at line {line_no}")
            continue
        fingerprint, tag, value = parsed.groups()
        if fingerprint != plan.fingerprint:
            issues.append(f"wrong plan fingerprint at line {line_no}")
            continue
        if tag not in ordering or tag in receipts:
            issues.append(f"unexpected or duplicate tag at line {line_no}: {tag}")
            continue
        if ordering[tag] <= prior:
            issues.append(f"out-of-order receipt at line {line_no}: {tag}")
        prior = ordering[tag]
        active = tag[len("__begin_"):] if tag.startswith("__begin_") else None
        try:
            receipts[tag] = json.loads(value, parse_constant=reject_constant,
                                       object_pairs_hook=unique_object)
        except (ValueError, RecursionError):
            issues.append(f"invalid receipt JSON at line {line_no}: {tag}")
    return receipts, issues, diagnostics


def equal_json(left: Any, right: Any) -> bool:
    # In these fixtures, integer 1, decimal 1.0 and boolean true are distinct.
    if type(left) is not type(right):
        return False
    if isinstance(left, list):
        return len(left) == len(right) and all(equal_json(a, b) for a, b in zip(left, right))
    return left == right


def metadata_matches(profile: str, meta: Any) -> bool:
    if not isinstance(meta, dict) or not isinstance(meta.get("engine"), str):
        return False
    version = meta["engine"]
    if not re.match(r"^PostgreSQL [0-9]+[.][0-9]+(?: |$)", version):
        return False
    if profile == "postgres":
        if "ivorysql" in version.lower():
            return False
        mode = empty = None
    else:
        if not re.search(r"\(IvorySQL [0-9]+[.][0-9]+[^)]*\)", version):
            return False
        mode, empty = ("pg", "off") if profile == "ivory-pg" else ("oracle", "on")
    expected = {
        "database_mode": mode, "ivorysql_compatible_mode": mode, "empty_strings": empty,
        "search_path": search_path(profile), "encoding": "UTF8", "tz": "UTC",
    }
    return all(k in meta and meta[k] == value for k, value in expected.items())


def post_test(plan: Plan, receipt_text: str | None = None) -> dict[str, Any]:
    receipt, issues, diagnostics = extract_receipts(plan, receipt_text or "")
    meta = receipt.get("__meta__")
    mode_good = metadata_matches(plan.profile, meta)
    if "__meta__" in receipt and not mode_good:
        issues.append("engine, mode or session settings do not match the requested profile")

    def evidence(tag: str, expected: Any) -> str:
        if tag not in receipt:
            return "NOT_RUN"
        if not equal_json(receipt[tag], expected):
            issues.append(f"{tag} invariant mismatch")
            return "MISMATCH"
        return "MATCH"

    fixture = evidence("__fixture__", plan.invariant)
    final = evidence("__final__", plan.invariant)
    cleanup = evidence("__complete__", True)
    errors = {item["case"] for item in diagnostics}
    results = []
    for case in plan.cases:
        tag = "__begin_" + case.case_id
        started = receipt.get(tag) is True
        if not started and (tag in receipt or case.case_id in receipt):
            issues.append(f"missing or invalid case entry: {case.case_id}")
        status = "NOT_RUN"
        if case.case_id in errors:
            status = "ERROR"
        elif case.case_id in receipt:
            status = "MATCH" if equal_json(receipt[case.case_id], case.expected) else "MISMATCH"
        elif started:
            status = "NO_RESULT"
        results.append({
            "id": case.case_id, "declared_feature": case.feature, "reference": case.reference,
            "expected": case.expected, "observed": receipt.get(case.case_id), "status": status,
            "tracking_issue": case.tracking_issue,
        })
    counts = {s: sum(r["status"] == s for r in results)
              for s in ("MATCH", "MISMATCH", "ERROR", "NO_RESULT", "NOT_RUN")}
    observed = counts["MATCH"] + counts["MISMATCH"]
    planned = len(results)
    if receipt_text is None:
        assessment = "NOT_RUN"
    elif issues:
        assessment = "RECEIPT_INVALID"
    elif diagnostics:
        assessment = "EXECUTION_ERROR"
    elif not (mode_good and fixture == final == cleanup == "MATCH" and observed == planned):
        assessment = "INCOMPLETE"
    elif counts["MISMATCH"]:
        assessment = "MISMATCH"
    else:
        assessment = "PASS"
    groups = {}
    for record in results:
        group = groups.setdefault(record["declared_feature"], {"planned": 0, "observed": 0, "matched": 0})
        group["planned"] += 1
        group["observed"] += record["status"] in ("MATCH", "MISMATCH")
        group["matched"] += record["status"] == "MATCH"
    return {
        "format": MARKER, "seed": plan.seed, "profile": plan.profile,
        "plan_sha256": plan.fingerprint, "assessment": assessment,
        "pre_test": {
            "fixture_statement_count": len(plan.fixtures), "fixture_status": fixture,
            "expected": plan.invariant, "observed": receipt.get("__fixture__"),
        },
        "doing_test": {
            "planned": planned, "observed": observed, "matched": counts["MATCH"],
            "mismatches": counts["MISMATCH"], "errors": counts["ERROR"],
            "no_result": counts["NO_RESULT"], "not_run": counts["NOT_RUN"], "cases": results,
        },
        "post_test": {
            "report_basis": "none" if receipt_text is None else "supplied fixed-case receipts",
            "engine": meta, "profile_verified": mode_good, "oracle_database_runtime": "NOT_RUN",
            "fixture_restored": final, "fixture_cleanup": cleanup,
            "execution_coverage": {"observed": observed, "planned": planned},
            "success_rate": ({"matched": counts["MATCH"], "observed": observed}
                             if observed and mode_good and not issues else None),
            "feature_counts": dict(sorted(groups.items())),
            "grammar_production_coverage": {"status": "NOT_MEASURED", "numerator": None, "denominator": None},
            "scope_gaps": dict(GAPS), "receipt_issues": issues, "database_diagnostics": diagnostics,
        },
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=("plan", "sql", "post_test"))
    parser.add_argument("--profile", choices=PROFILES, default="postgres")
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--receipt", type=Path, help="local receipt file (post_test only)")
    args = parser.parse_args(argv)
    if (args.phase == "post_test") != (args.receipt is not None):
        parser.error("--receipt is required for post_test and invalid for other phases")
    try:
        plan = make_plan(args.seed, args.profile)
        if args.phase == "sql":
            sys.stdout.write(emit_sql(plan))
            return 0
        text = None
        if args.receipt:
            with args.receipt.open("rb") as source:
                raw = source.read(MAX_RECEIPT_BYTES + 1)
            if len(raw) > MAX_RECEIPT_BYTES:
                raise ValueError("receipt exceeds the 1 MiB limit")
            text = raw.decode("utf-8")
        report = post_test(plan, text)
        print(json.dumps(report, ensure_ascii=True, indent=2))
        return 0 if args.phase == "plan" or report["assessment"] == "PASS" else 2
    except (OSError, ValueError) as error:
        parser.error(str(error))
    return 2


if __name__ == "__main__":
    sys.exit(main())
