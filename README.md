# pg_fuzz

[简体中文](README.zh-CN.md) · [Original SQLsmith documentation](README.org)

`pg_fuzz` is a fork of [SQLsmith](https://github.com/anse1/sqlsmith) extended into a deterministic-seeded random SQL functional testing tool for **PostgreSQL 16**, **IvorySQL 6.0** (PG compatibility mode and Oracle compatibility mode) and **openGauss** (9.2-based catalog and grammar compatibility), plus a standalone **Redis/Valkey RESP2** backend. It generates SQL from SQLsmith's native C++ typed AST and catalog metadata, or Redis commands from live server command metadata, executes generated statements against a real disposable database or test keyspace, and reports categorized, deduplicated, reproducible evidence. There is no offline/mock execution path and no fixed SQL regression corpus.

## Architecture

| Component | Responsibility |
| --- | --- |
| `sqlsmith` (native C++) | Dialect-aware random SQL generator, live lifecycle (`pre_test → doing_test → post_test`), result verification, report/evidence writer and SQL minimizer. |
| `grammar_ext.*`, `oracle_grammar.cc`, `oracle_official_grammar.cc`, `opengauss.cc`, `opengauss_grammar.cc` | Unified statement-family registry and metadata, IvorySQL-specific and shared Oracle families, Oracle-official-only syntax families, and openGauss compatibility filters/mappings plus openGauss-native grammar-tree families (`og_*`). |
| `meta_generator.*`, `dialect.*`, `server_version.*`, `ivory_oracle.*`, `oracle_official.*`, `opengauss.*` | Layered generator policy: `meta_generator` is the dialect-neutral base. PostgreSQL version families are ordered so higher version generators inherit from lower ones (`pg19_generator → pg18_generator → pg17_generator → pg16_generator → pg_generator → meta_generator`; higher versions support older syntax and override only version-specific behavior), and are selected from parsed `select version()` output (`16.4` → `pg16`, `19.0` → `pg19`, older/unknown → `pg16`/generic). `ivory6_oracle_generator` derives from `pg19_generator` because IvorySQL 6.0 is based on PostgreSQL 19 (`ivory6_oracle_generator → pg19_generator → pg18_generator → pg17_generator → pg16_generator → pg_generator → meta_generator`) and reports its IvorySQL version (e.g. `ivorysql_oracle_6.0`); `opengauss_generator` derives directly from `pg_generator` (`opengauss_generator → pg_generator → meta_generator`) and overrides only openGauss 9.2-based policy differences; `oracle_official_generator` derives directly from `meta_generator`. Four explicit generator ids: `pg`, `ivorysql_oracle`, `opengauss`, `oracle` (official-syntax families only, no base PG families). `select version()` containing an openGauss marker selects `opengauss` automatically, with an `opengauss_version()` fallback when the vendor token is absent. DDL CREATE statements in `test_doing` create disposable target tables/columns with randomized names instead of selecting them from catalog base tables. |
| `parser/*` | Optional local SQL syntax-validation layer: `base_parser` abstract interface, `pg_parser` built from PostgreSQL `gram.y/scan.l`, `ivory_oracle_parser` built from IvorySQL `oracle_parser/ora_gram.y/ora_scan.l`, and `opengauss_parser` built from openGauss's own `src/common/backend/parser`. Three isolated Bison/Flex shared libraries expose a narrow C ABI and run without a database backend. `--parser` supports `pg`, `ivorysql_oracle` and `opengauss`; `oracle` rejects it. |
| `redis_protocol.*`, `redis_client.*`, `redis_catalog.*`, `redis_model.*`, `redis_generator.*`, `redis_fuzz.*` | Independent phase-1 Redis/Valkey RESP2 backend: binary-safe RESP2 codec, POSIX TCP client with timeouts/AUTH/SELECT, live `INFO server` + `COMMAND INFO` metadata, 41-command safe generator and in-memory result model, deterministic fixtures, prefix-scoped cleanup and state reset after mismatch/timeout. Reuses `run_report`, `skip_filter` (`command <name>` rules) and CLI evidence/exit-code plumbing; no SQL parser or `meta_generator` inheritance. See [`docs/redis-backend.md`](docs/redis-backend.md). |
| `live_pretest.*`, `type_value.*`, `package_meta.*`, `postgres.*` | Seeded `pre_test` fixtures in an isolated schema (contract objects, TPC-C style tables and catalog-driven random CREATE/INSERT tables), type-domain literal generation, package source (`pg_package.pkgsrc`) member parsing, and lazy reloading of new tables/routines/types/packages into the generator catalog. |
| `live_verify.*` | Independent libpq connection checking generated-family semantics against values computed in C++. |
| `run_report.*`, `sql_minimizer.*` | JSON reports/evidence, error classification/fingerprint deduplication, connection-string redaction, delta-debugging SQL minimization. |
| `query_budget.*`, `sql_shape.*`, `family_scheduler.*`, `target_rotation.*` | Per-statement complexity budgets, SQL normalization/shape-dedup keys, weighted fair family scheduling with timeout cooldown, and least-used builtin target rotation. |
| `result_verify.*` | Bounded exact row-multiset/affected-count repeatability for eligible rollback `SELECT`/DML; typed NULL capture, tri-state result, and volatile/order-dependent filtering. |
| `query_depth.*`, `keyword_manifest.*` | Bounded N-layer subquery nesting and embedded keyword catalogues for the three dialects. |
| `tools/coverage_report.py` | Execution-backed coverage measurement over real `queries.jsonl` evidence and live catalog snapshots (grammar, functions, features, packages, types). |
| `tests/test_*.py`, `tests/test_*.cc` | CLI/contract, coverage, depth, report/minimizer and pre_test unit tests. |

## CLI overview

```text
./build/sqlsmith --target="host=... port=5432 user=... dbname=pg_fuzz_test" [options]
```

Core options:

- `--max-queries=N`, `--max-seconds=N`: bounded live or dry-run loop (`--max-queries=0` runs only `pre_test`/`--verify` and cleanup). `--dry-run` prints SQL and records `skipped` evidence without executing generated statements; it still connects to load catalog metadata.
- `--no-connect`: fail-closed connection assertion. Only `--help`, `--version` or `--grammar-coverage` may be combined with it; a backend target, logger, dry run or parser-only workload is refused before backend dispatch.
- `--seed=N`: deterministic PRNG seed (also determines `pre_test` fixtures).
- `--pre-test[=0|1|false|off]`: `pre_test` is enabled by default for live PostgreSQL/IvorySQL targets (disabled for `--dry-run` and embedded backends). Fixtures are created in schema `sqlsmith_pt_<hex32(seed)>_<pid>` and dropped with `DROP SCHEMA ... CASCADE` after the loop; pass `--pre-test=0` to disable.
- `--pre-test-schema=NAME`: pin the `pre_test` schema name (must be a safe identifier starting with `sqlsmith_pt_`, requires enabled `pre_test`); use the failed run's `pre_test.schema` value during replay so the recreated fixtures have the same qualified names.
- `--rng-state=STATE|@FILE`: restore the serialized `smith::rng` state to reproduce a recorded run/error.
- `--evidence-dir=DIR` / `--report=PATH`: write a unique `run-YYYYMMDD-HHMMSS-PID/` directory (`manifest.json`, `queries.jsonl`, `errors.jsonl`, `summary.json`, RNG/pre_test/repro/cleanup evidence) and/or a single JSON report (`sqlsmith-run-report-v1`).
- `--verify`: run independent live result-checking cases (arithmetic, three-valued logic, NULL propagation, N-layer scalar/derived-table subqueries, DML/transaction rollback, expected SQLSTATEs, `pre_test` functions/procedures, Oracle package calls and Oracle return-value assertions). Exits 1 on mismatch.
- `--fail-on-unexpected`: exit non-zero when the run records unexpected errors or failed verification cases.
- `--safe-only`: exclude administrative/DCL/bulk/maintenance families identified by family metadata.
- `--require-test-db` + `--allow-database=NAME[,NAME]`: refuse to fuzz unless the connected database name looks disposable (contains `fuzz`/`sqlsmith`/`test` or starts with `pg_fuzz`) or is explicitly allowed.
- `--statement-timeout-ms=N`: per-statement timeout (default 2000 ms); timeouts are classified separately (`57014`). In the Redis backend it sets socket connect/read/write and per-command timeout.
- `--subquery-depth=N`: maximum nested subquery/subquery-sublink/derived-table/CTE depth (default 3, hard limit 64).
- `--grammar-coverage`: print registered families, per-generator grammar coverage (`pg`, `opengauss`, `ivorysql_oracle`, `oracle`), feature/risk/autocommit/safe-only metadata, feature matrix and keyword catalogues as JSON, then exit.
- `--generator=pg|ivorysql_oracle|opengauss|oracle|redis`: select an explicit generator. Without it, a `redis://` target selects `redis`; otherwise a server reporting `ivorysql.compatible_mode=oracle` selects `ivorysql_oracle`, a server whose `select version()` reports openGauss selects `opengauss` (with `opengauss_version()` fallback), or `pg` is used. `pg` resolves the versioned class from `select version()` (PostgreSQL 16.4 → `pg16`, 19.0 → `pg19`; higher version generators inherit from lower versions so newer syntax layers on older policy); `ivorysql_oracle` also records its IvorySQL version tag; `opengauss` records `opengauss_<major>.<minor>` when the version is known. `oracle` is explicit-only because Oracle grammar cannot be inferred from a PostgreSQL protocol server. The Redis generator is selected with `--generator=redis` + `--target=redis://...` (see the Redis backend section). The selected `generator_version` is written to `summary.json` (`database.generator_version`) and `manifest.json`.
- `--include-ivory-unsupported`: with `--generator=ivorysql_oracle`, also emit the known-unsupported families/features listed in the IvorySQL support matrix (default: filtered out so they do not dominate unexpected-error counts).
- `--skip-ivory-unsupported`: valid only with `--generator=oracle`; excludes Oracle families that IvorySQL 6.0 does not accept so the same generated SQL can be run on IvorySQL and real Oracle for behavior comparison.
- `--minimize=FILE`: delta-debug a failing SQL file against `--target` (same error fingerprint/SQLSTATE predicate, max 300 evaluations) and print the smallest failing SQL.
- `--legacy-self-check`: re-enable the six legacy fixed-expectation self-check families (`oracle_builtin_function_matrix`, `oracle_dual_select`, `oracle_expr_selfcheck`, `oracle_func_sys_extra`, `oracle_pkg_raw_func`, `oracle_sys_function_matrix`), disabled by default because they constrained shape diversity and duplicated catalog-driven validation; a 2026-12-29 recheck still observed 90 mismatches / 18 unexpected across 483 legacy records, mainly stale fixed expectations and already-filed compatibility gaps.
- `--result-check=off|repeatability` (default `repeatability`): re-execute eligible rollback `SELECT`/DML statements and compare exact typed row multisets (or known affected-row counts); missing/oversized capture is inconclusive. Ordered digest/first row are diagnostics, not equality.
- `--max-sql-bytes=N` (default 32768, `0` disables), `--max-relations=N` (8), `--max-from-items=N` (4), `--max-select-items=N` (8), `--max-srf-rows=N` (200): per-statement complexity budgets enforced during generation.
- `--max-family-shape=N` (default 8, `0` disables), `--weight-cap=N` (default 4): normalize each generated SQL into a shape key, cap repeated shapes per family, and bound weighted fair scheduling so low-weight families are not starved and timeout families cool down.
- `--family-weight=NAME=N[,NAME=N...]`: override scheduling weights for exact family names or `*`-suffixed prefixes (for example `--family-weight=oracle_*=3`); parsed weights must be 1–1000.
- `--metadata-refresh-every=N` (default 1000, `0` disables): reload test-schema objects (tables, routines, procedures, packages, types, indexes) every N scheduled statements.
- `--fixture-reset-every=N` (experimental, default `0`): replay fixture `DELETE`s in reverse dependency order and `INSERT`s in creation order every N scheduled statements; the default is off because of extra execution cost.
- `--concurrent-sessions=N` (default `0`, max 32) and `--concurrent-every=K` (default 20): every K scheduled queries execute random statements on N extra connections in parallel threads; probes use their own rollback transactions and restore the session `search_path`.
- `--target-rotate=0|1` (default `1`): rotate targetable builtin catalog functions/package members by least-use count so long runs do not get stuck on a small hot subset (wired to both the PostgreSQL `pg_builtin_function` family and the Oracle-compatible builtin target picker; stats are under target rotation in `summary.json`).
- `--builtin-sweep`: before random fuzzing, execute every targetable builtin target once (bounded by `--max-seconds`), for both PostgreSQL `pg_catalog` built-ins and Oracle-compatible built-in packages/functions. Safe `pg_catalog`/`sys` routines intentionally excluded from generic random `funcall` remain available as sweep-only targets when an explicit signature allowlist and argument-domain policy cover every parameter; the policy does not relax generic expression filtering.
- `--skip-file=FILE`: parse a skip list of `target`/`package.member`/`function`/`proc`/`feature` entries and exclude matching targets/families from both random generation and builtin sweep. For the Redis backend, `command <name>` (also `cmd` / `redis_command`) skips a Redis command; the other rule kinds are ignored there. `docs/skip-known-coredump.list` is the baseline coredump guard; `docs/skip-known-issues.list` additionally marks already-recorded real IvorySQL Oracle defects for clean-baseline collection (omit it when you want to keep seeing those bugs).
- `--parser=off|check|only` (default `off`): enable the local Bison/Flex syntax parser for the selected generator (`pg` → PostgreSQL parser; `ivorysql_oracle` → IvorySQL Oracle parser; `opengauss` → openGauss's own parser). `check` validates each generated statement locally before sending it to the database; invalid SQL is recorded as `parser_error` and never executed. `only` is a parser-only fast check that generates and validates SQL without opening a DUT, `pre_test`/`--verify`, concurrent probes, or executing generated SQL (it still uses `--target` read-only to load catalog metadata). Parser errors are emitted with SQLSTATE/position/message, stored in `queries.jsonl`/`errors.jsonl`/repro files, counted as unexpected (so `--fail-on-unexpected` fails), and summarized under `parser` in `summary.json`. `--parser` is not available for `--generator=oracle` or embedded SQLite/MonetDB backends; these are rejected before connecting to the target.

### Local SQL parser layer (Bison/Flex)

`src/parser/` provides a standalone syntax-validation layer used to test and optimize generators without a server round-trip:

- `base_parser` (`src/parser/base_parser.hh/.cc`) is the abstract base; `make_parser()` returns `pg_parser`, `ivory_oracle_parser` or `opengauss_parser`.
- `pg_parser` builds from PostgreSQL's own `src/backend/parser/{gram.y,scan.l,parser.c,scansup.c}` and `src/common/{keywords.c,kwlist_d.h,kwlookup.c}` plus node helpers (`makefuncs.c`, `list.c`, `value.c`).
- `ivory_oracle_parser` builds from IvorySQL's own Oracle-compatible parser `src/backend/oracle_parser/{ora_gram.y,ora_scan.l,liboracle_parser.c,ora_keywords.c,ora_kwlist_d.h,ora_gramparse.h}` (not the PostgreSQL parser and not IvorySQL's PG-mode `parser/gram.y`).
- `opengauss_parser` builds from openGauss's own `src/common/backend/parser/{gram.y,scan.l,parser.cpp,keywords.cpp,kwlookup.cpp,scansup.cpp}` plus node helpers (not the PostgreSQL/IvorySQL parser); `src/parser/runtime/parser_runtime_opengauss.cpp` supplies standalone openGauss backend runtime stubs (session/thread globals, arena memory contexts, `ereport()`/`setjmp` error capture, scanner/node helpers), with minimal external-header shims under `src/parser/runtime/opengauss_compat/`.
- `src/parser/runtime/parser_runtime.c` supplies only the minimal PostgreSQL/IvorySQL backend runtime services the grammars need (arena allocation, `ereport()`/`setjmp` error capture, scanner/node helpers, `snprintf` port shims). It never connects to a database.
- The three parsers compile to separate shared libraries (`libpgfuzz_pg_parser`, `libpgfuzz_ivory_oracle_parser` and `libpgfuzz_opengauss_parser`) with hidden internal symbols, `-Wl,-Bsymbolic` isolation, and one exported C entry point (`src/parser/parser_abi.h`), so multiple dialect grammars can coexist in one process. Each wrapper serializes calls to its dialect runtime with a mutex.

Build configuration (`cmake/Parser.cmake`):

```sh
cmake -S . -B build -DBUILD_TESTING=ON \
  -DPGFUZZ_ENABLE_PARSER=ON \
  -DPGFUZZ_PG_SOURCE_DIR=/path/to/postgresql-16.4 \
  -DPGFUZZ_IVORYSQL_SOURCE_DIR=/path/to/ivorysql6-src \
  -DPGFUZZ_OPENGAUSS_SOURCE_DIR=/path/to/openGauss-server \
  -DPGFUZZ_OPENGAUSS_CONFIG_DIR=/path/to/openGauss-configured-include
cmake --build build -j4
```

The PostgreSQL and IvorySQL source trees must already be configured/built enough to contain generated headers (`src/include/pg_config.h`, `src/common/kwlist_d.h`, and IvorySQL's `src/backend/oracle_parser/ora_kwlist_d.h`). The openGauss parser is built independently: it needs the openGauss source tree, `bison`/`flex`/`perl`, and a configured include directory containing `pg_config.h`, `pg_config_os.h`, `pg_config_version.h` (plus generated installed headers such as `storage/lwlocknames.h`); `PGFUZZ_OPENGAUSS_CONFIG_DIR` defaults to the source tree's `src/include`. CMake sanitizes/generates the openGauss build headers (`pg_config.h`, `errcodes.h`, `kwlist_d.h`, `gram.cpp`, `scan.inc`) in the build directory. If a source tree or required tool is missing, CMake prints a status message and disables the corresponding parser (`HAVE_PGFUZZ_PARSER` / `HAVE_PGFUZZ_OPENGAUSS_PARSER` remains undefined; `--parser=only|check` reports a clear error). The parser layer is disabled on Windows builds, while the normal generator/build continues to work.

Examples:

```sh
# Parser-only fast validation: generated SQL is never sent to the database.
./build/sqlsmith \
  --target="host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
  --parser=only --max-queries=3000 --seed=21 --report=/tmp/parser-only.json

# Gate live fuzzing: reject syntactically invalid SQL before execution.
./build/sqlsmith \
  --target="host=/tmp/sock_ivora port=55435 user=rjdb dbname=pg_fuzz_test" \
  --parser=check --evidence-dir=live-evidence/parser-check
```

Parser-only mode records valid statements as `parser_ok` and rejected statements as `parser_error` with `executed=false`; `check` mode runs the normal live lifecycle and records the same rejection status before the DUT call. Invalid SQL is printed to stderr with `--- PARSER ERROR ---`, SQLSTATE, character position and parser message. `parser` in `summary.json` reports `mode`, `dialect`, `available`, `checked`, and `invalid`. Syntax validation is intentionally shallow (grammar/scanner only, no semantic/catalog analysis); parser-only still needs `--target` for read-only schema metadata used by the generator.

### Redis backend (phase 1)

The Redis backend is a separate, dependency-free RESP2 implementation for standalone Redis/Valkey targets. Full design, command table, report schema, safety rules and phase-2 notes are in [`docs/redis-backend.md`](docs/redis-backend.md).

```sh
./build/sqlsmith \
  --generator=redis --target=redis://127.0.0.1:6379/0 \
  --max-queries=5000 --seed=12345 \
  --redis-key-prefix=pgfuzz_demo \
  --evidence-dir=/tmp/pgfuzz-redis-evidence --report=/tmp/pgfuzz-redis-report.json
```

- **Scope:** plain RESP2 over TCP, standalone mode only (`rediss://`, Cluster/Sentinel are rejected), optional `AUTH` and `SELECT` from the URI. TLS, transactions/Lua, blocking commands, pub/sub, streams, TTL, `DUMP`/`RESTORE`, and admin commands are not generated. SQL-only options (`--parser`, `--dry-run`, `--result-check`, `--concurrent-sessions`, `--rng-state`, `--grammar-coverage`) are rejected.
- **Options:** `--target=redis://[user:password@]host:port[/db]` (credentials redacted in reports/evidence), `--generator=redis`, `--redis-key-prefix=STR` (default `sqlsmith_redis_<seed>_<pid>`; must be a dedicated ephemeral namespace because cleanup deletes `<prefix>:*`), `--pre-test=0` to skip the five fixture keys, `--statement-timeout-ms` for socket/command timeout, and reused `--seed`, `--max-queries`, `--max-seconds`, `--evidence-dir`, `--report`, `--fail-on-unexpected`, `--skip-file` (`command <name>`), `--verbose`, `--dump-all-queries`, `--safe-only` (the phase-1 command set is already safe-only).
- **Commands (41, 7 families):** `redis.protocol` (`PING`, `ECHO`), `redis.key` (`DEL`, `EXISTS`, `TYPE`, `RENAME`, `RENAMENX`), `redis.string` (`SET`, `GET`, `STRLEN`, `APPEND`, `INCR`, `DECR`, `INCRBY`, `DECRBY`), `redis.list` (`LPUSH`, `RPUSH`, `LPOP`, `RPOP`, `LLEN`, `LINDEX`, `LRANGE`, `LSET`, `LREM`), `redis.hash` (`HSET`, `HGET`, `HDEL`, `HEXISTS`, `HLEN`, `HSTRLEN`), `redis.set` (`SADD`, `SREM`, `SISMEMBER`, `SCARD`), `redis.zset` (`ZADD`, `ZREM`, `ZCARD`, `ZSCORE`, `ZRANK`, `ZREVRANK`, `ZRANGE`). Live `INFO server` and `COMMAND INFO` metadata gate availability and arity/key positions before every generated command.
- **Model and evidence:** a deterministic 25-key pool (`<prefix>:f:{string,list,hash,set,zset}` fixtures + `<prefix>:k:0..19`) drives binary-safe values, int64 boundaries and update/duplicate/no-op paths. An in-memory model predicts every reply and next state (integer parsing aligned with Redis `string2ll`, including `DECRBY LLONG_MIN` ordering); state is committed only on exact match or matching error class. Mismatch/timeout/connection-loss triggers prefix cleanup + fixture replay + model reset. `sql` records include readable command plus RESP2 request hex; `pre_test_fixtures.redis`, `post_test_cleanup.json` (`SCAN`+`DEL`, rescan residual check), `queries.jsonl`, `errors.jsonl`, `repro/`, and the `redis` section of `summary.json`/report are populated. `--pre-test=0` emits no fixture file.
- **Verified snapshot (2026-12-28, Redis 7.2.5 standalone):** remote full build + `ctest` 12/12 passed; live CLI suite (random run, skip `command set`, `--pre-test=0`, proxy-injected timeout/reconnect/reset) passed; 60,000 live queries across six seeds covered all 41 commands with 0 result mismatches, 0 unexpected errors, 0 timeouts and residual keys 0 (`DBSIZE=0`). A 10,000-query run uncovered the Redis `DECRBY LLONG_MIN` pre-check behaviour, now modeled and covered by a unit regression test; AUTH + `SELECT` db3 smoke also verified credential redaction.

### Lifecycle and fixture scenarios

Live PostgreSQL/IvorySQL runs follow the `pre_test → test_doing → post_test` lifecycle. The full design (data flow, isolation, type domains, cleanup and reproduction) is documented in [`docs/lifecycle-design.md`](docs/lifecycle-design.md).

1. **pre_test** (default on): a deterministic plan selected from `--seed` creates an isolated schema. It contains stable contract objects (table/view/sequence/index/function/procedure; PG trigger function/trigger; Oracle package spec+body, object type/type body), 9 TPC-C style relational tables with constraints and seed rows (`warehouse`, `district`, `customer`, `item`, `stock`, `orders`, `new_order`, `order_line`, `history`), and 2–3 catalog-driven random tables (`pt<hex>_rtN`) whose column types/typmods come from live catalog metadata and whose 5–8 rows are generated from type value domains (normal/boundary) and inserted with CREATE/INSERT only. Oracle `''`-as-NULL semantics are handled for NOT NULL text columns. Each fixture is executed independently; failures are reported in `pre_test.failures`, and successful runs emit `pre_test_fixture.sql` / `pre_test_objects.json` into the evidence directory.
2. **catalog refresh**: `reload_test_schema` reloads new tables, columns/constraints, routines, standalone procedures, package members, types and indexes into the SQLsmith `schema`, rebuilds indexes, and binds the isolated schema as `active_test_schema`; generated DDL families route disposable objects into it and the DUT session sets `search_path` accordingly.
3. **test_doing**: generated statements execute through a single libpq DUT. Values are generated per type domain (`type_value`: normal/boundary/failure, typmod-aware numeric/varchar, full-range float sampling, calendar-valid dates, enum labels, etc.); expressions use catalog-loaded types/operators/functions and `pg_cast` rules. Transactional statements roll back at statement end; families that require autocommit (`VACUUM`, cluster-wide DDL, `CREATE/DROP DATABASE` pairs, etc.) are tagged in family metadata. A failed statement gets a best-effort `ROLLBACK`. Every statement records status, SQLSTATE, message, row count, elapsed time and (for unexpected/mismatch/timeout) the RNG state before generation.
4. **post_test**: the isolated schema is dropped with `DROP SCHEMA ... CASCADE`, a residual probe checks schema/relations/routines, and the outcome (`cleanup_ok`, `schema_exists`, `residual_objects`, ledger path) is recorded in `summary.json` + `post_test_cleanup.json`. Cleanup also runs on pre_test failure paths and via an exception guard.

### Adaptive fuzzing controls (P0/P1/P2)

The default run is tuned for steady discovery rather than a few noisy families:

- **Known-unsupported filtering**: in `ivorysql_oracle` mode, 21 known-unsupported families/features from the support matrix are filtered out by default (use `--include-ivory-unsupported` to probe them explicitly). The matrix is exported in `summary.json` as `ivorysql_support_matrix`.
- **Complexity and timeout budgets**: planner gates bound SQL bytes, relation count, FROM items, SELECT items and `generate_series` rows; `statement_timeout` defaults to 2000 ms. This removed the long-tail timeout bottleneck observed in the baseline 10-minute run.
- **Fair scheduling and shape dedup**: `family_scheduler` picks among eligible families with weighted fairness, caps effective weights (`--weight-cap=4`), applies cooldown penalties after timeouts and rejects over-repeated normalized SQL shapes per family (`--max-family-shape=8`). Statistics are written to `family_scheduler` in `summary.json`.
- **Legacy self-check retirement**: the six fixed-expectation self-check families are disabled by default (`--legacy-self-check` re-enables them); catalog-target result checks and the generic repeatability checker remain active. This avoids fixed SQL skeletons dominating the run while keeping semantic checking.
- **Metadata refresh and fixture reset**: `schema::fill_scope` rebuilds scope references after `reload_test_schema`; `--metadata-refresh-every=1000` reloads the test schema periodically. `--fixture-reset-every=N` replays fixture deletes/inserts in dependency order (disabled by default). Counter fields are in `adaptive_runtime` in `summary.json`.
- **Concurrent sessions**: extra connections execute independent random rollback statements concurrently; probes are counted in `adaptive_runtime` (`concurrent_probes`, `concurrent_executions`, `concurrent_errors`).
- **New P2 families**: `transaction_dml_lifecycle` (transaction rollback/commit around DML), `partitioned_table_lifecycle` (PG-only partitioned tables), and `rls_policy_lifecycle` (PG-only row-level security policies) exercise object dependency and session/transaction lifecycle paths.
- **Type/value domain expansion**: pre_test fixtures now cover `bit`, `varbit` (typmod lengths), `inet`, `cidr`, `macaddr`, `macaddr8` in addition to scalar/JSON/UUID/bytea domains; `cidr` literals mask host bits. `xml` remains in scalar value generation but is excluded from pre_test fixture columns because some PostgreSQL builds have no libxml support; missing-libxml errors are classified as `environmental_error`, not bugs.
- **Targeted construct, type and lifecycle families**: `select_typed_literal` (self-checked date/timestamp/timestamptz/time/timetz literals), `select_array_constructor` (`ARRAY[...]`/`ARRAY(subquery)`/multidimensional arrays plus length checks), `do_plpgsql_lifecycle` (PostgreSQL dollar-quoted `DO` with dynamic `EXECUTE` and exception handling), `create_dependency_lifecycle` (randomly named table/index/view/DML with optional `ALTER` and cascade cleanup), and `oracle_lob_raw_type_lifecycle` (`RAW(8)`/`LONG RAW`/`BLOB`/`NCLOB`/`TIMESTAMP WITH LOCAL TIME ZONE` PL/SQL lifecycle). `pg_builtin_function` is a default PostgreSQL family participating in target rotation.

### Error classification, dedup and evidence

Each executed statement is classified as `ok`, `expected_error` (class `22` data exceptions for PostgreSQL families, `23` integrity constraints, `54` program limit), `timeout` (`57014`), `environmental_error` (`42501` permission, class `08` connection, `53`/`58` resources, or missing libxml support for XML helpers), or `unexpected_error`. Oracle-compatible `oracle_*` families keep class `22` as `unexpected_error`: those generators emit type-checked expressions, so a data exception there is a semantic candidate rather than random DML noise. Unexpected errors are deduplicated by a normalized fingerprint (SQLSTATE + message with literal values/numbers normalized). Evidence files:

- `manifest.json`: sanitized target/dialect/version/seed and initial RNG state file path;
- `queries.jsonl`: streamed one record per generated statement (SQL, family, executed flag, status, rows, elapsed_ms, SQLSTATE, message, `result_checked`, `result_digest`, `result_preview`, and `rng_state_before` for unexpected/mismatch/timeout records);
- `errors.jsonl`: one JSON error group per line, matching `summary.errors`, with per-class counts and first SQL/context including `example_sql_file`, `example_rng_state_file` and `example_index`;
- `summary.json`: counts, family matrix (including `result_checked`/`result_mismatches`), verification cases, `pre_test`/`post_test` status, repro/evidence paths and exit code;
- `rng_state.initial` and `repro/error-<index>.sql` / `.rngstate`: replay inputs for recorded failures and their generating RNG state;
- `pre_test_fixture.sql`, `pre_test_objects.json`, `post_test_cleanup.json`: fixture and cleanup evidence.

Statements from value-checked families set `result_checked=true`; the runner validates the declared scalar or host count-pair contract. The default `--result-check=repeatability` separately re-executes eligible single-statement rollback `SELECT`/DML on the same driver, compares exact column types and bounded row multisets (preserving duplicates and NULL), or known affected-row counts when no result set exists; volatile/stateful constructs (time/random/sequence/`pg_export_snapshot`/advisory-lock/`tablesample`, `pg_stat_*`/`pg_ls_*`/`pg_current_*`/`v$*` catalog or session views, `ora_dbms_random`/`ora_dbms_output` and similar stateful helpers, autocommit statements, multi-statement blocks and legacy self-check families) are skipped. Generic assertions also skip LIMIT/OFFSET/FETCH, DISTINCT ON, ROWNUM, window/ordering-dependent aggregates and EXPLAIN text without a deterministic order contract; the original SQL is still generated and executed. The bag capture is bounded (10,000 rows, 8 MiB of encoded cells), with unknown/oversized capture explicitly inconclusive. The ordered digest is streaming diagnostic evidence only, not used to declare equality. A second execution error is classified by its own SQLSTATE, not disguised as a semantic mismatch. `repeatability_attempted` = matched + mismatched + inconclusive; `repeatability_checked` counts conclusive comparisons. See `result_verification` in `summary.json` and the per-statement repeatability outcome/detail in `queries.jsonl`. Repeatability is not independent correctness or ordering verification.

Passwords in libpq connection strings (`password=...`, including quoted values) are redacted before being written to reports/evidence.

### No-connection functional fixture

The production generator currently needs live catalog metadata. Neither `--dry-run` nor `--parser=only` is a no-connection mode. `./build/sqlsmith --no-connect --grammar-coverage` can inspect static registrations; it is not a SQL-generation run. The guard rejects all backend/logging options rather than silently substituting an invented catalog.

For the existing bounded, CPU-only SELECT AST contract test, build with `BUILD_TESTING=ON` and run `./build/native_rhs_fixture PATH pg` (also `ivory-pg`, `ivory-oracle`, `og`). This is a separate test executable, not an alternative production SQL generator. It uses a tiny synthetic catalog, a fixed seed and a second fixed regression case named `alternate`, with at most 400 construction attempts. The receipt records the actual seed, configured depth and branch balance, adapter label, attempted/failed constructions and synthetic catalog provenance. The fixture neither connects to a database nor executes generated SQL. It tests retained root SELECT shapes and internal synthetic projection/type consistency, not real type binding or semantics; other families remain unmeasured.

The v2 fixture uses the explicitly labelled `pg16-basic-synthetic-v2` reference profile across all four adapters (not four verified server catalogs). Its five concrete column types include `int8`, and the synthetic `count(int4)` aggregate result is `int8` (the concrete subset of PostgreSQL 16's bigint-returning COUNT). The receipt identifies this profile and signature and labels the validation `SYNTHETIC_REFERENCE_ONLY`. The CPU unit additionally checks a fixed non-degenerate typed projection and rejects a deliberately narrowed bigint column/signature; these fixed checks are **not** counted as generated SQL, execution, or new grammar coverage. The receipt checker rejects missing, contradictory, or falsely server-verified v2 catalog metadata. See [the PostgreSQL 16 aggregate reference](https://www.postgresql.org/docs/16/functions-aggregate.html).

### Offline audit of a returned run

Copy the entire run directory, then run `python3 -B ci/check_run_receipt.py /path/to/copied/run-directory`. No connection, SQL execution, or original-host paths are needed. Keep `summary.json`, `manifest.json`, `queries.jsonl` and `errors.jsonl` together. Query JSONL is read one record at a time. The checker verifies the run identity, contiguous indexes, per-family and total status counts, error groups, fixture results and repeatability counts from their individual records. The live matrix uses the same evidence checks before accepting a workload. `unique_sql` keeps its historical distinct-executed-text meaning; `unique_executed_sql` is the explicit alias. `unique_generated_sql` counts distinct nonempty emitted SQL strings (including skipped and locally rejected strings; an aborted construction with no SQL is excluded). These are exact text counts rather than structural or grammar coverage. New receipts validate the two-field contract independently from JSONL; older receipts without either field remain readable.

Exit **0 / EVIDENCE_CONSISTENT** means the records agree, not that every query passed or that a database bug was proven. A result mismatch is counted inside unexpected errors; a timeout has its own bucket. Unchecked output and repeatability are not independent semantic verification. Exit **2 / INCOMPLETE/INVALID** means the audit could not be completed; a summary or screenshot alone is insufficient. This is not a signature, origin attestation, or measurement of database code coverage.

### Oracle mode and dialect behavior

Connect IvorySQL Oracle mode through the independent Oracle port configured by `ivorysql.port` in the data directory's `ivorysql.conf` (for example port 55435). The generator detects `ivorysql.compatible_mode`; no `SET ivorysql.compatible_mode` is issued.

`oracle_grammar.cc` contains the shared Oracle-compatible family table; `oracle_official_grammar.cc` adds 14 Oracle-official-only families (set operators `UNION`/`INTERSECT`/`EXCEPT`/`MINUS`, recursive CTE with `SEARCH`/`CYCLE`, `START WITH`/`CONNECT BY`/`ORDER SIBLINGS BY`, `ROLLUP`/`CUBE`/`GROUPING SETS`/`GROUPING_ID`, analytic/window functions and `RATIO_TO_REPORT`, `OFFSET`/`FETCH ... WITH TIES`, SQL/JSON, `XMLTABLE`/`XMLQUERY`, `MODEL`, Oracle `CREATE TABLE`/`VIEW`/`SEQUENCE`, Oracle-only PL/SQL datatypes, and `MERGE`).

The three generators are kept separate:
- `pg` emits base PostgreSQL statement families only.
- `ivorysql_oracle` emits base Oracle-compatible families plus all shared Oracle families and the `ora_gram.y` `REPACK`/`WAIT` extras. By default it filters the 21 known-unsupported families/features from the support matrix (for example `CREATE SYNONYM`, `INSERT ALL`, collection types/`BULK COLLECT`/`FORALL`, `EXECUTE IMMEDIATE`, `GOTO`, `MINUS`/`CONNECT BY`/`PIVOT`/`KEEP`/`XMLAGG.getClobVal`/`UTL_RAW.CAST_TO_VARCHAR2`, package overload, type body) so they do not flood unexpected-error counts; pass `--include-ivory-unsupported` to emit them explicitly for compatibility probing.
- `oracle` emits the complete official-syntax family table (74 families: 60 shared + 14 official-only); `--skip-ivory-unsupported` filters it down to the 35 shared families IvorySQL also supports (39 excluded) for differential runs against both databases.

The shared Oracle families cover package spec/body (including overloads, package variables, initialization blocks, package-level records and member procedures), `ALTER PACKAGE`, object type body, package calls, anonymous blocks/PL/iSQL control flow/cursors/exceptions/records/`%TYPE`/`%ROWTYPE`, standalone functions/procedures, `(+)` outer joins, a safe-API matrix for all 12 built-in packages (`DBMS_LOCK`, `DBMS_OUTPUT`, `DBMS_RANDOM`, `DBMS_SCHEDULER`, `DBMS_SESSION`, `DBMS_TRANSACTION`, `DBMS_UTILITY`, `UTL_ENCODE`, `UTL_FILE`, `UTL_MATCH`, `UTL_RAW`, `UTL_URL`), Oracle built-in function/type matrices, and high-risk path families. `package_meta` parses `pg_catalog.pg_package.pkgsrc` declarations so loaded packages remain callable. Explicit `--generator=oracle` makes unsupported syntax visible as classified errors/evidence when run against IvorySQL without the skip flag; `ivorysql_oracle` hides the 21 matrix-unsupported families by default and exposes them only with `--include-ivory-unsupported`.

IvorySQL's `ora_gram.y` accepts `ALTER PACKAGE ... EDITIONABLE|NONEDITIONABLE` but rejects `ALTER PACKAGE ... COMPILE [BODY|SPECIFICATION]` with `42601`, unlike real Oracle. The shared `oracle_alter_package` generator therefore keeps the compile variants only for the official Oracle generator; `ivorysql_oracle` (and `oracle --skip-ivory-unsupported`) emit only the editionable/noneditionable forms. This syntax issue was found by running the local parser-only check over generated SQL and is covered by `tests/test_parser_layer.cc`.

Edge inputs and structural diversity are built into the Oracle generators. Values and expressions are composed recursively with SQLsmith-style randomness instead of fixed templates or fixed parameter pools: numeric/string/date/timestamp/RAW parameters are generated randomly by type with boundary, failure and combination coverage (zero, signed values, int32/int64 boundaries, high precision and scientific notation; empty/space/quotes/`%_`/Chinese/emoji/long strings; years 0001 through 9999 and leap days). `oracle_select` and `oracle_vary_select` vary `from dual` queries into derived tables, CTEs, `ROWNUM` filters and `UNION ALL`; `oracle_datatype_declarations` isolates numeric, datetime/interval, character, RAW/LOB, XMLTYPE, BOOLEAN, ROWID/UROWID, PLS_INTEGER/SIMPLE_INTEGER and NVARCHAR2 cases into independent random scenarios so one unsupported type cannot mask the others. `oracle_structured_query` composes 1–10 random CTE rows with 2–6 random steps covering predicates, `IN`/`EXISTS`/correlated subqueries, `DISTINCT`, ordering/`FETCH`/`OFFSET`/`ROWNUM`/`FETCH WITH TIES`, `DENSE_RANK`/`RANK`/`ROW_NUMBER` and partitioned window aggregates, `ROWS BETWEEN` window frames, `JOIN`/`LEFT JOIN` semi and anti joins, `GROUP BY`/`HAVING` aggregation, set operations, `LIKE`/`BETWEEN` predicates and nested derived tables. Semantic checking now relies on catalog-target result families and the generic repeatability checker described above; the six fixed-expectation legacy self-check families are retired to `--legacy-self-check` opt-in mode to remove fixed SQL skeletons and increase random shape coverage.

`oracle_diff.py` by default loads all generated families and compares deterministic read-only queries plus DDL, PL/SQL and non-SELECT multi-statement cases against a real Oracle instance through SQL*Plus CSV batch output and against IvorySQL via `psql`, cleaning generated objects on both engines; `--read-only` keeps the legacy read-only SELECT/WITH mode and `--family` filters families. It also includes 18 curated edge cases:

```sh
python3 tools/oracle_diff.py --queries <evidence-run-dir> \
  --ivory-psql /path/to/psql --ivory-target "host=... port=... user=... dbname=..." \
  --oracle-cmd /path/to/sqlplus-wrapper.sh --report /tmp/oracle-diff.json
```

It classifies each query as `match`, `value_mismatch`, `shape_mismatch`, `ivory_error`, `oracle_error` or `both_error`, normalizes numeric/temporal/interval/RAW values, and treats top-level `ORDER BY` as ordered. `--oracle-cmd` is user-supplied so credentials stay out of the repository; when the wrapper calls `docker exec`, run it as a user allowed to access `/var/run/docker.sock` (for example `root` or a `docker` group member). `--fail-on-mismatch` makes mismatches exit non-zero.

### openGauss mode and dialect behavior

`opengauss_generator` is a native C++ generator that derives directly from `pg_generator` (`opengauss_generator → pg_generator → meta_generator`). It does not reuse the PostgreSQL versioned inheritance chain because openGauss forked PostgreSQL 9.2 and diverges in parser grammar, catalog columns and runtime behavior. The generator is selected automatically when `select version()` contains an openGauss marker (for example `PostgreSQL 9.2.4 (openGauss-1.0.0 build ...)` or `(openGauss 8.0.0-RC1 build ...)`), with `opengauss_version()` as a fallback when the vendor token is absent; `--generator=opengauss` selects it explicitly. `version_tag()` reports `opengauss_<major>.<minor>` when available and `opengauss` otherwise.

Catalog and runtime compatibility adaptations include: using `current_setting('sql_compatibility')` and a standalone `pg_is_in_recovery()` instead of `current_setting(text, bool)`; loading types through a `pg_type`/`pg_namespace` join with `quote_ident()` instead of `regnamespace`/`format()`; omitting `attgenerated` from column metadata; querying only user columns with `attnum > 0` (excluding openGauss hidden system columns such as `xc_node_id`/`xc_node_hash`); double-quoting catalog column references because openGauss reserves additional keywords such as `COLLATION`; excluding package-owned routines (`not propackage`) from scalar/aggregate/window/set-returning catalogs; keeping openGauss system schemas (including `pg_catalog` and `information_schema`, whose ustore relations cannot be mixed with astore fixtures) and unsupported catalog types (`uint1/2/4/8`, `year`, `line`) out of the random table/type pools by giving excluded type OIDs pseudo placeholders; requiring a strong password for generated roles/users/groups; using `EXECUTE PROCEDURE` for openGauss triggers; disabling `FETCH ... WITH TIES`, `LATERAL (subquery ...)`, materialized-view `WITH NO DATA`, and non-`MAXVALUE/CACHE` `ALTER SEQUENCE` options; splitting autocommit `CLUSTER` statements with statement-boundary markers; and using openGauss-valid `pre_test` fixtures (`CREATE FUNCTION ... (integer)`, `CREATE PROCEDURE ... AS BEGIN NULL; END;`, typed `DROP FUNCTION/PROCEDURE ... (integer)`, schema DDL without `IF NOT EXISTS`, openGauss trigger syntax and A-mode date literals).

The shared PostgreSQL base family table is filtered to 15 families whose syntax openGauss' `gram.y` does not accept or that rely on PostgreSQL 11+ partition syntax (`alter_collation`, `alter_object_depends`, `alter_operator`, `alter_statistics`, `alter_tablespace`, `alter_type_set`, `create_policy`, `alter_policy`, `rls_policy_lifecycle`, `create_statistics`, `create_transform`, `drop_transform`, `import_foreign_schema`, `partitioned_table_lifecycle`, `call`). Capability switches (`pg_generator` defaults on, `opengauss_generator` overrides off) additionally trim openGauss-incompatible variants inside remaining families: single-clause MERGE without `WHEN ... AND` conditions, no parenthesized `ANALYZE` options, no `VACUUM ... disable_page_skipping`, no event-trigger rename, no publication truncate/columns/rename, no `CREATE TABLE ... USING <am>`, no `ALTER SYSTEM RESET`, no `ALTER DATABASE ... ALLOW_CONNECTIONS`, no subscription `connect` or `create_slot` options or `ALTER SUBSCRIPTION ... REFRESH`, role options use openGauss `SYSADMIN/NOSYSADMIN` instead of `SUPERUSER/BYPASSRLS`, no `DROP DATABASE ... WITH (FORCE)`, and no `CREATE OR REPLACE TRIGGER`. In addition, ROLE positions use catalog-backed role identifiers instead of `CURRENT_USER/SESSION_USER/CURRENT_ROLE` keywords, `ALTER DEFAULT PRIVILEGES` omits `SCHEMAS`, `DISCARD` omits `SEQUENCES` (uses `ALL`), `CREATE EXTENSION` omits `CASCADE`, `REFRESH MATERIALIZED VIEW` omits `WITH NO DATA`, window frames omit `GROUPS` bounds, floating failure literals avoid openGauss lexer-overflowing `1e400`, `CREATE USER MAPPING` omits `IF NOT EXISTS`, and subscription `slot_name` uses the `'none'` string literal.

In addition to the shared PostgreSQL base families, `opengauss_grammar.cc` registers 86 openGauss-native `og_*` families derived from openGauss `gram.y` top-level statement productions: synonym DDL, package/package body/drop package, procedure/alter procedure/compile/call/anonymous block, `ALTER SESSION`/`ALTER SCHEMA`/`ALTER USER ... SET`/`DROP GROUP`, resource pool, workload group, app workload group mapping, audit policy, masking policy, policy label, RLS policy, data source, directory, materialized-view log, contview, stream, database-level grant/revoke, shrink, verify, and 29 `syntax_only` administrative families (event, diagnostic, delimiter, node/node group, coordinator, barrier, clean-connection, exec-direct, shutdown, global config, key, model, weak-password dictionary, snapshot, timecapsule, purge, variable-multiset). Live families are generated from grammar trees with live catalog lookups where required: `og_call` targets standalone procedures or zero-argument pure deterministic `pg_catalog` functions; masking/RLS/audit families build disposable type-safe tables, labels, policies and cleanup statements; package/audit/policy objects always clean up residual definitions first; and `og_verify` picks an existing user table in live mode while keeping a self-contained syntax-only lifecycle for parser checks.

Verification scope is deliberately explicit: this repository is built and tested against PostgreSQL 16.4 and IvorySQL 6.0 instances, plus a GaussDB Kernel 507.0.T1 container used as the openGauss-family catalog metadata and live/parser validation target. openGauss support is verified by full remote build, all 12 `ctest` cases (including the openGauss parser unit test, `pre_test` plan, generator inheritance, generation policy and static grammar manifest assertions), the local Bison/Flex openGauss parser layer, and live random execution against the GaussDB container. `--parser=only --generator=opengauss` reads the container catalog and sends no test SQL. `--grammar-coverage` reports openGauss' `gram.y` denominator of 197 top-level `stmt` productions: 217 registered families, 185 live-emittable/default-scheduled families, 197/197 supported statement productions and 165 live-emittable productions (32 productions have only `syntax_only` coverage: 29 openGauss administrative families plus 3 inherited families). The local Bison/Flex parser layer includes openGauss's own parser: `--parser` supports `pg`, `ivorysql_oracle` and `opengauss` (`oracle` still rejects it). `tools/coverage_report.py --dialect` still accepts only `pg` and `ivorysql_oracle`; openGauss currently has the static `--grammar-coverage` manifest only.

`--grammar-coverage` reports per-generator **static registry metadata** as grammar-v3 JSON; it is not execution coverage (`coverage_semantics.runtime_measured=false`):
- `pg`: PostgreSQL 16 `gram.y` statement productions, `124/124` supported (`120` live-emittable productions; 4 `syntax_only` families); 146 registered families (`142` live/default-scheduled).
- `opengauss`: openGauss `gram.y` statement productions, `197/197` supported (`165` live-emittable productions); 217 registered families (`185` live/default-scheduled; 86 openGauss-native `og_*` families plus 131 shared/overridden PostgreSQL base families after excluding 15 incompatible families).
- `ivorysql_oracle`: IvorySQL 6.0 Oracle grammar (`ora_gram.y`/`pl_gram.y`) statement productions, `129/129` supported (`125` live-emittable productions); 204 registered families (`200` live-emittable; `174` default-scheduled after excluding 21 matrix-unsupported and 5 legacy self-check families), including `CREATE PACKAGE`/`ALTER PACKAGE`/package call productions.
- `oracle`: no in-tree Oracle yacc grammar exists in this repository, so statement-production coverage is explicitly `NOT_MEASURED_NO_IN_TREE_ORACLE_GRAMMAR`; the generator reports its official-syntax family count (74, including 14 `oracle_official_*` additions and 60 shared families, 35 usable with `--skip-ivory-unsupported`) and feature areas instead of pretending a grammar denominator.
The union has 308 family records (`275` live-emittable), each tagged with its `generators` membership and default-scheduled flags (`pg`: 146 registered / 142 live / 142 default-scheduled; `opengauss`: 217 registered / 185 live / 185 default-scheduled; `ivorysql_oracle`: 204 registered / 200 live / 174 default-scheduled after excluding 21 matrix-unsupported and 5 legacy self-check families; `oracle`: 74 registered / 74 live). `CREATE ASSERTION`, `CREATE TABLESPACE`, `IMPORT FOREIGN SCHEMA`, `SECURITY LABEL` and the 29 openGauss administrative `og_*` families are registered as `syntax_only`. Keywords are embedded catalogues (PG 471, IvorySQL PG 511, Oracle 582 keywords) with deltas; keyword grammar coverage is declared `NOT_MEASURED`.

### Execution-backed coverage measurement

`--grammar-coverage` is a **static registry manifest**, not execution coverage. Measured coverage is provided by `tools/coverage_report.py`; see the detailed design document: [`docs/coverage-measurement-design.md`](docs/coverage-measurement-design.md).

**Inputs**

- one or more `queries.jsonl` files or evidence run directories (repeat `--queries`);
- the static manifest from `--sqlsmith ./build/sqlsmith --grammar-coverage` or `--manifest FILE`;
- a live catalog snapshot captured through `--psql` + `--target`, or a saved `--catalog-snapshot FILE` for offline reproduction.

```sh
# PostgreSQL: capture live catalog and write a report
python3 tools/coverage_report.py --dialect pg \
  --queries /path/to/evidence/run-... \
  --sqlsmith ./build/sqlsmith \
  --psql psql --target "host=... port=5432 user=... dbname=..." \
  --catalog-out /tmp/pg_catalog.json --report /tmp/pg_coverage.json

# IvorySQL Oracle: analyze with a saved catalog snapshot
python3 tools/coverage_report.py --dialect ivorysql_oracle \
  --queries /path/to/evidence/run-... \
  --manifest /tmp/grammar_coverage.json \
  --catalog-snapshot /tmp/ivory_oracle_catalog.json \
  --report /tmp/ivory_oracle_coverage.json
```

**Measured dimensions (`sqlsmith-coverage-report-v1`)**

| Dimension | Denominator | Runtime evidence |
| --- | --- | --- |
| grammar | manifest statement productions (total and live-emittable), live statement families, default-scheduled families (excluding matrix-unsupported/legacy self-check), and curated clause/expression probes over normalized SQL | `family` → `grammar_rule` from `status=ok` records |
| functions | distinct SQL-callable names in live `pg_catalog` (plus `sys` in Oracle mode), excluding type I/O, casts, operators, aggregate support, and package internals | call identifiers after comments and string literals are stripped |
| features | manifest feature groups that contain at least one live family | live families that produced `status=ok` records |
| packages | `ivorysql_oracle` only: built-in `sys.pg_package` packages and `pkgsrc`-declared `FUNCTION`/`PROCEDURE` members (`pg` reports `supported=false`) | `package.member` / `sys.package.member` calls |
| types | live catalog base/domain/enum/range/multirange types, with SQL aliases normalized to catalog surfaces | type contexts only: `::`, `CAST(... AS type)`, typed literals, `CREATE`/`ALTER TABLE` columns |

Primary coverage counts only records with `status=ok` (executed without unexpected error, and applicable result self-checks passed). The secondary `accepted_*` tier additionally includes `expected_error` and `result_mismatch` records. Each report contains explicit denominators, covered sets, missing lists, per-scope/feature/package breakdowns, `default_scheduled_*` counters with `excluded_from_default_schedule` reasons, and `accepted_*` counterparts; `inputs` records the git commit, report timestamp, dialect/generator, static manifest summary and auto-discovered `summary.json` run metadata. Credentials are never written to the catalog snapshot or report.

Nested subqueries are controlled by `query_depth`: scalar subqueries, EXISTS/IN/ANY/SOME/ALL sublinks, FROM derived tables, LATERAL subqueries and CTE queries recurse up to the configured depth and fall back to non-subquery alternatives at the limit.

## Latest live verification

On 2026-12-29 (code commit `cb8aa31`), `sqlsmith --generator=ivorysql_oracle --max-seconds=600 --seed=20261232 --skip-file=docs/skip-known-issues.list --builtin-sweep --branch-balance --family-weight=oracle_*=3` ran against IvorySQL 6.0 Oracle-compatible mode (PostgreSQL 19.0 protocol, port 55435) with the default `pre_test → test_doing → post_test` lifecycle:

| Metric | Result |
| --- | --- |
| Wall-clock duration | 600.3 s (`--max-seconds=600`) |
| Generated / executed / unique SQL | 81,185 / 81,185 / 78,613 |
| `ok` | 73,304 |
| `expected_error` / `timeout` / `environmental_error` | 7,879 / 2 / 0 |
| `unexpected_error` / `result_mismatch` | 0 / 0 |
| Built-in sweep | 2,814 / 2,814 targetable built-ins executed in 706 ms, all `ok` |
| Result self-checks | 28,158 result checks / 0 mismatches; 1,577 repeatability re-executions / 1,577 matched, 0 mismatches |
| Target rotation | 2,814 targets registered, 1,628 used, 4,643 picks |
| Family scheduling | 168 / 168 families picked; `oracle_*` share 26,837 / 81,185 (33.1%); 78,371 accepted shapes, 57,630 duplicate shapes rejected |
| Metadata refresh | 78 refreshes / 0 failures |
| Unique error fingerprints | 2,760 |
| `pre_test` | 32 fixtures created, 0 failures |
| `post_test` | `cleanup_ok=true`, `schema_exists=false`, `residual_objects=0` |
| Process / server | exit code 0; 0 broken connections, 0 generation failures, 0 environmental errors |

The two `timeout` records (`select_recursive_cte`, `update`) are ordinary statement timeouts (`57014`), not unexpected errors. Target-only argument policies and the `xmlvalidate` stub filter removed the residual noise from earlier 10-minute runs; the 10-minute baseline is clean under `docs/skip-known-issues.list` (4 coredump rules plus `oracle_predefined_exceptions` and `oracle_plsql_reverse_loop`). Differential checks on the same day against Oracle 21c (`tools/oracle_diff.py --read-only`) covered 98 curated/evidence cases (`65` exact matches, `17` both-error, `15` Oracle-only errors) and 300 generated read-only cases (`189` exact matches, `0` value mismatches, `58` Oracle-only errors, `53` both-error); the single curated-case value mismatch is the already-filed `LENGTH(RAW)` issue #4689 (`24` in Oracle vs `12` in IvorySQL for `length(utl_raw.cast_to_raw('中文测试'))`). A 65 s opt-in `--legacy-self-check` revalidation produced 483 legacy records with 90 `result_mismatch` and 18 `unexpected_error` (375 `ok`), dominated by stale fixed expectations and known filed compatibility gaps; the six legacy families remain opt-in and disabled by default.

### Measured execution coverage snapshot (2026-12-29, commit `cb8aa31`)

`tools/coverage_report.py` primary (`status=ok`) counts from the final IvorySQL Oracle 10-minute evidence (81,185 records) and the 60 s PostgreSQL 16.4 live evidence (18,904 records). Inventory-contract rows use `--builtin-sweep --builtin-inventory`; tokenizer rows are the function-name fallback measurement:

| Dimension | `ivorysql_oracle` | `pg` |
| --- | --- | --- |
| Grammar statement families | 168/200 live (204 registered; 168/174 default-scheduled) | 142/142 live (146 registered) |
| Statement productions | 124/125 live (129 total) | 120/120 live (124 total) |
| Syntax constructs | 40/45 | 39/39 |
| Features | 11/11 | 10/10 |
| Built-in catalog targets | 2,814/4,561 targetable (1,747 filtered); 2,814/2,814 swept, all `ok` | 1,904/3,286 targetable (1,382 filtered); 1,904/1,904 swept (1,828 `ok`, 66 expected, 10 environmental) |
| Built-in functions (inventory contract) | 2,734/2,734 (100.00%) | 1,833/1,904 (96.27%) |
| Function names observed (tokenizer) | 852/1,417 (60.13%) | 654/1,177 (55.56%) |
| Packages / members | 12/12 packages; 78/80 members contract-matched (80/80 executed) | n/a |
| Types | 79/80 | 64/65 |

### PostgreSQL 16.4 verification (commit `cb8aa31`)

- `--generator=pg --builtin-sweep --max-seconds=60 --seed=20261232 --skip-file=docs/skip-known-coredump.list --branch-balance`: the sweep stage executed all 1,904/1,904 targetable built-ins in 384 ms; 18,904 records total with 17,451 `ok`, 1,420 `expected_error`, 32 `environmental_error` (local PG build without libxml: `0A000 unsupported XML feature`), 0 `unexpected_error`, 1 timeout, 2,793 result checks / 0 mismatches, 725 repeatability re-executions / 725 matched; `pre_test` 34 fixtures, `post_test` clean (`residual_objects=0`).
- Remote full build and `ctest --output-on-failure`: 18/18 tests passed on the final code.

### Versioned generator selection smoke checks (2026-12-28)

`select version()` now drives both PostgreSQL version-family selection and the recorded generator label (no separate `SHOW server_version_num` query):

| Target | `select version()` summary | Selected generator | 20-query check |
| --- | --- | --- | --- |
| PostgreSQL 16.4, port 55432 | `PostgreSQL 16.4 ...` | `pg16` | 20 generated/executed, 0 unexpected, 0 mismatches |
| IvorySQL 6.0 PG mode, port 55433 | `PostgreSQL 19.0 (IvorySQL 6.0) ...` | `pg19` | 20 generated/executed (`--pre-test=0`), 0 unexpected, 0 mismatches |
| IvorySQL 6.0 Oracle mode, port 55435 | `PostgreSQL 19.0 (IvorySQL 6.0) ...` | `ivorysql_oracle_6.0` | 20 generated/executed, 0 unexpected, 0 mismatches |

The IvorySQL PG-mode default `pre_test` path hit a backend segmentation fault during the `CREATE FUNCTION ... LANGUAGE plpgsql` fixture DDL (a database-side failure in an unchanged pre_test code path), so the version-selection smoke check for that port isolated generation with `--pre-test=0`. Unit coverage (`test_generation_policy`) verifies parsing `16.4`/`17.2`/`18.1`/`19.0 (IvorySQL 6.0)` and dispatch to `pg16`/`pg17`/`pg18`/`pg19`; `tests/test_native_grammar.py` verifies the inheritance chain and `select version()` source use.

openGauss verification (2026-12-28): remote full build succeeded and `ctest --output-on-failure` passed 12/12; `--grammar-coverage` reports the openGauss denominator `197` with `197/197` supported productions (`165` live-emittable) and `215` registered / `183` live/default-scheduled families (including `86` openGauss-native `og_*` families). Against the GaussDB Kernel 507.0.T1 container, `--generator=opengauss --parser=only --max-queries=10000 --seed=7777` reported `checked=10000 invalid=0` (covering 180 statement families including 56 `og_*` families) after fixing generator issues such as quoted reserved column names, audit privilege lists, `og_call` target filtering, masking/RLS setup, package/audit cleanup and `ALTER SCHEMA` branch selection. The final 5-minute live run (`--generator=opengauss --max-seconds=300 --seed=20261228 --metadata-refresh-every=1000 --fixture-reset-every=2000`, run id `run-20261228-085845-20065`) executed the full default `pre_test → test_doing → post_test` lifecycle: `duration_ms=301276`, `generated/executed=22243/22243`, `ok=15141`, `expected_error=1533`, `environmental_error=7`, `unexpected_error=5562` (25.0%, down from 46.3% in the first 5-minute run), `timeouts=0`, `broken_connections=0`, `unique_sql=21671`, `unique_errors=2588`, `avg_elapsed_ms=10.638`, `result_checked=720` with 2 `result_mismatch` records both traced to time-dependent `pg_catalog.gs_password_deadline()` in repeatability/self-check assertions (not database bugs), 34 `pre_test` fixtures with 0 failures, `post_test cleanup_ok=true / schema_exists=false / residual_objects=0`, and target rotation using 420 of 3,219 registered targets. The remaining unexpected errors are dominated by GaussDB 507 feature/configuration gaps (domain, publication/subscription, FDW/foreign table, data source, event trigger, operator family, extension, text search configuration/dictionary, `LANGUAGE`, stream, workload group, `ratio_to_report` window ordering, `last_insert_id`, and similar unsupported features) rather than generator syntax errors; openGauss compatibility fixes in this round cover role passwords, trigger `EXECUTE PROCEDURE`, hidden system columns, system-schema/type exclusion, `WITH TIES`, `LATERAL` subqueries, materialized-view `WITH NO DATA`, `ALTER SEQUENCE` options and `CLUSTER` autocommit boundaries. Full openGauss `pre_test → test_doing → post_test` lifecycle execution is verified by this run.

## Bugs found and reported upstream

The following IvorySQL issues were found during `pg_fuzz` random/differential testing and Oracle 21c verification, and have been filed upstream by the maintainer:

| Issue | Summary |
| --- | --- |
| [#4689](https://github.com/IvorySQL/IvorySQL/issues/4689) | Oracle mode: `LENGTH(RAW)` returns byte count instead of two hex characters per byte |
| [#4662](https://github.com/IvorySQL/IvorySQL/issues/4662) | Oracle mode: `LPAD`/`RPAD` measure length in characters instead of display width for multibyte strings |
| [#4612](https://github.com/IvorySQL/IvorySQL/issues/4612) | `TO_BLOB(varchar2)` casts text to BLOB instead of decoding hexadecimal |
| [#4608](https://github.com/IvorySQL/IvorySQL/issues/4608) | PL/iSQL backend SIGSEGV after an exception handler raises an error (stale `exception_handling_estate` pointer) |
| [#4569](https://github.com/IvorySQL/IvorySQL/issues/4569) | `TO_MULTI_BYTE` maps backtick to U+2018 instead of fullwidth grave accent U+FF40 |
| [#4567](https://github.com/IvorySQL/IvorySQL/issues/4567) | `UTL_URL.ESCAPE` always escapes `[` and `]` instead of treating them as reserved characters |
| [#4565](https://github.com/IvorySQL/IvorySQL/issues/4565) | `UTL_ENCODE.BASE64_ENCODE` appends a trailing line break after the final line |
| [#4543](https://github.com/IvorySQL/IvorySQL/issues/4543) | `DBMS_SCHEDULER` `FREQ=WEEKLY` anchors `INTERVAL` windows at `start_date` weekday instead of Monday |
| [#4541](https://github.com/IvorySQL/IvorySQL/issues/4541) | Oracle mode: `LOWER`/`UPPER`/`INITCAP`/`TRANSLATE` reject `NUMBER` arguments instead of implicit `VARCHAR2` conversion |

Duplicate submissions [#4564](https://github.com/IvorySQL/IvorySQL/issues/4564) (for #4565) and [#4607](https://github.com/IvorySQL/IvorySQL/issues/4607) (for #4608) are omitted from the table.

## CI matrix, tests and baseline comparison

```sh
cmake -S . -B build -DBUILD_TESTING=ON \
  -DPGFUZZ_ENABLE_PARSER=ON \
  -DPGFUZZ_PG_SOURCE_DIR=/path/to/postgresql-16.4 \
  -DPGFUZZ_IVORYSQL_SOURCE_DIR=/path/to/ivorysql6-src && cmake --build build -j4
(cd build && ctest --output-on-failure)     # pure unit + CLI/contract tests

PG_TARGET="host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
IVORY_PG_TARGET="host=/tmp/sock_ivpg port=55433 user=rjdb dbname=pg_fuzz_test" \
IVORY_ORACLE_TARGET="host=/tmp/sock_ivora port=55435 user=rjdb dbname=pg_fuzz_test" \
OPENGAUSS_TARGET="host=/tmp/sock_og port=55436 user=rjdb dbname=pg_fuzz_test" \
SQLSMITH_SAFE_ONLY=1 SQLSMITH_QUERIES=300 ./ci/run_live_matrix.sh

python3 ci/compare_baseline.py live-evidence/matrix-ABCD1234/ivory-oracle-report.json baseline.json
```

`tests/test_live_cli.py` runs static contract checks always and adds live dry-run evidence/unique-directory/safe-only/`--require-test-db` checks when `SQLSMITH_TARGET` is set in the environment. `tests/test_report_logic.cc` covers error classification, fingerprint dedup, conninfo redaction, JSON/evidence writing, result-check reporting, parser-error classification/reporting, RNG/repro evidence and minimizer tokenization/delta debugging. `tests/test_parser_layer.cc` covers the abstract `base_parser` factory and both Bison/Flex dialect parsers (valid/invalid SQL, SQLSTATE/position/message, PG vs IvorySQL Oracle grammar differences, and the no-parser build fallback). `tests/test_live_pretest.cc` covers package parsing, type normalization/value domains, deterministic fixture plans including TPC-C/random tables, schema override and CLI detection. `tests/test_redis.cc` covers RESP2 codec/URI/client protocol edges, live `INFO`/`COMMAND INFO` parsing and arity/key validation, all 41 model commands including boundary/error ordering and binary-safe collections, generator/catalog simulation across 8 seeds, and skip-filter `command` rules. `tests/test_redis_cli.py` covers static Redis help/option rejection/skip-file errors and, with `SQLSMITH_REDIS_TARGET=redis://...`, live random/cleanup, skip-command, `--pre-test=0` and timeout-reconnect-reset proxy checks. `tests/test_keyword_manifest.py`, `tests/test_query_depth.py`, `tests/test_native_grammar.py`, `tests/test_oracle_diff.py` and `tests/test_coverage_report.py` cover keyword catalogues, subquery depth validation, grammar coverage metadata, Oracle differential filtering/parsing/normalization, and execution-backed coverage tokenization/detection/report semantics. The default `ctest` suite contains 18 tests; supplying `PGFUZZ_RHS_SOURCE_DIR` adds two optional locked-upstream-source and mapping verifications (20 total). Live database and enabled-parser checks still depend on the configured test environment.

## Project layout and license

```text
src/        production C++ sources and headers
tests/      C++ unit tests and Python CLI/contract tests
tools/      coverage, Oracle differential and locked Bison inventory tools
data/       SQL log schema, known-error lists and XML transform data
docs/       design documents, reports, skip lists and documentation assets
ci/         live four-mode matrix and baseline comparison
cmake/      CMake find modules and Parser.cmake (Bison/Flex parser layer build)
src/parser/ base_parser + pg_parser + ivory_oracle_parser + standalone runtime shim
```

- [`src/parser/base_parser.hh`](src/parser/base_parser.hh), [`src/parser/pg_parser.hh`](src/parser/pg_parser.hh), [`src/parser/ivory_oracle_parser.hh`](src/parser/ivory_oracle_parser.hh), [`src/parser/runtime/parser_runtime.c`](src/parser/runtime/parser_runtime.c), [`src/parser/parser_abi.h`](src/parser/parser_abi.h): standalone Bison/Flex syntax parser layer and C ABI.

- [`src/dialect.hh`](src/dialect.hh), [`src/dialect.cc`](src/dialect.cc), [`src/ivory_oracle.hh`](src/ivory_oracle.hh), [`src/ivory_oracle.cc`](src/ivory_oracle.cc), [`src/oracle_official.hh`](src/oracle_official.hh), [`src/oracle_official.cc`](src/oracle_official.cc): dialect generator hierarchy and generator selection; `ivory6_oracle_generator` derives from the PostgreSQL 19 generator chain, while `oracle_official_generator` is implemented independently.
- [`src/grammar_ext.cc`](src/grammar_ext.cc), [`src/oracle_grammar.cc`](src/oracle_grammar.cc), [`src/oracle_official_grammar.cc`](src/oracle_official_grammar.cc): statement-family implementations, shared Oracle families and Oracle-official-only families.
- [`src/live_pretest.*`](src/live_pretest.cc), [`src/type_value.*`](src/type_value.cc), [`src/live_verify.*`](src/live_verify.cc), [`src/run_report.*`](src/run_report.cc), [`src/sql_minimizer.*`](src/sql_minimizer.cc), [`src/package_meta.*`](src/package_meta.cc), [`src/query_depth.*`](src/query_depth.cc), [`src/keyword_manifest.*`](src/keyword_manifest.cc), [`tools/coverage_report.py`](tools/coverage_report.py), [`docs/lifecycle-design.md`](docs/lifecycle-design.md), [`docs/coverage-measurement-design.md`](docs/coverage-measurement-design.md).
- [`src/redis_protocol.hh`](src/redis_protocol.hh), [`src/redis_client.hh`](src/redis_client.hh), [`src/redis_catalog.hh`](src/redis_catalog.hh), [`src/redis_model.hh`](src/redis_model.hh), [`src/redis_generator.hh`](src/redis_generator.hh), [`src/redis_fuzz.hh`](src/redis_fuzz.hh), [`docs/redis-backend.md`](docs/redis-backend.md): standalone RESP2 Redis/Valkey backend, live catalog/model/generator, cleanup/evidence and design document.
- [`tests/`](tests/), [`tools/`](tools/), [`data/`](data/), [`docs/`](docs/): unit/CLI tests, analysis tools, runtime data and design documentation.
- [`ci/run_live_matrix.sh`](ci/run_live_matrix.sh), [`ci/compare_baseline.py`](ci/compare_baseline.py): live four-mode matrix and baseline regression comparison.
- [`README.org`](README.org) retains upstream SQLsmith build instructions, authors and cautions. SQLsmith was created by Andreas Seltenreich; this repository retains the [GPLv3 license](COPYING).
The [four-mode coverage and semantic-oracle roadmap](docs/four-mode-coverage-roadmap.md) tracks remaining implementation and runtime acceptance for PostgreSQL, IvorySQL PG/Oracle and openGauss; Oracle Database differential validation is deferred.

- `--branch-balance`: optionally prioritize underused instrumented emitted grammar-tree and typed WHERE/LIMIT AST decisions, with random exploration. Per-query `syntax_selected`/`syntax_candidates` and summary `generator_decision_coverage` distinguish discovered/generated/executed/successful/checked; this is **not** the official gram.y RHS denominator. Default off preserves the original sampling stream while collecting traces.

- [Version-locked Bison RHS inventory](docs/grammar-rhs-inventory.md): source-level denominators for eight SQL/procedural grammars across the four priority modes; reproducible IDs and explicit unmapped alternatives. Runtime parser and kernel coverage remain NOT_MEASURED. This is a metadata tool, not another SQL generator.

- [Native RHS evidence overlay](docs/grammar-rhs-inventory.md#native-proof-overlay): actual rendered root query_spec WHERE/LIMIT forms mapped to a small reviewed subset (51 versioned alternatives) of the locked source inventories, with separate statement execution/check context. Real parser reductions and independent per-alternative behavior remain NOT_MEASURED.
