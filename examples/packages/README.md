# pi-cpp 示例插件包

本目录提供三个本地测试包，用于端到端验证 settings `packages`、原生包 CLI（`pi-cpp-package.json`）
与包内资源加载：

| 包 | 资源 | 说明 |
| --- | --- | --- |
| `billion-context` | skill + prompt template | 把上下文预算/压缩工作流做成可按需调用的 skill 与 `/context-budget` 模板；压缩本体由 C++ 内置 |
| `pi-caveman` | skill + prompt template | 通过 `/skill:caveman` 或 `/caveman` 注入简洁风格指令；不修改全局 `SYSTEM.md` |
| `pi-squeeze` | QuickJS 插件（`tool.after` 钩子） | 用 `pi-cpp` 插件 API 在 `bash` 结果上压缩重复空白行，验证包内 TypeScript 插件加载与工具结果改写 |

安装示例：

```bash
pi-cpp packages validate examples/packages/pi-squeeze
pi-cpp packages add examples/packages/pi-squeeze
pi-cpp packages list
```

`pi-squeeze` 的插件入口为 `plugins/pi-squeeze/index.ts`，使用 `definePlugin` 与 `api.on("tool.after", ...)`；
完整包格式与过滤规则见 [`docs/packages.md`](../../docs/packages.md)，插件编写见
[`docs/plugins.md`](../../docs/plugins.md)。
