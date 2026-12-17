# 三阶段固定 SQL 功能回归

本目录是 **pg_fuzz 的旁路回归套件**。不改原 SQLsmith 生成器、构建入口或依赖。Python 只负责构建固定场景计划、输出 SQL 和验收结果；不会连接数据库或运行外部程序。

## pre_test / doing_test / post_test

- **pre_test**：在一个事务里建固定临时表，灌入合成数据，建立范围分区（含 DEFAULT）、一个 PL/pgSQL 函数和一个行触发器；校验六个夹具行数。数据中的整数只来自三组有限取值。
- **doing_test**：每个种子都跑相同的十个固定场景。种子改变场景顺序和合成整数，不改变 SQL 形状，不抽掉必测项。案例涵盖相关 EXISTS / NOT EXISTS（含空子查询）、NOT IN 的 NULL 语义、LEFT JOIN 的重复与 NULL、分区上下界、严格函数、触发器写入、UPDATE RETURNING 与无匹配 UPDATE。所有查询和预期结果分开编写。结束回滚，额外检查临时表和函数是否残留。
- **post_test**：输入实际结果后按计划 SHA256、顺序与唯一 ID 核验回执；缺少计划匹配、夹具、案例或清理证明时不通过。区分未测、通过、与预期不符、回执不完整、回执异常。成功率是 `匹配结果 / 有实际结果的案例`；同时给出 `有结果 / 计划数`，不能把部分运行的高成功率误读成全量通过。回执格式是核对计划的工具，不认证出处。

```sh
python3 compat_regression/run.py plan --seed 17
python3 compat_regression/run.py sql --seed 17 > seed17.sql
python3 -m unittest discover -s compat_regression -v
# 在独立的一次性测试库将整个 SQL 作为同一会话执行；
# 保存输出为 plain 单列 receipt，或 PostgreSQL single-user 原始输出：
python3 compat_regression/run.py post_test --seed 17 --receipt receipt.out
```

如使用本地 `psql` 导出单列回执，关闭启动文件，使用不对齐、不含标题的输出（`-X -At`），启用遇错停止（`ON_ERROR_STOP=1`），同时保留原始stderr；不要手工删错后补空结果。这里没有存储或传递 DSN、口令，也不提供集群操作脚本。CLI `post_test` 仅在完整且匹配时退出 0，否则退出 2；`plan` 退出 0 只表示成功列计划，不代表执行过。

## 验收范围和缺口

为 PostgreSQL 兼容语义设计。不做 PostgreSQL `gram.y` / `pl_gram.y` 产生式计数，报告中的案例功能标签不是语法覆盖率。**无 IvorySQL Oracle 兼容模式、Oracle PL/SQL/匿名块、外表、继承、权限操作、并发或自动故障注入。** 无任意 SQL、任意目标、随机 DDL/DCL/过程体入口。请只在您控制的一次性测试库执行。

交付验收分别用 PostgreSQL 16.4 与 IvorySQL 6.0（明确 `ivorysql.compatible_mode=pg`）新建私有单用户数据库，不启动监听。归档记录列出两个引擎各自的结果，不用这些结果推断 Oracle 模式。
