# 阶段 3A 验收执行手册（E2 / E3 / E4 / E6）

本手册用于执行 `docs/parity-status-2026-12-29.md` 批次 F 的外部验收收尾。
本地无需外部凭据/平台即可完成的部分已在本轮验证；真实外部账号、真实外部 MCP/OAuth 服务、
macOS/真实终端验收依赖外部条件（Windows runner CI 已实际通过），按下方步骤执行后把结果记入
`docs/terminal-acceptance.md` / `docs/parity-status-2026-12-29.md` 与 `Done.md`。

## 状态总览（2026-12-31 阶段 3B+ / CI 全绿）

| 项 | 本地可验证部分 | 外部条件 | 当前状态 |
| --- | --- | --- | --- |
| E2 真实 provider | `--dry-run` 计划、凭据 env 检测、OAuth `auth.json` 检测、JSON 报告、CI 手动触发配置 | 各 provider 真实 API key / OAuth 账号 | 本地 dry-run 已验证；真实账号待外部 |
| E6 真实 MCP/OAuth | `smoke_pi_mcp_runtime.py` 本地包冒烟；本地 `mock-remote-mcp` OAuth 全流程（8 项） | `pi-mcp-adapter@7.0.1`、真实 MCP server / OAuth 账号 | `pi-mcp-adapter` Node 后端通过；`mock-remote-mcp` 8/8 通过（修复 403 step-up bug）；真实外部服务待账号 |
| E3 终端交互 | Linux PTY 自动化矩阵（Kitty/iTerm2/半块/auto）、键盘协议、验收清单 | 真实 Kitty/iTerm2/xterm 终端、macOS、Windows Terminal | Linux PTY 自动化 + 真实 Kitty 0.26.5/XTerm 379 各 31/31 已验证；macOS/Windows Terminal 按用户要求暂缓 |
| E4 发布物 | Linux TGZ/DEB 打包/解包/可执行检查；CI 配置/YAML 校验 | Windows runner（ZIP）、RPM 构建环境 | 本地 TGZ/DEB 已验证；GitHub Actions Windows portable + ZIP 与 Debian 打包已全部通过；RPM 见阶段0记录 |

## E2：真实 provider E2E

脚本：`scripts/real_provider_e2e.py`。

### 凭据与模型矩阵

| Provider | 鉴权方式 | 凭据环境变量（任一） | 默认模型 | 额外必需环境变量 |
| --- | --- | --- | --- | --- |
| `openai` | API key | `OPENAI_API_KEY` | `gpt-4.1-mini` | — |
| `anthropic` | API key | `ANTHROPIC_API_KEY` | `claude-haiku-4-5` | — |
| `google` | API key | `GEMINI_API_KEY` / `GOOGLE_API_KEY` | `gemini-2.5-flash` | — |
| `openrouter` | API key | `OPENROUTER_API_KEY` | `openai/gpt-4.1-mini` | — |
| `mistral` | API key | `MISTRAL_API_KEY` | `mistral-medium-latest` | — |
| `groq` | API key | `GROQ_API_KEY` | `openai/gpt-oss-120b` | — |
| `deepseek` | API key | `DEEPSEEK_API_KEY` | `deepseek-v4-pro` | — |
| `xai` | API key | `XAI_API_KEY` | `grok-4.7` | — |
| `cerebras` | API key | `CEREBRAS_API_KEY` | `gpt-oss-120b` | — |
| `azure` | API key / token | `AZURE_OPENAI_API_KEY` / `AZURE_OPENAI_AD_TOKEN` / `AZURE_ACCESS_TOKEN` | `gpt-4o` | `AZURE_OPENAI_BASE_URL` |
| `openai-codex` | OAuth (`auth.json`) | `--agent-dir <dir>` 或 `PI_CODING_AGENT_DIR` | `gpt-6.2-sol` | — |
| `google-ai-ultra` | OAuth (`auth.json`) | `--agent-dir <dir>` 或 `PI_CODING_AGENT_DIR` | `gemini-helium` | — |
| `github-copilot` | API token | `COPILOT_GITHUB_TOKEN` | `gpt-6.1-sol` | — |

模型可用 `PI_E2E_MODEL_<PROVIDER>=<model>`（provider 名中 `-` 转 `_`，如
`PI_E2E_MODEL_OPENAI_CODEX=...`）或 CI `model` 输入覆盖；单次 `--providers` 可用逗号选择。
超时 `PI_E2E_TIMEOUT`（默认 60s），期望标记 `PI_E2E_MARKER`（默认 `PI_CPP_E2E_OK`）。

### 执行步骤

1. 确认二进制：`cmake --build build -j$(nproc)`。
2. 计划检查（不需要凭据，不发请求）：

```bash
python3 scripts/real_provider_e2e.py --binary ./build/pi-cpp --dry-run \
  --providers openai,anthropic,deepseek,azure,openai-codex \
  --json-out /tmp/pi-cpp-e2e-plan.json
```

`would-run` 条目包含 `model`、`authMode`、`credentialEnv`、`credentialConfigured`、
`requiredEnv`、`missingRequiredEnv`；OAuth provider 额外包含 `authStoreAvailable`
（由 `--agent-dir`/`PI_CODING_AGENT_DIR` 下是否存在 `auth.json` 计算）。
`summary` 包含 `dryRun`、`wouldRun`、`passed`、`failed`、`skipped`。

3. 真实账号单 provider 验收（示例）：

```bash
DEEPSEEK_API_KEY=... python3 scripts/real_provider_e2e.py \
  --binary ./build/pi-cpp --providers deepseek \
  --json-out /tmp/pi-cpp-e2e-deepseek.json
```

Azure 需同时设置 `AZURE_OPENAI_BASE_URL`；OAuth provider 使用
`--agent-dir /path/to/agent`（目录内需有既有 `auth.json`，脚本复制到临时目录，不修改原目录）。
退出码：存在 failed/timeout 为 1；二进制缺失/参数错误为 2；全部通过或仅 skipped 为 0。
4. 将每个 provider 的 `status`、`model`、`elapsedSeconds`、`returncode`、`markerFound`、
   `stderrTail` 记录到验收记录；非 DeepSeek provider 实跑结果补入
   `docs/parity-status-2026-12-29.md` 的 E2 行。
5. CI：`.github/workflows/real-provider.yml` → `Run workflow`，填写 `provider`（可选 `model`）；
   无凭据可勾选 `dry_run` 验证工作流与计划 JSON artifact。

## E6：真实 MCP / OAuth 冒烟

脚本：`scripts/smoke_pi_mcp_runtime.py`。

1. 计划检查（不需要 package dir/凭据）：

```bash
python3 scripts/smoke_pi_mcp_runtime.py --pi-cpp ./build/pi-cpp --dry-run
```

输出 JSON 包含 `ok`、`dryRun`、`pi_cpp`、`package_dir`、`runtime`、`timeout`、`steps`、
`checks.binary_exists`、`checks.package_dir_exists`。缺少 `--package-dir` 且非 dry-run 返回 2。
2. 真实冒烟：准备已安装依赖的 `pi-mcp-adapter` 目录，例如：

```bash
python3 scripts/smoke_pi_mcp_runtime.py \
  --pi-cpp ./build/pi-cpp \
  --package-dir /path/to/pi-mcp-adapter \
  --runtime quickjs --timeout 60
```

脚本在临时目录启动本地 stdio MCP mock server 与 OpenAI 兼容 SSE mock model，通过 RPC 发起
调用 `mcp` proxy tool 的 prompt，检查 `agent_settled`、tool result `echo:mcp-hi`、最终回复
`mcp done`、MCP `initialize`/`tools/call` 日志、无 stderr。真实外部 MCP server/OAuth 需在
该本地链路通过后，按 `docs/mcp.md` 配置真实 server 与 OAuth 流程实机执行并记录结果。

### 本地 `mock-remote-mcp` OAuth 验收（2026-12-31，无需真实账号）

服务：本地 `mock-remote-mcp`（HTTP `127.0.0.1:18080/mcp`、HTTPS `127.0.0.1:18081/mcp`，
`auto-approve=false`、`stateful=true`、self-signed TLS）。验收报告：`tmp/mcp-accept/acceptance-report.md`。

已验证 8 项全部通过：
1. 无 token 401 诊断与 `resource_metadata` 提示；
2. DCR + PKCE 登录，`tools`/`resources`/`prompts` 列表与调用；
3. 静态 Bearer `whoami=remote-auth:static:none`；
4. 过期 token 自动 refresh + 原请求重试；
5. 403 `insufficient_scope` step-up 二次登录后 `write_note=note:hello`；
6. `fail_tool` 返回 `isError=true`、分页与 JSON 协商；
7. `revoke_all` 后重新登录恢复；
8. 全程本地 mock、无真实账号。

验收中修复 pi-cpp 客户端 bug：`src/runtime/src/mcp.cpp` 原先在收到 `403` + JSON-RPC error body 时
先返回 RPC error，跳过了 `WWW-Authenticate` challenge 处理，导致 `lastChallenge` 未写入；
现改为先处理 401/403 OAuth challenge 再返回错误，回归测试使用真实 `403 + JSON-RPC body` 夹具。
mock 服务端实现无缺陷；`ACCEPTANCE.md` 示例参数顺序应为
`build/pi-cpp mcp list --json --agent-dir <dir>` 与
`build/pi-cpp mcp login mock-remote --no-browser --agent-dir <dir>`。

### 自动化回归（2026-01-01 起）

上述本地 `mock-remote-mcp` 链路已纳入项目测试目录与 `ctest`：

- 服务与协议自检：`tests/mock-remote-mcp/`（由原 `tmp/mock-remote-mcp` 提取；`node --test
  tests/mock-remote-mcp/test/protocol.test.js`，22 条纯内存协议断言）。
- 端到端集成：`tests/mock_remote_mcp_test.py`（ctest 名称 `mock_remote_mcp`），自动启动随机端口
  HTTP mock 服务、隔离日志/端口/agent 目录，覆盖无凭据诊断、DCR+PKCE 登录、静态 Bearer、
  refresh、403 `insufficient_scope` step-up 与自动重连、`fail_tool`/分页/`echo`、`revoke_all`
  后重登恢复；无需真实账号、不写入源码目录。

```bash
ctest --test-dir build --output-on-failure -R '^mock_remote_mcp'
```

## E3：终端交互验收

自动化入口（Linux PTY，已纳入 `rpc` ctest）：

```bash
ctest --test-dir build --output-on-failure -R '^rpc$'
# 或完整回归
ctest --test-dir build --output-on-failure -j$(nproc)
```

自动化覆盖范围与 2026-12-31 真实终端结果见 `docs/terminal-acceptance.md`（Linux Debian 12/X11 下
Kitty 0.26.5 与 XTerm 379 各 31/31 通过；含键盘协议启用、Shift+Enter/Ctrl+J、图片协议/半块回退、
OSC 52、流式取消与退出）。macOS 与 Windows Terminal 按用户要求明确暂缓。实机验收按清单逐项执行：

- Linux：Kitty 或 WezTerm/Ghostty；xterm 兼容终端（半块回退）；
- macOS：Terminal.app 或 iTerm2；
- Windows：Windows Terminal（或声明的受支持控制台）。

每个平台记录：日期、系统版本、终端名称/版本、`pi-cpp --version`、执行环境
（`PI_TUI_IMAGE_PROTOCOL=auto|halfblock|kitty|iterm2`）、逐项勾选结果、问题链接。验收时若发现
平台差异，按 `docs/tui.md` 与 `src/runtime/src/tui.cpp` 修复后重跑 `rpc` 与相关平台 CI。

## E4：发布物验证

### Linux（本地/容器）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPI_CPP_PACKAGE_VERSION=0.1.0
cmake --build build -j$(nproc)
cd build && cpack -G TGZ
tmp=$(mktemp -d)
tar -xzf pi-cpp-0.1.0-Linux.tar.gz -C "$tmp"
"$tmp/pi-cpp-0.1.0-Linux/bin/pi-cpp" --version
"$tmp/pi-cpp-0.1.0-Linux/libexec/pi-cpp/bin/fd" --version
"$tmp/pi-cpp-0.1.0-Linux/libexec/pi-cpp/bin/rg" --version
```

Debian/RPM 使用 Debian 12 容器（CI `package-debian12` 同款）：

```bash
cd build && cpack -G DEB && cpack -G RPM
# 容器内安装 deb/rpm 后执行 pi-cpp --version、pi-cpp --help，并检查嵌入的 fd/rg
```

### Windows

在 Windows runner 上运行 CI `windows` job 或本地 `cmake --build build --config Release`
后执行 `cpack -C Release -G ZIP`，解压检查 `bin/pi-cpp.exe` 与
`libexec/pi-cpp/bin/{fd,rg}.exe` 并执行 `--version`。GitHub Actions 的 Windows job 已实际通过
portable 测试与 ZIP artifact 校验（2026-12-31）。

## 验收记录（填写后保留在本页或 parity-status）

| 日期 | 项目 | 环境/账号 | 结果 | 证据/备注 |
| --- | --- | --- | --- | --- |
| 2026-12-31 | E2 dry-run | Linux 本地，无 key | 通过 | 13/13 provider `would-run`，`skipped=0`，`failed=0`；`--agent-dir` OAuth 检测与缺参返回 2 已验证 |
| 2026-12-31 | E6 dry-run | Linux 本地，无 package dir | 通过 | `smoke_pi_mcp_runtime.py --dry-run` JSON `ok=true`；缺 `--package-dir` 返回 2 |
| 2026-12-31 | E6 本地真实包 | Linux，Node v24.24.0，`pi-mcp-adapter@7.0.1`（本地 npm 安装目录，无账号） | 通过（Node runtime） | `smoke_pi_mcp_runtime.py --runtime node`：`ok=true`、`tool_result=echo:mcp-hi`、`final_text=mcp done`；`--runtime quickjs` 在真实包冒烟中报 `Extension JavaScript promise timed out`（已知 QuickJS 限制，待查） |
| 2026-12-31 | E3 自动化 | Linux PTY | 通过 | `rpc` ctest 全部通过（含键盘协议/CSI-u Ctrl+J 回归） |
| 2026-12-31 | E3 真实终端 Linux | Debian 12/X11，Kitty 0.26.5 + XTerm 379 | 通过 | 各 31/31；记录于 `docs/terminal-acceptance.md`（含键盘协议修复、Kitty OSC 52 外部缺陷说明） |
| 2026-12-31 | E4 Linux TGZ/DEB | Linux 本地 | 通过 | cpack TGZ/DEB 解包，pi-cpp、fd 10.5.2、rg 16.0.0 均可执行 |
| 待执行 | E2 真实 provider | 外部凭据 | 待外部条件 | 按本页 E2 步骤记录 |
| 待执行 | E6 真实外部 MCP/OAuth | 真实外部服务/凭据 | 待外部条件 | 本地 `pi-mcp-adapter` + stdio mock MCP 已通过（Node runtime）；外部 MCP/OAuth 按本页 E6 步骤记录 |
| 暂缓 | E3 macOS/Windows Terminal | macOS/Windows 真机 | 按用户要求暂缓 | Linux 已完成；按 `terminal-acceptance.md` 清单后续执行 |
| 2026-12-31 | E4 Windows ZIP | GitHub Actions `windows` runner | 通过 | MSVC portable + 便携 ZIP 产物校验成功 |
| 2026-12-31 | E6 本地 `mock-remote-mcp` OAuth | Linux 本地 mock 服务，无真实账号 | 通过 | 8/8 项（401/DCR+PKCE/静态 Bearer/refresh/403 step-up/fail_tool+分页/revoke 重登/无账号）；修复 403 challenge 优先级 bug |
