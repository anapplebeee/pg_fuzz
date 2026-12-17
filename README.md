# pg_fuzz

[简体中文](README.zh-CN.md) · [Compatibility guide](compat_regression/README.md) · [Original SQLsmith documentation](README.org)

Run the same small, deterministic SQL examples against **PostgreSQL** and **IvorySQL** and see exactly where their results differ from the expected values. The fixed regression suite is separate from the original [SQLsmith](https://github.com/anse1/sqlsmith) C++ sources. It does not build or invoke SQLsmith.

## Quick start

From the repository root, use Python 3.10+ (standard library only). These commands do **not** need a database:

```sh
python3 -m unittest discover -s compat_regression -v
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
