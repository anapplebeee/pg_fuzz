#!/usr/bin/env python3
"""Checks for the configurable subquery nesting depth limit.

Two groups of checks:

Offline (no database required):
  * ``--help`` advertises ``--subquery-depth``;
  * invalid values exit non-zero with a diagnostic mentioning the option.

Live (requires a reachable target):
  Set ``SQLSMITH_TARGET`` to a libpq connection string.  Without it the
  generation/statistics cases are skipped instead of being reported as
  passed.  A fixed seed is used so the emitted SQL is reproducible; each
  generated statement's maximum subquery nesting level is parsed from the
  SQL text and checked against the configured limit.
"""

import os
import re
import subprocess
import sys
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
TARGET = os.environ.get("SQLSMITH_TARGET")

# Mirrors query_depth::hard_max in query_depth.hh.
HARD_MAX = 64
# Batch size used for the live nesting-depth statistics.
BATCH = 300
SEED = 42


def run(*args):
    return subprocess.run([str(BINARY), *args], capture_output=True,
                          text=True, check=False, timeout=60)


INVALID_VALUES = [
    "0",            # depth must be >= 1
    "-1",           # negative
    "abc",          # non-digit
    "3.5",          # decimal point
    str(HARD_MAX + 1),  # above hard upper bound
    "99999999999999999999",  # oversized
    "",             # missing value
]


def strip_strings_and_comments(sql):
    """Remove single-quoted literals and SQL comments before tokenizing."""
    out = []
    i, n = 0, len(sql)
    while i < n:
        c = sql[i]
        if c == "'":
            i += 1
            while i < n and sql[i] != "'":
                if sql[i] == "\\" and i + 1 < n:
                    i += 1
                i += 1
            i += 1
            out.append("''")
        elif c == "-" and i + 1 < n and sql[i + 1] == "-":
            while i < n and sql[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and sql[i + 1] == "*":
            i += 2
            while i + 1 < n and not (sql[i] == "*" and sql[i + 1] == "/"):
                i += 1
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


def max_nesting_level(sql):
    """Maximum subquery nesting level of one rendered statement.

    The top-level SELECT is level 0; each ``(select ...)`` parenthesized
    subquery adds one level.  Scalar subqueries, EXISTS / IN / ANY /
    SOME / ALL sublinks, derived tables and LATERAL subqueries all share
    the ``(select ...)`` shape, so paren depth at a ``select`` token is
    the nesting level.
    """
    sql = strip_strings_and_comments(sql).lower()
    depth = 0
    max_level = 0
    for tok in re.findall(r"[()]|[a-z]+|\d+", sql):
        if tok == "(":
            depth += 1
        elif tok == ")":
            depth -= 1
        elif tok == "select":
            max_level = max(max_level, depth)
    return max_level


def split_statements(text):
    return [stmt.strip() for stmt in text.split(";") if stmt.strip()]


class CliDepthOptions(unittest.TestCase):
    def test_help_advertises_option(self):
        proc = run("--help")
        self.assertEqual(proc.returncode, 0)
        self.assertIn("--subquery-depth", proc.stderr + proc.stdout)

    def test_invalid_values_rejected(self):
        for value in INVALID_VALUES:
            with self.subTest(value=value):
                proc = run(f"--subquery-depth={value}")
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn("subquery depth", proc.stderr)
                # The option must be recognized, not rejected by the generic
                # unknown-option fallback.
                self.assertNotIn("Cannot parse option", proc.stderr)


@unittest.skipUnless(TARGET, "SQLSMITH_TARGET is not set; live generation skipped")
class GeneratedNestingDepth(unittest.TestCase):
    def generate(self, *extra):
        proc = run("--target=" + TARGET, "--dry-run", "--seed=%d" % SEED,
                   "--max-queries=%d" % BATCH, "--dump-all-queries", *extra)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return split_statements(proc.stdout)

    def observed_max(self, extra):
        statements = self.generate(*extra)
        self.assertTrue(statements, "no statements generated")
        levels = [max_nesting_level(stmt) for stmt in statements]
        return max(levels), levels

    def test_default_limit_is_three(self):
        observed, levels = self.observed_max([])
        self.assertLessEqual(observed, 3,
                             f"default limit 3 exceeded; levels={levels}")

    def test_limit_one_allows_single_level_only(self):
        observed, levels = self.observed_max(["--subquery-depth=1"])
        self.assertLessEqual(observed, 1,
                             f"limit 1 exceeded; levels={levels}")
        self.assertGreaterEqual(observed, 1,
                                "expected at least one level-1 subquery")

    def test_limit_three_respected(self):
        observed, levels = self.observed_max(["--subquery-depth=3"])
        self.assertLessEqual(observed, 3,
                             f"limit 3 exceeded; levels={levels}")
        self.assertGreaterEqual(observed, 1)

    def test_limit_five_respected(self):
        observed, levels = self.observed_max(["--subquery-depth=5"])
        self.assertLessEqual(observed, 5,
                             f"limit 5 exceeded; levels={levels}")
        self.assertGreaterEqual(observed, 1)


if __name__ == "__main__":
    sys.exit(unittest.main())
