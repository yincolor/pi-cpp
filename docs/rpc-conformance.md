# RPC 兼容与 Conformance Fixtures

pi-cpp 的 RPC 模式除覆盖上游 33 个核心命令和扩展 UI 协议外，还提供与
`@earendil-works/pi-coding-agent` 兼容的 `rpc-entry` / `RpcClient` SDK 虚拟模块。

## RpcClient / rpc-entry

扩展内可用：

```js
import { RpcClient } from "@earendil-works/pi-coding-agent";
import { RpcClient as EntryClient, RPC_ENTRY } from "@earendil-works/pi-coding-agent/rpc-entry";
```

`RpcClient` 支持 `start`/`stop`、`onEvent`、全部核心 RPC 命令方法、请求超时、
进程退出/错误诊断、`promptAndWait`/`waitForIdle`/`collectEvents`，以及 LF 分帧、
CRLF 清理、UTF-8 分片和 U+2028/U+2029 安全的 JSONL 行读取。`cliPath` 可指向可执行
文件或 Node JS 脚本，默认使用 `PI_CPP_BIN` / `pi-cpp`。

`rpc-entry` 模块提供 `RPC_ENTRY = true` 与同一 `RpcClient` 导出，避免在嵌入运行时中
直接启动 RPC 主循环。

## Conformance fixtures

`tests/fixtures/rpc/*.json` 保存归一化后的响应、事件流与 `extension_ui_request` 形状；
`scripts/rpc_conformance.py` 负责录制/回放并在每个 fixture 前检查覆盖全部 33 个上游 RPC 命令：

```bash
python3 scripts/rpc_conformance.py --binary ./build/pi-cpp
python3 scripts/rpc_conformance.py --binary ./build/pi-cpp --record
python3 scripts/rpc_conformance.py --binary ./build/pi-cpp --filter extension-ui
```

现有 fixtures：

- `01_state_models.json`：状态、模型、thinking、session、queue、prompt、统计、导出、fork/clone 等；
- `02_prompt_queue_io.json`：队列/模式切换、bash、session tree/entries、set_session_name、prompt 等；
- `03_extension_ui.json`：扩展 UI 请求形状与超时输入场景；
- `04_errors_and_edges.json`：错误响应、非法参数、会话边界与无 prompt 命令；
- `05_extension_ui_cancel_and_full.json`：扩展 UI 取消/pre-abort、notify/status/widget 可选字段与全量 UI 方法（包括主题修改被拒绝的断言）；
- `06_async_queue_cancel_recovery.json`：异步 prompt 队列、steer/followUp、abort 取消与后续恢复流程。

runner 支持 `ui_responses` 映射取消/超时响应、`delayed`/`await_settle` 异步命令步骤，并在 prompt 返回错误时立即结束等待；`04/05/06` 均通过录制与回放验证。

`tests/rpc_test.py` 另外包含 `test_rpc_client_compat`（真实嵌套启动 `pi-cpp --mode rpc` 验证
RpcClient 全链路）与 `test_extension_ui_details`（验证 pre-abort、input timeout、可选字段省略、
pasteToEditor 与结果值语义）。`rpc_conformance` 已纳入 ctest。

## 扩展 UI 细节

- `ctx.ui.select/confirm/input` 的 `signal` 已中止时直接短路，不发出 UI 请求；
- `ctx.ui.input` 透传 `opts.timeout` 到 RPC `extension_ui_request`，由宿主超时返回 undefined；
- `ctx.ui.notify(msg)` 未指定类型时不输出 `notifyType`；
- `ctx.ui.setStatus(key, undefined)` / `ctx.ui.setWidget(key, undefined)` 清除时省略对应字段；
- `ctx.ui.pasteToEditor(text)` 委托 `set_editor_text`；
- `ctx.ui.getEditorComponent()` 在 RPC 模式返回 undefined；主题运行时子系统明确不做，`setTheme`（以及插件对 `noopTheme` 的修改、资源 `themePaths`）会直接抛出 `Theme runtime is not supported in pi-cpp`，扩展修改主题将失败/崩溃；`getAllThemes()` 返回 `[]`。

## 测试状态

- `ctest --test-dir build --output-on-failure`：14/14 通过（含 `keybindings` 与 `rpc_conformance`）；
- `tests/test_keybindings.cpp` 覆盖键位归一化、legacy 迁移、平台默认、覆盖/禁用、冲突与 resolved 映射；
- 阶段 2 补充 `ExternalSchemaResolver` 真实 HTTP 路径（超时/缓存/大小上限/拒绝非 http(s)）与 provider 边缘测试。
