#include "node_backend.hpp"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

const char* kMainScript = R"NODEJS("use strict";
const fs = require("node:fs");
const path = require("node:path");
const { Worker, MessageChannel } = require("node:worker_threads");
const nodeModule = require("node:module");
const configPath = process.argv[2];
function sendJson(frame) { process.stdout.write(JSON.stringify(frame) + "\n"); }
// The worker installs synchronous module resolve/load hooks, which exist only in
// Node >= 22.15. Refuse early with a readable diagnostic instead of failing with
// "registerHooks is not a function" inside the worker.
if (typeof nodeModule.registerHooks !== "function") {
  sendJson({
    t: "fatal",
    error: {
      message:
        "Node extension runtime requires Node >= 22.15 (module.registerHooks is unavailable in " +
        process.version + "); use --extension-runtime quickjs or upgrade Node",
    },
  });
  process.exit(1);
}
const ctl = new Int32Array(new SharedArrayBuffer(4));
const replies = new MessageChannel();
const worker = new Worker(path.join(__dirname, "worker.cjs"), {
  workerData: { configPath, ctl, replyPort: replies.port2 },
  transferList: [replies.port2],
  stdout: true,
  stderr: true,
});
worker.stdout.on("data", (chunk) => { try { process.stderr.write(chunk); } catch (_) {} });
worker.stderr.on("data", (chunk) => { try { process.stderr.write(chunk); } catch (_) {} });
worker.on("message", (msg) => {
  if (msg && (msg.t === "hostCall" || msg.t === "hostCallAsync" || msg.t === "commandResult" || msg.t === "ready" || msg.t === "fatal")) {
    sendJson(msg);
  }
});
worker.on("error", (error) => {
  sendJson({ t: "fatal", error: { message: String(error && error.stack ? error.stack : error) } });
});
worker.on("exit", (code) => {
  if (!globalThis.__piShuttingDown) {
    sendJson({ t: "fatal", error: { message: "Node extension worker exited with code " + code } });
  }
});

let buffer = "";
process.stdin.setEncoding("utf8");
process.stdin.on("data", (chunk) => {
  buffer += chunk;
  let start = 0;
  let newline;
  while ((newline = buffer.indexOf("\n", start)) >= 0) {
    const line = buffer.slice(start, newline).trim();
    start = newline + 1;
    if (!line) continue;
    let frame;
    try { frame = JSON.parse(line); } catch (_) { continue; }
    if (!frame || typeof frame !== "object") continue;
    if (frame.t === "hostResult") {
      replies.port1.postMessage(frame);
      Atomics.store(ctl, 0, 1);
      Atomics.notify(ctl, 0);
    } else if (frame.t === "hostResultAsync") {
      worker.postMessage(frame);
    } else if (frame.t === "command" || frame.t === "notify") {
      worker.postMessage(frame);
    } else if (frame.t === "shutdown") {
      globalThis.__piShuttingDown = true;
      try { worker.terminate(); } catch (_) {}
      setTimeout(() => process.exit(0), 20);
      return;
    }
  }
  buffer = buffer.slice(start);
});
process.stdin.on("end", () => {
  globalThis.__piShuttingDown = true;
  try { worker.terminate(); } catch (_) {}
  process.exit(0);
});
process.stdin.on("error", () => process.exit(0));
)NODEJS";

const char* kWorkerScript = R"NODEJS("use strict";
const fs = require("node:fs");
const vm = require("node:vm");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const { parentPort, workerData, receiveMessageOnPort } = require("node:worker_threads");
const nodeModule = require("node:module");
const registerHooks = typeof nodeModule.registerHooks === "function" ? nodeModule.registerHooks : null;
const isBuiltin =
  typeof nodeModule.isBuiltin === "function"
    ? nodeModule.isBuiltin
    : (name) => typeof name === "string" && name.startsWith("node:");
if (!registerHooks) {
  throw new Error(
    "Node extension runtime requires Node >= 22.15 (module.registerHooks is unavailable in " +
      process.version + ")",
  );
}
const { fileURLToPath } = require("node:url");
const config = JSON.parse(fs.readFileSync(workerData.configPath, "utf8"));
const ctl = workerData.ctl;
const replyPort = workerData.replyPort;
const virtualSources = config.virtualModules || {};
const aliases = config.aliases || {};

function stripUrlSuffix(url) {
  const q = url.indexOf("?");
  const h = url.indexOf("#");
  let end = url.length;
  if (q >= 0 && q < end) end = q;
  if (h >= 0 && h < end) end = h;
  return url.slice(0, end);
}
function isFileFile(p) {
  try { return fs.statSync(p).isFile(); } catch (_) { return false; }
}
function isDirectoryFile(p) {
  try { return fs.statSync(p).isDirectory(); } catch (_) { return false; }
}
const TS_EXTENSIONS = [".ts", ".tsx", ".mts", ".cts", ".js", ".mjs", ".cjs", ".json"];
function resolveExtensionlessFile(specifier, context) {
  let basePath = null;
  let search = "";
  let hash = "";
  const cleanSpecifier = stripUrlSuffix(specifier);
  if (specifier.startsWith("file:")) {
    try { basePath = fileURLToPath(cleanSpecifier); } catch (_) { return null; }
  } else if (specifier.startsWith("/") || specifier.startsWith("./") || specifier.startsWith("../")) {
    const parentUrl = context && context.parentURL ? stripUrlSuffix(context.parentURL) : "";
    if (parentUrl.startsWith("file:")) {
      try {
        basePath = path.resolve(path.dirname(fileURLToPath(parentUrl)), specifier);
      } catch (_) { return null; }
    } else if (specifier.startsWith("/")) {
      basePath = specifier;
    } else {
      return null;
    }
  } else {
    return null;
  }
  if (isFileFile(basePath)) return null;
  const candidates = [];
  for (const ext of TS_EXTENSIONS) {
    if (isFileFile(basePath + ext)) { candidates.push(basePath + ext); break; }
  }
  if (!candidates.length && isDirectoryFile(basePath)) {
    for (const ext of TS_EXTENSIONS) {
      const candidate = path.join(basePath, "index" + ext);
      if (isFileFile(candidate)) { candidates.push(candidate); break; }
    }
  }
  return candidates.length ? candidates[0] : null;
}
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier === "node:sqlite" || specifier === "sqlite") {
      if (Object.prototype.hasOwnProperty.call(virtualSources, "node:sqlite")) {
        return { url: "pi-virtual:" + encodeURIComponent("node:sqlite"), shortCircuit: true };
      }
    }
    if (!isBuiltin(specifier)) {
      let canonical = specifier;
      if (Object.prototype.hasOwnProperty.call(aliases, specifier)) canonical = aliases[specifier];
      if (Object.prototype.hasOwnProperty.call(virtualSources, canonical)) {
        return { url: "pi-virtual:" + encodeURIComponent(canonical), shortCircuit: true };
      }
      if (specifier.startsWith("pi:")) {
        return { url: "pi-virtual:" + encodeURIComponent(specifier), shortCircuit: true };
      }
      const extensionless = resolveExtensionlessFile(specifier, context);
      if (extensionless) {
        const url = pathToFileURL(extensionless).href;
        try { return nextResolve(url, context); } catch (_) { return { url, shortCircuit: true }; }
      }
    }
    return nextResolve(specifier, context);
  },
  load(url, context, nextLoad) {
    if (url.startsWith("pi-virtual:")) {
      const name = decodeURIComponent(url.slice("pi-virtual:".length));
      return { format: "module", source: virtualSources[name] !== undefined ? virtualSources[name] : "", shortCircuit: true };
    }
    const cleanUrl = stripUrlSuffix(url);
    if (cleanUrl.startsWith("file:") && /\.(ts|mts|cts)$/i.test(cleanUrl)) {
      const filePath = fileURLToPath(cleanUrl);
      const source = fs.readFileSync(filePath, "utf8");
      let code = null;
      let stripError = "";
      if (typeof nodeModule.stripTypeScriptTypes === "function") {
        try {
          code = nodeModule.stripTypeScriptTypes(source, { mode: "transform", sourceUrl: cleanUrl });
        } catch (error) {
          stripError = String(error && error.message ? error.message : error);
        }
      }
      if (code === null) {
        const result = hostCall("ts.strip", [{ source, filename: filePath }]);
        if (!result || !result.ok) {
          throw new Error("failed to strip TypeScript from " + filePath + ": " +
            (stripError || (result && result.error ? result.error : "unknown error")));
        }
        code = result.code;
      }
      return { format: "module", source: code, shortCircuit: true };
    }
    return nextLoad(url, context);
  },
});

let hostSeq = 0;
function sanitizeHostValue(value, seen, depth) {
  if (value === null || value === undefined) return value === undefined ? null : null;
  if (typeof value === "function" || typeof value === "symbol") return undefined;
  if (typeof value === "bigint") return String(value);
  if (typeof value === "number" && !Number.isFinite(value)) return null;
  if (typeof value !== "object") return value;
  if (depth > 64) return undefined;
  if (value instanceof Uint8Array) return Array.from(value);
  if (value instanceof Date) return value.toISOString();
  if (seen.has(value)) return undefined;
  seen.add(value);
  if (Array.isArray(value)) {
    const out = value.map((item) => {
      const v = sanitizeHostValue(item, seen, depth + 1);
      return v === undefined ? null : v;
    });
    seen.delete(value);
    return out;
  }
  const out = {};
  for (const key of Object.keys(value)) {
    const v = sanitizeHostValue(value[key], seen, depth + 1);
    if (v !== undefined) out[key] = v;
  }
  seen.delete(value);
  return out;
}
function hostCall(op, args) {
  const id = ++hostSeq;
  Atomics.store(ctl, 0, 0);
  const safeArgs = sanitizeHostValue(args || [], new WeakSet(), 0);
  parentPort.postMessage({ t: "hostCall", id, op, args: safeArgs || [] });
  const deadline = Date.now() + 120000;
  while (Atomics.load(ctl, 0) === 0) {
    const remaining = deadline - Date.now();
    if (remaining <= 0) throw new Error("piHost.call timed out: " + op);
    Atomics.wait(ctl, 0, 0, Math.min(remaining, 1000));
  }
  Atomics.store(ctl, 0, 0);
  const msg = receiveMessageOnPort(replyPort);
  if (!msg) throw new Error("piHost.call response missing: " + op);
  const frame = msg.message;
  if (frame && frame.error) {
    const err = new Error(frame.error.message || String(frame.error));
    if (frame.error.stack) err.stack = frame.error.stack;
    throw err;
  }
  return frame ? frame.result : undefined;
}
let asyncHostSeq = 0;
const asyncHostPending = new Map();
function hostCallAsync(op, args) {
  const id = ++asyncHostSeq;
  const safeArgs = sanitizeHostValue(args || [], new WeakSet(), 0);
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      if (!asyncHostPending.has(id)) return;
      asyncHostPending.delete(id);
      reject(new Error("piHost.callAsync timed out: " + op));
    }, 120000);
    asyncHostPending.set(id, { resolve, reject, timer });
    parentPort.postMessage({ t: "hostCallAsync", id, op, args: safeArgs || [] });
  });
}
globalThis.piHost = {
  call: (kind, op, ...args) => hostCall(op, args),
  callAsync: (kind, op, ...args) => hostCallAsync(op, args),
};

function logMessage(message) {
  try { hostCall("log.error", [{ message: String(message) }]); } catch (_) {}
}

(async () => {
  try {
    const nativeNames = ["process", "Buffer", "console", "setTimeout", "clearTimeout",
      "setInterval", "clearInterval", "setImmediate", "clearImmediate", "queueMicrotask",
      "fetch", "Headers", "Request", "Response", "FormData", "Blob", "AbortController",
      "AbortSignal", "TextEncoder", "TextDecoder", "URL", "URLSearchParams", "btoa", "atob", "EventEmitter"];
    const nativeGlobals = {};
    for (const name of nativeNames) nativeGlobals[name] = globalThis[name];
    vm.runInThisContext(config.bootstrapSource, { filename: "<pi-host-bootstrap>" });
    for (const name of nativeNames) {
      if (nativeGlobals[name] === undefined) {
        try { delete globalThis[name]; } catch (_) {}
      } else {
        globalThis[name] = nativeGlobals[name];
      }
    }
  } catch (error) {
    parentPort.postMessage({ t: "fatal", error: { message: "bootstrap failed: " + (error && error.stack ? error.stack : String(error)) } });
    return;
  }
  const entries = Array.isArray(config.entries) ? config.entries : [];
  for (const entry of entries) {
    try {
      const url = pathToFileURL(entry.path).href + "?pi_instance=" + Date.now() + "_" + entry.index;
      const mod = await import(url);
      const def = mod.default;
      if (typeof def !== "function") {
        logMessage("extension '" + entry.path + "' has no default export function; skipped");
        continue;
      }
      const api = globalThis.__pi_create_api(entry.index, entry.path, entry.name, "", "", !!entry.projectTrusted);
      await def(api);
    } catch (error) {
      logMessage("failed to load extension '" + entry.path + "': " + (error && error.stack ? error.stack : String(error)));
    }
  }
  parentPort.postMessage({ t: "ready", loaded: entries.length });
})();

async function runCommand(op, args) {
  if (op === "call_tool") return await globalThis.__pi_call_tool(args[0], args[1], args[2], args[3]);
  if (op === "call_command") return await globalThis.__pi_call_command(args[0], args[1], args[2], args[3]);
  if (op === "dispatch_hook") return await globalThis.__pi_dispatch_hook(args[0], args[1]);
  if (op === "dispatch_event") return await globalThis.__pi_dispatch_event(args[0], args[1]);
  if (op === "call_global") {
    const name = String(args[0]);
    const fn = globalThis[name];
    if (typeof fn !== "function") throw new Error("Missing host helper: " + name);
    const callArgs = Array.isArray(args[1]) ? args[1] : [];
    return await fn.apply(globalThis, callArgs);
  }
  throw new Error("Unknown Node backend command: " + op);
}

parentPort.on("message", async (frame) => {
  if (!frame || typeof frame !== "object") return;
  if (frame.t === "hostResultAsync") {
    const pending = asyncHostPending.get(frame.id);
    if (pending) {
      clearTimeout(pending.timer);
      asyncHostPending.delete(frame.id);
      if (frame.error) {
        const err = new Error(frame.error.message || String(frame.error));
        if (frame.error.stack) err.stack = frame.error.stack;
        pending.reject(err);
      } else {
        pending.resolve(frame.result);
      }
    }
    return;
  }
  if (frame.t === "notify") {
    try { await runCommand(frame.op, frame.args || []); }
    catch (error) { logMessage("event dispatch failed: " + (error && error.stack ? error.stack : String(error))); }
    return;
  }
  if (frame.t !== "command") return;
  try {
    const result = await runCommand(frame.op, frame.args || []);
    parentPort.postMessage({ t: "commandResult", id: frame.id, result: result === undefined ? null : result });
  } catch (error) {
    parentPort.postMessage({ t: "commandResult", id: frame.id, error: { message: String(error && error.message ? error.message : error), stack: error && error.stack ? String(error.stack) : "" } });
  }
});
)NODEJS";

bool writeIfChanged(const fs::path& path, const std::string& content) {
  std::error_code ec;
  if (fs::is_regular_file(path, ec)) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    if (ss.str() == content) return true;
  }
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
  fs::path tmp = path;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) return false;
  }
  fs::rename(tmp, path, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

}  // namespace

struct NodeBackend::Pending {
  bool done = false;
  bool ok = false;
  Json result = Json();
  std::string error;
};

struct NodeBackend::Impl {
  mutable std::mutex mutex;
  std::condition_variable cv;
  HostCallHandler handler;
  std::thread reader;
#ifndef _WIN32
  pid_t pid = -1;
  int writeFd = -1;
  FILE* readFile = nullptr;
#endif
  std::atomic<bool> running{false};
  std::atomic<bool> ready{false};
  bool stopRequested = false;
  std::string startError;
  size_t loadedCount = 0;
  std::atomic<uint64_t> nextId{1};
  std::map<uint64_t, std::shared_ptr<Pending>> pending;
  std::mutex writeMutex;
#ifndef _WIN32
  bool writeFrame(const Json& frame) {
    const std::string line = frame.dump() + "\n";
    std::lock_guard<std::mutex> lock(writeMutex);
    if (writeFd < 0) return false;
    const char* data = line.data();
    size_t remaining = line.size();
    while (remaining > 0) {
      ssize_t written = ::write(writeFd, data, remaining);
      if (written <= 0) {
        if (errno == EINTR) continue;
        return false;
      }
      data += written;
      remaining -= static_cast<size_t>(written);
    }
    return true;
  }
#endif
  std::vector<std::thread> asyncWorkers;
  std::mutex asyncWorkersMutex;
  fs::path configPath;
};

NodeBackend::NodeBackend() : impl_(std::make_unique<Impl>()) {}
NodeBackend::~NodeBackend() { stop(); }

std::string NodeBackend::findNodeExecutable() {
  const char* explicitPath = std::getenv("PI_NODE_EXECUTABLE");
  if (explicitPath && *explicitPath) return std::string(explicitPath);
  const char* pathEnv = std::getenv("PATH");
  if (!pathEnv) return "node";
  std::string paths(pathEnv);
#ifdef _WIN32
  const char sep = ';';
  const char* exeNames[] = {"node.exe", "node.cmd", "node"};
#else
  const char sep = ':';
  const char* exeNames[] = {"node"};
#endif
  size_t start = 0;
  while (start <= paths.size()) {
    size_t end = paths.find(sep, start);
    std::string dir = end == std::string::npos ? paths.substr(start) : paths.substr(start, end - start);
    if (!dir.empty()) {
      for (const char* name : exeNames) {
        std::error_code ec;
        fs::path candidate = fs::path(dir) / name;
        if (fs::is_regular_file(candidate, ec)) return candidate.string();
      }
    }
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return "node";
}

bool NodeBackend::start(const std::string& cwd, const std::string& cacheDir,
                        const Json& config, HostCallHandler handler, std::string* error) {
  auto fail = [&](const std::string& message) {
    if (error) *error = message;
    return false;
  };
#ifndef _WIN32
  // Writing the JSONL protocol to a Node child that exited (or never exec'd) must
  // yield EPIPE, not terminate the host process with SIGPIPE.
  struct sigaction ignorePipe {};
  ignorePipe.sa_handler = SIG_IGN;
  sigemptyset(&ignorePipe.sa_mask);
  ::sigaction(SIGPIPE, &ignorePipe, nullptr);

  fs::path base = fs::path(cacheDir.empty() ? (fs::path(cwd) / ".pi-node-cache").string()
                                            : cacheDir) /
                  "node-extensions";
  std::error_code ec;
  fs::create_directories(base, ec);
  if (!writeIfChanged(base / "main.cjs", kMainScript) ||
      !writeIfChanged(base / "worker.cjs", kWorkerScript)) {
    return fail("cannot write Node backend bootstrap scripts");
  }
  static std::atomic<uint64_t> counter{1};
  const uint64_t instance = counter.fetch_add(1);
  impl_->configPath = base / ("config-" + std::to_string(getpid()) + "-" +
                              std::to_string(instance) + ".json");
  if (!writeIfChanged(impl_->configPath, config.dump())) {
    return fail("cannot write Node backend configuration");
  }
  int inPipe[2] = {-1, -1};
  int outPipe[2] = {-1, -1};
  if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0) {
    if (inPipe[0] >= 0) ::close(inPipe[0]);
    if (inPipe[1] >= 0) ::close(inPipe[1]);
    if (outPipe[0] >= 0) ::close(outPipe[0]);
    if (outPipe[1] >= 0) ::close(outPipe[1]);
    return fail("cannot create Node backend pipes");
  }
  const std::string nodePath = findNodeExecutable();
  const std::string mainPath = (base / "main.cjs").string();
  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(inPipe[0]); ::close(inPipe[1]);
    ::close(outPipe[0]); ::close(outPipe[1]);
    return fail("cannot fork Node process");
  }
  if (pid == 0) {
    ::dup2(inPipe[0], STDIN_FILENO);
    ::dup2(outPipe[1], STDOUT_FILENO);
    ::close(inPipe[0]); ::close(inPipe[1]);
    ::close(outPipe[0]); ::close(outPipe[1]);
    if (chdir(cwd.c_str()) != 0) {
      // Keep running in the original directory if the request fails.
    }
    ::execlp(nodePath.c_str(), nodePath.c_str(), "--disable-warning=ExperimentalWarning",
             mainPath.c_str(), impl_->configPath.string().c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(inPipe[0]);
  ::close(outPipe[1]);
  impl_->pid = pid;
  impl_->writeFd = inPipe[1];
  impl_->readFile = ::fdopen(outPipe[0], "r");
  if (!impl_->readFile) {
    ::close(inPipe[1]);
    ::kill(pid, SIGKILL);
    int status = 0;
    ::waitpid(pid, &status, 0);
    impl_->pid = -1;
    impl_->writeFd = -1;
    return fail("cannot open Node backend output");
  }
  impl_->handler = std::move(handler);
  impl_->stopRequested = false;
  impl_->ready.store(false);
  impl_->running.store(true);
  Impl* impl = impl_.get();
  impl->reader = std::thread([impl]() {
    FILE* file = impl->readFile;
    char* line = nullptr;
    size_t capacity = 0;
    while (impl->running.load()) {
      ssize_t length = ::getline(&line, &capacity, file);
      if (length < 0) break;
      while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = '\0';
      if (length == 0) continue;
      std::string parseError;
      Json frame = Json::parse(std::string(line, static_cast<size_t>(length)), &parseError);
      if (!parseError.empty() || !frame.isObject()) continue;
      const std::string type = frame.stringOr("t");
      if (type == "hostCall") {
        const uint64_t id = static_cast<uint64_t>(frame.intOr("id", 0));
        const std::string op = frame.stringOr("op");
        std::vector<Json> args;
        if (const Json* arr = frame.find("args"); arr && arr->isArray()) {
          args = arr->asArray();
        }
        bool ok = true;
        bool hasResult = false;
        Json result = Json();
        std::string callError;
        try {
          if (impl->handler) {
            auto value = impl->handler(op, args);
            if (value.has_value()) {
              hasResult = true;
              result = *value;
            }
          }
        } catch (const std::exception& exc) {
          ok = false;
          callError = exc.what();
        }
        Json reply = Json::object();
        reply.set("t", "hostResult");
        reply.set("id", static_cast<int64_t>(id));
        reply.set("ok", ok);
        reply.set("hasResult", hasResult);
        if (hasResult) reply.set("result", result);
        if (!ok) reply.set("error", Json::object({{"message", Json(callError)}}));
        const std::string lineOut = reply.dump() + "\n";
        std::lock_guard<std::mutex> lock(impl->writeMutex);
        if (impl->writeFd >= 0) {
          const char* data = lineOut.data();
          size_t remaining = lineOut.size();
          while (remaining > 0) {
            ssize_t written = ::write(impl->writeFd, data, remaining);
            if (written <= 0) {
              if (errno == EINTR) continue;
              break;
            }
            data += written;
            remaining -= static_cast<size_t>(written);
          }
        }
      } else if (type == "hostCallAsync") {
        const uint64_t id = static_cast<uint64_t>(frame.intOr("id", 0));
        const std::string op = frame.stringOr("op");
        std::vector<Json> args;
        if (const Json* arr = frame.find("args"); arr && arr->isArray()) {
          args = arr->asArray();
        }
        std::thread asyncWorker([impl, id, op, args = std::move(args)]() {
          bool ok = true;
          bool hasResult = false;
          Json result = Json();
          std::string callError;
          try {
            if (impl->handler) {
              auto value = impl->handler(op, args);
              if (value.has_value()) {
                hasResult = true;
                result = *value;
              }
            }
          } catch (const std::exception& exc) {
            ok = false;
            callError = exc.what();
          } catch (...) {
            ok = false;
            callError = "Node async host call failed";
          }
          Json reply = Json::object();
          reply.set("t", "hostResultAsync");
          reply.set("id", static_cast<int64_t>(id));
          reply.set("ok", ok);
          reply.set("hasResult", hasResult);
          if (hasResult) reply.set("result", result);
          if (!ok) reply.set("error", Json::object({{"message", Json(callError)}}));
          impl->writeFrame(reply);
        });
        {
          std::lock_guard<std::mutex> lock(impl->asyncWorkersMutex);
          impl->asyncWorkers.push_back(std::move(asyncWorker));
        }
      } else if (type == "commandResult") {
        const uint64_t id = static_cast<uint64_t>(frame.intOr("id", 0));
        std::shared_ptr<Pending> waiter;
        {
          std::lock_guard<std::mutex> lock(impl->mutex);
          auto it = impl->pending.find(id);
          if (it != impl->pending.end()) {
            waiter = it->second;
            impl->pending.erase(it);
          }
        }
        if (waiter) {
          if (const Json* err = frame.find("error"); err && err->isObject()) {
            waiter->ok = false;
            waiter->error = err->stringOr("message", "Node command failed");
          } else {
            waiter->ok = true;
            if (const Json* result = frame.find("result")) waiter->result = *result;
            else waiter->result = Json();
          }
          std::lock_guard<std::mutex> lock(impl->mutex);
          waiter->done = true;
          impl->cv.notify_all();
        }
      } else if (type == "ready") {
        {
          std::lock_guard<std::mutex> lock(impl->mutex);
          impl->loadedCount = static_cast<size_t>(std::max<int64_t>(0, frame.intOr("loaded", 0)));
          impl->ready.store(true);
          impl->cv.notify_all();
        }
      } else if (type == "fatal") {
        std::string message = "Node extension runtime failed";
        if (const Json* errFrame = frame.find("error"); errFrame && errFrame->isObject()) {
          message = errFrame->stringOr("message", message);
        } else if (const Json* errString = frame.find("error"); errString && errString->isString()) {
          message = errString->asString();
        }
        {
          std::lock_guard<std::mutex> lock(impl->mutex);
          if (!impl->ready.load()) impl->startError = message;
          for (auto& entry : impl->pending) {
            if (!entry.second->done) {
              entry.second->done = true;
              entry.second->ok = false;
              entry.second->error = message;
            }
          }
          impl->ready.store(false);
          impl->running.store(false);
          impl->cv.notify_all();
        }
        std::cerr << "pi-cpp: extension: " << message << "\n";
      }
    }
    impl->running.store(false);
    impl->ready.store(false);
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (auto& entry : impl->pending) {
        if (!entry.second->done) {
          entry.second->done = true;
          entry.second->ok = false;
          entry.second->error = "Node extension runtime exited";
        }
      }
      impl->cv.notify_all();
    }
  });
  std::unique_lock<std::mutex> lock(impl_->mutex);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  if (!impl_->cv.wait_until(lock, deadline, [&]() { return impl_->ready.load() || !impl_->running.load(); })) {
    lock.unlock();
    stop();
    return fail("Node backend did not start in time");
  }
  if (!impl_->ready.load()) {
    std::string message = impl_->startError.empty() ? "Node backend failed to start" : impl_->startError;
    lock.unlock();
    stop();
    return fail(message);
  }
  return true;
#else
  (void)cwd;
  (void)cacheDir;
  (void)config;
  (void)handler;
  return fail("Node extension backend is not supported on Windows builds");
#endif
}

void NodeBackend::stop() {
#ifndef _WIN32
  if (!impl_) return;
  bool wasRunning = impl_->running.exchange(false);
  if (impl_->writeFd >= 0) {
    const std::string shutdown = "{\"t\":\"shutdown\"}\n";
    {
      std::lock_guard<std::mutex> lock(impl_->writeMutex);
      if (impl_->writeFd >= 0) {
        ssize_t ignored = ::write(impl_->writeFd, shutdown.data(), shutdown.size());
        (void)ignored;
      }
    }
    ::close(impl_->writeFd);
    impl_->writeFd = -1;
  }
  if (impl_->pid > 0) {
    int status = 0;
    bool reaped = false;
    for (int i = 0; i < 40; ++i) {
      pid_t result = ::waitpid(impl_->pid, &status, WNOHANG);
      if (result == impl_->pid || result < 0) {
        reaped = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (!reaped) {
      ::kill(impl_->pid, SIGKILL);
      ::waitpid(impl_->pid, &status, 0);
    }
    impl_->pid = -1;
  }
  if (impl_->reader.joinable()) {
    if (impl_->readFile) {
      // Closing the read end lets the reader exit if the child already ended.
      // The child has been reaped above; join should finish promptly.
    }
    impl_->reader.join();
  }
  if (impl_->readFile) {
    ::fclose(impl_->readFile);
    impl_->readFile = nullptr;
  }
  if (!impl_->configPath.empty()) {
    std::error_code ec;
    fs::remove(impl_->configPath, ec);
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->ready.store(false);
    for (auto& entry : impl_->pending) {
      if (!entry.second->done) {
        entry.second->done = true;
        entry.second->ok = false;
        entry.second->error = "Node extension runtime was stopped";
      }
    }
    impl_->cv.notify_all();
  }
  std::vector<std::thread> asyncWorkers;
  {
    std::lock_guard<std::mutex> lock(impl_->asyncWorkersMutex);
    asyncWorkers.swap(impl_->asyncWorkers);
  }
  for (auto& worker : asyncWorkers) {
    if (worker.joinable()) worker.join();
  }
  (void)wasRunning;
#endif
}

bool NodeBackend::isRunning() const {
  return impl_ && impl_->running.load();
}

size_t NodeBackend::loadedCount() const {
  if (!impl_) return 0;
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->loadedCount;
}

Json NodeBackend::callGlobalStrict(const std::string& name, const Json& args, int timeoutMs) {
#ifndef _WIN32
  if (!impl_ || !impl_->running.load() || impl_->writeFd < 0) {
    throw std::runtime_error("Node extension runtime is not running");
  }
  auto waiter = std::make_shared<Pending>();
  const uint64_t id = impl_->nextId.fetch_add(1);
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->pending[id] = waiter;
  }
  Json frame = Json::object();
  frame.set("t", "command");
  frame.set("id", static_cast<int64_t>(id));
  frame.set("op", "call_global");
  Json argsArray = Json::array();
  argsArray.push(Json(name));
  argsArray.push(args);
  frame.set("args", std::move(argsArray));
  const std::string line = frame.dump() + "\n";
  bool writeFailed = false;
  {
    std::lock_guard<std::mutex> lock(impl_->writeMutex);
    if (impl_->writeFd < 0) {
      writeFailed = true;
    } else {
      const char* data = line.data();
      size_t remaining = line.size();
      while (remaining > 0) {
        ssize_t written = ::write(impl_->writeFd, data, remaining);
        if (written <= 0) {
          if (errno == EINTR) continue;
          writeFailed = true;
          break;
        }
        data += written;
        remaining -= static_cast<size_t>(written);
      }
    }
  }
  if (writeFailed) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->pending.erase(id);
    throw std::runtime_error("Failed to send command to Node extension runtime");
  }
  std::unique_lock<std::mutex> lock(impl_->mutex);
  bool completed = impl_->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                      [&]() { return waiter->done || !impl_->running.load(); });
  impl_->pending.erase(id);
  if (!completed || !waiter->done) {
    throw std::runtime_error("Node global call '" + name + "' timed out");
  }
  if (!waiter->ok) {
    throw std::runtime_error(waiter->error.empty() ? ("Node global call '" + name + "' failed")
                                                   : waiter->error);
  }
  return waiter->result;
#else
  (void)name; (void)args; (void)timeoutMs;
  throw std::runtime_error("Node extension backend is not supported on Windows builds");
#endif
}

Json NodeBackend::callGlobal(const std::string& name, const Json& args, int timeoutMs) {
#ifdef _WIN32
  (void)name; (void)args; (void)timeoutMs;
  return Json();
#else
  if (!impl_ || !impl_->running.load() || impl_->writeFd < 0) return Json();
  try {
    return callGlobalStrict(name, args, timeoutMs);
  } catch (const std::exception& error) {
    std::cerr << "pi-cpp: extension: Node global call '" << name << "' failed: "
              << error.what() << "\n";
    return Json();
  }
#endif
}

Json NodeBackend::callTool(int handle, const std::string& toolCallId, const Json& params,
                           const Json& context, int timeoutMs) {
  Json args = Json::array();
  args.push(Json(handle));
  args.push(Json(toolCallId));
  args.push(params);
  args.push(context);
  // callGlobal expects args array for the JS helper; use a dedicated command below.
#ifndef _WIN32
  if (!impl_ || !impl_->running.load() || impl_->writeFd < 0) {
    throw std::runtime_error("Node extension runtime is not running");
  }
  auto waiter = std::make_shared<Pending>();
  const uint64_t id = impl_->nextId.fetch_add(1);
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->pending[id] = waiter;
  }
  Json frame = Json::object();
  frame.set("t", "command");
  frame.set("id", static_cast<int64_t>(id));
  frame.set("op", "call_tool");
  frame.set("args", args);
  const std::string line = frame.dump() + "\n";
  {
    std::lock_guard<std::mutex> lock(impl_->writeMutex);
    if (impl_->writeFd >= 0) {
      const char* data = line.data();
      size_t remaining = line.size();
      while (remaining > 0) {
        ssize_t written = ::write(impl_->writeFd, data, remaining);
        if (written <= 0) { if (errno == EINTR) continue; break; }
        data += written;
        remaining -= static_cast<size_t>(written);
      }
    }
  }
  std::unique_lock<std::mutex> lock(impl_->mutex);
  bool completed = impl_->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                      [&]() { return waiter->done || !impl_->running.load(); });
  impl_->pending.erase(id);
  if (!completed || !waiter->done) throw std::runtime_error("Node tool call timed out");
  if (!waiter->ok) throw std::runtime_error(waiter->error.empty() ? "Node tool call failed" : waiter->error);
  return waiter->result;
#else
  (void)args; (void)timeoutMs;
  throw std::runtime_error("Node extension backend is not supported on Windows builds");
#endif
}

Json NodeBackend::callCommand(int handle, const std::string& commandArgs,
                              const std::string& rawInput, const Json& context,
                              int timeoutMs) {
  Json args = Json::array();
  args.push(Json(handle));
  args.push(Json(commandArgs));
  args.push(Json(rawInput));
  args.push(context);
#ifndef _WIN32
  if (!impl_ || !impl_->running.load() || impl_->writeFd < 0) {
    throw std::runtime_error("Node extension runtime is not running");
  }
  auto waiter = std::make_shared<Pending>();
  const uint64_t id = impl_->nextId.fetch_add(1);
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->pending[id] = waiter;
  }
  Json frame = Json::object();
  frame.set("t", "command");
  frame.set("id", static_cast<int64_t>(id));
  frame.set("op", "call_command");
  frame.set("args", args);
  const std::string line = frame.dump() + "\n";
  {
    std::lock_guard<std::mutex> lock(impl_->writeMutex);
    if (impl_->writeFd >= 0) {
      const char* data = line.data();
      size_t remaining = line.size();
      while (remaining > 0) {
        ssize_t written = ::write(impl_->writeFd, data, remaining);
        if (written <= 0) { if (errno == EINTR) continue; break; }
        data += written;
        remaining -= static_cast<size_t>(written);
      }
    }
  }
  std::unique_lock<std::mutex> lock(impl_->mutex);
  bool completed = impl_->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                      [&]() { return waiter->done || !impl_->running.load(); });
  impl_->pending.erase(id);
  if (!completed || !waiter->done) throw std::runtime_error("Node command timed out");
  if (!waiter->ok) throw std::runtime_error(waiter->error.empty() ? "Node command failed" : waiter->error);
  return waiter->result;
#else
  (void)args; (void)timeoutMs;
  throw std::runtime_error("Node extension backend is not supported on Windows builds");
#endif
}

Json NodeBackend::dispatchHook(const std::string& eventName, const Json& event) {
  Json args = Json::array();
  args.push(Json(eventName));
  args.push(event);
  return callGlobal("__pi_dispatch_hook", args, 30000);
}

Json NodeBackend::dispatchHookStrict(const std::string& eventName, const Json& event) {
  Json args = Json::array();
  args.push(Json(eventName));
  args.push(event);
  return callGlobalStrict("__pi_dispatch_hook", args, 30000);
}

void NodeBackend::dispatchEvent(const std::string& eventName, const Json& payload) {
#ifndef _WIN32
  if (!impl_ || !impl_->running.load() || impl_->writeFd < 0) return;
  Json frame = Json::object();
  frame.set("t", "notify");
  frame.set("op", "dispatch_event");
  Json args = Json::array();
  args.push(Json(eventName));
  args.push(payload);
  frame.set("args", args);
  const std::string line = frame.dump() + "\n";
  std::lock_guard<std::mutex> lock(impl_->writeMutex);
  if (impl_->writeFd >= 0) {
    ssize_t ignored = ::write(impl_->writeFd, line.data(), line.size());
    (void)ignored;
  }
#else
  (void)eventName; (void)payload;
#endif
}

}  // namespace pi::runtime::detail
