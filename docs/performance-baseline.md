# 性能与体积基线（P2）

本页记录 pi-cpp 的本地可复现性能/内存/体积基线，作为后续改动的对照。基线不设硬性门禁
（CI `benchmark` job 仅记录并上传 `bench.json`）；如出现明显回退（见 §4 判定建议），再人工评审。

## 1. 采集环境

| 项 | 值 |
| --- | --- |
| 日期 | 2027-01-02 |
| 平台 | Linux `debian-vm` 6.12.121+deb13-amd64 x86_64 |
| CPU / 内存 | Intel(R) Core(TM) i7-10510U @ 1.80GHz（4 vCPU）/ 6.6 GiB |
| 编译器 | GCC 14.2.0（Debian 14.2.0-19） |
| 构建 | CMake 3.31.6，`Unix Makefiles`，`CMAKE_BUILD_TYPE=Release`，`build/pi-cpp` |
| 脚本 | `python3 scripts/bench.py --binary build/pi-cpp --runs 3 --output <json>` |

## 2. 运行时基线（3 次运行取中位数/最小值）

| 场景 | 说明 | wall time 中位数 | wall time 最小值 | maxRSS 中位数 | 结果 |
| --- | --- | --- | --- | --- | --- |
| `version` | `pi-cpp --version` 进程启动与退出 | 0.0506 s | 0.0430 s | 17,800 KiB（约 17.4 MiB） | rc=0 |
| `list_models` | `pi-cpp --list-models` 全量模型目录枚举 | 0.0924 s | 0.0901 s | 24,208 KiB（约 23.6 MiB） | rc=0 |
| `rpc_startup` | `pi-cpp --mode rpc --no-session --agent-dir <tmp> --approve`，发送 `get_state` 收到响应后干净退出 | 0.0849 s | 0.0801 s | — | `all_got_state=true`，rc=0 |

说明：单机共享环境抖动较明显（相邻运行 wall time 波动约 ±20%）；与 P1 完成前本地记录
（`version` 0.0356 s / 17,096 KiB、`list_models` 0.0848 s / 24,448 KiB、`rpc_startup` 0.0681 s）
相比，RSS 基本持平（±4% 内），wall time 在当前负载下略高但同数量级；无内存/启动回归迹象。

## 3. 体积基线

| 指标 | 数值 |
| --- | --- |
| 原始 ELF（`build/pi-cpp`，未 strip） | 15,332,264 bytes（约 14.62 MiB） |
| `strip` 后副本 | 13,674,904 bytes（约 13.04 MiB） |
| 节大小（`size`） | `text` 13,521,760 / `data` 143,208 / `bss` 46,944 / `total` 13,711,912 bytes |
| 二进制 sha256 | `52ead6506c16578a75ee1a249aee9a5f71ce8c7847d8cab9807c521e0a3d9214` |

> 相对 P1 清理前的本地 `build-bench/pi-cpp`（17,057,736 bytes），当前 Release 二进制更小（主要来自
> P1 移除未用插件宿主桥与 OpenSSL/zlib 依赖、未 strip 构建差异）；`text` 包含内嵌模型目录与全部
> 功能实现。发布打包/压缩后的 deb/rpm/tar.gz 体积仍以 CPack 产物为准（本基线不包含）。

## 4. 验证方式与判定建议

- **可复现**：运行 `python3 scripts/bench.py --binary build/pi-cpp --runs 3 --output bench.json`；
  脚本要求 `version`/`list_models` 返回码为 0、`rpc_startup` 收到 `get_state` 且干净退出（否则退出码 1）。
  JSON 现在包含 `binary_size`（原始字节、`stripped_bytes`、`sections`、`sha256`）与三场景
  `wall_s_median`/`wall_s_min`/`maxrss_kb_median`。
- **CI 对照**：`.github/workflows/ci.yml` 的 `benchmark` job 在 Release 构建上执行同命令并把
  `bench.json` 上传为 artifact；`linux` / `package-debian12` 运行全量 ctest（21 项）。
- **评审建议（非门禁）**：同一机器/构建类型下，若 `wall_s_median` 或 `maxrss_kb_median` 相对本页
  偏离超过约 20%，或 `stripped_bytes` 增长超过约 5%，先复测 3 次排除环境抖动，再在变更说明中给出
  原因（例如模型目录更新、新增协议实现）或优化；RPC 启动与内存优先关注 `version`/`rpc_startup`。
- **注意**：不同机器、Debug/Release、`strip` 工具版本、模型目录内容会影响数值，跨环境不要直接比较
  绝对值，只比较同环境前后变化。
