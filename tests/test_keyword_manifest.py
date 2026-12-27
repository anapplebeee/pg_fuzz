#!/usr/bin/env python3
"""Checks for the embedded keyword manifest and its --grammar-coverage output.

Layers:
  1. Always: the embedded tables in keyword_manifest.cc are well formed (ASCII
     order, unique names) and CMakeLists.txt builds the module.
  2. When the PostgreSQL / IvorySQL source trees sit next to this checkout (or
     are pointed at with PGFUZZ_PG16_KWLIST / PGFUZZ_IVORYSQL_KWLIST /
     PGFUZZ_IVORYSQL_ORA_KWLIST), the embedded tables are compared entry by
     entry with the dialects' kwlist.h files.  Skipped when the sources are not
     available, e.g. on a remote build host.
  3. When a sqlsmith binary is passed, --grammar-coverage must report exactly
     the totals, category counts and deltas derived from the embedded tables,
     and must declare keyword grammar coverage NOT_MEASURED.
"""

import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")

# dialect name -> (embedded array name, kwlist.h relative candidates, env override)
DIALECTS = [
    (
        "postgresql16",
        "postgresql16_keywords",
        [
            "postgres-REL_16_4/src/include/parser/kwlist.h",
            "postgresql-16.4/src/include/parser/kwlist.h",
        ],
        "PGFUZZ_PG16_KWLIST",
    ),
    (
        "ivorysql6_pg",
        "ivorysql6_pg_keywords",
        ["IvorySQL/src/include/parser/kwlist.h"],
        "PGFUZZ_IVORYSQL_KWLIST",
    ),
    (
        "ivorysql6_oracle",
        "ivorysql6_oracle_keywords",
        ["IvorySQL/src/include/oracle_parser/ora_kwlist.h"],
        "PGFUZZ_IVORYSQL_ORA_KWLIST",
    ),
]

# keyword_manifest.hh enum -> kwlist.h category token / JSON key
CATEGORIES = [
    ("KEYWORD_UNRESERVED", "UNRESERVED_KEYWORD", "unreserved"),
    ("KEYWORD_COL_NAME", "COL_NAME_KEYWORD", "col_name"),
    ("KEYWORD_TYPE_FUNC_NAME", "TYPE_FUNC_NAME_KEYWORD", "type_func_name"),
    ("KEYWORD_RESERVED", "RESERVED_KEYWORD", "reserved"),
]
ENUM_TO_TOKEN = {enum: token for enum, token, _ in CATEGORIES}
ENUM_TO_KEY = {enum: key for enum, _, key in CATEGORIES}

PAIRS = [
    ("postgresql16_to_ivorysql6_pg", "postgresql16", "ivorysql6_pg"),
    ("ivorysql6_pg_to_ivorysql6_oracle", "ivorysql6_pg", "ivorysql6_oracle"),
    ("postgresql16_to_ivorysql6_oracle", "postgresql16", "ivorysql6_oracle"),
]

KWLIST_LINE = re.compile(
    r'PG_KEYWORD\("([^"]+)",\s*\w+,\s*(\w+),\s*\w+\)'
)
MANIFEST_BLOCK = re.compile(
    r"static constexpr keyword_entry (\w+)\[\] = \{(.*?)\n\};", re.S
)
MANIFEST_ENTRY = re.compile(r'\{"([^"]+)", (KEYWORD_\w+)\}')


def load_source_keywords(path):
    entries = []
    with open(path, encoding="utf-8") as fh:
        for line in fh:
            m = KWLIST_LINE.match(line.strip())
            if m:
                entries.append((m.group(1), m.group(2)))
    return entries


def load_embedded_tables():
    with open(os.path.join(SRC, "keyword_manifest.cc"), encoding="utf-8") as fh:
        text = fh.read()
    tables = {}
    for name, body in MANIFEST_BLOCK.findall(text):
        entries = []
        for word, enum in MANIFEST_ENTRY.findall(body):
            assert enum in ENUM_TO_TOKEN, enum
            entries.append((word, ENUM_TO_TOKEN[enum]))
        tables[name] = entries
    return tables


def find_source(candidates, env_name):
    override = os.environ.get(env_name)
    if override:
        return override if os.path.exists(override) else None
    for rel in candidates:
        path = os.path.normpath(os.path.join(ROOT, "..", rel))
        if os.path.exists(path):
            return path
    return None


def stats_of(entries):
    counts = {key: 0 for _, _, key in CATEGORIES}
    token_to_key = {token: key for _, token, key in CATEGORIES}
    for _, token in entries:
        counts[token_to_key[token]] += 1
    return len(entries), counts


def delta_of(before, after):
    a = dict(before)
    b = dict(after)
    added = [w for w in b if w not in a]
    removed = [w for w in a if w not in b]
    recategorized = [w for w in a if w in b and a[w] != b[w]]
    return {
        "added": len(added),
        "removed": len(removed),
        "recategorized": len(recategorized),
    }


def check_static(tables):
    cmake = open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8").read()
    assert "keyword_manifest.cc" in cmake, "CMakeLists.txt misses keyword_manifest.cc"
    assert "keyword_manifest.hh" in cmake, "CMakeLists.txt misses keyword_manifest.hh"

    dialect_entries = {}
    for dialect, array, candidates, env_name in DIALECTS:
        entries = tables.get(array)
        assert entries, "embedded table %s not found" % array
        words = [w for w, _ in entries]
        assert words == sorted(words), "%s not in ASCII order" % array
        assert len(set(words)) == len(words), "%s has duplicate keyword" % array

        source = find_source(candidates, env_name)
        if source:
            source_entries = load_source_keywords(source)
            assert entries == source_entries, (
                "%s differs from %s (%d embedded vs %d source entries)"
                % (array, source, len(entries), len(source_entries))
            )
            print("%s: %d keywords match %s" % (dialect, len(entries), source))
        else:
            print("%s: %d keywords (kwlist.h not available, source comparison skipped)"
                  % (dialect, len(entries)))
        dialect_entries[dialect] = entries
    return dialect_entries


def check_binary(binary, dialect_entries):
    proc = subprocess.run([binary, "--grammar-coverage"],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        raise AssertionError("--grammar-coverage failed: " + proc.stderr)
    data = json.loads(proc.stdout)
    keywords = data["keywords"]
    assert keywords["grammar_coverage"] == "NOT_MEASURED", keywords["grammar_coverage"]
    scope = keywords["scope"].lower()
    assert "kwlist" in scope and "never" in scope, keywords["scope"]

    dialects = keywords["dialects"]
    assert set(dialects) == {d for d, _, _, _ in DIALECTS}, sorted(dialects)
    for dialect, _, _, _ in DIALECTS:
        total, counts = stats_of(dialect_entries[dialect])
        reported = dialects[dialect]
        assert reported["declared_total"] == total, (dialect, reported["declared_total"], total)
        assert reported["categories"] == counts, (dialect, reported["categories"], counts)
        assert reported["grammar_coverage"] == "NOT_MEASURED", dialect
        assert sum(reported["categories"].values()) == reported["declared_total"], dialect
        assert reported["source"].endswith("kwlist.h"), reported["source"]

    deltas = keywords["deltas"]
    assert set(deltas) == {name for name, _, _ in PAIRS}, sorted(deltas)
    for name, before, after in PAIRS:
        expected = delta_of(dialect_entries[before], dialect_entries[after])
        assert deltas[name] == expected, (name, deltas[name], expected)
        before_total = stats_of(dialect_entries[before])[0]
        after_total = stats_of(dialect_entries[after])[0]
        assert before_total + expected["added"] - expected["removed"] == after_total, name
    print("grammar-coverage keyword block OK: " + ", ".join(
        "%s=%d" % (d, stats_of(dialect_entries[d])[0]) for d, _, _, _ in DIALECTS))


def main(argv):
    if len(argv) > 2:
        print("usage: test_keyword_manifest.py [sqlsmith]", file=sys.stderr)
        return 2
    tables = load_embedded_tables()
    dialect_entries = check_static(tables)
    if len(argv) == 2:
        check_binary(argv[1], dialect_entries)
    else:
        print("no sqlsmith binary given, --grammar-coverage check skipped")
    print("keyword manifest OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))