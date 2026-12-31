# pi-agent 扩展 package 包（复用原版）

> 决策变更（2026-12-27）：**不再维护自研 `pi-package.json` 资源包格式与自研远程市场**。
> pi-cpp 改为直接复用原版 pi-agent 的插件扩展 package 包：settings `packages` 数组 +
> npm / git / 本地目录三种 source + `package.json` `pi.extensions` 发现（pi-cpp QuickJS
> 扩展加载器已支持 `pi.extensions`）。本页记录该复用方案；旧的本地资源包说明保留在文末
> 「历史（已废弃）」一节，仅作归档。

## 目标与范围

- 与原版 pi-agent `DefaultPackageManager` 对齐：读取 settings `packages`（global `settings.json`
  与 project `.pi/settings.json`），source 可为 npm 包名、git URL（`git+https://...`）或本地目录。
- 每个 package 用其根 `package.json` 的 `pi.extensions`（字符串数组，相对路径）定位扩展入口；
  未声明时按 `extensions/` 目录 / `index.ts|js|...` 约定发现。
- 安装/缓存位置与作用域沿用上游语义（user 到 `<agentDir>`、project 到 `<cwd>/.pi`），
  project 作用域需项目 trust。
- 资源类型：extensions、skills、prompt templates（后续按需）。
- npm 安装不执行 lifecycle scripts（沿用 pi-cpp 的 npm 抽样安全约束）；git 走 clone/pull。

## 当前状态（2026-12-27 已实现）

- QuickJS 扩展加载器支持 `package.json` `pi.extensions` 发现（见 `docs/pi-extensions.md`）；
  `smoke_pi_npm.py` 已能按 npm registry tarball 抽样并加载真实 pi-agent 扩展包。
- `src/runtime/src/packages_manager.hpp/.cpp`：解析/持久化 settings `packages` 数组（用户
  `settings.json` 与项目 `.pi/settings.json`，兼容项目 `.pi-cpp/settings.json` 读取），并实现
  原版 source 语义：
  - `npm:<name>[@version]`、git source（`git:host/path`、`git+...`、https/ssh/scp 风格）与本地
    目录；本地 source 写入 settings 时相对 scope 根目录规范化，按身份去重并保留对象的 filter。
  - npm/git 安装位置：user `<agentDir>/npm|git`，project `<cwd>/.pi/npm|git`；`npmCommand` 可
    覆盖命令；npm 安装/uninstall 与 git 依赖安装附加 `--ignore-scripts`（不执行 lifecycle
    scripts）；`PI_OFFLINE=1/true/yes` 跳过网络安装。
  - 资源解析：`package.json` 的 `pi.{extensions,skills,prompts,themes}` 优先，否则按
    `extensions/`、`skills/`、`prompts/` 约定发现；支持 settings 对象 filter 的
    `autoload` 与 `extensions/skills/prompts/themes` 路径/glob/`!`/`-`/`+` 模式。pi-cpp 当前只
    消费 extensions/skills/prompts（themes 在 pi-cpp 明确不做）。
  - 缺失包在 resolve 时自动安装（除非 offline），失败记录 `installFailures` / config 诊断，
    不阻塞启动；`update` 支持无参数全量、按 source/identity 匹配、npm 精确版本跳过与 git
    fetch/reset。
- config 接入：`RuntimeConfig.packages` 保留 user/project 作用域；package 资源在旧 native
  `resolvePackages` 之后追加到 `extensionPaths`/`skillPaths`/`promptTemplatePaths`，并遵守
  `--no-extensions`/`--no-skills`/`--no-prompt-templates`；project packages 仅在项目受信任时加载。
- 包内资源开关：`pi config [-l|--local] [-a|--approve] [--json]` 现在同时列出包内 extensions/skills/prompts/themes，标记 `[package: source]` 并切换 package filter（`+/-<relativePath>`），写入 settings `packages[].{extensions,skills,prompts,themes}`，保留其他字段；`--json` 资源项含 `source`/`relativePath`。
- CLI：`pi-cpp packages install <source> [-l|--local] [-a|--approve] [-na|--no-approve] [--json]`、
  `remove|uninstall`、`update [source]`、`list`（支持 `--scope`/`--local`/`--json`）；
  顶层 `pi-cpp install|remove|uninstall|list` 与 `pi-cpp update <source>` 为上游同名别名，等价于
  对应的 `packages` 子命令（`pi-cpp update` 自身仍是 `self|models|packages|all` 动作）；
  `-l` 写入 `<cwd>/.pi/settings.json`，项目作用域变更要求 `--approve` 或已保存 trust。旧
  `pi-package.json` 的 `add/info/enable/disable/validate` 子命令保留兼容，`remove/update/list`
  在存在旧 native 记录且不匹配新配置时回退旧语义。
- `DefaultPackageManager` shim：从抛不支持改为最小可运行语义（`resolve`/`reload`/
  `listConfiguredPackages`/`getInstalledPath`/`addSourceToSettings`/`removeSourceFromSettings`/
  `install(AndPersist)`/`remove(AndPersist)`/`update`/`resolveExtensionSources`/`setProgressCallback`），
  读取 settings 并用本地文件系统/同步进程实现本地/npm/git 安装、资源发现与管理。
- 测试：`tests/rpc_test.py::test_agent_packages_manager` 覆盖本地目录 install、settings 相对
  路径、`list --json`、RPC 加载包内 extension/skill/prompt、对象 filter（关闭 skills）、项目
  `--local` trust 拒绝/批准写入 `.pi/settings.json` 与 remove；旧
  `test_packages_and_extensions_cli` / `test_example_plugin_packages` 保持通过；
  `tests/test_pi_ext_host.cpp` 校验 `DefaultPackageManager.resolve()` 返回结构。
- 真实远端验收（2026-12-27，隔离临时 agent dir）：npm registry 安装 `npm:pi-squeeze`、
  `npm:billion-context-pi`、`npm:pi-caveman` 成功，隔离 RPC 加载三个真实扩展零 stderr 且命令
  注册正常；`npm:pi-caveman` 从 1.0.11 更新到 1.0.12 后 remove；GitHub 源
  `git:github.com/sorinirimies/pi-squeeze` clone/list/update/load/remove 通过。远端安装为手动
  验收，离线自动化仍以本地目录/fake source 为主。
- 真实 npm 定期冒烟（2026-12-31 复跑）：`scripts/smoke_pi_npm.py --pi-cpp build/pi-cpp
  --packages pi-caveman --runtime node --runtime-smoke` 通过（`pi-caveman@1.0.12`，loaded=1，
  commands=1，runtime=ok）。CI/本地可定期以 `--packages` 或 `--search` 重新运行；不执行 npm
  lifecycle scripts。
- 真实包加载同时补齐扩展 `agent_settled` 事件派发（`RpcServer::emitAgentSettled` 现在会转发到
  extension runner；`tests/rpc_test.py::test_pi_ext_quickjs` 断言该事件）。
- 已废弃：`pi-package.json` 资源包格式与旧 `packages add/.../validate` 自研 CLI 仍保留兼容
  但不再作为主线。


## 历史（已废弃）：pi-cpp 本地资源包

> 以下 `pi-package.json` 资源包格式、`packages add/remove/...` 自研 CLI 与对应测试为
> 2026-12-27 之前的方案，现已废弃；保留摘要以备追溯，完整实现记录见 `Done.md`/`GAPS.md`。

- 包根 `pi-package.json`：`{name, version, description?, license?, resources?}`；`resources`
  仅允许 `extensions`/`skills`/`prompts`，路径相对、无 `..`、位于包内；省略时自动发现
  `extensions/`/`skills/`/`prompts/`。
- 存储与作用域：user `<configDir>/packages.json` + `packages/<name>/`；project
  `<cwd>/.pi-cpp/packages.json`（需 trust）；本地目录原地引用，zip/tar/tar.gz 安全解压到
  managed 目录；user 与 project 同名冲突时 user 优先并诊断。
- CLI：`pi-cpp packages add/remove/list/info/enable/disable/update/validate`，支持
  `--scope/--json/--agent-dir/--cwd/--approve`；`doctor`/`/reload`/`extensions list/info/validate`
  集成；旧测试 `tests/rpc_test.py::test_packages_and_extensions_cli` 保持兼容但不再作为主线。
