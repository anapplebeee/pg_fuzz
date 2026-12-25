# pg_fuzz

[简体中文](README.zh-CN.md) · [Original SQLsmith documentation](README.org)

`pg_fuzz` is a fork of [SQLsmith](https://github.com/anse1/sqlsmith) extended into a deterministic-seeded random SQL functional testing tool for **PostgreSQL** and **IvorySQL** (including Oracle-compatible mode). It generates SQL from the native C++ SQLsmith AST, executes generated statements against a disposable test database, and provides bounded independent result verification for selected generated families. It does not use a fixed SQL regression corpus.

## What each component does

| Component | Responsibility |
| --- | --- |
| Native C++ (`sqlsmith`) | Extends SQLsmith with dialect generators and statement-family registration, generates random SQL from catalog metadata and typed ASTs, and optionally runs it against a test database. `--grammar-coverage` reports registered statement families and top-level `gram.y` production coverage. |
| Native C++ (`sqlsmith --offline-select`) | Generates bounded SQL with the SQLsmith AST and checks it against in-memory fixtures. This command does not ask a database to execute the SQL. |
| [Generated-case verifier](compat_regression/verify_generated_nulls.py) | Takes selected output from the native generator and checks the actual ordered rows in a disposable database against independent expectations. It is not a second generator. |
| Python `test_*.py` scripts | Test drivers, not alternative application entry points. Some check the native CLI and require its binary. |

## Native SQLsmith: offline SELECT

After [building SQLsmith](README.org), run `./sqlsmith --offline-select --all` or `./sqlsmith --offline-select --seed=0` from the build directory. This entry point uses SQLsmith's own catalog, scopes and typed expressions against two synthetic tables. It binds 18 variants across 8 SELECT shapes, without connecting to a database or entering the original statement generator. The baseline JSON is unchanged. Add `--profile=postgres` or `--profile=ivory-oracle` to select the expanded generator, with `--kind=select` (default) or `--kind=procedure`. Each profile emits 37 bounded SELECT variants across 9 families and 24 procedure-body fragments across 6 families. Counts describe in-memory checks, not engine parser acceptance or grammar coverage. [Implementation notes (Chinese)](OFFLINE-SELECT.zh-CN.md).

Add `--pipeline` (with an explicit dialect) to run native `pre_test → doing_test → post_test`: prepare a validated in-memory fixture, reuse the existing typed ASTs, and report deduplicated generated variants separately from fixture-level trials. SELECT `--all` reports 37 variants × 4 fixtures, not 148 syntax variants. Procedure mode reports 24 local-body trials. No external parser or database validation is performed. Add `--breadth` in the pipeline to include FULL OUTER JOIN, UNION/INTERSECT/EXCEPT with and without ALL, windows, and bounded procedure loop fragments. Per profile this is 49 SELECT variants (196 fixture trials) and 40 procedure-body trials.

## Random SQL testing against a database

Build the native binary and point `--target` at a disposable test database. Generated statements are executed inside a transaction and rolled back, except maintenance statements such as `VACUUM` that PostgreSQL forbids inside a transaction block; `VACUUM` runs in autocommit mode on the disposable instance. Use a dedicated test database and a connection user with only the privileges needed for the selected families. Do not point it at production data.

```sh
./build/sqlsmith \
  --target="host=/path/to/socket port=PORT user=USER dbname=postgres" \
  --max-queries=10000 --seed=17 --verbose --dump-all-queries
```

For IvorySQL Oracle mode, connect to the independent Oracle-mode port configured by `ivorysql.port` in the data directory's `ivorysql.conf` (for example, port 55435). The generator detects `ivorysql.compatible_mode = oracle` on the connection and selects `ivory_oracle_generator`; no session-level `SET ivorysql.compatible_mode` is issued.

## Project layout and license

- [`dialect.hh`](dialect.hh), [`dialect.cc`](dialect.cc), [`ivory_oracle.hh`](ivory_oracle.hh), [`ivory_oracle.cc`](ivory_oracle.cc): PostgreSQL and IvorySQL Oracle dialect generators.
- [`grammar_ext.cc`](grammar_ext.cc), [`oracle_grammar.cc`](oracle_grammar.cc): native statement-family implementations and Oracle-only families.
- [`compat_regression/`](compat_regression/): generated-case database verifier and its Python test driver.
- [`README.org`](README.org) retains the upstream SQLsmith build instructions, authors and cautions. The original C++ tool has a different scope and operational risks.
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

`./sqlsmith --grammar-coverage` currently reports 125 registered families and top-level
`stmt:` production coverage of PostgreSQL 16 `109/124`, IvorySQL 6.0 PG mode `109/125` and
Oracle mode `113/129`. This is a top-level production count, not sub-production or function
signature coverage. Some DCL/administration families (roles, procedural languages, access
methods, extensions, foreign data wrappers, event triggers and tablespace/database options)
expect a disposable test database and a connection user with CREATEROLE/superuser privileges;
each generated statement is executed in a transaction and rolled back, except `VACUUM`, which
runs in autocommit mode. The offline SELECT/procedure pipeline keeps its own bounded profile
model, and its in-memory checks are not counted as live database execution coverage.