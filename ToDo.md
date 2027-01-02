# pi-cpp ToDo（会话交接快照）

> 范围与边界：[`docs/scope.md`](docs/scope.md) ｜ 能力与限制：[`docs/capabilities.md`](docs/capabilities.md)
> ｜ 对外 API 清单：[`docs/api-reference.md`](docs/api-reference.md) ｜ 插件契约：[`docs/plugins.md`](docs/plugins.md)、
> [`docs/plugin-api.md`](docs/plugin-api.md) ｜ 架构：[`docs/architecture.md`](docs/architecture.md)
> ｜ 验收：[`docs/acceptance-runbook.md`](docs/acceptance-runbook.md)
>
> 基线（2027-01-02）：构建无新增告警；`ctest` 20 项（portable 14 项）；无 `/dev/pts` 环境
> `ctest -LE pty` 19/19；默认 UA `pi-cpp/0.1.0`；配置根 `~/.config/pi-cpp`；项目目录 `.pi-cpp/`。

## 当前状态

- 自有化收敛完成：配置根/UA/项目目录、插件 API v0.2、诊断（`get_plugins`/`doctor plugins`）、
  RPC 回归用例重建（`tests/rpc_test.py`）。
- 文档体系完成：架构、插件编写、插件 API、可分发 API 清单与能力/限制页；过时文档已删除。
- 验证：`cmake --build build` 通过；`ctest -LE pty` 19/19 通过；PTY 用例由 CI 覆盖。

## 下一步计划

### P0 — 发布与真实验收

1. **发布收尾**：确定版本号并打 tag，核对 `CHANGELOG.md`，产出 deb/rpm/tar.gz 与 Windows ZIP；
   在干净环境验证 `cmake --install` 后的 SDK 消费示例（`find_package(pi-cpp)`、`pi-cpp.pc`）。
2. **真实环境验收**（需凭据/机器）：至少一个非 DeepSeek Provider 的端到端会话/工具/恢复流程；
   外部 MCP/OAuth（含 step-up）；Windows 终端与 macOS 实机抽查；结果按
   [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) 记录。

### P1 — 稳定性与可维护性

3. **插件宿主裁剪**：`resources/plugins/host_bootstrap.js` 仍含历史通用桥接与未暴露的内部 op；
   按 `pi-cpp` 公共契约精简、收敛全局注入（`Buffer`/`process`/`fetch` 等），只保留文档化能力，
   并补充 `tests/test_plugins.cpp` 回归。
4. **API 文档漂移防护**：把 README/`docs/api-reference.md` 的命令清单与 `rpc.cpp` 分派、`config.cpp`
   子命令、`PiCpp.js` 方法自动比对的脚本接入 CI，防止文档再次过期。
5. **测试补强**：为 `get_plugins`、插件 `ctx.models`/`ctx.executeTool`、RPC 渲染/补全桥命令补充
   conformance fixture；评估在 CI 中增加 Windows 可运行的非 POSIX 插件/工具子集。

### P2 — 按需演进

6. **媒体 RPC 异步化**：`generate_images`/`classify` 当前同步阻塞 RPC 命令循环，改为任务式异步 +
   取消/进度事件（复用宿主异步 op 模式）。
7. **插件协议扩展（先设计后实现）**：自定义渲染组件/编辑器、虚拟模型路由、交互式子进程句柄、
   worker 线程或插件间通信，均有真实需求后再进入 L1。
8. **性能与体积基线**：持续用 benchmark job 跟踪 `--version`/`--list-models`/RPC 启动的 wall time 与
   RSS；评估模型目录加载优化（当前全量内嵌，非阻塞项）。

## 明确不做 / 暂缓

见 [`docs/scope.md`](docs/scope.md) §2 L3：pi 兼容层与 Node 扩展后端、npm 源、durable/chord/telemetry、
PowerShell 工具、远程 marketplace/自更新、遥测、bug 上传服务。
