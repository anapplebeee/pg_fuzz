# Compatibility regression: operation and evidence

[简体中文](README.zh-CN.md) · [Project home](../README.md)

## Run one profile

Use Python 3.10+ on Linux as a non-root user. Substitute your own trusted PostgreSQL or IvorySQL installation. `--bindir` selects executables that will run locally, not a target server. Each command below uses a new data directory, even if two profiles use the same binaries. Evidence directories must not already exist.

```sh
python3 compat_regression/verify_local.py --profile postgres \
  --bindir /opt/postgresql/16/bin --seed 17 --evidence pg17
python3 compat_regression/verify_local.py --profile ivory-pg \
  --bindir /opt/ivorysql/6/bin --seed 17 --evidence ipg17
python3 compat_regression/verify_local.py --profile ivory-oracle \
  --bindir /opt/ivorysql/6/bin --seed 17 --evidence iora17
```

On the tested [IvorySQL 6.0 release](https://github.com/IvorySQL/IvorySQL/tree/2269591ea327cbf99e7db6f518ec6ecf67cdadee), the **last command exits 2** for an observed value mismatch (below). A nonzero exit is actionable: check `assessment`, `doing_test.cases` and `post_test.database_diagnostics`. Don't suppress it in CI.

```sh
# Review the fixed plan or its single-user input stream without executing it.
python3 compat_regression/run.py plan --profile ivory-oracle --seed 17
python3 compat_regression/run.py sql --profile ivory-oracle --seed 17

# Independently parse the saved raw output; use the same checkout, profile and seed.
python3 compat_regression/run.py post_test --profile ivory-oracle \
  --seed 17 --receipt iora17/receipt.out
```

`run.py` never connects to a database. Its default profile is `postgres` and the default seed is `0`. `verify_local.py` requires an explicit profile and bin directory. `plan` and `sql` exit 0 on successful **generation**, not verification. The SQL is formatted for [single-user mode](https://www.postgresql.org/docs/16/app-postgres.html), one complete command per physical line. It is not an Oracle client or `psql` script: IvorySQL procedural blocks here do not include the client-side slash terminator.

## Three stages

1. **pre_test.** [`corpus.py`](corpus.py) defines the temporary objects, queries and their independent expected values. The runner initializes a fresh UTF-8 database (C locale, UTC), starts `postgres --single` without a listener, enters a transaction and records the actual engine, database mode, session mode, empty-string setting and search path. The 27 fixture statements create only session-local objects and synthetic rows. Eight counts and three sums are checked before the first case.
2. **doing_test.** Each case has an entry marker, a savepoint, optional fixed setup and a single result array. The subsequent rollback to its savepoint prevents an insert, update or delete from changing later cases. A seed (unsigned 32-bit) selects the order and one of three integer pairs; it never drops tests or changes SQL structures. Seeds `0`, `4` and `17` use `(1,2)`, `(11,12)` and `(101,102)`, respectively.
3. **post_test.** The final counts and sums must match the initial contract. After transaction rollback, the suite checks for remaining `cr_` relations and routines in the session's temporary schema. The temporary cluster is then removed. [`run.py`](run.py) verifies the plan fingerprint, ordered unique markers, metadata and typed JSON values. JSON `true`, `1`, `1.0` and `"1"` are different. A missing result is never an empty array.

The [local launcher](verify_local.py) supports only the built-in plan. It accepts no SQL file, connection string, role, existing data directory, or server options. Native stages have 90-second timeouts and a five-second per-statement timeout. The native command records process exit codes and SHA-256 hashes of both binaries, emitted SQL and raw combined output. An optional `--evidence` directory contains `plan.sql`, `receipt.out` and `report.json`. A failed native stage leaves the best-effort case counts visible, but sets the success rate to `null`. Keep the originals: offline replay checks receipt consistency, **not** native exit codes or provenance. The input limit is 1 MiB, UTF-8. The `pgcr-v2` protocol rejects old or mixed receipts. Use the original checkout for `pgcr-v1` receipts.

## Profile matrix

| Contract | `postgres` | `ivory-pg` | `ivory-oracle` |
| --- | --- | --- | --- |
| Tested engine | PostgreSQL 16.4 | IvorySQL 6.0 (PG 19.0) | IvorySQL 6.0 (PG 19.0) |
| Database / session mode | both absent | `pg` / `pg` | `oracle` / `oracle` |
| Empty string conversion | absent | off | on |
| Search path | `pg_catalog, pg_temp` | `pg_catalog, pg_temp` | `sys, pg_catalog, pg_temp` |
| Trigger function language | PL/pgSQL | PL/pgSQL | PL/iSQL |
| Shared + profile checks | 39 + 8 | 39 + 8 | 39 + 22 |

[IvorySQL modes](https://docs.ivorysql.org/en/ivorysql-doc/v6.0/about_ivorysql) are checked independently of the profile label. Keeping `sys` first in Oracle mode matters: reversing the order can select PostgreSQL's `substr` overload. Temporary objects are qualified as `pg_temp`. The trigger declaration uses `EXECUTE FUNCTION` in **all** profiles. The Oracle-style inline `FOR EACH ROW BEGIN … END` form was not accepted in a separate setup trial and is not counted as covered.

| Group | Assertions |
| --- | --- |
| 25 shared query cases | Correlated and nested [subqueries](https://www.postgresql.org/docs/16/functions-subquery.html), empty/NULL semantics, outer and lateral joins, [CTEs](https://www.postgresql.org/docs/16/queries-with.html), grouping sets, FILTER, ordered [windows](https://www.postgresql.org/docs/16/functions-window.html), set operations, JSON null vs missing, leap-day rollover |
| 14 shared storage and DML cases | [Partition](https://www.postgresql.org/docs/16/ddl-partitioning.html) bounds, defaults, partition movement, list/range subpartitions, [inheritance](https://www.postgresql.org/docs/16/ddl-inherit.html) and ONLY, strict PL/pgSQL function, [trigger effects](https://www.postgresql.org/docs/16/plpgsql-trigger.html), INSERT/UPDATE/DELETE RETURNING and old/new visibility |
| 8 PG checks | Empty strings, substring bounds, arrays with ordinality, both ON CONFLICT branches, CALL, anonymous loop and cursor |
| 22 IvorySQL Oracle-mode checks | 16 Oracle SQL expectations, 5 [PL/iSQL](https://docs.ivorysql.org/en/ivorysql-doc/v6.0/oracle_compatibility/compat_function_procedure) checks (function, procedure, anonymous loop, nested function, cursor) and 1 IvorySQL JSON transport assertion |

`reference` names the basis of the expected value, not a second execution. For `oracle:NAME`, consult the Oracle 19c SQL Language Reference: [NULLs](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/Nulls.html), [SUBSTR](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/SUBSTR.html), [INSTR](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/INSTR.html), [NVL](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/NVL.html), [NVL2](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/NVL2.html), [DECODE](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/DECODE.html), [LNNVL](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/LNNVL.html), [ADD_MONTHS](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ADD_MONTHS.html), [LAST_DAY](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/LAST_DAY.html), [MONTHS_BETWEEN](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/MONTHS_BETWEEN.html), [TO_DATE](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/TO_DATE.html), [TRUNC](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/TRUNC-date.html) and [TO_NUMBER](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/TO_NUMBER.html). The final three references are in the table below.

## Interpreting the result

On the three seeds, all nine initializations and backends exited 0. All fixtures were restored and rollback checks matched. PostgreSQL matched 141/141 observations, IvorySQL PG mode 141/141, and IvorySQL Oracle mode 180/183. The latter counts **one repeated difference**, not three independent issues.

| Case | Documented expectation on IDs 1, 2, 3 | IvorySQL 6.0 Oracle mode, each seed | Verdict |
| --- | --- | --- | --- |
| [Ordered subquery + ROWNUM](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ROWNUM-Pseudocolumn.html), descending order repeated outside | `[3,2]` | `[2,1]` | `MISMATCH`, [existing #3789](https://github.com/IvorySQL/IvorySQL/issues/3789) |
| [FETCH FIRST](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/SELECT.html) | `[3,2]` | `[3,2]` | `MATCH` |
| [ROW_NUMBER](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ROW_NUMBER.html) | `[3,2]` | `[3,2]` | `MATCH` |

The shared `coalesce_nullif_case` checks the SQL predicate `COALESCE(NULL,0,4)=0`. Separately, `ora_number_transport` checks the IvorySQL type, JSON value and predicate: `["number","0",true]`. This serialization convention is **not** an Oracle Database guarantee. JSON wrappers and explicit integer projections transport the results; they are not evidence of complete type compatibility.

- `PASS` is the only verification verdict with exit 0. `MISMATCH` means all evidence arrived but values differed. `EXECUTION_ERROR` covers database diagnostics, process failures and timeouts. `INCOMPLETE` and `RECEIPT_INVALID` cover missing or contradictory evidence. Each of these failures exits 2. Invocation, I/O or malformed input errors also exit 2, possibly without JSON.
- Per case, `MATCH` and `MISMATCH` both count as observed. `ERROR`, `NO_RESULT` (started but missing a row) and `NOT_RUN` do not. `success_rate` uses matched / observed; read it alongside observed / planned and the overall verdict. The ratio is suppressed when the mode or receipt is invalid.
- This is one session with fixed data, not a test of concurrency, foreign servers, arbitrary DDL, privilege changes or the upstream generator. No Oracle Database was run. No `gram.y` or `pl_gram.y` production counter is installed; `grammar_production_coverage` remains `NOT_MEASURED`.

For changes, add the query and independent typed expectation together in [`corpus.py`](corpus.py), use a stable ID, preserve deterministic ordering, and update [the tests](test_run.py) and both language guides. Recheck all three profiles with the three fixture pairs before changing reported counts.

To run the synthetic receipt/checker tests without any database:

```sh
python3 -B -m unittest compat_regression.test_run
```

From a CMake build with Python 3.10+ and testing enabled, use
`(cd build && ctest -R '^fixed_compatibility_receipts$' --output-on-failure)`.
