# 语法树随机 SQL 生成设计

## 1. 背景与原则

`pg_fuzz` 的目标是按数据库方言语法随机组合 SQL，而不是把某条 SQL 作为固定骨架、只替换其中的常量或标识符。早期部分生成器存在如下写法：

```cpp
q = "select " + a + " from dual minus select " + b + " from dual";
```

这类写法的结构是固定的，随机性只体现在参数上，容易造成：

- 结构覆盖单一，长期只命中少数语法路径；
- 生成器回避高风险子句，难以发现兼容性 bug；
- 参数值退化成固定范围，无法覆盖边界值和失败值；
- 不同实验之间结构不可比较，无法度量真实语法覆盖。

因此当前实现统一采用 `grammar_tree` 语法树：

- 终端（关键字、标识符、字面量）是可复用的最小节点；
- 序列节点按语法顺序组合子节点；
- 选择节点在备选语法分支间随机构造；
- 可选节点按概率决定是否生成子句；
- 重复节点按随机次数生成列表，并随机选用分隔符；
- 语句在构建时一次性 `render` 为文本，保证过滤、去重、执行看到同一条 SQL。

## 2. `grammar_tree` API

头文件：`grammar_tree.hh`，实现：`grammar_tree.cc`。

| API | 作用 |
| --- | --- |
| `gt::text(s)` | 语法终端，如关键字片段、已渲染的子查询 |
| `gt::seq({...})` | 序列组合，严格按顺序拼接 |
| `gt::choice({...})` | 随机选择一条产生式分支 |
| `gt::optional(child, percent)` | 按百分比生成可选子句 |
| `gt::repeat(child, sep, min, max)` | 随机次数、随机分隔符重复 |
| `gt::render(node)` | 将语法树渲染成一条 SQL |
| `gt::identifier(prefix, max_length)` | 生成唯一随机标识符 |
| `gt::quoted_text(min, max, allow_empty)` | 按长度范围生成随机字符串字面量 |
| `gt::int_literal(low, high)` | 按类型范围生成随机整数 |
| `gt::bool_literal()` | 随机布尔字面量 |

语法树节点可以在多个分支间共享，`choice` 只渲染被选中的分支；生成器中的随机名称通过
`gt::identifier` 获取，避免依赖全局固定名称。

## 3. 生成器接入情况

### 3.1 PostgreSQL 生成器

`grammar_ext.cc` 中的 PG 语句家族已经统一使用 `grammar_tree` 构造：

- 查询族：`grouped_select`、`set_query`、`recursive_cte_stmt`、`values_stmt`、
  `insert_select_stmt`、`delete_using_stmt`、`explain_stmt` 等；
- 语义受限参数：`schema_to_xml` / `schema_to_xmlschema` /
  `schema_to_xml_and_xmlschema` 的 schema 参数不再接受任意 `name` 类型值，
  而是从 `pg_catalog.pg_namespace` 随机查询真实存在的 schema 名；
- 事务/DDL/维护命令：`truncate_stmt`、`insert_default_stmt` 等；
- 原生扩展语法：CTE、窗口函数、GROUPING SETS、集合操作、INSERT/UPDATE/DELETE
  RETURNING、COPY、LISTEN/NOTIFY、扩展/物化视图/文本搜索等 45+ 家族；
- 低结构命令（如 `CHECKPOINT`、`LOAD`、`CREATE TRANSFORM`）已按 gram 的单产生式
  用 `gt::text/seq/choice` 构造；它们只有语法本身允许的选择，不再使用字符串拼接骨架。

### 3.2 IvorySQL Oracle 兼容生成器

`oracle_grammar.cc` 中语句家族结构全部由 `grammar_tree` 递归构造，包含但不限于：

- 查询族：`oracle_minus_stmt`、`oracle_connect_by_stmt`、`oracle_outer_join_stmt`、
  `oracle_pivot_stmt`、`oracle_keep_dense_rank_stmt`、`oracle_xmlagg_getclobval_stmt`、
  `oracle_structured_query_stmt`；
- PL/SQL 族：package 状态块、类型声明、记录类型、异常块、控制流、`FORALL`、
  `BULK COLLECT`、`EXECUTE IMMEDIATE`、`GOTO`、自治事务、`RAISE`、
  `RAISE_APPLICATION_ERROR`；
- 函数族：日期时间、正则表达式、转换函数、`UTL_RAW`/`UTL_MATCH`/`UTL_ENCODE` 系统函数矩阵；
- DDL/DML 族：`CREATE SYNONYM`、`INSERT ALL`、对象构造器、DBMS 事务保存点等。

每个家族都会随机组合以下维度：

- 查询形态：基础 SELECT、`SELECT * FROM (...)` 派生表、嵌套派生表、
  `WITH` CTE、`WHERE ROWNUM <= N`、`UNION ALL` 等；
- 子句组合：`WHERE`、`GROUP BY`（含 `ROLLUP`/`CUBE`/`GROUPING SETS`）、
  `HAVING`、`ORDER BY`、`LIMIT/FETCH`、`FOR UPDATE` 等；
- 标识符与参数：按调用点生成随机标识符，参数按类型范围/长度随机；
- 语句包装：检查语句通过 `oracle_condition_tree`/`oracle_check_query_varied`
  随机选择直接查询、派生表包装、CTE 包装等，但不会产生重复的 `WITH`。

#### 3.2.1 静态语法家族的实时目录约束

`oracle_grammar.cc` 中一部分语法家族（如系统函数矩阵、package 调用块、游标、
类型声明、`RAISE_APPLICATION_ERROR` 等）包含按 Oracle 语法编写的固定成员名。
为避免 `ivorysql_oracle` 生成 IvorySQL 实际不存在的函数、package 成员或类型，
这些家族在运行期通过 `oracle_live_catalog_active()` 判断当前是否需要遵循实时目录：

- 启用条件：生成器为 `ivorysql_oracle`，或生成器为 `oracle` 且开启
  `--skip-ivory-unsupported`；
- 目录来源：`pg_proc`、`sys.pg_package.pkgsrc` 以及当前 `scope` 中已加载的类型；
- 判断接口：`oracle_pkg_member_available`、`oracle_builtin_function_available`、
  `oracle_type_available` 与 `oracle_sql_references_unavailable_function`；
- 降级策略：优先选择目录中可用的成员/类型；若整个家族在当前目录下没有可用
  分支，则通过家族 `available` 谓语跳过该家族，或在随机表达式中回退到合法叶子，
  而不是生成不存在的对象名；
- 官方 Oracle 生成器（未开启 `--skip-ivory-unsupported`）不做该目录约束，
  仍按完整 Oracle 语法集合生成。

该约束只限制“对象是否存在”，不会过滤 IvorySQL 已登记但行为/语法尚不兼容的
语句家族，因此语法兼容缺口仍会由 `ivorysql_oracle` 和差分测试暴露出来。

### 3.3 Oracle 官方语法生成器

`oracle_official_grammar.cc` 中的 14 个 `oracle_official_*` 家族从 Oracle 21c 官方
语法类别出发，使用独立 `grammar_tree` 构造（集合运算、递归子查询因子、层次查询、
分组扩展、分析函数、行限制、SQL/JSON、XMLTABLE、MODEL、DDL、MERGE 等）。
该生成器与 `ivorysql_oracle` 分离，支持 `--skip-ivory-unsupported` 跳过 IvorySQL
未实现的功能。

### 3.4 生成器分层与 DDL 临时对象

生成器策略按多层抽象组织：

- `meta_generator`（`meta_generator.hh/.cc`）：方言无关基类，定义 `kind()`、
  目录绑定、公共 cast 判定入口、服务器版本快照（`server_version()`）和保守默认策略；
- `server_version`（`server_version.hh/.cc`）：解析 `select version()` 输出，得到
  PostgreSQL `major/minor/patch`、`version_num`、IvorySQL 版本号以及 openGauss
  版本号（支持 `(openGauss 8.0.0-RC1 ...)`、`PostgreSQL 9.2.4 (openGauss-1.0.0 ...)`
  与 `opengauss_version()` 兜底），并提供 PostgreSQL 版本家族选择策略（不依赖
  单独的 `SHOW server_version_num` 查询）；
- `pg_generator`（`dialect.hh/.cc`）：继承 `meta_generator`，显式声明 PostgreSQL
  策略（`DISTINCT ON`、UNLOGGED、PL/pgSQL、MERGE 多 WHEN 等）；
- PostgreSQL 版本家族按高版本继承低版本组织（高版本支持低版本语法）：
  `pg19_generator -> pg18_generator -> pg17_generator -> pg16_generator -> pg_generator`
  （箭头指向父类）。`schema_pqxx` 使用 `select version()` 的解析结果通过
  `make_generator(kind, version)` 选择：16.x → `pg16`、17.x → `pg17`、18.x → `pg18`、
  ≥19 → `pg19`，更低或未知版本回退到 `pg16`/通用基类；高版本类继承低版本策略，
  只覆盖或扩展自身版本差异，低版本基础策略自动被所有更高版本复用；
- `ivory6_oracle_generator` 因 IvorySQL 6.0 基于 PostgreSQL 19 而继承
  `pg19_generator`，只覆盖 IvorySQL Oracle 兼容差异，
  `version_tag()` 带上解析到的 IvorySQL 版本（如 `ivorysql_oracle_6.0`）；
  `opengauss_generator` 直接继承 `pg_generator`
  （`opengauss_generator -> pg_generator -> meta_generator`），因 openGauss 源自
  PostgreSQL 9.2 且语法/目录差异较大，只覆盖自身兼容差异（过滤 15 个不兼容家族、
  能力开关裁剪子句、无 `current_setting(text,bool)` / `regnamespace` / `format()` /
  `attgenerated`、`pg_proc.propackage` 过滤、目录列名统一双引号转义），并由
  `opengauss_grammar.cc` 注册 86 个 derived from openGauss `gram.y` 的原生 `og_*`
  语法树家族（含 29 个 `syntax_only` 管理类家族）；`oracle_official_generator`
  直接继承 `meta_generator`，不继承 PostgreSQL 策略。

`test_doing` 中的 DDL `CREATE` 家族（`create_index`、`create_policy`、
`create_statistics`、`create_trigger`、`create_rule`、`reindex`、
`alter_policy`、`alter_statistics`、`drop` 等）不再从 `pg_class`/`pg_attribute`
选取目标基表，而是用 `make_random_ddl_table()` 随机生成表名、列名（列类型仍来自
实时目录），并在同一语句内先 `CREATE TABLE` 再执行目标 DDL；语句在事务中回滚，
不依赖 `pre_test` 夹具，也不会残留对象。

## 4. 语义断言与定向覆盖的边界

以下部分不是“随机 SQL 语句骨架”，因此保留确定性片段：

- `oracle_targeted_checked_condition`、`oracle_builtin_matrix_condition`
  是根据 Oracle 函数语义生成断言表达式，期望值必须精确对应输入；函数参数由
  类型/长度/边界随机函数产生，外层语句仍由语法树随机包装；
- `oracle_bc_*` 家族是内置目录/package 目标生成器，必须按目标函数签名构造合法调用
  并验证返回值，调用名与参数类型由目录元数据驱动，值来自类型随机生成器；外层
  执行/检查包装使用随机语法树；
- `CHECKPOINT` 等单产生式语法在 gram 中只有一个合法结构，无法再增加子句选择，
  但仍通过 `grammar_tree` 构造。

## 5. 验证方法与结果

### 5.1 单元/源码回归

`test_native_grammar.py` 增加了语法树回归检查：

- 验证 `grammar_tree` 的 text/seq/choice/optional/repeat/identifier/quoted_text/int_literal API；
- 验证 Oracle 关键语句家族源码含 `gt::` 构造，防止回退为固定字符串拼接；
- 验证 datatype 声明、结构化查询等复杂家族保留随机场景；
- 验证生成器继承关系为 `pg19_generator -> pg18_generator -> pg17_generator
  -> pg16_generator -> pg_generator -> meta_generator`，以及
  `ivory6_oracle_generator -> pg19_generator -> pg18_generator -> pg17_generator
  -> pg16_generator -> pg_generator -> meta_generator`、
  `opengauss_generator -> pg_generator -> meta_generator` 与
  `oracle_official_generator -> meta_generator`；
- 验证 `schema_pqxx` 通过 `select version()` 解析版本（不存在 `SHOW
  server_version_num`）并按解析结果调用 `make_generator(selected_kind,
  parsed_version)`；
- 验证 DDL `CREATE` 家族使用 `make_random_ddl_table()` 生成目标对象，且不再调用
  `pick_user_base_table()`/读取 `base_tables`；
- 验证 openGauss 注册 86 个 `og_*` 家族、语法清单覆盖 `197/197` 顶层产生式
  （215 注册家族 / 183 可执行家族），并验证核心 `og_*` 家族使用 `grammar_tree` 构造。

### 5.2 真实数据库 smoke 与骨架多样性

远端 IvorySQL 6.0 Oracle 模式及 PostgreSQL 16 构建后执行：

- `cmake --build . -j4`：通过；
- `ctest --output-on-failure`：8/8 通过；
- PG16 smoke：生成 4817 条，unexpected=0；
- IvorySQL Oracle 模式 smoke：生成 6336 条，unexpected 为已知不支持语法/功能类别；
- `--pre-test=0` DDL 随机目标对象 smoke：PG16 500 条 unexpected=0，
  `create_index`/`create_policy`/`create_statistics`/`create_trigger`/`create_rule`/
  `reindex`/`alter_statistics` 均实际命中且全部 `ok`；IvorySQL Oracle 250 条中
  `create_index`/`create_policy`/`create_statistics`/`create_rule` 等随机目标对象语句
  也实际执行成功；
- 归一化常量与随机标识符后统计唯一骨架：Oracle 家族均不再是单一骨架；
  只有 PostgreSQL gram 本身只有单一结构的命令（如 `CHECKPOINT`、`LOAD`、
  `DROP TABLESPACE` 等）保持 1-2 个归一化骨架，它们使用语法树终端产生式。

### 5.3 复现命令

```bash
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

远端 smoke 脚本使用 `/tmp/run_smoke.sh`、`/tmp/run_ivora_smoke.sh`；骨架统计使用
`/tmp/analyze_skel.py <run_dir>`。