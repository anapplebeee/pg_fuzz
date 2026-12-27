# pg_fuzz 候选缺陷报告（2026-12-27）

本报告只记录本轮随机测试中发现、尚待数据库侧确认是否为 bug 的候选问题；本轮没有修改数据库内核。报告按置信度与影响程度排序，C1~C10 为候选问题/兼容性缺口，C11 为低优先级兼容性观察。

## 测试范围与证据

- 目标：IvorySQL 6.0 Oracle 兼容模式（PostgreSQL 19.0 协议版本，端口 55435）。
- 生成器：`--generator=ivorysql_oracle --seed=20261228`，默认 `pre_test → test_doing → post_test` 生命周期。
- 运行参数：`--max-queries=1000000 --max-seconds=600 --metadata-refresh-every=1000 --fixture-reset-every=2000 --concurrent-sessions=2 --concurrent-every=25 --skip-file=docs/skip-known-coredump.list`；默认启用 `--result-check=repeatability` 与 target 轮转调度。
- 最终 10 分钟运行证据：`/tmp/ivory_final_10m_v2/run-20261227-214045-116476`（`summary.json`、`queries.jsonl`、`errors.jsonl`、`repro/error-<index>.sql`、`pre_test_*`、`post_test_cleanup.json`）。
- 本次运行摘要：生成/执行 80,244 条，`ok` 70,661，`expected_error` 8,884，`unexpected_error` 696，`timeout` 3，`environmental_error` 0，`result_checked` 21,950 且 `result_mismatch` 0；repeatability 重放 3,637 条、0 条不一致；去重 SQL 78,097，唯一错误指纹 3,404，平均耗时 1.8ms；`pre_test` 创建 32 个夹具，`post_test` 清理成功（`schema_exists=false`、`residual_objects=0`）。
- 对照运行：同一构建在 PostgreSQL 16 上以 `--generator=pg --max-queries=3000 --seed=5555 --skip-file=docs/skip-known-coredump.list --concurrent-sessions=2 --concurrent-every=50` 执行 3,000 条：2,724 条 `ok`、275 条 `expected_error`、1 条 `environmental_error`、0 条 `unexpected_error`、0 条 timeout；repeatability 重放 202 条、0 条不一致；`pre_test` 创建 36 个夹具，`post_test` 清理干净。
- 最小 SQL 复核均在同一个 IvorySQL 6.0 Oracle 兼容实例上通过 psql 直接执行。

## 候选问题（按影响与置信度排序）

### C1. `sys.oratimestamptz_pl_number` 等日期/时间戳算术函数返回内部 NULL（XX000）

最小复现：

```sql
select sys.oratimestamptz_pl_number(
  cast(to_timestamp_tz('2029-07-24 18:48:11 +00:00',
       'YYYY-MM-DD HH24:MI:SS TZH:TZM') as oratimestamptz),
  cast(2147483647 as number))
from dual;
-- ERROR:  function 0x91e3b0 returned NULL
```

最终 10 分钟运行共 6 条 `XX000 function 0x91e3b0 returned NULL`（5 条 `oracle_builtin_function`、1 条 `insert_values`，后者 index `47364`）。涉及函数：

- `sys.oratimestamptz_pl_number`（index `14579`）
- `sys.oratimestampltz_mi_number`（index `23488`）
- `sys.number_pl_oratimestampltz`（index `45895`）
- `sys.number_pl_oradate`（index `46736`）
- `sys.oratimestamptz_mi_number`（index `59241`）
- `sys.oradate_mi_number`（index `47364`）

历史运行还出现过 `sys.oratimestamp_mi_number`、`sys.number_pl_oratimestamp`、`sys.number_pl_oratimestamptz`。建议重点检查极端 `NUMBER`/日期时间边界输入下的返回值与错误处理路径。

### C2. `ABS(NUMBER)` 返回 `float8`，造成精度丢失且导致 `MOD(ABS(NUMBER), int)` 报函数不存在（42883）

最小复现：

```sql
select pg_typeof(cast(1.5 as number))::text,
       pg_typeof(abs(cast(1.5 as number)))::text,
       pg_typeof(abs(cast(1.5 as numeric)))::text
from dual;
-- number | pg_catalog.float8 | pg_catalog.numeric

select abs(cast(123456789012345678901234567890 as number)) from dual;
-- 1.2345678901234568e+29  （高精度 NUMBER 被转成 float8，精度丢失）

select mod(abs(cast(-5 as number)), 2) from dual;
-- ERROR:  function mod(pg_catalog.float8, integer) does not exist
```

`NUMBER` 类型本身在 `pg_typeof` 中仍为 `number`，`abs(numeric)` 返回 `numeric`；但 `abs(number)` 被解析到 `float8` 重载。最终 10 分钟运行的 `oracle_structured_query` 中有 4 条因此报 `42883`：

- index `20504`、`39675`、`68450`、`70360`
- 典型形式：`select ... sum(mod(abs(x), ...)) ... from p_...`
- 错误分别为 `function mod(pg_catalog.float8, integer) does not exist` 与 `function mod(binary_double, integer) does not exist`

同一实例上还观察到 `floor(number)`、`round(number)`、`sign(number)` 也返回 `float8`，建议数据库侧一并核对 Oracle `NUMBER` 数值函数的重载解析/返回类型。这是真实兼容性问题，不是生成器应过滤的自校验噪声。

### C3. `bpchar(..., 大长度, ...)` 与 `sys.oracharbyte(..., 大长度, ...)` 触发超大内存分配（XX000）

最小复现（已验证）：

```sql
select pg_catalog.bpchar(
  cast(cast('x' as pg_catalog.bpchar) as pg_catalog.bpchar),
  cast(cast(2050386085 as pg_catalog.int4) as pg_catalog.int4),
  cast(cast(true as pg_catalog.bool) as pg_catalog.bool));
-- ERROR:  invalid memory alloc request size 2050386085
```

最终 10 分钟运行共 2 条同类 `XX000`：

- index `30055`（`update_returning`）：`invalid memory alloc request size 2037186743`，SQL 中含 `pg_catalog.bpchar(..., 大长度, ...)`。
- index `75857`（`update`）：`invalid memory alloc request size 2147483646`，SQL 中含 `sys.oracharbyte(..., 大长度, ...)`。

历史运行中还有 `sys.oracharbyte(<oracharbyte>, cast(2147483646 as pg_catalog.int4), <bool>)` 触发同一错误类。问题来自随机表达式/更新查询，后端在求值前尝试分配接近 2GB 内存，存在资源耗尽风险；预期应将非法长度/typmod 作为数据异常拒绝，而不是直接进入超大分配路径。

### C4. `ALTER PACKAGE ... COMPILE [BODY|SPECIFICATION]` 报语法错误（42601）

复现形态：

```sql
create or replace package p as function f return number; end;
create or replace package body p as function f return number is
begin return 1; end; end;
alter package p compile;
-- ERROR:  syntax error at or near "compile"
```

最终 10 分钟运行 `oracle_alter_package` 共 239 条，全部为 `42601 syntax error at or near "compile"`（示例 index `154`、`387`、`623`、`1277`、`1729`、`1892`），`compile`、`compile body`、`compile specification` 三种形式均出现。如 IvorySQL 暂不支持该语法，应归入支持矩阵/已知不支持清单；否则属于兼容性缺陷。

### C5. 预定义异常名 `zero_divide` / `value_error` 未被识别（42704）

复现形态：

```sql
declare
  flag integer := 0;
  exc exception;
begin
  begin
    flag := 1 / 0;
  exception when zero_divide then
    flag := 1;
  end;
  if flag <> 1 then raise exc; end if;
end;
-- ERROR:  unrecognized exception condition "zero_divide" (42704)
```

最终 10 分钟运行 `oracle_predefined_exceptions` 共 233 条，其中 `zero_divide` 121 条、`value_error` 112 条（示例 index `433`、`993`、`1200`、`1500`、`2527`、`3013`）。相同 SQL 在 Oracle 语义中应进入对应预定义异常分支。

### C6. PL/SQL `FOR i IN REVERSE ...` 的循环次数与 Oracle 语义不一致（P0001）

生成的自校验 SQL：

```sql
declare cnt integer := 0; e exception;
begin
  for i in reverse 1..7 loop cnt := cnt + 1; end loop;
  if cnt <> 7 then raise e; end if;
end;
-- ERROR:  User-Defined Exception (P0001)
```

最终 10 分钟运行 `oracle_plsql_control` 共 98 条，全部 SQL 都包含 `reverse` 循环（98/98，示例 index `345`、`3556`、`3760`、`4248`、`5175`、`7163`）。`REVERSE 1..7` 在 Oracle 中应执行 7 次（7、6、…、1），但自校验抛出用户异常，需要数据库侧确认实际循环次数与边界行为。

### C7. Oracle 模式下空字符串字面量在工具语句参数中报语法错误（42601）

最小复现：

```sql
copy (select 1) to stdout with (format csv, null '');
-- ERROR:  syntax error at or near "''"

notify test_chan, '';
-- ERROR:  syntax error at or near "''"
```

最终 10 分钟运行中 `copy` 45 条、`notify` 4 条、`listen` 1 条（共 50 条 `42601`，示例 index `2772`、`3764`、`4766`、`4863`、`4976`、`5364`）。IvorySQL Oracle 模式通常把空字符串视作 NULL，但这里在 `COPY` 选项和 `NOTIFY` payload 位置直接产生解析错误；建议确认这是有意限制还是解析器兼容缺陷。

### C8. `DBMS_OUTPUT.GET_LINE` 自校验返回不符合预期（P0001）

最终运行生成的 PL/SQL（index `2466`）：

```sql
declare exc exception; line text; st integer;
begin
  dbms_output.enable(57075);
  dbms_output.put_line('XZ4EwJgzRL');
  dbms_output.get_line(line, st);
  if line is null or line <> 'XZ4EwJgzRL' or st <> 0 then raise exc; end if;
  dbms_output.disable();
end;
-- ERROR:  User-Defined Exception (P0001)
```

最终 10 分钟运行 `oracle_builtin_pkg_proc` 中有 1 条 `P0001`；历史 120 秒运行还出现过使用 `put` + `new_line` 后调用 `get_line` 的同类失败。建议检查 `GET_LINE` 的缓冲区刷新、返回状态码与行内容语义；先排除调用顺序/缓冲配置差异，再判定是否为数据库 bug。

### C9. `DBMS_TRANSACTION.COMMIT/ROLLBACK` 在多语句 CALL 上下文中报 2D000

生成 SQL（index `509`、`3518` 等）：

```sql
call dbms_transaction.rollback();
/*sqlsmith-statement-boundary*/ select 1 from dual
-- ERROR:  invalid transaction termination (2D000)
```

最终 10 分钟运行共 16 条（`commit`/`rollback` 均出现）。单独执行 `call dbms_transaction.commit();` 可以成功，因此更像是 SQLsmith 将 `CALL` 与后续 `SELECT` 组合到同一次多语句执行时，触发了隐式事务块中的事务控制限制；建议先确认执行驱动方式与生成器拼接方式，再决定是否归为数据库兼容问题。

### C10. `DBMS_SCHEDULER.RUN_JOB(..., false)` 报不支持 0A000

生成 SQL（index `3375` 等）：

```sql
dbms_scheduler.run_job('SQLSMITH_JOB_...', false);
-- ERROR:  use_current_session => false is not supported (0A000)
```

最终 10 分钟运行共 8 条（示例 index `3375`、`5857`、`8792`、`12563`、`17287`、`18490`），均出现在 `DBMS_SCHEDULER` 作业创建/运行/清理的自校验 PL/SQL 中。如果这是已知未实现参数，应登记为已知不支持；否则属于兼容性缺口。

### C11. Oracle 模式整数字面量类型推断观察：`ABS(-2147483648)` 溢出 int4（22003，低优先级）

最小复现：

```sql
select abs(-2147483648) from dual;
-- ERROR:  integer out of range (22003)

select pg_typeof(-2147483648) from dual;
-- integer
```

Oracle 的整数字面量是 `NUMBER`，`ABS(-2147483648)` 应得到 `2147483648`；IvorySQL Oracle 模式将其推断为 `int4`，导致 `ABS(int4 最小值)` 溢出。该问题在本轮最初 120 秒运行的 `oracle_structured_query` 中触发 15 条后，生成器已将结构化查询行值显式 `CAST(... AS NUMBER)` 以匹配 Oracle 数值语义；此条保留为兼容性观察，优先级较低，供数据库侧判断字面量类型推断策略。

## 其他意外记录与低置信度/随机输入域噪声

最终 10 分钟运行的 696 条 `unexpected_error` 按家族分布为：

| 家族 | 条数 | 说明 |
| --- | ---: | --- |
| `oracle_alter_package` | 239 | C4 |
| `oracle_predefined_exceptions` | 233 | C5 |
| `oracle_plsql_control` | 98 | C6 |
| `copy` / `notify` / `listen` | 45 / 4 / 1 | C7 |
| `oracle_builtin_function` | 39 | C1（5 条）+ 输入域/边界值噪声（其余 34 条） |
| `oracle_builtin_pkg_proc` | 25 | C9（16 条）+ C10（8 条）+ C8（1 条） |
| `oracle_structured_query` | 4 | C2 |
| 其他（`delete`、`delete_returning`、`update`、`update_returning`、`upsert`、`insert_values`） | 8 | C1（1 条）、C3（2 条）、随机输入/状态噪声（5 条） |

此外有 3 条 `timeout`（57014 语句超时，未计入 `unexpected_error`）：`insert_select` index `47092`、`create_table_as` index `58538`、`select_query` index `79722`；均未导致连接断开或环境损坏。

以下错误来自随机边界参数、极端数值范围或随机文本，单列供排查时排除：

- `oracle_builtin_function` 剩余 34 条输入域/边界值错误：`in_range` 窗口帧 `22013` 6 条；`bigint/integer/money/smallint/OID out of range` 与 `result is out of range` 共 17 条；`date out of range` 3 条；`timestamp precision` 2 条；`negative substring length` 2 条；`cannot take logarithm of zero/negative` 2 条；`tsquery_phrase` 距离 1 条；`date_bin` stride 1 条；`txid_status` 未来事务 ID 1 条；`binary_double_pow` 负数非整数次幂 1 条。涉及 `int2pl/int2mul/int4mul/int8pl/int28mul/int82mul/int48mul/int8_mul_cash/cash_mul_int8/substrb/instrb/substring/substring(bit)/date_pli/date_mii/date_bin/inetpl/inetmi_int8/oid/txid_status/tsquery_phrase/dlog1/dlog10/binary_double_pow/in_range` 等函数。
- `pg_catalog.xpath_exists` 收到随机 XPath 文本产生 `10608 invalid XPath expression` 2 条（index `11988`、`67973`，`delete`/`upsert`）；属于随机输入域语法错误，不是数据库内核候选。
- `pg_catalog.pg_collation_actual_version(oid)` 收到随机/无效 OID 0、11 产生 `42704 collation with OID ... does not exist` 2 条（index `14935`、`64131`）；PostgreSQL 16 对无效 collation OID 同样报错，属于输入域噪声。
- index `32543`（`delete`）出现 1 条 `42P22 could not determine which collation to use for string comparison`；该 SQL 执行前已有随机 `ALTER TABLE public.t3` 改变列类型/默认值，运行后单独重放同一条 DELETE 已成功，暂按生成器与可变 schema 状态交互的低置信度噪声记录，需要按 RNG 状态完整重放再确认。
- `oracle_structured_query` 的 4 条 `mod` 错误已归入 C2，不是生成器自校验误报；最终运行 repeatability 3,637 条全部一致，上一轮由 `pg_export_snapshot()` 引起的 repeatability 误报已通过生成器易变函数过滤修复。

## 本轮生成器与自校验修复（非数据库缺陷）

为避免生成器噪声掩盖真实候选问题，本轮同时完成并验证了以下生成器侧修复：

- `oracle_select_into_stmt` 补齐非 `no_row` 分支缺失的 `end;`。
- `oracle_structured_query`：IvorySQL 模式生成 `EXCEPT`（Oracle 官方模式保留 `MINUS`）；修复 `dense_rank` 模拟器只比较排序键的严格小于比较；行值 `x`/`y` 显式转换为 `NUMBER` 避免 int4 边界溢出（该改动也暴露出 C2）。
- `oracle_pkg_diag_func` 与 builtin `utl_match.edit_distance_similarity` 自校验公式统一为 Oracle 实测的半入整数舍入 `(100*(maxlen-dist)+maxlen/2)/maxlen`。
- `oracle_datatype_declarations` CHAR/NCHAR 断言改为两侧 `trim` 比较。
- `result_verify` 增加 `pg_stat_*`/`pg_ls_*`/`pg_read_*`/`pg_current_*`/`v$*`/`ora_dbms_*` 等易变构造过滤，并补充 `uuidv4`、`txid_current_if_assigned`、`pg_export_snapshot` 等随机/会话相关函数；最终运行 repeatability 0 条不一致。
- `oracle_bc_typical_arg` 在随机参数分支无条件应用，补充 `regexp_*` 整数位置、`make_interval`、`lpad/rpad`、`make_*` 等安全域参数。
- `alter_sequence` 通过 `sequence_no_cycle_clause()` 方言钩子在 IvorySQL Oracle/Oracle 模式输出 `NOCYCLE`。
- `expr.cc` 跳过 `ts_rewrite` 两参数 `text` 重载、随机文本 `to_reg*` 调用，以及 `pg_get_viewdef`/`pg_get_*def` 文本重载、`regclass`/`regtype` 等 registry 文本转换，避免动态 SQL/名称解析噪声；最终运行中 `pg_get_viewdef`/`regclass` 导致的无效名称/关系不存在错误已消失。
- 移除 `grammar_ext.cc` 中当前服务器构建不支持的 `MULE_INTERNAL` 转换对。

## 建议后续处理

1. 按项目问题分拣规则复核 C1~C11，区分“数据库 bug / 兼容性缺口 / 已知不支持 / 执行器或生成器伪影”。
2. C2、C1、C3 属于返回类型/精度错误、内部错误和资源耗尽级别，建议优先处理；C2 建议同时核对 `FLOOR/ROUND/SIGN(NUMBER)` 等数值函数的重载解析。
3. C4、C10 如确认不在当前 IvorySQL 支持范围，应登记到支持矩阵/已知不支持清单，而不是长期留在 `unexpected_error`。
4. C9 建议先检查 SQLsmith 多语句执行 `CALL` + `SELECT` 的驱动方式；C8、C6 建议用更小独立 SQL 复核 PL/iSQL 缓冲区与循环语义。
5. 本报告不修改数据库，也不包含数据库修复补丁。