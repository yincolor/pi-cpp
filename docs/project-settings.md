# 项目级配置、信任与 Worktree 上下文回退

对应上游 `docs/configuration.md` / `docs/settings.md` 与 `core/resource-loader.ts`。

## 项目配置位置与信任

- 用户级配置（只读回退/共享由 `--agent-dir`、`PI_CODING_AGENT_DIR` 控制）：
  - `settings.json`
- 项目级配置目录：`<cwd>/.pi/settings.json`，并兼容 pi-cpp 自己的 `<cwd>/.pi-cpp/settings.json`
  （两者都存在时 `.pi` 先加载、`.pi-cpp` 覆盖其标量/对象键）。
- 项目配置与资源（`settings.json`、项目 `SYSTEM.md` / `APPEND_SYSTEM.md`、项目 `mcp.json`、
  `.pi/extensions`、`.pi`/`.pi-cpp` `skills`/`prompts`、cwd 及祖先 `.agents/skills`、项目
  `packages` 配置与项目包存储 `.pi/npm`/`.pi/git`、项目 native packages）属于 trust 敏感资源：
  只有 `projectTrusted == true` 时加载；未信任时跳过并在 stderr 输出
  `pi-cpp: trust: <资源> ignored because project is not trusted` 诊断。`pi-cpp packages install/remove -l`
  要求 `--approve` 或 trust store 中已有明确 trust 决策。
- 上下文文件（`AGENTS.md` / `AGENTS.override.md` / `CLAUDE.md`）按上游 pi 1.11 行为**不**受项目
  trust 门控，始终按全局/祖先链/worktree shadow 规则加载。
- 信任决策顺序：
  1. CLI `--approve/-a`（true）或 `--no-approve/-na`（false）覆盖；
  2. 若 cwd 无任何 trust 需要资源（`.pi`/`.pi-cpp` 下的 settings/mcp/extensions/skills/prompts/
     SYSTEM.md/APPEND_SYSTEM.md、祖先 `.agents/skills`）则默认受信任（可被 trust 缓存覆盖）；
  3. `trust.json` 中最近祖先目录已有明确 allow/deny 时使用该决定；
  4. 否则使用用户级 settings 的 `defaultProjectTrust`（`ask` 在非交互模式下视为 false）。
- 项目级 settings 中的 `defaultProjectTrust` 被忽略（只允许用户级设置）。
- 例外：项目 `.pi/settings.json` 的 `sessionDir` 在信任判定之前读取（`--session-dir` >
  `PI_CODING_AGENT_SESSION_DIR` > 项目 settings > 用户 settings）；相对路径相对 cwd，
  支持 `~`。

## 设置合并语义

- 用户 settings 先加载；项目 settings 在受信任时叠加：
  - 标量：项目覆盖用户（`defaultProvider`、`defaultModel`、`defaultThinkingLevel`、
    `steeringMode`、`followUpMode` 等）。
  - `defaultTools`：若项目数组包含普通名称（非 `+/-`）则替换用户选择；若只包含 `+name`/`-name`
    则追加到用户选择之后（上游语义：project list 仅 modifier 时在 user 选择上增删）。
  - `thinkingBudgets`、`modelThinkingLevels`：按 key 合并，项目覆盖同名键。
  - `compaction`、`retry`、`retry.provider`：递归对象合并，项目覆盖出现的字段。
  - `enabledModels`、`disabledProviders`：项目出现时替换用户数组。
  - `packages`：user 与 project 的数组分别保留作用域（项目项仅在受信任时加载）；由包管理器
    以 project 优先按 source 身份去重，项目对象 `autoload:false` 作为对 user 包的 delta 保留。
- 已支持的主要 settings 键（当前）：`defaultProvider`、`defaultModel`、
  `defaultThinkingLevel`（兼容旧 `thinkingLevel`）、`modelThinkingLevels`、`thinkingBudgets`、
  `enabledModels`、`disabledProviders`、`defaultTools`、`defaultProjectTrust`（仅用户级）、
  `sessionDir`（信任判定前读取）、`compaction.{enabled,reserveTokens,keepRecentTokens,modelOverrides}`、
  `branchSummary.{reserveTokens,skipPrompt}`（上游无 branchSummary 模型覆盖设置；branch summary
  使用当前 active model）、`retry.*` 与嵌套 `retry.provider.*`、`packages`（string 或对象
  `{source, autoload?, extensions?, skills?, prompts?, themes?}`）、
  `steeringMode`、`followUpMode`、`shellPath`（兼容旧键 `bash.path`）、`shellCommandPrefix`、
  `codemode.{mode,inlineBudget,timeoutMs,memoryLimitMb}`、
  `images.{autoResize,blockImages}`、`terminal.{showImages,imageWidthCells}`、
  `hideThinkingBlock`（thinking 块渲染，默认 false）、`enableSkillCommands`
  （`/skill:<name>` 命令发现，默认 true，兼容旧 `skills.enableSkillCommands`）、
  `quietStartup`（`true`/`false`/`"header"` 启动输出）、`externalEditor`（Ctrl+G 编辑器命令，
  空则按 `$VISUAL` → `$EDITOR` → `nano`/`notepad`）、`enabledModels`（模型作用域，`/scoped-models`
  写入）、`httpProxy`（仅用户级）、
  `httpIdleTimeoutMs`（数字或 `"disabled"`，`0` 表示禁用）、
  `transport`（`auto`/`sse`/`websocket`/`websocket-cached`，兼容旧 `websockets` 布尔）、
  `websocketConnectTimeoutMs`（默认 15000）、`extensionRuntime`、资源数组
  `extensions` / `skills` / `prompts`（支持 `+path` 精确包含、`-path` 精确排除、`!pattern` glob 排除；
  相对路径用户级相对配置目录、项目级相对 `<cwd>/.pi`）。
- `SYSTEM.md` / `APPEND_SYSTEM.md` 发现顺序：显式 CLI >（受信任时）`.pi-cpp` > `.pi` >
  配置目录 > agent 目录；项目文件不加载时回退到用户级文件。

## Git worktree 上下文文件回退

对应上游 `findShadowedContextFile`：

- 从 cwd 向上查找 `.git`：
  - 目录且含 `HEAD`：普通仓库，`commonGitDir = .git`；
  - 文件含 `gitdir: <path>` 且目标目录含 `HEAD`：worktree；若目标目录有 `commondir`，
    `commonGitDir` 解析其相对路径，否则等于 `gitdir`。
- 当 `worktreeRoot` 位于 `mainRepoRoot = dirname(commonGitDir)` 之下且不是主仓库本身，并且
  `mainRepoRoot/.git` 规范化后等于 `commonGitDir`（即嵌套 linked worktree，而非 sibling worktree
  或裸仓库布局）时：
  - 若 worktree 根目录存在 context 文件（`AGENTS.override.md` / `AGENTS.md` / `CLAUDE.md` 等），
    主仓库根目录下同名文件被视为被该 worktree 文件“遮蔽”，祖先扫描时跳过，避免同一逻辑仓库范围的
    上下文重复注入。
- 比较基于规范化（canonical）路径，处理 worktree `.git` 中 realpath 与符号链接 cwd 不一致。
- 普通仓库、sibling worktree、普通 submodule、bare 布局保持原有祖先继承行为。
- 上下文文件加载不要求项目 trust（与上游 pi 1.11 `loadProjectContextFiles` 一致）。
- 项目 `.pi/extensions`（如存在）在未信任时不进入运行时或 `extensions` CLI；旧 `.pi-cpp/extensions` 不再扫描（仅输出移除提示）；
  未信任时 `extensions list` 会给出忽略诊断。
- `.agents/skills` 发现：受信任时从 cwd 向上扫描到 git 仓库根（无 git 时到文件系统根），排除用户
  `~/.agents/skills`（按规范化路径比较）；未信任时全部跳过。

## 测试

- `tests/rpc_test.py::test_context_and_system_prompt`：项目 `SYSTEM.md` / `APPEND_SYSTEM.md`
  在 `--approve` 下生效；`--system-prompt` / `--append-system-prompt` / `--no-context-files` 覆盖。
- `tests/rpc_test.py::test_project_trust_gating`：未受信任时项目 `.pi`/`.pi-cpp` skills、prompts、
  `.pi/extensions` 和祖先 `.agents/skills` 全部被跳过并产生 stderr 诊断，但 `AGENTS.md` 上下文
  仍加载；`--approve` 后 skills/prompts/extension 全部可见。
- `tests/rpc_test.py::test_project_settings_and_worktree`：
  - 未受信任：项目 settings/SYSTEM.md 被忽略（即使项目里写了 `defaultProjectTrust: always`），
    但项目 `sessionDir` 已用于会话文件位置；
  - `--approve` 后：项目 `SYSTEM.md` 生效，`defaultTools: ["+edit"]` 在用户 `["read","bash"]`
    基础上添加 `edit`，项目 `steeringMode` 覆盖用户值；
  - 嵌套 linked worktree：加载 worktree 自己的 `AGENTS.md`，跳过主仓库同名 `AGENTS.md`。
- 全套：`ctest --test-dir build --output-on-failure` 14/14 通过；
  `scripts/compare_rpc.py` 6 records 0 diff。

### settings 键行为细节

- `shellPath`：支持 `~` 展开，覆盖 bash 解析优先级 1（优先于 `PI_CPP_BASH`/PATH）；不存在/不可执行时报错。
- `shellCommandPrefix`：以 `prefix + "\n" + command` 前置到所有 bash 工具与 RPC `bash` 命令。
- `images.autoResize`：关闭时跳过 2000x2000/4.5MB 缩放与转换（支持格式仍会做必要转换），透传原图。
- `terminal.showImages`（默认 true）与 `terminal.imageWidthCells`（默认 60，>=1）：TUI 图片半块
  字符缩略图开关与宽度；经 RPC `get_ui_settings` 传给 TUI。
- `images.blockImages`：在发送给模型前把 user/toolResult 中图片替换为文本
  `Image reading is disabled.`（session 中保留原图，供 get_messages/导出使用）。
- `compaction.modelOverrides`：按 `provider/modelId` 精确覆盖 `reserveTokens`/`keepRecentTokens`，
  用于手动/自动/overflow 压缩；项目与用户对象按字段合并。
- `branchSummary.*`：解析并校验（非负整数/布尔）；`reserveTokens` 用于 RPC/TUI branch summary 的 token budget，`skipPrompt` 控制 TUI `/tree` 是否跳过摘要询问；上游没有 branchSummary 模型覆盖设置，摘要固定使用当前 active model（不使用 `compaction.modelOverrides`）。
- `httpProxy`：仅用户级生效，注入 libcurl `CURLOPT_PROXY`（同时也受环境变量代理影响）。
- `httpIdleTimeoutMs`：设置 libcurl 低速阈值（1 字节/秒）；`0` 或 `"disabled"` 禁用空闲超时并移除总传输超时。
- `transport`：解析并保存有效值（`auto`/`sse`/`websocket`/`websocket-cached`）。`openai-codex-responses`
  适配器按该值选择 SSE 或 WebSocket（`auto` 优先 WS，流开始前失败回退 SSE 并缓存 session 回退；
  `websocket-cached`/`auto` 复用连接并增量续写）；其他适配器目前仍使用 SSE。
- `websocketConnectTimeoutMs`：WebSocket 连接超时毫秒数（默认 15000）。
- 扩展运行时：`extensionRuntime: "quickjs"|"node"|"auto"`（默认 auto：QuickJS 优先、加载失败回退系统 Node；`quickjs`/`node` 为严格模式；`--extension-runtime` > `PI_EXTENSION_RUNTIME` > settings；CLI 无效值报错，env 无效值警告并忽略）。
- 资源数组：`extensions` 额外扩展入口路径或目录（`.ts`/`.js` 文件、含 index 的目录或容器目录），`skills`/`prompts`
  额外路径；排除项同时作用于默认发现与显式路径。`builtin:` 扩展名尚未处理。`packages` 数组已由
  `packages_manager` 解析并注入 extensions/skills/prompts 资源（见 `docs/packages.md`）。

## 测试

- `tests/test_core.cpp::testSettingsKeysParsing`：settings 解析字段、默认值、资源排除数组、
  `terminal.{showImages,imageWidthCells}`。
- `tests/rpc_test.py::test_settings_extended_update_and_bash_path`：`bash.path` 旧键映射、
  codemode/compaction/branchSummary/retry/images/http/themes 摘要与 `update_settings` 持久化/非法 patch 拒绝。
- `tests/rpc_test.py::test_remaining_settings_keys`：`shellPath` 包装脚本 + `shellCommandPrefix` 经
  RPC bash 生效；资源数组 include/exclude（skills、prompts glob、extensions extra path + 排除）；
  `images.blockImages` 请求体无图片且带占位文本；`compaction.modelOverrides` 抑制自动压缩；
  `tests/test_core.cpp::testSettingsKeysParsing` 覆盖 `terminal.{showImages,imageWidthCells}`。

## 已知限制

- `/reload`/RPC `reload` 热重载已实现，见 `docs/reload.md`。
- `compaction.modelOverrides` 仅作用于压缩 token 阈值；branchSummary 按上游无模型覆盖设置，使用当前 active model。
- `transport` 的 WebSocket 仅 `openai-codex-responses` 实际使用；其他 provider 忽略该值并走 SSE。
- `builtin:` 扩展名与 `bash.path` 旧键已支持；`/settings` 已扩展编辑 codemode、compaction、
  branchSummary、retry、http/images/transport 等运行时项，完整 TUI settings 分类、主题/键位运行时仍缺；
  `packages` 已实现（本地源与配置加载有自动化测试，npm/git 真实远端尚无网络验收）。
- 项目 settings 解析错误仅打印 stderr 诊断，不阻止启动；无诊断汇总列表。

- 项目信任要求包含 `.pi-cpp/packages.json` 与 `.pi-cpp/packages/`（旧 native packages，保留兼容）；
  未信任项目中的 native packages 会被忽略并诊断。新版 settings `packages` 的项目配置与
  `.pi/npm`/`.pi/git` 同样受项目信任门控。

## TUI `/trust` 与 trust 元数据

- `ProjectTrustStore::getEntry(cwd)` 返回最近决策及来源路径；`setMany(updates)` 在一次锁内应用
  多路径更新（`decision:null` 删除条目），用于「Trust parent folder」同时信任父目录并清除当前目录条目。
- `projectTrustOptions(cwd, includeSessionOnly)` 生成与上游一致的选项：`Trust`、
  `Trust parent folder (<parent>)`、`Do not trust`（可选 session-only 选项）。
- RPC `get_trust_status` 返回 `{cwd, projectTrusted, hasTrustRequiringProjectResources,
  savedDecision, options}`；RPC `set_project_trust` 接收 `{trusted, updates}` 写入 `trust.json`。
  TUI 本地 `/trust` 通过这两条 RPC 展示选择器并保存；保存后按上游提示重启生效。
- 启动期自动询问：TUI 启动时请求 `get_trust_status`；未受信任、存在 trust 敏感资源且无已保存决定时
  自动展示 `Project Trust` 选择器；已有保存决定时只显示未信任提示（保留 child stderr 通知）。
- 设置编辑：`/settings` 菜单通过 RPC `update_settings` 合并 patch 到 `<agent-dir>/settings.json`
  （`compaction.enabled`、`steeringMode`、`followUpMode`、`transport`、`retry.enabled`、
  `terminal.showImages`、`terminal.imageWidthCells`），并即时更新当前 RPC 会话状态。
- 测试：`tests/rpc_test.py::test_tui_bridge` 覆盖 `/trust` 保存 trusted/untrusted 并校验
  `trust.json` 值与 selector 的 `saved` 状态、启动期自动 trust 选择器、`/settings` 编辑持久化与
  Ctrl+R 前缀过滤。
