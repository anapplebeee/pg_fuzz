# 内置函数、内置 Package、存储过程测试方案

## 1. 目标与基线

本方案面向 `pg_fuzz` 的 `ivorysql_oracle` 生成器，解决内置 Function、Package 和 Procedure（含存储过程与包内过程）的**发现、生成、断言、差分和覆盖率统计**问题，不把“SQL 执行没有抛非预期错误”当成测试通过。

当前诊断出的基线问题：

- 函数覆盖口径被内部实现名污染：Oracle 模式下 `LIKE 'ora\_%'` 未带 `ESCAPE`，83 个 `ora_*`/`_ora_*`/`dbms_*`/`utl_*` 内部函数进入分母；清理后 IvorySQL 函数报告约 536/1412，而生成器可调用目标集为 516/800，加上显式函数矩阵 20 个仍存在明显缺口。
- 内置 package 覆盖率低是结构性的：`load_package_members` 跳过 `sys`/`pg_catalog`/`information_schema`，内置包只靠 `oracle_grammar.cc` 中硬编码模板覆盖；20 秒基线仅 9/12 包、27/75 成员；实时目录实际为 12 包 83 成员（82 个可定向测试，`dbms_scheduler.stop_job` 因需要后台 worker 标记 `requires_background_job`）。
- 硬编码模板包含目标库规范中不存在的调用：`utl_raw.cast_to_varchar2`、`length`、`bit_and`、`bit_xor`、`reverse`，`dbms_utility.get_time`，`dbms_application_info.*`；`dbms_output.chararr` 在 IvorySQL 中不存在。
- 包内过程调用不完整：`dbms_lock`/`dbms_session` 没有生成 SQL；`dbms_transaction` 只在 PL/iSQL `begin ... end;` 块里生成 `savepoint`/`rollback_savepoint`，IvorySQL 要求顶层 `CALL`；`utl_file`、`dbms_scheduler` 大部分成员从未生成。
- 部分函数/package 家族只检查报错，不校验返回值；模板参数范围过窄，缺少边界值、失败值和参数组合。

目标：以**真实目录元数据为唯一事实源**，把内置 Function、内置 Package 成员、内置 Procedure（以及用户定义存储过程）纳入统一测试管线，每个 API 至少具备一个可判定用例，并能在 IvorySQL Oracle 与 Oracle 21c 之间做行为差分。

---

## 2. 对象模型与测试边界

| 对象 | 目录/元数据来源 | 调用形态 | 结果判定 |
|---|---|---|---|
| 普通内置函数（标量） | `pg_catalog.pg_proc`，`prokind='f'`，非 set-returning | `SELECT f(args) FROM dual` / 表达式内调用 | 返回值精确值、类型、格式、范围或错误类别 |
| 聚合/窗口内置函数 | `pg_proc`，`prokind='a'`/`'w'` | `SELECT f(...) FROM ...`、`OVER(...)` | 对已有确定性输入行集计算期望值 |
| 集合返回内置函数 | `pg_proc`，`proretset` 且白名单内的函数 | `FROM f(args)` | 行集排序后与期望比较 |
| Package 函数 | `sys.pg_package.pkgsrc` 中的 `FUNCTION` 成员 | `SELECT pkg.fn(args) FROM dual` / PL 块 | 返回值/状态/异常 + 包状态快照 |
| Package 过程 | `sys.pg_package.pkgsrc` 中的 `PROCEDURE` 成员 | `CALL pkg.proc(args)` 或匿名 PL 块 | OUT/IN OUT 值、表副作用、包状态、异常 |
| 独立存储过程 | `pg_proc`，`prokind='p'`（若目标版本有）；否则 `n/a` | `CALL proc(args)` 或匿名块 | 同 Package 过程 |
| 用户定义 Function/Procedure/Package | `pre_test` 测试 schema / 动态 DDL | 生成 DDL→调用→验证→DROP | 生命周期、签名、语义和清理全部验证 |

说明：Oracle 模式下 `sys` 包成员并不全部等价于 `pg_proc` 条目，`pkgsrc` 是 package 公开 API 的事实源；底层 `pg_proc` 里的 `ora_*`/`dbms_*`/`utl_*` 是内部实现，不能作为普通函数覆盖率分母，也不能由生成器直接当作公开 API 调用。

### 2.1 Package 成员安全分级

每个 package 成员按副作用风险分级，生成策略和断言数不同：

| 级别 | 定义 | 示例 | 测试方式 |
|---|---|---|---|
| A 纯/只读 | 无会话/事务副作用，结果可重复 | `utl_match.edit_distance`、`utl_url.escape`、`utl_encode.base64_encode`、`utl_raw.cast_to_raw`、`dbms_random` 纯函数（控制 seed 时）、`dbms_scheduler.evaluate_calendar_string` | 目录驱动直接调用 + 返回值/格式/范围/往返断言 |
| B 会话状态/缓冲区 | 修改 session 缓冲或上下文 | `dbms_output`、`dbms_session`、`dbms_lock` | 配对调用序列，检查状态变化并恢复/清理 |
| C 事务控制 | 控制事务/savepoint | `dbms_transaction` | 顶层 `CALL` + 显式事务；验证 savepoint 回滚效果并清理 |
| D 资源副作用 | 文件、调度对象等外部资源 | `utl_file`、`dbms_scheduler` 创建/删除 job/program/schedule | 唯一对象名/专用目录，模板化创建→断言→清理（含异常路径） |
| E 未支持/不存在 | 规范未声明或当前版本不支持 | IvorySQL `utl_raw.cast_to_varchar2`、`utl_raw.length`、`utl_raw.bit_and`、`dbms_utility.get_time`、`dbms_application_info.*` | 不进入“应成功”集合；按需生成负向用例并断言错误类别，或归入 `known_unsupported` |

---

## 3. 目录清单采集与分类

### 3.1 采集内容

新增/扩展一个只读采集工具（建议扩展 `coverage_report.py` 的 catalog 采集，或独立 `builtin_inventory.py`，输出 JSON 供报告和生成器共用）：

1. **函数/过程清单**：查询 `pg_proc` 关联 `pg_namespace`、`pg_type`：
   - `oid`、`schema`、`proname`、`prokind`、`prorettype`；
   - `proargtypes`、`proallargtypes`、`proargmodes`、`pronargdefaults`、`provariadic`、`proretset`；
   - `provolatile`、`prolang`；必要的安全/系统过滤标记；
   - 内部名过滤：`LEFT(proname,1) <> '_'`、`LEFT(proname,3) <> 'ora'` 对应的 `ora_`、`dbms_`、`utl_` 前缀判断统一使用 `LEFT()`/字符串前缀，不依赖 `LIKE` 反斜杠转义（Oracle 模式下反斜杠不是 LIKE 默认转义符）。
2. **Package 清单**：查询 `pg_catalog.pg_package` + `pg_namespace`，读取 `pkgsrc`，用增强后的解析器解析：
   - package 名、schema、源文本；
   - 每个成员：名称、`FUNCTION`/`PROCEDURE`、返回类型、参数列表（参数名、模式 `IN`/`OUT`/`IN OUT`、类型、默认值）、重载序号、签名；
   - package 级类型、变量、异常、游标（用于用户包/内置包扩展场景，解析失败要报告原因而不是静默丢弃）。
3. **类型映射**：与生成器 `schema_pqxx::resolve_type` 一致，把 `NUMBER`、`VARCHAR2`、`RAW`、`DATE`、`TIMESTAMP`、`CLOB`、`BLOB`、数组/记录等映射到生成器类型；无法映射的参数类型记录 `unresolved`，不计入可生成目标。
4. **Oracle 对照清单（可选）**：从 Oracle 21c `ALL_OBJECTS`/`ALL_ARGUMENTS`/`ALL_PROCEDURES` 采集同名内置 API 的参数信息，仅用于差分和确认 IvorySQL 支持范围，不把 Oracle 全部内置函数作为分母。

### 3.2 Inventory JSON 结构示例

```json
{
  "mode": "oracle",
  "server_version": "19.0",
  "functions": [
    {
      "schema": "sys",
      "name": "to_char",
      "kind": "f",
      "args": [{"name": "arg1", "mode": "in", "type": "number"}],
      "rettype": "varchar2",
      "class": "scalar",
      "targetable": true,
      "filter_reason": null
    }
  ],
  "procedures": [],
  "packages": [
    {
      "schema": "sys",
      "name": "dbms_transaction",
      "members": [
        {
          "name": "savepoint",
          "kind": "procedure",
          "signature": "dbms_transaction.savepoint(varchar2)",
          "params": [{"name": "savepoint_name", "mode": "in", "type": "varchar2"}],
          "risk_class": "C"
        }
      ]
    }
  ]
}
```

### 3.3 可测试目标与不可测试原因

Inventory 必须为每个条目给出 `targetable` 和 `filter_reason`，至少区分：

- `internal_prefix`：`ora_*`/`_ora_*`/`dbms_*`/`utl_*` 内部实现；
- `pseudo_type`：伪类型参数/返回值（`anyelement`、`internal`、`cstring` 等）；
- `variadic`/`unsupported_mode`；
- `set_returning_not_whitelisted`；
- `safety_filter`：会修改系统状态、无限制 sleep、文件/进程/管理操作；
- `unresolved_type`：package 参数/返回类型当前无法映射；
- `not_in_package_spec`：生成器模板中存在但目标 `pkgsrc` 无此成员（属于生成器 bug，应删除或归入负向）。

`catalog_surface` 分母保留作参考；主验收分母使用 `generator_targetable`（按生成器真实加载/安全过滤规则复算） + `explicit_matrix`（显式函数/package 家族覆盖）。

---

## 4. 生成与执行方案

### 4.1 参数按类型随机生成

参数不能固定小范围常量，每个生成器按类型提供“边界 + 失败值 + 随机值”三类：

| 类型族 | 边界值 | 失败/异常值 | 随机值 |
|---|---|---|---|
| 整数/数值 | `NULL`、`0`、`±1`、精度边界、最大值/最小值 | 非数字字符串转数值、除零、溢出 | 按类型范围和精度随机 |
| 字符 | 空串、空格、单引号、通配符、转义符、Unicode | 超长、非法编码/格式 | 随机长度和字符集 |
| 日期/时间 | 闰年、月末、时间边界、时区边界 | 非法日期、格式不匹配 | 合法范围内随机 |
| RAW/二进制 | 空 raw、单字节、奇数/偶数长度、全 0/全 FF | 非法 hex、长度不匹配 | 随机字节序列 |
| CLOB/BLOB | NULL、空、短文本/二进制、超长 | 不支持的转换 | 随机内容 |
| 布尔/集合/记录 | NULL、默认值、空集合 | 类型不匹配、越界下标 | 按夹具结构随机填充 |

生成值必须由 seed 决定并可复现；`NULL` 和失败值按固定比例覆盖，避免随机池只产生“温和值”。

### 4.2 调用模板

**普通函数（无副作用）**

```sql
-- 结果断言：满足精确值/格式/范围/往返 1 条
select case when <check> then 1 else 0 end from dual;
```

`<check>` 由函数语义选择，不能只写“能执行”：

- 精确值：`to_char(...) = '...'`、`utl_raw.cast_to_raw(...)` 字节长度/hex 比较；
- 往返：`utl_encode.base64_decode(utl_encode.base64_encode(x)) = x`、`utl_url.unescape(utl_url.escape(x)) = x`；
- 范围/格式：`dbms_random.value(lo,hi)` 满足区间、`dbms_random.string('U', n)` 长度与字符集；
- 确定性：`dbms_random.seed(k)` 后同一查询多次取值应满足该 seed 的确定性/可复现性规则（按 IvorySQL 实际行为定义，不假设 Oracle 的随机序列）；
- 异常：用 `expected_error` 标记期望错误类别，不进入 `unexpected_error`。

**Package 函数**

```sql
select pkg.fn(<args>) from dual;
```

优先从 `pkgsrc` 解析成员和参数类型；调用前验证成员确实在目标 `pkgsrc` 声明。包函数若为 A 类直接 select，B 类按配对序列执行（如 `enable → put_line → get_line → disable`），D 类使用资源夹具。

**Package/独立过程**

- 无 OUT 参数：顶层 `CALL pkg.proc(<args>);`（执行器已有 `ROLLBACK; BEGIN; stmt; ROLLBACK;` 包装，因此 `dbms_transaction.savepoint` 在顶层 `CALL` 时处于显式事务内）；
- 有 OUT/IN OUT：在同一个匿名 PL/iSQL 块中声明变量、调用过程、断言输出变量：

```sql
declare
  v_out varchar2(4000);
begin
  pkg.proc(<in_args>, v_out);
  -- 断言 v_out
end;
```

- 事务控制：`dbms_transaction.savepoint` / `rollback_savepoint` 使用顶层 `CALL`，验证回滚到保存点后 DML 副作用消失；`commit`/`rollback`/`read_only`/`read_write` 在隔离事务中验证并在结束时清理；
- 会话/资源：每个状态序列在同一连接/同一语句批次中完成；结束后恢复会话状态、删除临时文件/调度对象。异常路径也要清理。

### 4.3 生成器结构

1. **内置包加载器独立于用户包加载器**：不复用 `load_package_members(w, "")` 直接放开 `sys` 的 skip；新增 `load_builtin_packages(w)`，只读取 `sys.pg_package`（或明确白名单 schema）的 `pkgsrc`，按安全分级生成，不把内置包函数混入普通 `routines` 表的无约束调用池。
2. **目录驱动而非硬编码**：删除 `oracle_grammar.cc` 中 `dbms_application_info`、`utl_raw.cast_to_varchar2`、`utl_raw.length`/`bit_and`/`bit_xor`/`reverse`、`dbms_utility.get_time`、`dbms_output.chararr` 等不存在 API 的调用；用 `pkgsrc` 解析结果决定可调用成员、参数方向、默认值和重载签名。
3. **覆盖调度器**：记录每个目标函数/package 成员/过程及签名的调用次数和最近调用 seed；抽样时给未覆盖目标更高权重，降低 `parameterless_routines_returning_type` 偏置：无类型约束时从全部可调用函数均匀抽样，有类型约束时从匹配类型集合抽样，不再让约 2/3 调用只走无参函数。
4. **结果检查强制化**：新增/迁移的 Function、Package、Procedure 家族必须声明 `result_checked()` 或独立 `expected_error` 分类；没有校验的家族不能计入“已验证覆盖”。
5. **用户存储过程/Function/Package**：沿用 `pre_test` 唯一 schema 夹具，生成 DDL→调用→验证→DROP 链；覆盖 spec/body、public/private、重载、OUT/IN OUT、包变量/初始化块、异常、替换/重编译。

---

## 5. Oracle 差分方案

参与差分的对象：A 类纯函数、确定性包函数、可控制状态的 B/C 类调用序列、无外部不确定性的过程（含 OUT/IN OUT 和表副作用）。

差分流程：

1. 在 IvorySQL Oracle schema 和 Oracle 21c schema 中分别建立相同对象/数据夹具；
2. 使用同一 seed 的同一组参数和调用序列；
3. 对结果做规范化：
   - 列数、类型、NULL、行数一致；
   - 数值统一格式/精度，日期统一格式和时区，RAW 统一 hex，CLOB/BLOB 统一 hash/长度；
   - 多行结果按全部列排序后比较；
   - 过程检查 OUT/IN OUT 变量和调用后表快照；
   - 异常只比较“双方均成功”或“双方均失败”及映射后的错误类别，不比较错误文本。
4. 不可精确差分项（`dbms_random` 未固定 seed、`sleep`、调度时间、文件系统路径）只做不变量/范围/格式断言，并标记 `nondeterministic_not_diffed`；
5. 每个差异最小化为单条 SQL/单个调用序列，在两侧各复跑 3 次确认可复现，然后分类：
   - 生成器问题（生成不存在 API、参数不合法、校验条件错误）；
   - IvorySQL 兼容性缺陷（成功但返回值/语义不一致，或支持 API 非预期报错）；
   - 已知 Oracle 行为差异（记录原因、版本、issue/文档）；
   - 环境/权限问题。

---

## 6. 覆盖率统计与验收指标

### 6.1 分层统计口径

报告必须同时输出以下维度，避免单一总百分比掩盖问题：

| 维度 | 统计对象 | 判定为覆盖 |
|---|---|---|
| `catalog_surface_functions` | `pg_proc` 中过滤伪类型后的函数目录 | 仅参考，不用于验收 |
| `targetable_functions` | 生成器真实可加载的标量/聚合/窗口/白名单 set-returning 函数 | 至少一次 `ok` 且结果校验通过，或负向用例符合预期错误 |
| `explicit_function_matrix` | 生成器显式家族覆盖的函数（`to_char`、`to_date`、正则、日期、raw/encode/url/match 等） | 有结果断言的用例通过 |
| `package_functions` / `package_procedures` | `sys.pg_package` 中 `FUNCTION` / `PROCEDURE` 成员，按名称和签名双口径 | 成员至少一次验证通过/预期错误；记录签名覆盖 |
| `packages` | `sys.pg_package` 的 12 个包 | 每个包至少有一条可执行验证路径 |
| `package_members` | 12 个包的 83 个成员（targetable 82），按 A/B/C/D/E 分级 | A/B/C/D 支持成员均有正例断言；E 类有负向/未支持记录及原因 |
| `standalone_procedures` | `pg_proc` 中 `prokind='p'` 的可调用独立过程（若有） | 有调用 + 输出/副作用断言 |
| `param_modes/types` | 各 Function/Procedure/Package 成员的 IN/OUT/IN OUT、类型族、边界/NULL/失败输入 | 关键类型族覆盖，参数方向全覆盖 |
| `differential_samples` | 与 Oracle 21c 共同子集 | 已归一化比较且差异全部有分类 |

每条证据记录：`target_kind`、`target_name`、`signature`、`family`、`seed`、`sql`、`status`（`ok`/`expected_error`/`result_mismatch`/`unexpected_error`/`environmental_error`/`skipped`）、`result_checked`、`elapsed_ms`、`sqlstate`、`message`。只有 `ok && result_checked` 或已登记的 `expected_error` 计入“已验证覆盖”；仅有 `generated` 或仅执行一次无结果校验不计入。

### 6.2 验收阈值

- 内置函数：
  - `targetable_functions` 已验证覆盖 ≥ 90%（无参/有参、聚合、窗口、set-returning 分别报告）；
  - `explicit_function_matrix` 中所有条目都有明确通过/差异记录；
  - 无未解释的 `unexpected_error` / `result_mismatch`。
- 内置 Package：
  - 12/12 包均有执行证据；
  - 83 个成员（targetable 82）中：A/B/C/D 类全部有正例结果断言，E 类全部有负向/未支持记录，总覆盖率 ≥ 90%（未覆盖项必须有 inventory 原因，不能遗漏）；
  - `dbms_transaction` 顶层 `CALL` 成功；`dbms_output.get_lines` 使用 `TEXT[]`/`VARCHAR2[]` 成功；`dbms_lock`/`dbms_session` 有完整调用序列；`utl_file`/`dbms_scheduler` 有创建→断言→清理路径。
- Procedure：
  - 独立过程（若存在）和用户包过程全部支持签名有正向调用、OUT/IN OUT 校验；
  - 异常路径、DML 回滚、savepoint、包替换/重编译至少各 1 条断言用例；
  - 所有生成 SQL 不含目标规范不存在的成员。
- 稳定性：
  - 远程 IvorySQL Oracle 实测无 coredump、无挂死；固定 seed 可复现；60 秒随机运行后覆盖率曲线、超时/错误分类可解释；
  - 完整 `ctest` 和覆盖率报告可重复生成。

---

## 7. 分阶段实施

### Phase 0：目录清单与测量修复
- 修复 `coverage_report.py` Oracle `LIKE` 前缀过滤问题并补单测；
- 实现 inventory 采集：函数/过程 `pg_proc` 元数据 + `sys.pg_package.pkgsrc` 参数方向/默认值/重载解析；
- 输出首份清单：`targetable`、`unresolved`、`not_in_package_spec`、A–E 分级和基线覆盖数字。

### Phase 1：A 类内置函数与纯包函数
- 生成器按目录元数据生成参数和调用，强制结果断言；
- 移除硬编码不存在调用；
- 跑固定 seed 矩阵 + Oracle 21c 差分；把返回值和格式差异归因。

### Phase 2：B/C/D 类 Package 成员与 Procedure
- 实现 `load_builtin_packages`：按 `pkgsrc` 动态生成成员调用；
- 补齐 OUT/IN OUT 匿名块、状态配对序列、顶层 `CALL`、资源夹具和清理；
- 覆盖 `dbms_lock`、`dbms_session`、`dbms_transaction`、`dbms_scheduler`、`utl_file`、`dbms_output.get_lines`、`dbms_utility.format_call_stack`；
- 用户存储过程/Function/Package 的 DDL 生命周期与重载场景进入契约用例。

### Phase 3：差分、随机回归与门禁
- 长跑（60 秒以上）+ 多 seed 运行；检查 coredump、超时、结果不一致；
- 确认缺陷补回归用例，纳入 `ctest`；
- 更新 `docs/coverage-measurement-design.md` 与 README 中的报告口径和命令示例；
- CI 输出 inventory、覆盖率报告和门禁结果。

---

## 8. 风险与约束

- 不直接删除 `load_package_members` 的 schema skip：用户包与内置包的解析器、安全策略、状态隔离要求不同，必须分开加载；
- 不把系统内部实现名当作公开函数目标；Oracle 模式过滤使用 `LEFT()` 前缀或显式 `ESCAPE`；
- 不在测试中执行无限制 `sleep`、修改系统配置、访问非测试目录或创建无法清理的调度对象；
- `dbms_transaction.commit/rollback/read_only/read_write` 等事务控制调用必须隔离会话/事务并保证结束时回滚清理；
- 随机值必须有 seed，边界值和失败值显式进入池；异常结果必须按预期错误分类，禁止把非预期错误当“通过”；
- Oracle 差分以规范化后的结果/错误类别为准，不比较报错文本和 Oracle 内部实现细节。