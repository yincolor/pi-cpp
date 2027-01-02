# pi-cpp ToDo（会话交接快照）

> 范围与边界：[`docs/scope.md`](docs/scope.md) ｜ 能力与限制：[`docs/capabilities.md`](docs/capabilities.md)
> ｜ 对外 API 清单：[`docs/api-reference.md`](docs/api-reference.md) ｜ 插件契约：[`docs/plugins.md`](docs/plugins.md)、
> [`docs/plugin-api.md`](docs/plugin-api.md) ｜ 插件扩展评估：[`docs/plugin-protocol-extensions.md`](docs/plugin-protocol-extensions.md)
> ｜ 架构：[`docs/architecture.md`](docs/architecture.md) ｜ 性能基线：[`docs/performance-baseline.md`](docs/performance-baseline.md)
> ｜ 验收：[`docs/acceptance-runbook.md`](docs/acceptance-runbook.md)
>
> 基线（2027-01-02）：构建无新增告警；`ctest` 21 项（portable 15 项）；无 `/dev/pts` 环境
> `ctest -LE pty` 20/20；默认 UA `pi-cpp/0.1.0`；配置根 `~/.config/pi-cpp`；项目目录 `.pi-cpp/`。

## 当前状态

- 自有化收敛完成：配置根/UA/项目目录、插件 API v0.2、诊断（`get_plugins`/`doctor plugins`）、
  RPC 回归用例重建（`tests/rpc_test.py`）。
- 文档体系完成：架构、插件编写、插件 API、可分发 API 清单与能力/限制页；过时文档已删除。
- **P1 完成（2027-01-02）**：
  - 插件宿主裁剪：`host_bootstrap.js` 仅保留自有 API 核心；标准运行环境抽到
    `resources/plugins/runtime_prelude.js`；`PiCpp.js` 去掉 legacy bootstrap 依赖；`plugin_host.cpp`
    移除 Node/worker/网络/渲染/虚拟模型等历史桥接与未用依赖（OpenSSL/zlib）。
  - API 文档漂移防护：`scripts/check_api_docs.py`（ctest `api_docs`，portable）校验 RPC/CLI/插件 API/
    斜杠命令清单与代码一致。
  - 测试补强：新增 `test_plugin_host_bridge_commands`（prelude 全局、`ctx.executeTool`、桥命令默认值），
    并为 `get_plugins`、`ctx.models`/`ctx.executeTool` 保留 RPC 端到端覆盖。
- **P2 完成（2027-01-02）**：
  - **媒体 RPC 异步化**：`generate_images`/`classify` 在后台 worker 线程执行，不再阻塞 RPC 命令循环；
    默认响应形状兼容（异步发射、默认不额外发事件），新增 `async`/`progress` 选项、任务事件
    `media_task_update`、轮询 `get_media_task` 与取消 `cancel_media`（RPC 命令 61 → 63）；参数/模型
    校验仍在命令线程立即返回；任务注册表上限 32 个终态任务，shutdown 取消并回收 worker。
  - **插件协议扩展评估**：渲染、编辑器、虚拟模型、交互式子进程句柄、worker 线程、插件间通信六方向
    检索后均无明确真实需求，本轮不实现、保持插件 API v0.2；设计草案与触发条件归档至
    [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)。
  - **性能与体积基线**：扩展 `scripts/bench.py` 记录二进制体积/strip 后体积/section/sha256；本地
    Release 基线记录在 [`performance-baseline.md`](performance-baseline.md)（`version` 0.0547 s，
    `list_models` 0.0940 s，`rpc_startup` 0.1024 s；原始 ELF 15,328,168 bytes，strip 后 13,670,808 bytes）。
  - 测试：新增 `test_media_rpc_async`（非阻塞兼容模式、async 事件/轮询、失败、参数错误、取消与 latency）。

## 下一步计划

### P0 — 发布与真实验收

1. **发布收尾**：确定版本号并打 tag，核对 `CHANGELOG.md`，产出 deb/rpm/tar.gz 与 Windows ZIP；
   在干净环境验证 `cmake --install` 后的 SDK 消费示例（`find_package(pi-cpp)`、`pi-cpp.pc`）。
2. **真实环境验收**（需凭据/机器）：至少一个非 DeepSeek Provider 的端到端会话/工具/恢复流程；
   外部 MCP/OAuth（含 step-up）；Windows 终端与 macOS 实机抽查；结果按
   [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) 记录。

### 后续可选（按需）

3. **插件协议扩展**：仅在出现明确真实需求时按 [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)
   的触发条件与验收标准逐项设计/实现（当前全部暂缓）。
4. **Windows 测试子集**：评估在 Windows CI 运行不依赖 POSIX shell 的插件子集（当前仅便携单测）。
5. **conformance fixture 补充**：把 `get_plugins`、`ctx.models`/`ctx.executeTool`、桥命令默认值与
   媒体异步任务事件加入 `tests/fixtures/rpc/` 快照（当前由 `tests/rpc_test.py` 覆盖）。
6. **媒体任务增强（仅在有需求时）**：可选的并发上限/队列、任务结果过期清理或 provider 级进度；
   当前实现为每任务 detached worker + 32 条终态结果保留。

## 明确不做 / 暂缓

见 [`docs/scope.md`](docs/scope.md) §2 L3：pi 兼容层与 Node 扩展后端、npm 源、durable/chord/telemetry、
PowerShell 工具、远程 marketplace/自更新、遥测、bug 上传服务；插件渲染/编辑器/虚拟模型/交互式子进程/
worker/插件间通信（评估见 [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)）。
