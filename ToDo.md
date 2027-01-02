# pi-cpp ToDo（会话交接快照）

> Goal 见 `Goal.md`；完成历史见 `Done.md`（追加-only）。
> **对齐状态与剩余差距的唯一现行来源是 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)**；
> 本文件只是会话交接快照，可能滞后于该文档。
> 基线（2027-01-01 更新）：构建无告警；`ctest` **23 项**（CI 注册 21 项：`smoke_pi_examples`/`audit_pi_ext_exports` 仅本地注册）（新增 catalog/config/evals/models_refresh/smoke_pi_examples/audit_pi_ext_exports/mock_remote_mcp_protocol/mock_remote_mcp；当前容器排除 PTY 的 `rpc` 后 21/22，`pi_ext` 为容器 SSL 证书环境受限）；`compare_rpc.py --baseline` 0 diff（离线）。
> 已知 flaky（已修复）：`rpc_conformance` 的 `06_async_queue_cancel_recovery` 夹具时序竞争已通过轮询等待 + try/except 加固，
> 全量 ctest 通过。


## 最新状态（2027-01-02：扩展运行时路线定案 + 交接计划）

- **路线决策（2027-01-02，用户确认）**：不实施“全部扩展迁移 Node + 每插件 `vm` 上下文 + 预编译内置 JS 扩展 + 删除 QuickJS”的整体改造；维持现有 **QuickJS 自包含 + 系统 Node `auto`/显式兜底** 策略，核心会话/工具/UI/RPC 继续留在 C++ 宿主。评估报告与计划仅保存在被忽略的 `tmp/extension-runtime-node-vm-{assessment,plan}.md`，**未采纳、不作为施工依据**。
- **当前基线（2027-01-02）**：GitHub Actions CI 全绿（用户确认）；本地 `ctest` 注册 23 项、CI 注册 21 项。
- **保持的已完成边界**：`@earendil-works/chord`（及旧别名）仅做显式 `ERR_PI_UNSUPPORTED` 占位；`pi-durable`/`pi-telemetry` 维持 shim；Node 后端仅作为复杂扩展/原生 addon 的显式兜底，不是全量迁移目标。
- **后续步骤（交接给下一个 AI）**：
  1. **先核对基线**：`git status --short`，确认当前提交与 CI 状态；不要重新启动已否决的 Node+vm/内置 JS 扩展改造。
  2. **P1 真实环境验收（需用户提供外部条件）**：按 `docs/acceptance-runbook.md` 执行 `E2` 真实 provider E2E（`scripts/real_provider_e2e.py`，至少一个非 DeepSeek provider）与 `E6` 真实 MCP/OAuth；先跑 `--dry-run`，真实凭据/服务由用户提供，记录结果到 `Done.md` 与 `docs/parity-status-2026-12-29.md`。
  3. **P2 扩展长尾兼容（按真实需求触发）**：若用户报告具体扩展失败，用 `scripts/smoke_pi_examples.py --runtime quickjs`、`scripts/smoke_pi_npm.py`、`scripts/audit_pi_ext_exports.py` 定位；只做最小兼容修复或提示用户显式改用 `--extension-runtime node`；不追求 100% Node API，不原生化 chord/durable/telemetry。
  4. **P3 暂缓项（需用户明确确认后才做）**：模型目录按需加载（需接受 `ModelRegistry` 指针稳定性改造）；marketplace/远程自更新/Homebrew/npm 分发；macOS CI/安装包；Windows 原生 Node 扩展运行时。
  5. **P4 可选加固**：macOS/Windows Terminal 实机终端验收、更大规模上游 parity fixtures、长时间稳定性/性能测试；每次改动同步文档并追加 `Done.md`。
- **完成定义**：每个后续改动通过构建/测试（无告警；`ctest` 全绿，环境受限时在 CI 复跑并记录）、更新 `docs/parity-status-2026-12-29.md` §2/§4/§6，追加 `Done.md`，并按需同步 `ToDo.md`/`GAPS.md`/`README.md`/`CHANGELOG.md`；`Goal.md` 保持不变。

## 上一状态（2027-01-01：chord 占位诊断落地 + durable/telemetry 范围定案）

- **已完成（本轮，2027-01-01）**：按用户确认落实扩展兼容定案：
  - `@earendil-works/chord`（含旧别名 `@mariozechner/chord`）全部公开子路径注册为 QuickJS 占位虚拟模块，导入即抛出 `ERR_PI_UNSUPPORTED`（带 `api`/`packageName`/`hint` 与 `--extension-runtime node` 回退提示），不再报模糊的 `Cannot find module`；不实现 chord 跨进程对象运行时。
  - `pi-durable` 保持现有虚拟导出/存储 shim（不做原生持久化引擎）；`pi-telemetry` 保持虚拟导出 shim（`stats`/`usage` 已覆盖会话统计）。
  - `pi:unsupported` 新增 `UNSUPPORTED_PACKAGES`，`UNSUPPORTED_APIS`/`DIFFERENCES` 同步补充 chord 边界说明。
  - 定向验证：`cmake --build build-san --target pi-cpp-test-pi-ext` 成功；`ctest --test-dir build-san -R '^pi_ext$' --output-on-failure -j1` **1/1 通过**（6.28s）。GitHub Actions CI 已全部成功（用户确认）。
- **已完成（上一轮）**：CI 首跑确认（用户确认 GitHub Actions CI 全部成功）；8 项新增测试与 sanitizer/coverage/benchmark job 纳入 CI。
- **仍暂缓**：待办二 模型目录按需加载（收益递减，需接受 `ModelRegistry` 指针稳定性改造后重启）；真实 provider/OAuth/MCP 实机验收；marketplace/远程自更新/Homebrew/npm；macOS CI/安装包、Windows 原生扩展运行时。
- **下一步计划**：先让本次 chord 占位改动经过 CI 复核；随后确认是否有真实扩展依赖 chord/durable/telemetry，若出现真实使用再按实际导出做最小兼容桥接；否则维持当前边界，按用户需求推进长尾兼容或外部环境验收（详见 `docs/parity-status-2026-12-29.md` §6）。

## 最新状态（2027-01-01：内存重构收口 + 死锁修复 + crash-log + SDK 导出 + 测试扩容；后续待办见下）

> 详细实施记录见 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md) 顶部
> 「2027-01-01」两条实施记录；文档已同步（README/ci/install/sdk/auth/extension-events/
> ecosystem-cli/node-compat/gap-analysis/CHANGELOG）。

- **已完成**（本轮）：内存重构三阶段收口（RPC 空闲 48.8→26.1MB、list-models 峰值 40→25.7MB，
  行为不变）；RPC `project_trust` 启动死锁修复（事件移至同步 `session_start` dispatch 之后）；
  崩溃记录（`crash_log` + `/bug` 打包）；C++ SDK 可安装导出（find_package/pi-cpp.pc/CMakePresets，
  树外消费已验收）；模型级 `headers` 的 `null` 删除语义；mock-remote-mcp 提取至 `tests/` 并接入
  ctest（协议 22 条 + 端到端 OAuth）；smoke_pi_examples 补 UI 应答（修复 project-trust 示例挂起）；
  测试扩至 23 项（新增 catalog/config 单测、evals 行为套件）；CI 新增 sanitizer/coverage/benchmark
  三个 job。
- **待办一：CI 首跑确认**——**已完成（用户确认 GitHub Actions CI 全部成功）**。8 项新测试与 3 个新 CI job 的本地等价运行此前已全部通过（2027-01-01：ctest 8/8；UBSan portable 15/15 零 runtime error；coverage 插桩构建+测试 21/22 仅已知 pi_ext SSL 环境项；benchmark Release 基线 version 0.036s/17.1MB、list_models 0.085s/24.4MB、rpc_startup 0.068s）；后续由 CI 日志持续守门。
- **待办二（原 #10）：模型目录按需加载**——**重估后暂缓**。收益递减（紧凑目录常驻约 5.8MB、启动
  约 0.15s；按需化再省约 5MB/50-100ms），而 `ModelRegistry` 裸指针语义需改造（波及 list-models/
  默认选择/扩展 catalog/凭据解析/reload），中高复杂度。恢复执行前需确认：完整惰性 vs 仅建立
  分片解析入口（`parseProviderEntry` 已存在），并接受指针稳定性改造范围。
- **待办三（原 #12）：durable/chord/telemetry 范围决策**——**已完成（2027-01-01）**，按用户确认实施 B/A/A：
  - `@earendil-works/chord`（含旧别名 `@mariozechner/chord` 及全部公开子路径）注册 QuickJS 占位虚拟模块，导入抛 `ERR_PI_UNSUPPORTED`（带 `api`/`packageName`/`hint` 与 `--extension-runtime node` 提示）；不实现跨进程对象运行时。
  - `pi-durable` 保持现有虚拟导出/存储 shim（不做原生持久化引擎）；`pi-telemetry` 保持虚拟导出 shim（`stats`/`usage` 已覆盖会话统计）。
  - 后续如出现真实扩展依赖 chord/durable/telemetry，再按实际使用导出评估最小兼容桥接。
- **明确不做（2027-01-01 扩展兼容定案）**：`@earendil-works/chord` 完整跨进程对象运行时（仅保留占位抛错诊断）；durable 原生持久化引擎与 telemetry 原生 metrics 引擎（维持 shim）。
- **明确不做（本轮用户决定）**：#11 lint/格式工具链（不引入 clang-format/clang-tidy）；既有
  `aws_auth.cpp` 的 `%02lld` 截断告警与 `md4c` 两处 `-Wpedantic` 告警（全量重编暴露的历史问题）
  保持现状。
- **继续暂缓（不变）**：真实 provider/OAuth/MCP/外部服务实机验收（用户无 API key）；marketplace、
  远程自更新、Homebrew/npm 分发；macOS CI/安装包；Windows 原生扩展运行时。
- **环境限制注记**：本地容器 `/dev` 被 tmpfs 覆盖（`rpc` 的 PTY 用例不可用，`ctest -LE pty`）；
  `pi_ext` 需正常证书环境；代理环境下 CTest 已内置 `NO_PROXY=127.0.0.1,localhost`。

## 最新状态（2026-12-31 最终收口：CI 全绿 + mock-remote-mcp 验收）

- **GitHub Actions 全绿**：`linux` 全量 `ctest` 15/15、`windows` MSVC portable + 便携 ZIP、`package-debian12` 全量 `ctest` 15/15 + deb/rpm/tar 打包冒烟全部通过；`release` 按 `v*` tag 触发。
- **CI 修复**：清理 Windows MSVC 编译错误/告警（`config_cli` `_fileno(stdin)` 头文件、变量遮蔽/类型收窄/未使用变量/返回类型/隐藏虚函数、OpenSSL deprecated 抑制、FTXUI `/wd4005`、simdjson SYSTEM include、image.cpp pragma）；Debian job 增加 `nodejs`；`test_extension_prompt_order` MockHandler 对 `EXT_ORDER_BASE` 延迟首轮响应消除 slow-runner 时序竞态；`compare_rpc.py --baseline` 用隔离临时 profile 并处理 abort 场景。
- **远程 MCP/OAuth 本地实服务验收**：本地 `mock-remote-mcp`（HTTP 18080 / HTTPS 18081，`auto-approve=false`、`stateful=true`）完成 8/8 项：401 诊断、DCR+PKCE、静态 Bearer、自动 refresh、403 step-up、fail_tool/分页/JSON 协商、revoke 后重登、无真实账号约束；验收报告 `tmp/mcp-accept/acceptance-report.md`。
- **产品修复**：`src/runtime/src/mcp.cpp` 先处理 401/403 `WWW-Authenticate`/step-up challenge 再返回 JSON-RPC error body，修复 403 + JSON-RPC error 导致 `lastChallenge` 未写入、step-up 无法执行的问题；`tests/rpc_test.py` step-up 夹具改为真实 `403 + JSON-RPC body` 回归。mock 服务端实现无缺陷；`ACCEPTANCE.md` 示例参数顺序需为 `pi-cpp mcp list --json --agent-dir <dir>` / `pi-cpp mcp login mock-remote --no-browser --agent-dir <dir>`。
- **验证**：本地 `cmake --build build` 成功，`ctest` 15/15 通过（`rpc` 157.56s）；Debian 12 容器（含 nodejs）`pi_ext`、`rpc`（159.14s）通过；`git diff --check` 通过。
- **仍延后/边界**：真实外部 provider/MCP/OAuth 账号验收；Windows 原生扩展运行时边界（文档已明确）；macOS/Windows Terminal 实机验收暂缓；marketplace 与远程自更新/Homebrew/npm 分发按用户要求暂不做；fork 真 IPC、worker SharedArrayBuffer/完整 transferable 等长尾保持 Node 兜底/不做。

## 状态（2026-12-31 阶段 3B+ 收口）

- **测试稳定性**：修复 `rpc_conformance` `06_async_queue_cancel_recovery` 时序竞争（SLOW 响应等待改为循环 + try/except；连续 3 次该夹具与全套 6 夹具通过；见 Done）。
- **扩展审计与配置**：`pi config` 支持 package 内 extensions/skills/prompts/themes 资源列出/开关（`+/-relativePath` 写入 `packages` filter，JSON 带 `source`/`relativePath`）；`emitResourcesDiscover` 收集 `themePaths` 不再抛错；定向 `test_pi_config_cli` 通过。
- **QuickJS Node 兼容**：`webcrypto.subtle` 补非对称 RSA-PSS/RSASSA-PKCS1-v1_5/ECDSA/ECDH（SPKI/PKCS8 导入导出、密钥生成、签名验签、ECDH deriveBits）；`X509Certificate` 经 OpenSSL 真解析/校验（subject/issuer/SAN/serial/fingerprint/keyUsage/validity/ca/check*/verify）；`node:http` 服务端补 chunked 请求体与 HTTP/1.1 keep-alive。`test_pi_ext_quickjs` 与 `test_pi_ext_net_worker` 定向通过。
- **TUI**：md4c Markdown 已接入；`get_ui_settings` 提供 `sessionDir`；`/settings`、`/tree`、扩展 `select` 支持搜索；`/tree` 支持左右键折叠/展开；`/share`、`/bug` 支持引号/转义参数；相关测试更新。
- **E6 本地真实包**：`pi-mcp-adapter@7.0.1` + stdio mock MCP 在 `--runtime node` 通过；QuickJS 报 `Extension JavaScript promise timed out` 已记录；真实 provider/OAuth 仍需账号；Windows CI 已由 GitHub Actions 实际运行通过（见上最新状态）；远程自更新/Homebrew/npm 分发按用户要求本轮不做。
- **验证**：完整 `ctest` 与 `rpc_test` 结果见最新一次运行记录；本轮改动未提交。

## 状态（2026-12-31 阶段 3B：T6/S10 + X8 剩余 + 本地终端验收）

- **T6/S10**：新增根 `CHANGELOG.md` 与 `cmake/generate_changelog_header.cmake`，构建时嵌入
  `pi_changelog.hpp`；`/changelog` 改用内置数据；版本变化后首启自动显示「What's New」并持久化
  `lastChangelogVersion`，支持 `collapseChangelog` 与 `extensionChangelogVersions` 扩展更新提示；
  `update_settings`/`get_ui_settings` 往返校验。
- **X8 剩余**：
  - `node:tls` 客户端/服务端支持 ALPN 协商并暴露 `socket.alpnProtocol`；
  - `node:crypto.diffieHellman(serialized KeyObject)` 经 OpenSSL 支持 KeyObject/Buffer/string；
  - `node:worker_threads` 支持 `MessagePort` 转移、`workerData`/`transferList` 端口编解码与
    host-backed `MessageChannel`；
  - 测试补充于 `tests/test_pi_ext_host.cpp`（ALPN/EC DH）与 `tests/rpc_test.py::test_pi_ext_net_worker`
    （转移端口双向消息）。
- **真实终端验收**：Debian 12/X11 下本地 Kitty 0.26.5 与 XTerm 379 按 `docs/terminal-acceptance.md`
  清单各 **31/31** 通过并记录（含键盘协议、Shift+Enter/Ctrl+J、扩展模态、图片协议/半块回退、OSC 52、
  `/share`、流式取消、退出）；修复 FTXUI 未启用终端键盘协议导致 Shift+Enter 无效，启用 Kitty
  keyboard protocol 与 xterm modifyOtherKeys，CSI-u 通用解码，PTY 回归补协议与 CSI-u Ctrl+J 断言。
  Kitty 0.26.5 的 OSC 52 后退出 SIGSEGV 为终端外部缺陷（pi-cpp 退出码 0）。macOS 与 Windows Terminal
  按用户要求明确暂缓验收。
- **遗留**：fork 真 IPC、共享内存/完整 transferable、Cloudflare 沙箱保持不做/Node 兜底；
  真实 provider/MCP 凭据与 Windows runner ZIP 仍需外部条件；本轮改动未提交。

## 状态（2026-12-31 阶段 3A：验收执行手册与本地复验）

- **验收手册**：新增 `docs/acceptance-runbook.md`，覆盖 E2 13 provider 凭据矩阵/命令/记录模板、
  E6 真实 MCP/OAuth 冒烟步骤、E3 终端验收、E4 发布物验证与状态总览；同步链接到
  `docs/auth.md`、`docs/ci.md`、`docs/terminal-acceptance.md`、`docs/gap-analysis.md`。
- **E2 脚本增强**：`scripts/real_provider_e2e.py` 增加 `--agent-dir`（OAuth `auth.json` 源目录）与
  dry-run `authStoreAvailable`；无效目录返回 2；`tests/rpc_test.py::test_script_dry_runs` 覆盖。
- **本地复验**：
  - E2 无凭据 dry-run：13/13 provider `would-run`、`skipped=0`、`failed=0`；OAuth `--agent-dir`
    `authStoreAvailable=true`。
  - E6 dry-run：`ok=true`、4 步计划；缺 package-dir 返回 2。
  - E4：`cpack -G TGZ` / `-G DEB` 生成并解包，`pi-cpp --version`、`fd 10.5.2`、`rg 16.0.0` 可执行。
  - 工作流 YAML 解析通过；完整 `ctest` **15/15 通过**（`rpc` 138.64s、`rpc_upstream_parity` 20.43s）。
- **文档**：同步 `docs/parity-status-2026-12-29.md`（顶部/§4.7/§4.17/§6）、`docs/gap-analysis.md`、
  `GAPS.md`、`ToDo.md`、`Done.md`。
- **遗留**：真实 provider 凭据（E2）、真实 MCP/OAuth（E6）、真实终端/macOS/Windows（E3）、
  Windows runner ZIP（E4）需外部条件；本轮改动未提交。

## 最新状态（2026-12-31 阶段 2：P1 / P2 / X7 / X8 可行子集）

- **P1**：`StreamRequest` 增加 `debug` 与请求级 `onPayload`；`pi-messages` 请求在 `debug` 时追加
  `?debug=1`，请求前对组装 payload 调用 `onPayload`（返回 `nullopt` 保持原值）；mock HTTP 与单测覆盖。
- **P2**：补齐扩展 `afterToolCall` 的 `structuredContent`/`usage` 透传（内容改写且未返回
  `structuredContent` 时清除旧值）；错误工具结果 `details={}`；bash `wall_time_seconds` 按 0.1s 舍入；
  `test_tools` / `test_pi_ext_host` 增加逐工具 details/structuredContent 机器化断言。
- **X7**：`pi-durable` `NodeExecutionEnv.watch()` 采用 200ms 轮询快照 diff，派发
  `paths/created/deleted/updated` 事件；Cloudflare 沙箱部分保持不做。
- **X8**：QuickJS 补齐 `crypto.scryptSync/scrypt`、`generateKeyPairSync/async`、`createECDH`、
  `createDiffieHellman`、`tls.connect`（OpenSSL 非阻塞 TLS）、`child_process.fork`（非 IPC）、
  `moveMessagePortToContext` 基础兼容；完整 IPC/worker 与 `diffieHellman(serialized)` 仍由系统 Node 兜底。
- **文档**：同步 `docs/parity-status-2026-12-29.md`、`docs/node-compat.md`、`docs/pi-extensions.md`、
  `docs/gap-analysis.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **验证**：构建成功；`ctest --test-dir build --output-on-failure -j$(nproc)` **15/15 通过**。
- **遗留**：完整 worker IPC/Cloudflare 沙箱、T6/S10、真实凭据/终端/平台实机验收（外部条件）。
  本轮改动未提交。

## 最新状态（2026-12-31 阶段 1：E4 发布物 / E3 终端矩阵 / E2·E6 dry-run）

- **E4 发布物**：`CMakeLists.txt` Linux CPack 生成 `DEB;RPM;TGZ`、Windows `ZIP`；`ci.yml` 增加 Windows
  便携 ZIP 生成/校验、Debian 12 通用 tar 解压校验、release 汇总双平台产物。本地 `cpack -G TGZ` 验证
  包含 `bin/pi-cpp`、`libexec/pi-cpp/bin/{fd,rg}` 与许可证，解压后三者可执行；Windows ZIP 需 CI 首次实跑。
- **E3 终端自动矩阵**：`tests/rpc_test.py::test_tui_bridge` 扩展为 9 组协议断言（强制 Kitty/iTerm2/半块 +
  auto 环境变量探测）；新增 `docs/terminal-acceptance.md` 记录自动覆盖与 Linux/macOS/Windows 人工清单；
  真实终端/平台实机验收仍待执行。
- **E2/E6 dry-run**：`scripts/real_provider_e2e.py --dry-run` 输出全部选中 provider 的 `would-run`
  计划（模型/鉴权/凭据 env 状态，跳过凭据检查）；`scripts/smoke_pi_mcp_runtime.py --dry-run` 无需
  package-dir/凭据输出计划 JSON；`real-provider.yml` 暴露 `dry_run`；`tests/rpc_test.py::test_script_dry_runs`
  覆盖两脚本与缺参错误。真实凭据验收不在本轮范围。
- **验证**：`cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo` + `cmake --build build -j$(nproc)` 成功；
  `ctest --test-dir build --output-on-failure -j$(nproc)` **15/15 通过**（`rpc` 138.74s、
  `rpc_upstream_parity` 20.41s）；本地 TGZ 打包/解压/可执行检查通过。
- **文档**：更新 `docs/parity-status-2026-12-29.md`（§4.7/§4.16/§5/§6）、`docs/gap-analysis.md`、
  `GAPS.md`、`docs/ci.md`、`docs/install.md`、`docs/tui.md`、`docs/auth.md`、`docs/pi-extensions.md`、
  `docs/terminal-acceptance.md`、`ToDo.md`、`Done.md`。
- **遗留**：Windows CI 首次实际运行与 ZIP 产物确认、真实 terminal/Windows/macOS 人工验收、真实
  provider/MCP/OAuth 凭据验收。本轮改动未提交。

## 最新状态（2026-12-31 阶段 0：macOS arm64 fd/rg + CentOS Stream 9 RPM 验证）

- **macOS arm64 内置搜索工具**：`third_party/{fd,ripgrep}/bin/macos-aarch64/` 已纳入仓库；CMake 按
  `Darwin`/`arm64` 复制到 `libexec/pi-cpp/bin/` 并随安装包分发；文档与 CI 说明同步。
- **Windows 内置工具检查**：确认 `third_party/{fd,ripgrep}/bin/windows-{x86_64,aarch64}/` 下的
  `fd.exe`/`rg.exe` 为对应架构 PE32+ 可执行文件，CMake 的 `Windows`/`x86_64|amd64|aarch64|arm64`
  映射可命中；Windows 实机运行仍由 Windows CI 的 portable 范围限制（不跑 POSIX `tools`）。
- **CentOS Stream 9 RPM 验证**：在 `quay.io/centos/centos:stream9-minimal` podman 容器安装编译/打包工具并完成
  构建；`cpack -G RPM` 生成 `pi-cpp-0.1.0-1.x86_64.rpm`，在全新容器安装后 `/usr/bin/pi-cpp --version` 正常，
  内置 `rg` 16.0.0 / `fd` 10.5.2 可运行，mock SSE 验证安装态 `grep`/`find` 调用成功。
- **兼容修复**：`src/ai/src/websocket.cpp` 对 `curl/websockets.h` 加 `LIBCURL_VERSION_NUM >= 0x075600` 条件，
  兼容 CentOS Stream 9 的 libcurl 7.76；低版本走既有 no-WebSocket stub。
- **验证**：容器内 `ctest --test-dir /work/build --output-on-failure -j4` **15/15 通过**；
  宿主机 `ctest --test-dir build --output-on-failure -j$(nproc)` **15/15 通过**。
  （容器内 `rpc`/`rpc_upstream_parity` 需 `node` 与 mock agent 配置；`rpc` 因 root 可写 `/nonexistent.jsonl`
  产生测试间污染，清理后通过，非代码回归。）
- **文档**：更新 `docs/install.md`、`docs/ci.md`；`Done.md` 追加阶段 0 记录。未提交。

## 最新状态（2026-12-30 晚 内置 fd/ripgrep 集成）

已将 `tmp/` 的 `fd` 10.5.2 / `ripgrep` 16.0.0 预编译文件按 `third_party/{fd,ripgrep}/bin/<os>-<arch>/`
vendored 进仓库（Linux/Windows x86_64 + aarch64），附许可证与 VERSION。`CMakeLists.txt` 构建时复制到
`build/libexec/pi-cpp/bin/`，安装时随 deb/rpm/`cmake --install` 安装到 `<prefix>/libexec/pi-cpp/bin/`，
许可证进 `share/doc/pi-cpp/licenses/`。`src/tools/src/search.cpp` 优先使用内置工具（解析顺序：
`PI_CPP_TOOLS_DIR` 测试覆盖 → 可执行文件相对 libexec → `<agentDir>/bin` → `PATH`），不依赖系统安装或下载。
测试 `testGrepFindLs` 隔离 PATH/agentDir 验证内置工具，`testNativeSearchBackends` 通过 `PI_CPP_TOOLS_DIR`
注入伪工具；CI/文档已移除系统 ripgrep/fd-find 依赖。验证：`ctest --test-dir build --output-on-failure -j$(nproc)` 15/15 通过；
安装到临时 prefix 检查 `libexec/pi-cpp/bin/{fd,rg}` 存在，按安装布局复制的测试二进制验证查找成功；
本地 CPack DEB 包含 `/usr/libexec/pi-cpp/bin/{fd,rg}` 及许可证，`Depends` 不含 ripgrep/fd。macOS 仍回退外部工具；Windows CI 不含 POSIX tools 测试。
本轮改动未提交。

## 最新状态（2026-12-30 晚 批次 P3：grep/find 改用 ripgrep/fd）

已完成 `P3`：`grep`/`find` 与上游一致直接调用外部 `ripgrep`（`rg`）与 `fd`（兼容 `fdfind`），
移除 mtgrep/fnd 原生后端构建与内置回退；同步更新测试、`docs/search-backends.md`、安装/CI 文档与工作流。
验证：`cmake --build build -j$(nproc)` 成功；`pi-cpp-test-tools` 通过；`ctest -R 'tools|core'` 2/2 通过。
缺少 `rg`/`fd` 时当前不自动下载（上游有下载器）；Windows 仅静态编译路径，未实机验证。本轮改动未提交。

## 最新状态（2026-12-30 下午 批次 J：`A3` prompt cache warming + `S6` notices + `A6` billing/Radius）

批次顺序 **G → H → I → J**；本轮完成批次 J（`A3` / `S6` / `A6`，按上游实际范围，不做不存在的 provider composer）。

- **`A3` prompt cache warming**：
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`：cache-warming 常量与纯同步函数恢复上游精确实现
    （delay/TTL/replayable/request options/evaluate，含 tier/imageOutput 计价与 0.05 阈值）；
    `tests/test_pi_ext_host.cpp` 精确断言。
  - `src/runtime/src/rpc.cpp`：独立 `CacheWarmer` 工作线程，`off`/`streaming`/`idle` 模式；
    TTL/delay/30 分钟 idle 与 60 分钟 streaming 安全期限/上下文（session+model+消息前缀）校验；
    reload/session 替换/settled/mode 变更/shutdown 取消与重调度；warm 请求 `maxTokens=1`、
    `disableContinuation=true`、`maxRetries=0`，直接走 `StreamClient` 不污染 transcript；
    成功后持久化 `cache_warm` usage、发 `entry_appended`/`session_notice`；支持
    `cache_warming_decision` 扩展覆写（usage note `extension override`）；新增 RPC
    `get_cache_warming_status` 供 TUI `/session` 展示（未改上游 `get_session_stats` 形状）。
  - `Agent` 增加 `sessionId()/setSessionId()` 供 warmer 上下文与 session 切换联动。
- **`S6` notices/settings**：
  - `config.{hpp,cpp}`：`cacheWarming` 全局设置（非法回退 + 诊断）；`notices` 四键默认 false；
    旧 `showCacheMissNotices` 迁移旧四键、显式 `notices.*` 优先；`update_settings`/`persistSettingsPatch`
    同样迁移并删除旧键；`get_ui_settings`/`settingsSummary` 暴露。
  - TUI `/settings` 增加 Cache warming 循环行与 4 个 Notice 开关；TUI 渲染 `session_notice`
    （cache warming 连续同 note 合并累计成本，其余警告样式）；RPC 生成 `cache_miss`、
    `compaction_cost`、`branch_summary_cost`、`reasoning_drop` 通知（cache-miss 规则/noise floor/
    阈值/文案对齐上游 `cache-stats.ts`；compaction/branch summary 从持久化 usage 生成）。
  - reasoning-drop 诊断解析已实现，但 C++ provider 仍未生成上游两类 input-transformation diagnostic
    （既有能力边界，已记录）。
- **`A6` billing / Radius**：
  - `RpcServer` 保存每会话最近 credit pool（session/provider/model 校验）；`piStreamFn` 通过
    `StreamClient::RequestHooks::onHeaders` 处理响应头：仅 2xx、仅 `api=="pi-messages"` 读取
    `x-radius-credit-pool`（严格 `plan`/`payg`）；非法/缺失/非 `pi-messages` 清除；
    `plan→payg` 通过 `extension_ui_request` notify warning 输出上游同款提示。
  - `billingLabelFor`：Radius `(sub)`/`(payg)`、`kimi-coding` `(sub)`、OAuth+订阅 provider `(sub)`
    （anthropic/openai/openai-codex/github-copilot/google-ai-ultra/meta/xai）；`get_state`/
    `get_session_stats` 有标签时附带 `billingLabel`，并发出 `billing_label` 事件；TUI footer 与
    Session Info 显示；`after_provider_response` 改为真实 status/headers。
- **测试**：新增 `tests/rpc_test.py` 4 项：
  `test_cache_warming_and_notices`（idle warm HTTP 序列/max_tokens=1/usage/entry/notices/cache miss/
  off/streaming）、`test_notices_settings_migration`（旧键迁移/显式覆盖/非法拒绝/保存删除旧键）、
  `test_compaction_cost_notice`、`test_billing_labels_and_radius_pool`（plan/payg 警告/invalid/
  非 2xx 保持/kimi api-key `(sub)`）。
  `ctest --test-dir build --output-on-failure -E rpc_upstream_parity`：**14/14 通过**
  （`rpc` 101.45s、`rpc_conformance` 2.52s、`pi_ext` 1.33s 等）；`rpc_upstream_parity` 仍因本机
  上游 `pi` 环境（Node v20.19.2 无 `module.registerHooks`、全局扩展/`better-sqlite3` 加载失败）未通过/未纳入。
- **下一批**：`T6`+`S10` 继续暂缓；阶段1 已完成 `E4`、`E3` 自动矩阵/验收清单与 `E2`/`E6` dry-run；
  剩余真实终端/Windows 实机与真实凭据验收；其余详见 `docs/parity-status-2026-12-29.md` §6。
- **未提交**：本轮与此前所有批次的改动均**未提交**（用户要求直接改、不提交）。

## 最新状态（2026-12-29 晚 批次 G：`X11` enum/namespace 代码生成 + `E1` 基线可复现）

批次顺序由用户确认为 **G → H → I → J**；本轮完成批次 G（`X11` + `E1`）。

- **`X11` ts-strip 支持 `enum` + 运行时 `namespace`**（`third_party/ts-strip/ts_strip.cpp`）：
  - `enum` → 按 `tsc` 形状生成运行时对象
    （`var E; (function (E) { E[E["A"] = 0] = "A"; })(E || (E = {}));`）。
    支持数值/字符串/混合成员、字符串成员名、`const enum`（保留运行时对象，同 swc/esbuild）；
    初值常量折叠（数字字面量、`-`/`~`、括号、`+ - * / % << >> & | ^` 优先级、引用前序成员）。
  - 运行时 `namespace` → 生成 IIFE 包装（`var N; (function (N) { … })(N || (N = {}));`），
    支持嵌套、点号 `namespace A.B.C`、`module Foo {}` 旧写法；导出成员按 `tsc` 语义上提
    （`export const/let/var x` → `N.x = …`；`export function/class` → 追加 `N.f = f;`；
    `export enum` → `E = N.E || (N.E = {})`）。
  - 引用重写：命名空间体内对导出变量的引用改写为 `N.<name>`，覆盖三元、数组、对象字面量
    （简写属性 `{ x }` → `{ x: N.x }`）与函数体内引用；类型位置（已擦除区间）、属性访问、
    对象键、类成员名不会被误改写。
  - 明确诊断（失败后回退 Node）：命名空间内 `export {}` / `export default`、计算成员名的枚举、
    无法折叠的枚举初值、解构导出、导出变量被内层作用域遮蔽。
  - **decorator 与 JSX 仍不做**（保持显式诊断后回退 Node，范围决定已写入 parity-status §4.4/§5）。
  - 字节长度/换行不变性在**需要代码生成**的构造上不成立（与既有「参数属性」codegen 一致）；
    纯类型语料仍严格保持长度与换行数。
- **`E1` `compare_rpc.py` 基线可复现**：仓库内提交上游 pi 1.11.0 录制基线
  `tests/fixtures/rpc-baseline/default.json`；`scripts/compare_rpc.py` 新增 `--baseline` 模式
  （只跑 pi-cpp 与基线做结构形状对拍，**离线可复现**）；`scripts/install_pi_baseline.sh` 为可选刷新脚本
  （`--record` / `--print-path`）；`CMakeLists.txt` 注册 `rpc_upstream_parity` ctest。
- **测试**：
  - `tests/test_ts_strip.cpp` 新增 9 个 `enum`/`namespace` 内联用例（含遮蔽诊断），
    并新增第二个语料目录 `tests/fixtures/ts-strip-codegen/`（10 个夹具，与 `tsc 5.9` 输出做 compact 差分）。
  - `tests/test_js_module.cpp` 新增 QuickJS 端到端用例：`enum` + `namespace` 生成的代码在 QuickJS 中
    实际执行并校验运行时值（`N.f() + Color.Green == 6`）。
  - 另用 Node 22 对 10 个 codegen 夹具做运行时行为对拍（我们的输出 vs `tsc` 输出），全部一致。
  - 全量 `ctest` **15/15 通过**（301.3s；`rpc` 263.5s、`rpc_upstream_parity` 20.5s）。
- **测试环境注记**：无 `/dev/pts` 的容器中直接跑 `ctest` 会得 12/15 —— `ai_mock_sse` 因 `HTTP_PROXY`
  破坏 WebSocket Upgrade 头（`env -u http_proxy...` 后通过）、`rpc` 因 `out of pty devices`；
  `test_run_limits_and_output_schema` 在子进程继承未关闭 stdin 时阻塞于 print 模式 `readAllStdin()`
  （`< /dev/null` 即通过；该行为在 HEAD 已存在，非本轮引入）。用
  `unshare --user --map-root-user --mount` + `mkdir -p /dev/pts` + `mount -t devpts devpts /dev/pts`
  + 禁用代理 + `< /dev/null` 可复现 15/15。
- **下一批（批次 H）**：`T5`（`/scoped-models` 搜索过滤、`app.models.enableAll`/`clearAll`/`toggleProvider`/
  `reorderUp`/`reorderDown`）、`T2`（剪贴板/终端图片粘贴，复用 `images.fit`）、
  `T4`（`/bug` consent → 可选 transcript → 可选 LLM 摘要 → **本地 zip 导出**，**不做上传服务**）。
- **未提交**：本轮改动与此前批次的改动均**未提交**（用户要求直接改、不提交）。

## 最新状态（2026-12-29 晚 批次 H：`T5` `/scoped-models` 交互子集 + `T2` 图片粘贴 + `T4` `/bug` 流程）

批次顺序 **G → H → I → J**；本轮完成批次 H（`T5` / `T2` / `T4`）。

- **`T5` `/scoped-models` 交互子集**（`src/runtime/src/tui.cpp`）：
  - 导出集合改为上游的「`null`（全选）/ 有序列表」双态，顺序即 Ctrl+P 轮询顺序；
    scope pattern 支持 `provider/id`、`provider/*` 与 thinking 后缀，未匹配的 pattern 保留不丢。
  - 搜索过滤（大小写不敏感子序列，命中 `provider/id` 与模型名；Backspace 删除、Ctrl+C 先清搜索再退出）。
  - `app.models.enableAll`（Ctrl+A）/ `clearAll`（Ctrl+X）/ `toggleProvider`（Ctrl+P）/
    `reorderUp`/`reorderDown`（Alt+↑/↓）/ `save`（Ctrl+S）全部接线；有搜索时前两者只作用于筛选结果。
  - 新增 `alt+↑/↓` 键位识别（xterm `ESC [ 1 ; 3 A/B`）。
  - 与上游差异：上游 Esc 为「取消且不落盘」，pi-cpp 保留既有行为（关闭即写入 `enabledModels`）。
- **`T2` 剪贴板/终端图片粘贴**：
  - 新增 `src/runtime/src/clipboard.{hpp,cpp}`：按 Wayland → X11 → macOS → Windows/WSL 顺序读取
    剪贴板的文件路径 / 图片 / 文本；子进程用 `reproc` + deadline，避免无响应时挂住 TUI。
  - 图片经 `pi::ai` 图像管线（与 `images.fit` 同一套 probe/detect/convert）校验归一化后写入
    `pi-clipboard-<ts>.<ext>` 临时文件并把路径插入编辑器。
  - 终端内联图片：支持 iTerm2 `OSC 1337 ; File=…`；为此在 pi-cpp 的 ftxui overlay 里补了
    **BEL 终止的 OSC** 解析（否则该序列会吞掉后续按键）。
- **`T4` `/bug` 流程**：
  - TUI：consent（免责声明 + 「仅本地导出、不上传」）→ 是否带 transcript → （不带时）是否生成
    LLM 摘要 → 交付方式（只保留「导出为 zip」/「取消」，并明确提示上游上传服务不可用）。
  - 新增 RPC 命令 `create_bug_report`（复用 `callSummarizationModel()` 生成摘要、按当前分支序列化 transcript）。
  - 新增 `src/runtime/src/zip_writer.{hpp,cpp}`（存储方式 ZIP + 自带 CRC-32）与 `buildBugReportArchive()`：
    zip 内含 `bug-report.json`（脱敏元数据）、可选 `summary.md`、可选 `session.jsonl`。
  - `--json` 保留旧的单文件（md/json）报告路径。
- **测试**：`tests/rpc_test.py` 新增 3 个 PTY 用例
  （`test_tui_scoped_models_actions`、`test_tui_clipboard_image_paste`、`test_tui_bug_report_flow`）；
  全量 `ctest` **15/15 通过**（333.2s）。
- **下一批（批次 I）**：`S9`（`sessionShareDestination` 与 `/share` 分支）、`C3`（`pi config` 交互式资源开关）、
  `A4`（独立 `usage` 汇总模型）；`T6`+`S10`（CHANGELOG）按用户决定暂缓。
- **未提交**：本轮与此前所有批次的改动均**未提交**（用户要求直接改、不提交）。

## 最新状态（2026-12-30 上午 批次 I：`S9` `/share` 目标分支 + `C3` `pi config` + `A4` usage 汇总模型）

批次顺序 **G → H → I → J**；本轮完成批次 I（`S9` / `C3` / `A4`）。

- **`S9` `sessionShareDestination` 与 `/share` 分支**：
  - 新增设置 `sessionShareDestination`（`auto`/`gist`/`radius`，默认 `auto`；非法值回退 + 诊断），
    经 `get_ui_settings`/`update_settings` 暴露，`/settings` 增加可循环切换的行。
  - `/share`：`auto` → 先试 Radius → 再退 gist → 无 `gh` 时退本地导出并提示；
    `gist` → 只走 gist；`radius` → 只走 Radius，未登录时提示
    `Radius authentication is not configured. Run '/login radius' first.`。
  - Radius 上传复用 `resolveProviderCredential("radius")` 取令牌，
    `POST <gateway>/v1/artifacts`（`application/x-ndjson`，会话 JSONL），解析 `artifact.canonical_url`。
- **`C3` `pi config`**：新增 `src/runtime/src/config_cli.{hpp,cpp}` 与子命令
  `pi config [-l/--local] [-a/--approve] [-na/--no-approve] [--json]`：列出所选作用域的
  extensions/skills/prompts/themes 资源与启用状态，交互式按编号切换（写入 `+path`/`-path` 模式），
  `--json` 输出机器可读列表，非 TTY 时打印列表而不阻塞。
- **`A4` `usage` 汇总模型**：新增 `src/session/{include/pi/session,src}/usage_totals.{hpp,cpp}`
  （`UsageTotals` / `createUsageTotals` / `addUsageToTotals` / `getUsageCostBreakdown`）；
  `get_session_stats` 改用该模型并新增 `costBreakdown` 字段，TUI 的 Session Info 同步展示。
- **测试**：`tests/test_session.cpp::testUsageTotals`；
  `tests/rpc_test.py::test_session_share_destination`、`test_pi_config_cli`。
  全量 `ctest` **15/15 通过**（401.1s；`rpc_conformance` 的 `06_async_queue_cancel_recovery`
  夹具为既有 flaky，在 HEAD 上同样偶发失败）。
- **下一批（批次 J）**：`A3`+`S6`（prompt cache warming）、`A6`（按上游实际范围：billing 标签 + radius credit pool）。
- **未提交**：本轮与此前所有批次的改动均**未提交**（用户要求直接改、不提交）。

## 最新状态（2026-12-30 下午 修复：RPC 响应与初始 steering 轮询）

- **修复 run-start 握手自锁**（`src/runtime/src/rpc.cpp`）：
  - 去掉 `PendingRun`/`startPendingRun`/`RunPhase`/`pendingAbort_`；`handlePrompt()` 在命令线程
    封存初始 steering、发出 `started` 响应后，直接同步启动 `startRunThread()`，再等待握手。
  - 握手重命名为 `armRunReady()`/`resolveRunReady()`，统一在**首个模型请求**
    （`options.streamFn` 调用 `piStreamFn` 前）解析；不再每个 prompt 固定等 5 秒
    （实测 prompt 响应 0.384s → `agent_start` 0.394s）。
  - 移除仅服务旧 `RunPhase` 的 `AgentOptions::onRunPrepared`。
- **pipelined abort 对齐上游**：`handleAbort()` 不再在 `Pending` 阶段静默取消 run；
  统一请求活动请求取消并等待 run settle 后回复 `abort`。单次写入 `prompt+abort` 的序列为
  `response(prompt)` → `agent_start` → … → `agent_settled(aborted=true)` → `response(abort)`，
  prompt 保留在 transcript，不会漏发 `agent_settled`。
- **初始轮询顺序保持**：`takeInitialSteering()` 在命令线程、响应之前封存；单次写入
  `prompt+steer` 时首个模型请求只含 prompt，第二次请求才带 steer，`steer` 的响应与
  `queue_update` 均在 `agent_start` 之后。
- **`queue_update` 与上游逐条递减对齐**（`src/agent/src/agent.cpp`）：
  `takeInitialSteering()`/`drainSteering()`/`drainFollowUp()` 不再在取队时删除 pending 镜像；
  改为每条 user 消息 `message_start` 前移除一条并先发 `queue_update`（All 模式逐条递减）。
- **扩展命令 `{prompt}` 路径（已补边界）**：worker 执行命令时设置命令屏障，返回 `{prompt}`
  后把 run 启动回投命令循环，由命令循环封存 `takeInitialSteering()` 并走
  `armRunReady()`/`awaitRunReady()`；屏障期间仅放行 `extension_ui_response`，其余命令等待。
- **跨线程 `sendMessage`/`sendUserMessage` 桥接**：`handlePrompt()` 按线程路由；非命令线程
  在调用线程完成钩子准备后把启动/封存回投命令循环；虚拟模块桥接在 Node 后端改用
  `callHostAsync`。`run()` 改为独立 stdin reader 线程 + 事件队列，移除 5 秒握手超时兜底，
  等待首个模型请求期间仍处理 `extension_ui_response` 并延迟其他命令。
- **测试**：
  - `tests/rpc_test.py::test_prompt_initial_steering_order`（单写 `prompt+steer` 的首请求不含
    steer / `agent_start` 先于下一条命令；单写 `prompt+abort` 的完整事件序列与 settled）；
    `test_basic_rpc` 的 pipelined abort 改为单次写入并断言 `agent_settled`。
  - `tests/test_agent.cpp::testInitialSteeringQueueUpdates`（All 模式逐条 `queue_update`）。
  - `tests/rpc_test.py::test_extension_prompt_order`（扩展命令 `/extorder` + `steer`：
    扩展响应、`agent_start`、首请求不含 steer、第二请求带 steer）。
  - 针对性测试全部通过；`ctest --test-dir build --output-on-failure -E rpc_upstream_parity`
    **14/14 通过**（`rpc` 106.0s、`rpc_conformance` 2.8s 等）。
    `rpc_upstream_parity` 因本机上游 `pi` 环境失败（Node v20.19.2 无 `module.registerHooks`、
    全局扩展/`better-sqlite3` 加载失败，上游侧记录数为 0），如实记录为未通过；
    其余 14 项通过。
- **未提交**：本轮与此前所有批次的改动均**未提交**（用户要求直接改、不提交）。

## 历史状态（2026-12-29 晚 批次 A1/A2/E5：嵌套工具调用、AgentOptions 钩子、C++ SDK 文档）

范围由用户确认：只做 `A1` → `A2` → `E5` + 文档同步；`X11`/`P1`/`T5` 等留后续批次。

- **`A1` 嵌套工具调用（`parentToolCallId` + `nestedCalls` + usage 归属）**：新增
  `src/agent/include/pi/agent/nested_tool_calls.hpp` 与 `src/agent/src/nested_tool_calls.cpp`
  （`NestedCallRecorder` / `NestedToolCallRunner` / `NestedCallLimits` / `NestedCallSummary`），
  并在 `CMakeLists.txt` 的 `pi-cpp-agent` 注册。子调用走**完整工具管道**（参数校验 +
  `beforeToolCall`/`afterToolCall`，钩子上下文带 `parentToolCallId`），id 为 `<parent>/<n>`，
  发射带 `parentToolCallId` 的 `tool_execution_start/update/end`；按上游 `NESTED_CALL_LIMITS`
  （256 调用 / 8KiB 单调用 / 32KiB 总量 / 500 错误字符）截断并标记 `complete=false`；
  子调用 usage 经 `combineUsage()` 汇总到父 tool result。`ToolResultMessage.nestedCalls`
  序列化进 session（读取端向后兼容旧会话）。`parentToolCallId` 全链路透出：C++ 事件 → RPC 事件流 →
  扩展 `tool_call`/`tool_result`/`tool_execution_*` 事件 → TUI 缩进渲染。
  `rpc.cpp` 的 `tools.execute` 宿主桥改为 `agent_->executeNestedToolCall()`（删除原内联管道 124 行），
  并用 `setNestedToolsProvider()` 保留 catalog/deferred 工具可达性。
- **`A2` `AgentOptions` 钩子下沉到 C++ 库**：`convertToLlm` / `transformContext` /
  `prepareRequest` / `finishTurn` / `prepareNextTurn` / `prepareNextTurnWithContext` /
  `transport` / `identity` / `maxRetryDelayMs` 全部可选，缺省走内置 `toChatMessage()`
  （不破坏现有调用方）；`prepareNextTurnWithContext` 与 `prepareNextTurn` 同时设置时前者优先；
  循环按上游语义编排；钩子契约「不得抛异常」，实现捕获并回退默认行为；配套 9 个 setter。
- **`E5` C++ SDK 文档**：新增 [`docs/sdk.md`](docs/sdk.md)，覆盖全部五层
  （`pi::ai` / `pi::agent` / `pi::tools` / `pi::session` / `pi::runtime`）公开头、依赖方向、
  线程模型、嵌套调用与循环钩子语义、ABI/稳定性约定。
- **范围决定（用户确认，已写入 parity-status §4.3/§4.4/§5）**：
  - `T4` **不做上传服务**，`/bug` 只做 consent 提示、是否带 transcript、可选 LLM 摘要与 **zip 本地导出**；
    缺失上传时给明确离线回退提示。
  - `X11` **只补 `enum` + 运行时 `namespace`**；decorator 与 JSX 保持显式诊断后回退 Node。
  - 部分完成项保持现状并标注：`S7`（`anthropicExtraUsage` 无告警源）、`S5`（树选择器搜索/折叠未做）、
    `S12`/`C1`/`C2`（主题与 fullscreen 视觉 no-op，仅诊断）。
  - `E2`/`E6` 无真实凭据，只能 `--dry-run`，不计入本轮可验收范围。
- **测试**：新增 `tests/test_agent.cpp` 用例
  （`testNestedToolCallsRecordAndUsage`、`testNestedToolCallErrorsAndLimits`、`testNestedRecorderLimits`、
  `testCombineUsage`、`testNestedHooksSeeParentId`、`testConvertToLlmAndTransformContext`、
  `testHooksMustNotThrow`、`testPrepareRequestAndFinishTurnEnd`、`testFinishTurnContinueAddsOneRequest`、
  `testPrepareNextTurnVariants`、`testTransportIdentityAndRetryDelay`）与
  `tests/rpc_test.py::test_nested_tool_calls`（端到端：事件 `parentToolCallId`、父结果 `nestedCalls`、
  transcript 不含嵌套消息）。全量 `ctest` **14/14 通过**（309.7s）。
- **测试环境注记**：无 `/dev/pts` 的容器中直接跑 `ctest` 会得 12/14 —— `ai_mock_sse` 因 `HTTP_PROXY`
  破坏 WebSocket Upgrade 头（`env -u http_proxy...` 后通过）、`rpc` 因 `out of pty devices`；
  `test_run_limits_and_output_schema` 在子进程继承未关闭 stdin 时阻塞于 print 模式 `readAllStdin()`
  （`< /dev/null` 即通过；该行为在 HEAD 已存在，非本轮引入）。用
  `unshare --user --map-root-user --mount` 挂载 devpts + 禁用代理 + `< /dev/null` 可复现 14/14。
- **未提交**：本轮改动与此前批次 A/B/E7 的改动均**未提交**（用户要求直接改、不提交）。

## 历史状态（2026-12-31 阶段1-3：SDK 导出、HTTP Schema resolver、keybindings 运行时）

- **阶段1 SDK 导出补齐**：`pi_ext_virtual_modules.cpp` 补 pi-codemode 全导出、pi-durable `MemoryStorage`/
  `UsageDoc`/`addUsage`/`recordUsage`/`createSession`、pi-ai `EventStream`/`InMemory*Store`/`ModelsError`/
  `providers/*`/`compat`/utils、pi-images wasm 与 `InteractiveMode`/`physicalDependency` 等；`tests/test_pi_ext_host.cpp`
  增加导出/行为断言。
- **阶段2 HTTP Schema 解析与协议边界**：`src/ai/src/schema_resolver.cpp` 实现 HTTP(S) `ExternalSchemaResolver`
  （3s 连接/5s 总超时、1MiB 响应上限、成功/失败缓存、拒绝 file/data/相对路径），接入 Agent 工具校验与 RPC
  `tools.execute`/`outputSchema` 校验路径；补充 provider 重试/错误分类边缘测试与 RPC conformance
  `06_async_queue_cancel_recovery.json`（runner 支持 `delayed`/`await_settle`）。
- **阶段3 keybindings 运行时**：新增 `src/runtime/src/keybindings.{hpp,cpp}`（动作表/平台默认、legacy 迁移、
  用户覆盖/禁用、冲突诊断、resolved 映射）；`keybindings.json` 归一化经 `config.cpp` 加载；RPC `get_ui_settings`/
  settings 摘要输出 resolved/conflicts；TUI 主输入、模态选择器/登录/标签编辑及 `/settings`、`/reload` 全量
  按 keybinding 分发，支持 thinking 显示开关、模型前进/后退、tools expand、session 操作等。
- **主题运行时不实现（用户 m08786）**：不做 theme 子系统；插件对 `noopTheme` 的修改、`ctx.ui.setTheme`、
  资源 `themePaths` 直接抛 `Theme runtime is not supported in pi-cpp`（失败/崩溃），`getAllThemes()` 空列表。
- **测试**：新增 `tests/test_keybindings.cpp` 与 `tests/fixtures/rpc/06_async_queue_cancel_recovery.json`；
  `ctest --test-dir build --output-on-failure` 14/14 通过（含 keybindings、rpc、rpc_conformance），
  `git diff --check` 通过。

## 历史状态（2026-12-27 扩展 SDK：flags / shortcuts / activeTools / tree label）

- 扩展 CLI flags：`CliOptions` 收集未知参数 `--name=value`/`--name value`/`--name`，
  扩展加载后由 `PiExtHost::applyFlagValues` 按 registeredFlags 校验并覆盖 `Core::flagValues`；
  reload 保留覆盖值，未知/缺值输出诊断。
- 扩展 shortcuts：bootstrap 增加 `__pi_call_shortcut`，`PiExtHost::invokeShortcut` 安全调用
  handler；RPC 增加 `get_shortcuts`/`invoke_shortcut`；TUI 启动/刷新拉取快捷键并在输入分发前
  匹配 `ctrl+<letter>` 等按键。
- Active tools：`RpcServer` 保存完整工具目录 `toolCatalog_`；`applyActiveToolNames` 实际同步
  `agent_` 工具集合并刷新快照；snapshot 增加 `activeToolNames`/`allTools`，修复 `tools.listActive`、
  `tools.listAll`、`tools.setActive`，保留扩展加载阶段 pending 语义。
- Tree label：`ctx.setLabel`/`pi.setLabel` 接入 `session.setLabel` bridge，RPC 增加 `set_label`，
  写入 `SessionStore::appendLabel` 并刷新快照；TUI tree 选择器支持 `r` 编辑 label。
- 测试：新增 `test_pi_ext_flags_shortcuts_active_labels`（rpc_test.py）覆盖 CLI 覆盖、shortcut
  注册/调用、active tools、label 持久化；`ctest --test-dir build --output-on-failure` 12/12 通过
  （rpc 119.22s）。

## 历史状态（2026-12-27 CI 双端收敛：Linux/Windows/Debian 12 全绿）

- 远端 CI `5164434` 结果：Linux (GCC, full ctest) success；package-debian12（全量 ctest +
  deb/rpm 打包 + DEB 安装冒烟 + RPM 元数据检查）success；Windows (MSVC, portable ctest) success；
  release（非 tag）skipped。
- 按用户 m02758 要求从 `.github/workflows/ci.yml` 移除 macOS job，CI 聚焦 Linux/Windows 双端
  （Debian 12 打包 job 保留）；`docs/ci.md`、`docs/install.md`、`docs/gap-analysis.md`、`GAPS.md`
  同步说明 macOS 已移出 CI（代码保留可移植性分支但不再由 CI 验证）。
- 已修复并验证的跨平台问题：Debian 12 libcurl 7.88 无 WebSocket 时 `pi::ai::webSocketSupported()`
  检测并自动回退 SSE；Windows 链接错误 `__p__environ` 改用 `GetEnvironmentStringsA`，并适配
  路径分隔符与 `USERPROFILE` 登录缓存路径。

## 历史状态（2026-12-27 CI 跨平台修复 + Debian 12 deb/rpm 打包与发布流水线）

- 修复 macOS 可移植性：`src/runtime/src/pi_ext/pi_ext_host.cpp` 补 `<vector>`、Linux/Darwin
  分支声明；macOS 内存统计改用 `mach/sysctl`；修正 `host_statistics64` 返回值比较类型；
  以逐个 unsetenv 替代 `clearenv`。
- 修复 Windows CI：`.github/workflows/ci.yml` 去掉硬编码 `-G "Visual Studio 17 2022"`，
  使用 CMake 默认生成器 + `-A x64`；三项失败修复已提交 `cccff44`。
- `CMakeLists.txt` 增加 `PI_CPP_PACKAGE_VERSION`（默认 `0.1.0`）与 CPack（DEB/RPM/TGZ）配置，
  第三方许可文件统一装入 `share/doc/pi-cpp/licenses/`（避免同名 LICENSE 覆盖）。
- `.github/workflows/ci.yml` 重写：缓存 `build/_deps`、上传测试日志；新增 `package-debian12`
  job（Debian 12 容器全量 ctest + cpack DEB/RPM + DEB 安装冒烟 + RPM 元数据检查）；
  `vX.Y.Z` tag 触发 `release` job 上传 GitHub Release。
- 新增 `.github/workflows/real-provider.yml`：手动触发真实厂商 key 冒烟（缺 secret 自动 skip）。
- 文档同步：`docs/ci.md`、`docs/install.md`（Debian12 打包/安装与许可文件说明）。
- 验证：本地重构构建 0 warning；`cpack -G DEB` 生成 `pi-cpp_0.1.0_amd64.deb`（23MB），
  含完整无重名第三方许可；GitHub Actions 后续在 `5164434` 上 Linux/Windows/Debian 12 全部通过
  （macOS CI 随后按需求移除）。

## 历史状态（2026-12-27 quickjs 迁移 FetchContent + 上游原版）

- 新增 `cmake/quickjs.cmake`：FetchContent 拉取上游 quickjs-ng v0.16.2（codeload URL + SHA256 锁定），
  `CMakeLists.txt` 改为 include 该脚本；删除 `third_party/quickjs`（`third_party/` 约 2.3MB）。
- 移除对 pi-rust 本地 `JS_RequireModule` 的依赖：`src/runtime/src/js/js_module.cpp` 的 ESM
  `require()` 改用 `compileEsmModule` + `JS_ResolveModule` + `JS_EvalFunction` 同步求值；
  `importModule` 改用 `runPendingJobs()` 排空微任务（避免上游 `JS_LoadModule` 需要 job 时
  误跑 worker_threads 定时器导致阻塞）。
- 验证：现有 `build/` 重配重建 0 warning；`ctest` **12/12 通过**（rpc 109.53s）；
  `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` 复用 `_deps` 离线配置通过。
- 文档同步：`docs/install.md`、`docs/ci.md`、`docs/pi-extensions.md`、
  `docs/plan-quickjs-extensions.md`、`GAPS.md`、`resources/pi_ext_js/LICENSES.md`、`Done.md`。

## 历史状态（2026-12-27 真实 packages 验收 + 扩展 agent_settled + compare_rpc 采样修复）

- 真实 packages 验收（网络可用，隔离临时 agent dir，不污染用户 HOME）：
  - 真实 npm registry：`npm:pi-squeeze@0.4.5`、`npm:billion-context-pi@0.1.83`、
    `npm:pi-caveman@1.0.12` 安装成功；`packages list --json` 返回安装路径；隔离 RPC 加载 3 个
    extension 零 stderr，命令注册正常；`npm:pi-caveman` 从 1.0.11 更新到 1.0.12；remove 清理
    目录与 settings。
  - 真实 git 远端：`git:github.com/sorinirimies/pi-squeeze` clone 到
    `<agent>/git/github.com/sorinirimies/pi-squeeze`，list/update（无变更）/RPC 加载/remove 通过。
  - 发现并修复扩展事件缺口：`RpcServer::emitAgentSettled` 之前只向 RPC client 发
    `agent_settled`，未转发给扩展；现同时 `emitExtensionEvent("agent_settled", event)`；
    `tests/rpc_test.py::test_pi_ext_quickjs` 增加扩展 handler 断言（写入 `agent_settled:false`）。
- 修复 `scripts/compare_rpc.py` 采样窗口：改为后台线程读取 stdout，在全部 response 后等待
  prompt 对应 `agent_settled`（0.2s grace），不再因 0.2s 盲睡提前退出；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 25`
  输出 `OK: 6 records compared, structures match`。
- 验证基线：构建无告警；`ctest --test-dir build --output-on-failure` 12/12（rpc 118.65s）。
- 扩展 SDK 审计：已确认真实包使用的导出/上下文/事件均已覆盖（`DefaultPackageManager` 最小
  shim、`getSettingsListTheme`、`SessionManager`、registerEntryRenderer/Shortcut 等）；仍待按
  真实需求评估 `pi-durable` 持久化/extension storage 等。
- 用户发布约束（m01357）：当前只做 CMake 构建；后续上传 GitHub 仓库后，用 CI Debian 12 容器
  构建、打包 deb/rpm、测试并提交到 Release；暂不做通用预编译发布/公共 SDK 文档。

## 历史状态（2026-12-27 P1 行为边缘 + 原版 packages 复用完成）

- 已完成 P1 行为边缘：
  - 摘要/summarization 调用强制 per-request `cacheRetention=none` 并使用独立 fresh sessionId；
    branchSummary 按上游语义（无模型覆盖设置）固定使用当前 active model，并澄清文档；
  - OpenAI Completions `thinkingFormat` 全量（deepseek/zai/qwen/qwen-chat-template/chat-template/
    baseten/openrouter/together/string-thinking/openai 自定义）与 budget clamp/兼容矩阵；
  - Google GenAI/Vertex/Interactions、Azure、Cloudflare 剩余 compat 与错误分类边界；
  - 测试通过：`tests/test_ai_client.cpp`、`tests/test_core.cpp`、`tests/mock_http_test.py` 等。
- 已完成原版 pi-agent packages 复用：
  - 新增 `src/runtime/src/packages_manager.hpp/.cpp`：settings `packages` user/project 解析、
    npm/git/本地目录 source、安装位置与 trust、`PI_OFFLINE`、npm `--ignore-scripts`、资源发现与
    filter（extensions/skills/prompts/themes）、对象 filter/去重、update；
  - `RuntimeConfig.packages` 接入 config，包内 extensions/skills/prompts 注入运行时并遵守
    no-* 标志与项目 trust；
  - CLI 新增 `packages install/remove/uninstall/update/list`（`-l/--local`、`-a/--approve`、
    `-na/--no-approve`、`--json`、`--agent-dir/--cwd`），旧 `pi-package.json` 命令保留兼容；
  - `DefaultPackageManager` 从抛不支持改为最小可运行 shim（resolve/list/settings/安装/更新/本地
    资源发现），并更新 `pi_ext` 测试；
  - 新增 `tests/rpc_test.py::test_agent_packages_manager`：本地包 install→settings 相对路径→
    list→RPC 加载 extension/skill/prompt→对象 filter 关闭 skills→project `--local` trust 门控→
    remove；旧 packages/extension 测试保持通过。
- 文档同步：`docs/packages.md`、`docs/compaction.md`、`docs/project-settings.md`、
  `docs/gap-analysis.md`、`ToDo.md`、`Done.md`。
- 验证基线：构建无告警；`ctest --test-dir build --output-on-failure` 12/12；`rpc_test.py` 全绿。
- 当时仍待：真实账号/远端验收（用户仅有 DeepSeek key 且已实机通过；其他 provider 仅逻辑复刻不
  实测）；真实 npm/git 远端 packages 安装验收（已在最新状态完成）；GitHub Actions 远端首次运行
  与 Windows/macOS 实机；扩展 SDK 余项（pi-durable/extension storage 等）。

## 历史状态（2026-12-27 Provider 剩余边缘：Cloudflare/Bedrock cache/strict、Anthropic/Bedrock strict-tool 诊断）

- 已完成：
  - 共享 `src/ai/include/pi/ai/strict_tool_rejections.hpp` / `src/ai/src/strict_tool_rejections.cpp`：
    strict tool 拒绝原因分类（limits/schema_unsupported）、session 级记忆（上限 10000）、fallback
    诊断构造与 AssistantMessage 诊断追加；`constrained_sampling` 新增 provider 自定义 strict 关键字
    检查回调与 `prefersJsonSchemaStrictSampling`。
  - `AssistantMessage.diagnostics` 字段接入 agent message JSON/RPC 事件/session JSONL 持久化与恢复。
  - Anthropic Messages：prompt caching（request/PI_CACHE_RETENTION；none/short/long ttl=1h；
    system/最后工具/最后消息 cache_control；supportsCacheControlOnTools）；Anthropic 专属 strict
    关键字检查（minimum/maximum/.../format 等）与 input_schema 根字段过滤；HTTP 400 strict 拒绝
    自动非 strict 重试一次 + `anthropic_strict_tools_fallback` 诊断 + session 记忆；
    `schema_enforcement_failed` 诊断与上游一致错误文本。
  - Bedrock：cachePoint 改为消费 request.cacheRetention/provider.env/PI_CACHE_RETENTION/
    AWS_BEDROCK_FORCE_CACHE（none 禁用、long ttl ONE_HOUR）；strict tool schema
    （compat.supportsStrictMode）、toolChoice 映射、HTTP 400 strict 降级重试 +
    `bedrock_strict_tools_fallback` 诊断；HTTP 错误附加 `bedrock_response_failure` 诊断
    （status/errorCode/requestId）。
  - StreamClient：preferred strict 降级后重建请求、多轮重试保留诊断、schema enforcement 诊断挂载。
  - Cloudflare：Gateway Anthropic 路由复用 Anthropic cache/strict/session affinity；测试覆盖
    Workers Completions 与 Gateway Responses 的 strict + supportsLongCacheRetention=false 矩阵。
  - 测试：`tests/test_ai_client.cpp::testProviderRemainingEdges`、
    `testBedrockErrorAndMissingCredentials` 诊断断言；`tests/mock_http_test.py` 新增
    `/anthropic-strict`、`/anthropic-schema`、`/bedrock-strict` 路由与 Anthropic system 断言。
  - 文档：同步 `docs/auth.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- 验证：构建无告警；`ctest` 12/12；`rpc_test.py` 全绿；`compare_rpc.py` 0 diff；
  `mock_http_test.py`、`models_refresh_test.py` 通过。
- 仍待：OpenAI thinkingFormat 全量、Google/Azure/Cloudflare 其他 compat 细节、provider 错误分类
  边界；真实账号验收与 Windows/macOS 远端 CI 首次运行；复用原版 pi-agent packages、预编译发布。

## 历史状态（2026-12-27 分发/跨平台：Windows/macOS CI 与测试可移植性）

- 已完成：
  - 新增 `.github/workflows/ci.yml`：Linux（GCC + Ninja，完整 ctest）、macOS（Apple Clang +
    Homebrew curl/openssl@3/zstd，完整 ctest）、Windows（MSVC VS2022 x64 + vcpkg curl，`ctest -L
    portable` + CLI `--version`/`--help` 冒烟）。
  - CMake：MSVC 自动添加 `NOMINMAX`、`WIN32_LEAN_AND_MEAN`、`_CRT_SECURE_NO_WARNINGS` 编译定义；
    为 9 项跨平台测试添加 `portable` CTest 标签（sse/js_module/js_loop/ts_strip/js_runtime/agent/
    session/core/ai_mock_sse）。
  - 测试可移植性：新增 `tests/test_compat.hpp`（`testSetEnv`/`testUnsetEnv`，Windows 用
    `_putenv_s`）；`test_sse`/`test_core`/`test_tools`/`test_ai_client` 改用跨平台 env helper；
    `test_core` `!command` 改用 `!echo cmd-key` 兼容 `/bin/sh` 与 `cmd.exe`。
  - 源码可移植性：`mcp_cli.cpp` Windows 输入等待改用 `std::this_thread::sleep_for` 替代未声明的
    `Sleep`；`mcp.cpp` 显式包含 `<cstdio>` 以支持 MSVC `_popen`。
  - 文档：新增 `docs/ci.md`（矩阵、labels、平台限制与本地复现），同步 `docs/install.md`、
    `GAPS.md`、`ToDo.md`、`Done.md`。
- 验证：Linux 构建无告警；`ctest --test-dir build --output-on-failure` 12/12；`ctest -L portable`
  9/9；`rpc_test.py` 全绿；`compare_rpc.py` 0 diff；`mock_http_test.py`、`models_refresh_test.py`
  通过。GitHub Actions 远端尚未实际触发（本机无 Windows/macOS 环境），首次推送后需观察三平台结果。
- 仍待：provider 剩余边缘（Cloudflare/Bedrock cache/strict、Anthropic/Bedrock strict-tool fallback
  诊断等）；Windows/macOS 实机验收与远端 CI 首次运行结果；预编译发布/自研 packages 远程能力。

## 历史状态（2026-12-27 RPC 斜杠命令 `/share` / `/bug` / `/trust` 分发）

- 已完成：
  - RPC `prompt` 内建斜杠命令新增 `/share`、`/bug`、`/trust`，响应均为 `command:"prompt"`、
    `data.disposition:"handled"`。
  - `/share [--gist] [--output <file>|-o <file>]`：复用 `shareSessionStore`（与 RPC `share_session`
    共用 `shareCurrentSession` 检查无会话/运行中/导出失败），返回 `path`、可选 `url`、`sessionId`；
    参数错误返回 `Usage: /share [--gist] [--output <file>]`。
  - `/bug [message] [--json] [--output <file>|-o <file>]`：复用 `buildBugReport` 生成本地脱敏
    报告（不上传）；默认输出 cwd `pi-cpp-bug-report-<ms>.md/.json`，返回 `path`/`format`/`bytes`；
    参数错误返回 Usage。
  - `/trust`：复用 `get_trust_status` 数据构造（重构为共享 `buildTrustStatusJson`），返回
    `cwd/projectTrusted/hasTrustRequiringProjectResources/savedDecision/options`，只读；持久化写入
    仍由 RPC `set_project_trust` 或 TUI 选择器完成。
  - `/help` 命令列表与说明补入 `share`/`bug`/`trust`。
  - 测试：`tests/rpc_test.py::test_builtin_slash_commands` 覆盖 `/share` 导出内容/路径/错误参数、
    `/bug --json --output` 报告字段与脱敏/错误参数、`/trust` 状态与错误参数、`/help` 新命令。
  - 文档：同步 `docs/slash-commands.md`、`docs/ecosystem-cli.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- 验证：构建无告警；完整 `ctest` 12/12；`rpc_test.py` 全绿；`compare_rpc.py` 0 diff；
  `mock_http_test.py`、`models_refresh_test.py` 通过；`smoke_pi_examples.py --runtime quickjs`
  70/70 event_errors=0。
- 仍待：按用户路线转入分发/跨平台（Windows/macOS CI），随后 provider 剩余边缘（Cloudflare/Bedrock
  cache/strict、Anthropic/Bedrock strict-tool fallback 诊断等）。TUI Markdown 表格/链接/斜体与
  选择器搜索按用户决定不做。

## 历史状态（2026-12-27 P0-7 MCP 收尾：CIMD、step-up、外部登录重连、removeServer 清理、结构化 list）

- 已完成：
  - OAuth CIMD：`auto`/`cimd`/`dcr` 客户端选择；pi.dev 元数据文档（`/oauth/client.json` 或按
    server URL SHA-256 前 9 字节 base64url 的 `<callbackId>/client.json` 与
    `/callback/<callbackId>` 回调路径）；RFC 9207 `iss` 场景复用 base 文档/回调；CIMD 不落盘
    `clientInformation`，refresh 用文档 URL 作为 client_id；服务器不支持时给出精确错误。
  - Step-up scope：401/403 `insufficient_scope` 保留 tokens/pending state，写入 `lastChallenge`；
    `pi mcp login` 跳过 refresh，请求 scope 合并已授予 scope + challenge scope，成功后写回合并
    scope 并清除 challenge；刷新/登录错误路径与状态保存保持兼容。
  - 外部登录自动重连：session 每轮 prompt 前 `syncMcpTools()` 调用 `McpHost::reconnectSignedIn()`，
    检测 `mcp-auth.json` 变化后重连 `needs-auth` 活动连接与启动失败的 server，并把新 MCP 工具同步到
    Agent；连接失败状态纳入 `get_mcp_status`（state/error/authRequired/challenge）。
  - `McpHost` 生命周期：连接改为 `shared_ptr` 安全持有；`removeServer` 按规范化前缀清理工具、
    连接、状态、lazy/failed/cache 与 resource/prompt/lazy meta 工具；reserved 工具名不被覆盖，
    MCP 工具冲突自动 hash；运行时 extension `mcp.register`/`mcp.unregister` 同步 Agent 工具表。
  - CLI `mcp list [--json]` 主动连接并输出结构化 `{servers, errors, note?}`（scope/source/
    override/enabled/exposure/transport/state/tools/toolExposure/resources/error/authProvider 等），
    任一启用 server 未连接退出码 1。
  - 测试：`tests/rpc_test.py::test_mcp_p0_7` 覆盖 CIMD server-specific/iss/refresh/不支持错误、
    session `insufficient_scope` step-up + 外部 login + 同 session 自动重连、启动 needs-auth 外部
    登录重连、removeServer resource 清理与 reserved 冲突；更新 mcp list 相关用例。
- 验证：构建无告警；`ctest` 12/12；`rpc_test.py` 全过；`compare_rpc.py` 0 diff；`mock_http_test.py`
  通过；`models_refresh_test.py` 通过；`smoke_pi_examples.py --runtime quickjs` 70/70 event_errors=0。
- 仍待：TUI 可交付增强（Markdown 表格/链接/斜体、选择器搜索、RPC `/share`/`/bug`/`/trust`）、
  分发/跨平台（Windows/macOS CI、自研 packages 远程来源、预编译发布、公共 SDK 文档）；provider
  剩余边缘（Cloudflare/Bedrock cache/strict、Anthropic/Bedrock strict-tool fallback 诊断等）。

## 历史状态（2026-12-26 P0-5 第三批：grammar/cache_control 全矩阵、Google server-side tools、错误分类）

- 已完成：
  - 新增 `src/ai/src/constrained_sampling.cpp`：strict JSON schema 生成/校验（required 化、
    additionalProperties=false、anyOf null 包装、拒绝不支持关键字）、`json_schema` strict
    prefer/require 解析、grammar constrainedSampling（openai_lark/openai_regex + 单 required
    string 属性推断）、grammar input JSON 流式拼接与 64 码点 prompt cache key 截断。
  - OpenAI Completions：grammar custom tools（请求转换/流式 custom.input -> 参数 JSON 增量/
    历史 custom 回放）；strict schema 转换与 prefer 回退/require 报错；Anthropic 风格
    `cache_control`（system/最后工具/最后对话消息，long 时 ttl=1h；none 省略）；
    `prompt_cache_key`/`prompt_cache_retention`/`prompt_cache_options`、`supportsStore`/
    `supportsUsageInStreaming`、session affinity openai/openai-nosession/openrouter 全矩阵；
    reasoning effort 默认检测矩阵。
  - OpenAI Responses / Codex / Azure Responses：grammar custom tools（custom_tool_call /
    custom_tool_call_output 回放、custom_tool_call_input.delta/done 流式）；strict schema；
    prompt cache key/retention/explicit options（ttl 30m / mode explicit）；session affinity 矩阵。
  - Google GenAI/Vertex：Gemini 3+（或 compat.supportsStrictMode）VALIDATED function calling、
    strict schema、toolChoice->functionCallingConfig 映射、parametersJsonSchema 递归 const->enum；
    流式 executableCode/codeExecutionResult 转为可见 fenced code/output 文本。
  - Google Interactions：服务端工具步骤（google_search*/code_execution*/url_context*/server_tool*）
    转文本输出；错误分类返回 final 标记，429 allowance/not-on-plan 不重试（per-minute 仍重试），
    `shouldSkipHttpRetry` 接入 stream_client 重试循环。
  - 错误分类边缘：socket 错误码匹配排除下划线标识符（如 `ERR_EPIPE_ID`）；overflow
    `request_too_large` 改手工边界匹配修复 std::regex lookbehind 失效。
  - 测试：`tests/test_ai_client.cpp::testP05Matrix` 覆盖上述请求/回放/流式/错误分类路径。
- 验证：构建无告警；完整 `ctest` 12/12（含 ai_mock_sse 与 rpc）；`mock_http_test.py` 通过；`compare_rpc.py` 6 records match。
- 当时仍待：P0-7 MCP 收尾（已在后续批次完成）、TUI 可交付增强、分发/跨平台；provider 剩余边缘
  （Cloudflare/Bedrock cache/strict、Anthropic/Bedrock strict-tool fallback 诊断、OpenAI/Azure/
  Google 其他细节）。

## 历史状态（2026-12-26 P0-5 第二批：剩余 OAuth flows）

- 已完成：
  - OAuth flows 补齐到 10 个：新增 `openrouter`（PKCE + 永久 API key 交换 + 回调/手动输入）、
    `kimi-coding`（device authorization + token 轮询 + refresh 429/5xx 重试）、`meta`（device
    + muse-code key mint、refresh 重新 mint、401/action_url 错误）、`xai`（device flow、https
    verification URI 校验、refresh 保留旧 refresh_token）、`radius`（gateway discovery、browser
    PKCE/device-code、gateway origin 校验；支持自定义 gateway baseUrl）。
  - OAuthFlow 支持上下文：`OAuthLoginInteraction.providerBaseUrl`、`OAuthFlow.refreshWithBaseUrl`/
    `applyAuthWithBaseUrl`、`ResolveOptions.configuredBaseUrl`；`auth.cpp` 接受仅提供 context
    refresh/applyAuth 的 flow（Radius）。
  - 测试：`tests/rpc_test.py::test_extra_oauth_flows` 覆盖 5 个 flow 的登录/刷新/错误路径与
    AuthStore 交互；`auth.md` 同步端点覆盖变量。
- 仍待：OpenAI grammar tools/cache_control 全矩阵、Google server-side tools、P0-7 MCP 收尾、
  TUI 可交付增强、分发/跨平台。

## 历史状态（2026-12-26 P0-5 第一批：provider compat 边缘）

- 已完成：
  - Anthropic OAuth Claude Code 工具名 casing：`read`/`todowrite` 等按大小写不敏感映射为 `Read`/`TodoWrite`，响应 `tool_use` 按请求工具表回写原工具名；非 OAuth 保持原样；`compat.claudeCodeToolNames=false` 可关闭；支持 `constrainedSampling` -> strict（`supportsStrictTools`）。
  - Codex Responses SSE 请求体 zstd 压缩：可选探测系统 libzstd（`PI_CPP_HAS_ZSTD`），发送 `Content-Encoding: zstd`；无 zstd 时回退明文；WebSocket 保持未压缩；`tests/mock_http_test.py` 用 libzstd 解压校验请求体。
  - Google Interactions `tool_choice`（`generation_config.tool_choice`）与 `minimal` thinking 级别钳制到 `low`（无显式 thinkingLevelMap 时）。
  - Mistral `compat.supportsStrictMode` + `constrainedSampling` strict 工具；`tool_choice` 透传/函数形式。
  - OpenAI Completions `tool_choice`、`constrainedSampling` strict 字段（有 constrainedSampling 时）、`compat.supportsPromptCacheKey` -> `prompt_cache_key`；`ToolDefinition` 新增 `constrainedSampling` 并在 RPC tool 解析/序列化中透传；`StreamRequest.toolChoice` 支持 RPC options 透传。
  - 新增 `tests/test_ai_client.cpp::testProviderCompatMatrix` 覆盖上述行为。
- 当时仍待：剩余 OAuth flows、OpenAI grammar tools/cache_control 全矩阵、Google server-side tools、P0-7 MCP 收尾、TUI 可交付增强、分发/跨平台（剩余 OAuth 已在第二批补齐）。

## 最新状态（2026-12-26 P0-3/P0-4 批次）

- 本轮已完成 **P0-3/P0-4 扩展事件/压缩/重试/校验边缘**：
  - 扩展事件：`message_end` 同步替换（Agent hook + JS 同角色校验，状态/事件/session 同步）；
    `turn_end` boundary（entries 草稿 `custom`/`custom_message`/`context_edit`/`compaction`、
    context preview、`continue` 继续 agent run）；`provider_stream_event`；`user_bash` `{result}`
    替换与 custom `operations` 执行（流式 `onData`、取消、fail-closed）；`ui_prompt_start/end`
    （select/confirm/input/editor）；
    `resources_discover` 启动/重载同步消费 skillPaths/promptPaths 并重新加载资源。
  - Compaction：`session_before_compact` 自定义 `firstKeptEntryId`/`tokensBefore` 生效；
    `session_compact_failed`（cancel/abort/error/fromExtension）；手动 compact 移入后台线程并支持
    `abort`/shutdown join；摘要调用复用 retry 配置发出 `summarization_retry_scheduled`/
    `summarization_retry_attempt_start`/`summarization_retry_finished`。
  - Tool/Schema：`tool_search` 加载结果持久化到 session custom entry `pi.tool-search-loaded`，启动/
    重载恢复并清理未加载 deferred 工具；JSON Schema 增加 `propertyNames`、`dependentRequired`、
    `dependentSchemas`、`dependencies`、`contains`/`minContains`/`maxContains`。
  - 测试：`rpc_test.py` 新增 `test_p0_extension_semantics`、`test_p0_summarization_retry`、
    `test_p0_manual_compact_abort`、tool_search 持久化重开验收；`test_core.cpp` 扩充 schema 关键字断言。
- 基线全绿：构建无告警、`ctest` 12/12、`rpc_test.py` 全过、`compare_rpc.py` 6 records match、
  `mock_http_test.py` 通过、`models_refresh_test.py` 通过、`smoke_pi_examples.py --runtime quickjs`
  70/70 event_errors=0、`audit_pi_ext_exports.py` 1161 文件 0 missing。
- 下一步：继续路线剩余项（真实 key 实机验收、P0-5 provider compat 矩阵、P0-7 MCP 收尾、TUI 可交付增强、
  分发/跨平台；真实环境允许时执行 `real_provider_e2e.py` 与 live 目录刷新）。
- 后续补充（扩展 SDK 余项）：已补齐 `pi-coding-agent` 缺失 SDK helpers 导出与 `appendUsage`
  （session migrations/context/source-info/auth/trust/local bash、SessionStore.appendUsage + 宿主桥/
  local AgentSession），测试覆盖 `pi_ext_host` shim 与 RPC appendUsage 统计。
- 扩展 SDK 余项第二批已完成：extension storage/packages API（SettingsManager 包设置与 trust gating、
  DefaultPackageManager resolve/onMissing/update 检查）、`pi-durable` 文件持久化与
  configure/Harness/storage/registry/transcript/signal 原语、`createMcpExtension` resources 3 工具与
  `/mcp` 状态/重连/启停/exposure/配置回写管理器、codemode 扩展 JS 执行（注入工具/模型/搜索 API 与
  嵌套调用）；`tests/test_pi_ext_host.cpp` 新增 14 项断言覆盖。
- 扩展 SDK/宿主层后续批次已完成（2026-12-28）：
  - SQLite 3.50.4 amalgamation 静态库（`cmake/sqlite.cmake` + `pi_sqlite3`）、宿主 `SqliteBridge` 与
    `node:sqlite` shim；`pi-durable` `storage/sqlite`（schema v3 迁移）、`storage/memory`、`storage/jsonl`
    与 `.node` 入口及别名均已落地；
  - 工具元数据透传（`promptSnippet`/`promptGuidelines`/`outputSchema`/`namespace`/`exposure`/
    `defaultActive`/`reachesTools`）与 `tools.execute` 完整校验 + before/after hooks；
  - `createCodemodeExtension` 改为独立 worker 线程/QuickJS 运行时执行（硬超时、内存上限、宿主工具桥）。
  - pi-durable 存储/调度后续已完成：内部完整 Storage 核心、IndexedDB/Store 适配、
    memory/jsonl/sqlite 统一绑定、defineTask/defineSignal/SubmissionSettled、Harness 复杂任务调度
    （phases/checkpoint、waiting/join policy、sleeping/signal、abort、重试/重启、任务图）。
  - 复杂 package 依赖解析增强已完成：temporary/builtin/offline/autoload delta、npm/git 批量更新与缺失依赖修复、
    update 匹配与 no-match 建议、installFailures 收集；`tests/test_pi_ext_host.cpp` `p0_extra` 扩至 52 项。
  - Node 后端嵌套 `ctx.executeTool` 已通过异步宿主桥支持。
  - runToolCall 边缘、pi-durable 调度器状态机/信号/文档 delta 边缘与 package pinned/临时 git 断言已补齐；
    `p0_extra` 扩至 65 项，验证见 Done.md 2026-12-30。

## 历史状态（2026-12-26 P0-1/P0-2 批次）

- 本轮已完成 **P0-1 模型目录 + P0-2 真实 provider 验收脚本**：内嵌 pi-ai 1.11.0 完整目录
  （44 provider / 1964 模型，生成脚本 `scripts/generate_builtin_catalog.py`）；未配置凭据的内置
  provider 不进入可用列表；`models.json` 支持 provider baseUrl/compat/headers 叠加与完整
  `modelOverrides`/`imageModelOverrides`/`classifierModelOverrides` 深度合并；`models-store.json`
  按 Last-Modified/ETag 叠加/缓存，`pi-cpp update models` 内置 pi.dev 网络刷新（保留自定义
  `PI_MODELS_UPDATE_COMMAND` 覆盖），支持 GitHub Copilot 账户模型过滤与 OpenRouter `/models/user`
  个性化；`StreamClient` 实现 provider 级重试/`Retry-After`/`Retry-After-Ms`/HTTP date/超限快速失败
  并接入 `retry.provider.*`；新增 `scripts/real_provider_e2e.py`（真实 key 缺失自动跳过）与
  `tests/models_refresh_test.py`、`testProviderRetry`、`testModelCatalogAndOverrides`。
- 基线全绿：构建无告警、`ctest` **12/12**、`rpc_test.py` 全过、`compare_rpc.py` 6 records match、
  `mock_http_test.py` 通过、`models_refresh_test.py` 通过、`smoke_pi_examples.py --runtime quickjs`
  70/70 event_errors=0、`audit_pi_ext_exports.py` 1161 文件 0 missing。
- 已完成能力摘要：Codex Responses WebSocket transport（`sse`/`websocket`/`websocket-cached`/`auto`）、
  统一 identity UA/attribution、`runToolCall`/schema 校验精度、TUI `/settings` 编辑/Ctrl+R 前缀/
  启动 trust 自动询问/Kitty+iTerm2 图片/括号粘贴/鼠标滚轮/PageUp/PageDown、Azure Entra ID/Managed Identity、
  MCP dynamic list_changed/自动重连/prompts/sampling/elicitation/lazy+cache、pi-agent/pi-coding-agent
  SDK 运行链路与真流式宿主桥。
- 当前剩余（按路线）：用真实 key 执行 `real_provider_e2e.py` 及 live pi.dev 刷新验收；P0-3/P0-4
  （扩展事件剩余、custom compact 字段、tool_search 持久化、摘要 abort/重试事件、JSON Schema 边缘）；
  MCP CIMD/step-up/外部登录重连/removeServer 清理/结构化 list；TUI Markdown/选择器搜索/RPC
  `/share|/bug|/trust`；Node 后端 Windows/tls.connect/worker/HTTP chunked/`sharp` 依赖；
  provider compat 边缘（zstd、cache_control、grammar/strict）；跨平台实机/CI、预编译发布、
  公共 SDK 文档。

## 当前状态（已完成）

- Phase 0/1/2/3/4 全部完成；Phase 5 TUI 完成最小可用 + 第一轮完善（选择器/Markdown/多行/滚动/stderr）。
- Provider/协议：OpenAI Completions/Responses/Codex、Anthropic、Google GenAI/Vertex(ADC/API key)、
  Bedrock ConverseStream（完整 AWS 凭据链）、Azure Responses/Completions、Mistral、Cloudflare、
  llama.cpp 动态目录、Google Interactions、图像生成/分类库 API。
- OAuth：`pi auth` CLI、auth.json 兼容、PKCE/device code/callback、ChatGPT/Codex、Anthropic、
  Google AI Ultra（DPoP）、GitHub Copilot、OpenRouter、Kimi Code、Meta、xAI、Radius Gateway；
  MCP OAuth（DCR/PKCE/refresh/401 重试）。
- Agent/会话：自动重试、LLM 压缩/overflow/branch summary 基础设施、工具 schema 校验与过滤、
  `-c/-r/--fork/@path`、`/reload`、内建 slash 命令、run limits（`--max-turns/--max-cost`）与
  `--output-schema`、session import、prompt history 持久化（1000 条去重）。
- 工具：read（图片 resize/EXIF/格式转换）、write、edit（fuzzy/diff/patch）、bash（WSL/Git Bash）、
  grep/find（mtgrep/fnd 原生后端 + fallback）、ls、tool_search/deferred exposure；
  PowerShell 按用户要求不做（Windows 用 WSL/Git Bash）。
- MCP：stdio + Streamable HTTP、resources/templates/read、项目配置与 trust、`pi mcp` CLI、
  OAuth（DCR/预注册/refresh/401）、动态 tools/list_changed 刷新、自动重连、lazy 延迟连接与
  mcp-cache.json、prompts/sampling/elicitation；无 CIMD/session 内 step-up scope。
- Native packages：`pi-package.json`、本地目录/归档（zip/tar/tar.gz）、user/project 作用域、
  冲突 user 优先并诊断、trust、`pi packages` CLI、extensions CLI、doctor/reload/completion 集成；
  `examples/packages/` 含 billion-context / pi-caveman / pi-squeeze 测试夹具。
- 扩展宿主（**M0–M5 主体已完成，方案见 `docs/plan-quickjs-extensions.md`**）：内嵌 QuickJS
  （quickjs-ng）兼容 pi-agent TS/JS 扩展，旧可执行扩展协议已归档到 `tmp/废弃自研协议/`；
  M2-B 高级 op、M2-C 行式渲染/custom UI、Node 后端与默认 `auto`（QuickJS 优先、加载失败整组
  回退系统 Node）均已落地；剩余限制见 `docs/pi-extensions.md` §7。
- 生态 CLI：sessions(list/rm/prune)、stats、doctor、completion、--export HTML/Markdown/JSONL。
- 项目配置：`.pi/settings.json` / `.pi-cpp/settings.json` 合并、trust、worktree context shadow、
  大部分 settings keys、`/reload`。
- 项目 trust 统一门控：项目 extensions（`.pi-cpp`/`.pi`）、skills/prompts（`.pi`/`.pi-cpp` 与祖先
  `.agents/skills`）、native packages、settings/SYSTEM/APPEND/MCP 未信任时跳过并输出 stderr 诊断；
  上下文文件按上游 pi 1.11 行为不门控；TUI `/trust` 保存决定，启动期在未信任+存在敏感资源+无已保存
  决定时自动弹出 Project Trust 选择器。
- 图片/分类接入：RPC `generate_images`/`classify` 与 Agent 工具 `generate_images`/`classify`
  （仅当配置对应类型模型时注册），`media_tools.{hpp,cpp}`；`docs/media-tools.md`、
  `test_media_rpc_and_tools`。
- TUI：`src/runtime/src/tui.{hpp,cpp}` 桥接 `--mode rpc` 子进程，流式消息/工具/错误/状态、
  输入历史、Tab slash 补全、内建/扩展 slash、扩展 UI confirm/select/input/editor/notify/
  setStatus/setWidget/setEditorText、Esc/Ctrl-C abort/退出；FTXUI vendored 并链接。
  已完善：`/model`/`/thinking` 选择器、`/resume`/`/session`、`/tree` 树视图（切换 leaf 与
  branch summary 选择/自定义指令）、Markdown 基础渲染、多行输入（Ctrl+J/Shift+Enter）、
  图片/分类器展示（base64→RGBA 缩略图 Unicode 半块 `▀` truecolor + `classify` 格式化答案，
  `terminal.showImages`/`imageWidthCells`）、`/share`（当前会话 HTML/`--gist`）、`/bug`
  （本地脱敏报告）、`/trust` 交互保存 trust 决定、`/settings`、`/mcp`、`/copy`（OSC52）、
  `/export`、`/fork`、`/clone`、`/logout`、`/login`（provider 选择/OAuth/API key 完整交互）、
  Ctrl+R 历史选择器（支持前缀过滤）、`/settings` 可编辑菜单（经 `update_settings` 原子持久化）、
  启动期 trust 自动询问、Kitty/iTerm2/半块图片协议、bracket paste/鼠标滚轮/PageUp/PageDown、
  stderr `stderr:` 通知、对话区自动滚动；`docs/tui.md`。
- 斜杠/生态/工具细节：RPC 内建 `/export`（html/md/jsonl）、`/mcp`、`/settings`、`/copy`、
  `/logout`、RPC `/login` 指引（TUI `/login` 本地完整交互）；TUI 本地 `/share`/`/bug`/`/trust`；
  `get_mcp_status`、`switch_leaf`、`get_ui_settings`、`share_session`、`get_trust_status`、
  `set_project_trust`；`pi mcp list --json`；
  `pi-cpp usage`（本地用量）、`share`（本地 HTML + `--gist` 调 `gh`）、`bug`（脱敏本地报告）、
  `update`（self/models/packages 配置命令）与 CMake install + `scripts/install.sh`
  （`docs/install.md`）；JSON Schema 新增 `if/then/else`、`not`、`default`、`format`、
  `patternProperties`，`bash` 增加结构化 `structuredContent`。
- **QuickJS 扩展运行时 M0–M5 主体已完成（2026-12-25 起持续补全）**：M5：M2-C 渲染/custom UI + Node 后端；
  examples 70/70 加载通过（QuickJS/Node，event_errors=0）、QuickJS bytecode 缓存、M2-B 余项、M3-B 部分、
  Node 后端无扩展名 TS 解析与 TS transform；pi-agent-core/pi-coding-agent/pi-ai/pi-tui/pi-durable 兼容
  shim 运行语义与宿主 sdk.streamStart/Continue 真流式桥接；静态导出审计脚本；TUI 深度功能明确不做；
- **QuickJS M5 后续 2 已完成（2026-12-25）**：`scripts/smoke_pi_npm.py` 真实 npm 抽样（12 包：
  QuickJS 2 loaded/7 load_failed/1 install_failed/1 no_extension/1 skipped_heavy；Node 5 loaded/
  5 load_failed/1 no_extension/1 skipped_heavy）；QuickJS `node:net`、`node:http`/`https` 服务端、
  `node:worker_threads`、`node:dns`、`node:tls` 服务端、domain/trace_events/inspector 最小实现；
  virtualModel 路由、扩展 MCP 实际连接、`session_before_switch/fork/tree/compact` 取消与自定义
  compaction、`session_compact` 事件；测试 `test_pi_ext_net_worker` + `test_pi_ext_m2b_remaining`；
  剩余：npm 抽样兼容缺口（crypto createSign、CJS 命名导出、createRequire、TS parameter
  properties/runtime namespace）已在 P1 定向修复；QuickJS 兼容层已按用户决策冻结扩张，
  剩余未支持模块（dgram/http2/repl/wasi/cluster/WebAssembly）等由系统 Node 兜底（`node:sqlite` 已补 shim）；
  Node 后端 Windows、HTTP chunked/keep-alive、tls.connect、worker 完整语义未做；补充：P1 后
  定向复测 rpiv-ask-user-question/ponytail/context-mode 已 loaded，pi-web-access/pi-claude-bridge
  仍需系统 Node 兜底；
- **QuickJS 扩展运行时 M0–M4 已完成（2026-12-25）**：M4：旧协议归档到 `tmp/废弃自研协议/`，`extensions` CLI 重写，M2-B 高级 op 接入（详见 `Done.md`）。
- **QuickJS 扩展运行时 M0 已完成（2026-12-25）**：quickjs-ng vendored 到 `third_party/quickjs`
  （CMake EXCLUDE_FROM_ALL，静态库目标 `qjs`）；`pi-cpp-js` 目标与
  `src/runtime/src/js/js_runtime.{hpp,cpp}` RAII 封装（JsValue/JsRuntime、pi::ai::Json ⇄ JSValue、
  异常/中断/内存限制、runPendingJobs、setTimeout/clearTimeout/runUntilIdle、eval/evalModule）；
  `tests/test_js_runtime.cpp`（ctest `js_runtime`）覆盖 eval/JSON 往返/RAII/promise/timer/
  异常/中断/内存限制/循环引用/析构。
- **QuickJS 扩展运行时 M1 已完成（2026-12-25）**：`third_party/ts-strip/` C++17 TS 类型剥离库
  （规则单测 + 10 个 pi 1.11 真实 TS 差分语料 `tests/fixtures/ts-strip/`）；
  `js_ts_transpile.{hpp,cpp}` 内容寻址磁盘缓存；`js_module.{hpp,cpp}`（ESM/CJS/JSON/虚拟模块、
  相对/扩展/node_modules/package exports 解析、require-ESM、缓存/循环依赖、top-level await）；
  `js_loop.{hpp,cpp}`（事件循环线程、post/runSync/callSync、timer/job 泵、PromiseResolver 异步回填、
  线程安全 interrupt、error handler）；新增 ctest `ts_strip`/`js_module`/`js_loop`，共 11 项。
  限制：Node 内建 M3；无 bytecode 缓存/import attributes/CJS 命名导出探测/TS paths。
- **QuickJS 扩展运行时 M2（M2-A MVP；后续 M2-B 于 M4 补齐核心，2026-12-25）**：
  `src/runtime/src/pi_ext/pi_ext_host.{hpp,cpp}`（发现/清单/trust 门控/排除、`Core` op 分发、
  `ExtTool`、命令/事件/UI 桥、Node fs/process/os/crypto/child_process ops）、
  `pi_ext_virtual_modules.{hpp,cpp}`（bootstrap、typebox(+value/compile)、
  pi-coding-agent/pi-ai/pi-agent-core/pi-tui 与别名、Node 内建最小集
  process/Buffer/timers/fs+promises/path/os/events/util/url/assert/child_process/crypto）；
  `rpc.cpp` 接入（M4 起旧宿主已归档移除，仅保留 `PiExtHost`；tools/exposures/commands/
  events/UI/get_commands/extensionCount、`--no-extensions`、reload 顺序）；测试
  `test_pi_ext_host.cpp`（ctest `pi_ext`）+ `rpc_test.py::test_pi_ext_quickjs` 真实 TS 扩展
  端到端；文档 `docs/pi-extensions.md`。M4 已补齐 M2-B 核心（会话快照/桥接/session API/
  tool_call/tool_result/input/provider 钩子/嵌套工具/prepareArguments/wrapToolDefinition/
  flags/provider 注册记录）与 M3（Node 内建 M3-A）；M5 已补 M2-C 行式渲染/custom UI 与
  Node 后端；剩余限制见 `docs/pi-extensions.md` §7。
- 永久边界：不做 themes、ACP、native 扩展协议（pi-rust native-protocol.md，`pi.native` 仅输出不支持诊断）；package 复用原版 pi-agent 扩展包（自研 `pi-package.json` 已废弃，见 `docs/packages.md`）。

## 当前进度（2026-12-26）

无进行中的代码任务；工作区处于可验收基线（构建无告警、`ctest` **12/12**、`rpc_test.py` 全过、
`compare_rpc.py` 6 records match、examples QuickJS 70/70、4 个定向 npm 包复测 stderr 为空）。

### 已完成的里程碑

- **P0 pi-coding-agent SDK 空实现/占位与真流式（2026-12-26）**：宿主桥
  `sdk.streamStart/poll/abort/dispose` + `pi-ai`/`pi-ai/compat` 流式 `stream/complete`；skills 加载/
  format/parse；compaction 全套最小运行语义；`createToolSearchExtension` 可用、`createCodemodeExtension`
  明确抛不支持、`createMcpExtension`/`loadMcpConfig` 最小注册；`ProjectTrustStore` 持久化；
  `DefaultPackageManager.resolve` 明确抛不支持；`AgentSession.compact`/`bindExtensions`/
  `extensionFactories`/`reload`；测试 `p0` 39 项 + rpc `/streamcmd`/`/abortcmd`。
- **P2 精度收口（2026-12-26）**：`StreamClient::RequestHooks`（beforeSend/onHeaders）；宿主
  `sdk.streamContinue` 让 `onPayload` 在真实发送前等待 JS 改写请求体、`onResponse` 在响应头到达时
  回调 JS；`StreamRequest` 新增 samplingParams/cacheRetention/metadata/timeoutMs 并在 OpenAI
  completions/responses/codex 与 Anthropic 适配器消费；`pi-ai/api/simple-options` 补齐
  clampMaxTokensToContext/resolveSamplingParams/buildBaseOptions/clampReasoning/thinkingBudgetForLevel/
  adjustMaxTokensForThinking 等真实实现；RPC `/hookcmd` 端到端验证 payload 改写、samplingParams 与
  response 状态/头。WebSocket transport/UA identity/工具循环精度已在后续 P2 剩余批次补齐。
- **pi-coding-agent SDK 运行链路（2026-12-26）**：新增 host bridge `sdk.streamSimple`（按
  宿主 registry 解析 provider/model、组装 StreamRequest/工具、调用 StreamClient 并返回
  assistantMessage JSON），`pi_ext_host` 白名单放行；`ModelRuntime` 基于宿主模型快照提供
  getModels/getModel/getProvider(s)/stream/streamSimple/complete；`SessionManager` 支持内存与
  JSONL 持久化/分支/树/entries 追加；`AgentSession` 基于 `pi-agent-core` Agent 提供
  subscribe/prompt/steer/followUp/abort/waitForIdle/setModel/setThinkingLevel/tools/compact/
  bindExtensions；`createAgentSession` 组装会话；`DefaultResourceLoader`/`SettingsManager` 补
  常用配置访问器；`createReadTool` 等内建工具工厂改为经宿主 `tools.listAll`/`tools.execute`
  的可执行工具。测试：`test_pi_ext_host` 的 `sdk_session` + `rpc_test.py` `/sesscmd` 端到端验证
  MockServer 返回 `SESS:pong:true`。
- **pi-agent-core 运行语义（2026-12-26）**：`Agent` 从空类升级为完整状态机/事件循环（subscribe、
  steering/followUp 队列、prompt/continue/abort/waitForIdle/reset、convertToLlm/transformContext、
  prepareRequest/prepareNextTurn/finishTurn、before/afterToolCall、顺序/并行工具执行、toolCall/
  toolResult 消息与错误语义）；补 `runAgentLoop`/`runAgentLoopContinue`/`agentLoop`/`agentLoopContinue`/
  `runToolCall`/`streamProxy`/`DEFAULT_AGENT_IDENTITY`/`getDefaultStreamFn`；`AgentHarness` 支持
  on/subscribe/getModel/setModel/getTools/setTools/toolContext/followUp/steer，`InMemorySessionRepo`
  支持内存 session 创建/entries；新增 pi_ext 断言覆盖 Agent 事件/工具循环与 Harness hooks。
- **基础能力**：TUI 主流程与留尾批次 1（5 项）、内置斜杠命令、RPC/TUI 桥接、会话/树/分支摘要、
  项目 trust、packages、媒体工具、provider/模型、MCP、run limits、JSON Schema、安装/发布脚本等。
- **QuickJS 扩展运行时**：M0–M5 主体与 M2-B 余项、M3-B 网络/worker、运行时默认 `auto`
  （QuickJS 优先，加载失败整组回退系统 Node）；旧可执行扩展协议已归档。
- **Node API 补全（按真实扩展需要分批）**：原版 `punycode@2.3.1` / `minimatch@11.0.27` vendored；
  `fs`（glob/cp/watch/realpath/Stats）、`path.win32`、`util`（parseArgs/styleText/MIME/debuglog）、
  `child_process`（真实交互式 POSIX `spawn`）、`stream`、`zlib`、`readline/promises`、
  `crypto.hkdf`/基础 `webcrypto.subtle`、`module.createRequire().resolve`、`console.Console`、
  `perf_hooks` histogram、最小 `node:test`；bootstrap 补 Event/EventTarget/Web Streams/`structuredClone`。
- **真实扩展兼容**：
  - `pi-mcp-adapter` 完整 MCP 链路已跑通（stdio/HTTP mock 握手、metadata cache、mock model 驱动
    `mcp` proxy tool `tools/call` 返回 `echo:mcp-hi`）；
  - 修复 `registerFlag` 默认值、`setTimeout(...).unref()`、真实交互式 `spawn`；
  - ts-strip 修复多级泛型/多行箭头/对象泛型方法/私有字段/换行前非空断言/as/satisfies 链/
    模板表达式正则引号与嵌套模板；
  - pi-ai / pi-coding-agent / pi-tui shim 补 `contentText`/`getDeclaredTools`/`renderSystemMessageUpdate`/
    `Theme`/`buildSessionProjection`/`estimateTokens`/`shouldCompact`/`parseArgs`/`parseSessionEntries`/
    `formatDimensionNote`/`TuiAltScreen`/`TuiMainScreen` 等；新增最小 `@earendil-works/pi-durable`。
- **npm 抽样**：28 个候选（2 个 metadata 超时，实际 sampling 26）：首轮 QuickJS loaded 11、
  `no_extension` 1、`skipped_heavy` 1、`install_failed` 13；另有 4 个定向包复测 loaded。P0 重跑 13 个
  超时包后 **12 个加载成功**（pi-intercom、pi-background-tasks、@tintinweb/pi-subagents、pi-mcp-extension、
  pi-schedule-prompt、@howaboua/pi-better-skills-tool、pi-lens 4.9.0、@piewf/pi-ext-roles、
  @langchain/langsmith-pi-extension、pi-extensible-workflows、@plannotator/pi-extension、
  @gotgenes/pi-permission-system），仅 `@onkernel/browser-loop` 因原生 `sharp` `.node` addon 拒绝加载；
  累计抽样 **30 包：27 loaded / 1 load_failed(native addon) / 1 no_extension / 1 skipped_heavy**。
  脚本修复 Node/npm 连接超时（`NODE_OPTIONS=--dns-result-order=ipv4first --no-network-family-autoselection`）
  并支持 `--runtime-smoke`。

### 已知限制

- `@earendil-works/pi-durable` 已实现真实持久化（memory/jsonl/sqlite/IndexedDB/store）、`Harness`/`configure`/
  存储调度、signal/transcript 与 `env`/`env/node`、`images/fit`、`storage/sqlite/cloudflare`、`testing` 子路径；
  `NodeExecutionEnv.watch` 等少量平台细节仍为不支持/近似。`pi-coding-agent` 的 `AgentSession`/`ModelRuntime`/
  `SessionManager` 已接入宿主 `sdk.streamSimple` + `streamStart/Poll/Abort/Dispose/Continue` 与工具桥接
  （增量流式事件与请求级 abort），`onPayload` 负载改写与 `onResponse` 真实 HTTP 状态/头已透传到 C++
  适配器，`samplingParams`/`cacheRetention`/`metadata`/`timeoutMs` 已被宿主消费；`compact/reload/
  extension bindings` 与内建工具 cwd 已补齐；
  `@onkernel/browser-loop` 依赖原生 `sharp` addon，QuickJS 明确拒绝，需系统 Node/原生扩展后端；
  Node 后端已补无扩展名 TS 解析与 TS transform，若可选 `sharp` 平台包未安装仍会在原生导入处失败。
- 已加载包的命令/tool 运行级验收：`--runtime-smoke` 做只读 RPC（get_state/get_messages/
  get_available_models/thinking_levels/get_mcp_status/get_entries/get_tree/get_session_stats/
  get_ui_settings）与安全只读斜杠命令（自动取消交互 UI）；网络恢复后已验证 pi-lens、pi-web-access、
  pi-subagents、pi-intercom、@plannotator/pi-extension、pi-mcp-extension、@gotgenes/pi-permission-system、
  @tintinweb/pi-subagents、pi-schedule-prompt、pi-optchat、pi-context-view 均 runtime_ok=true。
- QuickJS 未支持的模块（dgram/http2/repl/wasi/WebAssembly 等）按约定交由系统 Node 兜底，
  不再主动扩张（`node:sqlite` 已补宿主桥接 shim）；Node 后端 Windows、真实 provider 账号、跨平台实机/CI 仍缺。

### pi-agent / pi-coding-agent SDK 差距审计（2026-12-26）

**A. 原版 pi-agent（`@earendil-works/pi-agent`，`tmp/pi-1.11.0/packages/agent`）**——值导出已基本 parity：

- 已实现：`Agent`（状态机/事件循环/双队列/subscribe/prompt/continue/abort/waitForIdle/reset/
  steer/followUp/clear*/hasQueuedMessages/peekQueuedMessages/signal/convertToLlm/transformContext/
  before/afterToolCall/顺序并行工具/工具校验/错误与 aborted 语义）、`agentLoop`/`agentLoopContinue`/
  `runAgentLoop`/`runAgentLoopContinue`/`runToolCall`、`streamProxy`、`DEFAULT_AGENT_IDENTITY`/
  `setDefaultStreamFn`/`getDefaultStreamFn`、`wrapToolDefinition(s)`、兼容旧 API 的 `AgentHarness`/
  `AgentHarnessTool`/`AgentTool`/`InMemorySessionRepo`。
- 2026-12-26 P2 已补：`streamProxy` 改为真流式代理 SSE 解析（增强 tool-call 增量/终态
  metadata/未终止 EOF 报错/AbortSignal/错误响应）；宿主 `fetch` 增加后台流式 libcurl 句柄
  （`node.fetchStart/poll/abort/dispose`）与 `Response.body` 流；`Agent` 的 provider 选项
  （`onPayload`/`onResponse`/`onProviderStreamEvent`/`transport`/`identity`/`maxRetryDelayMs`/
  `sessionId`/`toolExecution`/`getApiKey` 等）转发与测试对齐，`onProviderStreamEvent` 在
  pi-ai 流式读取时回调；`prepareArguments` 同步语义、`argumentsError`、tool result 的
  `isError`/`durationMs`、最终 assistant `thinkingLevel`、pi-ai transcript
  `getCurrentSystemPrompt`/`getCurrentSystemMessage`/`getCurrentTools`/`collapseSystemMessages`
  已对齐。
- 剩余（精度而非缺符号）：`onPayload`/`onResponse` 已透传到宿主 C++ 适配器（含 `sdk.streamContinue`
  双向等待与改写），`samplingParams`（OpenAI completions/responses/Azure/codex 合并请求体）、
  `cacheRetention`（none 禁用缓存/亲和）、`metadata`（Anthropic `user_id`）、`timeoutMs` 已消费；
  `openai-codex-responses` 的 WebSocket `transport` 已实现（连接缓存/续写/重试/回退）；`identity`
  已改写 User-Agent 与 attribution 头；`runToolCall`/`validateToolArguments` 已按上游语义补全
  schema 校验/coercion/structuredClone/错误文本/update 等待/afterToolCall 空值合并；剩余为完整
  JSON Schema 边缘关键字与 `types.ts` 纯类型导出由 ts-strip 剥离（非运行时目标）。

**B. 原版 pi-coding-agent SDK（`tmp/pi-1.11.0/packages/coding-agent/src/index.ts`）**——约 150+ 导出分层：

- B1 已具备运行语义：工具工厂（`createReadTool` 等 8 个 + `*Definition` + `createCodingTools`/
  `createReadOnlyTools`，经宿主 `tools.listAll`/`tools.execute`）、`ModelRuntime`（宿主模型快照 +
  `sdk.streamStart/Poll/Abort/Continue/Dispose` 真流式）、`SessionManager`（内存/JSONL 持久化/分支/树/
  entries）、`AgentSession`/`createAgentSession`（含 `compact`/`reload`/`bindExtensions`）、
  `SettingsManager`/`DefaultResourceLoader`、`buildSessionContext`/`buildSessionProjection`/`convertToLlm`/
  `estimateTokens`/`shouldCompact`/`truncate*`/`parseArgs`/`parseSessionEntries`/`parseFrontmatter`/
  `stripFrontmatter`/`formatReadLineRange`/`formatSize`/`withFileMutationQueue`、8 个 `is*ToolResult`/
  `isToolCallEventType`、`resizeImage`/`convertToPng`/`formatDimensionNote`、`Theme`（简化）/
  `createEventBus`/`ProjectTrustStore`（持久化）。`AgentSession` reload/extension bindings 与内建工具 cwd 已补齐（保留少量 session resume 细节近似）；SDK 子路径模块/别名及 isModelType 等值导出已补齐（pi-ai models/providers/utils、pi-durable 全子路径、pi-schema/formats、pi-telemetry/render、pi-mcp config-schema/oauth/testing、pi-codemode、@mariozechner/* 别名）；此前缺失的 `DefaultPackageManager.resolve`、
  完整 `createMcpExtension` 资源/管理器与 codemode 实际执行已补齐（codemode 现为独立 worker 执行）；
  核心已内置独立 `codemode` 工具（worker、store、settings、提示词段），MCP 默认 exposure 已改为
  `codemode` 并自动激活。
- B2 空实现/占位（2026-12-26 P0 后）：**已补** `createMcpExtension`（最小配置注册/`mcp` 命令）、
  `createToolSearchExtension`（真实搜索并激活 deferred/codemode 工具）、`createCodemodeExtension`
  （注册并明确抛不支持）、`loadSkills`/`loadSkillsFromDir`/`formatSkillsForPrompt`/`parseSkillBlock`、
  compaction 系列、`ProjectTrustStore` 持久化、`DefaultPackageManager.resolve`（明确抛不支持）。
  **P1 已补（2026-12-26）**：`createExtensionRuntime`/`ExtensionRunner`/`discoverAndLoadExtensions`/
  `loadExtensions`/`wrapRegisteredTool(s)`；`ModelRegistry`/`resolveCliModel`/
  `resolveModelScopeWithDiagnostics`/`resolveModelReference`；`AgentSessionRuntime`/
  `createAgentSessionRuntime`/`createAgentSessionServices`/`createAgentSessionFromServices`；
  `generateDiffString`/`generateUnifiedPatch`/`detectSupportedImageMimeType(FromFile)`。
  仍为近似：动态 import 加载无 jiti 缓存/包管理；Runner boundary/MCP/UI 与 Runtime projectTrust/
  session services 细节。
- B3 纯类型导出（`AgentSessionEvent`/`Extension`/`ExtensionAPI`/各 Hook/Event/ToolInput/ToolOptions/
  Result 等约 60+ type-only）：ts-strip 剥离，非实质差距。
- ✅ RPC 模式 SDK 兼容（2026-12-31）：`@earendil-works/pi-coding-agent/rpc-entry` 与 `RpcClient`
  已补齐（全部命令方法、事件监听、请求超时、退出错误、JSONL 行读取与 U+2028 安全）；
  `scripts/rpc_conformance.py` + 6 组 fixtures 覆盖全部 33 命令、错误路径、扩展 UI 取消/全量与异步队列取消恢复并纳入 ctest；
  扩展 UI 细节（pre-abort、input timeout、notify/status/widget 可选字段省略、pasteToEditor）已对齐。
- B4 明确不做：modes（`InteractiveMode`/`runPrintMode`/`runRpcMode`/`main`/
  `JsonAgentSessionEvent`）、TUI 深度组件库与主题（`LoginDialogComponent`/`FooterComponent`/
  `SessionSelectorComponent`/`TreeSelectorComponent`/`renderDiff`/`initTheme`/完整 `Theme`/
  `SettingsSelectorComponent`/`OAuthSelectorComponent` 等）、session-export/export-html、clipboard。

## 下面的计划（按优先级）

> 2026-12-26 差距审计后重排：P0 已完成，当前从 P1 开始；随后 pi-agent 精度对齐，
> 最后 TUI/MCP/发布与跨平台。

### P0：pi-coding-agent SDK 空实现/占位补全（已完成 2026-12-26，详见 Done.md）

1. ✅ **MCP/codemode/tool-search 扩展**：`createToolSearchExtension` 注册并实现 `tool_search`
   （搜索 deferred/codemode 工具并 `setActiveTools`）；`createMcpExtension`/`loadMcpConfig` 读取/合并
   `mcp.json`、调用 `registerMcpServer` 并注册 `/mcp` 命令；`createCodemodeExtension` 注册 `codemode`
   工具并在执行时明确抛「not supported」。
2. ✅ **skills**：`loadSkills`/`loadSkillsFromDir`/`formatSkillsForPrompt`/`parseSkillBlock` 真实加载
   `.pi/.pi-cpp/.agents/skills`、校验/诊断、XML 索引与 skill block 解析。
3. ✅ **compaction 系列**：`prepareCompaction`/`compact`/`generateSummary(WithUsage)`/
   `generateBranchSummary`/`calculateContextTokens`/`findCutPoint`/`findTurnStartIndex`/
   `collectEntriesForBranchSummary`/`prepareBranchEntries`/`serializeConversation`/`getLastAssistantUsage`
   等最小可运行语义（经宿主 `pi-ai` 调用模型）。
4. ✅ **`DefaultPackageManager.resolve`**：调用时明确抛不支持。
5. ✅ **真流式 + 取消**：新增宿主桥 `sdk.streamStart`/`streamPoll`/`streamAbort`/`streamDispose`
   （后台 `StreamClient` 线程 + 增量事件队列），`pi-ai`/`pi-coding-agent` 流式读取并按 chunk 推送
   `text_delta`/`thinking_delta`/`toolcall_*`，`signal` abort 触发请求级取消；`sdk.streamSimple` 保留
   为回退。`AgentSession.compact` 写回 compaction entry，`bindExtensions` 应用 `extensionFactories`，
   `ProjectTrustStore` 读写 `trust.json` 并持久化。

### P1：扩展运行时与解析面（已完成 2026-12-26，详见 Done.md）

1. ✅ `createExtensionRuntime`/`ExtensionRunner`/`discoverAndLoadExtensions`/`wrapRegisteredTool(s)`。
2. ✅ `ModelRegistry`/`resolveCliModel`/`resolveModelScopeWithDiagnostics`（含
   `resolveModelReference`/`resolveModelScopeFromModels`/`findExactModelReferenceMatch`/`clearApiKeyCache`）。
3. ✅ `AgentSessionRuntime`/`createAgentSessionRuntime`/`createAgentSessionServices`/
   `createAgentSessionFromServices`（含 new/switch/fork/importFromJsonl/dispose/diagnostics）。
4. ✅ tools 辅助：`generateDiffString`/`generateUnifiedPatch`、`detectSupportedImageMimeType(FromFile)`。
   附加：`DefaultResourceLoader` 返回结构对齐（`LoadExtensionsResult`/`{skills,diagnostics}` 等）并
   按 project trust 过滤本地扩展。

### P2：pi-agent 精度对齐（主体已完成 2026-12-26，详见 Done.md）

1. ✅ `streamProxy` 真流式：经 fetch 流式读取代理 SSE、tool-call 参数流与终态 metadata、提前 EOF
   错误、AbortSignal；配套宿主 `node.fetchStart`/`fetchPoll`/`fetchAbort`/`fetchDispose` 与
   `Response.body` 流式响应体（RPC 端到端 `/api/stream` 验证）。
2. ✅ `Agent` provider 流选项与钩子：`onPayload`/`onResponse`/`onProviderStreamEvent` 等选项转发、
   `getApiKey` 解析、`identity` 默认值、最终 `thinkingLevel`、`onProviderStreamEvent` 回调对齐；
   `onPayload` 负载改写（`sdk.streamContinue` 等待 JS 返回并替换 HTTP body）与 `onResponse` 真实
   HTTP 状态/头（响应头到达即回调）已通过 C++ 宿主透传；`samplingParams`/`cacheRetention`/`metadata`/
   `timeoutMs` 已消费，`openai-codex-responses` WebSocket `transport` 已实现（含缓存续写/重试/回退），
   `identity` 已改写 HTTP UA/attribution 头。
3. ✅ `runToolCall`/工具循环：`prepareArguments` 同步、`argumentsError`、`afterToolCall` 字段覆盖、
   `terminate`、`durationMs`/`isError`、schema 校验与 coercion、structuredClone、onUpdate Promise
   等待、missingToolError 空字符串语义与错误文本格式已对齐。

### P3：审计与运行级验收（主体已完成 2026-12-26，详见 Done.md）

1. ✅ 静态导出审计脚本 `scripts/audit_pi_ext_exports.py`：解析 `pi_ext_virtual_modules.cpp`
   虚拟模块源码（含 re-export 递归/alias/raw string/普通字符串），扫描包内 `.ts/.js`（忽略 `.d.ts`
   与 node_modules）的静态/动态 import、require 解构与 default/星号导入并比对导出表；`/tmp/optpkgs`
   已安装包 1161 文件 0 缺失。生成脚本仍可接入 CI，后续新包可先跑审计。
2. ✅ 重点包运行级 smoke：`smoke_pi_npm.py --runtime-smoke` 已增加交互式 RPC 只读检查与安全只读
   斜杠命令（自动取消 interactive UI custom/select/input/confirm 以便命令返回）；网络恢复后重跑并
   通过：pi-web-access、pi-subagents、pi-intercom、pi-lens、@plannotator/pi-extension、pi-mcp-extension、
   @gotgenes/pi-permission-system、@tintinweb/pi-subagents、pi-schedule-prompt、pi-optchat、
   pi-context-view（runtime_ok=true）。
3. ✅ Node 后端无扩展名 TS 解析：worker resolve hook 补 `./x` → 扩展名/目录 index 解析；load hook
   用 `stripTypeScriptTypes(mode:"transform")`（回退宿主 C++ ts-strip）转换 `.ts/.mts/.cts`，
   修复 `selection.ts` 解析与参数属性等 transform 语法；`browser-loop` 现只剩可选 `sharp` 平台包缺失。

### P4：TUI 留尾（原 P1，主体已完成 2026-12-26）

- ✅ `/settings` 编辑菜单（Model/Thinking/Auto-compact/Auto-retry/Steering/Follow-up/Transport/
  Show images/Image width，经 RPC `update_settings` 写入 settings.json + 即时应用）；
- ✅ Ctrl+R 前缀过滤（输入内容作为 prefix，标题/无匹配提示）；
- ✅ 启动期 trust 自动询问（未信任+有 trust 资源+无保存决定时自动打开 Project Trust selector）；
- ✅ 低优先收口：Kitty/iTerm2 原生图片协议（自动探测 + `PI_TUI_IMAGE_PROTOCOL` 覆盖 + half-block
  回退）、bracketed paste（CSI 200~/201~）、鼠标滚轮与 PageUp/PageDown 滚动。

### P5：集成与 MCP（原 P2）

- ✅ Azure `openai-completions` 兼容（如 deepseek-v4-pro）与 Entra/Managed Identity（AD token /
  client credentials / IMDS / App Service identity，bearer 走 `Bearer` 且不发送 `api-key`）；
- ✅ MCP：动态 `tools/list_changed` 刷新、stdio/HTTP 自动重连与 HTTP session 重握手、
  `lazy: true` 延迟连接 + `mcp-cache.json` 工具缓存 + `list_mcp_servers`/`list_mcp_tools`/
  `call_mcp_tool`、prompts（`list_mcp_prompts`/`get_mcp_prompt`）、sampling（当前模型回调）、
  elicitation（handler 或 decline）；
- ✅ 图片/分类 extensions codemode 高层入口（`models.classify`/`models.generateImages` 及模型类型查询桥接）；
- 仍余：CIMD、session 内 step-up scope 浏览器流程。

### P6：维护、发布与跨平台（原 P3）

- QuickJS/Node 维护只按真实扩展必需补项（冻结扩张原则不变）；Node 后端 Windows；
- 线上订阅额度/Radius 上传/远程更新/预编译发布包与分发配方；
- Windows/macOS 实机与 CI、真实供应商 key/账号端到端验收、更大规模 parity 测试 fixtures。

### 明确不做（B3/B4）

- B3 type-only 导出：由 ts-strip 剥离，非运行时目标；
- B4：modes（`InteractiveMode`/`runPrintMode`/`runRpcMode`/`main`；`RpcClient`/`rpc-entry` 已补齐）、
  TUI 深度组件库/主题、session-export/clipboard。

## 常用验证

```bash
cmake -S . -B build && cmake --build build -j4
ctest --test-dir build --output-on-failure
python3 tests/rpc_test.py ./build/pi-cpp
python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15
python3 tests/mock_http_test.py ./build/pi-cpp-test-ai-client
python3 scripts/smoke_pi_examples.py --runtime quickjs
python3 scripts/audit_pi_ext_exports.py /tmp/optpkgs
python3 scripts/smoke_pi_npm.py --runtime quickjs --packages <comma-list> --max-deps 12 --install-timeout 15 --process-timeout 20 --npm-cache ~/.npm --runtime-smoke
```
