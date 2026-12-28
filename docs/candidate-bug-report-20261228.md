# IvorySQL Oracle 兼容模式候选问题报告（2026-12-28）

本报告只整理 2026-12-28 IvorySQL 6.0 Oracle 兼容模式随机测试中需要数据库侧/其他会话复核的候选问题，**不判断最终是否为 bug，不修改数据库内核**。生成器噪声与本轮回归项在最终代码中收敛后，通过 10 分钟真库运行复测；仍出现且可独立重放的数据库侧异常列为本轮候选。

## 测试证据

- 修复前基线（v3，2026-12-28，`--generator=ivorysql_oracle --max-seconds=600 --seed=20261228`）：74,611 条记录，`unexpected_error=14`，`timeout=1`，`result_mismatch=2`；证据目录 `/tmp/ivory_final_10m_v3/run-20261228-095359-21316/`（测试机临时目录）。
- 中间验证（v6，相同 seed/参数）：69,120 条，`ok=61,765`，`expected_error=7,349`，`timeout=2`，`unexpected_error=2`，`result_mismatch=2`，`result_checked=19,182`，`repeatability_checked=3,101`（1 mismatch），`pre_test=32`、`post_test cleanup_ok=true`、residual 0；证据目录 `/tmp/ivory_final_10m_v6/run-20261228-103325-73996/`。
- 收敛验证（v7，相同 seed/参数）：72,408 条，`ok=64,567`，`expected_error=7,839`，`timeout=1`，`unexpected_error=1`（为 `equalimage` 支持函数 42P22 输入域噪声，随后已过滤），`result_mismatch=0`，`result_checked=19,952`，`repeatability_checked=3,214`（0 mismatch），`target_rotation` 注册 2,709 / 使用 1,564，`pre_test=32`、`post_test clean`；证据目录 `/tmp/ivory_final_10m_v7/run-20261228-104446-84236/`。
- 最终代码验证（v8，2026-12-28，相同 seed/参数；commit `187315a`）：71,275 条，`ok=63,758`，`expected_error=7,508`，`environmental_error=0`，`timeout=5`，`unexpected_error=3`，`result_mismatch=1`（报告 `counts.unexpected_errors=4` 包含该条 result_mismatch），`result_checked=19,663`，`repeatability_checked=3,146`（0 mismatch），`target_rotation` 注册 2,709 / 使用 1,537 / picks 4,371，`family_scheduler` 166 families seen/picked，`pre_test=32`、`post_test cleanup_ok=true`、residual 0；新增定向家族 `select_array_constructor=684`、`create_dependency_lifecycle=972`、`select_typed_literal=32`、`oracle_lob_raw_type_lifecycle=16`；证据目录 `/tmp/ivory_final_10m_v8/run-20261228-105739-96320/`（测试机临时目录，运行时子目录内含 `summary.json`、`queries.jsonl`、`pre_test_fixture.sql`、`post_test_cleanup.json`）。
- 运行参数：`--seed=20261228 --skip-file=docs/skip-known-issues.list --metadata-refresh-every=1000 --fixture-reset-every=2000 --concurrent-sessions=2 --concurrent-every=25 --builtin-inventory=/tmp/iv_inventory_new.json`。`--skip-file` 显式排除 `docs/skip-known-issues.list` 中已记录的已知 coredump/真实缺陷规则（4 条 coredump + `oracle_predefined_exceptions` + `oracle_plsql_reverse_loop`）；默认运行仍只加载 `docs/skip-known-coredump.list`。

## 候选 1（中置信度，需 Oracle 复核）：相关子查询内的 `ORDER BY + ROWNUM <= N` 结果/计划不一致

- 证据：v3 `queries.jsonl` index `74470`（`oracle_structured_query`，`result_mismatch`）；v6 index `39962`（同家族 `result_mismatch`，`self-check expected one row with value 1, got rows=1 first_row=[0]`）；v8 index `23543`（同家族 `result_mismatch`，`concurrent self-check result mismatch`，SQL 含同形态的内联 `ORDER BY ... rownum <= 2` + 相关 `EXISTS`）。v7 因并发/调度时序变化未命中该随机形态。
- 形态：同一个 `WITH q AS (...), p AS (...)` 中，外层 `p` 与内层相关 `EXISTS`/`NOT EXISTS` 各自包含结构相同的 `(SELECT ... FROM (SELECT ... FROM q) t ORDER BY y ...) ro WHERE rownum <= N`；内层额外带相关谓词 `sb.g = outer.g AND sb.y ...` 并由自校验计算期望聚合值，实际返回校验标志 0。
- 已独立验证的最小复现（IvorySQL Oracle 模式返回 `standard_count = 0`）：

```sql
with q(x,y,g) as (values (3,1,1),(2,5,1),(1,10,1)),
p as (select * from (select x,y,g from q order by y desc) r where rownum <= 2)
select count(*) from p a
where not exists (
  select 1 from (select x,y,g from q order by y desc) r
  where rownum <= 2 and r.g = a.g and r.y < a.y
);
```

- `EXPLAIN (costs off)` 显示外层 `p` 为 `Limit -> Sort`（先排序再取前 2 行），而内层相关 `SubPlan` 为 `Limit -> Sort -> Filter ((y < a.y) AND (g = a.g))`，相关谓词被下推到排序/Limit 之前，因此内层可见前 2 行之外的 `y=1` 行，结果与“同一内联排序子查询取前 2 行”的模型不一致。
- 说明：Oracle 对 `ROWNUM`、内联视图 `ORDER BY` 和外层相关谓词组合的精确语义需要真实 Oracle 复核；本条同时提示生成器 `oracle_structured_query` 的 ROWNUM 自校验模型可能需随 Oracle 行为校准，暂不修改生成器。

## 候选 2（中~高置信度，已独立重放）：package 函数出现在表/视图查询 `WHERE` 时触发内部错误 `XX000 cache lookup failed for function N`

- 证据：v5/v6 `queries.jsonl` index `40445`（`select_recursive_cte`，SQLSTATE `XX000`）：`ERROR: cache lookup failed for function 6`；v7/v8 同 seed 因调度时序变化未再次命中该形态。完整 SQL 含 `sys.scheduler_program_args`（`TABLESAMPLE bernoulli`）、CTE、`sys.ora_dbms_output_get_line()` 等，但独立重放确认触发点与 package 函数出现在 `WHERE` 中有关。
- 已独立验证的最小复现（不依赖 fuzz schema，执行后已清理测试 schema）：

```sql
create schema pgfuzz_cand_20261228;
create or replace package pgfuzz_cand_20261228.p as
  function f return integer;
end;
create or replace package body pgfuzz_cand_20261228.p as
  function f return integer is begin return 7; end;
end;

-- 正常：package 函数出现在 SELECT 列表或 WHERE 的 dual 查询
select pgfuzz_cand_20261228.p.f() < 8 from dual;
-- 失败：同一函数出现在 FROM 含表的 WHERE 中
select 1 from sys.scheduler_program_args
where pgfuzz_cand_20261228.p.f() < 8;
-- ERROR:  cache lookup failed for function 0
```

- 观察：在 v5 证据的 fuzz schema 中对应最小形式为 `select 1 from sys.scheduler_program_args where sqlsmith_..._pkg.f_state_get() < 8;`（报 `cache lookup failed for function 6`，`f_state_get` 返回 package 状态变量 `gv=7`）；把同一查询改为 `from dual` 则正常返回 1。该错误为内部 `XX000`，不是普通输入域数据异常，建议数据库侧优先复核 package 函数解析/优化器路径。

## 候选 3（低置信度，需 Oracle / PG 复核）：混合 interval typmod 的类型解析报 42846/42883

- 证据 A：v3 `queries.jsonl` index `9014`，`select_grouped` 家族，SQLSTATE `42846`：`ERROR: LEAST could not convert type interval to interval day to second`。SQL 片段：`pg_catalog.least(((select max("LAST_IDX_SCAN") from pg_catalog.pg_stat_all_indexes) - subq_0."C5"), (select max("RUN_DURATION") from sys.scheduler_job_run_details))`，后续嵌套 `cast(... as pg_catalog.interval)`、`coalesce`、`interval_um` 等。
- 证据 B：v8 `queries.jsonl` index `54815`，`select_cte` 家族，SQLSTATE `42883`：`ERROR: operator does not exist: interval = interval day to second`；SQL 对 `sys.scheduler_job_run_details."RUN_DURATION"` 与另一个 `interval` 表达式做 `<>` 比较，`DETAIL: No operator of that name accepts the given argument types. HINT: You might need to add explicit type casts.`。
- 观察：随机表达式混合了系统目录中不同 typmod 的 interval 值（`interval` 与 `interval day to second`）；未在生成器侧修改。若 Oracle 语义下公共类型解析应成功则为兼容性问题，否则可归为生成器混合不兼容 interval typmod 的输入域问题。

## 超时记录（非 unexpected）

- v6 index `4086`（`execute_prepared`）、index `46190`（`fetch_cursor`），v7 index `1829`（`insert_select`），v8 index `23406`/`62209`（`insert_select`）、index `51373`（`create_matview`）、index `61689`（`update_returning`）、index `65652`（`select_grouped`，CONTEXT 含 `information_schema.pg_edge_table_components`），均为 SQLSTATE `57014` 语句超时，受 `statement_timeout` 保护；未导致连接断开或环境损坏。

## 本轮已收敛的生成器/驱动噪声（不作为候选）

以下记录已通过生成器输入域与驱动侧修复消除，或经真实 PostgreSQL 对照确认不是 IvorySQL 缺陷：

- `NOTIFY`/`LISTEN` 在 Oracle 模式不再生成空字符串参数（`allow_empty=!oracle`）。
- `DBMS_OUTPUT` 自校验在 `enable` 前调用 `dbms_output.disable()`，避免读到会话旧缓冲。
- `oracle_structured_query` 的 `ABS(NUMBER)` 自校验改用 `greatest(<expr>, -<expr>)`，保持 `NUMBER` 类型与精度；`MOD(ABS(NUMBER), int)` 分支显式 `cast(... as number)`。
- 随机 routine 池排除 `sys.decompose`、`oravarcharbyte/oravarcharchar/oracharchar/oracharbyte` 等内部长度函数，`pg_describe_object`/`pg_identify_object*`、`xpath*`/`xmlexists`、`bpchar`、`pg_xact_commit_timestamp*`、`pg_collation_actual_version`（v6 index `55890` 报 `42704 collation with OID 12005 does not exist`，任意 OID 输入域噪声），以及 `equalimage` 支持函数（v7 index `55843` `pg_catalog.btvarstrequalimage(oid)` 与 v5 `sys.btoravarstrequalimage(oid)` 在 Oracle 模式报 42P22 collation 错误；已在原生 PostgreSQL 16.4 上确认输入同样的任意 OID 也报 42P22，属于 `PG_GET_COLLATION()` 支持函数上下文要求，不是 IvorySQL 兼容性缺陷）。
- 通用 repeatability 过滤补充 `sys.uuid_generate_v1mc()` 与 `pg_catalog.uuidv7()`（v5 index `66200`、v6 index `56520` 的 `delete_returning` digest 变化均由每次重新生成的 UUID 导致，不是数据库结果不稳定）。
- PG `--builtin-sweep` 参数生成修复：统计状态数组按函数固定长度填充（3/6 元素 float8[]、2 元素 int8[]/interval[]），范围构造器使用合法 bound flags 与有序上下界，`currtid2`/`pg_nextoid`/`pg_sequence_last_value`/`pg_read_file*`/`int4_avg_combine`/`interval(interval,int4)` 归为需要上下文参数的目标并从定向目标中排除；PostgreSQL 16 本地构建缺少 libxml 产生的 `0A000 unsupported XML feature` 作为 environmental_error 保留统计。
- v8 index `45314`（`copy`，42725 `operator is not unique: pg_dependencies = pg_dependencies`）：在原生 PostgreSQL 16.4 上用 `cast(null as pg_catalog.pg_dependencies) = cast(null as pg_catalog.pg_dependencies)` 对照，同样报 `operator is not unique: pg_dependencies = pg_dependencies`，属于该目录类型本身的候选操作符歧义，不是 IvorySQL 回归。
- v8 index `65325`（`update`，42809 `"pg_tablespace" is not a property graph`）：随机表达式向 `pg_get_propgraphdef(oid)` 传入临时 schema/表空间等任意 OID，函数要求 property graph 关系 OID，属于生成器任意 OID 输入域噪声；本轮未在 v8 后修改生成器，留待后续输入域过滤。
- 旧报告中的已知 coredump / 预定义异常名 / PL/iSQL `REVERSE` 循环等规则通过 `docs/skip-known-issues.list` 在干净基线运行中显式过滤；默认运行仍保留观察这些真实缺陷的能力。

## 建议后续处理

1. 优先复核候选 2（内部 `XX000`，影响 package 函数在普通表查询 WHERE 中的可用性）。
2. 候选 1 用真实 Oracle 实例对照 `ROWNUM + 内联 ORDER BY + 相关 EXISTS/NOT EXISTS` 的语义，再决定是数据库规划器问题还是生成器自校验模型问题。
3. 候选 3 仅在数据库侧确认 Oracle 类型解析行为后决定是否修改生成器 interval 类型组合。
4. 本报告不修改数据库，也不包含数据库修复补丁。