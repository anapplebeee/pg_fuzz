#!/usr/bin/env python3
"""Fixed, synthetic PostgreSQL-compatibility regressions; not a fuzz runner."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import Any

MARKER = "pgcr-v1"
MAX_RECEIPT_BYTES = 1 << 20
OFFSETS = (0, 10, 100)
CLEANUP = (
    "(NOT EXISTS (SELECT 1 FROM pg_catalog.pg_class WHERE relnamespace = pg_catalog.pg_my_temp_schema() "
    "AND relname IN ('cr_outer','cr_inner','cr_part','cr_part_low','cr_part_high','cr_part_else','cr_event','cr_audit','cr_update')) "
    "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_proc WHERE pronamespace = pg_catalog.pg_my_temp_schema() "
    "AND proname IN ('cr_add_two','cr_log')))"
)
SCOPE_GAPS = {
    "grammar_production_trace": "not instrumented; no .y coverage claim",
    "random_ddl_dml_dcl_plsql": "not implemented",
    "ivorysql_oracle_mode": "no Oracle-mode profile or Oracle reference expectations",
    "plsql_and_anonymous_blocks": "not covered; fixed PL/pgSQL only",
    "external_tables_and_foreign_servers": "excluded; no external resources",
    "inheritance": "not included in this fixed suite",
    "concurrency_and_faults": "not covered by this single-session suite",
}


@dataclass(frozen=True)
class Case:
    case_id: str
    feature: str
    query: str
    expected: list[Any]


@dataclass(frozen=True)
class Plan:
    seed: int
    fixtures: tuple[str, ...]
    cases: tuple[Case, ...]
    fingerprint: str


def key(seed: int, label: str) -> bytes:
    return hashlib.sha256(f"{MARKER}|{seed}|{label}".encode("ascii")).digest()


def make_plan(seed: int) -> Plan:
    if type(seed) is not int or not 0 <= seed <= 2**32 - 1:
        raise ValueError("seed must be an unsigned 32-bit integer")
    offset = OFFSETS[key(seed, "finite_data_values")[0] % len(OFFSETS)]
    a, b = offset + 1, offset + 2
    fixtures = (
        "CREATE TEMP TABLE cr_outer (seq integer PRIMARY KEY, k integer) ON COMMIT DROP;",
        "CREATE TEMP TABLE cr_inner (seq integer PRIMARY KEY, k integer) ON COMMIT DROP;",
        f"INSERT INTO pg_temp.cr_outer VALUES (1, {a}), (2, {b}), (3, NULL);",
        f"INSERT INTO pg_temp.cr_inner VALUES (1, {a}), (2, {a}), (3, NULL);",
        "CREATE TEMP TABLE cr_part (k integer, label text) PARTITION BY RANGE (k);",
        "CREATE TEMP TABLE cr_part_low PARTITION OF pg_temp.cr_part FOR VALUES FROM (0) TO (10);",
        "CREATE TEMP TABLE cr_part_high PARTITION OF pg_temp.cr_part FOR VALUES FROM (10) TO (20);",
        "CREATE TEMP TABLE cr_part_else PARTITION OF pg_temp.cr_part DEFAULT;",
        "INSERT INTO pg_temp.cr_part VALUES (-1, 'below'), (0, 'lower'), (9, 'before_mid'), (10, 'at_mid'), (19, 'before_upper'), (20, 'upper');",
        "CREATE TEMP TABLE cr_event (id integer PRIMARY KEY, v integer) ON COMMIT DROP;",
        "CREATE TEMP TABLE cr_audit (id integer, v integer) ON COMMIT DROP;",
        "CREATE FUNCTION pg_temp.cr_add_two(n integer) RETURNS integer LANGUAGE plpgsql IMMUTABLE STRICT AS $cr$ BEGIN RETURN n + 2; END; $cr$;",
        "CREATE FUNCTION pg_temp.cr_log() RETURNS trigger LANGUAGE plpgsql AS $cr$ BEGIN INSERT INTO pg_temp.cr_audit VALUES (NEW.id, NEW.v); RETURN NEW; END; $cr$;",
        "CREATE TRIGGER cr_log_trigger AFTER INSERT ON pg_temp.cr_event FOR EACH ROW EXECUTE FUNCTION pg_temp.cr_log();",
        f"INSERT INTO pg_temp.cr_event VALUES (1, {a}), (2, {b});",
        "CREATE TEMP TABLE cr_update (id integer PRIMARY KEY, v integer) ON COMMIT DROP;",
        f"INSERT INTO pg_temp.cr_update VALUES (1, {a}), (2, {b});",
    )
    cases = (
        Case(
            "correlated_exists", "correlated_subquery",
            "SELECT COALESCE(jsonb_agg(jsonb_build_array(o.seq, o.k) ORDER BY o.seq), '[]'::jsonb) AS observed FROM pg_temp.cr_outer o WHERE EXISTS (SELECT 1 FROM pg_temp.cr_inner i WHERE i.k = o.k)",
            [[1, a]],
        ),
        Case(
            "correlated_not_exists", "correlated_subquery",
            "SELECT COALESCE(jsonb_agg(jsonb_build_array(o.seq, o.k) ORDER BY o.seq), '[]'::jsonb) AS observed FROM pg_temp.cr_outer o WHERE NOT EXISTS (SELECT 1 FROM pg_temp.cr_inner i WHERE i.k = o.k)",
            [[2, b], [3, None]],
        ),
        Case(
            "empty_inner_exists", "correlated_subquery",
            "SELECT COALESCE(jsonb_agg(o.seq ORDER BY o.seq), '[]'::jsonb) AS observed FROM pg_temp.cr_outer o WHERE EXISTS (SELECT 1 FROM pg_temp.cr_inner i WHERE i.k = o.k AND i.seq < 0)",
            [],
        ),
        Case(
            "not_in_null", "null_predicates",
            "SELECT COALESCE(jsonb_agg(o.seq ORDER BY o.seq), '[]'::jsonb) AS observed FROM pg_temp.cr_outer o WHERE o.k NOT IN (SELECT i.k FROM pg_temp.cr_inner i)",
            [],
        ),
        Case(
            "left_join_duplicate_null", "left_join",
            "SELECT jsonb_agg(jsonb_build_array(o.seq, i.seq) ORDER BY o.seq, i.seq NULLS LAST) AS observed FROM pg_temp.cr_outer o LEFT JOIN pg_temp.cr_inner i ON i.k = o.k",
            [[1, 1], [1, 2], [2, None], [3, None]],
        ),
        Case(
            "range_partition_boundaries", "partition_routing",
            "SELECT jsonb_agg(jsonb_build_array(k, p) ORDER BY k) AS observed FROM (SELECT k, 'lower' AS p FROM pg_temp.cr_part_low UNION ALL SELECT k, 'upper' FROM pg_temp.cr_part_high UNION ALL SELECT k, 'default' FROM pg_temp.cr_part_else) assigned",
            [[-1, "default"], [0, "lower"], [9, "lower"], [10, "upper"], [19, "upper"], [20, "default"]],
        ),
        Case(
            "strict_function", "plpgsql_function",
            f"SELECT jsonb_build_array(pg_temp.cr_add_two(NULL), pg_temp.cr_add_two(0), pg_temp.cr_add_two({a})) AS observed",
            [None, 2, a + 2],
        ),
        Case(
            "trigger_audit", "row_trigger",
            "SELECT jsonb_agg(jsonb_build_array(id,v) ORDER BY id) AS observed FROM pg_temp.cr_audit",
            [[1, a], [2, b]],
        ),
        Case(
            "update_returning", "fixed_dml_update",
            "WITH changed AS (UPDATE pg_temp.cr_update SET v = v + 1 WHERE id = 1 RETURNING id,v) SELECT COALESCE(jsonb_agg(jsonb_build_array(id,v) ORDER BY id), '[]'::jsonb) AS observed FROM changed",
            [[1, a + 1]],
        ),
        Case(
            "update_no_match", "fixed_dml_update",
            "WITH changed AS (UPDATE pg_temp.cr_update SET v = v + 1 WHERE id = 99 RETURNING id,v) SELECT COALESCE(jsonb_agg(id ORDER BY id), '[]'::jsonb) AS observed FROM changed",
            [],
        ),
    )
    ordered = tuple(sorted(cases, key=lambda c: key(seed, c.case_id)))
    manifest = [MARKER, seed, fixtures, CLEANUP, [(c.case_id, c.feature, c.query, c.expected) for c in ordered]]
    fingerprint = hashlib.sha256(
        json.dumps(manifest, ensure_ascii=True, separators=(",", ":")).encode("ascii")
    ).hexdigest()
    return Plan(seed, fixtures, ordered, fingerprint)


def fixture_binding() -> str:
    return (
        "jsonb_build_array((SELECT count(*) FROM pg_temp.cr_outer),"
        "(SELECT count(*) FROM pg_temp.cr_inner),"
        "(SELECT count(*) FROM pg_temp.cr_part),"
        "(SELECT count(*) FROM pg_temp.cr_event),"
        "(SELECT count(*) FROM pg_temp.cr_audit),"
        "(SELECT count(*) FROM pg_temp.cr_update))"
    )


def mark(plan: Plan, tag: str) -> str:
    return f"'{MARKER}:{plan.fingerprint}:{tag}:'"


def report_query(plan: Plan, case: Case) -> str:
    # A data-modifying WITH clause belongs to the outermost SELECT. Avoid wrapping
    # the fixed UPDATE queries in another subselect.
    if case.feature == "fixed_dml_update":
        before, separator, tail = case.query.rpartition(" SELECT ")
        query, suffix, rest = tail.rpartition(" AS observed FROM changed")
        if not (before and separator and query and suffix and not rest):
            raise ValueError(f"malformed fixed data-modifying case: {case.case_id}")
        return f"{before} SELECT {mark(plan, case.case_id)} || ({query})::text AS receipt FROM changed;"
    return (
        f"SELECT {mark(plan, case.case_id)} || observed::text AS receipt "
        f"FROM ({case.query}) checked;"
    )


def emit_sql(plan: Plan) -> str:
    # One whole statement per line, also suitable for PostgreSQL single-user mode.
    # Setup and all writes roll back; the optional receipt is evidence, not an
    # authorization to run generated text against somebody else's database.
    lines = [
        "BEGIN;",
        "SET LOCAL search_path = pg_catalog, pg_temp;",
        *plan.fixtures,
        (
            f"SELECT {mark(plan, '__meta__')} || jsonb_build_object("
            "'engine', version(), 'ivorysql_compatible_mode', "
            "current_setting('ivorysql.compatible_mode', true))::text AS receipt;"
        ),
        f"SELECT {mark(plan, '__fixture__')} || {fixture_binding()}::text AS receipt;",
        *(report_query(plan, c) for c in plan.cases),
        "ROLLBACK;",
        f"SELECT {mark(plan, '__complete__')} || {CLEANUP}::text AS receipt;",
    ]
    return "\n".join(lines) + "\n"


SINGLE_ROW = re.compile(r'^\s*1:\s+receipt\s*=\s*"(.*)"(?:\s+\(.*\))?\s*$')
RECORD = re.compile(rf"^{MARKER}:([a-f0-9]{{64}}):([a-z_]+):(.*)$")
DIAGNOSTIC = re.compile(r"\b(?:ERROR|FATAL|PANIC):\s")


def extract_receipts(plan: Plan, receipt_text: str) -> tuple[dict[str, Any], list[str]]:
    receipts: dict[str, Any] = {}
    issues: list[str] = []
    ordering = {tag: index for index, tag in enumerate(("__meta__", "__fixture__", *(c.case_id for c in plan.cases), "__complete__"))}
    prior = -1
    for line_no, raw_line in enumerate(receipt_text.splitlines(), 1):
        if DIAGNOSTIC.search(raw_line):
            issues.append(f"database diagnostic at line {line_no}")
        line = raw_line.strip()
        wrapped = SINGLE_ROW.fullmatch(line)
        if wrapped:
            line = wrapped[1]
        if not line.startswith(f"{MARKER}:"):
            continue
        parsed = RECORD.fullmatch(line)
        if not parsed:
            issues.append(f"invalid receipt at line {line_no}")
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
        try:
            def reject_constant(c: str) -> None:
                raise ValueError(f"invalid JSON constant: {c}")
            receipts[tag] = json.loads(value, parse_constant=reject_constant)
        except ValueError:
            issues.append(f"invalid receipt JSON at line {line_no}: {tag}")
    return receipts, issues


def equal_json(left: Any, right: Any) -> bool:
    # Numeric literals are exact integers for this finite contract. JSON booleans
    # must not pass as 0/1 via Python's bool/int equality.
    if type(left) is not type(right):
        return False
    if isinstance(left, list):
        return len(left) == len(right) and all(equal_json(a, b) for a, b in zip(left, right))
    return left == right


def post_test(plan: Plan, receipt_text: str | None = None) -> dict[str, Any]:
    receipt, issues = extract_receipts(plan, receipt_text or "")
    meta = receipt.get("__meta__")
    if "__meta__" in receipt and not (
        isinstance(meta, dict) and isinstance(meta.get("engine"), str)
        and meta["engine"] and "ivorysql_compatible_mode" in meta
    ):
        issues.append("invalid engine metadata")
    fixture_seen = "__fixture__" in receipt
    fixture_good = equal_json(receipt.get("__fixture__"), [3, 3, 6, 2, 2, 2])
    if fixture_seen and not fixture_good:
        issues.append("fixture invariant mismatch")
    complete = receipt.get("__complete__") is True
    if "__complete__" in receipt and not complete:
        issues.append("fixture cleanup check did not pass")
    results = [
        {
            "id": c.case_id,
            "declared_feature": c.feature,
            "expected": c.expected,
            "observed": receipt.get(c.case_id),
            "status": (
                "NOT_RUN" if c.case_id not in receipt else
                ("MATCH" if equal_json(receipt[c.case_id], c.expected) else "MISMATCH")
            ),
        }
        for c in plan.cases
    ]
    matched = sum(x["status"] == "MATCH" for x in results)
    observed = sum(x["status"] != "NOT_RUN" for x in results)
    planned = len(results)
    tested_features = sorted({x["declared_feature"] for x in results if x["status"] != "NOT_RUN"})
    declared_features = sorted({c.feature for c in plan.cases})
    mismatches = observed - matched
    if receipt_text is None:
        assessment = "NOT_RUN"
    elif issues:
        assessment = "RECEIPT_INVALID"
    elif not (fixture_good and complete and meta and observed == planned):
        assessment = "INCOMPLETE"
    elif mismatches:
        assessment = "MISMATCH"
    else:
        assessment = "PASS"
    return {
        "format": MARKER,
        "seed": plan.seed,
        "plan_sha256": plan.fingerprint,
        "assessment": assessment,
        "pre_test": {
            "fixture_statement_count": len(plan.fixtures),
            "fixture_status": ("MATCH" if fixture_good else "MISMATCH") if fixture_seen else "NOT_RUN",
        },
        "doing_test": {
            "planned": planned, "observed": observed, "matched": matched, "mismatches": mismatches,
            "not_run": planned - observed,
            "cases": results,
        },
        "post_test": {
            "report_basis": "none" if receipt_text is None else "provided fixed-case result receipts",
            "engine": meta,
            "fixture_cleanup": ("MATCH" if complete else "MISMATCH") if "__complete__" in receipt else "NOT_RUN",
            "execution_coverage": {"observed": observed, "planned": planned},
            "success_rate": None if not observed else {"matched": matched, "observed": observed},
            "fixed_declared_features": declared_features,
            "fixed_features_with_observed_results": tested_features,
            "grammar_production_coverage": {"status": "NOT_MEASURED", "numerator": None, "denominator": None},
            "scope_gaps": dict(SCOPE_GAPS),
            "receipt_issues": issues,
        },
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=("plan", "sql", "post_test"))
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--receipt", type=Path, help="read a local receipt file (post_test only)")
    args = parser.parse_args(argv)
    if (args.phase == "post_test") != (args.receipt is not None):
        parser.error("--receipt is required for post_test and invalid for other phases")
    try:
        plan = make_plan(args.seed)
        if args.phase == "sql":
            sys.stdout.write(emit_sql(plan))
            return 0
        receipt_text = None
        if args.receipt:
            with args.receipt.open("rb") as source:
                raw = source.read(MAX_RECEIPT_BYTES + 1)
            if len(raw) > MAX_RECEIPT_BYTES:
                raise ValueError("receipt exceeds the 1 MiB limit")
            receipt_text = raw.decode("utf-8")
        report = post_test(plan, receipt_text)
        print(json.dumps(report, ensure_ascii=True, indent=2))
        return 0 if args.phase == "plan" or report["assessment"] == "PASS" else 2
    except (OSError, ValueError) as error:
        parser.error(str(error))
    return 2


if __name__ == "__main__":
    sys.exit(main())
