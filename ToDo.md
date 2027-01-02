# pi-cpp ToDo（会话交接快照）

> 范围与边界：[`docs/scope.md`](docs/scope.md) ｜ 能力与限制：[`docs/capabilities.md`](docs/capabilities.md)
> ｜ 插件契约：[`docs/plugins.md`](docs/plugins.md)、[`docs/plugin-api.md`](docs/plugin-api.md)
> ｜ 架构：[`docs/architecture.md`](docs/architecture.md) ｜ 验收：[`docs/acceptance-runbook.md`](docs/acceptance-runbook.md)
>
> 基线（2027-01-02）：构建无新增告警；`ctest` 20 项（portable 14 项）；无 `/dev/pts` 环境
> `ctest -LE pty` 19/19；默认 UA `pi-cpp/0.1.0`；配置根 `~/.config/pi-cpp`；项目目录 `.pi-cpp/`。

## 当前状态

- 自有化收敛完成：配置根/UA/项目目录、插件 API v0.2、诊断（`get_plugins`/`doctor plugins`）、
  RPC 回归用例重建（`tests/rpc_test.py`）。
- 文档已按当前实现重组：架构、插件编写与 API 参考独立成页；过时的历史文档已删除
  （详见 [`CHANGELOG.md`](CHANGELOG.md)）。
- 验证：`cmake --build build` 通过；`ctest -LE pty` 19/19 通过；PTY 用例由 CI 覆盖。

## 下一步（按需排期）

1. **真实环境验收**（需要外部凭据/机器）：非 DeepSeek Provider、外部 MCP/OAuth、macOS/Windows 终端
   实机，按 [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) 执行。
2. **插件宿主裁剪**：`resources/plugins/host_bootstrap.js` 仍含历史通用桥接代码，可继续按
   `pi-cpp` 公共契约精简（保持 `tests/test_plugins.cpp` 与 RPC 用例通过）。
3. **插件协议扩展（有真实需求再设计）**：自定义渲染组件/编辑器协议、虚拟模型路由、交互式子进程
   句柄、worker 线程、插件间通信。
4. **媒体 RPC 异步化**：`generate_images`/`classify` 当前同步阻塞 RPC 命令循环，可按需改为异步任务。

## 明确不做 / 暂缓

见 [`docs/scope.md`](docs/scope.md) §2 L3：pi 兼容层与 Node 扩展后端、npm 源、durable/chord/telemetry、
PowerShell 工具、远程 marketplace/自更新、遥测、bug 上传服务。
