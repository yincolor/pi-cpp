# Agent.md — pi-cpp 项目约定（供协作者与编码 Agent 使用）

- **项目**：pi-cpp，自有的 C++17 coding harness（RPC 为主入口，同时提供 CLI/TUI）。
- **语言/标准**：C++17（不使用 C++20 / `std::stop_source`）；内嵌 QuickJS 插件使用 TypeScript/JavaScript
  （TS 仅做类型剥离）。
- **范围与边界**：遵循 [`docs/scope.md`](docs/scope.md)——不做 pi 兼容、不做 Node 扩展后端/Node 内置模块
  仿真、`packages` 不支持 npm 源。插件契约以 [`docs/plugins.md`](docs/plugins.md) 与
  [`docs/plugin-api.md`](docs/plugin-api.md) 为准。

## 常用命令

```bash
cmake --preset dev                         # 或 release / ci / sanitizer / coverage
cmake --build build -j
ctest --test-dir build --output-on-failure # 全部（需要 PTY）
ctest --test-dir build -LE pty --output-on-failure  # 无 /dev/pts 环境
ctest --test-dir build -L portable --output-on-failure
python3 tests/rpc_test.py build/pi-cpp
python3 scripts/rpc_conformance.py --binary ./build/pi-cpp
```

## 文档地图

| 需要了解 | 阅读 |
| --- | --- |
| 模块划分、依赖与调用关系 | [`docs/architecture.md`](docs/architecture.md) |
| 插件机制、目录约定、编写流程 | [`docs/plugins.md`](docs/plugins.md) |
| 插件全部 API（签名/限制/源码位置） | [`docs/plugin-api.md`](docs/plugin-api.md) |
| 能力现状与限制 | [`docs/capabilities.md`](docs/capabilities.md) |
| 范围与变更规则 | [`docs/scope.md`](docs/scope.md) |
| C++ SDK 嵌入 | [`docs/sdk.md`](docs/sdk.md) |

## 约定

- 改代码保持分层依赖单向：`runtime → session → agent → ai`、`tools → agent`、`js → ai`。
- 测试与文档同步更新；用户文档描述当前实现，历史过程写入 `CHANGELOG.md`。
- 构建告警保持为零（仅保留 `aws_auth.cpp` 已知告警）；vendored md4c 已单独关闭 `-Wpedantic`。
- 配置根为 `~/.config/pi-cpp`（Windows `%APPDATA%\pi-cpp`），项目目录只识别 `.pi-cpp/`；
  CLI/settings 术语统一为 `plugins`（旧 `extensions` 仅返回迁移诊断）。
