# 覆盖率测量设计文档

> 适用代码：`coverage_report.py`、`test_coverage_report.py`、`grammar_ext.cc::dump_grammar_coverage`
> 报告格式：`sqlsmith-coverage-report-v2`
> 目录快照格式：`sqlsmith-catalog-snapshot-v1`

**v2 口径（优先于本文 v1 历史示例）**：明确要求每份执行证据的 `executed=true`。词法 `covered` 是该对象/结构在成功 SQL 中出现，不证明条件分支实际执行或对应函数结果正确。报告分列 `executed_records`、`executed_ok_records`、`checked_records`、`matched_records`、`independent_host_relation_pass_records`；`verified_records` 仅为最后一项的兼容字段，目前限 NoREC/TLP host 计数关系。精确 target ID 也是生成时意图，非已解析 overload；其执行、检查、匹配分别统计，当前无逐签名独立语义归因，`verified_target_ids=null`、`independent_target_verification=NOT_MEASURED`。缺少显式执行标志的旧记录不计真实执行。openGauss coverage_report 的专用 catalog/probe 支持仍待补（静态 manifest 已支持）。

## 1. 背景：为什么旧的覆盖率口径不成立

`sqlsmith --grammar-coverage`（格式 `sqlsmith-grammar-coverage-v3`）回答的是：

> 生成器注册表里声明了哪些语句家族，这些家族的 `grammar_rule` 是否出现在内置的 `gram.y` 语句产生式清单里？

它没有读取任何生成或执行的 SQL，因此：

- `supported_statement_productions` / `live_emittable_statement_productions` 只是“注册表与静态语法清单的映射数量”；
- 无法回答某个家族是否真的生成过合法语句、是否在目标数据库执行成功；
- 没有函数、类型、package 的权威分母；
- 没有 `status=ok` 的执行证据，也没有“已覆盖 / 缺失”清单。

为避免误用，静态 JSON 现在显式包含：

```json
"coverage_semantics": {
  "kind": "static_registry_manifest",
  "runtime_measured": false
}
```

真正基于执行证据的覆盖率由 `coverage_report.py` 测量。它保留 `--grammar-coverage` 作为**清单来源**，而不是覆盖率结果。

## 2. 目标与边界

### 2.1 目标

针对 `pg` 与 `ivorysql_oracle` 两个方言生成器，分别测量五个维度的覆盖率：

| 维度 | 回答的问题 |
| --- | --- |
| 语法 grammar | 哪些顶层语句产生式/语句家族/常用子句结构在成功执行的 SQL 中真的出现过？ |
| 函数 functions | 成功 SQL 中出现的函数，或有执行证据的生成目标签名；逐函数实际调用及独立正确性尚未证明。 |
| 功能 features | 生成器 manifest 中的哪些功能分组有成功执行的家族？ |
| package packages | IvorySQL Oracle 模式下成功 SQL 中出现的 package 成员或显式目标ID；实际成员解析与结果独立归因另计。 |
| 类型 types | 目标数据库目录中的哪些类型在真实类型上下文中被使用过？ |

所有维度都给出：分母、已覆盖数、覆盖率、已覆盖项、缺失项，以及 `accepted_*` 对照档。

### 2.2 边界

- 不把静态注册表数字包装成执行覆盖率；清单与证据严格分离。
- 不从注释、字符串字面量、quoted literal 中提取函数/类型/package 名。
- 函数按“名称级”统计（重载合并）；不解析运行时 `search_path` 以区分同名函数的具体 OID。
- 类型只在明确的类型上下文中识别，不把列名或普通标识符误认为类型。
- `status=ok` 代表：语句执行成功，且对带结果自校验的家族通过了自校验；它不等价于完整语义证明。
- PostgreSQL 没有 Oracle package 概念，因此 `pg` 方言的 package 维度明确返回 `supported=false`、分母为 0。

## 3. 总体架构与数据流

```mermaid
flowchart LR
    Q["queries.jsonl 执行证据<br/>（可多个文件/运行目录）"] --> A["coverage_report.py"]
    M["--grammar-coverage<br/>静态家族/产生式清单"] --> A
    S["目录快照 catalog JSON<br/>（--psql/--target 实时采集<br/>或 --catalog-snapshot 离线载入）"] --> A

    A --> T["SQL 词法分析器<br/>去注释/字符串，保留标识符与类型上下文"]
    T --> D1["语法维度统计"]
    T --> D2["函数调用识别"]
    T --> D3["package 成员调用识别"]
    T --> D4["类型上下文识别"]

    M --> D1
    M --> D5["功能 feature 统计"]
    S --> D2
    S --> D3
    S --> D4

    D1 --> R["coverage JSON 报告<br/>summary + dimensions + missing 清单"]
    D2 --> R
    D3 --> R
    D4 --> R
    D5 --> R
    R --> C["控制台摘要"]
```

三类输入缺一不可：

1. **证据**：`queries.jsonl`，来自真实运行或 `--evidence-dir`；每条记录包含 `family / status / sql` 等字段。
2. **清单**：`--sqlsmith <binary>` 实时执行 `--grammar-coverage`，或 `--manifest <json>` 读取保存的清单。
3. **目录**：从目标数据库实时查询 `pg_proc`、`pg_type`、`pg_package`（Oracle 模式）生成快照，或复用 `--catalog-snapshot`。

## 4. 统一证据分级与统计语义

### 4.1 记录状态分层

| 层级 | 包含的 `status` | 用途 |
| --- | --- | --- |
| `executed_ok`（词法主口径） | `ok` 且 `executed=true` | 成功 SQL 中出现的项目，不代表独立语义正确 |
| `accepted`（对照口径） | `ok`、`expected_error`、`result_mismatch` | 观察被数据库接受并进入执行/求值阶段的 SQL；不能替代主口径 |
| 不纳入 | `unexpected_error`、`skipped`、`timeout`、`environmental_error`、`broken_connection` 等 | 避免把语法不支持、连接异常、环境问题误算成覆盖 |

### 4.2 维度结果统一结构

对任意维度或任意 scope：

```json
{
  "covered": 120,
  "denominator": 120,
  "rate": 1.0,
  "accepted_covered": 120,
  "accepted_rate": 1.0
}
```

- `rate` / `accepted_rate`：分母为 0 时输出 `null`，不伪造 100%。
- `missing`：主口径未覆盖的显式清单。
- `accepted_missing`：对照口径仍未覆盖的清单。
- 所有分母都来自**可复核来源**：in-tree manifest、实时目录查询或明确的类型/构造规则。

## 5. 五个维度的详细设计

### 5.1 语法维度（grammar）

语法维度分三层，分别回答不同粒度的问题。

#### 5.1.1 顶层语句产生式（statement productions）

输入为 manifest：

- `productions[]` 中每条包含：`name`、`postgresql16`、`ivorysql6_oracle`、`generators[]`、`families[]`；
- 对当前 generator（`pg` 或 `ivorysql_oracle`），取对应方言标志为 true 且 generator 在 `generators` 中的产生式集合，作为总分母。
- 某产生式下若至少有一个属于当前 generator 且 `syntax_only=false` 的家族，则它进入 `live` 分母；只有 `syntax_only` 家族的产生式进入 `syntax_only_only_rules`，说明“已建模但当前不可生成”。

运行时统计：

1. 从 `executed_ok` 记录中读取实际 `family` 字段；
2. 仅保留属于当前 generator 的家族，记录未归属/越界计数；
3. 用 manifest 映射 `family -> grammar_rule`；
4. 与总分母/live 分母求交，得到 `covered` / `live_covered`。

报告同时输出：

- `total_denominator` 与 `covered`（含 `syntax_only` 的总口径）；
- `live_denominator` 与 `live_covered`（可生成口径，推荐作为主指标）；
- `missing` 与 `live_missing`；
- `syntax_only_only_rules`。

#### 5.1.2 语句家族（statement families）

分母是当前 generator 注册的 live 家族（`generators` 含当前生成器且 `syntax_only=false`）。  
`executed_ok` 记录中出现过的家族即算 covered；缺失家族全部列在 `missing` 中。

#### 5.1.3 子句/表达式构造探针（syntax constructs）

顶层产生式无法表达 `CTE`、窗口函数、`RETURNING`、异常处理等子句级结构，因此增加了人工定义的探针集合：

- PG 方言：39 个通用探针；
- IvorySQL Oracle 方言：39 个通用探针 + 6 个 Oracle 特有探针（`connect_by`、`pivot`、`keep_dense_rank`、`package_ddl`、`minus`、`model_clause`），共 45 个。

探针只作用于**规范化 SQL 文本**：注释和字符串字面量已被替换为占位符，再做正则匹配；例如 `cte`、`window_function`、`cast_expression`、`json_operator`、`xml_function`、`plsql_block`、`exception_handler`、`dynamic_sql`、`transaction_control` 等。探针的定义是透明的，缺失项名称会输出在报告中，方便判断是生成器未覆盖还是探针需要扩充。

### 5.2 函数维度（functions）

#### 5.2.1 权威分母

通过实时 `psql` 查询目标数据库目录，按 scope 收集 distinct 函数名：

- `pg` 方言：`pg_catalog` 命名空间；
- `ivorysql_oracle` 方言：`pg_catalog` + `sys` 命名空间（不依赖 `pg_depend` 的扩展归属判断，避免漏掉未登记扩展依赖的内置函数）。

过滤规则（SQL 层）：

- 排除 `proname` 以下划线开头的内部/数组函数；
- 排除以下实现支持函数：
  - 聚合 transition/final/combine/serial/deserial 支持函数（`pg_aggregate`）；
  - 类型 I/O 与辅助函数（`typinput`、`typoutput`、`typreceive`、`typsend`、`typmodin`、`typmodout`、`typanalyze`、`typsubscript`）；
  - cast 函数、operator 实现/restrict/join 函数；
  - transform 函数；
  - 返回类型为 `internal / trigger / event_trigger / language_handler / fdw_handler / index_am_handler / table_am_handler / tsm_handler` 的函数；
  - Oracle extension 内部前缀：`ora_%`、`dbms_%`、`utl_%`（package 内部实现由 package 维度单独度量）。

最终按 distinct 名称统计整体分母，同时按 scope 给出 `by_scope` 子分母。

#### 5.2.2 运行时识别

`coverage_report.py` 对每条纳入层级的 SQL 做词法切分后扫描调用链：

```text
func(                              -> 未限定调用
schema.func(                       -> schema 限定调用
sys.pkg.member( / pkg.member(      -> package 成员调用（交给 package 维度）
func                               -> 白名单零参函数（如 sysdate、current_date）
```

识别时只匹配目录函数名集合中存在的名称，并排除：

- 注释和字符串中的伪函数文本；
- package 限定链后的成员名（避免把 `dbms_output.put_line` 同时重复计为函数 `put_line`）。

名称统一做大小写归一化；重载合并为同一个函数名，这是名称级覆盖率的口径边界。

### 5.3 功能维度（features）

功能维度直接复用 manifest 的家族 metadata：

- 分母：当前 generator 的 live 家族出现过的 `family.feature` 集合；
- 运行时：`executed_ok` 记录命中的 live 家族所属 feature 集合；
- 报告输出：
  - `summary.features.covered/denominator/rate`；
  - `dimensions.grammar.features.by_feature`：每个 feature 的 `families_total`、`families_covered`、`families_missing`；
  - `missing` / `accepted_missing`。

这个口径保证“功能覆盖”不是凭关键词猜测，而是“某个功能分组下至少有一个真实家族执行成功”。

### 5.4 package 维度（packages）

仅 `ivorysql_oracle` 启用。

#### 5.4.1 分母

从实时目录查询 `pg_catalog.pg_package`（`sys` 命名空间）得到内置 package 列表及 `pkgsrc`：

- package 名集合 → package 分母；
- `pkgsrc` 去掉 `/* */` 与 `--` 注释后，用 `(FUNCTION|PROCEDURE) <name>` 解析声明成员；按 `package.member` 形式汇总为成员分母。

`pg` 方言不查询该表，报告固定：

```json
"packages": {"supported": false, "reason": "PostgreSQL has no package concept..."}
```

#### 5.4.2 运行时识别

扫描 SQL token 链：

- `pkg.member`；
- `sys.pkg.member`；
- 无论成员声明后是否带括号（兼容无参过程/函数调用）。

若链首是已知 package，则 package 记为 covered；若成员名在 `pkgsrc` 解析集合中，则对应 `pkg.member` 记为 covered。报告同时输出：

- package 覆盖数 / 总数；
- 成员覆盖数 / 总数；
- 每个 package 的 `members_total / members_covered / members_missing`。

### 5.5 类型维度（types）

#### 5.5.1 分母

实时目录查询条件：

- `typtype IN ('b', 'd', 'e', 'r', 'm')`（base / domain / enum / range / multirange）；
- `typelem = 0`，排除数组类型；
- `typname NOT LIKE '\_%'`；
- scope：`pg` 只取 `pg_catalog`；`ivorysql_oracle` 取 `pg_catalog` + `sys`。

Python 侧进一步排除 pg_catalog 中非 SQL 表面的内部表示类型：

```text
char, gtsvector, pg_brin_bloom_summary, pg_brin_minmax_multi_summary,
pg_dependencies, pg_mcv_list, pg_ndistinct, pg_node_tree, pg_snapshot,
txid_snapshot
```

Oracle `sys` 内部类型到 SQL 表面名的映射：

| 目录类型名 | 归一化表面名 |
| --- | --- |
| `oravarcharchar` / `oravarcharbyte` | `varchar2` |
| `oracharchar` / `oracharbyte` | `char` |
| `oradate` | `date` |
| `oratimestamp` | `timestamp` |
| `oratimestamptz` | `timestamptz` |
| `oratimestampltz` | `timestamp_ltz` |

同时建立 SQL 别名映射：

- PG 别名：`integer -> int4`、`bigint -> int8`、`double precision -> float8`、`boolean -> bool`、`character varying -> varchar`、`timestamp with time zone -> timestamptz` 等；
- Oracle 别名：`varchar/varchar2 -> varchar2`、`numeric/number/decimal -> number`、`char/character -> char`、`timestamp with time zone -> timestamptz`、`timestamp with local time zone -> timestamp_ltz`、`long raw -> long_raw`、`interval day to second -> dsinterval`、`interval year to month -> yminterval` 等；
- Oracle 模式下，`pg_catalog` 中会被 Oracle 别名遮蔽的 `numeric`、`varchar` 不再作为独立表面分母项，避免误报为缺失。

#### 5.5.2 运行时识别（仅类型上下文）

| 上下文 | 示例 | 解析方式 |
| --- | --- | --- |
| `::` 转型 | `x::text`、`x::varchar2(10)` | 解析 `::` 后的类型短语并归一化 |
| `CAST(... AS type)` | `CAST(x AS number)` | 匹配括号内顶层 `AS` 后的类型 |
| 类型字面量 | `date '2024-01-01'` | 类型关键字后紧跟字符串 token |
| `CREATE TABLE` 列定义 | `create table t (a integer, b text)` | 跟踪表定义括号层级，跳过约束，解析列名后的类型 |
| `ALTER TABLE ... ADD` | `alter table t add column d varchar` | 解析 `ADD [COLUMN] col type` |

支持的类型短语包括多词类型：`timestamp with time zone`、`timestamp with local time zone`、`character varying`、`double precision`、`long raw`、`interval day to second`、`interval year to month` 等；支持 typmod 括号（如 `varchar2(20)`、`number(10,2)`）而不会把括号内数字误判为类型。

## 6. SQL 词法分析器设计

词法分析器不依赖外部 SQL parser，目标是**准确剥离避免误判的内容，同时保留上下文与符号**：

```text
输入 SQL 字节流
  ├─ 空白/换行           -> 跳过
  ├─ -- 行注释           -> 跳过
  ├─ /* ... */ 块注释     -> 支持嵌套，跳过
  ├─ 单引号字符串         -> 处理 '' 转义，输出 string 占位 token
  ├─ E/N/B/X/Q 前缀字面量 -> 处理反斜杠或 Oracle q'[...]' 定界符
  ├─ $$tag$$ 美元引用     -> 匹配同名 tag，输出 string 占位 token
  ├─ "quoted ident"       -> 处理 ""，输出 qident（小写归一化）
  ├─ 普通标识符           -> 输出 ident（小写归一化）
  ├─ 数字/参数/多字符符号 -> ::、:=、=>、->>、->、#>>、|| 等
  └─ 单字符符号           -> 原样 token
```

关键性质：

- 注释和字符串绝不产生可匹配的函数/package/类型 token；
- 输出 `normalized_sql`（token 以空格连接、字符串替换为 `'str'`）供构造探针使用；
- 输出 token 序列供链式调用、CAST 括号匹配、CREATE TABLE 括号深度解析使用。

## 7. 目录快照与可复现性

### 7.1 采集与校验

```sh
--psql /path/to/psql --target "host=... port=... user=... dbname=..." --catalog-out /tmp/catalog.json
```

采集时：

1. 查询 `current_setting('server_version')`；
2. 查询 `current_setting('ivorysql.compatible_mode', true)` 并校验方言：
   - `--dialect pg` 时若为 `oracle` 则报错；
   - `--dialect ivorysql_oracle` 时若非空且不是 `oracle` 则报错；
3. 执行函数、类型查询（以及 Oracle 模式的 package 查询），将结果整理为 JSON；
4. 写入快照文件。

快照摘要结构：

```json
{
  "format": "sqlsmith-catalog-snapshot-v1",
  "dialect": "ivorysql_oracle",
  "server_version": "19.0",
  "compatible_mode": "oracle",
  "source": "live_psql",
  "functions": [{"scope": "pg_catalog", "name": "abs"}],
  "types": [{"scope": "sys", "name": "number", "typtype": "b"}],
  "packages": [{"scope": "sys", "name": "dbms_output", "members": ["put_line"]}]
}
```

### 7.2 离线复现与隐私

- `--catalog-snapshot <file>` 载入保存的快照并校验 `format` 与 `dialect`，无需连接数据库；
- 快照与报告不保存原始连接串（`redact_conninfo` 整体遮蔽 DSN；数据库版本及模式另行记录）；
- 实时目录采集与离线快照复现的 `summary` 与 `dimensions` 应完全一致，已在远端验证。

## 8. CLI 与输入输出

### 8.1 参数

| 参数 | 必填 | 说明 |
| --- | --- | --- |
| `--dialect pg\|ivorysql_oracle` | 是 | 选择目标方言与生成器（`pg` / `ivorysql_oracle`）；`tools/coverage_report.py` 当前不支持 `opengauss` 方言（openGauss 目前只由 `sqlsmith --grammar-coverage` 输出静态清单） |
| `--queries PATH` | 是 | `queries.jsonl` 文件或证据目录（目录下取 `queries.jsonl` 或最新 `run-*/queries.jsonl`）；可重复传入 |
| `--manifest FILE` | 二选一 | 已保存的 `--grammar-coverage` JSON |
| `--sqlsmith PATH` | 二选一 | 运行 `<sqlsmith> --grammar-coverage` 获取实时清单 |
| `--catalog-snapshot FILE` | 二选一 | 离线目录快照 |
| `--psql PATH` + `--target CONNSTR` | 二选一 | 实时连接目标数据库采集目录 |
| `--catalog-out FILE` | 否 | 将本次实时采集的目录快照保存；不能与 `--catalog-snapshot` 同用 |
| `--report FILE` | 否 | 写出完整 JSON 报告 |
| `--quiet` | 否 | 不输出控制台摘要 |

### 8.2 使用示例

```sh
# PG：实时采集目录 + 生成报告
python3 tools/coverage_report.py --dialect pg \
  --queries /path/to/evidence/run-... \
  --sqlsmith ./build/sqlsmith \
  --psql psql \
  --target "host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
  --catalog-out /tmp/pg_catalog.json \
  --report /tmp/pg_coverage.json

# IvorySQL Oracle：利用保存的快照离线复现
python3 tools/coverage_report.py --dialect ivorysql_oracle \
  --queries /data/ivory-evidence \
  --manifest /tmp/grammar_coverage.json \
  --catalog-snapshot /tmp/ivory_oracle_catalog.json \
  --report /tmp/ivory_oracle_coverage.json
```

控制台摘要示例：

```text
Dialect: ivorysql_oracle (generator ivorysql_oracle)
Queries: 2716 records, verified=2716, accepted=2716  # v1 历史口径，非 v2 独立验证数
Grammar: productions 2/125 live (2/129 total), families 3/192, constructs 15/45
Functions: 2634/2634 (100.00%)
Features: 1/11 (9.09%)
Types: 66/80 (82.50%)
Packages: 12/12 packages, 82/82 members
Built-in catalog: 2716/4541 targetable (1825 filtered); function matrix verified=2634/2634, executed=2634/2634
Built-in package calls: functions verified=23/23 executed=23/23; procedures verified=59/59 executed=59/59
Risk classes: A=pure: verified 2652/2652 (executed 2652); D=resource: verified 37/37 (executed 37); B=session_state: verified 21/21 (executed 21); C=transaction: verified 6/6 (executed 6)
```

说明：以上是 2026-12-26 `--builtin-sweep` 定向证据的摘要，其中
`Functions` 一行是 inventory targetable 内置函数矩阵口径；`Grammar/Features`
不是本次 builtin sweep 的覆盖目标，因此在报告中如实显示为未覆盖状态。

### 8.3 报告 JSON 结构

顶层字段：

| 字段 | 含义 |
| --- | --- |
| `format` | 固定 `sqlsmith-coverage-report-v1` |
| `dialect` / `generator` | 方言与生成器标识 |
| `semantics` | 主/对照口径、各维度匹配规则说明 |
| `queries` | 总记录数、`status_counts`、`verified_records`、`accepted_records` |
| `summary` | 五个维度的紧凑指标，适合脚本读取/比较/门禁 |
| `dimensions` | 各维度详细信息、by_scope/by_feature/by_package、缺失清单 |
| `inputs` | 证据文件、manifest 来源、目录来源、服务器版本、原始目录计数等 |

`dimensions.grammar` 包含：

- `statement_productions`：`denominator_key`、总分母/覆盖、live 分母/覆盖、`syntax_only_only_rules`、`missing`、`live_missing`、`accepted_missing`；
- `statement_families`：`registered`、`live_denominator`、`covered`、`missing`、`syntax_only_families`、越界/未归属计数；
- `features`：`covered`、`denominator`、`by_feature`、`missing`；
- `syntax_constructs`：`covered_constructs`、`missing`、`accepted_missing`。

`dimensions.functions` 与 `dimensions.types` 包含 `covered_names` / `covered_types`、`accepted_covered_*`、`missing`、`by_scope` 及检测口径说明。

`dimensions.packages` 包含 `packages` 与 `members` 的覆盖/缺失清单；`by_package` 给出每个 package 的成员覆盖详情。

## 9. 正确性验证与测试

### 9.1 单元测试

`test_coverage_report.py` 共 8 个测试，覆盖：

1. 注释、单引号、Oracle `q'[...]'`、美元引用、E 转义字符串、嵌套块注释不产生伪函数调用；
2. 类型上下文解析（`::`、`CAST`、类型字面量、CREATE/ALTER TABLE 列定义）、PG 类型别名与内部类型排除；
3. Oracle `sys` 类型表面映射、shadowed `numeric/varchar` 排除、package 调用链（含 `sys.pkg.member`、无括号调用）；
4. `pkgsrc` package 成员解析；
5. PG 证据的 verified/accepted 双档、语法/家族/函数/功能/类型统计与 `syntax_only` 分母区分；
6. Oracle package/类型/构造探针与结果；
7. CLI 端到端报告生成；
8. 快照方言不匹配拒绝。

测试已接入 CMake/CTest：`coverage_report_unit`。

### 9.2 远端实跑验证

- 远端构建 `cmake --build build -j4` 成功，`ctest --output-on-failure` **8/8 通过**；
- 在 PG 16.4 与 IvorySQL 19.0 Oracle 兼容模式分别生成 20 秒真实证据（`--pre-test=1`，seed 9201/9202）；
- 实时 psql 目录采集报告与 `--catalog-snapshot` 离线复现报告的 `summary`、`dimensions` 完全一致；
- 使用 20004 条历史 IvorySQL 证据回放，工具约 22 秒完成，峰值内存约 100 MB。

## 10. 已知边界与后续扩展方向

当前实现有意保持“简单、透明、可复核”，但仍存在以下边界，使用报告时应心中有数：

1. **函数按名称统计**：不同 schema 同名函数或重载函数合并为一个名称项；未解析 `search_path` 与具体 OID。
2. **package 仅内置 `sys.pg_package`**：用户新建 package 不在分母内；其 DDL 语法由语法家族覆盖。
3. **类型仅在列出的上下文中识别**：函数参数/返回值声明、`CREATE TYPE` 定义内部字段等尚未纳入；当前覆盖已覆盖 `::`、CAST、字面量、CREATE/ALTER TABLE 列。
4. **构造探针是人工目录**：不是从完整 yacc 语法树推导出的所有子产生式；用途是补充顶层语句产生式之外的常见子句覆盖，缺失项名称透明可审阅。
5. **`status=ok` 是执行级证据**：对于未带结果自校验的家族，它表示执行无错，而非返回值逻辑证明。
6. **目录快照对应采集时刻**：后续安装新扩展或创建用户类型后，应重新采集快照再比较结果。
7. **可扩展点**：
   - 在 `queries.jsonl` 中直接记录 `grammar_rule` / `feature` 可减少对 manifest 映射的依赖；
   - 增加子句级探针可配置清单与基线对比；
   - 对函数解析增加 schema/OID 维度（需执行端提供解析后的调用信息）。

## 11. 相关文件

| 文件 | 说明 |
| --- | --- |
| `coverage_report.py` | 覆盖率测量工具实现 |
| `test_coverage_report.py` | 无数据库依赖的单元测试与 CLI 测试 |
| `grammar_ext.cc` | `--grammar-coverage` 输出与 `coverage_semantics` 静态口径声明 |
| `test_native_grammar.py` | 校验静态清单字段与 `runtime_measured=false` 语义声明 |
| `README.md` / `README.zh-CN.md` | 使用入口与命令示例 |
| `docs/coverage-measurement-design.md` | 本设计文档 |

## 12. 2026-12-28 口径统一更新

- 静态 manifest 为每个生成器增加 `default_scheduled_families`，并为每个家族增加 `default_scheduled_<generator>` 标记：IvorySQL Oracle 默认调度分母排除了 `matrix_unsupported_families`（支持矩阵明确不支持）和 `legacy_self_check_disabled_families`（`--legacy-self-check` 才启用）。
- 报告中 `statement_families` 同时保留 `live` 口径（注册且可生成）与 `default_scheduled` 口径（默认调度器实际可选中），并在 `default_scheduled_basis` / `excluded_from_default_schedule` 中说明分母依据与排除原因；features 统计切换到默认调度家族。旧 manifest 缺少调度字段时自动回退到 live 口径，保持向后兼容。
- 报告 `inputs` 写入 `git_commit`、`report_generated_at`、dialect/generator、静态 manifest 摘要以及自动发现的 `summary.json` 运行元数据，避免快照日期、commit 与运行配置口径漂移。
- PostgreSQL `DO $tag$ ... $tag$` 块体在词法中会被折叠为单个字符串 token；构造探针现在额外在 raw SQL 中检测 `dynamic_sql` 与 `exception_handler`，使 PG 的 DO/EXECUTE/EXCEPTION 覆盖不会被误报为缺失。
## 13. 2026-12-28 最终验证快照（commit 187315a）

- 远端构建与 `ctest --output-on-failure`：**10/10 通过**。
- IvorySQL Oracle 最终 10 分钟证据（v8，`/tmp/ivory_final_10m_v8/run-20261228-105739-96320/`，71,275 条）：`status=ok` 执行覆盖率如下（报告 `/tmp/iv_coverage_20261228.json`，`inputs.git_commit=187315a`，目录采集时间 2026-12-28）：
  - 语法语句家族：`166/198` live（注册 202；默认调度 `166/172`，96.5%）；
  - 语句产生式：`124/125` live（总计 129）；语法构造：`40/45`；features：`11/11`；
  - 内置函数（inventory target 口径）：`1,457/2,629` 通过校验（含 value/row_shape/determinism 等 check_kind）；
  - package：`12/12` 全部覆盖、11/12 包内全部成员通过校验；成员 `78/80` 通过校验、`80/80` 已执行；
  - 类型：`77/80`（accepted 口径 `78/80`）；缺失类型为 `clob`、`long`、`refcursor`。
- PostgreSQL 16.4 live 20,000 条证据（报告 `/tmp/pg_coverage_20261228.json`，`inputs.git_commit=187315a`）：
  - 语句家族 `140/140` live（注册 144，全部默认调度）；语句产生式 `120/120` live（总计 124）；构造 `39/39`；features `10/10`；
  - 内置函数 `412/1,811` 通过校验（executed `426/1,811`）；类型 `64/65`（缺 `regrole`）。
- PG `--builtin-sweep` 90 秒 sweep 全部目标（`1,811/1,811`，352 ms）且 0 unexpected；45 条 `environmental_error` 为本机 PG 构建未启用 libxml 导致。
- 覆盖率口径说明：上表主口径只统计 `status=ok`；`accepted_*` 另含 `expected_error` 与 `result_mismatch`。IvorySQL 最终运行残余的 `unexpected_error=3` / `result_mismatch=1`、5 条超时及候选/噪声分类见 `docs/candidate-bug-report-20261228.md`。
