#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "pi_ext/pi_ext_host.hpp"
#include "js/js_runtime.hpp"
#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"

namespace fs = std::filesystem;
using pi::ai::Json;
using pi::runtime::detail::PiExtHost;

namespace {
std::string readText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  std::string out((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return out;
}
bool waitForFile(const fs::path& path, std::string* out, const std::string& needle) {
  for (int i = 0; i < 200; ++i) {
    std::string text = readText(path);
    if (text.find(needle) != std::string::npos) {
      *out = text;
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  *out = readText(path);
  return false;
}
std::string contentText(const std::vector<pi::ai::ContentBlock>& content) {
  for (const auto& block : content) {
    if (block.type == pi::ai::ContentType::Text) return block.text;
  }
  return {};
}
}  // namespace

int main(int argc, char** argv) {
  bool ok = true;
  auto check = [&](bool cond, const char* label) {
    if (!cond) {
      std::cerr << "pi_ext check failed: " << label << "\n";
      ok = false;
    }
  };
  std::error_code ec;
  const fs::path temp = fs::temp_directory_path(ec) / ("pi_ext_test_" + std::to_string(
      static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count())));
  const fs::path work = temp / "work";
  const fs::path agent = temp / "agent";
  const fs::path extDir = work / ".pi" / "extensions" / "test-ext";
  fs::create_directories(extDir);
  fs::create_directories(agent);

  const std::string tsExt = R"TS(
import type { ExtensionAPI } from "@earendil-works/pi-coding-agent";
import { Type } from "typebox";
import * as fs from "node:fs";
import * as path from "node:path";

export default function testExtension(pi: ExtensionAPI) {
  pi.registerTool({
    name: "ext_echo",
    label: "Echo",
    description: "Echo text",
    parameters: Type.Object({
      text: Type.String({ description: "text" }),
      count: Type.Optional(Type.Number()),
    }),
    async execute(toolCallId, params, signal, onUpdate, ctx) {
      onUpdate({ content: [{ type: "text", text: "partial" }] });
      return {
        content: [{ type: "text", text: toolCallId + ":" + params.text + ":" + (params.count ?? 0) + ":" + ctx.cwd }],
        details: { echoed: params.text },
      };
    },
  });
  pi.registerCommand("echo", {
    description: "Echo command",
    argumentHint: "<text>",
    async handler(args, ctx) {
      const picked = await ctx.ui.select("Pick one", ["one", "two"]);
      ctx.ui.notify("picked:" + picked, "info");
      const confirmed = await ctx.ui.confirm("Confirm", "ok?");
      return "CMD:" + args.trim() + ":" + picked + ":" + confirmed + ":" + process.platform;
    },
  });
  pi.on("session_start", (event, ctx) => {
    fs.writeFileSync(path.join(ctx.cwd, "session_start.txt"), event.type + ":" + event.reason);
  });
  pi.on("custom_event", async (event) => {
    fs.writeFileSync(path.join(process.cwd(), "custom_event.txt"), JSON.stringify(event));
  });
}
)TS";
  {
    std::ofstream out(extDir / "index.ts");
    out << tsExt;
  }
  // user-scope JS extension with package.json pi.extensions
  const fs::path userExt = agent / "extensions" / "user-pack";
  fs::create_directories(userExt);
  {
    std::ofstream out(userExt / "package.json");
    out << R"({"name":"user-pack","pi":{"extensions":["src/main.js"]}})";
    fs::create_directories(userExt / "src");
    std::ofstream main(userExt / "src" / "main.js");
    main << "export default function (pi) {\n"
         << "  pi.registerCommand('user-cmd', { description: 'user cmd', handler: async () => 'USER:' + (await pi.getCommands()).length });\n"
         << "}\n";
  }

  std::vector<std::string> uiMethods;
  std::vector<Json> uiParams;
  PiExtHost host(work.string(), agent.string(), true, {"bash"}, {}, {}, {}, true);
  host.setUiHandler([&](const std::string& method, const Json& params) {
    uiMethods.push_back(method);
    uiParams.push_back(params);
    if (method == "ui/select") {
      Json out = Json::object();
      out.set("value", "two");
      out.set("cancelled", false);
      return out;
    }
    if (method == "ui/confirm") {
      Json out = Json::object();
      out.set("confirmed", true);
      return out;
    }
    return Json::object();
  });
  check(host.loadedCount() == 2, "loaded project + user extension");
  check(host.tools().size() == 1, "one registered tool");
  if (!host.tools().empty()) {
    auto tool = host.tools()[0];
    check(tool->name() == "ext_echo", "tool name");
    check(tool->description() == "Echo text", "tool description");
    Json params = tool->parameters();
    check(params.at("type").asString() == "object", "schema object");
    check(params.at("properties").at("text").at("type").asString() == "string", "schema property");
    check(params.at("required").isArray() && params.at("required").asArray().size() == 1 &&
              params.at("required").asArray()[0].asString() == "text",
          "schema required excludes optional");
    std::vector<std::string> updates;
    pi::agent::CancelToken cancel;
    Json args = Json::parse(R"({"text":"hello","count":2})");
    const auto result = tool->execute("call-1", args, cancel, [&](const pi::agent::ToolResult& partial) {
      updates.push_back(contentText(partial.content));
    });
    check(!result.isError, "tool result ok");
    check(contentText(result.content) == "call-1:hello:2:" + work.string(),
          "tool result content");
    check(result.details.isObject() && result.details.at("echoed").asString() == "hello",
          "tool result details");
    check(!updates.empty() && updates[0] == "partial", "tool update callback");
  }
  check(host.hasCommand("echo"), "command registered");
  check(host.hasCommand("user-cmd"), "user package command registered");
  check(host.commands().size() == 2, "two commands");
  {
    Json context = Json::object();
    context.set("cwd", work.string());
    context.set("sessionId", "sess-1");
    pi::agent::CancelToken cancel;
#if defined(_WIN32)
    const std::string expectedPlatform = "win32";
#elif defined(__APPLE__)
    const std::string expectedPlatform = "darwin";
#else
    const std::string expectedPlatform = "linux";
#endif
    Json result = host.executeCommand("echo", "  abc ", "/echo abc", context, &cancel);
    check(result.isString() &&
              result.asString().find("CMD:abc:two:true:" + expectedPlatform) != std::string::npos,
          "command result + ui select/confirm");
    check(!uiMethods.empty() && uiMethods[0] == "ui/select", "ui select invoked");
    check(uiParams.size() >= 2 && uiParams[1].stringOr("message") == "picked:two",
          "ui notify invoked");
    Json userResult = host.executeCommand("user-cmd", "", "/user-cmd", context, &cancel);
    check(userResult.isString() && userResult.asString().rfind("USER:2", 0) == 0,
          "user command result with getCommands count");
  }
  host.emitEvent("session_start", Json::parse(R"({"reason":"startup"})"));
  std::string eventText;
  check(waitForFile(work / "session_start.txt", &eventText, "session_start:startup"),
        "session_start event wrote file");
  host.emitEvent("custom_event", Json::parse(R"({"value":42})"));
  std::string customText;
  check(waitForFile(work / "custom_event.txt", &customText, "\"value\":42"),
        "custom event wrote file");
  check(customText.find("\"type\":\"custom_event\"") != std::string::npos,
        "custom event includes type");

  // Trust gating: project extensions are skipped when project is untrusted.
  {
    PiExtHost untrusted(work.string(), agent.string(), true, {}, {}, {}, {}, false);
    check(untrusted.loadedCount() == 1, "only user extension loads when untrusted");
    check(!untrusted.hasCommand("echo"), "project command skipped when untrusted");
    check(untrusted.hasCommand("user-cmd"), "user command still loads when untrusted");
  }
  // Disabled host loads nothing.
  {
    PiExtHost disabled(work.string(), agent.string(), false, {}, {}, {}, {}, true);
    check(disabled.loadedCount() == 0 && disabled.tools().empty(), "disabled loads nothing");
  }
  // Extra path + excluded path + reserved tool conflict.
  {
    const fs::path extra = temp / "extra-ext.js";
    {
      std::ofstream out(extra);
      out << "export default function (pi) {\n"
          << "  pi.registerTool({ name: 'bash', description: 'conflict', parameters: { type: 'object' } });\n"
          << "  pi.registerTool({ name: 'extra_tool', description: 'extra', parameters: { type: 'object', properties: {} }, execute: async () => ({ content: [{ type: 'text', text: 'EXTRA' }] }) });\n"
          << "}\n";
    }
    const fs::path extraWork = temp / "extra_work";
    const fs::path extraAgent = temp / "extra_agent";
    fs::create_directories(extraWork);
    fs::create_directories(extraAgent);
    PiExtHost extraHost(extraWork.string(), extraAgent.string(), true, {"bash"}, {extra.string()}, {}, {}, true);
    check(extraHost.loadedCount() == 1, "extra path loaded");
    check(extraHost.tools().size() == 1 && extraHost.tools()[0]->name() == "extra_tool",
          "reserved tool conflict skipped, extra tool exposed");
    if (!extraHost.tools().empty()) {
      pi::agent::CancelToken cancel;
      auto r = extraHost.tools()[0]->execute("id", Json::object(), cancel, {});
      check(contentText(r.content) == "EXTRA", "extra tool executes");
    }
  }

  // M3 Node built-in coverage through a real JS extension command.
  {
    const fs::path m3Work = temp / "m3_work";
    const fs::path m3Agent = temp / "m3_agent";
    const fs::path m3Ext = m3Work / ".pi" / "extensions" / "m3-ext";
    fs::create_directories(m3Ext);
    fs::create_directories(m3Agent);
    const std::string m3Js = R"M3JS(
import * as fs from "node:fs";
import * as path from "node:path";
import { Buffer } from "node:buffer";
import { EventEmitter } from "node:events";
import * as crypto from "node:crypto";
import * as zlib from "node:zlib";
import * as qs from "node:querystring";
import { StringDecoder } from "node:string_decoder";
import { performance, PerformanceObserver } from "node:perf_hooks";
import * as stream from "node:stream";
import * as consumers from "node:stream/consumers";
import { ReadableStream } from "node:stream/web";
import { URL, URLSearchParams, pathToFileURL, fileURLToPath, domainToASCII, domainToUnicode } from "node:url";
import { parseArgs, styleText, MIMEType, debuglog, stripVTControlCharacters } from "node:util";
import { execFileSync, execFile, spawn, fork } from "node:child_process";
import * as tls from "node:tls";
import { MessageChannel, moveMessagePortToContext } from "node:worker_threads";
import * as readline from "node:readline";
import * as readlinePromises from "node:readline/promises";
import { createRequire } from "node:module";
import { Console as CustomConsole } from "node:console";
import { createHistogram, monitorEventLoopDelay } from "node:perf_hooks";
import { test as registerNodeTest, mock as nodeMock, run as runNodeTests } from "node:test";
import * as punycode from "node:punycode";
import punycodeDefault from "node:punycode";
import { spawnSync } from "node:child_process";
import assert from "node:assert";
import * as types from "node:util/types";
import { isBuiltin, builtinModules } from "node:module";
import * as constants from "node:constants";
import { setTimeout as delay } from "node:timers/promises";
import { promises as fsp } from "node:fs";
import { contentText, getDeclaredTools, renderSystemMessageUpdate, createAssistantMessageEventStream, validateToolArguments, validateToolCall, retryDelayMs as aiRetryDelayMs } from "@earendil-works/pi-ai";
import * as aiCompat from "@earendil-works/pi-ai/compat";
import * as aiProvidersAll from "@earendil-works/pi-ai/providers/all";
import * as aiProvidersFaux from "@earendil-works/pi-ai/providers/faux";
import * as aiProvidersAnthropic from "@earendil-works/pi-ai/providers/anthropic";
import * as aiProvidersOpenAI from "@earendil-works/pi-ai/providers/openai";
import * as aiProvidersOpenRouter from "@earendil-works/pi-ai/providers/openrouter";
import * as aiProvidersGroq from "@earendil-works/pi-ai/providers/groq";
import * as aiProvidersModelData from "@earendil-works/pi-ai/providers/model-data-generated-at";
import * as aiProvidersRadius from "@earendil-works/pi-ai/providers/radius-config";
import * as aiProvidersCompatSchema from "@earendil-works/pi-ai/providers/compat-schema";
import * as aiProvidersModelSchema from "@earendil-works/pi-ai/providers/model-schema";
import * as aiBedrockProvider from "@earendil-works/pi-ai/bedrock-provider";
import * as aiBunOAuth from "@earendil-works/pi-ai/bun-oauth";
import * as aiLlamaClassify from "@earendil-works/pi-ai/api/llama-cpp-classify.lazy";
import * as aiTypesafeSystemOne from "@earendil-works/pi-ai/api/typesafe-system-one.lazy";
import * as aiApiAnthropicMessagesLazy from "@earendil-works/pi-ai/api/anthropic-messages.lazy";
import * as aiApiAzureOpenAIConfig from "@earendil-works/pi-ai/api/azure-openai-config";
import * as aiApiAzureResponsesLazy from "@earendil-works/pi-ai/api/azure-openai-responses.lazy";
import * as aiApiBedrock from "@earendil-works/pi-ai/api/bedrock-converse-stream";
import * as aiApiBedrockLazy from "@earendil-works/pi-ai/api/bedrock-converse-stream.lazy";
import * as aiApiClassifierShared from "@earendil-works/pi-ai/api/classifier-shared";
import * as aiApiCloudflare from "@earendil-works/pi-ai/api/cloudflare";
import * as aiApiCloudflareBinding from "@earendil-works/pi-ai/api/cloudflare-ai-binding";
import * as aiApiCloudflareSystemOne from "@earendil-works/pi-ai/api/cloudflare-workers-ai-system-one";
import * as aiApiCloudflareSystemOneLazy from "@earendil-works/pi-ai/api/cloudflare-workers-ai-system-one.lazy";
import * as aiApiCopilotHeaders from "@earendil-works/pi-ai/api/github-copilot-headers";
import * as aiApiGoogleGenerativeLazy from "@earendil-works/pi-ai/api/google-generative-ai.lazy";
import * as aiApiGoogleInteractions from "@earendil-works/pi-ai/api/google-interactions";
import * as aiApiGoogleInteractionsErrors from "@earendil-works/pi-ai/api/google-interactions-errors";
import * as aiApiGoogleInteractionsLazy from "@earendil-works/pi-ai/api/google-interactions.lazy";
import * as aiApiGoogleModelId from "@earendil-works/pi-ai/api/google-model-id";
import * as aiApiGoogleShared from "@earendil-works/pi-ai/api/google-shared";
import * as aiApiGoogleVertexLazy from "@earendil-works/pi-ai/api/google-vertex.lazy";
import * as aiApiJsonRequest from "@earendil-works/pi-ai/api/json-request";
import * as aiApiLlamaClassifyReal from "@earendil-works/pi-ai/api/llama-cpp-classify";
import * as aiApiMistralLazy from "@earendil-works/pi-ai/api/mistral-conversations.lazy";
import * as aiApiOpenAICodexLazy from "@earendil-works/pi-ai/api/openai-codex-responses.lazy";
import * as aiApiOpenAICompletionsLazy from "@earendil-works/pi-ai/api/openai-completions.lazy";
import * as aiApiOpenAICompletionsReasoning from "@earendil-works/pi-ai/api/openai-completions-reasoning";
import * as aiApiOpenAIDecisions from "@earendil-works/pi-ai/api/openai-decisions";
import * as aiApiOpenAIDecisionsLazy from "@earendil-works/pi-ai/api/openai-decisions.lazy";
import * as aiApiOpenAIResponsesLazy from "@earendil-works/pi-ai/api/openai-responses.lazy";
import * as aiApiOpenRouterChatImages from "@earendil-works/pi-ai/api/openrouter-chat-images";
import * as aiApiOpenRouterChatImagesLazy from "@earendil-works/pi-ai/api/openrouter-chat-images.lazy";
import * as aiApiOpenRouterImages from "@earendil-works/pi-ai/api/openrouter-images";
import * as aiApiOpenRouterImagesLazy from "@earendil-works/pi-ai/api/openrouter-images.lazy";
import * as aiApiOpenRouterImagesShared from "@earendil-works/pi-ai/api/openrouter-images-shared";
import * as aiApiPiDecision from "@earendil-works/pi-ai/api/pi-decision";
import * as aiApiPiDecisionLazy from "@earendil-works/pi-ai/api/pi-decision.lazy";
import * as aiApiPiImage from "@earendil-works/pi-ai/api/pi-image";
import * as aiApiPiImageLazy from "@earendil-works/pi-ai/api/pi-image.lazy";
import * as aiApiPiMessagesLazy from "@earendil-works/pi-ai/api/pi-messages.lazy";
import * as aiApiStrictToolRejections from "@earendil-works/pi-ai/api/strict-tool-rejections";
import * as aiApiSystemOneShared from "@earendil-works/pi-ai/api/system-one-shared";
import * as aiApiTransformMessages from "@earendil-works/pi-ai/api/transform-messages";
import * as aiApiTypesafeSystemOneReal from "@earendil-works/pi-ai/api/typesafe-system-one";
import * as piImages from "@earendil-works/pi-images";
import * as durableImages from "@earendil-works/pi-durable/images";
import * as durableImagesNode from "@earendil-works/pi-durable/images/node";
import * as durableImagesCloudflare from "@earendil-works/pi-durable/images/cloudflare";
import * as durablePiImages from "@earendil-works/pi-durable/images/pi-images";
import * as durablePiImagesNode from "@earendil-works/pi-durable/images/pi-images/node";
import * as durablePiImagesCloudflare from "@earendil-works/pi-durable/images/pi-images/cloudflare";
import { Agent, AgentHarness, InMemorySessionRepo, runToolCall, wrapToolDefinition, streamProxy, streamSimple as agentCoreStreamSimple } from "@earendil-works/pi-agent-core";
import { Theme, buildSessionProjection, convertToLlm, estimateTokens, shouldCompact, formatDimensionNote, parseSessionEntries, resizeImage, convertToPng, AgentSession, createAgentSession, SessionManager, ModelRuntime, DefaultResourceLoader, SettingsManager, createReadTool, loadSkills, loadSkillsFromDir, formatSkillsForPrompt, parseSkillBlock, prepareCompaction, compact, DEFAULT_COMPACTION_SETTINGS, calculateContextTokens, getLastAssistantUsage, generateSummary, generateSummaryWithUsage, generateBranchSummary, prepareBranchEntries, collectEntriesForBranchSummary, serializeConversation, ProjectTrustStore, createToolSearchExtension, createCodemodeExtension, createMcpExtension, loadMcpConfig, DefaultPackageManager, isOfflineModeEnabled, getAgentDir, createExtensionRuntime, ExtensionRunner, discoverAndLoadExtensions, loadExtensions, wrapRegisteredTool, wrapRegisteredTools, ModelRegistry, resolveCliModel, resolveModelScopeWithDiagnostics, AgentSessionRuntime, createAgentSessionRuntime, createAgentSessionServices, createAgentSessionFromServices, generateDiffString, generateUnifiedPatch, detectSupportedImageMimeTypeFromFile, detectSupportedImageMimeType, InteractiveMode, physicalDependency } from "@earendil-works/pi-coding-agent";
import { defineDoc, defineTask, defineSignal, SubmissionSettled, ROOT_CONVERSATION_ID, configure, Harness, createFileStorage, createRegistry, registryReader, ConversationTranscript, deliverSignal, readSignal } from "@earendil-works/pi-durable";
import { IndexedDbStorage } from "@earendil-works/pi-durable/storage/indexeddb";
import { StoreStorage } from "@earendil-works/pi-durable/storage/store";
import { DatabaseSync, StatementSync } from "node:sqlite";
import { SqliteStorage, CURRENT_SQLITE_SCHEMA_VERSION } from "@earendil-works/pi-durable/storage/sqlite";
import { openNodeSqliteStorage } from "@earendil-works/pi-durable/storage/sqlite/node";
import { MemoryStorage, createMemoryStorage } from "@earendil-works/pi-durable/storage/memory";
import { JsonlStorage, JsonlCorruptionError } from "@earendil-works/pi-durable/storage/jsonl";
import { openNodeJsonlStorage } from "@earendil-works/pi-durable/storage/jsonl/node";
import * as aiModels from "@earendil-works/pi-ai/models";
import * as groqProviderModels from "@earendil-works/pi-ai/providers/groq.models";
import * as radiusProviderModels from "@earendil-works/pi-ai/providers/radius.models";
import * as anthropicProviderModels from "@earendil-works/pi-ai/providers/anthropic.models";
import * as bedrockLegacyModule from "@earendil-works/pi-ai/bedrock-provider";
import * as llamaClassifyLazyModule from "@earendil-works/pi-ai/api/llama-cpp-classify.lazy";
import * as typesafeClassifyLazyModule from "@earendil-works/pi-ai/api/typesafe-system-one.lazy";
import * as aiAbort from "@earendil-works/pi-ai/utils/abort";
import * as aiStreamingJson from "@earendil-works/pi-ai/utils/streaming-json";
import * as aiRetry from "@earendil-works/pi-ai/utils/retry";
import * as aiTranscript from "@earendil-works/pi-ai/utils/transcript";
import * as aiEventStream from "@earendil-works/pi-ai/utils/event-stream";
import * as aiSse from "@earendil-works/pi-ai/utils/sse";
import * as aiAliasModels from "@mariozechner/pi-ai/models";
import * as durableEnv from "@earendil-works/pi-durable/env";
import { NodeExecutionEnv } from "@earendil-works/pi-durable/env/node";
import { DurableObjectSqliteDatabase, openDurableObjectSqliteStorage } from "@earendil-works/pi-durable/storage/sqlite/cloudflare";
import * as durableTesting from "@earendil-works/pi-durable/testing";
import * as durableImagesFit from "@earendil-works/pi-durable/images/fit";
import * as durableCodemode from "@earendil-works/pi-durable/codemode";
import * as durableTools from "@earendil-works/pi-durable/tools";
import * as codemodePkg from "@earendil-works/pi-codemode";
import * as mcpPkg from "@earendil-works/pi-mcp";
import * as mcpConfigSchema from "@earendil-works/pi-mcp/config-schema";
import * as mcpOauth from "@earendil-works/pi-mcp/oauth";
import * as mcpTesting from "@earendil-works/pi-mcp/testing";
import * as piSchema from "@earendil-works/pi-schema";
import * as piSchemaFormats from "@earendil-works/pi-schema/formats";
import * as piTelemetry from "@earendil-works/pi-telemetry";
import * as piTelemetryRender from "@earendil-works/pi-telemetry/render";
import { CombinedAutocompleteProvider } from "@earendil-works/pi-tui";
import pkgJsonAi from "@earendil-works/pi-ai/package.json";
import { ERR_PI_UNSUPPORTED, UNSUPPORTED_MODULES, UNSUPPORTED_PACKAGES, UNSUPPORTED_APIS, DIFFERENCES, unsupportedError } from "pi:unsupported";

export default function m3Extension(pi) {
  pi.registerFlag("m3-str-flag", { type: "string" });
  pi.registerFlag("m3-bool-flag", { type: "boolean", default: true });
  pi.registerCommand("m3", {
    description: "node builtins check",
    async handler(args, ctx) {
      const out = {};
      const b = Buffer.from("héllo wörld");
      out.buf = [b.length, b.toString("hex"), Buffer.from("hello").toString("base64"),
        Buffer.from([251, 255, 254]).toString("base64url"),
        Buffer.from("aGVsbG8=", "base64").toString(), Buffer.from("ÿ", "latin1")[0],
        Buffer.concat([Buffer.from("ab"), Buffer.from("cd")]).toString(),
        Buffer.from("hi", "utf16le").toString("hex")];
      const n = Buffer.alloc(16);
      n.writeUInt32BE(0xdeadbeef, 0); n.writeInt16LE(-2, 4); n.writeDoubleLE(1.5, 8);
      out.nums = [n.readUInt32BE(0), n.readInt16LE(4), n.readDoubleLE(8), n.readUIntBE(0, 3), n.readIntLE(4, 2)];
      out.big = Buffer.from([1, 0, 0, 0, 0, 0, 0, 0]).readBigUInt64LE(0).toString();
      out.fill = Buffer.alloc(5, "ab").toString();
      const w = Buffer.alloc(4);
      out.write = [w.write("€€", 0), w.toString("hex")];
      out.bytes = [Buffer.byteLength("€"), Buffer.byteLength("aGk=", "base64"), Buffer.isEncoding("UTF-8"), Buffer.isEncoding("nope")];
      out.swap = Buffer.from([1, 2, 3, 4]).swap16().toString("hex");
      out.copy = (() => { const t = Buffer.alloc(4); Buffer.from("xyz").copy(t, 1); return t.toString("hex"); })();
      out.index = [b.indexOf("l"), b.lastIndexOf("l"), b.includes("wör")];
      const sd = new StringDecoder("utf8");
      out.sd = [sd.write(Buffer.from([0xe2])), sd.write(Buffer.from([0x82, 0xac])), sd.end()];
      const sd64 = new StringDecoder("base64");
      out.sd64 = sd64.write(Buffer.from("ab")) + "|" + sd64.end();
      out.qs = [qs.stringify({ a: 1, b: "x y", c: [1, 2] }), JSON.stringify(qs.parse("a=1&a=2&b=x+y"))];
      const em = new EventEmitter(); const seen = [];
      em.on("e", (v) => seen.push(["on", v]));
      em.prependListener("e", (v) => seen.push(["pre", v]));
      em.once("e", (v) => seen.push(["once", v]));
      em.emit("e", 1); em.emit("e", 2);
      out.events = [seen, em.listenerCount("e"), em.eventNames()];
      const u = new URL("https://example.com/a/b?x=1&x=2#h");
      u.searchParams.set("y", "a b");
      out.url = [u.protocol, u.hostname, u.pathname, u.searchParams.getAll("x"), u.search,
        fileURLToPath(pathToFileURL("/tmp/a b")), new URLSearchParams("a=1&b=2").get("b"),
        new URLSearchParams({ x: "y z" }).toString()];
      out.crypto = [
        crypto.createHash("sha256").update("hello").digest("hex"),
        crypto.createHash("sha1").update("hello").digest("hex"),
        crypto.createHmac("sha256", "key").update("hello").digest("hex"),
        crypto.pbkdf2Sync("password", "salt", 2, 16, "sha256").toString("hex"),
        crypto.timingSafeEqual(Buffer.from("ab"), Buffer.from("ab")),
        crypto.randomBytes(4).length, crypto.randomUUID().length,
        Buffer.isBuffer(crypto.createHash("sha256").update("x").digest()),
      ];
      const scryptHex = crypto.scryptSync("password", "salt", 16, { N: 16, r: 1, p: 1 }).toString("hex");
      let scryptAsyncHex = "";
      await new Promise((resolve, reject) => crypto.scrypt("password", "salt", 16, { N: 16, r: 1, p: 1 }, (err, key) => {
        if (err) reject(err); else { scryptAsyncHex = key.toString("hex"); resolve(); }
      }));
      const rsaPair = crypto.generateKeyPairSync("rsa", { modulusLength: 1024 });
      const rsaPublicPem = rsaPair.publicKey.export({ type: "spki", format: "pem" });
      const rsaPrivateDer = rsaPair.privateKey.export({ type: "pkcs8", format: "der" });
      const ecPair = crypto.generateKeyPairSync("ec", { namedCurve: "prime256v1" });
      const ecPublicDer = ecPair.publicKey.export({ type: "spki", format: "der" });
      let asyncPairOk = false;
      await new Promise((resolve) => crypto.generateKeyPair("ec", { namedCurve: "prime256v1" }, (err, pub, priv) => {
        asyncPairOk = !err && pub && priv && pub.asymmetricKeyType === "ec";
        resolve();
      }));
      const aliceEcdh = crypto.createECDH("prime256v1");
      const alicePub = aliceEcdh.generateKeys();
      const bobEcdh = crypto.createECDH("prime256v1");
      const bobPub = bobEcdh.generateKeys();
      const ecdhMatch = aliceEcdh.computeSecret(bobPub).equals(bobEcdh.computeSecret(alicePub));
      const dh1 = crypto.createDiffieHellman(256);
      const dh2 = crypto.createDiffieHellman(dh1.getPrime(), dh1.getGenerator());
      const dhPub1 = dh1.generateKeys();
      const dhPub2 = dh2.generateKeys();
      const dhMatch = dh1.computeSecret(dhPub2).equals(dh2.computeSecret(dhPub1));
      const ecKeyA = crypto.generateKeyPairSync("ec", { namedCurve: "prime256v1" });
      const ecKeyB = crypto.generateKeyPairSync("ec", { namedCurve: "prime256v1" });
      const dhSecretA = crypto.diffieHellman({ privateKey: ecKeyA.privateKey, publicKey: ecKeyB.publicKey });
      const dhSecretB = crypto.diffieHellman({ privateKey: ecKeyB.privateKey, publicKey: ecKeyA.publicKey });
      const serializedDhMatch = dhSecretA.length > 0 && dhSecretA.equals(dhSecretB);
      const signer = crypto.createSign("sha256");
      signer.update("pair-sign");
      const rsaSig = signer.sign(rsaPair.privateKey);
      const verifier = crypto.createVerify("sha256");
      verifier.update("pair-sign");
      const rsaVerified = verifier.verify(rsaPair.publicKey, rsaSig);
      const derVerifier = crypto.createVerify("sha256");
      derVerifier.update("pair-sign");
      const derPemVerified = derVerifier.verify(rsaPublicPem, rsaSig);
      out.crypto_extra = [scryptHex, scryptAsyncHex, rsaVerified && derPemVerified, rsaPrivateDer.length > 0,
        ecPublicDer.length > 0, asyncPairOk, ecdhMatch, dhMatch,
        crypto.getCurves().includes("prime256v1"), serializedDhMatch];
      const forkFile = path.join(process.cwd(), "m3-fork-child.js");
      fs.writeFileSync(forkFile, "console.log('fork-ok');");
      const forkChild = fork(forkFile, [], { cwd: process.cwd() });
      let forkOut = "";
      forkChild.stdout.on("data", (chunk) => { forkOut += Buffer.from(chunk).toString(); });
      const forkCode = await new Promise((resolve) => forkChild.on("exit", (code) => resolve(code)));
      fs.unlinkSync(forkFile);
      const channel = new MessageChannel();
      const movedPort = moveMessagePortToContext(channel.port1, {});
      out.fork_extra = [forkCode, forkOut.trim(), movedPort === channel.port1];
      const tlsKey = `-----BEGIN PRIVATE KEY-----
MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQDNQXKbTSh/biYr
eiw/zCxnsJ69ijcldBFTyh1rVgJt21Sx58vf4bpAfbBuMEJf1415LCx703uD6dEi
cCzq38z51VuGQvX8yyXa1MqiuTGd8L2NgkTrPCHDfc5rUkrtM5zlgHdn8rr04Gt5
K4O1bI97ZdbUT5EsDNlQhewVd91Jbs79i6EGz2locYN3pPHo+ClqEgGFrOec4itD
NukWWP48LvjTGJVfc724eNjZvX6cqduKiF6NiPv3cFGMy0YCrYoJwm6AtPeoXuHj
T+gKDsbP6r4fkenvq7ASieVn/IEZ9jQ+nAC2aS0UPH/QFHsAb5RZBwZIIJo22Xc7
9U9xTM5lAgMBAAECggEAAcw28sFEP4l5cBwL0ys4oFfdrA9P2FYh6Lf2dgA02T14
im5bTMSvWu0+5Fgr3KcIqC0I3rTFeixMFp8g5ZW8N9v0h0KC4QnudPI0LCSvGJEJ
N/oSHHVUXl/1tN7tpRI0p5XudcyccpScnF0TND2VLCGCNi3UOayLIrdpj+6S05fO
06TzAH38oUsg+Nv8PmyMi3Wm66Rogu7cOdGC5TU2RczH7bzGS8OR/u9lhnN8qEG9
DXwatGcs+YmQ6IfaxqOUKjyP8DORWxp7vHiZUGlj8+TSH418Z0AAtCLIi8lydULZ
yIukevex7WXgkA1oy5csFsWrKb37S67CWZCxdjJFKQKBgQD8QoaIyIC4xpVTzbip
OcagxRIeZHo6TKX1eGiO1/W5UZuBRu6w5haC4+143Q2IjLcBuXqpzpVj96fIALnb
ryuOHXJ2U2Z6cTTWzjJ+fAyWaDy1fEcJyoVjht3FBx2v1MkRJgMLF0A19trm2AdR
3rYpixuRgEUSCSGAqB9k+6T5dwKBgQDQTIN3718jIKEyWFNDJl2zdL6aTTRkdt7t
PRj2BUC2o6Okzr+7M9lSsD51dnAixqEYmiBabdWLMX5Nva3Sd+vFmCQvI7cMhp9p
NROyPzMV9vHRKwx0x09Z3RJml0jaxCWJDUH6s5j01+S8rgduQr4FJIzvPt+Hb7N9
H2mHDWmuAwKBgE3jEHztQ2lJz1N3wltlvmFnV6fQqDiV7+vxyH7KSVF11Ai/aPVv
pWW2kFzwC7ysjdjXdvs1EMUz8zb6mmgtFsqjZvMH3y1RBNqKAecx0AUknBIBFEH+
qN7JBnJONylSDt7fmLL089t1o7MA4omxtRbwn4t2Sl0+Onzp6/+W/yITAoGBAJ2E
vwa7ph5SVpRT5uMo6EMFTf4x1CUFH6AYTAAACOgU53OCRcuzcezuCs2ZO0ORIdIQ
+9ZmqM4SJ4lynzhCJ7HNU8+yGoMGaxaMZNCuqls527Rp8Yl+D6vNWlTqotWM7zWt
KPAFUO4XNYrZsBTZtAj/kvR5f2BUQE+mqY7PvdMxAoGAUdfW8FKr5MU2PDzcpob2
2snNvxczUxt2PUMxirvlzbpv/faclSkEb09A1kHOTCnKNLmWos91ak2HitJcu0UL
CFjxjzkn6Z6DQ1MEg8379mDemEOlsU38AD+P7F3BAUA0B0MG1CCCjOy+itALZB3F
5KSYKOv3x9YQvpDRSG7EIrs=
-----END PRIVATE KEY-----`;
      const tlsCert = `-----BEGIN CERTIFICATE-----
MIIDJTCCAg2gAwIBAgIUeDtEiu9lx5V2G6yipJQSg8Iiv6IwDQYJKoZIhvcNAQEL
BQAwFDESMBAGA1UEAwwJbG9jYWxob3N0MB4XDTI3MDEwMTA2MDcxMFoXDTM2MTIy
OTA2MDcxMFowFDESMBAGA1UEAwwJbG9jYWxob3N0MIIBIjANBgkqhkiG9w0BAQEF
AAOCAQ8AMIIBCgKCAQEAzUFym00of24mK3osP8wsZ7CevYo3JXQRU8oda1YCbdtU
sefL3+G6QH2wbjBCX9eNeSwse9N7g+nRInAs6t/M+dVbhkL1/Msl2tTKorkxnfC9
jYJE6zwhw33Oa1JK7TOc5YB3Z/K69OBreSuDtWyPe2XW1E+RLAzZUIXsFXfdSW7O
/YuhBs9paHGDd6Tx6PgpahIBhaznnOIrQzbpFlj+PC740xiVX3O9uHjY2b1+nKnb
iohejYj793BRjMtGAq2KCcJugLT3qF7h40/oCg7Gz+q+H5Hp76uwEonlZ/yBGfY0
PpwAtmktFDx/0BR7AG+UWQcGSCCaNtl3O/VPcUzOZQIDAQABo28wbTAdBgNVHQ4E
FgQUn7EDcNIcik/lSrdEmLIbLckS8C4wHwYDVR0jBBgwFoAUn7EDcNIcik/lSrdE
mLIbLckS8C4wDwYDVR0TAQH/BAUwAwEB/zAaBgNVHREEEzARgglsb2NhbGhvc3SH
BH8AAAEwDQYJKoZIhvcNAQELBQADggEBACOTHUxKhFYb/WstmPuRyj3amZY4SYTS
CFC3H+umwty+PtcxEuwQ35UU7m78rynZiiLTQjQYlD8Oy0tvmR8U33QjhsK7kaz0
ufJtCKZNopXr1l5B2kIbQPAdhtIuL935J6JNfISqRBDg6E4+cSdCJYZ4wMPOlnYp
yQfJhUtNQadW+FvI9XKnM7kQ+0qXmo8bwg5rFIrAgAMoNMstPZg/v3z8SQyDbHid
JckMFrgNtRQtT2mGIHa7A4lZ2irXZZpWEKWSiwgWeREXxG2HQKgrtb6y6Yjdmm/1
ITBV3SrMb4McJPoY68FyAKKETKZWkfU9xshpUdEH3MHdn7Xd2bwaPgU=
-----END CERTIFICATE-----`;
      let tlsServerAlpn = false;
      const tlsServer = tls.createServer({ key: tlsKey, cert: tlsCert, alpnProtocols: ["h2", "http/1.1"] }, (socket) => {
        tlsServerAlpn = socket.alpnProtocol;
        socket.on("data", (chunk) => { socket.write("reply:" + chunk.toString()); socket.end(); });
      });
      const tlsPort = await new Promise((resolve) => tlsServer.listen(0, "127.0.0.1", () => resolve(tlsServer.address().port)));
      const tlsResult = await new Promise((resolve, reject) => {
        let tlsClientAlpn = false;
        const socket = tls.connect({ host: "127.0.0.1", port: tlsPort, ca: tlsCert, servername: "localhost", alpnProtocols: ["h2", "http/1.1"] }, () => {
          tlsClientAlpn = socket.alpnProtocol;
          socket.write("ping");
        });
        let text = "";
        let tlsAuthorized = false;
        socket.on("secureConnect", () => { tlsAuthorized = socket.authorized; });
        socket.on("data", (chunk) => { text += chunk.toString(); });
        socket.on("end", () => { tlsServer.close(); resolve([tlsAuthorized, text, tlsServerAlpn, tlsClientAlpn]); });
        socket.on("error", reject);
        setTimeout(() => reject(new Error("tls timeout")), 3000);
      });
      out.tls_extra = tlsResult;
      const gz = zlib.gzipSync(Buffer.from("hello zlib"));
      const def = zlib.deflateSync(Buffer.from("hello zlib"));
      out.zlib = [zlib.gunzipSync(gz).toString(), zlib.inflateSync(def).toString(), zlib.unzipSync(gz).toString(),
        gz.length > 0 && def.length > 0];
      const t0 = performance.now();
      performance.mark("m1");
      const measure = performance.measure("x", "m1");
      out.perf = [typeof t0, measure.name, typeof (new PerformanceObserver(() => {})).observe];
      out.stream = await consumers.text(stream.Readable.from(["a", "b"]));
      const pt = new stream.PassThrough(); const chunks = [];
      pt.on("data", (c) => chunks.push(Buffer.from(c).toString()));
      pt.write("x"); pt.end("y");
      await delay(1);
      out.pt = chunks.join("");
      const rs = new ReadableStream({ start(c) { c.enqueue("a"); c.enqueue("b"); c.close(); } });
      let webOut = ""; for await (const chunk of rs) webOut += chunk;
      out.web = webOut;
      const tmpf = path.join(process.cwd(), "m3-tmp.txt");
      await fsp.writeFile(tmpf, "data");
      out.fs = [await fsp.readFile(tmpf, "utf8"), fs.statSync(tmpf).isFile()];
      fs.unlinkSync(tmpf);
      const tmp2 = path.join(process.cwd(), "m3-extra.txt");
      fs.writeFileSync(tmp2, "abcdef"); fs.truncateSync(tmp2, 3);
      out.fs2 = fs.readFileSync(tmp2, "utf8");
      fs.unlinkSync(tmp2);
      const sp = spawnSync("sh", ["-c", "printf out; printf err >&2"], { encoding: "utf8" });
      out.child = [sp.status, sp.stdout, sp.stderr];
      assert.strictEqual(1, 1);
      assert.deepStrictEqual({ a: [1] }, { a: [1] });
      let threw = false;
      try { assert.strictEqual(1, 2); } catch (e) { threw = e.code === "ERR_ASSERTION"; }
      out.misc = [threw, types.isPromise(Promise.resolve()), types.isUint8Array(new Uint8Array(1)),
        isBuiltin("node:fs"), builtinModules.includes("zlib"), constants.ENOENT,
        await delay(1, "v"), typeof console.log, typeof globalThis.fetch, typeof globalThis.Headers,
        typeof globalThis.Response, typeof globalThis.Blob, typeof globalThis.FormData];
      const fsBase = path.join(process.cwd(), "m3-fs-more");
      fs.rmSync(fsBase, { recursive: true, force: true });
      fs.mkdirSync(path.join(fsBase, "src", "sub"), { recursive: true });
      fs.writeFileSync(path.join(fsBase, "a.js"), "a");
      fs.writeFileSync(path.join(fsBase, "src", "b.ts"), "b");
      fs.writeFileSync(path.join(fsBase, "src", "sub", "c.ts"), "c");
      fs.writeFileSync(path.join(fsBase, "src", ".dot.ts"), "d");
      const globRes = fs.globSync("**/*.ts", { cwd: fsBase });
      const globDot = fs.globSync("**/*.ts", { cwd: fsBase, dot: true });
      fs.cpSync(path.join(fsBase, "src"), path.join(fsBase, "copy"), { recursive: true });
      const cpText = fs.readFileSync(path.join(fsBase, "copy", "sub", "c.ts"), "utf8");
      const fsBlob = await fs.openAsBlob(path.join(fsBase, "a.js"));
      const fsBlobText = await fsBlob.text();
      const fsPromises = await import("node:fs/promises");
      out.fs_more = [
        globRes.join(","), globDot.join(","), cpText, fsBlobText,
        typeof fs.realpathSync.native, fs.realpathSync.native(fsBase) === fs.realpathSync(fsBase),
        typeof fs.watch, typeof fs.watchFile, typeof fs.unwatchFile,
        fs.lstatSync(path.join(fsBase, "a.js")).mtimeMs > 0,
        typeof fsPromises.glob, typeof fsPromises.cp,
      ];
      fs.rmSync(fsBase, { recursive: true, force: true });
      out.path_win32 = [
        path.win32.sep, path.win32.delimiter,
        path.win32.join("C:\\foo", "bar", "..\\baz"),
        path.win32.resolve("C:\\foo", "bar", "..\\baz"),
        path.win32.relative("C:\\foo\\bar", "C:\\foo\\baz\\qux"),
        path.win32.normalize("C:/foo//bar"),
        path.win32.dirname("\\\\server\\share\\dir\\file"),
        path.win32.basename("C:\\foo\\bar.txt"),
        path.win32.extname("C:\\foo\\bar.txt"),
        path.win32.isAbsolute("C:foo"),
        path.win32.parse("C:\\foo\\bar.txt").root,
        path.win32.toNamespacedPath("C:\\foo\\bar"),
        path.win32.matchesGlob("C:\\foo\\a.ts", "C:\\foo\\*.ts"),
      ];
      const pa = parseArgs({ args: ["--foo", "1", "-bc", "x", "--bar=2", "pos"], options: {
        foo: { type: "string", short: "f" }, bar: { type: "string" },
        b: { type: "boolean", short: "b" }, c: { type: "string", short: "c" },
        def: { type: "boolean", default: true },
      }, allowPositionals: true });
      let paErr = "";
      try { parseArgs({ args: ["--bad"], options: {} }); } catch (e) { paErr = e.code; }
      const paNeg = parseArgs({ args: ["--no-flag"], options: { flag: { type: "boolean" } }, allowNegative: true }).values.flag;
      const mt = new MIMEType("text/plain; charset=utf-8");
      const mime1 = [mt.type, mt.subtype, mt.essence, mt.params.get("charset"), String(mt)].join("|");
      mt.params.set("charset", "latin1");
      const mime2 = String(mt);
      const style1 = styleText("red", "hi", { validateStream: false });
      const style2 = styleText(["red", "bold"], "hi", { validateStream: false });
      const stylePlain = styleText("red", "hi");
      const dbg = debuglog("pi-test");
      let asyncExec = [false, ""];
      await new Promise((resolve) => {
        execFile("sh", ["-c", "printf z"], { encoding: "utf8" }, (err, stdout) => {
          asyncExec = [!!err, String(stdout)];
          resolve();
        });
      });
      const directOut = execFileSync("sh", ["-c", "printf 'a b'"], { encoding: "utf8" });
      const envOut = execFileSync("sh", ["-c", "printf \"$PI_CHILD_ENV\""], { encoding: "utf8", env: { PATH: process.env.PATH || "", PI_CHILD_ENV: "envok" } });
      const maxErr = spawnSync("sh", ["-c", "printf 123456"], { encoding: "utf8", maxBuffer: 3 }).error;
      const timerHandle = setTimeout(() => {}, 1);
      const timerUnref = typeof timerHandle.unref === "function" && typeof timerHandle.ref === "function";
      clearTimeout(timerHandle);
      out.flags = [String(pi.getFlag("m3-str-flag")), String(pi.getFlag("m3-bool-flag")), String(pi.getFlag("m3-missing-flag")), timerUnref];
      const spawnRes = await new Promise((resolve) => {
        const child = spawn("sh", ["-c", "while IFS= read -r line; do echo out:$line; done; echo err:done >&2"], { stdio: ["pipe", "pipe", "pipe"] });
        let so = "", se = "", spawnEvt = false;
        child.on("spawn", () => { spawnEvt = true; child.stdin.write("hello\n"); child.stdin.end(); });
        child.stdout.on("data", (c) => { so += String(c); });
        child.stderr.on("data", (c) => { se += String(c); });
        child.on("close", (code) => resolve([spawnEvt, so.trim(), se.trim(), code]));
        child.on("error", (e) => resolve([false, String(e), "", -1]));
      });
      out.spawn_child = spawnRes;
      {
        const cloned = structuredClone({ a: [1, { b: 2 }] });
        const th = new Theme({ text: "#ff0000" }, {}, "truecolor");
        const proj = buildSessionProjection([{ id: "e1", type: "message", message: { role: "user", content: "hi" } }]);
        const note = formatDimensionNote({ wasResized: true, originalWidth: 4, originalHeight: 2, width: 2, height: 1 });
        const fm = parseSessionEntries("{\"a\":1}\nbad\n{\"a\":2}");
        const doc = defineDoc({ kind: "x", initial: () => ({ a: 1 }) });
        const task = defineTask({ name: "t" });
        const proj2 = buildSessionProjection([
          { id: "e1", type: "message", message: { role: "user", content: "old" } },
          { id: "e2", type: "message", parentId: "e1", message: { role: "assistant", content: "a" } },
          { id: "c1", type: "compaction", parentId: "e2", summary: "sum", tokensBefore: 10, firstKeptEntryId: "e2", timestamp: "2026-01-01T00:00:00Z" },
          { id: "e3", type: "message", parentId: "c1", message: { role: "user", content: "new" } },
          { id: "ce1", type: "context_edit", parentId: "e3", targetId: "e3", replacement: { content: "edited" } },
          { id: "t1", type: "thinking_level_change", parentId: "ce1", thinkingLevel: "high" },
          { id: "m1", type: "model_change", parentId: "t1", provider: "p", modelId: "m" },
        ]);
        const conv = convertToLlm(proj2.messages);
        const pngB64 = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGP4z8AARAwQCgAf7gP9i18U1AAAAABJRU5ErkJggg==";
        const bmpB64 = "Qk1GAAAAAAAAADYAAAAoAAAAAgAAAAIAAAABABgAAAAAABAAAAATCwAAEwsAAAAAAAAAAAAAAAD/AAD/AAAAAP8AAP8AAA==";
        const rimg = await resizeImage(Buffer.from(pngB64, "base64"), "image/png", { maxWidth: 1, maxHeight: 1 });
        const cimg = await convertToPng(bmpB64, "image/bmp");
        out.image_sdk = [rimg && rimg.width, rimg && rimg.height, rimg && rimg.originalWidth, rimg && rimg.wasResized,
          !!(rimg && rimg.data && rimg.data.length > 0), cimg && cimg.mimeType,
          cimg ? Buffer.from(cimg.data, "base64").slice(0, 8).toString("hex") : ""];
        const agentEvents = [];
        const coreTool = {
          name: "echo2", label: "Echo2", description: "echo", parameters: { type: "object", properties: { text: { type: "string" } }, required: ["text"] },
          async execute(id, params, signal, onUpdate) {
            onUpdate({ content: [{ type: "text", text: "partial" }], details: {} });
            return { content: [{ type: "text", text: "echo:" + params.text }], details: { echoed: true } };
          },
        };
        const makeCoreStream = (toolName = "echo2") => {
          let call = 0;
          return (model, context, options) => {
            const stream = createAssistantMessageEventStream();
            const hasToolResult = (context.messages || []).some((m) => m.role === "toolResult");
            const base = { role: "assistant", api: model.api, provider: model.provider, model: model.id, usage: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, totalTokens: 0, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } }, timestamp: 1 };
            if (!hasToolResult) {
              const final = Object.assign({}, base, { content: [{ type: "toolCall", id: "tc1", name: toolName, arguments: toolName === "echo2" ? { text: "hi" } : {} }], stopReason: "toolUse" });
              stream.push({ type: "start", partial: Object.assign({}, base, { content: [], stopReason: "pending" }) });
              stream.push({ type: "done", reason: "toolUse", message: final });
              stream.end(final);
            } else {
              const partial = Object.assign({}, base, { content: [{ type: "text", text: "done" }], stopReason: "pending" });
              const final = Object.assign({}, partial, { stopReason: "stop" });
              stream.push({ type: "start", partial: Object.assign({}, base, { content: [], stopReason: "pending" }) });
              stream.push({ type: "text_delta", contentIndex: 0, delta: "done", partial });
              stream.push({ type: "done", reason: "stop", message: final });
              stream.end(final);
            }
            call++;
            return stream;
          };
        };
        const agent = new Agent({
          initialState: { systemPrompt: "sys", model: { id: "m1", provider: "p1", api: "x" }, tools: [coreTool] },
          streamFn: makeCoreStream(),
        });
        agent.subscribe((event) => { agentEvents.push(event.type + (event.type === "message_update" && event.assistantMessageEvent ? ":" + event.assistantMessageEvent.type : "")); });
        await agent.prompt("hello");
        const agState = agent.state;
        const wrappedTool = wrapToolDefinition({ name: "wrapped", description: "", parameters: { type: "object", properties: {} }, execute: async (id, params, signal, onUpdate, ctx) => ({ content: [{ type: "text", text: (ctx && ctx.tag) || "none" }], details: {} }) }, () => ({ tag: "CTX" }));
        const wrappedRes = await wrappedTool.execute("w1", {}, undefined, () => {});
        out.agent_core = [
          agState.messages.map((m) => m.role).join(","),
          agState.messages.filter((m) => m.role === "toolResult").length,
          contentText(agState.messages[3].content),
          contentText(agState.messages[4].content),
          agentEvents.join("|"),
          agState.isStreaming,
          agState.systemPrompt,
          contentText(wrappedRes.content),
        ];
        const repo = new InMemorySessionRepo();
        const session = await repo.create();
        const harnessTool = {
          name: "ctx_tool", label: "Ctx", description: "", parameters: { type: "object", properties: {} },
          async execute(id, params, signal, onUpdate, ctx) { return { content: [{ type: "text", text: "ctx:" + ctx.tag }], details: {} }; },
        };
        const harnessHooks = [];
        const harness = new AgentHarness({
          session, model: { id: "hm", provider: "hp", api: "x" }, tools: [harnessTool], activeToolNames: ["ctx_tool"],
          systemPrompt: "hsys", toolContext: { tag: "INNER" }, streamFn: makeCoreStream("ctx_tool"),
        });
        harness.on("tool_call", (event) => { harnessHooks.push("call:" + event.toolName); return undefined; });
        harness.on("tool_result", (event) => { harnessHooks.push("result:" + event.toolName); return undefined; });
        await harness.prompt("q");
        out.agent_harness = [harness.getModel().id, harness.getTools().map((t) => t.name).join(","), harnessHooks.join(","), session.getEntries().length >= 0];
        const makeSessionStream = (text) => (model, context, options) => {
          const stream = createAssistantMessageEventStream();
          const final = { role: "assistant", content: [{ type: "text", text }], api: model.api || "x", provider: model.provider || "p", model: model.id || "m", usage: { input: 1, output: 1, cacheRead: 0, cacheWrite: 0, totalTokens: 2, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } }, stopReason: "stop", timestamp: 1 };
          const partial = Object.assign({}, final, { content: [], stopReason: "pending" });
          const updated = Object.assign({}, final, { stopReason: "pending" });
          stream.push({ type: "start", partial });
          stream.push({ type: "text_delta", contentIndex: 0, delta: text, partial: updated });
          stream.push({ type: "done", reason: "stop", message: final });
          stream.end(final);
          return stream;
        };
        const sdkModel = { id: "sm", provider: "sp", api: "x", reasoning: false, contextWindow: 1000, maxTokens: 100, input: ["text"] };
        const sdkTool = { name: "sdk_tool", label: "Sdk", description: "sdk tool", parameters: { type: "object", properties: {} }, async execute() { return { content: [{ type: "text", text: "tool-ok" }], details: {} }; } };
        const sdkSessionManager = SessionManager.inMemory(process.cwd());
        const sdkSession = new AgentSession({
          cwd: process.cwd(), sessionManager: sdkSessionManager, model: sdkModel,
          streamFn: makeSessionStream("session-reply"), customTools: [sdkTool], tools: ["sdk_tool"],
        });
        const sdkEvents = [];
        sdkSession.subscribe((event) => {
          if (event.type === "session_start") sdkEvents.push("session_start");
          if (event.type === "message_update" && event.assistantMessageEvent.type === "text_delta") sdkEvents.push("delta:" + event.assistantMessageEvent.delta);
          if (event.type === "turn_end") sdkEvents.push("turn_end");
        });
        await sdkSession.bindExtensions({});
        await sdkSession.prompt("hello sdk");
        const createdSdk = await createAgentSession({
          cwd: process.cwd(), sessionManager: SessionManager.inMemory(process.cwd()), model: sdkModel,
          streamFn: makeSessionStream("created-reply"), customTools: [sdkTool], tools: ["sdk_tool"], settingsManager: SettingsManager.inMemory({}, {}),
          resourceLoader: new DefaultResourceLoader({ cwd: process.cwd(), systemPrompt: "sdk-sys" }),
        });
        const createdSession = createdSdk.session;
        const createdEvents = [];
        createdSession.subscribe((event) => { if (event.type === "message_end" && event.message.role === "assistant") createdEvents.push(contentText(event.message.content)); });
        await createdSession.prompt("hi created");
        const sdir = path.join(process.cwd(), "sdk-sessions");
        fs.rmSync(sdir, { recursive: true, force: true });
        const diskSession = SessionManager.create(process.cwd(), sdir);
        diskSession.appendMessage({ role: "user", content: [{ type: "text", text: "persisted" }], timestamp: 1 });
        diskSession.flush();
        const reopened = SessionManager.open(diskSession.getSessionFile(), sdir);
        const reopenedMsgs = reopened.buildSessionContext().messages.length;
        const reopenedEntriesBefore = reopened.getEntries().length;
        const resumedSdk = await createAgentSession({
          cwd: process.cwd(), sessionManager: reopened, model: sdkModel,
          streamFn: makeSessionStream("resumed-reply"), customTools: [sdkTool], tools: ["sdk_tool"],
          settingsManager: SettingsManager.inMemory({}, {}), resourceLoader: new DefaultResourceLoader({ cwd: process.cwd(), systemPrompt: "resume-sys" }),
        });
        const resumedHadUser = resumedSdk.session.messages.some((m) => m && m.role === "user" && contentText(m.content) === "persisted");
        await resumedSdk.session.prompt("resume turn");
        const reopenedAfterResume = SessionManager.open(diskSession.getSessionFile(), sdir);
        const resumedOk = resumedHadUser && resumedSdk.session.sessionId === diskSession.getSessionId() && reopenedAfterResume.buildSessionContext().messages.some((m) => m.role === "assistant" && contentText(m.content) === "resumed-reply");
        const resumedEntries = reopenedAfterResume.getEntries().length;
        fs.rmSync(sdir, { recursive: true, force: true });
        const mr = new ModelRuntime({});
        const mrStream = mr.streamSimple({ id: "missing", provider: "missing", api: "openai-completions" }, { messages: [{ role: "user", content: [{ type: "text", text: "hi" }] }] }, {});
        const mrResult = await mrStream.result();
        const hostReadResult = await createReadTool(".").execute("rt1", { path: "x" });
        const p0Root = path.join(process.cwd(), ".p0-sdk");
        fs.rmSync(p0Root, { recursive: true, force: true });
        const p0SkillDir = path.join(p0Root, "skills", "demo-skill");
        fs.mkdirSync(p0SkillDir, { recursive: true });
        fs.writeFileSync(path.join(p0SkillDir, "SKILL.md"), "---\nname: demo-skill\ndescription: Demo skill desc\ndisable-model-invocation: false\n---\n\n# Demo\n\nBody here.\n");
        const p0SkillDisabledDir = path.join(p0Root, "skills", "hidden-skill");
        fs.mkdirSync(p0SkillDisabledDir, { recursive: true });
        fs.writeFileSync(path.join(p0SkillDisabledDir, "SKILL.md"), "---\nname: hidden-skill\ndescription: Hidden skill\ndisable-model-invocation: true\n---\nHidden body\n");
        const p0DirLoaded = loadSkillsFromDir({ dir: path.join(p0Root, "skills"), source: "project" });
        const p0Loaded = loadSkills({ cwd: p0Root, agentDir: path.join(p0Root, "agent"), skillPaths: [path.join(p0Root, "skills")], includeDefaults: false });
        const p0SkillPrompt = formatSkillsForPrompt(p0DirLoaded.skills);
        const p0SkillBlock = parseSkillBlock('<skill name="demo-skill" location="/x/SKILL.md">\nContent\n</skill>\n\nAsk');
        const p0CompactionEntries = [
          { id: "u1", type: "message", timestamp: "2026-01-01T00:00:00Z", message: { role: "user", content: [{ type: "text", text: "first question about code" }], timestamp: 1 } },
          { id: "a1", type: "message", parentId: "u1", timestamp: "2026-01-01T00:00:01Z", message: { role: "assistant", content: [{ type: "text", text: "first answer" }], usage: { input: 10, output: 5, cacheRead: 0, cacheWrite: 0, totalTokens: 15, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } }, stopReason: "stop", timestamp: 2 } },
          { id: "u2", type: "message", parentId: "a1", timestamp: "2026-01-01T00:00:02Z", message: { role: "user", content: [{ type: "text", text: "second question" }], timestamp: 3 } },
          { id: "a2", type: "message", parentId: "u2", timestamp: "2026-01-01T00:00:03Z", message: { role: "assistant", content: [{ type: "text", text: "second answer" }], usage: { input: 20, output: 5, cacheRead: 0, cacheWrite: 0, totalTokens: 25, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } }, stopReason: "stop", timestamp: 4 } },
        ];
        const p0Prep = prepareCompaction(p0CompactionEntries, { enabled: true, reserveTokens: 100, keepRecentTokens: 1 });
        const p0Compaction = p0Prep ? await compact(p0Prep, sdkModel, undefined, undefined, "focus", undefined, undefined, makeSessionStream("P0SUMMARY")) : null;
        const p0Gen = await generateSummary(p0CompactionEntries.filter((e) => e.type === "message").map((e) => e.message), sdkModel, 100, undefined, undefined, undefined, undefined, undefined, undefined, makeSessionStream("GENSUMMARY"));
        const p0GenUsage = await generateSummaryWithUsage(p0CompactionEntries.filter((e) => e.type === "message").map((e) => e.message), sdkModel, 100, undefined, undefined, undefined, undefined, undefined, undefined, makeSessionStream("USAGESUMMARY"));
        const p0BranchPrep = prepareBranchEntries(p0CompactionEntries, 0);
        const p0BranchSummary = await generateBranchSummary([p0CompactionEntries[0], p0CompactionEntries[1]], { model: sdkModel, streamFn: makeSessionStream("BRANCHSUMMARY") });
        const p0TrustStore = new ProjectTrustStore(path.join(p0Root, "agent"));
        p0TrustStore.set(p0Root, true);
        const p0TrustReloaded = new ProjectTrustStore(path.join(p0Root, "agent"));
        const p0TrustTrue = p0TrustReloaded.get(path.join(p0Root, "nested", "dir"));
        p0TrustReloaded.set(p0Root, false);
        const p0TrustFalse = new ProjectTrustStore(path.join(p0Root, "agent")).get(p0Root);
        let p0PkgError = "";
        let p0PkgResolved = null;
        try { p0PkgResolved = await new DefaultPackageManager({}).resolve(); } catch (e) { p0PkgError = String(e && e.message || e); }
        const p0SearchRegs = [];
        const p0SearchActive = [];
        const p0SearchApi = {
          registerTool(def) { p0SearchRegs.push(def); },
          on() {},
          getAllTools() { return [{ name: "direct_tool", description: "direct", exposure: "direct" }, { name: "deferred_mcp", description: "Echo deferred tool", exposure: "deferred" }]; },
          getActiveTools() { return p0SearchActive.slice(); },
          setActiveTools(names) { p0SearchActive.splice(0, p0SearchActive.length, ...names); },
        };
        createToolSearchExtension()(p0SearchApi);
        const p0SearchDef = p0SearchRegs[0];
        const p0SearchResult = p0SearchDef ? await p0SearchDef.execute("t1", { query: "echo" }) : null;
        const p0CodeRegs = [];
        createCodemodeExtension()({
          registerTool(def) { p0CodeRegs.push(def); }, on() {},
          getAllTools() { return [{ name: "echo", description: "echo tool" }]; },
        });
        let p0CodeError = "";
        let p0CodeResult = null;
        try {
          p0CodeResult = await p0CodeRegs[0].execute("c1", { code: "const v = await tools.echo({ x: 1 }); return text('code:' + v)" }, undefined, undefined, {
            executeTool: async (name) => ({ content: [{ type: "text", text: name + "-ok" }] }),
          });
        } catch (e) { p0CodeError = String(e && e.message || e); }
        const p0McpDir = path.join(p0Root, "mcpagent");
        fs.mkdirSync(p0McpDir, { recursive: true });
        fs.writeFileSync(path.join(p0McpDir, "mcp.json"), JSON.stringify({ mcpServers: { testsrv: { command: "echo", args: ["hi"] } } }));
        const p0McpLoaded = loadMcpConfig({ agentDir: p0McpDir, cwd: p0Root, projectTrusted: false });
        const p0McpServers = [];
        const p0McpCommands = [];
        const p0McpTools = [];
        let p0McpCommand = null;
        createMcpExtension({ loadConfig: () => p0McpLoaded })({
          registerMcpServer(name, config) { p0McpServers.push([name, config]); },
          registerCommand(name, def) { p0McpCommands.push(name); p0McpCommand = def; },
          registerTool(def) { p0McpTools.push(def && def.name); },
        });
        const p0McpStatus = p0McpCommand ? String(await p0McpCommand.handler("status", {})) : "";
        const p0DurableStorage = createFileStorage(path.join(p0Root, "durable"));
        const p0DurableRegistry = createRegistry({ notes: defineDoc({ kind: "notes", initial: () => ({ count: 0 }) }) });
        const p0Harness = await Harness.open(p0DurableStorage, { conversationId: "conv-1", registry: p0DurableRegistry }, {});
        await p0Harness.setDoc("notes", { count: 3 });
        p0Harness.appendEntry({ id: "e1", type: "message" });
        p0Harness.appendEntry({ id: "e2", type: "message" });
        await p0Harness.save();
        const p0Harness2 = await Harness.open(p0DurableStorage, { conversationId: "conv-1", registry: p0DurableRegistry }, {});
        const p0DurableDoc = p0Harness2.getDoc("notes");
        const p0DurableReader = registryReader(p0DurableRegistry, { storage: p0DurableStorage, conversationId: "conv-1" });
        const p0DurableRead = await p0DurableReader.read("notes");
        const p0Configured = await configure(p0DurableStorage, "conv-1", (draft) => { draft.docs.extra = { ok: true }; });
        const p0Transcript = new ConversationTranscript(p0DurableStorage, { conversationId: "conv-1", pageSize: 1 });
        const p0TranscriptPage = await p0Transcript.loadPage();
        const p0TranscriptPage2 = await p0Transcript.loadPage({ cursor: p0TranscriptPage.nextCursor });
        const p0Signal1 = deliverSignal({}, "tok", "key", 42, 100);
        const p0Signal2 = deliverSignal(p0Signal1, "tok", "key", 99, 200);
        const p0SignalValue = readSignal(p0Signal2, "tok", "key");
        const p0SqliteMem = new DatabaseSync(":memory:");
        p0SqliteMem.exec("CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL)");
        const p0SqliteInsert = p0SqliteMem.prepare("INSERT INTO items (name) VALUES (?)");
        const p0SqliteRun = p0SqliteInsert.run("alice");
        const p0SqliteRow = p0SqliteMem.prepare("SELECT id, name FROM items WHERE name = ?").get("alice");
        const p0SqliteAll = p0SqliteMem.prepare("SELECT id, name FROM items ORDER BY id").all();
        p0SqliteMem.prepare("UPDATE items SET name = ? WHERE id = ?").run("bob", 1);
        const p0SqliteNamed = p0SqliteMem.prepare("SELECT :name AS n").get({ name: "named" });
        p0SqliteMem.exec("CREATE TABLE bin (b BLOB)");
        p0SqliteMem.prepare("INSERT INTO bin (b) VALUES (?)").run(new Uint8Array([1, 2, 3]));
        const p0SqliteBlob = p0SqliteMem.prepare("SELECT b FROM bin").get();
        p0SqliteMem.close();
        let p0SqliteClosedError = "";
        try { p0SqliteInsert.run("x"); } catch (e) { p0SqliteClosedError = String(e && e.message || e); }
        const p0SqlitePath = path.join(p0Root, "durable-sqlite.db");
        fs.rmSync(p0SqlitePath, { force: true });
        const p0SqliteStorage = await openNodeSqliteStorage(p0SqlitePath, { prefix: "pi_test" });
        await p0SqliteStorage.write("k1", { v: 7 });
        const p0SqliteRead = await p0SqliteStorage.read("k1");
        await p0SqliteStorage.setMetadata("meta", { ok: true });
        const p0SqliteMeta = await p0SqliteStorage.getMetadata("meta");
        const p0SqliteDocRev = await p0SqliteStorage.putDocument("conv-sqlite", "notes", { count: 9 });
        const p0SqliteDocRead = await p0SqliteStorage.getDocument("conv-sqlite", "notes");
        await configure(p0SqliteStorage, "conv-sqlite", (draft) => { draft.docs.notes = { count: 11 }; draft.docs.extra = { ok: true }; });
        await configure(p0SqliteStorage, "conv-sqlite", (draft) => { draft.docs.notes.count += 1; });
        const p0SqliteHarness = await Harness.open(p0SqliteStorage, { conversationId: "conv-sqlite", registry: p0DurableRegistry }, {});
        const p0SqliteHarnessDoc = p0SqliteHarness.getDoc("notes");
        const p0SqliteCoreConv = await p0SqliteStorage.mintId();
        const p0SqliteCoreEntry = await p0SqliteStorage.mintId();
        const p0SqliteCoreCommit = await p0SqliteStorage.commit([[
          { type: "conversation", value: { id: p0SqliteCoreConv } },
          { type: "entry", value: { id: p0SqliteCoreEntry, conversationId: p0SqliteCoreConv, kind: "note" } },
        ]]);
        await p0SqliteStorage.close();
        const p0SqliteReopen = await openNodeSqliteStorage(p0SqlitePath, { prefix: "pi_test" });
        const p0SqliteRead2 = await p0SqliteReopen.read("k1");
        const p0SqliteMeta2 = await p0SqliteReopen.getMetadata("meta");
        const p0SqliteReopenDoc = await p0SqliteReopen.getDocument("conv-sqlite", "notes");
        const p0SqliteCoreConvReopen = await p0SqliteReopen.conversation(p0SqliteCoreConv, {});
        const p0SqliteCoreEntryReopen = await p0SqliteReopen.entry(p0SqliteCoreConv, p0SqliteCoreEntry, {});
        await p0SqliteReopen.close();
        const p0SqliteCheckDb = new DatabaseSync(p0SqlitePath);
        const p0SqliteTables = p0SqliteCheckDb.prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name LIKE 'pi_test_%' ORDER BY name").all().map((r) => r.name);
        const p0SqliteSchemaVersion = p0SqliteCheckDb.prepare("SELECT MAX(version) AS version FROM pi_test_durable_schema").get();
        const p0SqliteDocCount = p0SqliteCheckDb.prepare("SELECT COUNT(*) AS count FROM pi_test_durable_documents").get();
        const p0SqliteCoreConvRow = p0SqliteCheckDb.prepare("SELECT COUNT(*) AS count FROM pi_test_durable_conversations").get();
        const p0SqliteCoreEntryRow = p0SqliteCheckDb.prepare("SELECT COUNT(*) AS count FROM pi_test_durable_entries").get();
        const p0SqliteCoreIdRow = p0SqliteCheckDb.prepare("SELECT COUNT(*) AS count FROM pi_test_durable_ids").get();
        p0SqliteCheckDb.close();
        let p0SqlitePrefixError = "";
        try { await SqliteStorage.open(new DatabaseSync(":memory:"), { prefix: "bad-name" }); } catch (e) { p0SqlitePrefixError = String(e && e.message || e); }
        const p0MemStorage = createMemoryStorage();
        await p0MemStorage.write("mk", { v: 3 });
        const p0MemRead = await p0MemStorage.read("mk");
        await configure(p0MemStorage, "conv-mem", (draft) => { draft.docs.notes = { count: 4 }; });
        const p0MemHarness = await Harness.open(p0MemStorage, { conversationId: "conv-mem", registry: p0DurableRegistry }, {});
        const p0MemDoc = p0MemHarness.getDoc("notes");
        const p0MemRev = await p0MemStorage.putDocument("conv-mem", "doc", { ok: true });
        await p0MemStorage.close();
        const p0JsonlPath = path.join(p0Root, "durable-jsonl");
        fs.rmSync(p0JsonlPath, { recursive: true, force: true });
        const p0Jsonl = await openNodeJsonlStorage(p0JsonlPath, { fsync: false });
        await p0Jsonl.write("jk", { v: 5 });
        await p0Jsonl.setMetadata("meta", { ok: true });
        await configure(p0Jsonl, "conv-jsonl", (draft) => { draft.docs.notes = { count: 6 }; });
        const p0JsonlRead = await p0Jsonl.read("jk");
        await p0Jsonl.close();
        const p0JsonlReopen = await openNodeJsonlStorage(p0JsonlPath);
        const p0JsonlRead2 = await p0JsonlReopen.read("jk");
        const p0JsonlMeta = await p0JsonlReopen.getMetadata("meta");
        const p0JsonlHarness = await Harness.open(p0JsonlReopen, { conversationId: "conv-jsonl", registry: p0DurableRegistry }, {});
        const p0JsonlDoc = p0JsonlHarness.getDoc("notes");
        await p0JsonlReopen.close();
        fs.appendFileSync(path.join(p0JsonlPath, "main.jsonl"), "not-json\n");
        let p0JsonlCorruptionError = "";
        try { await openNodeJsonlStorage(p0JsonlPath); } catch (e) { p0JsonlCorruptionError = String(e && e.message || e); }
        const p0JsonlTypes = typeof JsonlStorage === "function" && typeof MemoryStorage === "function";
        const p0IdxStorage = await IndexedDbStorage.open("pi-test-idb", { forceMemory: true });
        await p0IdxStorage.write("ik", { v: 9 });
        const p0IdxRead = await p0IdxStorage.read("ik");
        await configure(p0IdxStorage, "conv-idb", (draft) => { draft.docs.notes = { count: 1 }; });
        await p0IdxStorage.close();
        await IndexedDbStorage.delete("pi-test-idb", { forceMemory: true });
        const p0IdxDeleted = await IndexedDbStorage.open("pi-test-idb", { forceMemory: true });
        const p0IdxAfterDelete = await p0IdxDeleted.read("ik");
        await p0IdxDeleted.close();
        const p0IdxCore = await IndexedDbStorage.open("pi-test-idb-core", { forceMemory: true });
        const p0IdxCoreConv = await p0IdxCore.mintId();
        const p0IdxCoreEntry = await p0IdxCore.mintId();
        await p0IdxCore.commit([[
          { type: "conversation", value: { id: p0IdxCoreConv } },
          { type: "entry", value: { id: p0IdxCoreEntry, conversationId: p0IdxCoreConv, kind: "note" } },
        ]]);
        await p0IdxCore.close();
        const p0IdxCoreReopen = await IndexedDbStorage.open("pi-test-idb-core", { forceMemory: true });
        const p0IdxCoreConvRead = await p0IdxCoreReopen.conversation(p0IdxCoreConv, {});
        const p0IdxCoreEntryRead = await p0IdxCoreReopen.entry(p0IdxCoreConv, p0IdxCoreEntry, {});
        const p0IdxCoreBucket = globalThis.__piDurableIndexedDbStores.get("pi-test-idb-core");
        await p0IdxCoreReopen.close();
        await IndexedDbStorage.delete("pi-test-idb-core", { forceMemory: true });
        const p0StoreBacking = new Map();
        const p0FakeStore = { async get(k) { return p0StoreBacking.get(k); }, async put(k, v) { p0StoreBacking.set(k, v); } };
        const p0StoreStorage = await StoreStorage.open(p0FakeStore, "owner-1");
        await p0StoreStorage.write("sk", { v: 10 });
        const p0StoreCoreId = await p0StoreStorage.mintId();
        const p0StoreCommit = await p0StoreStorage.commit([[{ type: "conversation", value: { id: p0StoreCoreId } }]]);
        await p0StoreStorage.close();
        const p0StoreReopen = await StoreStorage.open(p0FakeStore, "owner-1");
        const p0StoreRead = await p0StoreReopen.read("sk");
        const p0StoreConv = await p0StoreReopen.conversation(p0StoreCoreId, {});
        await p0StoreReopen.close();
        const p0CoreStorage = createMemoryStorage();
        const p0CoreMinted = await p0CoreStorage.mintId();
        const p0CoreConv = await p0CoreStorage.commit([[
          { type: "conversation", value: { id: p0CoreMinted } },
          { type: "entry", value: { id: p0CoreMinted + 1, conversationId: p0CoreMinted, kind: "message", data: { text: "hi" } } },
        ]]);
        const p0CoreEntry = await p0CoreStorage.entry(p0CoreMinted + 1, {});
        const p0CoreEntries = await p0CoreStorage.scanEntries({ conversationId: p0CoreMinted, order: "ascending" }, 10, undefined, {});
        await p0CoreStorage.commit([[{ type: "document.create", record: { kind: "notes", key: "main", scope: { conversationId: p0CoreMinted } }, content: { kind: "base", version: 1, value: { count: 1 } } }]]);
        const p0CoreDocRec = await p0CoreStorage.findDocument({ kind: "notes", key: "main", scope: { conversationId: p0CoreMinted } }, "current", {});
        const p0CoreDoc = p0CoreDocRec ? await p0CoreStorage.document(p0CoreDocRec.id, "current", {}) : undefined;
        const p0CoreRefused = await p0CoreStorage.commit([[{ type: "conversation", value: { id: p0CoreMinted } }]]);
        const p0CoreDocChange = await p0CoreStorage.commit([[{ type: "document.change", id: p0CoreDocRec.id, content: { kind: "delta", version: 2, ops: [{ op: "add", path: "/extra", value: 42 }] } }]]);
        const p0CoreDocChanged = await p0CoreStorage.document(p0CoreDocRec.id, "current", {});
        const p0CoreDocDupRefused = await p0CoreStorage.commit([[{ type: "document.create", record: { kind: "notes", key: "main", scope: { conversationId: p0CoreMinted } }, content: { kind: "base", version: 1, value: {} } }]]);
        const p0CoreDocRetired = await p0CoreStorage.commit([[{ type: "document.retire", id: p0CoreDocRec.id }]]);
        const p0CoreDocGone = await p0CoreStorage.findDocument({ kind: "notes", key: "main", scope: { conversationId: p0CoreMinted } }, "current", {});
        await p0CoreStorage.close();
        const p0TaskSignal = defineSignal({ name: "pi.test.signal", version: 1 });
        const p0QuickDef = defineTask({
          name: "quick",
          version: 1,
          initial: (input) => ({ phase: "run", n: input && input.n ? input.n : 0 }),
          phases: {
            run: async (task, runtime, ctx) => {
              await runtime.commit((tx, current) => {
                const prev = tx.getDoc("notes") || { count: 0 };
                tx.setDoc("notes", { count: prev.count + 1 });
                return { status: "terminal", outcome: { status: "completed", result: current.state.checkpoint.n + 1 } };
              }, ctx);
            },
          },
        });
        const p0SleepDef = defineTask({
          name: "sleeper",
          initial: () => ({ phase: "wait" }),
          phases: {
            wait: async (task, runtime, ctx) => {
              await runtime.commit(() => ({ status: "sleeping", until: Date.now() + 100000, signals: [p0TaskSignal.key("sig1")], checkpoint: { phase: "after" } }), ctx);
            },
            after: async (task, runtime, ctx) => {
              const value = await runtime.readSignal(p0TaskSignal, "sig1", ctx);
              await runtime.commit(() => ({ status: "terminal", outcome: { status: "completed", result: value && value.kind === "value" ? value.value : null } }), ctx);
            },
          },
        });
        const p0AbortDef = defineTask({
          name: "aborter",
          initial: () => ({ phase: "run" }),
          phases: { run: async (task, runtime, ctx) => { await runtime.sleepUntil(Date.now() + 100000, { phase: "run" }, ctx); } },
        });
        const p0WaitDef = defineTask({
          name: "waiter",
          initial: (input) => ({ phase: "wait", child: input.child }),
          phases: {
            wait: async (task, runtime, ctx) => {
              await runtime.commit(() => ({ status: "waiting", on: [task.input.child], policy: "allSettled", checkpoint: { phase: "after", child: task.input.child } }), ctx);
            },
            after: async (task, runtime, ctx) => {
              const outcomes = await runtime.outcomes([task.state.checkpoint.child]);
              await runtime.commit(() => ({ status: "terminal", outcome: { status: "completed", result: outcomes[0] ? outcomes[0].status : null } }), ctx);
            },
          },
        });
        const p0TaskRegistry = createRegistry({ quick: p0QuickDef, sleeper: p0SleepDef, aborter: p0AbortDef, waiter: p0WaitDef });
        const p0TaskStorage = createMemoryStorage();
        const p0TaskHarness = await Harness.open(p0TaskStorage, { conversationId: "conv-task", registry: p0TaskRegistry }, {});
        const p0QuickTask = await p0TaskHarness.startTask("quick", { n: 4 });
        const p0QuickDone = await p0TaskHarness.waitForTask(p0QuickTask.id);
        const p0QuickDoc = p0TaskHarness.getDoc("notes");
        const p0SleepTask = await p0TaskHarness.startTask("sleeper", {});
        await new Promise((resolve) => setTimeout(resolve, 20));
        const p0SleepMid = await p0TaskHarness.getTask(p0SleepTask.id);
        const p0SignalFirst = await p0TaskHarness.signal(p0SleepTask.id, p0TaskSignal, "sig1", { ok: 3 }, {});
        const p0SignalSecond = await p0TaskHarness.signal(p0SleepTask.id, p0TaskSignal, "sig1", { ok: 4 }, {});
        const p0SleepDone = await p0TaskHarness.waitForTask(p0SleepTask.id);
        const p0AbortTask = await p0TaskHarness.startTask("aborter", {});
        await new Promise((resolve) => setTimeout(resolve, 20));
        const p0AbortMarked = await p0TaskHarness.abortTask(p0AbortTask.id);
        const p0AbortDone = await p0TaskHarness.waitForTask(p0AbortTask.id);
        const p0WaitChild = await p0TaskHarness.startTask("quick", { n: 9 });
        const p0WaitParent = await p0TaskHarness.startTask("waiter", { child: p0WaitChild.id });
        const p0WaitChildDone = await p0TaskHarness.waitForTask(p0WaitChild.id);
        const p0WaitParentDone = await p0TaskHarness.waitForTask(p0WaitParent.id);
        await p0TaskHarness.waitForIdle();
        const p0TaskSnapshot = p0TaskHarness.snapshot();
        const p0TaskGraph = p0TaskHarness._taskGraph();
        const p0RegistrySnap = p0TaskRegistry.snapshot();
        const p0SignalObj = SubmissionSettled.key("x");
        await p0TaskHarness.close();
        await p0TaskStorage.close();
        const p0EdgeSignal = defineSignal({ name: "pi.test.edge", version: 1 });
        const p0MigSignal1 = defineSignal({ name: "pi.test.migrate", version: 1 });
        const p0MigSignal2 = defineSignal({ name: "pi.test.migrate", version: 2 });
        const p0MigSignal3 = Object.assign(defineSignal({ name: "pi.test.migrate", version: 3 }), { migrate: async (value, fromVersion) => ({ value, fromVersion }) });
        const p0ExpireDef = defineTask({
          name: "edge-expire",
          initial: () => ({ phase: "wait" }),
          phases: {
            wait: async (task, runtime, ctx) => {
              await runtime.commit(() => ({ status: "sleeping", until: Date.now() + 8, signals: [p0EdgeSignal.key("e")], checkpoint: { phase: "after" } }), ctx);
            },
            after: async (task, runtime, ctx) => {
              const value = await runtime.readSignal(p0EdgeSignal, "e", ctx);
              await runtime.commit(() => ({ status: "terminal", outcome: { status: "completed", result: value } }), ctx);
            },
          },
        });
        const p0MigrateDef = defineTask({
          name: "edge-migrate",
          initial: () => ({ phase: "wait" }),
          phases: {
            wait: async (task, runtime, ctx) => {
              await runtime.commit(() => ({ status: "sleeping", until: Date.now() + 100000, signals: [p0MigSignal1.key("mk")], checkpoint: { phase: "after" } }), ctx);
            },
            after: async (task, runtime, ctx) => {
              let newerError = "";
              try { await runtime.readSignal(p0MigSignal1, "mk", ctx); } catch (e) { newerError = String(e && e.message || e); }
              const value = await runtime.readSignal(p0MigSignal3, "mk", ctx);
              await runtime.commit(() => ({ status: "terminal", outcome: { status: "completed", result: { newerError, value } } }), ctx);
            },
          },
        });
        const p0AbortFailDef = defineTask({
          name: "edge-abort-fail",
          initial: () => ({ phase: "run" }),
          phases: { run: async (task, runtime, ctx) => { await runtime.sleepUntil(Date.now() + 100000, { phase: "run" }, ctx); } },
          abort: async () => { throw new Error("ABORT_FAIL"); },
        });
        const p0EdgeStorage = createMemoryStorage();
        const p0EdgeHarness = await Harness.open(p0EdgeStorage, {
          conversationId: "conv-edge",
          registry: createRegistry({ expire: p0ExpireDef, migrate: p0MigrateDef, abortfail: p0AbortFailDef }),
          settings: { restartLimit: 1 },
          restartLimit: 1,
        }, {});
        const p0ExpireTask = await p0EdgeHarness.startTask("edge-expire", {});
        const p0ExpireDone = await p0EdgeHarness.waitForTask(p0ExpireTask.id);
        const p0ExpiredSignalResult = await p0EdgeHarness.signal(p0ExpireTask.id, p0EdgeSignal, "e", { late: true }, {});
        const p0MigrateTask = await p0EdgeHarness.startTask("edge-migrate", {});
        await new Promise((resolve) => setTimeout(resolve, 20));
        const p0MigDelivered = await p0EdgeHarness.signal(p0MigrateTask.id, p0MigSignal2, "mk", { x: 7 }, {});
        const p0MigrateDone = await p0EdgeHarness.waitForTask(p0MigrateTask.id);
        const p0AbortFailTask = await p0EdgeHarness.startTask("edge-abort-fail", {});
        await new Promise((resolve) => setTimeout(resolve, 20));
        await p0EdgeHarness.abortTask(p0AbortFailTask.id);
        const p0AbortFailDone = await p0EdgeHarness.waitForTask(p0AbortFailTask.id);
        await p0EdgeHarness.close();
        await p0EdgeStorage.close();
        let p0PinnedResult = null;
        {
          const p0PinnedAgent = path.join(p0Root, "pinned-agent");
          const p0PinnedPkg = path.join(p0PinnedAgent, "npm", "node_modules", "pinnedpkg");
          fs.mkdirSync(p0PinnedPkg, { recursive: true });
          fs.writeFileSync(path.join(p0PinnedPkg, "package.json"), JSON.stringify({ name: "pinnedpkg", version: "1.0.0" }));
          fs.writeFileSync(path.join(p0PinnedAgent, "settings.json"), JSON.stringify({ packages: ["npm:pinnedpkg@1.0.0"] }));
          const p0PinnedDpm = new DefaultPackageManager({ cwd: p0Root, agentDir: p0PinnedAgent, projectTrusted: false });
          let p0PinnedRunCalled = false;
          p0PinnedDpm._run = () => { p0PinnedRunCalled = true; return { stdout: "\"2.0.0\"\n", stderr: "" }; };
          const p0PinnedUpdates = await p0PinnedDpm.checkForAvailableUpdates();
          p0PinnedResult = { updates: p0PinnedUpdates.length, run: p0PinnedRunCalled };
        }
        const p0PkgSettings = new SettingsManager(p0Root, path.join(p0Root, "agent"), { projectTrusted: false });
        p0PkgSettings.setPackages(["npm:demo-pkg"]);
        const p0UserSettings = JSON.parse(String(fs.readFileSync(path.join(p0Root, "agent", "settings.json"), "utf-8")));
        let p0PkgTrustError = "";
        try { p0PkgSettings.setProjectPackages(["local:bad"]); } catch (e) { p0PkgTrustError = String(e && e.message || e); }
        p0PkgSettings.setProjectTrusted(true);
        p0PkgSettings.setProjectPackages(["packages/localpkg"]);
        const p0ProjectSettings = JSON.parse(String(fs.readFileSync(path.join(p0Root, ".pi", "settings.json"), "utf-8")));
        const p0LocalPkg = path.join(p0Root, ".pi", "packages", "localpkg");
        fs.mkdirSync(path.join(p0LocalPkg, "extensions"), { recursive: true });
        fs.writeFileSync(path.join(p0LocalPkg, "package.json"), JSON.stringify({ name: "localpkg", version: "1.0.0", pi: { extensions: ["./extensions/index.js"] } }));
        fs.writeFileSync(path.join(p0LocalPkg, "extensions", "index.js"), "export default function () {}\n");
        const p0LocalDpm = new DefaultPackageManager({ cwd: p0Root, agentDir: path.join(p0Root, "agent"), projectTrusted: true, settingsManager: p0PkgSettings });
        const p0LocalResolved = await p0LocalDpm.resolve();
        const p0MissingRoot = path.join(p0Root, "missingroot");
        fs.mkdirSync(path.join(p0MissingRoot, ".pi"), { recursive: true });
        fs.writeFileSync(path.join(p0MissingRoot, ".pi", "settings.json"), JSON.stringify({ packages: ["packages/absent"] }));
        const p0MissingDpm = new DefaultPackageManager({ cwd: p0MissingRoot, agentDir: path.join(p0MissingRoot, "agent"), projectTrusted: true });
        const p0MissingSkipped = await p0MissingDpm.resolve(async () => "skip");
        let p0MissingError = "";
        try {
          await new DefaultPackageManager({ cwd: p0MissingRoot, agentDir: path.join(p0MissingRoot, "agent"), projectTrusted: true }).resolve(async () => "error");
        } catch (e) { p0MissingError = String(e && e.message || e); }
        const p0UpdateDir = path.join(p0Root, "updateagent");
        const p0UpdatePkg = path.join(p0UpdateDir, "npm", "node_modules", "updatable");
        fs.mkdirSync(p0UpdatePkg, { recursive: true });
        fs.writeFileSync(path.join(p0UpdatePkg, "package.json"), JSON.stringify({ name: "updatable", version: "1.0.0" }));
        fs.writeFileSync(path.join(p0UpdateDir, "settings.json"), JSON.stringify({ packages: ["npm:updatable"] }));
        const p0UpdateDpm = new DefaultPackageManager({ cwd: p0Root, agentDir: p0UpdateDir, projectTrusted: true });
        p0UpdateDpm._run = () => ({ stdout: "\"2.0.0\"\n", stderr: "" });
        const p0Updates = await p0UpdateDpm.checkForAvailableUpdates();
        const p0BuiltinResolved = await p0LocalDpm.resolveExtensionSources(["builtin:echo"], { local: false });
        const p0TemporaryResolved = await p0LocalDpm.resolveExtensionSources([p0LocalPkg], { temporary: true });
        let p0AutoloadDelta = null;
        {
          const p0DeltaRoot = path.join(p0Root, "delta");
          const p0DeltaAgent = path.join(p0DeltaRoot, "agent");
          fs.mkdirSync(path.join(p0DeltaRoot, ".pi"), { recursive: true });
          fs.mkdirSync(p0DeltaAgent, { recursive: true });
          fs.writeFileSync(path.join(p0DeltaAgent, "settings.json"), JSON.stringify({ packages: [p0LocalPkg] }));
          fs.writeFileSync(path.join(p0DeltaRoot, ".pi", "settings.json"), JSON.stringify({ packages: [{ source: p0LocalPkg, autoload: false }] }));
          const p0DeltaDpm = new DefaultPackageManager({ cwd: p0DeltaRoot, agentDir: p0DeltaAgent, projectTrusted: true });
          p0AutoloadDelta = await p0DeltaDpm.resolve();
        }
        let p0OfflineResolved = null;
        let p0OfflineEnabled = false;
        let p0OfflineRunCalled = false;
        {
          const p0OfflineAgent = path.join(p0Root, "offline-agent");
          const p0OfflinePkg = path.join(p0OfflineAgent, "npm", "node_modules", "offline-pkg");
          fs.mkdirSync(p0OfflinePkg, { recursive: true });
          fs.writeFileSync(path.join(p0OfflinePkg, "package.json"), JSON.stringify({ name: "offline-pkg", version: "1.0.0", pi: { extensions: ["./index.js"] } }));
          fs.writeFileSync(path.join(p0OfflinePkg, "index.js"), "export default function () {}\n");
          fs.writeFileSync(path.join(p0OfflineAgent, "settings.json"), JSON.stringify({ packages: ["npm:offline-pkg", "npm:offline-absent"] }));
          const p0OfflineDpm = new DefaultPackageManager({ cwd: p0Root, agentDir: p0OfflineAgent, projectTrusted: false });
          p0OfflineDpm._run = () => { p0OfflineRunCalled = true; throw new Error("should not run in offline mode"); };
          const p0PrevOffline = process.env.PI_OFFLINE;
          process.env.PI_OFFLINE = "1";
          try {
            p0OfflineEnabled = isOfflineModeEnabled();
            p0OfflineResolved = await p0OfflineDpm.resolve(async () => "install");
          } finally {
            if (p0PrevOffline === undefined) delete process.env.PI_OFFLINE; else process.env.PI_OFFLINE = p0PrevOffline;
          }
        }
        let p0NoMatchError = "";
        {
          const p0NoMatchRoot = path.join(p0Root, "nomatch");
          fs.mkdirSync(path.join(p0NoMatchRoot, ".pi"), { recursive: true });
          fs.writeFileSync(path.join(p0NoMatchRoot, ".pi", "settings.json"), JSON.stringify({ packages: ["https://github.com/example/no-such-pkg"] }));
          const p0NoMatchDpm = new DefaultPackageManager({ cwd: p0NoMatchRoot, agentDir: path.join(p0NoMatchRoot, "agent"), projectTrusted: true });
          try { await p0NoMatchDpm.update("github.com/example/no-such-pkg"); }
          catch (e) { p0NoMatchError = String(e && e.message || e); }
        }
        const p0BatchDpm = new DefaultPackageManager({ cwd: p0Root, agentDir: p0UpdateDir, projectTrusted: true });
        fs.writeFileSync(path.join(p0UpdateDir, "settings.json"), JSON.stringify({ packages: ["npm:updatable", "npm:updatable-two"] }));
        for (const p0BatchName of ["updatable", "updatable-two"]) {
          const p0BatchPkgDir = path.join(p0UpdateDir, "npm", "node_modules", p0BatchName);
          fs.mkdirSync(p0BatchPkgDir, { recursive: true });
          fs.writeFileSync(path.join(p0BatchPkgDir, "package.json"), JSON.stringify({ name: p0BatchName, version: "1.0.0" }));
        }
        const p0BatchEvents = [];
        const p0BatchInstallCalls = [];
        p0BatchDpm.setProgressCallback((event) => p0BatchEvents.push(event));
        p0BatchDpm._run = (command, args) => {
          const list = Array.isArray(args) ? args : [];
          if (list[0] === "view") return { stdout: "\"2.0.0\"\n", stderr: "" };
          if (list[0] === "install") {
            const specs = [];
            for (let i = 1; i < list.length; i++) {
              if (String(list[i]).startsWith("--")) break;
              specs.push(String(list[i]));
            }
            p0BatchInstallCalls.push(specs);
            for (const spec of specs) {
              const at = spec.lastIndexOf("@");
              const name = at > 0 ? spec.slice(0, at) : spec;
              const pkgDir = path.join(p0UpdateDir, "npm", "node_modules", name);
              if (fs.existsSync(pkgDir)) fs.writeFileSync(path.join(pkgDir, "package.json"), JSON.stringify({ name, version: "2.0.0" }));
            }
          }
          return { stdout: "", stderr: "" };
        };
        await p0BatchDpm.update();
        const p0BatchVersions = ["updatable", "updatable-two"].map((name) => JSON.parse(String(fs.readFileSync(path.join(p0UpdateDir, "npm", "node_modules", name, "package.json"), "utf-8"))).version);
        const p0BatchResultMessages = p0BatchEvents.filter((event) => event.type === "result").map((event) => String(event.message || ""));
        const p0GitDepDir = path.join(p0Root, "gitdep-pkg");
        fs.mkdirSync(p0GitDepDir, { recursive: true });
        fs.writeFileSync(path.join(p0GitDepDir, "package.json"), JSON.stringify({ dependencies: { "left-pad": "1.0.0" } }));
        const p0GitDepsMissingBefore = p0LocalDpm._hasMissingGitDependencies(p0GitDepDir);
        fs.mkdirSync(path.join(p0GitDepDir, "node_modules", "left-pad"), { recursive: true });
        const p0GitDepsMissingAfter = p0LocalDpm._hasMissingGitDependencies(p0GitDepDir);
        const p0ExtEvents = [];
        const p0ExtFactory = (pi) => {
          pi.on("session_start", (event) => { p0ExtEvents.push("start:" + event.reason); });
          pi.registerTool({ name: "ext_extra", label: "Extra", description: "extra", parameters: { type: "object", properties: {} }, exposure: "deferred", defaultActive: false, async execute() { return { content: [{ type: "text", text: "extra-ok" }], details: {} }; } });
        };
        const p0SessionManager = SessionManager.inMemory(process.cwd());
        p0SessionManager.appendMessage({ role: "user", content: [{ type: "text", text: "old user turn" }], timestamp: 1 });
        p0SessionManager.appendMessage({ role: "assistant", content: [{ type: "text", text: "old assistant turn" }], usage: { input: 10, output: 5, cacheRead: 0, cacheWrite: 0, totalTokens: 15, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } }, stopReason: "stop", timestamp: 2 });
        const p0Session = new AgentSession({
          cwd: process.cwd(), sessionManager: p0SessionManager, model: sdkModel,
          streamFn: makeSessionStream("COMPACTED-SUMMARY"), extensionFactories: [p0ExtFactory, createToolSearchExtension()],
          settingsManager: SettingsManager.inMemory({ compaction: { enabled: true, reserveTokens: 1, keepRecentTokens: 1 } }, {}),
          tools: ["ext_extra"],
        });
        await p0Session.bindExtensions({});
        const p0AllTools = p0Session.getAllTools();
        const p0ActiveBefore = p0Session.getActiveToolNames();
        p0Session.setActiveToolsByName(["ext_extra", "tool_search"]);
        const p0ActiveAfter = p0Session.getActiveToolNames();
        const p0CompactResult = await p0Session.compact("keep key facts");
        const p0EntriesAfter = p0SessionManager.getEntries();
        // P0 item7: durable env/env-node/images-fit/sqlite-cloudflare/testing helpers.
        const p0Item7Dir = path.join(p0Root, "item7-env");
        fs.mkdirSync(p0Item7Dir, { recursive: true });
        const p0EnvNode = new NodeExecutionEnv({ cwd: p0Item7Dir });
        const p0EnvWrite = await p0EnvNode.writeFile("a.txt", "one\ntwo\n", {});
        const p0EnvRead = await p0EnvNode.readTextFile("a.txt", {});
        const p0EnvLines = await p0EnvNode.readTextLines("a.txt", {}, {});
        const p0EnvAppend = await p0EnvNode.appendFile("a.txt", "three\n", {});
        const p0EnvInfo = await p0EnvNode.fileInfo("a.txt", {});
        const p0EnvList = await p0EnvNode.listDir(".", {});
        const p0EnvMissing = await p0EnvNode.readTextFile("nope.txt", {});
        const p0EnvBinaryWrite = await p0EnvNode.writeFile("b.bin", new Uint8Array([1, 2, 3]), {});
        const p0EnvBinary = await p0EnvNode.readBinaryFile("b.bin", {});
        const p0EnvDir = await p0EnvNode.createDir("sub/dir", { recursive: true }, {});
        const p0EnvExists = await p0EnvNode.exists("sub/dir", {});
        const p0EnvExecOut = [];
        const p0EnvExec = await p0EnvNode.exec(["/bin/echo", "hello"], { onOutput: (chunk, ctx, meta) => p0EnvExecOut.push(meta.stream + ":" + String(chunk).trim()) }, {});
        const p0EnvRemove = await p0EnvNode.remove("sub", { recursive: true, force: true }, {});
        const p0WatchEvents = [];
        const p0EnvWatch = await p0EnvNode.watch([{ path: ".", recursive: true }], (change) => p0WatchEvents.push(change), {});
        const p0EnvWatchMode = p0EnvWatch.ok ? p0EnvWatch.value.mode : "";
        if (p0EnvWatch.ok) {
          await p0EnvNode.writeFile("watched.txt", "watched", {});
          await new Promise((resolve) => setTimeout(resolve, 350));
          await p0EnvWatch.value.stop({});
        }
        const p0EnvDecoder = new durableEnv.StreamDecoder();
        const p0EnvBomText = p0EnvDecoder.end(new Uint8Array([0xEF, 0xBB, 0xBF, 0x68, 0x69]));
        const p0EnvScanner = new durableEnv.LineScanner();
        const p0EnvScan = [...p0EnvScanner.push("a\nb"), ...p0EnvScanner.flush()];
        const p0Item7FileError = new durableEnv.FileError("not_found", "missing", "x");
        const p0Item7ExecError = new durableEnv.ExecutionError("timeout", "slow");
        const p0FitBytes = new Uint8Array([1, 2, 3]);
        const p0FitProcessor = { async prepare(bytes, mimeType, limits) {
          if (mimeType === "image/gif") return undefined;
          if (mimeType === "image/jpeg") return { data: "BAUG", mimeType: "image/png", convertedFrom: "image/jpeg", resized: { from: { width: 4000, height: 2000 }, to: { width: 2000, height: 1000 } } };
          return { data: Buffer.from(bytes).toString("base64"), mimeType };
        } };
        const p0FitOmitted = await durableImagesFit.fitImage(p0FitBytes, "image/gif", { maxWidth: 2000, maxHeight: 2000, maxBytes: 100 }, p0FitProcessor);
        const p0FitFitted = await durableImagesFit.fitImage(p0FitBytes, "image/jpeg", { maxWidth: 2000, maxHeight: 2000, maxBytes: 100 }, p0FitProcessor);
        const p0FitUnchanged = await durableImagesFit.fitImages([{ type: "image", data: Buffer.from(p0FitBytes).toString("base64"), mimeType: "image/png" }], {}, p0FitProcessor);
        const p0FitChanged = await durableImagesFit.fitImages([{ type: "image", data: "AQID", mimeType: "image/jpeg" }, { type: "text", text: "t" }], {}, p0FitProcessor);
        const p0FitExtension = durableImagesFit.createFitImagesExtension(p0FitProcessor);
        // ⑤ pi-images / pi-durable images*: scaling runs in the host image code.
        const p0ImagePng16 = "iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAIAAACQkWg2AAAAFklEQVR4nGM4ISdHEmIY1TCqYfhqAADkYgQQ60fIxgAAAABJRU5ErkJggg==";
        const p0ImageBytes = new Uint8Array(Buffer.from(p0ImagePng16, "base64"));
        const p0ImageLimits = { maxWidth: 8, maxHeight: 8, maxBytes: 4 * 1024 * 1024 };
        const p0ImagePhoton = durableImages.createPhotonImages(new Uint8Array(0));
        const p0ImagePhotonPrepared = await p0ImagePhoton.prepare(p0ImageBytes, "image/png", p0ImageLimits);
        const p0ImageNodeProcessor = await durableImagesNode.createNodePhotonImages();
        const p0ImageNodePrepared = await p0ImageNodeProcessor.prepare(p0ImageBytes, "image/png", p0ImageLimits);
        const p0ImageCfPrepared = await durableImagesCloudflare.createCloudflarePhotonImages().prepare(p0ImageBytes, "image/png", p0ImageLimits);
        const p0ImagePiPrepared = await durablePiImages.createPiImages({}, {}).prepare(p0ImageBytes, "image/png", p0ImageLimits);
        const p0ImagePiNodePrepared = await (await durablePiImagesNode.createNodePiImages({ worker: false })).prepare(p0ImageBytes, "image/png", p0ImageLimits);
        const p0ImagePiCfPrepared = await durablePiImagesCloudflare.createCloudflarePiImages().prepare(p0ImageBytes, "image/png", p0ImageLimits);
        const p0ImageJobModule = await piImages.compileImages(p0ImageBytes);
        const p0ImageJob = await piImages.openImageJob(p0ImageJobModule);
        const p0ImageJobCheck = p0ImageJob.check(p0ImageBytes);
        const p0ImageJobFit = p0ImageJob.fit(p0ImageBytes, 8, 8, 1);
        p0ImageJob.shrink({ width: 4, height: 4 });
        const p0ImageJobPng = p0ImageJob.png();
        const p0ImageJobJpeg = p0ImageJob.jpeg(70);
        p0ImageJob.close();
        const p0ImageFitted = await durableImagesFit.fitImages(
          [{ type: "image", data: p0ImagePng16, mimeType: "image/png" }], p0ImageLimits, p0ImagePhoton);
        const p0ImageResizedOk = p0ImagePhotonPrepared && p0ImagePhotonPrepared.data !== p0ImagePng16 &&
          p0ImagePhotonPrepared.resized && p0ImagePhotonPrepared.resized.to.width === 8 &&
          p0ImagePhotonPrepared.resized.to.height === 8;
        const p0ImageProcessorsOk = [p0ImageNodePrepared, p0ImageCfPrepared, p0ImagePiPrepared, p0ImagePiNodePrepared, p0ImagePiCfPrepared]
          .every((prepared) => prepared && prepared.data && prepared.data !== p0ImagePng16 && prepared.resized && prepared.resized.to.width === 8);
        const p0ImageJobOk = p0ImageJobCheck && p0ImageJobCheck.width === 16 && p0ImageJobCheck.height === 16 &&
          p0ImageJobFit && p0ImageJobFit.width === 8 && p0ImageJobFit.height === 8 &&
          p0ImageJobPng instanceof Uint8Array && p0ImageJobPng.length > 0 &&
          p0ImageJobJpeg instanceof Uint8Array && p0ImageJobJpeg.length > 0 &&
          p0ImageJobPng.length !== p0ImageBytes.length;
        const p0ImageFitOk = p0ImageFitted && p0ImageFitted.kind === "fitted" &&
          p0ImageFitted.content[0] && p0ImageFitted.content[0].data !== p0ImagePng16 && p0ImageFitted.notes.length > 0;
        // X1: `createModels()` streams through the host model runtime.
        const p0Registry = aiModels.createModels();
        const p0RegistryModel = { id: "missing", provider: "missing", api: "openai-completions" };
        const p0RegistryContext = { messages: [{ role: "user", content: [{ type: "text", text: "hi" }] }] };
        const p0RegistryMessage = await p0Registry.streamSimple(p0RegistryModel, p0RegistryContext, {}).result();
        const p0RegistryComplete = await p0Registry.complete(p0RegistryModel, p0RegistryContext, {});
        const p0RegistryOk = p0RegistryMessage && p0RegistryMessage.role === "assistant" &&
          contentText(p0RegistryMessage.content) === "bridge-reply" &&
          p0RegistryComplete && p0RegistryComplete.role === "assistant" &&
          contentText(p0RegistryComplete.content) === "bridge-reply";
        // X2: Bedrock legacy module and lazy classifier APIs delegate to the host.
        const p0Bedrock = bedrockLegacyModule.bedrockProvider();
        const p0LlamaClassifier = llamaClassifyLazyModule.llamaCppClassifyApi();
        const p0TypesafeClassifier = typesafeClassifyLazyModule.typesafeSystemOneApi();
        const p0LlamaAnswer = await p0LlamaClassifier.classify({ id: "x", provider: "missing", api: "llama-cpp-classify" }, { messages: [] }, {});
        const p0BedrockOk = !!(p0Bedrock && p0Bedrock.id === "amazon-bedrock" && Array.isArray(p0Bedrock.models) &&
          p0Bedrock.models.length > 0 && p0Bedrock.api && typeof p0Bedrock.api.streamSimple === "function");
        const p0ClassifyOk = typeof p0LlamaClassifier.classify === "function" &&
          typeof p0TypesafeClassifier.classify === "function" &&
          p0LlamaAnswer && typeof p0LlamaAnswer === "object" && typeof p0LlamaAnswer.stopReason === "string";
        // X3: generated `providers/<id>.models` catalogs.
        const p0GroqModels = groqProviderModels.GROQ_MODELS || {};
        const p0GroqIds = Object.keys(p0GroqModels);
        // pi-agent-core `streamSimple()` delegates to the host model runtime too.
        const p0AgentCoreMessage = await agentCoreStreamSimple(p0RegistryModel, p0RegistryContext, {}).result();
        const p0AgentCoreOk = p0AgentCoreMessage && p0AgentCoreMessage.role === "assistant" &&
          contentText(p0AgentCoreMessage.content) === "bridge-reply";
        const p0ModelsOk = p0GroqIds.length > 0 &&
          p0GroqIds.every((id) => p0GroqModels[id] && p0GroqModels[id].provider === "groq" &&
            (p0GroqModels[id].type || "chat") === "chat") &&
          Object.keys(anthropicProviderModels.ANTHROPIC_MODELS || {}).length > 0 &&
          Object.keys(radiusProviderModels.RADIUS_MODELS || {}).length === 41 &&
          Object.keys(radiusProviderModels.RADIUS_IMAGE_MODELS || {}).length === 11 &&
          Object.keys(radiusProviderModels.RADIUS_CLASSIFIER_MODELS || {}).length === 8;
        const p0CfNative = new DatabaseSync(":memory:");
        const p0CfCursor = (rows) => { let idx = 0; return { next() { return idx < rows.length ? { done: false, value: rows[idx++] } : { done: true, value: undefined }; }, toArray() { return rows.slice(idx); } }; };
        const p0CfWrap = {
          sql: { exec(sql, ...params) {
            const text = String(sql);
            const query = /^\s*(SELECT|WITH|PRAGMA)\b/i.test(text);
            if (query) {
              const stmt = p0CfNative.prepare(text);
              const rows = params.length ? stmt.all(...params) : stmt.all();
              return p0CfCursor(Array.from(rows));
            }
            if (params.length) p0CfNative.prepare(text).run(...params); else p0CfNative.exec(text);
            return p0CfCursor([]);
          } },
          async transaction(callback) { p0CfNative.exec("BEGIN"); try { const res = await callback(); p0CfNative.exec("COMMIT"); return res; } catch (err) { try { p0CfNative.exec("ROLLBACK"); } catch (_) {} throw err; } },
        };
        const p0CfStorage = await openDurableObjectSqliteStorage(p0CfWrap, { prefix: "p0_cf", closeDb: false });
        await p0CfStorage.write("cfk", { v: 11 });
        const p0CfRead = await p0CfStorage.read("cfk");
        const p0CfDocRev = await p0CfStorage.putDocument(1, "doc1", { count: 4 });
        const p0CfDoc = await p0CfStorage.getDocument(1, "doc1");
        const p0CfAsync = new DurableObjectSqliteDatabase(p0CfWrap);
        await p0CfAsync.exec("CREATE TABLE IF NOT EXISTS p0_cf_async (id INTEGER PRIMARY KEY, name TEXT)");
        await p0CfAsync.run("INSERT INTO p0_cf_async (name) VALUES (?)", "n1");
        const p0CfRunCount = await p0CfAsync.runCounted("UPDATE p0_cf_async SET name = ? WHERE id = ?", "n2", 1);
        const p0CfRow = await p0CfAsync.get("SELECT name FROM p0_cf_async WHERE id = ?", 1);
        const p0CfAll = await p0CfAsync.all("SELECT name FROM p0_cf_async");
        const p0CfTx = await p0CfAsync.transaction(async (tx) => { await tx.run("INSERT INTO p0_cf_async (name) VALUES (?)", "tx"); const row = await tx.get("SELECT COUNT(*) AS count FROM p0_cf_async"); return row.count; });
        await p0CfAsync.close();
        let p0CfClosed = false;
        try { await p0CfAsync.get("SELECT 1"); } catch (err) { p0CfClosed = String(err && err.message || err).includes("closed"); }
        p0CfNative.close();
        const p0ReloadEvents = [];
        const p0ReloadFactory = (pi) => {
          pi.on("session_start", (event) => { p0ReloadEvents.push("start:" + event.reason); });
          pi.on("session_shutdown", (event) => { p0ReloadEvents.push("shutdown:" + event.reason); });
        };
        const p0ReloadSession = new AgentSession({
          cwd: process.cwd(), sessionManager: SessionManager.inMemory(process.cwd()), model: sdkModel,
          streamFn: makeSessionStream("RELOAD-SUMMARY"), extensionFactories: [p0ReloadFactory],
          settingsManager: SettingsManager.inMemory({}, {}), tools: [],
        });
        await p0ReloadSession.bindExtensions({ mode: "print", uiContext: {}, commandContextActions: {} });
        const p0ReloadBound = p0ReloadSession.extensionsBound === true && !!p0ReloadSession.extensionBindings && p0ReloadSession.extensionBindings.mode === "print";
        await p0ReloadSession.reload();
        const p0ReloadOk = p0ReloadBound && p0ReloadEvents.join("|") === "start:startup|shutdown:reload|start:reload";
        const p0Acp = new CombinedAutocompleteProvider([{ name: "help", description: "help" }], process.cwd());
        const p0AcpOk = typeof p0Acp.getSuggestions === "function" && typeof p0Acp.applyCompletion === "function";
        const p0SchemaObj = piSchema.obj({ name: piSchema.str(), age: piSchema.opt(piSchema.int()) });
        const p0SchemaValidator = piSchema.compile(p0SchemaObj);
        const p0SchemaOk = p0SchemaValidator.Check({ name: "a" }) === true && p0SchemaValidator.Check({ age: 1 }) === false && p0SchemaValidator.Check({ name: "a", age: 2 }) === true && piSchemaFormats.formats.email("a@b.co") === true && piSchemaFormats.formats.email("bad") === false;
        const p0TelCtx = new piTelemetry.InMemoryTelemetryContext();
        const p0TelResult = await p0TelCtx.startSpan({ name: "op", attributes: { a: 1 } }, (span) => { span.addEvent("ev", { x: 2 }); span.setStatus({ status: "ok" }); return 5; });
        const p0TelOk = p0TelResult === 5 && p0TelCtx.spans.length === 1 && piTelemetry.defineTelemetrySchema({ version: 1, spans: {} }).version === 1 && typeof piTelemetry.telemetryNow() === "number" && piTelemetryRender.renderTrace(p0TelCtx.spans).includes("op");
        const p0McpPair = mcpTesting.createInMemoryTransportPair();
        let p0McpPairGot = null;
        p0McpPair.client.onMessage((message) => { p0McpPairGot = message; });
        await p0McpPair.server.send({ hello: 1 });
        const p0Mcp8Ok = typeof mcpPkg.McpClient === "function" && typeof mcpPkg.McpError === "function" && mcpPkg.STATELESS_PROTOCOL_VERSION === "2026-07-28" && mcpPkg.LATEST_PROTOCOL_VERSION === "2025-11-25" && !!mcpConfigSchema.mcpOAuthProperties && typeof mcpOauth.startMcpSignIn === "function" && !!p0McpPairGot && p0McpPairGot.hello === 1;
        const p0Exp = (actual, message) => ({
          toBeTruthy() { if (!actual) throw new Error(message || "expected truthy"); },
          toBe(expected) { if (actual !== expected) throw new Error("expected " + expected + " got " + actual); },
          toEqual(expected) { if (JSON.stringify(actual) !== JSON.stringify(expected)) throw new Error("expected equal"); },
          toMatchObject(expected) { for (const key of Object.keys(expected)) if (JSON.stringify(actual && actual[key]) !== JSON.stringify(expected[key])) throw new Error("expected match"); },
          toBeGreaterThan(expected) { if (!(actual > expected)) throw new Error("expected greater"); },
          get rejects() { return { async toThrow(part) { let threw = false; try { await actual(); } catch (err) { threw = true; if (part !== undefined && !String(err && err.message || err).includes(part)) throw new Error("wrong rejection"); } if (!threw) throw new Error("expected rejection"); } }; },
        });
        const p0Assertions = durableTesting.createExpectAssertions(p0Exp);
        p0Assertions.ok(true); p0Assertions.strictEqual(2, 2); p0Assertions.deepEqual({ a: 1 }, { a: 1 }); p0Assertions.partialDeepEqual({ a: 1, b: 2 }, { a: 1 }); p0Assertions.greaterThan(3, 2);
        let p0AssertRejects = false;
        try { await p0Assertions.rejects(async () => { throw new Error("boom"); }, "boom"); p0AssertRejects = true; } catch (_) {}
        let p0CommitStored;
        try { p0CommitStored = await durableTesting.commitWrites({ async commit(batches, cb) { cb(0, 5); return { kind: "stored" }; } }, [{ type: "conversation", value: { id: 1 } }], {}); } catch (_) {}
        let p0CommitRefused = false;
        try { await durableTesting.commitWrites({ async commit() { return { kind: "refused", refused: new Error("dup") }; } }, [], {}); } catch (err) { p0CommitRefused = String(err && err.message || err) === "dup"; }
        const p0ConfCases = durableTesting.createStorageConformance({ assertions: p0Assertions, withStorage: async () => {} });
        const p0EnvConfCases = durableTesting.createEnvConformance({ assertions: p0Assertions, withEnv: async () => {} });
        let p0RegCount = 0;
        durableTesting.registerStorageConformance({ describe(name, fn) { fn(); }, it() { p0RegCount++; }, expect: p0Exp }, "test", async () => {});
        let p0RegEnvCount = 0;
        durableTesting.registerEnvConformance({ describe(name, fn) { fn(); }, it() { p0RegEnvCount++; }, expect: p0Exp }, "test", async () => {});
        fs.rmSync(p0Root, { recursive: true, force: true });
        // P1 extension runtime/loader/runner/model resolver/AgentSessionRuntime/diff/mime.
        const p1Root = path.join(process.cwd(), "p1-sdk-test");
        fs.rmSync(p1Root, { recursive: true, force: true });
        const p1LocalDir = path.join(p1Root, ".pi", "extensions", "local-ext");
        fs.mkdirSync(p1LocalDir, { recursive: true });
        const p1ExtPath = path.join(p1LocalDir, "index.js");
        fs.writeFileSync(p1ExtPath, [
          "export default function (pi) {",
          "  pi.registerFlag('p1-flag', { type: 'string', default: 'fv' });",
          "  pi.on('session_before_switch', () => ({ cancel: true }));",
          "  pi.on('before_agent_start', () => ({ systemPrompt: 'p1-override', message: { role: 'user', content: [{ type: 'text', text: 'injected' }] } }));",
          "  pi.registerTool({ name: 'p1_tool', label: 'P1', description: 'p1 tool', parameters: { type: 'object', properties: { x: { type: 'string' } } }, async execute(id, p) { return { content: [{ type: 'text', text: 'p1:' + (p && p.x) }], details: { ok: true } }; } });",
          "  pi.registerCommand('p1cmd', { description: 'p1 cmd', async handler() { return 'p1cmd-ok'; } });",
          "}",
        ].join("\n"));
        let p1Load, p1LoadError = "";
        try { p1Load = await loadExtensions([p1ExtPath], p1Root); } catch (e) { p1LoadError = String(e && e.stack || e); }
        const p1Disc = await discoverAndLoadExtensions([], p1Root, path.join(p1Root, "agent"));
        const p1Rt = createExtensionRuntime();
        const p1FlagMap = p1Rt.flagValues instanceof Map;
        let p1Stale = "";
        try { p1Rt.invalidate("stale-msg"); p1Rt.assertActive(); } catch (e) { p1Stale = String(e && e.message || e); }
        const p1SessionMgr = SessionManager.inMemory(p1Root);
        const p1ModelRuntime = new ModelRuntime({});
        p1ModelRuntime.registerProvider("alpha", { models: [
          { id: "a1", name: "Alpha One", contextWindow: 1000, maxTokens: 100, reasoning: false },
          { id: "a2", name: "Alpha Two", contextWindow: 2000, maxTokens: 200, reasoning: true },
        ], baseUrl: "http://example.invalid", apiKey: "k" });
        const p1Registry = new ModelRegistry(p1ModelRuntime);
        const p1Cli = resolveCliModel({ cliModel: "alpha/a1:high", modelRuntime: p1ModelRuntime });
        const p1CliMissing = resolveCliModel({ cliModel: "alpha/unknown", modelRuntime: p1ModelRuntime });
        const p1Scope = await resolveModelScopeWithDiagnostics(["alpha/*:low", "alpha/a1"], p1ModelRuntime);
        const p1Runner = new ExtensionRunner(p1Load && p1Load.extensions || [], p1Load && p1Load.runtime || createExtensionRuntime(), p1Root, p1SessionMgr, p1Registry);
        p1Runner.bindCore({
          sendMessage() {}, sendUserMessage() {}, appendEntry() {}, appendUsage() {},
          setSessionName() {}, getSessionName() { return "p1sess"; }, setLabel() {},
          getActiveTools() { return ["p1_tool"]; }, getAllTools() { return []; }, getSettings() { return {}; },
          setActiveTools() {}, refreshTools() {}, getCommands() { return []; },
          setModel() { return Promise.resolve(); }, getThinkingLevel() { return "off"; }, setThinkingLevel() {},
        }, {
          getModel() { return sdkModel; }, getScopedModels() { return []; }, isIdle() { return true; },
          isProjectTrusted() { return true; }, getSignal() { return undefined; }, abort() {},
          hasPendingMessages() { return false; }, shutdown() {}, getContextUsage() { return undefined; },
          compact() {}, getSystemPrompt() { return "p1sys"; }, getCallableTools() { return []; },
        });
        const p1Ctx = p1Runner.createContext();
        const p1CtxCwd = p1Ctx.cwd;
        const p1CtxSys = p1Ctx.getSystemPrompt();
        const p1ToolCtx = p1Runner.createToolContext("tc1", undefined);
        const p1ToolCtxModelId = p1ToolCtx.model && p1ToolCtx.model.id;
        const p1Wrapped = wrapRegisteredTools(p1Runner.getAllRegisteredTools(), p1Runner);
        const p1ToolRes = p1Wrapped.length ? await p1Wrapped[0].execute("tc1", { x: "y" }) : null;
        const p1Before = await p1Runner.emitBeforeAgentStart({ prompt: "hi" }, { cwd: p1Root });
        const p1BeforeSwitch = await p1Runner.emit({ type: "session_before_switch", reason: "new" });
        const p1Cmd = p1Runner.getCommand("p1cmd");
        const p1CmdResult = p1Cmd ? await p1Cmd.handler("", p1Runner.createCommandContext()) : "";
        p1Runner.setFlagValue("p1-flag", "vv");
        const p1FlagValue = p1Runner.getFlagValues().get("p1-flag");
        const p1Events = [];
        p1Runner.onError((e) => p1Events.push(e.event || "err"));
        p1Runner.invalidate("runner-stale");
        let p1RunnerStale = "";
        try { p1Runner.getActiveTools(); } catch (e) { p1RunnerStale = String(e && e.message || e); }
        const p1Diff = generateDiffString("a\nb\nc\nd\ne", "a\nb\nX\nd\ne", 1);
        const p1Patch = generateUnifiedPatch("f.txt", "a\nb\n", "a\nX\n", 1);
        const p1PngPath = path.join(p1Root, "sniff.png");
        fs.writeFileSync(p1PngPath, Buffer.from(pngB64, "base64"));
        const p1MimePng = await detectSupportedImageMimeTypeFromFile(p1PngPath);
        const p1MimeJpeg = detectSupportedImageMimeType(new Uint8Array([0xff, 0xd8, 0xff, 0xe0, 0x00]));
        const p1MimeText = detectSupportedImageMimeType(new Uint8Array([0x61, 0x62, 0x63]));
        let p1RuntimeFactoryCalls = 0;
        const p1CreateRuntime = async ({ cwd, agentDir, sessionManager }) => {
          p1RuntimeFactoryCalls++;
          const services = await createAgentSessionServices({ cwd, agentDir, settingsManager: SettingsManager.inMemory({}, { projectTrusted: false }), modelRuntime: new ModelRuntime({}) });
          const created = await createAgentSessionFromServices({ services, sessionManager, model: sdkModel, customTools: [sdkTool], tools: ["sdk_tool"] });
          return Object.assign({}, created, { services, diagnostics: services.diagnostics });
        };
        const p1SvcSessionMgr = SessionManager.create(p1Root, path.join(p1Root, "sessions"));
        p1SvcSessionMgr.appendMessage({ role: "user", content: [{ type: "text", text: "before runtime" }], timestamp: 1 });
        p1SvcSessionMgr.flush();
        const p1FirstSessionId = p1SvcSessionMgr.getSessionId();
        const p1SessionRuntime = await createAgentSessionRuntime(p1CreateRuntime, { cwd: p1Root, agentDir: path.join(p1Root, "agent"), sessionManager: p1SvcSessionMgr });
        const p1NewRes = await p1SessionRuntime.newSession();
        const p1NewSessionId = p1SessionRuntime.session.sessionId;
        const p1ServicesCwd = p1SessionRuntime.services.cwd === p1Root;
        const p1OtherMgr = SessionManager.create(p1Root, path.join(p1Root, "sessions"));
        p1OtherMgr.appendMessage({ role: "user", content: [{ type: "text", text: "other session" }], timestamp: 2 });
        p1OtherMgr.flush();
        const p1SwitchRes = await p1SessionRuntime.switchSession(p1OtherMgr.getSessionFile());
        const p1SwitchedMsgs = p1SessionRuntime.session.messages.length;
        await p1SessionRuntime.session.sessionManager.appendMessage({ role: "user", content: [{ type: "text", text: "fork me" }], timestamp: 3 });
        const p1LastEntry = p1SessionRuntime.session.sessionManager.getEntries().slice(-1)[0];
        const p1ForkRes = await p1SessionRuntime.fork(p1LastEntry.id, { position: "at" });
        const p1Diagnostics = p1SessionRuntime.takeUnreportedDiagnostics();
        const p1SecondDiagnostics = p1SessionRuntime.takeUnreportedDiagnostics();
        await p1SessionRuntime.dispose();
        fs.rmSync(p1Root, { recursive: true, force: true });
        out.p1 = [
          (p1Load && p1Load.errors[0] && p1Load.errors[0].error) || p1LoadError, p1Load && p1Load.errors.length, p1Load && p1Load.extensions.length,
          p1Disc && p1Disc.extensions.length, p1FlagMap, p1Stale,
          p1Registry.getAll().length, p1Registry.find("alpha", "a1") && p1Registry.find("alpha", "a1").id,
          p1Cli.model && p1Cli.model.id, p1Cli.thinkingLevel, p1Cli.model && p1Cli.model.reasoning,
          p1CliMissing.model && p1CliMissing.model.id, !!p1CliMissing.warning,
          p1Scope.scopedModels.length, p1Scope.scopedModels[0] && p1Scope.scopedModels[0].thinkingLevel,
          p1Runner.hasHandlers("session_before_switch"), p1Runner.hasHandlers("nope"),
          p1CtxCwd === p1Root, p1CtxSys, p1ToolCtxModelId,
          p1Wrapped.length, p1ToolRes && contentText(p1ToolRes.content),
          p1Before.messages.length, p1Before.systemPromptOptions.forceSystemPrompt,
          p1BeforeSwitch && p1BeforeSwitch.cancel, p1Cmd && p1Cmd.invocationName, p1CmdResult,
          p1FlagValue, p1RunnerStale,
          p1Diff.firstChangedLine, p1Diff.diff.includes("+3 X") && p1Diff.diff.includes(" 2 b"),
          p1Patch.includes("--- f.txt") && p1Patch.includes("+++ f.txt") && p1Patch.includes("@@ -1,2 +1,2 @@") && p1Patch.includes("-b") && p1Patch.includes("+X"),
          p1MimePng, p1MimeJpeg, p1MimeText,
          p1RuntimeFactoryCalls >= 3, p1FirstSessionId !== p1NewSessionId,
          p1NewRes && p1NewRes.cancelled === false, p1ServicesCwd,
          p1SwitchRes && p1SwitchRes.cancelled === false, p1SwitchedMsgs,
          p1ForkRes && p1ForkRes.cancelled === false,
          Array.isArray(p1Diagnostics) && Array.isArray(p1SecondDiagnostics),
        ];
        const fauxProviderHandle = aiProvidersFaux.createFauxProvider();
        const fauxModel = fauxProviderHandle.getModel();
        fauxProviderHandle.setResponses([
          aiProvidersFaux.fauxAssistantMessage([
            aiProvidersFaux.fauxThinking("think"),
            aiProvidersFaux.fauxText("hello"),
            aiProvidersFaux.fauxToolCall("tool", { a: 1 }, { id: "call1" }),
          ]),
        ]);
        const fauxStream = fauxProviderHandle.stream(
          fauxModel,
          { messages: [{ role: "user", content: [{ type: "text", text: "hi" }], timestamp: 1 }] },
          {},
        );
        const fauxEventTypes = [];
        let fauxTextAcc = "";
        let fauxToolArgs = null;
        for await (const event of fauxStream) {
          fauxEventTypes.push(event.type);
          if (event.type === "text_delta") fauxTextAcc += event.delta;
          if (event.type === "toolcall_end") fauxToolArgs = event.toolCall && event.toolCall.arguments;
        }
        const fauxResult = await fauxStream.result();
        const fauxCore = aiProvidersFaux.createFauxCore();
        fauxCore.setResponses([aiProvidersFaux.fauxAssistantMessage("core")]);
        const fauxCoreCount = fauxCore.getPendingResponseCount();
        const fauxProviderDirect = aiProvidersFaux.fauxProvider();
        const fauxCompatShapes = aiCompat.anthropicMessagesApi();
        const fauxChecksOk =
          !!fauxModel && fauxProviderHandle.id === "faux" && typeof fauxProviderHandle.streamSimple === "function" &&
          fauxEventTypes.includes("thinking_start") && fauxEventTypes.includes("thinking_delta") && fauxEventTypes.includes("thinking_end") &&
          fauxEventTypes.includes("text_start") && fauxEventTypes.includes("text_delta") && fauxEventTypes.includes("text_end") &&
          fauxEventTypes.includes("toolcall_start") && fauxEventTypes.includes("toolcall_delta") && fauxEventTypes.includes("toolcall_end") &&
          fauxEventTypes.includes("done") && fauxTextAcc === "hello" && !!fauxToolArgs && fauxToolArgs.a === 1 &&
          !!fauxResult && fauxResult.stopReason === "stop" && fauxResult.content.length === 3 &&
          fauxResult.content[0].thinking === "think" && fauxResult.content[1].text === "hello" &&
          fauxResult.content[2].name === "tool" && fauxResult.content[2].id === "call1" &&
          fauxCoreCount === 1 && typeof fauxCore.stream === "function" && typeof fauxCore.fetchDeferred === "function" &&
          typeof fauxCore.cancelDeferred === "function" && !!fauxProviderDirect.provider && fauxProviderDirect.provider.id === "faux" &&
          typeof aiProvidersFaux.createFauxCore === "function" && typeof fauxCompatShapes.stream === "function" &&
          typeof fauxCompatShapes.streamSimple === "function";
        const apiChecksOk =
          typeof aiApiBedrock.stream === "function" && typeof aiApiBedrock.streamSimple === "function" &&
          typeof aiApiGoogleInteractions.stream === "function" && typeof aiApiCloudflareSystemOne.classify === "function" &&
          typeof aiApiOpenAIDecisions.classify === "function" && typeof aiApiPiDecision.classify === "function" &&
          typeof aiApiTypesafeSystemOneReal.classify === "function" &&
          typeof aiApiOpenRouterChatImages.generateImages === "function" && typeof aiApiOpenRouterImages.generateImages === "function" &&
          typeof aiApiPiImage.generateImages === "function" &&
          aiApiLlamaClassifyReal.llamaServerRoot("http://localhost:8080/v1/") === "http://localhost:8080" &&
          aiApiLlamaClassifyReal.labelProbabilities([0, 0], 1).length === 2 &&
          typeof aiApiLlamaClassifyReal.renderQuestion === "function" && typeof aiApiLlamaClassifyReal.peakConfidence === "function" &&
          typeof aiApiLlamaClassifyReal.answerFromProbabilities === "function" && typeof aiApiLlamaClassifyReal.classify === "function" &&
          aiApiAzureOpenAIConfig.resolveDeploymentName({ id: "m" }, { azureDeploymentName: "dep" }) === "dep" &&
          aiApiClassifierShared.isRecord({}) === true && aiApiClassifierShared.requiredNumber("L", 1, "x") === 1 &&
          aiApiCloudflare.CLOUDFLARE_WORKERS_AI_BASE_URL.includes("accounts") &&
          typeof aiApiCloudflareBinding.createAiBindingFetch({ fetch: async () => ({ ok: true }) }) === "function" &&
          aiApiCopilotHeaders.inferCopilotInitiator([]) === "user" && aiApiGoogleModelId.getGeminiMajorVersion("gemini-3.1-pro") === 3 &&
          aiApiGoogleInteractionsErrors.classifyGoogleInteractionsError({ status: 401, headers: { get: () => null }, body: "{}", modelId: "m" }).final === false &&
          typeof aiApiGoogleShared.convertMessages === "function" && typeof aiApiGoogleShared.convertTools === "function" &&
          aiApiGoogleShared.mapToolChoice("any") === "ANY" && aiApiGoogleShared.mapStopReason("STOP") === "stop" &&
          aiApiGoogleShared.requiresToolCallId({ id: "gemini-3-pro" }) === true &&
          aiApiJsonRequest.isRecord([]) === false && typeof aiApiJsonRequest.postJsonRequest === "function" && typeof aiApiJsonRequest.parsePiUsage === "function" &&
          aiApiOpenAICompletionsReasoning.decodeThinkingSignature("reasoning_content").field === "reasoning_content" &&
          aiApiOpenRouterImagesShared.parseDataUrl("data:image/png;base64,AAAA").mimeType === "image/png" &&
          aiApiStrictToolRejections.strictToolRejectionReason("The compiled grammar is too large") === "strict_tool_limits_exceeded" &&
          typeof aiApiSystemOneShared.classifySystemOne === "function" &&
          typeof aiApiTransformMessages.transformMessages === "function" && typeof aiApiTransformMessages.splitErrorToolResultImages === "function";
        const lazyChecksOk =
          typeof aiApiAnthropicMessagesLazy.anthropicMessagesApi().stream === "function" &&
          typeof aiApiAzureResponsesLazy.azureOpenAIResponsesApi().streamSimple === "function" &&
          typeof aiApiBedrockLazy.bedrockConverseStreamApi().stream === "function" && typeof aiApiBedrockLazy.setBedrockProviderModule === "function" &&
          typeof aiApiCloudflareSystemOneLazy.cloudflareWorkersAISystemOneApi().classify === "function" &&
          typeof aiApiGoogleGenerativeLazy.googleGenerativeAIApi().stream === "function" &&
          typeof aiApiGoogleInteractionsLazy.googleInteractionsApi().stream === "function" &&
          typeof aiApiGoogleVertexLazy.googleVertexApi().stream === "function" &&
          typeof aiApiMistralLazy.mistralConversationsApi().stream === "function" &&
          typeof aiApiOpenAICodexLazy.openAICodexResponsesApi().stream === "function" &&
          typeof aiApiOpenAICompletionsLazy.openAICompletionsApi().stream === "function" &&
          typeof aiApiOpenAIDecisionsLazy.openAIDecisionsApi().classify === "function" &&
          typeof aiApiOpenAIResponsesLazy.openAIResponsesApi().stream === "function" &&
          typeof aiApiOpenRouterChatImagesLazy.openrouterChatImagesApi().generateImages === "function" &&
          typeof aiApiOpenRouterImagesLazy.openrouterImagesApi().generateImages === "function" &&
          typeof aiApiPiDecisionLazy.piDecisionApi().classify === "function" &&
          typeof aiApiPiImageLazy.piImageApi().generateImages === "function" &&
          typeof aiApiPiMessagesLazy.piMessagesApi().stream === "function";
        out.p0_extra = [
          p0DurableDoc && p0DurableDoc.count === 3,
          p0DurableReader && p0DurableRead && p0DurableRead.count === 3,
          p0Configured && p0Configured.docs && p0Configured.docs.extra && p0Configured.docs.extra.ok === true && p0Configured.docs.notes.count === 3,
          p0TranscriptPage.entries.length === 1 && p0TranscriptPage.nextCursor === "1" && p0TranscriptPage2.entries.length === 1 && p0TranscriptPage2.entries[0].id === "e2" && p0TranscriptPage2.nextCursor === null,
          p0SignalValue === 42 && p0Signal2.signals.length === 1,
          p0UserSettings.packages && p0UserSettings.packages[0] === "npm:demo-pkg",
          p0PkgTrustError.includes("not trusted"),
          p0ProjectSettings.packages && p0ProjectSettings.packages[0] === "packages/localpkg",
          p0LocalResolved.extensions.length === 1 && p0LocalResolved.extensions[0].path.endsWith("index.js"),
          p0MissingSkipped.installFailures.length === 1,
          p0MissingError.includes("Package is not installed"),
          p0Updates.length === 1 && p0Updates[0].type === "npm" && p0Updates[0].displayName === "updatable",
          p0McpTools.includes("list_mcp_resources") && p0McpTools.includes("list_mcp_resource_templates") && p0McpTools.includes("read_mcp_resource"),
          p0McpStatus.includes("testsrv"),
          p0SqliteRun && p0SqliteRun.changes === 1 && p0SqliteRun.lastInsertRowid === 1 && p0SqliteRow && p0SqliteRow.id === 1 && p0SqliteRow.name === "alice" && p0SqliteAll.length === 1,
          p0SqliteNamed && p0SqliteNamed.n === "named",
          p0SqliteBlob && p0SqliteBlob.b && p0SqliteBlob.b.length === 3 && p0SqliteBlob.b[0] === 1 && p0SqliteBlob.b[1] === 2 && p0SqliteBlob.b[2] === 3,
          typeof StatementSync === "function" && p0SqliteClosedError.includes("database is not open"),
          p0SqliteRead && p0SqliteRead.v === 7 && p0SqliteRead2 && p0SqliteRead2.v === 7,
          p0SqliteMeta && p0SqliteMeta.ok === true && p0SqliteMeta2 && p0SqliteMeta2.ok === true,
          p0SqliteDocRev === 1 && p0SqliteDocRead && p0SqliteDocRead.count === 9 && p0SqliteReopenDoc && p0SqliteReopenDoc.count === 9,
          p0SqliteHarnessDoc && p0SqliteHarnessDoc.count === 12,
          CURRENT_SQLITE_SCHEMA_VERSION === 3 && p0SqliteSchemaVersion && p0SqliteSchemaVersion.version === 3,
          p0SqliteDocCount && p0SqliteDocCount.count === 1,
          !!(p0SqliteCoreCommit && p0SqliteCoreCommit.kind === "stored"),
          !!(p0SqliteCoreConvReopen && p0SqliteCoreConvReopen.id === p0SqliteCoreConv),
          !!(p0SqliteCoreEntryReopen && p0SqliteCoreEntryReopen.entry && p0SqliteCoreEntryReopen.entry.id === p0SqliteCoreEntry && Number(p0SqliteCoreEntryReopen.commitSeq) >= 1),
          !!(p0SqliteCoreConvRow && p0SqliteCoreConvRow.count === 1 && p0SqliteCoreEntryRow && p0SqliteCoreEntryRow.count === 1 && p0SqliteCoreIdRow && p0SqliteCoreIdRow.count >= 3),
          !!(p0IdxCoreConvRead && p0IdxCoreConvRead.id === p0IdxCoreConv && p0IdxCoreEntryRead && p0IdxCoreEntryRead.entry && p0IdxCoreEntryRead.entry.id === p0IdxCoreEntry && p0IdxCoreBucket && Array.isArray(p0IdxCoreBucket.conversations) && p0IdxCoreBucket.conversations.length === 1 && Array.isArray(p0IdxCoreBucket.entries) && p0IdxCoreBucket.entries.length === 1),
          p0SqliteTables.includes("pi_test_durable_schema") && p0SqliteTables.includes("pi_test_durable_kv") && p0SqliteTables.includes("pi_test_durable_documents") && p0SqliteTables.includes("pi_test_durable_document_revisions") && p0SqliteTables.includes("pi_test_durable_tasks"),
          p0SqlitePrefixError.includes("Invalid SQLite prefix"),
          p0MemRead && p0MemRead.v === 3 && p0MemDoc && p0MemDoc.count === 4 && p0MemRev === 1 && p0JsonlTypes,
          p0JsonlRead && p0JsonlRead.v === 5 && p0JsonlRead2 && p0JsonlRead2.v === 5,
          p0JsonlMeta && p0JsonlMeta.ok === true && p0JsonlDoc && p0JsonlDoc.count === 6,
          p0JsonlCorruptionError.includes("Invalid JSONL record"),
          !!(p0IdxRead && p0IdxRead.v === 9 && p0IdxAfterDelete === undefined),
          p0StoreRead && p0StoreRead.v === 10 && p0StoreCommit && p0StoreCommit.kind === "stored" && p0StoreConv && p0StoreConv.id === p0StoreCoreId,
          p0CoreConv.kind === "stored" && p0CoreConv.stored === 1 && p0CoreEntry && p0CoreEntry.entry.data.text === "hi" && p0CoreEntries.items.length === 1,
          !!p0CoreDocRec && p0CoreDoc && p0CoreDoc.value.count === 1 && p0CoreRefused.kind === "refused" && p0CoreRefused.stored === 0,
          p0QuickDone.state.outcome.status === "completed" && p0QuickDone.state.outcome.result === 5 && p0QuickDoc && p0QuickDoc.count === 1,
          p0SleepMid && p0SleepMid.state.status === "sleeping" && p0SignalFirst === "delivered" && p0SignalSecond === "duplicate" && p0SleepDone.state.outcome.status === "completed" && p0SleepDone.state.outcome.result && p0SleepDone.state.outcome.result.ok === 3,
          p0AbortMarked === "marked" && p0AbortDone.state.outcome.status === "aborted",
          p0WaitChildDone.state.outcome.status === "completed" && p0WaitParentDone.state.outcome.status === "completed" && p0WaitParentDone.state.outcome.result === "completed",
          !!p0TaskSnapshot.tasks && Object.keys(p0TaskSnapshot.tasks).length >= 5 && p0TaskGraph.nodes.length === Object.keys(p0TaskSnapshot.tasks).length && !!p0RegistrySnap.quick && !!p0RegistrySnap.waiter,
          !!p0SignalObj && p0SignalObj.signal === "pi.submission-settled" && p0SignalObj.key === "x" && !!p0TaskHarness && !!p0SleepDef.definition && !!p0SleepDef.phases,
          p0BuiltinResolved.extensions.length === 1 && p0BuiltinResolved.extensions[0].path === "builtin:echo" && p0BuiltinResolved.extensions[0].metadata.source === "builtin" && p0BuiltinResolved.extensions[0].metadata.scope === "user" && p0BuiltinResolved.extensions[0].metadata.origin === "top-level",
          p0TemporaryResolved.extensions.length === 1 && p0TemporaryResolved.extensions[0].path.endsWith("index.js") && p0TemporaryResolved.extensions[0].metadata.scope === "temporary",
          p0AutoloadDelta.extensions.length === 1 && p0AutoloadDelta.extensions[0].path.endsWith("index.js"),
          p0OfflineEnabled && p0OfflineResolved.extensions.length === 1 && p0OfflineResolved.installFailures.length === 0 && !p0OfflineRunCalled,
          p0NoMatchError.includes("No matching package found for github.com/example/no-such-pkg") && p0NoMatchError.includes("Did you mean https://github.com/example/no-such-pkg"),
          p0BatchInstallCalls.length === 1 && p0BatchInstallCalls[0].length === 2 && p0BatchVersions[0] === "2.0.0" && p0BatchVersions[1] === "2.0.0" && p0BatchResultMessages.length === 2 && p0BatchResultMessages.every((message) => message.includes("1.0.0 -> 2.0.0")),
          p0GitDepsMissingBefore === true && p0GitDepsMissingAfter === false,
          p0CoreDocChange && p0CoreDocChange.kind === "stored",
          !!p0CoreDocChanged && p0CoreDocChanged.value.count === 1 && p0CoreDocChanged.value.extra === 42,
          p0CoreDocDupRefused && p0CoreDocDupRefused.kind === "refused",
          p0CoreDocRetired && p0CoreDocRetired.kind === "stored" && p0CoreDocGone === undefined,
          !!p0CoreDocRec && p0CoreDocRec.id === 2,
          p0ExpireDone.state.outcome.status === "completed" && p0ExpireDone.state.outcome.result && p0ExpireDone.state.outcome.result.kind === "expired",
          p0ExpiredSignalResult === "closed",
          p0MigDelivered === "delivered" && p0MigrateDone.state.outcome.status === "completed",
          p0MigrateDone.state.outcome.result && p0MigrateDone.state.outcome.result.newerError.includes("newer than"),
          p0MigrateDone.state.outcome.result && p0MigrateDone.state.outcome.result.value && p0MigrateDone.state.outcome.result.value.kind === "value" && p0MigrateDone.state.outcome.result.value.value.fromVersion === 2 && p0MigrateDone.state.outcome.result.value.value.value.x === 7,
          p0AbortFailDone.state.outcome.status === "faulted" && p0AbortFailDone.state.outcome.error && p0AbortFailDone.state.outcome.error.details && p0AbortFailDone.state.outcome.error.details.reason === "restart_limit" && p0AbortFailDone.state.outcome.error.message.includes("Abort handler of task"),
          p0PinnedResult && p0PinnedResult.updates === 0,
          p0PinnedResult && p0PinnedResult.run === false,
          aiModels.isModelType({ type: "chat" }, "chat") && aiModels.getModelType({ output: ["image"] }) === "image" && aiModels.calculateCost({ cost: { input: 1, output: 2 } }, { input: 1000000, output: 1000000 }).total === 3,
          aiAliasModels.isModelType({ type: "chat" }, "chat") && pkgJsonAi.version === "1.11.0",
          !!aiAbort.combineAbortSignals && !!aiAbort.operationSignal && !!aiAbort.raceWithAbortSignal && typeof aiAbort.operationSignal() === "object",
          !!aiStreamingJson.ToolCallArgumentsStream && typeof aiStreamingJson.StreamingJsonParser === "function" && typeof aiStreamingJson.StreamingJsonParser.prototype.parse === "function",
          aiRetry.DEFAULT_MAX_AGENT_RETRY_DELAY_MS === 60000 && aiRetry.retryDelayMs({ baseDelayMs: 1000 }, 2) === 2000 && aiRetryDelayMs({ baseDelayMs: 1000, maxAgentDelayMs: 5000 }, 3) === 4000,
          typeof aiCompat.fauxAssistantMessage === "function" && typeof aiCompat.fauxText === "function" && typeof aiCompat.fauxThinking === "function" && typeof aiCompat.fauxToolCall === "function",
          typeof aiProvidersAll.builtinProviders === "function" && Array.isArray(aiProvidersAll.builtinProviders()),
          aiProvidersAll.getBuiltinProviders().length >= 40 && aiProvidersAll.getBuiltinModels("openai").length > 0 && aiProvidersAll.getBuiltinModels("openai").every((m) => (m.type || "chat") === "chat") && aiProvidersAll.getBuiltinImageModels("openrouter").length > 0 && aiProvidersAll.getBuiltinClassifierModels("openai").length > 0 && aiProvidersAll.getAllBuiltinModels("openai").length > aiProvidersAll.getBuiltinModels("openai").length && aiProvidersAll.getBuiltinModel("openai", aiProvidersAll.getBuiltinModels("openai")[0].id).id === aiProvidersAll.getBuiltinModels("openai")[0].id && typeof aiProvidersAll.getBuiltinModelDataGeneratedAt() === "number" && typeof aiProvidersAll.builtinModels === "function" && aiProvidersAll.builtinModels().getProviders().length === aiProvidersAll.builtinProviders().length,
          aiProvidersGroq.groqProvider().id === "groq" && aiProvidersGroq.groqProvider().models.length > 0 && typeof aiProvidersModelData.getBuiltinModelDataGeneratedAt === "function",
          aiProvidersFaux.fauxText("x").type === "text" && typeof aiProvidersFaux.fauxProvider === "function",
          aiProvidersAnthropic.anthropicProvider().id === "anthropic" && aiProvidersOpenAI.openaiProvider().id === "openai" && typeof aiProvidersOpenRouter.personalizeOpenRouterCatalog === "function" && aiProvidersOpenRouter.openrouterProvider().id === "openrouter",
          aiProvidersRadius.DEFAULT_RADIUS_GATEWAY === "https://radius.pi.dev" && aiProvidersRadius.normalizeRadiusGatewayUrl("https://x/") === "https://x" && aiProvidersRadius.getRadiusAllModelsFromConfig("radius", { models: [{ id: "m" }], decision: [{ id: "d" }], images: [{ id: "i" }] }).length === 3,
          !!aiProvidersCompatSchema.ProviderCompatSchema && !!aiProvidersCompatSchema.CompatSchemasByApi && !!aiProvidersModelSchema.ModelCostSchema && aiProvidersModelSchema.THINKING_LEVELS.includes("max"),
          typeof aiBedrockProvider.bedrockProviderModule === "function" && typeof aiBunOAuth.registerBunOAuthFlows === "function" && typeof aiLlamaClassify.llamaCppClassifyApi === "function" && typeof aiTypesafeSystemOne.typesafeSystemOneApi === "function" && typeof piImages.compileImages === "function",
          typeof InteractiveMode === "function" && physicalDependency === true,
          aiTranscript.createInitialSystemMessage("sys").role === "system" && aiTranscript.normalizeContext({}).messages.length === 0 && typeof aiTranscript.resolveTranscriptTools === "function",
          (() => { const stream = new aiEventStream.EventStream(); const iter = stream[Symbol.asyncIterator](); iter.next(); stream.push("ev"); stream.end("done"); return stream.result() === "done"; })(),
          (() => { const decoder = new aiSse.SseDecoder(); const events = decoder.decode("event: delta\ndata: hi\n\n"); return events.length === 1 && events[0].data === "hi" && events[0].event === "delta"; })(),
          durableEnv.ok(1).ok === true && durableEnv.ok(1).value === 1 && durableEnv.err("e").error === "e" && durableEnv.toError("x") instanceof Error,
          typeof durableTesting.createExpectAssertions === "function" && Array.isArray(durableTesting.STORAGE_READ_BENCHMARKS) && typeof durableImagesFit.fitImage === "function",
          p0EnvWrite.ok && p0EnvRead.ok && p0EnvRead.value === "one\ntwo\n" && p0EnvLines.ok && p0EnvLines.value.length === 2 && p0EnvAppend.ok && p0EnvInfo.ok && p0EnvInfo.value.kind === "file" && p0EnvInfo.value.size === 14 && p0EnvList.ok && p0EnvList.value.some((entry) => entry.name === "a.txt") && !p0EnvMissing.ok && p0EnvMissing.error.code === "not_found",
          p0EnvBinaryWrite.ok && p0EnvBinary.ok && p0EnvBinary.value.length === 3 && p0EnvBinary.value[1] === 2 && p0EnvDir.ok && p0EnvExists.ok && p0EnvExists.value === true && p0EnvRemove.ok && p0EnvExec.ok && p0EnvExec.value.exitCode === 0,
          p0EnvBomText === "hi" && p0EnvScan.length === 2 && p0EnvScan[0].text === "a" && p0EnvScan[0].terminated === true && p0EnvScan[1].text === "b" && p0EnvScan[1].terminated === false && p0Item7FileError.code === "not_found" && p0Item7FileError.path === "x" && p0Item7ExecError.code === "timeout" && p0EnvWatch.ok && p0EnvWatchMode === "polling" && p0WatchEvents.some((change) => change.kind === "paths" && change.paths.some((entry) => entry.endsWith("watched.txt"))),
          p0FitOmitted.kind === "omitted" && p0FitOmitted.note.includes("image/gif") && p0FitFitted.kind === "fitted" && p0FitFitted.image.mimeType === "image/png" && p0FitFitted.image.data === "BAUG" && p0FitFitted.notes.length === 2 && p0FitUnchanged.kind === "unchanged" && p0FitChanged.kind === "fitted" && p0FitChanged.content.length === 2 && p0FitChanged.notes.length === 2 && p0FitExtension && p0FitExtension.name === "fit-images",
          p0CfRead && p0CfRead.v === 11 && p0CfDocRev === 1 && p0CfDoc && p0CfDoc.count === 4 && p0CfRunCount === 1 && p0CfRow && p0CfRow.name === "n2" && p0CfAll.length === 1 && p0CfTx === 2 && p0CfClosed === true,
          p0AssertRejects === true && p0CommitStored === 5 && p0CommitRefused === true && p0ConfCases.length === 3 && p0EnvConfCases.length === 3 && p0RegCount === 3 && p0RegEnvCount === 3 && durableTesting.storageBenchmarkPrimaryRecordCount(durableTesting.TIMING_SCALE) > 0,
          durableCodemode.CODEMODE_TOOL_NAME === "codemode" && durableCodemode.DEFAULT_CODEMODE_INLINE_BUDGET === 8192 && typeof durableCodemode.createCodemodeExtension === "function",
          !!durableTools.DEFAULT_IMAGE_LIMITS && durableTools.DEFAULT_IMAGE_LIMITS.maxBytes > 0 && typeof durableTools.createReadTool === "function",
          codemodePkg.CODEMODE_TOOL_NAME === "codemode" && codemodePkg.comparableName("Foo-Bar") === "foobar" && codemodePkg.toCodemodeIdentifier("a b") === "a_b",
          mcpPkg.mcpNamespace("srv") === "mcp__srv" && typeof mcpPkg.createMcpExtension === "function" && typeof mcpPkg.createMcpToolName("srv", "tool") === "string",
          p0ReloadOk,
          p0AcpOk,
          p0SchemaOk,
          p0TelOk,
          p0Mcp8Ok,
          p0ImageResizedOk,
          p0ImageProcessorsOk,
          p0ImageJobOk,
          p0ImageFitOk,
          p0RegistryOk,
          p0BedrockOk,
          p0ClassifyOk,
          p0AgentCoreOk,
          p0ModelsOk,
          fauxChecksOk,
          apiChecksOk,
          lazyChecksOk,
        ];
        out.p0 = [
          p0DirLoaded.skills.length, p0DirLoaded.skills[0] && p0DirLoaded.skills[0].name,
          p0DirLoaded.skills[0] && p0DirLoaded.skills[0].disableModelInvocation,
          p0SkillPrompt.includes("<available_skills>") && p0SkillPrompt.includes("demo-skill") && !p0SkillPrompt.includes("hidden-skill"),
          p0Loaded.skills.length, p0SkillBlock && p0SkillBlock.name, parseSkillBlock("plain text"),
          DEFAULT_COMPACTION_SETTINGS.keepRecentTokens, calculateContextTokens({ input: 3, output: 4, cacheRead: 5, cacheWrite: 6, totalTokens: 0 }),
          getLastAssistantUsage(p0CompactionEntries).totalTokens,
          !!p0Prep, p0Compaction && p0Compaction.summary.includes("P0SUMMARY"),
          p0Compaction && !!p0Compaction.firstKeptEntryId, p0Compaction && p0Compaction.tokensBefore > 0,
          p0Gen, p0GenUsage.text, p0GenUsage.usage && p0GenUsage.usage.totalTokens,
          p0BranchPrep.messages.length, p0BranchSummary.summary.includes("BRANCHSUMMARY"),
          serializeConversation([{ role: "user", content: [{ type: "text", text: "hi" }] }]),
          p0TrustTrue, p0TrustFalse,
          p0PkgError === "" && !!p0PkgResolved && Array.isArray(p0PkgResolved.extensions) &&
            Array.isArray(p0PkgResolved.skills) && Array.isArray(p0PkgResolved.prompts) &&
            Array.isArray(p0PkgResolved.themes),
          p0SearchRegs.length === 1 && p0SearchRegs[0].defaultActive === false,
          p0SearchResult && contentText(p0SearchResult.content).startsWith("Loaded 1 tool"),
          p0SearchActive.join(","), p0CodeRegs.length === 1,
          p0CodeError === "" && p0CodeResult && contentText(p0CodeResult.content) === "code:echo-ok",
          p0McpLoaded.servers.length, p0McpLoaded.servers[0] && p0McpLoaded.servers[0].name,
          p0McpServers.length, p0McpCommands.join(","),
          p0ExtEvents.join("|"), p0AllTools.some((t) => t.name === "tool_search"),
          p0ActiveBefore.join(","), p0ActiveAfter.join(","),
          p0CompactResult && p0CompactResult.summary.includes("COMPACTED-SUMMARY"),
          p0EntriesAfter.length > 0 && p0EntriesAfter[p0EntriesAfter.length - 1].type === "compaction",
          p0Session.messages.some((m) => m && m.role === "compactionSummary" && String(m.summary || "").includes("COMPACTED-SUMMARY")),
        ];
        out.sdk_session = [
          sdkSession.messages.map((m) => m.role).join(","),
          sdkSession.getActiveToolNames().join(","),
          sdkSession.getToolDefinition("sdk_tool") ? "has" : "missing",
          sdkEvents.join("|"),
          sdkSession.sessionId !== "" && sdkSession.isIdle,
          createdSdk.model && createdSdk.model.id,
          createdSession.getActiveToolNames().join(","),
          createdSession.messages.filter((m) => m.role === "assistant").map((m) => contentText(m.content)).join(";"),
          reopenedEntriesBefore, reopened.getSessionId() === diskSession.getSessionId(), reopenedMsgs,
          resumedOk, resumedEntries,
          mrResult && mrResult.stopReason,
          typeof createReadTool(".").execute === "function",
          createdSession.getSystemPrompt(),
          contentText(mrResult.content),
          contentText(hostReadResult.content),
        ];
        const p2Usage = { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, totalTokens: 0, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } };
        const p2Tool = {
          name: "p2tool", label: "P2", description: "p2", parameters: { type: "object", properties: { n: { type: "number" } }, required: ["n"] },
          prepareArguments(args) { return { n: Number(args.raw) }; },
          async execute(id, params) { return { content: [{ type: "text", text: "v=" + params.n }], details: { n: params.n } }; },
        };
        const p2Options = [];
        const p2Events = [];
        let p2Calls = 0;
        let p2Finish = 0;
        let p2Request = 0;
        const p2Stream = (model, context, options) => {
          p2Calls++;
          p2Options.push([
            model.id, options.reasoning || options.thinkingLevel || "", options.apiKey || "", options.sessionId || "",
            options.transport || "", options.identity && options.identity.client, options.maxRetryDelayMs,
            typeof options.onPayload, typeof options.onResponse, typeof options.onProviderStreamEvent,
          ]);
          const st = createAssistantMessageEventStream();
          const base = { role: "assistant", api: model.api || "x", provider: model.provider || "p", model: model.id, usage: p2Usage, timestamp: 1 };
          if (p2Calls === 1) {
            const final = Object.assign({}, base, { content: [{ type: "toolCall", id: "p2tc", name: "p2tool", arguments: { raw: "7" } }], stopReason: "toolUse" });
            st.push({ type: "start", partial: Object.assign({}, base, { content: [], stopReason: "pending" }) });
            st.push({ type: "done", reason: "toolUse", message: final });
            st.end(final);
          } else {
            const final = Object.assign({}, base, { content: [{ type: "text", text: "second" }], stopReason: "stop" });
            st.push({ type: "start", partial: Object.assign({}, base, { content: [], stopReason: "pending" }) });
            st.push({ type: "text_delta", contentIndex: 0, delta: "second", partial: Object.assign({}, final, { stopReason: "pending" }) });
            st.push({ type: "done", reason: "stop", message: final });
            st.end(final);
          }
          return st;
        };
        const p2Agent = new Agent({
          initialState: { systemPrompt: "p2", model: { id: "m1", provider: "p", api: "x" }, tools: [p2Tool], thinkingLevel: "off" },
          streamFn: p2Stream, sessionId: "sid", transport: "sse", maxRetryDelayMs: 1234, toolExecution: "parallel",
          onPayload: () => {}, onResponse: () => {}, onProviderStreamEvent: () => {}, getApiKey: () => "dyn-key",
          prepareRequest: (req) => {
            p2Request++;
            const nextId = req.model.id === "m1" ? "m2" : "m3";
            return { model: Object.assign({}, req.model, { id: nextId }), thinkingLevel: "high" };
          },
          finishTurn: () => { p2Finish++; return p2Finish === 1 ? { action: "continue" } : undefined; },
          afterToolCall: async (ctx) => ({
            content: [{ type: "text", text: "after:" + contentText(ctx.result.content) }],
            details: { after: true }, structuredContent: { ok: true }, terminate: true,
          }),
        });
        p2Agent.subscribe((event) => {
          if (event.type === "tool_execution_end") p2Events.push("end:" + event.result.terminate + ":" + contentText(event.result.content) + ":" + event.isError);
          if (event.type === "turn_end") p2Events.push("turn:" + event.message.stopReason);
        });
        await p2Agent.prompt("go");
        const p2ToolMsg = p2Agent.state.messages.find((m) => m.role === "toolResult");
        const p2LastAssistant = p2Agent.state.messages.filter((m) => m.role === "assistant").slice(-1)[0];
        out.p2_agent = [
          p2Calls, p2Request, p2Finish,
          p2Options.map((o) => o.join("/")).join("|"),
          p2Agent.state.messages.map((m) => m.role).join(","),
          contentText(p2ToolMsg && p2ToolMsg.content),
          !!(p2ToolMsg && p2ToolMsg.isError === false),
          !!(p2ToolMsg && p2ToolMsg.details && p2ToolMsg.details.after === true),
          !!(p2ToolMsg && p2ToolMsg.structuredContent && p2ToolMsg.structuredContent.ok === true),
          typeof (p2ToolMsg && p2ToolMsg.durationMs),
          p2Events.join("|"),
          p2LastAssistant && p2LastAssistant.thinkingLevel,
          p2LastAssistant && contentText(p2LastAssistant.content),
        ];
        const savedFetch = globalThis.fetch;
        const proxyModel = { id: "pm", api: "openai-responses", provider: "openai" };
        const runProxy = async (sseText) => {
          globalThis.fetch = async () => new Response(sseText, { status: 200 });
          const st = streamProxy(proxyModel, { messages: [] }, { authToken: "t", proxyUrl: "https://proxy.example.com", temperature: 0.2 });
          const ev = [];
          for await (const e of st) ev.push(e.type + (e.type === "text_delta" ? ":" + e.delta : ""));
          const r = await st.result();
          return [
            ev.join("|"), r.stopReason,
            (r.content || []).map((c) => c.type === "toolCall" ? c.namespace + ":" + JSON.stringify(c.arguments) : (c.type === "text" ? c.text : "")).join(","),
            r.providerThinkingLevel || "", r.errorMessage || "",
          ];
        };
        const proxyEvents = [
          { type: "start" },
          { type: "toolcall_start", contentIndex: 0, id: "c1", toolName: "lookup" },
          { type: "toolcall_delta", contentIndex: 0, delta: "{\"value\":\"hi\"}" },
          { type: "toolcall_end", contentIndex: 0, toolCall: { type: "toolCall", id: "c1", name: "lookup", arguments: { value: "hi" }, namespace: "dyn" } },
          { type: "done", reason: "toolUse", usage: p2Usage },
        ];
        const proxy1 = await runProxy(proxyEvents.map((e) => "data: " + JSON.stringify(e) + "\n\n").join(""));
        const proxy2 = await runProxy("data: " + JSON.stringify({ type: "start" }) + "\n\ndata: " + JSON.stringify({ type: "done", reason: "stop", usage: p2Usage, providerThinkingLevel: "high" }));
        const proxy3 = await runProxy("data: " + JSON.stringify({ type: "start" }) + "\n\n");
        globalThis.fetch = savedFetch;
        out.p2_proxy = [proxy1, proxy2, proxy3].flat();
        const rtcArgs = { n: "42", tags: "x", opt: null, mode: "fast", choice: "7" };
        const rtcCall = { type: "toolCall", id: "rtc1", name: "rtc_tool", arguments: rtcArgs };
        const rtcUpdates = [];
        const rtcTool = {
          name: "rtc_tool", label: "RTC", description: "rtc",
          parameters: {
            type: "object",
            properties: {
              n: { type: "integer" },
              tags: { type: "array", items: { type: "string" } },
              opt: { type: "string" },
              mode: { enum: ["fast", "slow"] },
              choice: { anyOf: [{ type: "number" }, { type: "object", properties: { id: { type: "string" } }, required: ["id"] }] },
            },
            required: ["n", "tags", "mode"],
            additionalProperties: false,
          },
          async execute(id, params, signal, onUpdate) {
            onUpdate({ content: [{ type: "text", text: "u1" }], details: {} });
            await new Promise((resolve) => setTimeout(resolve, 5));
            onUpdate({ content: [{ type: "text", text: "u2" }], details: {} });
            params.mutated = true;
            return { content: [{ type: "text", text: JSON.stringify(params) }], details: { seen: true }, structuredContent: { n: params.n } };
          },
        };
        const rtcOutcome = await runToolCall(rtcCall, {
          tools: [rtcTool], assistantMessage: { role: "assistant", content: [rtcCall] },
          context: { messages: [], tools: [rtcTool] },
          onUpdate: (partial) => { rtcUpdates.push(contentText(partial.content)); return Promise.resolve().then(() => { rtcUpdates.push("awaited"); }); },
        });
        let rtcValidationError = "";
        try {
          validateToolArguments(rtcTool, { name: "rtc_tool", arguments: { n: "bad", tags: [{ x: 1 }], mode: "nope", extra: true } });
        } catch (error) { rtcValidationError = String(error && error.message || error); }
        let rtcNotFound = "";
        try { validateToolCall([rtcTool], { name: "zzz", arguments: {} }); } catch (error) { rtcNotFound = String(error && error.message || error); }
        const rtcCloned = validateToolArguments(rtcTool, { name: "rtc_tool", arguments: { n: "5", tags: "y", mode: "slow" } });
        rtcCloned.tags.push("z");
        const rtcArgErr = await runToolCall({ type: "toolCall", id: "rtc2", name: "rtc_tool", arguments: {}, argumentsError: "Unexpected token" }, { tools: [rtcTool], assistantMessage: { role: "assistant", content: [] } });
        const rtcBlocked = await runToolCall({ type: "toolCall", id: "rtc3", name: "rtc_tool", arguments: { n: 1, tags: ["a"], mode: "fast" } }, {
          tools: [rtcTool], assistantMessage: { role: "assistant", content: [] },
          beforeToolCall: async () => ({ block: true, reason: "blocked-by-hook", terminate: true }),
        });
        const rtcMissingEmpty = await runToolCall({ type: "toolCall", id: "rtc4", name: "nope", arguments: {} }, { tools: [], missingToolError: () => "" });
        const rtcMissingDefault = await runToolCall({ type: "toolCall", id: "rtc5", name: "nope", arguments: {} }, { tools: [] });
        const rtcAfterTool = { name: "after_tool", parameters: { type: "object", properties: {}, additionalProperties: false }, async execute() { return { content: [{ type: "text", text: "orig" }], details: { d: 1 }, structuredContent: { s: 1 }, usage: { input: 1 }, terminate: false }; } };
        const rtcAfterNull = await runToolCall({ type: "toolCall", id: "rtc6", name: "after_tool", arguments: {} }, {
          tools: [rtcAfterTool], afterToolCall: async () => ({ content: null, details: null, isError: null, terminate: null, structuredContent: null }),
        });
        const rtcAfterChanged = await runToolCall({ type: "toolCall", id: "rtc7", name: "after_tool", arguments: {} }, {
          tools: [rtcAfterTool], afterToolCall: async () => ({ content: [{ type: "text", text: "changed" }] }),
        });
        const rtcContextOnly = await runToolCall({ type: "toolCall", id: "rtc8", name: "after_tool", arguments: {} }, { context: { messages: [], tools: [rtcAfterTool] } });
        out.run_tool_call = [
          contentText(rtcOutcome.result.content), rtcOutcome.isError, typeof rtcOutcome.durationMs,
          rtcUpdates.join(","), rtcUpdates.filter((v) => v === "awaited").length,
          rtcArgs.mutated === undefined, !!rtcOutcome.result.details && rtcOutcome.result.details.seen === true,
          rtcOutcome.result.structuredContent && rtcOutcome.result.structuredContent.n,
          rtcValidationError, rtcNotFound, contentText(rtcArgErr.result.content), rtcArgErr.isError,
          contentText(rtcBlocked.result.content), rtcBlocked.isError, rtcBlocked.result.terminate === true,
          contentText(rtcMissingEmpty.result.content), contentText(rtcMissingDefault.result.content),
          contentText(rtcAfterNull.result.content), rtcAfterNull.result.details && rtcAfterNull.result.details.d,
          rtcAfterNull.result.structuredContent && rtcAfterNull.result.structuredContent.s,
          rtcAfterNull.result.usage && rtcAfterNull.result.usage.input,
          rtcAfterNull.isError, rtcAfterChanged.result.structuredContent === undefined,
          contentText(rtcAfterChanged.result.content), contentText(rtcContextOnly.result.content),
        ];
        let rtcEdgeBeforeCalled = false;
        const rtcEdgeAbort = new AbortController();
        rtcEdgeAbort.abort("pre");
        const rtcEdgePre = await runToolCall({ type: "toolCall", id: "rtc9", name: "rtc_tool", arguments: { n: 1, tags: [], mode: "fast" } }, {
          tools: [rtcTool], signal: rtcEdgeAbort.signal, beforeToolCall: async () => { rtcEdgeBeforeCalled = true; },
        });
        const rtcEdgeBeforeThrow = await runToolCall({ type: "toolCall", id: "rtc10", name: "rtc_tool", arguments: { n: 1, tags: [], mode: "fast" } }, {
          tools: [rtcTool], beforeToolCall: async () => { throw new Error("BEFORE_THROW"); },
        });
        const rtcEdgeAfterThrow = await runToolCall({ type: "toolCall", id: "rtc11", name: "after_tool", arguments: {} }, {
          tools: [rtcAfterTool], afterToolCall: async () => { throw new Error("AFTER_THROW"); },
        });
        const rtcEdgeUpdateThrow = await runToolCall({ type: "toolCall", id: "rtc12", name: "rtc_tool", arguments: { n: 1, tags: [], mode: "fast" } }, {
          tools: [rtcTool], onUpdate: () => { throw new Error("UPDATE_FAIL"); },
        });
        const rtcEdgePrepareTool = {
          name: "prepare_tool",
          parameters: { type: "object", properties: { n: { type: "integer" } }, required: ["n"], additionalProperties: false },
          prepareArguments() { return { n: 99 }; },
          async execute(id, params) { return { content: [{ type: "text", text: String(params.n) }], details: {} }; },
        };
        let rtcEdgeBeforeArgs = null;
        const rtcEdgePrepare = await runToolCall({ type: "toolCall", id: "rtc13", name: "prepare_tool", arguments: { n: 1 } }, {
          tools: [rtcEdgePrepareTool], beforeToolCall: async ({ args }) => { rtcEdgeBeforeArgs = args.n; },
        });
        let rtcEdgeMissingThrow = "";
        try {
          await runToolCall({ type: "toolCall", id: "rtc14", name: "nope", arguments: {} }, { tools: [], missingToolError: () => { throw new Error("MISSING_THROW"); } });
        } catch (e) { rtcEdgeMissingThrow = String(e && e.message || e); }
        out.run_tool_call_edges = [
          contentText(rtcEdgePre.result.content), rtcEdgePre.isError, rtcEdgeBeforeCalled === false,
          contentText(rtcEdgeBeforeThrow.result.content), rtcEdgeBeforeThrow.isError,
          contentText(rtcEdgeAfterThrow.result.content), rtcEdgeAfterThrow.isError, typeof rtcEdgeAfterThrow.durationMs,
          contentText(rtcEdgeUpdateThrow.result.content), rtcEdgeUpdateThrow.isError,
          contentText(rtcEdgePrepare.result.content), rtcEdgeBeforeArgs,
          rtcEdgeMissingThrow,
        ];
        out.sdk_compat = [
          cloned.a[1].b, th.fg("text", "hi"), contentText([{ type: "text", text: "a" }, { type: "text", text: "b" }], ","),
          getDeclaredTools([{ role: "system", toolsAdded: [{ name: "t1" }] }]).length,
          renderSystemMessageUpdate({ content: "c", sections: { s: "v" } }).includes("Updated system prompt section"),
          proj.messages.length, estimateTokens({ role: "user", content: "abcd" }),
          shouldCompact(90, 100, { enabled: true, reserveTokens: 20 }),
          note.includes("Multiply coordinates by 2.00"), fm.length, ROOT_CONVERSATION_ID, doc.kind, task.name,
          proj2.messages.length, proj2.messages[0].role, proj2.thinkingLevel, proj2.model.provider,
          JSON.stringify(proj2.messages[2].content), conv.length > 0 && conv[0].role === "user" &&
            conv[0].content[0].text.includes("<summary>"), buildSessionProjection([{ id: "x", type: "message", message: { role: "user", content: "x" } }], null).messages.length,
        ];
      }
      out.util_child = [
        pa.values.foo, pa.values.bar, pa.values.b, pa.values.c, pa.values.def,
        pa.positionals.join(","), paErr, paNeg,
        mime1, mime2, style1, style2, stylePlain,
        typeof dbg, dbg.enabled, stripVTControlCharacters("\x1b[31mhi\x1b[39m"),
        directOut, envOut, asyncExec[0], asyncExec[1], maxErr && maxErr.code,
      ];
      const gzCb = await new Promise((resolve, reject) => zlib.gzip("hello", (err, buf) => err ? reject(err) : resolve(buf)));
      const gzRound = zlib.gunzipSync(gzCb).toString();
      const streamRound = await new Promise((resolve, reject) => {
        const chunks = [];
        const gz = zlib.createGzip();
        const gun = zlib.createGunzip();
        gz.pipe(gun);
        gun.on("data", (c) => chunks.push(Buffer.from(c)));
        gun.on("end", () => resolve(Buffer.concat(chunks).toString()));
        gun.on("error", reject);
        gz.end("streamhello");
      });
      const crc = zlib.crc32("123456789");
      const [pairA, pairB] = stream.duplexPair();
      const pairPromise = new Promise((resolve) => {
        const chunks = [];
        pairB.on("data", (c) => chunks.push(Buffer.from(c)));
        pairB.on("end", () => resolve(Buffer.concat(chunks).toString()));
        pairA.end("pairdata");
      });
      const pairText = await pairPromise;
      const abortPass = new stream.PassThrough();
      const ac = new AbortController();
      let abortCode = "";
      abortPass.on("error", (e) => { abortCode = e.code || ""; });
      stream.addAbortSignal(ac.signal, abortPass);
      ac.abort();
      await new Promise((r) => setTimeout(r, 0));
      const iterChunks = [];
      for await (const c of stream.Readable.from(["a", "b"])) iterChunks.push(Buffer.from(c).toString());
      const bridgeOut = await new Promise((resolve, reject) => {
        const chunks = [];
        const webRead = stream.Readable.from(["w1", "w2"]).toWeb();
        const back = stream.Readable.fromWeb(webRead);
        back.on("data", (c) => chunks.push(Buffer.from(c).toString()));
        back.on("end", () => resolve(chunks.join("")));
        back.on("error", reject);
      });
      const rlIn = new stream.PassThrough();
      const rlOut = new stream.PassThrough();
      const rlOutChunks = [];
      rlOut.on("data", (c) => rlOutChunks.push(Buffer.from(c).toString()));
      const rl = readline.createInterface({ input: rlIn, output: rlOut });
      const lineP = new Promise((resolve) => rl.once("line", resolve));
      const qP = rl.question("Q?", {});
      rlIn.write("hello\n");
      const [rlLine, rlAns] = await Promise.all([lineP, qP]);
      readline.cursorTo(rlOut, 1, 2);
      readline.clearLine(rlOut, 0);
      rl.close();
      const rlpIn = new stream.PassThrough();
      const rlpOut = new stream.PassThrough();
      const rlp = readlinePromises.createInterface({ input: rlpIn, output: rlpOut });
      const rlpP = rlp.question("P?");
      rlpIn.write("answer\n");
      const rlpAns = await rlpP;
      rlp.close();
      const rlwOut = new stream.PassThrough();
      const rlwChunks = [];
      rlwOut.on("data", (c) => rlwChunks.push(Buffer.from(c).toString()));
      const rlw = new readlinePromises.Readline(rlwOut, { autoCommit: true });
      rlw.cursorTo(1, 2).clearLine(0);
      const keyIn = new stream.PassThrough();
      readline.emitKeypressEvents(keyIn);
      let keyName = "";
      let keySeq = "";
      keyIn.on("keypress", (seq, key) => { keySeq = seq; keyName = key.name || ""; });
      keyIn.write("\x1b[A");
      await new Promise((r) => setTimeout(r, 0));
      out.stream_zlib_readline = [
        gzRound, streamRound, crc, pairText, abortCode, iterChunks.join(""),
        bridgeOut, rlLine, rlAns, rlOutChunks.join(""), rlpAns,
        rlwChunks.join(""), keySeq, keyName,
      ];
      const hk = crypto.hkdfSync("sha256", Buffer.from("ikm"), Buffer.from("salt"), Buffer.from("info"), 16);
      const hkHex = Buffer.from(hk).toString("hex");
      const wcDigest = await crypto.webcrypto.subtle.digest("SHA-256", Buffer.from("abc"));
      const wcDigestHex = Buffer.from(wcDigest).toString("hex");
      const wcHmacKey = await crypto.webcrypto.subtle.generateKey({ name: "HMAC", hash: "SHA-256" }, true, ["sign", "verify"]);
      const wcSig = await crypto.webcrypto.subtle.sign("HMAC", wcHmacKey, Buffer.from("msg"));
      const wcOk = await crypto.webcrypto.subtle.verify("HMAC", wcHmacKey, wcSig, Buffer.from("msg"));
      const wcAesKey = await crypto.webcrypto.subtle.generateKey({ name: "AES-GCM", length: 128 }, true, ["encrypt", "decrypt"]);
      const wcIv = new Uint8Array([1,2,3,4,5,6,7,8,9,10,11,12]);
      const wcCt = await crypto.webcrypto.subtle.encrypt({ name: "AES-GCM", iv: wcIv }, wcAesKey, Buffer.from("secret"));
      const wcPt = Buffer.from(await crypto.webcrypto.subtle.decrypt({ name: "AES-GCM", iv: wcIv }, wcAesKey, wcCt)).toString();
      const rnd = crypto.webcrypto.getRandomValues(new Uint8Array(4));
      const req = createRequire(path.join(process.cwd(), "m3-fs-more", "entry.js"));
      fs.mkdirSync(path.join(process.cwd(), "m3-fs-more"), { recursive: true });
      fs.writeFileSync(path.join(process.cwd(), "m3-fs-more", "mod.js"), "module.exports = 1;");
      const reqResolved = req.resolve("./mod.js");
      const reqBuiltin = req.resolve("node:path");
      const reqEvents = req("node:events");
      const metaDirname = import.meta.dirname;
      const metaFileUrl = import.meta.url;
      fs.writeFileSync(path.join(process.cwd(), "m3-fs-more", "url-read.txt"), "urlok");
      const urlRead = fs.readFileSync(new URL("file://" + path.join(process.cwd(), "m3-fs-more", "url-read.txt")), "utf8");
      fs.rmSync(path.join(process.cwd(), "m3-fs-more"), { recursive: true, force: true });
      out.crypto_module = [
        hkHex, wcDigestHex, wcSig.byteLength > 0, wcOk, wcPt,
        rnd.length, reqResolved.endsWith("mod.js"), reqBuiltin,
        typeof reqEvents, typeof metaDirname === "string" && metaDirname.length > 0, urlRead,
      ];
      const conOut = new stream.PassThrough();
      const conErr = new stream.PassThrough();
      const conOutChunks = [], conErrChunks = [];
      conOut.on("data", (c) => conOutChunks.push(Buffer.from(c).toString()));
      conErr.on("data", (c) => conErrChunks.push(Buffer.from(c).toString()));
      const con = new CustomConsole({ stdout: conOut, stderr: conErr });
      con.log("hi %s", "there");
      con.error("bad");
      con.count("x"); con.count("x");
      const hist = createHistogram();
      hist.record(1); hist.record(10); hist.record(100);
      const histJson = hist.toJSON();
      const delayHist = monitorEventLoopDelay({ resolution: 5 });
      const delayEnabled = delayHist.enable();
      const delayDisabled = delayHist.disable();
      const mFn = nodeMock.fn((x) => x * 2);
      const mRes = mFn(21);
      const tPromise = registerNodeTest("m3 node:test sample", async (t) => {
        t.diagnostic("diag-ok");
        t.assert.strictEqual(1, 1);
      });
      await tPromise;
      const testEventTypes = [];
      const testStream = runNodeTests();
      for await (const ev of testStream) testEventTypes.push(ev.type + ":" + (ev.data && ev.data.name ? ev.data.name : ""));
      await testStream.completed;
      out.console_perf_test = [
        conOutChunks.join(""), conErrChunks.join(""),
        histJson.count, histJson.min, histJson.max, histJson.mean, hist.percentile(50),
        delayEnabled, delayDisabled,
        mRes, mFn.mock.callCount(),
        testEventTypes.join("|"),
      ];
      out.nodejs_vendor = [
        punycode.version,
        punycode.toASCII("münich.com"),
        punycode.toUnicode("xn--mnich-kva.com"),
        punycodeDefault.decode("mnich-kva"),
        domainToASCII("münich.com"),
        domainToUnicode("xn--mnich-kva.com"),
        domainToASCII("a b.com"),
        path.matchesGlob("src/a.ts", "src/**/*.ts"),
        path.matchesGlob("src/.a.ts", "src/**/*.ts"),
        path.matchesGlob("src/a.ts", "src/*.{js,ts}"),
        path.posix.matchesGlob("a/b/c", "a/**"),
      ];
      let unsupportedCode = "";
      try { await import("node:dgram"); } catch (e) { unsupportedCode = e.code; }
      let dlopenCode = "";
      try { process.dlopen("x.node"); } catch (e) { dlopenCode = e.code; }
      out.tables = [ERR_PI_UNSUPPORTED, UNSUPPORTED_MODULES.includes("dgram"),
        UNSUPPORTED_PACKAGES.includes("@earendil-works/chord"),
        UNSUPPORTED_APIS.length > 0, DIFFERENCES.length > 0,
        unsupportedError("x").code, unsupportedCode, dlopenCode];
      const chordErrors = [];
      for (const spec of ["@earendil-works/chord", "@earendil-works/chord/context",
        "@earendil-works/chord/sqlite/node", "@mariozechner/chord"]) {
        try {
          await import(spec);
          chordErrors.push("no-error");
        } catch (e) {
          chordErrors.push([e.code, e.api, e.packageName,
            String(e.message).includes("cross-process object runtime"),
            String(e.hint).includes("--extension-runtime node")].join("|"));
        }
      }
      out.chord = chordErrors;
      const regReadable = new stream.Readable();
      regReadable.setEncoding("utf8");
      const regChunks = [];
      regReadable.on("data", (c) => regChunks.push(typeof c + ":" + c));
      regReadable.push(Buffer.from("hé"));
      regReadable.push(null);
      const regExec = await pi.exec("printf", ["pi-exec-ok"]);
      let regThemeError = "";
      try { ctx.ui.setTheme("dark"); } catch (error) { regThemeError = String(error && error.message || error); }
      out.regression_apis = [
        regChunks.join(""), regExec.code, regExec.stdout,
        regThemeError.includes("Theme runtime is not supported"), ctx.ui.getAllThemes().length,
      ];
      return JSON.stringify(out);
    },
  });
}
)M3JS";
    {
      std::ofstream out(m3Ext / "index.js");
      out << m3Js;
    }
    PiExtHost m3Host(m3Work.string(), m3Agent.string(), true, {}, {}, {}, {}, true);
    m3Host.setHostBridge([](const std::string& op, const Json& params) {
      (void)params;
      if (op == "tools.execute") {
        Json out = Json::object();
        Json content = Json::array();
        Json block = Json::object();
        block.set("type", "text");
        block.set("text", "host-tool");
        content.push(std::move(block));
        out.set("content", std::move(content));
        out.set("details", Json::object());
        out.set("isError", false);
        return out;
      }
      if (op == "sdk.streamSimple") {
        Json message = Json::object();
        message.set("role", "assistant");
        Json content = Json::array();
        Json block = Json::object();
        block.set("type", "text");
        block.set("text", "bridge-reply");
        content.push(std::move(block));
        message.set("content", std::move(content));
        message.set("api", "openai-completions");
        message.set("provider", "missing");
        message.set("model", "missing");
        message.set("stopReason", "stop");
        message.set("timestamp", 1);
        Json usage = Json::object();
        usage.set("input", 0);
        usage.set("output", 0);
        usage.set("cacheRead", 0);
        usage.set("cacheWrite", 0);
        usage.set("totalTokens", 0);
        Json cost = Json::object();
        cost.set("input", 0.0);
        cost.set("output", 0.0);
        cost.set("cacheRead", 0.0);
        cost.set("cacheWrite", 0.0);
        cost.set("total", 0.0);
        usage.set("cost", std::move(cost));
        message.set("usage", std::move(usage));
        return message;
      }
      return Json();
    });
    check(m3Host.hasCommand("m3"), "m3 extension command registered");
    Json context = Json::object();
    context.set("cwd", m3Work.string());
    pi::agent::CancelToken cancel;
    Json res;
    try {
      res = m3Host.executeCommand("m3", "", "/m3", context, &cancel);
    } catch (const pi::runtime::js::JsError& e) {
      std::cerr << "m3 command JsError: " << e.what() << "\nSTACK:\n" << e.stack() << "\n";
      check(false, "m3 command executes");
      res = Json();
    } catch (const std::exception& e) {
      std::cerr << "m3 command exception: " << e.what() << "\n";
      check(false, "m3 command executes");
      res = Json();
    }
    if (!res.isString()) {
      std::cerr << "m3 command non-string result: " << res.dump() << "\n";
      check(false, "m3 command returns JSON string");
    } else {
      Json parsed = Json::parse(res.asString());
      if (!parsed.isObject()) {
        std::cerr << "m3 command invalid JSON: " << res.asString() << "\n";
        check(false, "m3 command returns valid JSON");
      } else {
        const auto& buf = parsed.at("buf").asArray();
        check(buf.size() == 8 && buf[0].asInt() == 13 && buf[1].asString() == "68c3a96c6c6f2077c3b6726c64" &&
                  buf[2].asString() == "aGVsbG8=" && buf[3].asString() == "-__-" &&
                  buf[4].asString() == "hello" && buf[5].asInt() == 255 &&
                  buf[6].asString() == "abcd" && buf[7].asString() == "68006900",
              "m3 buffer encodings");
        const auto& nums = parsed.at("nums").asArray();
        check(nums[0].asInt() == 3735928559 && nums[1].asInt() == -2 && nums[2].asDouble() == 1.5 &&
                  nums[3].asInt() == 14593470 && nums[4].asInt() == -2, "m3 buffer numeric reads");
        check(parsed.at("big").asString() == "1", "m3 buffer bigint read");
        check(parsed.at("fill").asString() == "ababa", "m3 buffer fill");
        check(parsed.at("write").asArray()[0].asInt() == 3 &&
                  parsed.at("write").asArray()[1].asString() == "e282ac00", "m3 buffer write");
        const auto& bytes = parsed.at("bytes").asArray();
        check(bytes[0].asInt() == 3 && bytes[1].asInt() == 2 && bytes[2].asBool() && !bytes[3].asBool(),
              "m3 buffer byteLength/isEncoding");
        check(parsed.at("swap").asString() == "02010403", "m3 buffer swap16");
        check(parsed.at("copy").asString() == "0078797a", "m3 buffer copy");
        const auto& idx = parsed.at("index").asArray();
        check(idx[0].asInt() == 3 && idx[1].asInt() == 11 && idx[2].asBool(), "m3 buffer indexOf");
        const auto& sd = parsed.at("sd").asArray();
        check(sd[0].asString().empty() && sd[1].asString() == "€" && sd[2].asString().empty(),
              "m3 string_decoder utf8");
        check(parsed.at("sd64").asString() == "|YWI=", "m3 string_decoder base64");
        check(parsed.at("qs").asArray()[0].asString() == "a=1&b=x%20y&c=1&c=2" &&
                  parsed.at("qs").asArray()[1].asString() == "{\"a\":[\"1\",\"2\"],\"b\":\"x y\"}",
              "m3 querystring");
        const auto& ev = parsed.at("events").asArray();
        check(ev[0].asArray().size() == 5 && ev[1].asInt() == 2, "m3 events prepend/once");
        const auto& url = parsed.at("url").asArray();
        check(url[0].asString() == "https:" && url[1].asString() == "example.com" &&
                  url[2].asString() == "/a/b" && url[3].asArray().size() == 2 &&
                  url[4].asString() == "?x=1&x=2&y=a+b" && url[5].asString() == "/tmp/a b" &&
                  url[6].asString() == "2" && url[7].asString() == "x=y+z", "m3 url/URLSearchParams");
        const auto& cr = parsed.at("crypto").asArray();
        check(cr[0].asString() == "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824" &&
                  cr[1].asString() == "aaf4c61ddcc5e8a2dabede0f3b482cd9aea9434d" &&
                  cr[2].asString() == "9307b3b915efb5171ff14d8cb55fbcc798c6c0ef1456d66ded1a6aa723a58b7b" &&
                  cr[3].asString() == "ae4d0c95af6b46d32d0adff928f06dd0" && cr[4].asBool() &&
                  cr[5].asInt() == 4 && cr[6].asInt() == 36 && cr[7].asBool(),
              "m3 crypto hash/hmac/pbkdf2");
        const auto& cx = parsed.at("crypto_extra").asArray();
        check(cx[0].asString() == "45133c3dfba48c82235df51a53499241" &&
                  cx[1].asString() == "45133c3dfba48c82235df51a53499241" &&
                  cx[2].asBool() && cx[3].asBool() && cx[4].asBool() &&
                  cx[5].asBool() && cx[6].asBool() && cx[7].asBool() && cx[8].asBool() && cx[9].asBool(),
              "m3 crypto scrypt/keygen/ECDH/DH/diffieHellman");
        const auto& fx = parsed.at("fork_extra").asArray();
        check(fx[0].asInt() == 0 && fx[1].asString() == "fork-ok" && fx[2].asBool(),
              "m3 child_process.fork + moveMessagePortToContext");
        const auto& tx = parsed.at("tls_extra").asArray();
        check(tx[0].asBool() && tx[1].asString() == "reply:ping" &&
                  tx[2].asString() == "h2" && tx[3].asString() == "h2", "m3 tls.connect/client + ALPN");
        const auto& zl = parsed.at("zlib").asArray();
        check(zl[0].asString() == "hello zlib" && zl[1].asString() == "hello zlib" &&
                  zl[2].asString() == "hello zlib" && zl[3].asBool(), "m3 zlib roundtrip");
        const auto& perf = parsed.at("perf").asArray();
        check(perf[0].asString() == "number" && perf[1].asString() == "x" && perf[2].asString() == "function",
              "m3 perf_hooks");
        check(parsed.at("stream").asString() == "ab" && parsed.at("web").asString() == "ab", "m3 stream");
        check(parsed.at("pt").asString() == "xy", "m3 PassThrough");
        const auto& f = parsed.at("fs").asArray();
        check(f[0].asString() == "data" && f[1].asBool() && parsed.at("fs2").asString() == "abc", "m3 fs promises/extra");
        const auto& child = parsed.at("child").asArray();
        check(child[0].asInt() == 0 && child[1].asString() == "out" && child[2].asString() == "err",
              "m3 child_process stdout/stderr");
        const auto& misc = parsed.at("misc").asArray();
        check(misc[0].asBool() && misc[1].asBool() && misc[2].asBool() && misc[3].asBool() &&
                  misc[4].asBool() && misc[5].isInt() && misc[6].asString() == "v" &&
                  misc[7].asString() == "function" && misc[8].asString() == "function" &&
                  misc[9].asString() == "function" && misc[10].asString() == "function" &&
                  misc[11].asString() == "function" && misc[12].asString() == "function",
              "m3 assert/types/module/constants/timers/fetch globals");
        const auto& vendor = parsed.at("nodejs_vendor").asArray();
        check(vendor.size() == 11 && vendor[0].asString() == "2.3.1" &&
                  vendor[1].asString() == "xn--mnich-kva.com" &&
                  vendor[2].asString() == "münich.com" &&
                  vendor[3].asString() == "münich" &&
                  vendor[4].asString() == "xn--mnich-kva.com" &&
                  vendor[5].asString() == "münich.com" &&
                  vendor[6].asString().empty() &&
                  vendor[7].asBool() && !vendor[8].asBool() &&
                  vendor[9].asBool() && vendor[10].asBool(),
              "m3 vendored punycode/minimatch + url/path integration");
        const auto& cpt = parsed.at("console_perf_test").asArray();
        check(cpt.size() == 12 &&
                  cpt[0].asString().find("hi there") != std::string::npos &&
                  cpt[0].asString().find("x: 1") != std::string::npos &&
                  cpt[0].asString().find("x: 2") != std::string::npos &&
                  cpt[1].asString().find("bad") != std::string::npos &&
                  cpt[2].asInt() == 3 && cpt[3].asInt() == 1 && cpt[4].asInt() == 100 &&
                  cpt[5].asInt() == 37 && cpt[6].asInt() == 10 &&
                  cpt[7].asBool() && cpt[8].asBool() &&
                  cpt[9].asInt() == 42 && cpt[10].asInt() == 1 &&
                  cpt[11].asString().find("test:pass:m3 node:test sample") != std::string::npos &&
                  cpt[11].asString().find("test:diagnostic:m3 node:test sample") != std::string::npos,
              "m3 console.Console + perf_hooks histogram + node:test/mock/run");
        const auto& cm = parsed.at("crypto_module").asArray();
        check(cm.size() == 11 &&
                  cm[0].asString() == "fe8f9615d2374c0d17f77d1aeaf408c2" &&
                  cm[1].asString() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" &&
                  cm[2].asBool() && cm[3].asBool() && cm[4].asString() == "secret" &&
                  cm[5].asInt() == 4 && cm[6].asBool() &&
                  cm[7].asString() == "node:path" &&
                  cm[8].asString() == "function" && cm[9].asBool() && cm[10].asString() == "urlok",
              "m3 crypto hkdf/webcrypto + createRequire.resolve + cjs builtin/import.meta/fs URL");
        const auto& reg = parsed.at("regression_apis").asArray();
        check(reg.size() == 5 && reg[0].asString() == "string:hé" && reg[1].asInt() == 0 &&
                  reg[2].asString() == "pi-exec-ok" && reg[3].asBool() &&
                  reg[4].asInt() == 0,
              "extension API exec + ui.setTheme/getAllThemes + Readable.setEncoding");
        const auto& szr = parsed.at("stream_zlib_readline").asArray();
        check(szr.size() == 14 &&
                  szr[0].asString() == "hello" && szr[1].asString() == "streamhello" &&
                  szr[2].asInt() == 0xcbf43926LL && szr[3].asString() == "pairdata" &&
                  szr[4].asString() == "ABORT_ERR" && szr[5].asString() == "ab" &&
                  szr[6].asString() == "w1w2" &&
                  szr[7].asString() == "hello" && szr[8].asString() == "hello" &&
                  szr[9].asString() == "Q?\x1b[3;2H\x1b[2K" &&
                  szr[10].asString() == "answer" &&
                  szr[11].asString() == "\x1b[3;2H\x1b[2K" &&
                  szr[12].asString() == "\x1b[A" && szr[13].asString() == "up",
              "m3 stream duplexPair/addAbortSignal/fromWeb + zlib callbacks/streams/crc32 + readline promises/ansi/keypress");
        const auto& isdk = parsed.at("image_sdk").asArray();
        check(isdk.size() == 7 && isdk[0].asInt() == 1 && isdk[1].asInt() == 1 &&
                  isdk[2].asInt() == 2 && isdk[3].asBool() && isdk[4].asBool() &&
                  isdk[5].asString() == "image/png" && isdk[6].asString() == "89504e470d0a1a0a",
              "m3 SDK resizeImage/convertToPng via host media ops");
        const auto& ac = parsed.at("agent_core").asArray();
        check(ac.size() == 8 &&
                  ac[0].asString() == "system,user,assistant,toolResult,assistant" &&
                  ac[1].asInt() == 1 && ac[2].asString() == "echo:hi" &&
                  ac[3].asString() == "done" &&
                  ac[4].asString().find("agent_start") != std::string::npos &&
                  ac[4].asString().find("tool_execution_start") != std::string::npos &&
                  ac[4].asString().find("tool_execution_update") != std::string::npos &&
                  ac[4].asString().find("tool_execution_end") != std::string::npos &&
                  ac[4].asString().find("message_update:text_delta") != std::string::npos &&
                  ac[4].asString().find("agent_end") != std::string::npos &&
                  !ac[5].asBool() && ac[6].asString() == "sys" && ac[7].asString() == "CTX",
              "pi-agent-core Agent event/tool loop + wrapToolDefinition");
        const auto& ah = parsed.at("agent_harness").asArray();
        check(ah.size() == 4 && ah[0].asString() == "hm" && ah[1].asString() == "ctx_tool" &&
                  ah[2].asString() == "call:ctx_tool,result:ctx_tool" && ah[3].asBool(),
              "pi-agent-core AgentHarness/InMemorySessionRepo hooks");
        const auto& p0x = parsed.at("p0_extra").asArray();
        bool p0ExtraAllTrue = p0x.size() == 112;
        for (size_t i = 0; i < p0x.size(); ++i) {
          const auto& item = p0x[i];
          if (!item.isBool() || !item.asBool()) {
            std::cerr << "p0_extra[" << i << "] not true: " << item.dump() << "\n";
            p0ExtraAllTrue = false;
          }
        }
        check(p0ExtraAllTrue, "P0 extension durable/packages/MCP/sqlite extras");
        const auto& p0 = parsed.at("p0").asArray();
        check(p0.size() == 39 &&
                  p0[0].asInt() == 2 && p0[1].asString() == "demo-skill" && !p0[2].asBool() &&
                  p0[3].asBool() && p0[4].asInt() == 2 && p0[5].asString() == "demo-skill" &&
                  !p0[6].isObject() && !p0[6].isString() && p0[7].asInt() == 20000 && p0[8].asInt() == 18 &&
                  p0[9].asInt() == 25 && p0[10].asBool() && p0[11].asBool() &&
                  p0[12].asBool() && p0[13].asBool() && p0[14].asString() == "GENSUMMARY" &&
                  p0[15].asString() == "USAGESUMMARY" && p0[16].asInt() > 0 &&
                  p0[17].asInt() > 0 && p0[18].asBool() &&
                  p0[19].asString().find("[User]: hi") != std::string::npos &&
                  p0[20].asBool() && !p0[21].asBool() && p0[22].asBool() &&
                  p0[23].asBool() && p0[24].asBool() && p0[25].asString() == "deferred_mcp" &&
                  p0[26].asBool() && p0[27].asBool() && p0[28].asInt() == 1 &&
                  p0[29].asString() == "testsrv" && p0[30].asInt() == 1 &&
                  p0[31].asString() == "mcp" && p0[32].asString() == "start:startup" &&
                  p0[33].asBool() && p0[34].asString() == "" &&
                  p0[35].asString() == "ext_extra,tool_search" && p0[36].asBool() &&
                  p0[37].asBool(),
              "P0 pi-coding-agent SDK: skills/compaction/trust/extensions");
        const auto& ssk = parsed.at("sdk_session").asArray();
        check(ssk.size() == 18 &&
                  ssk[0].asString() == "system,user,assistant" &&
                  ssk[1].asString() == "sdk_tool" && ssk[2].asString() == "has" &&
                  ssk[3].asString().find("session_start") != std::string::npos &&
                  ssk[3].asString().find("delta:session-reply") != std::string::npos &&
                  ssk[3].asString().find("turn_end") != std::string::npos &&
                  ssk[4].asBool() && ssk[5].asString() == "sm" &&
                  ssk[6].asString() == "sdk_tool" && ssk[7].asString() == "created-reply" &&
                  ssk[8].asInt() == 1 && ssk[9].asBool() && ssk[10].asInt() == 1 &&
                  ssk[11].asBool() && ssk[12].asInt() >= 2 && ssk[13].asString() == "stop" &&
                  ssk[14].asBool() && ssk[15].asString() == "sdk-sys" &&
                  ssk[16].asString() == "bridge-reply" && ssk[17].asString() == "host-tool",
              "pi-coding-agent AgentSession/createAgentSession/SessionManager/ModelRuntime host bridge");
        const auto& p2a = parsed.at("p2_agent").asArray();
        check(p2a.size() == 13 && p2a[0].asInt() == 2 && p2a[1].asInt() == 2 && p2a[2].asInt() == 2 &&
                  p2a[3].asString().find("m2/high/dyn-key/sid/sse/pi-agent-core/1234/function/function/function") != std::string::npos &&
                  p2a[3].asString().find("m3/high/dyn-key/sid/sse/pi-agent-core/1234/function/function/function") != std::string::npos &&
                  p2a[4].asString() == "system,user,assistant,toolResult,assistant" &&
                  p2a[5].asString() == "after:v=7" && p2a[6].asBool() && p2a[7].asBool() && p2a[8].asBool() &&
                  p2a[9].asString() == "number" &&
                  p2a[10].asString().find("end:true:after:v=7:false") != std::string::npos &&
                  p2a[10].asString().find("turn:toolUse|turn:stop") != std::string::npos &&
                  p2a[11].asString() == "high" && p2a[12].asString() == "second",
              "P2 pi-agent hooks/options/prepare/terminate");
        const auto& rtc = parsed.at("run_tool_call").asArray();
        check(rtc.size() == 25 &&
                  rtc[0].asString() == "{\"n\":42,\"tags\":[\"x\"],\"mode\":\"fast\",\"choice\":7,\"mutated\":true}" &&
                  !rtc[1].asBool() && rtc[2].asString() == "number" &&
                  rtc[3].asString() == "u1,awaited,u2,awaited" && rtc[4].asInt() == 2 &&
                  rtc[5].asBool() && rtc[6].asBool() && rtc[7].asInt() == 42 &&
                  rtc[8].asString().find("Validation failed for tool \"rtc_tool\":") != std::string::npos &&
                  rtc[8].asString().find("  - n: expected integer, got string") != std::string::npos &&
                  rtc[8].asString().find("  - tags.0: expected string, got object") != std::string::npos &&
                  rtc[8].asString().find("  - mode: expected one of \"fast\", \"slow\"") != std::string::npos &&
                  rtc[8].asString().find("  - extra: unknown field") != std::string::npos &&
                  rtc[8].asString().find("Received arguments:") != std::string::npos &&
                  rtc[9].asString() == "Tool \"zzz\" not found" &&
                  rtc[10].asString() == "Invalid arguments for tool \"rtc_tool\": Unexpected token" &&
                  rtc[11].asBool() &&
                  rtc[12].asString() == "blocked-by-hook" && rtc[13].asBool() && rtc[14].asBool() &&
                  rtc[15].asString().empty() && rtc[16].asString() == "Tool nope not found" &&
                  rtc[17].asString() == "orig" && rtc[18].asInt() == 1 && rtc[19].asInt() == 1 &&
                  rtc[20].asInt() == 1 && !rtc[21].asBool() && rtc[22].asBool() &&
                  rtc[23].asString() == "changed" && rtc[24].asString() == "orig",
              "P2 runToolCall/validation edge precision");
        const auto& rtce = parsed.at("run_tool_call_edges").asArray();
        check(rtce.size() == 13 &&
                  rtce[0].asString() == "Operation aborted" && rtce[1].asBool() && rtce[2].asBool() &&
                  rtce[3].asString().find("BEFORE_THROW") != std::string::npos && rtce[4].asBool() &&
                  rtce[5].asString().find("AFTER_THROW") != std::string::npos && rtce[6].asBool() && rtce[7].asString() == "number" &&
                  rtce[8].asString().find("UPDATE_FAIL") != std::string::npos && rtce[9].asBool() &&
                  rtce[10].asString() == "99" && rtce[11].asInt() == 99 &&
                  rtce[12].asString().find("MISSING_THROW") != std::string::npos,
              "runToolCall edge: pre-abort/hook throw/after throw/update reject/prepareArguments/missingToolError");
        const auto& p2p = parsed.at("p2_proxy").asArray();
        check(p2p.size() == 15 &&
                  p2p[0].asString().find("start|toolcall_start|toolcall_delta|toolcall_end|done") != std::string::npos &&
                  p2p[1].asString() == "toolUse" && p2p[2].asString() == "dyn:{\"value\":\"hi\"}" &&
                  p2p[5].asString() == "start|done" && p2p[6].asString() == "stop" &&
                  p2p[8].asString() == "high" &&
                  p2p[10].asString() == "start|error" && p2p[11].asString() == "error" &&
                  p2p[14].asString().find("Connection closed by proxy server") != std::string::npos,
              "P2 streamProxy true SSE parsing/tool namespace/unterminated/early EOF");
        const auto& p1 = parsed.at("p1").asArray();
        check(p1.size() == 43 &&
                  p1[0].asString().empty() && p1[1].asInt() == 0 && p1[2].asInt() == 1 &&
                  p1[3].asInt() >= 1 && p1[4].asBool() &&
                  p1[5].asString().find("stale-msg") != std::string::npos &&
                  p1[6].asInt() == 2 && p1[7].asString() == "a1" &&
                  p1[8].asString() == "a1" && p1[9].asString() == "high" && p1[10].asBool() &&
                  p1[11].asString() == "unknown" && p1[12].asBool() &&
                  p1[13].asInt() == 2 && p1[14].asString() == "low" &&
                  p1[15].asBool() && !p1[16].asBool() &&
                  p1[17].asBool() && p1[18].asString() == "p1sys" && p1[19].asString() == "sm" &&
                  p1[20].asInt() == 1 && p1[21].asString() == "p1:y" &&
                  p1[22].asInt() == 1 && p1[23].asString() == "p1-override" &&
                  p1[24].asBool() && p1[25].asString() == "p1cmd" && p1[26].asString() == "p1cmd-ok" &&
                  p1[27].asString() == "vv" &&
                  p1[28].asString().find("runner-stale") != std::string::npos &&
                  p1[29].asInt() == 3 && p1[30].asBool() && p1[31].asBool() &&
                  p1[32].asString() == "image/png" && p1[33].asString() == "image/jpeg" &&
                  !p1[34].isString() &&
                  p1[35].asBool() && p1[36].asBool() &&
                  p1[37].asBool() && p1[38].asBool() &&
                  p1[39].asBool() && p1[40].asInt() >= 1 &&
                  p1[41].asBool() && p1[42].asBool(),
              "P1 pi-coding-agent extension runtime/runner/loader/model resolver/AgentSessionRuntime/diff/mime");
        const auto& scm = parsed.at("sdk_compat").asArray();
        check(scm.size() == 20 && scm[0].asInt() == 2 &&
                  scm[1].asString() == "\x1b[38;2;255;0;0mhi\x1b[39m" &&
                  scm[2].asString() == "a,b" && scm[3].asInt() == 1 && scm[4].asBool() &&
                  scm[5].asInt() == 1 && scm[6].asInt() == 1 && scm[7].asBool() &&
                  scm[8].asBool() && scm[9].asInt() == 2 && scm[10].asInt() == 1 &&
                  scm[11].asString() == "x" && scm[12].asString() == "t" &&
                  scm[13].asInt() == 3 && scm[14].asString() == "compactionSummary" &&
                  scm[15].asString() == "high" && scm[16].asString() == "p" &&
                  scm[17].asString().find("edited") != std::string::npos &&
                  scm[18].asBool() && scm[19].asInt() == 0,
              "m3 SDK shim compat (structuredClone/Theme/pi-ai/pi-coding-agent/pi-durable + projection/convertToLlm)");
        const auto& flags = parsed.at("flags").asArray();
        check(flags.size() == 4 && flags[0].asString() == "undefined" &&
                  flags[1].asString() == "true" && flags[2].asString() == "undefined" &&
                  flags[3].asBool(),
              "m3 flag default undefined + default true + setTimeout handle unref");
        const auto& sc = parsed.at("spawn_child").asArray();
        check(sc.size() == 4 && sc[0].asBool() && sc[1].asString() == "out:hello" &&
                  sc[2].asString() == "err:done" && sc[3].asInt() == 0,
              "m3 child_process.spawn interactive stdio/spawn/close events");
        const auto& uc = parsed.at("util_child").asArray();
        check(uc.size() == 21 &&
                  uc[0].asString() == "1" && uc[1].asString() == "2" &&
                  uc[2].asBool() && uc[3].asString() == "x" && uc[4].asBool() &&
                  uc[5].asString() == "pos" && uc[6].asString() == "ERR_PARSE_ARGS_UNKNOWN_OPTION" &&
                  !uc[7].asBool() &&
                  uc[8].asString() == "text|plain|text/plain|utf-8|text/plain;charset=utf-8" &&
                  uc[9].asString() == "text/plain;charset=latin1" &&
                  uc[10].asString() == "\x1b[31mhi\x1b[39m" &&
                  uc[11].asString() == "\x1b[31m\x1b[1mhi\x1b[22m\x1b[39m" &&
                  uc[12].asString() == "hi" &&
                  uc[13].asString() == "function" && !uc[14].asBool() &&
                  uc[15].asString() == "hi" &&
                  uc[16].asString() == "a b" && uc[17].asString() == "envok" &&
                  !uc[18].asBool() && uc[19].asString() == "z" && uc[20].asString() == "ENOBUFS",
              "m3 util parseArgs/styleText/MIME/debuglog + child_process direct/env/async/maxBuffer");
        const auto& fsm = parsed.at("fs_more").asArray();
        check(fsm.size() == 12 &&
                  fsm[0].asString() == "src/b.ts,src/sub/c.ts" &&
                  fsm[1].asString() == "src/.dot.ts,src/b.ts,src/sub/c.ts" &&
                  fsm[2].asString() == "c" && fsm[3].asString() == "a" &&
                  fsm[4].asString() == "function" && fsm[5].asBool() &&
                  fsm[6].asString() == "function" && fsm[7].asString() == "function" &&
                  fsm[8].asString() == "function" && fsm[9].asBool() &&
                  fsm[10].asString() == "function" && fsm[11].asString() == "function",
              "m3 fs glob/cp/watch/openAsBlob/stats/realpath.native/promises");
        const auto& pw = parsed.at("path_win32").asArray();
        check(pw.size() == 13 &&
                  pw[0].asString() == "\\" && pw[1].asString() == ";" &&
                  pw[2].asString() == "C:\\foo\\baz" &&
                  pw[3].asString() == "C:\\foo\\baz" &&
                  pw[4].asString() == "..\\baz\\qux" &&
                  pw[5].asString() == "C:\\foo\\bar" &&
                  pw[6].asString() == "\\\\server\\share\\dir" &&
                  pw[7].asString() == "bar.txt" && pw[8].asString() == ".txt" &&
                  !pw[9].asBool() && pw[10].asString() == "C:\\" &&
                  pw[11].asString() == "\\\\?\\C:\\foo\\bar" && pw[12].asBool(),
              "m3 path.win32 implementation");
        const auto& tables = parsed.at("tables").asArray();
        check(tables[0].asString() == "ERR_PI_UNSUPPORTED" && tables[1].asBool() &&
                  tables[2].asBool() && tables[3].asBool() && tables[4].asBool() &&
                  tables[5].asString() == "ERR_PI_UNSUPPORTED" &&
                  tables[6].asString() == "ERR_PI_UNSUPPORTED" &&
                  tables[7].asString() == "ERR_PI_UNSUPPORTED",
              "m3 unsupported tables + ERR_PI_UNSUPPORTED for unsupported module/API");
        const auto& chord = parsed.at("chord").asArray();
        check(chord.size() == 4 &&
                  chord[0].asString() == "ERR_PI_UNSUPPORTED|@earendil-works/chord|@earendil-works/chord|true|true" &&
                  chord[1].asString() == "ERR_PI_UNSUPPORTED|@earendil-works/chord/context|@earendil-works/chord|true|true" &&
                  chord[2].asString() == "ERR_PI_UNSUPPORTED|@earendil-works/chord/sqlite/node|@earendil-works/chord|true|true" &&
                  chord[3].asString() == "ERR_PI_UNSUPPORTED|@earendil-works/chord|@earendil-works/chord|true|true",
              "chord placeholder virtual modules throw explicit ERR_PI_UNSUPPORTED diagnostics");
      }
    }
  }

  // M5 pi-tui / pi-coding-agent export compatibility shim smoke.
  {
    const fs::path shimWork = temp / "shim_work";
    const fs::path shimAgent = temp / "shim_agent";
    const fs::path shimExt = shimWork / ".pi" / "extensions" / "shims";
    fs::create_directories(shimExt);
    fs::create_directories(shimAgent);
    {
      std::ofstream out(shimExt / "index.js");
      out << R"JS(
import * as tui from "@earendil-works/pi-tui";
import * as coding from "@earendil-works/pi-coding-agent";
import * as ai from "@earendil-works/pi-ai";
import * as fs from "node:fs";
import * as readline from "node:readline";
import * as asyncHooks from "node:async_hooks";
import * as diagnostics from "node:diagnostics_channel";
import * as tty from "node:tty";
import * as v8 from "node:v8";
import * as vm from "node:vm";
import * as http from "node:http";
import * as https from "node:https";

export default function (pi) {
  const requiredTui = ["Text", "Box", "Spacer", "Container", "HStack", "VStack",
    "TruncatedText", "Input", "Editor", "CustomEditor", "SelectList", "SettingsList",
    "Markdown", "Loader", "CancellableLoader", "Image", "MouseRegion", "ScrollView",
    "TUI", "Key", "matchesKey", "parseKey", "decodePrintableKey", "isKeyRelease",
    "visibleWidth", "truncateToWidth", "wrapTextWithAnsi", "getCapabilities",
    "fuzzyFilter", "renderFakeCursor", "CURSOR_MARKER"];
  for (const name of requiredTui) {
    if (!(name in tui)) throw new Error("missing pi-tui export: " + name);
  }
  const requiredCoding = ["defineTool", "VERSION", "CONFIG_DIR_NAME", "getAgentDir",
    "withFileMutationQueue", "formatReadLineRange", "createReadTool", "createBashTool",
    "createEditTool", "createWriteTool", "createFindTool", "createGrepTool", "createLsTool",
    "createReadToolDefinition", "createBashToolDefinition", "createEditToolDefinition",
    "createWriteToolDefinition", "createFindToolDefinition", "createGrepToolDefinition",
    "createLsToolDefinition", "BorderedLoader", "DynamicBorder", "getMarkdownTheme",
    "getSettingsListTheme", "parseFrontmatter", "formatSize", "truncateHead", "truncateLine",
    "convertToLlm", "serializeConversation", "KeybindingsManager", "CustomEditor",
    "CURRENT_SESSION_VERSION", "VIRTUAL_MODEL_STATE_ENTRY", "migrateSessionEntries",
    "getLatestCompactionEntry", "buildContextEntries", "createSyntheticSourceInfo",
    "readStoredCredential", "hasTrustRequiringProjectResources", "createLocalBashOperations"];
  for (const name of requiredCoding) {
    if (!(name in coding)) throw new Error("missing pi-coding-agent export: " + name);
  }
  for (const name of ["Type", "StringEnum", "uuidv7", "calculateCost", "createAssistantMessageEventStream",
    "CACHE_WARMING_MAX_AGE_MS", "CACHE_WARMING_MAX_IDLE_AGE_MS", "CACHE_WARMING_MINIMUM_EXPECTED_SAVINGS",
    "CACHE_WARMING_IDLE_CONTINUATION_PROBABILITY", "evaluateCacheWarming", "getCacheWarmingDelayMs",
    "getCacheWarmingRequestOptions", "getPromptCacheTtlMs", "isCacheWarmingReplayable"]) {
    if (!(name in ai)) throw new Error("missing pi-ai export: " + name);
  }
  if (ai.CACHE_WARMING_MAX_AGE_MS !== 3600000 || ai.CACHE_WARMING_MAX_IDLE_AGE_MS !== 1800000 ||
      ai.CACHE_WARMING_MINIMUM_EXPECTED_SAVINGS !== 0.05 || ai.CACHE_WARMING_IDLE_CONTINUATION_PROBABILITY !== 0.15) {
    throw new Error("cache warming constants mismatch");
  }
  if (ai.getCacheWarmingDelayMs(10000) !== undefined || ai.getCacheWarmingDelayMs(300000) !== 270000) {
    throw new Error("getCacheWarmingDelayMs mismatch");
  }
  const warmModel = { api: "anthropic-messages", cost: { input: 3, output: 15, cacheRead: 0.3, cacheWrite: 3.75 }, promptCache: { short: 300, long: 3600 }, compat: {} };
  if (ai.getPromptCacheTtlMs(warmModel, undefined) !== 300000 ||
      ai.getPromptCacheTtlMs(warmModel, { cacheRetention: "long" }) !== 3600000 ||
      ai.getPromptCacheTtlMs(warmModel, { cacheRetention: "none" }) !== undefined ||
      ai.getPromptCacheTtlMs({}, undefined) !== undefined) {
    throw new Error("getPromptCacheTtlMs mismatch");
  }
  if (ai.isCacheWarmingReplayable(warmModel, { reasoning: true }) !== false ||
      ai.isCacheWarmingReplayable({ ...warmModel, compat: { forceAdaptiveThinking: true } }, { reasoning: true }) !== true ||
      ai.isCacheWarmingReplayable(warmModel, {}) !== true) {
    throw new Error("isCacheWarmingReplayable mismatch");
  }
  const warmOptions = ai.getCacheWarmingRequestOptions({ maxTokens: 100, maxRetries: 3, temperature: 0.2 }, "sig");
  if (warmOptions.maxTokens !== 1 || warmOptions.disableContinuation !== true || warmOptions.maxRetries !== 0 ||
      warmOptions.signal !== "sig" || warmOptions.temperature !== 0.2) {
    throw new Error("getCacheWarmingRequestOptions mismatch");
  }
  const warmEval = ai.evaluateCacheWarming(warmModel, 100000, "streaming");
  if (warmEval.phase !== "streaming" || warmEval.continuationProbability !== 1 ||
      Math.abs(warmEval.warmCost - 0.030015) > 1e-12 || Math.abs(warmEval.missCost - 0.345) > 1e-12 ||
      warmEval.action !== "warm" || warmEval.economicsAvailable !== true) {
    throw new Error("evaluateCacheWarming streaming mismatch: " + JSON.stringify(warmEval));
  }
  const idleEval = ai.evaluateCacheWarming(warmModel, 100000, "idle");
  if (idleEval.continuationProbability !== 0.15 ||
      Math.abs(idleEval.expectedSavings - (0.15 * 0.345 - 0.030015)) > 1e-12 || idleEval.action !== "stop") {
    throw new Error("evaluateCacheWarming idle mismatch: " + JSON.stringify(idleEval));
  }
  const unknownEval = ai.evaluateCacheWarming(warmModel, 0, "streaming");
  if (unknownEval.economicsAvailable !== false || unknownEval.action !== "stop") {
    throw new Error("evaluateCacheWarming unknown economics mismatch");
  }
  if (typeof fs.createReadStream !== "function") throw new Error("missing fs.createReadStream");
  if (typeof readline.createInterface !== "function") throw new Error("missing readline.createInterface");
  const lines = [];
  const text = new tui.Text("hello");
  if (tui.visibleWidth("a\x1b[31mb\x1b[0m") !== 2) throw new Error("visibleWidth ANSI");
  if (tui.truncateToWidth("abcdef", 4, "…") !== "abc…") throw new Error("truncateToWidth");
  if (new tui.Spacer(2).render(10).length !== 2) throw new Error("Spacer");
  if (!tui.matchesKey("\x1b", "escape")) throw new Error("matchesKey escape");
  if (tui.parseKey("\x1b[A").name !== "up") throw new Error("parseKey up");
  balance(pi, tui, coding);
  pi.registerCommand("shim-ok", {
    description: "shim smoke",
    async handler() {
      const als = new asyncHooks.AsyncLocalStorage();
      const alsStore = als.run({ v: 42 }, () => als.getStore() && als.getStore().v);
      let dcSeen = null;
      diagnostics.subscribe("pi:test", (msg) => { dcSeen = msg; });
      diagnostics.channel("pi:test").publish("hello");
      const vmResult = vm.runInNewContext("x + 1", { x: 4 });
      const v8Round = v8.deserialize(v8.serialize({ a: 1 }));
      const httpOk = typeof http.request === "function" && typeof https.request === "function" &&
        typeof http.createServer === "function" && typeof https.createServer === "function";
      const migrated = [
        { type: "session", id: "s1", timestamp: "t0", cwd: process.cwd(), version: 1 },
        { type: "message", timestamp: "t1", message: { role: "hookMessage", content: "a" } },
        { type: "compaction", timestamp: "t2", firstKeptEntryIndex: 1, summary: "sum" },
      ];
      coding.migrateSessionEntries(migrated);
      const authFile = process.cwd() + "/shim-auth.json";
      fs.writeFileSync(authFile, JSON.stringify({ prov: { type: "api_key", key: "sk-test" } }));
      const trustDir = process.cwd() + "/shim-trust";
      fs.mkdirSync(trustDir + "/.pi", { recursive: true });
      const trustBefore = coding.hasTrustRequiringProjectResources(trustDir);
      fs.writeFileSync(trustDir + "/.pi/settings.json", "{}");
      const trustAfter = coding.hasTrustRequiringProjectResources(trustDir);
      let localBashOut = "";
      const bashOps = coding.createLocalBashOperations();
      const bashRes = await bashOps.exec("printf LOCAL_OPS", process.cwd(), {
        onData: (chunk) => { localBashOut += Buffer.from(chunk).toString("utf8"); },
      });
      const synthetic = coding.createSyntheticSourceInfo("/x/y.js", { source: "ext", changelogPath: "/x/log" });
      return JSON.stringify({
        text: text.render(10)[0],
        key: tui.Key.ctrlShift("u"),
        md: new tui.Markdown("hi").render(10)[0],
        fm: coding.parseFrontmatter("---\na: 1\n---\nbody"),
        stream: fs.createReadStream(process.cwd() + "/.pi/extensions/shims/index.js").on("data", () => {}).constructor.name !== "",
        readline: typeof readline.createInterface(this).close === "function",
        ai: typeof ai.uuidv7() === "string" && typeof ai.StringEnum(["a"]).enum === "object",
        als: alsStore,
        dc: dcSeen,
        vm: vmResult,
        v8: v8Round && v8Round.a,
        tty: tty.isatty(0),
        http: httpOk,
        sessionVersion: coding.CURRENT_SESSION_VERSION,
        virtualEntry: coding.VIRTUAL_MODEL_STATE_ENTRY,
        migratedVersion: migrated[0].version,
        migratedIds: migrated.slice(1).every((e) => typeof e.id === "string" && e.id.length === 8 && "parentId" in e),
        migratedRole: migrated[1].message.role,
        compactionId: migrated[2].firstKeptEntryId === migrated[1].id,
        latestCompaction: coding.getLatestCompactionEntry(migrated) === migrated[2],
        contextBuilt: (() => {
          const built = coding.buildContextEntries(migrated, migrated[2].id);
          return Array.isArray(built) && built.length === 2 && built[0].id === migrated[2].id &&
            built[1].id === migrated[1].id;
        })(),
        authKey: coding.readStoredCredential("prov", authFile)?.key,
        authMissing: coding.readStoredCredential("nope", authFile) === undefined,
        trust: trustBefore === false && trustAfter === true,
        localBashCode: bashRes.exitCode,
        localBashOut,
        synthetic: synthetic.scope === "temporary" && synthetic.origin === "top-level" &&
          synthetic.source === "ext" && synthetic.changelogPath === "/x/log",
      });
    },
  });
}
function balance(pi, tui, coding) {
  const select = new tui.SelectList([{ label: "a", value: "a" }]);
  select.handleInput("\x1b[B");
  const settings = new tui.SettingsList([{ id: "x", label: "x" }]);
  settings.handleInput("\x1b[A");
  const loader = new tui.Loader(new tui.TUI(), undefined, "load");
  loader.start(); loader.stop();
  const input = new tui.Input(); input.handleInput("a");
  const editor = new tui.Editor(); editor.handleInput("b");
  const border = new coding.DynamicBorder(); border.render(8);
  const bl = new coding.BorderedLoader(new tui.TUI(), {}, "x"); bl.dispose();
  const tools = coding.createCodingTools("/tmp");
  if (tools.length !== 4) throw new Error("createCodingTools");
  tui.fuzzyFilter(["alpha", "beta"], "al");
  tui.wrapTextWithAnsi("abcdef", 3);
}
)JS";
    }
    PiExtHost shimHost(shimWork.string(), shimAgent.string(), true, {}, {}, {}, {}, true);
    check(shimHost.hasCommand("shim-ok"), "pi-tui/coding-agent shim extension loaded");
    Json shimCtx = Json::object();
    shimCtx.set("cwd", shimWork.string());
    pi::agent::CancelToken shimCancel;
    Json shimOut = shimHost.executeCommand("shim-ok", "", "/shim-ok", shimCtx, &shimCancel);
    check(shimOut.isString() && shimOut.asString().find("\"text\":\"hello\"") != std::string::npos,
          "pi-tui/coding-agent shim smoke command");
    if (shimOut.isString()) {
      Json parsed = Json::parse(shimOut.asString());
      check(parsed.isObject() && parsed.stringOr("key") == "ctrl+shift+u" &&
                parsed.stringOr("md") == "hi" && parsed.boolOr("readline", false) &&
                parsed.boolOr("stream", false) && parsed.boolOr("ai", false) &&
                parsed.intOr("als", 0) == 42 && parsed.stringOr("dc") == "hello" &&
                parsed.intOr("vm", 0) == 5 && parsed.intOr("v8", 0) == 1 &&
                !parsed.boolOr("tty", true) && parsed.boolOr("http", false) &&
                parsed.intOr("sessionVersion", 0) == 3 &&
                parsed.stringOr("virtualEntry") == "pi.virtual-model-state" &&
                parsed.intOr("migratedVersion", 0) == 3 && parsed.boolOr("migratedIds", false) &&
                parsed.stringOr("migratedRole") == "custom" && parsed.boolOr("compactionId", false) &&
                parsed.boolOr("latestCompaction", false) && parsed.boolOr("contextBuilt", false) &&
                parsed.stringOr("authKey") == "sk-test" && parsed.boolOr("authMissing", false) &&
                parsed.boolOr("trust", false) && parsed.intOr("localBashCode", -1) == 0 &&
                parsed.stringOr("localBashOut") == "LOCAL_OPS" && parsed.boolOr("synthetic", false),
            "pi-tui/coding-agent/M3-B shim behavior");
    }
    // QuickJS bytecode cache (M5): first load writes .qjs files, second host
    // load reuses them and remains functional.
    const fs::path bytecodeDir = shimAgent / "cache" / "pi-ext-js" / "bytecode";
    size_t qjsFiles = 0;
    std::error_code bec;
    if (fs::is_directory(bytecodeDir, bec)) {
      for (const auto& item : fs::directory_iterator(bytecodeDir, bec)) {
        if (item.path().extension() == ".qjs") ++qjsFiles;
      }
    }
    check(qjsFiles > 0, "quickjs bytecode cache files created");
    {
      PiExtHost shimHost2(shimWork.string(), shimAgent.string(), true, {}, {}, {}, {}, true);
      check(shimHost2.hasCommand("shim-ok"), "quickjs bytecode cache second load");
      Json shimCtx2 = Json::object();
      shimCtx2.set("cwd", shimWork.string());
      pi::agent::CancelToken cancel2;
      Json out2 = shimHost2.executeCommand("shim-ok", "", "/shim-ok", shimCtx2, &cancel2);
      check(out2.isString() && out2.asString().find("\"text\":\"hello\"") != std::string::npos,
            "quickjs bytecode cache second command");
    }
  }

  // Ported pi-rust Node compatibility fixtures (adapted subset). Each
  // *.fixture.js registers command "fixture" and its output is compared with
  // the Node-generated *.expected.json committed next to it.
  if (argc > 1) {
    const fs::path fixtureDir = argv[1];
    std::error_code fec;
    std::vector<fs::path> fixtures;
    for (const auto& entry : fs::directory_iterator(fixtureDir, fec)) {
      if (entry.path().filename().string().find(".fixture.js") != std::string::npos) {
        fixtures.push_back(entry.path());
      }
    }
    std::sort(fixtures.begin(), fixtures.end());
    for (const auto& fixture : fixtures) {
      const std::string code = readText(fixture);
      fs::path expectedPath = fixture;
      expectedPath.replace_filename(fixture.filename().string().substr(
          0, fixture.filename().string().size() - std::string(".fixture.js").size()) + ".expected.json");
      const std::string expected = readText(expectedPath);
      const fs::path fxWork = temp / ("fx_work_" + fixture.stem().string());
      const fs::path fxAgent = temp / ("fx_agent_" + fixture.stem().string());
      const fs::path fxExt = fxWork / ".pi" / "extensions" / "fixture";
      fs::create_directories(fxExt);
      fs::create_directories(fxAgent);
      {
        std::ofstream out(fxExt / "index.js");
        out << code;
      }
      PiExtHost fxHost(fxWork.string(), fxAgent.string(), true, {}, {}, {}, {}, true);
      check(fxHost.hasCommand("fixture"), ("node fixture command registered: " + fixture.filename().string()).c_str());
      Json context = Json::object();
      context.set("cwd", fxWork.string());
      pi::agent::CancelToken cancel;
      Json got = fxHost.executeCommand("fixture", "", "/fixture", context, &cancel);
      bool same = got.isString() && !expected.empty();
      if (same) {
        Json gotJson = Json::parse(got.asString());
        Json expJson = Json::parse(expected);
        same = gotJson.isObject() && expJson.isObject() && gotJson.dump() == expJson.dump();
        if (!same) {
          std::cerr << "node fixture mismatch (" << fixture.filename().string() << ")\n got: "
                    << got.asString() << "\n exp: " << expected << "\n";
        }
      } else {
        std::cerr << "node fixture invalid output (" << fixture.filename().string() << "): "
                  << got.dump() << "\n";
      }
      check(same, ("node fixture matches expected: " + fixture.filename().string()).c_str());
    }
  }

  fs::remove_all(temp, ec);
  if (!ok) {
    std::cerr << "pi_ext tests failed\n";
    return 1;
  }
  std::cout << "pi_ext tests passed\n";
  return 0;
}
