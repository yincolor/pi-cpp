# Tool search 与工具暴露（MCP / 插件）

## 概述

pi-cpp 支持 `tool_search` 工具与 `deferred` / `codemode` / `hidden` 工具暴露级别，使 MCP 与插件的
工具可以延迟声明给模型，由模型按需搜索并加载到下一次模型调用中。核心同时内置 `codemode` 工具
（`CoreCodemodeTool`，由 `plugin_codemode_worker` 在独立 QuickJS worker 中执行脚本）；
带有 `codemode` 暴露的工具不直接声明给模型，而是进入 codemode 工具目录，也可被 `tool_search`
搜索加载。MCP 同样支持 `lazy: true` 延迟连接。

## 暴露级别

### MCP

`mcp.json` 服务条目支持：

- `exposure`: `codemode`（默认）、`direct`、`deferred`、`hidden`
- `toolExposure`: 按工具名或通配符覆盖，如 `{"echo": "deferred", "admin_*": "hidden"}`
- `codemode-deferred` 作为 `codemode` 别名接受

语义：

| exposure | 初始声明给模型 | tool_search 可搜索/加载 | 说明 |
| --- | --- | --- | --- |
| `direct` | ✅ | ❌ | 直接声明 |
| `deferred` | ❌ | ✅ | 搜索后加入下一次模型请求 |
| `codemode` | ❌ | ✅ | 默认级别：进入 codemode 工具目录，存在此类工具时自动激活 `codemode` 工具；也可由 `tool_search` 加载 |
| `hidden` | ❌ | ❌ | 完全不注册 |

### 插件（`pi-cpp` 模块）

`api.registerTool()` 的工具定义支持可选 `exposure`（见 [`plugin-api.md`](plugin-api.md) §2.2）：

- `direct`（默认）、`deferred`、`codemode`、`hidden`
- `hidden` 工具不进入模型工具集与工具目录；其它未知字符串按 `direct` 处理
- 与内置工具同名的注册会被跳过（保留内置工具）

## tool_search 工具

- 名称：`tool_search`
- 参数：
  - `query`：搜索词（必填，不能为空/全空白）
  - `limit`：可选，正整数，默认 8
- 排序：Okapi BM25（k1=1.2, b=0.75），字段加权：工具名 3x、命名空间 0.5x，
  描述 + 参数 schema 文本按词频归一化；完整名/本地名精确匹配优先，其次覆盖词数、分数，
  同分保持注册顺序。工具 ID 中的 `__` 分隔支持本地名匹配。
- 返回文本：
  - 未命中：`No matching tools found.`
  - 命中：`Loaded N tool(s). They are available from your next call:` + 每行
    `- <name>: <描述首行>`
- details：`{"loaded": ["..."]}`

## 激活规则

- 存在 `deferred` 暴露的工具，且未使用 `--no-tools` / `--no-plugins` 或显式禁用 `tool_search`
  （`-tool_search` / `--exclude-tools` 匹配，或 `-builtin:tool-search`）时，`tool_search` 自动加入模型工具集。
- 存在 `codemode` 暴露的工具时，自动启用内置 `codemode` 工具（同样受 `-codemode`/`--no-tools` 抑制）。
- 也可显式启用：settings `defaultTools: ["+tool_search"]` 或 `--tools ...tool_search...`。
- 搜索命中后，工具会动态加入当前 Agent 工具集，并在下一次模型请求中声明，可直接调用。
- 已加载工具在当前进程内保持声明；每次激活会向 session 追加 `custom` entry
  `pi-cpp.tool-search-loaded`（`{tool: name}`），启动/重载/打开 session 时重放并恢复加载集合。

## 测试

`tests/rpc_test.py::test_tool_search_and_exposure` 覆盖：

- MCP deferred 服务 + `toolExposure` 直接暴露部分工具
- 插件 direct / deferred / hidden 工具
- 搜索前 deferred 工具未声明、`tool_search` 自动激活、搜索后下一轮工具被声明
- 通过 tool_search 加载并调用 MCP 工具与插件工具
- `--tools +read,-tool_search` 显式禁用自动激活时 deferred 工具不可见

## 已知限制

- MCP 默认 exposure 为 `codemode`（`mcp.json` 可显式改为 `direct`/`deferred`/`hidden`）；
  插件工具默认 `direct`。
- `tool_search` 搜索延迟注册表（含 `deferred` 与 `codemode` 条目），不搜索已直接声明的工具。
- tool_search 加载状态通过 session custom entry 持久化；不会修改既有分支的 deferred 注册表，
  仅恢复当前分支声明的已加载集合。
- tool_search 仅搜索延迟工具；已声明工具不参与排序。
- MCP lazy 延迟连接与 `mcp-cache.json` 已实现；`notifications/tools/list_changed` 会触发重新枚举并
  注册新工具（插件 MCP server 注册/注销会同步刷新）。
