# 三段式真库测试生命周期设计（pre_test → test_doing → post_test）

本文档描述 `pg_fuzz` 当前实现的整体测试设计。目标是用**随机生成的 SQL** 在真实数据库中覆盖语法、函数、procedure、package、类型与功能，并在出现错误时保留可复现证据、在结束时清理测试环境。当前主要验证 PostgreSQL 16 与 IvorySQL 6.0（PG 兼容模式、Oracle 兼容模式）；真实 Oracle 的优化优先级最低。

核心原则：

1. **随机而不写死**：语句由语法树/语法家族随机构造，参数按类型和类型值域随机生成，不使用固定 SQL 骨架或固定参数集合。
2. **目录驱动**：表、列、类型、函数、procedure、package、运算符、cast 规则、schema/database/tablespace/role 名称优先来自真实系统表（`pg_namespace`、`pg_class`、`pg_attribute`、`pg_proc`、`pg_type`、`pg_enum`、`pg_cast`、`pg_operator`、`pg_package` 等）或对应方言的 gram 文件/官方资料。
3. **可复现**：固定 `--seed` 可重复生成同一套测试对象与同一批 SQL；失败记录保存 SQL、SQLSTATE、错误文本、生成该语句前的 RNG 状态和原始 fixture。`pre_test` schema 可用 `--pre-test-schema` 固定，目录加载查询使用稳定 `ORDER BY`，避免 OID/物理行序差异导致对象选择漂移。
4. **可清理**：默认在隔离 schema 中完成造数、执行和清理，并通过残留探针验证 schema、关系对象和函数/过程均已删除。

> 说明：`test_doing` 是主循环阶段；在某些报告/历史文档里也称为 `doing_test`，二者指同一阶段。

---

## 1. 总体流程

```text
                   ┌───────────────────────────────┐
                   │ 连接目标库，加载 schema 目录    │
                   │ pg_type/pg_proc/pg_operator... │
                   └──────────────┬────────────────┘
                                  │
                    ┌─────────────▼─────────────┐
                    │ pre_test（默认在真库启用）  │
                    │ 1. 生成确定性夹具计划       │
                    │ 2. 创建隔离 schema 与对象   │
                    │ 3. 执行 TPC-C/随机 INSERT   │
                    │ 4. 失败记录在 pre_test      │
                    └─────────────┬─────────────┘
                                  │ 成功：reload 目录、绑定隔离 schema
                    ┌─────────────▼─────────────┐
                    │ test_doing                 │
                    │ 按生成器随机生成并执行 SQL  │
                    │ 记录结果、错误分类、结果校验│
                    └─────────────┬─────────────┘
                                  │ 正常结束 / 失败 / 异常
                    ┌─────────────▼─────────────┐
                    │ post_test                  │
                    │ DROP SCHEMA ... CASCADE    │
                    │ 残留探针 + 清理台账         │
                    │ 汇总摘要、错误与复现上下文  │
                    └───────────────────────────┘
```

主要实现文件：

| 文件 | 职责 |
| --- | --- |
| `sqlsmith.cc` | 生命周期编排、连接与目录初始化、`pre_test`/`post_test` 调用、生成主循环、证据写入 |
| `live_pretest.hh/.cc` | 确定性夹具计划（schema、契约对象、TPC-C 风格表、目录驱动随机表）、执行与清理 |
| `type_value.hh/.cc` | 类型值域建模与 normal/boundary/failure 字面量生成 |
| `postgres.hh/.cc` | 从真实系统表加载类型、cast、函数/procedure、package、运算符和对象名，`reload_test_schema` 刷新 |
| `schema.hh/.cc`、`relmodel.hh` | 生成器侧的内存 catalog：类型、表、列、例程、对象名、cast 白名单 |
| `meta_generator.hh/.cc`、`server_version.hh/.cc`、`dialect.hh/.cc`、`ivory_oracle.*`、`oracle_official.*`、`opengauss.*` | 生成器分层：`meta_generator` 提供方言无关契约、公共 cast 入口与服务器版本快照；`server_version` 解析 `select version()` 并识别 PostgreSQL/IvorySQL/openGauss 版本；`pg_generator` 在 `meta_generator` 上定义 PostgreSQL 策略；PostgreSQL 版本类按高版本继承低版本（`pg19_generator → pg18_generator → pg17_generator → pg16_generator → pg_generator`）；`ivory6_oracle_generator` 继承 `pg19_generator`（IvorySQL 6.0 基于 PostgreSQL 19）；`opengauss_generator` 直接继承 `pg_generator` 并覆盖 openGauss 9.2 基础兼容策略；`oracle_official_generator` 直接继承 `meta_generator` |
| `grammar_ext.cc`、`grammar.cc`、`expr.cc` | 语法家族随机生成、表达式随机生成、按列类型随机 INSERT |
| `run_report.hh/.cc` | JSON/JSONL 证据、错误分类去重、复现文件、RNG 状态、清理台账 |

---

## 2. 阶段一：`pre_test`（造数与对象创建）

### 2.1 启用策略与隔离 schema

- 在真实 PostgreSQL / IvorySQL / openGauss 目标上，`pre_test` **默认启用**；`--pre-test=0|false|off` 可显式关闭。
- `--pre-test` 与 `--dry-run` 互斥（dry-run 不连接、不执行，因此 `pre_test.enabled=false` 且 `post_test.cleanup_ok=true`）。
- 隔离 schema 名为 `sqlsmith_pt_<hex32(seed)>_<pid>`；`--seed` 决定对象、类型和行值，进程号避免并发冲突。
- 夹具计划由 `live_pretest::build_plan(seed, oracle_mode, schema_override, catalog_snapshot)` 生成。传入 schema 覆盖可用于并发/外部集成场景。

> 默认启用 `pre_test` 意味着请只在一次性测试数据库上运行随机真库测试；`--require-test-db` 可作为额外的数据库名门禁。

### 2.2 夹具计划的两部分

#### A. 稳定契约对象

为保证既有场景标识与 `--verify` 契约稳定，计划先创建基础对象：

- 隔离 schema；
- 基础表 `pt<hex>_tbl`（主键、NOT NULL、默认值、CHECK）、基础行、视图、序列、索引；
- 独立函数 `pt<hex>_sf`、独立过程 `pt<hex>_sp`；
- PG 模式：触发器函数与触发器；
- Oracle 模式：package 规范与包体（`f_int`/`f_txt`/`f_num` 子集、`p_noarg`、`p_int`、`p_txt`，以及确定性的 `f_add`、`f_mul`、`f_state_get`、`p_state_set` 和包变量 `gv`），以及对象类型 `pt<hex>_obj` 和类型体。

这些对象使用目标方言合法的 DDL；Oracle 模式使用 `number`、`varchar2`、`create or replace package ... as` 与 `package body` 语法。

#### B. TPC-C 风格关系夹具

在契约对象之后追加 9 张参考 TPC-C 业务表（带主键、CHECK、外键和确定性种子行），用于给随机 SQL 提供有真实关系结构的数据：

`warehouse`、`district`、`customer`、`item`、`stock`、`orders`、`new_order`、`order_line`、`history`。

每张表同时生成一条 `INSERT` fixture，使用目标方言的类型写法；Oracle 模式下同样满足主键/CHECK 约束。

#### C. 目录驱动的随机 `CREATE`/`INSERT` 夹具

`pre_test` 在运行前从已加载的 `schema` 提取 `catalog_snapshot`（标量类型元数据：规范名、整型范围、浮点范围、长度/精度/scale、枚举标签等），再随机生成 **2–3 张**额外测试表：

- 表名 `pt<hex>_rt1`、`_rt2`、`_rt3`，位于隔离 schema 内；
- 每张表包含主键 `id` + 3–5 个随机类型列（类型来自 live catalog 中受支持的标量类型）；
- 根据类型随机选择 DDL 声明：例如 `numeric(p,s)`/`number(p,s)`、`real`/`binary_float`、`double precision`/`binary_double`、`varchar(n)`/`varchar2(n)`、`char(n)`、`timestamp`、`date`、`time` 等；
- 列可随机为 `NOT NULL`；表包含 `primary key (id)` 与 `check (id > 0)`；
- 从第二张表开始随机添加 `parent_id` 外键（引用第一张随机表的 `id`，带 `check (parent_id > 0)`）；
- 每张表插入 5–8 行随机数据：值由 `type_value::literal` 按类型值域生成，使用 normal 与 boundary 模式（不会向夹具写入 failure 值，避免夹具本身失败）；可空列随机写入 `NULL`；
- Oracle 语义修正：Oracle 把空字符串 `''` 当作 `NULL`，因此 `NOT NULL` 文本列不会写入空串（改用非空值）。

PG 模式允许额外的 PG 标量类型（`boolean`、`time`/`timetz`、`interval`、`uuid`、`json`、`bytea`）；Oracle 模式只使用已确认兼容的类型集合。类型值域细节见第 4 节。

### 2.3 执行与失败处理

- 先 best-effort 删除同名残留 schema，然后逐条执行 DDL / DML。
- 每条夹具独立执行；成功计入 `created`，失败收集到 `pre_test.failures`，不会让整个运行崩溃。
- 只要计划存在失败夹具，运行以退出码 1 结束，但仍会执行清理并在摘要中写入 `pre_test` 与 `post_test` 状态。
- 成功时写出：
  - `<run_dir>/pre_test_fixture.sql`：可重放的完整夹具 SQL；
  - `<run_dir>/pre_test_objects.json`：对象清单（kind/ident/DDL 等）。
- 执行完成后调用 `reload_test_schema(test_schema)`：将新表、列/约束、独立函数/过程、package 成员、索引、类型和目录对象名加载回生成器 `schema`；生成器随后可引用这些对象。

### 2.4 隔离 DDL 与 `search_path`

- `schema->active_test_schema` 记录本次隔离 schema。
- 生成器中需要创建一次性对象的语法家族统一通过 `ddl_target_schema()` 选择目标 schema：优先使用隔离 schema；没有 `pre_test` 时回退到目录中的安全 schema（优先 `public`）。
- DUT 会话在 `pre_test` 成功后设置 `search_path = "<隔离 schema>", public`；若某条随机语句包含 `DISCARD ALL`、`RESET ALL` 或非 `SET LOCAL` 的 `search_path` 修改，执行器随后重新应用该 `search_path`。
- 这样未显式带 schema 的随机 `CREATE` 对象也尽量落入隔离 schema，最终由 `DROP SCHEMA ... CASCADE` 一并清理。

---

## 3. 阶段二：`test_doing`（随机 SQL 生成与执行）

### 3.1 四生成器

| 生成器 | 选择方式 | 继承层级 | 语法来源 |
| --- | --- | --- | --- |
| `pg` | 默认（非 Oracle/openGauss 模式）或 `--generator=pg`；按 `select version()` 选择 `pg16`/`pg17`/`pg18`/`pg19`（高版本继承低版本） | `pg19 → pg18 → pg17 → pg16 → pg_generator → meta_generator`（高版本在左） | PostgreSQL gram 文件 + 语法家族 |
| `ivorysql_oracle` | 自动识别 `ivorysql.compatible_mode=oracle` 或 `--generator=ivorysql_oracle`；版本标签如 `ivorysql_oracle_6.0` | `ivory6_oracle_generator → pg19_generator → pg18_generator → pg17_generator → pg16_generator → pg_generator → meta_generator` | IvorySQL 共享 Oracle 语法家族 + `ora_gram.y`/`pl_gram.y` 对应家族 |
| `opengauss` | 自动识别 `select version()` 中的 openGauss 标记（`opengauss_version()` 兜底）或 `--generator=opengauss`；版本标签如 `opengauss_8.0` | `opengauss_generator → pg_generator → meta_generator` | 复用 PostgreSQL 基础语法家族并过滤 15 个 openGauss 不兼容家族，同时注册 86 个由 openGauss `gram.y` 派生的原生 `og_*` 语法家族（含 29 个 `syntax_only` 管理类家族） |
| `oracle` | 仅显式 `--generator=oracle` | `oracle_official_generator → meta_generator` | Oracle 官方资料/语法家族；优先级最低 |

`meta_generator` 只保留跨方言公共契约（schema 绑定、cast 分发、保守默认策略、`select version()` 解析结果），不携带 PostgreSQL 特有能力；`pg_generator` 显式实现 PostgreSQL 策略，`oracle_official_generator` 不经过 `pg_generator`，避免继承 PG 专属语法策略。`opengauss_generator` 因 openGauss 源自 PostgreSQL 9.2 且 parser/目录差异较大，直接继承 `pg_generator` 后整体过滤不兼容家族、通过能力开关裁剪子句，并由 `opengauss_grammar.cc` 提供 openGauss 原生语法树家族。`schema_pqxx` 不再执行 `SHOW server_version_num`，而是从 `select version()` 同时解析 PostgreSQL、IvorySQL 与 openGauss 版本；openGauss 额外使用 `opengauss_version()` 兜底，目录加载使用无 `current_setting(text,bool)`、无 `regnamespace`/`format()`、无 `attgenerated`、`not propackage` 的兼容查询，并对目录列引用统一双引号转义以兼容额外保留字。选中的 `generator_version` 记录在 `summary.json` 和 `manifest.json` 中。

openGauss 生成器已接入本地 Bison/Flex parser 层（使用 openGauss 自身 `gram.y/scan.l` 与独立运行期 stub），`--parser=only|check --generator=opengauss` 可用；基于 GaussDB Kernel 507.0.T1 容器完成 10,000 条 parser-only 验证（seed `7777`，`invalid=0`）和 5 分钟真库随机执行验证（seed `20261228`，run id `run-20261228-085845-20065`，`duration_ms=301276`：`generated/executed=22243/22243`、`ok=15141`、`expected_error=1533`、`environmental_error=7`、`unexpected_error=5562`、`0` 超时、`0` 断连、`result_checked=720`，2 条 `result_mismatch` 均来自时间相关函数 `pg_catalog.gs_password_deadline()` 的可重复性/自校验误报；`pre_test` 创建 34 个夹具 0 失败，`post_test cleanup_ok=true / schema_exists=false / residual_objects=0`），远端完整构建、12 项 ctest 通过。本轮兼容修复覆盖 role 强密码、trigger `EXECUTE PROCEDURE`、隐藏系统列、系统 schema/类型排除、`WITH TIES`、`LATERAL` 子查询、物化视图 `WITH NO DATA`、`ALTER SEQUENCE` 选项和 `CLUSTER` 自动提交边界；剩余 unexpected 错误主要来自 GaussDB 507 不支持的 feature/配置，而非生成器语法错误。静态语法清单为 197 分母 / `197/197` 支持产生式 / 165 可执行产生式、215 注册家族 / 183 可执行家族（含 86 个 `og_*` 家族）；本次运行已验证完整 openGauss `pre_test → test_doing → post_test` 真库生命周期。

`oracle` 生成器当前不作为主要验证目标，后续优化时再补充真实 Oracle 的深度对比。

### 3.2 随机表达式与参数

- 表达式由 SQLsmith 原生类型化 AST 递归生成（`expr.cc` 等），运算符/函数来自系统目录加载的 `pg_operator`/`pg_proc` 信息。
- `const_expr` 对已知值域的类型使用 `type_value::literal` 生成字面量并包裹显式 `cast(... as 类型)`：
  - 5% failure 模式（`allow_failure=true`）；
  - 35% boundary 模式；
  - 60% normal 模式。
- `INSERT` 系列语句在列上使用 `format_type(atttypid, atttypmod)` 记录下来的 `type_decl`，经 `type_value::apply_type_declaration` 应用长度/精度/scale，再按列类型生成带 cast 的字面量；键列仍走原有唯一性/引用完整性保护。
- `CALL` 语法家族在存在目录加载的独立 procedure 时随机选择 procedure 并用其参数类型生成字面量；否则回退到创建临时过程后调用。

### 3.3 对象名、类型、cast 与运算符的目录来源

- **类型**：`schema_pqxx` 从 `pg_type`、`pg_enum` 和 domain 基类型加载 `type_value::spec`，并通过 `find_type_spec` 供 `const_expr`/`insert_stmt`/`pre_test` 使用。
- **cast**：加载 `pg_cast` 形成 `catalog_casts`；`allow_cast()` 在目录已加载时通过 `schema::catalog_cast_allowed` 判断，同时保留 Oracle 模式对 `timestamptz -> timestamp` 等受限转换的规则。
- **对象名**：从系统表加载 schema/database/tablespace/role 列表，语法家族通过安全引用和目录选择器选择真实对象名；`test_doing` 中 DDL `CREATE` 语句要创建/操作的一次性目标对象（表、列、索引、policy、statistics、trigger、rule 等）不需要从系统表获取，通过 `make_random_ddl_table()` 随机生成表名和列名，并在同一条语句内先创建临时目标表；列类型仍从实时类型目录获取。
- **表/列**：来自 `pg_class`、`pg_attribute` 与约束目录；列类型声明来自 `format_type(atttypid, atttypmod)`。

### 3.4 执行与结果校验

- 新增 `select_norec_count_pair` 和 `select_tlp_count_pair`。仅选择本轮 pre_test schema 的普通整型列，以确定性、无溢出风险的谓词随机组合对照两种计数形式。第一类比较 WHERE COUNT 与 CASE SUM，第二类比较总数与 TRUE/FALSE/UNKNOWN 分区之和。对应单条 SELECT 的两列原始结果由 C++ 主机精确比较，不依赖数据库内的等号；接受整型或小数部分全零的非负精确数值，NULL、非整数、形状错误或计数差异都不能通过。
- 这是有界单快照的计数关系 oracle，不是全量 NoREC/TLP 行多重集覆盖，且还须在 PG、IvorySQL PG/Oracle、openGauss 真库矩阵分别验证。
- 只有成功执行并实际检查结果才计入 `result_checked`；仅解析、仅生成或执行本身失败不计作已检查。

- 每条生成的 SQL 记录 `family`、SQL、状态、SQLSTATE、消息、行数、耗时、`result_checked`、结果摘要与 `rng_state_before`（仅意外错误/超时/结果不一致时保存状态）。
- 带自校验的家族要求单行标量结果等于 `1`；否则记为 `result_mismatch`，并作为缺陷证据处理。
- 错误分类沿用 `run_report`：
  - `expected_error`：普通生成器里的数据异常/完整性约束/程序限制等；
  - `timeout`：SQLSTATE `57014`；
  - `environmental_error`：权限/连接/资源类；
  - `unexpected_error`：语法错误、未定义对象、不支持语法等。
- 每条语句执行后如果执行成功/失败都需要清理事务状态（由 DUT 层 best-effort `ROLLBACK` 处理）。

---

## 4. 类型值域与随机参数策略

`type_value` 把“按类型范围随机生成”的策略集中在一个模块中，供随机表达式、随机 INSERT 和 `pre_test` 随机表共享。

| 类型族 | 值域来源 | normal | boundary | failure |
| --- | --- | --- | --- | --- |
| 整型（int2/int4/int8/对应 Oracle number） | 内置/官方类型规范（`INT_MIN..INT_MAX`） | 全范围均匀随机 | min/max/min+1/max−1 | 超出类型上界 |
| 浮点（float4/float8/real/double/binary_float/binary_double） | IEEE 有限范围 | 覆盖全数量级的 log-uniform 随机（含符号） | ±0、±最小值附近、±最大值 | `1e400`（超范围） |
| numeric/number(p,s) | typmod precision/scale | 随机整数位与小数位（不超过 p/s） | 0、全 9 边界 | precision+1 位溢出 |
| 无 typmod numeric | 任意精度 | 随机整数与小数 | 0、±18 位 999... 边界 | 非法文本字面量 |
| varchar/char/text/clob | typmod 长度或默认长度 | 随机长度可打印文本（含引号、Unicode 等） | 空串或最大长度文本 | 超长文本 |
| date | 支持的日期范围 | 1900–2099 合法日期（含闰年 2 月 29 日） | 0001-01-01、9999-12-31、2024-02-29、1970-01-01 | 非法日期（2023-02-30 等） |
| time/timetz | 24 小时制 | 随机时分秒 | 00:00:00、23:59:59.999999 | 非法时间 |
| timestamp/timestamptz | 日期 + 时间 | 合法日期时间组合 | 最小/最大/闰日等 | 非法时间戳 |
| interval | 区间文本 | 随机合法 interval | 边界值 | 非法 interval |
| bytea | 字节串 | 随机字节 | 空/边界长度 | 奇数个十六进制字符 |
| uuid | UUID 规范 | 随机 UUID 字符串 | 全零/全 f 等 | 非 UUID 文本 |
| json | JSON 规范 | 随机对象/数组等 | 空对象/标量等 | 截断非法 JSON |
| enum | `pg_enum` 标签 | 随机标签 | 首/尾标签 | 非法枚举标签（由测试生成） |

`apply_type_declaration` 会解析 `varchar(n)`、`varchar2(n)`、`numeric(p,s)`、`number(p,s)` 等 typmod 声明，并保留 `timestamp(3) with time zone` 这类带后缀类型语义。

---

## 5. 阶段三：`post_test`（报告、复现与清理）

### 5.1 清理

仅在本轮无条件 CREATE SCHEMA 成功后取得清理资格。已有同名 schema 时立即失败，既不采用其中对象，也不删除。退出码必须反映已取得清理资格的 schema 清理失败。

- 清理策略为 `drop_schema_cascade`：先按依赖顺序执行对象 DROP SQL，最后执行 `DROP SCHEMA IF EXISTS <schema> CASCADE`。
- 使用 `cleanup_checked` 捕获删除命令是否成功。
- 清理后执行残留探针：查询 `pg_namespace`（schema 是否存在）、`pg_class`（关系对象数）、`pg_proc`（函数/过程数）。
- 只要 `DROP` 失败或探针发现 schema 仍存在/残留对象数大于 0，`cleanup_ok=false`，并把详情写入 `post_test.cleanup_error`。
- 清理在以下路径都会执行：
  - 正常 `test_doing` 结束；
  - `pre_test` 失败提前返回；
  - 运行期间的异常（通过作用域清理守卫在栈展开时执行）。
- 清理结果写入：
  - `summary.json` 的 `post_test` 节点；
  - `<run_dir>/post_test_cleanup.json` 台账（包含 schema、是否尝试 DROP、探针结果、残留对象数、策略等）。

### 5.2 证据目录

一次运行（`--evidence-dir=ROOT`）会生成唯一目录：

```text
run-YYYYMMDD-HHMMSS-PID/
├── manifest.json              # 脱敏目标、种子、版本、方言、初始 RNG 文件
├── summary.json               # 汇总计数、family 矩阵、pre_test/post_test、错误组、核验
├── queries.jsonl              # 每条生成的语句（SQL、状态、SQLSTATE、耗时、结果摘要...）
├── errors.jsonl               # 去重后的错误组与首条复现上下文（每行一个 JSON 错误组；与 summary.errors 同源；classifications 保留每一类计数）
├── rng_state.initial          # 运行开始时的 smith::rng 状态（--rng-state 可加载）
├── pre_test_fixture.sql       # pre_test 成功创建的完整 DDL/DML
├── pre_test_objects.json      # pre_test 对象清单
├── post_test_cleanup.json     # post_test 清理台账与残留探针
└── repro/
    ├── error-<index>.sql       # 错误组首个示例 SQL
    └── error-<index>.rngstate  # 生成该示例 SQL 前的 RNG 状态（有记录时）
```

`summary.json` 同时保存 `pre_test`（是否启用、是否 active、是否 ok、schema、fixture_sql、created、failures、objects）与 `post_test`，便于机器读取和 CI 判定。

### 5.3 复现失败的上下文

- 错误组去重键为 SQLSTATE + 归一化消息指纹；每个错误组保存首条示例的 family、index、SQL、耗时、SQL 文件路径和 RNG 状态文件路径。
- 对 `unexpected_error`、`timeout`、`result_mismatch`，在生成语句前保存序列化 RNG 状态：
  - 若失败发生在 `pre_test` 夹具之后，重放时传 `--pre-test-schema=<summary.json 中 pre_test.schema 的原值>`（只允许安全标识符且必须以 `sqlsmith_pt_` 开头），让 `pre_test` 在新进程中重建**同名**隔离 schema，避免默认按新 PID 命名导致 SQL 中 schema 名不一致；也可以先手工执行 `pre_test_fixture.sql` 恢复测试对象；
  - 再使用 `--rng-state=@<run_dir>/rng_state.initial`（从运行开始复现整条序列）或 `--rng-state=@<run_dir>/repro/error-<index>.rngstate`（靠近该语句的随机状态）配合相同的 `--generator`、`--seed`、`--pre-test-schema` 与 `--max-queries=1` 重放；
  - 具体错误以 `repro/error-<index>.sql` 和 `queries.jsonl` 中的原始 SQL 为准。
- 注意：`--rng-state` 只恢复 SQLsmith 的 PRNG 状态；重放时目录对象列表必须与失败运行一致，因此必须使用相同的 `--pre-test-schema` 重建同名夹具（或先执行同一份 `pre_test_fixture.sql`），否则 schema 名、对象 OID 排序差异都可能导致后续随机选择不同。

---

## 6. 配置与典型运行方式

### PostgreSQL 16

```sh
./build/sqlsmith \
  --target="host=/tmp/sock_pg16 port=55432 user=rjdb password=... dbname=pg_fuzz_test" \
  --generator=pg \
  --seed=4242 \
  --max-seconds=300 \
  --evidence-dir=/tmp/pg-run \
  --require-test-db
```

### IvorySQL 6.0 Oracle 兼容模式

```sh
./build/sqlsmith \
  --target="host=/tmp/sock_ivora port=55435 user=rjdb password=... dbname=pg_fuzz_test" \
  --generator=ivorysql_oracle \
  --seed=4242 \
  --max-seconds=300 \
  --skip-file=docs/skip-known-coredump.list \
  --evidence-dir=/tmp/ivory-oracle-run \
  --require-test-db
```

常用相关选项：

| 选项 | 作用 |
| --- | --- |
| `--pre-test[=0\|1]` | 默认开启；`0/false/off` 关闭；与 `--dry-run` 互斥 |
| `--pre-test-schema=NAME` | 复现时固定 `pre_test` schema 名（必须匹配 `sqlsmith_pt_*` 安全标识符），用于和失败运行保持同名夹具 |
| `--rng-state=STATE\|@FILE` | 从序列化状态恢复 `smith::rng`，用于复现 |
| `--skip-file=FILE` | 跳过已知导致 coredump 的函数/package/功能（例如 `docs/skip-known-coredump.list`） |
| `--max-queries=N` / `--max-seconds=N` | `N=0` 时只运行 `pre_test`/`--verify` 与清理 |
| `--evidence-dir=DIR` | 生成完整证据目录 |
| `--verify` | 额外运行独立真库语义核验（会复用 `pre_test` 上下文） |

---

## 7. 测试与验收

自动化检查：

- `ctest --output-on-failure`：包含 `live_pretest_unit`（package 解析、类型值域、TPC-C/随机夹具、确定性、清理 SQL）、`report_minimizer_unit`（错误分类、证据、复现文件、RNG 状态、脱敏、最小化）以及 CLI/grammar/depth/coverage 测试。
- `test_live_cli.py`：无 `SQLSMITH_TARGET` 时做静态契约检查；设置目标后做 dry-run 证据检查。
- 真实数据库验证（PostgreSQL 16、IvorySQL 6.0 Oracle 兼容模式）：
  - 验证 `pre_test` 默认启用、32+ 夹具成功创建、目录刷新后随机 SQL 引用隔离 schema 对象；
  - 检查清理后 `sqlsmith_pt_%` schema 数为 0、`post_test.cleanup_ok=true`；
  - 运行较长时间随机测试并加载跳过清单，确认无意外 coredump 或环境残留。

---

## 8. 当前边界与后续优化

- 真实 Oracle（`--generator=oracle`）当前优先级最低，未作为本设计的主要验收目标；后续优化重点是补足真实 Oracle 环境对比与官方语法覆盖。
- 随机 DDL 中仍有少量语句使用不带 schema 的对象名；通过 DUT `search_path` 与隔离 schema 清理兜底，但不能保证所有多语句/会话级操作后都 100% 留在隔离 schema（因此清理探针会如实报告残留）。
- 某些 IvorySQL 尚未支持的 Oracle 语法（例如 `GOTO`、`PIVOT` 等）会作为 `unexpected_error` 暴露，这是兼容性测试的预期行为；如确认为已知 coredump/不可恢复缺陷，可通过 `--skip-file` 加入跳过清单。
- 类型值域目前覆盖常用标量类型与枚举/domain；数组、复合类型、范围类型未纳入随机 literal 生成，仍由原有查询生成路径覆盖。