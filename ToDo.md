# pi-cpp ToDo（会话交接快照）

> 范围与边界：[`docs/scope.md`](docs/scope.md) ｜ 能力与限制：[`docs/capabilities.md`](docs/capabilities.md)
> ｜ 对外 API 清单：[`docs/api-reference.md`](docs/api-reference.md) ｜ 插件契约：[`docs/plugins.md`](docs/plugins.md)、
> [`docs/plugin-api.md`](docs/plugin-api.md) ｜ 架构：[`docs/architecture.md`](docs/architecture.md)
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

## 下一步计划

### P0 — 发布与真实验收

1. **发布收尾**：确定版本号并打 tag，核对 `CHANGELOG.md`，产出 deb/rpm/tar.gz 与 Windows ZIP；
   在干净环境验证 `cmake --install` 后的 SDK 消费示例（`find_package(pi-cpp)`、`pi-cpp.pc`）。
2. **真实环境验收**（需凭据/机器）：至少一个非 DeepSeek Provider 的端到端会话/工具/恢复流程；
   外部 MCP/OAuth（含 step-up）；Windows 终端与 macOS 实机抽查；结果按
   [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) 记录。

### P2 — 按需演进

3. **媒体 RPC 异步化**：`generate_images`/`classify` 当前同步阻塞 RPC 命令循环，改为任务式异步 +
   取消/进度事件（复用宿主异步 op 模式）。
4. **插件协议扩展（先设计后实现）**：自定义渲染组件/编辑器、虚拟模型路由、交互式子进程句柄、
   worker 线程或插件间通信，均有真实需求后再进入 L1。
5. **性能与体积基线**：持续用 benchmark job 跟踪 `--version`/`--list-models`/RPC 启动的 wall time 与
   RSS；评估模型目录加载优化（当前全量内嵌，非阻塞项）。

### 后续可选（原 P1 延伸）

6. **Windows 测试子集**：评估在 Windows CI 运行不依赖 POSIX shell 的插件子集（当前仅便携单测）。
7. **conformance fixture 补充**：把 `get_plugins`、`ctx.models`/`ctx.executeTool` 与桥命令默认值加入
   `tests/fixtures/rpc/` 快照（当前由 `tests/rpc_test.py` 覆盖）。

## 明确不做 / 暂缓

见 [`docs/scope.md`](docs/scope.md) §2 L3：pi 兼容层与 Node 扩展后端、npm 源、durable/chord/telemetry、
PowerShell 工具、远程 marketplace/自更新、遥测、bug 上传服务。
