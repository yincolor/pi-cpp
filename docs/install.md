# 构建、安装与更新（分发）

pi-cpp 的第三方依赖分两类：
- `simdjson`、`Asio`、`FTXUI`、`quickjs-ng` 通过 CMake `FetchContent` 在**首次配置**时下载固定版本的源码压缩包
  （`cmake/simdjson.cmake`、`cmake/asio.cmake`、`cmake/ftxui.cmake`、`cmake/quickjs.cmake`，均带 SHA256 校验），
  缓存到 `build/_deps/`；需要能访问 `codeload.github.com`。
- `reproc`、`ts-strip`、`node-js` 等其余依赖仍 vendored 在 `third_party/`。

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

CMake 在 Linux 下会尝试启用 mtgrep/fnd 原生搜索后端；缺少 pcre2/lzma/zlib/liburing/jemalloc
时自动回退到内置实现。构建必须能找到 libcurl 开发文件（Debian/Ubuntu 如
`libcurl4-openssl-dev`，macOS 通过 Homebrew `curl`/`pkg-config`）；可选 OpenSSL/PNG/JPEG/WebP
开发包缺失时对应功能降级（完整 ctest 含图片转换/缩略图用例，需安装这些开发包）。

CI 工作流（Linux 完整 ctest、macOS 完整 ctest、Windows MSVC portable ctest）与跨平台依赖说明见
`docs/ci.md`（`.github/workflows/ci.yml`）。

## 安装

```bash
scripts/install.sh --prefix "$HOME/.local"
# 等价于：
cmake --install build --prefix "$HOME/.local"
```

安装内容：
- `bin/pi-cpp`
- Linux 启用原生搜索时：`bin/mtgrep`、`bin/fnd`
- `share/pi-cpp/install.sh`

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
  npm/git 包（`--extension <source>`/指定 source 可限定目标；本地目录跳过；旧 native
  `pi-package.json` 包保留兼容更新）。
- `pi-cpp update all`：依次运行已配置的 self、models、packages。

示例：

```bash
PI_SELF_UPDATE_COMMAND='echo would update {packageName} to {version}' pi-cpp update self --dry-run
```

## 已知限制

- 目前发布形态是源码构建 + CMake install；无预编译二进制发布包、npm/Homebrew 配方或内置远程自更新。
- 无远程 packages 市场；包来源直接复用原版 settings `packages` 的 npm/git/本地目录（见
  `docs/packages.md`，已做真实 npm registry/GitHub git 远端手动验收）。`update models` 已内置
  pi.dev 目录刷新（真实网络验收待实机）。
