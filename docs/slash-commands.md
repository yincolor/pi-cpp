# 内建斜杠命令（非 TUI / RPC prompt 分发）

在 RPC 模式的 `prompt` 消息中，以 `/` 开头且匹配内建命令的输入会在模板/技能展开与
扩展命令之前由宿主本地处理，不发送给模型。响应仍为 `command: "prompt"`，
`data.disposition = "handled"`，并附带命令专属字段；不会写入 prompt history。

当前支持：

| 命令 | 参数 | 行为 / 响应 data |
| --- | --- | --- |
| `/help` | 无 | 返回 `commands` 数组与 `message` 说明 |
| `/reload` | 无 | 重新加载 settings/packages/skills/prompts/plugins/MCP/认证等（见 `docs/reload.md`） |
| `/compact [instructions]` | 可选自定义摘要指令 | 同步执行 LLM 手动压缩；发出 `compaction_start`/`compaction_end(reason:"manual")`；`data` 含 summary/firstKeptEntryId/tokensBefore/estimatedTokensAfter/usage/details 与 `disposition`。无会话/正在运行/无可压缩内容返回错误 |
| `/model [<provider>/<model>]` | 无参数查询当前模型；否则切换 | 查询返回 `model`；切换调用 set_model 同等逻辑并持久化 model_change，返回新 `model`；非法参数/模型不存在返回错误 |
| `/thinking [<level>]` | `off/minimal/low/medium/high/xhigh/max` | 无参数返回当前 `thinkingLevel` 与 `availableLevels`；有参数按模型 clamp 后设置、持久化 thinking_level_change 并发出 `thinking_level_changed`，返回实际级别 |
| `/name <name>` | 会话名 | 清理换行后设置 sessionName，持久化 session_info，发出 `session_info_changed`，返回 `name` |
| `/new [name]` | 可选会话名 | 停止当前运行并创建新会话（等价 `new_session`），可设置初始名称；返回 `disposition` |
| `/status` | 无 | 返回当前 `model`、`thinkingLevel`、`sessionId`、`sessionFile`、`sessionName`、`messageCount`、`isStreaming` 与累计 `cost` |
| `/export [html\|md\|markdown\|jsonl] [path]` | 可选格式与输出路径（含空格需整体处理；常用单独路径） | 导出当前会话到 HTML/Markdown/JSONL；默认当前 cwd `pi-cpp-session-<stem>.<ext>`；返回 `path`/`format`/`bytes`；无活动会话报错 |
| `/mcp` | 无 | 返回已连接 MCP 服务器与工具摘要（`servers`/`serverCount`/`toolCount`），不主动启动新连接 |
| `/settings` | 无 | 返回当前生效设置摘要（cwd/agentDir/sessionDir/model/thinking/autoCompaction/autoRetry/transport/showImages/imageWidth/tools 开关/trust 诊断/MCP 与资源计数）；TUI `/settings` 为可编辑菜单，通过 RPC `update_settings` 原子写入 settings.json 并即时应用 |
| `/copy` | 无 | 返回最后一条 assistant 文本（`data.text`）；无内容报错 |
| `/logout <provider>` | provider ID | 从可写 `auth.json` 删除凭据；只读回退目录中的凭据会提示用 `--agent-dir`；返回 `provider`/`removed`/`message` |
| `/login` | 无 | RPC prompt 返回 CLI 登录指引；TUI 本地 `/login [provider] [--api-key] [--no-browser]` 直接执行完整交互登录（不发送到 RPC） |
| `/share [--gist] [--output <file>\|-o <file>]` | 可选 gist 上传与输出路径 | 与 RPC `share_session` 共用 `shareSessionStore`：导出当前活动会话为自包含 HTML（默认 cwd `pi-cpp-share-<id>.html`）；`--gist` 通过 `gh gist create --public=false` 上传；返回 `path`、可选 `url`、`sessionId`；无会话/运行中/参数错误返回错误 |
| `/bug [message] [--json] [--output <file>\|-o <file>]` | 可选提示文本与输出选项 | 与 `pi-cpp bug` 共用 `buildBugReport` 生成脱敏本地报告（不上传）；未给 `--output` 时写 cwd `pi-cpp-bug-report-<ms>.md\|.json`；返回 `path`、`format`、`bytes` |
| `/trust` | 无 | 只读返回 `get_trust_status` 同构数据：`cwd`、`projectTrusted`、`hasTrustRequiringProjectResources`、`savedDecision` 与 `options`（label/trusted/savedPath/updates）；参数非空报 Usage |
| `/scoped-models` | 无 | TUI 本地：`Enable Models for Cycling` 多选列表（`[x]`/`[ ]`，Enter 切换，Esc 保存到 settings `enabledModels`；全选等价于不限定，写空数组）。RPC 侧等价于 `update_settings {"enabledModels": [...]}` + `get_available_models` |
| `/import <session.jsonl>` | JSONL 路径（可带引号） | TUI 本地：确认后调用 RPC `import_session`（与 `pi-cpp import` 共用 `importSessionFile`，保留 id/cwd/timestamp/entries），再 `switch_session` 载入；重复 id / 文件缺失返回 RPC 错误 |
| `/changelog` | 无 | TUI 本地：读取构建时嵌入的内置 `CHANGELOG.md`，按 `## [x.y.z]` 解析并倒序显示；无版本条目显示 `No changelog entries found.`；版本变化后首次启动自动显示「What's New」并持久化 `lastChangelogVersion` |
| `/hotkeys` | 无 | TUI 本地：按 `keybindingDefinitions()` 展示生效键位（含用户覆盖）与扩展快捷键 |

分发顺序：
1. 内建斜杠命令
2. 扩展命令（manifest `commands[]`）
3. prompt templates / `/skill:<name>`
4. 其余文本正常发给模型

`/skill:<name> [args]` 会把 skill 正文展开为 `<skill name="..." location="...">…</skill>`
块（frontmatter 已剥离，`args` 追加在后面）。settings `enableSkillCommands`（默认 `true`）
只控制该命令是否出现在**命令发现面**（RPC `get_commands` → TUI `/help`、Tab 补全、命令列表）；
与上游 `docs/skills.md` 一致，关闭后手动输入 `/skill:<name>` 仍然展开。旧版
`skills: { enableSkillCommands }` 对象形式也会被读取（顶层键优先）。

示例：

```json
{"id":"1","type":"prompt","message":"/model mock/reason-model"}
{"id":"2","type":"prompt","message":"/thinking high"}
{"id":"3","type":"prompt","message":"/name Refactor auth"}
{"id":"4","type":"prompt","message":"/compact focus on tests"}
```

限制：
- 目前仅在 RPC `prompt` 分发；one-shot `--mode text/json` 不解析内建斜杠命令（模板/技能展开仍生效）。
- `/new` 在无 `--no-session` 时创建新会话并写 header；有活动扩展命令/UI 对话框或压缩进行中的
  行为未做额外等待（与现有 `new_session` 一致）。
- `/compact` 为同步执行，期间不能 abort（与 RPC `compact` 命令一致）。
- RPC prompt `/model` 未实现模糊匹配/交互选择器，只接受 `provider/model` 精确 ID；TUI 本地
  `/model` 提供 `get_available_models` 交互选择器。
- `/status` 的 cost 为当前内存 transcript 的 assistant usage 累计，不等同于完整 session stats。
- `/login` 在 RPC prompt 中仍仅返回 CLI 登录指引；TUI 本地 `/login` 已实现 OAuth/API key 完整交互流程。
- `/share`/`/bug`/`/trust` 现同时支持 RPC prompt 内建分发；TUI 本地 `/share` 仍经 RPC
  `share_session`、`/bug` 直接调用 `buildBugReport`、`/trust` 通过 `get_trust_status` 选择器 +
  `set_project_trust` 保存持久决定。RPC `/trust` 无交互选择器，仅返回状态与可选项，需要写入时调用
  RPC `set_project_trust`（或使用 TUI 选择器）。
- `/mcp` 只汇总当前已连接 server，不返回配置中连接失败/禁用的条目。
- `/export` 对含空格输出路径不做 shell 引号解析（可改用 TUI 先 cd 或使用简单路径）。
- `/logout` 只删除写路径 `auth.json`，不清理环境变量/`models.json`；当前活动 provider 凭据需 `/reload` 或重启生效（RPC 侧未自动刷新 agent 凭据）。

测试：历史 `tests/rpc_test.py::test_builtin_slash_commands` 覆盖 help/status/model/thinking/name/
compact/reload/new/export/mcp/settings/copy/logout/login/share/bug/trust 与错误参数；该用例依赖旧扩展
夹具，已于 2027-01-02 移除，斜杠命令的完整回归待按自有插件 API 重建（`rpc_conformance` 与其余 RPC
用例仍覆盖部分命令形状）。
