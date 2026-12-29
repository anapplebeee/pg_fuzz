# pg_fuzz

[English](README.md) · [原始 SQLsmith 文档](README.org)

`pg_fuzz` 是基于 [SQLsmith](https://github.com/anse1/sqlsmith) 的 C++ fork，面向 **PostgreSQL 16**、**IvorySQL 6.0**（PG 兼容模式和 Oracle 兼容模式）与 **openGauss**（基于 PostgreSQL 9.2 的目录和语法兼容）的确定性随机 SQL 功能测试工具，并提供独立的 **Redis/Valkey RESP2** 后端。它使用 SQLsmith 原有类型化 AST 与数据库目录元数据生成 SQL，或基于实时服务端命令元数据生成 Redis 命令，在真实一次性测试库或测试 keyspace 上执行，并输出可分类、去重、复现的证据与报告。项目已移除离线/内存模拟执行架构和固定 SQL 回归语料。

## 架构

| 组件 | 职责 |
| --- | --- |
| `sqlsmith` 原生 C++ 主程序 | 方言感知的随机 SQL 生成、真库生命周期（`pre_test → doing_test → post_test`）、结果核验、证据/报告输出和 SQL 最小化。 |
| `grammar_ext.*`、`oracle_grammar.cc`、`oracle_official_grammar.cc`、`opengauss.cc`、`opengauss_grammar.cc` | 统一语句家族注册与元数据、IvorySQL 专有与共享 Oracle 家族、Oracle 官方语法专属家族，以及 openGauss 兼容性过滤/规则映射和 openGauss 原生语法树家族（`og_*`）。 |
| `meta_generator.*`、`dialect.*`、`server_version.*`、`ivory_oracle.*`、`oracle_official.*`、`opengauss.*` | 分层生成器策略：`meta_generator` 是方言无关基类。PostgreSQL 版本家族按高版本继承低版本组织（`pg19_generator → pg18_generator → pg17_generator → pg16_generator → pg_generator → meta_generator`；高版本支持低版本语法，仅覆盖版本差异），由解析后的 `select version()` 输出自动选择（`16.4` → `pg16`、`19.0` → `pg19`，更低或未知版本回退到 `pg16`/通用基类）。`ivory6_oracle_generator` 因 IvorySQL 6.0 基于 PostgreSQL 19 而继承 `pg19_generator`（`ivory6_oracle_generator → pg19_generator → pg18_generator → pg17_generator → pg16_generator → pg_generator → meta_generator`），并记录 IvorySQL 版本标签（如 `ivorysql_oracle_6.0`）；`opengauss_generator` 直接继承 `pg_generator`（`opengauss_generator → pg_generator → meta_generator`），仅覆盖 openGauss 9.2 基础策略差异；`oracle_official_generator` 直接继承 `meta_generator`。四个显式生成器：`pg`、`ivorysql_oracle`、`opengauss`、`oracle`（仅官方语法家族，不含 PG 基础家族）。`select version()` 带 openGauss 标记时自动选择 `opengauss`，缺少厂商标记时以 `opengauss_version()` 兜底。`test_doing` 的 DDL CREATE 语句使用随机生成的临时目标表/列，不再从系统表基表中选取。 |
| `parser/*` | 可选的本地 SQL 语法校验层：抽象基类 `base_parser`、基于 PostgreSQL `gram.y/scan.l` 的 `pg_parser`、基于 IvorySQL `oracle_parser/ora_gram.y/ora_scan.l` 的 `ivory_oracle_parser`，以及基于 openGauss 自身 `src/common/backend/parser` 的 `opengauss_parser`。三个独立的 Bison/Flex 共享库通过窄 C ABI 暴露单一入口，不连接数据库后端即可运行。`--parser` 支持 `pg`、`ivorysql_oracle` 与 `opengauss`，`oracle` 会被拒绝。 |
| `redis_protocol.*`、`redis_client.*`、`redis_catalog.*`、`redis_model.*`、`redis_generator.*`、`redis_fuzz.*` | 独立的阶段一 Redis/Valkey RESP2 后端：二进制安全 RESP2 编解码、带超时/AUTH/SELECT 的 POSIX TCP 客户端、`INFO server` + `COMMAND INFO` 实时元数据、41 条安全命令的生成器与内存状态模型、确定性夹具、前缀清理以及不一致/超时后的状态重置。复用 `run_report`、`skip_filter`（`command <name>` 规则）和 CLI 证据/退出码管线；不复用 SQL parser 或 `meta_generator` 继承体系。详见 [`docs/redis-backend.md`](docs/redis-backend.md)。 |
| `live_pretest.*`、`type_value.*`、`package_meta.*`、`postgres.*` | 基于 `--seed` 的隔离 schema 夹具（契约对象、TPC-C 风格表、目录驱动的随机 CREATE/INSERT 表）、按类型值域生成随机字面量、`pg_package.pkgsrc` 成员解析，以及将新表/类型/例程/package 重新加载进生成器目录并重建索引。 |
| `live_verify.*` | 独立 libpq 连接，按 seed 在 C++ 计算期望值并核验生成语义。 |
| `run_report.*`、`sql_minimizer.*` | JSON 报告/证据、错误分类与指纹去重、连接串脱敏、delta-debugging SQL 最小化。 |
| `query_depth.*`、`keyword_manifest.*` | N 层子查询深度控制；三方言内嵌关键字清单。 |
| `tools/coverage_report.py` | 基于真实 `queries.jsonl` 证据与实时目录快照的执行覆盖率测量（语法、函数、功能、package、类型）。 |
| `tests/test_*.py`、`tests/test_*.cc` | CLI/契约、语法覆盖、深度、报告/最小化与预创建场景测试。 |

## 命令行概要

```text
./build/sqlsmith --target="host=... port=5432 user=... dbname=pg_fuzz_test" [options]
```

主要选项：

- `--max-queries=N`、`--max-seconds=N`：限制执行/生成数量或墙钟时间（`--max-queries=0` 只运行 `pre_test`/`--verify` 与清理）。`--dry-run` 打印 SQL 并记录 `skipped` 证据，不执行生成的测试语句，但仍连接数据库加载目录。
- `--no-connect`：严格无连接保护，仅允许与 `--help`、`--version` 或 `--grammar-coverage` 一起使用；在后端分派前拒绝目标连接、日志连接、dry-run 与 parser-only 负载。
- `--seed=N`：确定性随机种子，同时决定 `pre_test` 场景对象。
- `--pre-test[=0|1|false|off]`：真实 PostgreSQL/IvorySQL 目标默认启用 `pre_test`（`--dry-run` 与嵌入式后端除外）；隔离 schema 名为 `sqlsmith_pt_<hex32(seed)>_<pid>`，循环结束后 `DROP SCHEMA ... CASCADE` 清理；传 `--pre-test=0` 可关闭。
- `--pre-test-schema=NAME`：固定 `pre_test` 的 schema 名（必须是 `sqlsmith_pt_` 开头的安全标识符，且 `pre_test` 已启用）；复现失败时传入原运行的 `pre_test.schema`，使重建夹具的限定名保持一致。
- `--rng-state=STATE|@FILE`：恢复序列化的 `smith::rng` 状态，用于复现记录中的运行或错误。
- `--evidence-dir=DIR` / `--report=PATH`：生成唯一 `run-YYYYMMDD-HHMMSS-PID/` 证据目录（`manifest.json`、`queries.jsonl`、`errors.jsonl`、`summary.json`、RNG/pre_test/repro/清理台账）和/或单文件 JSON 报告（`sqlsmith-run-report-v1`）。
- `--verify`：运行独立真库结果核验（算术、三值逻辑、NULL 传播、N 层标量/派生表子查询、DML/事务回滚、预期 SQLSTATE、`pre_test` 创建的 PG 例程、Oracle package 调用与 Oracle 返回值断言等），失败退出 1。
- `--fail-on-unexpected`：存在 unexpected 错误或核验失败时非零退出。
- `--safe-only`：按家族元数据排除管理/DCL/批量/维护等高风险家族。
- `--require-test-db` + `--allow-database=NAME[,NAME]`：目标库名不像一次性测试库（不含 `fuzz`/`sqlsmith`/`test` 且不以 `pg_fuzz` 开头）且未显式允许时拒绝运行。
- `--statement-timeout-ms=N`：语句超时（默认 2000ms），超时归类为 `timeout`；Redis 后端中同时作为 socket 连接/读写与单条命令超时。
- `--subquery-depth=N`：最大子查询/子链接/派生表/CTE 嵌套深度（默认 3，硬上限 64）。
- `--grammar-coverage`：以 JSON 输出注册家族、按生成器分列的**静态注册表元数据**（`pg`、`opengauss`、`ivorysql_oracle`、`oracle`）、feature/risk/autocommit/safe-only 元数据、feature matrix 与关键字清单；其中 `coverage_semantics.runtime_measured=false`，这些计数不代表执行覆盖率。
- `--generator=pg|ivorysql_oracle|opengauss|oracle|redis`：显式选择生成器。不指定时，`redis://` 目标选择 `redis`；否则服务端报告 `ivorysql.compatible_mode=oracle` 选择 `ivorysql_oracle`，`select version()` 报告 openGauss 选择 `opengauss`（以 `opengauss_version()` 兜底），其余选择 `pg`。`pg` 根据 `select version()` 解析结果选择版本化生成器（PostgreSQL 16.4 → `pg16`、19.0 → `pg19`；高版本继承低版本，在低版本策略上只覆盖版本差异）；`ivorysql_oracle` 同时记录 IvorySQL 版本标签；`opengauss` 在版本已知时记录 `opengauss_<major>.<minor>`。`oracle` 必须显式指定，不能从 PostgreSQL 协议服务端自动推断。Redis 生成器通过 `--generator=redis` + `--target=redis://...` 选择（见 Redis 后端章节）。选中的 `generator_version` 写入 `summary.json`（`database.generator_version`）与 `manifest.json`。
- `--include-ivory-unsupported`：配合 `ivorysql_oracle` 时显式生成支持矩阵中的已知不支持家族（默认过滤，避免刷屏和淹没真实缺陷）。
- `--skip-ivory-unsupported`：只能与 `--generator=oracle` 配合使用；过滤掉 IvorySQL 6.0 不接受的 Oracle 家族，使同一批 SQL 可同时在 IvorySQL 与真实 Oracle 上执行对比。
- `--minimize=FILE`：针对 `--target` 对失败 SQL 文件做 delta-debug（按相同错误指纹/SQLSTATE 判定，最多 300 次评估）。
- `--legacy-self-check`：重新启用 6 个旧版固定期望值自校验家族（默认关闭，避免固定 SQL 骨架限制随机形状，且 2026-12-29 复核仍有 90 条 mismatch / 18 条 unexpected，主要来自过期固定期望与已知兼容性差异；目录目标结果校验与通用重复执行校验仍默认开启）。
- `--result-check=off|repeatability`（默认 `repeatability`）：在同一 DUT 回滚重放符合条件的单条 `SELECT`/DML，并比较精确行多重集或已知受影响行数；捕获不足标 inconclusive，摘要和首行仅用于诊断。
- `--max-sql-bytes=N`（默认 32768，0 关闭）、`--max-relations=N`（8）、`--max-from-items=N`（4）、`--max-select-items=N`（8）、`--max-srf-rows=N`（200）：单条语句复杂度预算。
- `--max-family-shape=N`（默认 8，0 关闭）、`--weight-cap=N`（默认 4）：SQL 归一化形状限频与加权公平调度上限（含 timeout 冷却）。
- `--family-weight=NAME=N[,NAME=N...]`：覆盖指定家族（精确名称或 `*` 结尾前缀，如 `--family-weight=oracle_*=3`）的调度权重，权重范围 1–1000。
- `--metadata-refresh-every=N`（默认 1000，0 关闭）：每 N 条调度语句重载测试 schema 元数据；`--fixture-reset-every=N`（实验性，默认 0）：每 N 条调度语句按依赖顺序回放夹具 DELETE/INSERT。
- `--concurrent-sessions=N`（默认 0，最多 32）与 `--concurrent-every=K`（默认 20）：每 K 条调度查询在 N 个额外连接上并行执行随机回滚语句；探针统计在 `adaptive_runtime` 中。
- `--target-rotate=0|1`（默认 1）：按最少使用轮转可目标化 builtin 目录函数/package 成员，避免长跑集中在少量热点目标（已同时接入 PostgreSQL `pg_builtin_function` 家族与 Oracle 兼容 builtin 目标选择器；统计写入 `summary.json`）。
- `--builtin-sweep`：随机阶段前对每个可目标化 builtin 目标执行一次（受 `--max-seconds` 限制），同时支持 PostgreSQL `pg_catalog` 内置函数和 Oracle 兼容内置 package/函数。对于被通用随机 `funcall` 刻意排除、但具备精确签名白名单与全参数值域策略的安全 `pg_catalog`/`sys` 例程，可仅作为 sweep 目标解锁；该策略不会放宽通用表达式的过滤。
- `--skip-file=FILE`：解析包含 `target`/`package.member`/`function`/`proc`/`feature` 条目的跳过清单，同时从随机生成与 builtin sweep 中过滤命中目标/家族。Redis 后端支持 `command <name>`（也可写 `cmd` / `redis_command`）跳过指定命令，其余规则类型在 Redis 后端忽略。`docs/skip-known-coredump.list` 是基线 coredump 防护；`docs/skip-known-issues.list` 额外标注已记录的真实 IvorySQL Oracle 缺陷，用于收集干净基线（希望继续观察这些 bug 时不要传入）。
- `--parser=off|check|only`（默认 `off`）：启用对应生成器的本地 Bison/Flex 语法解析器（`pg` 用 PostgreSQL 解析器，`ivorysql_oracle` 用 IvorySQL Oracle 解析器，`opengauss` 用 openGauss 自身解析器）。`check` 在发送数据库前本地校验每条生成 SQL，非法 SQL 记为 `parser_error` 且不执行；`only` 为纯本地快速校验模式，不创建 DUT、不运行 `pre_test`/`--verify`/并发探针、不向数据库发送待测 SQL（仍需 `--target` 只读加载目录元数据）。非法 SQL 会输出 `--- PARSER ERROR ---`（含 SQLSTATE/位置/消息），写入 `queries.jsonl`/`errors.jsonl`/repro 文件并按 unexpected 统计（`--fail-on-unexpected` 非零退出），`summary.json` 的 `parser` 字段汇总 `mode/dialect/available/checked/invalid`。`--generator=oracle` 与 SQLite/MonetDB 后端不支持 `--parser`，会在连接目标库前直接拒绝。

### 本地 SQL 语法解析层（Bison/Flex）

`src/parser/` 提供独立于数据库连接的语法校验层，用于测试和优化生成器：

- `base_parser`（`src/parser/base_parser.hh/.cc`）为抽象基类，`make_parser()` 返回 `pg_parser`、`ivory_oracle_parser` 或 `opengauss_parser`。
- `pg_parser` 使用 PostgreSQL 自身 `src/backend/parser/{gram.y,scan.l,parser.c,scansup.c}`、`src/common/{keywords.c,kwlist_d.h,kwlookup.c}` 与节点辅助源码（`makefuncs.c`/`list.c`/`value.c`）构建。
- `ivory_oracle_parser` 使用 IvorySQL 自身 Oracle 兼容解析器 `src/backend/oracle_parser/{ora_gram.y,ora_scan.l,liboracle_parser.c,ora_keywords.c,ora_kwlist_d.h,ora_gramparse.h}` 构建（不使用 PostgreSQL 解析器，也不使用 IvorySQL PG 模式的 `parser/gram.y`）。
- `opengauss_parser` 使用 openGauss 自身 `src/common/backend/parser/{gram.y,scan.l,parser.cpp,keywords.cpp,kwlookup.cpp,scansup.cpp}` 与节点辅助源码构建（不使用 PostgreSQL/IvorySQL 解析器）；`src/parser/runtime/parser_runtime_opengauss.cpp` 提供独立的 openGauss 后端运行期 stub（会话/线程全局变量、arena 内存上下文、`ereport()`/`setjmp` 错误捕获、scanner/node 辅助），`src/parser/runtime/opengauss_compat/` 提供最小外部头兼容 stub。
- `src/parser/runtime/parser_runtime.c` 仅提供 PostgreSQL/IvorySQL 语法/词法解析所需的最小后端运行期服务（arena 分配、`ereport()`/`setjmp` 错误捕获、scanner/node 辅助、`snprintf` 端口兼容包装），不连接数据库。
- 三个解析器分别编译为独立共享库（`libpgfuzz_pg_parser`、`libpgfuzz_ivory_oracle_parser` 与 `libpgfuzz_opengauss_parser`），内部符号隐藏并使用 `-Wl,-Bsymbolic` 隔离，仅导出单一 C 入口（`src/parser/parser_abi.h`），因此多种方言解析器可在同一进程内共存；C++ 包装层用互斥锁串行化各自运行期调用。

构建配置（`cmake/Parser.cmake`）：

```sh
cmake -S . -B build -DBUILD_TESTING=ON \
  -DPGFUZZ_ENABLE_PARSER=ON \
  -DPGFUZZ_PG_SOURCE_DIR=/path/to/postgresql-16.4 \
  -DPGFUZZ_IVORYSQL_SOURCE_DIR=/path/to/ivorysql6-src \
  -DPGFUZZ_OPENGAUSS_SOURCE_DIR=/path/to/openGauss-server \
  -DPGFUZZ_OPENGAUSS_CONFIG_DIR=/path/to/openGauss-configured-include
cmake --build build -j4
```

PostgreSQL 与 IvorySQL 源码树需已配置/构建到包含生成头文件的阶段（`src/include/pg_config.h`、`src/common/kwlist_d.h` 以及 IvorySQL 的 `src/backend/oracle_parser/ora_kwlist_d.h`）。openGauss 解析器独立构建：需要 openGauss 源码树、`bison`/`flex`/`perl`，以及包含 `pg_config.h`、`pg_config_os.h`、`pg_config_version.h`（以及 `storage/lwlocknames.h` 等安装生成头）的配置头目录（`PGFUZZ_OPENGAUSS_CONFIG_DIR` 默认取源码树的 `src/include`）；CMake 会在构建目录生成并净化 openGauss 所需的 `pg_config.h`、`errcodes.h`、`kwlist_d.h`、`gram.cpp` 与 `scan.inc`。缺少对应源码树或工具时，CMake 打印状态并禁用对应解析器（不定义 `HAVE_PGFUZZ_PARSER` / `HAVE_PGFUZZ_OPENGAUSS_PARSER`，`--parser=only|check` 给出明确错误）；Windows 构建会禁用解析层，但不影响普通生成器构建。

示例：

```sh
# 纯本地快速校验：生成的 SQL 不会发送到数据库执行
./build/sqlsmith \
  --target="host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
  --parser=only --max-queries=3000 --seed=21 --report=/tmp/parser-only.json

# 真库运行前拦截非法 SQL
./build/sqlsmith \
  --target="host=/tmp/sock_ivora port=55435 user=rjdb dbname=pg_fuzz_test" \
  --parser=check --evidence-dir=live-evidence/parser-check
```

`only` 模式将合法语句记为 `parser_ok`、非法语句记为 `parser_error`（`executed=false`）；`check` 模式走正常真库生命周期，只在 DUT 调用前拦截非法语句。语法校验只覆盖语法/词法层，不做语义或目录校验；`only` 仍需 `--target` 只读加载生成器使用的 schema 元数据。

### Redis 后端（阶段一）

Redis 后端是独立的、无第三方依赖的 RESP2 实现，面向 standalone Redis/Valkey 目标。完整设计、命令表、报告字段、安全规则与阶段二方向见 [`docs/redis-backend.md`](docs/redis-backend.md)。

```sh
./build/sqlsmith \
  --generator=redis --target=redis://127.0.0.1:6379/0 \
  --max-queries=5000 --seed=12345 \
  --redis-key-prefix=pgfuzz_demo \
  --evidence-dir=/tmp/pgfuzz-redis-evidence --report=/tmp/pgfuzz-redis-report.json
```

- **范围**：基于 TCP 的纯 RESP2，仅 standalone 模式（`rediss://`、Cluster/Sentinel 会被拒绝）；URI 可选 `AUTH` 与 `SELECT`。不生成 TLS、事务/Lua、阻塞命令、pub/sub、streams、TTL、`DUMP`/`RESTORE` 及管理命令。SQL 专属选项（`--parser`、`--dry-run`、`--result-check`、`--concurrent-sessions`、`--rng-state`、`--grammar-coverage`）会被拒绝。
- **选项**：`--target=redis://[user:password@]host:port[/db]`（报告/证据中密码脱敏）、`--generator=redis`、`--redis-key-prefix=STR`（默认 `sqlsmith_redis_<seed>_<pid>`；必须使用专用临时命名空间，因为清理会删除 `<prefix>:*`）、`--pre-test=0` 跳过 5 个夹具 key、`--statement-timeout-ms` 作为 socket/命令超时；复用 `--seed`、`--max-queries`、`--max-seconds`、`--evidence-dir`、`--report`、`--fail-on-unexpected`、`--skip-file`（`command <name>`）、`--verbose`、`--dump-all-queries`、`--safe-only`（阶段一命令集本身已只包含安全命令）。
- **命令（41 条，7 个家族）**：`redis.protocol`（`PING`、`ECHO`）、`redis.key`（`DEL`、`EXISTS`、`TYPE`、`RENAME`、`RENAMENX`）、`redis.string`（`SET`、`GET`、`STRLEN`、`APPEND`、`INCR`、`DECR`、`INCRBY`、`DECRBY`）、`redis.list`（`LPUSH`、`RPUSH`、`LPOP`、`RPOP`、`LLEN`、`LINDEX`、`LRANGE`、`LSET`、`LREM`）、`redis.hash`（`HSET`、`HGET`、`HDEL`、`HEXISTS`、`HLEN`、`HSTRLEN`）、`redis.set`（`SADD`、`SREM`、`SISMEMBER`、`SCARD`）、`redis.zset`（`ZADD`、`ZREM`、`ZCARD`、`ZSCORE`、`ZRANK`、`ZREVRANK`、`ZRANGE`）。实时 `INFO server` 与 `COMMAND INFO` 元数据在每条命令发送前校验可用性、arity 与 key 位置。
- **模型与证据**：确定性 25-key 池（`<prefix>:f:{string,list,hash,set,zset}` 夹具 + `<prefix>:k:0..19`）驱动二进制安全值、int64 边界、更新/重复/无变化路径。内存状态模型预测每条回复与下一状态（整数解析对齐 Redis `string2ll`，包含 `DECRBY LLONG_MIN` 的检查顺序）；仅在精确匹配或错误类别匹配时提交状态；不一致/超时/断连触发前缀清理、夹具重建与模型重置。`sql` 记录包含可读命令与 RESP2 请求 hex；生成 `pre_test_fixtures.redis`、`post_test_cleanup.json`（`SCAN`+`DEL` 并复扫验证残留）、`queries.jsonl`、`errors.jsonl`、`repro/`，并在 `summary.json`/报告中输出 `redis` 字段。`--pre-test=0` 不写夹具文件。
- **验证快照（2026-12-28，Redis 7.2.5 standalone）**：远端完整构建通过，`ctest` 12/12 通过；真库 CLI 套件（随机运行、skip `command set`、`--pre-test=0`、代理注入超时后的重连/重置）通过；6 个 seed 共 60,000 条真库查询覆盖全部 41 条命令，0 result mismatch、0 unexpected error、0 timeout，清理残留 0（`DBSIZE=0`）。10,000 条运行发现 Redis `DECRBY LLONG_MIN` 前置检查行为差异，已补齐模型与回归单测；AUTH + `SELECT` db3 冒烟同时验证了密码脱敏。

### 生命周期与场景

真实 PostgreSQL/IvorySQL 运行遵循 `pre_test → test_doing → post_test` 三段式生命周期，完整的数据流、隔离、类型值域、清理与复现设计见 [`docs/lifecycle-design.md`](docs/lifecycle-design.md)。

1. **pre_test**（默认启用）：按 `--seed` 生成确定性夹具计划并在隔离 schema 中执行。计划包含三类对象：① 稳定契约对象——表/视图/序列/索引/函数/过程（PG 另有触发器函数与触发器；Oracle 模式含 package 规范+包体、对象类型/类型体）；② 9 张 TPC-C 风格关系表及约束/种子行（`warehouse`、`district`、`customer`、`item`、`stock`、`orders`、`new_order`、`order_line`、`history`）；③ 2–3 张目录驱动的随机表 `pt<hex>_rtN`——列类型/typmod 来自实时 catalog 元数据，每张表执行 5–8 行随机 INSERT（normal/boundary 值，可空列含 NULL），只包含 CREATE/INSERT。Oracle 模式已处理 `''` 等价于 NULL 的语义，NOT NULL 文本列不会写入空串。每个夹具独立执行，失败记录在 `pre_test.failures`；成功时写出 `pre_test_fixture.sql` 与 `pre_test_objects.json`。
2. **目录刷新**：`reload_test_schema` 把新表/列与约束/独立函数与过程/package 成员/类型/索引加载回生成器 `schema` 并重建索引，同时绑定 `active_test_schema`；生成器的临时 DDL 家族会优先写入该隔离 schema，DUT 会话也会设置对应 `search_path`。
3. **test_doing**：生成语句由单个 libpq DUT 执行。参数由 `type_value` 按类型值域随机生成（normal/boundary/failure，支持 typmod 的 numeric/varchar、全范围浮点采样、合法日历日期、枚举标签等）；表达式/类型/运算符/cast 来自真实系统表目录与 `pg_cast` 规则。事务型语句执行后回滚，需要 autocommit 的家族按元数据执行；每条语句记录状态、SQLSTATE、消息、行数、耗时，并在意外错误/结果不一致/超时时记录生成前 RNG 状态。
4. **post_test**：执行 `DROP SCHEMA ... CASCADE`，随后用残留探针检查 schema、关系对象与函数/过程是否清空，并把 `cleanup_ok`、`schema_exists`、`residual_objects`、台账路径写入 `summary.json` 的 `post_test` 与 `post_test_cleanup.json`；`pre_test` 失败路径和异常展开路径也会触发清理。

### 自适应随机控制（P0/P1/P2）

- **已知不支持过滤**：`ivorysql_oracle` 默认过滤支持矩阵中的 21 个已知不支持家族/特性，并输出 `ivorysql_support_matrix`；需探测时传 `--include-ivory-unsupported`。
- **复杂度与超时预算**：限制 SQL 字节数、关系数、FROM/SELECT 项数与 `generate_series` 行数，默认语句超时 2000ms。
- **公平调度与形状限频**：加权公平调度、timeout 冷却、`--weight-cap=4`、每家族归一化形状上限 `--max-family-shape=8`；统计写入 `family_scheduler`。
- **旧版 self-check 退场**：6 个固定期望值家族默认关闭（`--legacy-self-check` 恢复）；保留目录目标结果校验与通用重复执行校验，避免固定骨架限制随机覆盖。
- **元数据周期刷新与夹具重置**：每 1000 条调度语句重载测试 schema 并重建 scope；`--fixture-reset-every` 实验性回放夹具，计数在 `adaptive_runtime`。
- **并发会话**：额外连接并行执行随机回滚语句，统计 `concurrent_probes`/`concurrent_executions`/`concurrent_errors`。
- **P2 家族**：新增 `transaction_dml_lifecycle`、PG-only 的 `partitioned_table_lifecycle` 与 `rls_policy_lifecycle`。
- **定向构造、类型与生命周期家族**：新增 `select_typed_literal`（date/timestamp/timestamptz/time/timetz 字面量自校验）、`select_array_constructor`（`ARRAY[...]`/`ARRAY(subquery)`/多维数组 + 长度校验）、`do_plpgsql_lifecycle`（PG dollar-quoted `DO` + 动态 `EXECUTE` + 异常处理）、`create_dependency_lifecycle`（随机名表/索引/视图/DML/可选 ALTER/级联清理）和 `oracle_lob_raw_type_lifecycle`（`RAW(8)`/`LONG RAW`/`BLOB`/`NCLOB`/`TIMESTAMP WITH LOCAL TIME ZONE` 裸 PL/SQL 生命周期）；`pg_builtin_function` 作为 PG 默认家族参与 target rotation。
- **类型值域扩展**：pre_test 夹具扩展到 `bit`、`varbit`、`inet`、`cidr`、`macaddr`、`macaddr8`；`cidr` 清零主机位；`xml` 保留在值域生成中但不进入夹具列（部分 PG 构建无 libxml，缺失 libxml 归类为 `environmental_error`）。

### 错误分类、去重与证据

语句归类为 `ok`、`expected_error`（PostgreSQL 家族的 22 数据异常、23 完整性约束、54 程序限制）、`timeout`（57014）、`environmental_error`（42501 权限、08 连接、53/58 资源，或缺少 libxml 支持）或 `unexpected_error`。Oracle 兼容 `oracle_*` 家族会将 22 类保持为 `unexpected_error`：这些生成器产出类型正确的表达式，数据异常应作为语义候选而非随机 DML 噪声。unexpected 错误按归一化指纹（SQLSTATE + 去除字面量/数字后的消息）去重。证据文件：

- `manifest.json`：脱敏后的目标连接串、选项、方言、版本、种子与初始 RNG 文件路径；
- `queries.jsonl`：流式逐条记录 SQL、family、是否执行、状态、行数、耗时、SQLSTATE、消息、`result_checked`、`result_digest`、`result_preview`，以及意外错误/结果不一致/超时记录的 `rng_state_before`；
- `errors.jsonl`：每行一个 JSON 错误组，与 `summary.errors` 同源，保留各分类计数及首条 SQL/上下文（含 `example_sql_file`、`example_rng_state_file`、`example_index`）；
- `summary.json`：计数、family 矩阵（含 `result_checked`/`result_mismatches`）、核验用例、`pre_test`/`post_test` 状态、证据与复现路径及退出码；
- `rng_state.initial` 与 `repro/error-<index>.sql` / `.rngstate`：失败语句及其生成前 RNG 状态，用于复现；
- `pre_test_fixture.sql`、`pre_test_objects.json`、`post_test_cleanup.json`：夹具与清理台账证据。

带返回值校验的家族会将 `result_checked` 置为 true；执行器检查所声明的标量或主机端计数字段关系。默认 `--result-check=repeatability` 另外在同一驱动上回滚重放符合条件的单条 `SELECT`/DML，比较精确列类型和保留重复、NULL 的行多重集，或已知受影响行数；时间/随机/序列/`pg_export_snapshot`/咨询锁/`tablesample`、`pg_stat_*`/`pg_ls_*`/`pg_current_*`/`v$*` 目录或会话视图、`ora_dbms_random`/`ora_dbms_output` 等有状态包函数、autocommit 语句、多语句块与旧版自校验家族会跳过；LIMIT/OFFSET/FETCH、DISTINCT ON、ROWNUM、窗口函数及顺序相关聚合缺乏确定性的排序/选行前提时也跳过通用重复性断言（仍生成并执行 SQL）；EXPLAIN 文本另行验证。多重集捕获上限一万行、8 MiB 编码数据，超限或未知结果标 inconclusive。第二次执行错误据实际 SQLSTATE 分类，不冒充语义 mismatch。`repeatability_attempted` 是总尝试数，`repeatability_checked` 仅含有结论的比较；匹配、差异、未判定分列。统计位于 `summary.json` 的 `result_verification`，逐 SQL 证据保存在 `queries.jsonl`。重复性不是独立正确性或 ORDER BY 顺序验证。

报告与证据写入前会脱敏 libpq 连接串中的 `password=...`（包括带引号值）。

### 无连接功能夹具

正式生成器依赖真实目录，`--dry-run` 与 `--parser=only` 都不是零连接模式。`./build/sqlsmith --no-connect --grammar-coverage` 可安全查看静态注册表，但不会生成 SQL；保护模式拒绝任何后端或日志连接选项，不会偷偷替换为虚构目录。

启用 `BUILD_TESTING=ON` 后可运行既有的 CPU-only SELECT AST 合同测试 `./build/native_rhs_fixture PATH pg`（也支持 `ivory-pg`、`ivory-oracle`、`og`）。这是独立测试程序而非第二套正式生成器：使用小型合成目录、固定种子及名为 `alternate` 的第二个固定回归案例，最多构造 400 次。收据记录实际 seed、深度、branch balance、适配器标签、实际构造尝试与失败次数、合成目录来源。它不连接数据库、不执行生成 SQL，只测保留的 SELECT 根节点形态及合成模型内的投影/类型一致性；其它家族和真实类型绑定、语义仍标为未测。

v2 夹具在四个适配器中共同采用明确标记的 `pg16-basic-synthetic-v2` 参考目录（不是四个已核验的服务器目录）。五种实体列类型新增 `int8`，合成 `count(int4)` 的返回类型为 `int8`（PostgreSQL 16 返回 bigint 的 COUNT 的具体子集）。收据明确记录目录资料版本、签名和 `SYNTHETIC_REFERENCE_ONLY`；审计拒绝缺失、矛盾或虚假声称真实服务器核验的 v2 元数据。CPU 测试另有固定非退化的类型投影正例和故意把 bigint 窄化的反例，这些不计入随机 SQL、实际执行或新增语法覆盖。参见 [PostgreSQL 16 聚合函数官方资料](https://www.postgresql.org/docs/16/functions-aggregate.html)。

### 离线核对带回的运行收据

复制整个 run 目录，运行 `python3 -B ci/check_run_receipt.py /path/to/copied/run-directory`。无需连库、不执行 SQL、不依赖原机器的绝对路径。请保留同一目录下的 `summary.json`、`manifest.json`、`queries.jsonl`、`errors.jsonl`。校验器逐行读取查询日志，核对运行身份、查询序号连续性、各语句家族与全局计数、错误分组、夹具逐项结果和重复性统计。四模式矩阵也使用相同的收据校验。`unique_sql` 保留旧口径（已执行的不同文本数），`unique_executed_sql` 为其显式别名；`unique_generated_sql` 统计不同的非空生成字符串（含跳过/本地解析拒绝；构造失败无文本不算）。这只是文本去重而非结构或语法覆盖。新收据必须同时提供两个新字段，按 JSONL 独立对账；缺少这两个字段的旧收据仍可审阅。

退出 **0 / EVIDENCE_CONSISTENT** 只说明证据内部一致，不代表每条 SQL 通过，更不证明数据库有 bug。`result_mismatch` 已计入 `unexpected_errors`，`timeout` 单列；未核对结果和重复执行一致都不等于独立语义验证。退出 **2 / INCOMPLETE/INVALID** 表示证据不足或不一致；只交汇总或截图不能审计。该工具不是签名、来源证明，也不衡量数据库内部代码覆盖率。

### Oracle 模式与方言行为

IvorySQL Oracle 模式需连接由数据目录 `ivorysql.conf` 中 `ivorysql.port` 配置的独立端口（例如 55435）。生成器自动识别 `ivorysql.compatible_mode`，不发送 `SET ivorysql.compatible_mode`。

`oracle_grammar.cc` 存放共享 Oracle 兼容家族表；`oracle_official_grammar.cc` 新增 14 个 Oracle 官方专属家族（集合操作 `UNION`/`INTERSECT`/`EXCEPT`/`MINUS`、递归 CTE 与 `SEARCH`/`CYCLE`、`START WITH`/`CONNECT BY`/`ORDER SIBLINGS BY`、`ROLLUP`/`CUBE`/`GROUPING SETS`/`GROUPING_ID`、分析/窗口函数与 `RATIO_TO_REPORT`、`OFFSET`/`FETCH ... WITH TIES`、SQL/JSON、`XMLTABLE`/`XMLQUERY`、`MODEL`、Oracle `CREATE TABLE`/`VIEW`/`SEQUENCE`、Oracle 专属 PL/SQL 数据类型与 `MERGE`）。

三个生成器明确分离：
- `pg`：只生成 PostgreSQL 基础语句家族。
- `ivorysql_oracle`：生成基础 Oracle 兼容家族 + 全部共享 Oracle 家族 + `ora_gram.y` 中的 `REPACK`/`WAIT`；默认过滤支持矩阵中 21 个已知不支持家族（如 `CREATE SYNONYM`、`INSERT ALL`、集合类型/`BULK COLLECT`/`FORALL`、`EXECUTE IMMEDIATE`、`GOTO`、`MINUS`/`CONNECT BY`/`PIVOT`/`KEEP`/`XMLAGG.getClobVal`/`UTL_RAW.CAST_TO_VARCHAR2`、package 重载、type body），需要探测兼容缺口时传 `--include-ivory-unsupported`。
- `oracle`：生成完整官方语法家族表（74 个家族：60 个共享 + 14 个官方专属）；配合 `--skip-ivory-unsupported` 时过滤到 IvorySQL 同样支持的 35 个共享家族（排除 39 个），用于 IvorySQL 与真实 Oracle 行为差分。

共享 Oracle 家族覆盖 package 规范/包体（含重载、包变量、初始化块、包内 RECORD、成员过程）、`ALTER PACKAGE`、对象类型体、package 调用、匿名块/PL/iSQL 控制流/游标/异常/记录/`%TYPE`/`%ROWTYPE`、独立函数与过程、`(+)` 外连接、12 个内置 package 的安全 API 矩阵（`DBMS_LOCK`、`DBMS_OUTPUT`、`DBMS_RANDOM`、`DBMS_SCHEDULER`、`DBMS_SESSION`、`DBMS_TRANSACTION`、`DBMS_UTILITY`、`UTL_ENCODE`、`UTL_FILE`、`UTL_MATCH`、`UTL_RAW`、`UTL_URL`）、Oracle 内置函数/类型矩阵以及高风险路径家族。`package_meta` 解析 `pg_catalog.pg_package.pkgsrc` 的声明，使已加载 package 可被调用。显式使用 `--generator=oracle` 且不加跳过参数在 IvorySQL 上运行时，不支持的语法会以分类错误/证据形式暴露。

IvorySQL 的 `ora_gram.y` 接受 `ALTER PACKAGE ... EDITIONABLE|NONEDITIONABLE`，但会以 `42601` 拒绝 `ALTER PACKAGE ... COMPILE [BODY|SPECIFICATION]`（与真实 Oracle 不同）。共享的 `oracle_alter_package` 生成器因此仅对官方 Oracle 生成器保留 compile 变体；`ivorysql_oracle`（以及 `oracle --skip-ivory-unsupported`）只生成 editionable/noneditionable 形式。该语法问题由本地 parser-only 校验发现，并由 `tests/test_parser_layer.cc` 覆盖。

Oracle 生成器按类型连续随机生成参数并按语法递归组合表达式/查询/结构，而非固定模板或固定范围：数值/字符串/日期/时间戳/RAW 参数按类型随机取值并覆盖边界值、失败输入和组合场景（0、正负值、int32/int64 边界、高精度/科学计数法、空串/空格/引号/`%_`/中文/emoji/长串、0001–9999 年及闰日等）。`oracle_select` 与 `oracle_vary_select` 将 `from dual` 查询变化为派生表、CTE、`ROWNUM` 过滤和 `UNION ALL`；`oracle_datatype_declarations` 将数值、日期时间/间隔、字符、RAW/LOB、XMLTYPE、BOOLEAN、ROWID/UROWID、PLS_INTEGER/SIMPLE_INTEGER、NVARCHAR2 拆分为独立随机场景，避免单个不支持类型遮蔽其它类型路径。`oracle_structured_query` 将 1–10 行随机 CTE 行集与 2–6 层随机步骤组合，覆盖谓词、`IN`/`EXISTS`/相关子查询、`DISTINCT`、排序/`FETCH`/`OFFSET`/`ROWNUM`/`FETCH WITH TIES`、`DENSE_RANK`/`RANK`/`ROW_NUMBER` 及分区窗口聚合、窗口帧 `ROWS BETWEEN`、`JOIN`/`LEFT JOIN` 半连接与反连接、`GROUP BY`/`HAVING` 聚合、集合操作、`LIKE`/`BETWEEN` 及嵌套派生表。语义校验现在依赖目录目标结果家族与通用重复执行校验；6 个旧版固定期望值自校验家族默认关闭，通过 `--legacy-self-check` 显式启用。

`oracle_diff.py` 默认加载全部生成家族，支持在真实 Oracle 与 IvorySQL 上对比确定性只读查询以及 DDL、PL/SQL、非 SELECT 多语句（双端清理生成对象），并包含 18 条内置边界值用例；`--read-only` 保留原来的只读 SELECT/WITH 模式，`--family` 可按家族过滤：

```sh
python3 tools/oracle_diff.py --queries <evidence-run-dir> \
  --ivory-psql /path/to/psql --ivory-target "host=... port=... user=... dbname=..." \
  --oracle-cmd /path/to/sqlplus-wrapper.sh --report /tmp/oracle-diff.json
```

结果分类为 `match`、`value_mismatch`、`shape_mismatch`、`ivory_error`、`oracle_error` 或 `both_error`，对数值/日期时间/间隔/RAW 做归一化，顶层 `ORDER BY` 按行序比较。`--oracle-cmd` 由调用方提供以避免凭证入库；若包装脚本调用 `docker exec`，需以可访问 `/var/run/docker.sock` 的用户运行（例如 `root` 或 `docker` 组成员）。传入 `--fail-on-mismatch` 时存在不匹配会非零退出。

### openGauss 模式与方言行为

`opengauss_generator` 是直接继承 `pg_generator` 的原生 C++ 生成器（`opengauss_generator → pg_generator → meta_generator`）。由于 openGauss 源自 PostgreSQL 9.2，在解析语法、系统目录列和运行期行为上差异较大，它不复用 PostgreSQL 版本继承链。当 `select version()` 带 openGauss 标记时自动选择该生成器（例如 `PostgreSQL 9.2.4 (openGauss-1.0.0 build ...)` 或 `(openGauss 8.0.0-RC1 build ...)`），缺少厂商标记时用 `opengauss_version()` 兜底；也可显式传 `--generator=opengauss`。`version_tag()` 在版本已知时输出 `opengauss_<major>.<minor>`，否则输出 `opengauss`。

目录与运行期兼容适配包括：使用 `current_setting('sql_compatibility')` 和独立的 `pg_is_in_recovery()` 替代 `current_setting(text, bool)`；通过 `pg_type`/`pg_namespace` join 与 `quote_ident()` 加载类型，避免依赖 `regnamespace`/`format()`；列元数据查询省略不存在的 `attgenerated`，并仅加载 `attnum > 0` 的用户列（排除 `xc_node_id`/`xc_node_hash` 等 openGauss 隐藏系统列）；对目录列引用统一双引号转义，避免 openGauss 额外保留字（如 `COLLATION`）造成语法错误；scalar/aggregate/window/set-returning 目录查询加入 `not propackage` 过滤 openGauss package 归属例程；在随机表/类型池中排除 openGauss 系统 schema（含 `pg_catalog`/`information_schema`，其 ustore 关系不能与 astore 夹具混用）以及不支持的目录类型（`uint1/2/4/8`、`year`、`line`，被排除类型保留 pseudo 占位 OID）；生成 role/user/group 时强制附带强密码；trigger 使用 `EXECUTE PROCEDURE`；关闭 `FETCH ... WITH TIES`、`LATERAL (subquery ...)`、物化视图 `WITH NO DATA` 及非 `MAXVALUE/CACHE` 的 `ALTER SEQUENCE` 选项；`CLUSTER` 自动提交语句插入语句边界标记；`pre_test` 使用 openGauss 合法语法（`CREATE FUNCTION ... (integer)`、`CREATE PROCEDURE ... AS BEGIN NULL; END;`、带参数类型的 `DROP FUNCTION/PROCEDURE ... (integer)`、不带 `IF NOT EXISTS` 的 schema DDL、openGauss trigger 语法与 A 模式日期字面量）。

共享 PostgreSQL 基础家族表中过滤掉了 15 个 openGauss `gram.y` 不接受、或依赖 PostgreSQL 11+ 分区语法的家族（`alter_collation`、`alter_object_depends`、`alter_operator`、`alter_statistics`、`alter_tablespace`、`alter_type_set`、`create_policy`、`alter_policy`、`rls_policy_lifecycle`、`create_statistics`、`create_transform`、`drop_transform`、`import_foreign_schema`、`partitioned_table_lifecycle`、`call`）。其余家族内部由能力开关（`pg_generator` 默认开启、`opengauss_generator` 覆盖关闭）裁剪 openGauss 不兼容变体：MERGE 仅保留单个 `WHEN MATCHED UPDATE` 或 `WHEN NOT MATCHED INSERT` 且不带 `WHEN ... AND` 条件、`ANALYZE` 不生成括号选项、`VACUUM` 不生成 `disable_page_skipping`、event trigger 不支持 rename、publication 不支持 truncate/列清单/rename、`CREATE TABLE` 不支持 `USING <am>`、`ALTER SYSTEM` 不支持 `RESET`、`ALTER DATABASE` 不支持 `ALLOW_CONNECTIONS`、subscription 不支持 `connect` 与 `create_slot` 选项及 `ALTER SUBSCRIPTION ... REFRESH`、role 选项改用 openGauss 的 `SYSADMIN/NOSYSADMIN` 而不是 `SUPERUSER/BYPASSRLS`、`DROP DATABASE` 不支持 `WITH (FORCE)`、trigger 不支持 `OR REPLACE`；此外 ROLE 位置改用目录角色标识符而不是 `CURRENT_USER/SESSION_USER/CURRENT_ROLE` 关键字、`ALTER DEFAULT PRIVILEGES` 不生成 `SCHEMAS`、`DISCARD` 不生成 `SEQUENCES`（改用 `ALL`）、`CREATE EXTENSION` 不生成 `CASCADE`、`REFRESH MATERIALIZED VIEW` 不生成 `WITH NO DATA`、窗口帧不生成 `GROUPS` 边界、浮点失败字面量避免 openGauss 词法器直接溢出的 `1e400`、`CREATE USER MAPPING` 不生成 `IF NOT EXISTS`、subscription 的 `slot_name` 使用 `'none'` 字符串字面量。

除共享 PostgreSQL 基础家族外，`opengauss_grammar.cc` 还注册了 86 个由 openGauss `gram.y` 顶层语句产生式派生的原生 `og_*` 家族：同义词 DDL、package/package body/drop package、procedure/alter procedure/compile/call/匿名块、`ALTER SESSION`/`ALTER SCHEMA`/`ALTER USER ... SET`/`DROP GROUP`、resource pool、workload group、app workload group mapping、audit policy、masking policy、policy label、RLS policy、data source、directory、物化视图日志、contview、stream、数据库级 grant/revoke、shrink、verify，以及 29 个 `syntax_only` 管理类家族（event、diagnostic、delimiter、node/node group、coordinator、barrier、clean-connection、exec-direct、shutdown、global config、key、model、weak-password dictionary、snapshot、timecapsule、purge、variable-multiset）。可执行家族按语法树随机构造并实时查询目录：`og_call` 只选择 standalone procedure 或零参数纯确定性 `pg_catalog` 函数；masking/RLS/audit 家族生成类型安全的临时表、label、policy 与清理语句；package/audit/policy 对象始终先清理残留定义；`og_verify` 在真库模式选择现有用户表，在 parser 模式保留自包含的纯语法生命周期。

验证边界明确：本仓库的验证环境包含 PostgreSQL 16.4、IvorySQL 6.0 真库实例，以及 GaussDB Kernel 507.0.T1 容器作为 openGauss 系目录元数据、真库执行与语法校验目标。openGauss 支持已通过远端完整构建、全部 12 项 `ctest`（含 parser 单测、`pre_test` 计划、生成器继承关系、生成策略与静态语法清单断言）、本地 Bison/Flex openGauss parser 层验证，以及 GaussDB 容器上的真库随机执行；`--parser=only --generator=opengauss` 仅读取该容器目录元数据，不发送待测 SQL。`--grammar-coverage` 报告 openGauss `gram.y` 顶层 `stmt` 分母 197：注册家族 217、可执行/默认调度家族 185、支持语句产生式 `197/197`、可执行产生式 165（其余 32 个产生式仅由 29 个 openGauss 管理类 `syntax_only` 家族和 3 个继承 `syntax_only` 家族覆盖）。本地 Bison/Flex parser 层已接入 openGauss 自身解析器，`--parser` 支持 `pg`、`ivorysql_oracle` 与 `opengauss`（`oracle` 仍拒绝）；`tools/coverage_report.py` 仍只支持 `pg` 和 `ivorysql_oracle` 两种方言。

`--grammar-coverage` 输出按生成器分列的 grammar-v3 **静态注册表清单**，而不是执行覆盖率：
- `pg`：PostgreSQL 16 `gram.y` 顶层语句产生式 `124/124`（可执行产生式 120，4 个 `syntax_only` 家族）；注册 146 个家族（142 个可执行/默认调度）。
- `opengauss`：openGauss `gram.y` 顶层语句产生式 `197/197`（可执行产生式 165）；注册 217 个家族（185 个可执行/默认调度；含 86 个 openGauss 原生 `og_*` 家族，以及过滤 15 个不兼容家族后保留的 131 个共享/覆盖 PostgreSQL 基础家族）。
- `ivorysql_oracle`：IvorySQL 6.0 Oracle 语法（`ora_gram.y`/`pl_gram.y`）顶层产生式 `129/129`（可执行产生式 125），注册 204 个家族（200 个可执行；默认调度 174，排除 21 个矩阵不支持与 5 个旧版 self-check 家族），包含 `CREATE PACKAGE`/`ALTER PACKAGE`/package 调用等产生式。
- `oracle`：仓库内没有 Oracle 官方 yacc 语法文件，因此语句产生式覆盖明确标记为 `NOT_MEASURED_NO_IN_TREE_ORACLE_GRAMMAR`；只报告官方语法家族数量（74 个，其中 14 个 `oracle_official_*` 新增家族、60 个共享家族，35 个可用 `--skip-ivory-unsupported`）和 feature 分布，不冒充语法分母。
合并视图共 308 个家族记录（275 个可执行），每个都带 `generators` 归属与默认调度标记（`pg`：注册 146 / 可执行 142 / 默认调度 142；`opengauss`：注册 217 / 可执行 185 / 默认调度 185；`ivorysql_oracle`：注册 204 / 可执行 200 / 默认调度 174，排除 21 个矩阵不支持与 5 个旧版 self-check 家族；`oracle`：注册 74 / 可执行 74）。`CREATE ASSERTION`、`CREATE TABLESPACE`、`IMPORT FOREIGN SCHEMA`、`SECURITY LABEL` 及 29 个 openGauss 管理类 `og_*` 家族登记为 `syntax_only`。关键字为内嵌清单（PG 471、IvorySQL PG 511、Oracle 582 个）并给出方言差异；关键字语法覆盖声明为 `NOT_MEASURED`。

### 基于执行证据的覆盖率测量

`--grammar-coverage` 只是**静态注册表清单**，不代表执行覆盖率。真正的执行覆盖率由 `tools/coverage_report.py` 测量，详细设计见：[`docs/coverage-measurement-design.md`](docs/coverage-measurement-design.md)。

**输入**

- 一个或多个 `queries.jsonl` 文件或证据运行目录（可重复传 `--queries`）；
- 来自 `--sqlsmith ./build/sqlsmith --grammar-coverage` 或 `--manifest FILE` 的静态清单；
- 通过 `--psql` + `--target` 实时采集的目录快照，或通过 `--catalog-snapshot FILE` 离线载入的已保存快照。

```sh
# PostgreSQL：实时采集目录并生成报告
python3 tools/coverage_report.py --dialect pg \
  --queries /path/to/evidence/run-... \
  --sqlsmith ./build/sqlsmith \
  --psql psql --target "host=... port=5432 user=... dbname=..." \
  --catalog-out /tmp/pg_catalog.json --report /tmp/pg_coverage.json

# IvorySQL Oracle：使用已保存的目录快照离线分析
python3 tools/coverage_report.py --dialect ivorysql_oracle \
  --queries /path/to/evidence/run-... \
  --manifest /tmp/grammar_coverage.json \
  --catalog-snapshot /tmp/ivory_oracle_catalog.json \
  --report /tmp/ivory_oracle_coverage.json
```

**五个测量维度（`sqlsmith-coverage-report-v1`）**

| 维度 | 分母来源 | 运行时证据 |
| --- | --- | --- |
| 语法 grammar | manifest 顶层产生式（同时给出总口径与 live 可执行口径）、live 语句家族、默认调度家族（排除矩阵不支持/旧版 self-check）、规范化 SQL 上的子句/表达式探针 | `status=ok` 记录中的实际 `family` 映射回 `grammar_rule` |
| 函数 functions | 实时 `pg_catalog`（Oracle 模式加 `sys`）中可 SQL 调用的 distinct 函数名；排除类型 I/O、cast、operator、聚合支持函数与 package 内部实现 | 去除注释/字符串后的 SQL 调用标识符 |
| 功能 features | manifest 中包含 live 家族的 feature 分组 | 实际产生 `status=ok` 记录的 live 家族所属 feature |
| package | 仅 `ivorysql_oracle`：实时 `sys.pg_package` 内置 package 与 `pkgsrc` 声明的 `FUNCTION`/`PROCEDURE` 成员（PG 输出 `supported=false`） | `package.member` / `sys.package.member` 调用 |
| 类型 types | 实时目录 base/domain/enum/range/multirange 类型，并将 SQL 类型别名归一化到目录表面名 | 仅识别类型上下文：`::`、`CAST(... AS type)`、类型字面量、`CREATE`/`ALTER TABLE` 列定义 |

主口径仅统计 `status=ok`（执行成功且适用时通过结果自校验）的记录；`accepted_*` 为对照档，额外包含 `expected_error` 与 `result_mismatch`。报告包含明确分母、已覆盖集合、缺失清单、按 scope/feature/package 的细分、`default_scheduled_*` 计数与 `excluded_from_default_schedule` 排除原因以及 `accepted_*` 对照值；`inputs` 记录 git commit、报告生成时间、方言/生成器、静态 manifest 摘要与自动发现的 `summary.json` 运行元数据。连接密码不会写入目录快照或报告。

嵌套子查询由 `query_depth` 控制：标量子查询、EXISTS/IN/ANY/SOME/ALL 子链接、FROM 派生表、LATERAL 与 CTE 递归到配置深度后回退到非子查询分支。

## 最新真库验证

2026-12-29（代码 commit `cb8aa31`）使用 `sqlsmith --generator=ivorysql_oracle --max-seconds=600 --seed=20261232 --skip-file=docs/skip-known-issues.list --builtin-sweep --branch-balance --family-weight=oracle_*=3` 在 IvorySQL 6.0 Oracle 兼容模式（PostgreSQL 19.0 协议版本，端口 55435）上按默认 `pre_test → test_doing → post_test` 生命周期完成 10 分钟随机测试：

| 指标 | 结果 |
| --- | --- |
| 实际耗时 | 600.3 秒（`--max-seconds=600`） |
| 生成 / 执行 / 去重 SQL | 81,185 / 81,185 / 78,613 |
| `ok` | 73,304 |
| `expected_error` / `timeout` / `environmental_error` | 7,879 / 2 / 0 |
| `unexpected_error` / `result_mismatch` | 0 / 0 |
| 内置目标 sweep | 2,814 / 2,814 个 targetable 内置目标在 706 ms 内执行完成，全部 `ok` |
| 返回值自校验 | 28,158 条 result checks、0 条不一致；1,577 条 repeatability 重放、1,577 条一致、0 条不一致 |
| Target rotation | 注册 2,814 个目标、使用 1,628 个、4,643 次 picks |
| 家族调度 | 168 / 168 个家族被调度；`oracle_*` 占比 26,837 / 81,185（33.1%）；接受 78,371 个形状、拒绝 57,630 个重复形状 |
| 元数据刷新 | 78 次刷新、0 次失败 |
| 唯一错误指纹 | 2,760 |
| `pre_test` | 32 个夹具创建成功，0 失败 |
| `post_test` | `cleanup_ok=true`、`schema_exists=false`、`residual_objects=0` |
| 进程 / 服务端 | 退出码 0；0 次连接断开、0 次生成失败、0 个环境错误 |

2 条 `timeout`（`select_recursive_cte`、`update`）为普通语句超时（`57014`），不是 unexpected 错误。目标参数值域策略与 `xmlvalidate` stub 过滤消除了此前 10 分钟测试的残余噪声；在 `docs/skip-known-issues.list`（4 条已记录 coredump 规则以及 `oracle_predefined_exceptions`、`oracle_plsql_reverse_loop`）下本轮基线干净。同日与 Oracle 21c 的差分验证（`tools/oracle_diff.py --read-only`）覆盖 98 条内置边界/证据用例（65 条完全一致、17 条双方报错、15 条仅 Oracle 报错）及 300 条随机只读用例（189 条完全一致、0 条值不一致、58 条仅 Oracle 报错、53 条双方报错）；唯一的内置用例值不一致为已提交的 `LENGTH(RAW)` Issue #4689（`length(utl_raw.cast_to_raw('中文测试'))` Oracle 返回 `24`，IvorySQL 返回 `12`）。65 秒 `--legacy-self-check` 复核共 483 条旧版家族记录（375 `ok`、90 `result_mismatch`、18 `unexpected_error`），主要来自过期固定期望值和已提交的兼容性差异，6 个旧版自校验家族继续默认关闭、仅保留 opt-in。

### 执行覆盖率快照（2026-12-29，commit `cb8aa31`）

`tools/coverage_report.py` 主口径（`status=ok`）统计：IvorySQL Oracle 来自最终 10 分钟证据（81,185 条），PostgreSQL 16.4 来自 60 秒 live 证据（18,904 条）。inventory contract 行使用 `--builtin-sweep --builtin-inventory` 口径；tokenizer 行为函数名校验回退口径：

| 维度 | `ivorysql_oracle` | `pg` |
| --- | --- | --- |
| 语法语句家族 | live 168/200（注册 204；默认调度 168/174） | live 142/142（注册 146） |
| 语句产生式 | live 124/125（总计 129） | live 120/120（总计 124） |
| 语法构造 | 40/45 | 39/39 |
| 功能 features | 11/11 | 10/10 |
| 内置目录目标 | 2,814/4,561 targetable（过滤 1,747）；2,814/2,814 sweep 完成且全部 `ok` | 1,904/3,286 targetable（过滤 1,382）；1,904/1,904 sweep 完成（1,828 `ok`、66 expected、10 environmental） |
| 经校验内置函数（inventory contract） | 2,734/2,734（100.00%） | 1,833/1,904（96.27%） |
| 随机 SQL 函数名出现率（tokenizer） | 852/1,417（60.13%） | 654/1,177（55.56%） |
| package / 成员 | 12/12 package；78/80 成员通过校验（80/80 已执行） | 不适用 |
| 类型 | 79/80 | 64/65 |

### PostgreSQL 16.4 验证（commit `cb8aa31`）

- `--generator=pg --builtin-sweep --max-seconds=60 --seed=20261232 --skip-file=docs/skip-known-coredump.list --branch-balance`：sweep 阶段在 384 ms 内执行全部 1,904/1,904 个 targetable 内置目标；共 18,904 条，其中 `ok=17,451`、`expected_error=1,420`、`environmental_error=32`（本机 PG 构建未启用 libxml 的 `0A000 unsupported XML feature`）、`unexpected_error=0`、`timeout=1`、result checks 2,793/0 不一致、repeatability 725/725 一致；`pre_test` 34 个夹具，`post_test` 清理干净（`residual_objects=0`）。
- 最终代码远端完整构建通过，`ctest --output-on-failure` 18/18 通过。

### 版本化生成器选择冒烟验证（2026-12-28）

现在由 `select version()` 同时驱动 PostgreSQL 版本家族选择和报告中的生成器标签（不再执行单独的 `SHOW server_version_num` 查询）：

| 目标 | `select version()` 摘要 | 选中的生成器 | 20 条查询检查 |
| --- | --- | --- | --- |
| PostgreSQL 16.4，端口 55432 | `PostgreSQL 16.4 ...` | `pg16` | 生成/执行 20 条，0 unexpected，0 mismatch |
| IvorySQL 6.0 PG 模式，端口 55433 | `PostgreSQL 19.0 (IvorySQL 6.0) ...` | `pg19` | 生成/执行 20 条（`--pre-test=0`），0 unexpected，0 mismatch |
| IvorySQL 6.0 Oracle 模式，端口 55435 | `PostgreSQL 19.0 (IvorySQL 6.0) ...` | `ivorysql_oracle_6.0` | 生成/执行 20 条，0 unexpected，0 mismatch |

IvorySQL PG 模式默认 `pre_test` 路径在构造 `CREATE FUNCTION ... LANGUAGE plpgsql` 夹具 DDL 时触发数据库后端段错误（属于未改动的 `pre_test` 代码路径），因此该端口的版本选择冒烟验证使用 `--pre-test=0` 隔离生成器检查。单测（`test_generation_policy`）覆盖 `16.4`/`17.2`/`18.1`/`19.0 (IvorySQL 6.0)` 的解析与 `pg16`/`pg17`/`pg18`/`pg19` 分发；`tests/test_native_grammar.py` 验证继承链及 `select version()` 版本来源。

openGauss 验证（2026-12-28）：远端完整构建通过，`ctest --output-on-failure` 12/12 通过；`--grammar-coverage` 报告 openGauss 分母 `197`、支持产生式 `197/197`（可执行 `165`）、注册家族 `215`（可执行/默认调度 `183`，含 `86` 个 openGauss 原生 `og_*` 家族）。基于 GaussDB Kernel 507.0.T1 容器，`--generator=opengauss --parser=only --max-queries=10000 --seed=7777` 报告 `checked=10000 invalid=0`（覆盖 180 个语句家族，其中 56 个 `og_*` 家族）。最终 5 分钟真库随机执行（`--generator=opengauss --max-seconds=300 --seed=20261228 --metadata-refresh-every=1000 --fixture-reset-every=2000`，run id `run-20261228-085845-20065`）完整走通默认 `pre_test → test_doing → post_test` 生命周期：`duration_ms=301276`、`generated/executed=22243/22243`、`ok=15141`、`expected_error=1533`、`environmental_error=7`、`unexpected_error=5562`（25.0%，相比首轮 5 分钟测试的 46.3% 明显下降）、`timeouts=0`、`broken_connections=0`、`unique_sql=21671`、`unique_errors=2588`、`avg_elapsed_ms=10.638`、`result_checked=720` 且 2 条 `result_mismatch` 均定位为 `pg_catalog.gs_password_deadline()` 时间相关值导致的可重复性/自校验误报（不是数据库 bug）；`pre_test` 创建 34 个夹具且 0 失败，`post_test cleanup_ok=true / schema_exists=false / residual_objects=0`，target rotation 使用 3,219 个注册目标中的 420 个。剩余 unexpected 错误主要来自 GaussDB 507 的功能/配置差异（domain、publication/subscription、FDW/foreign table、data source、event trigger、operator family、extension、text search configuration/dictionary、`LANGUAGE`、stream、workload group、`ratio_to_report` 窗口排序、`last_insert_id` 等不支持）而非生成器语法错误；本轮 openGauss 兼容修复覆盖 role 强密码、trigger `EXECUTE PROCEDURE`、隐藏系统列、系统 schema/类型排除、`WITH TIES`、`LATERAL` 子查询、物化视图 `WITH NO DATA`、`ALTER SEQUENCE` 选项和 `CLUSTER` 自动提交边界。本次运行已验证完整 openGauss `pre_test → test_doing → post_test` 生命周期。

## 已发现并提交上游的 Issue

以下问题由 `pg_fuzz` 随机/差分测试及 Oracle 21c 复核发现，并已由维护者提交到 IvorySQL 上游：

| Issue | 摘要 |
| --- | --- |
| [#4689](https://github.com/IvorySQL/IvorySQL/issues/4689) | Oracle 模式：`LENGTH(RAW)` 返回字节数而不是每字节两个十六进制字符 |
| [#4662](https://github.com/IvorySQL/IvorySQL/issues/4662) | Oracle 模式：`LPAD`/`RPAD` 对多字节字符串按字符数而不是显示宽度计算 |
| [#4612](https://github.com/IvorySQL/IvorySQL/issues/4612) | `TO_BLOB(varchar2)` 将文本直接转成 BLOB，而不是按十六进制解码 |
| [#4608](https://github.com/IvorySQL/IvorySQL/issues/4608) | 异常处理器中再次抛出异常后 PL/iSQL 后端段错误（`exception_handling_estate` 悬空指针） |
| [#4569](https://github.com/IvorySQL/IvorySQL/issues/4569) | `TO_MULTI_BYTE` 将反引号映射为 U+2018 而不是全角重音符 U+FF40 |
| [#4567](https://github.com/IvorySQL/IvorySQL/issues/4567) | `UTL_URL.ESCAPE` 总是转义 `[` 和 `]`，未将其视为保留字符 |
| [#4565](https://github.com/IvorySQL/IvorySQL/issues/4565) | `UTL_ENCODE.BASE64_ENCODE` 在最后一行末尾多输出换行 |
| [#4543](https://github.com/IvorySQL/IvorySQL/issues/4543) | `DBMS_SCHEDULER` `FREQ=WEEKLY` 的 `INTERVAL` 窗口按 `start_date` 星期锚定而不是周一 |
| [#4541](https://github.com/IvorySQL/IvorySQL/issues/4541) | Oracle 模式：`LOWER`/`UPPER`/`INITCAP`/`TRANSLATE` 拒绝 `NUMBER` 参数，未做隐式 `VARCHAR2` 转换 |

重复提交的 [#4564](https://github.com/IvorySQL/IvorySQL/issues/4564)（对应 #4565）和 [#4607](https://github.com/IvorySQL/IvorySQL/issues/4607)（对应 #4608）未在表中单列。

## CI 矩阵、测试与基线对比

```sh
cmake -S . -B build -DBUILD_TESTING=ON \
  -DPGFUZZ_ENABLE_PARSER=ON \
  -DPGFUZZ_PG_SOURCE_DIR=/path/to/postgresql-16.4 \
  -DPGFUZZ_IVORYSQL_SOURCE_DIR=/path/to/ivorysql6-src && cmake --build build -j4
(cd build && ctest --output-on-failure)     # 纯单测 + CLI/契约测试

PG_TARGET="host=/tmp/sock_pg16 port=55432 user=rjdb dbname=pg_fuzz_test" \
IVORY_PG_TARGET="host=/tmp/sock_ivpg port=55433 user=rjdb dbname=pg_fuzz_test" \
IVORY_ORACLE_TARGET="host=/tmp/sock_ivora port=55435 user=rjdb dbname=pg_fuzz_test" \
OPENGAUSS_TARGET="host=/tmp/sock_og port=55436 user=rjdb dbname=pg_fuzz_test" \
SQLSMITH_SAFE_ONLY=1 SQLSMITH_QUERIES=300 ./ci/run_live_matrix.sh

python3 ci/compare_baseline.py live-evidence/matrix-ABCD1234/ivory-oracle-report.json baseline.json
```

`tests/test_live_cli.py` 始终运行静态契约检查；在环境中设置 `SQLSMITH_TARGET` 后增加真库 dry-run 证据、证据目录唯一性、safe-only 过滤和 `--require-test-db` 门禁测试。`tests/test_report_logic.cc` 覆盖错误分类、指纹去重、连接串脱敏、JSON/证据写入、返回值校验报告、parser_error 统计与报告、RNG/复现文件以及最小化词法与 delta-debugging；`tests/test_parser_layer.cc` 覆盖 `base_parser` 工厂与两个 Bison/Flex 方言解析器（合法/非法 SQL、SQLSTATE/位置/消息、PG 与 IvorySQL Oracle 语法差异、无解析层构建回退）；`tests/test_live_pretest.cc` 覆盖 package 源解析、类型规范化与值域、TPC-C/随机夹具的确定性计划、schema 覆盖与 CLI 识别；`tests/test_redis.cc` 覆盖 RESP2 编解码/URI/协议边界、`INFO`/`COMMAND INFO` 解析与 arity/key 校验、全部 41 条命令的模型（含边界与错误顺序、二进制安全集合）、8 个 seed 的生成器/目录仿真以及 skip-filter 的 `command` 规则；`tests/test_redis_cli.py` 覆盖 Redis 静态帮助/选项拒绝/skip-file 错误检查，并在设置 `SQLSMITH_REDIS_TARGET=redis://...` 时执行真库随机/清理、跳过命令、`--pre-test=0` 以及超时重连重置代理测试；`tests/test_keyword_manifest.py`、`tests/test_query_depth.py`、`tests/test_native_grammar.py`、`tests/test_oracle_diff.py` 与 `tests/test_coverage_report.py` 覆盖关键字清单、子查询深度校验、语法覆盖元数据、Oracle 差分过滤/解析/归一化，以及执行覆盖率的词法识别与报告语义。默认 `ctest` 套件共 18 个测试；配置 `PGFUZZ_RHS_SOURCE_DIR` 时增加两项锁定上游文法源码与原生映射校验（共 20 项）。真库测试与 parser 启用态测试仍取决于实际环境配置。

## 目录结构与许可

```text
src/        生产 C++ 源代码与头文件
tests/      C++ 单元测试与 Python CLI/契约测试
tools/      覆盖率、Oracle 差分与 Bison 文法清单工具
data/       SQL 日志 schema、已知错误列表与 XML 转换数据
docs/       设计文档、报告、跳过清单与文档资源
ci/         四模式真库矩阵与基线回归脚本
cmake/      CMake 查找模块与 Parser.cmake（Bison/Flex 解析层构建）
src/parser/ base_parser + pg_parser + ivory_oracle_parser + 独立运行期 shim
```

- [`src/parser/base_parser.hh`](src/parser/base_parser.hh)、[`src/parser/pg_parser.hh`](src/parser/pg_parser.hh)、[`src/parser/ivory_oracle_parser.hh`](src/parser/ivory_oracle_parser.hh)、[`src/parser/runtime/parser_runtime.c`](src/parser/runtime/parser_runtime.c)、[`src/parser/parser_abi.h`](src/parser/parser_abi.h)：独立 Bison/Flex 语法解析层与 C ABI。

- [`src/dialect.hh`](src/dialect.hh)、[`src/dialect.cc`](src/dialect.cc)、[`src/ivory_oracle.hh`](src/ivory_oracle.hh)、[`src/ivory_oracle.cc`](src/ivory_oracle.cc)、[`src/oracle_official.hh`](src/oracle_official.hh)、[`src/oracle_official.cc`](src/oracle_official.cc)：方言生成器继承层次与生成器选择；`ivory6_oracle_generator` 继承 PostgreSQL 19 生成器链，`oracle_official_generator` 独立实现。
- [`src/grammar_ext.cc`](src/grammar_ext.cc)、[`src/oracle_grammar.cc`](src/oracle_grammar.cc)、[`src/oracle_official_grammar.cc`](src/oracle_official_grammar.cc)：语句家族实现、共享 Oracle 家族与 Oracle 官方专属家族。
- [`src/live_pretest.*`](src/live_pretest.cc)、[`src/type_value.*`](src/type_value.cc)、[`src/live_verify.*`](src/live_verify.cc)、[`src/run_report.*`](src/run_report.cc)、[`src/sql_minimizer.*`](src/sql_minimizer.cc)、[`src/package_meta.*`](src/package_meta.cc)、[`src/query_depth.*`](src/query_depth.cc)、[`src/keyword_manifest.*`](src/keyword_manifest.cc)、[`tools/coverage_report.py`](tools/coverage_report.py)、[`docs/lifecycle-design.md`](docs/lifecycle-design.md)、[`docs/coverage-measurement-design.md`](docs/coverage-measurement-design.md)。
- [`src/redis_protocol.hh`](src/redis_protocol.hh)、[`src/redis_client.hh`](src/redis_client.hh)、[`src/redis_catalog.hh`](src/redis_catalog.hh)、[`src/redis_model.hh`](src/redis_model.hh)、[`src/redis_generator.hh`](src/redis_generator.hh)、[`src/redis_fuzz.hh`](src/redis_fuzz.hh)、[`docs/redis-backend.md`](docs/redis-backend.md)：独立 RESP2 Redis/Valkey 后端、实时目录/模型/生成器、清理与证据及设计文档。
- [`tests/`](tests/)、[`tools/`](tools/)、[`data/`](data/)、[`docs/`](docs/)：单元/CLI 测试、分析工具、运行数据与设计文档。
- [`ci/run_live_matrix.sh`](ci/run_live_matrix.sh)、[`ci/compare_baseline.py`](ci/compare_baseline.py)：四模式真库矩阵与基线回归对比。
- [`README.org`](README.org) 保留上游 SQLsmith 构建说明、作者与注意事项。SQLsmith 原作者为 Andreas Seltenreich；本仓库保留 [GPLv3 许可](COPYING)。
[四模式语法覆盖与独立语义 oracle 路线](docs/four-mode-coverage-roadmap.md) 记录 PostgreSQL、IvorySQL PG/Oracle、openGauss 的后续实现及真库验收清单；Oracle Database 差分暂后置。

- `--branch-balance`：可选的细粒度生成器分支补缺调度，覆盖最终语法树 choice/optional/repeat 与已instrument的原生 AST WHERE/LIMIT，保留随机探索。逐条 `syntax_selected`/`syntax_candidates` 及 `generator_decision_coverage` 分列可发现、生成、执行、成功和检查，**不是**官方 grammar RHS 全分母。默认不改变随机流，仍记录踪迹。

- [锁定版本的 Bison RHS 分支清单](docs/grammar-rhs-inventory.md)：四模式八份 SQL/过程文法源码的真实分支分母、可复算稳定 ID 与未映射清单；真实 parser/内核覆盖仍为 NOT_MEASURED。这是元数据工具，不是第二套生成器。

- [原生 RHS 证据映射](docs/grammar-rhs-inventory.md#native-proof-overlay)：实际渲染的根 query_spec WHERE/LIMIT 类型化结构已连接 51 个版本锁定的独立 RHS ID；仅统计所属整句执行/检查上下文，真实 parser reduction 与逐分支独立行为仍为 NOT_MEASURED。
