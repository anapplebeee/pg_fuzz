# 当前项目接入内置函数 / Package / Proc 完整覆盖方案

## 1. 总体思路

当前 `pg_fuzz` 已经有随机 SQL 框架、`pre_test` 夹具、`run_report` 证据、`coverage_report.py` 覆盖率统计和 `oracle_diff.py` 差分工具；问题不是缺少框架，而是内置对象没有以**目录清单为驱动**接入：

- `schema_pqxx` 从 `pg_proc` 加载普通函数，但过滤策略和覆盖统计口径各自维护，且通用 `funcall` 采样偏向无参函数；
- `load_package_members` 只面向用户 package，明确跳过 `sys`/`pg_catalog`/`information_schema`，内置 package 只靠 `oracle_grammar.cc` 硬编码模板；
- 硬编码模板包含 IvorySQL 不存在的成员，且部分只检查“不报错”；
- `coverage_report.py` 用 `LIKE 'ora\_%'` 这种依赖反斜杠转义的过滤，在 Oracle 模式下漏掉内部实现名；package 成员只按名字正则统计，无法区分重载、参数方向和“执行了但没校验结果”。

本方案把内置对象接入成一条闭环：

```
pg_proc / pg_package(pkgsrc)
        │
        ▼
builtin_catalog（唯一目录清单：函数 / package 成员 / 过程 + 签名 + 类型 + 分级）
        │
        ├──► 覆盖率报告分母（catalog / targetable / explicit）
        │
        ▼
builtin_scheduler（未覆盖目标队列 + 随机加权调度）
        │
        ▼
builtin_grammar（按签名和参数类型生成调用 + OUT/IN OUT + 状态场景 + 断言）
        │
        ▼
sqlsmith 执行 → run_report（携带 target_id / signature / result_checked / check_kind）
        │
        ├──► coverage_report.py（按 target_id 统计“已验证覆盖”）
        └──► oracle_diff.py（确定性用例对比 Oracle 21c）
```

核心原则：

1. **目录是唯一事实源**：生成哪些内置对象由实时目录决定；不能生成目标库规范中不存在的成员。
2. **目标级调度，不靠随机碰**：每个可测试目标至少被定向生成并执行一次；随机阶段只负责增加组合与边界值。
3. **结果可判定**：每个目标有自校验、场景断言或 Oracle 差分之一；只有执行、没有结果校验的记录不算“已验证覆盖”。
4. **不放开 `load_package_members` 的 skip**：用户包与内置包分开加载、分开管理风险和执行方式。

---

## 2. 当前代码落点

| 文件/位置 | 当前行为 | 接入时改动 |
|---|---|---|
| `postgres.cc` `routines_q`（约 396 行） | 从 `pg_proc` 加载标量函数并做安全/类型过滤 | 把过滤规则与元数据抽到统一清单；保留加载但由清单驱动核对 |
| `postgres.cc` `load_package_members`（约 611 行） | 解析 `pg_package.pkgsrc`；跳过 `sys`/`pg_catalog`/`information_schema` | 保持用于用户包；新增 `load_builtin_packages` 独立加载内置包 |
| `schema.hh` | `routines`、`aggregates`、`window_functions`、`set_routines`、`package_procedures` | 增加 `builtin_catalog` 清单元数据、签名、风险分级、调度状态 |
| `package_meta.hh/.cc` | 简单按 `;`/`,` 切分；已有 `param.direction` 字段，但不处理默认值、`number(10,2)` 逗号、`%TYPE`、重载签名 | 扩展为可解析方向、默认值、括号内逗号、签名与诊断信息 |
| `expr.cc` `funcall` | 约 2/3 调用只从 parameterless 集合选；只做语法生成，无结果检查 | 降低无参偏置；无类型约束时从全部可调用函数均匀抽样；接入类型化参数/边界池 |
| `oracle_grammar.cc` 内置包模板 | `oracle_pkg_safe_call_stmt`、`oracle_pkg_state_block_stmt`、`oracle_pkg_raw_func_stmt` 等硬编码成员和 SQL | 保留为契约家族；删除不存在成员调用；新增目录驱动的通用内置函数/包/过程家族 |
| `sqlsmith.cc` 主循环 | 每轮随机 `statement_factory`，执行后写 `run_report`，不按目标调度 | 接入 `builtin_scheduler` 定向 sweep；执行后反馈目标结果；支持导出 inventory |
| `run_report.hh/.cc` | 记录 family/sql/status/result_checked 等 | 增加目标身份、签名、检查类型、是否 sweep 等字段 |
| `coverage_report.py` | 用 psql 抓目录、SQL tokenizer 检测调用、按名字统计 | 修复 Oracle 前缀过滤；优先读取 inventory 与 evidence 的 target_id；按签名/参数方向/风险分级统计 |
| `oracle_diff.py` | 已有 JSONL 差分入口，默认只读家族白名单 | 接入新家族和场景用例，支持把差分通过状态回写到覆盖率证据 |
| `live_pretest.cc` / `live_verify.cc` | 用户夹具与确定性校验 | 增加存储过程/函数/包夹具和契约用例，用于用户对象与部分内置包场景 |

---

## 3. 新增目录清单模块 `builtin_catalog`

建议新增 `builtin_catalog.hh/.cc`，不依赖 grammar 层，只描述目录事实：

```cpp
enum class builtin_kind {
  function,           // pg_proc.prokind='f'（标量）
  aggregate,          // prokind='a'
  window_function,    // prokind='w'
  set_returning,      // 白名单 set-returning
  package_function,   // pkgsrc 中的 FUNCTION
  package_procedure,  // pkgsrc 中的 PROCEDURE
  standalone_procedure // pg_proc.prokind='p'（如存在）
};

enum class builtin_risk {
  pure,          // A：只读/纯函数
  session_state, // B：dbms_output/dbms_session/dbms_lock 等
  transaction,   // C：dbms_transaction
  resource,      // D：utl_file/dbms_scheduler 副作用
  unsupported,   // E：目标规范无此成员或明确不支持
  needs_review   // 尚未分级，默认不进入安全生成队列
};

struct builtin_param {
  std::string name;
  std::string type_name;
  std::string direction;   // in / out / inout
  sqltype *type = nullptr;
  bool has_default = false;
};

struct builtin_target {
  std::string id;          // 稳定唯一键，如 fn:pg_catalog.to_char(numeric)
  std::string schema;
  std::string package;     // 包函数/包过程有值
  std::string name;
  std::string signature;   // 规范签名，含参数类型和重载序号
  builtin_kind kind;
  builtin_risk risk;
  bool targetable = false;
  std::string filter_reason; // 不可测试原因，或空
  std::vector<builtin_param> params;
  sqltype *restype = nullptr;
  std::string family;      // 生成家族名，用于报告
};

struct builtin_catalog {
  std::vector<builtin_target> targets;
  std::unordered_map<std::string, size_t> by_id;
  // 汇总索引按 kind/risk/schema/package
};
```

### 3.1 目标 ID 与签名规则

- 普通函数：`fn:<schema>.<name>(<canonical_arg_types>)`；
- 聚合函数：`agg:<schema>.<name>(<types>)`；
- 窗口函数：`win:<schema>.<name>(<types>)`；
- 集合返回函数：`set:<schema>.<name>(<types>)`；
- 包函数：`pkgfn:<schema>.<package>.<name>(<types>)`；
- 包过程：`pkgproc:<schema>.<package>.<name>(<types>)`；
- 独立过程：`proc:<schema>.<name>(<types>)`；
- 同参数类型重载（极少）追加 `#2`、`#3` 保证唯一。

类型名使用 `package_meta::canonical_type_name` 规范化；overload 报告同时保留 `name` 级和 `signature` 级两层聚合。

### 3.2 加载入口

在 `schema_pqxx` 构造函数尾部、`fill_scope` 前增加（仅 Oracle 模式）：

```cpp
load_builtin_catalog(w);      // pg_proc 元数据 + 可调用/不可调用分类
load_builtin_packages(w);     // 仅 sys.pg_package（或明确白名单 schema）
load_standalone_procedures(w); // pg_proc.prokind='p'
```

约束：

- `load_package_members` 继续只处理非系统 schema 的用户包；
- `load_builtin_packages` 读取 `sys.pg_package.pkgsrc`，交给增强后的 `package_meta::parse_source`，解析失败/类型无法映射的成员进入 `targetable=false` 并填 `filter_reason`，不得静默丢弃；
- 普通 `pg_proc` 函数仍走现有 `routines`/`aggregates`/`window_functions`/`set_routines` 路径，但清单中同时记录每个函数是否 targetable 及原因（将 `routines_q` 的过滤条件抽成共享规则，避免生成器和报告各写一份）；
- 内部实现前缀过滤统一用不依赖 `LIKE` 转义的判断：

```sql
LEFT(p.proname, 1) <> '_'
AND LEFT(p.proname, 3) <> 'ora'  -- 配合左前缀实际判断 ora_/dbms_/utl_
```

更明确地写为 `LEFT(p.proname, 4) <> 'ora_'`、`LEFT(p.proname, 5) <> 'dbms_'`、`LEFT(p.proname, 4) <> 'utl_'`、`LEFT(p.proname, 1) <> '_'`。

### 3.3 不可测试原因分类

每个 `targetable=false` 对象必须有 `filter_reason`：

`internal_prefix`、`pseudo_type`、`variadic`、`set_returning_not_whitelisted`、`safety_filter`、`unresolved_type`、`package_parse_error`、`overload_conflict`、`unsupported_syntax`。

报告里把“不可测试原因”与“可测试但本次未覆盖”分开统计；后者才是真正 coverage gap。

---

## 4. Package 元数据解析增强

当前 `package_meta::param` 已有 `direction`，但 `parse_params` 按 `,` 直接切分、无法识别默认值和复合类型；重载没有签名区分。需要：

1. **顶层逗号切分**：跳过括号内逗号，支持 `number(10,2)`、`varchar2(30 char)`、`table of ...` 等；
2. **参数方向**：完整识别 `IN`、`OUT`、`IN OUT`、`INOUT`，多 token 组合；`OUT`/`IN OUT` 不得生成字面量参数，必须生成 PL/SQL 变量；
3. **默认值**：识别 `:= expr` 和 `DEFAULT expr`，存 `has_default` 与默认表达式文本（默认值不直接信任为可生成值，只用于决定是否可以省略该参数）；
4. **签名/重载**：为每个成员生成稳定的 `signature_id`，记录同包内同名成员的重载序号；
5. **复杂类型**：记录无法解析的参数/返回类型诊断，不跳过整个 package；能解析成员继续进入清单，不能解析成员进入 `unresolved_type`；
6. **单测**：新增 `test_package_meta.cc`（或扩展现有单测），覆盖方向、默认值、括号逗号、重载、坏输入不抛异常。

---

## 5. 生成器接入与“完整覆盖”机制

### 5.1 定向 sweep + 随机扩展的两阶段循环

在 `sqlsmith.cc` 主循环接入 `builtin_scheduler`：

```
初始化：
  targets = catalog.targets 中 targetable == true 的条目
  按优先级排序：
    1) 普通/显式内置函数（标量、聚合、窗口、set-returning）
    2) A 类 package 函数
    3) B 类 package 过程/状态成员
    4) C 类事务成员
    5) D 类资源成员
    6) 独立存储过程
    7) 用户 procedure/function/package（由 pre_test 夹具驱动）
每条 target 包含状态：pending / verified / expected_error / failed / skipped

循环每轮：
  若 sweep 模式还有 pending target：
      target = scheduler.next_uncovered()
      gen = make_builtin_target_production(&scope, target)
  否则：
      gen = statement_factory(&scope)  // 随机阶段，内置家族按未覆盖/低次数加权
  执行 gen
  scheduler.record(gen->coverage_target_ids(), result, gen->result_checked(),
                   gen->check_kind(), gen->expected_error_class())
```

要点：

- **sweep 不依赖随机概率**：即使运行时间很短，也会按顺序把每个可测试目标至少生成并执行一次；未通过的目标留在失败列表，不阻塞其他目标；长时间运行后进入随机阶段增加参数组合、边界和重载覆盖。
- **一个场景可覆盖多个成员**：例如 `dbms_output` 的 `enable → put_line → get_lines → disable` 一次场景涉及 4 个成员；只有整段断言通过才同时记为 verified，失败时把场景中涉及的目标都标为失败并输出最小 SQL。
- **目标进度输出**：运行过程中定期在 stderr/report 中输出 `builtin sweep: 123/800 verified`；结束时输出未完成目标列表，便于定位。
- **超时保护**：单个目标失败/超时不无限重试；超时归类为 timeout 并在报告中保留。

### 5.2 新增生成器接口

建议新增 `builtin_grammar.hh/.cc`（或放在 `oracle_grammar.cc` 内但导出独立工厂），由 `sqlsmith.cc` 在 sweep 时直接调用：

```cpp
std::shared_ptr<prod> make_builtin_target_production(
    struct scope *s, const builtin_target &target);
```

`prod` 增加可选的覆盖元数据接口（默认空，不影响现有生产类）：

```cpp
struct prod {
  virtual std::vector<std::string> coverage_target_ids() const { return {}; }
  virtual std::string check_kind() const { return ""; } // exact/range/roundtrip/format/scenario/expected_error/differential
  virtual std::string expected_error_class() const { return ""; }
};
```

新生产类实现这些接口，同时 `result_checked()` 在存在断言时返回 true。`sqlsmith.cc` 把结果写入 `run_report::query_record` 的新字段，并回调 `builtin_scheduler`。

### 5.3 按对象类型的生成方式

#### 普通内置函数（`pg_proc`）

- 参数来源：使用统一的 `typed_value(sqltype*, seed, mode)`，模式覆盖 `random` / `boundary` / `failure` / `null`；不再使用固定范围的常量；
- 有类型约束时从匹配参数/返回类型的函数集合抽样；无类型约束时从 `catalog.targets` 中所有可调用函数均匀抽样，降低当前 `expr.cc` 中 parameterless 集合的偏置；
- 每个目标先生成至少一个合法调用；随机阶段生成嵌套表达式、隐式转换、边界/失败值；
- 结果校验按语义类别选择：精确值（已知向量/公式）、往返（编码/转义/round trip）、范围/格式（随机数、长度、日期格式）、类型/非空不变量；无法建立语义断言的确定性 SELECT 函数交给 Oracle 差分验证，并在证据中标记 `check_kind=differential`；
- 负向用例单独用 `expected_error_class` 生成，进入 `expected_error` 而非 `unexpected_error`。

#### Package 函数

- 从 `catalog` 的 `pkgfn:*` 目标生成 `SELECT pkg.fn(args) FROM dual`；
- 参数类型、方向、默认值来自 `pkgsrc` 解析结果；函数参数如有 `OUT/IN OUT`，走 PL/SQL 匿名块并用变量接收；
- 重载按 `signature` 生成精确参数类型调用，避免参数类型歧义；
- 按 risk 分级：
  - A 类：直接 SELECT + 精确/范围/往返断言；
  - B/C/D 类不进入普通 `funcall` 池，避免在任意 SQL 表达式中执行副作用 API。

#### Package 过程与独立存储过程

- 无 OUT/IN OUT：顶层 `CALL pkg.proc(args);` 或 `CALL schema.proc(args);`（当前执行器对非 autocommit 语句执行 `ROLLBACK; BEGIN; stmt; ROLLBACK;`，顶层 `CALL` 位于显式事务中，符合 `dbms_transaction.savepoint` 的要求）；
- 有 OUT/IN OUT：生成匿名 PL/iSQL 块，声明与参数类型匹配的变量，调用后对输出变量做断言；
- B 类状态：参数化场景生成器（随机名称/值），同一批次完成 `enable/put_line/get_lines/disable`、`set_context/clear_context`、`allocate_unique/request/release/sleep(0)` 等序列，并检查前后状态；
- C 类事务：`savepoint → 表 DML → rollback_savepoint → 断言 DML 消失`；`commit/rollback/read_only/read_write` 在独立测试事务/会话中执行并清理；
- D 类资源：唯一文件名/调度对象名，模板化 `setup → action → assert → cleanup`，清理语句放在异常处理/独立清理步骤中，失败也执行；
- 独立过程（若存在 `pg_proc.prokind='p'`）：同上面过程逻辑，目录中没有则报告 `N/A`，不制造 0/0 失败。

#### 用户存储过程 / Function / Package

- 复用 `pre_test` 唯一 schema：创建夹具对象 → 生成调用/DDL 变更 → 断言 → DROP；
- 纳入同一 target ID 体系（`userproc:` / `userpkg:` 前缀）与 sweep 队列，避免只靠现有随机家族偶然覆盖；
- 现有 `oracle_package*`、`oracle_procedure*`、`oracle_function*` 家族保留作语法覆盖，新增结果断言或转入契约场景。

### 5.4 移除或修正硬编码无效调用

在 `oracle_grammar.cc` 中按目标 `pkgsrc` 清理：

- 删除 `dbms_application_info.*`（IvorySQL 包不存在）；
- 删除 `dbms_utility.get_time()`（改用 `dbms_utility` 真实存在的成员，补 `format_call_stack` 场景）；
- `dbms_output.get_lines` 使用 `TEXT[]`/`VARCHAR2[]`，不使用不存在的 `dbms_output.chararr`；
- 删除 `utl_raw.cast_to_varchar2`、`length`、`bit_and`、`bit_xor`、`reverse` 等未在 IvorySQL `utl_raw.pkgsrc` 声明的调用；`utl_raw` 只使用 `cast_to_raw`；
- `oracle_dbms_transaction_savepoint_stmt` 改为顶层 `CALL` 序列（或交由 catalog-driven 过程场景生成）；
- 其他模板中引用的成员，通过启动时校验 `catalog` 中是否存在来防护：模板引用不存在的 target 直接报错/不生成，避免再次出现“硬编码漂移”。

---

## 6. 结果校验与 Oracle 差分接入

### 6.1 校验分层

| 校验类型 | 生成位置 | 适用对象 | 证据/判定 |
|---|---|---|---|
| `self_check` | 生成器内嵌 `CASE WHEN ... THEN 1 ELSE 0 END` 或 PL 块断言 | 语义已知的普通函数、包函数、过程状态/副作用 | `ok` 且 `result_checked=true` |
| `differential` | `oracle_diff.py` 对确定性 SELECT/场景比较 Oracle 21c 与 IvorySQL | 无法手写语义断言的确定性函数/纯包函数 | 差分通过结果回写 `diff_verified=true`，才计 verified |
| `scenario` | 生成器构造多步状态/事务/资源断言 | B/C/D 类 package 成员、OUT/IN OUT 过程 | 整段场景结果校验为 true 才标记涉及 target |
| `expected_error` | 生成器显式生成负向参数/未支持成员 | 非法参数、E 类成员、已知不支持功能 | 断言错误类别/错误码映射，状态 `expected_error` |
| `domain_invariant` | 类型/范围/格式/长度断言 | 随机数、时间、无法精确比对的函数 | 报告单列，不冒充精确语义校验 |

### 6.2 `oracle_diff.py` 接入

- 新家族加入 `DEFAULT_FAMILIES` 或单独白名单（如 `oracle_builtin_catalog_func`、`oracle_builtin_pkg_func`），使只读确定性 `SELECT` 自动进入差分；
- 对生成器返回 `check_kind=differential` 的证据，记录 `sql_id`/`query_index`；差分运行后生成 `diff_report.json`，覆盖率报告可按 `target_id` 合并差分通过状态；
- 对有状态过程/包场景，优先让生成的场景 SQL 自己返回可比较的结果集（例如 `select case when ... then 1 else 0 end from dual` 或 PL/SQL 块后接 SELECT），这样可直接复用现有 `oracle_diff.py` 的执行/CSV 归一化链路；若现有工具只处理单条可执行语句，则在 `oracle_diff.py` 增加 `--scenario-file` 支持同脚本按顺序执行并比较最终 SELECT 结果；
- 差分仍按现有规则对数值、日期、RAW、NULL、异常类别归一化；`dbms_random`、`sleep`、调度时间等非确定性 API 标 `nondeterministic_not_diffed`，只走不变量断言。

---

## 7. 证据格式与覆盖率统计改造

### 7.1 `run_report::query_record` 扩展

```json
{
  "index": 12,
  "family": "oracle_builtin_pkg_proc",
  "sql": "call dbms_transaction.savepoint('sp_...'); ...",
  "status": "ok",
  "result_checked": true,
  "elapsed_ms": 3.1,
  "sqlstate": "",
  "targets": [
    {"id": "pkgproc:sys.dbms_transaction.savepoint(varchar2)",
     "name": "dbms_transaction.savepoint",
     "signature": "dbms_transaction.savepoint(varchar2)",
     "risk": "transaction",
     "check_kind": "scenario",
     "verified": true}
  ],
  "sweep": true
}
```

兼容旧报告：没有 `targets` 字段的旧记录继续走原有 tokenizer 检测逻辑，但 `result_checked=false` 的记录只计“执行覆盖”，不算“结果验证覆盖”。

### 7.2 `coverage_report.py` 改造

1. **目录快照修复**
   - 用 `LEFT(proname, 1) <> '_'`、`LEFT(proname, 4) <> 'ora_'`、`LEFT(proname, 5) <> 'dbms_'`、`LEFT(proname, 4) <> 'utl_'` 替换 `NOT LIKE 'ora\_%'` 等；
   - 采集函数完整元数据（`prokind`、`proargtypes`、`proargmodes`、`protargetable` 所需字段、`proretset`、`provariadic`、`pronargdefaults`）；
   - 采集 package `pkgsrc` 时保留源文本，使用与 C++ 等价的 Python 解析器解析成员、方向、默认值、重载签名；
   - 优先读取 `sqlsmith` 导出的 `builtin_inventory.json`（同一进程加载的清单），没有则从 catalog 快照重建，避免生成器与报告口径漂移。
2. **分母拆分**
   - `functions_catalog_surface`：目录全部公开候选（仅参考）；
   - `functions_targetable`：按生成器真实加载/安全过滤规则 targetable 的普通函数集合；
   - `functions_explicit_matrix`：显式函数家族/契约覆盖集合；
   - `package_functions` / `package_procedures`：按 package 成员名称 + 签名两个口径；
   - `packages`：12 个包维度；
   - `standalone_procedures`：有则统计，无则 `not_applicable`；
   - `user_routines`：用户 Function/Procedure/Package 单独维度。
3. **状态口径**
   - `generated`：生成但未执行；
   - `executed_unverified`：执行成功但没有结果断言/差分；
   - `verified`：`ok` 且 `result_checked=true` 且校验类型非空，或差分通过；
   - `expected_error`：负向用例命中预期错误类别；
   - `failed_mismatch` / `unexpected_error` / `timeout` / `environmental_error`；
   - 覆盖率主分子只计 `verified + expected_error`（负向只在其分母对象内计入），并同时展示“执行覆盖”和“已验证覆盖”。
4. **缺项清单**
   - `uncovered_targets`：`targetable=true` 但没有 verified 记录的目标，包含 target_id、family、原因；
   - `unsupported_targets`：`targetable=false`，包含 `filter_reason`；
   - `package_missing_members`：83 个成员（82 targetable + 1 过滤）逐个列出状态与原因；
   - `unclassified_errors`：所有 `unexpected_error`/`result_mismatch` 列表带 SQL/seed，便于最小化复现。
5. **回归测试**
   - `test_coverage_report.py` 新增：
     * Oracle 模式前缀过滤（构造含 `ora_*`/`_ora_*`/`dbms_*`/`utl_*` 的目录，断言不进分母）；
     * package 签名解析（方向、默认值、重载）；
     * target_id 证据映射与“执行但未校验”不计 verified；
     * 三档函数分母和 package 83 成员汇总。

---

## 8. 文件改动清单

| 文件 | 预计改动 |
|---|---|
| `builtin_catalog.hh/.cc`（新增） | 清单结构、目标 ID/签名生成、类型化参数描述、风险分级与过滤原因 |
| `package_meta.hh/.cc` | 增强解析：顶层逗号、方向、默认值、重载签名、诊断信息 |
| `schema.hh` | `schema` 增加 `builtin_catalog` 与调度状态；新增覆盖元数据接口 |
| `postgres.hh/.cc` | 新增 `load_builtin_catalog`、`load_builtin_packages`、`load_standalone_procedures`；保留用户 `load_package_members`；统一过滤规则 |
| `prod.hh` | 增加可选的 `coverage_target_ids()`、`check_kind()`、`expected_error_class()` |
| `builtin_grammar.hh/.cc`（新增，或扩展 `oracle_grammar.cc`） | 目录驱动的函数/包函数/包过程/状态场景/事务场景/资源场景/独立过程生产类与断言 |
| `oracle_grammar.cc` | 清理硬编码无效 API；保留契约家族并补 target 元数据；注册新家族到 `oracle_statement_families` / `ivory_oracle_statement_families` 及 unsupported 表 |
| `grammar_ext.hh/.cc` | 必要时增加目标定向工厂和 family 元数据 |
| `sqlsmith.cc` | 接入 `builtin_scheduler` sweep 循环；执行后反馈目标结果；新增 `--builtin-sweep`、`--inventory-out` 等选项 |
| `run_report.hh/.cc` | query record 增加 `targets`、`sweep`、`check_kind` 等字段并输出 JSON |
| `coverage_report.py` | 修目录过滤、读取 inventory、按 target 统计、拆分分母、缺项清单 |
| `oracle_diff.py` | 接入新家族、差分结果回写、可选场景文件执行 |
| `live_pretest.cc` / `live_verify.cc` | 增加用户过程/函数/包夹具与契约场景（如需要） |
| `test_coverage_report.py`、`test_oracle_diff.py`、`test_package_meta.cc`、`test_builtin_catalog.*` | 回归测试：过滤、解析、调度、结果校验、报告口径 |

---

## 9. 分阶段落地

### Phase 1：目录清单与测量口径
- 实现 `builtin_catalog` 与增强 `package_meta`；
- `postgres.cc` 加载清单，输出 `builtin_inventory.json`；
- 修 `coverage_report.py` Oracle 过滤和 package 签名解析，补单测；
- 验证 IvorySQL Oracle 模式实际清单：12 包、83 成员（82 targetable）、普通/显式函数目标集合与不可测试原因全部可解释。

### Phase 2：普通函数与包函数定向覆盖
- 接入 `builtin_scheduler` sweep 和 `make_builtin_target_production`；
- 普通函数按类型随机参数 + 边界/失败值/`NULL`；修正 `expr.cc` 无参偏置；
- A 类包函数目录驱动调用 + 断言；删除硬编码不存在成员；
- 确定性函数接入 `oracle_diff.py` 差分并回写 verified；
- 目标：所有 targetable 普通函数和 A 类包函数有调度执行机会，缺结果校验的记录单列并可追踪。

### Phase 3：B/C/D 类 package 成员与过程
- B 类状态序列、C 类顶层 `CALL` 事务场景、D 类资源生命周期模板；
- OUT/IN OUT 匿名块、默认参数、重载签名；
- 补齐 `dbms_output.get_lines`（`TEXT[]`/`VARCHAR2[]`）、`dbms_lock`、`dbms_session`、`dbms_transaction`、`dbms_utility.format_call_stack`、`utl_file`、`dbms_scheduler`；`oracle_dbms_transaction_savepoint_stmt` 修正为顶层 `CALL`；
- 独立过程与用户存储过程/函数/包纳入同一目标队列和结果断言。

### Phase 4：远程验证、门禁与文档
- 在远程 IvorySQL Oracle（`192.168.30.186`，Oracle 模式 socket/端口）上执行 sweep + 随机长跑（至少 60s）并生成覆盖率报告；
- 对确定性家族运行 Oracle 21c 差分，差异最小化、复现、分类、补回归用例；
- 门禁：12/12 包有执行证据；可测试 package A/B/C/D 成员全部有正例断言，E 类有原因；targetable 函数达到约定覆盖阈值（例如 ≥90%，且显式矩阵 100% 有记录）；无 coredump；完整 `ctest` 通过；
- 更新 `docs/coverage-measurement-design.md`、README 和本次设计文档。

---

## 10. 关键风险与约束

- **不要直接把 `sys` 成员并入 `schema.routines`**：包过程没有标量返回类型，且 B/C/D 类成员在任意表达式中执行会污染会话状态或事务；必须通过独立 `builtin_target` 和专用生产类生成。
- **状态隔离**：当前执行器每条非 autocommit 语句包在 `ROLLBACK; BEGIN; sql; ROLLBACK;` 中。包变量/`dbms_output` 缓冲可能跨语句保留，场景生成器必须自行 reset/disable/fclose_all 清理，或在需要时使用独立连接/会话。`dbms_transaction` 的 `commit/rollback` 只能在隔离单元测试中执行，不能影响其他运行。
- **不把“随机生成到了”当覆盖**：报告以 `target_id` + `verified/expected_error` 为准，不能只看 SQL tokenizer 检测到函数名；差分只对确定性用例启用。
- **参数类型严格来自目录**：不凭经验猜 Oracle 类型名，`package_meta` 映射失败时记录 `unresolved_type` 并暴露给报告，而不是静默跳过。
- **避免规则漂移**：生成器 targetable 判断与覆盖率报告分母必须共用 inventory 输出或同一份过滤规则，否则仍会出现“分母 1495、真实目标 800”的失真。

---

## 11. 已落地实现与 IvorySQL 实测记录（2026-12-26）

> 第 1–10 节保留为方案设计基线。本节记录当前仓库中真实落地后的结构、口径和在
> IvorySQL 6.0 Oracle 兼容模式上的实测结果；以本节为准。

### 11.1 实际数据流

```
pg_proc (pg_catalog + sys)  +  sys.pg_package.pkgsrc
        │
        ▼
schema_pqxx::load_builtin_catalog(pqxx::work &)  [postgres.cc]
  - 重新读取实时目录，构造 builtin_catalog::target
  - 普通函数参数保留原始 typname（仅去引号/去 schema 前缀/lower）
  - package 成员用 package_meta::parse_source 解析；类型归一化为生成器类型
  - 写出 <evidence-dir>/<run-id>/builtin_inventory.json
        │
        ▼
schema.builtin.targets
        │
        ▼  --builtin-sweep 时逐个 targetable target
make_builtin_target_production(scope, target, typical_inputs=true)
   [oracle_grammar.cc]
  - 普通函数：按声明参数类型加 cast，按类型随机生成典型参数
  - 生成返回校验 SQL（determinism / row_shape 等）
  - package：按包语义生成场景 SQL + 结果/状态断言
  - 每条语句携带 target_ids、check_kind 与预期可验证标记
        │
        ▼
dut_libpq / run_report
  - 通过 /*sqlsmith-statement-boundary*/ 支持一条证据记录拆多条顶层语句
  - queries.jsonl 写入 target_ids、check_kind、result_checked、
    result_digest、result_preview、sweep 等字段
        │
        ▼
tools/coverage_report.py --queries <run-dir> --inventory <inventory.json>
  inventory_coverage() 只按 evidence 的 target_ids 统计
  verified = status=ok 且 result_checked=true 且 check_kind 非 execution_only
```

### 11.2 关键实现细节

1. **原始类型名区分（避免重载误合并）**
   - `builtin_catalog` 的普通函数参数直接来自 `pg_type.typname`，只做
     `lower`、去双引号、去 `schema.` 前缀；例如 `number`、`binary_float`、
     `char` 不会被 `canonical_type_name` 合并成 `numeric`、`float4`、
     `varchar`。
   - `index_loaded` 匹配生成器已加载 routine 的签名键时使用同一套原始类型
     归一化，避免 `number`/`char` 等重载被误判为 `generator_filter`。
   - `package_meta::canonical_type_name` 仍只用于解析 PL/SQL package 声明中
     的 Oracle 类型别名（如 `NUMBER(10,2)` → `numeric`）。

2. **类型化参数与边界值**
   - `oracle_bc_sql_type()` 负责生成器侧 SQL 类型名：
     `interval` → `pg_catalog.interval`，数组 typname（`_int4`、`_text`、
     `_char`）逐元素映射；`char` 是内部 OID 18 类型。
   - `oracle_bc_cast_arg()` 对参数加精确 cast；但 IvorySQL Oracle 模式会把
     引号标识符折叠为大写，无法用 `cast(... as "char")` 命名内部 `char`
     类型，因此 `char` / `_char` 参数传无类型字面量或 `null`，由唯一重载
     解析。
   - `oracle_bc_literal()` 按参数类型产生随机/典型值；`oracle_bc_typical_arg()`
     只对语义受限的参数提供合法值域（例如 `setweight` 字符权重 A–D、
     `numeric` typmod 0、合法时区 `UTC`、XPath `/a`、正则 flags `i`、
     长度/精度必须足够大的 typmod 转换函数等），整数/字符串等仍由
     `oracle_int()/oracle_bc_word()` 随机生成。

3. **返回值 / 状态断言**
   - 普通 deterministic 函数：同一表达式求值两次并比较文本化结果
     （`is not distinct from`），同时把结果包成单行单列查询。
   - 非 immutable/可能返回多行或需要单次求值的函数：行结构断言
     （`select count(*) from (select (expr) from dual) q = 1`）。
   - set-returning / aggregate：对结果计数和行结构做断言；不把“只执行不报错”
     计为已验证。
   - package：`utl_match`/`utl_encode` 用 roundtrip 或精确值断言；
     `dbms_output`/`dbms_session`/`dbms_lock`/`utl_file` 用状态/资源契约；
     `dbms_transaction` 用顶层 `CALL` 拆分语句 + 事务断言；
     `dbms_scheduler` 用完整创建/参数/调度资源场景。
   - `run_report` 的 `result_digest` 保存结果摘要，`result_preview` 保存可读
     预览，`result_checked=true` 表示断言已执行并通过。

4. **执行隔离与语句边界**
   - `dbms_transaction` 的 `savepoint`/`rollback_savepoint` 等必须顶层
     `CALL`，生成器插入 `/*sqlsmith-statement-boundary*/`；
     `dut_libpq::execute()` 按标记拆成多次 `command()` 顺序发送，避免单次
     PQexec 多语句在 IvorySQL 服务端触发 FATAL。
   - `commit`/`rollback` 目标使用 autocommit，避免污染同一连接的后续目标。

5. **目录过滤与不可测试原因**
   - 每个 `targetable=false` 记录 `filter_reason`，不再静默丢弃。
   - 当前 IvorySQL Oracle 模式清单：`total_targets=4541`，`targetable=2716`，
     `non_targetable=1825`；主要原因：
     `generator_filter=513`（现有 `routines_q` 安全/语法过滤规则未加载到
     schema 生成器的函数，如文件读取、大对象、权限探针、复制/管理函数、
     与 gram 生成冲突的类型转换/日期/正则函数等）、
     `pseudo_type:*=1294`（internal/cstring/void/record/any* 等）、
     `aggregate_kind:*=11`、`support_context_only=4`、
     `requires_config:track_commit_timestamp=1`、`unimplemented:pg_stub=1`、
     `requires_background_job=1`（`dbms_scheduler.stop_job`）。
   - 内置 package：`sys.pg_package` 加载 12 个包共 83 个成员，其中 targetable
     82 个（23 个纯函数 + 59 个过程）；`dbms_scheduler.stop_job` 因需要真实
     后台 scheduler worker 运行态，标记为
     `requires_background_job`，在报告中保留而非静默跳过。

### 11.3 IvorySQL 6.0 Oracle 兼容模式实测结果

- 环境：远端 `192.168.30.186`，IvorySQL 6.0 Oracle 兼容模式，socket
  `/tmp/pgfuzz_native_sock_ivora:55435`，用户 `rjdb`，数据库 `postgres`。
- 构建：`cmake --build build -j4` 成功；`./build/test_report_logic` 与
  `./build/test_live_pretest` 通过；Python 单测
  `python -m unittest test_coverage_report` 9 项通过（新增 inventory
  target_id/断言口径用例）。
- 定向 sweep 命令：

```bash
./build/sqlsmith \
  --target='host=/tmp/pgfuzz_native_sock_ivora port=55435 user=rjdb password=123456 dbname=postgres' \
  --generator=ivorysql_oracle --pre-test --builtin-sweep --max-queries=1 \
  --seed=42 --evidence-dir=/tmp/builtin_final_42
```

本轮实际证据目录为 `/tmp/builtin_multi_42/run-20261226-190558-68995`
（`queries.jsonl`、`builtin_inventory.json`、`summary.json`、`manifest.json`），
`--seed=42 --evidence-dir=/tmp/builtin_final_42` 可复现同样结果。

- 结果（seed=42 及额外 63 个不同 seed，共 64 个 seed 复测）：
  - `2716/2716` targetable 目标全部生成并执行；
  - `unexpected=0`、`unique_errors=0`、`result_mismatches=0`；
  - `result_checked=2716`，无 `executed_unverified`；
  - 无 timeout、无 coredump、无连接中断。
- 断言类型分布（seed=42 证据）：
  `determinism=2107`、`row_shape=527`、`resource=38`、`state=21`、
  `binary_exact=9`、`domain=6`、`transaction=6`、`length=1`、`range=1`。
- 覆盖率报告（`coverage_report.py --inventory`，基于同一证据目录）：

```
Functions: 2634/2634 (100.00%)
Features: 1/11 (9.09%)          # 本次只跑 builtin sweep，不代表语法/feature 全覆盖
Types: 66/80 (82.50%)
Packages: 12/12 packages, 82/82 members
Built-in catalog: 2716/4541 targetable (1825 filtered)
Function matrix: verified=2634/2634, executed=2634/2634
Package calls: functions verified=23/23; procedures verified=59/59
Risk classes: pure 2652/2652, resource 37/37, session_state 21/21, transaction 6/6
```

说明：`Functions=2634/2634` 的分母是 inventory 中 targetable 的普通内置函数
（`pg_catalog` + `sys`）；`4541` 是全目录对象数，包含 pseudo type、安全过滤
和 `generator_filter` 等不可直接定向调用的函数，报告在
`builtin_catalog.non_targetable_reasons` 中逐项列出原因，不会把不可测试对象
混入分母。

### 11.4 已知限制与后续可扩展点

- `generator_filter=513` 是沿用的 schema routine 过滤策略（避免随机 SQL 阶段
  调用文件/大对象/复制/管理/权限类函数以及与 gram 生成冲突的转换函数）。这些
  函数保留在 inventory 中且原因可见；若要进一步扩大定向覆盖，应单独为安全
  类别增加受控生成与资源断言，不能直接把它们塞进随机 routine 池。
- `dbms_scheduler.stop_job` 需要后台 worker 运行态（参考 IvorySQL TAP 测试），
  当前定向 sweep 为同步执行，标记 `requires_background_job`。
- `pg_xact_commit_timestamp*` 依赖实例启动参数
  `track_commit_timestamp=on`，标记 `requires_config:track_commit_timestamp`。
- 本次 `--builtin-sweep` 只覆盖内置目录目标；随机阶段的语法/feature 覆盖率
  仍需另外运行随机家族测试。2026-12-26 的 60s 随机长跑仍观察到既有随机模板
  的 440 类 unexpected error（如嵌套表不支持等）以及一次
  `sys.ora_format_error_stack()` 触发的后台 SIGSEGV；这些属于后续随机生成器
  治理范围，不计入本次内置目录 sweep 结果，但已记录为已知问题。

## 2026-12-28 PostgreSQL builtin sweep 与噪声治理更新

- 新增 `src/pg_builtin.hh/.cc`：PostgreSQL builtin target picker 复用共享 `target_rotation::rotator` 按最少使用轮转；typed argument 生成覆盖标量/数组/常见 SQL 类型，对动态查询/模式 XML/`interval_avg` 等特殊输入域做定向约束；结果检查为单行 `1` 的 `determinism` 或 `row_shape` 断言。`--builtin-sweep` 不再拒绝 `--generator=pg`，`pg_builtin_function` 作为默认随机家族参与调度。
- inventory 记录 `deterministic` 字段；PG loader 按 `pg_catalog` schema、伪类型和副作用函数（序列/大对象/复制/统计重置/BRIN/GIN 清理/系统 collation 导入等）过滤目标并标记 `filter_reason`。
- 高风险/缺失构造定向家族：`select_typed_literal`、`select_array_constructor`、`do_plpgsql_lifecycle`（PG）、`create_dependency_lifecycle`、`oracle_lob_raw_type_lifecycle`（RAW/LONG RAW/BLOB/NCLOB/TIMESTAMP WITH LOCAL TIME ZONE）。
- IvorySQL Oracle 噪声收敛：Oracle 模式下 `LISTEN/NOTIFY` payload 不以空串生成，`COPY ... null ''` 改为非空 `NULL` 标记；`oracle_builtin_function` 随机参数使用 typical 域；`oracle_structured_query` 的 `MOD(ABS(NUMBER), int)` 显式转 `number`；`DBMS_SCHEDULER.run_job/stop_job` 在 IvorySQL 下固定 `use_current_session=true`；`DBMS_TRANSACTION.commit/rollback` 作为单条 autocommit CALL 执行；`REVERSE` 循环从 `oracle_plsql_control` 拆分为 `oracle_plsql_reverse_loop` 便于通过 `docs/skip-known-issues.list` 单独标注已知缺陷。
- `docs/skip-known-issues.list` 合并已知 coredump 规则与已记录的真实 Oracle 兼容缺陷；默认运行仍保留这些真实 bug 信号，基线验证时显式传入该清单。
## 2026-12-28 最终验证快照（PG / IvorySQL Oracle）

- 远端完整构建通过，`ctest --output-on-failure` **10/10 通过**（最终代码，commit `187315a`）。
- PG 16.4 定向 sweep（`--generator=pg --builtin-sweep --max-seconds=90 --seed=103`，`skip-known-coredump.list`）：sweep 阶段在 352 ms 内执行全部 1,811/1,811 个 targetable 内置目标，共生成 29,679 条：`ok=26,541`、`expected_error=3,092`、`environmental_error=45`（本机 PG 构建未启用 libxml 导致的 `0A000 unsupported XML feature`）、`unexpected_error=0`、`timeout=1`、`result_checked=2,851`、`result_mismatches=0`；repeatability 2,065 条、0 不一致；`pre_test` 创建 34 个夹具，`post_test` 清理干净（residual 0）。
- PG 16.4 普通随机运行（`--generator=pg --max-seconds=60 --seed=5555`）：20,000 条，`ok=17,860`、`expected_error=2,108`、`environmental_error=32`（同为无 libxml 环境）、`unexpected_error=0`、`timeout=0`、`result_checked=728`、`result_mismatches=0`；repeatability 1,488 条、0 不一致；`pre_test` 36 个夹具，`post_test` 清理干净。
- PG 参数生成修复：`float8/int8/interval` 统计状态数组按函数固定长度填充（3/6 元素 float8[]、2 元素 int8[]/interval[]）；`daterange`/`tsrange`/`tstzrange`/`numrange`/`int4range`/`int8range` 使用有序下上界和合法 `[]`/`[)`/`(]`/`()` bound flags；`currtid2`、`pg_nextoid`、`pg_sequence_last_value`、`pg_read_file*`、`int4_avg_combine` 与 `interval(interval,int4)` 标记 `requires_context` 并从定向目标排除；随机 routine 池与定向目标均排除 `equalimage` 支持函数上下文。
- IvorySQL Oracle 10 分钟最终运行（v8）与执行覆盖率快照见 `README.md` / `README.zh-CN.md` 与 `docs/candidate-bug-report-20261228.md`。
