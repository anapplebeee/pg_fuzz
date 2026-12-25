# pg_fuzz

[English](README.md) · [原始 SQLsmith 文档](README.org)

`pg_fuzz` 是基于 [SQLsmith](https://github.com/anse1/sqlsmith) 的 C++ fork，面向 **PostgreSQL 16** 与 **IvorySQL 6.0**（PG 兼容模式和 Oracle 兼容模式）的确定性随机 SQL 功能测试工具。它使用 SQLsmith 原有类型化 AST 与数据库目录元数据生成 SQL，在真实一次性测试库上执行，并输出可分类、去重、复现的证据与报告。项目已移除离线/内存模拟执行架构和固定 SQL 回归语料。

## 架构

| 组件 | 职责 |
| --- | --- |
| `sqlsmith` 原生 C++ 主程序 | 方言感知的随机 SQL 生成、真库生命周期（`pre_test → doing_test → post_test`）、结果核验、证据/报告输出和 SQL 最小化。 |
| `grammar_ext.*`、`oracle_grammar.cc` | 统一语句家族注册、feature/risk/safe-only 元数据、IvorySQL 专有与 Oracle 专有语句家族。 |
| `dialect.*`、`ivory_oracle.*` | `pg_generator` 基类策略；`ivory_pg_generator` 补充 IvorySQL PG 模式差异；`ivory_oracle_generator` 位于独立文件并继承自 `pg_generator`，仅覆盖 Oracle 兼容差异。 |
| `live_pretest.*`、`package_meta.*`、`postgres.*` | 基于 `--seed` 的隔离 schema 预创建场景、`pg_package.pkgsrc` 成员解析、将新表/例程/package 重新加载进生成器目录并重建索引。 |
| `live_verify.*` | 独立 libpq 连接，按 seed 在 C++ 计算期望值并核验生成语义。 |
| `run_report.*`、`sql_minimizer.*` | JSON 报告/证据、错误分类与指纹去重、连接串脱敏、delta-debugging SQL 最小化。 |
| `query_depth.*`、`keyword_manifest.*` | N 层子查询深度控制；三方言内嵌关键字清单。 |
| `test_*.py`、`test_*.cc` | CLI/契约、语法覆盖、深度、报告/最小化与预创建场景测试。 |

## 命令行概要

```text
./build/sqlsmith --target="host=... port=5432 user=... dbname=pg_fuzz_test" [options]
```

主要选项：

- `--max-queries=N`、`--max-seconds=N`：限制执行/生成数量或墙钟时间（`--max-queries=0` 只运行 `pre_test`/`--verify` 与清理）。`--dry-run` 只打印 SQL 并记录 `skipped` 证据，不真正执行。
- `--seed=N`：确定性随机种子，同时决定 `pre_test` 场景对象。
- `--pre-test[=0|1]`：主循环前执行预创建场景，隔离 schema 名为 `sqlsmith_pt_<hex32(seed)>_<pid>`，循环结束后 `DROP SCHEMA ... CASCADE` 清理。
- `--evidence-dir=DIR` / `--report=PATH`：生成唯一 `run-YYYYMMDD-HHMMSS-PID/` 证据目录（`manifest.json`、`queries.jsonl`、`errors.jsonl`、`summary.json`）和/或单文件 JSON 报告（`sqlsmith-run-report-v1`）。
- `--verify`：运行独立真库结果核验（算术、三值逻辑、NULL 传播、N 层标量/派生表子查询、DML/事务回滚、预期 SQLSTATE、`pre_test` 创建的 PG 例程与 Oracle package 调用等），失败退出 1。
- `--fail-on-unexpected`：存在 unexpected 错误或核验失败时非零退出。
- `--safe-only`：按家族元数据排除管理/DCL/批量/维护等高风险家族。
- `--require-test-db` + `--allow-database=NAME[,NAME]`：目标库名不像一次性测试库（不含 `fuzz`/`sqlsmith`/`test` 且不以 `pg_fuzz` 开头）且未显式允许时拒绝运行。
- `--statement-timeout-ms=N`：语句超时（默认 10000ms），超时归类为 `timeout`。
- `--subquery-depth=N`：最大子查询/子链接/派生表/CTE 嵌套深度（默认 3，硬上限 64）。
- `--grammar-coverage`：以 JSON 输出注册家族、feature/risk/autocommit/safe-only 元数据、feature matrix、顶层 `gram.y` 产生式覆盖与关键字清单。
- `--minimize=FILE`：针对 `--target` 对失败 SQL 文件做 delta-debug（按相同错误指纹/SQLSTATE 判定，最多 300 次评估）。

### 生命周期与场景

1. **pre_test**：按 `--seed` 生成确定性夹具计划并在隔离 schema 中执行。PostgreSQL/IvorySQL PG 创建带主键/CHECK/唯一约束的表、视图、序列、索引、函数、过程、触发器函数和触发器；Oracle 模式使用 `number`/`varchar2`、表约束、视图、序列、索引、独立函数/过程、package 规范+包体（`f_int`、`f_txt`、`f_num` 的子集，以及 `p_noarg`、`p_int(i integer)`、`p_txt(i varchar2)`）以及对象类型/类型体。每个夹具独立执行，失败记录在 `pre_test.failures`。
2. **目录刷新**：新表、例程、package 成员和索引加载回 `schema` 并重建全部索引。
3. **doing_test**：生成语句由单个 libpq DUT 执行；事务型语句执行后回滚，需要 autocommit 的家族（`VACUUM`、集群级 DDL、`CREATE/DROP DATABASE` 对等）按家族元数据执行；失败后 best-effort `ROLLBACK`；`COPY ... TO STDOUT` 消费 COPY 流；每条语句记录状态、SQLSTATE、消息、行数和耗时。
4. **post_test**：`DROP SCHEMA ... CASCADE` 清理隔离 schema，结果写入 `post_test`。

### 错误分类、去重与证据

语句归类为 `ok`、`expected_error`（22 数据异常、23 完整性约束、54 程序限制）、`timeout`（57014）、`environmental_error`（42501 权限、08 连接、53/58 资源）或 `unexpected_error`。unexpected 错误按归一化指纹（SQLSTATE + 去除字面量/数字后的消息）去重。证据文件：

- `manifest.json`：脱敏后的目标连接串、选项、方言、版本与种子；
- `queries.jsonl`：流式逐条记录 SQL、family、是否执行、状态、行数、耗时、SQLSTATE 与消息；
- `errors.jsonl`：唯一错误指纹、计数及首条 SQL/上下文；
- `summary.json`：计数、family 矩阵、核验用例、`pre_test`/`post_test` 状态与退出码。

报告与证据写入前会脱敏 libpq 连接串中的 `password=...`（包括带引号值）。

### Oracle 模式与方言行为

IvorySQL Oracle 模式需连接由数据目录 `ivorysql.conf` 中 `ivorysql.port` 配置的独立端口（例如 55435）。生成器自动识别 `ivorysql.compatible_mode`，不发送 `SET ivorysql.compatible_mode`。

`oracle_grammar.cc` 注册 29 个 Oracle 专有家族：package 规范/包体（含重载、包变量、初始化块、包内 RECORD、成员过程）、`ALTER PACKAGE`、对象类型体（含成员函数/过程）、package 函数/过程调用（`schema.package.member`，覆盖带参数过程）、匿名块（声明、IF/ELSIF、`CASE`、正向/反向循环、嵌套块、异常）、游标 FOR 循环/参数化游标/显式 OPEN-FETCH-CLOSE、带 `NO_DATA_FOUND` 处理的 `SELECT INTO`、独立 `CREATE OR REPLACE FUNCTION/PROCEDURE`、`%TYPE`/`%ROWTYPE`、局部 `TYPE ... IS RECORD`、`RAISE`/用户异常/`PRAGMA EXCEPTION_INIT`、`(+)` 外连接，以及 12 个内置 package 的安全 API 矩阵（`DBMS_LOCK`、`DBMS_OUTPUT`、`DBMS_RANDOM`、`DBMS_SCHEDULER`、`DBMS_SESSION`、`DBMS_TRANSACTION`、`DBMS_UTILITY`、`UTL_ENCODE`、`UTL_FILE`、`UTL_MATCH`、`UTL_RAW`、`UTL_URL`，覆盖函数、过程及 OUT 参数调用）和函数矩阵（`TO_CHAR`/`TO_NUMBER`/`TO_DATE`/`TO_TIMESTAMP(_TZ)`、`TRUNC`、`NEXT_DAY`、`NEW_TIME`、`FROM_TZ`、`TIMEZONE`、`EXTRACT`、年月日间隔函数、`REGEXP_*`、`NVL`/`NVL2`/`DECODE`/`VSIZE`、`INSTRB`/`SUBSTRB`、`MONTHS_BETWEEN`/`TZ_OFFSET`、`TO_BINARY_DOUBLE`/`TO_BINARY_FLOAT`、`HEXTORAW`、XML 函数及 `sys.*` 限定调用）。`package_meta` 解析 `pg_catalog.pg_package.pkgsrc` 的函数/过程声明并规范化 Oracle 类型名，使新 package 可被生成调用。已实测不支持或会破坏测试连接的语法/接口（`CONNECT BY`、`MINUS`、`CREATE SYNONYM`、`INSERT ALL`、`BULK COLLECT`、`FORALL`、`VARRAY`/`NESTED TABLE`、`EXECUTE IMMEDIATE`、`GOTO`、依赖 dblink 的 `PRAGMA AUTONOMOUS_TRANSACTION`，以及当前探测会触发后端 FATAL 断连的 `DBMS_TRANSACTION.SAVEPOINT`/`ROLLBACK_SAVEPOINT`）不注册到 safe-only 家族。

`--grammar-coverage` 报告注册家族与元数据，以及顶层 `stmt:` 产生式覆盖：PostgreSQL 16 `124/124`、IvorySQL 6.0 PG `125/125`、Oracle `129/129`（仅顶层计数，不代表子产生式或执行全覆盖）。`CREATE ASSERTION`、`CREATE TABLESPACE`、`IMPORT FOREIGN SCHEMA`、`SECURITY LABEL` 因目标服务器未实现或缺少 provider/夹具，登记为 `syntax_only`。关键字为内嵌清单（PG 471、IvorySQL PG 511、Oracle 582 个），并给出方言差异；关键字语法覆盖声明为 `NOT_MEASURED`。

嵌套子查询由 `query_depth` 控制：标量子查询、EXISTS/IN/ANY/SOME/ALL 子链接、FROM 派生表、LATERAL 与 CTE 递归到配置深度后回退到非子查询分支。

## CI 矩阵、测试与基线对比

```sh
cmake -S . -B build -DBUILD_TESTING=ON ... && cmake --build build -j4
(cd build && ctest --output-on-failure)     # 纯单测 + CLI/契约测试

PG_TARGET="host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
IVORY_PG_TARGET="host=/tmp/sock_ivpg port=55433 user=rjdb dbname=pg_fuzz_test" \
IVORY_ORACLE_TARGET="host=/tmp/sock_ivora port=55435 user=rjdb dbname=pg_fuzz_test" \
SQLSMITH_SAFE_ONLY=1 SQLSMITH_QUERIES=300 ./ci/run_live_matrix.sh

python3 ci/compare_baseline.py live-evidence/ivory-oracle-report.json baseline.json
```

`test_live_cli.py` 始终运行静态契约检查；在环境中设置 `SQLSMITH_TARGET` 后增加真库 dry-run 证据、证据目录唯一性、safe-only 过滤和 `--require-test-db` 门禁测试。`test_report_logic.cc` 覆盖错误分类、指纹去重、连接串脱敏、JSON/证据写入及最小化词法与 delta-debugging；`test_live_pretest.cc` 覆盖 package 源解析、类型规范化、确定性夹具计划、schema 覆盖与 CLI 识别；`test_keyword_manifest.py`、`test_query_depth.py`、`test_native_grammar.py` 覆盖关键字清单、子查询深度校验和语法覆盖元数据。

## 目录结构与许可

- [`dialect.hh`](dialect.hh)、[`dialect.cc`](dialect.cc)、[`ivory_oracle.hh`](ivory_oracle.hh)、[`ivory_oracle.cc`](ivory_oracle.cc)：方言生成器继承层次。
- [`grammar_ext.cc`](grammar_ext.cc)、[`oracle_grammar.cc`](oracle_grammar.cc)：语句家族实现与 Oracle 专有家族。
- [`live_pretest.*`](live_pretest.cc)、[`live_verify.*`](live_verify.cc)、[`run_report.*`](run_report.cc)、[`sql_minimizer.*`](sql_minimizer.cc)、[`package_meta.*`](package_meta.cc)、[`query_depth.*`](query_depth.cc)、[`keyword_manifest.*`](keyword_manifest.cc)。
- [`ci/run_live_matrix.sh`](ci/run_live_matrix.sh)、[`ci/compare_baseline.py`](ci/compare_baseline.py)：三模式真库矩阵与基线回归对比。
- [`README.org`](README.org) 保留上游 SQLsmith 构建说明、作者与注意事项。SQLsmith 原作者为 Andreas Seltenreich；本仓库保留 [GPLv3 许可](COPYING)。