# PostgreSQL / IvorySQL / openGauss 混沌测试验收路线

## 目标与禁止混淆的指标

主要目标：PostgreSQL、IvorySQL PG、IvorySQL Oracle、openGauss 四种独立模式。Oracle Database 差分暂后置，IvorySQL Oracle 模式仍为一级目标。沿现有 C++ SQLsmith 扩展，不另写一套生成器。随机生成、实际执行、验证结果与缺陷最小复现是一条流水线。

`--grammar-coverage` 当前是顶层 grammar rule 的静态注册映射，并不是实际执行、子产生式分支或结果正确性覆盖。以明确版本/兼容模式/配置/构建为分母，分别计数：

| 指标 | 分子/分母定义 |
| --- | --- |
| 规则映射 | 存在生成映射的 grammar rule / 该版本提取的 rule |
| 语法分支覆盖 | 已实际生成的规范化 RHS alternative ID / 指定起点及深度限制下可达 alternatives |
| 生成与解析 | 实际生成独特分支、结构及 SQL 的数量；解析通过与失败分别记录 |
| 真实执行覆盖 | 实际送入 DUT 的去重分支/场景及签名 / 本轮环境支持并可安全构造的目标 |
| 预期错误覆盖 | 单点负向变异命中预期错误类 / 有明确预期的负例 |
| 语义覆盖 | 独立 oracle 有实际结果且判定通过的目标 / 有明确定义及可用 oracle 的目标 |
| 运维覆盖 | 事务状态、并发时序、权限、崩溃恢复等已经验证的场景 / 明确定义的场景清单 |

不能把 keyword/token 出现、重复执行、same-engine repeatability、一条 SQL 没报错视为独立语义 PASS。不可达、未支持、受深度预算限制、无 fixture、无独立 oracle 分列，禁止从总分母静默剔除。组合空间无限，必须报告深度/长度/参数桶和 pairwise/特定 k-way 组合范围，不能宣称无限空间100%。

## P0：先验隔离及可信证据

- [x] 原生报告错误组 JSONL 与 summary.errors 同源，异常分类计数及 CI 指纹不一致失败关闭。
- [x] 原始 DSN 不入报告；同名 schema 冲突不接管、不清理；首次创建成功才持有清理资格；清理结果参与退出判定。
- [ ] 普通只读/rollback、状态改变、集群 DCL/运维、故意出错等 lane 分离。集群级操作只在一次性实例使用，不能指向共享数据库；非管理员默认，必要权限显式提供。
- [ ] catalog 限定 run-owned schema，禁止用未授权既有用户对象作为写目标；真实功能/版本识别和准入依据不能只靠库名判断。Oracle 差分清理全 schema 问题需后续独立处理。
- [ ] search_path/timeout/角色/GUC 每次会话恢复及重连重新验证；状态恢复或 metadata 刷新失败须结束该 lane，不能在半恢复状态继续。
- [ ] 清理台账覆盖 schema、role/db/tablespace、扩展、配置、连接、外部对象；对比前后基准状态并在失败时保留证据。
- [x] 四模式 CI 矩阵先做全部元数据 preflight，缺/错模式拒绝执行，截断或缺失回执、夹具/清理/验证失败返回非零；每轮唯一目录。仅 fake runner 验收，实际四库待测。
- [ ] 每轮独立目录存储二进制 SHA、source commit、manifest SHA、grammar SHA、版本模式、功能配置、seed 及选项、skip 规则哈希、生成顺序、SQLSTATE/耗时/实际结果、真实 exit code。只对同一环境语义和可比较 workload 作回归判断。

P0 回归：C++ fake DUT 检查碰撞、超长标识符、部分创建、重连/恢复失败、证据不可写、错误指纹变化及合成口令；随后在四个一次性数据库实例验证，不连接生产库。当前两轮修复仅通过 CPU/CLI 回归，不代表四库实际通过。

## P1：在 native AST 内建立真实语义 oracle

文件：`prod.hh`、`result_verify.*`、`dut.hh`、`postgres.cc`、`scenario_prods.*`、`sqlsmith.cc`。语义合同随 AST 节点生成，再由 host 检查实际值。

- [x] 第一小步：`select_norec_count_pair`（WHERE COUNT vs CASE SUM）及 `select_tlp_count_pair`（总数 vs TRUE/FALSE/UNKNOWN 分区计数），只从本轮普通整型夹具挑选确定性谓词，同一语句单快照返回两列真实值，由 C++ 主机严格比对。注入错误计数、NULL、分数和形状异常全部失败。计数关系不是全量 TLP，也没有真库验收。
- [x] 同一服务器通用重复性：结果按列类型 OID、NULL 标志、长度和值字节编码，限定一万行、8 MiB（额外 bag 捕获）；超限/缺失或第二次运行错误标 INCONCLUSIVE，后一种另按实际 SQLSTATE 分类。无序结果精确多重集比较（含重复行），保留 ordered digest 供诊断。已通过 CPU 夹具重排、类型/NULL/重复/字节边界与人为碰撞负例；真库尚未复验。
- [ ] 真正的 ORDER BY 顺序 oracle、基于 catalog 的易变函数/同一快照证明、跨引擎类型归一化和完整独立行集合语义 oracle；禁止把稳定错误和普通重复性称为正确性。
- [ ] 在 `query_spec` AST 上构造同一快照多查询 group：TLP WHERE 的全结果行袋等于 TRUE/FALSE/UNKNOWN 三个分支的 UNION ALL 行袋；NoREC 优化 WHERE 计数 vs 不含 WHERE 的显式 CASE 扫描计数。只允许 total deterministic predicate；防止 volatility、LIMIT/FETCH/OFFSET、DISTINCT ON、unordered window/aggregate 等造成假阳。
- [ ] DQP（实际不同执行计划）在同一隔离快照下切换合法优化策略/索引；执行前后记录 EXPLAIN，计划未变化只能算 INCONCLUSIVE。无序 query 排序变动不视为错误。
- [ ] 聚合、DISTINCT、GROUP BY/HAVING、OUTER JOIN 各有专门前提和 oracle；例如全局 COUNT/SUM 可按分区合并，NULL/重复/空集行为显式建模。不把浮点累计舍入、未指定排序、不同 collation/session 设置的合法差异当数据库 bug。
- [ ] 函数定向测试应由 catalog 标识实际 overload，采用完整类型和值域以及独立 expected value（如有限三值逻辑模型、精确整数/decimal、Unicode字节长度、日期边界）；只把同值相等、返回形状、自身两次一致标对应弱证据，不算独立 verified。
- [ ] PG vs IvorySQL PG 同特性同版本语义可做跨引擎对照；涉及 IvorySQL Oracle 特有 NULL/空串、隐式 cast、ROWNUM、日期、PL/iSQL 等仅使用正确模式的确定性合同或官方规则。openGauss 只对共同契约使用跨引擎比较；配置、已知版本差异和未定义行为不是 bug。Oracle DB 后置。

P1 回归：每种 oracle 至少有一个正常和一个人为制造错误的夹具，证明能正确拒绝错误而非总返回PASS；四模式用正确支持矩阵执行实际生成 SQL；每条记录 oracle ID、前提、两侧原始值或有界摘要及判定理由。不同语义类别独立计数，不按重复执行数虚高。

## P2：grammar 真分支覆盖及目录类型函数

文件：`grammar_manifest.hh`、`grammar_tree.*`、`prod.*`、`expr.*`、`grammar.*`、`grammar_ext.*`、`oracle_grammar.cc`、`opengauss_grammar.cc`、`family_scheduler.*`、`query_budget.*`。

1. 从锁定版本 PG gram.y/PLpgSQL grammar、Ivory ora_gram.y/pl_gram.y、openGauss gram.y及对应过程 grammar 抽取 rule、alternative、可选/重复、递归边及源文件版本哈希；构建静态可达性图，标不可达原因。grammar 文件中的语义动作不直接执行。
2. 初始实现：`--branch-balance` 在已保留 SQL 的最终 grammar_tree choice/optional/repeat 及 typed AST WHERE/LIMIT 分支中记录实际可选和命中ID，使用先探索不足分支、保留20%随机探索的调度。默认关闭调度改变、仍记录踪迹，保持原始随机数流。中间字符串片段及未暴露的AST节点不计踪迹；可发现分支不是完整语法文件分母。后续给现有 C++ prod/grammar_tree 节点绑定稳定 rule+alternative ID，并在实际选择处记 coverage trace（不是扫描输出关键词）；目标分支选中后以现有 scope/类型/依赖对象求解，再由原生节点渲染。无法产生合法实例列明阻塞。先覆盖 SELECT表达式、JOIN、子查询、集合操作，接着 DDL/DML/DCL、过程体。旧家族无需一夜重写。
3. 按未命中 branch/类型签名/交互组合进行加权，保留一部分纯随机和故意非法场景。重复形状、失败次数、耗时分别约束；预算达到时报告 INCOMPLETE，不得把高失败族永久静默掩盖。
4. 从 pg_proc/proargtypes/proallargtypes/proargmodes/proargdefaults/variadic、pg_cast、pg_operator、pg_type、pg_enum、pg_range、复合类型等建立目标签名和有效实参 contract；区别同名不同 schema/overload、实际函数解析与生成意图。参数覆盖 NULL/非NULL、默认/具名/IN/OUT/INOUT、variadic空/单/多、polymorphic 实例化、域、数组/范围/复合值、typmod、字符与自定义类型。
5. 从 `type_value.*` 升级值域覆盖桶：整数溢出邻域、decimal 精度/scale 极值、浮点非有限值、字符Unicode与collation、空串/NULL/长文本、时间闰年/DST/时区、JSON嵌套、数组上下界、domain/check/enum/range/LOB。失败用例只改变一个约束，声明期望 SQLSTATE，避免把任何22/23错误都预设成正确。
6. 按引擎版本、兼容模式和实际能力标记支持。openGauss A/B等模式不应共用硬编码拒绝列表，且 feature gaps 分层而非直接算数据库 bug。所有不可生成/不可执行条目有可追踪原因。

P2 验收：对抽取 rule/alternative、递归最小展开、人工插入的缺失分支、目录重载、签名解析、边界桶和覆盖计数写纯单元测试；再用实际数据库有限种子验证每个可达目标。PG、Ivory双模式、openGauss的分母各自发布。

## P3：程序体、对象生命周期、并发

- 在原生 C++ 增加结构化 procedural_prod（共享表达式 AST 和作用域），并按 PL/pgSQL、Ivory PL/iSQL、openGauss 支持的子句生成。变量/record/cursor 声明与嵌套遮蔽、赋值、IF/CASE、循环0/1/多/退出/continue、异常处理、动态 SQL、默认参数、返回值、OUT/INOUT、递归限深、overload、包spec/body和初始化状态。用有限程序状态模型预测输出、异常和表副作用，而非只检查编译成功。
- 将 `live_pretest` 扩为依赖图和数据分布模型：空表、单行、重复/NULL密集、极值、偏斜、索引、FK/约束、分区、view/trigger、函数、sequence 等。DDL/DML 生命周期每一步记录实际结果和对象状态，不能被最后 DROP 成功覆盖中途计数失败。
- 隔离 DML 后比较 INSERT/UPDATE/DELETE/MERGE 数据状态、RETURNING、约束、触发器、副作用；DDL 检验依赖关系、创建/修改/删除及实际目录；DCL 用一次性受限角色检查允许/拒绝及状态恢复。
- 并发从随机线程 probes 升级为可回放的有限会话时序图：事务隔离、快照、SAVEPOINT、阻塞/死锁、并发 DML/DDL、锁与回滚。根据数据库声明的隔离级别建立允许状态集合，实际结果不在集合才标候选缺陷。保存调度时序，而不是只有随机seed。

P3验收：每个程序/对象/时序模型含正常、错误、边界和人为错结果注入；真库执行必须使用独立实例、清理验证与完整回执，不涉及共享库。

## 内核模块覆盖清单（不是 SQL 文本覆盖率）

下面的“现有触达”只表示已审到生成器/执行器入口，或项目文档存在历史回执；没有本轮真实内核函数/branch 覆盖。优先补模块行为 oracle，而非仅凭语法关键词宣称模块全部测到。

| 模块 | 当前可触达的生成路径 | 主要变量/场景缺口、验证机制 | 优先级 |
| --- | --- | --- | --- |
| Lexer / parser / PL parser | 原生 AST、手写 grammar_tree；PG/Ivory/openGauss 可选本地 parser | 全 grammar alternative/产生式 trace，关键字、引用、注释、Unicode、边界标识符、匿名块/嵌套；解析接受/拒绝及错误位置对照，独立语义另计 | P1 |
| Analyze / 类型推断 / 函数解析 | pg_type/proc/operator/cast、expr/value_expr、内置轮转 | polymorphic、重载、隐式/显式cast、UNKNOWN/NULL、typmod、collation、作用域与可见性；记录实际 resolved overload，针对非法双胞胎的SQLSTATE和合法值域 oracle | P1 |
| Rewrite / view / rules / RLS | CREATE VIEW/RULE/POLICY、依赖生命周期 | nested view、规则递归、可更新性、RLS USING/WITH CHECK、多角色；视图展开等价/受限角色可见行模型 | P1 |
| Planner / optimizer | SELECT/CTE/JOIN/EXISTS/子链接/集合/分组/窗口 | 多表组合、参数化计划、统计倾斜、prepared/custom/general plan、索引选择、外连接NULL；TLP/NoREC/PQS/DQP（真实计划不同） | P1 |
| Executor / 表达式 / 聚合 | AST谓词、内置矩阵、两列计数关系 | 排序/bag、重复/NULL、grouping sets、window frames、SRF、哈希/排序聚合、并行/溢盘；三值逻辑/行袋/独立小数据模型 | P1 |
| Heap / page / buffer / access methods | 表/数据/UPDATE/DELETE、ANALYZE/VACUUM 等家族 | 多页、大对象、HOT、free space、TOAST/ustore、不同页分布/索引AM；一次性实例上逻辑状态指纹、catalog检查、正式完整性工具 | P2 |
| 索引 / 约束 | PK/FK/check、索引创建、DML生命周期 | unique与NULL、partial/expression、多列、GIN/GiST/BRIN及目标支持的AM、约束延迟、排他、冲突目标；逻辑行集等价及错误后状态无变化 | P1 |
| Trigger / rule / 分区路由 | CREATE TRIGGER、表/分区相关家族 | BEFORE/AFTER/INSTEAD OF、行/语句级、递归、OLD/NEW、级联、分区触发/附加/拆卸/裁剪；记录触发计数、目标表状态及路由结果 | P1 |
| 存储过程 / PL-iSQL / 包 | DO/CREATE FUNCTION/PROCEDURE、Ivory与openGauss package 家族 | 结构化程序 AST、变量/作用域、游标、OUT/INOUT、默认/命名重载、异常、动态SQL、package状态；有限解释/状态模型对照 | P1 |
| DDL / catalog / 依赖 | CREATE/ALTER/DROP 多家族、定期目录刷新 | 整个依赖图、rollback、CASCADE/RESTRICT、rename/owner、类型/函数/索引/约束交叉变化；catalog前后图 diff 及每步断言 | P1 |
| DCL / permissions / security | 角色、GRANT/REVOKE、SET等家族 | 最小权限、继承/role切换、default privileges、search_path、schema access；授权矩阵允许/拒绝和状态回执；只用一次性实例 | P2 |
| TM / MVCC / lock / 并发 | BEGIN/ROLLBACK、SAVEPOINT、并发 probes | barrier可复放时序、读写快照、锁/死锁、序列化、DDL与DML并发；同隔离级别允许结果集合/无丢失更新，恢复事务 | P1 |
| WAL / checkpointer / crash recovery / replication | 部分维护、publication/subscription家族 | 独立一次性实例故障场景、检查点前后、已提交/未提交事务恢复、重放/逻辑复制；持久化状态模型及恢复完整性，不能攻击共享实例 | P2 |
| 分区 / FDW / extension | 分区、外表/FDW、extension家族 | 路由/裁剪和分区键边界、跨源类型/NULL/错误传播、extension安装升级卸载；本地合成外部数据源及独立状态对照，版本配置逐项标明 | P2 |
| Protocol / Session / driver | libpq连接、PREPARE/EXECUTE、session语句；Redis独立RESP2 | PostgreSQL协议扩展查询、bind格式、cursor/portal、COPY、断连重连、cancel、错误后恢复、连接池；协议轨迹与状态机模型，禁止连接未经授权目标 | P2 |

### 可选内核反馈驱动（独立编译环境）

只在合法授权的独立数据库源码构建上启用 GCC gcov 或 LLVM source-based coverage，按 engine/version/build_config 建立模块、函数、行及 branch 分母；运行前建立基线，按固定种子和隔离 lane 单独收集 `.gcda` / `.profraw`，merge时仅合并同一源码和构建。SQL生成证据关联覆盖增量，不将其他版本或模式的覆盖合并成一个百分比。跟踪“第一次新增内核branch”的SQL组，以增量覆盖/真实错误为优先调度反馈，保留随机和边界探测。覆盖仪表化本身需要干净、可溯源的测试构建，不改现有运行库，也不是语义 correctness oracle。本轮未取得任何数据库内核 gcov/LLVM 数据，全部真实模块覆盖为 NOT_MEASURED。

## P4：候选缺陷最小化和回归

1. 按实际故障机制分层：parser差异、generator错误、环境能力/权限、预期SQLSTATE、真实crash/断连、语义oracle不一致、恢复/证据失败。必须保存原始例子及判定前提；不能在未核对文档/实例前提交兼容性bug。
2. 复现优先固定 SQL/DDL/seed/实际数据/模式/版本/计划，独立隔离环境重复验证。再逐步缩减 AST、行数据、依赖对象和会话时序。删减后保持同一错误类或同一语义差异证据，而不是仅要求 SQL 仍然报错。
3. 加回归到同一原生架构的可复放语料；追踪已知上游 issue/PR。发现已修复的错误应保留历史用例，skip 文件不代表修复。
4. 每个小 commit 后完整构建/CMake CTest，明确 parser=ON/OFF、是否连接实际数据库、引擎版本和模式。四库在线验收在各自一次性实例运行，输出明确 PASS/FAIL/INCOMPLETE，缺目标不得称全绿。

优先级：P0安全与回执 → P1语义 → P2全语法分支和签名 → P3过程/状态/并发 → P4缺陷回放持续迭代。P1/P2可在可靠隔离下交替推进。新增语法分支只是手段，能复现数据库实际错误才是结果。

### P2 阶段进展：官方源码级 RHS 分母

[锁定版本的 Bison RHS 分支清单](grammar-rhs-inventory.md) 已补齐四模式 SQL + PL 文法的源码级可复算分母、逐分支 ID 和显式未映射列表。下一步从 `syntax_selected` 原生生成树/AST 决策建立 reviewed 的语义映射，以及实测解析/执行/独立校验的逐键证据；不要直接用词法匹配或 count 比例填充官方覆盖率。源码中语义动作可能继续调用手写子解析器，仍需另行建模。

P2 最小闭环新增：从原生根 query_spec 实际渲染的 WHERE/LIMIT 结构及对应 AST 决策，映射四个 SQL 来源中的 51 个精确 RHS ID，详见[原生证据映射](grammar-rhs-inventory.md#native-proof-overlay)。CPU 目录夹具已验证覆盖所有映射项；没有真库执行或逐 RHS parser reduction。其余 SQL/PL 分支、类型函数、语句生命周期和内核反馈仍需持续扩展。
