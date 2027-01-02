# Packages（本地目录与 git 源）

pi-cpp 有两套互补的包机制，均**不依赖 Node.js/npm**（2027-01-02 决定移除 npm 源与 pi 兼容清单）：

1. **`settings.packages` 资源包**（推荐）：在 settings 中声明本地目录或 git 仓库，包内提供插件/
   skills/prompts 资源，由启动装配注入加载列表。
2. **原生包 CLI**（`pi-cpp packages add|remove|list|info|validate|update`）：在 `pi-cpp-package.json`
   清单下管理本地目录/归档/受管包（历史能力，保留自有格式）。

## 1. `settings.packages` 资源包

- 读取用户 `settings.json` 与受信任项目 `.pi-cpp/settings.json` 的 `packages` 数组；
  source 可为本地目录路径或 git URL（`git:host/path`、`git+https://...`、ssh/scp 风格）。
  `npm:` source 已移除，解析时返回明确错误：
  `npm package sources are not supported; use a local directory or git source`。
- 每个包在根目录 `package.json` 中使用 pi-cpp 自有清单：

```json
{
  "name": "my-plugin-pack",
  "version": "1.0.0",
  "pi-cpp": {
    "plugins": ["index.ts"],
    "skills": ["skills"],
    "prompts": ["prompts"]
  }
}
```

  - `pi-cpp.plugins` 为插件入口路径数组（文件或含 `index.{ts,js,...}` 的目录）；`skills`/`prompts`
    为资源路径数组，支持 `!`/`+`/`-` 模式。
  - 未声明清单字段（或没有 `package.json`）时按约定发现：`plugins/`（插件源码）、`skills/`（含
    `SKILL.md` 的目录）、`prompts/`（`.md`）。
  - 旧 `package.json` 的 `"pi": {...}` 清单不再支持，会输出迁移诊断：
    `package.json "pi" manifest is no longer supported; use "pi-cpp" with plugins/skills/prompts`。
- 资源过滤：settings `packages` 条目可为对象 `{ "source": "...", "autoload"?: bool, "plugins"?: [...],
  "skills"?: [...], "prompts"?: [...], "themes"?: [...] }`；路径模式支持 `+path` 精确包含、
  `-path` 精确排除、`!pattern` glob 排除；项目级 `autoload: false` 作为对用户级包配置的增量过滤。
- 安装位置：git 源缓存到用户 `<agentDir>/git/...` 或项目 `<cwd>/.pi-cpp/git/...`，走
  `git clone`/`fetch`/`checkout`，不再执行 `npm install` 或安装 `node_modules` 依赖。
- 缺失远端源在 resolve 时自动安装（离线模式 `PI_OFFLINE=1` 或 `--offline` 跳过）；失败记录到
  `installFailures`/配置诊断，不阻塞启动。
- 启动装配把解析结果追加到插件/skill/prompt 路径（受 `--no-plugins`/`--no-skills`/
  `--no-prompt-templates` 控制）；插件入口交给 `PluginHost`（见 [`plugins.md`](plugins.md)）。
- `pi-cpp config [-l|--local] [-a|--approve] [--json]` 列出并切换包内资源（写入 settings 对应过滤键，
  如 `"plugins": ["-plugins/pkg.ts"]`）与包外资源；项目作用域配置与存储受项目 trust 门控。

## 2. 原生包 CLI（`pi-cpp-package.json`）

- 清单文件为包根目录 `pi-cpp-package.json`（旧 `pi-package.json` 被拒绝并提示
  `legacy pi-package.json is no longer supported; rename to pi-cpp-package.json`）：

```json
{
  "name": "pi-squeeze",
  "version": "1.0.0",
  "description": "…",
  "license": "MIT",
  "resources": { "plugins": ["plugins/pi-squeeze"] }
}
```

  - `resources` 支持 `plugins` / `skills` / `prompts`（旧键 `extensions` 报错提示改用 `plugins`）；
    省略 `resources` 时自动发现 `plugins/`、`skills/`、`prompts/` 目录。
- 支持本地目录与 `.zip` / `.tar` / `.tar.gz` 归档；安装到用户/项目作用域 `packages/` 受管目录，
  状态记录在 `packages.json`。`packages validate <dir|pi-cpp-package.json> --json` 校验清单。
- 包内资源条目通过 `plugins list --json` 与插件宿主可见；`examples/packages/` 提供三个示例包
  （`billion-context`、`pi-caveman` 为 skill+prompt 资源包，`pi-squeeze` 为自有 QuickJS 插件）。

## 3. 测试与验收

- `tests/rpc_test.py::test_pi_config_cli`：`pi-cpp config` 列表/切换/作用域与包过滤（`plugins` 键）。
- `tests/rpc_test.py::test_example_plugin_packages`：示例包 `validate` / `add` / `list` 与资源发现。
- `tests/rpc_test.py::test_cli_extension_resources`、`test_reload_hot_reload`：`--plugin` 显式插件加载与
  `reload` 后重新发现 `plugins/`。
- 插件清单与发现规则详见 [`plugins.md`](plugins.md)，npm 源与旧 `pi` 清单已移除。
