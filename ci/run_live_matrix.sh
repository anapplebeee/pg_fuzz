#!/usr/bin/env bash
# Live three-mode matrix: PostgreSQL 16 / IvorySQL 6.0 PG mode / IvorySQL 6.0
# Oracle mode.  Set the three target connection strings (libpq conninfo) and
# optionally the sqlsmith binary path and evidence root:
#
#   PG_TARGET="host=... port=55432 user=rjdb dbname=pg_fuzz_test" \
#   IVORY_PG_TARGET="host=... port=55433 user=rjdb dbname=pg_fuzz_test" \
#   IVORY_ORACLE_TARGET="host=... port=55435 user=rjdb dbname=pg_fuzz_test" \
#   ./ci/run_live_matrix.sh
#
# Each mode runs pre_test -> fuzz (bounded) -> post_test cleanup, an
# independent verification pass (--verify), and writes evidence + JSON report.
# Use SQLSMITH_SAFE_ONLY=0 to include administrative/DCL statement families.
set -u

ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
BIN=${SQLSMITH_BIN:-"$ROOT_DIR/build/sqlsmith"}
EVIDENCE_ROOT=${SQLSMITH_EVIDENCE_ROOT:-"$ROOT_DIR/live-evidence"}
QUERIES=${SQLSMITH_QUERIES:-300}
SEED=${SQLSMITH_SEED:-17}
SAFE_ONLY=${SQLSMITH_SAFE_ONLY:-1}
MAX_SECONDS=${SQLSMITH_MAX_SECONDS:-0}
STATUS=0

if [ ! -x "$BIN" ]; then
  echo "sqlsmith binary not found: $BIN (set SQLSMITH_BIN)" >&2
  exit 2
fi

run_mode() {
  local name=$1 target=$2
  if [ -z "$target" ]; then
    echo "== $name: skipped (target not set) =="
    return 0
  fi
  local dir="$EVIDENCE_ROOT/$name"
  local report="$EVIDENCE_ROOT/$name-report.json"
  rm -rf "$dir" "$report"
  mkdir -p "$EVIDENCE_ROOT"
  local args=(--target="$target" --pre-test --verify
    --seed="$SEED" --max-queries="$QUERIES"
    --statement-timeout-ms=10000
    --evidence-dir="$dir" --report="$report" --fail-on-unexpected)
  if [ "$MAX_SECONDS" -gt 0 ] 2>/dev/null; then
    args+=(--max-seconds="$MAX_SECONDS")
  fi
  if [ "$SAFE_ONLY" = "1" ]; then
    args+=(--safe-only)
  fi
  echo "== $name =="
  "$BIN" "${args[@]}"
  local rc=$?
  echo "mode=$name exit=$rc report=$report evidence=$dir"
  if [ ! -f "$report" ]; then
    echo "missing report for $name" >&2
    STATUS=1
    return 0
  fi
  python3 - "$report" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
c = d["counts"]
v = d.get("verification", {})
print("  counts:", {k: c[k] for k in ("generated", "executed", "ok",
      "expected_errors", "environmental_errors", "unexpected_errors",
      "timeouts", "skipped")})
print("  verify: %s/%s passed" % (v.get("passed", 0), v.get("total", 0)))
print("  pre_test:", d.get("pre_test"))
print("  post_test:", d.get("post_test"))
if c.get("unexpected_errors", 0) or v.get("failed", 0):
    print("  unique_errors:", c.get("unique_errors"))
PY
  if [ "$rc" -ne 0 ]; then
    STATUS=1
  fi
}

run_mode postgres "$PG_TARGET"
run_mode ivory-pg "$IVORY_PG_TARGET"
run_mode ivory-oracle "$IVORY_ORACLE_TARGET"

exit "$STATUS"