# pi-cpp TUI（Phase 5 + 完善批次）

## 当前实现（桥接 RPC 子进程）

- 入口：交互式 `pi-cpp`（tty + 无 prompt/print/json/rpc 参数）且编译启用 FTXUI 时，
  调用 `runTui`（`src/runtime/src/tui.cpp`）。
- **架构**：TUI 通过 `JsonlProcess` 启动自身子进程 `pi-cpp --mode rpc`，把常用 CLI 参数
  （`--agent-dir`/`--provider`/`--model`/`--thinking`/`--api-key`/`--system-prompt`/
  `--append-system-prompt`/`--skill`/`--prompt-template`/`--session*`/`--continue`/`--fork`/
  `--no-*`/工具与模型过滤/信任覆盖/run limits/output-schema）转发给 RPC 子进程；
  会话持久化、事件流、slash 命令、扩展命令/UI、MCP/packages、模型与压缩逻辑全部由 RPC 子进程复用。
- **stderr 捕获**：`JsonlProcess` 可选将子进程 stderr 重定向到管道（`captureStderr=true`）；
  TUI reader 线程非阻塞读取 stderr 行并显示为 `stderr: ...` 通知（含 error/failed 时标红），
  不再直接继承终端，避免破坏全屏画面。
- **初始同步**：发送 `get_state`、`get_messages`、`get_commands`、`get_ui_settings`、
  `get_trust_status`；加载 `prompt-history.jsonl` 用于输入历史导航。`--resume` 在 TUI 启动后
  直接打开会话选择器。
- **启动期 trust 自动询问**：若项目未受信任、存在 trust 敏感项目资源且 `trust.json` 无已保存决定，
  自动打开 `Project Trust` 选择器（保存后提示重启生效）；已有保存决定时只显示未信任提示。
- **渲染**：
  - 顶栏：`pi-cpp`、`provider/model`、thinking 级别、session 名/ID、运行状态
    （idle/streaming/compacting/rpc-exited）。
    - `quietStartup`（settings，`boolean | "header"`）控制启动输出：`false`（默认）显示
      徽标 + 模型/thinking/session + 欢迎提示；`"header"` 保留徽标与欢迎提示、隐藏
      模型/thinking/session 明细；`true` 只保留右侧运行状态。`--verbose` 覆盖该设置
      （始终显示全部），与上游 `shouldShowStartupHeader`/`shouldShowStartupDetails` 一致。
      非法值回退 `false` 并在 stderr 输出 `pi-cpp: settings: ...` 诊断（TUI 显示为通知）。
      首帧前会同步拉取 `get_ui_settings`，避免 `quietStartup: true` 闪烁一次顶栏。
  - 对话区：按时间顺序显示 user / assistant / tool / error 条目，自动滚动到底部
    （`vscroll_indicator | yframe | flex`）；assistant 文本流式更新、thinking 折叠提示
    （settings `hideThinkingBlock: true` 时完全隐藏，见 `get_ui_settings`／`/settings`）、
    tool call 摘要与工具结果。工具结果解析 `content` 文本/图片块（修复 tool_execution_end
    对结构化 result 的展示）。
  - **图片/分类器展示**：
    - 图片块（user/assistant 消息、`generate_images` 工具结果、`read` 图片等）解析 base64 并
      通过 `pi::ai::decodeImageRgba` / `resizeImageRgba` 生成 RGBA 缩略图；宽度由
      `terminal.imageWidthCells` 控制（默认 60，上限按内容宽度/80 限制），`terminal.showImages=false`
      时只显示文本占位 `[image: <mime> WxH]`；解码失败/非光栅图同样回退占位文本。
    - 默认自动探测终端原生图像协议：Kitty/WezTerm/Ghostty 走 Kitty graphics
      （`f=32` RGBA + `a=T` 分块传输，`C=1` 不移动光标，按行数占位），iTerm2 走
      `OSC 1337 File=inline=1`，其他终端回退 truecolor Unicode 半块字符 `▀`；可用环境变量
      `PI_TUI_IMAGE_PROTOCOL=auto|halfblock|kitty|iterm2` 强制选择。auto 探测依据
      `KITTY_WINDOW_ID`、`TERM=xterm-ghostty`、`WEZTERM_EXECUTABLE`（Kitty）以及
      `TERM_PROGRAM=iTerm.app|WezTerm`、`LC_TERMINAL=iTerm2`（iTerm2）。原生协议经 ftxui
      Screen raw escape slot 在光标位置输出原位图序列。
    - `classify` 工具结果显示格式化摘要（`Classification (provider/model):` + 每个问题的
      `choice=... [probabilities] confidence=...` / `score=...` / `probability=...`），不再直接
      展示原始 JSON；无 answers 时回退文本。
  - **Markdown 渲染**（assistant 文本，使用内嵌 md4c 0.5.3 解析）：ATX/Setext 标题
    （加粗青色）、段落与自动换行、无序/有序/嵌套/任务列表、`>` 引用、围栏/缩进代码块
    （隐藏围栏标记、逐行浅灰显示）、表格（单元格以 `│` 分隔）、行内粗体/斜体/删除线/
    行内代码/链接（链接显示蓝色下划线文本及 URL）、实体解码。
  - 底部：多行输入框、状态/通知、扩展 status/widget、slash 建议列表、帮助提示与累计 cost。
- **多行输入 / 键盘协议**：
  - Enter（`Ctrl+M`）发送；`Ctrl+J` 插入换行；`Shift+Enter`（Kitty CSI-u `CSI 13;2u`、
    xterm modifyOtherKeys `CSI 27;2;13~`、`ESC CR`）也插入换行。
  - 启动时按终端启用增强键盘协议：Kitty/WezTerm/Ghostty 发送 Kitty keyboard protocol
    `CSI >1u`（退出复位 `CSI <u`）；xterm 兼容终端发送 modifyOtherKeys level 1
    `CSI >4;1m`（退出 `CSI >4;0m`）。CSI-u 解析支持 `CSI codepoint[;modifier]u` 的通用
    修饰键组合（Ctrl+字母、Shift+Enter、Shift+Tab、大写字母、UTF-8 等）。
  - 多行内容存在时上/下方向键交给输入框移动光标/行；单行时仍用于 prompt history。
  - 说明：FetchContent 引入的 FTXUI 7.0.3 通过 `cmake/patches/ftxui` overlay 打了最小补丁
    （保留 `\r` 与 `\n` 区别以区分 Enter 与 Ctrl+J、通用 CSI-u 解码、终端增强键盘协议启用/复位、
    支持 bracketed paste 与 Kitty/iTerm2 行内图像 raw escape slots）。
- **交互**：
  - 本地 `/quit`、`/exit` 退出；本地 `/help` 显示内建/扩展命令；`/status`、`/compact`、
    `/new`、`/name`、`/reload` 以及扩展命令/模板/技能经 RPC 复用。
  - **本地选择器**（`Up/Down`/`PageUp/PageDown`/`Home/End` 选择，`Enter` 确认，`Esc` 取消）：
    - `/model`（无参数）：`get_available_models` 列表 → `set_model`；带参数
      `/model provider/model` 仍走 RPC slash。
    - `/thinking`（无参数）：`get_available_thinking_levels` 列表 → `set_thinking_level`；
      带参数 `/thinking <level>` 仍走 RPC slash。
    - `/resume`（别名 `/sessions`）：扫描当前项目会话（`--session-dir` / agent-dir 默认目录）
      显示最近会话列表，选中后调用 `switch_session` 并刷新 state/messages/commands。
    - `/session`：`get_session_stats` 只读信息面板（ID、名称、文件、消息数、工具调用、
      token 汇总、cost）；Enter/Esc 关闭。
    - `/tree`：`get_tree` 树形视图（缩进、叶子 `*` 标记、消息摘要、label）；默认选中当前 leaf，
      Enter 切换分支（RPC `switch_leaf`，重建上下文与 prompt history；用户/自定义消息会移到 parent
      并把文本填回输入框），Esc 关闭。切换前（除非 `branchSummary.skipPrompt`）弹出
      `Summarize branch?` 选择器：`No summary` / `Summarize` / `Summarize with custom prompt`
      （自定义输入通过本地模态提交）；摘要结果展示为 `Navigated with branch summary.`。
    - `/settings`：可编辑设置菜单（标题 `Effective Settings`）。可编辑项：Model（打开模型选择器）、
      Thinking level（打开思考级别选择器）、Auto-compact、Auto-retry、Steering mode、Follow-up mode、
      Transport、Show images、Hide thinking block、Skill commands（`enableSkillCommands`：控制
      `/skill:<name>` 是否出现在命令列表/帮助/补全）、Image width，以及 codemode、compaction、
      branchSummary、retry、images、httpIdleTimeoutMs、websocketConnectTimeoutMs 等运行项；
      其余为只读信息行。修改经 RPC `update_settings` 原子合并写入 `<agent-dir>/settings.json` 并即时
      应用到当前会话（切换 Skill commands 后自动重新拉取 `get_commands`），响应后菜单保持选中项并刷新值。
    - `/mcp`：通过 RPC `get_mcp_status` 展示已连接 MCP 服务器与工具。
    - `/copy`：调用 `get_last_assistant_text` 并通过 OSC 52 写入终端剪贴板。
    - `/fork`：列出用户消息，选择后调用 RPC `fork` 创建分支会话并刷新。
    - `/clone`：调用 RPC `clone` 复制当前分支并刷新。
    - `/export [html|md|jsonl] [path]`：经 RPC 内建命令导出并显示 `Exported <format>: <path>`。
    - `/import <session.jsonl>`：确认后经 RPC `import_session`（与 `pi-cpp import` 共用
      `importSessionFile`）导入，再 `switch_session` 载入并提示 `Session imported.`；
      重复 id / 文件缺失显示 RPC 错误。
    - `/scoped-models`：打开 `Enable Models for Cycling` 多选列表（`[x]`/`[ ]`，Enter 切换）；
      Esc 保存为 settings `enabledModels`（全选等价于不限定，写入空数组），Ctrl+P 循环随之收窄。
    - `/changelog`：读取构建时嵌入的内置 `CHANGELOG.md`，按 `## [x.y.z]` 解析并倒序显示
      （`What's New`）；无版本条目显示 `No changelog entries found.`。版本变化后首次启动按
      `lastChangelogVersion`/`collapseChangelog` 自动显示新版本摘要并更新设置。
    - `/hotkeys`：按 `keybindingDefinitions()` 展示生效键位（含用户覆盖）与扩展快捷键。
    - `/share [--gist] [--output <file>]`：经 RPC `share_session` 导出当前活动会话为自包含 HTML
      （默认 cwd `pi-cpp-share-<id>.html`，显示 `Session HTML exported: <path>`）；`--gist` 调
      `gh gist create --public=false` 上传私有 gist 并显示 `Share URL: <url>`，失败返回错误通知。
    - `/bug [message] [--json] [--output <file>]`：本地生成脱敏诊断报告（不上传）；未给 `--output`
      时默认写入 cwd `pi-cpp-bug-report-<ms>.md|.json`，显示 `Bug report written to: <path>`。
    - `/trust`：经 RPC `get_trust_status` 显示 `Project Trust` 选择器（`Trust`、`Trust parent folder
      (<parent>)`、`Do not trust`，已保存项标注 `saved`，显示当前 cwd / 当前会话 trust / 已保存
      decision）；选择后经 RPC `set_project_trust` 原子写入 `<agent-dir>/trust.json`，提示
      `Saved trust decision: trusted|untrusted. Restart pi-cpp for this to take effect.`（与上游一致，
      不自动重启/重载当前会话）。
    - `/logout <provider>`：经 RPC 删除可写 `auth.json` 中凭据。
    - `/login [provider] [--api-key] [--no-browser]`：TUI 本地交互登录（不占用 RPC 请求）。
      无 provider 时打开 provider 选择器（配置的 models.json provider + 内置 OAuth/特殊 provider）；
      登录流程在后台线程执行，使用 `AuthLoginUi` 回调把 OAuth method select、text/secret/manual-code
      prompt、AuthUrl/DeviceCode/Progress/Info 通知接入本地模态与日志面板；Esc/Ctrl-C 取消。
      成功写入 `auth.json` 后自动向 RPC 子进程发送 `reload` 并刷新状态；测试环境可用
      `PI_CPP_OAUTH_NO_BROWSER=1` 禁止自动打开浏览器。
  - 输入以 `/` 开头时显示匹配的内建与扩展命令建议，Tab 补全首个匹配。
  - **Ctrl+R**：打开 prompt history 选择器（倒序列表，Enter 填回输入框，Esc 取消）；输入框非空时按
    当前内容作前缀过滤，标题显示 `Prompt History [<prefix>]`，无匹配时提示
    `No prompt history matches prefix.`。
  - **Ctrl+G**（`app.editor.external`）：把当前输入写入临时文件并打开外部编辑器
    （settings `externalEditor` > `$VISUAL` > `$EDITOR` > `nano`/`notepad`），退出后去 BOM/
    单个尾换行写回输入框。启动失败、非零退出、内容未变更分别提示且不修改输入；
    编辑器期间通过 `WithRestoredIO` 交还终端，返回后自动重绘。
  - **Ctrl+T**（`app.thinking.toggle`）：切换 thinking 块显示并持久化 settings
    `hideThinkingBlock`（上游 `toggleThinkingBlockVisibility` 语义），状态栏提示
    `Thinking blocks: hidden|visible`；与 `/settings` 的 `Hide thinking block` 行一致。
  - Up/Down 导航 prompt history；Esc/Ctrl-C 在流式/压缩中发送 `abort`，空闲时清空输入或退出。
  - 图片内容在 `terminal.showImages`（默认 true）且可解码时显示半块字符缩略图，并在文本中保留
    `[image: <mime> WxH]` 占位；`terminal.imageWidthCells` 控制缩略图宽度。
- **扩展 UI**：
  - `notify`、`setStatus`、`setWidget`、`setTitle`、`setEditorText` 在 TUI 显示/应用。
  - `confirm`（y/n/Esc）、`select`（上下+Enter/Esc，长列表按 8 行分页显示 `↑/↓ N more`
    并随选中项滚动）、`input`/`editor`（多行输入+Enter/Esc）模态处理并回发
    `extension_ui_response`。
- **事件处理**：`message_start/update/end`、`tool_execution_start/end`、`agent_start/end/settled`、
  `compaction_start/end`、`auto_retry_start/end`、`session_info_changed`、
  `thinking_level_changed`、`session_start`（非 startup 触发 state/messages/commands 刷新）、
  `extension_ui_request`、`extension_error`；`agent_end` 错误显示为错误条目，response 错误显示通知。
- **CMake**：`PI_CPP_ENABLE_TUI=ON` 时由 `cmake/ftxui.cmake` 通过 FetchContent 拉取
  FTXUI 7.0.3、应用 `cmake/patches/ftxui` overlay 并构建，把 `src/runtime/src/tui.cpp` 链接进
  `pi-cpp-runtime`（`PI_CPP_HAVE_FTXUI`）；关闭时回退为提示。

## 测试

> 注（2027-01-02）：原 `tests/rpc_test.py::test_tui_bridge`（pty + mock HTTP/RPC/扩展夹具驱动 TUI）
> 依赖旧扩展 API，已随 pi 兼容层移除；以下清单保留为 TUI 人工验收项与后续按自有插件 API 重建自动化的依据。

TUI 验收清单（原 `test_tui_bridge` 覆盖范围）：
- 启动横幅、普通 prompt 流式回复 `pong`、`/help`；
- `/model` 选择器切换模型（`mock-model-2`）；
- `/thinking` 选择器设置 `low`；
- `/session` 信息面板与 `/tree` 树视图（含不摘要切换与自定义 prompt 分支摘要切换）；
- `TUI_MEDIA` 工具链：`generate_images` 生成图缩略图（`▀`）与 caption、`classify` 格式化答案
  （choice/score/bool）展示；
- 终端图片协议矩阵：强制 Kitty/iTerm2/半块与 auto 环境探测（`KITTY_WINDOW_ID`、
  `TERM=xterm-ghostty`、`WEZTERM_EXECUTABLE`、`TERM_PROGRAM=iTerm.app|WezTerm`、`LC_TERMINAL=iTerm2`）
  的转义序列断言（见 `docs/terminal-acceptance.md`）；
- `/share --output ...` 导出当前会话 HTML 并校验内容；`/bug ... --json --output ...` 生成脱敏报告；
- `/trust` 选择器保存 trusted/untrusted 并校验 `trust.json`/继承与 `saved` 状态；
- `/resume` 选择预置会话并加载历史消息；
- `Ctrl+J`（CSI-u）与 `Shift+Enter`（CSI-u）多行输入；启动后断言 xterm modifyOtherKeys
  `CSI >4;1m` 启用序列；
- Markdown 标题/列表/代码块渲染（断言围栏标记不显示）；
- 扩展 `confirm` 模态、`select` 模态 10 项滚动与选择值回传（`Option 10`）；
- `/login` provider 选择器、OpenAI Codex OAuth 选择 `device_code` 完成登录并写入凭据、
  `/login mock --api-key` 秘密输入登录；
- Ctrl-C 退出码 0；
- 第二个 untrusted TUI 进程验证子进程 stderr（trust 诊断）被捕获为 `stderr:` 通知；
- `/settings` 出现 `Collapse changelog` 等行；`Ctrl+T` 提示
  `Thinking blocks: hidden|visible` 并写入 `settings.json`；
- `tests/rpc_test.py::test_quiet_startup` 校验 `quietStartup` 三态（`get_ui_settings` 返回
  `false` / `"header"` / `true`）、非法值回退与诊断、`--verbose` 覆盖优先级；
- `tests/rpc_test.py::test_hide_thinking_and_skill_commands` 校验默认值、`get_ui_settings`/
  `get_commands` 联动、`update_settings` 即时生效、非法 patch 拒绝、settings.json 直接配置、
  废弃 `skills.enableSkillCommands` 回退与非法值诊断；
- `tests/rpc_test.py::test_tui_external_editor_and_commands` 校验 `Ctrl+G`（settings /
  `$VISUAL` 优先级、写回输入框、非零退出、内容未变）与 `/changelog`、`/hotkeys`、`/import`
  usage、`/scoped-models` 选择器；
- `tests/rpc_test.py::test_import_session_rpc_and_scoped_models` 校验 `import_session`
  （成功/重复/缺失/空路径）、`enabledModels` 过滤与 `externalEditor` 读写。

## 已知限制 / 后续

- `/resume` 使用 RPC `get_ui_settings` 解析后的有效 `sessionDir`（读取 settings.json 自定义值，
  缺省回退 agent-dir 会话目录）；扩展 `select` 支持输入搜索过滤、backspace/Esc 清空；
  `/settings` 与 `/tree` 支持 `/` 搜索过滤。
- `/tree` 支持选择条目并调用 RPC `switch_leaf` 切换分支及 branch summary 选择/自定义指令 UI；
  支持搜索时显示父级匹配路径、`←`/`→` 折叠/展开节点（折叠状态仅本次 TUI 会话保持）；摘要 LLM
  调用期间 RPC 同步处理（与手动 `/compact` 一样不能即时 abort）。
- Markdown 由 md4c 解析并渲染为 FTXUI 元素：支持标题、段落换行、嵌套/任务列表、引用、
  代码块、表格（基础列分隔，无对齐/跨列）、粗体/斜体/删除线/行内代码/链接（文本+URL）。
  未启用原始 HTML（按纯文本处理）；不支持 LaTeX 公式、图片内嵌 Markdown 渲染与复杂表格样式。
  链接仅展示文本和 URL，不处理 OSC 8 超链接点击。
- 输入框支持 bracketed paste（CSI 200~ / 201~，粘贴内容含换行不触发提交）与鼠标滚轮滚动/
  PageUp/PageDown（`Ctrl+R` 历史与 selector 仍为键盘优先）；粘贴图片仍依赖终端原生粘贴，
  扩展 UI `select` 仅键盘操作。
- 图片渲染默认按终端选择 Kitty/iTerm2/Unicode 半块；不读取像素尺寸元数据之外的 EXIF/动画帧；
  缩略图缓存上限 32 项。
- `/share` 仅导出当前活动会话；`--gist` 依赖外部 `gh` 且不上传 Radius；`/bug` 本地脱敏不上传，
  不支持选择是否附带 transcript（与 CLI `bug` 一致）。`/share`/`/bug` 参数使用 shell-like
  分词，支持引号与反斜杠转义带空格路径。
- `/trust` 只保存持久决定并提示重启生效；不提供 session-only 选项。启动期仅在未信任、存在 trust
  敏感资源且没有已保存决定时自动弹选择器；已有决定时只显示提示。
- `/settings` 编辑覆盖当前支持的主要运行时项（含 codemode、compaction、branchSummary、retry、http/images）
  并持久化到 `settings.json`；支持 `/` 增量搜索过滤；仍为平铺行（不做上游完整分类子菜单、warnings/notices 等全部 TUI 设置）；
  `/scoped-models` 已本地实现（写 `enabledModels`），`/export` 仍经 RPC；
  `/login` 的 provider 选择器为普通本地列表，不含搜索过滤。
- Linux 真实 Kitty 0.26.5 与 xterm 379 已按 `docs/terminal-acceptance.md` 清单完成 31/31 实机验收
  （含键盘协议、Shift+Enter/Ctrl+J、图片协议/半块回退、OSC 52、流式取消）；macOS 与 Windows Terminal
  按用户要求暂缓实机验收。Kitty 0.26.5 的 OSC 52 退出 SIGSEGV 为外部终端缺陷，不影响 pi-cpp 退出码。


## 扩展渲染与自定义 UI（M2-C / M5）

- 自定义消息/条目渲染：RPC 输出 `role:"custom"` 的 `custom_message` 条目或客户端调用
  `render_message`/`render_entry` 命令；TUI 对 custom 消息按 `customType` 应用
  `pi.registerMessageRenderer` 的行式组件，并按 `registerMarkdownTransformer` 变换
  user/assistant Markdown（缓存结果）。
- 工具渲染：TUI 通过 RPC `render_tool` 调用扩展工具定义 `renderCall`/`renderResult` 与
  `pi.registerToolRenderer` resolver 链；无渲染器时退回默认文本展示。
- 自定义面板：`ctx.ui.custom(factory, { overlay })` 以模态面板展示行式组件（显示 `render(80)`
  结果），按键通过 `custom_ui_input` 转发给组件 `handleInput`，Esc 发送 `custom_ui_cancel`；
  `done(result)` 或取消后发送 `customClose` 并关闭面板。当前为行式面板，不支持真悬浮/鼠标。
- 明确不做（2026-12-25 用户确认）：真悬浮 overlay/坐标焦点/鼠标、完整 pi-tui 主题与组件库、
  富自定义编辑器完整交互。旧 pi 扩展的自定义渲染协议随 pi 兼容层移除而不再提供：
  `pi-cpp` 自有插件 API 提供 `ctx.ui.notify/confirm/select/input/editor/setStatus/setWidget/...`，
  自定义消息/条目渲染与组件协议待真实需求后再以自有方式设计。
- 自动补全/终端输入/工作指示/页眉页脚/自定义编辑器：RPC 命令
  `autocomplete_get`/`autocomplete_apply`、`terminal_input`、`render_editor`/`editor_input`
  与 `extension_ui_request` 事件（`setWorkingMessage`、`setWorkingVisible`、
  `setWorkingIndicator`、`setHiddenThinkingLabel`、`setFooter`、`setHeader`、
  `setEditorComponent`、`terminalInput` 等）已接入；TUI 在启用自定义编辑器时接管按键并显示
  组件行。
