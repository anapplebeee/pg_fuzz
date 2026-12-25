#!/usr/bin/env python3
"""Differential value checker: generated Oracle SQL on IvorySQL vs real Oracle.

The checker consumes JSONL records produced by ``sqlsmith --evidence-dir``
(or plain JSONL records with at least ``sql`` and ``family`` fields).  By
default it keeps every generated family, including DDL, PL/SQL blocks and
non-SELECT statements, cleans generated objects on both engines, executes the
statements on Oracle and IvorySQL, and compares returned values/outcomes.
``--read-only`` restores the legacy single-statement deterministic SELECT/WITH
mode.  It is intentionally independent of SQLsmith's generated CASE
self-checks: it compares the values returned by Oracle and IvorySQL directly.

Oracle is driven through SQL*Plus's CSV markup in one batch session, while
IvorySQL is driven through psql's CSV mode.  The Oracle connection/container
wrapper is supplied by the caller through ``--oracle-cmd`` so credentials stay
out of the repository, for example::

    --oracle-cmd "sqlplus -S -L user/password@//host:1521/service"

Inside a container this can be a small executable wrapper which runs
``docker exec -i ... sqlplus ...`` and reads SQL from stdin.

Exit status is 0 unless ``--fail-on-mismatch`` is passed and a value or
outcome mismatch is found.
"""

from __future__ import annotations

import argparse
import csv
import datetime as _dt
import decimal
import io
import json
import os
import random
import re
import shlex
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Optional, Sequence


FORMAT = "sqlsmith-oracle-diff-v1"
NULL_MARKER = "@NULL@"
ORACLE_MARKER = "@@@SQLSMITH_Q_{}@@@"
MARKER_RE = re.compile(r"^@@@SQLSMITH_Q_(\d+)@@@\s*$", re.MULTILINE)
ORACLE_ERROR_RE = re.compile(
    r"^(?:ERROR at line \d+:|ORA-\d{5}:|SP2-\d{4}:|LRM-\d{4}:)", re.MULTILINE
)

# Only these generated families are read-only and deterministic by design.
# Generic SQL-shape filtering below still applies to each individual query.
DEFAULT_FAMILIES = {
    "oracle_dual_select",
    "oracle_pkg_diag_func",
    "oracle_pkg_raw_func",
    "oracle_func_conversion",
    "oracle_func_datetime_tz",
    "oracle_func_regexp_conditional",
    "oracle_sys_function_matrix",
    "oracle_func_sys_extra",
    "oracle_outer_join",
    "oracle_connect_by",
    "oracle_minus",
    "oracle_pivot",
    "oracle_keep_dense_rank",
    "oracle_xmlagg_getclobval",
    "oracle_utl_raw_cast_varchar2",
    "oracle_builtin_function_matrix",
    "oracle_expr_selfcheck",
    "oracle_structured_query",
    "builtin_edge",
}

VOLATILE_RE = re.compile(
    r"(?is)\b(?:sysdate|systimestamp|current_date|current_timestamp|"
    r"current_time|localtimestamp|localtime|dbms_random|user|uid|"
    r"sessiontimezone|dbtimezone|sys_context|"
    r"pg_catalog|information_schema)\b|"
    r"\bpg_[a-z0-9_]+\b|"
    r"\bdbms_utility\s*\.\s*format_call_stack\b"
)
READONLY_START_RE = re.compile(r"(?is)^\s*(?:select|with)\b")
NUMERIC_RE = re.compile(
    r"^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$"
)
DATETIME_RE = re.compile(
    r"^(\d{4})-(\d{2})-(\d{2})"
    r"(?:[ T](\d{2}):(\d{2}):(\d{2})(?:\.(\d+))?)?"
    r"(?:\s*(Z|[+-]\d{2}(?::?\d{2})?))?$"
)
HEX_RE = re.compile(r"^(?:\\x)?[0-9a-fA-F]+$")

# Curated edge-input queries which exercise the same boundary values as the
# generator and guarantee they are compared even if random generation misses
# a particular branch.
BUILTIN_EDGE_CASES = [
    ("edge_numeric_boundaries",
     "select 2147483647, -2147483648, 9223372036854775807, "
     "-9223372036854775808 from dual"),
    ("edge_numeric_precision",
     "select 123456789012345678901234567890, 0.000001, 1e10, -1e-5, "
     "1.2300 from dual"),
    ("edge_numeric_to_number",
     "select to_number('123456789012345678901234567890'), "
     "to_number('999999999999999999999999.99'), to_number('-1e-5') from dual"),
    ("edge_string_empty_space",
     "select length(''), length(' '), vsize('  spaced  '), "
     "length(cast('' as varchar2(100))) from dual"),
    ("edge_string_quotes_unicode",
     "select 'it''s', 'a''b''c', '中文测试', 'αβγ', 'emoji😀', 'a,b;c' "
     "from dual"),
    ("edge_string_functions",
     "select upper('aBc'), lower('ABC'), substr('中文测试', 2, 2), "
     "instr('a,b;c', ';'), nvl('', 'fallback') from dual"),
    ("edge_null_functions",
     "select nvl(cast(null as integer), -2147483648), "
     "nvl2(cast(null as integer), 'a', 'b'), decode(null, 0, 'a', 'z'), "
     "nullif(5, 5) from dual"),
    ("edge_regexp",
     "select regexp_count('abc123', '[0-9]'), "
     "regexp_replace('abc123', '[0-9]', 'X'), "
     "regexp_substr('mail42', '[0-9]+'), "
     "regexp_instr('mail42', '[0-9]+') from dual"),
    ("edge_byte_semantics",
     "select instrb('中文abc', 'a'), substrb('中文abc', 7, 3) from dual"),
    ("edge_date_conversion",
     "select to_char(to_date('0001-01-01', 'YYYY-MM-DD'), 'YYYY-MM-DD'), "
     "to_char(to_date('2000-02-29', 'YYYY-MM-DD'), 'YYYY-MM-DD'), "
     "to_char(to_date('9999-12-31', 'YYYY-MM-DD'), 'YYYY-MM-DD') from dual"),
    ("edge_date_arithmetic",
     "select to_char(add_months(date '2024-02-29', 1), 'YYYY-MM-DD'), "
     "to_char(add_months(date '2024-01-31', 1), 'YYYY-MM-DD'), "
     "to_char(next_day(date '2024-12-31', 'MONDAY'), 'YYYY-MM-DD') from dual"),
    ("edge_timestamp",
     "select to_char(trunc(timestamp '2024-02-29 23:59:59.123456'), "
     "'YYYY-MM-DD HH24:MI:SS'), "
     "to_char(to_timestamp('0001-01-01 00:00:00', 'YYYY-MM-DD HH24:MI:SS'), "
     "'YYYY-MM-DD HH24:MI:SS') from dual"),
    ("edge_extract",
     "select extract(year from date '9999-12-31'), "
     "extract(month from date '0001-01-01'), "
     "extract(day from date '2000-02-29') from dual"),
    ("edge_xml",
     "select extractvalue(xmltype('<a><b>1</b></a>'), '/a/b') from dual"),
    ("edge_raw",
     "select length(utl_raw.cast_to_raw('中文测试')) from dual"),
    ("edge_cte_union_order",
     "with q(x, s) as (select -2147483648, 'b' from dual union all "
     "select 2147483647, 'a' from dual union all "
     "select 0, 'a' from dual) "
     "select x, s from q order by x, s fetch first 2 rows only"),
    ("edge_dense_rank",
     "select x, dense_rank() over(order by s) rnk from "
     "(select 2 x, 'b' s from dual union all select 1, 'a' from dual "
     "union all select 3, 'a' from dual) q order by rnk, x"),
    ("edge_listagg",
     "select listagg(s, ',') within group(order by x) from "
     "(select 3 x, 'c' s from dual union all select 1, 'a' from dual "
     "union all select 2, 'b' from dual) q"),
]


@dataclass
class QueryCase:
    index: int
    family: str
    sql: str
    result_checked: bool = False
    source_status: str = ""


@dataclass
class ExecResult:
    ok: bool
    rows: list[list[Optional[str]]] = field(default_factory=list)
    error: str = ""


@dataclass
class DiffRecord:
    case: QueryCase
    status: str
    detail: str
    oracle: ExecResult
    ivory: ExecResult

    def to_json(self) -> dict:
        def preview(result: ExecResult) -> dict:
            out = {
                "ok": result.ok,
                "error": result.error[:1000],
                "row_count": len(result.rows) if result.ok else None,
            }
            if result.ok:
                out["rows"] = [
                    [None if v is None else v[:300] for v in row]
                    for row in result.rows[:10]
                ]
                if len(result.rows) > 10:
                    out["truncated_rows"] = len(result.rows) - 10
            return out
        return {
            "index": self.case.index,
            "family": self.case.family,
            "status": self.status,
            "detail": self.detail,
            "result_checked": self.case.result_checked,
            "source_status": self.case.source_status,
            "sql": self.case.sql,
            "oracle": preview(self.oracle),
            "ivory": preview(self.ivory),
        }


def _strip_trailing_semicolon(sql: str) -> str:
    s = sql.strip()
    while s.endswith(";"):
        s = s[:-1].rstrip()
    return s


def _has_semicolon_outside_strings(sql: str) -> bool:
    in_quote = False
    i = 0
    while i < len(sql):
        c = sql[i]
        if c == "'":
            if in_quote and i + 1 < len(sql) and sql[i + 1] == "'":
                i += 2
                continue
            in_quote = not in_quote
        elif c == ";" and not in_quote:
            return True
        i += 1
    return False


def is_candidate_sql(sql: str) -> bool:
    s = _strip_trailing_semicolon(sql)
    if not READONLY_START_RE.match(s):
        return False
    if _has_semicolon_outside_strings(s):
        return False
    if VOLATILE_RE.search(s):
        return False
    return True


NONSELECT_START_RE = re.compile(
    r"(?is)^\s*(?:create|alter|drop|insert|update|delete|merge|call|truncate|"
    r"declare|begin|commit|rollback)\b"
)


def is_nonselect_candidate_sql(sql: str) -> bool:
    """Return True for generated DDL/PLSQL/multi-statement Oracle cases.

    Unlike ``is_candidate_sql`` this does not require a deterministic read-only
    SELECT: packages, functions, anonymous blocks and DDL chains are exactly
    the families whose IvorySQL/Oracle behavior must be compared directly.
    """
    s = sql.strip()
    if not s or is_candidate_sql(s):
        return False
    if VOLATILE_RE.search(s) and not NONSELECT_START_RE.match(s):
        return False
    if NONSELECT_START_RE.match(s):
        return True
    # A compound statement starting with SELECT/WITH (e.g. assertion followed
    # by setup statements) is executable as a batch too.
    return bool(READONLY_START_RE.match(s)
                and _has_semicolon_outside_strings(s))


PLSQL_START_RE = re.compile(
    r"(?is)^(?:declare|begin)\b|"
    r"^create\s+(?:or\s+replace\s+)?"
    r"(?:function|procedure|package(?:\s+body)?|trigger|type(?:\s+body)?)\b"
)


def is_plsql_start(sql: str) -> bool:
    return bool(PLSQL_START_RE.match(sql.lstrip()))


def _looks_like_plsql_end(sql: str) -> bool:
    words = re.findall(r"[A-Za-z_][A-Za-z0-9_$#]*", sql)
    if not words:
        return False
    if words[-1].lower() == "end":
        return True
    return len(words) >= 2 and words[-2].lower() == "end"


def split_oracle_statements(sql: str) -> list[str]:
    """Split a generated SQL batch at top-level semicolons.

    This mirrors the SQL*Plus splitter validated against Oracle 21c: package
    specs/bodies, type specs/bodies, anonymous blocks and routines stay whole
    and are terminated with ``/`` by the Oracle script builder.
    """
    top_words = {
        "select", "with", "create", "alter", "drop", "insert", "update",
        "delete", "merge", "call", "truncate", "declare", "begin", "commit",
        "rollback", "set", "grant", "revoke", "explain", "lock",
    }
    parts: list[str] = []
    start = 0
    in_quote = False
    i = 0
    n = len(sql)
    while i < n:
        c = sql[i]
        if in_quote:
            if c == "'":
                if i + 1 < n and sql[i + 1] == "'":
                    i += 2
                    continue
                in_quote = False
        else:
            if c == "'":
                in_quote = True
            elif c == ";":
                cur = sql[start:i].strip()
                rest = sql[i + 1:].lstrip()
                if not cur:
                    start = i + 1
                    i += 1
                    continue
                do_split = True
                if is_plsql_start(cur) and rest:
                    m = re.match(r"([A-Za-z_]+)", rest)
                    nxt = m.group(1).lower() if m else ""
                    is_decl_head = cur.lstrip().lower().startswith("declare")
                    is_type_spec = bool(re.match(
                        r"^create\s+(?:or\s+replace\s+)?type\s+(?!body\b)",
                        cur.lstrip().lower()))
                    if is_decl_head and nxt == "begin":
                        do_split = False
                    elif is_type_spec:
                        do_split = True
                    elif nxt == "begin":
                        do_split = False
                    elif nxt in top_words and _looks_like_plsql_end(cur):
                        do_split = True
                    else:
                        do_split = False
                if do_split:
                    parts.append(cur)
                    start = i + 1
        i += 1
    tail = sql[start:].strip()
    if tail:
        parts.append(tail)
    return parts


ORACLE_CLEANUP_BLOCK = """begin
for r in (select object_name, object_type from user_objects where object_type in ('TABLE','VIEW','SEQUENCE','PACKAGE','PACKAGE BODY','PROCEDURE','FUNCTION','TYPE','TYPE BODY','SYNONYM')) loop
  begin execute immediate 'drop ' || case r.object_type when 'PACKAGE BODY' then 'package body' when 'TYPE BODY' then 'type body' else lower(r.object_type) end || ' ' || r.object_name || case r.object_type when 'TYPE' then ' force' else '' end; exception when others then null; end;
end loop;
end;"""

IVORY_CLEANUP_SQL = """DO $clean$
DECLARE r record;
BEGIN
  FOR r IN SELECT pkgname FROM pg_package WHERE pkgname LIKE 'sqlsmith_%' LOOP
    EXECUTE format('DROP PACKAGE %I', r.pkgname);
  END LOOP;
  FOR r IN SELECT relname, relkind FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=current_schema() AND relname LIKE 'sqlsmith_%' LOOP
    EXECUTE format('DROP %s IF EXISTS %I CASCADE', CASE r.relkind WHEN 'v' THEN 'VIEW' WHEN 'S' THEN 'SEQUENCE' WHEN 'r' THEN 'TABLE' ELSE 'TABLE' END, r.relname);
  END LOOP;
  FOR r IN SELECT typname FROM pg_type t JOIN pg_namespace n ON n.oid=t.typnamespace WHERE n.nspname=current_schema() AND typname LIKE 'sqlsmith_%' LOOP
    EXECUTE format('DROP TYPE IF EXISTS %I CASCADE', r.typname);
  END LOOP;
  FOR r IN SELECT p.oid::regprocedure::text AS sig FROM pg_proc p JOIN pg_namespace n ON n.oid=p.pronamespace WHERE n.nspname=current_schema() AND proname LIKE 'sqlsmith_%' LOOP
    EXECUTE format('DROP ROUTINE IF EXISTS %s CASCADE', r.sig);
  END LOOP;
END $clean$;"""


def has_top_level_order_by(sql: str) -> bool:
    """Return True when the outer query has an ORDER BY clause."""
    depth = 0
    in_quote = False
    words: list[tuple[int, str]] = []
    i = 0
    while i < len(sql):
        c = sql[i]
        if in_quote:
            if c == "'":
                if i + 1 < len(sql) and sql[i + 1] == "'":
                    i += 2
                    continue
                in_quote = False
            i += 1
            continue
        if c == "'":
            in_quote = True
            i += 1
            continue
        if c == "(":
            depth += 1
            i += 1
            continue
        if c == ")":
            depth = max(0, depth - 1)
            i += 1
            continue
        if c.isalpha() or c == "_":
            j = i
            while j < len(sql) and (sql[j].isalnum() or sql[j] == "_"):
                j += 1
            if depth == 0:
                words.append((i, sql[i:j].lower()))
            i = j
            continue
        i += 1
    for k in range(len(words) - 1):
        if words[k][1] == "order" and words[k + 1][1] == "by":
            # Reject ORDER BY inside common aggregate clauses if somehow
            # tokenized at depth 0 (WITHIN GROUP is parenthesized, so this is
            # mostly defensive).
            prefix = [w for _, w in words[:k]]
            if prefix and prefix[-1] in ("group", "within"):
                continue
            return True
    return False


def _wrap_sql_for_sqlplus(sql: str, width: int = 1000) -> str:
    """Insert line breaks outside quoted literals for long SQL*Plus input."""
    if len(sql) <= width:
        return sql
    out: list[str] = []
    line_len = 0
    in_quote = False
    i = 0
    while i < len(sql):
        c = sql[i]
        if c == "'":
            if in_quote and i + 1 < len(sql) and sql[i + 1] == "'":
                out.append("''")
                line_len += 2
                i += 2
                continue
            in_quote = not in_quote
            out.append(c)
            line_len += 1
            i += 1
            continue
        if c == " " and not in_quote and line_len >= width:
            out.append("\n")
            line_len = 0
            i += 1
            continue
        out.append(c)
        line_len += 1
        i += 1
    return "".join(out)


def resolve_queries_file(path: str) -> Path:
    p = Path(path)
    if p.is_file():
        return p
    if not p.is_dir():
        raise FileNotFoundError(path)
    direct = p / "queries.jsonl"
    if direct.is_file():
        return direct
    runs = sorted(p.glob("run-*/queries.jsonl"))
    if not runs:
        raise FileNotFoundError(f"no queries.jsonl under {p}")
    return runs[-1]


def load_cases(paths: Sequence[str], families: Optional[set[str]],
               max_queries: int, seed: int,
               include_builtin: bool,
               include_nonselect: bool = False) -> list[QueryCase]:
    raw: list[QueryCase] = []
    seen_sql: set[str] = set()
    for path in paths:
        qfile = resolve_queries_file(path)
        with qfile.open("r", encoding="utf-8") as handle:
            for line in handle:
                line = line.strip()
                if not line:
                    continue
                try:
                    rec = json.loads(line)
                except json.JSONDecodeError:
                    continue
                family = str(rec.get("family", ""))
                if families is not None and family not in families:
                    continue
                sql = _strip_trailing_semicolon(str(rec.get("sql", "")))
                if not sql or sql in seen_sql:
                    continue
                if not is_candidate_sql(sql):
                    if not (include_nonselect
                            and is_nonselect_candidate_sql(sql)):
                        continue
                seen_sql.add(sql)
                raw.append(QueryCase(
                    index=len(raw),
                    family=family,
                    sql=sql,
                    result_checked=bool(rec.get("result_checked", False)),
                    source_status=str(rec.get("status", "")),
                ))
    if max_queries > 0 and len(raw) > max_queries:
        rng = random.Random(seed)
        # Stratified sampling keeps each generated family represented while
        # capping total runtime.
        by_family: dict[str, list[QueryCase]] = {}
        for case in raw:
            by_family.setdefault(case.family, []).append(case)
        for group in by_family.values():
            rng.shuffle(group)
        selected: list[QueryCase] = []
        fam_names = sorted(by_family)
        pos = {name: 0 for name in fam_names}
        while len(selected) < max_queries:
            progressed = False
            for name in fam_names:
                if len(selected) >= max_queries:
                    break
                group = by_family[name]
                if pos[name] < len(group):
                    selected.append(group[pos[name]])
                    pos[name] += 1
                    progressed = True
            if not progressed:
                break
        raw = selected
    cases = list(raw)
    if include_builtin:
        offset = len(cases)
        for i, (name, sql) in enumerate(BUILTIN_EDGE_CASES):
            cases.append(QueryCase(index=offset + i, family="builtin_edge",
                                   sql=sql, result_checked=False,
                                   source_status="builtin"))
    for i, case in enumerate(cases):
        case.index = i
    return cases


def _parse_csv_rows(text: str) -> list[list[Optional[str]]]:
    if not text.strip():
        return []
    reader = csv.reader(io.StringIO(text, newline=""), delimiter="~",
                        quotechar='"', doublequote=True)
    rows: list[list[Optional[str]]] = []
    for row in reader:
        if not row:
            continue
        # SQL*Plus suppresses "no rows selected" in CSV with FEEDBACK OFF,
        # but be tolerant of older clients.
        if len(row) == 1 and row[0].strip().lower() == "no rows selected":
            continue
        rows.append([None if v == NULL_MARKER else v for v in row])
    return rows


def _parse_oracle_batch(output: str, count: int) -> list[ExecResult]:
    matches = list(MARKER_RE.finditer(output))
    sections: dict[int, str] = {}
    for i, match in enumerate(matches):
        qid = int(match.group(1))
        start = match.end()
        end = matches[i + 1].start() if i + 1 < len(matches) else len(output)
        sections[qid] = output[start:end].replace("\r\n", "\n")
    results: list[ExecResult] = []
    for qid in range(count):
        text = sections.get(qid)
        if text is None:
            results.append(ExecResult(False, [], "missing SQL*Plus output section"))
            continue
        stripped = text.strip()
        err_match = ORACLE_ERROR_RE.search(text)
        if err_match:
            err_lines = [
                ln.strip() for ln in text.splitlines()
                if ln.strip() and not ln.strip().startswith("select ")
                and not ln.strip().startswith("with ")
            ]
            results.append(ExecResult(False, [], "\n".join(err_lines)[:2000]))
            continue
        # SQL*Plus may echo the statement as context on warnings; real errors
        # are already caught above.  Empty output means zero rows.
        try:
            rows = _parse_csv_rows(stripped)
        except csv.Error as exc:
            results.append(ExecResult(False, [], f"CSV parse error: {exc}"))
            continue
        results.append(ExecResult(True, rows, ""))
    return results


def build_oracle_script(cases: Sequence[QueryCase]) -> str:
    lines = [
        "set heading off echo off feedback off verify off",
        "set pagesize 0 linesize 32767 numwidth 40",
        "set long 1000000 longchunksize 32767",
        "set trimout off trimspool off tab off",
        "set define off escape off",
        'set markup csv on delimiter "~"',
        f'set null "{NULL_MARKER}"',
        "whenever sqlerror continue",
        "alter session set nls_numeric_characters='.,';",
        # Changing NLS_TERRITORY resets format defaults, so set it first.
        "alter session set nls_territory='AMERICA';",
        "alter session set nls_date_format='YYYY-MM-DD HH24:MI:SS';",
        "alter session set nls_timestamp_format='YYYY-MM-DD HH24:MI:SS.FF6';",
        "alter session set nls_timestamp_tz_format="
        "'YYYY-MM-DD HH24:MI:SS.FF6 TZH:TZM';",
    ]
    complex_present = any(not is_candidate_sql(c.sql) for c in cases)
    for case in cases:
        lines.append("prompt " + ORACLE_MARKER.format(case.index))
        if is_candidate_sql(case.sql):
            lines.append(_wrap_sql_for_sqlplus(case.sql) + ";")
            continue
        # DDL/PLSQL chains are executed as one case in a clean schema so an
        # error cannot leave objects behind and hide the next family's result.
        lines.append(ORACLE_CLEANUP_BLOCK + "\n/")
        for stmt in split_oracle_statements(case.sql):
            wrapped = _wrap_sql_for_sqlplus(stmt)
            if is_plsql_start(stmt):
                lines.append(wrapped + ";\n/")
            else:
                lines.append(wrapped + ";")
    if complex_present:
        lines.append(ORACLE_CLEANUP_BLOCK + "\n/")
    lines.append("exit")
    return "\n".join(lines) + "\n"


def run_oracle(cases: Sequence[QueryCase], oracle_cmd: str,
               timeout: int = 240) -> list[ExecResult]:
    args = shlex.split(oracle_cmd)
    if not args:
        raise ValueError("empty --oracle-cmd")
    script = build_oracle_script(cases)
    try:
        proc = subprocess.run(args, input=script, capture_output=True,
                              text=True, encoding="utf-8", errors="replace",
                              timeout=timeout, check=False)
    except subprocess.TimeoutExpired:
        return [ExecResult(False, [], f"Oracle runner timed out after {timeout}s")
                for _ in cases]
    except OSError as exc:
        return [ExecResult(False, [], f"Oracle runner failed: {exc}")
                for _ in cases]
    output = (proc.stdout or "")
    if proc.returncode != 0 and "ORA-" not in output and "ERROR" not in output:
        err = (proc.stderr or "").strip()
        return [ExecResult(False, [],
                           f"Oracle runner exit {proc.returncode}: {err}")
                for _ in cases]
    return _parse_oracle_batch(output, len(cases))


IVORY_PREAMBLE = (
    "SET DateStyle='ISO, YMD'; "
    "SET IntervalStyle='iso_8601'; "
    "SET TimeZone='UTC'; "
    "SET extra_float_digits=3; "
    "SET bytea_output='hex'; "
    "SET nls_date_format='YYYY-MM-DD HH24:MI:SS'; "
)


def run_ivory_cleanup(psql: str, target: str, timeout: int = 120) -> None:
    """Drop only sqlsmith_* objects left by DDL/package diff cases."""
    args = [
        psql, "-X", "-q", "-t", "-A", "-v", "ON_ERROR_STOP=1",
        "-d", target, "-c", IVORY_CLEANUP_SQL,
    ]
    try:
        proc = subprocess.run(args, capture_output=True, text=True,
                              encoding="utf-8", errors="replace",
                              timeout=timeout, check=False)
        if proc.returncode != 0:
            print("warning: IvorySQL sqlsmith_* cleanup failed: "
                  + (proc.stderr or "").strip()[:500], file=sys.stderr)
    except (subprocess.TimeoutExpired, OSError) as exc:
        print(f"warning: IvorySQL cleanup failed: {exc}", file=sys.stderr)


def run_ivory(cases: Sequence[QueryCase], psql: str, target: str,
              timeout: int = 120) -> list[ExecResult]:
    results: list[ExecResult] = []
    has_complex = any(not is_candidate_sql(case.sql) for case in cases)
    if has_complex:
        run_ivory_cleanup(psql, target, timeout)
    for case in cases:
        script = IVORY_PREAMBLE + case.sql
        args = [
            psql, "-X", "-q", "-t", "--csv",
            "-P", "csv_fieldsep=~", "-P", f"null={NULL_MARKER}",
            "-v", "ON_ERROR_STOP=1",
            "-d", target, "-c", script,
        ]
        try:
            proc = subprocess.run(args, capture_output=True, text=True,
                                  encoding="utf-8", errors="replace",
                                  timeout=timeout, check=False)
        except subprocess.TimeoutExpired:
            results.append(ExecResult(
                False, [], f"IvorySQL query timed out after {timeout}s"))
            continue
        except OSError as exc:
            results.append(ExecResult(False, [], f"IvorySQL runner failed: {exc}"))
            continue
        if proc.returncode != 0:
            err = (proc.stderr or "").strip()
            results.append(ExecResult(False, [], err[-2000:]))
            continue
        try:
            rows = _parse_csv_rows((proc.stdout or "").replace("\r\n", "\n"))
        except csv.Error as exc:
            results.append(ExecResult(False, [], f"CSV parse error: {exc}"))
            continue
        results.append(ExecResult(True, rows, ""))
    if has_complex:
        run_ivory_cleanup(psql, target, timeout)
    return results


def _parse_temporal(value: str) -> Optional[_dt.datetime]:
    s = value.strip()
    m = DATETIME_RE.match(s)
    if not m:
        return None
    year, month, day = int(m.group(1)), int(m.group(2)), int(m.group(3))
    hour = int(m.group(4) or 0)
    minute = int(m.group(5) or 0)
    second = int(m.group(6) or 0)
    frac = m.group(7) or ""
    micro = int((frac + "000000")[:6]) if frac else 0
    try:
        result = _dt.datetime(year, month, day, hour, minute, second, micro)
        tz = m.group(8)
        if tz:
            if tz == "Z":
                offset = _dt.timedelta(0)
            else:
                sign = 1 if tz[0] == "+" else -1
                digits = tz[1:].replace(":", "")
                hours = int(digits[:2])
                minutes = int(digits[2:4]) if len(digits) >= 4 else 0
                offset = sign * _dt.timedelta(hours=hours, minutes=minutes)
            result = result.replace(tzinfo=_dt.timezone(offset)).astimezone(
                _dt.timezone.utc).replace(tzinfo=None)
        return result
    except ValueError:
        return None


def _canonical_interval(value: str) -> Optional[str]:
    s = value.strip()
    # Oracle default YM interval: [+-]000000001-02
    m = re.match(r"^([+-])?(\d+)-(\d{1,2})$", s)
    if m:
        sign = -1 if m.group(1) == "-" else 1
        months = int(m.group(2)) * 12 + int(m.group(3))
        return f"YM:{sign * months}"
    # Oracle default DS interval: [+-]000000001 02:03:04.000000000
    m = re.match(
        r"^([+-])?(\d+)\s+(\d{1,2}):(\d{2}):(\d{2})(?:\.(\d+))?$", s)
    if m:
        sign = -1 if m.group(1) == "-" else 1
        frac = (m.group(6) or "0")[:6].ljust(6, "0")
        seconds = (int(m.group(2)) * 86400 + int(m.group(3)) * 3600 +
                   int(m.group(4)) * 60 + int(m.group(5)) +
                   int(frac) / 1_000_000)
        return f"DS:{sign * seconds:.6f}"
    # ISO 8601 durations, e.g. P1Y2M / P1DT2H3M4S.
    m = re.match(
        r"^(-)?P(?:(\d+)Y)?(?:(\d+)M)?(?:(\d+)D)?"
        r"(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+(?:\.\d+)?)S)?)?$", s)
    if m and any(m.group(i) is not None for i in range(2, 8)):
        sign = -1 if m.group(1) else 1
        months = int(m.group(2) or 0) * 12 + int(m.group(3) or 0)
        days = int(m.group(4) or 0)
        if days == 0 and m.group(5) is None and m.group(6) is None \
                and m.group(7) is None:
            return f"YM:{sign * months}"
        seconds = (days * 86400 + int(m.group(5) or 0) * 3600 +
                   int(m.group(6) or 0) * 60 + float(m.group(7) or 0))
        return f"DS:{sign * seconds:.6f}"
    # PostgreSQL verbose interval (kept for completeness if a caller changes
    # psql's IntervalStyle): e.g. "1 year 2 mons", "1 day 02:03:04".
    if re.search(r"\b(?:year|mon|day|hour|min|sec)", s, re.IGNORECASE):
        total_months = 0
        total_seconds = 0.0
        matched = False
        for num, unit in re.findall(
                r"([+-]?\d+(?:\.\d+)?)\s*(years?|mons?|months?|days?|"
                r"hours?|mins?|minutes?|secs?|seconds?)", s, re.IGNORECASE):
            matched = True
            n = float(num)
            u = unit.lower()
            if u.startswith("year"):
                total_months += int(n * 12)
            elif u.startswith("mon"):
                total_months += int(n)
            elif u.startswith("day"):
                total_seconds += n * 86400
            elif u.startswith("hour"):
                total_seconds += n * 3600
            elif u.startswith("min"):
                total_seconds += n * 60
            else:
                total_seconds += n
        tm = re.search(r"([+-])?(\d+):(\d+)(?::(\d+(?:\.\d+)?))?", s)
        if tm:
            matched = True
            sign = -1 if tm.group(1) == "-" else 1
            total_seconds += sign * (
                int(tm.group(2)) * 3600 + int(tm.group(3)) * 60 +
                float(tm.group(4) or 0))
        if matched:
            if total_seconds == 0:
                return f"YM:{total_months}"
            return f"DS:{total_months * 30 * 86400 + total_seconds:.6f}"
    return None


def _decimal_or_none(value: str) -> Optional[decimal.Decimal]:
    s = value.strip()
    if not NUMERIC_RE.match(s):
        return None
    try:
        return decimal.Decimal(s)
    except decimal.InvalidOperation:
        return None


def cell_equal(oracle: Optional[str], ivory: Optional[str]) -> bool:
    if oracle is None or ivory is None:
        return oracle is None and ivory is None
    if oracle == ivory:
        return True
    na = _decimal_or_none(oracle)
    nb = _decimal_or_none(ivory)
    if na is not None and nb is not None:
        return na == nb
    ta = _parse_temporal(oracle)
    tb = _parse_temporal(ivory)
    if ta is not None and tb is not None:
        return ta == tb
    ia = _canonical_interval(oracle)
    ib = _canonical_interval(ivory)
    if ia is not None and ib is not None:
        return ia == ib
    # RAW/bytea: Oracle SQL*Plus prints bare uppercase hex, psql prints \x...
    if ((oracle.startswith("\\x") or ivory.startswith("\\x"))
            and HEX_RE.match(oracle) and HEX_RE.match(ivory)):
        a = oracle[2:] if oracle.startswith("\\x") else oracle
        b = ivory[2:] if ivory.startswith("\\x") else ivory
        if len(a) % 2 == 0 and len(b) % 2 == 0:
            return a.lower() == b.lower()
    # XML serializers may differ only in insignificant whitespace between tags
    # (e.g. Oracle emits compact XML while IvorySQL pretty-prints).
    if oracle.lstrip().startswith("<") and ivory.lstrip().startswith("<"):
        a = re.sub(r">\s+<", "><", oracle.strip())
        b = re.sub(r">\s+<", "><", ivory.strip())
        if a == b:
            return True
    return False


def rows_equal(oracle: list[Optional[str]], ivory: list[Optional[str]]) -> bool:
    return (len(oracle) == len(ivory)
            and all(cell_equal(a, b) for a, b in zip(oracle, ivory)))


def compare_results(case: QueryCase, oracle: ExecResult,
                    ivory: ExecResult) -> DiffRecord:
    if not oracle.ok and not ivory.ok:
        return DiffRecord(case, "both_error",
                          "both engines rejected the query", oracle, ivory)
    if not oracle.ok:
        return DiffRecord(case, "oracle_error",
                          "Oracle failed but IvorySQL succeeded", oracle, ivory)
    if not ivory.ok:
        return DiffRecord(case, "ivory_error",
                          "IvorySQL failed but Oracle succeeded", oracle, ivory)
    if len(oracle.rows) != len(ivory.rows):
        return DiffRecord(
            case, "shape_mismatch",
            f"row count: Oracle={len(oracle.rows)} IvorySQL={len(ivory.rows)}",
            oracle, ivory)
    if oracle.rows and ivory.rows:
        ocols = {len(r) for r in oracle.rows}
        icols = {len(r) for r in ivory.rows}
        if ocols != icols:
            return DiffRecord(
                case, "shape_mismatch",
                f"column count: Oracle={sorted(ocols)} IvorySQL={sorted(icols)}",
                oracle, ivory)
    ordered = has_top_level_order_by(case.sql)
    if ordered:
        for i, (oa, ib) in enumerate(zip(oracle.rows, ivory.rows)):
            if not rows_equal(oa, ib):
                return DiffRecord(
                    case, "value_mismatch",
                    f"row {i}: Oracle={oa!r} IvorySQL={ib!r}", oracle, ivory)
    else:
        unmatched = list(ivory.rows)
        for oi, oa in enumerate(oracle.rows):
            found = None
            for j, ib in enumerate(unmatched):
                if rows_equal(oa, ib):
                    found = j
                    break
            if found is None:
                return DiffRecord(
                    case, "value_mismatch",
                    f"Oracle row {oi} {oa!r} has no matching IvorySQL row; "
                    f"IvorySQL rows={ivory.rows!r}",
                    oracle, ivory)
            unmatched.pop(found)
    return DiffRecord(case, "match", "values match", oracle, ivory)


def summarize(records: Sequence[DiffRecord]) -> dict:
    counts: dict[str, int] = {
        "total": len(records),
        "match": 0,
        "value_mismatch": 0,
        "shape_mismatch": 0,
        "ivory_error": 0,
        "oracle_error": 0,
        "both_error": 0,
    }
    families: dict[str, dict[str, int]] = {}
    for rec in records:
        counts[rec.status] = counts.get(rec.status, 0) + 1
        fam = families.setdefault(rec.case.family, {"total": 0, "match": 0})
        fam["total"] += 1
        if rec.status == "match":
            fam["match"] += 1
        else:
            fam[rec.status] = fam.get(rec.status, 0) + 1
    counts["mismatches"] = (counts["value_mismatch"] + counts["shape_mismatch"]
                            + counts["ivory_error"] + counts["oracle_error"])
    return {"counts": counts, "families": families}


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Execute generated Oracle SELECT SQL on real Oracle and "
                    "IvorySQL and compare returned values.")
    parser.add_argument("--queries", action="append", required=True,
                        help="queries.jsonl file or evidence run directory "
                             "(may be repeated)")
    parser.add_argument("--ivory-psql", required=True,
                        help="path to psql client")
    parser.add_argument("--ivory-target", required=True,
                        help="libpq conninfo or service for IvorySQL "
                             "(Oracle-compatible instance)")
    parser.add_argument("--oracle-cmd", required=True,
                        help="SQL*Plus command (read SQL from stdin and print "
                             "CSV output); must not contain hard-coded secrets "
                             "in committed configs")
    parser.add_argument("--report", help="write JSON report to this path")
    parser.add_argument("--max-queries", type=int, default=0,
                        help="cap generated query candidates (0 = all)")
    parser.add_argument("--seed", type=int, default=1,
                        help="sampling seed when --max-queries caps candidates")
    parser.add_argument("--family", default="",
                        help="comma-separated family override (default: all "
                             "generated Oracle families, including DDL/PLSQL)")
    parser.add_argument("--read-only", action="store_true",
                        help="only compare single-statement deterministic "
                             "read-only SELECT/WITH queries (legacy mode)")
    parser.add_argument("--no-builtin-edge",
                        action="store_true",
                        help="skip curated builtin edge-value cases")
    parser.add_argument("--fail-on-mismatch", action="store_true",
                        help="exit 1 if any mismatch is found")
    parser.add_argument("--max-detail", type=int, default=12,
                        help="maximum mismatches printed to stdout")
    parser.add_argument("--timeout", type=int, default=240,
                        help="Oracle batch timeout in seconds")
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    families: Optional[set[str]] = None
    if args.family:
        families = {x.strip() for x in args.family.split(",") if x.strip()}
    include_builtin = (not args.no_builtin_edge
                       and (families is None or "builtin_edge" in families))
    try:
        cases = load_cases(args.queries, families, args.max_queries,
                           args.seed, include_builtin,
                           include_nonselect=not args.read_only)
    except (OSError, FileNotFoundError) as exc:
        print(f"error loading queries: {exc}", file=sys.stderr)
        return 2
    if not cases:
        print("no matching executable Oracle queries found", file=sys.stderr)
        return 2

    oracle_results = run_oracle(cases, args.oracle_cmd, args.timeout)
    if len(oracle_results) != len(cases):
        print("internal error: Oracle result count mismatch", file=sys.stderr)
        return 2
    ivory_results = run_ivory(cases, args.ivory_psql, args.ivory_target)
    if len(ivory_results) != len(cases):
        print("internal error: IvorySQL result count mismatch", file=sys.stderr)
        return 2

    records = [
        compare_results(case, oracle, ivory)
        for case, oracle, ivory in zip(cases, oracle_results, ivory_results)
    ]
    summary = summarize(records)
    report = {
        "format": FORMAT,
        "inputs": {
            "queries": args.queries,
            "max_queries": args.max_queries,
            "seed": args.seed,
            "families": sorted(families) if families is not None else ["*"],
            "include_nonselect": not args.read_only,
        },
        "counts": summary["counts"],
        "families": summary["families"],
        "records": [rec.to_json() for rec in records],
    }
    if args.report:
        Path(args.report).write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8")

    counts = summary["counts"]
    print(
        "oracle-diff: total={total} match={match} "
        "value_mismatch={value_mismatch} shape_mismatch={shape_mismatch} "
        "ivory_error={ivory_error} oracle_error={oracle_error} "
        "both_error={both_error}".format(**counts)
    )
    printed = 0
    for rec in records:
        if rec.status == "match" or rec.status == "both_error":
            continue
        if printed >= args.max_detail:
            remaining = sum(1 for r in records
                            if r.status not in ("match", "both_error")) - printed
            print(f"... {remaining} more non-matching cases")
            break
        print(f"[{rec.status}] family={rec.case.family} "
              f"index={rec.case.index}: {rec.detail}")
        print(f"  SQL: {rec.case.sql[:600]}")
        if not rec.oracle.ok:
            print(f"  Oracle error: {rec.oracle.error[:400]}")
        else:
            print(f"  Oracle rows: {rec.oracle.rows[:4]!r}")
        if not rec.ivory.ok:
            print(f"  IvorySQL error: {rec.ivory.error[:400]}")
        else:
            print(f"  IvorySQL rows: {rec.ivory.rows[:4]!r}")
        printed += 1
    if args.fail_on_mismatch and counts["mismatches"] > 0:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())