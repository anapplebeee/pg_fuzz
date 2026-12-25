# pg_fuzz

[简体中文](README.zh-CN.md) · [Original SQLsmith documentation](README.org)

`pg_fuzz` is a fork of [SQLsmith](https://github.com/anse1/sqlsmith) extended into a deterministic-seeded random SQL functional testing tool for **PostgreSQL 16** and **IvorySQL 6.0** (PG compatibility mode and Oracle compatibility mode). It generates SQL from SQLsmith's native C++ typed AST and catalog metadata, executes generated statements against a real disposable database, and reports categorized, deduplicated, reproducible evidence. There is no offline/mock execution path and no fixed SQL regression corpus.

## Architecture

| Component | Responsibility |
| --- | --- |
| `sqlsmith` (native C++) | Dialect-aware random SQL generator, live lifecycle (`pre_test → doing_test → post_test`), result verification, report/evidence writer and SQL minimizer. |
| `grammar_ext.*`, `oracle_grammar.cc` | Unified statement-family registry, feature/risk/safe-only metadata, IvorySQL-specific and Oracle-only families. |
| `dialect.*`, `ivory_oracle.*` | `pg_generator` base policy; `ivory_pg_generator` adds IvorySQL PG-mode extras; `ivory_oracle_generator` lives in separate files and inherits from `pg_generator`, overriding only Oracle differences. |
| `live_pretest.*`, `package_meta.*`, `postgres.*` | Seeded `pre_test` fixtures in an isolated schema, package source (`pg_package.pkgsrc`) member parsing, and reloading of new tables/routines/packages into the generator catalog. |
| `live_verify.*` | Independent libpq connection checking generated-family semantics against values computed in C++. |
| `run_report.*`, `sql_minimizer.*` | JSON reports/evidence, error classification/fingerprint deduplication, connection-string redaction, delta-debugging SQL minimization. |
| `query_depth.*`, `keyword_manifest.*` | Bounded N-layer subquery nesting and embedded keyword catalogues for the three dialects. |
| `test_*.py`, `test_*.cc` | CLI/contract, coverage, depth, report/minimizer and pre_test unit tests. |

## CLI overview

```text
./build/sqlsmith --target="host=... port=5432 user=... dbname=pg_fuzz_test" [options]
```

Core options:

- `--max-queries=N`, `--max-seconds=N`: bounded live or dry-run loop (`--max-queries=0` runs only `pre_test`/`--verify` and cleanup). `--dry-run` prints SQL and records `skipped` evidence without connecting to execute.
- `--seed=N`: deterministic PRNG seed (also determines `pre_test` fixtures).
- `--pre-test[=0|1]`: run the seeded fixture lifecycle before the main loop. Fixtures are created in schema `sqlsmith_pt_<hex32(seed)>_<pid>` and dropped with `DROP SCHEMA ... CASCADE` after the loop.
- `--evidence-dir=DIR` / `--report=PATH`: write a unique `run-YYYYMMDD-HHMMSS-PID/` directory (`manifest.json`, `queries.jsonl`, `errors.jsonl`, `summary.json`) and/or a single JSON report (`sqlsmith-run-report-v1`).
- `--verify`: run independent live result-checking cases (arithmetic, three-valued logic, NULL propagation, N-layer scalar/derived-table subqueries, DML/transaction rollback, expected SQLSTATEs, `pre_test` functions/procedures, Oracle package calls and Oracle return-value assertions). Exits 1 on mismatch.
- `--fail-on-unexpected`: exit non-zero when the run records unexpected errors or failed verification cases.
- `--safe-only`: exclude administrative/DCL/bulk/maintenance families identified by family metadata.
- `--require-test-db` + `--allow-database=NAME[,NAME]`: refuse to fuzz unless the connected database name looks disposable (contains `fuzz`/`sqlsmith`/`test` or starts with `pg_fuzz`) or is explicitly allowed.
- `--statement-timeout-ms=N`: per-statement timeout (default 10000 ms); timeouts are classified separately (`57014`).
- `--subquery-depth=N`: maximum nested subquery/subquery-sublink/derived-table/CTE depth (default 3, hard limit 64).
- `--grammar-coverage`: print registered families, feature/risk/autocommit/safe-only metadata, feature matrix, top-level `gram.y` production counts and keyword catalogues as JSON, then exit.
- `--minimize=FILE`: delta-debug a failing SQL file against `--target` (same error fingerprint/SQLSTATE predicate, max 300 evaluations) and print the smallest failing SQL.

### Lifecycle and fixture scenarios

`--pre-test` uses the same libpq target and the normal `pre_test → doing_test → post_test` phases:

1. **pre_test**: a deterministic plan selected from `--seed` creates an isolated schema with fixture rows and scenario objects. PostgreSQL/IvorySQL PG plans create table(s) with primary key/check/unique constraints, view, sequence, index, function, procedure, trigger function/trigger. Oracle plans use Oracle types (`number`, `varchar2`), table constraints, view, sequence, index, standalone function/procedure, package spec+body (a subset of `f_int`, `f_txt`, `f_num` plus `p_noarg`, `p_int(i integer)`, `p_txt(i varchar2)`), and an object type/type body. Each fixture is executed independently; failures are reported in `pre_test.failures`.
2. **catalog refresh**: newly created tables, routines, package members and indexes are reloaded into the SQLsmith `schema` and indexes are rebuilt.
3. **doing_test**: generated statements execute through a single libpq DUT. Transactional statements roll back at statement end; families that require autocommit (`VACUUM`, cluster-wide DDL, `CREATE/DROP DATABASE` pairs, etc.) are tagged in family metadata. A failed statement gets a best-effort `ROLLBACK`. `COPY ... TO STDOUT` consumes the COPY stream. Every statement records status, SQLSTATE, message, row count and elapsed time.
4. **post_test**: the isolated schema is dropped with `DROP SCHEMA ... CASCADE`; cleanup outcome is recorded in `post_test`.

### Error classification, dedup and evidence

Each executed statement is classified as `ok`, `expected_error` (class `22` data exceptions, `23` integrity constraints, `54` program limit), `timeout` (`57014`), `environmental_error` (`42501` permission, class `08` connection, `53`/`58` resources), or `unexpected_error`. Unexpected errors are deduplicated by a normalized fingerprint (SQLSTATE + message with literal values/numbers normalized). Evidence files:

- `manifest.json`: sanitized target/options/dialect/version/seed;
- `queries.jsonl`: streamed one record per generated statement (SQL, family, executed flag, status, rows, elapsed_ms, SQLSTATE, message, `result_checked`, `result_digest`, `result_preview`);
- `errors.jsonl`: unique error fingerprints with counts and first SQL/context;
- `summary.json`: counts, family matrix (including `result_checked`/`result_mismatches`), verification cases, `pre_test`/`post_test` status and exit code.

Statements from value-checked families set `result_checked=true`; the runner requires a single-row scalar result `1`, otherwise the statement is recorded as `result_mismatch` and `result_mismatches` is incremented.

Passwords in libpq connection strings (`password=...`, including quoted values) are redacted before being written to reports/evidence.

### Oracle mode and dialect behavior

Connect IvorySQL Oracle mode through the independent Oracle port configured by `ivorysql.port` in the data directory's `ivorysql.conf` (for example port 55435). The generator detects `ivorysql.compatible_mode`; no `SET ivorysql.compatible_mode` is issued.

`oracle_grammar.cc` registers 51 Oracle-only families: package spec/body (including overloads, package variables, initialization blocks, package-level records and member procedures), `ALTER PACKAGE`, object type body (including member functions/procedures), package function/procedure calls (`schema.package.member`, including procedures with arguments), anonymous blocks (declarations, IF/ELSIF, `CASE`, forward/reverse loops, nested blocks, exceptions), cursor FOR loops/parameterized cursors/explicit OPEN-FETCH-CLOSE, `SELECT INTO` with `NO_DATA_FOUND`, standalone `CREATE OR REPLACE FUNCTION/PROCEDURE`, `%TYPE`/`%ROWTYPE`, local `TYPE ... IS RECORD`, `RAISE`/user exceptions/`PRAGMA EXCEPTION_INIT`, `(+)` outer joins, a safe-API matrix for all 12 built-in packages (`DBMS_LOCK`, `DBMS_OUTPUT`, `DBMS_RANDOM`, `DBMS_SCHEDULER`, `DBMS_SESSION`, `DBMS_TRANSACTION`, `DBMS_UTILITY`, `UTL_ENCODE`, `UTL_FILE`, `UTL_MATCH`, `UTL_RAW`, `UTL_URL`, covering functions, procedures and OUT-parameter calls), a function matrix (`TO_CHAR`/`TO_NUMBER`/`TO_DATE`/`TO_TIMESTAMP(_TZ)`, `TRUNC`, `NEXT_DAY`, `NEW_TIME`, `FROM_TZ`, `SYS_EXTRACT_UTC`, `EXTRACT`, interval functions, `REGEXP_*`, `NVL`/`NVL2`/`DECODE`/`VSIZE`, `INSTRB`/`SUBSTRB`, `MONTHS_BETWEEN`/`TZ_OFFSET`, `TO_BINARY_DOUBLE`/`TO_BINARY_FLOAT`, `HEXTORAW`, XML functions and schema-qualified `sys.utl_raw`/`sys.utl_match`/`sys.utl_encode` calls), and high-risk path families: `CONNECT BY`/`START WITH`/`SYS_CONNECT_BY_PATH`, `MINUS`, `CREATE [OR REPLACE] SYNONYM`, `INSERT ALL`/`INSERT FIRST`, `BULK COLLECT`, `FORALL`, `VARRAY`/nested table, `EXECUTE IMMEDIATE`, `GOTO`, `PRAGMA AUTONOMOUS_TRANSACTION`, `RAISE EXCEPTION USING`, predefined exceptions, `RAISE_APPLICATION_ERROR`, object constructors/field access, `DBMS_TRANSACTION.SAVEPOINT`/`ROLLBACK_SAVEPOINT`, `PIVOT`/`UNPIVOT`, `KEEP (DENSE_RANK FIRST ...)`, `XMLAGG(XMLELEMENT(...)).getClobVal()` and `UTL_RAW.CAST_TO_VARCHAR2`. These high-risk families are no longer deliberately skipped in normal generation, so IvorySQL gaps surface as classified errors/evidence instead of being hidden; `package_meta` parses `pg_catalog.pg_package.pkgsrc` declarations so loaded packages remain callable.

Edge inputs and structural diversity are built into the Oracle generator. Numeric literals cover zero, signed values, int32/int64 boundaries, high precision and scientific notation; strings cover empty/space/quotes/`%_`/Chinese/emoji/long literals; date/timestamp edge literals cover years 0001 through 9999 and leap days. `oracle_select` and `oracle_vary_select` vary `from dual` queries into derived tables, CTEs, `ROWNUM` filters and `UNION ALL`; `oracle_structured_query` composes random CTE row sets with 1–4 layers of predicates, `IN`/`EXISTS` subqueries, `DISTINCT`, ordering/`FETCH`/`OFFSET`, window `DENSE_RANK` filters, set operations and nested derived tables. `oracle_expr_selfcheck` and `oracle_structured_query` compute expected values independently in C++ and embed `CASE WHEN ... THEN 1 ELSE 0 END` checks validated by the runner.

`oracle_diff.py` compares deterministic read-only generated Oracle queries (plus 18 curated edge cases) against a real Oracle instance through SQL*Plus CSV batch output and compares values against IvorySQL via `psql`:

```sh
python3 oracle_diff.py --queries <evidence-run-dir> \
  --ivory-psql /path/to/psql --ivory-target "host=... port=... user=... dbname=..." \
  --oracle-cmd /path/to/sqlplus-wrapper.sh --report /tmp/oracle-diff.json
```

It classifies each query as `match`, `value_mismatch`, `shape_mismatch`, `ivory_error`, `oracle_error` or `both_error`, normalizes numeric/temporal/interval/RAW values, and treats top-level `ORDER BY` as ordered. `--oracle-cmd` is user-supplied so credentials stay out of the repository; when the wrapper calls `docker exec`, run it as a user allowed to access `/var/run/docker.sock` (for example `root` or a `docker` group member). `--fail-on-mismatch` makes mismatches exit non-zero.

`--grammar-coverage` reports registered statement families, feature/risk/autocommit/safe-only metadata, a feature matrix and risk summary, and top-level `stmt:` production coverage for PostgreSQL 16 (`124/124`), IvorySQL 6.0 PG (`125/125`) and Oracle (`129/129`) — a top-level production count, not exhaustive sub-production/execution coverage. `CREATE ASSERTION`, `CREATE TABLESPACE`, `IMPORT FOREIGN SCHEMA` and `SECURITY LABEL` are registered as `syntax_only` because the tested servers do not implement or lack required providers/fixtures. Keywords are embedded catalogues (PG 471, IvorySQL PG 511, Oracle 582 keywords) with deltas; keyword grammar coverage is declared `NOT_MEASURED`.

Nested subqueries are controlled by `query_depth`: scalar subqueries, EXISTS/IN/ANY/SOME/ALL sublinks, FROM derived tables, LATERAL subqueries and CTE queries recurse up to the configured depth and fall back to non-subquery alternatives at the limit.

## CI matrix, tests and baseline comparison

```sh
cmake -S . -B build -DBUILD_TESTING=ON ... && cmake --build build -j4
(cd build && ctest --output-on-failure)     # pure unit + CLI/contract tests

PG_TARGET="host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
IVORY_PG_TARGET="host=/tmp/sock_ivpg port=55433 user=rjdb dbname=pg_fuzz_test" \
IVORY_ORACLE_TARGET="host=/tmp/sock_ivora port=55435 user=rjdb dbname=pg_fuzz_test" \
SQLSMITH_SAFE_ONLY=1 SQLSMITH_QUERIES=300 ./ci/run_live_matrix.sh

python3 ci/compare_baseline.py live-evidence/ivory-oracle-report.json baseline.json
```

`test_live_cli.py` runs static contract checks always and adds live dry-run evidence/unique-directory/safe-only/`--require-test-db` checks when `SQLSMITH_TARGET` is set in the environment. `test_report_logic.cc` covers error classification, fingerprint dedup, conninfo redaction, JSON/evidence writing, result-check reporting and minimizer tokenization/delta debugging. `test_live_pretest.cc` covers package parsing, type normalization, deterministic fixture plans, schema override and CLI detection. `test_keyword_manifest.py`, `test_query_depth.py`, `test_native_grammar.py` and `test_oracle_diff.py` cover keyword catalogues, subquery depth validation, grammar coverage metadata and Oracle differential filtering/parsing/normalization.

## Project layout and license

- [`dialect.hh`](dialect.hh), [`dialect.cc`](dialect.cc), [`ivory_oracle.hh`](ivory_oracle.hh), [`ivory_oracle.cc`](ivory_oracle.cc): dialect generator hierarchy.
- [`grammar_ext.cc`](grammar_ext.cc), [`oracle_grammar.cc`](oracle_grammar.cc): statement-family implementations and Oracle-only families.
- [`live_pretest.*`](live_pretest.cc), [`live_verify.*`](live_verify.cc), [`run_report.*`](run_report.cc), [`sql_minimizer.*`](sql_minimizer.cc), [`package_meta.*`](package_meta.cc), [`query_depth.*`](query_depth.cc), [`keyword_manifest.*`](keyword_manifest.cc).
- [`ci/run_live_matrix.sh`](ci/run_live_matrix.sh), [`ci/compare_baseline.py`](ci/compare_baseline.py): live three-mode matrix and baseline regression comparison.
- [`README.org`](README.org) retains upstream SQLsmith build instructions, authors and cautions. SQLsmith was created by Andreas Seltenreich; this repository retains the [GPLv3 license](COPYING).