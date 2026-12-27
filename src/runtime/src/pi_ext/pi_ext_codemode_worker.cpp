#include "pi_ext_codemode_worker.hpp"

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

  globalThis.__pi_run_codemode_job = async function(input) {
    const params = input || {};
    const code = String(params.code === undefined ? "" : params.code);
    const tools = Array.isArray(params.tools) ? params.tools : [];
    const toolByName = new Map();
    for (const tool of tools) if (tool && tool.name) toolByName.set(String(tool.name), tool);
    const toolCalls = [];
    const logs = [];
    const executeTool = async (name, args) => {
      const callArgs = args === undefined || args === null ? {} : args;
      toolCalls.push({ name: String(name), args: callArgs });
      const raw = piHost.call("ext.sync", "codemode.tool", {
        name: String(name),
        args: callArgs,
        toolCallId: "codemode/tool" + toolCalls.length,
      });
      return unwrapResult(raw);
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
    const store = function(key, value) {
      if (arguments.length >= 2) { storeData.set(key, value); return value; }
      return storeData.get(key);
    };
    const load = (key) => storeData.get(key);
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
        piHost.call("ext.sync", "codemode.setActiveTools", { names: Array.isArray(names) ? names.map(String) : [] });
      },
      getFlag: (name) => params.flagValues && typeof params.flagValues === "object" ? params.flagValues[String(name)] : undefined,
      getFlags: () => Array.isArray(params.flags) ? params.flags : [],
      getSettings: () => params.settings && typeof params.settings === "object" ? params.settings : {},
      getMcpServers: () => Array.isArray(params.mcpServers) ? params.mcpServers : [],
      getCommands: () => Array.isArray(params.commands) ? params.commands : [],
      getContextUsage: () => undefined,
      logger: { debug() {}, info() {}, warn() {}, error() {} },
    };
    const models = Array.isArray(params.models) ? params.models : [];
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
      if (error && error.codemodeExit) throw new Error(error.message);
      throw error;
    }
    return { value: value === undefined ? null : value, hasValue: value !== undefined, logs, toolCalls };
  };
})())PIJS";

}  // namespace

const char* piExtCodemodeWorkerSource() {
  return kCodemodeWorker;
}

}  // namespace pi::runtime::detail
