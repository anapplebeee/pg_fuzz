#!/usr/bin/env python3
"""Generate typed SQL with SQLsmith, run its limited NULL suite locally, and check exact rows."""
import argparse
import hashlib
import itertools
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ITEMS = [(1, 0, None), (2, 3, 10), (3, 7, 10), (4, 3, 20), (5, None, 30)]
BUCKETS = [(10, 3), (30, 7), (40, 0)]
FIXTURES = {"baseline": (ITEMS, BUCKETS),
            "duplicate-null": (ITEMS, [(10, 3), (10, 3), (20, 7), (None, 7), (40, 0)]),
            "empty-items": ([], BUCKETS), "empty-buckets": (ITEMS, [])}
FAMILIES = ("nullif_projection", "nullif_filter")


def locked_sql(family, n):
    # Closed whitelist, not an alternate generator: execute only the text returned
    # by the native binary after matching this finite reviewed SQL vocabulary.
    t = (0, 3, 7)[n % 3]
    if family == FAMILIES[0]:
        args = f"i.score, {t}" if n < 3 else f"{t}, i.score"
        return f"SELECT i.id, NULLIF({args}) FROM sample_items AS i ORDER BY i.id NULLS LAST;"
    op = "IS NULL" if n < 3 else "= b.weight"
    return (f"SELECT b.bucket, b.weight FROM sample_buckets AS b WHERE (NULLIF(b.weight, {t}) {op}) "
            "ORDER BY b.bucket NULLS LAST;")


def oracle(key):
    fixture, family, n = key
    items, buckets = FIXTURES[fixture]
    t = (0, 3, 7)[n % 3]
    if family == FAMILIES[0]:
        return [[i, None if score == t else (score if n < 3 else t)] for i, score, _ in items]
    kept = [[k, w] for k, w in buckets if ((w is None or w == t) if n < 3 else (w is not None and w != t))]
    return sorted(kept, key=lambda x: (x[0] is None, x[0]))


def validate_generated(report, profile, seed):
    cases = report["doing_test"]["cases"]
    if (report.get("suite"), report.get("profile"), report.get("seed"), report["post_test"]["status"]) != (
        "null-branches", profile, seed, "PASS"
    ):
        raise ValueError("invalid generation receipt")
    univ = set(itertools.product(FIXTURES, FAMILIES, range(6)))
    keys = []
    for c in cases:
        key = c["fixture"], c["family"], c["variant"]
        if type(key[2]) is not int or key not in univ or key in keys:
            raise ValueError("unregistered or duplicate trial")
        if c["sql"] != locked_sql(*key[1:]):
            raise ValueError("unrecognized SQL: nothing submitted")
        keys.append(key)
    if (seed is None and set(keys) != univ) or (seed is not None and len(keys) != 1):
        raise ValueError("incomplete enumeration")
    return keys


def inserts(name, rows):
    if not rows:
        return []
    tuples = ["(" + ",".join("NULL" if x is None else str(x) for x in r) + ")" for r in rows]
    return ["INSERT INTO " + name + " VALUES " + ",".join(tuples) + ";"]


def batch(keys, cases, profile):
    lines = ["BEGIN;"]
    if profile == "ivory-oracle":
        lines += ["SET LOCAL ivorysql.compatible_mode TO oracle;"]
    lines += ["SET LOCAL search_path = pg_catalog, pg_temp;",
              "COPY (SELECT 'NG:VERSION:' || version()) TO STDOUT;"]
    if profile == "ivory-oracle":
        lines += ["COPY (SELECT 'NG:MODE:' || current_setting('ivorysql.compatible_mode')) TO STDOUT;"]
    lines += ["CREATE TEMP TABLE sample_items (id int4, score int4, bucket int4);",
              "CREATE TEMP TABLE sample_buckets (bucket int4, weight int4);"]
    last = None
    for index, ((fixture, _, _), c) in enumerate(zip(keys, cases)):
        if last != fixture:
            items, buckets = FIXTURES[fixture]
            lines += ["TRUNCATE sample_items, sample_buckets;"] + inserts("sample_items", items) + inserts("sample_buckets", buckets)
            last = fixture
        lines += [f"COPY (SELECT 'NG:BEGIN:{index}') TO STDOUT;",
                  "COPY (" + c["sql"][:-1] + ") TO STDOUT;",
                  f"COPY (SELECT 'NG:END:{index}') TO STDOUT;"]
    return "\n".join(lines + ["ROLLBACK;", "COPY (SELECT 'NG:DONE') TO STDOUT;", ""])


def check(raw, keys, profile):
    # --single can exit zero even after a statement error: markers, count,
    # ordering, metadata and diagnostics must all match, not just the exit.
    if re.search(r'\b(?:ERROR|FATAL|PANIC):', raw):
        raise ValueError("database diagnostic: " + next(x for x in raw.splitlines() if re.search(r'\b(?:ERROR|FATAL|PANIC):', x)))
    lines = [re.sub(r'^(?:backend> )+', '', line).strip("\r") for line in raw.splitlines()]
    version = [x[11:] for x in lines if x.startswith("NG:VERSION:")]
    if len(version) != 1 or (profile == "postgres" and not re.match(r"PostgreSQL 16\.", version[0])):
        raise ValueError("missing or unexpected engine version: " + repr(version))
    if profile == "ivory-oracle" and ("IvorySQL 6.0" not in version[0] or lines.count("NG:MODE:oracle") != 1):
        raise ValueError("IvorySQL version or Oracle mode not proven: " + repr(version))
    rows = {}
    at = 0
    current = None
    done = False
    for line in lines:
        if line.startswith(("NG:VERSION:", "NG:MODE:")):
            continue
        if line.startswith("NG:BEGIN:"):
            if done or current is not None or at >= len(keys) or line != f"NG:BEGIN:{at}":
                raise ValueError("unexpected begin marker")
            current = []
        elif line.startswith("NG:END:"):
            if current is None or line != f"NG:END:{at}":
                raise ValueError("unexpected end marker")
            rows[keys[at]] = current
            current = None
            at += 1
        elif line == "NG:DONE":
            if current is not None or at != len(keys) or done:
                raise ValueError("incomplete/duplicate completion")
            done = True
        elif current is not None and line:
            cells = line.split("\t")
            if len(cells) != 2 or any(x != r"\N" and not re.fullmatch(r"-?[0-9]+", x) for x in cells):
                raise ValueError("unexpected result row: " + repr(line))
            current.append([None if x == r"\N" else int(x) for x in cells])
        elif line.startswith("NG:"):
            raise ValueError("unknown marker")
    if not done or set(rows) != set(keys):
        raise ValueError("incomplete result receipt")
    differences = [{"case": key, "expected": oracle(key), "actual": rows[key]} for key in keys if rows[key] != oracle(key)]
    return {"engine": version[0], "actual_rows_checked": sum(len(value) for value in rows.values()),
            "cases_checked": len(keys), "cases_matched": len(keys) - len(differences),
            "differences": differences, "assessment": "MISMATCH" if differences else "PASS"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sqlsmith", required=True, type=Path)
    parser.add_argument("--bindir", required=True, type=Path, help="trusted local PG16 or IvorySQL 6.0 installation; no DSN")
    parser.add_argument("--profile", required=True, choices=["postgres", "ivory-oracle"])
    parser.add_argument("--seed", type=int, help="one generated trial; default enumerates all twelve variants on four fixtures")
    parser.add_argument("--evidence", type=Path, help="new directory for immutable run artifacts")
    args = parser.parse_args()
    evidence = args.evidence
    if evidence:
        evidence.mkdir(mode=0o700, exist_ok=False)
    result = {"assessment": "ERROR", "generator_exit": None, "initdb_exit": None, "backend_exit": None,
              "profile": args.profile, "seed": args.seed, "grammar_production_coverage": None}
    try:
        gen = subprocess.run([args.sqlsmith.resolve(), "--offline-select", "--pipeline", "--null-branches",
                              "--profile=" + args.profile, "--all" if args.seed is None else "--seed=" + str(args.seed)],
                             capture_output=True, timeout=15)
        result["generator_exit"] = gen.returncode
        gen.check_returncode()
        report = json.loads(gen.stdout)
        keys = validate_generated(report, args.profile, args.seed)
        sql = batch(keys, report["doing_test"]["cases"], args.profile).encode()
        result.update(variants_generated=len(set(k[1:] for k in keys)), trials_planned=len(keys),
                      sql_sha256=hashlib.sha256(sql).hexdigest())
        if evidence:
            (evidence / "generator.json").write_bytes(gen.stdout)
            (evidence / "plan.sql").write_bytes(sql)
        bins = args.bindir.resolve()
        env = {"PATH": os.defpath, "LC_ALL": "C", "TZ": "UTC"}
        with tempfile.TemporaryDirectory(prefix="sqlsmith-nulls-") as scratch:
            data = Path(scratch) / "db"
            ivory = args.profile == "ivory-oracle"
            cmd = [bins / "initdb", "-D", data, "--no-locale", "--encoding=UTF8", "--no-sync",
                   "--auth-local=peer", "--auth-host=reject"] + (["-m", "oracle"] if ivory else [])
            db = subprocess.run(cmd, env=env, cwd=scratch, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
            result["initdb_exit"] = db.returncode
            if db.returncode:
                raise ValueError("initdb failed: " + db.stdout[-1200:].decode(errors="replace"))
            native = subprocess.run([bins/"postgres", "--single", "-D", data, "-c", "statement_timeout=5000",
                                     "ivorysql" if ivory else "postgres"], input=sql,
                                    cwd=scratch, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
            result["backend_exit"] = native.returncode
            if evidence:
                (evidence / "backend.out").write_bytes(native.stdout)
            native.check_returncode()
            result.update(check(native.stdout.decode(), keys, args.profile))
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as exc:
        result["error"] = str(exc)
    result["exit_code"] = int(result["assessment"] != "PASS")
    rendered = json.dumps(result, indent=2, ensure_ascii=False) + "\n"
    if evidence:
        (evidence / "report.json").write_text(rendered, encoding="utf-8")
    sys.stdout.write(rendered)
    return result["exit_code"]


if __name__ == "__main__":
    sys.exit(main())
