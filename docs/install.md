# 构建、安装与更新（分发）

pi-cpp 的第三方依赖分两类：
- `simdjson`、`Asio`、`FTXUI`、`quickjs-ng` 通过 CMake `FetchContent` 在**首次配置**时下载固定版本的源码压缩包
  （`cmake/simdjson.cmake`、`cmake/asio.cmake`、`cmake/ftxui.cmake`、`cmake/quickjs.cmake`，均带 SHA256 校验），
  缓存到 `build/_deps/`；需要能访问 `codeload.github.com`。
- `reproc`、`ts-strip`、`md4c` 以及预编译的 `fd`/`ripgrep` 可执行文件 vendored 在 `third_party/`。

首次配置完成后可在无网络环境复用缓存构建：

```bash
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
```

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

说明：`CMakeLists.txt` 在未指定 `CMAKE_BUILD_TYPE` 时默认配置为 Debug（生成 `.debug_*` 调试信息与完整符号表）；发布构建请显式指定 `-DCMAKE_BUILD_TYPE=Release`，必要时对可执行文件执行 `strip` 以减小分发体积。也可使用 `CMakePresets.json`：`cmake --preset dev`（Debug，`build/`）、`release`（Release，`build-release/`）、`ci`（本地 Release 基线，`build-ci/`）、`sanitizer`（ASan+UBSan，`build-san/`）、`coverage`（gcov，`build-coverage/`）。

**C++ SDK 安装**：`cmake --install build --prefix <dir>` 会安装 `ai`/`agent`/`tools`/`session`/`runtime`
五套公开头、`ai/agent/tools/session` 四个静态库（runtime 层为应用面，仅装库不导出）、随 SDK 符号引用的
vendored 归档（`libpi_simdjson.a`/`libpi_asio.a`/`libreproc*.a`）、CMake package config
（`find_package(pi-cpp)` → `pi-cpp::pi-cpp-ai/agent/tools/session`）与 pkg-config（`lib/pkgconfig/pi-cpp.pc`）。
`pi-cpp-js` 不安装。树外消费示例见 `docs/sdk.md` §1。

构建必须能找到 libcurl 开发文件及以下开发包（Debian/Ubuntu 示例：
`libcurl4-openssl-dev`、`libssl-dev`、`zlib1g-dev`、`libzstd-dev`、`libpng-dev`、`libjpeg-dev`；
macOS 通过 Homebrew 安装 curl/openssl/zlib/zstd/libpng/libjpeg）：任何一项缺失时 CMake 配置阶段
直接报错，不再静默降级。WebP 仍为可选依赖；缺少 WebP 时仅对应 WebP 图片转换/预览降级。

运行时 `grep`/`find` 工具调用随 pi-cpp 分发的内置 `ripgrep`（`rg`）和 `fd` 可执行文件（源码树
`third_party/fd`、`third_party/ripgrep`，支持 Linux/Windows x86_64 与 aarch64 以及 macOS arm64）。构建时复制到
`build/libexec/pi-cpp/bin/` 供测试使用，安装后位于 `<prefix>/libexec/pi-cpp/bin/`；正常运行不依赖系统
`ripgrep`/`fd`，也不需要联网下载。其他平台（如 macOS Intel）或内置文件缺失时仍会回退到 `<agentDir>/bin/` 与 `PATH`。

CI 工作流（Linux 完整 ctest、Debian 12 打包发布、Windows MSVC portable ctest）与跨平台依赖说明见
`docs/ci.md`（`.github/workflows/ci.yml`）；macOS 构建已按需求移出 CI。

## 分发包（deb/rpm/通用 tar/Windows ZIP）

`package-debian12` CI job 在 Debian 12 容器中测试并生成 deb、rpm 与通用 `tar.gz`；`windows` job
测试并生成便携 ZIP；产物上传为 workflow artifact，推送 `vX.Y.Z` tag 时自动附加到 GitHub Release。
本地也可直接打包（需要 `dpkg-dev`，RPM 还需要 `rpm`/`rpmbuild`）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DPI_CPP_PACKAGE_VERSION=0.1.0
cmake --build build -j4
cd build && cpack -G DEB && cpack -G RPM && cpack -G TGZ
# Windows（MSVC 多配置生成器）：cpack -C Release -G ZIP
```

安装/使用示例：

```bash
sudo apt install ./pi-cpp_<version>_amd64.deb
sudo dnf install ./pi-cpp-<version>-1.x86_64.rpm
# 通用 tar 与 Windows ZIP 解压后直接使用：
tar -xzf pi-cpp-<version>-Linux.tar.gz
./pi-cpp-<version>-Linux/bin/pi-cpp --version
# Windows PowerShell：Expand-Archive pi-cpp-<version>-win64.zip <dir>; <dir>\bin\pi-cpp.exe --version
```

说明：deb 由 `CPackDeb` 自动生成 `Depends`（含动态库与 `pi-cpp` 二进制）；RPM 由 `CPackRPM` 生成，
在 Debian 12 上构建，并已在 CentOS Stream 9 的 podman 容器中验证 RPM 打包、安装与内置搜索工具运行；
其他 RPM 发行版仍需确认 glibc/依赖库兼容性。发行包安装到 `/usr/bin`，同时安装
`/usr/libexec/pi-cpp/bin/{fd,rg}`、`share/pi-cpp/install.sh` 以及 `share/doc/pi-cpp/licenses/` 下的第三方许可/版本文件。
通用 tar 与 Windows ZIP 同样包含 `bin/pi-cpp`（Windows 为 `bin/pi-cpp.exe`）和
`libexec/pi-cpp/bin/{fd,rg}`（Windows 下带 `.exe`），无需系统再安装搜索工具。
`grep`/`find` 直接使用随包分发的内置工具，无需额外安装 `ripgrep`/`fd-find`。

## 安装

```bash
scripts/install.sh --prefix "$HOME/.local"
# 等价于：
cmake --install build --prefix "$HOME/.local"
```

安装内容：
- `bin/pi-cpp`
- `libexec/pi-cpp/bin/{fd,rg}`（内置搜索工具）
- `share/pi-cpp/install.sh`
- `share/doc/pi-cpp/licenses/`（各第三方依赖许可与内置工具版本文件）

卸载：`scripts/install.sh --prefix "$HOME/.local" --uninstall`（仅移除已安装的 pi-cpp 文件）。
`scripts/install.sh` 支持 `--prefix`、`--build-dir`、`--no-build`、`--uninstall`。

## 更新

- `pi-cpp update self|pi`：运行 `PI_SELF_UPDATE_COMMAND` 或全局 settings `selfUpdateCommand`
  （字符串或 argv 数组）；支持占位符 `{packageName}`、`{version}`、`{installSpec}`。
  `--dry-run` 打印最终命令不执行。未配置时返回 1 并给出提示。
- `pi-cpp update models`：若配置了 `PI_MODELS_UPDATE_COMMAND` 或 settings `modelsUpdateCommand`
  则执行外部命令；否则内置刷新：对已配置凭据的内置 provider 请求
  `<catalog-base>/api/models/providers/<id>?types=chat,image,classifier`，按 `Last-Modified`/`ETag`
  合并并写入 `<agent-dir>/models-store.json`（OpenRouter 额外拉取 `/models/user` 个性化目录）。
  支持 `--json`、`--dry-run`、`--agent-dir`、`--cwd`；`PI_CATALOG_BASE_URL` 可覆盖默认 `https://pi.dev`。
- `pi-cpp update packages`：委托 `pi-cpp packages update`，更新 settings `packages` 中已配置的
  git 包（指定 source 可限定目标；本地目录跳过；npm 源已移除；原生包 CLI 使用
  `pi-cpp-package.json` 清单）。
- `pi-cpp update all`：依次运行已配置的 self、models、packages。

示例：

```bash
PI_SELF_UPDATE_COMMAND='echo would update {packageName} to {version}' pi-cpp update self --dry-run
```

## 已知限制

- 发行包包括 CI 在 Debian 12 上构建的 deb/rpm/通用 tar.gz 与 Windows 便携 ZIP；无 macOS 安装包、
  Homebrew/npm 包或内置远程自更新。
- 无远程 packages 市场；settings `packages` 仅支持本地目录与 git 源，npm 源已移除（见
  `docs/packages.md`；git 远端手动验收，本地源有自动化测试）。`update models` 已内置
  pi.dev 目录刷新（真实网络验收待实机）。
