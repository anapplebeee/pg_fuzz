# Version-locked Bison RHS inventory / 版本锁定的文法分支清单

This is an inventory of source alternatives in actual upstream SQL and procedural
Bison grammars. It is **not** a second SQL generator, a parser acceptance result,
a database execution result, or a kernel coverage measurement.

Source lock: [`data/grammar_rhs_lock.json`](../data/grammar_rhs_lock.json).
Each entry identifies an immutable upstream commit, exact relative file path,
raw-byte SHA256, first/start symbol, expected counts and a SHA256 of the
canonical alternative rows. Existing grammar family/keyword mapping and the
native generator's `syntax_selected` traces remain different metrics.

## 实际源码分母 / Actual source denominators

| Engine / source revision | SQL rules / RHS alternatives | PL rules / RHS alternatives | Total alternatives |
|---|---:|---:|---:|
| PostgreSQL REL_16_4 (`2caa85f4`) | 705 / 3,282 | 84 / 250 | 3,532 |
| IvorySQL 6.0 PG (`2269591e`) | 743 / 3,476 | 84 / 252 | 3,728 |
| IvorySQL 6.0 Oracle (`2269591e`) | 842 / 4,012 | 122 / 467 | 4,479 |
| openGauss 5.0.0 upstream (`08fdae52`) | 1,134 / 4,412 | 130 / 415 | 4,827 |

Counted from all eight locked upstream files. The raw source inventory
deliberately starts with all 16,566 alternatives `UNMAPPED`. The separate
native proof overlay below maps 51 reviewed alternatives; the remaining
16,515 are unmapped. Actual parser reductions and independent per-alternative
behavior are still **NOT_MEASURED**. Do not combine engines into a coverage
percentage. These snapshots
are reference versions, not a claim that a customer's running server has the
same grammar. In particular, upstream openGauss 5.0.0 is not a private/vendor
GaussDB 507 build, and the inventory is not a particular compile-time
compatibility-mode configuration.

每条源级产生式右端候选分支包含 `id`、`rule`、`ordinal`、源文件行号、
`rhs`（包括终结符/非终结符）、语义动作位置、Bison 指令、
`syntactically_reachable`（从源文件隐式首规则的符号图可达）及
`mapping_status`。ID绑定引擎/组件源、commit、源 SHA256、规则、序号和
规范化 RHS 哈希。同一锁定源可复算相同 ID；不能假设升级版本后 ID 自动等同。
不执行语义动作，不将动作代码中的 `|`、`:`、`;`、字符串或注释误算为
语法分支，也不将 Bison 展开时产生的合成 midrule 符号当作独立源级分支。
可达性不代表语义上可生成、可执行，或当前部署支持。

## Reproduce

Use the exact-source URLs derived from the lock, e.g.
`https://raw.githubusercontent.com/<repository>/<commit>/<path>` on the listed
upstream repositories. Obtain the eight source files in a private temporary
directory, named by their locked IDs (`pg-sql.y`, `pg-pl.y`, `ivory-pg-sql.y`,
`ivory-pg-pl.y`, `ivory-ora-sql.y`, `ivory-ora-pl.y`, `og-sql.y`,
`og-pl.y`). No grammar downloads occur inside the extractor or its default
unit tests; no source or output is written inside the database.

```sh
python3 tools/grammar_rhs_manifest.py \
  --lock data/grammar_rhs_lock.json \
  --source-dir /path/to/locked-sources \
  --out /path/to/new/rhs-manifest.json
```

Missing sources, input hash drift, unsupported tokens, count/inventory hash
drift, and existing output paths fail closed. The output includes the full
per-source metadata and every alternative, not a preselected family list.
With the eight official files supplied, the optional source-verification CTest
also checks each source digest, alternative digest and grammar token count:

```sh
cmake -S . -B build -DPGFUZZ_RHS_SOURCE_DIR=/path/to/locked-sources
cmake --build build
ctest --test-dir build --output-on-failure
```

The default CTest tests the extractor on synthetic grammar boundaries and
checks the committed lock, without requiring network access. The optional
official-source test is only registered with the source directory configured;
without it, actual-source verification has **not** run. Neither test invokes
Bison or a running database. This bounded source extractor rejects unsupported
grammar syntax instead of claiming to be a general Bison compiler. It counts
source alternatives, not the optimized/generated Bison automaton; semantic
actions can invoke hand-written subparsers that need separate instrumentation.

## Next: connect the official IDs to native decisions and independent evidence

- Keep the original C++ SQLsmith expression/statement generators. Map each
  reviewed C++ AST / grammar-tree decision combination to a concrete versioned
  RHS ID; one decision may be ambiguous, or one alternative may require
  multiple nested choices. Preserve unmapped and unsupported reasons, not
  implicit wildcard matches.
- Use retained native AST/branch traces, and where possible instrument the
  matching parser's reductions to prove which official alternative was
  recognized. Neither a generated keyword, repeated fixed SQL, nor a
  source-level feature mapping proves parser coverage.
- Count each official ID separately as mapped, generated, actually parsed,
  live attempted, live succeeded and independently behavior-checked; missing
  evidence remains NOT_MEASURED. Keep parser rejection and expected semantic
  error categories separate; don't treat an unrelated scalar pass as proof
  of every syntax in the statement.
- Feed coverage gaps into native weighted scheduling while preserving
  exploration and recording seed + scheduler state. Grow PL blocks, packages,
  types, DDL/DML/DCL, data distributions and multi-session timing models.
- Maintain a separate engine/version/build-scoped inner-module branch
  denominator from actual instrumented database execution. See the
  [four-mode roadmap](four-mode-coverage-roadmap.md).

## Native proof overlay

`data/grammar_rhs_mappings.json` contains the reviewed exact ID and normalized
RHS pairs for root `select_query` / `query_spec` WHERE and LIMIT forms, for
each of the four locked SQL sources. The native C++ AST emits
`native_rhs_forms` only from the exact root query_spec's **final** rendering;
constructor-only decisions, nested/unvisited nodes, replaced clauses,
unsupported dialect forms and other statement families are not guessed.
The evidence join also requires the corresponding native typed decision.
Ambiguous optional parent productions are intentionally not mapped.

| Source | Reviewed mapped source RHS IDs | Unmapped SQL IDs |
|---|---:|---:|
| pg-sql | 13 | 3,269 |
| ivory-pg-sql | 13 | 3,463 |
| ivory-ora-sql | 13 | 3,999 |
| og-sql | 12 | 4,400 |

All procedural RHS IDs remain unmapped. The CPU-only regression invokes the
production query_spec generator with small synthetic catalogs and the actual
reporter, reaching every reviewed native proof and exact locked target ID in
the optional official-source test. It does **not** execute SQL or establish
that a running server has that source revision.

```sh
python3 tools/grammar_rhs_report.py   --lock data/grammar_rhs_lock.json   --mapping data/grammar_rhs_mappings.json   --source-dir /path/to/locked-sources --source-id pg-sql   --summary /path/to/summary.json --queries /path/to/queries.jsonl   --out /path/to/new/rhs-evidence.json
```

The join revalidates the locked source and mapping digest, exact IDs and RHS
shape, trace consistency and summary counts. Old receipts without
`native_rhs_forms` are rejected as unmeasured. For each mapped ID, generated
reference evidence is separate from the number of live attempted, successful,
checked and matched **whole statements** containing that proof. A mismatched
server vendor/mode does not contribute live contexts. Unmapped IDs and
unmeasured live/local parser contexts retain null observations, not fake zero
measurements; actual parser reductions and independent per-alternative
behavior remain explicitly NOT_MEASURED even for mapped IDs. A local parser
accepting a whole statement is not proof of a specific Bison reduction.
