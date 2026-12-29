# 扩展（pi-agent 兼容 QuickJS 运行时）

pi-cpp 使用内嵌 QuickJS 直接加载 pi-agent 风格的 TypeScript/JavaScript 扩展。旧的
「可执行扩展协议」（`extension.json` + 外部进程 + JSONL JSON-RPC）已在 M4 废弃并归档到
`tmp/废弃自研协议/`，主线不再扫描 `.pi-cpp/extensions` 或加载 `extension.json`。

- 扩展 API、发现规则、虚拟模块、Node 内建兼容与限制：[`pi-extensions.md`](pi-extensions.md)
- 事件与拦截钩子：[`extension-events.md`](extension-events.md)
- 迁移方案与里程碑：[`plan-quickjs-extensions.md`](plan-quickjs-extensions.md)
- Node 兼容矩阵：[`node-compat.md`](node-compat.md)

## 发现规则（摘要）

1. 项目：`<cwd>/.pi/extensions/`（仅项目受信任时加载；`--approve` 可覆盖）
2. 用户：`<agentDir>/extensions/`
3. 额外路径：settings `extensions`（受 `excludedPaths`/`excludePatterns` 控制）
4. 显式路径：`-e/--extension <path|builtin:name>`（可重复；相对路径按 cwd 解析；临时 scope，
   不受 `extensions` 排除项影响，且在 `--no-extensions` 下仍加载）
5. packages：settings `packages` 解析的原版 pi-agent 扩展 package（`package.json` `pi.extensions` 路径）

每个条目可以是 `*.ts`/`*.js`/`*.mts`/`*.cts`/`*.mjs`/`*.cjs` 文件，或目录：
- 目录含 `package.json` 且 `pi.extensions` 为数组时，加载其中声明的相对路径；
- 否则加载 `index.{ts,js,mts,cts,mjs,cjs}`。
- `package.json` 的 `pi.native` 仅解析并输出「不支持」诊断（不做 pi-rust native 协议）。
- 若检测到旧目录 `<cwd>/.pi-cpp/extensions`，stderr 输出一次性移除提示。

## 运行时选择

`--extension-runtime quickjs|node|auto`（默认 `auto`；也读 `PI_EXTENSION_RUNTIME` 与
settings `extensionRuntime`，优先级 CLI > env > settings）。默认自包含优先：先用内嵌 QuickJS；
扩展声明 `pi.runtime == "node"` 或包含 `.node` addon 时直接用系统 Node，否则 QuickJS 加载失败
（如不支持的 Node 模块/导出）时自动用系统 Node 重新加载；Node 不可用则保留 QuickJS 诊断。
`quickjs`/`node` 为严格模式，不互相回退。详见 [`pi-extensions.md`](pi-extensions.md)。

## 启动网络与诊断

- `--offline`：等同 `PI_OFFLINE=1`（并设 `PI_SKIP_VERSION_CHECK=1`），在任何子命令/网络操作之前生效：
  内置目录刷新（`update models`）、packages 安装/更新等启动期网络动作全部跳过。
- `--verbose`：打印一行启动详情（provider/model/thinking/cwd/agent-dir/session/扩展数）到 stderr；
  TUI 会把它转发给 RPC 子进程。settings 的 `quietStartup`（`false` / `"header"` / `true`）控制
  TUI 启动输出，`--verbose` 覆盖该设置（始终显示头部与明细），语义与上游一致；
  详见 [`tui.md`](tui.md)。

## CLI

```bash
pi-cpp extensions list [--json]
pi-cpp extensions info <name|path> [--json]
pi-cpp extensions validate <path> [--json]
```

CLI 按上述 pi 入口规则扫描并校验 `package.json` 的 `pi.extensions` / `index.*`，
输出 `entryPoints` 与诊断；旧 `extension.json` 校验逻辑已随旧宿主归档。


## 扩展生态抽样

- `scripts/smoke_pi_examples.py` 可将 pi 官方 examples 的顶层 `.ts` 扩展复制到临时项目并一次性
  加载验证（不修改 examples 目录），支持 `--runtime quickjs|node|auto`。
- 2026-12-25 基线：70/70 在 QuickJS 与 Node 后端加载成功；QuickJS shim 覆盖见
  `docs/pi-extensions.md` §7。
- `scripts/smoke_pi_npm.py` 用于真实 npm `keywords:pi-package` 扩展抽样：从 registry 下载 tarball、
  在隔离临时目录解包/可选 `npm install --ignore-scripts`、按 `pi.extensions`/`extensions/`/
  `index.*` 加载并统计结果；支持 `--runtime quickjs|node|auto`、`--count`、`--packages`、
  `--max-deps`、`--npm-cache`、`--json-out`、`--keep`。抽样只验证加载/命令注册，不执行不可信包脚本。
