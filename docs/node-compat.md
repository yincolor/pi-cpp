# QuickJS 扩展 Node 内建兼容层（M3）

pi-cpp 的 QuickJS 扩展宿主提供 Node 22 风格内建模块子集，使 pi-agent 扩展无需真实 Node
即可在嵌入式运行时中运行。该兼容层定位为**最小常用子集**（不追求 100% Node API，已冻结新增
范围）；复杂扩展/原生 addon 由默认 `auto` 回退到系统 Node 兜底。本页是 M3 的兼容矩阵与已知
差异；实现位于
`src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`（JS 层 + 虚拟模块表）、
`src/runtime/src/pi_ext/pi_ext_host.cpp`（宿主 op：fs/crypto/zlib/fetch/child_process 等）
与 `resources/pi_ext_js/unsupported.js`（自动生成嵌入表，导出为虚拟模块 `pi:unsupported`）。

> **策略说明（2027-01-02）**：本兼容层按现有范围冻结维护，维持 QuickJS 自包含 + 系统 Node 兜底；
> 不实施全量 Node + 每插件 `vm` 迁移，也不做预编译内置 JS 扩展。启用系统 Node 仍使用
> `--extension-runtime node` 或默认 `auto` 的加载失败回退。

## 1. 已实现模块（M3-A）

| 模块 | 覆盖内容 |
| --- | --- |
| `node:console` / 全局 `console` | log/info/debug/warn/error/dir/trace/assert/time/timeEnd/count/countReset/group/groupEnd/table，写宿主 stdout/stderr |
| `node:buffer` / 全局 `Buffer` | 含命名导出 `constants`/`kMaxLength`/`isUtf8`/`isAscii`/`transcode`/`Blob`/`File`/`atob`/`btoa` 等； Uint8Array 子类；from/alloc/allocUnsafe/concat/byteLength/compare/of/isBuffer/isEncoding；utf8/utf16le/base64/base64url/hex/latin1/ascii；数值读写（8/16/32 位、double/float、UIntBE/LE、BigUInt64LE/BE）；write（不拆分多字节字符）、copy、fill、indexOf/lastIndexOf/includes、equals/compare、swap16/32/64、toJSON |
| 全局编码/Web API | `TextEncoder`（含 encodeInto）、`TextDecoder`（stream/BOM）、`Blob`、`Headers`、`Request`、`Response`、`FormData`、`fetch`、`btoa`/`atob`、`URL`/`URLSearchParams`、`AbortController`/`AbortSignal`、`structuredClone` |
| `node:path` / 全局 | POSIX 实现 + 独立 `path.win32`（Node path.win32 语义：盘符/UNC/反斜杠/大小写规则）；`matchesGlob` 使用原版 minimatch 11.0.27（posix/win32 各自 platform 选项） |
| `node:events` / 全局 `EventEmitter` | on/addListener/prependListener/once/prependOnceListener/off/removeListener/removeAllListeners/emit（未处理 error 抛）/listenerCount/listeners/rawListeners/eventNames/set/getMaxListeners；static once/on（async iterator，支持 AbortSignal）；命名导出 `on`/`setMaxListeners`/`getMaxListeners`/`addAbortListener`/`listenerCount`/`getEventListeners` |
| `node:fs` + `node:fs/promises` | 同步/回调/promises 常用读写、stat/lstat（含 mtime/size 等字段）、目录、链接/权限等；新增 `glob`/`globSync`/`promises.glob`（基于 vendored minimatch）、`cp`/`cpSync`/`promises.cp`、`watch`/`watchFile`/`unwatchFile`（JS 轮询实现）、`realpathSync.native`/`realpath.native`、`openAsBlob`、`Stats` Dates/字段；`createReadStream`/`createWriteStream`；promises 与 `fs/promises` 同名 async 接口 |
| `node:os` | homedir/tmpdir/platform/type/release/arch/cpus/totalmem/freemem/hostname/userInfo/EOL/constants |
| `node:punycode` | 原版 `punycode.js` 2.3.1（MIT，`third_party/node-js/punycode/`，构建时嵌入）：`version`/`ucs2.decode`/`ucs2.encode`/`decode`/`encode`/`toASCII`/`toUnicode`；同时支持 `import`/`require` 与 `punycode` 别名 |
| `node:process` / 全局 `process` | cwd/chdir（更新当前 cwd）/env/argv/argv0/execArgv/platform/arch/version/versions/pid/ppid/uptime/memoryUsage/cpuUsage/hrtime(nextTick/nextTick 微任务)/stdout/stderr.write/exit（ERR_PI_UNSUPPORTED，抛）/binding/dlopen（ERR_PI_UNSUPPORTED）/kill（stub）/umask/EventEmitter 基础方法 |
| `node:url` | URL（常见 http(s)/file 解析与 href/origin/searchParams 写回）、URLSearchParams（append/set/get/getAll/has/delete/sort/forEach/entries/keys/values/toString）、pathToFileURL/fileURLToPath/format/parse/urlToHttpOptions、`domainToASCII`/`domainToUnicode`（使用原版 punycode 2.3.1） |
| `node:util` + `node:util/types` | promisify/callbackify/inspect/format/types/isDeepStrictEqual/inherits/TextEncoder/TextDecoder；完整 `parseArgs`（strict/allowPositionals/tokens/allowNegative/options/short/multiple/default 与错误码）；`styleText`（ANSI 样式表、validateStream/NO_COLOR）；`MIMEType`/`MIMEParams`；`debuglog`（NODE_DEBUG）；`stripVTControlCharacters`；util/types 独立布尔判定函数集 |
| `node:querystring` | parse/stringify/escape/unescape/encode/decode（escape 空格为 %20，parse 接受 +） |
| `node:string_decoder` | StringDecoder utf8（不完整序列缓冲）、base64/base64url、hex、latin1、utf16le；write/end |
| `node:crypto` | randomBytes/randomFillSync/randomFill/randomUUID/randomInt/createHash（sha1/sha256/sha512/md5，OpenSSL 可用时；否则 sha256 回退）/createHmac/pbkdf2Sync/pbkdf2/timingSafeEqual；`hkdfSync`（返回 ArrayBuffer）/`hkdf`（回调）；`webcrypto`/`CryptoKey`：getRandomValues/randomUUID + `subtle` 的 SHA-1/256/384/512 digest、HMAC import/export/generate/sign/verify、AES-GCM/CBC import/export/generate/encrypt/decrypt、PBKDF2/HKDF deriveBits/deriveKey，以及 RSA-PSS/RSASSA-PKCS1-v1_5/ECDSA/ECDH 的 SPKI/PKCS8 导入导出、密钥生成、签名验签与 ECDH deriveBits（RSA-OAEP 仅支持密钥生成/导入导出，无加密操作）；`sign`/`verify`/`createSign`/`createVerify`（PEM 私钥/公钥，RSA-SHA* 等摘要）；`createCipheriv`/`createDecipheriv`（AES-CBC/GCM，一次性 final 语义）；`generateKeyPairSync`/`generateKeyPair`（RSA/EC/Ed25519/X25519 等，支持 SPKI/PKCS8 PEM/DER 导出，KeyObject 可直接用于 sign/verify）、`createECDH`（prime256v1 等曲线 keygen/computeSecret/公钥压缩与导入导出）、`createDiffieHellman`（显式 prime 或位数生成，BigInt 实现）、`diffieHellman(serialized KeyObject)`（KeyObject/Buffer/string 的 PEM/DER 私钥+公钥经 OpenSSL 派生）、`scryptSync`/`scrypt`（OpenSSL，支持 N/cost、r/blockSize、p/parallelization、maxmem）；`KeyObject`/`PublicKeyObject`/`PrivateKeyObject`（密钥生成/导出/签名验签），`X509Certificate` 经 OpenSSL 解析 subject/issuer/SAN/serial/fingerprint/keyUsage/validity/ca，并支持 checkHost/checkEmail/checkIP/checkIssued/checkPrivateKey/verify；digest 默认返回 Buffer，支持 hex/base64/base64url/buffer |
| `node:zlib` | gzipSync/gunzipSync/deflateSync/inflateSync/deflateRawSync/inflateRawSync/unzipSync（宿主 zlib；构建无 zlib 时报错）；constants |
| `node:stream` + `stream/consumers` + `stream/web` + `stream/promises` | 最小 Readable/Writable/Duplex/Transform/PassThrough（data/end/finish/error/close、pipe、async iterator、Readable.from）、consumers（text/buffer/json）、pipeline/finished、Web ReadableStream/WritableStream/TransformStream 基础 |
| `node:child_process` | execSync/spawnSync/execFileSync（直接 argv 执行，支持 cwd/timeout/maxBuffer/encoding/env/input；options.shell 走 shell）；`spawn` 为 POSIX 真实交互式子进程（管道 stdin/stdout/stderr、spawn/data/exit/close 事件、env/cwd/shell、kill，支持 stdio MCP）；execFile/exec 仍为伪异步；`fork` 以 `PI_NODE_EXECUTABLE` 或 `node` 执行 JS 模块（非 IPC，`send` 仍报 ERR_PI_UNSUPPORTED） |
| `node:timers` + `timers/promises` | 全局 setTimeout/clearTimeout/setInterval/clearInterval/setImmediate/clearImmediate；setTimeout 返回带 `unref/ref` 的 handle；timers/promises setTimeout/setImmediate/setInterval（AbortSignal） |
| `node:assert` + `assert/strict` | ok/equal/notEqual/strictEqual/notStrictEqual/deepEqual/deepStrictEqual/notDeep*/throws/doesNotThrow/rejects/doesNotReject/match/doesNotMatch/ifError/fail，ERR_ASSERTION；strict 命名空间使用严格版本 |
| `node:perf_hooks` | performance mark/measure/clear/entries、PerformanceObserver、`Histogram`/`RecordableHistogram`/`IntervalHistogram`、`createHistogram`、`monitorEventLoopDelay` |
| `node:constants` | 常用 E* 错误码与 O_*/S_* 常量 |
| `node:module` | builtinModules、isBuiltin、createRequire（经 `__pi_js_module.requireFrom` 支持相对路径/CJS/内置模块；`require.resolve` 经 `__pi_js_module.resolveFrom` 真实解析相对/包文件路径，内置模块原样返回） |
| `node:readline` | 最小 `Interface`/`createInterface`（可对异步迭代输入按行异步迭代，close/on/once/pause/resume/write 等） |
| `node:dns` / `node:dns/promises` | lookup（POSIX getaddrinfo，Windows 报错）；resolve 系列暂不支持 |
| `node:net` | Socket/Server/createServer/connect/createConnection/isIP/isIPv4/isIPv6/BlockList/Stream；POSIX 非阻塞 socket 轮询桥，支持 TCP 与 Unix domain socket；TLS 走 `__tls` 选项 |
| `node:http` / `node:https` | 客户端 `request`/`get`/`ClientRequest`/`IncomingMessage`/`Agent`/globalAgent 经宿主 fetch 桥（缓冲响应、异步事件）；服务端 `createServer`/`Server.listen`/`ServerResponse`：支持 Content-Length 与 chunked 请求体解码、HTTP/1.1 keep-alive 连接复用、`Content-Length` 响应；HTTPS 服务端要求 `key`/`cert`（OpenSSL 可用时） |
| `node:worker_threads` | `isMainThread`/`threadId`/`workerData`/`parentPort`/`Worker`/`MessageChannel`/`MessagePort`/`receiveMessageOnPort`/`moveMessagePortToContext`（直接返回 port，无真实 vm context 迁移）；worker 独立 JsLoop/QuickJS 线程，支持消息往返、`workerData` 与 `transferList` 中 `MessagePort` 转移，`MessageChannel` 可由宿主创建端口对；worker 内宿主调用仅开放 fs/process/child_process/crypto/fetch/dns/os/base64/worker port 子集 |
| `node:tls` | 服务端 `Server`/`createServer`/`TLSSocket` 与客户端 `connect`/`TLSSocket.connect`（复用 net + OpenSSL 非阻塞 TLS 握手，支持 rejectUnauthorized/ca/cert/key/servername 与 `secureConnect`；服务端和客户端均支持 `alpnProtocols`，握手后暴露 `socket.alpnProtocol`）；未做会话恢复/完整 TLS 选项语义 |
| `node:domain` / `node:trace_events` / `node:inspector` | 最小兼容实现（domain 事件包装、trace_events 开关对象、inspector Session/open/close/url 空操作） |
| `node:async_hooks` | `AsyncLocalStorage`（run/getStore/enterWith/exit/disable）、`AsyncResource`、execution/triggerAsyncId、createHook 空实现 |
| `node:diagnostics_channel` | `Channel`/`channel`/hasSubscribers/subscribe/unsubscribe、TracingChannel/tracingChannel |
| `node:sqlite` | `DatabaseSync`（exec/prepare/close/isOpen）与 `StatementSync`（run/get/all/iterate）经宿主 SQLite 3.50.4 桥接，支持参数绑定、BLOB、changes/lastInsertRowid；无 backup/session/完整 statement 选项 |
| `node:tty` | `isatty`（恒 false）、ReadStream/WriteStream 最小类 |
| `node:v8` | serialize/deserialize（JSON 兼容）、getHeapStatistics/getHeapSpaceStatistics/cachedDataVersionTag/Default/Serializer/Deserializer 等最小实现 |
| `node:vm` | createContext/isContext/runInThisContext/runInNewContext/runInContext/compileFunction/Script（基于 eval/new Function，非完整隔离 realm） |
| `node:console` | 导出 log/info/debug/warn/error/dir/trace/assert/time/timeLog/timeEnd/count/countReset/group/groupEnd/table 与 `Console` 类（自定义 stdout/stderr、time/count/group） |
| `node:test` | 最小测试 API：test/it/describe/suite、before/after/beforeEach/afterEach、mock（fn/method/reset/restoreAll/timers）、run() 异步事件流与 completed；无完整子进程隔离/快照/报告器 |
| `pi:unsupported` | `ERR_PI_UNSUPPORTED`、`IMPLEMENTED_MODULES`、`UNSUPPORTED_MODULES`、`UNSUPPORTED_APIS`、`DIFFERENCES`、`UNSUPPORTED_PACKAGES`、`unsupportedError()`、`assertSupported()` |

## 2. 明确不支持（导入即抛 `ERR_PI_UNSUPPORTED`）

`cluster`、`dgram`、`http2`、`repl`、`wasi`。

这些模块名（含 `node:` 与无前缀）注册为虚拟模块，求值即抛出带 `ERR_PI_UNSUPPORTED` 的异常。

`@earendil-works/chord`（含旧别名 `@mariozechner/chord`）的全部公开子路径（root、`/context`、`/delta`、`/json`、`/watch`、`/output`、`/sqlite/*`、`/telemetry-*`、`/http`、`/files`、`/workers`、`/compression`、`/plugins/*`、`/web`、`/surfaces`、`/react`、`/tui/*`、`/sync`、`/package.json`）也注册为占位虚拟模块；导入即抛 `ERR_PI_UNSUPPORTED`，错误对象带 `api`、`packageName` 与 `hint`（提示 `--extension-runtime node`），不再报模糊的 `Cannot find module`。pi-cpp 不实现 chord 跨进程对象运行时；`pi-durable` 保持现有虚拟导出/存储 shim，`pi-telemetry` 保持虚拟导出 shim。
`process.binding`/`process.dlopen`/`process.exit` 同样抛
`ERR_PI_UNSUPPORTED`。`node:process` 还导出 `cwd`/`chdir`/`nextTick`/`hrtime`/`env`/`argv`/
`platform`/`arch`/`version`/`pid`/`stdout`/`stderr`/`on`/`once` 等命名导出。Windows 上 `node`
扩展后端不可用，QuickJS 的 `net`/`http`/`https`/`dns` socket/server 与 `child_process.spawn`
也尚未实现（返回错误）；Windows 复杂扩展请使用 WSL/Git Bash 或等待后续 Windows 运行时支持。
`dns.resolve*` 未实现；`tls.connect` 客户端已提供基础实现。

## 3. 主要差异（DIFFERENCES）

- `process.nextTick` 通过 Promise 微任务调度，与已排队 Promise 的相对顺序可能与 Node 不同。
- `child_process.spawn` 在 POSIX 下为真实交互式子进程（独立管道 + 轮询事件，支持长驻进程与 stdio 双向通信，
  如 MCP stdio server）；`exec`/`execFile` 仍为伪异步（先同步执行再微任务发事件）；Windows 下 spawn 暂不支持
  （ERR_PI_UNSUPPORTED）；不支持 detached/IPC；直接 execFile/spawnSync 使用 argv 执行，`options.shell` 走 shell；
  `fork` 可用 `node` 启动 JS 模块，但无 IPC channel（`send`/`disconnect` 受限）。
- `fetch` 经宿主 libcurl 桥：默认走 `node.fetchStart`/`fetchPoll`/`fetchAbort`/`fetchDispose`
  后台流式句柄，`Response.body`/`getReader()`/`text()`/`json()`/`arrayBuffer()` 按块消费，支持
  `AbortSignal` 取消；若宿主/测试桩未提供流式 op 则回退 `node.fetch` 缓冲响应。无重定向策略
  控制；FormData 不生成 multipart 请求体。
- `zlib` 压缩字节流可能与 Node 的 zlib 实现不同（互操作/往返一致）；支持同步/回调/流 API 与
  `crc32`；无 brotli/zstd、字典参数。
- `crypto` 支持哈希/HMAC/PBKDF2/HKDF/随机数/安全比较/签名验签/AES-CBC 与 GCM 加解密（`update`
  收集、`final` 一次性输出）及 `webcrypto.subtle`（SHA/HMAC/AES-GCM/CBC/PBKDF2/HKDF，以及
  RSA-PSS/RSASSA-PKCS1-v1_5/ECDSA/ECDH 非对称签名验签/导入导出/派生）；已支持 RSA/EC/Ed25519
  密钥生成、KeyObject 导出、ECDH、显式 prime DH、`diffieHellman(serialized)`、scrypt 与
  `X509Certificate` 真实证书解析/校验；`webcrypto.subtle` 仍无 RSA-OAEP 加解密。
- `fs` 的 fd 级 open/read/write 为简化实现（非真实 OS fd），`watch`/`watchFile` 为 JS 轮询实现（无 inotify/kqueue 实时事件），`glob`/`cp` 为基于 minimatch 的兼容实现；Windows 特有模式未覆盖。
- `stream` 为最小实现，无完整背压/objectMode 保真；`stream/web` 为简化实现。
- `URL`/`URLSearchParams` 覆盖常见场景，不保证完整 WHATWG IDNA/百分号编码边缘行为。
- `console` 直接写宿主 stdout/stderr，无 inspect 色彩/占位符增强。
- `util.inspect` 为简化 JSON/字符串形式；format/styleText/parseArgs/MIME/debuglog 已覆盖常用行为（非全部边缘选项）。
- `child_process.execFileSync`/`spawnSync` 默认直接 argv 执行（`options.shell` 时经 `/bin/sh -c`），
  `spawn` 在 POSIX 下为真实交互式子进程；Windows 使用 `_popen`/受限路径并合并 stdout/stderr。
- `http`/`https` 客户端为缓冲式（经宿主同步 fetch 桥，无真正流式/连接池/keep-alive/TLS 选项）；
  服务端为轮询式实现，支持 chunked 请求体和 HTTP/1.1 keep-alive 连接复用，仍不支持升级连接
  （WebSocket）、完整流式/背压与全部 header 边缘语义；HTTPS 服务端依赖构建时 OpenSSL。`net` 服务器仅 POSIX，使用 5ms 轮询
  驱动，不是事件驱动真实 socket 回调；`worker_threads` 支持 `MessagePort` 转移/host-backed `MessageChannel`，
  但无 SharedArrayBuffer/完整 transferable 语义，worker 内不能直接访问 net/UI/扩展桥全部 op；
  `tls.connect` 支持 ALPN 基础协商，但无会话恢复/完整 TLS 选项；`v8.serialize` 非真实
  V8 序列化格式；`vm` 非隔离 realm；`readline` 无真实 TTY 行编辑。

完整列表在 `resources/pi_ext_js/unsupported.js` 中维护；扩展可通过 `import ... from
"pi:unsupported"` 读取。

## 4. 测试与夹具

- `tests/test_pi_ext_host.cpp` 的 M3 块通过真实 JS 扩展命令 `m3` 覆盖 Buffer 编码/数值读写、
  TextEncoder/Decoder 流式、StringDecoder、querystring、events、URL/URLSearchParams、crypto、
  zlib、perf_hooks、stream/consumers/PassThrough、Web ReadableStream、fs promises/truncate、
  child_process 分离 stdout/stderr、assert/util types/module/constants/timers/promises/fetch
  全局、`pi:unsupported` 表（含 `UNSUPPORTED_PACKAGES`）、`node:dgram` 等未支持模块、`process.dlopen` 以及 `@earendil-works/chord` 根/子路径/旧别名的 `ERR_PI_UNSUPPORTED` 诊断；shim 测试覆盖 `node:http`/`https`/`tls`（含 ALPN、`diffieHellman(serialized)`）/`worker_threads`/`dns` 等导出。
- `tests/rpc_test.py::test_pi_ext_net_worker`：端到端验证 HTTP 服务端 POST 回显/header、keep-alive 连续请求、
  chunked POST、HTTPS 自签服务端、TCP 回显、`net.connect` 自连、worker 消息往返与转移 `MessagePort`。
- `tests/fixtures/node-compat/`：从 pi-rust `crates/pi-js/tests` 的 `node_buffer.rs` /
  `node_core.rs` 移植的夹具子集：
  - `buffer.fixture.js` ↔ `buffer.expected.json`
  - `core.fixture.js` ↔ `core.expected.json`
  期望值由 Node 24 运行同一夹具生成（`buffer` 与 Node 逐字段一致；`core` 断言/路径/util/
  events/querystring/process/module 等一致）。`pi_ext` ctest 自动加载目录并对比。
- `tests/rpc_test.py::test_pi_ext_quickjs` 通过 MockServer 的 `/pi-fetch`（GET）、`/pi-echo`
  （POST）与 `/api/stream`（分块 SSE）端到端验证全局 `fetch`、Headers/Response.text、POST body
  以及 `streamProxy` 真流式消费与 `webcrypto.subtle` 非对称/ECDH/X509（测试内用 openssl 生成自签证书）。

## 5. 后续（M3-B 剩余）

`net`/`http`/`https` 服务器、`worker_threads`、`dns` lookup、`tls` 服务端、`domain`/
`trace_events`/`inspector` 已补齐基础实现；`punycode` 已改为原版 `punycode.js` 2.3.1，
`path.matchesGlob` 已接入原版 minimatch 11.0.27（Vendored 到 `third_party/node-js/` 并随二进制嵌入，
保留 MIT/BlueOak 许可文件）。仍待做：`dgram`/`cluster`/
`http2`/`repl`/`wasi`、`WebAssembly`（QuickJS 无解释器）、Windows
socket、`SharedArrayBuffer`/完整 transferable 等 worker 长尾语义（HTTP chunked/keep-alive 已补齐）。`@earendil-works/chord` 跨进程对象运行时明确不实现（导入占位模块抛 `ERR_PI_UNSUPPORTED`），`pi-durable`/`pi-telemetry` 保持现有 shim；需要这些能力时建议使用
`--extension-runtime node`。


## 近期兼容修复（2026-12-26 npm 回归）

- `import.meta.url` 为 `file:///...`，并补 `import.meta.dirname`/`filename`；
- `fs` 路径支持 `file://` URL（`new URL(...)` 直接传给 readFileSync 等），host 异常消息映射为
  JS Error 的 `code`（ENOENT/EACCES/EEXIST 等）/`errno`/`syscall`；
- CJS `require()` 虚拟内置模块时若 default 为函数/类则返回该默认值（`require("node:events")` 返回
  EventEmitter 构造函数，兼容 undici 等 CJS 依赖）；
- bootstrap 全局补 `Event`/`CustomEvent`/`EventTarget`/`ReadableStream`/`WritableStream`/
  `TransformStream`；
- pi SDK shim 补 `keyText`/`keyHint`/`rawKeyHint`/`SessionManager`/`AgentSession`/`SettingsManager`/
  `copyToClipboard`/`pi-ai/compat`（getModels 等）与 pi-ai session resource 清理导出；
- `registerFlag` 无 default 时 `getFlag` 返回 `undefined`（string flag 不再误返回 false/null）；
- `setTimeout`/`setInterval` handle 带 `unref/ref`；`child_process.spawn` 真实交互式 stdio；
- 模块解析补 package self-reference（`@pkg/x` 指向自身 package.json exports）、package.json `#imports`、
  `import.meta.resolve()`、模块找不到错误 `.code="ERR_MODULE_NOT_FOUND"`、`.node`/`.so`/`.dylib`/`.dll`
  原生 addon 快速拒绝；CJS 命名导出探测支持 `module.exports = { a, b }` 对象字面量；
- Node 内建补充：`node:fs` 的 `promises.open`/FileHandle 与 `readSync` 切片读取（host 按需读取避免整文件
  加载）、`node:os` 的 `uptime/loadavg/networkInterfaces/machine/availableParallelism`、
  `node:child_process` 导出 `ChildProcess`、`perf_hooks.constants` GC 常量；
- bootstrap 补 `structuredClone`；pi-ai/pi-coding-agent/pi-tui shim 补齐 `contentText`/`getDeclaredTools`/
  `renderSystemMessageUpdate`/`getCurrentSystemMessage(messages)`、`Theme`/`buildSessionProjection`/
  `estimateTokens`/`shouldCompact`/`parseSessionEntries`/`parseArgs`、`TuiAltScreen`/`TuiMainScreen` 等；
  `buildSessionProjection`/`convertToLlm` 对齐 leaf 路径/compaction/context_edit/摘要消息；
  `resizeImage`/`convertToPng` 经宿主 `sdk.resizeImage`/`sdk.convertToPng` 接到现有图像后端；
  新增 `@earendil-works/pi-durable` 虚拟模块（描述符/Entry/错误类/策略常量；Harness/configure/
  存储调度入口明确抛 `ERR_PI_UNSUPPORTED`，非完整持久化运行时）。

## Node 扩展后端与自动回退

默认 `--extension-runtime auto`：QuickJS 优先，加载失败时自动改用真实 `node`。若扩展所在
package.json 声明 `pi.runtime == "node"` 或包含 `.node` addon，则 `auto` 直接使用系统 Node。
`--extension-runtime quickjs` 为严格 QuickJS（不回退）；`--extension-runtime node`（或
`PI_EXTENSION_RUNTIME=node`、settings `extensionRuntime: "node"`）为严格 Node（缺失/失败报错，
不回退）。也可用 `PI_NODE_EXECUTABLE` 指定 node 路径。

使用真实 `node`（要求 22+）时，扩展代码在 worker_threads Worker 中运行，因此 Node 内建模块/
全局对象/ESM/CJS/JSON/TypeScript strip-types 都由 Node 原生处理，上方 QuickJS 内建兼容矩阵与
`ERR_PI_UNSUPPORTED` 限制不适用于该后端（`pi:unsupported` 表仍可导入）。宿主桥接（工具/命令/
事件/UI/会话/渲染器/autocomplete/custom UI 等）通过 JSONL stdio + MessageChannel/
SharedArrayBuffer 复用同一套 bootstrap 与宿主 Core 实现。

限制与注意事项：
- `auto` 的 QuickJS 失败回退仅覆盖扩展加载/初始化阶段；加载成功后运行期才触发的未支持 API
  不会热切换，需要显式 `--extension-runtime node`（或重启）。
- `auto` 回退会整组用 Node 重新加载扩展；若系统 Node 不存在/版本过旧/回退也失败，保留
  QuickJS 已加载结果与原始诊断并输出警告；`node` 严格模式直接输出错误。
- 当前 Windows 构建不创建 Node 子进程（`node` 报错；`auto` 回退失败时保留 QuickJS 结果）；
  Windows 原生 CreateProcess/管道实现尚未完成（需 Windows 工具链/实机验收）。
- Node 后端嵌套扩展工具 `ctx.executeTool` 通过异步宿主桥支持：worker 侧 `piHost.callAsync` 发送
  `hostCallAsync` 帧并在 `asyncHostPending` 中等待 `hostResultAsync`，主脚本把帧转给 C++ 并在结果
  返回时投递到 worker；C++ 在独立线程执行宿主回调，可安全进入 `NodeBackend::callTool` 而不再
  阻塞/死锁同步桥。同步 `piHost.call` 仍保留并拒绝在已有同步 hostCall 栈内嵌套调用。
- Node 后端 resolve/load hook 支持无扩展名本地 TS 导入解析（`./x` → `.ts/.mts/.cts/.js/.mjs/.cjs/.json`
  或目录 `index.*`），并用 Node `stripTypeScriptTypes(mode:"transform")`（失败回退宿主 C++ ts-strip）
  转换所有 `.ts/.mts/.cts`（含 `node_modules` 下与参数属性等 transform 语法）；`Readable.setEncoding`
  等流方法已补齐。`@onkernel/browser-loop` 现可解析到 `selection.ts`/`browser-runtime.ts`，若缺少
  `sharp` 可选原生平台依赖仍会在 `sharp` 导入处失败（需安装 optional deps/原生后端）。
- Node 自身对 `.ts`/无 `type` package.json 的告警会写入 stderr（转发自 worker），不影响协议。
- Node 子进程管道写入已忽略 SIGPIPE，Node 启动失败不会导致宿主崩溃。


## 9. Stub 分类与决策（audit_pi_ext_exports）

`scripts/audit_pi_ext_exports.py`（已接入 ctest，测试名 `audit_pi_ext_exports`）持续校验
导入面 0 missing。当前 17 个 stub 全部为有意行为，分三类：

| 类别 | 条目 | 决策 |
| --- | --- | --- |
| 宿主接管（8） | `pi-mcp` McpClient.connect/request、StdioTransport、StreamableHttpTransport、`pi-mcp/oauth` 5 项 | MCP 连接与 OAuth 统一由宿主 MCP 管理器提供，扩展不应自建连接；stub 明确抛错指向宿主能力 |
| 明确范围外（5） | codemode 的 Cloudflare Durable Object/WASM/远程沙箱 4 项、`InteractiveMode`（行式 TUI 决策） | 保持不做（见 `docs/gap-analysis.md` 明确不做清单） |
| 长尾部分实现（2+1） | `child_process.fork`（非 IPC，`send` 显式 `ERR_PI_UNSUPPORTED`）、`node:inspector` Session.post | 按真实扩展使用频率决定；当前上游 799 文件扫描无扩展依赖这些能力，保持 stub + 显式诊断，不臆造实现 |

补充说明：`node:vm` 已提供 createContext/runInNewContext 等常用面（基于 eval/new Function，
非完整隔离 realm）；worker 线程 IPC 语义由系统 Node 后端兜底。若未来真实扩展出现对这些
长尾的依赖，先以扩展使用数据驱动补齐，再更新本表。

**Chord 边界（2027-01-01 定案）**：`@earendil-works/chord`（含旧别名）是跨进程对象运行时，
QuickJS 不实现，仅提供显式 `ERR_PI_UNSUPPORTED` 占位模块（见 §2/§5）；`pi-durable`/`pi-telemetry`
维持现有 shim，不做原生持久化/遥测引擎。
