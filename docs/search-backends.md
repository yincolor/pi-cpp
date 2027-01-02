# grep / find 搜索后端（ripgrep / fd）

pi-cpp 的 `grep` 与 `find` 工具与上游 pi 保持一致，直接调用 `ripgrep`（`rg`）与 `fd`，不再构建 mtgrep/fnd 原生后端，也不保留内置 C++ 搜索回退。

与上游依赖下载不同，pi-cpp 在源码树 `third_party/fd` 与 `third_party/ripgrep` 中随项目分发预编译的 Linux/Windows x86_64、aarch64 以及 macOS arm64 可执行文件：构建时复制到 `build/libexec/pi-cpp/bin/` 供测试使用，安装时随 deb/rpm 或 `cmake --install` 安装到 `<prefix>/libexec/pi-cpp/bin/`。因此正常运行不依赖系统已安装的 `rg`/`fd`，也无需联网下载。

## 可执行文件查找

`grep` 查找 `rg`，`find` 查找 `fd`（同时兼容 Debian/Ubuntu 的 `fdfind` 命令名）。查找顺序：

1. `PI_CPP_TOOLS_DIR`（显式覆盖目录，主要用于测试/便携部署）
2. 随 pi-cpp 安装的内置目录：`<exeDir>/libexec/pi-cpp/bin`（构建树）与 `<exeDir>/../libexec/pi-cpp/bin`（安装后的 `<prefix>/bin/pi-cpp`）
3. `<agentDir>/bin/` 下的二进制（`agentDir` 由 `PI_CPP_AGENT_DIR` 指定，默认 `~/.config/pi-cpp`）
4. `PATH`

内置可执行文件覆盖 Linux/Windows 的 x86_64 与 aarch64 以及 macOS arm64；其他平台（例如 macOS Intel）或内置文件缺失时会继续回退到 `<agentDir>/bin` 与 `PATH`。

若找不到二进制，工具返回与上游一致的错误：

- `ripgrep (rg) is not available and could not be downloaded`
- `fd is not available and could not be downloaded`

当前 pi-cpp 不会自动下载缺失的工具；如需在未内置的平台使用，请通过系统包管理器安装 `rg`/`fd` 并保证在 `PATH` 中，或将其放到 `<agentDir>/bin/`。

## grep

调用参数与上游 `grep.js` 对齐：

```text
rg --no-config --json --line-number --color=never --hidden
   [--ignore-case] [--fixed-strings]
   [--glob <glob>] [--context <n>]
   -- <pattern> <searchPath|.>
```

- 目录搜索时以目标目录为 cwd 并传 `.`；单文件搜索时传文件绝对路径。
- `glob` 会去掉开头的 `./`（保留 `!` 否定前缀），直接传给 `rg --glob`；因此上游的 glob 优先级语义（正 glob 覆盖 `.gitignore` 规则）与 ripgrep 原生一致。
- 流式解析 ripgrep JSON 事件中的 `match` / `context`；支持 `text` 与 base64 `bytes` 路径/行内容解码。
- 达到 `limit`（默认 100）后仅保留该匹配及紧随的 context 窗口，遇到下一处匹配立即终止子进程并附加 limit 通知。
- 每行截断 500 字符，输出最多 50KB；超限时生成与上游一致的 `details.truncation`、`details.matchLimitReached`、`details.linesTruncated` 及通知文本。
- ripgrep 退出码非 0/1 时转换为工具错误并附带 stderr。

## find

调用参数与上游 `find.js` 对齐：

```text
fd --color=never --hidden
   [--no-require-git]
   --glob --max-results <limit+1>
   [--full-path]
   [--ignore-case]          # 相对路径 pattern 且 pattern 全小写时
   -- <pattern> <searchPath>
```

- 若搜索目录及其祖先没有 `.git`，追加 `--no-require-git`。
- pattern 去掉开头的 `./`；包含 `/` 时视为路径模式并启用 `--full-path`；相对路径模式会把转义后的搜索根目录拼到 pattern 前（与上游一致），全小写 pattern 启用大小写不敏感。
- Windows 上路径模式使用 `fd` 全量列举并由工具层 glob 匹配（与上游 Windows 路径分支近似）。
- 结果路径相对化并保留尾部 `/`；不做额外排序，由 `fd` 顺序决定。
- 默认上限 1000 条、输出最多 50KB；达到上限或截断时附带与上游一致的 `details.resultLimitReached` / `details.truncation` 及通知文本。
- `fd` 退出码非 0 且无结果时转换为工具错误并附带 stderr。

## 测试

- `tests/test_tools.cpp::testGrepFindLs`：清空 `PATH` 并隔离 `<agentDir>`，验证实际使用构建树 `libexec/pi-cpp/bin` 中的内置 `rg`/`fd`，并覆盖隐藏文件、`.gitignore`、glob、context、limit、路径模式、截断与错误。
- `tests/test_tools.cpp::testNativeSearchBackends`：通过 `PI_CPP_TOOLS_DIR` 注入伪 `rg`/`fd`，验证查找优先级、ripgrep JSON 解析、`fd` 相对路径输出与 limit 逻辑。
- `tests/test_tools.cpp::testDefaultTools`：工具列表不变。

## 已知限制

- 运行时优先使用随包分发的内置 `rg`/`fd`；不在内置支持列表内的平台需自备二进制或回退到 `<agentDir>/bin`/`PATH`。当前不自动下载。
- 构建与运行不再需要 pcre2/lzma/liburing/jemalloc。
- 每次工具调用启动子进程；`grep`/`find` 使用流式解析，达到 limit 后可提前终止搜索。
- 仓库中 `third_party/mtgrep` 与 `third_party/fnd` 目录保留作历史源码，不再参与构建或安装；内置 `fd`/`ripgrep` 的许可证与版本文件随安装包安装在 `share/doc/pi-cpp/licenses/`。
