# grep / find 原生搜索后端（mtgrep / fnd）

pi-cpp 的 `grep` 与 `find` 工具在 Linux 上直接使用两个开源项目作为搜索后端：

- `mtgrep`（`third_party/mtgrep`，AGPL-3.0）：`grep` 工具以 `--mode ripgrep --json` 调用，
  使用其多线程遍历、PCRE2/自研正则引擎、`.gitignore`/`.ignore` 规则与 ripgrep 兼容模式。
- `fnd`（`third_party/fnd`，AGPL-3.0）：`find` 工具以 `--mode=fd --hidden --no-require-git`
  调用，使用其 Linux `getdents64`/io_uring/工作窃取遍历引擎与 ignore 规则。

## 构建与查找

- `CMakeLists.txt` 在 Linux 且找到 `libpcre2-8`、`liblzma`、zlib、`liburing`、jemalloc 时构建
  `mtgrep` 与 `fnd` 可执行文件到构建目录（`build/mtgrep`、`build/fnd`），并作为 `pi-cpp`
  及工具测试的构建依赖。
- 运行时查找顺序：
  1. 环境变量 `PI_CPP_MTGREP` / `PI_CPP_FND`（必须指向可执行文件）
  2. `pi-cpp` 可执行文件同目录下的 `mtgrep` / `fnd`
  3. `PATH` 中的 `mtgrep` / `fnd`
- 若未找到二进制（例如非 Linux 平台或依赖缺失），自动回退到原有内置 C++ 搜索实现，
  保持跨平台可构建性。

## 工具语义映射

### grep

- 参数映射：`--mode ripgrep --color=never --no-config --hidden --json --sort path`，
  `ignoreCase` → `--ignore-case`，`literal` → `--fixed-strings`，pattern 通过 `-e` 传递。
- 目录搜索：以目标目录为进程 cwd、隐式根搜索；单文件搜索：以文件父目录为 cwd 并显式传文件名。
- 工具层解析 JSON `match` 事件，过滤任何 `.git` 路径组件；`glob` 过滤在工具层使用自身 glob
  语义执行（避免 `mtgrep -g` 覆盖 `.gitignore` 规则）。
- 结果仍由工具层统一执行 100 条匹配上限、每行 500 字符截断、context 上下文拼装、50KB 输出
  截断与 `details`/通知生成，保持与原有工具协议一致。
- `mtgrep` 退出码 2 时转为工具错误并附带 stderr 诊断。

### find

- 以搜索目录为 cwd 调用 `fnd --mode=fd --hidden --no-require-git --color=never`。
- 工具层剥离目录输出尾部 `/` 与 `./` 前缀，过滤 `.git` 路径组件，使用自身 glob 语义
  （大小写规则与原实现一致）过滤相对路径。
- 结果排序、1000 条上限、50KB 截断、通知与 `details` 与原工具保持一致。

## 测试

- `tests/test_tools.cpp::testGrepFindLs`：默认工具行为（忽略规则、hidden、glob、context、limit）。
- `tests/test_tools.cpp::testNativeSearchBackends`：通过 `PI_CPP_MTGREP`/`PI_CPP_FND` 注入
  伪后端脚本，验证原生路径的调用、JSON 解析、路径过滤与 limit 逻辑。
- `tests/test_tools.cpp::testDefaultTools`：工具列表不变。

## 已知限制

- `mtgrep`/`fnd` 为 Linux 专用实现；Windows/macOS 使用内置回退实现。
- 需要系统提供 PCRE2、lzma、zlib、liburing、jemalloc；缺失时 CMake 自动禁用原生后端。
- 当前每次工具调用启动子进程；进程内嵌入/流式提前终止尚未实现（`grep` 使用
  `--max-count=limit+1` 限制单文件输出，但仍会等待搜索结束）。
- `mtgrep`/`fnd` 采用 AGPL-3.0 许可证，分发时需遵守其许可证要求（原始 LICENSE/NOTICE 已随源码保留）。
