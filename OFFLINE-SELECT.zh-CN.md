# SQLsmith 原生离线 SELECT 结构验证

同一个 `sqlsmith` 二进制、同一套 C++ 目录和表达式类型。离线入口从内置合成表取列，原入口从目标数据库获取目录。两者不共用语句调度或执行循环。离线模式不调用 Python 生成 SQL，不需要启动数据库。

```sh
./sqlsmith --offline-select --seed=0
./sqlsmith --offline-select --seed=2
./sqlsmith --offline-select --all
./sqlsmith --offline-select --help
python3 test_offline_select.py ./sqlsmith
```

使用 CMake 时，运行构建目录内的 `sqlsmith`。开启 `BUILD_TESTING` 后，执行 `ctest --test-dir build --output-on-failure`（将 `build` 换成实际构建目录）。C++ 绑定测试无须 Python；若配置时能找到 Python，CTest 还会运行真实 CLI 测试。

## 哪些部分与 SQLsmith 共用

1. `sample_catalog : schema` 在进程内注册两张只读表、`int4`、`int8`、`bool`、两个比较运算符以及 `COUNT(*)`。用 `schema::fill_scope` 建立表目录；表别名使用 `aliased_relation`，派生表只暴露投影得到的 `relation`。
2. 列先经 `scope::refs_of_type` 和 `sqltype::consistent` 过滤。原入口从候选中随机选列；离线模式按样例所需的别名和列名精确选择。两边最后都由 `column_reference` 赋类型并输出。相关子查询可见外层行，普通派生表不继承外层行别名。
3. `=` 与 `>=` 的签名都是 `(int4,int4) → bool`。离线模式在 `schema::index` 中同时核对符号和类型，用原生 `comparison_op::out` 输出。逻辑运算、NULL 检查等受限节点沿用 `bool_binop` / `bool_expr`，整棵树可由 `prod_visitor` 遍历。
4. 样例依然由固定的 `build` 构造，不调用 `statement_factory`。例如 `b.bucket = i.bucket` 若错误地变成 `b.bucket = b.bucket`，即使类型一致也会因缺少外层关联键被拒绝。绑定失败返回 1，不输出半份 JSON。成功时保留 v1 的 JSON 字段和种子映射。

## 验证口径

- **pre_test**：在进程内装载固定合成 schema 内容：5 条 `sample_items` 和 3 条 `sample_buckets`。没有建库、建表、安装函数或建立连接。
- **doing_test**：确定性种子选择合法语句树，或用 `--all` 穷举有限样例。覆盖普通投影、比较过滤、含 NULL 的过滤、两种派生聚合、相关 EXISTS／NOT EXISTS 及其带内层过滤的结构。内存模型按原始样例计划求值，与独立预期行比对。输出 SQL 由绑定后的树生成，另有 CLI 检查；内存模型不解析 SQL，不是数据库执行结果。
- **post_test**：报告匹配变体数／已计划数、已匹配结构数／内置结构数，并明确标注 `database_executed: false`、`syntax_production_coverage: null`。全部固定结构共 8 种、18 个合法实例。不同种子可能选中同一个实例；C++ 的种子映射不承诺和旧 Python 原型一致。

所有 SQL 都是最多一层嵌套的只读 SELECT；输出 SQL 不是执行许可。本模式不接受 `--target`、连接串、任意 schema／SQL／语法文件或其他运行参数，也不做 DDL、DCL、PL、并发、通用 fuzz 或真正的 PostgreSQL/IvorySQL 语法覆盖。任何混用退出 2；模型不匹配退出 1。原版的 `--dry-run` 仍是原有逻辑，不能当成这个无连接入口。

## PostgreSQL、IvorySQL Oracle 方言与过程体

保留原命令的 v1 JSON、种子映射和 18 个基线变体。显式给出方言可启用新增分支，依然只生成、不连接或执行：

```sh
./sqlsmith --offline-select --profile=postgres --kind=select --seed=17
./sqlsmith --offline-select --profile=ivory-oracle --kind=select --all
./sqlsmith --offline-select --profile=postgres --kind=procedure --seed=17
./sqlsmith --offline-select --profile=ivory-oracle --kind=procedure --all
```

`--kind=select` 可省略。`--seed=<uint32>` 先抽语句树家族，再抽有限节点变体。相同方言、类型和种子会输出相同结果。`--all` 枚举对应配置的有限空间；不扫描外部语法文件，不抽样任意表或 SQL。两种模式不能混用。

| 配置 | 家族 | 独立形态 | 变体 |
| --- | ---: | ---: | ---: |
| PostgreSQL 16.4 SELECT | 9 | 11 | 37 |
| IvorySQL 6.0 Oracle 模式 SELECT | 9 | 11 | 37 |
| PostgreSQL 16.4 PL/pgSQL 过程体 | 6 | 6 | 24 |
| IvorySQL 6.0 PL/iSQL 过程体 | 6 | 6 | 24 |

- **SELECT**：内连接／左连接、空值缺省值、搜索式 CASE、DISTINCT、分组 HAVING、排序分页、非递归 CTE、IN／NOT IN 子查询。新增树仍通过 SQLsmith 原生目录、类型、列绑定和比较表达式。分页按唯一的合成 ID 排序，左连接与 IN 对 NULL 有独立金样。
- **方言选择**：PostgreSQL 配置输出 `COALESCE` 和 `LIMIT ... OFFSET ...`；IvorySQL Oracle 配置输出 `NVL` 和 `OFFSET ... ROWS FETCH NEXT ... ROWS ONLY`。分页是**输出偏好**，不是声称另一边不支持；只核验所列版本。
- **过程体**：两方言本轮使用同一共同子集，从受限节点组装声明、局部整数赋值、IF/ELSIF、搜索式 CASE、嵌套块、NULL 空操作和裸 RETURN（含提前返回）。JSON 中是 `body`，不是可独立提交的 SQL；无 `CREATE PROCEDURE`、DDL 包装、动态 SQL、过程调用或数据库级副作用。局部变量末值来自独立的内存解释模型。
- **核验边界**：`post_test` 的家族、形态和变体来自实际生成；不是语法生产式覆盖率。交付证据中还有版本锁定 Bison SQL LR 表复放，以及两套 PL 文件的指定产生式核对。这两项均不等于调用 PG/Ivory 原生解析器或执行数据库。原生解析器和实际执行没有运行，报告仍显示 `parser_validation: NOT_RUN`、`database_executed: false` 和 `syntax_production_coverage: null`。

参考：[PostgreSQL 16 SELECT](https://www.postgresql.org/docs/16/sql-select.html)、[PL/pgSQL 控制结构](https://www.postgresql.org/docs/16/plpgsql-control-structures.html)、[IvorySQL 6.0 的 PL/iSQL](https://docs.ivorysql.org/en/ivorysql-doc/v6.0/oracle_compatibility/compat_function_procedure)。

## 在一个原生进程内跑 pre_test、doing_test、post_test

`--pipeline` 启用三阶段 v3 报告。必须指定方言，保留已有 v1/v2 命令和成功输出：

```sh
./sqlsmith --offline-select --pipeline --profile=postgres --all
./sqlsmith --offline-select --pipeline --profile=ivory-oracle --seed=17 --fixture=duplicate-null
./sqlsmith --offline-select --pipeline --profile=ivory-oracle --kind=procedure --all
```

1. **pre_test** 装配并检验固定的内存目录和合成行。SELECT 预置 `baseline`、`duplicate-null`（右表重复匹配、含 NULL）、`empty-buckets`、`empty-items`。无 `--fixture` 时，全量跑四组；指定种子则复现一组和一条语句。可以用 `--fixture` 固定某组；它不接受路径或外部数据。过程体单独预置四个局部整数初值，不造表。
2. **doing_test** 复用现有 SQLsmith 的方言树、类型和绑定；变更夹具不改变同一编号的 AST 或 SQL。每个“夹具 × 变体”的实测都以独立预期比对。全量 SELECT 每方言 37 个变体 × 4 个夹具 = 148 次；过程体每方言 24 次。重复 JOIN 行、NULL 的三值逻辑和空选集均有专用预期。
3. **post_test** 按实测分别统计变体、家族、树结构和试验次数。用 `trial_pass_rate: {matched, observed}` 表示实际分子、分母；没有观察则为 `null`，不是 100%。pre 失败时跳过 doing，doing 中断时保留已经观察的试验，模型不吻合或生成不足也失败。报告的 `phase_order` 为实际开始的阶段，`error.stage` 标出阻塞，`exit_code` 与进程一致（0 通过、1 失败；不合法参数在进入管线前退出 2）。

固定用例不计入生成统计；四组夹具重复验证不能把同一棵树算成四个语法变体。此入口既不执行输出 SQL/过程体，也不接收目标数据库、自定义语法文件或 SQL。数据库与外部解析都明确为 `NOT_RUN`。原来没有 `--pipeline` 的 v1/v2 报告不变。

## `--breadth`：扩展原生语法树

用同一三阶段管线验证更多结构，原来的 v1、v2 及默认 v3 结果不变：

```sh
./sqlsmith --offline-select --pipeline --breadth --profile=postgres --all
./sqlsmith --offline-select --pipeline --breadth --profile=ivory-oracle --fixture=duplicate-null --seed=17
./sqlsmith --offline-select --pipeline --breadth --profile=ivory-oracle --kind=procedure --all
```

- **SELECT** 新增 FULL OUTER JOIN、UNION／INTERSECT／EXCEPT 各自的默认去重与 ALL 组合、ROW_NUMBER（带或不带 PARTITION BY）、滑动 ROWS 帧上的 COUNT。真实 AST 复用 SQLsmith 的列、类型、比较和输出；集合运算仍受限于两张合成表各一列的已校验投影。原有 9 家族一起运行，每方言 13 家族、49 个生成变体、22 种结构；四种合成夹具共 196 次验证。
- **过程体** 新增有限整数 FOR、保证收敛的 WHILE，以及有界 FOR 内的 CONTINUE WHEN 和 EXIT WHEN。包含原有过程体每方言共 10 家族、40 个变体；不产生 DDL 包装，不安装或执行数据库过程。输出并不包含动态 SQL 或可配置循环上限。
- **有效证据**：全量继续单独列出生成变体与夹具试验次数。验收另以独立计数模型比对集合 NULL/重复值、FULL JOIN 两侧未配对行、窗口起点和跳出/提前结束。Bison LR 表可复放实际生成的 SELECT，过程体只做已发布语法产生式核对和内存行为验证。它们不是原生解析器、真实库执行，也不代表全语法覆盖。
