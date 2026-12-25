# pg_fuzz

[简体中文](README.zh-CN.md) · [Compatibility guide](compat_regression/README.md) · [Original SQLsmith documentation](README.org)

Run the same small, deterministic SQL examples against **PostgreSQL** and **IvorySQL** and see exactly where their results differ from the expected values. The fixed regression suite is separate from the original [SQLsmith](https://github.com/anse1/sqlsmith) C++ sources. It does not build or invoke SQLsmith.

## What each component does

| Component | Responsibility |
| --- | --- |
| Native C++ (`sqlsmith --offline-select`) | Generates SQL with the SQLsmith AST and checks it against in-memory fixtures. This command does not ask a database to execute the SQL. |
| [Fixed compatibility fixtures and checker](compat_regression/README.md) | `corpus.py` defines fixed statements and expected results. `run.py` prepares the plan and checks saved receipts; `verify_local.py` executes the plan in a disposable single-user database. This suite does not call SQLsmith. |
| [Generated-case verifier](compat_regression/verify_generated_nulls.py) | Takes selected output from the native generator and checks the actual ordered rows in a disposable database against independent expectations. It is not a second generator. |
| Python `test_*.py` scripts | Test drivers, not alternative application entry points. Some check the native CLI and require its binary; `compat_regression.test_run` tests the fixed checker without it. |

Both the native pipeline and fixed regression reports name three stages. A native in-memory match does not replace a database result or certify a fixed-suite receipt.

## Native SQLsmith: offline SELECT

After [building SQLsmith](README.org), run `./sqlsmith --offline-select --all` or `./sqlsmith --offline-select --seed=0` from the build directory. This entry point uses SQLsmith's own catalog, scopes and typed expressions against two synthetic tables. It binds 18 variants across 8 SELECT shapes, without connecting to a database or entering the original statement generator. The baseline JSON is unchanged. Add `--profile=postgres` or `--profile=ivory-oracle` to select the expanded generator, with `--kind=select` (default) or `--kind=procedure`. Each profile emits 37 bounded SELECT variants across 9 families and 24 procedure-body fragments across 6 families. Counts describe in-memory checks, not engine parser acceptance, grammar coverage or the database matrix below. [Implementation notes (Chinese)](OFFLINE-SELECT.zh-CN.md).

Add `--pipeline` (with an explicit dialect) to run native `pre_test → doing_test → post_test`: prepare a validated in-memory fixture, reuse the existing typed ASTs, and report deduplicated generated variants separately from fixture-level trials. SELECT `--all` reports 37 variants × 4 fixtures, not 148 syntax variants. Procedure mode reports 24 local-body trials. No external parser or database validation is performed. Add `--breadth` in the pipeline to include FULL OUTER JOIN, UNION/INTERSECT/EXCEPT with and without ALL, windows, and bounded procedure loop fragments. Per profile this is 49 SELECT variants (196 fixture trials) and 40 procedure-body trials.

## Fixed regression suite: quick start

From the repository root, use Python 3.10+ (standard library only). These commands do **not** need a database:

```sh
python3 -B -m unittest -v compat_regression.test_run
python3 compat_regression/run.py plan --profile ivory-oracle --seed 17
```

A plan reports `NOT_RUN`. For a real run, point `--bindir` at a **trusted local installation** containing `initdb` and `postgres`. Run as an unprivileged OS user on Linux. Replace the example path with your own.

```sh
python3 compat_regression/verify_local.py --profile postgres \
  --bindir /opt/postgresql/16/bin --seed 17 --evidence pg-run-17
```

The runner creates a fresh temporary cluster, uses a single backend without a listener, rolls back, checks cleanup and removes the cluster. It accepts no database address, existing data directory or input SQL. `--evidence` writes the SQL, output and JSON verdict to a **new** directory. To recheck the output offline:

```sh
python3 compat_regression/run.py post_test --profile postgres \
  --seed 17 --receipt pg-run-17/receipt.out
```

## What ran

These are **fixed semantic checks**, not grammar coverage. Each seed runs the full profile. The three seeds `0`, `4` and `17` exercise three different synthetic integer pairs and case orders.

| Profile | Tested installation | Matching cases per seed | CLI exit |
| --- | --- | ---: | ---: |
| `postgres` | PostgreSQL 16.4 | 47 / 47 | 0 |
| `ivory-pg` | IvorySQL 6.0, PG mode | 47 / 47 | 0 |
| `ivory-oracle` | IvorySQL 6.0, Oracle mode | 60 / 61 | 2 |

**Why exit 2?** In all three Oracle-mode runs, `ora_topn_rownum` returned `[2, 1]` instead of `[3, 2]`. Both `FETCH FIRST` and `ROW_NUMBER` returned `[3, 2]`. This matches the symptom tracked in [IvorySQL #3789](https://github.com/IvorySQL/IvorySQL/issues/3789). The checker keeps the [documented expectation](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ROWNUM-Pseudocolumn.html) and reports `MISMATCH`, even when the database process exits 0. No Oracle Database instance was run.

There are **69 distinct case IDs**: 39 shared, 8 for PG semantics and 22 specific to the IvorySQL Oracle profile. They include joins, nested subqueries, grouping, window functions, partitions, inheritance, triggers, DML results, procedural calls, dates and NULL handling. Replaying seeds does not increase that inventory. See the [profile matrix and result contract](compat_regression/README.md) for boundaries and reproduction steps.

## Project layout and license

- [`compat_regression/`](compat_regression/) contains the fixed corpus, offline checker, disposable runner and tests.
- [`README.org`](README.org) retains the upstream SQLsmith build instructions, authors and cautions. The original C++ tool has a different scope and operational risks; none of its execution paths are part of the matrix above.
- SQLsmith was created by Andreas Seltenreich. This repository retains the [GPLv3 license](COPYING).

### Generate, execute and verify a bounded SELECT family

The native SQLsmith AST can generate a NULLIF projection or filter (two argument orders /
two predicate shapes, three constants), with stable seeds and four synthetic fixtures:

```sh
./build/sqlsmith --offline-select --pipeline --null-branches --profile=postgres --seed=17
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --profile postgres --bindir /path/to/postgresql-16/bin --evidence ./pg-nulls-report
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --profile ivory-oracle --bindir /path/to/ivorysql-6.0/bin --evidence ./ivory-nulls-report
```

The verifier runs the actual generated SELECTs in a disposable single-user instance, never an existing
database. Only the twelve registered variants are accepted. By default all 12 × 4 = 48 cases run per
engine; add `--seed=17` to replay one. It compares ordered result rows, duplicates and NULLs to an
independently implemented evaluator; mismatch or missing evidence exits 1. Evidence directories must
be new. These counts measure this family, not coverage of PostgreSQL or IvorySQL grammar productions.

### Oracle-mode boolean selection and compatibility catalog

```sh
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --suite truth-branches --profile ivory-oracle --bindir /path/to/ivorysql-6.0/bin \
  --evidence ./ivory-truth-report
```

Use `--profile postgres` and a PG16 binary directory for the standard `IS NOT TRUE` counterpart.
The C++ generator uses projections and filters with two comparisons and three constants per
family; it covers all three boolean inputs, including an unknown comparison on a NULL score.
There are 12 native variants × four fixtures per engine. The Oracle-mode receipt separately
inventories registered `sys`/ivorysql_ora extension signatures on the tested installation.
Only `sys.lnnvl(boolean)` in that catalog is exercised by this generated suite. Other entries
are inventory only; the catalog excludes implicit SQL expressions and non-extension
PostgreSQL system functions, and is not an Oracle Database function index.

### Dialect generator layering

The native random generator separates dialects through the policy hierarchy in
[`dialect.hh`](dialect.hh): `pg_generator` provides the PostgreSQL default behavior and
`ivory_oracle_generator` is defined in separate [`ivory_oracle.hh`](ivory_oracle.hh)/
[`ivory_oracle.cc`](ivory_oracle.cc) files, inheriting from it and overriding only
Oracle-compatibility differences. Oracle-only statement families (package, package body,
ALTER PACKAGE and type body) live in [`oracle_grammar.cc`](oracle_grammar.cc) and are
registered only by `ivory_oracle_generator`, not mixed into the PostgreSQL family table.
`schema` owns a `grammar_generator`; statement-family filtering, column rendering, cast
rules, COALESCE/operator constraints, MERGE clauses, DDL/procedure syntax and catalog
queries are dispatched through virtual methods. Shared AST, expressions and
statement productions are not duplicated.

`./sqlsmith --grammar-coverage` currently reports 106 registered families and top-level
`stmt:` production coverage of PostgreSQL 16 `90/124`, IvorySQL 6.0 PG mode `90/125` and
Oracle mode `94/129`. This is a top-level production count, not sub-production or function
signature coverage. Some DCL/administration families (roles, procedural languages, access
methods and event triggers) expect a disposable test database and a connection user with
CREATEROLE/superuser privileges; each generated statement is executed in a transaction and
rolled back.

To test IvorySQL Oracle mode, connect to the independent Oracle-mode port configured by
`ivorysql.port` in the data directory's `ivorysql.conf` (for example, port 55435). The
generator detects `ivorysql.compatible_mode = oracle` on the connection and selects
`ivory_oracle_generator`; no session-level `SET ivorysql.compatible_mode` is issued. The
offline SELECT/procedure pipeline keeps its own bounded profile model, and its in-memory
checks are not counted as live database execution coverage.
