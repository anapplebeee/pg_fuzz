#!/usr/bin/env python3
"""Join retained native AST render proofs to reviewed, version-locked RHS IDs.

This is source-reference evidence, not actual Bison reduction instrumentation.
A successful/checked whole statement does not independently verify every RHS.
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
from grammar_rhs_manifest import inventory, FORMAT, GrammarError


MAP_FORMAT = "pgfuzz-reviewed-native-rhs-map-v1"
REPORT_FORMAT = "pgfuzz-native-rhs-evidence-v1"
PREFIX = "query_spec.root."
TRACE = "select_query/ast/query_spec/depth=0/"
LIMIT_FORMS = {"limit", "limit_offset", "offset_rows", "fetch_only", "offset_fetch",
               "fetch_with_ties"}
KNOWN_FORMS = {PREFIX + "where.omitted", PREFIX + "where.included"} | {
    PREFIX + "limit." + form for form in LIMIT_FORMS}


def reviewed_shapes(source_id):
    # Second, small structural invariant: a proof cannot be edited to point
    # to an unrelated (but otherwise valid) official alternative.
    og = source_id == "og-sql"
    limit = ("limit_clause", ("LIMIT", "select_limit_value"))
    offset = ("offset_clause", ("OFFSET", "select_offset_value"))
    offset_rows = ("offset_clause", ("OFFSET", "select_offset_value2" if og else
                                     "select_fetch_first_value", "row_or_rows"))
    fetch = ("limit_clause", ("FETCH", "first_or_next",
                             "opt_select_fetch_first_value" if og else
                             "select_fetch_first_value", "row_or_rows", "ONLY"))
    limit_value = ("select_limit_value", ("a_expr",))
    single_limit = ("select_limit", ("limit_clause",))
    forms = {
        "where.included": {("where_clause", ("WHERE", "a_expr"))},
        "where.omitted": {("where_clause", ())},
        "limit.limit": {single_limit, limit, limit_value},
        "limit.limit_offset": {("select_limit", ("limit_clause", "offset_clause")),
                               limit, limit_value, offset,
                               ("select_offset_value", ("a_expr",))},
        "limit.offset_rows": {("select_limit", ("offset_clause",)), offset_rows},
        "limit.fetch_only": {single_limit, fetch},
        "limit.offset_fetch": {("select_limit", ("offset_clause", "limit_clause")),
                               offset_rows, fetch},
    }
    if not og:
        forms["limit.fetch_with_ties"] = {
            single_limit, ("limit_clause", ("FETCH", "first_or_next",
                                           "select_fetch_first_value", "row_or_rows",
                                           "WITH", "TIES"))}
    return {PREFIX + k: v for k, v in forms.items()}


def validate_mapping(source, mapping):
    if mapping["inventory_sha256"] != source["inventory_sha256"]:
        raise GrammarError("mapping references a different inventory revision")
    official = {row["id"]: row for row in source["alternatives"]}
    result = {}
    shapes = reviewed_shapes(source["id"])
    if set(mapping["proofs"]) != set(shapes):
        raise GrammarError("missing, unknown or unsupported reviewed proof set")
    for proof, expected in mapping["proofs"].items():
        if proof not in KNOWN_FORMS or not expected:
            raise GrammarError(f"unsupported or empty reviewed proof: {proof}")
        ids = set()
        for row in expected:
            actual = official.get(row["id"])
            if actual is None or any(actual[key] != row[key] for key in ("rule", "rhs")):
                raise GrammarError(f"mapped RHS missing or changed: {row['id']}")
            if row["id"] in ids:
                raise GrammarError("duplicate mapping ID for a proof")
            ids.add(row["id"])
        if {(r["rule"], tuple(r["rhs"])) for r in expected} != shapes[proof]:
            raise GrammarError(f"proof targets wrong reviewed RHS shape: {proof}")
        result[proof] = ids
    return result, official


def validate_query(row):
    if type(row.get("executed")) is not bool or type(row.get("result_checked")) is not bool:
        raise GrammarError("missing explicit executed/result_checked fields")
    if not isinstance(row.get("status"), str) or not isinstance(row.get("sql"), str):
        raise GrammarError("missing statement status or SQL")
    if (row["status"] in {"parser_ok", "parser_error", "skipped"} and row["executed"]) or (
            row["result_checked"] and not row["executed"]):
        raise GrammarError("contradictory statement execution evidence")
    forms = row.get("native_rhs_forms")
    selected = row.get("syntax_selected")
    if not isinstance(forms, list) or not isinstance(selected, list) or any(
            not isinstance(s, str) for s in forms + selected):
        raise GrammarError("missing native RHS/decision trace; old receipts are NOT_MEASURED")
    if len(set(forms)) != len(forms) or any(x not in KNOWN_FORMS for x in forms):
        raise GrammarError("invalid/duplicate rendered RHS proof")
    if not forms:
        return forms
    if row.get("family") != "select_query" or not row["sql"].strip():
        raise GrammarError("root query_spec proof attached to wrong statement family")
    where = [x for x in forms if x.startswith(PREFIX + "where.")]
    limits = [x for x in forms if x.startswith(PREFIX + "limit.")]
    if len(where) != 1 or len(limits) > 1:
        raise GrammarError("contradictory/missing root query_spec forms")
    if TRACE + "where/" + where[0].rsplit(".", 1)[1] not in selected:
        raise GrammarError("render/AST WHERE decision trace disagreement")
    if limits:
        form = limits[0].rsplit(".", 1)[1]
        if TRACE + "limit/included" not in selected or TRACE + "limit_form/" + form not in selected:
            raise GrammarError("render/AST LIMIT decision trace disagreement")
    return forms


def mode_compatible(source_id, summary):
    db = summary["database"]
    banner = db["server_banner"].lower()
    dialect = summary["dialect"]
    mode = db["compatible_mode"].lower()
    # Source snapshots are reference grammar versions, not authenticated server
    # build commits. Require the matching vendor/mode for live-context counts
    # and keep actual parser reductions unmeasured regardless of banner.
    if source_id == "pg-sql":
        return (dialect == "postgres" and "postgresql" in banner and
                not any(x in banner for x in ("ivorysql", "opengauss", "gaussdb")))
    if source_id == "ivory-pg-sql":
        return dialect == "postgres" and "ivorysql" in banner and mode == "pg"
    if source_id == "ivory-ora-sql":
        return dialect == "ivory-oracle" and "ivorysql" in banner and mode == "oracle"
    if source_id == "og-sql":
        # A private GaussDB build does not establish the upstream source lineage.
        return dialect == "opengauss" and "opengauss" in banner and "gaussdb" not in banner
    return False


def aggregate(source, mapping, summary, rows):
    mapped, official = validate_mapping(source, mapping)
    if summary.get("format") != "sqlsmith-run-report-v1" or not summary.get("version"):
        raise GrammarError("unsupported or incomplete run summary")
    counts = summary["counts"]
    all_counts = Counter()
    seen_index = set()
    evidence = {}
    unsupported = Counter()
    matching_mode = mode_compatible(source["id"], summary)
    for row in rows:
        forms = validate_query(row)
        idx = row.get("index")
        if type(idx) is not int or idx in seen_index or idx <= 0:
            raise GrammarError("duplicate or invalid query index")
        seen_index.add(idx)
        all_counts["generated"] += 1
        if row["status"] == "parser_ok":
            all_counts["local_parser_ok"] += 1
        if row["executed"]:
            all_counts["executed"] += 1
            if row["status"] == "ok":
                all_counts["ok"] += 1
            if row["result_checked"]:
                all_counts["result_checked"] += 1
        touched = set()
        for form in forms:
            if form in mapped:
                touched.update(mapped[form])
            else:
                unsupported[form] += 1
        for alt_id in touched:
            hit = evidence.setdefault(alt_id, Counter())
            hit["generated"] += 1
            # Status here belongs to the entire statement, not the RHS itself.
            if row["executed"] and matching_mode:
                hit["live_attempted_context"] += 1
                if row["status"] == "ok":
                    hit["live_ok_context"] += 1
                if row["result_checked"] and row["status"] in {"ok", "result_mismatch"}:
                    hit["checked_context"] += 1
                    if row["status"] == "ok":
                        hit["matched_context"] += 1
            if row["status"] == "parser_ok":
                hit["local_parser_ok_context"] += 1
    for key in ("generated", "executed", "ok", "result_checked"):
        if type(counts.get(key)) is not int or counts[key] != all_counts[key]:
            raise GrammarError(f"run summary/query evidence mismatch: {key}")
    mapped_ids = set().union(*mapped.values()) if mapped else set()
    live_measured = matching_mode and all_counts["executed"] > 0
    local_parser_measured = all_counts["local_parser_ok"] > 0
    dimensions = {"generated": True, "live_attempted_context": live_measured,
                  "live_ok_context": live_measured, "checked_context": live_measured,
                  "matched_context": live_measured,
                  "local_parser_ok_context": local_parser_measured}
    result = []
    for alt_id, row in official.items():
        hits = evidence.get(alt_id, {})
        result.append({"id": alt_id, "rule": row["rule"], "rhs": row["rhs"],
                       "mapping_status": "MAPPED" if alt_id in mapped_ids else "UNMAPPED",
                       **{key: (int(hits.get(key, 0)) if alt_id in mapped_ids and observed else None)
                          for key, observed in dimensions.items()},
                       "actual_parser_reduction": "NOT_MEASURED",
                       "independent_rhs_behavior": "NOT_MEASURED"})
    return {"format": REPORT_FORMAT, "source_id": source["id"],
            "source_commit": source["commit"], "source_sha256": source["sha256"],
            "inventory_sha256": source["inventory_sha256"],
            "run_version": summary["version"], "run_id": summary.get("run_id", ""),
            "denominator_alternatives": len(official), "mapped_alternatives": len(mapped_ids),
            "unmapped_alternatives": len(official) - len(mapped_ids),
            "generated_reference_alternatives": sum(x["generated"] > 0 for x in result
                                                     if x["mapping_status"] == "MAPPED"),
            "live_context_status": ("MATCHING_MODE_EVIDENCE" if live_measured else "NOT_MEASURED"),
            "local_parser_ok_context_status": ("OBSERVED" if local_parser_measured else "NOT_MEASURED"),
            "source_mode_compatible": matching_mode, "reference_only": True,
            "actual_parser_reductions_status": "NOT_MEASURED",
            "independent_rhs_behavior_status": "NOT_MEASURED",
            "unsupported_native_proof_counts": dict(unsupported),
            "alternatives": result}


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lock", type=Path, required=True)
    parser.add_argument("--source-dir", type=Path, required=True)
    parser.add_argument("--source-id", required=True)
    parser.add_argument("--mapping", type=Path, required=True)
    parser.add_argument("--summary", type=Path, required=True)
    parser.add_argument("--queries", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        lock = read_json(args.lock)
        mappings = read_json(args.mapping)
        if lock["format"] != FORMAT or mappings["format"] != MAP_FORMAT:
            raise GrammarError("unsupported source lock or mapping format")
        sources = [x for x in lock["sources"] if x["id"] == args.source_id]
        maps = [x for x in mappings["sources"] if x["source_id"] == args.source_id]
        if len(sources) != 1 or len(maps) != 1:
            raise GrammarError("source/mapping missing or ambiguous; unmapped sources are NOT_MEASURED")
        source = inventory(sources[0], args.source_dir)
        summary_bytes = args.summary.read_bytes()
        query_bytes = args.queries.read_bytes()
        summary = json.loads(summary_bytes)
        rows = [json.loads(line) for line in query_bytes.decode("utf-8").splitlines()]
        result = aggregate(source, maps[0], summary, rows)
        result["summary_sha256"] = hashlib.sha256(summary_bytes).hexdigest()
        result["queries_sha256"] = hashlib.sha256(query_bytes).hexdigest()
        with args.out.open("x", encoding="utf-8") as out:
            json.dump(result, out, ensure_ascii=False, sort_keys=True)
            out.write("\n")
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
        parser.exit(1, f"native RHS evidence failed: {exc}\n")


if __name__ == "__main__":
    main()
