# 跳过清单（--skip-file）设计说明

## 1. 背景

随机测试可能触发数据库已知缺陷（例如 IvorySQL 6.0 中 PL/iSQL 异常处理器内再次
抛错后，`exception_handling_estate` 悬空；随后调用 `sys.ora_format_error_stack()`、
`sys.ora_format_error_backtrace()` 或 `dbms_utility.format_error_stack()` /
`format_error_backtrace()` 会触发 SIGSEGV）。

这类目标不能删除出目录清单，否则覆盖率分母会静默变小，也无法解释“为什么没测到”。
因此本功能通过一份可选的**跳过清单文件**在生成/执行前过滤已知危险目标，同时保留
完整的内置目录 inventory，并将被跳过的目标标记为
`targetable=false, filter_reason="skip_list"`。

## 2. 命令行用法

```bash
./sqlsmith --target="$CONNINFO" --generator=ivorysql_oracle \
  --skip-file=docs/skip-known-coredump.list \
  --max-seconds=300 --seed=2026122601
```

- `--skip-file=PATH` 可同时用于随机模式、`--builtin-sweep` 和 `--pre-test`。
- 文件加载或语法错误会在创建数据库连接前直接报错退出，错误信息包含文件名与行号。
- 不传 `--skip-file` 时行为与之前完全一致。

## 3. 文件格式

纯文本，一行一条规则，UTF-8（允许 BOM）和 CRLF/LF 均可。空行、
行首 `#`/`//`/`--` 注释以及行尾 `;` 会被忽略；`#` 作为行内注释时要求前面是空白，
因此目录中带 `#2` 后缀的重复目标 id 不会被误截断。

### 3.1 显式分类规则

| 分类关键字（大小写不敏感） | 含义 | 别名 |
| --- | --- | --- |
| `function NAME` | 标量函数 | `func`, `fn` |
| `aggregate NAME` | 聚合函数 | `agg` |
| `window NAME` | 窗口函数 | `window_function`, `win` |
| `set NAME` | 集合返回函数（FROM 项） | `set_returning`, `srf` |
| `package_function PKG.MEMBER` | package 函数 | `package_func`, `pkgfn` |
| `package_procedure PKG.MEMBER` | package 过程 | `package_proc`, `pkgproc` |
| `procedure NAME` | 独立过程 | `proc` |
| `package PKG` | 整个 package 的所有成员 | `pkg` |
| `feature NAME` | 语句家族名或特性分组名 | `family`, `feature_group`, `statement_family` |

名称支持以下形式（大小写不敏感，双引号和空白会被规范化）：

- 非限定名：`abs`、`ora_format_error_stack`
- 带 schema 的标量函数/过程：`pg_catalog.abs`、`sys.ora_format_error_backtrace`
- package 成员：`dbms_utility.format_error_stack` 或完整形式
  `sys.dbms_utility.format_error_stack`
- package：`dbms_utility` 或 `sys.dbms_utility`

可在名称后附加参数签名来只跳过某个重载，参数类型会通过
`package_meta::canonical_type_name` 规范化（因此 `integer`、`int`、`int4` 等价，
`varchar2`、`varchar` 等价）：

```text
function pg_catalog.abs(int4)
package_function dbms_utility.format_error_stack()
```

不写参数列表时匹配该名称的所有重载；写 `()` 只匹配无参重载。

### 3.2 目录目标 id

可以直接粘贴 `builtin_inventory.json` 中的稳定目标 id：

```text
fn:pg_catalog.abs(int4)
pkgfn:sys.utl_raw.cast_to_raw(text)
fn:pg_catalog.length(text)#2
```

支持的前缀：`fn:`、`agg:`、`win:`、`set:`、`pkgfn:`、`pkgproc:`、`proc:`。
这类规则的目录匹配按完整 id 精确比较（`#2` 只匹配第二个重复目标），同时也会
按解析出的名称/签名过滤通用 routines 列表。

### 3.3 无分类的通用规则

没有显式分类关键字且不带空白时，按“通用规则”解析：

- 名称同时匹配标量函数、聚合/窗口/集合返回函数、package 成员、独立过程；
- 也匹配语句家族名和特性分组名；
- 单个非法分类关键字（例如 `bogus foo`）会报 `unknown category`，不会被静默忽略。

```text
dbms_utility.format_error_backtrace
oracle_pkg_diag_func
oracle
```

其中 `oracle` 会命中 `family_feature()` 返回的 `oracle` 分组，从而跳过全部
`oracle_*` 语句家族。

## 4. 过滤路径

跳过清单在生成器内部有四个落点，保证“目录扫描、随机 SQL、定向 sweep”使用同一
套规则：

1. **内置目录 target（`builtin_catalog`）**
   - `prune_skipped_routines()` 在 `schema_pqxx` 构造末尾和 `reload_test_schema`
     之后调用；
   - 命中的 target 设置 `targetable=false`、`filter_reason="skip_list"`；
   - `oracle_builtin_has_kind()` / `oracle_builtin_pick()` 和 `--builtin-sweep`
     都只消费 `targetable` 目标，因此 sweep 不会生成被跳过的函数/package 成员。
2. **通用 schema 可调用对象**
   - 过滤 `schema::routines`（区分为标量函数 / 用户 package 函数）、
     `aggregates`、`window_functions`、`set_routines` 和 `package_procedures`；
   - 在 `generate_indexes()` 重建索引之前完成，因此通用表达式、结构化查询和
     package 调用不会再采样到被跳过对象。
3. **语句家族/特性**
   - `native_statement_factory()` 的候选选择阶段检查
     `matches_family(f.name)` 和 `matches_family(family_feature(f.name))`；
   - 被跳过的家族不进入权重池。
4. **生成后 SQL 兜底**
   - 对 `native_statement_factory()` 选中的 production 先渲染为 SQL，调用
     `sql_references_skipped()` 检查是否仍包含被跳过目标的调用 `name(` 或
     package 成员访问 `pkg.`；命中则重试其他家族；
   - 该兜底覆盖 `oracle_grammar.cc` 中硬编码的 `dbms_utility`、`utl_raw`、
     `utl_encode` 等模板分支，无需为每个模板重复维护跳过判断；
   - 检查按标识符边界匹配，并同时检查限定名后缀（`sys.foo` 也能识别未限定的
     `foo(` 调用）。

## 5. 覆盖率口径

- `builtin_inventory.json` 仍包含全部目录目标；被跳过的目标不是被删除，而是以
  `"targetable": false, "filter_reason": "skip_list"` 出现。
- 因此 `coverage_report.py` 的 `targetable` 分母会排除已知危险目标，同时报告的
  filtered 明细中能看到 `skip_list` 数量；不会出现无解释的缺口。
- 语句家族 `--grammar-coverage` 输出是静态注册表视图，不应用运行时跳过清单。

## 6. 已知 coredump 示例

仓库提供 `docs/skip-known-coredump.list`：

```text
function sys.ora_format_error_stack
function sys.ora_format_error_backtrace
package_function dbms_utility.format_error_stack
package_function dbms_utility.format_error_backtrace
```

它只跳过与 IvorySQL 6.0 异常处理悬空状态相关的格式化调用；不是整个
`dbms_utility` package（保留 `get_time()` 等安全成员）或整个诊断家族，最大限度
保留其余覆盖。如需更保守，可改用 `package dbms_utility` 或
`feature oracle_pkg_diag_func` / `feature oracle_exception_block`。

## 7. 测试

- `test_live_pretest.cc` 覆盖：注释/BOM/CRLF/inline 注释、各类规则解析、签名与
  类型别名归一化、重载区分、重复目标 id 后缀、package 规则、通用规则、
  family/feature 分组、错误行号，以及 SQL 兜底匹配的边界。
- 远程验证：在 IvorySQL 6.0 Oracle 兼容模式下用跳过清单构建并运行
  `--builtin-sweep` 与随机测试，确认 inventory 中 `filter_reason="skip_list"`
  数量、sweep 不包含被跳过 target、日志中不再出现对应 `signal 11`。