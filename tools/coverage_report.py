#!/usr/bin/env python3
"""Execution-backed coverage measurement for pg_fuzz SQLsmith generators.

Unlike `sqlsmith --grammar-coverage`, which is only a static registry manifest,
this tool consumes real evidence (`queries.jsonl`) and live catalog metadata to
measure what actually executed successfully. It reports five dimensions:

  grammar  - top-level grammar productions/families/features observed in
             successfully executed SQL, plus curated clause/expression construct probes;
  functions- SQL-callable functions from the live pg_catalog/sys catalog;
  features - manifest feature groups whose live families were observed;
  packages - built-in package and package-member calls (IvorySQL Oracle only);
  types    - catalog types plus SQL type aliases observed in type contexts.

Lexical coverage means appearance in an explicitly executed successful query,
not that a function ran or that its result was correct. Execution, performed
checks, matching checks and supported independent host relations are separate.
An accepted tier adds executed expected errors and result mismatches.
"""

import argparse
import datetime
import json
import os
import re
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

REPORT_FORMAT = "sqlsmith-coverage-report-v2"
CATALOG_FORMAT = "sqlsmith-catalog-snapshot-v1"
EXECUTION_OK_STATUSES = {"ok"}
INDEPENDENT_HOST_RELATIONS = {"norec_count_pair", "tlp_count_pair"}
ACCEPTED_STATUSES = {"ok", "expected_error", "result_mismatch"}
SCHEMA_NAMES = {"pg_catalog", "sys", "public"}

def executed(rec):
    # Missing/false flags cannot prove actual execution. Parser/skipped evidence
    # is not live SQL even if a legacy producer used an inconsistent flag.
    return rec.get("executed") is True and rec.get("status") not in {
        "skipped", "parser_ok", "parser_error"}


def checked(rec):
    return (executed(rec) and rec.get("result_checked") is True
            and rec.get("status") in {"ok", "result_mismatch"}
            and rec.get("check_kind") not in (None, "", "none", "execution_only"))


def matched(rec):
    return checked(rec) and rec.get("status") == "ok"


def independent_relation(rec):
    return matched(rec) and rec.get("check_kind") in INDEPENDENT_HOST_RELATIONS


# ---------------------------------------------------------------------------
# SQL tokenizer (comments and literals are never treated as SQL identifiers)
# ---------------------------------------------------------------------------

_MULTI_SYMBOLS = ("->>", "#>>", "::", ":=", "=>", "<=", ">=", "<>", "!=",
                  "||", "->", "#>", "..")
_Q_DELIMS = {"[": "]", "{": "}", "(": ")", "<": ">"}


class Token:
    __slots__ = ("kind", "text", "norm")

    def __init__(self, kind, text, norm=None):
        self.kind = kind
        self.text = text
        self.norm = text.lower() if norm is None else norm


def _scan_quoted(sql, i, quote="'"):
    """Scan a quote-delimited literal starting at quote char index i."""
    n = len(sql)
    j = i + 1
    while j < n:
        if sql[j] == quote:
            if j + 1 < n and sql[j + 1] == quote:
                j += 2
                continue
            return j + 1
        if quote == "'" and sql[j] == "\\" and j + 1 < n:
            # Only E'...' uses backslash escapes; callers handle plain strings
            # separately, so keep this conservative only for q/E prefixed scans.
            pass
        j += 1
    return n


def _scan_prefixed_string(sql, i, prefix, quote_i):
    """Scan E/N/B/X/Q'...' literal whose quote is at quote_i."""
    n = len(sql)
    low = prefix.lower()
    if low == "q":
        if quote_i + 1 >= n:
            return n
        delim = sql[quote_i + 1]
        close = _Q_DELIMS.get(delim, delim)
        j = quote_i + 2
        while j + 1 < n:
            if sql[j] == close and sql[j + 1] == "'":
                return j + 2
            j += 1
        return n
    j = quote_i + 1
    while j < n:
        if sql[j] == "'":
            if j + 1 < n and sql[j + 1] == "'":
                j += 2
                continue
            return j + 1
        if low == "e" and sql[j] == "\\" and j + 1 < n:
            j += 2
            continue
        j += 1
    return n


def tokenize(sql):
    tokens = []
    n = len(sql)
    i = 0
    while i < n:
        c = sql[i]
        if c.isspace():
            i += 1
            continue
        if c == "-" and i + 1 < n and sql[i + 1] == "-":
            j = sql.find("\n", i + 2)
            i = n if j < 0 else j + 1
            continue
        if c == "/" and i + 1 < n and sql[i + 1] == "*":
            depth = 1
            j = i + 2
            while j < n and depth:
                if sql.startswith("/*", j):
                    depth += 1
                    j += 2
                elif sql.startswith("*/", j):
                    depth -= 1
                    j += 2
                else:
                    j += 1
            i = j
            continue
        if c == "'":
            j = _scan_quoted(sql, i)
            tokens.append(Token("string", "'str'", "'str'"))
            i = j
            continue
        if c == '"':
            j = i + 1
            buf = []
            while j < n:
                if sql[j] == '"':
                    if j + 1 < n and sql[j + 1] == '"':
                        buf.append('"')
                        j += 2
                        continue
                    j += 1
                    break
                buf.append(sql[j])
                j += 1
            ident = "".join(buf)
            tokens.append(Token("qident", ident, ident.lower()))
            i = j
            continue
        if c.isalpha() or c == "_":
            j = i + 1
            while j < n and (sql[j].isalnum() or sql[j] in "_$"):
                j += 1
            word = sql[i:j]
            low = word.lower()
            if j < n and sql[j] == "'" and low in ("e", "n", "b", "x", "q"):
                end = _scan_prefixed_string(sql, i, word, j)
                tokens.append(Token("string", "'str'", "'str'"))
                i = end
                continue
            tokens.append(Token("ident", word, low))
            i = j
            continue
        if c == "$":
            m = re.match(r"\$(?:[A-Za-z_][A-Za-z0-9_]*)?\$", sql[i:])
            if m:
                tag = m.group(0)
                end = sql.find(tag, i + len(tag))
                if end >= 0:
                    tokens.append(Token("string", "'str'", "'str'"))
                    i = end + len(tag)
                    continue
            tokens.append(Token("symbol", "$", "$"))
            i += 1
            continue
        if c.isdigit() or (c == "." and i + 1 < n and sql[i + 1].isdigit()):
            m = re.match(r"(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?", sql[i:])
            text = m.group(0) if m else c
            tokens.append(Token("number", text, text))
            i += len(text)
            continue
        matched = False
        for op in _MULTI_SYMBOLS:
            if sql.startswith(op, i):
                tokens.append(Token("symbol", op, op))
                i += len(op)
                matched = True
                break
        if matched:
            continue
        tokens.append(Token("symbol", c, c))
        i += 1
    return tokens


def normalized_sql(tokens):
    return " ".join(t.norm for t in tokens)


# ---------------------------------------------------------------------------
# Type catalog and type-context extraction
# ---------------------------------------------------------------------------

ORACLE_SYS_TYPE_SURFACE = {
    "oravarcharchar": "varchar2",
    "oravarcharbyte": "varchar2",
    "oracharchar": "char",
    "oracharbyte": "char",
    "oradate": "date",
    "oratimestamp": "timestamp",
    "oratimestamptz": "timestamptz",
    "oratimestampltz": "timestamp_ltz",
}

PG_TYPE_ALIASES = {
    "smallint": "int2",
    "integer": "int4",
    "int": "int4",
    "bigint": "int8",
    "real": "float4",
    "double precision": "float8",
    "float": "float8",
    "decimal": "numeric",
    "dec": "numeric",
    "boolean": "bool",
    "character": "bpchar",
    "char": "bpchar",
    "character varying": "varchar",
    "varchar": "varchar",
    "bit varying": "varbit",
    "national character": "bpchar",
    "national character varying": "varchar",
    "timestamp without time zone": "timestamp",
    "timestamp with time zone": "timestamptz",
    "time without time zone": "time",
    "time with time zone": "timetz",
}

ORACLE_TYPE_ALIASES = {
    "varchar2": "varchar2",
    "varchar": "varchar2",
    "char": "char",
    "character": "char",
    "number": "number",
    "numeric": "number",
    "decimal": "number",
    "dec": "number",
    "binary_float": "binary_float",
    "binary_double": "binary_double",
    "date": "date",
    "timestamp": "timestamp",
    "timestamp without time zone": "timestamp",
    "timestamptz": "timestamptz",
    "timestamp with time zone": "timestamptz",
    "timestamp with local time zone": "timestamp_ltz",
    "timestamp_ltz": "timestamp_ltz",
    "raw": "raw",
    "long raw": "long_raw",
    "long": "long",
    "blob": "blob",
    "clob": "clob",
    "nclob": "nclob",
    "xmltype": "xmltype",
    "interval day to second": "dsinterval",
    "interval year to month": "yminterval",
}

# Internal catalog-only types in pg_catalog that are not part of the SQL type
# surface (system representation types, BRIN summaries, internal "char").
INTERNAL_TYPE_EXCLUDE = {
    "char",
    "gtsvector",
    "pg_brin_bloom_summary",
    "pg_brin_minmax_multi_summary",
    "pg_dependencies",
    "pg_mcv_list",
    "pg_ndistinct",
    "pg_node_tree",
    "pg_snapshot",
    "txid_snapshot",
}

TYPE_PHRASES = (
    "timestamp with local time zone",
    "timestamp without time zone",
    "timestamp with time zone",
    "time without time zone",
    "time with time zone",
    "national character varying",
    "national character",
    "character varying",
    "double precision",
    "bit varying",
    "interval day to second",
    "interval year to month",
    "long raw",
)


def build_type_inventory(dialect, snapshot):
    """Return (surface_set, alias_map, by_scope) anchored on live catalog rows."""
    pg_surfaces = set()
    sys_surfaces = set()
    other_scopes = defaultdict(set)
    for item in snapshot.get("types", []):
        scope = item["scope"].lower()
        name = item["name"].lower()
        if scope == "pg_catalog":
            if name in INTERNAL_TYPE_EXCLUDE:
                continue
            pg_surfaces.add(name)
        elif dialect == "ivorysql_oracle" and scope == "sys":
            sys_surfaces.add(ORACLE_SYS_TYPE_SURFACE.get(name, name))
        else:
            other_scopes[scope].add(name)

    surfaces = set(pg_surfaces) | set(sys_surfaces)
    for names in other_scopes.values():
        surfaces |= names
    aliases = {s: s for s in surfaces}

    if dialect == "pg":
        for alias, target in PG_TYPE_ALIASES.items():
            if target in surfaces:
                aliases[alias] = target
    else:
        for alias, target in PG_TYPE_ALIASES.items():
            if target in surfaces and target not in ("varchar", "bpchar"):
                aliases[alias] = target
        # In Oracle mode unqualified NUMERIC/VARCHAR resolve to NUMBER/VARCHAR2;
        # remove those shadowed pg_catalog surface names so they are not false
        # misses in the Oracle SQL type denominator.
        for alias, target in ORACLE_TYPE_ALIASES.items():
            if alias in pg_surfaces and target in surfaces and \
                    alias != target and alias not in sys_surfaces:
                pg_surfaces.discard(alias)
                surfaces.discard(alias)
                aliases.pop(alias, None)
        for alias, target in ORACLE_TYPE_ALIASES.items():
            if target in surfaces:
                aliases[alias] = target
        # Oracle narrow integer aliases resolve to pg integer types in IvorySQL.
        for alias, target in (("integer", "int4"), ("int", "int4"),
                              ("smallint", "int2"), ("bigint", "int8")):
            if target in surfaces:
                aliases[alias] = target
        if "interval" in surfaces:
            aliases.setdefault("interval", "interval")

    by_scope = {}
    if pg_surfaces:
        by_scope["pg_catalog"] = pg_surfaces & surfaces
    if sys_surfaces:
        by_scope["sys"] = sys_surfaces & surfaces
    for scope, names in other_scopes.items():
        by_scope[scope] = names & surfaces
    return surfaces, aliases, by_scope

def _match_words(tokens, i, words):
    if i + len(words) > len(tokens):
        return False
    for off, word in enumerate(words):
        tok = tokens[i + off]
        if tok.kind not in ("ident", "qident") or tok.norm != word:
            return False
    return True


def parse_type_at(tokens, i, aliases):
    """Parse one SQL type reference at token index i.

    Returns (surface_name, next_index) or (None, i).
    """
    n = len(tokens)
    if i >= n or tokens[i].kind not in ("ident", "qident"):
        return None, i
    start = i
    if tokens[start].norm in SCHEMA_NAMES and start + 2 < n and \
            tokens[start + 1].text == "." and tokens[start + 2].kind in ("ident", "qident"):
        i = start + 2
    for phrase in TYPE_PHRASES:
        words = phrase.split()
        if _match_words(tokens, i, words):
            if phrase in aliases:
                return aliases[phrase], i + len(words)
    base = tokens[i].norm
    if base == "interval":
        # Tolerate precision tokens, e.g. INTERVAL DAY(2) TO SECOND(6).
        tail = [tokens[k].norm for k in range(i + 1, min(n, i + 8))
                if tokens[k].kind in ("ident", "qident")]
        if tail and tail[0] in ("day", "year"):
            target = "dsinterval" if "second" in tail else "yminterval"
            if target in aliases.values():
                return target, i + 1
    if base in aliases:
        return aliases[base], i + 1
    return None, start


def _find_matching_paren(tokens, open_idx):
    depth = 0
    for j in range(open_idx, len(tokens)):
        if tokens[j].kind == "symbol" and tokens[j].text == "(":
            depth += 1
        elif tokens[j].kind == "symbol" and tokens[j].text == ")":
            depth -= 1
            if depth == 0:
                return j
    return None


def _scan_create_table_types(tokens, create_idx, aliases, out):
    n = len(tokens)
    k = create_idx + 1
    seen_table = False
    while k < n and k < create_idx + 12:
        low = tokens[k].norm
        if low == "table":
            seen_table = True
            k += 1
            break
        if low in ("as", "select"):
            return
        k += 1
    if not seen_table:
        return
    while k < n and tokens[k].text != "(":
        if tokens[k].norm == "as":
            return  # CREATE TABLE ... AS query
        k += 1
    if k >= n:
        return
    depth = 1
    expect_col = True
    j = k + 1
    while j < n and depth > 0:
        tok = tokens[j]
        if tok.kind == "symbol" and tok.text == "(":
            depth += 1
            j += 1
            continue
        if tok.kind == "symbol" and tok.text == ")":
            depth -= 1
            j += 1
            if depth == 1:
                expect_col = True
            continue
        if depth == 1 and tok.kind == "symbol" and tok.text == ",":
            expect_col = True
            j += 1
            continue
        if depth == 1 and expect_col:
            expect_col = False
            if tok.norm in ("constraint", "primary", "unique", "check",
                            "foreign", "exclude", "like"):
                j += 1
                continue
            # Current token is the column name; the next token starts the type.
            surface, end = parse_type_at(tokens, j + 1, aliases)
            if surface:
                out.add(surface)
                j = max(end, j + 1)
                continue
        j += 1


def detect_types(tokens, aliases):
    out = set()
    n = len(tokens)
    for i, tok in enumerate(tokens):
        if tok.kind == "symbol" and tok.text == "::":
            surface, _ = parse_type_at(tokens, i + 1, aliases)
            if surface:
                out.add(surface)
        elif tok.kind == "ident" and tok.norm == "cast" and i + 1 < n and \
                tokens[i + 1].kind == "symbol" and tokens[i + 1].text == "(":
            close = _find_matching_paren(tokens, i + 1)
            if close is None:
                continue
            depth = 0
            for j in range(i + 2, close):
                t = tokens[j]
                if t.kind == "symbol" and t.text == "(":
                    depth += 1
                elif t.kind == "symbol" and t.text == ")":
                    depth -= 1
                elif depth == 0 and t.kind == "ident" and t.norm == "as":
                    surface, _ = parse_type_at(tokens, j + 1, aliases)
                    if surface:
                        out.add(surface)
        elif tok.norm in ("date", "timestamp", "timestamptz", "time",
                          "timetz", "interval") and i + 1 < n and \
                tokens[i + 1].kind == "string":
            surface, _ = parse_type_at(tokens, i, aliases)
            if surface:
                out.add(surface)
        elif tok.kind == "ident" and tok.norm == "create":
            _scan_create_table_types(tokens, i, aliases, out)
        elif tok.kind == "ident" and tok.norm == "alter" and i + 2 < n and \
                tokens[i + 1].norm == "table":
            # ALTER TABLE ... ADD [COLUMN] col type
            for j in range(i + 2, min(n, i + 16)):
                if tokens[j].norm == "add":
                    k = j + 1
                    if k < n and tokens[k].norm == "column":
                        k += 1
                    if k + 1 < n and tokens[k].norm not in (
                            "constraint", "primary", "unique", "check",
                            "foreign", "exclude", "column") and \
                            tokens[k + 1].kind in ("ident", "qident"):
                        surface, _ = parse_type_at(tokens, k + 1, aliases)
                        if surface:
                            out.add(surface)
                    break
                if tokens[j].norm in ("rename", "drop", "set", "reset", "owner"):
                    break
    return out


# ---------------------------------------------------------------------------
# Function/package call detection
# ---------------------------------------------------------------------------

ZERO_ARG_FUNCTIONS = {
    "current_date", "current_time", "current_timestamp", "localtime",
    "localtimestamp", "current_user", "session_user", "user",
    "sysdate", "systimestamp", "dbtimezone", "sessiontimezone", "uid",
    "current_schema", "current_catalog", "current_role",
}


def _chain_at(tokens, i):
    """Return (parts, next_index) for ident(.ident)* starting at i."""
    n = len(tokens)
    parts = []
    j = i
    while j < n and tokens[j].kind in ("ident", "qident"):
        parts.append(tokens[j].norm)
        j += 1
        if j + 1 < n and tokens[j].kind == "symbol" and tokens[j].text == "." and \
                tokens[j + 1].kind in ("ident", "qident"):
            j += 1
            continue
        break
    return parts, j


def detect_calls(tokens, functions, packages, package_members):
    funcs, pkgs, members = set(), set(), set()
    n = len(tokens)
    i = 0
    while i < n:
        tok = tokens[i]
        if tok.kind not in ("ident", "qident"):
            i += 1
            continue
        if i > 0 and tokens[i - 1].kind == "symbol" and tokens[i - 1].text == ".":
            i += 1
            continue
        parts, j = _chain_at(tokens, i)
        has_paren = j < n and tokens[j].kind == "symbol" and tokens[j].text == "("
        if len(parts) >= 2:
            if parts[0] in SCHEMA_NAMES and len(parts) >= 3 and parts[-2] in packages:
                pkg, mem = parts[-2], parts[-1]
                pkgs.add(pkg)
                if mem in package_members.get(pkg, set()):
                    members.add(f"{pkg}.{mem}")
            elif parts[0] in packages:
                pkg, mem = parts[0], parts[1]
                pkgs.add(pkg)
                if mem in package_members.get(pkg, set()):
                    members.add(f"{pkg}.{mem}")
            elif parts[0] in SCHEMA_NAMES:
                name = parts[-1]
                if name in functions and (has_paren or name in ZERO_ARG_FUNCTIONS):
                    funcs.add(name)
            else:
                name = parts[-1]
                if has_paren and name in functions:
                    funcs.add(name)
            i = j
            continue
        name = parts[0]
        if name in functions and (has_paren or name in ZERO_ARG_FUNCTIONS):
            funcs.add(name)
        i = j
    return funcs, pkgs, members


# ---------------------------------------------------------------------------
# Curated clause/expression syntax construct probes (normalized SQL)
# ---------------------------------------------------------------------------

CONSTRUCT_PROBES = [
    ("cte", r"\bwith\s+(?:recursive\s+)?[a-z_][a-z0-9_$]*\s*(?:\([^)]*\)\s*)?as\s*\(", False),
    ("recursive_cte", r"\bwith\s+recursive\s+", False),
    ("subquery", r"\(\s*select\b", False),
    ("derived_table", r"\b(?:from|join)\s*\(\s*select\b", False),
    ("exists_subquery", r"\bexists\s*\(\s*select\b", False),
    ("in_subquery", r"\bin\s*\(\s*select\b", False),
    ("join", r"\bjoin\b", False),
    ("outer_join", r"\b(?:left|right|full)\s+(?:outer\s+)?join\b", False),
    ("lateral", r"\blateral\b", False),
    ("set_operation", r"\b(?:union|intersect|except|minus)\b", False),
    ("distinct", r"\bdistinct\b", False),
    ("group_by", r"\bgroup\s+by\b", False),
    ("having", r"\bhaving\b", False),
    ("grouping_sets", r"\b(?:grouping\s+sets|rollup|cube)\b", False),
    ("window_function", r"\bover\s*\(", False),
    ("order_by", r"\border\s+by\b", False),
    ("limit_fetch", r"\b(?:limit|offset)\b|\bfetch\s+(?:first|next)\b", False),
    ("returning", r"\breturning\b", False),
    ("insert_select", r"\binsert\s+into\b[^;]*\bselect\b", False),
    ("merge_statement", r"\bmerge\s+into\b", False),
    ("case_expression", r"\bcase\b.*?\bwhen\b", False),
    ("cast_expression", r"\bcast\s*\(|::", False),
    ("type_literal", r"\b(?:date|timestamp|timestamptz|time|timetz|interval)\s+'str'", False),
    ("array_constructor", r"\barray\s*\[|\barray\s*\(", False),
    ("json_operator", r"->>|->|#>>|#>", False),
    ("xml_function", r"\b(?:xmlelement|xmlagg|xmlforest|xmlparse|xmltable|extractvalue|updatexml)\b", False),
    ("regexp_function", r"\bregexp_[a-z_]+", False),
    ("plsql_block", r"\b(?:declare|begin)\b|\bdo\s+'str'", False),
    ("exception_handler", r"\bexception\s+when\b", False),
    ("cursor_operation", r"\b(?:declare\s+[a-z_][a-z0-9_$]*\s+cursor|cursor\s+[a-z_][a-z0-9_$]*|open\s+[a-z_][a-z0-9_$]*|fetch\s+[a-z_][a-z0-9_$]*|close\s+[a-z_][a-z0-9_$]*)\b", False),
    ("dynamic_sql", r"\bexecute\s+(?:immediate\b|'|[a-z_])", False),
    ("transaction_control", r"\b(?:commit|rollback|savepoint)\b|\bbegin\s*;", False),
    ("ddl_statement", r"\bcreate\s+(?:or\s+replace\s+)?(?:table|view|index|sequence|type|function|procedure|package|trigger|domain|schema|role|user)\b", False),
    ("dml_statement", r"\b(?:insert\s+into|update\s+[a-z_]|delete\s+from|merge\s+into)\b", False),
    ("prepare_execute", r"\bprepare\s+[a-z_]|\bexecute\s+(?!immediate\b)[a-z_]", False),
    ("grant_revoke", r"\b(?:grant|revoke)\b", False),
    ("explain", r"\bexplain\b", False),
    ("copy", r"\bcopy\b", False),
    ("vacuum_analyze", r"\b(?:vacuum|analyze)\b", False),
    ("connect_by", r"\bconnect\s+by\b", True),
    ("pivot", r"\bpivot\b", True),
    ("keep_dense_rank", r"\bkeep\s*\(\s*dense_rank\b", True),
    ("package_ddl", r"\b(?:create|alter)\s+(?:or\s+replace\s+)?package\b", True),
    ("minus", r"\bminus\b", True),
    ("model_clause", r"\bmodel\s+(?:dimension|partition|return|reference|main)\b", True),
]


def compiled_construct_probes(dialect):
    out = {}
    for key, pattern, oracle_only in CONSTRUCT_PROBES:
        if dialect == "pg" and oracle_only:
            continue
        out[key] = re.compile(pattern)
    return out


DOLLAR_BODY_CONSTRUCTS = ("dynamic_sql", "exception_handler")


def detect_constructs(sql, tokens, probes):
    text = normalized_sql(tokens)
    found = {key for key, rx in probes.items() if rx.search(text)}
    # PostgreSQL DO bodies are dollar-quoted and the tokenizer folds the whole
    # body to 'str'; inspect the raw body for constructs that live inside it.
    if "$" in sql:
        raw = sql.lower()
        for key in DOLLAR_BODY_CONSTRUCTS:
            rx = probes.get(key)
            if rx is not None and rx.search(raw):
                found.add(key)
    return found


# ---------------------------------------------------------------------------
# Evidence and catalog loading
# ---------------------------------------------------------------------------

def _detect_git_commit():
    try:
        root = Path(__file__).resolve().parent.parent
        out = subprocess.check_output(
            ["git", "-C", str(root), "rev-parse", "--short", "HEAD"],
            stderr=subprocess.DEVNULL, text=True).strip()
        return out or "unknown"
    except Exception:
        return "unknown"


def _load_run_summary(query_files, explicit_path=None):
    candidates = []
    if explicit_path:
        candidates.append(Path(explicit_path))
    else:
        for qf in query_files:
            candidates.append(qf.parent / "summary.json")
            candidates.append(qf.parent.parent / "summary.json")
    for path in candidates:
        if path.is_file():
            try:
                return str(path), json.loads(path.read_text(encoding="utf-8"))
            except Exception:
                continue
    return None, None


def resolve_query_files(raw_paths):
    files = []
    for raw in raw_paths:
        p = Path(raw)
        if p.is_dir():
            cand = p / "queries.jsonl"
            if not cand.exists():
                runs = sorted(p.glob("run-*/queries.jsonl"),
                              key=lambda q: q.stat().st_mtime)
                if runs:
                    cand = runs[-1]
            if not cand.exists():
                raise SystemExit(f"no queries.jsonl found under {p}")
            files.append(cand)
        elif p.is_file():
            files.append(p)
        else:
            raise SystemExit(f"queries path does not exist: {p}")
    return files


def load_queries(files):
    records = []
    for path in files:
        with path.open(encoding="utf-8") as fh:
            for lineno, line in enumerate(fh, 1):
                line = line.strip()
                if not line:
                    continue
                try:
                    rec = json.loads(line)
                except json.JSONDecodeError as exc:
                    raise SystemExit(f"{path}:{lineno}: invalid JSON: {exc}") from exc
                rec["_source"] = str(path)
                records.append(rec)
    return records


def load_manifest(args):
    if args.manifest:
        data = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
        source = str(Path(args.manifest))
    elif args.sqlsmith:
        proc = subprocess.run([args.sqlsmith, "--grammar-coverage"],
                              capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=120)
        if proc.returncode != 0:
            raise SystemExit("sqlsmith --grammar-coverage failed: " +
                             proc.stderr.strip())
        data = json.loads(proc.stdout)
        source = "sqlsmith --grammar-coverage"
    else:
        raise SystemExit("provide --manifest or --sqlsmith")
    if not str(data.get("format", "")).startswith("sqlsmith-grammar-coverage-"):
        raise SystemExit("manifest is not a sqlsmith grammar-coverage JSON")
    if "families" not in data or "productions" not in data:
        raise SystemExit("manifest lacks families/productions")
    return data, source


def redact_conninfo(target):
    # Do not persist connection strings: URI credentials, quoted values and
    # arbitrary libpq authentication options cannot be safely split on spaces.
    return "[redacted]" if target else "target"


def run_psql_json(psql, target, sql):
    cmd = [psql, "-X", "-q", "-t", "-A", "-d", target, "-c", sql]
    proc = subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=180)
    if proc.returncode != 0:
        raise SystemExit("psql catalog query failed: " + proc.stderr.strip())
    text = proc.stdout.strip()
    if not text:
        return []
    try:
        return json.loads(text)
    except json.JSONDecodeError as exc:
        raise SystemExit("psql did not return JSON: " + text[:300]) from exc


def run_psql_scalar(psql, target, sql):
    cmd = [psql, "-X", "-q", "-t", "-A", "-d", target, "-c", sql]
    proc = subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=60)
    if proc.returncode != 0:
        raise SystemExit("psql query failed: " + proc.stderr.strip())
    return proc.stdout.strip()


def strip_sql_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text or "", flags=re.S)
    text = re.sub(r"--[^\n]*", " ", text)
    return text


def parse_package_members(source):
    text = strip_sql_comments(source)
    return sorted({m.group(1).lower() for m in re.finditer(
        r"\b(?:FUNCTION|PROCEDURE)\s+([A-Za-z_][A-Za-z0-9_$#]*)",
        text, flags=re.I)})


def capture_catalog(psql, target, dialect):
    server_version = run_psql_scalar(psql, target,
                                     "SELECT current_setting('server_version');")
    compatible_mode = run_psql_scalar(
        psql, target,
        "SELECT current_setting('ivorysql.compatible_mode', true);")
    if dialect == "pg" and compatible_mode.lower() == "oracle":
        raise SystemExit("target is in IvorySQL Oracle mode but --dialect pg "
                         "was requested")
    if dialect == "ivorysql_oracle" and compatible_mode and \
            compatible_mode.lower() != "oracle":
        raise SystemExit("target compatible_mode='%s', expected oracle" %
                         compatible_mode)

    if dialect == "ivorysql_oracle":
        scope_filter = "n.nspname IN ('pg_catalog', 'sys')"
    else:
        scope_filter = "n.nspname = 'pg_catalog'"
    fn_sql = f"""
WITH impl(oid) AS (
  SELECT a.aggtransfn::oid FROM pg_aggregate a WHERE a.aggtransfn <> 0
  UNION SELECT a.aggfinalfn::oid FROM pg_aggregate a WHERE a.aggfinalfn <> 0
  UNION SELECT a.aggcombinefn::oid FROM pg_aggregate a WHERE a.aggcombinefn <> 0
  UNION SELECT a.aggserialfn::oid FROM pg_aggregate a WHERE a.aggserialfn <> 0
  UNION SELECT a.aggdeserialfn::oid FROM pg_aggregate a WHERE a.aggdeserialfn <> 0
  UNION SELECT a.aggmtransfn::oid FROM pg_aggregate a WHERE a.aggmtransfn <> 0
  UNION SELECT a.aggminvtransfn::oid FROM pg_aggregate a WHERE a.aggminvtransfn <> 0
  UNION SELECT a.aggmfinalfn::oid FROM pg_aggregate a WHERE a.aggmfinalfn <> 0
  UNION SELECT c.castfunc::oid FROM pg_cast c WHERE c.castfunc <> 0
  UNION SELECT t.typinput::oid FROM pg_type t WHERE t.typinput <> 0
  UNION SELECT t.typoutput::oid FROM pg_type t WHERE t.typoutput <> 0
  UNION SELECT t.typreceive::oid FROM pg_type t WHERE t.typreceive <> 0
  UNION SELECT t.typsend::oid FROM pg_type t WHERE t.typsend <> 0
  UNION SELECT t.typmodin::oid FROM pg_type t WHERE t.typmodin <> 0
  UNION SELECT t.typmodout::oid FROM pg_type t WHERE t.typmodout <> 0
  UNION SELECT t.typanalyze::oid FROM pg_type t WHERE t.typanalyze <> 0
  UNION SELECT t.typsubscript::oid FROM pg_type t WHERE t.typsubscript <> 0
  UNION SELECT o.oprcode::oid FROM pg_operator o WHERE o.oprcode <> 0
  UNION SELECT o.oprrest::oid FROM pg_operator o WHERE o.oprrest <> 0
  UNION SELECT o.oprjoin::oid FROM pg_operator o WHERE o.oprjoin <> 0
  UNION SELECT tr.trffromsql::oid FROM pg_transform tr WHERE tr.trffromsql <> 0
  UNION SELECT tr.trftosql::oid FROM pg_transform tr WHERE tr.trftosql <> 0
)
SELECT COALESCE(json_agg(row_to_json(x) ORDER BY x.scope, x.name), '[]'::json)
FROM (
  SELECT DISTINCT n.nspname AS scope, p.proname AS name
  FROM pg_proc p JOIN pg_namespace n ON n.oid = p.pronamespace
  WHERE {scope_filter}
    AND p.proname !~ '^_'
    AND p.oid NOT IN (SELECT oid FROM impl)
    AND p.prorettype NOT IN ('internal'::regtype, 'trigger'::regtype,
      'event_trigger'::regtype, 'language_handler'::regtype,
      'fdw_handler'::regtype, 'index_am_handler'::regtype,
      'table_am_handler'::regtype, 'tsm_handler'::regtype)
    AND p.proname !~ '^(ora_|dbms_|utl_)'
) x;
"""
    functions = run_psql_json(psql, target, fn_sql)

    type_scope = "n.nspname = 'pg_catalog'"
    if dialect == "ivorysql_oracle":
        type_scope = "n.nspname IN ('pg_catalog', 'sys')"
    type_sql = f"""
SELECT COALESCE(json_agg(row_to_json(x) ORDER BY x.scope, x.name), '[]'::json)
FROM (
  SELECT DISTINCT n.nspname AS scope, t.typname AS name, t.typtype AS typtype
  FROM pg_type t JOIN pg_namespace n ON n.oid = t.typnamespace
  WHERE {type_scope}
    AND t.typtype IN ('b', 'd', 'e', 'r', 'm')
    AND t.typelem = 0
    AND t.typname !~ '^_'
) x;
"""
    types = run_psql_json(psql, target, type_sql)

    packages = []
    if dialect == "ivorysql_oracle":
        pkg_sql = """
SELECT COALESCE(json_agg(row_to_json(x) ORDER BY x.name), '[]'::json)
FROM (
  SELECT n.nspname AS scope, pk.pkgname AS name, pk.pkgsrc AS source
  FROM pg_catalog.pg_package pk
  JOIN pg_namespace n ON n.oid = pk.pkgnamespace
  WHERE n.nspname = 'sys'
) x;
"""
        for row in run_psql_json(psql, target, pkg_sql):
            packages.append({
                "scope": row["scope"].lower(),
                "name": row["name"].lower(),
                "members": parse_package_members(row.get("source") or ""),
            })
    return {
        "format": CATALOG_FORMAT,
        "dialect": dialect,
        "server_version": server_version,
        "compatible_mode": compatible_mode.lower(),
        "source": "live_psql",
        "functions": functions,
        "types": types,
        "packages": packages,
    }


def load_catalog_snapshot(path, dialect):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if data.get("format") != CATALOG_FORMAT:
        raise SystemExit(f"{path}: not a {CATALOG_FORMAT} snapshot")
    if data.get("dialect") != dialect:
        raise SystemExit(f"{path}: snapshot dialect={data.get('dialect')} "
                         f"does not match --dialect {dialect}")
    return data


# ---------------------------------------------------------------------------
# Coverage computation
# ---------------------------------------------------------------------------

def _rate(covered, total):
    return round(covered / total, 6) if total else None


def _coverage(denom, verified, accepted):
    denom = set(denom)
    return {
        "covered": len(denom & verified),
        "denominator": len(denom),
        "rate": _rate(len(denom & verified), len(denom)),
        "accepted_covered": len(denom & accepted),
        "accepted_rate": _rate(len(denom & accepted), len(denom)),
    }


def compute_report(dialect, generator, records, manifest, snapshot):
    family_by_name = {f["name"]: f for f in manifest["families"]}
    gen_families = {name: f for name, f in family_by_name.items()
                    if generator in f.get("generators", [])}
    live_families = {name: f for name, f in gen_families.items()
                     if not f.get("syntax_only")}
    syntax_only_families = sorted(set(gen_families) - set(live_families))
    schedule_key = "default_scheduled_" + generator
    has_schedule_meta = any(schedule_key in f for f in live_families.values())
    if has_schedule_meta:
        scheduled_families = {
            name: f for name, f in live_families.items()
            if f.get(schedule_key, True)}
    else:
        scheduled_families = dict(live_families)
    excluded_scheduled_families = {}
    for name in sorted(set(live_families) - set(scheduled_families)):
        f = live_families[name]
        if not has_schedule_meta:
            reason = "syntax_only"
        elif f.get("ivory_supported") is False:
            reason = "matrix_unsupported"
        elif f.get("ivory_legacy_self_check"):
            reason = "legacy_self_check"
        else:
            reason = "manifest_disabled"
        excluded_scheduled_families[name] = reason
    prod_flag = "postgresql16" if dialect == "pg" else "ivorysql6_oracle"
    rules_total = set()
    rules_live = set()
    for prod in manifest["productions"]:
        if not prod.get(prod_flag) or generator not in prod.get("generators", []):
            continue
        rules_total.add(prod["name"])
        for fam in prod.get("families", []):
            f = gen_families.get(fam)
            if f and not f.get("syntax_only"):
                rules_live.add(prod["name"])
                break

    # Catalog inventories
    fn_scopes = defaultdict(set)
    fn_names = set()
    for row in snapshot.get("functions", []):
        name = row["name"].lower()
        fn_scopes[row["scope"].lower()].add(name)
        fn_names.add(name)
    type_surfaces, type_aliases, type_scopes = build_type_inventory(dialect, snapshot)
    package_members = {}
    for row in snapshot.get("packages", []):
        pkg = row["name"].lower()
        package_members[pkg] = {m.lower() for m in row.get("members", [])}
    packages_supported = dialect == "ivorysql_oracle" and bool(package_members)
    all_members = {f"{pkg}.{mem}" for pkg, mems in package_members.items()
                   for mem in mems}

    probes = compiled_construct_probes(dialect)
    app_constructs = set(probes)
    analyze_cache = {}

    def analyze(sql):
        if sql not in analyze_cache:
            toks = tokenize(sql)
            funcs, pkgs, members = detect_calls(toks, fn_names, package_members,
                                                package_members)
            types = detect_types(toks, type_aliases)
            constructs = detect_constructs(sql, toks, probes)
            analyze_cache[sql] = (funcs, pkgs, members, types, constructs)
        return analyze_cache[sql]

    status_counts = Counter()
    verified_families, accepted_families = set(), set()
    v_funcs, a_funcs = set(), set()
    v_pkgs, a_pkgs = set(), set()
    v_members, a_members = set(), set()
    v_types, a_types = set(), set()
    v_constructs, a_constructs = set(), set()
    verified_records = accepted_records = 0
    unattributed_verified = 0

    for rec in records:
        status = str(rec.get("status", "unknown"))
        status_counts[status] += 1
        sql = rec.get("sql") or ""
        if not executed(rec) or status not in ACCEPTED_STATUSES or not sql:
            continue
        accepted_records += 1
        is_verified = status in EXECUTION_OK_STATUSES
        if is_verified:
            verified_records += 1
        funcs, pkgs, members, types, constructs = analyze(sql)
        a_funcs |= funcs
        a_pkgs |= pkgs
        a_members |= members
        a_types |= types
        a_constructs |= constructs
        family = rec.get("family")
        if family:
            accepted_families.add(family)
        if is_verified:
            v_funcs |= funcs
            v_pkgs |= pkgs
            v_members |= members
            v_types |= types
            v_constructs |= constructs
            if family:
                verified_families.add(family)
                if family not in gen_families:
                    unattributed_verified += 1

    v_in_gen = verified_families & set(gen_families)
    a_in_gen = accepted_families & set(gen_families)
    v_live = v_in_gen & set(live_families)
    a_live = a_in_gen & set(live_families)
    v_scheduled = v_in_gen & set(scheduled_families)
    a_scheduled = a_in_gen & set(scheduled_families)
    v_rules = {gen_families[name]["grammar_rule"] for name in v_in_gen}
    a_rules = {gen_families[name]["grammar_rule"] for name in a_in_gen}

    # Grammar: productions, families, features
    prod_cov = _coverage(rules_total, v_rules, a_rules)
    live_prod_cov = _coverage(rules_live, v_rules, a_rules)
    prod_detail = {
        "denominator_key": manifest.get("generators", {}).get(generator, {}).get(
            "denominator_key", prod_flag),
        "total_denominator": len(rules_total),
        "covered": prod_cov["covered"],
        "rate": prod_cov["rate"],
        "accepted_covered": prod_cov["accepted_covered"],
        "accepted_rate": prod_cov["accepted_rate"],
        "live_denominator": len(rules_live),
        "live_covered": live_prod_cov["covered"],
        "live_rate": live_prod_cov["rate"],
        "live_accepted_covered": live_prod_cov["accepted_covered"],
        "live_accepted_rate": live_prod_cov["accepted_rate"],
        "syntax_only_only_rules": sorted(rules_total - rules_live),
        "missing": sorted(rules_total - v_rules),
        "live_missing": sorted(rules_live - v_rules),
        "accepted_missing": sorted(rules_total - a_rules),
    }
    fam_cov = _coverage(set(live_families), v_live, a_live)
    sched_cov = _coverage(set(scheduled_families), v_scheduled, a_scheduled)
    fam_detail = {
        "registered": len(gen_families),
        "live_denominator": len(live_families),
        "covered": fam_cov["covered"],
        "rate": fam_cov["rate"],
        "accepted_covered": fam_cov["accepted_covered"],
        "accepted_rate": fam_cov["accepted_rate"],
        "missing": sorted(set(live_families) - v_live),
        "accepted_missing": sorted(set(live_families) - a_live),
        "default_scheduled_denominator": len(scheduled_families),
        "default_scheduled_covered": sched_cov["covered"],
        "default_scheduled_rate": sched_cov["rate"],
        "default_scheduled_accepted_covered": sched_cov["accepted_covered"],
        "default_scheduled_accepted_rate": sched_cov["accepted_rate"],
        "default_scheduled_missing": sorted(
            set(scheduled_families) - v_scheduled),
        "default_scheduled_accepted_missing": sorted(
            set(scheduled_families) - a_scheduled),
        "default_scheduled_basis": (
            "manifest " + schedule_key if has_schedule_meta
            else "live_emittable fallback (manifest lacks schedule metadata)"),
        "excluded_from_default_schedule": excluded_scheduled_families,
        "syntax_only_families": syntax_only_families,
        "unattributed_executed_ok_records": unattributed_verified,
        "out_of_scope_families_executed_ok": sorted(verified_families - set(gen_families)),
    }

    feature_base = scheduled_families if has_schedule_meta else live_families
    features = sorted({f.get("feature") for f in feature_base.values()
                       if f.get("feature")})
    by_feature = {}
    v_features = {family_by_name[n].get("feature") for n in
                  (v_scheduled if has_schedule_meta else v_live)}
    a_features = {family_by_name[n].get("feature") for n in
                  (a_scheduled if has_schedule_meta else a_live)}
    for feat in features:
        fam_names = sorted(n for n, f in feature_base.items()
                           if f.get("feature") == feat)
        covered_names = sorted(n for n in fam_names if n in v_scheduled)
        by_feature[feat] = {
            "families_total": len(fam_names),
            "families_covered": len(covered_names),
            "covered": len(covered_names) > 0,
            "families_missing": [n for n in fam_names
                                 if n not in v_scheduled],
        }
    feature_cov = _coverage(features, v_features, a_features)

    # Functions, types, packages
    func_detail = _coverage(fn_names, v_funcs, a_funcs)
    func_detail.update({
        "by_scope": {scope: _coverage(names, v_funcs, a_funcs)
                     for scope, names in sorted(fn_scopes.items())},
        "covered_names": sorted(fn_names & v_funcs),
        "accepted_covered_names": sorted(fn_names & a_funcs),
        "missing": sorted(fn_names - v_funcs),
        "scope_note": "functions matched by case-normalized identifier name; "
                      "catalog function overloads collapse to distinct names",
    })
    type_detail = _coverage(type_surfaces, v_types, a_types)
    type_detail.update({
        "by_scope": {scope: _coverage(names, v_types, a_types)
                     for scope, names in sorted(type_scopes.items())},
        "covered_types": sorted(type_surfaces & v_types),
        "accepted_covered_types": sorted(type_surfaces & a_types),
        "missing": sorted(type_surfaces - v_types),
        "sql_aliases": {k: v for k, v in sorted(type_aliases.items())
                        if k != v},
        "scope_note": "observed via ::, CAST(... AS type), typed literals and "
                      "CREATE/ALTER TABLE column type positions; SQL aliases "
                      "are normalized to catalog surface names",
    })
    construct_cov = _coverage(app_constructs, v_constructs, a_constructs)
    construct_detail = {
        "scope": "curated clause/expression probes over normalized successfully executed SQL; "
                 "top-level statement grammar is measured separately",
        "covered": construct_cov["covered"],
        "denominator": construct_cov["denominator"],
        "rate": construct_cov["rate"],
        "accepted_covered": construct_cov["accepted_covered"],
        "accepted_rate": construct_cov["accepted_rate"],
        "covered_constructs": sorted(app_constructs & v_constructs),
        "missing": sorted(app_constructs - v_constructs),
        "accepted_missing": sorted(app_constructs - a_constructs),
    }

    if packages_supported:
        pkg_names = set(package_members)
        pkg_cov = _coverage(pkg_names, v_pkgs, a_pkgs)
        mem_cov = _coverage(all_members, v_members, a_members)
        pkg_by_pkg = {}
        for pkg in sorted(package_members):
            mems = {f"{pkg}.{m}" for m in package_members[pkg]}
            cov_mems = sorted(mems & v_members)
            pkg_by_pkg[pkg] = {
                "covered": pkg in v_pkgs,
                "accepted_covered": pkg in a_pkgs,
                "members_total": len(mems),
                "members_covered": len(cov_mems),
                "members_missing": sorted(mems - v_members),
            }
        packages_detail = {
            "supported": True,
            "scope": "built-in sys.pg_package packages and declared "
                     "FUNCTION/PROCEDURE members matched from pkg.member calls",
            "packages": {
                **_coverage(pkg_names, v_pkgs, a_pkgs),
                "covered_names": sorted(pkg_names & v_pkgs),
                "accepted_covered_names": sorted(pkg_names & a_pkgs),
                "missing": sorted(pkg_names - v_pkgs),
            },
            "members": {
                **_coverage(all_members, v_members, a_members),
                "covered_names": sorted(all_members & v_members),
                "accepted_covered_names": sorted(all_members & a_members),
                "missing": sorted(all_members - v_members),
            },
            "by_package": pkg_by_pkg,
        }
    else:
        packages_detail = {
            "supported": False,
            "reason": "PostgreSQL has no package concept; package coverage is "
                      "only applicable to dialect=ivorysql_oracle",
            "packages": {"covered": 0, "denominator": 0, "rate": None,
                         "accepted_covered": 0, "accepted_rate": None},
            "members": {"covered": 0, "denominator": 0, "rate": None,
                        "accepted_covered": 0, "accepted_rate": None},
            "by_package": {},
        }

    summary = {
        "grammar": {
            "statement_productions": {
                "covered": prod_detail["covered"],
                "denominator": prod_detail["total_denominator"],
                "rate": prod_detail["rate"],
                "live_covered": prod_detail["live_covered"],
                "live_denominator": prod_detail["live_denominator"],
                "live_rate": prod_detail["live_rate"],
            },
            "statement_families": {
                "covered": fam_detail["covered"],
                "denominator": fam_detail["live_denominator"],
                "rate": fam_detail["rate"],
                "default_scheduled_covered":
                    fam_detail["default_scheduled_covered"],
                "default_scheduled_denominator":
                    fam_detail["default_scheduled_denominator"],
                "default_scheduled_rate":
                    fam_detail["default_scheduled_rate"],
            },
            "syntax_constructs": {
                "covered": construct_detail["covered"],
                "denominator": construct_detail["denominator"],
                "rate": construct_detail["rate"],
            },
        },
        "functions": {
            "covered": func_detail["covered"],
            "denominator": func_detail["denominator"],
            "rate": func_detail["rate"],
        },
        "features": {
            "covered": feature_cov["covered"],
            "denominator": feature_cov["denominator"],
            "rate": feature_cov["rate"],
        },
        "packages": {
            "supported": packages_supported,
            "packages": packages_detail["packages"],
            "members": packages_detail["members"],
        },
        "types": {
            "covered": type_detail["covered"],
            "denominator": type_detail["denominator"],
            "rate": type_detail["rate"],
        },
    }

    return {
        "format": REPORT_FORMAT,
        "dialect": dialect,
        "generator": generator,
        "semantics": {
            "execution_ok_statuses": sorted(EXECUTION_OK_STATUSES),
            "independent_host_relation_kinds": sorted(INDEPENDENT_HOST_RELATIONS),
            "accepted_statuses": sorted(ACCEPTED_STATUSES),
            "primary_definition": "lexical covered means observed in a SQL "
                                  "record explicitly executed with status ok; "
                                  "accepted adds executed expected_error and "
                                  "result_mismatch. Neither proves actual "
                                  "subexpression evaluation or semantic correctness.",
            "independent_definition": "verified_records is an alias for "
                                      "independent_host_relation_pass_records; "
                                      "no token-based independent attribution.",
            "function_matching": "case-normalized call identifiers / catalog "
                                 "distinct names",
            "type_matching": "type contexts only (::, CAST, typed literals, "
                             "CREATE/ALTER TABLE columns), aliases normalized",
            "package_matching": "pkg.member calls against parsed pkg_package "
                                "declarations",
            "grammar_matching": "manifest family -> grammar_rule observed in "
                                "successfully executed SQL; constructs are curated "
                                "clause/expression probes",
        },
        "queries": {
            "records": len(records),
            "status_counts": dict(sorted(status_counts.items())),
            "accepted_records": accepted_records,
            "executed_records": sum(executed(r) for r in records),
            "executed_ok_records": verified_records,
            "checked_records": sum(checked(r) for r in records),
            "matched_records": sum(matched(r) for r in records),
            "independent_host_relation_pass_records": sum(
                independent_relation(r) for r in records),
            "verified_records": sum(independent_relation(r) for r in records),
            "execution_flag_missing_records": sum(
                "executed" not in r for r in records),
        },
        "summary": summary,
        "dimensions": {
            "grammar": {
                "statement_productions": prod_detail,
                "statement_families": fam_detail,
                "features": {
                    **_coverage(features, v_features, a_features),
                    "by_feature": by_feature,
                    "missing": [f for f in features if f not in v_features],
                    "accepted_missing": [f for f in features if f not in a_features],
                },
                "syntax_constructs": construct_detail,
            },
            "functions": {**func_detail,
                "measurement": "lexical_occurrence_in_successful_sql",
                "independent_signature_verification": "NOT_MEASURED"},
            "types": {**type_detail,
                "measurement": "lexical_type_context_in_successful_sql",
                "independent_semantic_verification": "NOT_MEASURED"},
            "packages": {**packages_detail,
                "measurement": "lexical_occurrence_in_successful_sql",
                "independent_member_verification": "NOT_MEASURED"},
        },
    }


INVENTORY_FORMAT = "sqlsmith-builtin-inventory-v1"
INVENTORY_REPORT_FORMAT = "sqlsmith-builtin-coverage-v2"
ORDINARY_FUNCTION_KINDS = (
    "function", "aggregate", "window_function", "set_returning")
PACKAGE_FUNCTION_KIND = "package_function"
PACKAGE_PROCEDURE_KIND = "package_procedure"
RISK_LABELS = {
    "pure": "A",
    "session_state": "B",
    "transaction": "C",
    "resource": "D",
    "needs_review": "E",
    "unsupported": "E",
}


def load_inventory(path):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if data.get("format") != INVENTORY_FORMAT:
        raise SystemExit(f"{path}: not a {INVENTORY_FORMAT} inventory")
    if not isinstance(data.get("targets"), list):
        raise SystemExit(f"{path}: inventory lacks targets list")
    return data


def _target_cov(targets, executed, matched_ids, checked_ids):
    ids = {t["id"] for t in targets}
    ex = ids & executed
    ver = ids & matched_ids
    ch = ids & checked_ids
    return {
        "covered": len(ver),
        "matched_covered": len(ver),
        "checked_covered": len(ch),
        "independent_verified_covered": None,
        "independent_verification": "NOT_MEASURED",
        "denominator": len(ids),
        "rate": _rate(len(ver), len(ids)),
        "executed_covered": len(ex),
        "executed_rate": _rate(len(ex), len(ids)),
        "covered_names": sorted(ver),
        "executed_names": sorted(ex),
        "missing": sorted(ids - ver),
        "executed_unmatched": sorted(ex - ver),
        "executed_unverified": sorted(ex),  # no attributable independent oracle
    }


def _target_brief(t):
    return {
        "id": t["id"],
        "kind": t.get("kind"),
        "schema": t.get("schema"),
        "package": t.get("package") or "",
        "name": t.get("name"),
        "signature": t.get("signature"),
        "restype": t.get("restype") or "",
        "risk": t.get("risk"),
        "risk_label": RISK_LABELS.get(t.get("risk", ""), "?"),
        "filter_reason": t.get("filter_reason") or "",
    }


def inventory_coverage(inventory, records):
    """Measure built-in coverage strictly from evidence target_ids.

    A target ID proves intended invocation in an executed statement, not
    which overload the server resolved. Checked and matched contracts are
    tracked separately. Current query-level evidence does not independently
    attribute semantic correctness to each target.
    """
    targets = inventory.get("targets", [])
    by_id = {t["id"]: t for t in targets}
    executed_ids = set()
    checked_ids = set()
    matched_ids = set()
    target_statuses = defaultdict(Counter)
    target_check_kinds = defaultdict(set)
    target_matched_kinds = defaultdict(set)
    target_records = Counter()
    unknown_ids = set()

    for rec in records:
        ids = rec.get("target_ids") or []
        if not ids:
            continue
        status = str(rec.get("status", "unknown"))
        check_kind = str(rec.get("check_kind", "") or "")
        executed_flag = executed(rec)
        for tid in ids:
            if tid not in by_id:
                unknown_ids.add(tid)
                continue
            target_records[tid] += 1
            target_statuses[tid][status] += 1
            if not executed_flag:
                continue
            executed_ids.add(tid)
            if check_kind:
                target_check_kinds[tid].add(check_kind)
            if checked(rec):
                checked_ids.add(tid)
            if matched(rec):
                matched_ids.add(tid)
                target_matched_kinds[tid].add(check_kind)

    def group(kinds=None, package=None):
        selected = []
        for t in targets:
            if kinds is not None and t.get("kind") not in kinds:
                continue
            if package is not None and (t.get("package") or "") != package:
                continue
            selected.append(t)
        return selected

    ordinary_all = group(ORDINARY_FUNCTION_KINDS)
    ordinary_targetable = [t for t in ordinary_all if t.get("targetable", True)]
    pkg_func_all = group((PACKAGE_FUNCTION_KIND,))
    pkg_func_targetable = [t for t in pkg_func_all if t.get("targetable", True)]
    pkg_proc_all = group((PACKAGE_PROCEDURE_KIND,))
    pkg_proc_targetable = [t for t in pkg_proc_all if t.get("targetable", True)]
    pkg_members_all = pkg_func_all + pkg_proc_all
    pkg_members_targetable = pkg_func_targetable + pkg_proc_targetable
    standalone_all = group(("standalone_procedure",))
    standalone_targetable = [t for t in standalone_all if t.get("targetable", True)]

    by_kind = Counter(t.get("kind", "unknown") for t in targets)
    targetable_by_kind = Counter(t.get("kind", "unknown")
                                 for t in targets if t.get("targetable", True))
    non_targetable = [t for t in targets if not t.get("targetable", True)]
    non_targetable_reasons = Counter(
        (t.get("filter_reason") or "unspecified") for t in non_targetable)
    non_targetable_by_kind = Counter(
        (t.get("kind", "unknown"), t.get("filter_reason") or "unspecified")
        for t in non_targetable)
    by_schema = Counter(t.get("schema") or "" for t in targets)

    risk_summary = {}
    for risk in sorted({t.get("risk", "") for t in targets}):
        all_r = [t for t in targets if t.get("risk") == risk]
        tar_r = [t for t in all_r if t.get("targetable", True)]
        risk_summary[risk] = {
            "label": RISK_LABELS.get(risk, "?"),
            "catalog": len(all_r),
            "targetable": len(tar_r),
            "executed": len({t["id"] for t in tar_r} & executed_ids),
            "matched": len({t["id"] for t in tar_r} & matched_ids),
            "checked": len({t["id"] for t in tar_r} & checked_ids),
            "verified": None,
        }

    package_names = sorted({t.get("package") or ""
                            for t in pkg_members_all if t.get("package")})
    by_package = {}
    verified_packages = 0
    fully_verified_packages = 0
    executed_packages = 0
    for pkg in package_names:
        members = [t for t in pkg_members_all if t.get("package") == pkg]
        members_t = [t for t in members if t.get("targetable", True)]
        m_cov = _target_cov(members_t, executed_ids, matched_ids, checked_ids)
        pkg_ver_ids = {t["id"] for t in members_t} & matched_ids
        pkg_ex_ids = {t["id"] for t in members_t} & executed_ids
        covered = bool(pkg_ver_ids)
        if covered:
            verified_packages += 1
        if members_t and len(pkg_ver_ids) == len(members_t):
            fully_verified_packages += 1
        if pkg_ex_ids:
            executed_packages += 1
        filtered = [t for t in members if not t.get("targetable", True)]
        by_package[pkg] = {
            "covered": covered,
            "executed": bool(pkg_ex_ids),
            "fully_matched": bool(members_t and len(pkg_ver_ids) == len(members_t)),
            "fully_verified": None,
            "members_total": len(members),
            "members_targetable": len(members_t),
            "members_executed": len(pkg_ex_ids),
            "members_matched": len(pkg_ver_ids),
            "members_checked": len({t["id"] for t in members_t} & checked_ids),
            "members_verified": None,
            "members_missing": m_cov["missing"],
            "members_executed_unverified": m_cov["executed_unverified"],
            "non_targetable": [_target_brief(t) for t in filtered],
            "non_targetable_reasons": dict(sorted(Counter(
                t.get("filter_reason") or "unspecified"
                for t in filtered).items())),
            "package_functions": _target_cov(
                [t for t in members_t if t.get("kind") == PACKAGE_FUNCTION_KIND],
                executed_ids, matched_ids, checked_ids),
            "package_procedures": _target_cov(
                [t for t in members_t if t.get("kind") == PACKAGE_PROCEDURE_KIND],
                executed_ids, matched_ids, checked_ids),
        }

    all_targetable = [t for t in targets if t.get("targetable", True)]
    missing_targetable = [
        _target_brief(t) for t in all_targetable if t["id"] not in matched_ids]
    executed_unverified = [
        _target_brief(t) for t in all_targetable
        if t["id"] in executed_ids and t["id"] not in matched_ids]
    non_targetable_detail = []
    for t in non_targetable:
        brief = _target_brief(t)
        non_targetable_detail.append(brief)

    check_kind_counts = Counter()
    for tid in matched_ids:
        for ck in target_matched_kinds.get(tid, set()):
            check_kind_counts[ck] += 1

    ordinary_cov = _target_cov(ordinary_targetable, executed_ids, matched_ids, checked_ids)
    pkg_func_cov = _target_cov(pkg_func_targetable, executed_ids, matched_ids, checked_ids)
    pkg_proc_cov = _target_cov(pkg_proc_targetable, executed_ids, matched_ids, checked_ids)
    pkg_members_cov = _target_cov(pkg_members_targetable, executed_ids, matched_ids, checked_ids)
    standalone_cov = _target_cov(standalone_targetable, executed_ids, matched_ids, checked_ids)

    catalog_surface = {
        "total_targets": len(targets),
        "by_kind": dict(sorted(by_kind.items())),
        "targetable_by_kind": dict(sorted(targetable_by_kind.items())),
        "targetable": len(all_targetable),
        "non_targetable": len(non_targetable),
        "by_schema": dict(sorted(by_schema.items())),
        "has_sys_package_table": inventory.get("has_sys_package_table"),
        "sys_packages_loaded": inventory.get("sys_packages_loaded"),
        "server_version": inventory.get("server_version"),
        "compatible_mode": inventory.get("compatible_mode"),
    }

    return {
        "format": INVENTORY_REPORT_FORMAT,
        "measurement": "evidence target_ids from live built-in inventory",
        "catalog_surface": catalog_surface,
        "explicit_function_matrix": {
            **ordinary_cov,
            "scope": "targetable scalar/aggregate/window/set-returning "
                     "built-in functions (pg_catalog + sys)",
            "non_targetable": [_target_brief(t) for t in ordinary_all
                               if not t.get("targetable", True)],
        },
        "package_functions": pkg_func_cov,
        "package_procedures": pkg_proc_cov,
        "package_members": pkg_members_cov,
        "standalone_procedures": standalone_cov,
        "packages": {
            "supported": bool(package_names),
            "denominator": len(package_names),
            "covered": verified_packages,
            "rate": _rate(verified_packages, len(package_names)),
            "executed_covered": executed_packages,
            "executed_rate": _rate(executed_packages, len(package_names)),
            "fully_matched": fully_verified_packages,
            "fully_verified": None,
            "fully_matched_rate": _rate(fully_verified_packages, len(package_names)),
            "fully_verified_rate": None,
            "covered_names": sorted(p for p, d in by_package.items() if d["covered"]),
            "executed_names": sorted(p for p, d in by_package.items() if d["executed"]),
            "fully_matched_names": sorted(
                p for p, d in by_package.items() if d["fully_matched"]),
            "fully_verified_names": [],
            "missing": sorted(p for p, d in by_package.items()
                              if not d["covered"]),
            "by_package": by_package,
        },
        "risk_classes": risk_summary,
        "check_kinds": dict(sorted(check_kind_counts.items())),
        "missing_targetable": missing_targetable,
        "executed_unmatched": executed_unverified,
        "executed_unverified": [_target_brief(t) for t in all_targetable
                                if t["id"] in executed_ids],
        "independent_target_verification": "NOT_MEASURED",
        "non_targetable": non_targetable_detail,
        "non_targetable_reasons": dict(sorted(non_targetable_reasons.items())),
        "non_targetable_by_kind": [
            {"kind": k[0], "reason": k[1], "count": v}
            for k, v in sorted(non_targetable_by_kind.items())
        ],
        "unknown_target_ids": sorted(unknown_ids),
    }


def _group_summary(cov):
    return {
        "covered": cov["covered"],
        "denominator": cov["denominator"],
        "rate": cov["rate"],
        "executed_covered": cov["executed_covered"],
        "executed_rate": cov["executed_rate"],
        "checked_covered": cov.get("checked_covered"),
        "matched_covered": cov.get("matched_covered"),
        "independent_verified_covered": cov.get("independent_verified_covered"),
    }


def attach_inventory(report, inventory, records):
    """Overlay inventory/evidence-based built-in coverage onto a report."""
    ic = inventory_coverage(inventory, records)
    report.setdefault("dimensions", {})["builtin_catalog"] = ic

    old_functions = report["dimensions"].get("functions", {})
    fm = ic["explicit_function_matrix"]
    report["dimensions"]["functions"] = {
        **_group_summary(fm),
        "catalog_surface": ic["catalog_surface"],
        "explicit_function_matrix": fm,
        "measurement": "inventory_target_evidence",
        "check_kinds": ic["check_kinds"],
        "missing": fm["missing"],
        "executed_unverified": fm["executed_unverified"],
        "non_targetable": fm["non_targetable"],
        "tokenizer_measurement": old_functions,
        "scope_note": "target IDs are intended invocations. Covered means "
                      "matched result contract, not independent verification.",
    }

    old_packages = report["dimensions"].get("packages", {})
    pkg = ic["packages"]
    report["dimensions"]["packages"] = {
        "supported": pkg["supported"],
        "measurement": "inventory_target_evidence",
        "scope": "built-in sys.pg_package members from the live inventory; "
                 "matched requires an executed successful result check",
        "packages": {
            "covered": pkg["covered"],
            "denominator": pkg["denominator"],
            "rate": pkg["rate"],
            "executed_covered": pkg["executed_covered"],
            "executed_rate": pkg["executed_rate"],
            "fully_matched": pkg["fully_matched"],
            "fully_verified": pkg["fully_verified"],
            "fully_matched_rate": pkg["fully_matched_rate"],
            "fully_verified_rate": pkg["fully_verified_rate"],
            "covered_names": pkg["covered_names"],
            "executed_names": pkg["executed_names"],
            "fully_verified_names": pkg["fully_verified_names"],
            "missing": pkg["missing"],
        },
        "members": {
            **_group_summary(ic["package_members"]),
            "covered_names": ic["package_members"]["covered_names"],
            "executed_names": ic["package_members"]["executed_names"],
            "missing": ic["package_members"]["missing"],
            "executed_unverified": ic["package_members"]["executed_unverified"],
        },
        "package_functions": {
            **_group_summary(ic["package_functions"]),
            "covered_names": ic["package_functions"]["covered_names"],
            "missing": ic["package_functions"]["missing"],
        },
        "package_procedures": {
            **_group_summary(ic["package_procedures"]),
            "covered_names": ic["package_procedures"]["covered_names"],
            "missing": ic["package_procedures"]["missing"],
        },
        "by_package": pkg["by_package"],
        "risk_classes": ic["risk_classes"],
        "non_targetable_reasons": ic["non_targetable_reasons"],
        "non_targetable": ic["non_targetable"],
        "tokenizer_measurement": old_packages,
    }

    summary = report.setdefault("summary", {})
    summary["functions"] = {
        **_group_summary(fm),
        "catalog_surface": ic["catalog_surface"]["total_targets"],
        "measurement": "inventory_target_evidence",
    }
    summary["packages"] = {
        "supported": pkg["supported"],
        "packages": {
            "covered": pkg["covered"],
            "denominator": pkg["denominator"],
            "rate": pkg["rate"],
            "executed_covered": pkg["executed_covered"],
            "fully_matched": pkg["fully_matched"],
            "fully_verified": pkg["fully_verified"],
        },
        "members": {
            **_group_summary(ic["package_members"]),
        },
        "package_functions": _group_summary(ic["package_functions"]),
        "package_procedures": _group_summary(ic["package_procedures"]),
        "risk_classes": ic["risk_classes"],
    }

    semantics = report.setdefault("semantics", {})
    semantics["builtin_target_matching"] = (
        "evidence records carry target_ids from the live built-in inventory; "
        "executed means an explicitly executed record references the intended ID; "
        "matched means an actual result contract passed. Resolved overload and "
        "independent per-target correctness are NOT_MEASURED.")
    semantics["legacy_function_matching"] = (
        "tokenizer-based identifier coverage is preserved under "
        "dimensions.functions.tokenizer_measurement")
    semantics["inventory_matched_check_kinds"] = sorted(ic["check_kinds"])

    for name, pred in (("executed_target_ids", executed),
                       ("checked_target_ids", checked),
                       ("matched_target_ids", matched)):
        report["queries"][name] = len({
            tid for rec in records for tid in (rec.get("target_ids") or [])
            if pred(rec)})
    report["queries"]["verified_target_ids"] = None
    report["queries"]["independent_target_verification"] = "NOT_MEASURED"
    report["inputs"] = report.get("inputs", {})
    report["inputs"]["inventory_format"] = inventory.get("format")
    report["inputs"]["inventory_counts"] = ic["catalog_surface"]
    return report


def format_summary(report):
    s = report["summary"]
    lines = [
        f"Dialect: {report['dialect']} (generator {report['generator']})",
        f"Queries: {report['queries']['records']} records, "
        f"executed={report['queries']['executed_records']}, "
        f"ok={report['queries']['executed_ok_records']}, "
        f"checked={report['queries']['checked_records']}, "
        f"matched={report['queries']['matched_records']}, "
        f"independent host relations={report['queries']['verified_records']}, "
        f"accepted={report['queries']['accepted_records']}",
    ]
    gp = s["grammar"]["statement_productions"]
    gf = s["grammar"]["statement_families"]
    gc = s["grammar"]["syntax_constructs"]
    lines.append(
        f"Grammar: productions {gp['live_covered']}/{gp['live_denominator']} "
        f"live ({gp['covered']}/{gp['denominator']} total), "
        f"families {gf['covered']}/{gf['denominator']} live "
        f"({gf.get('default_scheduled_covered')}/"
        f"{gf.get('default_scheduled_denominator')} default-scheduled), "
        f"constructs {gc['covered']}/{gc['denominator']}")
    for key, label in (("functions", "Function occurrence/contract"),
                       ("features", "Feature occurrence"),
                       ("types", "Type occurrence")):
        d = s[key]
        rate = "n/a" if d["rate"] is None else f"{d['rate'] * 100:.2f}%"
        lines.append(f"{label}: {d['covered']}/{d['denominator']} ({rate})")
    p = s["packages"]
    if p["supported"]:
        pk, pm = p["packages"], p["members"]
        lines.append(
            f"Packages: {pk['covered']}/{pk['denominator']} packages, "
            f"{pm['covered']}/{pm['denominator']} members")
    else:
        lines.append("Packages: not applicable for PostgreSQL")
    bc = report.get("dimensions", {}).get("builtin_catalog")
    if bc:
        cs = bc["catalog_surface"]
        fm = bc["explicit_function_matrix"]
        lines.append(
            f"Built-in catalog: {cs['targetable']}/{cs['total_targets']} "
            f"targetable ({cs['non_targetable']} filtered); "
            f"function matrix contract-matched={fm['covered']}/{fm['denominator']}, "
            f"executed={fm['executed_covered']}/{fm['denominator']}")
        pf = bc["package_functions"]
        pp = bc["package_procedures"]
        lines.append(
            f"Built-in package calls: functions contract-matched={pf['covered']}/"
            f"{pf['denominator']} executed={pf['executed_covered']}/"
            f"{pf['denominator']}; procedures contract-matched={pp['covered']}/"
            f"{pp['denominator']} executed={pp['executed_covered']}/"
            f"{pp['denominator']}")
        if bc["risk_classes"]:
            parts = []
            for risk, d in sorted(bc["risk_classes"].items()):
                parts.append(
                    f"{d['label']}={risk}: contract-matched {d['matched']}/"
                    f"{d['targetable']} (executed {d['executed']})")
            lines.append("Risk classes: " + "; ".join(parts))
        if bc.get("executed_unmatched"):
            lines.append(
                f"Executed without a matched result contract: "
                f"{len(bc['executed_unmatched'])}")
        lines.append("Independent per-signature correctness: NOT_MEASURED")
        if bc.get("unknown_target_ids"):
            lines.append(
                f"Unknown target ids in evidence: "
                f"{len(bc['unknown_target_ids'])}")
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Execution-backed grammar/function/feature/package/type "
                    "coverage for pg_fuzz evidence runs")
    ap.add_argument("--dialect", required=True,
                    choices=("pg", "ivorysql_oracle"))
    ap.add_argument("--queries", action="append", required=True,
                    help="queries.jsonl file or evidence run directory (repeatable)")
    ap.add_argument("--manifest", help="saved sqlsmith --grammar-coverage JSON")
    ap.add_argument("--sqlsmith", help="sqlsmith binary used to obtain manifest")
    ap.add_argument("--catalog-snapshot", help="saved catalog snapshot JSON")
    ap.add_argument("--psql", help="psql executable for live catalog snapshot")
    ap.add_argument("--target", help="psql conninfo string for live catalog snapshot")
    ap.add_argument("--catalog-out", help="write live catalog snapshot to this path")
    ap.add_argument("--inventory",
                    help="builtin_inventory.json emitted by sqlsmith; "
                         "auto-detected beside queries.jsonl when omitted")
    ap.add_argument("--report", help="write full JSON report to this path")
    ap.add_argument("--commit", help="git commit recorded in report metadata "
                                     "(defaults to git HEAD or env)")
    ap.add_argument("--run-summary", help="sqlsmith summary.json for run "
                                          "metadata (auto-detected beside queries)")
    ap.add_argument("--quiet", action="store_true", help="suppress summary stdout")
    args = ap.parse_args(argv)

    generator = "pg" if args.dialect == "pg" else "ivorysql_oracle"
    manifest, manifest_source = load_manifest(args)
    query_files = resolve_query_files(args.queries)
    records = load_queries(query_files)

    inventory = None
    inventory_source = None
    if args.inventory:
        inventory = load_inventory(args.inventory)
        inventory_source = str(Path(args.inventory))
    else:
        for qf in query_files:
            cand = qf.parent / "builtin_inventory.json"
            if cand.is_file():
                inventory = load_inventory(cand)
                inventory_source = str(cand)
                break

    if args.catalog_snapshot:
        snapshot = load_catalog_snapshot(args.catalog_snapshot, args.dialect)
        catalog_source = str(Path(args.catalog_snapshot))
        if args.catalog_out:
            raise SystemExit("--catalog-out requires live --psql/--target, "
                             "not --catalog-snapshot")
    else:
        if not args.psql or not args.target:
            raise SystemExit("provide --catalog-snapshot or both --psql and --target")
        snapshot = capture_catalog(args.psql, args.target, args.dialect)
        if args.catalog_out:
            out = Path(args.catalog_out)
            out.write_text(json.dumps(snapshot, indent=2, ensure_ascii=False,
                                      sort_keys=True) + "\n", encoding="utf-8")
        catalog_source = "live_psql (" + redact_conninfo(args.target) + ")"

    report = compute_report(args.dialect, generator, records, manifest, snapshot)
    summary_path, run_summary = _load_run_summary(query_files, args.run_summary)
    commit = (args.commit or os.environ.get("PGFUZZ_COMMIT")
              or _detect_git_commit())
    run_meta = None
    if run_summary is not None:
        run_meta = {
            "path": summary_path,
            "format": run_summary.get("format"),
            "version": run_summary.get("version"),
            "started_at": run_summary.get("started_at"),
            "finished_at": run_summary.get("finished_at"),
            "duration_ms": run_summary.get("duration_ms"),
            "seed": run_summary.get("seed"),
            "dialect": run_summary.get("dialect"),
            "options": run_summary.get("options"),
            "parser": run_summary.get("parser"),
            "result_verification": run_summary.get("result_verification"),
        }
    report["inputs"] = {
        "git_commit": commit,
        "report_generated_at": datetime.datetime.now(
            datetime.timezone.utc).isoformat(),
        "dialect": args.dialect,
        "generator": generator,
        "query_files": [str(p) for p in query_files],
        "manifest": manifest_source,
        "manifest_format": manifest.get("format"),
        "manifest_runtime_measured": manifest.get("coverage_semantics", {}).get(
            "runtime_measured", None),
        "manifest_generator_summary": manifest.get("generators", {}).get(
            generator, {}),
        "catalog": catalog_source,
        "catalog_server_version": snapshot.get("server_version"),
        "catalog_compatible_mode": snapshot.get("compatible_mode"),
        "catalog_counts": {
            "functions": len(snapshot.get("functions", [])),
            "types": len(snapshot.get("types", [])),
            "packages": len(snapshot.get("packages", [])),
        },
        "inventory": inventory_source,
        "run": run_meta,
    }
    if inventory is not None:
        attach_inventory(report, inventory, records)
    if args.report:
        Path(args.report).write_text(
            json.dumps(report, indent=2, ensure_ascii=False, sort_keys=True) + "\n",
            encoding="utf-8")
    if not args.quiet:
        print(format_summary(report))
        if args.report:
            print("Report: " + str(Path(args.report)))
    return 0


if __name__ == "__main__":
    sys.exit(main())