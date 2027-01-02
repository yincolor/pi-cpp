# 终端交互验收清单

本文档记录 pi-cpp TUI 终端协议与交互的自动化覆盖范围，以及真实终端/操作系统上的验收结果。
Linux CI 验证 PTY 下的输出序列；本轮另外在 Linux 真实 Kitty 与 xterm 中完成交互验收（见下文）。
macOS 与 Windows Terminal 按用户要求明确暂缓验收。

## 自动化覆盖（清单）

> 注（2027-01-02）：原 pty 驱动用例 `tests/rpc_test.py::test_tui_bridge` 依赖旧扩展 API，已随
> pi 兼容层移除；以下清单保留为人工验收项与后续按自有插件 API 重建自动化的依据。

原 `test_tui_bridge` 使用 pty + mock HTTP/RPC/扩展驱动 TUI，覆盖：

- 默认 auto 回退到 truecolor Unicode 半块字符 `▀`；
- 强制 `PI_TUI_IMAGE_PROTOCOL=kitty` 输出 Kitty graphics `\x1b_G`；
- 强制 `PI_TUI_IMAGE_PROTOCOL=iterm2` 输出 iTerm2 inline image `OSC 1337 File=inline=1`；
- 强制 `PI_TUI_IMAGE_PROTOCOL=halfblock` 输出 `▀` 且不出现原生图片转义序列；
- auto 探测：
  - `KITTY_WINDOW_ID`、`TERM=xterm-ghostty`、`WEZTERM_EXECUTABLE` → Kitty graphics；
  - `TERM_PROGRAM=iTerm.app`、`TERM_PROGRAM=WezTerm`、`LC_TERMINAL=iTerm2` → iTerm2 inline image；
- 多行输入 `Ctrl+J`/`Shift+Enter`（PTY 回归中使用 CSI-u `Ctrl+J` 与 `Shift+Enter`）、Markdown 渲染、
  `/help`、模型/thinking/会话选择器、扩展模态、`/settings`（含 `Collapse changelog`）/`Ctrl+T`、
  `/changelog`、`/login`、`/share`/`/bug`/`/trust`/`/resume` 等 TUI 主路径；
- 启动/退出时 xterm modifyOtherKeys level 1（`CSI >4;1m` / `CSI >4;0m`）序列断言。

这些断言验证的是发送给终端的字节序列和控制流程，不验证具体终端模拟器的字体、像素渲染、窗口缩放、
焦点/鼠标行为或 Windows/macOS 控制台差异。

## 执行与记录

- 自动化回归：`ctest --test-dir build --output-on-failure -R '^rpc$'`（或全量 `ctest`）；本轮 Linux PTY
  自动化矩阵在 2026-12-31 通过（`rpc` ctest 全绿，新增键盘协议与 CSI-u Ctrl+J 回归）。
- 完整验收步骤、平台记录模板与 E2/E3/E4/E6 总表见 [acceptance-runbook.md](acceptance-runbook.md)。

## Linux 真实终端验收结果（2026-12-31）

- 环境：Debian GNU/Linux 12 (bookworm)，Linux 6.1.0-59-amd64 x86_64，X11 `DISPLAY=:0.0`；
  `pi-cpp --version` = `pi-cpp-runtime/phase-3`。
- 终端：
  - Kitty 0.26.5（`kitty @` 控制真实窗口，XTest 注入键盘/剪贴板）；
  - XTerm 379（`script` PTY 日志 + XTest 注入键盘 + XResizeWindow 缩放）。
- 方法：真实窗口启动 `pi-cpp --agent-dir ... --session-dir ... --approve`，连接本地 mock provider/MCP/扩展，
  按下方清单逐项交互并读取终端屏幕/原始字节；结果文件为 `/tmp/pi-term-accept-2htx76lx/results.json` 与
  `/tmp/pi-term-accept-7rroervx/results.json`（本轮临时文件，不随仓库提交）。
- 结果：Kitty **31/31**、xterm **31/31** 全部通过；覆盖启动布局、缩放重绘、流式应答、Esc 取消、
  `/help`/`/settings`/`/model`/`/resume`/`/trust`/`/changelog`、扩展 confirm/select/input/editor 模态、
  Ctrl+J 与 Shift+Enter 多行、Ctrl+T/Ctrl+G/Ctrl+V、媒体图片协议与分类器、`/copy` OSC 52、
  `/share --output`、Ctrl+C 退出及键盘协议启用/复位序列。
- 图片协议：Kitty `auto` 自动选择 Kitty graphics（检测到 `\x1b_G`）；xterm `auto` 自动回退 truecolor
  Unicode 半块（无原生图片转义）。iTerm2 `OSC 1337` 强制协议由 PTY 自动矩阵验证，真实 iTerm2 随 macOS 暂缓。
- 发现并修复：原 FTXUI 未启用终端键盘协议，真实 Kitty/xterm 的 Shift+Enter 无法插入换行。已在
  `cmake/patches/ftxui/src/ftxui/component/app.cpp` 启用 Kitty keyboard protocol（`CSI >1u`/`CSI <u`）与
  xterm modifyOtherKeys level 1（`CSI >4;1m`/`CSI >4;0m`），并在
  `terminal_input_parser.cpp` 通用解析 CSI-u 码点/修饰键（含 Ctrl+字母、Shift+Enter、UTF-8）。
- 已知外部问题：Kitty 0.26.5 在打印 OSC 52 序列（`/copy` 触发）后退出时自身 SIGSEGV。已用最小复现
  （仅向 Kitty stdout 写 `\x1b]52;c;aGVsbG8=\x07` 后正常退出）确认是 Kitty 进程缺陷；pi-cpp 脚本日志
  `COMMAND_EXIT_CODE="0"`，xterm 退出 rc=0。验收记录中 `exit_ctrl_c` 以 pi-cpp 退出码为准并标注该现象。
- macOS（Terminal.app/iTerm2）与 Windows Terminal：按用户要求**明确暂缓验收**，不计入本轮失败/阻断。

## 人工验收清单

每个目标平台至少使用下列终端之一记录一次验收结果（终端名称/版本、操作系统、日期、结论、问题链接）：

- [x] Linux：Kitty 0.26.5（2026-12-31，31/31 通过）；
- [x] Linux：xterm 379（2026-12-31，31/31 通过，验证半块回退）；
- [ ] macOS：Terminal.app 或 iTerm2（按用户要求暂缓验收）；
- [ ] Windows：Windows Terminal（按用户要求暂缓验收）。

检查项（Kitty/xterm 实机逐项通过）：

- [x] `pi-cpp` 在真实 TTY 启动无乱码，顶栏/对话区/输入框布局正常，窗口缩放后重绘正常；
- [x] 图片渲染：自动协议显示缩略图（Kitty graphics / xterm Unicode 半块）；强制 Kitty/iTerm2/半块由 PTY
  自动矩阵交叉验证；退出/重绘未残留原生图像序列（xterm 无原生转义）；
- [x] Enter 发送、`Ctrl+J` 与 `Shift+Enter` 插入换行，与终端自身的 Shift+Enter 行为不冲突；
- [x] `Ctrl+T` thinking 显隐、`Ctrl+G` 外部编辑器恢复终端并写回内容、`Ctrl+V` 剪贴板图片/文本粘贴；
- [x] `/help`、`/model`、`/resume`、`/settings`、`/trust` 选择器与扩展 confirm/select/input/editor 模态可用；
- [x] `/copy` 的 OSC 52 复制与 `/share --output` 输出正常；
- [ ] 终端内联图片粘贴（iTerm2 OSC 1337）在支持终端上工作（不支持时给出明确降级提示）——真实 iTerm2
  随 macOS 暂缓，PTY 自动矩阵已覆盖序列；
- [x] 流式输出/取消（Esc/Ctrl-C）无截断、无残留 spinner/状态行。

## 已知边界

- macOS 构建与终端实机验证已移出 CI；当前 CI 仅在 Linux 上运行 TUI PTY 集成测试；
- Windows CI 只运行 portable 单元/协议测试，不运行 POSIX TUI/PTY 集成测试；
- 本清单是人工验收入口，不等同于已完成的实机验收；未勾选项仍属于 `E3` 的遗留验证范围。
- 当前状态（2026-12-31 阶段 3B）：Linux PTY 自动化矩阵、Linux Kitty 0.26.5 与 xterm 379 真实终端验收已完成并记录；
macOS 与 Windows Terminal 按用户要求明确暂缓验收。
