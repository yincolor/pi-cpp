# pi-cpp 生态 CLI（sessions / stats / doctor / completion / 导出）

本批实现 pi-rust 风格的离线运维 CLI；均不访问网络、不启动 MCP 服务器。

## sessions

```
pi-cpp sessions [list] [--all] [--limit <n>] [--json]
pi-cpp sessions rm <id-prefix|path>... [--yes]
pi-cpp sessions prune --older-than <duration> [--all] [--dry-run] [--yes]
```

- 作用域：默认当前项目（cwd 对应 session 目录；遵循 `--agent-dir` / `--session-dir` / `--cwd`）；
  `--all` 列出全部项目会话。
- 列表顺序按文件修改时间倒序；JSON 字段：
  `id,path,cwd,name,modified,messageCount,promptCount,assistantTurns,cost,firstPrompt,model,provider,valid,error?`
- `rm`：
  - 接受路径或 ID/前缀；前缀匹配多个会话时报错并**不删除任何文件**。
  - 非交互终端且没有 `--yes` 时拒绝删除（exit 1）。
  - 支持一次删除多个目标。
- `prune --older-than <duration>`：
  - duration 为单位 `s`/`m`/`h`/`d`/`w` 的正整数。
  - `--dry-run` 只打印将删除的路径和可释放空间。
  - 实际删除需 `--yes` 或交互确认；不删除最近会话；输出释放字节数。
- 会话文件解析失败仍会列出（`valid:false` + `error`），不会中断整个列表。

## stats

```
pi-cpp stats [--all] [--since <duration>] [--json]
```

- 聚合会话/消息：
  - 顶层：`scope,sessions,prompts,assistantTurns,totals{input,output,cacheRead,cacheWrite,totalTokens,cost}`
  - `byModel`：`provider,model,assistantTurns,input,output,cacheRead,cacheWrite,totalTokens,cost`
  - `byDay`：按 assistant 消息时间戳（UTC `YYYY-MM-DD`）聚合最近 14 个有活动的日期
- `--since` 按会话文件 mtime 过滤。
- 文本输出包含 Sessions / Prompts / Assistant turns / token / cost 与按模型/按天明细。

## doctor

```
pi-cpp doctor [--json] [--agent-dir <dir>] [--cwd <dir>]
```

检查项：
- version / platform / 可执行文件路径
- PATH 中先于当前程序的其它 `pi`/`pi-cpp`（warning，不单独导致失败）
- `settings.json`（pi-cpp 配置目录、pi agent 回退目录、项目 `.pi-cpp` / `.pi`）、
  `models.json`、`models-store.json`、`auth.json`、`mcp.json` 的 JSON 解析
- `auth.json` credential 结构校验（不输出 secret），以及常见 provider 环境变量凭据
- MCP stdio server 的 `command` 是否可在 PATH/路径中找到（不启动服务器）
- 终端能力：stdin/stdout/stderr 是否 TTY、TERM、颜色支持、平台终端描述

退出码：发现 error 时 1，否则 0。warning（例如 PATH 中其它 pi）不计入 `problems`。

## completion

```
pi-cpp completion bash|zsh|fish|powershell
pi-cpp completion --help
```

输出包含子命令、常用选项、文件补全；`--model` / `--provider` 动态从
`pi-cpp --list-models` 获取。完整模型/所有选项补全仍比 pi-rust 简化。

## 导出格式扩展

`--export <input> [output]` 按输出扩展名选择格式：

- `.html` / `.htm` / 无扩展名 → HTML
- `.md` / `.markdown` → Markdown（会话头、User/Assistant、thinking 折叠、tool call JSON、
  tool result 截断到 4000 字符、compaction checkpoint 引用）
- `.jsonl` → 规范化严格 LF JSONL（header + entries）

无 `output` 时默认仍为 `pi-cpp-session-<stem>.html`。

## 测试

`tests/rpc_test.py::test_ecosystem_cli` 覆盖：
- 会话列表/limit/all/JSON/文本；
- stats 项目/全项目/`--since`/按模型/按天；
- Markdown/JSONL 导出；
- doctor 正常、无效项目 settings、缺失 MCP 命令且不泄露 credential；
- 四种 shell completion 与错误 shell；
- sessions rm 前缀歧义、非交互无 `--yes` 拒绝、前缀/路径删除；
- sessions prune dry-run、无 `--yes` 拒绝、确认删除与释放输出。

## usage / share / bug / update / mcp --json

```
pi-cpp usage [--all] [--since <duration>] [--json]
pi-cpp share [session <path|id>] [--output <file.html>] [--gist] [--json]
pi-cpp bug [message] [--output <file>] [--json]
pi-cpp update [self|pi|models|packages|plugins|all|<package>] [--dry-run] [--json]
pi-cpp mcp list [--json]
```

- `usage`：离线本地用量聚合（Sessions / Assistant turns / tokens / cost / `byProvider` / `byModel`）；
  JSON 含 `quotaAvailable:false` 与说明，不查询订阅额度端点。
- `share`：将指定会话（默认当前项目最近会话）导出为自包含 HTML 并打印路径；`--gist` 在
  `gh` CLI 已登录时调用 `gh gist create --public=false` 上传并打印 URL；不依赖网络可只用本地导出。
  TUI `/share` 与 RPC prompt `/share` 复用同一 `shareSessionStore` 逻辑（导出当前活动会话）；
  TUI `/bug` 与 RPC prompt `/bug` 复用 `buildBugReport` 生成同名本地脱敏报告；RPC prompt `/trust`
  返回 `get_trust_status` 状态/options，`/trust` 的持久化决定仍由 `set_project_trust` 或 TUI 选择器写入。
- `bug`：生成本地脱敏报告（版本/平台/cwd/agentDir/环境变量名/脱敏 settings/凭据 provider 名称/
  MCP 文件列表/崩溃记录 `crashes`（来自 agent-dir `crashes.json`，含 timestamp/kind/message/stack/cwd，
  经同一 redact 过滤；兼容信号处理产生的行式记录）/可选提示文本），输出 Markdown 或 `--json`，
  `--output` 写文件；**不上传**。崩溃记录由 `pi/runtime/crash_log.hpp` 写入（`std::terminate` + 致命
  信号处理器，保留最近 5 条、7 天过期），启动时未通知的崩溃会打印一行提示。
- `update`：`self|pi` 运行 `PI_SELF_UPDATE_COMMAND` 或 settings `selfUpdateCommand`；`models` 若配置了
  `PI_MODELS_UPDATE_COMMAND`/`modelsUpdateCommand` 则执行外部命令，否则内置从 pi.dev 刷新已配置
  内置 provider 的模型目录并原子写入 `<agent-dir>/models-store.json`（ETag/Last-Modified 缓存，
  支持 `--json`/`--dry-run`/`--agent-dir`/`--cwd`，可用 `PI_CATALOG_BASE_URL` 指向测试目录服务）；
  `packages|plugins|<name>` 委托 `pi-cpp packages update`；`all` 依次执行。详见 `docs/install.md`。
- `mcp list --json`：输出配置条目状态（包含 enabled 与 OAuth 状态）。

## 已知限制

- `sessions` 的 JSON 字段为 pi-cpp 定义，未逐字段对齐 pi-rust。
- `doctor` 只做本地静态检查：不验证模型网络连通性、`models.json` 业务字段、provider API key 有效性，
  不启动 MCP 或检查 `pi` 版本。
- `completion` 为静态+模型动态补全，未覆盖所有选项/子命令参数与 `--` 后文件补全细节。
- `pi-cpp plugins` 与 `pi-cpp packages` 已实现（见 `docs/packages.md`、`docs/plugins.md`）；CLI/settings 统一使用 `plugins` 术语（`--plugin`/`--no-plugins`、settings `plugins`、`plugins list|info|validate`、`pi config` 资源类型 `plugins`）。
- 已实现 `pi-cpp import` 与 prompt history 持久化（见 `docs/import-and-history.md`）。
- 已实现 `--max-turns` / `--max-cost` / `--output-schema`，见 `docs/run-limits.md`。
- `share` 默认本地 HTML；`--gist` 依赖外部 `gh` CLI；未实现 Radius 上传/短链服务。
- `bug` 不上传；`update` 无内置远程自更新（需配置外部命令），模型目录内置 pi.dev 刷新，packages
  仍为本地更新；
  无二进制发布包/安装器（提供 `scripts/install.sh` + CMake install）。
