# 兼容性回归：运行与验收

[English](README.md) · [项目首页](../README.zh-CN.md)

## 如何运行

使用 Linux、普通系统用户、Python 3.10+。把示例路径替换成可信本地安装的 PostgreSQL 或 IvorySQL 二进制目录。`--bindir` 选择本地要执行的程序，不是目标数据库。每条命令都会创建独立数据目录，两个 IvorySQL 模式也不会共用集群。证据目录必须是新目录。

```sh
python3 compat_regression/verify_local.py --profile postgres \
  --bindir /opt/postgresql/16/bin --seed 17 --evidence pg17
python3 compat_regression/verify_local.py --profile ivory-pg \
  --bindir /opt/ivorysql/6/bin --seed 17 --evidence ipg17
python3 compat_regression/verify_local.py --profile ivory-oracle \
  --bindir /opt/ivorysql/6/bin --seed 17 --evidence iora17
```

在本次验收使用的 [IvorySQL 6.0 发布版](https://github.com/IvorySQL/IvorySQL/tree/2269591ea327cbf99e7db6f518ec6ecf67cdadee) 上，**最后一条命令会退出 2**，原因是下文的结果差异。遇到非零退出码，先看 `assessment`、`doing_test.cases` 和 `post_test.database_diagnostics`，不要直接忽略失败。

```sh
# 只查看固定计划和单用户模式输入，不执行数据库命令。
python3 compat_regression/run.py plan --profile ivory-oracle --seed 17
python3 compat_regression/run.py sql --profile ivory-oracle --seed 17

# 保持代码版本、profile、seed 一致，对保存的原始输出重新验收。
python3 compat_regression/run.py post_test --profile ivory-oracle \
  --seed 17 --receipt iora17/receipt.out
```

`run.py` 不连接数据库，默认模式 `postgres`、种子 `0`。`verify_local.py` 必须显式指定模式和二进制目录。`plan` 和 `sql` 退出 0 仅表示**生成成功**。SQL 是 [单用户模式](https://www.postgresql.org/docs/16/app-postgres.html) 的输入，每条命令占一个物理行。它不是 Oracle 客户端或 `psql` 脚本，过程块没有客户端单独使用的斜线结束符。

## 三阶段如何衔接

1. **pre_test：建立夹具。** [`corpus.py`](corpus.py) 明确列出临时对象、固定查询与单独编写的预期结果。执行器初始化 UTF-8、C 区域设置的新库，用 `postgres --single` 启动无监听后端。在事务里设置 UTC 并记录引擎、库模式、会话模式、空串设置和搜索路径。27 条准备语句只建立会话内临时对象和合成数据。正式检查前，先验 8 个计数和 3 个求和结果。
2. **doing_test：逐条执行。** 每项都有开始标记、保存点、可选的固定准备语句和一个结果数组。检查后回滚到本项保存点，避免增删改影响后续用例。种子是 32 位无符号整数，只决定顺序与三组取值之一，不改变 SQL 结构或抽掉用例。种子 `0`、`4`、`17` 分别使用 `(1,2)`、`(11,12)`、`(101,102)`。
3. **post_test：核对结果。** 结束时再次验证计数和求和。整个事务回滚后，检查当前临时模式是否残留 `cr_` 关系或例程，再移除临时数据库集群。[`run.py`](run.py) 核对计划指纹、回执唯一性和顺序、运行环境以及 JSON 值及类型。`true`、`1`、`1.0` 和 `"1"` 不等价。没有收到结果也不等于收到了空数组。

[本地执行器](verify_local.py) 只执行内置计划，不接受外部 SQL、连接串、角色、现有数据目录或额外服务参数。初始化和后端各限时 90 秒，单条语句限时 5 秒。原生报告包含进程退出码、两份二进制、SQL 和原始合并输出的 SHA-256。可选的 `--evidence` 目录保存 `plan.sql`、`receipt.out`、`report.json`。原生阶段失败时，仍保留已收到的用例统计供排查，但成功率为 `null`。请保留原件：离线复核只检查回执一致性，**不认证来源，也不替代原始退出码**。回执须为 UTF-8，最多 1 MiB。`pgcr-v2` 拒绝旧版或混合回执，`pgcr-v1` 回执请使用原提交复核。

## 三种模式与用例清单

| 检查项 | `postgres` | `ivory-pg` | `ivory-oracle` |
| --- | --- | --- | --- |
| 实测版本 | PostgreSQL 16.4 | IvorySQL 6.0（PG 19.0） | IvorySQL 6.0（PG 19.0） |
| 库模式 / 会话模式 | 均无此设置 | `pg` / `pg` | `oracle` / `oracle` |
| 空串转 NULL | 无此设置 | off | on |
| 搜索路径 | `pg_catalog, pg_temp` | `pg_catalog, pg_temp` | `sys, pg_catalog, pg_temp` |
| 触发器函数语言 | PL/pgSQL | PL/pgSQL | PL/iSQL |
| 共享 + 专用检查 | 39 + 8 | 39 + 8 | 39 + 22 |

[IvorySQL 模式](https://docs.ivorysql.org/en/ivorysql-doc/v6.0/about_ivorysql)以实际设置为准，不能只看命令行标签。Oracle 模式必须把 `sys` 放在 `pg_catalog` 前面，否则 `substr` 可能走到 PostgreSQL 重载。临时表和函数引用使用 `pg_temp`。三个模式下的触发器声明均为 `EXECUTE FUNCTION`。另一次准备阶段试验中，Oracle 风格 `FOR EACH ROW BEGIN … END` 内联写法未被接受，不计为已覆盖。

| 类别 | 主要检查 |
| --- | --- |
| 25 个共享查询 | 相关和嵌套[子查询](https://www.postgresql.org/docs/16/functions-subquery.html)、空集与 NULL、外连接与 LATERAL、[CTE](https://www.postgresql.org/docs/16/queries-with.html)、分组集、FILTER、[窗口函数](https://www.postgresql.org/docs/16/functions-window.html)、集合运算、JSON 空值与缺失键、闰年日期 |
| 14 个共享存储和 DML 用例 | [分区](https://www.postgresql.org/docs/16/ddl-partitioning.html)上下界、默认分区、跨分区更新、列表加范围子分区、[继承](https://www.postgresql.org/docs/16/ddl-inherit.html)与 ONLY、严格函数、[触发器副作用](https://www.postgresql.org/docs/16/plpgsql-trigger.html)、增删改 RETURNING 与更新前后可见性 |
| 8 个 PG 专用用例 | 空串、子串边界、带序号数组、ON CONFLICT 两条分支、CALL、匿名循环和游标 |
| 22 个 IvorySQL Oracle 模式专用用例 | 16 个 Oracle SQL 文档预期、5 个 [PL/iSQL](https://docs.ivorysql.org/en/ivorysql-doc/v6.0/oracle_compatibility/compat_function_procedure) 用例（函数、过程、匿名循环、嵌套函数、游标）、1 个 IvorySQL JSON 传输检查 |

`reference` 表示预期值依据，不是第二套数据库的实测记录。`oracle:NAME` 对应 Oracle 19c SQL 文档：[NULL](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/Nulls.html)、[SUBSTR](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/SUBSTR.html)、[INSTR](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/INSTR.html)、[NVL](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/NVL.html)、[NVL2](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/NVL2.html)、[DECODE](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/DECODE.html)、[LNNVL](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/LNNVL.html)、[ADD_MONTHS](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ADD_MONTHS.html)、[LAST_DAY](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/LAST_DAY.html)、[MONTHS_BETWEEN](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/MONTHS_BETWEEN.html)、[TO_DATE](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/TO_DATE.html)、[TRUNC](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/TRUNC-date.html)、[TO_NUMBER](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/TO_NUMBER.html)。另 3 个 Top-N 依据见下表。

## 如何判断是否通过

三个种子共 9 次初始化、9 次后端执行，原生退出码均为 0，夹具恢复和回滚清理均符合预期。PostgreSQL 共匹配 141/141 次，IvorySQL PG 模式 141/141 次，IvorySQL Oracle 模式 180/183 次。后者是**同一个差异重复出现三次**，不是三个不同的问题。

| 用例 | 按文档，编号 1、2、3 应返回 | IvorySQL 6.0 Oracle 模式，每个种子 | 结论 |
| --- | --- | --- | --- |
| [有序子查询 + ROWNUM](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ROWNUM-Pseudocolumn.html)，外层同样倒序 | `[3,2]` | `[2,1]` | `MISMATCH`，[已有 #3789](https://github.com/IvorySQL/IvorySQL/issues/3789) |
| [FETCH FIRST](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/SELECT.html) | `[3,2]` | `[3,2]` | `MATCH` |
| [ROW_NUMBER](https://docs.oracle.com/en/database/oracle/oracle-database/19/sqlrf/ROW_NUMBER.html) | `[3,2]` | `[3,2]` | `MATCH` |

共享用例 `coalesce_nullif_case` 验证 SQL 表达式 `COALESCE(NULL,0,4)=0`。`ora_number_transport` 则单独检查 IvorySQL 的类型、JSON 值和比较结果：`["number","0",true]`。该序列化行为不是 Oracle Database 的承诺。JSON 包装和显式整数投影仅用于传输结果，不代表完整的类型兼容性。

- 只有 `PASS` 使验收退出 0。`MISMATCH` 表示证据完整但值不符；`EXECUTION_ERROR` 包含数据库诊断、进程失败或超时；`INCOMPLETE` 与 `RECEIPT_INVALID` 分别表示证据不完整或相互矛盾。这些失败都退出 2。参数、I/O 或输入格式错误也退出 2，可能没有 JSON。
- 单项 `MATCH` 与 `MISMATCH` 均计入有结果的用例。`ERROR`、`NO_RESULT`（已开始但没有结果行）与 `NOT_RUN` 不计入。`success_rate` 的分母是有结果的用例数，需同时看有结果数 / 计划数和总判定。模式或回执不符时不展示成功率。
- 套件只验证单会话固定数据，不测并发、外部服务器、任意 DDL、权限变更或上游生成器。没有运行 Oracle Database。没有统计 `gram.y` 或 `pl_gram.y` 产生式，`grammar_production_coverage` 固定标记为 `NOT_MEASURED`。

新增场景时，在 [`corpus.py`](corpus.py) 中同时添加查询、独立的带类型预期值和稳定 ID，确保结果顺序确定，再更新[测试](test_run.py)与双语指南。改变实测数字前，请用三组数据分别复验三个模式。

无需数据库即可运行合成回执与校验器的单元测试：

```sh
python3 -B -m unittest compat_regression.test_run
```

CMake 构建启用测试且使用 Python 3.10+ 时，也可通过
`(cd build && ctest -R '^fixed_compatibility_receipts$' --output-on-failure)` 运行。
