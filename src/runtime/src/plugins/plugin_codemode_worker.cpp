#include "plugin_codemode_worker.hpp"

namespace pi::runtime::detail {

namespace {

const char* kCodemodeWorker = R"PIJS((function () {
  function extractText(result) {
    if (!result || !Array.isArray(result.content)) return "";
    return result.content.map((item) => item && item.type === "text" ? String(item.text || "") : "").filter(Boolean).join("\n");
  }
  function unwrapResult(result) {
    if (!result || typeof result !== "object") return result;
    if (result.isError) throw new Error(extractText(result) || "tool execution failed");
    const content = Array.isArray(result.content) ? result.content : [];
    if (content.length === 0) return result.details;
    if (content.every((item) => item && item.type === "text")) return content.map((item) => String(item.text || "")).join("\n");
    if (content.length === 1) return content[0];
    return content;
  }
  function resolveToolPath(parts, toolByName) {
    const names = [
      parts.join("."), parts.join("__"), parts.join("_"), parts.join("-"),
      parts.join("/"), parts[parts.length - 1],
    ];
    for (const candidate of names) if (candidate && toolByName.has(candidate)) return candidate;
    const last = String(parts[parts.length - 1] || "");
    for (const name of toolByName.keys()) {
      if (name === last || name.endsWith("." + last) || name.endsWith("__" + last) || name.endsWith("_" + last)) return name;
    }
    return names[0] || last;
  }

  globalThis.__pi_cpp_run_codemode_job = async function(input) {
    const params = input || {};
    const code = String(params.code === undefined ? "" : params.code);
    const tools = Array.isArray(params.tools) ? params.tools : [];
    const toolByName = new Map();
    for (const tool of tools) if (tool && tool.name) toolByName.set(String(tool.name), tool);
    const toolCalls = [];
    const logs = [];
    const toolCallPrefix = String(params.toolCallId || "codemode");
    const executeTool = async (name, args) => {
      const callArgs = args === undefined || args === null ? {} : args;
      const call = {
        id: toolCallPrefix + "/" + (toolCalls.length + 1),
        name: String(name),
        args: callArgs,
        status: "pending",
      };
      toolCalls.push(call);
      try {
        const raw = pluginHost.call("plugin.sync", "codemode.tool", {
          name: String(name),
          args: callArgs,
          toolCallId: call.id,
        });
        const value = unwrapResult(raw);
        call.status = "completed";
        return value;
      } catch (error) {
        call.status = "error";
        call.error = error && error.message ? String(error.message) : String(error);
        throw error;
      }
    };
    const makeToolProxy = (pathParts) => {
      const call = async (args) => await executeTool(resolveToolPath(pathParts, toolByName), args);
      return new Proxy(call, {
        get(target, prop) {
          if (prop in target) return target[prop];
          if (typeof prop !== "string" || prop === "then" || prop === "toJSON") return undefined;
          return makeToolProxy([...pathParts, prop]);
        },
      });
    };
    const toolsProxy = new Proxy({}, {
      get(_target, prop) {
        if (typeof prop !== "string" || prop === "then" || prop === "toJSON") return undefined;
        return makeToolProxy([prop]);
      },
    });
    const text = (value) => ({ type: "text", text: typeof value === "string" ? value : (value === undefined ? "" : JSON.stringify(value)) });
    const image = (data, mimeType) => {
      if (data && typeof data === "object" && !Array.isArray(data)) return Object.assign({ type: "image" }, data);
      return { type: "image", data: String(data === undefined ? "" : data), mimeType: mimeType || "image/png" };
    };
    const exit = (code) => {
      const value = code === undefined ? 1 : code;
      const error = new Error("codemode exited with code " + value);
      error.codemodeExit = true;
      error.exitCode = value;
      throw error;
    };
    const consoleProxy = {
      log: (...args) => { logs.push(args.map((arg) => typeof arg === "string" ? arg : (() => { try { return JSON.stringify(arg); } catch (_) { return String(arg); } })()).join(" ")); },
      info: (...args) => consoleProxy.log(...args),
      warn: (...args) => consoleProxy.log(...args),
      error: (...args) => consoleProxy.log(...args),
    };
    const storeData = new Map();
    let storeDirty = false;
    if (params.store && typeof params.store === "object") {
      if (Array.isArray(params.store)) {
        for (const pair of params.store) {
          if (Array.isArray(pair) && pair.length >= 2) storeData.set(String(pair[0]), pair[1]);
        }
      } else {
        for (const key of Object.keys(params.store)) storeData.set(String(key), params.store[key]);
      }
    }
    const storeTarget = function(key, value) {
      if (arguments.length >= 2) { storeData.set(String(key), value); storeDirty = true; return value; }
      return storeData.get(String(key));
    };
    const store = new Proxy(storeTarget, {
      get(target, prop, receiver) {
        if (typeof prop === "string" && storeData.has(prop)) return storeData.get(prop);
        return Reflect.get(target, prop, receiver);
      },
      set(_target, prop, value) {
        if (typeof prop === "string") { storeData.set(prop, value); storeDirty = true; }
        return true;
      },
    });
    const load = (key) => storeData.get(String(key));
    const serializeStore = () => {
      const out = {};
      for (const [key, value] of storeData.entries()) {
        if (value === undefined) continue;
        try { out[String(key)] = JSON.parse(JSON.stringify(value)); } catch (_) { out[String(key)] = value; }
      }
      return out;
    };
    const searchTools = (query) => {
      const terms = String(query || "").toLowerCase().split(/\s+/).filter(Boolean);
      const scored = [];
      for (const tool of tools) {
        const haystack = (String(tool.name || "") + " " + String(tool.description || "")).toLowerCase();
        let score = 0;
        for (const term of terms) {
          if (String(tool.name || "").toLowerCase().includes(term)) score += 4;
          if (haystack.includes(term)) score += 1;
        }
        if (terms.length === 0 || score > 0) scored.push({ tool, score });
      }
      scored.sort((a, b) => b.score - a.score || String(a.tool.name).localeCompare(String(b.tool.name)));
      return scored.map((item) => item.tool);
    };
    const describeTool = (name) => toolByName.get(String(name));
    const describeNamespace = (namespace) => {
      const prefix = String(namespace || "");
      return tools.filter((tool) => String(tool.namespace || "") === prefix ||
        String(tool.name || "").startsWith(prefix + ".") ||
        String(tool.name || "").startsWith(prefix + "__") ||
        String(tool.name || "").startsWith(prefix + "_"));
    };
    const api = {
      getCwd: () => params.cwd || "",
      getAllTools: () => tools,
      getActiveTools: () => Array.isArray(params.activeTools) ? params.activeTools : [],
      setActiveTools: (names) => {
        pluginHost.call("plugin.sync", "codemode.setActiveTools", { names: Array.isArray(names) ? names.map(String) : [] });
      },
      getFlag: (name) => params.flagValues && typeof params.flagValues === "object" ? params.flagValues[String(name)] : undefined,
      getFlags: () => Array.isArray(params.flags) ? params.flags : [],
      getSettings: () => params.settings && typeof params.settings === "object" ? params.settings : {},
      getMcpServers: () => Array.isArray(params.mcpServers) ? params.mcpServers : [],
      getCommands: () => Array.isArray(params.commands) ? params.commands : [],
      getContextUsage: () => undefined,
      logger: { debug() {}, info() {}, warn() {}, error() {} },
    };
    const modelList = (Array.isArray(params.models) ? params.models : [])
      .filter((model) => model && model.id)
      .map((model) => Object.assign({}, model, {
        id: String(model.id),
        provider: String(model.provider || "unknown"),
        name: String(model.name || model.id),
        type: String(model.type || "chat"),
      }));
    const modelDescription = (model) => `"${model.provider}/${model.id}"`;
    const resolveScriptModel = (model, type, method) => {
      if (!model || typeof model !== "object" || typeof model.provider !== "string" || typeof model.id !== "string") {
        throw new Error(`models.${method}() expects a ${type} model as its first argument, got ${JSON.stringify(model)}.`);
      }
      const resolved = modelList.find((item) => item.provider === model.provider && item.id === model.id && item.type === type);
      if (!resolved) {
        const actual = modelList.find((item) => item.provider === model.provider && item.id === model.id);
        if (actual) throw new Error(`"${model.provider}/${model.id}" is a ${actual.type} model, not a ${type} model.`);
        throw new Error(`Unknown ${type} model "${model.provider}/${model.id}". List the ${type} models you can use with models.getAvailableOfType("${type}").`);
      }
      return resolved;
    };
    const callModelHost = async (op, command, fallback) => {
      try {
        const out = await Promise.resolve(pluginHost.call("plugin.sync", op, command));
        if (out && typeof out === "object" && out.error) {
          return Object.assign({}, fallback, { stopReason: "error", errorMessage: String(out.error), timestamp: Date.now() });
        }
        return out;
      } catch (error) {
        return Object.assign({}, fallback, { stopReason: "error", errorMessage: error && error.message ? error.message : String(error), timestamp: Date.now() });
      }
    };
    const models = {
      getModelsOfType(type, provider) {
        const wanted = type === undefined || type === null || type === "" ? "chat" : String(type);
        return modelList.filter((model) => model.type === wanted &&
          (provider === undefined || provider === null || model.provider === String(provider)));
      },
      async getAvailableOfType(type, provider) { return this.getModelsOfType(type, provider); },
      getModelOfType(type, provider, id) {
        if (typeof provider !== "string" || typeof id !== "string") {
          throw new Error("models.getModelOfType(type, provider, id) expects three strings");
        }
        const wanted = type === undefined || type === null || type === "" ? "chat" : String(type);
        return modelList.find((model) => model.type === wanted && model.provider === provider && model.id === id);
      },
      async classify(model, context, options) {
        const resolved = resolveScriptModel(model, "classifier", "classify");
        const opts = options && typeof options === "object" ? options : {};
        const command = Object.assign({}, opts, {
          provider: resolved.provider,
          model: resolved.id,
          context: context && typeof context === "object" ? context : {},
        });
        return await callModelHost("models.classify", command, {
          api: String(resolved.api || ""), provider: resolved.provider, model: resolved.id, answers: {},
        });
      },
      async generateImages(model, context, options) {
        const resolved = resolveScriptModel(model, "image", "generateImages");
        const opts = options && typeof options === "object" ? options : {};
        const command = Object.assign({}, opts, { provider: resolved.provider, model: resolved.id });
        if (context && typeof context === "object") {
          if (Array.isArray(context.input)) command.input = context.input;
          else if (context.prompt !== undefined) command.prompt = context.prompt;
        }
        return await callModelHost("models.generateImages", command, {
          api: String(resolved.api || ""), provider: resolved.provider, model: resolved.id, output: [],
        });
      },
    };
    const AsyncFunction = Object.getPrototypeOf(async function() {}).constructor;
    const paramNames = ["tools", "text", "image", "exit", "console", "store", "load", "api", "searchTools", "describeTool", "describeNamespace", "models"];
    const body = "\"use strict\";\nconst __codemode = async () => {\n" + code + "\n};\nreturn await __codemode();";
    let fn;
    try { fn = new AsyncFunction(...paramNames, body); }
    catch (error) { throw new Error("codemode: failed to compile script: " + (error && error.message ? error.message : String(error))); }
    let value;
    try {
      value = await fn(toolsProxy, text, image, exit, consoleProxy, store, load, api, searchTools, describeTool, describeNamespace, models);
    } catch (error) {
      const message = error && error.message ? String(error.message) : String(error);
      if (params.captureErrors) {
        const out = { ok: false, error: message, logs, toolCalls };
        if (storeDirty) out.store = serializeStore();
        if (error && error.codemodeExit) out.exitCode = error.exitCode;
        return out;
      }
      if (error && error.codemodeExit) throw new Error(message);
      throw error;
    }
    if (params.captureErrors) {
      const out = {
        ok: true,
        value: value === undefined ? null : value,
        hasValue: value !== undefined,
        logs,
        toolCalls,
      };
      if (storeDirty) out.store = serializeStore();
      return out;
    }
    return { value: value === undefined ? null : value, hasValue: value !== undefined, logs, toolCalls };
  };
})())PIJS";

}  // namespace

const char* pluginCodemodeWorkerSource() {
  return kCodemodeWorker;
}

}  // namespace pi::runtime::detail
