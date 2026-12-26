# 存储过程 / Function / Package 测试方案

## 1. 目标与范围

本方案针对 `pg_fuzz` 的 `ivorysql_oracle` 生成器及其 Oracle 差分场景，设计存储过程（Procedure）、函数（Function）、包（Package）的完整测试体系，解决三个问题：

1. **语法覆盖不等于行为覆盖**：不仅要生成 `CREATE`/`CALL`/`SELECT`，还要验证执行结果、OUT 参数、异常、状态变化和生命周期。
2. **覆盖率分母失真**：区分“目录里存在但生成器不可能调用”的函数与真正可测试目标；内置 package 成员从 `sys.pg_package.pkgsrc` 驱动，而不是只统计硬编码白名单。
3. **结果可判定**：每个场景都有独立断言或 Oracle 差分基线，错误场景显式归为 `expected_error`，避免把“不报错”当成通过。

对象边界：

| 对象 | 重点范围 |
|---|---|
| Function | 独立函数、包内函数、重载、默认参数、返回类型、SQL 表达式内调用、PL/SQL 块内调用、异常、生命周期 |
| Procedure | 独立过程、包内过程、IN/OUT/IN OUT、默认参数、`CALL` 与 PL/SQL 调用、DML 副作用、事务/异常、生命周期 |
| Package | 规范/包体、包变量与初始化块、公私成员、包类型/记录/游标/异常/常量、重载、状态持久化、替换/失效/重编译、内置 `sys` package 12 个包 83 个成员（82 个可定向测试） |

不纳入本轮核心验收但作为差分对照：对象类型、触发器、纯 SQL 语法、纯类型声明；它们可以复用本方案的夹具和覆盖率框架。

---

## 2. 测试分层

采用四层，每层都有独立产物，避免把所有验证堆在随机生成器里。

### L0：语法与 DDL 编译层

验证源码能否被 IvorySQL 正确解析、创建、替换和删除。每个用例明确三态：

- `ok`：DDL 或调用成功；
- `expected_error`：明确应报语法/编译/权限/语义错误，并校验 SQLSTATE 类或错误关键字；
- `unexpected_error`：回归或缺陷候选。

覆盖：

- `CREATE [OR REPLACE] FUNCTION` / `PROCEDURE` / `PACKAGE` / `PACKAGE BODY`；
- 参数方向 `IN` / `OUT` / `IN OUT`，默认值，位置参数与命名参数；
- 返回类型：`NUMBER`、`INTEGER`、`VARCHAR2`、`CHAR`、`DATE`、`TIMESTAMP`、`INTERVAL`、`RAW`、`CLOB`/`BLOB`、`BOOLEAN`、记录/包内类型等（按 IvorySQL 实际支持矩阵裁剪）；
- 体部：嵌套块、变量声明、`IF/CASE/LOOP/WHILE/FOR`、游标、`EXECUTE IMMEDIATE`、异常处理、`RETURN`；
- `DROP`、`ALTER PACKAGE`、`CREATE OR REPLACE` 替换、失效后重编译、依赖对象变化；
- 非法 DDL：缺 `RETURN`、重复声明、未知类型、非法参数方向、包体与规范签名不一致、访问私有成员。

### L1：确定性行为契约层

用固定夹具、固定参数和独立断言验证语义，不依赖随机生成器。每条用例在单一事务中执行，执行后回滚，必须满足：

- **Function**：SQL 中调用并比较返回值；`NULL`、边界值、隐式转换、异常四类分别断言。
- **Procedure**：执行 `CALL` 或匿名块，显式声明 `OUT/IN OUT` 变量并校验输出；涉及表写入时，在同一事务内查询表行数/校验值；涉及异常时校验异常是否按预期传播。
- **Package**：校验包状态、初始化行为、公私可见性、重载解析、包类型/记录、游标、包异常；替换包体后校验新行为是否生效。
- **负向用例**：必须显式标记期望错误类型，不允许以“执行报错”直接算过。

### L2：目录驱动与生成器矩阵层

在 L1 契约基线之上，由 `pg_fuzz` 生成随机但可判定的调用组合：

| 目标 | 生成策略 | 判定 |
|---|---|---|
| 独立函数 | 从生成器实际可调用的函数集合按返回类型/函数名均匀抽样；递归按参数类型随机生成 | SQL 自校验返回 `1` 或 `result_digest`；异常必须符合预期类别 |
| 过程 | 从 pre_test 用户过程与受控内置过程矩阵调用；显式构造 OUT 变量或匿名块 | 检查 OUT 值、表副作用、异常状态 |
| 用户 package | 使用 `pre_test` 创建的包夹具 + `CREATE OR REPLACE PACKAGE` 动态场景 | 调用结果/包变量状态/重载签名断言 |
| 内置 package | 从 `sys.pg_package.pkgsrc` 动态解析包成员及参数方向/默认值/重载；结合安全策略分流 | 每个成员至少一个正例/负例；结果或错误类别可验证 |
| DDL 生命周期 | 生成 `CREATE` → `REPLACE` → 调用 → `DROP` 链式语句（在独立 schema 中） | 每步状态符合预期，失败后能清理 |

关键要求：

- 随机生成器的每个调用必须带 **结果检查** 或 **预期错误声明**；禁止只检查“没有抛非预期错误”。
- 参数按实际类型随机生成，不写死小范围：整数覆盖 0、±1、边界；数值覆盖精度/标度；字符串覆盖空串、空格、引号、通配符、Unicode、长串；日期覆盖闰年/边界；RAW 使用随机 hex；`NULL` 单独覆盖。
- 对 `OUT`/`IN OUT` 参数构造变量并读取输出值，不只生成字面量参数。
- 对未在目标数据库包规范中声明的成员（例如 IvorySQL 6.0 `utl_raw` 只有 `CAST_TO_RAW`，没有 `CAST_TO_VARCHAR2`/`LENGTH`/`BIT_AND`）不得作为“应成功”用例生成；需要测试时归入负向期望错误，或放到 Oracle 差分生成器。

### L3：真实 Oracle 差分与缺陷定位层

对 L1/L2 中判定为纯函数/可标准化过程的用例，在真实 Oracle 21c 上执行同一输入，比较：

1. **结果一致性**：列数、类型、行数、排序后的值；浮点数使用明确容差或统一格式化；日期时间统一时区/格式后比较。
2. **异常一致性**：双方都成功，或双方都失败；比较错误类别/SQLSTATE 映射，不要求错误文本逐字一致。
3. **状态一致性**：过程副作用、OUT 参数值、包状态在相同调用序列后的快照一致。
4. **已知差异白名单**：IvorySQL 未实现、Oracle 行为差异或环境权限差异必须登记原因和 issue 链接，不能简单跳过。

差分失败 → 最小化 SQL → 在 IvorySQL 与 Oracle 复跑确认 → 去重后分类为生成器 bug、IvorySQL 兼容 bug、Oracle 行为差异或环境问题。

---

## 3. 分对象测试矩阵

### 3.1 Function

| 维度 | 必测用例 | 断言/判定 |
|---|---|---|
| 定义与签名 | 无参、1 个/多个 IN 参数、默认参数、重载函数、返回标量/字符串/日期/RAW/CLOB 等 | DDL 成功；调用返回类型正确 |
| SQL 调用 | `SELECT f(...) FROM dual`；出现在 `WHERE`、`JOIN ON`、`CASE`、子查询、CTE、聚合参数、`GROUP BY` 表达式 | 返回结果匹配独立预期 |
| PL/SQL 调用 | 匿名块内赋值 `v := f(...)`；嵌套调用函数 | 赋值/输出与预期一致 |
| 边界与 NULL | NULL 传播、空串、极值、非法日期/数值、隐式类型转换 | 符合 Oracle/IvorySQL 语义；不崩溃；错误为预期 |
| 异常 | 函数内 `RAISE`/除零/`NO_DATA_FOUND`；调用方捕获 | 异常类型和传播链可验证 |
| 副作用与稳定性 | 函数修改表/包变量；重复调用和事务回滚后行为 | 副作用在事务回滚后消失；包状态符合调用序列 |
| 生命周期 | `CREATE OR REPLACE` 改返回表达式；`DROP`；依赖视图/包失效后重编译 | 替换后返回新值；失效依赖可恢复或报预期错误 |
| 权限/解析 | schema 限定名、search_path、无 EXECUTE 权限调用 | 权限错误或解析行为正确 |

内置函数矩阵单独维护：`sys` 函数按目标集合（排除 `ora_*`/`_ora_*`/`dbms_*`/`utl_*` 内部实现后）统计，要求显式函数家族与通用 `funcall` 都能覆盖，并记录每个已覆盖函数的调用次数、首次覆盖 seed。

### 3.2 Procedure

| 维度 | 必测用例 | 断言/判定 |
|---|---|---|
| 定义与调用 | 无参过程、IN 参数、默认参数；`CALL p(...)`；匿名块 `p(...)`；schema 限定 `CALL s.p(...)` | 成功执行；参数转换正确 |
| OUT / IN OUT | `DECLARE v ...; BEGIN p(..., v); ... END;` 校验 OUT 初值覆盖与 IN OUT 双向变化 | 变量值精确匹配预期 |
| 参数边界 | NULL、空串、极值、非法值；默认值省略 | 结果/错误符合 Oracle 语义 |
| DML 副作用 | 过程插入/更新/删除后查询表；事务回滚后再次查询 | 事务内可见，回滚后恢复 |
| 异常与事务 | 过程抛异常、调用方捕获；`SAVEPOINT`/`ROLLBACK TO`；失败后半开事务状态 | 异常传播正确；无悬挂事务；可继续执行下一条 SQL |
| 控制流/动态 SQL | `IF/LOOP/EXECUTE IMMEDIATE`、游标、`FORALL/BULK COLLECT`（按支持矩阵） | 输出与内容一致；不支持特性归为预期错误 |
| 嵌套与自治 | 过程调用过程/函数；自治事务写日志后主事务回滚 | 可见性与隔离符合 Oracle |
| 生命周期 | 替换过程体、删除、重载过程、依赖失效 | 行为更新；删除后报预期不存在错误 |

### 3.3 Package

#### 用户 package（pre_test / 动态生成）

| 维度 | 必测用例 | 断言/判定 |
|---|---|---|
| 规范与包体 | 先建 spec/body；仅 spec 成功、缺 body 调用时报预期错误；`CREATE OR REPLACE` 分别替换 spec/body | 编译状态与错误符合预期 |
| 包变量与初始化 | 包变量初值、初始化块执行一次；连续两次调用 getter；跨语句/跨事务行为；新连接重置 | 状态值符合规范 |
| 公私成员 | 调用 public 成员成功；调用未在 spec 声明的 private 成员失败 | 访问控制正确 |
| 重载 | 同名称过程/函数按参数个数和类型区分；精确类型与隐式转换；歧义调用 | 选择正确重载；歧义时预期错误 |
| 包内类型 | 记录、表集合、`%TYPE`/`%ROWTYPE`、游标变量、异常、常量（按支持矩阵） | 声明、赋值、比较和异常捕获正确 |
| OUT/IN OUT | 包过程 OUT 参数、IN OUT 参数、默认参数 | 匿名块变量输出校验 |
| 状态与事务 | 过程中更新包变量和表，异常/回滚后分别检查包状态与表状态 | 符合 Oracle 事务与包变量语义 |
| 生命周期 | `ALTER PACKAGE ... COMPILE`、替换包体、`DROP PACKAGE`、依赖失效 | 编译/失效/恢复行为正确；清理彻底 |

#### 内置 `sys` package（12 个包、83 个成员）

按“成员/签名/安全等级”建立矩阵，不能只按包名打勾。分为：

- **A 类：纯函数或只读/可重复**（如 `dbms_random` 随机函数、`utl_match`、`utl_url`、`utl_encode`、`utl_raw.cast_to_raw`、`dbms_scheduler.evaluate_calendar_string`）：必须验证结果或格式/范围。
- **B 类：会话/缓冲区状态**（`dbms_output`、`dbms_session`、`dbms_lock`）：用配对调用检查状态，例如 `enable → put_line → get_line/get_lines`、`set_context → clear_context`、`allocate_unique → request → release`、`sleep(0)`；每次结束恢复会话状态。
- **C 类：事务控制**（`dbms_transaction`）：必须在显式事务中顶层 `CALL`，不能包在 `begin ... end;` PL/iSQL 块里；验证 `savepoint/rollback_savepoint` 能回滚到保存点，`commit/rollback/read_only/read_write` 在隔离会话中验证并清理。
- **D 类：副作用/资源**（`utl_file`、`dbms_scheduler` 创建/删除 job/program/schedule）：使用专用临时目录和唯一对象名，固定模板执行“创建 → 断言 → 清理”，异常路径也必须清理。
- **E 类：未在 IvorySQL 包规范中声明的成员**（如 `utl_raw.cast_to_varchar2`、`length`、`bit_and`、`dbms_utility.get_time`、`dbms_application_info`）：不进入“应成功”矩阵；负向用例验证错误可归类，generate 层按 `pkgsrc` 过滤。

建议包级验收表（初始基线）：

| Package | 成员数 | 必须覆盖的正向/行为点 |
|---|---:|---|
| `dbms_output` | 7 | `enable/disable/put/put_line/new_line/get_line/get_lines`；`get_lines` 用 `TEXT[]`/`VARCHAR2[]`，不使用不存在的 `chararr` |
| `dbms_random` | 7 | `initialize/seed/random/normal/string/value/terminate`；范围、长度、类型、seed 行为 |
| `dbms_utility` | 3 | `format_error_backtrace/stack` 在异常块内非空格式；`format_call_stack` |
| `dbms_scheduler` | 15 | `evaluate_calendar_string` 返回时间校验；其余 job/program/schedule API 用唯一名称创建/禁用/删除并清理 |
| `dbms_lock` | 4 | `allocate_unique` OUT handle、`request`/`release` 返回值、`sleep(0)` |
| `dbms_session` | 4 | `set_context/clear_context/clear_all_context/reset_package` 配对调用 |
| `dbms_transaction` | 6 | 顶层 `CALL` + 显式事务验证 savepoint/rollback_savepoint；commit/rollback/read_only/read_write 隔离验证 |
| `utl_encode` | 2 | base64 编解码已知向量、非法输入 |
| `utl_file` | 20 | 临时目录中 fopen/is_open/put/put_line/get_line/new_line/fflush/fseek/fgetpos/fgetattr/fcopy/fremove/frename/fclose/fclose_all；nchar 分支 |
| `utl_match` | 4 | 相等/完全不同/空串/Unicode 的 edit_distance 和 jaro_winkler 结果区间 |
| `utl_raw` | 1 | `cast_to_raw` 类型与字节长度；IvorySQL 未声明成员走负向/差分 |
| `utl_url` | 2 | escape/unescape 往返、保留字符、非法转义 |

内置 package 成员覆盖率必须同时报告：
- `packages_covered / 12`；
- `members_covered / 83`（targetable 分母 82；`stop_job` 为 `requires_background_job`）；
- 按安全等级 A/B/C/D/E 分组的通过率；
- 未覆盖成员的明确原因（未实现、未生成、依赖夹具、环境失败），不能只给一个总百分比。

---

## 4. 夹具与执行环境

### 4.1 隔离 schema 夹具

在现有 `live_pretest` 基础上扩展，每次运行按 seed 生成唯一 schema：

- 基础表、视图、序列、索引、触发器；
- 独立函数与过程：无参/IN/OUT/IN OUT/默认参数/异常/重载/嵌套调用；
- 用户 package：spec/body、包变量、初始化块、public/private 成员、重载成员、包记录/集合/异常/游标；
- 记录夹具创建和其 `DROP ... CASCADE` 清理 SQL；失败也必须清理；
- 所有测试对象使用唯一前缀，避免并发运行冲突。

### 4.2 执行隔离与安全

- 除 `autocommit` 语句外，每条语句在 `ROLLBACK; BEGIN; <sql>; ROLLBACK;` 中执行，测试自己的事务控制必须显式放在同一多语句字符串内；
- 每次调用设置 `statement_timeout`，`sleep`/锁/递归用例用小超时并明确期望超时类别；
- `utl_file` 只允许专用测试目录，禁止写系统路径；`dbms_scheduler` 只创建唯一测试任务并确保异常路径清理；
- 不执行会破坏实例的管理动作（`pg_terminate_backend`、删除非测试 schema 等）；
- 记录 seed、完整 SQL、状态、SQLSTATE、耗时、结果摘要；日志中不写连接密码。

### 4.3 Oracle 差分环境

- 真实 Oracle 21c 用户使用独立 schema，初始化相同的对象和表数据；
- 测试执行器对 Oracle 返回值/异常做规范化后再对比；
- 对 Oracle 支持但 IvorySQL 尚未支持的语法，先标记 `known_unsupported` 并单独统计，避免混入 fuzz 的非预期错误。

---

## 5. 覆盖率测量方案

### 5.1 修复测量口径

1. **Oracle 模式内部前缀排除**：把 `NOT LIKE 'ora\_%'` 等依赖反斜杠转义的 SQL 改为 `LEFT(name, N) <> 'ora_'` 等不依赖 `LIKE` 转义的判断，并补 Oracle 模式回归测试，确保 `ora_*`、`_ora_*`、`dbms_*`、`utl_*` 不进入函数分母。
2. **函数分母分三档输出**：
   - `catalog_surface`：目录中所有可 SQL 调用函数名（保留作参考）；
   - `generator_targetable`：按生成器实际加载过滤（非变参、非伪类型签名、非 set-returning 白名单外、非显式安全/系统黑名单、聚合/窗口可生成）复算后的目标集合；
   - `explicit_matrix`：显式函数家族（如 `to_char`、Oracle 日期/正则函数）覆盖集合。
   主验收报告以 `generator_targetable + explicit_matrix` 为分母。
3. **Package 分母与成员签名**：
   - 以 `sys.pg_package.pkgsrc` 为唯一事实源；
   - 解析并记录 `FUNCTION`/`PROCEDURE`、参数方向、默认值、重载签名、返回类型；成员总数可同时按“名称”和“签名”统计；
   - 排除内部实现名（同上），不把 `dbms_*`/`utl_*` 底层函数混入普通函数覆盖率。

### 5.2 覆盖率维度与验收阈值

| 维度 | 统计口径 | 目标 |
|---|---|---|
| DDL/语法 | 可执行顶层语法产生式、函数/过程/package 相关家族 | 所有 live 家族至少 1 条 `ok` 或预期错误证据 |
| Function | `generator_targetable + explicit_matrix` 中已执行且结果为 `ok`（负向用例按预期错误计） | ≥ 90% 目标函数；无参/有参、聚合/窗口分别统计 |
| Function 重载/参数 | 每个目标函数的至少一种重载；参数类型/方向覆盖 | 关键函数覆盖多签名；所有参数方向与边界类型有独立用例 |
| Procedure | 独立过程、用户包过程、内置包过程的调用、OUT/IN OUT、副作用、异常、事务 | 正向行为 100% 通过；无未解释 `unexpected_error` |
| Package 生命周期 | spec/body 创建、替换、编译、删除、依赖失效（用户包）；12 个内置包 | 用户包全部场景通过；12/12 包至少 1 条验证路径 |
| 内置 package 成员 | 83 成员（targetable 82）按 A/B/C/D/E 分层 | A/B/C/D 层每个支持成员至少 1 条验证用例；E 层有负向/未支持记录；总成员覆盖 ≥ 90% 或未覆盖全部有明确原因 |
| 错误分类 | `unexpected_error`/`result_mismatch` | 0 个未归类；每个已知问题有最小复现和回归用例 |
| 差分 | 与 Oracle 21c 的共同子集 | 差异全部归类；无未解释的结果不一致 |
| 稳定性 | 固定 seed 重放 + 长时间 fuzz（≥ 60s，覆盖评测建议更长） | 无 coredump、无未处理连接断开、无超时导致的挂死 |

---

## 6. 分阶段实施计划

### Phase 0：测量与清单（先做，避免被错误分母带偏）

1. 修 `coverage_report.py` 的 Oracle `LIKE` 转义问题，补单元测试。
2. 在报告中加入 `generator_targetable` 口径；输出不可调用函数分类清单。
3. 从 `sys.pg_package.pkgsrc` 生成内置 package 成员清单，标注 A/B/C/D/E 安全等级和当前实现状态。
4. 生成基线报告：函数目标覆盖、12 包/83 成员（82 targetable）、缺失原因。

### Phase 1：确定性契约用例（L1）

1. 按第 3 节矩阵，为 Function/Procedure/Package 各建立固定用例文件，包含 SQL、夹具前置条件、期望结果/期望错误。
2. 在 IvorySQL Oracle 模式执行全部用例；对可差分用例在 Oracle 21c 执行并录制基线。
3. 先覆盖已发现的真实缺口：
   - `dbms_transaction.savepoint/rollback_savepoint` 顶层 `CALL`；
   - `dbms_output.get_lines` 使用 `TEXT[]`/`VARCHAR2[]`；
   - `utl_file` 临时目录文件链；
   - `dbms_lock` allocate/request/release/sleep(0)；
   - `dbms_session` context 清理；
   - `utl_raw` 只使用规范中存在的 `cast_to_raw`；
   - 用户 package 重载、OUT 参数、初始化块、替换体。

### Phase 2：生成器升级（L2）

1. `package_meta` 扩展：参数方向、默认值、重载签名、包内类型解析；新增单元测试。
2. 内置 package 调用器：从 `pkgsrc` 加载成员，按安全等级生成调用模板；A/B/C 类自动生成结果断言，D 类使用创建/清理模板，E 类过滤或归为预期错误。
3. 函数抽样：降低 parameterless 偏置，按函数名而非仅按返回类型抽样，增加对目标未覆盖函数的加权调度；保留递归深度/超时保护。
4. 过程与用户 package：从 `pre_test` 动态读取过程/包成员；生成 OUT/IN OUT 匿名块；加入异常与事务断言；修正 `dbms_application_info`/`get_time`/`cast_to_varchar2` 等不存在调用。
5. 所有生成家族补齐 `result_checked()` 或独立结果校验；负向测试显式输出期望错误类别。

### Phase 3：差分与随机回归（L3）

1. 固定 seed 矩阵在 IvorySQL Oracle 与 Oracle 21c 上运行；生成规范化结果 diff。
2. 每个差异最小化并确认可复现；按“生成器问题 / IvorySQL 兼容问题 / Oracle 差异 / 环境问题”分类。
3. 长时间运行（建议至少 60 秒，CI 可设短跑 + 夜间长跑）检查 coredump、超时、连接断开和覆盖率增长曲线。

### Phase 4：回归与门禁

1. 每个确认缺陷补最小回归用例，进入 `ctest` 或契约用例集。
2. 在 CI 中执行：构建、单元测试、L1 确定性契约、覆盖率报告、阈值检查。
3. 文档输出：测试矩阵、基线报告、未覆盖原因清单、已知差异清单。

---

## 7. 退出判定（Definition of Done）

- [ ] Oracle 模式函数分母不再包含 `ora_*`/`_ora_*`/`dbms_*`/`utl_*` 内部实现；
- [ ] 覆盖率报告同时给出 `catalog_surface`、`generator_targetable`、`explicit_matrix`，且能从报告直接列出目标缺失项；
- [ ] 所有 Function/Procedure/Package 正向契约用例通过；OUT/IN OUT、异常、事务回滚、替换/编译/删除均有覆盖；
- [ ] 12 个内置 package 全部有可执行测试路径；83 个成员中未覆盖项全部有明确原因，不再用“硬编码白名单 9 个包”作为完成标准；
- [ ] 所有生成器调用均来自实际目录/`pkgsrc` 元数据，不再生成规范中不存在的成员；
- [ ] 预期错误与生成器/数据库缺陷严格分离；无 coredump、无未解释结果不一致；
- [ ] 远端 IvorySQL Oracle 模式实跑通过，完整测试套件 0 失败，报告与设计文档同步更新。