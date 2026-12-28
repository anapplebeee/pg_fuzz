#!/usr/bin/env bash
# Four-mode live acceptance. Use four authorized disposable test databases.
# Missing targets or wrong modes fail BEFORE any test DDL.
# Existing evidence directories are never deleted or reused.
set -u
ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
BIN=${SQLSMITH_BIN:-"$ROOT_DIR/build/sqlsmith"}
EVIDENCE_ROOT=${SQLSMITH_EVIDENCE_ROOT:-"$ROOT_DIR/live-evidence"}
QUERIES=${SQLSMITH_QUERIES:-300}
SEED=${SQLSMITH_SEED:-17}
SAFE_ONLY=${SQLSMITH_SAFE_ONLY:-1}
MAX_SECONDS=${SQLSMITH_MAX_SECONDS:-0}

if [ ! -x "$BIN" ]; then
  echo "sqlsmith binary not found: $BIN" >&2
  exit 2
fi
if ! [[ "$QUERIES" =~ ^[1-9][0-9]*$ ]] || ! [[ "$MAX_SECONDS" =~ ^[0-9]+$ ]]; then
  echo "Positive SQLSMITH_QUERIES and nonnegative SQLSMITH_MAX_SECONDS required" >&2
  exit 2
fi
names=(postgres ivory-pg ivory-oracle opengauss)
targets=("${PG_TARGET:-}" "${IVORY_PG_TARGET:-}" "${IVORY_ORACLE_TARGET:-}" "${OPENGAUSS_TARGET:-}")
for i in "${!names[@]}"; do
  if [ -z "${targets[$i]}" ]; then
    echo "INCOMPLETE: ${names[$i]} target not set" >&2
    exit 2
  fi
done
mkdir -p "$EVIDENCE_ROOT" || exit 2
MATRIX_DIR=$(mktemp -d "$EVIDENCE_ROOT/matrix-XXXXXXXX") || exit 2
echo "matrix evidence: $MATRIX_DIR"

# Read-only catalog preflight of all modes before running ANY generated SQL.
for i in "${!names[@]}"; do
  name=${names[$i]}
  report="$MATRIX_DIR/$name-preflight.json"
  "$BIN" --target="${targets[$i]}" --dry-run --max-queries=0 \
    --require-test-db --report="$report" || exit 2
  python3 "$ROOT_DIR/ci/check_matrix_receipt.py" "$report" "$name" preflight 0 || exit 2
done

STATUS=0
for i in "${!names[@]}"; do
  name=${names[$i]}
  report="$MATRIX_DIR/$name-report.json"
  args=(--target="${targets[$i]}" --pre-test --verify --require-test-db
        --seed="$SEED" --max-queries="$QUERIES" --statement-timeout-ms=10000
        --evidence-dir="$MATRIX_DIR/$name" --report="$report" --fail-on-unexpected)
  if [ "$MAX_SECONDS" -gt 0 ]; then
    args+=(--max-seconds="$MAX_SECONDS")
  fi
  if [ "$SAFE_ONLY" = "1" ]; then
    args+=(--safe-only)
  fi
  "$BIN" "${args[@]}"
  rc=$?
  echo "mode=$name exit=$rc report=$report"
  if [ "$rc" -ne 0 ]; then
    STATUS=1
  fi
  python3 "$ROOT_DIR/ci/check_matrix_receipt.py" "$report" "$name" live "$QUERIES" || STATUS=1
done
exit "$STATUS"
