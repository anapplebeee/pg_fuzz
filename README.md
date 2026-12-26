# pg_fuzz

[简体中文](README.zh-CN.md) · [Original SQLsmith documentation](README.org)

`pg_fuzz` is a fork of [SQLsmith](https://github.com/anse1/sqlsmith) extended into a deterministic-seeded random SQL functional testing tool for **PostgreSQL 16** and **IvorySQL 6.0** (PG compatibility mode and Oracle compatibility mode). It generates SQL from SQLsmith's native C++ typed AST and catalog metadata, executes generated statements against a real disposable database, and reports categorized, deduplicated, reproducible evidence. There is no offline/mock execution path and no fixed SQL regression corpus.

## Architecture

| Component | Responsibility |
| --- | --- |
| `sqlsmith` (native C++) | Dialect-aware random SQL generator, live lifecycle (`pre_test → doing_test → post_test`), result verification, report/evidence writer and SQL minimizer. |
| `grammar_ext.*`, `oracle_grammar.cc`, `oracle_official_grammar.cc` | Unified statement-family registry and metadata, IvorySQL-specific and shared Oracle families, and Oracle-official-only syntax families. |
| `dialect.*`, `ivory_oracle.*`, `oracle_official.*` | Three explicit generator ids: `pg` (`pg_generator`), `ivorysql_oracle` (`ivory_oracle_generator` inheriting `pg_generator`), `oracle` (`oracle_official_generator`, official-syntax families only, no base PG families). |
| `live_pretest.*`, `package_meta.*`, `postgres.*` | Seeded `pre_test` fixtures in an isolated schema, package source (`pg_package.pkgsrc`) member parsing, and reloading of new tables/routines/packages into the generator catalog. |
| `live_verify.*` | Independent libpq connection checking generated-family semantics against values computed in C++. |
| `run_report.*`, `sql_minimizer.*` | JSON reports/evidence, error classification/fingerprint deduplication, connection-string redaction, delta-debugging SQL minimization. |
| `query_depth.*`, `keyword_manifest.*` | Bounded N-layer subquery nesting and embedded keyword catalogues for the three dialects. |
| `coverage_report.py` | Execution-backed coverage measurement over real `queries.jsonl` evidence and live catalog snapshots (grammar, functions, features, packages, types). |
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
- `--grammar-coverage`: print registered families, per-generator grammar coverage (`pg`, `ivorysql_oracle`, `oracle`), feature/risk/autocommit/safe-only metadata, feature matrix and keyword catalogues as JSON, then exit.
- `--generator=pg|ivorysql_oracle|oracle`: select an explicit generator. Without it, a server reporting `ivorysql.compatible_mode=oracle` selects `ivorysql_oracle`; otherwise `pg`. `oracle` is explicit-only because Oracle grammar cannot be inferred from a PostgreSQL protocol server.
- `--skip-ivory-unsupported`: valid only with `--generator=oracle`; excludes Oracle families that IvorySQL 6.0 does not accept so the same generated SQL can be run on IvorySQL and real Oracle for behavior comparison.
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

`oracle_grammar.cc` contains the shared Oracle-compatible family table; `oracle_official_grammar.cc` adds 14 Oracle-official-only families (set operators `UNION`/`INTERSECT`/`EXCEPT`/`MINUS`, recursive CTE with `SEARCH`/`CYCLE`, `START WITH`/`CONNECT BY`/`ORDER SIBLINGS BY`, `ROLLUP`/`CUBE`/`GROUPING SETS`/`GROUPING_ID`, analytic/window functions and `RATIO_TO_REPORT`, `OFFSET`/`FETCH ... WITH TIES`, SQL/JSON, `XMLTABLE`/`XMLQUERY`, `MODEL`, Oracle `CREATE TABLE`/`VIEW`/`SEQUENCE`, Oracle-only PL/SQL datatypes, and `MERGE`).

The three generators are kept separate:
- `pg` emits base PostgreSQL statement families only.
- `ivorysql_oracle` emits base Oracle-compatible families plus all shared Oracle families and the `ora_gram.y` `REPACK`/`WAIT` extras; it no longer silently filters families IvorySQL does not support yet (for example `CREATE SYNONYM`, `INSERT ALL`, collection types/`BULK COLLECT`/`FORALL`, `EXECUTE IMMEDIATE`, `GOTO`, `MINUS`/`CONNECT BY`/`PIVOT`/`KEEP`/`XMLAGG.getClobVal`/`UTL_RAW.CAST_TO_VARCHAR2`) and instead exposes real compatibility gaps as error/result-differential evidence.
- `oracle` emits the complete official-syntax family table (shared + official-only); `--skip-ivory-unsupported` filters it down to the 35 shared families IvorySQL also supports for differential runs against both databases.

The shared Oracle families cover package spec/body (including overloads, package variables, initialization blocks, package-level records and member procedures), `ALTER PACKAGE`, object type body, package calls, anonymous blocks/PL/iSQL control flow/cursors/exceptions/records/`%TYPE`/`%ROWTYPE`, standalone functions/procedures, `(+)` outer joins, a safe-API matrix for all 12 built-in packages (`DBMS_LOCK`, `DBMS_OUTPUT`, `DBMS_RANDOM`, `DBMS_SCHEDULER`, `DBMS_SESSION`, `DBMS_TRANSACTION`, `DBMS_UTILITY`, `UTL_ENCODE`, `UTL_FILE`, `UTL_MATCH`, `UTL_RAW`, `UTL_URL`), Oracle built-in function/type matrices, and high-risk path families. `package_meta` parses `pg_catalog.pg_package.pkgsrc` declarations so loaded packages remain callable. Explicit `--generator=oracle` (and `ivorysql_oracle`, which no longer hides unsupported families) makes unsupported syntax visible as classified errors/evidence when run against IvorySQL without the skip flag.

Edge inputs and structural diversity are built into the Oracle generators. Values and expressions are composed recursively with SQLsmith-style randomness instead of fixed templates or fixed parameter pools: numeric/string/date/timestamp/RAW parameters are generated randomly by type with boundary, failure and combination coverage (zero, signed values, int32/int64 boundaries, high precision and scientific notation; empty/space/quotes/`%_`/Chinese/emoji/long strings; years 0001 through 9999 and leap days). `oracle_select` and `oracle_vary_select` vary `from dual` queries into derived tables, CTEs, `ROWNUM` filters and `UNION ALL`; `oracle_datatype_declarations` isolates numeric, datetime/interval, character, RAW/LOB, XMLTYPE, BOOLEAN, ROWID/UROWID, PLS_INTEGER/SIMPLE_INTEGER and NVARCHAR2 cases into independent random scenarios so one unsupported type cannot mask the others. `oracle_structured_query` composes 1–10 random CTE rows with 2–6 random steps covering predicates, `IN`/`EXISTS`/correlated subqueries, `DISTINCT`, ordering/`FETCH`/`OFFSET`/`ROWNUM`/`FETCH WITH TIES`, `DENSE_RANK`/`RANK`/`ROW_NUMBER` and partitioned window aggregates, `ROWS BETWEEN` window frames, `JOIN`/`LEFT JOIN` semi and anti joins, `GROUP BY`/`HAVING` aggregation, set operations, `LIKE`/`BETWEEN` predicates and nested derived tables. Function, package and syntax families validate results rather than only checking unexpected errors: `oracle_expr_selfcheck`, `oracle_structured_query` and each family compute expected values independently in C++ and embed `CASE WHEN ... THEN 1 ELSE 0 END` checks validated by the runner; self-check expectations (including multibyte `LPAD`/`RPAD` padding and `TO_BLOB` byte lengths) follow Oracle semantics.

`oracle_diff.py` by default loads all generated families and compares deterministic read-only queries plus DDL, PL/SQL and non-SELECT multi-statement cases against a real Oracle instance through SQL*Plus CSV batch output and against IvorySQL via `psql`, cleaning generated objects on both engines; `--read-only` keeps the legacy read-only SELECT/WITH mode and `--family` filters families. It also includes 18 curated edge cases:

```sh
python3 oracle_diff.py --queries <evidence-run-dir> \
  --ivory-psql /path/to/psql --ivory-target "host=... port=... user=... dbname=..." \
  --oracle-cmd /path/to/sqlplus-wrapper.sh --report /tmp/oracle-diff.json
```

It classifies each query as `match`, `value_mismatch`, `shape_mismatch`, `ivory_error`, `oracle_error` or `both_error`, normalizes numeric/temporal/interval/RAW values, and treats top-level `ORDER BY` as ordered. `--oracle-cmd` is user-supplied so credentials stay out of the repository; when the wrapper calls `docker exec`, run it as a user allowed to access `/var/run/docker.sock` (for example `root` or a `docker` group member). `--fail-on-mismatch` makes mismatches exit non-zero.

`--grammar-coverage` reports per-generator **static registry metadata** as grammar-v3 JSON; it is not execution coverage (`coverage_semantics.runtime_measured=false`):
- `pg`: PostgreSQL 16 `gram.y` statement productions, `124/124` supported (`120` live-emittable; 4 `syntax_only` families).
- `ivorysql_oracle`: IvorySQL 6.0 Oracle grammar (`ora_gram.y`/`pl_gram.y`) statement productions, `129/129` supported (`125` live-emittable), including `CREATE PACKAGE`/`ALTER PACKAGE`/package call productions.
- `oracle`: no in-tree Oracle yacc grammar exists in this repository, so statement-production coverage is explicitly `NOT_MEASURED_NO_IN_TREE_ORACLE_GRAMMAR`; the generator reports its official-syntax family count (68, including 14 `oracle_official_*` additions and 35 shared families usable with `--skip-ivory-unsupported`) and feature areas instead of pretending a grammar denominator.
The union has 206 family records, each tagged with its `generators` membership. `CREATE ASSERTION`, `CREATE TABLESPACE`, `IMPORT FOREIGN SCHEMA` and `SECURITY LABEL` are registered as `syntax_only` because the tested servers do not implement or lack required providers/fixtures. Keywords are embedded catalogues (PG 471, IvorySQL PG 511, Oracle 582 keywords) with deltas; keyword grammar coverage is declared `NOT_MEASURED`.

### Execution-backed coverage measurement

`--grammar-coverage` is a **static registry manifest**, not execution coverage. Measured coverage is provided by `coverage_report.py`; see the detailed design document: [`docs/coverage-measurement-design.md`](docs/coverage-measurement-design.md).

**Inputs**

- one or more `queries.jsonl` files or evidence run directories (repeat `--queries`);
- the static manifest from `--sqlsmith ./build/sqlsmith --grammar-coverage` or `--manifest FILE`;
- a live catalog snapshot captured through `--psql` + `--target`, or a saved `--catalog-snapshot FILE` for offline reproduction.

```sh
# PostgreSQL: capture live catalog and write a report
python3 coverage_report.py --dialect pg \
  --queries /path/to/evidence/run-... \
  --sqlsmith ./build/sqlsmith \
  --psql psql --target "host=... port=5432 user=... dbname=..." \
  --catalog-out /tmp/pg_catalog.json --report /tmp/pg_coverage.json

# IvorySQL Oracle: analyze with a saved catalog snapshot
python3 coverage_report.py --dialect ivorysql_oracle \
  --queries /path/to/evidence/run-... \
  --manifest /tmp/grammar_coverage.json \
  --catalog-snapshot /tmp/ivory_oracle_catalog.json \
  --report /tmp/ivory_oracle_coverage.json
```

**Measured dimensions (`sqlsmith-coverage-report-v1`)**

| Dimension | Denominator | Runtime evidence |
| --- | --- | --- |
| grammar | manifest statement productions (total and live-emittable), live statement families, and curated clause/expression probes over normalized SQL | `family` → `grammar_rule` from `status=ok` records |
| functions | distinct SQL-callable names in live `pg_catalog` (plus `sys` in Oracle mode), excluding type I/O, casts, operators, aggregate support, and package internals | call identifiers after comments and string literals are stripped |
| features | manifest feature groups that contain at least one live family | live families that produced `status=ok` records |
| packages | `ivorysql_oracle` only: built-in `sys.pg_package` packages and `pkgsrc`-declared `FUNCTION`/`PROCEDURE` members (`pg` reports `supported=false`) | `package.member` / `sys.package.member` calls |
| types | live catalog base/domain/enum/range/multirange types, with SQL aliases normalized to catalog surfaces | type contexts only: `::`, `CAST(... AS type)`, typed literals, `CREATE`/`ALTER TABLE` columns |

Primary coverage counts only records with `status=ok` (executed without unexpected error, and applicable result self-checks passed). The secondary `accepted_*` tier additionally includes `expected_error` and `result_mismatch` records. Each report contains explicit denominators, covered sets, missing lists, per-scope/feature/package breakdowns, and `accepted_*` counterparts. Credentials are never written to the catalog snapshot or report.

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

`test_live_cli.py` runs static contract checks always and adds live dry-run evidence/unique-directory/safe-only/`--require-test-db` checks when `SQLSMITH_TARGET` is set in the environment. `test_report_logic.cc` covers error classification, fingerprint dedup, conninfo redaction, JSON/evidence writing, result-check reporting and minimizer tokenization/delta debugging. `test_live_pretest.cc` covers package parsing, type normalization, deterministic fixture plans, schema override and CLI detection. `test_keyword_manifest.py`, `test_query_depth.py`, `test_native_grammar.py`, `test_oracle_diff.py` and `test_coverage_report.py` cover keyword catalogues, subquery depth validation, grammar coverage metadata, Oracle differential filtering/parsing/normalization, and execution-backed coverage tokenization/detection/report semantics.

## Project layout and license

- [`dialect.hh`](dialect.hh), [`dialect.cc`](dialect.cc), [`ivory_oracle.hh`](ivory_oracle.hh), [`ivory_oracle.cc`](ivory_oracle.cc), [`oracle_official.hh`](oracle_official.hh), [`oracle_official.cc`](oracle_official.cc): dialect generator hierarchy and generator selection; `ivory_oracle_generator` and `oracle_official_generator` are implemented independently.
- [`grammar_ext.cc`](grammar_ext.cc), [`oracle_grammar.cc`](oracle_grammar.cc), [`oracle_official_grammar.cc`](oracle_official_grammar.cc): statement-family implementations, shared Oracle families and Oracle-official-only families.
- [`live_pretest.*`](live_pretest.cc), [`live_verify.*`](live_verify.cc), [`run_report.*`](run_report.cc), [`sql_minimizer.*`](sql_minimizer.cc), [`package_meta.*`](package_meta.cc), [`query_depth.*`](query_depth.cc), [`keyword_manifest.*`](keyword_manifest.cc), [`coverage_report.py`](coverage_report.py), [`docs/coverage-measurement-design.md`](docs/coverage-measurement-design.md).
- [`ci/run_live_matrix.sh`](ci/run_live_matrix.sh), [`ci/compare_baseline.py`](ci/compare_baseline.py): live three-mode matrix and baseline regression comparison.
- [`README.org`](README.org) retains upstream SQLsmith build instructions, authors and cautions. SQLsmith was created by Andreas Seltenreich; this repository retains the [GPLv3 license](COPYING).