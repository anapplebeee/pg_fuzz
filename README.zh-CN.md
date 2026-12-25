# pg_fuzz

[English](README.md) · [兼容性回归指南](compat_regression/README.zh-CN.md) · [SQLsmith 原始文档](README.org)

用同一组小规模、可复现的 SQL 用例验证 **PostgreSQL** 和 **IvorySQL**，逐项看清预期值、实测值和差异。固定回归套件独立于原有 [SQLsmith](https://github.com/anse1/sqlsmith) C++ 代码，不需要编译或调用 SQLsmith。

## 各组件的职责

| 组件 | 职责 |
| --- | --- |
| 原生 C++（`sqlsmith --offline-select`） | 通过 SQLsmith 的 AST 生成 SQL，并在内存夹具上核对；这个命令不把生成语句交给数据库执行。 |
| [固定兼容性用例与核验](compat_regression/README.zh-CN.md) | `corpus.py` 定义固定语句与预期，`run.py` 生成计划、复核已保存的回执，`verify_local.py` 在一次性单用户测试库执行计划。该套件不调用 SQLsmith。 |
| [生成用例执行核验器](compat_regression/verify_generated_nulls.py) | 接收原生生成器的限定输出，在一次性测试库执行，并按顺序逐行核对实测结果与独立预期。不是另一套 SQL 生成器。 |
| Python `test_*.py` 脚本 | 测试驱动，不是另一套业务入口。部分测试需要原生可执行文件，`compat_regression.test_run` 则无需它即可检查固定回执。 |

原生流程和固定回归报告都沿用三阶段命名，但内存核验通过不能替代真库结果，也不能证明固定回归的回执有效。

## 原生 SQLsmith：离线 SELECT

[编译 SQLsmith](README.org) 后，在构建目录执行 `./sqlsmith --offline-select --all` 或 `./sqlsmith --offline-select --seed=0`。该入口使用原生目录、作用域与类型化表达式，绑定两张合成表上的 8 种 SELECT 结构、18 个变体。它不连接数据库、不进入原版随机语句调度。加 `--profile=postgres` 或 `--profile=ivory-oracle` 可启用新增树：每方言新增 9 类 SELECT、37 个变体；指定 `--kind=procedure` 则输出 6 类过程体、24 个变体，只生成不安装。匹配数只代表内存核验，既不是语法覆盖率，也不计入下方的真库矩阵。详见[绑定原理与验证口径](OFFLINE-SELECT.zh-CN.md)。

显式指定方言并加 `--pipeline`，同一进程依次做 `pre_test → doing_test → post_test`：准备合成目录和数据，复用原生成树，分别计生成变体和实际试验。SELECT 全量是 37 个变体 × 4 组夹具，不是 148 种语法；过程体各 24 次。外部解析和数据库均不运行。加 `--breadth` 可把 FULL OUTER JOIN、各集合运算及其 ALL、窗口和有界过程循环纳入；每方言 49 个 SELECT 变体（196 次夹具试验），过程体 40 次。

## 固定回归套件快速开始

在仓库根目录使用 Python 3.10+，只依赖标准库。下面两条命令**不需要数据库**：

```sh
python3 -B -m unittest -v compat_regression.test_run
python3 compat_regression/run.py plan --profile ivory-oracle --seed 17
```

列计划只会得到 `NOT_RUN`。实际执行时，在 Linux 上用普通用户运行，把 `--bindir` 替换为**可信本地安装**中同时包含 `initdb` 和 `postgres` 的目录：

```sh
python3 compat_regression/verify_local.py --profile postgres \
  --bindir /opt/postgresql/16/bin --seed 17 --evidence pg-run-17
```

每次运行都新建临时数据库集群，以单用户模式执行，不启动监听。结束时回滚、检查清理结果并移除临时集群。入口不接受数据库地址、现有数据目录或外部 SQL。`--evidence` 把 SQL、原始输出和 JSON 报告写入**新目录**。之后可以离线复核：

```sh
python3 compat_regression/run.py post_test --profile postgres \
  --seed 17 --receipt pg-run-17/receipt.out
```

## 实测结果

下表是**固定功能用例的匹配数**，不是语法覆盖率。每个种子都完整执行对应模式下的用例。种子 `0`、`4`、`17` 分别使用三组不同的合成整数和执行顺序。

| 模式 | 测试版本 | 每个种子的匹配数 | 验收退出码 |
| --- | --- | ---: | ---: |
| `postgres` | PostgreSQL 16.4 | 47 / 47 | 0 |
| `ivory-pg` | IvorySQL 6.0，PG 模式 | 47 / 47 | 0 |
| `ivory-oracle` | IvorySQL 6.0，Oracle 模式 | 60 / 61 | 2 |

**为什么返回 2？** Oracle 模式下，三次 `ora_topn_rownum` 都得到 `[2, 1]`，而不是 `[3, 2]`。同一份数据用 `FETCH FIRST` 和 `ROW_NUMBER` 均得到 `[3, 2]`。这个现象与已有 [IvorySQL #3789](https://github.com/IvorySQL/IvorySQL/issues/3789) 一致。即使数据库进程正常退出，验收仍保留 [Oracle 文档规定的预期](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ROWNUM-Pseudocolumn.html)，报告 `MISMATCH`。未运行 Oracle Database 实例。

共 **69 个不同用例 ID**：39 个共用、8 个 PG 语义专用、22 个 IvorySQL Oracle 模式专用。涉及多表连接、嵌套子查询、分组、窗口、分区、继承、触发器、DML 返回值、存储过程、日期和 NULL。更换种子重复执行不会增加用例种类。详见[模式矩阵和报告说明](compat_regression/README.zh-CN.md)。

## 项目结构与许可

- [`compat_regression/`](compat_regression/)：固定用例、离线核验、一次性本地执行器和测试。
- [`README.org`](README.org)：保留 SQLsmith 原始构建说明、作者和风险提示。上游 C++ 工具的用途与执行风险不同，其运行路径没有计入上面的验收结果。
- SQLsmith 原作者为 Andreas Seltenreich。本项目保留 [GPLv3 许可证](COPYING)。

### 原生生成 → 真库执行 → 逐行核对

```sh
./build/sqlsmith --offline-select --pipeline --null-branches --profile=postgres --seed=17
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --profile postgres --bindir /path/to/postgresql-16/bin --evidence ./pg-nulls-report
python3 compat_regression/verify_generated_nulls.py --sqlsmith ./build/sqlsmith \
  --profile ivory-oracle --bindir /path/to/ivorysql-6.0/bin --evidence ./ivory-nulls-report
```

本轮覆盖 NULLIF 的投影和过滤，两种参数顺序或两种谓词结构，三个常量。默认每库执行 12 个变体 × 4 组合成夹具 = 48 次；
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

`./sqlsmith --grammar-coverage` 当前报告 106 个已注册家族，按顶层 `stmt:` 产生式口径覆盖 PostgreSQL 16 `90/124`、IvorySQL 6.0 PG 模式 `90/125`、Oracle 模式 `94/129`；这是顶层产出式计数，不等于子产生式或函数签名覆盖。部分 DCL/管理类家族（角色、过程语言、访问方法、事件触发器等）要求目标是一次性测试库且连接用户具备 CREATEROLE/超级用户权限；DUT 每条生成的语句都在事务中执行后回滚。

测试 IvorySQL Oracle 模式时，应连接数据目录 `ivorysql.conf` 中 `ivorysql.port` 配置的独立 Oracle 端口（例如 `55435`）。生成器根据连接上的 `ivorysql.compatible_mode = oracle` 自动选择 `ivory_oracle_generator`，不再在会话内执行 `SET ivorysql.compatible_mode TO oracle`。离线 SELECT/过程体管线继续使用其有界的独立 profile 模型，不把离线内存核验当作真库执行覆盖。
