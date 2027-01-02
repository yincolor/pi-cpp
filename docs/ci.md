# CI 与跨平台构建

pi-cpp 使用 GitHub Actions 运行 Linux/Windows 双端构建与测试：`.github/workflows/ci.yml`（macOS 构建已按需求移出 CI）。

当前状态（2026-12-31）：GitHub Actions CI 已全部通过——`linux` 全量 `ctest` 15/15、
`windows` MSVC portable + 便携 ZIP 校验、`package-debian12` 全量 `ctest` 15/15 与 deb/rpm/tar 打包冒烟。
**2027-01-01 增补（2027-01-02 CI 首跑已全部成功，用户确认）**：测试全集 23 项（CI 环境注册 21 项，`smoke_pi_examples`/`audit_pi_ext_exports` 依赖本地 `tmp/` 上游源码仅本地注册；新增 `catalog`/`config`/`evals`/
`models_refresh`/`mock_remote_mcp_protocol`/`mock_remote_mcp`/`audit_pi_ext_exports`/
`smoke_pi_examples`），并新增三个 job：
- `sanitizer`：ASan+UBSan 构建（`-DPI_CPP_SANITIZE=address,undefined`）+ portable 测试集（60 分钟上限）。
- `coverage`：`scripts/coverage.sh`（gcov/lcov，过滤 third_party/_deps），无阈值门禁，报告上传 artifact。
- `benchmark`：`scripts/bench.py`（`--version`/`--list-models`/RPC 启动三场景，3 次取中位 wall time 与 maxrss），只记录基线不设阈值，产物上传 artifact。
- 本地环境限制注记：`rpc`（PTY）在无 `/dev/pts` 的容器不可用（`ctest -LE pty`），`pi_ext` 需正常证书环境，`ai_mock_sse` 在代理环境下需 `NO_PROXY=127.0.0.1,localhost`（CTest 已内置该 ENVIRONMENT）。
本轮同时清理了 Windows MSVC 编译/告警（OpenSSL/FTXUI/simdjson）并修复 Debian 12 缺少 Node 与
`test_extension_prompt_order` 时序竞态。


## CI 矩阵

| Job | 运行环境 | 配置 | 测试范围 |
| --- | --- | --- | --- |
| `linux` | `ubuntu-latest` | GCC + Ninja + Release，安装 curl/OpenSSL/zlib/zstd/PNG/JPEG/WebP 开发包（搜索工具使用仓库内置 `fd`/`rg`） | 完整 `ctest`（CI 注册 21 项：`smoke_pi_examples`/`audit_pi_ext_exports` 依赖本地 `tmp/` 上游源码，仅本地注册；本地全集 23 项） |
| `windows` | `windows-latest` | MSVC（CMake 默认 Visual Studio 生成器 x64）+ vcpkg `curl`/`openssl`/`zlib`/`zstd`/`libpng`/`libjpeg-turbo` + Release | `ctest -L portable`（15 项）、`--version`/`--help` 冒烟、生成并校验 Windows ZIP（含 `pi-cpp.exe`/`fd.exe`/`rg.exe`） |
| `package-debian12` | `debian:12` 容器 | GCC + Ninja + Release，DPKG/RPM 打包工具 + `nodejs`（`pi_ext` fork 与 `RpcClient` `.mjs` 需要；测试与打包使用仓库内置 `fd`/`rg`，不安装系统 ripgrep/fd-find） | 完整 `ctest`（CI 注册 21 项：`smoke_pi_examples`/`audit_pi_ext_exports` 依赖本地 `tmp/` 上游源码，仅本地注册；本地全集 23 项）+ CPack 生成 deb/rpm/通用 tar.gz + tar 包解压冒烟 + DEB 安装冒烟 + RPM 元数据检查 |
| `release` | `ubuntu-latest` | 仅 `v*` tag 触发 | 发布 `package-debian12`（deb/rpm/tar.gz）与 `windows`（ZIP）产物到 GitHub Release |

此外 `.github/workflows/real-provider.yml` 为手动触发的真实厂商 key 冒烟测试
（`workflow_dispatch`，可选 provider/model 与 `dry_run`，运行 `scripts/real_provider_e2e.py`；
缺少对应 secret 的厂商自动 skipped；选择 `dry_run` 时只输出计划、不要求凭据也不发网络请求），
与常规 CI 分离。凭据矩阵、真实运行命令与外部验收记录模板见
[acceptance-runbook.md](acceptance-runbook.md)。

`CXX`/平台说明：

- Windows 在 CMake 中自动定义 `NOMINMAX`、`WIN32_LEAN_AND_MEAN`、
  `_CRT_SECURE_NO_WARNINGS`，避免 Windows SDK 的 `min`/`max` 宏干扰标准 C++17 代码。
- 依赖来源：`simdjson`/`Asio`/`FTXUI`/`quickjs-ng` 由 CMake `FetchContent` 在配置阶段从
  `codeload.github.com` 下载固定版本压缩包并校验 SHA256（脚本在 `cmake/`，缓存于
  `build/_deps/`）；其余第三方库 vendored 在 `third_party/`；curl 由系统/vcpkg 提供。CI 需要
  允许配置阶段访问 `codeload.github.com`；离线复用缓存可加 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`。
  CI 通过 `actions/cache` 缓存 `build/_deps/`，key 由 `cmake/*.cmake` 和 `CMakeLists.txt` 哈希生成；
  每次 job 结束上传 `build/Testing/Temporary` 日志；Debian 12 job 上传 deb/rpm/tar.gz 产物，
  Windows job 上传 ZIP 产物。
- `third_party/fd` 与 `third_party/ripgrep` 内置 Linux/Windows x86_64、aarch64 以及 macOS arm64 的预编译可执行文件；
  构建阶段自动复制到 `build/libexec/pi-cpp/bin/`，测试优先使用这些内置工具，不依赖 CI runner/容器安装
  `ripgrep`/`fd-find`。安装包安装到 `libexec/pi-cpp/bin/`。
- Windows 后端仍不启用 POSIX Node 子进程；Windows CI 只运行跨平台单元/协议测试。
  `tools`（依赖 POSIX shell 脚本）、`pi_ext`、`rpc` 等集成测试在 Linux CI 覆盖。

## CTest 标签

| 标签 | 测试 |
| --- | --- |
| `portable` | `sse`、`js_module`、`js_loop`、`ts_strip`、`js_runtime`、`agent`、`session`、`core`、`ai_mock_sse` |
| 无标签（POSIX/集成） | `pi_ext`、`tools`、`rpc` |

本地只运行跨平台测试：

```bash
ctest --test-dir build -L portable --output-on-failure
```

Windows 多配置生成器需要加 `-C Release`。

## 测试环境可移植性

- `tests/test_compat.hpp` 提供 `testSetEnv`/`testUnsetEnv`，在 MSVC 使用
  `_putenv_s`，避免测试直接依赖 POSIX `setenv`/`unsetenv`。
- `tests/test_core.cpp` 的 `!command` 凭据测试使用 `!echo cmd-key`，在
  `/bin/sh` 与 `cmd.exe` 下行为一致。
- `src/runtime/src/mcp_cli.cpp` 的 Windows TUI 输入回退使用标准库
  `std::this_thread::sleep_for`，不再依赖未声明的 `Sleep`。
- 构建与完整测试要求系统提供 OpenSSL、zlib、zstd、libpng、libjpeg 开发文件（CMake 缺失时直接
  报错）。CI 的 Linux/`package-debian12`/Windows job 均安装对应开发包；`tests/mock_http_test.py`
  的 zstd 解码也依赖 libzstd。

## 打包与发布

- `CMakeLists.txt` 使用 `PI_CPP_PACKAGE_VERSION`（默认 `0.1.0`）作为项目版本；推送 `vX.Y.Z` tag 时
  `package-debian12` job 自动改用 tag 版本并生成 `pi-cpp_<ver>_amd64.deb`、
  `pi-cpp-<ver>-1.x86_64.rpm` 与通用 `pi-cpp-<ver>-Linux.tar.gz`；Windows job 生成
  `pi-cpp-<ver>-win64.zip`（ZIP 内含 `bin/pi-cpp.exe` 与 `libexec/pi-cpp/bin/{fd,rg}.exe`）。
- 新增/修改 tag 会由 `release` job 通过 `gh release create/upload` 发布到对应 GitHub Release（需要该 job
  的 `contents: write` 权限，使用自带 `GITHUB_TOKEN`）。
- 本地复现打包：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPI_CPP_PACKAGE_VERSION=0.1.0
cmake --build build -j4
cd build && cpack -G DEB && cpack -G RPM && cpack -G TGZ
# Windows 生成器可在 build 目录执行：cpack -C Release -G ZIP
```

## 已知限制

- Windows 未运行 POSIX 相关集成测试（`tools`/`pi_ext`/`rpc`）；macOS 构建已按需求移出 CI，
  代码仍保留 macOS 可移植性分支但不再由 CI 验证；macOS arm64 已内置 `fd`/`rg`，macOS Intel
  会回退到 `<agentDir>/bin` 或 `PATH`。
- 发布产物包含 Debian 12 容器构建的 deb/rpm/通用 tar.gz 与 Windows ZIP；RPM 除 Debian 12 外已在
  CentOS Stream 9 podman 容器中验证打包、安装与内置 `fd`/`rg` 搜索工具运行，其他 RPM 发行版仍需按需实测。
  未包含 macOS 安装包或 Homebrew/npm 包（见 `docs/install.md`）。
- Windows 原生 TUI 与 macOS 终端尚无实机验收；终端图片协议自动探测矩阵由 Linux PTY 集成测试覆盖
  （Kitty/iTerm2/Unicode 半块及环境变量 auto 分支），实机验收清单见 `docs/terminal-acceptance.md`，
  执行步骤与记录模板见 `docs/acceptance-runbook.md`。
