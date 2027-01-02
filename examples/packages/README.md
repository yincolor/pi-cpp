# pi-cpp 示例插件包（三个增强插件的包化测试夹具）

`pi-cpp 实施方案_v1.md` 中曾规划三个增强插件的内置落位：

- `billion-context` → 内置 session/compaction
- `pi-squeeze` → 内置 bash 的 tool_result 后处理（保留扩展接口）
- `pi-caveman` → SKILL / 系统提示词注入

当前 C++ 层已实现对应的通用能力（session 压缩/上下文投影、bash 截断与扩展
`tool_result` 钩子、SKILL 索引与 `/skill:` 展开、系统提示词追加），但并未以这三个
名字硬编码内置，也没有可被扩展修改 session/compaction 的通用 hook。因此无法
把 session 核心逻辑“原样摘出”为纯包；本目录提供三个**本地测试插件包**，用于
端到端验证原生 pi-cpp packages：

| 包 | 资源 | 说明 |
| --- | --- | --- |
| `billion-context` | skill + prompt template | 将上下文预算/压缩工作流作为可按需调用的 skill 与 `/context-budget` 模板；session 压缩本体仍由 C++ 内置 |
| `pi-caveman` | skill + prompt template | 通过 `/skill:caveman` 或 `/caveman` 注入 caveman 风格指令；不修改全局 SYSTEM.md |
| `pi-squeeze` | QuickJS 插件（`tool.after` on `bash`） | 通过 `pi-cpp` 自有插件 API 注册 bash 结果后处理钩子，压缩空白/重复行，验证包内 QuickJS 插件与工具结果拦截 |

安装示例：

```bash
pi-cpp packages validate examples/packages/pi-squeeze
pi-cpp packages add examples/packages/pi-squeeze
pi-cpp packages list
```

完整约束见 `docs/packages.md`。这些包只使用本地目录；`pi-squeeze` 为 TypeScript 插件（`definePlugin`），由内嵌 QuickJS 运行时加载；包清单为 `pi-cpp-package.json`。
