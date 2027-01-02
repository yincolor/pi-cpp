// pi-cpp plugin host bootstrap (QuickJS).
//
// Own-API host support only: extension registry, tool/command/shortcut
// dispatch, event/hook dispatch (the semantic core extracted from the former
// legacy bridge), and user_bash operations. Standard runtime globals live in
// runtime_prelude.js; the public API is implemented in modules/PiCpp.js.
(function () {
  const info = pluginHost.call("plugin.sync", "plugin.host.info", {}) || {};
  const defaultCwd = typeof info.cwd === "string" ? info.cwd : "";

  const state = {
    extensions: [],
    tools: [],
    commands: [],
    userBashOperations: new Map(),
    nextUserBashOperationId: 1,
  };

  function logError(message) {
    try {
      pluginHost.call("plugin.sync", "log.error", { message: String(message) });
    } catch (_) {}
  }

  function handlerError(ext, name, error) {
    logError("[" + (ext && ext.name ? ext.name : "plugin") + "] " + name + " handler error: " +
      (error && error.stack ? error.stack : String(error)));
  }

  function ensureExtension(index) {
    let ext = state.extensions[index];
    if (!ext) {
      ext = state.extensions[index] = {
        index,
        path: "",
        name: "",
        cwd: defaultCwd,
        projectTrusted: true,
        handlers: {},
        shortcuts: [],
      };
    }
    return ext;
  }

  function rawCtx(ext, extra) {
    return Object.assign({ cwd: ext.cwd || defaultCwd, plugin: ext.name || "" }, extra || {});
  }

  function handlersFor(eventName) {
    const out = [];
    for (let ei = 0; ei < state.extensions.length; ei++) {
      const ext = state.extensions[ei];
      if (!ext || !ext.handlers) continue;
      const list = ext.handlers[eventName];
      if (!list || list.length === 0) continue;
      for (const handler of list.slice()) out.push({ ext, handler });
    }
    return out;
  }

  globalThis.__pi_cpp_bridge = {
    createExtension(extIndex, extPath, extName, projectTrusted) {
      const ext = ensureExtension(extIndex);
      ext.path = String(extPath || "");
      ext.name = String(extName || "");
      ext.cwd = defaultCwd;
      ext.projectTrusted = projectTrusted !== false;
      return { name: ext.name, path: ext.path, cwd: ext.cwd };
    },

    on(extIndex, eventName, handler) {
      if (typeof handler !== "function") return () => {};
      const ext = ensureExtension(extIndex);
      const key = String(eventName);
      (ext.handlers[key] ||= []).push(handler);
      return () => {
        const list = ext.handlers[key];
        if (!list) return;
        const idx = list.indexOf(handler);
        if (idx >= 0) list.splice(idx, 1);
      };
    },

    registerTool(extIndex, def) {
      if (!def || typeof def !== "object") throw new TypeError("registerTool expects a tool definition");
      if (!def.name) throw new TypeError("registerTool requires a name");
      if (typeof def.execute !== "function") throw new TypeError("registerTool requires execute(input, ctx)");
      ensureExtension(extIndex);
      const handle = state.tools.length;
      const parameters = def.parameters && typeof def.parameters === "object"
        ? def.parameters
        : { type: "object", properties: {} };
      state.tools.push({ def, extIndex, name: String(def.name) });
      pluginHost.call("plugin.sync", "tool.register", {
        extensionIndex: extIndex,
        handle,
        name: String(def.name),
        label: def.label === undefined ? String(def.name) : String(def.label),
        description: def.description === undefined ? "" : String(def.description),
        parameters,
        exposure: def.exposure,
        namespace: def.namespace,
        defaultActive: def.defaultActive,
        promptSnippet: def.promptSnippet,
        promptGuidelines: Array.isArray(def.promptGuidelines) ? def.promptGuidelines : undefined,
        outputSchema: def.outputSchema,
        reachesTools: def.reachesTools,
      });
      return handle;
    },

    registerCommand(extIndex, name, options) {
      if (!name) throw new TypeError("registerCommand requires a name");
      if (!options || typeof options.handler !== "function") {
        throw new TypeError("registerCommand requires a handler function");
      }
      ensureExtension(extIndex);
      const handle = state.commands.length;
      state.commands.push({ extIndex, name: String(name), options });
      pluginHost.call("plugin.sync", "command.register", {
        extensionIndex: extIndex,
        handle,
        name: String(name),
        description: options.description === undefined ? "" : String(options.description),
        argumentHint: options.argumentHint === undefined ? "" : String(options.argumentHint),
      });
      return handle;
    },

    registerShortcut(extIndex, shortcut, options) {
      if (!shortcut) throw new TypeError("registerShortcut requires a shortcut");
      const ext = ensureExtension(extIndex);
      const opts = options && typeof options === "object" ? options : {};
      ext.shortcuts.push({ shortcut: String(shortcut), options: opts });
      pluginHost.call("plugin.sync", "shortcut.register", {
        extensionIndex: extIndex,
        shortcut: String(shortcut),
        description: opts.description === undefined ? "" : String(opts.description),
      });
    },

    registerFlag(extIndex, name, options) {
      if (!name) throw new TypeError("registerFlag requires a name");
      const opts = options && typeof options === "object" ? options : {};
      pluginHost.call("plugin.sync", "flag.register", {
        extensionIndex: extIndex,
        name: String(name),
        description: opts.description ? String(opts.description) : "",
        type: opts.type ? String(opts.type) : "boolean",
        defaultValue: opts.default !== undefined ? opts.default : undefined,
      });
    },
  };

  // -------------------------------------------------------------------------
  // Tool / command / shortcut invocation
  // -------------------------------------------------------------------------

  async function callTool(handle, toolCallId, params, ctxJson) {
    const record = state.tools[handle];
    if (!record) throw new Error("Unknown plugin tool handle");
    const def = record.def;
    if (typeof def.execute !== "function") {
      throw new Error("Tool " + record.name + " has no execute function");
    }
    const ext = state.extensions[record.extIndex] || {};
    const onUpdate = (partial) => {
      try {
        pluginHost.call("plugin.sync", "tool.update", { toolCallId, partial });
      } catch (_) {}
    };
    const context = rawCtx(ext, {
      cwd: ctxJson && ctxJson.cwd !== undefined ? ctxJson.cwd : (ext.cwd || defaultCwd),
      toolCallId: ctxJson && ctxJson.toolCallId !== undefined ? ctxJson.toolCallId : toolCallId,
      onUpdate,
    });
    return await def.execute(toolCallId, params, context);
  }

  async function callCommand(handle, args, rawInput, ctxJson) {
    const record = state.commands[handle];
    if (!record) throw new Error("Unknown plugin command handle");
    const ext = state.extensions[record.extIndex] || {};
    const context = rawCtx(ext, {
      cwd: ctxJson && typeof ctxJson.cwd === "string" ? ctxJson.cwd : (ext.cwd || defaultCwd),
      sessionId: ctxJson && typeof ctxJson.sessionId === "string" ? ctxJson.sessionId : "",
      rawInput,
    });
    return await record.options.handler(args, context);
  }

  async function callShortcut(shortcut, ctxJson) {
    const key = String(shortcut || "").toLowerCase();
    let match = null;
    for (const ext of state.extensions) {
      if (!ext || !Array.isArray(ext.shortcuts)) continue;
      for (const item of ext.shortcuts) {
        if (String(item.shortcut || "").toLowerCase() === key) match = { ext, item };
      }
    }
    if (!match) throw new Error("Unknown shortcut: " + key);
    const handler = match.item.options && match.item.options.handler;
    if (typeof handler !== "function") throw new Error("Shortcut has no handler: " + key);
    const context = rawCtx(match.ext, {
      cwd: ctxJson && typeof ctxJson.cwd === "string" ? ctxJson.cwd : (match.ext.cwd || defaultCwd),
      sessionId: ctxJson && typeof ctxJson.sessionId === "string" ? ctxJson.sessionId : "",
    });
    return await handler(context);
  }

  // -------------------------------------------------------------------------
  // Event and hook dispatch (semantic core preserved from the legacy bridge)
  // -------------------------------------------------------------------------

  async function dispatchEvent(eventName, eventJson) {
    const event = eventJson && typeof eventJson === "object" ? Object.assign({}, eventJson) : {};
    event.type = eventName;
    for (const { ext, handler } of handlersFor(eventName)) {
      try {
        await handler(event, rawCtx(ext));
      } catch (error) {
        handlerError(ext, eventName, error);
      }
    }
    return true;
  }

  function isUserBashEventResult(value) {
    if (!value || typeof value !== "object") return false;
    const hasOperations = value.operations !== undefined;
    const hasResult = value.result !== undefined;
    if (hasOperations === hasResult) return false;
    if (hasOperations) {
      const operations = value.operations;
      if (!operations || typeof operations !== "object") return false;
      return typeof operations.exec === "function";
    }
    const result = value.result;
    if (!result || typeof result !== "object") return false;
    return typeof result.output === "string" &&
      "exitCode" in result &&
      (result.exitCode === undefined || typeof result.exitCode === "number") &&
      typeof result.cancelled === "boolean" &&
      typeof result.truncated === "boolean" &&
      (result.fullOutputPath === undefined || typeof result.fullOutputPath === "string") &&
      (result.fullOutputError === undefined || typeof result.fullOutputError === "string");
  }

  async function dispatchHook(eventName, eventJson) {
    const wrap = (extra) => Object.assign({ type: eventName }, eventJson && typeof eventJson === "object" ? eventJson : {}, extra || {});
    if (eventName === "tool_call") {
      const event = Object.assign({ input: {} }, eventJson && typeof eventJson === "object" ? eventJson : {});
      event.type = "tool_call";
      let terminate = false;
      for (const { ext, handler } of handlersFor("tool_call")) {
        try {
          const result = await handler(event, rawCtx(ext));
          if (result && typeof result === "object") {
            if (result.block) {
              return {
                block: true,
                reason: result.reason === undefined ? "" : String(result.reason),
                terminate: !!result.terminate,
                input: event.input,
              };
            }
            if (result.terminate) terminate = true;
          }
        } catch (error) {
          handlerError(ext, "tool_call", error);
        }
      }
      return { block: false, terminate, input: event.input };
    }
    if (eventName === "tool_result") {
      const event = Object.assign({ content: [] }, eventJson && typeof eventJson === "object" ? eventJson : {});
      event.type = "tool_result";
      let modified = false;
      for (const { ext, handler } of handlersFor("tool_result")) {
        try {
          const result = await handler(event, rawCtx(ext));
          if (!result || typeof result !== "object") continue;
          if (result.content !== undefined) {
            event.content = result.content;
            if (result.structuredContent === undefined) delete event.structuredContent;
            modified = true;
          }
          if (result.details !== undefined) { event.details = result.details; modified = true; }
          if (result.structuredContent !== undefined) { event.structuredContent = result.structuredContent; modified = true; }
          if (result.isError !== undefined) { event.isError = result.isError; modified = true; }
          if (result.usage !== undefined) { event.usage = result.usage; modified = true; }
        } catch (error) {
          handlerError(ext, "tool_result", error);
        }
      }
      if (!modified) return null;
      const out = {};
      for (const key of ["content", "details", "structuredContent", "isError", "usage"]) {
        if (event[key] !== undefined) out[key] = event[key];
      }
      return out;
    }
    if (eventName === "input") {
      const event = Object.assign({}, eventJson && typeof eventJson === "object" ? eventJson : {});
      event.type = "input";
      for (const { ext, handler } of handlersFor("input")) {
        try {
          const result = await handler(event, rawCtx(ext));
          if (result && result.action === "handled") return { action: "handled" };
          if (result && result.action === "transform") {
            event.text = String(result.text === undefined ? event.text : result.text);
            if (result.images !== undefined) event.images = result.images;
          }
        } catch (error) {
          handlerError(ext, "input", error);
        }
      }
      return { action: "transform", text: event.text, images: event.images };
    }
    if (eventName === "before_provider_request") {
      const base = wrap({});
      let payload = base.payload;
      for (const { ext, handler } of handlersFor("before_provider_request")) {
        try {
          const result = await handler(Object.assign({}, base, { payload }), rawCtx(ext));
          if (result !== undefined) payload = result;
        } catch (error) {
          handlerError(ext, "before_provider_request", error);
        }
      }
      return { payload };
    }
    if (eventName === "before_provider_headers") {
      const event = Object.assign({ type: "before_provider_headers", headers: {} }, eventJson && typeof eventJson === "object" ? eventJson : {});
      const headers = Object.assign({}, event.headers || {});
      const shared = { type: "before_provider_headers", headers };
      for (const { ext, handler } of handlersFor("before_provider_headers")) {
        try {
          await handler(shared, rawCtx(ext));
        } catch (error) {
          handlerError(ext, "before_provider_headers", error);
        }
      }
      return { headers };
    }
    if (eventName === "message_end") {
      const event = wrap();
      let currentMessage = event.message;
      let modified = false;
      for (const { ext, handler } of handlersFor("message_end")) {
        try {
          const result = await handler(Object.assign({}, event, { message: currentMessage }), rawCtx(ext));
          if (!result || !result.message) continue;
          if (currentMessage && result.message.role !== currentMessage.role) {
            logError("[" + ext.name + "] message_end handlers must return a message with the same role");
            continue;
          }
          currentMessage = result.message;
          modified = true;
        } catch (error) {
          handlerError(ext, "message_end", error);
        }
      }
      return modified ? { message: currentMessage } : null;
    }
    if (eventName === "user_bash") {
      const event = wrap();
      for (const { ext, handler } of handlersFor("user_bash")) {
        try {
          const result = await handler(event, rawCtx(ext));
          if (result === undefined) continue;
          if (!isUserBashEventResult(result)) {
            throw new Error("Invalid user_bash handler result: return undefined for local execution or exactly one valid { operations } or { result } object");
          }
          if (result.operations !== undefined) {
            const handle = "ub_" + (state.nextUserBashOperationId++);
            state.userBashOperations.set(handle, result.operations);
            return { operationsHandle: handle };
          }
          return { result: result.result };
        } catch (error) {
          handlerError(ext, "user_bash", error);
          throw error;
        }
      }
      return null;
    }
    if (eventName === "resources_discover") {
      const event = wrap();
      const skillPaths = [], promptPaths = [], themePaths = [];
      for (const { ext, handler } of handlersFor("resources_discover")) {
        try {
          const result = await handler(event, rawCtx(ext));
          if (result && Array.isArray(result.skillPaths)) {
            for (const p of result.skillPaths) skillPaths.push({ path: String(p), extensionPath: ext.path });
          }
          if (result && Array.isArray(result.promptPaths)) {
            for (const p of result.promptPaths) promptPaths.push({ path: String(p), extensionPath: ext.path });
          }
          if (result && Array.isArray(result.themePaths) && result.themePaths.length > 0) {
            throw new Error("Theme runtime is not supported in pi-cpp");
          }
        } catch (error) {
          handlerError(ext, "resources_discover", error);
        }
      }
      return { skillPaths, promptPaths, themePaths };
    }
    if (eventName === "turn_end" || eventName === "agent_before_settle") {
      const base = wrap();
      let entries = Array.isArray(base.entries) ? base.entries : [];
      let shouldContinue = !!base.continue;
      const buildContext = () => {
        try {
          return pluginHost.call("plugin.sync", "session.boundaryContext", { entries }) || base.context || {};
        } catch (_) {
          return base.context || {};
        }
      };
      let context = buildContext();
      for (const { ext, handler } of handlersFor(eventName)) {
        try {
          const event = Object.assign({}, base, { type: eventName, entries, continue: shouldContinue, context });
          const result = await handler(event, rawCtx(ext));
          if (result && result.entries !== undefined) entries = result.entries;
          if (result && result.continue !== undefined) shouldContinue = !!result.continue;
        } catch (error) {
          handlerError(ext, eventName, error);
        }
        context = buildContext();
      }
      return { entries, continue: shouldContinue, context, valid: true };
    }
    if (eventName === "after_provider_response") {
      return dispatchEvent(eventName, eventJson);
    }
    // Generic hook events (session_before_compact, session_before_tree, ...):
    // run handlers in order and return the last defined result.
    let last;
    const event = wrap();
    for (const { ext, handler } of handlersFor(eventName)) {
      try {
        const result = await handler(event, rawCtx(ext));
        if (result !== undefined) last = result;
      } catch (error) {
        handlerError(ext, eventName, error);
      }
    }
    return last === undefined ? null : last;
  }

  // -------------------------------------------------------------------------
  // user_bash operations (own event user.bash -> { operations: { exec } })
  // -------------------------------------------------------------------------

  function userBashChunkToUtf8(data) {
    if (typeof data === "string") return data;
    if (data === undefined || data === null) return "";
    try {
      let bytes;
      if (data instanceof ArrayBuffer) bytes = new Uint8Array(data);
      else if (ArrayBuffer.isView(data)) bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
      else bytes = new Uint8Array(data);
      return new TextDecoder("utf-8").decode(bytes);
    } catch (_) {
      return String(data);
    }
  }

  async function runUserBashOperations(handle, command, cwd, execId) {
    const key = String(handle);
    const ops = state.userBashOperations.get(key);
    if (!ops || typeof ops.exec !== "function") {
      throw new Error("user_bash operations handle is not available");
    }
    state.userBashOperations.delete(key);
    const controller = new AbortController();
    const id = String(execId);
    const checkCancelled = () => {
      try {
        if (pluginHost.call("plugin.sync", "bash.isCancelled", { execId: id })) {
          try { controller.abort(); } catch (_) {}
        }
      } catch (_) {}
    };
    checkCancelled();
    if (controller.signal.aborted) return { exitCode: null, cancelled: true };
    const timer = setInterval(checkCancelled, 25);
    if (timer && typeof timer.unref === "function") timer.unref();
    const abortedPromise = new Promise((_, reject) => {
      const onAbort = () => reject(new Error("aborted"));
      if (controller.signal.aborted) onAbort();
      else controller.signal.addEventListener("abort", onAbort, { once: true });
    });
    try {
      const result = await Promise.race([
        Promise.resolve().then(() => ops.exec(String(command), String(cwd), {
          onData: (data) => {
            const text = userBashChunkToUtf8(data);
            if (text.length > 0) {
              pluginHost.call("plugin.sync", "bash.onData", { execId: id, data: text });
            }
          },
          signal: controller.signal,
        })),
        abortedPromise,
      ]);
      if (controller.signal.aborted) return { exitCode: null, cancelled: true };
      if (!result || typeof result !== "object" ||
          (result.exitCode !== undefined && result.exitCode !== null && typeof result.exitCode !== "number")) {
        throw new Error("user_bash operations.exec must resolve to { exitCode: number | null }");
      }
      return { exitCode: result.exitCode === undefined ? null : result.exitCode, cancelled: false };
    } catch (error) {
      if (controller.signal.aborted) return { exitCode: null, cancelled: true };
      throw error;
    } finally {
      clearInterval(timer);
    }
  }

  // C++ host entry points (internal).
  globalThis.__pi_cpp_call_tool = callTool;
  globalThis.__pi_cpp_call_command = callCommand;
  globalThis.__pi_cpp_call_shortcut = callShortcut;
  globalThis.__pi_cpp_dispatch_event = dispatchEvent;
  globalThis.__pi_cpp_dispatch_hook = dispatchHook;
  globalThis.__pi_cpp_run_user_bash_operations = runUserBashOperations;
})();
