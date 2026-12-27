# CI 与跨平台构建

pi-cpp 使用 GitHub Actions 运行跨平台构建与测试：`.github/workflows/ci.yml`。

## CI 矩阵

| Job | 运行环境 | 配置 | 测试范围 |
| --- | --- | --- | --- |
| `linux` | `ubuntu-latest` | GCC + Ninja + Release，安装 curl/OpenSSL/zlib/zstd/PNG/JPEG/WebP/原生搜索依赖 | 完整 `ctest`（12 项） |
| `macos` | `macos-latest` | Apple Clang + Ninja + Release，Homebrew `curl`/`openssl@3`/`zstd` | 完整 `ctest`（12 项） |
| `windows` | `windows-latest` | MSVC（CMake 默认 Visual Studio 生成器 x64）+ vcpkg `curl:x64-windows` + Release | `ctest -L portable`（9 项）与 `--version`/`--help` 冒烟 |
| `package-debian12` | `debian:12` 容器 | GCC + Ninja + Release，DPKG/RPM 打包工具 | 完整 `ctest`（12 项）+ CPack 生成 deb/rpm + DEB 安装冒烟 + RPM 元数据检查 |
| `release` | `ubuntu-latest` | 仅 `v*` tag 触发 | 发布 `package-debian12` 产物到 GitHub Release |

此外 `.github/workflows/real-provider.yml` 为手动触发的真实厂商 key 冒烟测试
（`workflow_dispatch`，可选 provider/model，运行 `scripts/real_provider_e2e.py`，缺少对应 secret
的厂商自动 skipped），与常规 CI 分离。

`CXX`/平台说明：

- Windows 在 CMake 中自动定义 `NOMINMAX`、`WIN32_LEAN_AND_MEAN`、
  `_CRT_SECURE_NO_WARNINGS`，避免 Windows SDK 的 `min`/`max` 宏干扰标准 C++17 代码。
- 依赖来源：`simdjson`/`Asio`/`FTXUI`/`quickjs-ng` 由 CMake `FetchContent` 在配置阶段从
  `codeload.github.com` 下载固定版本压缩包并校验 SHA256（脚本在 `cmake/`，缓存于
  `build/_deps/`）；其余第三方库 vendored 在 `third_party/`；curl 由系统/vcpkg 提供。CI 需要
  允许配置阶段访问 `codeload.github.com`；离线复用缓存可加 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`。
  CI 通过 `actions/cache` 缓存 `build/_deps/`，key 由 `cmake/*.cmake` 和 `CMakeLists.txt` 哈希生成；
  每次 job 结束上传 `build/Testing/Temporary` 日志与（Debian 12 job）deb/rpm 产物。
- Windows 后端仍不启用 POSIX Node 子进程；Windows CI 只运行跨平台单元/协议测试。
  `tools`（依赖 POSIX shell 脚本）、`pi_ext`、`rpc` 等集成测试在 Linux/macOS CI 覆盖。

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
- `tests/mock_http_test.py` 的 zstd 解码需要系统/CI 的 libzstd（Linux/macOS CI 已安装；
  Windows CI 未安装 zstd 时 Codex SSE 自动回退明文请求，测试通过）。

## 打包与发布

- `CMakeLists.txt` 使用 `PI_CPP_PACKAGE_VERSION`（默认 `0.1.0`）作为项目版本；推送 `vX.Y.Z` tag 时
  `package-debian12` job 自动改用 tag 版本并生成 `pi-cpp_<ver>_amd64.deb` 与 `pi-cpp-<ver>-1.x86_64.rpm`。
- 新增/修改 tag 会由 `release` job 通过 `gh release create/upload` 发布到对应 GitHub Release（需要该 job
  的 `contents: write` 权限，使用自带 `GITHUB_TOKEN`）。
- 本地复现打包：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPI_CPP_PACKAGE_VERSION=0.1.0
cmake --build build -j4
cd build && cpack -G DEB && cpack -G RPM
```

## 已知限制

- Windows 未运行 POSIX 相关集成测试（`tools`/`pi_ext`/`rpc`）；macOS 按全量 ctest 运行，结果以
  GitHub Actions 实际结果为准。
- 发布产物仅有 Debian 12 容器构建的 deb/rpm；RPM 在 Debian 12 上生成，跨发行版（如 RHEL/Fedora）
  兼容性需在目标发行版实测。未包含 Homebrew/npm/Windows/macOS 安装包（见 `docs/install.md`）。
