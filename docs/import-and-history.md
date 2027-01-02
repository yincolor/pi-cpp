# Session 导入与 prompt history 持久化（Batch B）

## 三个增强插件的分析结论与示例包

`pi-cpp 实施方案_v1.md` 规划的三个增强插件落位并未以插件名硬编码进 C++，当前实现是通用能力：

- session 压缩/上下文投影（`pi-cpp-session` / runtime compaction）
- bash 输出截断与扩展 `tool_result` 钩子（修改结果内容）
- SKILL 索引/`/skill:` 展开与系统提示词追加

原生 packages 当前只允许资源包（skills / prompts / QuickJS plugins），**没有修改
session/compaction 核心或全局 system prompt 的扩展 hook**，因此不能把 `billion-context`
与 `pi-caveman` 的常驻内置行为原样“摘出”为功能等价包。可在 `examples/packages/` 提供
测试夹具包验证包安装与资源加载：

- `billion-context`：skill + `/context-budget` prompt template（session 压缩仍内置）
- `pi-caveman`：skill + `/caveman` prompt template（按需注入，不改 SYSTEM.md）
- `pi-squeeze`：QuickJS plugin（`definePlugin`，`tool.after` 钩子），真实压缩 bash 结果；清单为 `pi-cpp-package.json`

详见 `examples/packages/README.md` 与测试 `test_example_plugin_packages`。

## `pi-cpp import`

```
pi-cpp import <session.jsonl> [--agent-dir <dir>] [--session-dir <dir>]
              [--session-id <new-id>] [--json]
```

- 读取并验证 JSONL session（使用 `SessionStore::loadFromFile`，支持 v3 及 v1/v2 读取迁移）。
- 保留原会话的 `id`、`cwd`、`timestamp` 和 entries（header 按 v3 写出）。
- 目标目录解析优先级：
  1. `--session-dir <dir>`
  2. 环境变量 `PI_CPP_SESSION_DIR`
  3. `<config-dir>/sessions/--<encoded header.cwd>--/`
     （指定 `--agent-dir` 时为该目录，否则为 pi-cpp 配置目录）
- 文件名保留 timestamp 与 id：`<sanitized timestamp>_<id>.jsonl`。
- **ID 冲突**：目标目录已存在同 id 的 session 时 exit 1 并给出已有路径；使用
  `--session-id <new-id>` 可导入为新 id（cwd/timestamp/entries 保留）。非法 id 返回 exit 2。
- 缺失文件、无效 JSONL/session 结构返回 exit 1。
- `--json` 输出 `{id,path,cwd,timestamp,entries}`；文本输出 `Imported <id> -> <path> (<n> entries)`。
- 导入后的 session 可通过 `--session <path>`、`-c`、`pi-cpp sessions` 与 RPC `switch_session` 使用。
- 当前不支持从 stdin（`-`）导入；不自动覆盖已有会话、不合并分支。

## Prompt history 跨进程持久化

- 文件：`<config-dir>/prompt-history.jsonl`（指定 `--agent-dir` 时为该目录，否则 pi-cpp 配置目录）。
- 每行 JSON：`{"text":"...","timestamp":<unix ms>,"cwd":"..."}`；严格逐行 JSONL。
- 写入：
  - 每次 prompt / steer / follow_up / 扩展命令产生的 prompt 都会写入；
  - 使用目录锁 `<file>.lock`（最长等待 5s）+ 临时文件 rename 原子替换；
  - 按 `text` 去重：重复 prompt 会移除旧记录并追加到末尾（最新位置）；
  - 最多保留最近 **1000** 条（超出裁剪最旧记录）；
  - 空/纯空白 prompt 忽略，不写入；
  - 写失败打印 stderr 诊断，不阻断对话。
- 读取：
  - 启动/切换/新建/`reload` 时加载持久历史（同样去重并截断到 1000 条）；
  - 解析失败的行跳过并打印诊断；
  - 之后合并当前活动 session 的 user 消息（保证老会话 prompt 可见），供内存 `PromptHistory` 导航。
- TUI 已加载 `prompt-history.jsonl` 供 Up/Down 与 Ctrl+R 导航；尚无独立 RPC/CLI 历史查询子命令，Ctrl+R 前缀过滤未做；导航 API 为 `PromptHistory::previous/next`。

## 测试

`tests/rpc_test.py::test_import_and_prompt_history` 覆盖：
- import 默认目录/文件名/header 保留/id/cwd/timestamp/entries；
- `sessions` 可见性、RPC `--session` 加载 `get_state`/`get_messages`；
- ID 冲突失败、`--session-id` + `--session-dir` 覆盖成功、非法 id/JSONL/缺失文件；
- prompt history 记录、元数据、重复去重移动末尾、1100 条后裁剪到 1000 边界。

## 后续未实现

- `--max-turns` / `--max-cost` 与 `--output-schema` 已在 `docs/run-limits.md` 中实现。
- `pi-cpp import -` 从 stdin 导入、导入冲突合并/覆盖策略、历史查询 RPC 命令未实现。
