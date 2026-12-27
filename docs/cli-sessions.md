# CLI 会话选择与 `@file` 附件

对齐上游 `pi` CLI 的会话续接/分叉与 `@path` 文件/图片附件行为。

## 会话参数

| 选项 | 行为 |
| --- | --- |
| `-c`, `--continue` | 在当前目录的 session 存储中查找**最近修改**的会话并继续；没有会话时创建新会话 |
| `-r`, `--resume` | 非交互模式（`--mode rpc/json` 或 stdin 非 TTY）报错；交互文本模式列出当前目录会话并提示输入编号 |
| `--session <path\|id>` | 支持文件路径、会话 ID 精确/前缀匹配；按文件路径或本地 ID 打开时使用会话 header 中的 `cwd` 作为工作目录 |
| `--fork <path\|id>` | 解析源会话（路径/本地 ID/全局 ID/前缀），在当前目录创建新会话文件，复制非 header 条目并设置 `parentSession` |
| `--session-id <id>` | 不与 `--session`/`--continue`/`--resume` 同用；校验只允许字母数字与 `. _ -` 且首尾为字母数字；可与 `--fork` 组合指定新 ID |
| `--session-dir <dir>` | 自定义会话文件目录；`--continue`/`--resume` 在此目录中查找并过滤 cwd |
| `--no-session` | 不持久化；不能与 `--fork` 组合 |

冲突检查与上游一致：

- `--fork` 不能与 `--session`、`--continue`、`--resume`、`--no-session` 同用。
- `--session-id` 不能与 `--session`、`--continue`、`--resume` 同用。
- `--session <id>` 若仅匹配其他项目目录的会话，非交互 CLI 明确报错并提示使用 `--fork <id>`；
  文件路径形式则按 header `cwd` 切换工作目录。
- `--fork` 已存在目标 `--session-id` 时返回 `Session already exists with id '<id>'`。

会话文件加载支持 pi v3 格式（含真实 pi 会话）；显式 `--session <path>` 指向不存在或空文件时创建新会话并写入 header。

## `@path` 文件与图片附件

- 位置参数以 `@` 开头的作为附件，`@` 后为路径；`--` 之后的 `@path` 同样识别为附件。
- 路径相对当前工作目录解析，支持 `~/` 展开与包含空格的路径；可加单/双引号包裹。
- 文本文件：去除 UTF-8 BOM，包装为：
  ```
  <file name="<abs path>">
  <content>
  </file>
  ```
- 图片：按内容嗅探 JPEG / 静态 PNG / GIF / WebP（与上游 mime.ts 规则一致），以 base64 作为图片附件，
  并生成 `<file name="<abs path>"></file>` 文本引用；空文件跳过。
- 文件不存在报错 `File not found: <abs path>`；不可读/非普通文件报错 `Could not read file ...`。
- 非交互一次运行的消息组合顺序与上游 `buildInitialMessage` 一致：
  `piped stdin` + `@file 文本` + 第一条消息；图片作为首条消息附件。
- `@file` 在 `--mode rpc` 中明确报错 `@file arguments are not supported in RPC mode`；
  `--mode json` 与 `--mode text`/`-p` 可用。

## 测试覆盖

`tests/rpc_test.py::test_cli_sessions_and_file_args`：

- `--session-id` 创建、`--continue` 最近会话、`--session` 精确/前缀/路径/跨 cwd 路径、
  跨项目 ID 报错与提示、未知会话报错；
- `--fork` 按 ID/路径复制历史与 `parentSession`、目标 cwd、指定新 ID、源会话不变与冲突报错；
- `--resume` 非交互报错与 pty 交互选择器；
- 文本 BOM、空文件、PNG 图片、含空格路径、stdin 与 `@file` 顺序、缺失文件与 RPC `@file` 拒绝。

## 已知限制

- `--resume` 选择器为简单编号列表，尚无上游 TUI 的搜索/重命名/删除/Tab 跨项目切换；
- 未实现交互式“跨项目会话是否 fork”确认提示（非交互直接报错提示 `--fork`）；
- `@image` 未实现自动缩放/格式转换（BMP/动画 PNG 等会按文本读取或无法作为图片附件）；
- 文本文件按原始字节读取并去除 BOM，不校验 UTF-8；未实现 macOS 截图 Unicode 空格路径回退。

- 另见 `docs/import-and-history.md`：`pi-cpp import <session.jsonl>` 导入会话，以及
  prompt history 跨进程持久化到 `<config-dir>/prompt-history.jsonl`。
