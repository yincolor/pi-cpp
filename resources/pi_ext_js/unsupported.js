// Compatibility contract for the pi-cpp QuickJS Node built-in subset.
// Adapted from pi-rust crates/pi-js/src/unsupported.rs (MIT).
export const ERR_PI_UNSUPPORTED = "ERR_PI_UNSUPPORTED";

export const IMPLEMENTED_MODULES = [
  "assert", "assert/strict", "buffer", "child_process", "console", "constants", "crypto",
  "events", "fs", "fs/promises", "module", "os", "path", "perf_hooks", "process",
  "punycode", "querystring", "readline/promises", "stream", "stream/consumers", "stream/promises", "stream/web",
  "string_decoder", "test", "timers", "timers/promises", "url", "util", "util/types", "zlib",
];

export const UNSUPPORTED_MODULES = [
  "cluster", "dgram", "http2", "repl",
  "sqlite", "wasi",
];

export const UNSUPPORTED_PACKAGES = ["@earendil-works/chord"];

export const UNSUPPORTED_APIS = [
  "process.binding, process.dlopen (native .node addons), process.setUncaughtExceptionCaptureCallback",
  "process.exit throws ERR_PI_UNSUPPORTED (extension worker cannot terminate the host); process.kill is a no-op stub",
  "child_process.fork, child_process stdio socket/IPC handles, and options.detached/shell are not implemented; async spawn/exec run synchronously before emitting events",
  "dgram, cluster, http2, sqlite, repl, wasi",
  "@earendil-works/chord (cross-process object runtime and all subpaths) is not implemented; imports throw ERR_PI_UNSUPPORTED with diagnostics",
  "crypto: only hash (sha1/sha256/sha512/md5 via OpenSSL), HMAC, PBKDF2, randomBytes/randomUUID/randomFillSync, timingSafeEqual; no ciphers, key generation, X509, WebCrypto",
  "zlib: only gzip/gunzip/deflate/inflate/raw/unzip sync (zlib backend); no brotli, async streams, or dictionary options",
  "fs: common sync/promise operations only; no open/read/write fd APIs, watchers, streams, glob, rm recursive edge-case fidelity, or Windows-specific modes",
  "stream: minimal Readable/Writable/Duplex/Transform/PassThrough, consumers, pipeline/finished; no object-mode/backpressure fidelity or stream/web byte streams",
  "fetch: basic global fetch/Headers/Request/Response/Blob/FormData using the synchronous libcurl bridge; no streaming response bodies, AbortSignal cancellation, redirect policy controls, or multipart FormData encoding",
];

export const DIFFERENCES = [
  "process.nextTick is scheduled via a promise microtask (ordering relative to other already-queued promise jobs may differ from Node)",
  "setTimeout/setInterval/setImmediate are driven by the extension loop thread; callback exceptions go to the host error handler",
  "child_process.spawn/exec are pseudo-asynchronous: the child runs synchronously via shell then stdout/stderr/exit/close events are emitted in a microtask; stdout/stderr are captured as buffers, not live pipes",
  "console output is written to the host process stdout/stderr through piHost",
  "require/import use the pi-cpp module loader; JSON/CJS/ESM interop follows pi-cpp rules (CJS default export only when imported from ESM; require of ESM uses QuickJS's JS_RequireModule)",
  "fs paths resolve relative to the process cwd tracked by the extension host (process.chdir updates it)",
  "URL is a pragmatic parser for common http(s)/file URLs; URLSearchParams is implemented; full WHATWG IDNA/percent-encoding edge cases are not guaranteed",
  "querystring.escape encodes spaces as %20 (matching Node querystring)",
  "util.inspect is a minimal JSON/string formatter; parseArgs/MIME/errors proxy helpers are not implemented",
  "zlib compressed byte output can differ from Node's zlib implementation; roundtrip compatibility is preserved",
  "unsupported modules throw ERR_PI_UNSUPPORTED on import; unsupported APIs throw ERR_PI_UNSUPPORTED with the API name",
  "@earendil-works/chord imports throw ERR_PI_UNSUPPORTED on import; use --extension-runtime node or avoid chord-dependent extensions",
];

export function unsupportedError(api) {
  const err = new Error(api + " is not supported in pi-cpp QuickJS extensions");
  err.code = ERR_PI_UNSUPPORTED;
  return err;
}

export function assertSupported(api, supported) {
  if (!supported) throw unsupportedError(api);
}

export default {
  ERR_PI_UNSUPPORTED,
  IMPLEMENTED_MODULES,
  UNSUPPORTED_MODULES,
  UNSUPPORTED_PACKAGES,
  UNSUPPORTED_APIS,
  DIFFERENCES,
  unsupportedError,
  assertSupported,
};
