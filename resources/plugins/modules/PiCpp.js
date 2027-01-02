// pi-cpp plugin API v0.1 (QuickJS). This module is the public surface for
// pi-cpp native plugins; it intentionally does not expose pi-agent or Node
// compatibility modules.

const EVENT_ALIASES = {
  "session.start": "session_start",
  "session.end": "session_shutdown",
  "tool.before": "tool_call",
  "tool.after": "tool_result",
  "message.end": "message_end",
  "turn.end": "turn_end",
  "agent.start": "agent_start",
  "agent.end": "agent_end",
  "agent.settled": "agent_settled",
  "agent.before_settle": "agent_before_settle",
  "agent.before_start": "before_agent_start",
  "context": "context",
  "context.with_system": "context_with_system",
  "provider.before_request": "before_provider_request",
  "provider.before_headers": "before_provider_headers",
  "provider.after_response": "after_provider_response",
  "provider.stream_event": "provider_stream_event",
  "resources.discover": "resources_discover",
  "user.bash": "user_bash",
  "input": "input",
};

// Minimal JSON Schema builders for tool parameters (replaces external TypeBox
// dependency with a small pi-cpp-native helper).
export const schema = {
  object(properties, required) {
    const out = { type: "object", properties: properties || {} };
    if (Array.isArray(required) && required.length > 0) out.required = required.map(String);
    return out;
  },
  string(options) { return Object.assign({ type: "string" }, options || {}); },
  number(options) { return Object.assign({ type: "number" }, options || {}); },
  integer(options) { return Object.assign({ type: "integer" }, options || {}); },
  boolean(options) { return Object.assign({ type: "boolean" }, options || {}); },
  array(items, options) { return Object.assign({ type: "array", items: items || {} }, options || {}); },
  enum(values, options) {
    return Object.assign({ type: "string", enum: (values || []).map(String) }, options || {});
  },
  any(options) { return Object.assign({}, options || {}); },
};

function mapEvent(name) {
  const key = String(name);
  return Object.prototype.hasOwnProperty.call(EVENT_ALIASES, key) ? EVENT_ALIASES[key] : key;
}

const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

function bytesToBase64(bytes) {
  let out = "";
  for (let i = 0; i < bytes.length; i += 3) {
    const b0 = bytes[i];
    const b1 = i + 1 < bytes.length ? bytes[i + 1] : 0;
    const b2 = i + 2 < bytes.length ? bytes[i + 2] : 0;
    out += B64[b0 >> 2] + B64[((b0 & 3) << 4) | (b1 >> 4)];
    out += i + 1 < bytes.length ? B64[((b1 & 15) << 2) | (b2 >> 6)] : "=";
    out += i + 2 < bytes.length ? B64[b2 & 63] : "=";
  }
  return out;
}

function base64ToBytes(text) {
  const clean = String(text || "").replace(/[^A-Za-z0-9+/=]/g, "");
  const out = [];
  let val = 0;
  let bits = -8;
  for (let i = 0; i < clean.length; i++) {
    const c = clean[i];
    if (c === "=") break;
    const idx = B64.indexOf(c);
    if (idx < 0) continue;
    val = (val << 6) + idx;
    bits += 6;
    if (bits >= 0) {
      out.push((val >> bits) & 255);
      bits -= 8;
    }
  }
  return new Uint8Array(out);
}

function encodeUtf8(text) {
  if (typeof TextEncoder !== "undefined") return new TextEncoder().encode(String(text));
  const bytes = [];
  for (let i = 0; i < String(text).length; i++) {
    let code = String(text).charCodeAt(i);
    if (code < 0x80) bytes.push(code);
    else if (code < 0x800) bytes.push(0xc0 | (code >> 6), 0x80 | (code & 63));
    else bytes.push(0xe0 | (code >> 12), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
  }
  return new Uint8Array(bytes);
}

function decodeUtf8(bytes) {
  if (typeof TextDecoder !== "undefined") return new TextDecoder("utf-8").decode(bytes);
  let out = "";
  for (let i = 0; i < bytes.length; ) {
    const b0 = bytes[i++];
    if (b0 < 0x80) out += String.fromCharCode(b0);
    else if ((b0 & 0xe0) === 0xc0) out += String.fromCharCode(((b0 & 31) << 6) | (bytes[i++] & 63));
    else if ((b0 & 0xf0) === 0xe0) {
      out += String.fromCharCode(((b0 & 15) << 12) | ((bytes[i++] & 63) << 6) | (bytes[i++] & 63));
    } else {
      const cp = ((b0 & 7) << 18) | ((bytes[i++] & 63) << 12) | ((bytes[i++] & 63) << 6) | (bytes[i++] & 63);
      const v = cp - 0x10000;
      out += String.fromCharCode(0xd800 | (v >> 10), 0xdc00 | (v & 1023));
    }
  }
  return out;
}

function createContext(legacyCtx, meta, legacyApi) {
  const host = (op, params) => pluginHost.call("plugin.sync", op, params || {});
  // Asynchronous host call: the operation runs on a host worker thread and
  // resolves a Promise on the plugin loop, so blocking I/O (process execution,
  // HTTP) never stalls other plugin callbacks or timers.
  const hostAsync = (op, params) => pluginHost.callAsync("plugin.async", op, params || {});
  const baseCtx = legacyCtx && typeof legacyCtx === "object" ? legacyCtx : null;
  const cwd = baseCtx && typeof baseCtx.cwd === "string" && baseCtx.cwd ? baseCtx.cwd : meta.cwd;
  const legacyUi = baseCtx && baseCtx.ui ? baseCtx.ui : null;
  const ctx = {
    cwd,
    plugin: meta.name,
    signal: baseCtx ? baseCtx.signal : undefined,
    toolCallId: baseCtx ? baseCtx.toolCallId : undefined,
    ui: {
      notify(message, type) {
        if (legacyUi && typeof legacyUi.notify === "function") return legacyUi.notify(message, type);
        host("ui.notify", { message: String(message), notifyType: type === undefined ? undefined : String(type) });
      },
      confirm(title, message, options) {
        if (legacyUi && typeof legacyUi.confirm === "function") {
          return legacyUi.confirm(title, message === undefined ? "" : message, options);
        }
        return Promise.resolve(false);
      },
      select(title, options, opts) {
        if (legacyUi && typeof legacyUi.select === "function") return legacyUi.select(title, options, opts);
        return Promise.resolve(undefined);
      },
      input(title, placeholder, opts) {
        if (legacyUi && typeof legacyUi.input === "function") return legacyUi.input(title, placeholder, opts);
        return Promise.resolve(undefined);
      },
      editor(title, prefill) {
        if (legacyUi && typeof legacyUi.editor === "function") return legacyUi.editor(title, prefill);
        return Promise.resolve(undefined);
      },
      setStatus(key, text) {
        if (legacyUi && typeof legacyUi.setStatus === "function") legacyUi.setStatus(key, text);
      },
      setWidget(key, lines, options) {
        if (legacyUi && typeof legacyUi.setWidget === "function") legacyUi.setWidget(key, lines, options);
      },
      setTitle(title) {
        if (legacyUi && typeof legacyUi.setTitle === "function") legacyUi.setTitle(title);
      },
      setWorkingMessage(message) {
        if (legacyUi && typeof legacyUi.setWorkingMessage === "function") legacyUi.setWorkingMessage(message);
      },
      setWorkingVisible(visible) {
        if (legacyUi && typeof legacyUi.setWorkingVisible === "function") legacyUi.setWorkingVisible(visible);
      },
      setEditorText(text) {
        if (legacyUi && typeof legacyUi.setEditorText === "function") legacyUi.setEditorText(text);
      },
      getEditorText() {
        if (legacyUi && typeof legacyUi.getEditorText === "function") return legacyUi.getEditorText();
        return "";
      },
    },
    fs: {
      readText(path) { return host("plugin.fs.readText", { path: String(path) }); },
      writeText(path, text, options) {
        host("plugin.fs.writeText", {
          path: String(path),
          data: String(text),
          append: !!(options && options.append),
        });
      },
      exists(path) { return !!host("plugin.fs.exists", { path: String(path) }); },
      readdir(path) { return host("plugin.fs.readdir", { path: String(path) }) || []; },
    },
    env: {
      get(name) {
        const value = host("plugin.env.get", { name: String(name) });
        return value === null || value === undefined ? undefined : String(value);
      },
    },
    exec: async function (command, argsOrOptions, maybeOptions) {
      let argv = null;
      let options = {};
      if (Array.isArray(argsOrOptions)) {
        argv = argsOrOptions.map(String);
        options = maybeOptions && typeof maybeOptions === "object" ? maybeOptions : {};
      } else if (Array.isArray(command)) {
        argv = command.map(String);
        options = argsOrOptions && typeof argsOrOptions === "object" ? argsOrOptions : {};
      } else {
        options = argsOrOptions && typeof argsOrOptions === "object" ? argsOrOptions : {};
      }
      const params = {
        cwd: options.cwd ? String(options.cwd) : cwd,
        timeoutMs: options.timeoutMs === undefined ? 30000 : Number(options.timeoutMs),
        input: options.input === undefined ? "" : String(options.input),
      };
      if (argv) params.argv = argv;
      else params.command = String(command);
      if (options.env && typeof options.env === "object") params.env = options.env;
      const result = (await hostAsync("plugin.exec", params)) || {};
      return {
        code: Number(result.code || 0),
        stdout: String(result.stdout || ""),
        stderr: String(result.stderr || ""),
      };
    },
    http: {
      async fetch(url, options) {
        const opts = options && typeof options === "object" ? options : {};
        const headers = [];
        if (opts.headers && typeof opts.headers === "object") {
          for (const key of Object.keys(opts.headers)) {
            const value = opts.headers[key];
            if (value !== undefined && value !== null) headers.push({ name: String(key), value: String(value) });
          }
        }
        let bodyBase64 = "";
        if (opts.body !== undefined && opts.body !== null) {
          if (opts.body instanceof Uint8Array) bodyBase64 = bytesToBase64(opts.body);
          else bodyBase64 = bytesToBase64(encodeUtf8(String(opts.body)));
        }
        const raw = (await hostAsync("plugin.http.request", {
          url: String(url),
          method: String(opts.method || "GET").toUpperCase(),
          headers,
          bodyBase64,
          timeoutMs: opts.timeoutMs === undefined ? 30000 : Number(opts.timeoutMs),
        })) || {};
        if (raw.error && !raw.status) throw new Error("HTTP request failed: " + String(raw.error));
        const headerMap = {};
        for (const item of raw.headers || []) {
          if (item && item.name !== undefined) headerMap[String(item.name).toLowerCase()] = String(item.value || "");
        }
        const bodyBytes = base64ToBytes(String(raw.bodyBase64 || ""));
        const bodyText = decodeUtf8(bodyBytes);
        const status = Number(raw.status || 0);
        return {
          ok: !!raw.ok,
          status,
          headers: headerMap,
          body: bodyText,
          text() { return Promise.resolve(bodyText); },
          json() { return Promise.resolve(JSON.parse(bodyText)); },
        };
      },
    },
    session: {
      appendEntry(type, data) {
        if (legacyApi && typeof legacyApi.appendEntry === "function") legacyApi.appendEntry(String(type), data);
      },
      getEntries() {
        const manager = baseCtx && baseCtx.sessionManager;
        if (manager && typeof manager.getEntries === "function") return manager.getEntries() || [];
        return [];
      },
      getSessionId() {
        const manager = baseCtx && baseCtx.sessionManager;
        if (manager && typeof manager.getSessionId === "function") return manager.getSessionId() || "";
        return meta.sessionId || "";
      },
      setName(name) {
        if (legacyApi && typeof legacyApi.setSessionName === "function") legacyApi.setSessionName(String(name));
      },
      setLabel(entryId, label) {
        if (legacyApi && typeof legacyApi.setLabel === "function") legacyApi.setLabel(entryId, label);
      },
      appendUsage(record) {
        if (legacyApi && typeof legacyApi.appendUsage === "function") legacyApi.appendUsage(record || {});
      },
    },
    log(message) {
      host("plugin.log", { message: String(message), plugin: meta.name });
    },
  };
  if (baseCtx && typeof baseCtx.update === "function") {
    ctx.update = (partial) => baseCtx.update(partial);
  }
  return ctx;
}

function normalizeToolResult(value, partial) {
  if (typeof value === "string") return { content: [{ type: "text", text: value }] };
  if (!value || typeof value !== "object") return { content: [] };
  const out = {};
  if (Array.isArray(value.content)) out.content = value.content;
  else if (typeof value.text === "string") out.content = [{ type: "text", text: value.text }];
  else if (!partial) out.content = [];
  if (value.details !== undefined) out.details = value.details;
  if (value.structuredContent !== undefined) out.structuredContent = value.structuredContent;
  if (value.isError !== undefined) out.isError = !!value.isError;
  if (value.terminate !== undefined) out.terminate = !!value.terminate;
  if (value.usage !== undefined) out.usage = value.usage;
  return out;
}

function createOwnApi(legacyApi, meta) {
  const api = {
    plugin: Object.freeze({ name: meta.name, path: meta.path, cwd: meta.cwd }),
    cwd: meta.cwd,
    registerTool(def) {
      if (!def || typeof def !== "object") throw new TypeError("registerTool expects a tool definition");
      if (!def.name || typeof def.name !== "string") throw new TypeError("registerTool requires a name");
      if (typeof def.execute !== "function") throw new TypeError("registerTool requires execute(input, ctx)");
      legacyApi.registerTool({
        name: String(def.name),
        label: def.label === undefined ? String(def.name) : String(def.label),
        description: def.description === undefined ? "" : String(def.description),
        parameters: def.parameters && typeof def.parameters === "object"
          ? def.parameters
          : { type: "object", properties: {} },
        exposure: def.exposure === undefined ? undefined : String(def.exposure),
        namespace: def.namespace === undefined ? undefined : String(def.namespace),
        defaultActive: def.defaultActive,
        outputSchema: def.outputSchema,
        promptSnippet: def.promptSnippet,
        promptGuidelines: def.promptGuidelines,
        reachesTools: def.reachesTools,
        execute: async (toolCallId, input, signal, onUpdate, legacyCtx) => {
          const ctx = createContext(legacyCtx, meta, legacyApi);
          ctx.toolCallId = toolCallId;
          ctx.signal = signal;
          ctx.update = (partial) => {
            const normalized = normalizeToolResult(partial, true);
            if (typeof onUpdate === "function") onUpdate(normalized);
          };
          const result = await def.execute(input && typeof input === "object" ? input : {}, ctx);
          return normalizeToolResult(result, false);
        },
      });
    },
    registerCommand(name, options) {
      if (!name) throw new TypeError("registerCommand requires a name");
      if (!options || typeof options.handler !== "function") {
        throw new TypeError("registerCommand requires a handler function");
      }
      legacyApi.registerCommand(String(name), {
        description: options.description === undefined ? "" : String(options.description),
        argumentHint: options.argumentHint === undefined ? undefined : String(options.argumentHint),
        handler: async (args, legacyCtx) => {
          const ctx = createContext(legacyCtx, meta, legacyApi);
          return options.handler(String(args === undefined || args === null ? "" : args), ctx);
        },
      });
    },
    registerShortcut(shortcut, options) {
      if (!shortcut) throw new TypeError("registerShortcut requires a shortcut");
      const opts = options && typeof options === "object" ? options : {};
      legacyApi.registerShortcut(String(shortcut), {
        description: opts.description === undefined ? "" : String(opts.description),
        handler: typeof opts.handler === "function"
          ? (legacyCtx) => opts.handler(createContext(legacyCtx, meta, legacyApi))
          : undefined,
      });
    },
    registerFlag(name, options) {
      if (!name) throw new TypeError("registerFlag requires a name");
      legacyApi.registerFlag(String(name), options && typeof options === "object" ? options : {});
    },
    registerMcpServer(name, config) {
      if (!name) throw new TypeError("registerMcpServer requires a name");
      legacyApi.registerMcpServer(String(name), config);
    },
    on(event, handler) {
      if (typeof handler !== "function") return () => {};
      return legacyApi.on(mapEvent(event), (payload, legacyCtx) => {
        return handler(payload, createContext(legacyCtx, meta, legacyApi));
      });
    },
    getActiveTools() { return legacyApi.getActiveTools() || []; },
    setActiveTools(names) { legacyApi.setActiveTools(Array.isArray(names) ? names.map(String) : []); },
    getAllTools() { return legacyApi.getAllTools() || []; },
    getFlag(name) { return legacyApi.getFlag(String(name)); },
    getFlags() { return legacyApi.getFlags() || []; },
    getSettings() { return legacyApi.getSettings() || {}; },
    getModel() { return legacyApi.getModel(); },
    getMcpServers() { return legacyApi.getMcpServers() || []; },
    registerProvider(name, config) {
      if (typeof name === "string") legacyApi.registerProvider(name, config);
      else if (name && typeof name === "object") legacyApi.registerProvider(name);
    },
    unregisterProvider(name) { legacyApi.unregisterProvider(String(name)); },
    sendMessage(message, options) {
      if (typeof legacyApi.sendMessage === "function") return legacyApi.sendMessage(message, options);
      return Promise.resolve();
    },
    sendUserMessage(text, options) {
      if (typeof legacyApi.sendUserMessage === "function") return legacyApi.sendUserMessage(text, options);
      return Promise.resolve();
    },
    log(message) {
      pluginHost.call("plugin.sync", "plugin.log", { message: String(message), plugin: meta.name });
    },
  };
  return api;
}

export function definePlugin(definition) {
  if (!definition || typeof definition !== "object") {
    throw new TypeError("definePlugin expects an object");
  }
  if (typeof definition.setup !== "function") {
    throw new TypeError("definePlugin requires a setup(api) function");
  }
  return {
    __piCppPlugin: true,
    name: definition.name === undefined ? "" : String(definition.name),
    setup: definition.setup,
  };
}

export default { definePlugin, schema };

if (typeof globalThis.__pi_cpp_activate_plugin !== "function") {
  globalThis.__pi_cpp_activate_plugin = async function (
      extIndex, pluginPath, pluginName, projectTrusted, plugin) {
    if (!plugin || typeof plugin !== "object" || typeof plugin.setup !== "function") {
      throw new TypeError("invalid pi-cpp plugin default export; use definePlugin({ setup(api) { ... } })");
    }
    const legacyApi = globalThis.__pi_cpp_create_api(
        extIndex, pluginPath, pluginName, "", "", projectTrusted);
    const info = pluginHost.call("plugin.sync", "plugin.host.info", {}) || {};
    const meta = {
      name: plugin.name && String(plugin.name) ? String(plugin.name) : String(pluginName || ""),
      path: String(pluginPath || ""),
      cwd: String(info.cwd || ""),
      sessionId: "",
    };
    const api = createOwnApi(legacyApi, meta);
    return await plugin.setup(api);
  };
}
