#!/usr/bin/env python3
"""Inventory *source* Bison alternatives; never generate or execute SQL.

The source lock is an evidence input, not a claim of runtime parser coverage.
Semantic action code is not parsed as grammar and is never evaluated.
"""
import argparse
from collections import defaultdict
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re


FORMAT = "pgfuzz-bison-rhs-v1"
SEPARATOR = re.compile(r"(?m)^[ \t]*%%[ \t]*\r?$")
# Bison names include optional dots, hyphens and dollar signs.
WORD = re.compile(r"[A-Za-z_$][A-Za-z0-9_.$-]*|[0-9]+")
DIRECTIVE = re.compile(r"%[A-Za-z][A-Za-z0-9_-]*")
NAMED_REF = re.compile(r"\[[A-Za-z_][A-Za-z0-9_-]*\]")
TAG = re.compile(r"<[^<>\n]+>")
ARG_DIRECTIVES = {"%prec", "%dprec", "%merge", "%expect", "%expect-rr"}


class GrammarError(ValueError):
    pass


@dataclass(frozen=True)
class Token:
    kind: str
    value: str
    line: int


def sha(data):
    return hashlib.sha256(data).hexdigest()


def canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":")).encode("utf-8")


def lex(source, line=1):
    """Recognize Bison grammar syntax, skipping all C/C++ action bodies."""
    i = 0
    n = len(source)

    def advance(end):
        nonlocal i, line
        line += source.count("\n", i, end)
        i = end

    def fail(message):
        raise GrammarError(f"line {line}: {message}")

    def comment_end():
        if source.startswith("/*", i):
            end = source.find("*/", i + 2)
            if end < 0:
                fail("unterminated block comment")
            return end + 2
        end = i
        while True:
            nl = source.find("\n", end)
            if nl < 0:
                return n
            if nl and source[nl-1] == "\\":
                end = nl + 1
            else:
                return nl + 1

    def quote_end():
        quote = source[i]
        j = i + 1
        while j < n:
            if source[j] == "\\":
                j += 2
            elif source[j] == quote:
                return j + 1
            else:
                j += 1
        fail("unterminated quoted token")

    def action_end():
        depth = 0
        while i < n:
            if source.startswith(("/*", "//"), i):
                advance(comment_end())
            elif source[i] in "'\"":
                advance(quote_end())
            elif source.startswith('R"', i):
                match = re.match(r'R"([^()\\\s]{0,16})\(', source[i:])
                if not match:
                    fail("unsupported C++ raw string in action")
                stop = ")" + match.group(1) + '"'
                end = source.find(stop, i + match.end())
                if end < 0:
                    fail("unterminated C++ raw string in action")
                advance(end + len(stop))
            else:
                ch = source[i]
                advance(i + 1)
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0:
                        return
        fail("unterminated action body")

    while i < n:
        ch = source[i]
        start_line = line
        if ch.isspace():
            advance(i + 1)
        elif source.startswith(("/*", "//"), i):
            advance(comment_end())
        elif ch == "{":
            action_end()
            yield Token("action", "{...}", start_line)
        elif ch in "'\"":
            end = quote_end()
            value = source[i:end]
            advance(end)
            yield Token("symbol", value, start_line)
        elif ch in ":|;":
            advance(i + 1)
            yield Token(ch, ch, start_line)
        else:
            for pattern, kind in [(WORD, "symbol"), (DIRECTIVE, "directive"),
                                  (NAMED_REF, "ref"), (TAG, "tag")]:
                match = pattern.match(source, i)
                if match:
                    advance(match.end())
                    yield Token(kind, match.group(), start_line)
                    break
            else:
                fail(f"unsupported grammar token {source[i:i+40]!r}")


def alternatives(source, source_id):
    marks = list(SEPARATOR.finditer(source))
    if len(marks) != 2:
        raise GrammarError(f"expected two standalone %% delimiters, found {len(marks)}")
    start, end = marks
    # These version-locked upstream files use Bison's implicit first rule
    # start. Do not silently assume that for a source with explicit %start.
    explicit_start = re.search(r"(?m)^[ \t]*%start\b", source[:start.start()])
    if explicit_start:
        raise GrammarError("explicit %start declaration not supported by this source lock format")
    tokens = list(lex(source[start.end():end.start()],
                      1 + source.count("\n", 0, start.end())))
    rows = []
    ordinal = defaultdict(int)
    rules = set()
    i = 0
    while i < len(tokens):
        head = tokens[i]
        if head.kind != "symbol" or not re.fullmatch(r"[A-Za-z_$][A-Za-z0-9_.$-]*", head.value):
            raise GrammarError(f"line {head.line}: expected rule name, got {head.value!r}")
        rules.add(head.value)
        i += 1
        if i < len(tokens) and tokens[i].kind == "ref":
            i += 1
        if i >= len(tokens) or tokens[i].kind != ":":
            raise GrammarError(f"line {head.line}: missing ':' after {head.value}")
        alt_line = tokens[i].line
        i += 1
        rhs = []
        actions = []
        directives = []
        while True:
            # Bison permits a rule's final semicolon to be omitted. A new
            # identifier followed by ':' (or named reference and ':') ends
            # the preceding production without consuming the next head.
            next_head = (i < len(tokens) and tokens[i].kind == "symbol" and
                         ((i+1 < len(tokens) and tokens[i+1].kind == ":") or
                          (i+2 < len(tokens) and tokens[i+1].kind == "ref" and
                           tokens[i+2].kind == ":")))
            if i == len(tokens) or next_head:
                t = Token(";", ";", alt_line)
            else:
                t = tokens[i]
                i += 1
            if t.kind == ";":
                # Bison rhses permits trailing/repeated semicolons as well as
                # a later '|' continuation (present in openGauss sources).
                while i < len(tokens) and tokens[i].kind == ";":
                    i += 1
                if i < len(tokens) and tokens[i].kind == "|":
                    t = tokens[i]
                    i += 1
            if t.kind in {"|", ";"}:
                ordinal[head.value] += 1
                # The ID is stable for this exact source revision, independently
                # of filesystem location or line wrapping in the output JSON.
                sig = {"rhs": rhs, "action_positions": actions, "directives": directives}
                digest = sha(canonical(sig))
                rows.append(dict(id=f"{source_id}/{head.value}/{ordinal[head.value]}:{digest}",
                                 rule=head.value, ordinal=ordinal[head.value],
                                 line=alt_line, rhs=rhs, action_positions=actions,
                                 directives=directives, mapping_status="UNMAPPED"))
                if t.kind == ";":
                    break
                alt_line = t.line
                rhs, actions, directives = [], [], []
            elif t.kind == "action":
                actions.append(len(rhs))
            elif t.kind == "symbol":
                if not rhs:
                    alt_line = t.line
                rhs.append(t.value)
            elif t.kind == "ref":
                if not rhs and not actions:
                    raise GrammarError(f"line {t.line}: orphan named reference")
                # A named reference is not a grammar RHS symbol.
            elif t.kind == "directive":
                if t.value == "%empty":
                    directives.append([t.value])
                elif t.value in ARG_DIRECTIVES:
                    if i >= len(tokens) or tokens[i].kind not in {"symbol", "tag"}:
                        raise GrammarError(f"line {t.line}: missing argument to {t.value}")
                    directives.append([t.value, tokens[i].value])
                    i += 1
                else:
                    raise GrammarError(f"line {t.line}: unsupported directive {t.value}")
            else:
                raise GrammarError(f"line {t.line}: unexpected {t.value!r} in RHS")
    if not rows:
        raise GrammarError("empty grammar rules section")
    if len({row["id"] for row in rows}) != len(rows):
        raise GrammarError("duplicate alternative IDs")
    return rows, rules


def derive_inventory(entry, source_dir):
    name = entry["id"]
    if not re.fullmatch(r"[a-z0-9-]+", name):
        raise GrammarError("invalid entry id")
    if not re.fullmatch(r"[0-9a-f]{40}", entry["commit"]):
        raise GrammarError(f"{name}: source commit must be a full SHA")
    if not re.fullmatch(r"[0-9a-f]{64}", entry["sha256"]):
        raise GrammarError(f"{name}: expected SHA256 must be a full lowercase digest")
    data = (source_dir / (name + ".y")).read_bytes()
    actual_sha = sha(data)
    if actual_sha != entry["sha256"]:
        raise GrammarError(f"{name}: source SHA256 mismatch ({actual_sha})")
    source_id = name + "@" + entry["commit"] + ":" + actual_sha
    try:
        rows, rules = alternatives(data.decode("utf-8"), source_id)
    except (UnicodeError, GrammarError) as exc:
        raise GrammarError(f"{name}: {exc}") from exc
    root = entry["start"]
    if root != rows[0]["rule"]:
        raise GrammarError(f"{name}: expected first/start rule {root}, got {rows[0]['rule']}")
    # Syntactic reachability from the locked start rule only. Semantic actions
    # may invoke additional hand-written subparsers, which this cannot measure.
    children = defaultdict(set)
    for row in rows:
        children[row["rule"]].update(set(row["rhs"]) & rules)
    reachable = {root}
    queue = [root]
    while queue:
        for child in children[queue.pop()] - reachable:
            reachable.add(child)
            queue.append(child)
    for row in rows:
        row["syntactically_reachable"] = row["rule"] in reachable
    counts = dict(rules=len(rules), alternatives=len(rows),
                  reachable_alternatives=sum(row["syntactically_reachable"] for row in rows),
                  empty_alternatives=sum(not row["rhs"] for row in rows),
                  mapped_alternatives=0, unmapped_alternatives=len(rows))
    digest = sha(canonical(rows))
    return rows, counts, digest


def inventory(entry, source_dir):
    rows, counts, digest = derive_inventory(entry, source_dir)
    name = entry["id"]
    if entry.get("counts") != counts:
        raise GrammarError(f"{name}: inventory count mismatch; actual={counts}")
    if entry.get("inventory_sha256") != digest:
        raise GrammarError(f"{name}: inventory digest mismatch; actual={digest}")
    return {**entry, "runtime_coverage_status": "NOT_MEASURED", "alternatives": rows}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lock", type=Path, required=True)
    parser.add_argument("--source-dir", type=Path, required=True,
                        help="contains all locked source files named <id>.y")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        manifest = json.loads(args.lock.read_text(encoding="utf-8"))
        if manifest["format"] != FORMAT or not manifest["sources"]:
            raise GrammarError("invalid or empty source lock")
        sources = manifest["sources"]
        if len({x["id"] for x in sources}) != len(sources):
            raise GrammarError("duplicate source id")
        result = {"format": FORMAT, "runtime_coverage_status": "NOT_MEASURED",
                  "sources": [inventory(entry, args.source_dir) for entry in sources]}
        # Write only after every source and every digest validates; do not
        # overwrite a prior receipt or create a partial success.
        with args.out.open("x", encoding="utf-8") as out:
            json.dump(result, out, ensure_ascii=False, sort_keys=True)
            out.write("\n")
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(1, f"grammar inventory failed: {exc}\n")


if __name__ == "__main__":
    main()
