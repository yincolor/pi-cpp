# RPC 协议与 Conformance Fixtures

pi-cpp 的 RPC 模式（`--mode rpc`）是主要对外接口：stdin/stdout 上的 JSONL 请求、响应与事件流，
覆盖会话、prompt/排队、模型/思考级别、设置、会话树、扩展 UI、媒体、统计、导出与插件诊断等命令。
`extension_ui_request` / `extension_ui_response` 事件名保持现有协议不变。协议细节以 `src/runtime/src/rpc.cpp`
与 `tests/rpc_test.py` 为准；插件可用的 UI/会话 API 见 [`plugin-api.md`](plugin-api.md)。

## Conformance fixtures

`tests/fixtures/rpc/*.json` 保存归一化后的响应、事件流与 `extension_ui_request` 形状；
`scripts/rpc_conformance.py` 负责录制/回放并检查 fixture 覆盖的 RPC 命令集合：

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
- `05_extension_ui_cancel_and_full.json`：插件 UI 取消/pre-abort、notify/status/widget 可选字段与完整 UI 方法集；
- `06_async_queue_cancel_recovery.json`：异步 prompt 队列、steer/followUp、abort 取消与后续恢复流程。

runner 支持 `ui_responses` 映射取消/超时响应、`delayed`/`await_settle` 异步命令步骤，并在 prompt 返回错误时立即结束等待；`04/05/06` 均通过录制与回放验证。

`tests/rpc_test.py` 另外包含 `test_extension_ui_details`（验证 pre-abort、input timeout、可选字段省略、
`setEditorText` 与结果值语义）；插件夹具位于 `tests/fixtures/rpc/plugins/`（`definePlugin` 自有 API），
`rpc_conformance` 已纳入 ctest。

## 插件 UI 细节

以下行为由 `ctx.ui` 与 RPC `extension_ui_request` 共同定义（详见 [`plugin-api.md`](plugin-api.md) §3.8）：

- `ctx.ui.select/confirm/input` 的 `opts.signal` 已中止时直接短路（不发出 UI 请求）；
- `opts.timeout` 透传为 `extension_ui_request` 的 `timeout`，超时由宿主返回 `undefined`/`false`；
- `ctx.ui.notify(msg)` 未指定类型时不输出 `notifyType`；
- `ctx.ui.setStatus(key, undefined)` / `ctx.ui.setWidget(key, undefined)` 清除时省略对应字段；
- 主题运行时明确不做：插件 API 不暴露主题编辑；资源 `themePaths` 仅记录，不会渲染。

## 测试状态

- `ctest --test-dir build --output-on-failure`：21 项（portable 15 项；含 `rpc_conformance`、`api_docs`）；
- `tests/test_keybindings.cpp` 覆盖键位归一化、legacy 迁移、平台默认、覆盖/禁用、冲突与 resolved 映射；
- `ExternalSchemaResolver` 覆盖真实 HTTP 路径（超时/缓存/大小上限/拒绝非 http(s)）与 provider 边缘测试。
