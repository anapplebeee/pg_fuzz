# pg_fuzz

[English](README.md) · [SQLsmith 原始文档](README.org)

`pg_fuzz` 是基于 [SQLsmith](https://github.com/anse1/sqlsmith) 的 fork，扩展为面向 **PostgreSQL** 和 **IvorySQL**（含 Oracle 兼容模式）的可复现随机 SQL 功能测试工具。它使用原生 C++ SQLsmith AST 生成 SQL，在一次性测试库中执行生成语句，并对部分生成族提供有界的独立结果核验；不维护固定 SQL 回归语料库。

## 各组件的职责

| 组件 | 职责 |
| --- | --- |
| 原生 C++（`sqlsmith`） | 通过方言生成器和语句家族注册扩展 SQLsmith，根据目录元数据和类型化 AST 生成随机 SQL，并可选地在测试库执行；`--grammar-coverage` 报告已注册语句家族和顶层 `gram.y` 产生式覆盖。 |
| 原生 C++（`sqlsmith --offline-select`） | 通过 SQLsmith AST 生成限定 SQL，并在内存夹具上核对；这个命令不把生成语句交给数据库执行。 |
| [生成用例执行核验器](compat_regression/verify_generated_nulls.py) | 接收原生生成器的限定输出，在一次性测试库执行，并按顺序逐行核对实测结果与独立预期。不是另一套 SQL 生成器。 |
| Python `test_*.py` 脚本 | 测试驱动，不是另一套业务入口。部分测试需要原生可执行文件。 |

## 原生 SQLsmith：离线 SELECT

[编译 SQLsmith](README.org) 后，在构建目录执行 `./sqlsmith --offline-select --all` 或 `./sqlsmith --offline-select --seed=0`。该入口使用原生目录、作用域与类型化表达式，绑定两张合成表上的 8 种 SELECT 结构、18 个变体。它不连接数据库、不进入原版随机语句调度。加 `--profile=postgres` 或 `--profile=ivory-oracle` 可启用新增树：每方言新增 9 类 SELECT、37 个变体；指定 `--kind=procedure` 则输出 6 类过程体、24 个变体，只生成不安装。匹配数只代表内存核验，不是语法覆盖率。详见[绑定原理与验证口径](OFFLINE-SELECT.zh-CN.md)。

显式指定方言并加 `--pipeline`，同一进程依次做 `pre_test → doing_test → post_test`：准备合成目录和数据，复用原生成树，分别计生成变体和实际试验。SELECT 全量是 37 个变体 × 4 组夹具，不是 148 种语法；过程体各 24 次。外部解析和数据库均不运行。加 `--breadth` 可把 FULL OUTER JOIN、各集合运算及其 ALL、窗口和有界过程循环纳入；每方言 49 个 SELECT 变体（196 次夹具试验），过程体 40 次。

## 在真实测试库运行随机 SQL

编译原生可执行文件后，将 `--target` 指向一次性测试库。生成的语句在事务中执行并回滚；`VACUUM` 等 PostgreSQL 不允许在事务块中执行的维护语句在一次性实例上以自动提交方式运行。请使用专用测试库，连接用户仅具备所选语句家族所需权限，不要连接生产数据。

```sh
./build/sqlsmith \
  --target="host=/path/to/socket port=PORT user=USER dbname=postgres" \
  --max-queries=10000 --seed=17 --verbose --dump-all-queries
```

测试 IvorySQL Oracle 模式时，应连接数据目录 `ivorysql.conf` 中 `ivorysql.port` 配置的独立 Oracle 端口（例如 `55435`）。生成器根据连接上的 `ivorysql.compatible_mode = oracle` 自动选择 `ivory_oracle_generator`，不在会话内执行 `SET ivorysql.compatible_mode`。

## 项目结构与许可

- [`dialect.hh`](dialect.hh)、[`dialect.cc`](dialect.cc)、[`ivory_oracle.hh`](ivory_oracle.hh)、[`ivory_oracle.cc`](ivory_oracle.cc)：PostgreSQL 与 IvorySQL Oracle 方言生成器。
- [`grammar_ext.cc`](grammar_ext.cc)、[`oracle_grammar.cc`](oracle_grammar.cc)：原生语句家族实现及 Oracle 专用家族。
- [`compat_regression/`](compat_regression/)：生成用例数据库核验器及其 Python 测试驱动。
- [`README.org`](README.org)：保留 SQLsmith 原始构建说明、作者和风险提示。上游 C++ 工具的用途与执行风险不同。
- SQLsmith 原作者为 Andreas Seltenreich。本项目保留 [GPLv3 许可证](COPYING)。

### 原生生成 → 真库执行 → 逐行核对

```sh
./build/sqlsmith --offline-select --pipeline --null-branches --profile=postgres --seed=17
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --profile postgres --bindir /path/to/postgresql-16/bin --evidence ./pg-nulls-report
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --profile ivory-oracle --bindir /path/to/ivorysql-6.0/bin --evidence ./ivory-nulls-report
```

覆盖 NULLIF 的投影和过滤，两种参数顺序或两种谓词结构，三个常量。默认每库执行 12 个变体 × 4 组合成夹具 = 48 次；
加 `--seed=17` 可重放单例。核验器只接收该生成器限定的 12 个只读变体，在新建的单用户临时库执行其实际输出，
逐行核对顺序、重复值、NULL 和空结果。预期值独立计算；错误、缺收据、结果不符均返回 1。证据目录不可覆盖。
此数字不是全库语法覆盖率；不执行过程体，不连接任何已有数据库，也不构成与 Oracle Database 的对照。

### Oracle 模式三值逻辑和函数目录

```sh
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --suite truth-branches --profile ivory-oracle --bindir /path/to/ivorysql-6.0/bin \
  --evidence ./ivory-truth-report
```

PostgreSQL 16 可用 `--profile postgres` 走标准 `IS NOT TRUE` 对照。原生 C++ 生成投影/过滤、两种比较及三个常量，
每库 12 变体 × 4 夹具；均包含针对 TRUE、FALSE、NULL 三种结果的检查。IvorySQL 本机回执另外按注册签名列出
`sys` 或 `ivorysql_ora` 扩展成员，此语句族实际只覆盖其中的 `sys.lnnvl(boolean)`，其余只盘点、不批量调用。
该目录不是 Oracle Database 函数全集，也不包含不以函数注册的语法表达式或核心 PostgreSQL 函数。

### 方言生成器分层

原生随机生成器通过 [`dialect.hh`](dialect.hh) 中的策略层级区分方言：`pg_generator` 提供 PostgreSQL 默认行为，`ivory_oracle_generator` 定义在独立的 [`ivory_oracle.hh`](ivory_oracle.hh)/[`ivory_oracle.cc`](ivory_oracle.cc) 中并继承自它，只覆盖 Oracle 兼容差异；Oracle 专有语句家族（package、package body、ALTER PACKAGE、type body）放在独立的 [`oracle_grammar.cc`](oracle_grammar.cc) 中，仅由 `ivory_oracle_generator` 注册，不混入 PostgreSQL 家族表。`schema` 持有 `grammar_generator`，语句家族过滤、列名渲染、类型转换、COALESCE/操作符约束、MERGE 子句、DDL/过程语法以及目录查询都通过虚函数分派；共享 AST、表达式和语句生产不复制。

`./sqlsmith --grammar-coverage` 当前报告 125 个已注册家族，按顶层 `stmt:` 产生式口径覆盖 PostgreSQL 16 `109/124`、IvorySQL 6.0 PG 模式 `109/125`、Oracle 模式 `113/129`；这是顶层产生式计数，不等于子产生式或函数签名覆盖。部分 DCL/管理类家族（角色、过程语言、访问方法、扩展、外部数据包装器、事件触发器、表空间和数据库选项等）要求目标是一次性测试库且连接用户具备 CREATEROLE/超级用户权限；除 `VACUUM` 以自动提交方式执行外，DUT 每条生成的语句都在事务中执行后回滚。离线 SELECT/过程体管线继续使用其有界的独立 profile 模型，不把离线内存核验当作真库执行覆盖。