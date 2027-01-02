# Tool search 与工具暴露（MCP / 扩展）

## 概述

pi-cpp 支持 `tool_search` 工具与 `deferred` / `codemode` 工具暴露级别，使 MCP 和 QuickJS 扩展的工具
可以延迟声明给模型，由模型按需搜索并加载到下一次模型调用中。

pi-cpp 的扩展宿主已内嵌 QuickJS，但按约定核心**不实现 codemode JS 脚本工具**；带有 `codemode`
暴露的工具通过 `tool_search` 加载（与上游 tool_search 可加载 codemode/deferred 工具的行为一致）。
MCP 同样支持 `deferred`/`codemode`/`hidden` 以及 `lazy: true` 延迟连接。

## 暴露级别

### MCP

`mcp.json` 服务条目支持：

- `exposure`: `direct`（默认，保持兼容；上游默认为 `codemode`）、`deferred`、`codemode`、`hidden`
- `toolExposure`: 按工具名或通配符覆盖，如 `{"echo": "deferred", "admin_*": "hidden"}`
- `codemode-deferred` 作为 `codemode` 别名接受

语义：

| exposure | 初始声明给模型 | tool_search 可搜索/加载 | 说明 |
| --- | --- | --- | --- |
| `direct` | ✅ | ❌ | 直接声明 |
| `deferred` | ❌ | ✅ | 搜索后加入下一次模型请求 |
| `codemode` | ❌ | ✅ | 无 codemode 脚本运行时，由 tool_search 作为兼容入口 |
| `hidden` | ❌ | ❌ | 完全不注册 |

### QuickJS 扩展

`pi.registerTool()` 的工具定义支持可选 `exposure`：

- `direct`（默认）、`model-only`（按 `direct` 处理）、`deferred`、`codemode`、`hidden`
- `codemode-deferred` 作为 `codemode` 别名
- `hidden` 工具不注册；非法值打印诊断并跳过该工具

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

- 只要存在非 hidden 的 `deferred` / `codemode` 工具，且未使用 `--no-tools` 或显式禁用
  `tool_search`（`-tool_search` / `--exclude-tools` 匹配），`tool_search` 会自动加入模型工具集。
- 也可显式启用：settings `defaultTools: ["+tool_search"]` 或 `--tools ...tool_search...`。
- 搜索命中后，工具会动态加入当前 Agent 工具集，并在下一次模型请求中声明，可直接调用。
- 已加载工具在当前进程内保持声明；每次激活会向 session 追加 `custom` entry
  `pi-cpp.tool-search-loaded`（`{tool: name}`），启动/重载/打开 session 时重放并恢复加载集合。

## 测试

`tests/rpc_test.py::test_tool_search_and_exposure` 覆盖：

- MCP deferred 服务 + `toolExposure` 直接暴露部分工具
- 扩展 direct / deferred / hidden 工具
- 搜索前 deferred 工具未声明、`tool_search` 自动激活、搜索后下一轮工具被声明
- 通过 tool_search 加载并调用 MCP 工具与扩展工具
- `--tools +read,-tool_search` 显式禁用自动激活时 deferred 工具不可见

## 已知限制

- 核心不实现 codemode JS 脚本工具（扩展宿主有 QuickJS）；codemode 暴露工具通过 tool_search 加载。
- MCP 默认 exposure 仍为 `direct`（上游为 `codemode`），避免破坏已有配置与直接调用体验。
- tool_search 加载状态通过 session custom entry 持久化；不会修改既有分支的 deferred 注册表，
  仅恢复当前分支声明的已加载集合。
- tool_search 仅搜索延迟工具；已声明工具不参与排序。
- MCP lazy 延迟连接与 `mcp-cache.json` 已实现；`notifications/tools/list_changed` 会触发重新枚举并
  注册新工具（运行时扩展注册的 pending namespace/动态刷新细节仍有限）。
