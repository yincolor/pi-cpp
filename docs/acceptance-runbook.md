# pi-cpp 验收手册（2027-01-02 版）

> 本手册覆盖当前 harness（RPC 主入口 + `pi-cpp` 插件 API）的可执行验收步骤。插件机制与完整 API
清单见 [`plugins.md`](plugins.md) 与 [`plugin-api.md`](plugin-api.md)；能力与已知限制见
[`capabilities.md`](capabilities.md)。

## 1. 本地自动化验收（无外部依赖）

```bash
cmake --preset dev                 # 或 release / sanitizer / coverage
cmake --build build -j
ctest --test-dir build -LE pty -j  # 容器/无 /dev/pts 环境：19 项
ctest --test-dir build -j          # 有 PTY 环境：20 项（含 rpc）
ctest --test-dir build -L portable # Windows/受限环境：14 项
```

- 20 项测试：`sse`、`js_module`、`js_loop`、`ts_strip`、`keybindings`、`plugins`、`js_runtime`、
  `catalog`、`config`、`core`、`agent`、`tools`、`session`、`ai_mock_sse`、`rpc`、`rpc_conformance`、
  `evals`、`models_refresh`、`mock_remote_mcp_protocol`、`mock_remote_mcp`。
- `rpc` 需要可用 PTY（`/dev/pts`）；`plugins` 为插件 API 单测（含异步 `ctx.exec` 与看门狗）。
- `mock_remote_mcp*` 的远程 MCP 夹具用 Node 运行（仅测试夹具需要 Node，非插件运行时依赖）。

## 2. 插件 API 验收（`pi-cpp` 自有 API）

完整编写流程与配置见 [`plugins.md`](plugins.md) §3–§5；以下为最小验收脚本。

1. 建一个项目插件 `<cwd>/.pi-cpp/plugins/accept/index.ts`：

```ts
import { definePlugin, schema } from "pi-cpp";

export default definePlugin({
  name: "accept",
  setup(api) {
    api.registerTool({
      name: "accept_probe",
      description: "probe host capabilities",
      parameters: schema.object({ text: schema.string() }, ["text"]),
      async execute(input, ctx) {
        const out = await ctx.exec("printf ok");
        ctx.fs.writeText("accept.txt", `${input.text}:${out.stdout}`);
        return { text: `accept:${ctx.fs.readText("accept.txt")}` };
      },
    });
    api.registerCommand("accept-cmd", {
      handler: async (_args, ctx) => {
        ctx.ui.notify("accept-cmd", "info");
        return "accept done";
      },
    });
  },
});
```

2. 启动 RPC（需要 PTY）：

```bash
pi-cpp --mode rpc --approve --cwd <workdir> --agent-dir <agentdir>
```

   发送 `{"id":"1","type":"prompt","message":"/accept-cmd"}`，应收到 `extension_ui_request`
   (`method: notify`) 与 `response`；通过 mock/真实 provider 触发工具调用应返回 `accept:...`。
3. 验证 trust 门控：去掉 `--approve` 且未记录信任时，项目 `.pi-cpp/plugins` 不加载并输出忽略提示。
4. 验证旧格式拒绝：默认导出普通函数（非 `definePlugin`）的入口会被跳过并输出诊断；`import "node:fs"`
   因无 Node 内置模块而加载失败并输出诊断。
5. 看门狗：`PI_CPP_PLUGIN_TIMEOUT_MS=150` 下运行 `while(true){}` 插件工具应报
   `JavaScript execution timed out ... (possible infinite loop)`，后续命令仍可执行。
6. 包清单：`examples/packages/*` 使用 `pi-cpp-package.json`；`package.json` 使用 `"pi-cpp": {"plugins": [...],
   "skills": [...], "prompts": [...]}`；旧 `"pi"`/`pi-package.json` 被拒绝并给出迁移诊断。

## 3. RPC 协议验收

- 自动化：`ctest --test-dir build -R '^(rpc|rpc_conformance)$'`（夹具位于 `tests/fixtures/rpc/`，
  插件夹具在 `tests/fixtures/rpc/plugins/`，通过 `.pi-cpp/plugins/rpc-conformance` 加载）。
- 手工：通过本地 mock SSE server 运行 `tests/rpc_test.py` 中的核心用例；关注流式事件顺序、
  UI 请求/应答、`reload`/`new_session`、session 持久化与导出。

## 4. 真实 provider 与外部 MCP/OAuth（需用户提供凭据/服务，按需执行）

- Provider：在 `<agentDir>/settings.json` / `models.json` / `auth.json` 配置账号（或环境变量 API key），
  运行 `pi-cpp -p "hi"` 与 `--mode rpc` 验证流式、工具调用、重试/取消；至少一个非 DeepSeek provider。
- MCP：`<agentDir>/mcp.json` 配置真实 MCP server（stdio 或 Streamable HTTP + OAuth），验证工具发现、
  exposure 策略、OAuth 登录流程；本地等价自动化见 `mock_remote_mcp` 测试。
- 结果记录到提交说明或 `ToDo.md`；当前仓库不附带真实接口自动化脚本。

## 5. TUI / 终端人工验收（按需）

- 参考 `docs/terminal-acceptance.md` 与 `docs/tui.md`；核对 Markdown 渲染、树折叠、搜索、
  输入/补全、`/reload`、`/share`、`/bug`、粘贴/外部编辑器、resize 与鼠标滚轮。
