#include <algorithm>
#include <cmath>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "pi/ai/identity.hpp"
#include "config.hpp"
#include "keybindings.hpp"
#include "pi/runtime/crash_log.hpp"
#include "plugins/plugin_host.hpp"
#include "auth_cli.hpp"
#include "file_args.hpp"
#include "mcp.hpp"
#include "tool_search.hpp"
#include "ecosystem_cli.hpp"
#include "packages.hpp"
#include "prompt_history_store.hpp"
#include "media_tools.hpp"
#include "tui.hpp"
#include "pi/ai/tool_schema.hpp"
#include "pi/ai/schema_resolver.hpp"
#include "mcp_cli.hpp"
#include "pi/agent/agent.hpp"
#include "pi/ai/image_generation.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/overflow.hpp"
#include "pi/ai/stream_client.hpp"
#include "pi/runtime/auth.hpp"
#include "pi/runtime/runtime.hpp"
#include "pi/runtime/trust.hpp"
#include "pi/session/session.hpp"
#include "pi/session/prompt_templates.hpp"
#include "pi/session/prompt_history.hpp"
#include "pi/session/skills.hpp"
#include "pi/session/usage_totals.hpp"
#include "pi/tools/tools.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace pi::runtime {

using pi::agent::Agent;
using pi::agent::AgentEvent;
using pi::agent::AgentMessage;
using pi::agent::AgentOptions;
using pi::agent::CancelToken;
using pi::agent::QueueMode;
using pi::agent::RunResult;
using pi::agent::ToolResult;
using pi::ai::ContentBlock;
using pi::ai::ContentType;
using pi::ai::Json;

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string requireMessageText(const Json& command) {
  const Json* value = command.find("message");
  if (!value || !value->isString()) {
    throw std::runtime_error("Invalid arguments: 'message' must be a string");
  }
  return value->asString();
}

std::mutex g_outputMutex;
thread_local bool g_suppressOutput = false;

struct ScopedOutputSuppress {
  bool previous;
  ScopedOutputSuppress() : previous(g_suppressOutput) { g_suppressOutput = true; }
  ~ScopedOutputSuppress() { g_suppressOutput = previous; }
};

void writeLine(const Json& record) {
  if (g_suppressOutput) return;
  std::string line = record.dump();
  line.push_back('\n');
  std::lock_guard<std::mutex> lock(g_outputMutex);
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fflush(stdout);
}


std::string trimAscii(const std::string& value) {
  size_t start = 0;
  while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
  size_t end = value.size();
  while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(start, end - start);
}

std::string jsonMessageText(const Json& message) {
  const Json* content = message.find("content");
  if (!content) return "";
  if (content->isString()) return content->asString();
  std::string text;
  if (content->isArray()) {
    for (const auto& block : content->asArray()) {
      if (!block.isObject()) continue;
      if (block.stringOr("type") != "text") continue;
      text += block.stringOr("text");
    }
  }
  return text;
}

std::string escapeHtml(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string sanitizedTimestampForFile(const std::string& iso) {
  std::string out = iso;
  for (char& c : out) {
    if (c == ':' || c == '.') c = '-';
  }
  return out;
}

std::vector<Json> contentToJsonBlocks(const Json* content) {
  std::vector<Json> blocks;
  if (!content) return blocks;
  if (content->isString()) {
    Json b = Json::object();
    b.set("type", "text");
    b.set("text", content->asString());
    blocks.push_back(std::move(b));
  } else if (content->isArray()) {
    for (const auto& item : content->asArray()) blocks.push_back(item);
  }
  return blocks;
}

bool writeTextFile(const std::filesystem::path& path, const std::string& content,
                   std::string* error = nullptr) {
  std::error_code ec;
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot open file for writing: " + path.string();
    return false;
  }
  out << content;
  if (!out) {
    if (error) *error = "failed to write file: " + path.string();
    return false;
  }
  return true;
}

Json makeResponseBase(const std::optional<Json>& id, const std::string& command) {
  Json out = Json::object();
  if (id) out.set("id", *id);
  out.set("type", "response");
  out.set("command", command);
  return out;
}

void emitSuccess(const std::optional<Json>& id, const std::string& command,
                 const Json* data = nullptr) {
  Json out = makeResponseBase(id, command);
  out.set("success", true);
  if (data) out.set("data", *data);
  writeLine(out);
}

void emitError(const std::optional<Json>& id, const std::string& command,
               const std::string& message) {
  Json out = makeResponseBase(id, command);
  out.set("success", false);
  out.set("error", message);
  writeLine(out);
}

std::vector<ContentBlock> parseImages(const Json& command) {
  std::vector<ContentBlock> images;
  const Json* value = command.find("images");
  if (!value || value->isNull()) return images;
  if (!value->isArray()) throw std::runtime_error("Invalid arguments: 'images' must be an array");
  for (const auto& item : value->asArray()) {
    if (!item.isObject()) throw std::runtime_error("Invalid image object");
    const Json* data = item.find("data");
    const Json* mime = item.find("mimeType");
    if (!data || !data->isString() || !mime || !mime->isString()) {
      throw std::runtime_error("Invalid image object: data and mimeType must be strings");
    }
    images.push_back(ContentBlock::makeImage(data->asString(), mime->asString()));
  }
  return images;
}

AgentMessage makeUserMessage(const std::string& text, std::vector<ContentBlock> images) {
  std::vector<ContentBlock> blocks;
  blocks.push_back(ContentBlock::makeText(text));
  for (auto& image : images) blocks.push_back(std::move(image));
  if (blocks.size() == 1) return AgentMessage::makeUser(text);
  return AgentMessage::makeUser(std::move(blocks));
}

Json messageUpdateToJson(const AgentEvent& event) {
  Json wire = Json::object();
  wire.set("type", "message_update");
  pi::ai::Usage usage;
  if (event.message && event.message->assistant) usage = event.message->assistant->usage;
  wire.set("usage", pi::ai::usageToJson(usage));

  Json inner = Json::object();
  if (event.streamEvent) {
    inner = pi::agent::assistantStreamEventToJson(*event.streamEvent,
                                                  event.message ? &(*event.message) : nullptr);
  } else {
    inner.set("type", "unknown");
  }
  inner.erase("partial");
  if (inner.stringOr("type") == "toolcall_start") {
    const int index = static_cast<int>(inner.intOr("contentIndex", -1));
    if (event.message && event.message->assistant && index >= 0 &&
        index < static_cast<int>(event.message->assistant->content.size())) {
      const auto& block = event.message->assistant->content[static_cast<size_t>(index)];
      if (block.type == pi::ai::ContentType::ToolCall) {
        inner.set("id", block.toolCallId);
        inner.set("toolName", block.toolName);
      }
    }
  }
  wire.set("assistantMessageEvent", std::move(inner));
  return wire;
}


std::string generateSessionHtml(const pi::session::SessionStore& store) {
  std::string body;
  for (const auto& entry : store.entries()) {
    const std::string role = entry.isMessage() ? entry.messageRole() : entry.type;
    if (entry.type == "message") {
      const Json* message = entry.message();
      if (!message || !message->isObject()) continue;
      if (role == "system") continue;
      std::string text = jsonMessageText(*message);
      body += "<div class=\"message " + escapeHtml(role) + "\"><div class=\"role\">" +
              escapeHtml(role) + "</div>";
      if (!text.empty()) body += "<pre class=\"text\">" + escapeHtml(text) + "</pre>";
      if (role == "assistant") {
        for (const auto& block : contentToJsonBlocks(message->find("content"))) {
          if (!block.isObject()) continue;
          const std::string type = block.stringOr("type");
          if (type == "toolCall") {
            body += "<pre class=\"tool\">toolCall " + escapeHtml(block.stringOr("name")) + " " +
                    escapeHtml(block.find("arguments") ? block.at("arguments").dump() : "{}") +
                    "</pre>";
          } else if (type == "thinking") {
            const std::string thinking = block.stringOr("thinking");
            if (!thinking.empty()) {
              body += "<pre class=\"thinking\">" + escapeHtml(thinking) + "</pre>";
            }
          }
        }
      }
      body += "</div>";
    } else if (entry.type == "compaction") {
      body += "<div class=\"message compaction\"><div class=\"role\">compaction</div><pre class=\"text\">" +
              escapeHtml(entry.stringField("summary")) + "</pre></div>";
    } else if (entry.type == "branch_summary") {
      body += "<div class=\"message branch_summary\"><div class=\"role\">branch summary</div><pre class=\"text\">" +
              escapeHtml(entry.stringField("summary")) + "</pre></div>";
    }
  }
  Json data = Json::object();
  data.set("header", store.header().toJson());
  Json entries = Json::array();
  for (const auto& entry : store.entries()) entries.push(entry.raw);
  data.set("entries", std::move(entries));
  data.set("leafId", store.leafId() ? Json(*store.leafId()) : Json());
  std::string dataJson = data.dump();
  std::string escapedData;
  escapedData.reserve(dataJson.size());
  for (size_t i = 0; i < dataJson.size(); ++i) {
    if (dataJson[i] == '<' && i + 1 < dataJson.size() && dataJson[i + 1] == '/') {
      escapedData += "<\\/";
      ++i;
    } else {
      escapedData.push_back(dataJson[i]);
    }
  }
  std::ostringstream out;
  out << "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"UTF-8\">\n"
      << "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
      << "<title>pi-cpp Session Export</title>\n<style>\n"
      << "body{font-family:system-ui,-apple-system,sans-serif;background:#18181e;color:#e6e6e6;margin:0;padding:24px;}"
      << ".message{max-width:900px;margin:0 auto 16px;padding:12px 16px;border-radius:8px;background:#24242c;}"
      << ".message.user{background:#2a3040;}.message.assistant{background:#202820;}"
      << ".message.toolResult{background:#2c2620;}.message.compaction{background:#3a3320;}"
      << ".role{font-size:12px;text-transform:uppercase;letter-spacing:.08em;opacity:.6;margin-bottom:6px;}"
      << "pre{white-space:pre-wrap;word-wrap:break-word;margin:0;font-family:ui-monospace,monospace;font-size:13px;}"
      << ".thinking{opacity:.75;margin-top:8px;}.tool{margin-top:8px;color:#9fd3ff;}"
      << "</style>\n</head>\n<body>\n<h1 style=\"max-width:900px;margin:0 auto 20px;font-size:18px;\">Session "
      << escapeHtml(store.sessionId()) << "</h1>\n"
      << body << "\n<script id=\"session-data\" type=\"application/json\">" << escapedData
      << "</script>\n</body>\n</html>\n";
  return out.str();
}

class CoreCodemodeTool final : public pi::agent::Tool {
 public:
  using ExecuteFn = std::function<ToolResult(const std::string&, const Json&, CancelToken&,
                                               const pi::agent::ToolUpdateCallback&)>;
  explicit CoreCodemodeTool(ExecuteFn execute) : execute_(std::move(execute)) {}
  std::string name() const override { return "codemode"; }
  std::string label() const override { return "codemode"; }
  std::string description() const override {
    return "Run JavaScript in an isolated sandbox to call tools, batch independent calls, "
           "chain results, or filter large outputs.";
  }
  Json parameters() const override {
    Json schema = Json::object();
    schema.set("type", "object");
    Json properties = Json::object();
    Json code = Json::object();
    code.set("type", "string");
    code.set("description", "JavaScript source to execute. Use await tools.<namespace>.<tool>(args).");
    properties.set("code", std::move(code));
    schema.set("properties", std::move(properties));
    Json required = Json::array();
    required.push("code");
    schema.set("required", std::move(required));
    schema.set("additionalProperties", false);
    return schema;
  }
  std::string promptSnippet() const override { return "Run JavaScript that calls other tools"; }
  std::vector<std::string> promptGuidelines() const override {
    return {"Use codemode to batch independent tool calls (Promise.allSettled), chain them, or "
            "filter large output, instead of many separate calls."};
  }
  std::string exposure() const override { return "model-only"; }
  std::optional<bool> defaultActive() const override { return false; }
  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const pi::agent::ToolUpdateCallback& onUpdate) override {
    return execute_(toolCallId, args, cancel, onUpdate);
  }

 private:
  ExecuteFn execute_;
};

class RpcServer {
  struct PendingPromptRun {
    std::optional<Json> id;
    pi::agent::AgentMessage message;
    uint64_t sessionGeneration = 0;
  };

 public:
  explicit RpcServer(detail::RuntimeConfig config, detail::CliOptions cliOptions = {})
      : config_(std::move(config)), cliOptions_(std::move(cliOptions)) {
    schemaResolver_ = pi::ai::createHttpSchemaResolver();
    applyHttpSettings(config_);
    if (config_.warningEnabled("settings")) {
      for (const auto& diagnostic : config_.settingsDiagnostics) {
        std::cerr << "pi-cpp: settings: " << diagnostic << "\n";
      }
    }
    if (config_.warningEnabled("packages")) {
      for (const auto& diagnostic : config_.packageDiagnostics) {
        std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
      }
    }
    if (config_.warningEnabled("trust")) {
      for (const auto& diagnostic : config_.trustDiagnostics) {
        std::cerr << "pi-cpp: trust: " << diagnostic << "\n";
      }
    }
    if (config_.warningEnabled("plugins")) {
      for (const auto& diagnostic : config_.extensionDiagnostics) {
        std::cerr << "pi-cpp: plugins: " << diagnostic << "\n";
      }
    }
    if (config_.warningEnabled("themes")) {
      for (const auto& diagnostic : config_.themeDiagnostics) {
        std::cerr << "pi-cpp: themes: " << diagnostic << "\n";
      }
    }
    if (config_.warningEnabled("tui")) {
      for (const auto& diagnostic : config_.tuiDiagnostics) {
        std::cerr << "pi-cpp: tui: " << diagnostic << "\n";
      }
    }
    loadResources();
    if (!config_.noSession) initSession();

    baseRegistry_ = config_.registry;
    BuiltToolSet built = buildToolSet(config_, {}, false);
    pluginHost_ = std::move(built.pluginHost);
    syncExtensionRegistrations();
    mcp_ = std::move(built.mcp);
    deferredTools_ = std::move(built.deferred);
    toolCatalog_ = std::move(built.allTools);
    if (built.pendingActiveTools) pendingActiveTools_ = std::move(built.pendingActiveTools);
    captureMcpToolNames();

    if (config_.verbose) {
      std::ostringstream details;
      details << "pi-cpp: startup: provider="
              << (config_.hasModel ? config_.provider.id : "none")
              << " model=" << (config_.hasModel ? config_.model.id : "none")
              << " thinking=" << pi::agent::toString(config_.thinkingLevel)
              << " cwd=" << config_.cwd << " agent-dir=" << config_.agentDir
              << " session=" << (sessionFile_.empty() ? "ephemeral" : sessionFile_)
              << " plugins=" << (pluginHost_ ? pluginHost_->loadedCount() : 0);
      std::cerr << details.str() << "\n";
    }

    AgentOptions options;
    options.systemPrompt = config_.systemPrompt;
    options.cwd = activeCwd();
    options.provider = config_.provider;
    options.model = config_.model;
    options.thinkingLevel = config_.thinkingLevel;
    options.steeringMode = config_.steeringMode;
    options.followUpMode = config_.followUpMode;
    options.sessionId = config_.sessionId;
    options.thinkingBudgets = config_.thinkingBudgets;
    options.blockImages = config_.blockImages;
    options.maxTurns = config_.maxTurns;
    options.maxCost = config_.maxCost;
    options.tools = std::move(built.tools);
    options.beforeToolCall = combinedBeforeToolHook();
    options.afterToolCall = combinedAfterToolHook();
    options.externalSchemaResolver = schemaResolver_;
    options.messageEndHook = [this](const pi::agent::AgentMessage& message) {
      return runMessageEndHook(message);
    };
    options.streamFn = [this](const pi::ai::ProviderConfig& provider,
                              const pi::ai::Model& model,
                              const pi::ai::StreamRequest& request,
                              const pi::agent::StreamCallbacks& callbacks) {
      // The first model request is the handshake point: by the time it is
      // issued, the run has emitted its initial events, delivered any
      // initially queued steering, and its steering poll is sealed. Upstream
      // reaches the same point inside the prompt's microtask chain, which is
      // what keeps the next queued RPC command ordered after it.
      resolveRunReady();
      return piStreamFn(provider, model, request, callbacks);
    };
    options.onQueueChanged = [this](const std::vector<std::string>& steering,
                                    const std::vector<std::string>& followUp) {
      Json event = Json::object();
      event.set("type", "queue_update");
      Json steeringJson = Json::array();
      for (const auto& item : steering) steeringJson.push(std::string(item));
      Json followUpJson = Json::array();
      for (const auto& item : followUp) followUpJson.push(std::string(item));
      event.set("steering", std::move(steeringJson));
      event.set("followUp", std::move(followUpJson));
      emitLine(event);
    };
    agent_ = std::make_unique<Agent>(std::move(options));
    agent_->addEventListener([this](const AgentEvent& event) { onAgentEvent(event); });
    // Nested calls resolve against the full catalog (active tools plus deferred
    // and catalog-only tools), matching what `tools.execute` could reach before.
    agent_->setNestedToolsProvider([this]() {
      std::vector<pi::agent::ToolPtr> all;
      std::set<std::string> seen;
      auto add = [&](const pi::agent::ToolPtr& tool) {
        if (!tool) return;
        if (!seen.insert(tool->name()).second) return;
        all.push_back(tool);
      };
      for (const auto& tool : agent_->tools()) add(tool);
      for (const auto& tool : toolCatalog_) add(tool);
      if (deferredTools_) {
        for (const auto& entry : deferredTools_->entries()) add(entry.tool);
      }
      return all;
    });
    if (pendingActiveTools_) {
      applyActiveToolNames(*pendingActiveTools_);
      pendingActiveTools_.reset();
    } else {
      captureActiveToolNames();
    }
    applyToolSearchStateFromSession();
    if (sessionLoadedFromFile_) {
      syncStateFromSession();
    }
    rebuildPromptHistory();
    refreshPluginSnapshot();
    // Order matters: `project_trust` handlers may await UI dialogs
    // (ctx.ui.select) that only the command loop can answer, while every
    // synchronous dispatch below (session_start hook, resource discovery)
    // parks the command loop until the extension loop is free. If the trust
    // event were posted before them, its pending UI dialog would deadlock
    // against those dispatches. Post the trust event after all startup
    // synchronous dispatches, once the command loop is about to go live
    // (shutdown's uiShuttingDown_ plus the event await timeout remain the
    // fallbacks for unanswered dialogs).
    emitSessionLifecycle("session_start", "startup");
    extendResourcesFromExtensions("startup");
    refreshPluginSnapshot();
    emitProjectTrustEvent();
    cacheWarmingMode_ = config_.cacheWarming;
    startCacheWarmingThread();
  }

  ~RpcServer() {
    shutdown();
  }

  int runOneShot(const std::string& mode, const std::vector<std::string>& prompts,
                 const std::vector<ContentBlock>& initialImages = {}) {
    protocolOutput_ = (mode == "json");
    if (mode == "json") {
      Json header = session_ ? session_->header().toJson() : Json();
      if (!header.isObject() || !header.has("type")) {
        header = Json::object();
        header.set("type", "session");
        header.set("version", 3);
        header.set("id", config_.sessionId);
        header.set("timestamp", pi::session::nowIso8601());
        header.set("cwd", config_.cwd);
      }
      writeLine(header);
    }
    const std::string readiness = promptReadinessError();
    if (!readiness.empty()) {
      std::cerr << "pi-cpp: " << readiness << "\n";
      return 1;
    }
    for (size_t promptIndex = 0; promptIndex < prompts.size(); ++promptIndex) {
      const std::string& rawPrompt = prompts[promptIndex];
      try {
        const std::string expanded = expandInput(rawPrompt);
        syncMcpTools();
        if (promptIndex == 0) {
          pendingSystemPromptOverride_.clear();
          runBeforeAgentStartHook(expanded);
        }
        std::vector<ContentBlock> images;
        if (promptIndex == 0) images = initialImages;
        AgentMessage message = makeUserMessage(expanded, std::move(images));
        RunResult result = runAgentPromptWithRetry(
            [&]() { return agent_->prompt(message); });
        const bool aborted = result.stopReason == pi::ai::StopReason::Aborted;
        if (!aborted) {
          try {
            maybeAutoCompact();
          } catch (const std::exception& error) {
            std::cerr << "pi-cpp: auto-compaction failed: " << error.what() << "\n";
          }
        }
        emitAgentSettled(aborted);
      } catch (const std::exception& error) {
        std::cerr << "pi-cpp: " << error.what() << "\n";
        return 1;
      }
    }
    if (config_.outputSchema && !prompts.empty()) {
      auto collectText = [&]() {
        std::string text;
        const auto messages = agent_->messages();
        if (!messages.empty()) {
          const AgentMessage& last = messages.back();
          if (last.role == AgentMessage::Role::Assistant && last.assistant) {
            for (const auto& block : last.assistant->content) {
              if (block.type == ContentType::Text) text += block.text;
            }
          }
        }
        return text;
      };
      auto validate = [&](std::string* failure) -> bool {
        const std::string text = collectText();
        std::string parseError;
        Json parsed = Json::parse(text, &parseError);
        if (!parseError.empty()) {
          if (failure) *failure = "Response is not valid JSON: " + parseError;
          return false;
        }
        Json validated;
        std::string validationError;
        if (!pi::ai::validateJsonSchema(*config_.outputSchema, parsed, &validated,
                                        &validationError, nullptr, schemaResolver_)) {
          if (failure) *failure = validationError;
          return false;
        }
        return true;
      };
      std::string schemaError;
      bool valid = validate(&schemaError);
      for (int attempt = 0; !valid && attempt < 2; ++attempt) {
        const std::string correction =
            "Your previous response was not valid JSON matching the required output schema:\n" +
            schemaError +
            "\nRespond again with only valid JSON that matches the schema.";
        AgentMessage correctionMessage = makeUserMessage(correction, {});
        RunResult correctionResult = runAgentPromptWithRetry(
            [&]() { return agent_->prompt(correctionMessage); });
        if (correctionResult.stopReason == pi::ai::StopReason::Aborted) return 1;
        valid = validate(&schemaError);
      }
      if (!valid) {
        std::cerr << "Output schema validation failed: " << schemaError << "\n";
        return 4;
      }
    }
    if (mode == "text") {
      const auto messages = agent_->messages();
      if (!messages.empty()) {
        const AgentMessage& last = messages.back();
        if (last.role == AgentMessage::Role::Assistant && last.assistant) {
          const auto& assistant = *last.assistant;
          if (assistant.stopReason == pi::ai::StopReason::Error ||
              assistant.stopReason == pi::ai::StopReason::Aborted) {
            std::cerr << (assistant.errorMessage && !assistant.errorMessage->empty()
                              ? *assistant.errorMessage
                              : "Request " + pi::ai::toString(assistant.stopReason))
                      << "\n";
            return 1;
          }
          for (const auto& block : assistant.content) {
            if (block.type == ContentType::Text) {
              std::lock_guard<std::mutex> lock(g_outputMutex);
              std::fwrite(block.text.data(), 1, block.text.size(), stdout);
              std::fputc('\n', stdout);
              std::fflush(stdout);
            }
          }
          if (assistant.stopReason == pi::ai::StopReason::Length) {
            std::cerr << "Response was truncated: the model reached its output token limit.\n";
            return 1;
          }
        }
      }
    }
    return 0;
  }

  int run() {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    {
      std::lock_guard<std::mutex> lock(loopMutex_);
      commandThreadId_ = std::this_thread::get_id();
      inputEof_ = false;
      loopStopping_.store(false);
      extensionBarrierActive_ = false;
      pendingPromptPrepCount_ = 0;
      inputLines_.clear();
      deferredLines_.clear();
      postedTasks_.clear();
      pendingPromptRuns_.clear();
      sessionGeneration_ = 0;
      runReadyArmed_ = false;
      cacheWarmingLoopActive_.store(true);
    }
    // A dedicated reader keeps the command loop responsive to work posted by
    // extension command workers even while stdin is idle. The command loop
    // remains the only thread that mutates runtime state.
    std::thread inputThread([this]() {
      auto pushLines = [this](std::vector<std::string> lines, bool eof) {
        if (lines.empty() && !eof) return;
        {
          std::lock_guard<std::mutex> lock(loopMutex_);
          for (auto& line : lines) inputLines_.push_back(std::move(line));
          if (eof) inputEof_ = true;
        }
        loopCv_.notify_all();
      };
      std::string buffer;
      char chunk[4096];
      for (;;) {
#ifdef _WIN32
        int bytes = _read(_fileno(stdin), chunk, sizeof(chunk));
#else
        ssize_t bytes = ::read(STDIN_FILENO, chunk, sizeof(chunk));
#endif
        if (bytes > 0) {
          buffer.append(chunk, static_cast<size_t>(bytes));
          std::vector<std::string> lines;
          size_t start = 0;
          for (;;) {
            size_t newline = buffer.find('\n', start);
            if (newline == std::string::npos) break;
            std::string line = buffer.substr(start, newline - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(std::move(line));
            start = newline + 1;
          }
          buffer.erase(0, start);
          pushLines(std::move(lines), false);
        } else if (bytes == 0) {
          break;
        } else {
          if (errno == EINTR) continue;
          break;
        }
      }
      std::vector<std::string> tailLines;
      if (!buffer.empty()) {
        if (buffer.back() == '\r') buffer.pop_back();
        tailLines.push_back(std::move(buffer));
      }
      pushLines(std::move(tailLines), true);
    });

    for (;;) {
      std::function<void()> task;
      std::string line;
      PendingPromptRun pendingPrompt;
      bool haveTask = false;
      bool haveLine = false;
      bool havePendingPrompt = false;
      bool eof = false;
      {
        std::unique_lock<std::mutex> lock(loopMutex_);
        loopCv_.wait(lock, [this]() {
          return !postedTasks_.empty() ||
                 (!extensionBarrierActive_ && pendingPromptPrepCount_ == 0 &&
                  !deferredLines_.empty()) ||
                 !inputLines_.empty() ||
                 (!extensionBarrierActive_ && pendingPromptPrepCount_ == 0 &&
                  !pendingPromptRuns_.empty()) ||
                 inputEof_;
        });
        if (!postedTasks_.empty()) {
          task = std::move(postedTasks_.front());
          postedTasks_.pop_front();
          haveTask = true;
        } else if (!extensionBarrierActive_ && pendingPromptPrepCount_ == 0 &&
                   !deferredLines_.empty()) {
          line = std::move(deferredLines_.front());
          deferredLines_.pop_front();
          haveLine = true;
        } else if (!inputLines_.empty()) {
          std::string candidate = std::move(inputLines_.front());
          inputLines_.pop_front();
          if ((extensionBarrierActive_ || pendingPromptPrepCount_ > 0) &&
              !isUiControlLine(candidate)) {
            deferredLines_.push_back(std::move(candidate));
          } else {
            line = std::move(candidate);
            haveLine = true;
          }
        } else if (!extensionBarrierActive_ && pendingPromptPrepCount_ == 0 &&
                   !pendingPromptRuns_.empty()) {
          pendingPrompt = std::move(pendingPromptRuns_.front());
          pendingPromptRuns_.pop_front();
          havePendingPrompt = true;
        } else if (inputEof_) {
          eof = true;
        }
      }
      if (haveTask) {
        task();
        continue;
      }
      if (haveLine) {
        handleLine(line);
        continue;
      }
      if (havePendingPrompt) {
        executePendingPromptRun(std::move(pendingPrompt));
        continue;
      }
      if (eof) break;
    }
    loopStopping_.store(true);
    loopCv_.notify_all();
    if (inputThread.joinable()) inputThread.join();
    cacheWarmingLoopActive_.store(false);
    shutdown();
    return 0;
  }

 private:
  void requestActiveAbort() {
    for (;;) {
      if (agent_->isStreaming()) {
        agent_->abort();
        return;
      }
      {
        std::lock_guard<std::mutex> lock(runMutex_);
        if (!running_) return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  void persistEntry(const pi::session::SessionEntry& entry) {
    if (!session_ || !sessionActive_ || sessionFile_.empty()) return;
    std::error_code existsEc;
    if (!std::filesystem::exists(sessionFile_, existsEc)) {
      std::filesystem::path path(sessionFile_);
      if (path.has_parent_path()) {
        std::error_code dirEc;
        std::filesystem::create_directories(path.parent_path(), dirEc);
      }
      std::string headerError;
      if (!session_->writeHeaderToFile(sessionFile_, &headerError)) {
        std::cerr << "pi-cpp: failed to persist session header: " << headerError << "\n";
        return;
      }
    }
    std::string error;
    if (!session_->appendToFile(sessionFile_, entry, &error)) {
      std::cerr << "pi-cpp: failed to persist session entry: " << error << "\n";
    }
  }

  std::filesystem::path activeCwd() const {
    if (session_ && !session_->header().cwd.empty()) {
      return std::filesystem::path(session_->header().cwd);
    }
    return std::filesystem::path(config_.cwd);
  }

  std::filesystem::path sessionDirectory() const {
    if (!config_.sessionDir.empty()) return std::filesystem::path(config_.sessionDir);
    return pi::session::defaultSessionDir(config_.cwd, config_.sessionConfigDir);
  }

  std::string makeSessionFilePath(const std::string& sessionId) const {
    const std::string timestamp = sanitizedTimestampForFile(pi::session::nowIso8601());
    return (sessionDirectory() / (timestamp + "_" + sessionId + ".jsonl")).string();
  }

  void emitLine(const Json& record) {
    if (protocolOutput_) writeLine(record);
  }

  void initSession() {
    if (!config_.sessionPath.empty()) {
      const std::filesystem::path explicitPath(config_.sessionPath);
      std::error_code existsEc;
      const bool exists = std::filesystem::exists(explicitPath, existsEc) && !existsEc;
      std::error_code sizeEc;
      const bool empty = !exists ||
                         (std::filesystem::file_size(explicitPath, sizeEc) == 0 && !sizeEc);
      if (empty) {
        std::error_code dirEc;
        if (explicitPath.has_parent_path()) {
          std::filesystem::create_directories(explicitPath.parent_path(), dirEc);
        }
        std::optional<std::string> requestedId;
        if (!config_.sessionId.empty()) requestedId = config_.sessionId;
        session_ = std::make_unique<pi::session::SessionStore>(
            pi::session::SessionStore::create(config_.cwd, requestedId));
        config_.sessionId = session_->sessionId();
        sessionFile_ = config_.sessionPath;
        std::string error;
        if (!session_->writeHeaderToFile(sessionFile_, &error)) {
          std::cerr << "pi-cpp: cannot create session file: " << error << "\n";
          session_.reset();
          sessionFile_.clear();
          return;
        }
        sessionActive_ = true;
        config_.noSession = false;
        sessionLoadedFromFile_ = false;
        if (config_.hasModel && !config_.model.id.empty()) {
          const std::string providerId =
              config_.provider.id.empty() ? config_.model.provider : config_.provider.id;
          persistEntry(session_->appendModelChange(providerId, config_.model.id));
        }
        persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(config_.thinkingLevel)));
        if (!config_.sessionName.empty()) {
          persistEntry(session_->appendSessionInfo(config_.sessionName));
        }
        sessionName_ = config_.sessionName;
        return;
      }
      pi::session::SessionStore loaded;
      std::string error;
      if (!pi::session::SessionStore::loadFromFile(config_.sessionPath, loaded, &error)) {
        std::cerr << "pi-cpp: cannot load session: " << error << "\n";
        return;
      }
      session_ = std::make_unique<pi::session::SessionStore>(std::move(loaded));
      sessionFile_ = config_.sessionPath;
      sessionActive_ = true;
      config_.noSession = false;
      config_.sessionId = session_->sessionId();
      sessionLoadedFromFile_ = true;
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(sessionDirectory(), ec);
    if (ec) {
      std::cerr << "pi-cpp: cannot create session directory: " << ec.message() << "\n";
      return;
    }
    session_ = std::make_unique<pi::session::SessionStore>(
        pi::session::SessionStore::create(config_.cwd, config_.sessionId));
    config_.sessionId = session_->sessionId();
    sessionFile_ = makeSessionFilePath(config_.sessionId);
    std::string error;
    if (!session_->writeHeaderToFile(sessionFile_, &error)) {
      std::cerr << "pi-cpp: cannot create session file: " << error << "\n";
      session_.reset();
      sessionFile_.clear();
      return;
    }
    sessionActive_ = true;
    if (config_.hasModel && !config_.model.id.empty()) {
      const std::string providerId =
          config_.provider.id.empty() ? config_.model.provider : config_.provider.id;
      persistEntry(session_->appendModelChange(providerId, config_.model.id));
    }
    persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(config_.thinkingLevel)));
    if (!config_.sessionName.empty()) {
      persistEntry(session_->appendSessionInfo(config_.sessionName));
    }
    sessionName_ = config_.sessionName;
  }

  std::string renderProjectContext() const {
    if (config_.contextFiles.empty()) return {};
    std::string out = "Project-specific instructions and guidelines:";
    for (const auto& file : config_.contextFiles) {
      out += "\n\n<project_instructions path=\"" + file.path + "\">\n" + file.content +
             "\n</project_instructions>";
    }
    return out;
  }

  static std::string wrapSection(const std::string& tag, const std::string& content) {
    return "<" + tag + ">\n" + content + "\n</" + tag + ">";
  }

  Json composeSystemSections() {
    Json sections = Json::object();
    sections.set("preamble", config_.systemPrompt);
    std::string toolsText = "<tools>\n";
    if (agent_) {
      const auto toolDefs = agent_->toolDefinitions();
      for (const auto& def : toolDefs) {
        toolsText += "- " + def.name + ": " + def.description + "\n";
      }
    }
    toolsText += "</tools>";
    sections.set("tools", toolsText);
    if (agent_) {
      bool codemodeActive = false;
      for (const auto& tool : agent_->tools()) {
        if (tool && tool->name() == "codemode") {
          codemodeActive = true;
          break;
        }
      }
      if (codemodeActive) {
        std::string section = "<codemode>\n";
        section += "Use the codemode tool to run JavaScript that can call other tools. ";
        section += "Call tools with await tools.<name>(args) or await tools.<namespace>.<tool>(args). ";
        section += "Batch independent calls with Promise.allSettled, chain results, or filter large output.\n";
        if (config_.codemodeMode == "only") {
          section += "Codemode mode is only: call tools through codemode rather than directly.\n";
        }
        Json tools = Json::array();
        std::set<std::string> seen;
        auto addTool = [&](const pi::agent::ToolPtr& tool) {
          if (!tool) return;
          const std::string name = tool->name();
          if (name == "codemode" || tool->exposure() == "hidden") return;
          if (!seen.insert(name).second) return;
          tools.push(codemodeToolJson(tool));
        };
        for (const auto& tool : toolCatalog_) addTool(tool);
        for (const auto& tool : agent_->tools()) addTool(tool);
        if (deferredTools_) {
          for (const auto& entry : deferredTools_->entries()) addTool(entry.tool);
        }
        const size_t budget = config_.codemodeInlineBudget > 0
                                  ? static_cast<size_t>(config_.codemodeInlineBudget)
                                  : 8192u;
        std::string lines;
        size_t listed = 0;
        const size_t total = tools.asArray().size();
        for (const auto& item : tools.asArray()) {
          if (!item.isObject()) continue;
          std::string line = "- " + item.stringOr("name");
          const std::string ns = item.stringOr("namespace");
          if (!ns.empty()) line += " [" + ns + "]";
          std::string desc = item.stringOr("description");
          if (desc.size() > 120) desc = desc.substr(0, 117) + "...";
          if (!desc.empty()) line += ": " + desc;
          line += "\n";
          if (lines.size() + line.size() > budget && listed > 0) break;
          lines += line;
          ++listed;
        }
        if (listed == 0 && total == 0) {
          section += "No other tools are currently available.\n";
        } else {
          section += "Available tools:\n" + lines;
          if (listed < total) {
            section += "... (" + std::to_string(total - listed) + " more tools available via searchTools)\n";
          }
        }
        section += "</codemode>";
        sections.set("codemode", section);
      }
    }
    if (mcp_ && !config_.noMcp) {
      Json status = mcp_->statusJson();
      const Json* servers = status.find("servers");
      if (servers && servers->isArray() && !servers->asArray().empty()) {
        std::string section = "<mcp_servers>\n";
        size_t count = 0;
        for (const auto& server : servers->asArray()) {
          if (!server.isObject() || !server.boolOr("enabled", true)) continue;
          std::string line = "- " + server.stringOr("name", "unknown");
          const std::string state = server.stringOr("state");
          if (!state.empty()) line += " [" + state + "]";
          const std::string exposure = server.stringOr("exposure");
          if (!exposure.empty()) line += " exposure=" + exposure;
          const std::string error = server.stringOr("error");
          if (!error.empty()) line += " error=" + error;
          line += "\n";
          if (section.size() + line.size() > 4096 && count > 0) break;
          section += line;
          ++count;
        }
        section += "</mcp_servers>";
        if (count > 0) sections.set("mcp_servers", section);
      }
    }
    sections.set("rules", "Use the available tools when they help complete the task.");
    sections.set("docs", "Pi documentation and skills are available from the agent directory.");
    if (!config_.appendSystemPrompt.empty()) {
      std::string joined;
      for (const auto& item : config_.appendSystemPrompt) {
        if (item.empty()) continue;
        if (!joined.empty()) joined += "\n\n";
        joined += item;
      }
      if (!joined.empty()) sections.set("addendum", wrapSection("addendum", joined));
    }
    const std::string context = renderProjectContext();
    if (!context.empty()) sections.set("project_context", wrapSection("project_context", context));
    if (agent_) {
      const auto model = agent_->model();
      sections.set("model", "You are running on " + model.provider + "/" + model.id + ".");
    }
    sections.set("cwd", "Current working directory: " + activeCwd().string());
    const std::string skillsIndex = skills_.systemPromptIndex();
    if (!skillsIndex.empty()) sections.set("skills", skillsIndex);
    return sections;
  }

  static std::string renderSystemSections(const Json& sections) {
    std::string out;
    if (!sections.isObject()) return out;
    for (const auto& kv : sections.asObject()) {
      if (kv.second.isString() && !kv.second.asString().empty()) {
        if (!out.empty()) out += "\n\n";
        out += kv.second.asString();
      }
    }
    return out;
  }

  void refreshConfiguredSystemPrompt() {
    if (!agent_) return;
    agent_->setSystemPrompt(renderSystemSections(composeSystemSections()));
  }

  std::filesystem::path promptHistoryFilePath() const {
    return std::filesystem::path(config_.sessionConfigDir.empty() ? config_.piCppDir
                                                                  : config_.sessionConfigDir) /
           "prompt-history.jsonl";
  }

  void recordPromptHistory(const std::string& text) {
    promptHistory_.add(text);
    std::string historyError;
    if (!detail::appendPromptHistoryFile(promptHistoryFilePath(), text, config_.cwd, 1000,
                                         &historyError) &&
        !historyError.empty()) {
      std::cerr << "pi-cpp: prompt history: " << historyError << "\n";
    }
  }

  void rebuildPromptHistory() {
    pi::session::PromptHistory history;
    std::vector<std::string> diagnostics;
    detail::loadPromptHistoryFile(promptHistoryFilePath(), &history, 1000, &diagnostics);
    for (const auto& diagnostic : diagnostics) {
      std::cerr << "pi-cpp: prompt history: " << diagnostic << "\n";
    }
    if (session_) {
      const pi::session::PromptHistory sessionHistory = pi::session::PromptHistory::fromSession(*session_);
      for (const auto& entry : sessionHistory.entries()) history.add(entry.text);
    }
    promptHistory_ = std::move(history);
  }

  void resetSystemMessageState() {
    systemMessageJson_.reset();
    systemMessageTimestamp_ = 0;
    systemMessageEmitted_ = false;
    systemMessageInTranscript_ = false;
    sessionSystemPersisted_ = false;
    systemEmittedThisRun_ = false;
  }

  void syncStateFromSession() {
    if (!session_) return;
    agent_->setMessages({});
    agent_->setSystemPrompt(renderSystemSections(composeSystemSections()));
    pi::session::SessionContext ctx = pi::session::buildContext(*session_);
    applyLoadedContext(ctx);
    auto systemJson = pi::session::currentSystemMessageJson(*session_);
    if (!systemJson && (!ctx.systemContent.empty() || !ctx.sections.empty())) {
      Json fallback = Json::object();
      fallback.set("role", "system");
      fallback.set("content", ctx.systemContent);
      Json sections = Json::object();
      for (const auto& kv : ctx.sections) sections.set(kv.first, kv.second);
      fallback.set("sections", std::move(sections));
      fallback.set("timestamp", nowMs());
      systemJson = std::move(fallback);
    }
    if (systemJson) {
      systemMessageJson_ = *systemJson;
      systemMessageTimestamp_ = systemJson->intOr("timestamp", nowMs());
      systemMessageEmitted_ = true;
      systemMessageInTranscript_ = true;
      sessionSystemPersisted_ = true;
    } else {
      resetSystemMessageState();
    }
    systemEmittedThisRun_ = false;
    sessionName_ = session_->sessionName();
  }

  std::string expandInput(const std::string& text) const {
    std::string expanded;
    if (skills_.expandCommand(text, &expanded)) return expanded;
    if (promptTemplates_.expandCommand(text, &expanded)) return expanded;
    return text;
  }

  void applyHttpSettings(const detail::RuntimeConfig& cfg) {
    pi::ai::HttpGlobalOptions httpOptions;
    httpOptions.proxy = cfg.httpProxy;
    httpOptions.idleTimeoutMs = static_cast<long>(std::max<int64_t>(0, cfg.httpIdleTimeoutMs));
    pi::ai::setHttpGlobalOptions(httpOptions);
  }

  void loadResources() {
    pi::session::LoadSkillsOptions skillOptions;
    skillOptions.cwd = config_.cwd;
    skillOptions.agentDir = config_.sessionConfigDir.empty() ? config_.piCppDir
                                                            : config_.sessionConfigDir;
    skillOptions.skillPaths = config_.skillPaths;
    for (const auto& path : extensionSkillPaths_) skillOptions.skillPaths.push_back(path);
    skillOptions.excludedPaths = config_.skillExcludePaths;
    skillOptions.excludePatterns = config_.skillExcludePatterns;
    skillOptions.includeDefaults = !config_.noSkills;
    skillOptions.projectTrusted = config_.projectTrusted;
    skills_ = pi::session::SkillRegistry::load(skillOptions);

    pi::session::LoadPromptTemplatesOptions templateOptions;
    templateOptions.cwd = config_.cwd;
    templateOptions.agentDir = config_.sessionConfigDir.empty()
                                   ? std::filesystem::path(config_.piCppDir)
                                   : std::filesystem::path(config_.sessionConfigDir);
    if (!config_.agentDir.empty() &&
        std::filesystem::path(config_.agentDir) != templateOptions.agentDir) {
      templateOptions.fallbackAgentDir = config_.agentDir;
    }
    templateOptions.promptPaths = config_.promptTemplatePaths;
    for (const auto& path : extensionPromptPaths_) templateOptions.promptPaths.push_back(path);
    templateOptions.excludedPaths = config_.promptExcludePaths;
    templateOptions.excludePatterns = config_.promptExcludePatterns;
    templateOptions.includeDefaults = !config_.noPromptTemplates;
    templateOptions.projectTrusted = config_.projectTrusted;
    promptTemplates_ = pi::session::PromptTemplateRegistry::load(templateOptions);
  }

  void extendResourcesFromExtensions(const std::string& reason) {
    if (!pluginHost_) {
      loadResources();
      return;
    }
    extensionSkillPaths_.clear();
    extensionPromptPaths_.clear();
    extensionThemePaths_.clear();
    Json event = Json::object();
    event.set("type", "resources_discover");
    event.set("cwd", config_.cwd);
    event.set("reason", reason);
    Json result = pluginHost_->runHook("resources_discover", event);
    auto collectPaths = [](const Json& result, const char* key, std::vector<std::string>* out) {
      const Json* arr = result.find(key);
      if (!arr || !arr->isArray()) return;
      for (const auto& item : arr->asArray()) {
        std::string path;
        if (item.isString()) path = item.asString();
        else if (item.isObject()) path = item.stringOr("path");
        if (!path.empty() && std::find(out->begin(), out->end(), path) == out->end()) {
          out->push_back(path);
        }
      }
    };
    if (result.isObject()) {
      collectPaths(result, "skillPaths", &extensionSkillPaths_);
      collectPaths(result, "promptPaths", &extensionPromptPaths_);
      collectPaths(result, "themePaths", &extensionThemePaths_);
    }
    loadResources();
    if (agent_) refreshConfiguredSystemPrompt();
  }

  void persistToolSearchLoaded(const std::string& name) {
    if (!session_ || !sessionActive_ || sessionFile_.empty() || name.empty()) return;
    Json data = Json::object();
    data.set("tool", name);
    persistEntry(session_->appendCustom("pi-cpp.tool-search-loaded", data));
  }

  void applyToolSearchStateFromSession() {
    if (!deferredTools_) return;
    deferredTools_->resetLoaded();
    std::set<std::string> loaded;
    if (session_) {
      for (const auto* entry : session_->pathToLeaf()) {
        if (!entry || entry->type != "custom") continue;
        if (entry->raw.stringOr("customType") != "pi-cpp.tool-search-loaded") continue;
        const Json* data = entry->raw.find("data");
        if (!data || !data->isObject()) continue;
        const std::string name = data->stringOr("tool");
        if (!name.empty()) loaded.insert(name);
        if (const Json* list = data->find("tools"); list && list->isArray()) {
          for (const auto& item : list->asArray()) {
            if (item.isString()) loaded.insert(item.asString());
          }
        }
      }
    }
    auto entries = deferredTools_->entries();
    for (const auto& entry : entries) {
      if (!entry.tool) continue;
      const std::string name = entry.tool->name();
      if (loaded.count(name)) {
        deferredTools_->markLoaded(name);
        if (agent_) agent_->addTool(entry.tool);
      } else if (agent_) {
        agent_->removeTool(name);
      }
    }
  }

  struct BuiltToolSet {
    std::unique_ptr<detail::PluginHost> pluginHost;
    std::unique_ptr<detail::McpHost> mcp;
    std::shared_ptr<detail::DeferredToolRegistry> deferred;
    std::vector<pi::agent::ToolPtr> tools;
    std::vector<pi::agent::ToolPtr> allTools;
    std::optional<std::vector<std::string>> pendingActiveTools;
  };

  pi::tools::BashOptions bashOptionsForConfig(const detail::RuntimeConfig& cfg) const {
    pi::tools::BashOptions options(std::filesystem::path(cfg.cwd));
    options.configuredPath = cfg.shellPath;
    options.commandPrefix = cfg.shellCommandPrefix;
    return options;
  }

  Json codemodeToolJson(const pi::agent::ToolPtr& tool) const {
    Json item = Json::object();
    if (!tool) return item;
    item.set("name", tool->name());
    item.set("label", tool->label());
    item.set("description", tool->description());
    item.set("parameters", tool->parameters());
    const std::string snippet = tool->promptSnippet();
    if (!snippet.empty()) item.set("promptSnippet", snippet);
    const auto guidelines = tool->promptGuidelines();
    if (!guidelines.empty()) {
      Json arr = Json::array();
      for (const auto& line : guidelines) arr.push(line);
      item.set("promptGuidelines", std::move(arr));
    }
    const Json outputSchema = tool->outputSchema();
    if (!outputSchema.isNull()) item.set("outputSchema", outputSchema);
    const std::string ns = tool->namespaceName();
    if (!ns.empty()) item.set("namespace", ns);
    const std::string exposure = tool->exposure();
    if (!exposure.empty()) item.set("exposure", exposure);
    if (const auto defaultActive = tool->defaultActive()) item.set("defaultActive", *defaultActive);
    const Json reaches = tool->reachesTools();
    if (!reaches.isNull()) item.set("reachesTools", reaches);
    return item;
  }

  Json latestCodemodeStore() const {
    Json store = Json::object();
    if (!session_) return store;
    for (const auto& entry : session_->entries()) {
      if (entry.type != "custom") continue;
      if (entry.stringField("customType") != "codemode-store") continue;
      const Json* data = entry.raw.find("data");
      if (!data || !data->isObject()) continue;
      const Json* saved = data->find("store");
      if (saved && saved->isObject()) store = *saved;
    }
    return store;
  }

  Json buildCodemodeParams(const std::string& code, const std::string& toolCallId) const {
    Json params = Json::object();
    params.set("code", code);
    params.set("captureErrors", true);
    params.set("toolCallId", toolCallId);
    params.set("cwd", activeCwd().string());
    params.set("timeoutMs", config_.codemodeTimeoutMs);
    params.set("memoryLimitMb", config_.codemodeMemoryLimitMb);
    params.set("store", latestCodemodeStore());
    if (pluginHost_) {
      params.set("flagValues", pluginHost_->effectiveFlagValues());
      Json flags = Json::array();
      for (const auto& flag : pluginHost_->registeredFlags()) flags.push(flag);
      params.set("flags", std::move(flags));
      Json commands = Json::array();
      for (const auto& command : pluginHost_->commands()) {
        Json item = Json::object();
        item.set("name", command.name);
        item.set("description", command.description);
        if (!command.argumentHint.empty()) item.set("argumentHint", command.argumentHint);
        if (!command.extensionName.empty()) item.set("extensionName", command.extensionName);
        commands.push(std::move(item));
      }
      params.set("commands", std::move(commands));
    } else {
      params.set("flagValues", Json::object());
      params.set("flags", Json::array());
      params.set("commands", Json::array());
    }
    Json tools = Json::array();
    std::set<std::string> seen;
    auto addTool = [&](const pi::agent::ToolPtr& tool) {
      if (!tool) return;
      const std::string name = tool->name();
      if (name == "codemode" || tool->exposure() == "hidden") return;
      if (!seen.insert(name).second) return;
      tools.push(codemodeToolJson(tool));
    };
    for (const auto& tool : toolCatalog_) addTool(tool);
    if (agent_) {
      for (const auto& tool : agent_->tools()) addTool(tool);
    }
    if (deferredTools_) {
      for (const auto& entry : deferredTools_->entries()) addTool(entry.tool);
    }
    params.set("tools", std::move(tools));
    Json models = Json::array();
    for (const auto* model : detail::availableAllModels(config_)) {
      if (model) models.push(detail::modelToJson(*model));
    }
    params.set("models", std::move(models));
    Json activeTools = Json::array();
    for (const auto& name : activeToolNames_) activeTools.push(name);
    params.set("activeTools", std::move(activeTools));
    params.set("settings", settingsSummary());
    if (mcp_) {
      Json status = mcp_->statusJson();
      const Json* servers = status.find("servers");
      params.set("mcpServers", servers && servers->isArray() ? *servers : Json::array());
    } else {
      params.set("mcpServers", Json::array());
    }
    return params;
  }

  ToolResult executeCoreCodemodeScript(const std::string& toolCallId, const Json& args,
                                       CancelToken& cancel,
                                       const pi::agent::ToolUpdateCallback&) {
    if (!pluginHost_) return ToolResult::error("codemode: extension host is not available");
    const Json* codeValue = args.find("code");
    if (!codeValue || !codeValue->isString()) {
      return ToolResult::error("Invalid arguments: 'code' must be a string");
    }
    const auto started = std::chrono::steady_clock::now();
    Json start = pluginHost_->startCodemodeJob(buildCodemodeParams(codeValue->asString(), toolCallId));
    if (const Json* error = start.find("error"); error && error->isString()) {
      return ToolResult::error("codemode: " + error->asString());
    }
    const int jobId = static_cast<int>(start.intOr("jobId", 0));
    if (jobId <= 0) return ToolResult::error("codemode: failed to start worker");
    Json poll = Json::object();
    bool aborted = false;
    while (true) {
      if (cancel.isCancelled()) {
        aborted = true;
        pluginHost_->disposeCodemodeJob(jobId);
        break;
      }
      poll = pluginHost_->pollCodemodeJob(jobId);
      if (poll.boolOr("done", false)) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!aborted) pluginHost_->disposeCodemodeJob(jobId);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - started)
                               .count();
    std::ostringstream seconds;
    seconds << std::fixed << std::setprecision(2) << (static_cast<double>(elapsedMs) / 1000.0);
    auto appendLogs = [](std::string& text, const Json* logs) {
      if (!logs || !logs->isArray() || logs->asArray().empty()) return;
      text += "Console output:\n";
      for (const auto& line : logs->asArray()) {
        if (line.isString()) text += line.asString();
        else text += line.dump();
        text += "\n";
      }
    };
    auto makeDetails = [](const Json* result) {
      Json details = Json::object();
      if (result) {
        if (const Json* calls = result->find("calls"); calls) details.set("calls", *calls);
        else if (const Json* toolCalls = result->find("toolCalls"); toolCalls) {
          details.set("calls", *toolCalls);
        }
      }
      if (!details.has("calls")) details.set("calls", Json::array());
      return details;
    };
    auto persistStore = [&](const Json* result) {
      if (!result || !session_ || !sessionActive_) return;
      const Json* store = result->find("store");
      if (!store || !store->isObject()) return;
      Json data = Json::object();
      data.set("store", *store);
      persistEntry(session_->appendCustom("codemode-store", data));
    };
    if (aborted) {
      ToolResult out;
      out.content.push_back(ContentBlock::makeText("Script failed\nWall time " + seconds.str() +
                                                   " seconds\nScript error:\nOperation aborted"));
      out.details = makeDetails(nullptr);
      out.isError = true;
      return out;
    }
    const Json* result = poll.find("result");
    const bool jobOk = poll.boolOr("ok", false);
    if (!jobOk) {
      std::string message = poll.stringOr("error", "codemode: script failed");
      if (message.rfind("codemode: ", 0) == 0) message = message.substr(9);
      std::string text = "Script failed\nWall time " + seconds.str() + " seconds\n";
      appendLogs(text, result ? result->find("logs") : nullptr);
      text += "Script error:\n" + message;
      ToolResult out;
      out.content.push_back(ContentBlock::makeText(text));
      out.details = makeDetails(result);
      out.isError = true;
      return out;
    }
    persistStore(result);
    const bool workerOk = result && result->isObject() ? result->boolOr("ok", true) : true;
    const Json* logs = result ? result->find("logs") : nullptr;
    if (!workerOk) {
      std::string message = result ? result->stringOr("error", "script failed") : "script failed";
      std::string text = "Script failed\nWall time " + seconds.str() + " seconds\n";
      appendLogs(text, logs);
      text += "Script error:\n" + message;
      ToolResult out;
      out.content.push_back(ContentBlock::makeText(text));
      out.details = makeDetails(result);
      out.isError = true;
      return out;
    }
    std::string text = "Script completed\nWall time " + seconds.str() + " seconds\n";
    appendLogs(text, logs);
    std::vector<ContentBlock> images;
    std::string output;
    auto appendValue = [&](auto&& self, const Json& value) -> void {
      if (value.isString()) {
        output += value.asString();
        return;
      }
      if (value.isObject()) {
        const std::string type = value.stringOr("type");
        if (type == "text") {
          output += value.stringOr("text");
          return;
        }
        if (type == "image") {
          images.push_back(ContentBlock::makeImage(value.stringOr("data"),
                                                   value.stringOr("mimeType", "image/png")));
          return;
        }
      }
      if (value.isArray() && !value.asArray().empty()) {
        bool allBlocks = true;
        for (const auto& item : value.asArray()) {
          if (!item.isObject() || item.stringOr("type").empty()) {
            allBlocks = false;
            break;
          }
        }
        if (allBlocks) {
          for (const auto& item : value.asArray()) self(self, item);
          return;
        }
      }
      output += value.isNull() ? "null" : value.dump();
    };
    const bool hasValue = result && result->isObject() && result->boolOr("hasValue", false);
    if (hasValue && result) {
      if (const Json* value = result->find("value")) {
        appendValue(appendValue, *value);
      }
    }
    if (hasValue) text += "Output:\n";
    text += output;
    constexpr size_t kMaxOutputChars = 100000;
    if (text.size() > kMaxOutputChars) {
      text.resize(kMaxOutputChars);
      text += "\n... (output truncated)";
    }
    ToolResult out;
    out.content.push_back(ContentBlock::makeText(text));
    for (auto& image : images) out.content.push_back(std::move(image));
    out.details = makeDetails(result);
    return out;
  }

  BuiltToolSet buildToolSet(const detail::RuntimeConfig& cfg,
                            const std::set<std::string>& previousActive, bool reload) {
    BuiltToolSet built;
    pi::tools::ReadToolOptions readOptions;
    readOptions.autoResizeImages = cfg.imageAutoResize;
    auto defaultTools = pi::tools::createDefaultTools(
        cfg.cwd, bashOptionsForConfig(cfg), readOptions);
    std::set<std::string> reservedToolNames;
    for (const auto& tool : defaultTools) {
      if (tool) reservedToolNames.insert(tool->name());
    }
    reservedToolNames.insert("generate_images");
    reservedToolNames.insert("classify");
    reservedToolNames.insert("codemode");
    if (detail::hasMediaModel(cfg.registry, cfg.disabledProviders, "image")) {
      defaultTools.push_back(detail::createGenerateImagesTool(
          cfg.registry, cfg.disabledProviders, cfg.sessionId));
    }
    if (detail::hasMediaModel(cfg.registry, cfg.disabledProviders, "classifier")) {
      defaultTools.push_back(detail::createClassifyTool(
          cfg.registry, cfg.disabledProviders, cfg.sessionId));
    }
    auto codemodeTool = std::make_shared<CoreCodemodeTool>(
        [this](const std::string& toolCallId, const Json& args, CancelToken& cancel,
               const pi::agent::ToolUpdateCallback& onUpdate) {
          return executeCoreCodemodeScript(toolCallId, args, cancel, onUpdate);
        });
    const bool codemodeBuiltinEnabled = detail::builtinExtensionActive(cfg, "codemode");
    if (codemodeBuiltinEnabled) defaultTools.push_back(codemodeTool);
    const std::string extensionAgentDir =
        cfg.sessionConfigDir.empty() ? cfg.piCppDir : cfg.sessionConfigDir;
    built.pluginHost = std::make_unique<detail::PluginHost>(
        cfg.cwd, extensionAgentDir, !cfg.noExtensions, reservedToolNames,
        cfg.extensionPaths, cfg.extensionExcludePaths, cfg.extensionExcludePatterns,
        cfg.projectTrusted, cfg.cliExtensionPaths);
    built.pluginHost->setUiHandler([this](const std::string& method, const Json& params) {
      return handleExtensionUiRequest(method, params);
    });
    built.pluginHost->setHostBridge([this](const std::string& op, const Json& params) {
      return pluginHostBridge(op, params);
    });
    for (const auto& diagnostic : built.pluginHost->applyFlagValues(cliOptions_.extensionFlags)) {
      std::cerr << "pi-cpp: plugin flags: " << diagnostic << "\n";
    }
    built.pendingActiveTools = built.pluginHost->takePendingActiveTools();
    for (auto& tool : built.pluginHost->tools()) defaultTools.push_back(tool);

    std::set<std::string> mcpReservedToolNames = reservedToolNames;
    for (const auto& tool : defaultTools) {
      if (tool) mcpReservedToolNames.insert(tool->name());
    }
    auto mcpAuthResolver = [&cfg](const std::string& providerId) -> std::string {
      const pi::ai::ProviderConfig* provider = cfg.registry.findProvider(providerId);
      return provider ? provider->apiKey : std::string();
    };
    const bool mcpBuiltinEnabled = detail::builtinExtensionActive(cfg, "mcp");
    built.mcp = std::make_unique<detail::McpHost>(
        cfg.cwd, extensionAgentDir, cfg.agentDir, !cfg.noMcp && mcpBuiltinEnabled,
        cfg.projectTrusted, mcpReservedToolNames, mcpAuthResolver,
        built.pluginHost->registeredMcpServers());
    built.mcp->setSamplingHandler([&cfg](const Json& params) -> Json {
      const pi::ai::Model* model = nullptr;
      if (cfg.hasModel && !cfg.model.id.empty()) {
        model = cfg.registry.findModel(cfg.model.provider, cfg.model.id);
      }
      if (!model) {
        for (const auto* candidate : cfg.registry.chatModels()) {
          if (!candidate) continue;
          model = candidate;
          break;
        }
      }
      if (!model) throw std::runtime_error("No model available for MCP sampling");
      const pi::ai::ProviderConfig* provider = cfg.registry.findProvider(model->provider);
      if (!provider) throw std::runtime_error("Provider not found for MCP sampling: " + model->provider);
      pi::ai::StreamRequest request;
      if (const Json* systemPrompt = params.find("systemPrompt");
          systemPrompt && systemPrompt->isString()) {
        request.systemPrompt = systemPrompt->asString();
      }
      if (const Json* maxTokens = params.find("maxTokens"); maxTokens && maxTokens->isNumber()) {
        request.maxTokens = static_cast<int64_t>(maxTokens->asDouble());
      }
      if (const Json* messages = params.find("messages"); messages && messages->isArray()) {
        for (const auto& item : messages->asArray()) {
          if (!item.isObject()) continue;
          const std::string role = item.stringOr("role");
          if (role != "user" && role != "assistant") continue;
          pi::ai::ChatMessage message;
          message.role = role;
          const Json* content = item.find("content");
          auto appendBlock = [&](const Json& block) {
            if (!block.isObject()) return;
            if (block.stringOr("type") == "text") {
              message.content.push_back(pi::ai::ContentBlock::makeText(block.stringOr("text")));
            } else if (block.stringOr("type") == "image") {
              message.content.push_back(pi::ai::ContentBlock::makeImage(
                  block.stringOr("data"), block.stringOr("mimeType")));
            }
          };
          if (content && content->isString()) {
            message.content.push_back(pi::ai::ContentBlock::makeText(content->asString()));
          } else if (content && content->isArray()) {
            for (const auto& block : content->asArray()) appendBlock(block);
          } else if (content && content->isObject()) {
            appendBlock(*content);
          }
          request.messages.push_back(std::move(message));
        }
      }
      pi::ai::StreamClient client;
      auto result = client.stream(*provider, *model, request);
      if (!result.ok) {
        throw std::runtime_error(result.error.empty() ? "MCP sampling model request failed"
                                                       : result.error);
      }
      std::string text;
      for (const auto& block : result.message.content) {
        if (block.type == pi::ai::ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        }
      }
      Json content = Json::object();
      content.set("type", "text");
      content.set("text", text);
      Json out = Json::object();
      out.set("role", "assistant");
      out.set("content", std::move(content));
      out.set("model", model->id);
      out.set("stopReason", "endTurn");
      return out;
    });
    for (auto& tool : built.mcp->tools()) defaultTools.push_back(tool);

    // Split direct tools from deferred/codemode tools.
    built.deferred = std::make_shared<detail::DeferredToolRegistry>();
    {
      const auto& pluginExposures = built.pluginHost->toolExposures();
      const auto& mcpExposures = built.mcp->toolExposures();
      std::vector<pi::agent::ToolPtr> directTools;
      directTools.reserve(defaultTools.size());
      for (const auto& tool : defaultTools) {
        if (!tool) continue;
        const std::string name = tool->name();
        std::string exposure = "direct";
        if (const auto it = pluginExposures.find(name); it != pluginExposures.end()) {
          exposure = it->second;
        } else if (const auto mcpIt = mcpExposures.find(name); mcpIt != mcpExposures.end()) {
          exposure = mcpIt->second;
        }
        if (exposure == "hidden") {
          continue;
        }
        if (!cfg.noTools && (exposure == "deferred" || exposure == "codemode")) {
          std::string ns;
          if (name.rfind("mcp__", 0) == 0) {
            const size_t sep = name.find("__", 5);
            ns = sep == std::string::npos ? name.substr(5) : name.substr(5, sep - 5);
          }
          built.deferred->add(tool, exposure, ns);
        } else {
          directTools.push_back(tool);
        }
      }
      defaultTools = std::move(directTools);
    }
    const bool toolSearchBuiltinEnabled = detail::builtinExtensionActive(cfg, "tool-search");
    pi::agent::ToolPtr toolSearchTool = detail::createToolSearchTool(
        built.deferred, [this](const pi::agent::ToolPtr& tool) {
          if (agent_ && tool) {
            agent_->addTool(tool);
            activeToolNames_.insert(tool->name());
            refreshPluginSnapshot();
          }
          if (tool) persistToolSearchLoaded(tool->name());
        });
    if (toolSearchBuiltinEnabled) defaultTools.push_back(toolSearchTool);
    built.allTools = defaultTools;
    for (const auto& entry : built.deferred->entries()) {
      if (entry.tool) built.allTools.push_back(entry.tool);
    }

    std::vector<std::string> availableNames;
    availableNames.reserve(defaultTools.size());
    for (const auto& tool : defaultTools) {
      if (tool) availableNames.push_back(tool->name());
    }
    std::vector<std::string> selectedNames = detail::filterToolNames(cfg, availableNames);
    if (reload) {
      bool modifiersOnly = !cfg.toolPatterns.empty();
      for (const auto& entry : cfg.toolPatterns) {
        if (entry.empty() || (entry[0] != '+' && entry[0] != '-')) {
          modifiersOnly = false;
          break;
        }
      }
      const bool plainAllowlist = !cfg.toolPatterns.empty() && !modifiersOnly;
      if (!cfg.noTools && !plainAllowlist) {
        std::set<std::string> selectedSet(selectedNames.begin(), selectedNames.end());
        std::set<std::string> availableSet(availableNames.begin(), availableNames.end());
        for (const auto& name : previousActive) {
          if (!availableSet.count(name)) continue;
          if (cfg.noBuiltinTools && detail::isBuiltinToolName(name)) continue;
          bool excluded = false;
          for (const auto& pattern : cfg.excludeToolPatterns) {
            if (detail::toolPatternMatches(pattern, name)) excluded = true;
          }
          for (const auto& entry : cfg.toolPatterns) {
            if (!entry.empty() && entry[0] == '-' && entry.substr(1) == name) excluded = true;
          }
          if (cfg.defaultTools) {
            for (const auto& entry : *cfg.defaultTools) {
              if (!entry.empty() && entry[0] == '-' && entry.substr(1) == name) {
                // A setting removing a tool does not disable an already-active
                // tool on reload, unless the CLI/modifier explicitly removes it.
              }
            }
          }
          if (!excluded) selectedSet.insert(name);
        }
        selectedNames.clear();
        for (const auto& name : availableNames) {
          if (selectedSet.count(name)) selectedNames.push_back(name);
        }
      }
    }
    std::set<std::string> selectedSet(selectedNames.begin(), selectedNames.end());
    defaultTools.erase(std::remove_if(defaultTools.begin(), defaultTools.end(),
                                      [&](const pi::agent::ToolPtr& tool) {
                                        return !tool || selectedSet.count(tool->name()) == 0;
                                      }),
                       defaultTools.end());
    bool hasDeferredExposure = false;
    for (const auto& entry : built.deferred->entries()) {
      if (entry.exposure == "deferred") {
        hasDeferredExposure = true;
        break;
      }
    }
    bool hasToolSearch = std::any_of(
        defaultTools.begin(), defaultTools.end(),
        [](const pi::agent::ToolPtr& tool) { return tool && tool->name() == "tool_search"; });
    if (!hasToolSearch && !cfg.noTools && hasDeferredExposure) {
      bool disabled = false;
      for (const auto& pattern : cfg.excludeToolPatterns) {
        if (detail::toolPatternMatches(pattern, "tool_search")) disabled = true;
      }
      for (const auto& entry : cfg.toolPatterns) {
        if (entry == "-tool_search") disabled = true;
      }
      if (cfg.defaultTools) {
        for (const auto& entry : *cfg.defaultTools) {
          if (entry == "-tool_search") disabled = true;
        }
      }
      if (!disabled && toolSearchBuiltinEnabled) defaultTools.push_back(toolSearchTool);
    }
    bool hasCodemodeExposure = false;
    for (const auto& entry : built.deferred->entries()) {
      if (entry.exposure == "codemode") {
        hasCodemodeExposure = true;
        break;
      }
    }
    auto codemodeExplicitlyDisabled = [&]() {
      for (const auto& pattern : cfg.excludeToolPatterns) {
        if (detail::toolPatternMatches(pattern, "codemode")) return true;
      }
      for (const auto& entry : cfg.toolPatterns) {
        if (entry == "-codemode") return true;
      }
      if (cfg.defaultTools) {
        for (const auto& entry : *cfg.defaultTools) {
          if (entry == "-codemode") return true;
        }
      }
      return false;
    };
    const bool hasCodemodeActive = std::any_of(
        defaultTools.begin(), defaultTools.end(),
        [](const pi::agent::ToolPtr& tool) { return tool && tool->name() == "codemode"; });
    if (hasCodemodeExposure && !hasCodemodeActive && !cfg.noTools &&
        !codemodeExplicitlyDisabled()) {
      defaultTools.push_back(codemodeTool);
    }
    built.tools = std::move(defaultTools);
    return built;
  }

  void captureActiveToolNames() {
    activeToolNames_.clear();
    if (!agent_) return;
    for (const auto& tool : agent_->tools()) {
      if (tool) activeToolNames_.insert(tool->name());
    }
  }

  void applyActiveToolNames(const std::vector<std::string>& names) {
    if (!agent_) return;
    std::map<std::string, pi::agent::ToolPtr> byName;
    for (const auto& tool : toolCatalog_) {
      if (tool) byName[tool->name()] = tool;
    }
    if (deferredTools_) {
      for (const auto& entry : deferredTools_->entries()) {
        if (entry.tool && !byName.count(entry.tool->name())) {
          byName[entry.tool->name()] = entry.tool;
        }
      }
    }
    std::set<std::string> desired;
    for (const auto& name : names) {
      if (byName.count(name)) desired.insert(name);
    }
    std::set<std::string> existing;
    for (const auto& tool : agent_->tools()) {
      if (!tool) continue;
      if (!desired.count(tool->name())) {
        agent_->removeTool(tool->name());
      } else {
        existing.insert(tool->name());
      }
    }
    for (const auto& name : desired) {
      if (!existing.count(name)) agent_->addTool(byName[name]);
    }
    captureActiveToolNames();
    refreshPluginSnapshot();
  }

  void captureMcpToolNames() {
    mcpToolNames_.clear();
    if (!mcp_) return;
    for (const auto& tool : mcp_->tools()) {
      if (tool) mcpToolNames_.insert(tool->name());
    }
  }

  void syncMcpTools() {
    if (!mcp_ || !agent_) return;
    const std::set<std::string> oldMcpNames = mcpToolNames_;
    mcp_->reconnectSignedIn();
    const auto current = mcp_->tools();
    const auto& exposures = mcp_->toolExposures();
    std::set<std::string> currentNames;
    for (const auto& tool : current) {
      if (tool) currentNames.insert(tool->name());
    }
    const auto existing = agent_->tools();
    std::set<std::string> agentNames;
    for (const auto& tool : existing) {
      if (!tool) continue;
      const std::string name = tool->name();
      agentNames.insert(name);
      if (mcpToolNames_.count(name) && !currentNames.count(name)) {
        agent_->removeTool(name);
      }
    }
    for (const auto& tool : current) {
      if (!tool) continue;
      const std::string name = tool->name();
      if (agentNames.count(name)) continue;
      std::string exposure = "direct";
      if (const auto it = exposures.find(name); it != exposures.end()) exposure = it->second;
      if (exposure == "hidden" || config_.noTools) continue;
      if (exposure == "deferred" || exposure == "codemode") {
        if (deferredTools_) {
          std::string ns;
          if (name.rfind("mcp__", 0) == 0) {
            const size_t sep = name.find("__", 5);
            ns = sep == std::string::npos ? name.substr(5) : name.substr(5, sep - 5);
          }
          deferredTools_->add(tool, exposure, ns);
        }
        continue;
      }
      std::vector<std::string> selected =
          detail::filterToolNames(config_, std::vector<std::string>{name});
      if (std::find(selected.begin(), selected.end(), name) != selected.end()) {
        agent_->addTool(tool);
      }
    }
    for (auto it = mcpToolNames_.begin(); it != mcpToolNames_.end();) {
      if (!currentNames.count(*it)) it = mcpToolNames_.erase(it);
      else ++it;
    }
    for (const auto& name : currentNames) mcpToolNames_.insert(name);
    std::map<std::string, pi::agent::ToolPtr> catalog;
    for (const auto& tool : toolCatalog_) {
      if (!tool) continue;
      if (oldMcpNames.count(tool->name())) continue;
      catalog[tool->name()] = tool;
    }
    for (const auto& tool : current) {
      if (!tool) continue;
      std::string exposure = "direct";
      if (const auto it = exposures.find(tool->name()); it != exposures.end()) exposure = it->second;
      if (exposure == "hidden") continue;
      catalog[tool->name()] = tool;
    }
    if (deferredTools_) {
      bool needsCodemode = false;
      for (const auto& entry : deferredTools_->entries()) {
        if (entry.exposure == "codemode") needsCodemode = true;
        if (entry.tool && !catalog.count(entry.tool->name())) {
          catalog[entry.tool->name()] = entry.tool;
        }
      }
      const auto active = agent_->tools();
      const bool hasCodemode = std::any_of(
          active.begin(), active.end(),
          [](const pi::agent::ToolPtr& tool) { return tool && tool->name() == "codemode"; });
      bool codemodeDisabled = false;
      for (const auto& pattern : config_.excludeToolPatterns) {
        if (detail::toolPatternMatches(pattern, "codemode")) codemodeDisabled = true;
      }
      for (const auto& entry : config_.toolPatterns) {
        if (entry == "-codemode") codemodeDisabled = true;
      }
      if (config_.defaultTools) {
        for (const auto& entry : *config_.defaultTools) {
          if (entry == "-codemode") codemodeDisabled = true;
        }
      }
      if (needsCodemode && !hasCodemode && !config_.noTools && !codemodeDisabled) {
        for (const auto& tool : toolCatalog_) {
          if (tool && tool->name() == "codemode") {
            agent_->addTool(tool);
            activeToolNames_.insert("codemode");
            break;
          }
        }
      }
    }
    toolCatalog_.clear();
    for (auto& kv : catalog) toolCatalog_.push_back(kv.second);
    captureActiveToolNames();
    refreshPluginSnapshot();
  }

  bool performReload(std::string* error) {
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      if (running_ || (agent_ && agent_->isStreaming())) {
        if (error) *error = "Wait for the current response to finish before reloading.";
        return false;
      }
    }
    if (compacting_) {
      if (error) *error = "Wait for compaction to finish before reloading.";
      return false;
    }
    {
      std::lock_guard<std::mutex> lock(commandMutex_);
      if (activeCommands_ > 0) {
        if (error) *error = "Wait for active extension commands to finish before reloading.";
        return false;
      }
    }

    detail::CliOptions reloadOptions = cliOptions_;
    reloadOptions.sessionPath.clear();
    reloadOptions.sessionId.clear();
    reloadOptions.sessionDir.clear();
    reloadOptions.sessionName.clear();
    reloadOptions.continueRecent = false;
    reloadOptions.resume = false;
    reloadOptions.forkSession.clear();
    reloadOptions.fileArgs.clear();
    reloadOptions.positional.clear();
    reloadOptions.extraArgs.clear();
    reloadOptions.print = false;
    reloadOptions.exportMode = false;
    reloadOptions.listModels = false;
    reloadOptions.exportInput.clear();
    reloadOptions.exportOutput.clear();
    reloadOptions.listModelsSearch.clear();
    reloadOptions.help = false;
    reloadOptions.version = false;
    reloadOptions.provider.clear();
    reloadOptions.model.clear();
    reloadOptions.thinking.clear();
    reloadOptions.apiKey.clear();
    reloadOptions.cwd = config_.cwd;
    reloadOptions.noSession = true;
    reloadOptions.projectTrustOverride = config_.projectTrusted;

    std::string loadError;
    detail::RuntimeConfig reloaded = detail::loadConfig(reloadOptions, &loadError);
    if (!loadError.empty()) {
      if (error) *error = "Failed to reload settings: " + loadError;
      return false;
    }

    // Re-read resources before rebuilding system prompt and tools.
    const auto previousConfig = config_;
    config_.systemPrompt = reloaded.systemPrompt;
    config_.systemPromptSource = reloaded.systemPromptSource;
    config_.appendSystemPrompt = reloaded.appendSystemPrompt;
    config_.contextFiles = reloaded.contextFiles;
    config_.compaction = reloaded.compaction;
    config_.compactionModelOverrides = reloaded.compactionModelOverrides;
    config_.branchSummaryReserveTokens = reloaded.branchSummaryReserveTokens;
    config_.branchSummarySkipPrompt = reloaded.branchSummarySkipPrompt;
    config_.autoRetry = reloaded.autoRetry;
    config_.retry = reloaded.retry;
    config_.steeringMode = reloaded.steeringMode;
    config_.followUpMode = reloaded.followUpMode;
    config_.doubleEscapeAction = reloaded.doubleEscapeAction;
    config_.treeFilterMode = reloaded.treeFilterMode;
    config_.warnings = reloaded.warnings;
    config_.notices = reloaded.notices;
    config_.cacheWarming = reloaded.cacheWarming;
    cacheWarmingOnModeChanged();
    config_.fullscreenExitOutput = reloaded.fullscreenExitOutput;
    config_.fullscreenScrollbar = reloaded.fullscreenScrollbar;
    config_.fullscreenCopyOnSelect = reloaded.fullscreenCopyOnSelect;
    config_.fullscreenWheelScrollLines = reloaded.fullscreenWheelScrollLines;
    config_.editorPaddingX = reloaded.editorPaddingX;
    config_.outputPad = reloaded.outputPad;
    config_.autocompleteMaxVisible = reloaded.autocompleteMaxVisible;
    config_.showHardwareCursor = reloaded.showHardwareCursor;
    config_.settingsDiagnostics = reloaded.settingsDiagnostics;
    config_.defaultThinkingLevel = reloaded.defaultThinkingLevel;
    config_.enabledModels = reloaded.enabledModels;
    config_.disabledProviders = reloaded.disabledProviders;
    config_.modelThinkingLevels = reloaded.modelThinkingLevels;
    config_.patternThinking = reloaded.patternThinking;
    config_.thinkingBudgets = reloaded.thinkingBudgets;
    config_.shellPath = reloaded.shellPath;
    config_.shellCommandPrefix = reloaded.shellCommandPrefix;
    config_.imageAutoResize = reloaded.imageAutoResize;
    config_.blockImages = reloaded.blockImages;
    config_.httpProxy = reloaded.httpProxy;
    config_.httpIdleTimeoutMs = reloaded.httpIdleTimeoutMs;
    config_.transport = reloaded.transport;
    config_.extensionPaths = reloaded.extensionPaths;
    config_.cliExtensionPaths = reloaded.cliExtensionPaths;
    config_.explicitBuiltinExtensions = reloaded.explicitBuiltinExtensions;
    config_.extensionDiagnostics = reloaded.extensionDiagnostics;
    config_.extensionExcludePaths = reloaded.extensionExcludePaths;
    config_.extensionExcludePatterns = reloaded.extensionExcludePatterns;
    config_.themes = reloaded.themes;
    config_.themeExcludePaths = reloaded.themeExcludePaths;
    config_.themeExcludePatterns = reloaded.themeExcludePatterns;
    config_.theme = reloaded.theme;
    config_.noThemes = reloaded.noThemes;
    config_.tuiMode = reloaded.tuiMode;
    config_.tuiModeEffective = reloaded.tuiModeEffective;
    config_.themeDiagnostics = reloaded.themeDiagnostics;
    config_.tuiDiagnostics = reloaded.tuiDiagnostics;
    config_.builtinExtensionToggles = reloaded.builtinExtensionToggles;
    config_.keybindings = reloaded.keybindings;
    config_.keybindingDiagnostics = reloaded.keybindingDiagnostics;
    config_.packages = reloaded.packages;
    config_.showImages = reloaded.showImages;
    config_.imageWidthCells = reloaded.imageWidthCells;
    config_.websocketConnectTimeoutMs = reloaded.websocketConnectTimeoutMs;
    config_.skillPaths = reloaded.skillPaths;
    config_.skillExcludePaths = reloaded.skillExcludePaths;
    config_.skillExcludePatterns = reloaded.skillExcludePatterns;
    config_.promptTemplatePaths = reloaded.promptTemplatePaths;
    config_.promptExcludePaths = reloaded.promptExcludePaths;
    config_.promptExcludePatterns = reloaded.promptExcludePatterns;
    config_.defaultTools = reloaded.defaultTools;
    config_.codemodeMode = reloaded.codemodeMode;
    config_.codemodeInlineBudget = reloaded.codemodeInlineBudget;
    config_.codemodeTimeoutMs = reloaded.codemodeTimeoutMs;
    config_.codemodeMemoryLimitMb = reloaded.codemodeMemoryLimitMb;
    config_.noTools = reloaded.noTools;
    config_.noBuiltinTools = reloaded.noBuiltinTools;
    config_.toolPatterns = reloaded.toolPatterns;
    config_.excludeToolPatterns = reloaded.excludeToolPatterns;
    config_.authErrors = reloaded.authErrors;
    config_.registry = reloaded.registry;
    baseRegistry_ = reloaded.registry;
    config_.provider = reloaded.provider;
    config_.model = reloaded.model;
    config_.hasModel = reloaded.hasModel;
    config_.noExtensions = reloaded.noExtensions;
    config_.noMcp = reloaded.noMcp;
    config_.noSkills = reloaded.noSkills;
    config_.noPromptTemplates = reloaded.noPromptTemplates;
    config_.noContextFiles = reloaded.noContextFiles;
    config_.projectTrusted = reloaded.projectTrusted;
    config_.packageDiagnostics = reloaded.packageDiagnostics;
    if (config_.warningEnabled("packages")) {
      for (const auto& diagnostic : config_.packageDiagnostics) {
        std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
      }
    }
    config_.trustDiagnostics = reloaded.trustDiagnostics;
    if (config_.warningEnabled("trust")) {
      for (const auto& diagnostic : config_.trustDiagnostics) {
        std::cerr << "pi-cpp: trust: " << diagnostic << "\n";
      }
    }
    applyHttpSettings(config_);

    // Refresh current model/provider auth from the reloaded registry while
    // keeping the active model choice unchanged.
    if (agent_) {
      const auto currentProvider = agent_->provider();
      const auto currentModel = agent_->model();
      const pi::ai::ProviderConfig* newProvider =
          config_.registry.findProvider(currentProvider.id);
      if (newProvider) {
        pi::ai::Model newModel = currentModel;
        if (const pi::ai::Model* found =
                config_.registry.findModel(currentProvider.id, currentModel.id);
            found && found->type == currentModel.type) {
          newModel = *found;
        }
        newModel.provider = newProvider->id;
        if (newModel.baseUrl.empty()) newModel.baseUrl = newProvider->baseUrl;
        agent_->setModel(pi::ai::copyProviderMetadata(*newProvider), newModel);
        config_.provider = pi::ai::copyProviderMetadata(*newProvider);
        config_.model = newModel;
        config_.hasModel = true;
      }
      agent_->setThinkingBudgets(config_.thinkingBudgets);
      agent_->setBlockImages(config_.blockImages);
      agent_->setSteeringMode(config_.steeringMode);
      agent_->setFollowUpMode(config_.followUpMode);
    }

    extensionSkillPaths_.clear();
    extensionPromptPaths_.clear();
    extensionThemePaths_.clear();
    loadResources();

    std::set<std::string> previousActive;
    for (const auto& tool : agent_->tools()) {
      if (tool) previousActive.insert(tool->name());
    }
    BuiltToolSet built = buildToolSet(config_, previousActive, true);
    emitSessionLifecycle("session_shutdown", "reload");
    pluginHost_ = std::move(built.pluginHost);
    if (pluginHost_) {
      pluginHost_->setHostBridge([this](const std::string& op, const Json& params) {
        return pluginHostBridge(op, params);
      });
    }
    syncExtensionRegistrations();
    mcp_ = std::move(built.mcp);
    deferredTools_ = std::move(built.deferred);
    toolCatalog_ = std::move(built.allTools);
    captureMcpToolNames();
    if (agent_) {
      std::set<std::string> newNames;
      for (const auto& tool : built.tools) {
        if (tool) newNames.insert(tool->name());
      }
      for (const auto& tool : agent_->tools()) {
        if (tool && !newNames.count(tool->name())) agent_->removeTool(tool->name());
      }
      for (const auto& tool : built.tools) {
        if (tool) agent_->addTool(tool);
      }
      if (built.pendingActiveTools) {
        applyActiveToolNames(*built.pendingActiveTools);
      } else {
        captureActiveToolNames();
      }
      agent_->setToolHooks(combinedBeforeToolHook(), combinedAfterToolHook());
      agent_->setMessageEndHook([this](const pi::agent::AgentMessage& message) {
        return runMessageEndHook(message);
      });
      applyToolSearchStateFromSession();
      extendResourcesFromExtensions("reload");
      refreshConfiguredSystemPrompt();
      systemMessageTimestamp_ = nowMs();
      systemMessageJson_ = buildSystemMessage();
      systemMessageEmitted_ = true;
      systemMessageInTranscript_ = true;
      if (sessionActive_ && session_) {
        persistEntry(session_->appendMessage(*systemMessageJson_));
        sessionSystemPersisted_ = true;
      }
      refreshPluginSnapshot();
      emitSessionLifecycle("session_start", "reload");
      // Same ordering rule as startup: the trust event can await UI dialogs,
      // so it must come after every synchronous extension dispatch above.
      emitProjectTrustEvent();
    }
    (void)previousConfig;
    return true;
  }

  void handleReload(const std::optional<Json>& id, const std::string& commandName) {
    std::string error;
    if (!performReload(&error)) {
      emitError(id, commandName, error);
      return;
    }
    if (commandName == "prompt") {
      Json data = Json::object();
      data.set("disposition", "handled");
      emitSuccess(id, commandName, &data);
    } else {
      emitSuccess(id, commandName);
    }
  }

  void shutdown() {
    cacheWarmingLoopActive_.store(false);
    stopCacheWarmingThread();
    bool waitForRun = false;
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      waitForRun = running_;
    }
    retryCancelRequested_.store(true);
    retryCv_.notify_all();
    if (waitForRun) {
      requestActiveAbort();
      std::unique_lock<std::mutex> lock(runMutex_);
      runCv_.wait(lock, [this]() { return !running_; });
    }
    if (runThread_.joinable()) runThread_.join();
    if (compacting_.load()) {
      fullAbortRequested_.store(true);
      retryCancelRequested_.store(true);
      retryCv_.notify_all();
    }
    if (compactThread_.joinable()) compactThread_.join();
    {
      std::lock_guard<std::mutex> lock(uiMutex_);
      uiShuttingDown_ = true;
      for (auto& pending : pendingUi_) pending.second->done = true;
    }
    uiCv_.notify_all();
    {
      std::lock_guard<std::mutex> lock(commandMutex_);
      for (const auto& cancel : commandCancels_) cancel->cancel();
    }
    {
      std::unique_lock<std::mutex> lock(commandMutex_);
      commandCv_.wait(lock, [this]() { return activeCommands_ == 0; });
    }
    {
      std::lock_guard<std::mutex> lock(bashMutex_);
      for (const auto& cancel : bashCancels_) cancel->cancel();
    }
    {
      std::unique_lock<std::mutex> lock(bashMutex_);
      bashCv_.wait(lock, [this]() { return activeBashCount_ == 0; });
    }
    shutdownMediaTasks();
    emitSessionLifecycle("session_shutdown", "shutdown");
  }

  void emitExtensionEvent(const std::string& eventName, const Json& payload) {
    if (pluginHost_) pluginHost_->emitEvent(eventName, payload);
  }

  // Pi-agent parity: user-scope extensions can observe project trust resolution.
  // pi-cpp resolves trust before extensions load, so handlers are observation
  // only; their answer cannot retroactively gate resources already loaded here.
  void emitProjectTrustEvent() {
    if (projectTrustEventSent_) return;
    if (!pluginHost_ || pluginHost_->loadedCount() == 0) return;
    projectTrustEventSent_ = true;
    if (!pi::runtime::hasTrustRequiringProjectResources(config_.cwd)) return;
    Json payload = Json::object();
    payload.set("cwd", config_.cwd);
    emitExtensionEvent("project_trust", payload);
  }

  pi::agent::AgentMessage runMessageEndHook(const pi::agent::AgentMessage& message) {
    if (!pluginHost_) return message;
    Json event = Json::object();
    event.set("type", "message_end");
    event.set("message", pi::agent::agentMessageToJson(message));
    Json result = pluginHost_->runHook("message_end", event);
    if (!result.isObject()) return message;
    const Json* replacement = result.find("message");
    if (!replacement || !replacement->isObject()) return message;
    if (replacement->stringOr("role") != message.roleName()) return message;
    try {
      return pi::session::agentMessageFromJson(*replacement);
    } catch (...) {
      return message;
    }
  }

  static std::vector<pi::session::SessionEntry> applyBoundaryDraftsToStore(
      pi::session::SessionStore& store, const Json& drafts) {
    std::vector<pi::session::SessionEntry> appended;
    if (!drafts.isArray()) return appended;
    for (const auto& draft : drafts.asArray()) {
      if (!draft.isObject()) continue;
      const std::string type = draft.stringOr("type");
      if (type == "custom") {
        appended.push_back(store.appendCustom(draft.stringOr("customType"),
                                              draft.find("data") ? *draft.find("data") : Json()));
      } else if (type == "custom_message") {
        Json content = draft.find("content") ? *draft.find("content") : Json("");
        const Json* details = draft.find("details");
        appended.push_back(store.appendCustomMessage(
            draft.stringOr("customType"), content, draft.boolOr("display", false),
            details && !details->isNull() ? details : nullptr));
      } else if (type == "context_edit") {
        std::optional<Json> replacementContent;
        if (const Json* replacement = draft.find("replacement");
            replacement && !replacement->isNull()) {
          if (replacement->isObject() && replacement->has("content")) {
            replacementContent = *replacement->find("content");
          } else {
            replacementContent = *replacement;
          }
        }
        appended.push_back(
            store.appendContextEdit(draft.stringOr("targetId"), replacementContent));
      } else if (type == "compaction") {
        const std::string summary = draft.stringOr("summary");
        std::string firstKept;
        if (const Json* first = draft.find("firstKeptEntryId");
            first && first->isString()) {
          firstKept = first->asString();
        }
        int64_t tokensBefore = 0;
        if (const Json* tokens = draft.find("tokensBefore");
            tokens && tokens->isNumber()) {
          tokensBefore = static_cast<int64_t>(tokens->asDouble());
        } else {
          tokensBefore = pi::session::estimateContextTokens(pi::session::buildContext(store).messages);
        }
        const Json* details = draft.find("details");
        const Json* usage = draft.find("usage");
        auto systemMessage = pi::session::currentSystemMessageJson(store);
        appended.push_back(store.appendCompaction(
            summary, firstKept, tokensBefore,
            details && details->isObject() ? details : nullptr,
            systemMessage && systemMessage->isObject() ? &(*systemMessage) : nullptr,
            usage && usage->isObject() ? usage : nullptr));
      }
    }
    return appended;
  }

  Json boundaryContextJson(const Json& drafts) const {
    Json out = Json::object();
    Json contextEntries = Json::array();
    Json contextMessages = Json::array();
    bool hasNonSystem = false;
    std::string lastRole;
    std::vector<pi::session::SessionEntry> appended;
    if (session_) {
      pi::session::SessionStore temp = *session_;
      appended = applyBoundaryDraftsToStore(temp, drafts);
      for (const auto& entry : temp.entries()) contextEntries.push(entry.raw);
      auto ctx = pi::session::buildContext(temp);
      for (const auto& message : ctx.messages) {
        const std::string role = message.roleName();
        if (role == "system") continue;
        hasNonSystem = true;
        lastRole = role;
        contextMessages.push(pi::agent::agentMessageToJson(message));
      }
    }
    Json pendingMessages = Json::array();
    bool hasPending = false;
    if (agent_) {
      for (const auto& text : agent_->steeringQueueTexts()) {
        hasPending = true;
        Json msg = Json::object();
        msg.set("role", "user");
        Json content = Json::array();
        Json block = Json::object();
        block.set("type", "text");
        block.set("text", text);
        content.push(std::move(block));
        msg.set("content", std::move(content));
        pendingMessages.push(std::move(msg));
      }
      for (const auto& text : agent_->followUpQueueTexts()) {
        hasPending = true;
        Json msg = Json::object();
        msg.set("role", "user");
        Json content = Json::array();
        Json block = Json::object();
        block.set("type", "text");
        block.set("text", text);
        content.push(std::move(block));
        msg.set("content", std::move(content));
        pendingMessages.push(std::move(msg));
      }
    }
    out.set("contextEntries", std::move(contextEntries));
    out.set("contextMessages", contextMessages);
    out.set("llmMessages", std::move(contextMessages));
    out.set("pendingMessages", std::move(pendingMessages));
    out.set("canContinue", (hasNonSystem && lastRole != "assistant") || hasPending);
    (void)appended;
    return out;
  }

  std::string findPersistedMessageEntryId(const pi::agent::AgentMessage& message) const {
    if (!session_) return "";
    const auto& entries = session_->entries();
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
      if (it->type != "message") continue;
      const Json* stored = it->message();
      if (!stored || !stored->isObject()) continue;
      if (stored->stringOr("role") != message.roleName()) continue;
      if (message.role == pi::agent::AgentMessage::Role::ToolResult && message.toolResult) {
        if (stored->stringOr("toolCallId") != message.toolResult->toolCallId) continue;
        return it->id;
      }
      if (message.role == pi::agent::AgentMessage::Role::Assistant && message.assistant) {
        const int64_t storedTs = stored->intOr("timestamp", 0);
        if (message.timestamp != 0 && storedTs != 0 && storedTs != message.timestamp) continue;
        return it->id;
      }
      if (message.role == pi::agent::AgentMessage::Role::User) {
        const int64_t storedTs = stored->intOr("timestamp", 0);
        if (message.timestamp != 0 && storedTs != 0 && storedTs != message.timestamp) continue;
        return it->id;
      }
    }
    return "";
  }

  void commitBoundaryDrafts(const Json& drafts) {
    if (!session_ || !drafts.isArray()) return;
    auto appended = applyBoundaryDraftsToStore(*session_, drafts);
    for (const auto& entry : appended) {
      if (sessionActive_) persistEntry(entry);
      Json payload = Json::object();
      payload.set("type", "entry_appended");
      payload.set("entry", entry.raw);
      emitExtensionEvent("entry_appended", payload);
    }
    auto ctx = pi::session::buildContext(*session_);
    applyLoadedContext(ctx);
    refreshPluginSnapshot();
  }

  void handleTurnEndBoundary(const AgentEvent& event) {
    if (!pluginHost_) {
      ++turnIndex_;
      return;
    }
    Json base = event.toJson();
    base.set("type", "turn_end");
    base.set("turnIndex", turnIndex_);
    std::string outcome = "completed";
    if (event.message && event.message->role == pi::agent::AgentMessage::Role::Assistant &&
        event.message->assistant) {
      switch (event.message->assistant->stopReason) {
        case pi::ai::StopReason::Aborted: outcome = "aborted"; break;
        case pi::ai::StopReason::Error: outcome = "error"; break;
        default: outcome = "completed"; break;
      }
    }
    base.set("outcome", outcome);
    base.set("entries", Json::array());
    base.set("continue", false);
    base.set("context", boundaryContextJson(Json::array()));
    if (event.message) base.set("messageEntryId", findPersistedMessageEntryId(*event.message));
    Json resultIds = Json::array();
    for (const auto& result : event.toolResults) {
      pi::agent::AgentMessage msg = pi::agent::AgentMessage::makeToolResult(result);
      msg.timestamp = result.timestamp;
      const std::string id = findPersistedMessageEntryId(msg);
      if (!id.empty()) resultIds.push(std::string(id));
    }
    base.set("toolResultEntryIds", std::move(resultIds));
    Json result = pluginHost_->runHook("turn_end", base);
    if (result.isObject()) {
      if (const Json* drafts = result.find("entries"); drafts && drafts->isArray()) {
        commitBoundaryDrafts(*drafts);
      }
      if (result.boolOr("continue", false)) {
        Json ctx = boundaryContextJson(Json::array());
        if (ctx.boolOr("canContinue", false)) pendingBoundaryContinue_.store(true);
      }
    }
    ++turnIndex_;
  }

  bool runBeforeSettleBoundary() {
    if (!pluginHost_) return false;
    Json event = Json::object();
    event.set("type", "agent_before_settle");
    event.set("outcome", "completed");
    event.set("entries", Json::array());
    event.set("continue", false);
    event.set("context", boundaryContextJson(Json::array()));
    Json result = pluginHost_->runHook("agent_before_settle", event);
    if (!result.isObject()) return false;
    if (const Json* drafts = result.find("entries"); drafts && drafts->isArray()) {
      commitBoundaryDrafts(*drafts);
    }
    if (result.boolOr("continue", false)) {
      Json ctx = boundaryContextJson(Json::array());
      return ctx.boolOr("canContinue", false);
    }
    return false;
  }

  pi::agent::BeforeToolCallHook combinedBeforeToolHook() const {
    if (!pluginHost_) return pi::agent::BeforeToolCallHook();
    return pluginHost_->beforeToolCallHook();
  }

  pi::agent::AfterToolCallHook combinedAfterToolHook() const {
    if (!pluginHost_) return pi::agent::AfterToolCallHook();
    return pluginHost_->afterToolCallHook();
  }

  Json sessionEventPayload(const std::string& reason) const {
    Json payload = Json::object();
    payload.set("reason", reason);
    payload.set("sessionId", config_.sessionId);
    payload.set("cwd", config_.cwd);
    if (!sessionFile_.empty()) payload.set("sessionFile", sessionFile_);
    const std::string name = currentSessionName();
    if (!name.empty()) payload.set("sessionName", name);
    return payload;
  }

  Json runSessionBeforeHook(const std::string& eventName, const Json& event) const {
    if (!pluginHost_) return Json();
    return pluginHost_->runHook(eventName, event);
  }

  Json compactionPreparationJson(const pi::session::CompactionPreparation& preparation,
                                 const pi::session::CompactionSettings& settings) const {
    Json prep = Json::object();
    prep.set("firstKeptEntryId", preparation.firstKeptEntryId);
    prep.set("tokensBefore", preparation.tokensBefore);
    Json messages = Json::array();
    for (const auto& message : preparation.messagesToSummarize) {
      messages.push(pi::agent::agentMessageToJson(message));
    }
    prep.set("messagesToSummarize", std::move(messages));
    Json turnPrefix = Json::array();
    for (const auto& message : preparation.turnPrefixMessages) {
      turnPrefix.push(pi::agent::agentMessageToJson(message));
    }
    prep.set("turnPrefixMessages", std::move(turnPrefix));
    prep.set("isSplitTurn", preparation.isSplitTurn);
    if (preparation.previousSummary) prep.set("previousSummary", *preparation.previousSummary);
    Json reads = Json::array();
    for (const auto& path : preparation.readFiles) reads.push(std::string(path));
    Json modified = Json::array();
    for (const auto& path : preparation.modifiedFiles) modified.push(std::string(path));
    prep.set("readFiles", reads);
    prep.set("modifiedFiles", modified);
    Json fileOps = Json::object();
    fileOps.set("readFiles", reads);
    fileOps.set("modifiedFiles", modified);
    prep.set("fileOps", std::move(fileOps));
    Json settingsJson = Json::object();
    settingsJson.set("reserveTokens", settings.reserveTokens);
    settingsJson.set("keepRecentTokens", settings.keepRecentTokens);
    settingsJson.set("contextWindow", settings.contextWindow);
    prep.set("settings", std::move(settingsJson));
    return prep;
  }

  Json branchEntriesJson() const {
    Json entries = Json::array();
    if (session_) {
      for (const auto& entry : session_->entries()) entries.push(entry.raw);
    }
    return entries;
  }

  bool applyCompactionHookResult(const Json& hookResult,
                                 pi::session::CompactionSummaryOutput* summaryOutput,
                                 bool* fromExtension) const {
    if (!hookResult.isObject()) return false;
    if (hookResult.boolOr("cancel", false)) return true;
    const Json* compaction = hookResult.find("compaction");
    if (!compaction || !compaction->isObject()) return false;
    const std::string summary = compaction->stringOr("summary");
    if (summary.empty()) return false;
    summaryOutput->summary = summary;
    if (const Json* first = compaction->find("firstKeptEntryId");
        first && first->isString()) {
      summaryOutput->firstKeptEntryId = first->asString();
    }
    if (const Json* tokens = compaction->find("tokensBefore");
        tokens && tokens->isNumber()) {
      summaryOutput->tokensBefore = static_cast<int64_t>(tokens->asDouble());
    }
    if (const Json* details = compaction->find("details"); details && !details->isNull()) {
      summaryOutput->details = *details;
    }
    if (const Json* usage = compaction->find("usage"); usage && usage->isObject()) {
      summaryOutput->usage = *usage;
    }
    if (fromExtension) *fromExtension = true;
    return false;
  }

  void emitSessionLifecycle(const std::string& eventName, const std::string& reason) {
    if (pluginHost_ && agent_) refreshPluginSnapshot();
    emitExtensionEvent(eventName, sessionEventPayload(reason));
  }

  Json buildSystemMessage() {
    Json sections = composeSystemSections();
    const auto toolDefs = agent_->toolDefinitions();
    Json toolsAdded = Json::array();
    for (const auto& def : toolDefs) {
      Json tool = Json::object();
      tool.set("name", def.name);
      tool.set("description", def.description);
      tool.set("parameters", def.parameters);
      Json constrained = Json::object();
      constrained.set("type", "json_schema");
      constrained.set("strict", "prefer");
      tool.set("constrainedSampling", std::move(constrained));
      toolsAdded.push(std::move(tool));
    }

    Json message = Json::object();
    message.set("role", "system");
    message.set("content", "");
    message.set("sections", std::move(sections));
    message.set("timestamp", systemMessageTimestamp_);
    message.set("toolsAdded", std::move(toolsAdded));
    return message;
  }

  const Json& ensureSystemMessage() {
    if (!systemMessageJson_) {
      systemMessageTimestamp_ = nowMs();
      systemMessageJson_ = buildSystemMessage();
    }
    return *systemMessageJson_;
  }

  void emitSystemMessageEvents() {
    const Json& message = ensureSystemMessage();
    Json start = Json::object();
    start.set("type", "message_start");
    start.set("message", message);
    emitLine(start);
    Json end = Json::object();
    end.set("type", "message_end");
    end.set("message", message);
    emitLine(end);
    if (sessionActive_ && !sessionSystemPersisted_) {
      persistEntry(session_->appendMessage(message));
      sessionSystemPersisted_ = true;
    }
  }

  bool onCommandThread() const {
    return std::this_thread::get_id() == commandThreadId_;
  }

  static bool isUiControlLine(const std::string& line) {
    std::string parseError;
    Json command = Json::parse(line, &parseError);
    if (!parseError.empty() || !command.isObject()) return false;
    const std::string type = command.stringOr("type");
    return type == "extension_ui_response" || type == "custom_ui_input" ||
           type == "custom_ui_cancel" || type == "editor_input";
  }

  void postLoopTask(std::function<void()> task) {
    {
      std::lock_guard<std::mutex> lock(loopMutex_);
      postedTasks_.push_back(std::move(task));
    }
    loopCv_.notify_all();
  }


  // Registers the handshake resolved when the run reaches its first model
  // request (`options.streamFn`), the point where upstream's prompt microtask
  // chain yields to the next queued stdin command.
  void armRunReady() {
    std::lock_guard<std::mutex> lock(loopMutex_);
    runReadyArmed_ = true;
  }

  void resolveRunReady() {
    bool notify = false;
    {
      std::lock_guard<std::mutex> lock(loopMutex_);
      if (runReadyArmed_) {
        runReadyArmed_ = false;
        notify = true;
      }
    }
    if (notify) loopCv_.notify_all();
  }

  // Waits for the first model request without dropping RPC ordering: while
  // waiting, extension UI responses are still delivered (hooks may await them)
  // and every other command is deferred until the run's initial steering poll
  // has been sealed and its first request issued. There is no timeout fallback.
  void awaitRunReady() {
    for (;;) {
      std::vector<std::function<void()>> tasks;
      std::vector<std::string> uiLines;
      {
        std::unique_lock<std::mutex> lock(loopMutex_);
        if (!runReadyArmed_) break;
        while (!inputLines_.empty()) {
          std::string line = std::move(inputLines_.front());
          inputLines_.pop_front();
          if (isUiControlLine(line)) uiLines.push_back(std::move(line));
          else deferredLines_.push_back(std::move(line));
        }
        while (!postedTasks_.empty()) {
          tasks.push_back(std::move(postedTasks_.front()));
          postedTasks_.pop_front();
        }
        if (tasks.empty() && uiLines.empty() && runReadyArmed_) {
          loopCv_.wait(lock);
          continue;
        }
      }
      for (auto& task : tasks) task();
      for (auto& line : uiLines) handleLine(line);
    }
  }

  static int64_t noticeIsoToMs(const std::string& iso, int64_t fallback = 0) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute,
                    &second) != 6) {
      return fallback;
    }
    int millis = 0;
    const char* dot = std::strchr(iso.c_str(), '.');
    if (dot) {
      const char* p = dot + 1;
      int digits = 0;
      while (*p >= '0' && *p <= '9') {
        if (digits < 3) {
          millis = millis * 10 + (*p - '0');
          ++digits;
        }
        ++p;
      }
      while (digits < 3) {
        millis *= 10;
        ++digits;
      }
    }
    // Days from civil date (Howard Hinnant's algorithm), UTC.
    const int y = year - (month <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = static_cast<unsigned>(
        (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
    return days * 86400000LL + static_cast<int64_t>(hour) * 3600000LL +
           static_cast<int64_t>(minute) * 60000LL + static_cast<int64_t>(second) * 1000LL +
           millis;
  }

  std::string noticeFormatTokens(int64_t count) const {
    char buffer[64];
    if (count < 1000) {
      std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(count));
    } else if (count < 10000) {
      std::snprintf(buffer, sizeof(buffer), "%.1fk", static_cast<double>(count) / 1000.0);
    } else if (count < 1000000) {
      std::snprintf(buffer, sizeof(buffer), "%lldk",
                    static_cast<long long>(std::llround(static_cast<double>(count) / 1000.0)));
    } else if (count < 10000000) {
      std::snprintf(buffer, sizeof(buffer), "%.1fM", static_cast<double>(count) / 1000000.0);
    } else {
      std::snprintf(buffer, sizeof(buffer), "%lldM",
                    static_cast<long long>(std::llround(static_cast<double>(count) / 1000000.0)));
    }
    return buffer;
  }

  static std::string noticeFormatCost(double total) {
    if (!(total >= 0.01)) return "";
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), " (~$%.2f)", total);
    return buffer;
  }

  static std::string formatCacheWarmingNoticeText(double totalCost, const std::string& note) {
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "%.6f", totalCost);
    std::string cost = buffer;
    const size_t dot = cost.find('.');
    if (dot != std::string::npos) {
      size_t end = cost.size();
      while (end > dot + 4 && cost[end - 1] == '0') --end;
      cost.resize(end);
    }
    return "Cache warmed" + (note.empty() ? std::string() : " (" + note + ")") + ": $" + cost;
  }

  double noticeModelCacheReadRate(const std::string& provider,
                                  const std::string& modelId) const {
    for (const auto* model : detail::availableModels(config_)) {
      if (!model || model->id != modelId) continue;
      if (!provider.empty() && model->provider != provider) continue;
      return model->cost.cacheRead;
    }
    return 0.0;
  }

  struct NoticePreviousRequest {
    int64_t promptTokens = 0;
    std::string modelKey;
    int64_t timestamp = 0;
    bool reportedCache = false;
  };

  bool scanNoticePreviousRequest(NoticePreviousRequest* out) const {
    if (!session_) return false;
    bool hasPrevious = false;
    NoticePreviousRequest prev;
    for (const auto& entry : session_->entries()) {
      if (entry.type == "compaction" || entry.type == "branch_summary") {
        hasPrevious = false;
        continue;
      }
      if (entry.type == "usage" && entry.raw.stringOr("kind") == "cache_warm") {
        const Json* usage = entry.raw.find("usage");
        if (usage && usage->isObject()) {
          const int64_t promptTokens = usage->intOr("input", 0) + usage->intOr("cacheRead", 0) +
                                       usage->intOr("cacheWrite", 0);
          if (promptTokens > 0) {
            prev.promptTokens = promptTokens;
            prev.modelKey = entry.raw.stringOr("provider") + "/" + entry.raw.stringOr("model");
            prev.timestamp = noticeIsoToMs(entry.timestamp);
            prev.reportedCache = true;
            hasPrevious = true;
          }
        }
        continue;
      }
      if (entry.type != "message") continue;
      const Json* message = entry.message();
      if (!message || !message->isObject()) continue;
      if (message->stringOr("role") != "assistant") continue;
      const Json* usage = message->find("usage");
      if (!usage || !usage->isObject()) continue;
      const int64_t promptTokens = usage->intOr("input", 0) + usage->intOr("cacheRead", 0) +
                                   usage->intOr("cacheWrite", 0);
      if (promptTokens <= 0) continue;
      const bool reported =
          (hasPrevious && prev.reportedCache) ||
          (usage->intOr("cacheRead", 0) + usage->intOr("cacheWrite", 0) > 0);
      const std::string provider = message->stringOr("provider");
      std::string model = message->stringOr("model");
      if (const Json* responseModel = message->find("responseModel");
          responseModel && responseModel->isString()) {
        model = responseModel->asString();
      }
      prev.promptTokens = promptTokens;
      prev.modelKey = provider + "/" + model;
      prev.timestamp = message->intOr("timestamp", noticeIsoToMs(entry.timestamp));
      prev.reportedCache = reported;
      hasPrevious = true;
    }
    if (hasPrevious && out) *out = prev;
    return hasPrevious;
  }

  std::optional<std::string> cacheMissNoticeText(const pi::ai::AssistantMessage& assistant) const {
    if (!config_.notices.cacheMisses) return std::nullopt;
    NoticePreviousRequest prev;
    if (!scanNoticePreviousRequest(&prev)) return std::nullopt;
    const auto& usage = assistant.usage;
    const int64_t promptTokens = usage.input + usage.cacheRead + usage.cacheWrite;
    if (promptTokens <= 0) return std::nullopt;
    if (usage.cacheRead + usage.cacheWrite == 0 && !prev.reportedCache) return std::nullopt;
    const int64_t missedTokens = std::min(prev.promptTokens, promptTokens) - usage.cacheRead;
    if (missedTokens <= 1024) return std::nullopt;
    const int64_t paidTokens = usage.input + usage.cacheWrite;
    const double paidPerToken =
        paidTokens > 0
            ? (usage.cost.input + usage.cost.cacheWrite) / static_cast<double>(paidTokens)
            : 0.0;
    const double readPerToken =
        usage.cacheRead > 0
            ? usage.cost.cacheRead / static_cast<double>(usage.cacheRead)
            : noticeModelCacheReadRate(assistant.provider, assistant.model) / 1000000.0;
    const double missedCost = static_cast<double>(missedTokens) *
                              std::max(0.0, paidPerToken - readPerToken);
    if (missedTokens < 20000 && missedCost < 0.1) return std::nullopt;
    const int64_t idleMs = std::max<int64_t>(0, assistant.timestamp - prev.timestamp);
    const std::string responseModel =
        assistant.responseModel ? *assistant.responseModel : assistant.model;
    const bool modelChanged = assistant.provider + "/" + responseModel != prev.modelKey;
    std::string label = "Cache miss";
    if (modelChanged) {
      label = "Cache miss after model switch";
    } else if (idleMs >= 5 * 60 * 1000) {
      label = "Cache miss after " +
              std::to_string(static_cast<long long>(std::llround(static_cast<double>(idleMs) /
                                                                60000.0))) +
              "m idle";
    }
    return label + ": " + noticeFormatTokens(missedTokens) + " tokens re-billed" +
           noticeFormatCost(missedCost);
  }

  struct DroppedReasoningNotice {
    std::string diagnosticType;
    std::string provider;
    std::string noun;
    int count = 0;
    std::vector<std::string> reasons;
  };

  static std::optional<DroppedReasoningNotice> droppedReasoningNoticeFromJson(const Json* message) {
    if (!message || !message->isObject()) return std::nullopt;
    const Json* diagnostics = message->find("diagnostics");
    if (!diagnostics || !diagnostics->isArray()) return std::nullopt;
    for (const auto& diagnostic : diagnostics->asArray()) {
      if (!diagnostic.isObject()) continue;
      const std::string type = diagnostic.stringOr("type");
      std::string provider;
      std::string droppedType;
      std::string singular;
      std::string plural;
      if (type == "anthropic_input_transformations") {
        provider = "Anthropic";
        droppedType = "thinking_dropped";
        singular = "thinking block";
        plural = "thinking blocks";
      } else if (type == "openai_input_transformations") {
        provider = "OpenAI";
        droppedType = "reasoning";
        singular = "reasoning item";
        plural = "reasoning items";
      } else {
        continue;
      }
      const Json* details = diagnostic.find("details");
      const Json* transformations = details && details->isObject()
                                        ? details->find("transformations")
                                        : nullptr;
      if (!transformations || !transformations->isArray()) continue;
      int count = 0;
      std::set<std::string> reasons;
      for (const auto& transformation : transformations->asArray()) {
        if (!transformation.isObject()) continue;
        if (transformation.stringOr("type") != droppedType) continue;
        ++count;
        if (const Json* reason = transformation.find("reason");
            reason && reason->isString()) {
          reasons.insert(reason->asString());
        }
      }
      if (count == 0) continue;
      DroppedReasoningNotice notice;
      notice.diagnosticType = type;
      notice.provider = provider;
      notice.noun = count == 1 ? singular : plural;
      notice.count = count;
      notice.reasons.assign(reasons.begin(), reasons.end());
      return notice;
    }
    return std::nullopt;
  }

  std::optional<std::string> reasoningDropNoticeText(const pi::ai::AssistantMessage& assistant) const {
    if (!config_.notices.reasoningDrops) return std::nullopt;
    Json message = Json::object();
    if (assistant.diagnostics.isArray()) message.set("diagnostics", assistant.diagnostics);
    const auto dropped = droppedReasoningNoticeFromJson(&message);
    if (!dropped) return std::nullopt;
    if (session_) {
      const auto& entries = session_->entries();
      for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (it->type != "message") continue;
        const Json* previousMessage = it->message();
        if (!previousMessage || !previousMessage->isObject()) continue;
        if (previousMessage->stringOr("role") != "assistant") continue;
        const auto previous = droppedReasoningNoticeFromJson(previousMessage);
        if (previous && previous->diagnosticType == dropped->diagnosticType &&
            dropped->count <= previous->count) {
          return std::nullopt;
        }
        break;
      }
    }
    std::string text = dropped->provider + " dropped " + std::to_string(dropped->count) + " " +
                       dropped->noun;
    if (!dropped->reasons.empty()) {
      text += ": ";
      for (size_t i = 0; i < dropped->reasons.size(); ++i) {
        if (i) text += ", ";
        text += dropped->reasons[i];
      }
    }
    text += " (details in session)";
    return text;
  }

  void emitSessionNotice(const std::string& kind, const std::string& text,
                         const Json* extraFields = nullptr) {
    Json notice = Json::object();
    notice.set("type", "session_notice");
    notice.set("kind", kind);
    notice.set("text", text);
    if (extraFields && extraFields->isObject()) {
      for (const auto& kv : extraFields->asObject()) notice.set(kv.first, kv.second);
    }
    emitLine(notice);
  }

  void emitCompactionCostNotice(const std::string& kind, const Json* usage) {
    if (!config_.notices.compactionCosts || !usage || !usage->isObject()) return;
    const int64_t tokens = usage->intOr("input", 0) + usage->intOr("output", 0) +
                           usage->intOr("cacheRead", 0) + usage->intOr("cacheWrite", 0);
    const Json* cost = usage->find("cost");
    const double total = cost && cost->isObject() ? cost->doubleOr("total", 0.0) : 0.0;
    const std::string label = kind == "compaction" ? "Compaction" : "Branch summary";
    emitSessionNotice(kind == "compaction" ? "compaction_cost" : "branch_summary_cost",
                      label + ": " + noticeFormatTokens(tokens) + " tokens billed" +
                          noticeFormatCost(total));
  }

  void emitUiNotify(const std::string& message, const std::string& notifyType) {
    if (!protocolOutput_) return;
    Json event = Json::object();
    event.set("type", "extension_ui_request");
    event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                        std::to_string(nextUiRequestId_.fetch_add(1)));
    event.set("method", "notify");
    event.set("message", message);
    if (!notifyType.empty()) event.set("notifyType", notifyType);
    emitLine(event);
  }

  std::string billingSessionId() const {
    if (session_ && sessionActive_) return session_->sessionId();
    if (agent_ && !agent_->sessionId().empty()) return agent_->sessionId();
    return config_.sessionId;
  }

  static bool isSubscriptionProviderId(const std::string& providerId) {
    static const std::set<std::string> kProviders = {
        "anthropic",      "openai",       "openai-codex", "github-copilot",
        "google-ai-ultra", "meta",         "xai",          "kimi-coding",
    };
    return kProviders.count(providerId) > 0;
  }

  bool providerUsesOAuth(const std::string& providerId) const {
    if (providerId.empty()) return false;
    std::filesystem::path writePath = config_.authWritePath.empty()
                                          ? std::filesystem::path(config_.agentDir) / "auth.json"
                                          : std::filesystem::path(config_.authWritePath);
    std::filesystem::path fallbackPath =
        config_.authFallbackPath.empty() ? std::filesystem::path()
                                         : std::filesystem::path(config_.authFallbackPath);
    pi::runtime::AuthStore store(writePath, fallbackPath);
    std::optional<Json> credential;
    std::string error;
    if (!store.readCredential(providerId, &credential, &error) || !credential ||
        !credential->isObject()) {
      return false;
    }
    return credential->stringOr("type") == "oauth";
  }

  std::string radiusCreditPoolFor(const pi::ai::Model& model) const {
    if (model.api != "pi-messages") return {};
    const std::string sessionId = billingSessionId();
    std::lock_guard<std::mutex> lock(billingMutex_);
    if (!billingPool_) return {};
    const BillingPoolState& state = *billingPool_;
    if (state.sessionId != sessionId || state.provider != model.provider ||
        state.modelId != model.id) {
      return {};
    }
    return state.pool;
  }

  std::string billingLabelFor(const pi::ai::Model& model) const {
    const std::string pool = radiusCreditPoolFor(model);
    if (pool == "plan") return "(sub)";
    if (pool == "payg") return "(payg)";
    if (model.provider == "kimi-coding") return "(sub)";
    if (isSubscriptionProviderId(model.provider) && providerUsesOAuth(model.provider)) {
      return "(sub)";
    }
    return {};
  }

  std::string currentBillingLabel() const {
    if (!agent_) return {};
    return billingLabelFor(agent_->model());
  }

  void handleBillingHeaders(const pi::ai::Model& model, long status,
                            const std::vector<std::pair<std::string, std::string>>& headers) {
    if (status < 200 || status >= 300) return;
    std::string headerPool;
    if (model.api == "pi-messages") {
      for (const auto& header : headers) {
        std::string name = header.first;
        for (char& ch : name) {
          ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (name == "x-radius-credit-pool") {
          headerPool = header.second;
          break;
        }
      }
    }
    std::string warning;
    if (headerPool != "plan" && headerPool != "payg") {
      std::lock_guard<std::mutex> lock(billingMutex_);
      billingPool_.reset();
    } else {
      const std::string sessionId = billingSessionId();
      std::lock_guard<std::mutex> lock(billingMutex_);
      std::string previous;
      if (billingPool_ && model.api == "pi-messages" &&
          billingPool_->sessionId == sessionId && billingPool_->provider == model.provider &&
          billingPool_->modelId == model.id) {
        previous = billingPool_->pool;
      }
      billingPool_ = BillingPoolState{sessionId, model.provider, model.id, headerPool};
      if (previous == "plan" && headerPool == "payg") {
        warning = "Your Radius membership credits have been used up. This model is now using "
                  "pay-as-you-go credits.";
      }
    }
    const std::string label = billingLabelFor(model);
    std::string previousLabel;
    {
      std::lock_guard<std::mutex> lock(billingMutex_);
      previousLabel = lastBillingLabel_;
      lastBillingLabel_ = label;
    }
    if (label != previousLabel) {
      Json event = Json::object();
      event.set("type", "billing_label");
      event.set("label", label);
      emitLine(event);
    }
    if (!warning.empty()) emitUiNotify(warning, "warning");
  }

  void onAgentEvent(const AgentEvent& event) {
    if (event.type == AgentEvent::Type::AgentStart) {
      turnIndex_ = 0;
    }
    if (event.type == AgentEvent::Type::AgentStart || event.type == AgentEvent::Type::AgentEnd) {
      refreshPluginSnapshot();
    }
    if (event.type == AgentEvent::Type::TurnEnd) {
      handleTurnEndBoundary(event);
    }
    if (pluginHost_ && event.type != AgentEvent::Type::MessageEnd &&
        event.type != AgentEvent::Type::TurnEnd) {
      static const char* kNames[] = {"agent_start", "agent_end", "turn_start", "turn_end",
                                     "message_start", "message_update", "message_end",
                                     "tool_execution_start", "tool_execution_update",
                                     "tool_execution_end"};
      const size_t index = static_cast<size_t>(event.type);
      if (index < sizeof(kNames) / sizeof(kNames[0])) {
        pluginHost_->emitEvent(kNames[index], event.toJson());
      }
    }
    if (event.type == AgentEvent::Type::AgentEnd) {
      Json json = event.toJson();
      json.set("willRetry", computeWillRetry(event));
      if (systemEmittedThisRun_) {
        Json messages = Json::array();
        messages.push(ensureSystemMessage());
        for (const auto& item : json.at("messages").asArray()) messages.push(item);
        json.set("messages", std::move(messages));
      }
      emitLine(json);
    } else if (event.type == AgentEvent::Type::MessageUpdate) {
      emitLine(messageUpdateToJson(event));
    } else if (event.type == AgentEvent::Type::AgentStart) {
      systemEmittedThisRun_ = false;
      emitLine(event.toJson());
    } else if (event.type == AgentEvent::Type::TurnStart) {
      emitLine(event.toJson());
      if (!systemMessageEmitted_) {
        emitSystemMessageEvents();
        systemMessageEmitted_ = true;
        systemMessageInTranscript_ = true;
        systemEmittedThisRun_ = true;
      }
    } else {
      std::optional<std::string> cacheMissText;
      std::optional<std::string> reasoningDropText;
      if (event.type == AgentEvent::Type::MessageEnd && event.message &&
          event.message->role == pi::agent::AgentMessage::Role::Assistant &&
          event.message->assistant) {
        reasoningDropText = reasoningDropNoticeText(*event.message->assistant);
        cacheMissText = cacheMissNoticeText(*event.message->assistant);
      }
      if (event.type == AgentEvent::Type::MessageEnd && sessionActive_ && event.message &&
          event.message->role != pi::agent::AgentMessage::Role::System) {
        const pi::session::SessionEntry entry =
            session_->appendMessage(pi::agent::agentMessageToJson(*event.message));
        persistEntry(entry);
        if (event.message->role == pi::agent::AgentMessage::Role::Assistant) {
          lastAssistantEntryId_ = entry.id;
          if (event.message->assistant) {
            const auto& usage = event.message->assistant->usage;
            cacheWarmingSetPromptTokens(usage.input + usage.cacheRead + usage.cacheWrite);
          }
        }
      }
      emitLine(event.toJson());
      if (reasoningDropText) emitSessionNotice("reasoning_drop", *reasoningDropText);
      if (cacheMissText) emitSessionNotice("cache_miss", *cacheMissText);
    }
  }

  void emitAgentSettled(bool aborted) {
    cacheWarmingOnAgentSettled();
    Json event = Json::object();
    event.set("type", "agent_settled");
    event.set("aborted", aborted);
    emitExtensionEvent("agent_settled", event);
    emitLine(event);
  }

  bool computeWillRetry(const AgentEvent& event) const {
    if (!config_.autoRetry) return false;
    const int attempt = retryAttempt_.load();
    if (attempt >= config_.retry.maxRetries) return false;
    for (auto it = event.messages.rbegin(); it != event.messages.rend(); ++it) {
      if (it->role == AgentMessage::Role::Assistant && it->assistant) {
        return pi::ai::isRetryableAssistantError(*it->assistant);
      }
    }
    return false;
  }

  void emitAutoRetryStart(int attempt, int maxAttempts, int64_t delayMs,
                          const std::string& errorMessage) {
    Json event = Json::object();
    event.set("type", "auto_retry_start");
    event.set("attempt", attempt);
    event.set("maxAttempts", maxAttempts);
    event.set("delayMs", delayMs);
    event.set("errorMessage", errorMessage);
    emitLine(event);
  }

  void emitAutoRetryEnd(bool success, int attempt,
                        const std::optional<std::string>& finalError = std::nullopt) {
    Json event = Json::object();
    event.set("type", "auto_retry_end");
    event.set("success", success);
    event.set("attempt", attempt);
    if (!success && finalError) event.set("finalError", *finalError);
    emitLine(event);
  }

  bool sleepRetryDelay(int64_t delayMs) {
    if (retryCancelRequested_.load()) return false;
    if (delayMs <= 0) return true;
    std::unique_lock<std::mutex> lock(retryMutex_);
    retryCv_.wait_for(lock, std::chrono::milliseconds(delayMs),
                      [this]() { return retryCancelRequested_.load(); });
    return !retryCancelRequested_.load();
  }

  void omitFailedAttemptFromContext() {
    auto messages = agent_->messages();
    int lastAssistant = -1;
    for (int i = static_cast<int>(messages.size()) - 1; i >= 0; --i) {
      if (messages[static_cast<size_t>(i)].role == AgentMessage::Role::Assistant) {
        lastAssistant = i;
        break;
      }
    }
    if (lastAssistant >= 0) {
      messages.erase(messages.begin() + lastAssistant);
      agent_->setMessages(std::move(messages));
    }
    if (sessionActive_ && session_ && !lastAssistantEntryId_.empty()) {
      const pi::session::SessionEntry edit =
          session_->appendContextEdit(lastAssistantEntryId_, std::nullopt);
      persistEntry(edit);
      lastAssistantEntryId_.clear();
      Json event = Json::object();
      event.set("type", "entry_appended");
      event.set("entry", edit.toJson());
      emitLine(event);
    }
  }

  const pi::ai::AssistantMessage* latestAssistant(const std::vector<AgentMessage>& messages) const {
    for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
      if (it->role == AgentMessage::Role::Assistant && it->assistant) return &(*it->assistant);
    }
    return nullptr;
  }

  Json usageToJson(const pi::ai::Usage& usage) const {
    Json json = Json::object();
    json.set("input", usage.input);
    json.set("output", usage.output);
    json.set("cacheRead", usage.cacheRead);
    json.set("cacheWrite", usage.cacheWrite);
    json.set("totalTokens", usage.totalTokens);
    if (usage.reasoning) json.set("reasoning", *usage.reasoning);
    Json cost = Json::object();
    cost.set("input", usage.cost.input);
    cost.set("output", usage.cost.output);
    cost.set("cacheRead", usage.cost.cacheRead);
    cost.set("cacheWrite", usage.cost.cacheWrite);
    cost.set("total", usage.cost.total);
    json.set("cost", std::move(cost));
    return json;
  }

  static void addUsageJson(Json& total, const Json& part) {
    if (!total.isObject()) total = Json::object();
    if (!part.isObject()) return;
    for (const char* key : {"input", "output", "cacheRead", "cacheWrite", "totalTokens", "reasoning"}) {
      const int64_t value = part.intOr(key, 0);
      if (value != 0 || total.has(key)) total.set(key, total.intOr(key, 0) + value);
    }
    if (const Json* cost = part.find("cost"); cost && cost->isObject()) {
      Json totalCost = total.find("cost") && total.find("cost")->isObject()
                           ? *total.find("cost")
                           : Json::object();
      for (const char* key : {"input", "output", "cacheRead", "cacheWrite", "total"}) {
        totalCost.set(key, totalCost.doubleOr(key, 0.0) + cost->doubleOr(key, 0.0));
      }
      total.set("cost", std::move(totalCost));
    }
  }

  struct SummaryCallResult {
    bool ok = false;
    bool aborted = false;
    std::string text;
    Json usage = Json::object();
    std::string error;
  };

  SummaryCallResult callSummarizationModel(const std::string& promptText, const std::string& label,
                                           const std::string& reason = "manual",
                                           const std::string& source = "compaction") {
    int attempt = 0;
    bool scheduledRetry = false;
    auto sleepAbortable = [&](int64_t delayMs) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
      while (std::chrono::steady_clock::now() < deadline) {
        if (fullAbortRequested_.load() || retryCancelRequested_.load()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      return !fullAbortRequested_.load() && !retryCancelRequested_.load();
    };
    auto emitRetryFinished = [&]() {
      if (!scheduledRetry) return;
      scheduledRetry = false;
      Json event = Json::object();
      event.set("type", "summarization_retry_finished");
      emitLine(event);
    };
    while (true) {
      SummaryCallResult out;
      const pi::ai::ProviderConfig provider = agent_->provider();
      const pi::ai::Model model = agent_->model();
      pi::ai::StreamRequest request;
      request.systemPrompt = pi::session::summarizationSystemPrompt();
      pi::ai::ChatMessage user;
      user.role = "user";
      user.content.push_back(ContentBlock::makeText(promptText));
      request.messages.push_back(std::move(user));
      request.thinkingBudgets = config_.thinkingBudgets;
      // Summaries must not pollute the active session's prompt cache; use a
      // fresh routing session ID per call just like upstream completeSummarization.
      request.cacheRetention = "none";
      request.sessionId = pi::ai::randomUuidV4();
      request.transport = config_.transport;
      request.websocketConnectTimeoutMs = config_.websocketConnectTimeoutMs;
      request.identity = defaultCodingAgentIdentity();
      request.maxRetries = config_.retry.providerMaxRetries;
      request.maxRetryDelayMs = config_.retry.maxRetryDelayMs;
      if (config_.retry.providerTimeoutMs > 0) request.timeoutMs = config_.retry.providerTimeoutMs;
      if (model.reasoning && agent_->thinkingLevel() != pi::agent::ThinkingLevel::Off) {
        request.reasoningEffort = pi::agent::thinkingLevelToEffort(agent_->thinkingLevel());
      }
      pi::ai::HttpOptions options;
      options.isCancelled = [this]() { return fullAbortRequested_.load(); };
      pi::ai::StreamClient client;
      auto result = client.stream(provider, model, request,
                                  [](const pi::ai::StreamEvent&) {}, options);
      if (fullAbortRequested_.load() || result.message.stopReason == pi::ai::StopReason::Aborted) {
        if (scheduledRetry) {
          emitRetryFinished();
        }
        out.aborted = true;
        out.error = label + " cancelled";
        return out;
      }
      bool failed = false;
      if (!result.ok || result.message.stopReason == pi::ai::StopReason::Error ||
          result.message.stopReason == pi::ai::StopReason::Length) {
        if (result.message.stopReason == pi::ai::StopReason::Length) {
          out.error = label + " failed: generation hit the token cap and the summary is incomplete";
        } else {
          std::string detail = result.error;
          if (result.message.errorMessage && !result.message.errorMessage->empty()) {
            detail = *result.message.errorMessage;
          }
          if (detail.empty()) detail = "Unknown error";
          out.error = label + " failed: " + detail;
        }
        failed = true;
      }
      if (!failed) {
        std::string text;
        for (const auto& block : result.message.content) {
          if (block.type == ContentType::ToolCall) {
            out.error = label + " attempted to call a tool";
            failed = true;
            break;
          }
          if (block.type == ContentType::Text) {
            if (!text.empty()) text += "\n";
            text += block.text;
          }
        }
        if (!failed) {
          out.ok = true;
          out.text = std::move(text);
          out.usage = usageToJson(result.message.usage);
        }
      }
      if (!failed) {
        emitRetryFinished();
        return out;
      }
      const int maxRetries = config_.retry.enabled ? config_.retry.maxRetries : 0;
      const bool retryable =
          result.message.stopReason == pi::ai::StopReason::Error &&
          pi::ai::isRetryableErrorMessage(out.error);
      if (attempt >= maxRetries || !retryable) {
        emitRetryFinished();
        return out;
      }
      ++attempt;
      scheduledRetry = true;
      const int64_t delayMs = pi::ai::retryDelayMs(config_.retry, attempt);
      Json scheduled = Json::object();
      scheduled.set("type", "summarization_retry_scheduled");
      scheduled.set("attempt", attempt);
      scheduled.set("maxAttempts", maxRetries);
      scheduled.set("delayMs", delayMs);
      scheduled.set("errorMessage", out.error);
      emitLine(scheduled);
      if (!sleepAbortable(delayMs)) {
        emitRetryFinished();
        out.aborted = true;
        out.error = label + " cancelled";
        return out;
      }
      Json startEvent = Json::object();
      startEvent.set("type", "summarization_retry_attempt_start");
      startEvent.set("source", source);
      if (source == "compaction") startEvent.set("reason", reason);
      emitLine(startEvent);
    }
  }

  pi::session::CompactionSummaryOutput generateCompactionOutput(
      const pi::session::CompactionPreparation& preparation,
      const std::string& customInstructions, const std::string& reason = "manual") {
    pi::session::CompactionSummaryOutput output;
    if (preparation.isSplitTurn && !preparation.turnPrefixMessages.empty()) {
      std::string historyText = preparation.previousSummary
                                    ? *preparation.previousSummary
                                    : std::string("No prior history.");
      Json historyUsage = Json::object();
      if (!preparation.messagesToSummarize.empty()) {
        auto historyResult = callSummarizationModel(
            pi::session::buildCompactionSummaryPrompt(preparation, customInstructions),
            "Summarization", reason);
        if (!historyResult.ok) throw std::runtime_error(historyResult.error);
        historyText = historyResult.text;
        historyUsage = historyResult.usage;
      }
      auto turnResult = callSummarizationModel(
          pi::session::buildTurnPrefixSummaryPrompt(preparation.turnPrefixMessages,
                                                    customInstructions),
          "Summarization", reason);
      if (!turnResult.ok) throw std::runtime_error(turnResult.error);
      output.summary = historyText + "\n\n---\n\n**Turn Context (split turn):**\n\n" +
                       turnResult.text;
      output.usage = historyUsage;
      if (output.usage.isObject() && !output.usage.asObject().empty()) {
        addUsageJson(output.usage, turnResult.usage);
      } else {
        output.usage = turnResult.usage;
      }
    } else {
      auto result = callSummarizationModel(
          pi::session::buildCompactionSummaryPrompt(preparation, customInstructions),
          "Summarization", reason);
      if (!result.ok) throw std::runtime_error(result.error);
      output.summary = result.text;
      output.usage = result.usage;
    }
    Json details = Json::object();
    Json reads = Json::array();
    for (const auto& path : preparation.readFiles) reads.push(std::string(path));
    Json modified = Json::array();
    for (const auto& path : preparation.modifiedFiles) modified.push(std::string(path));
    details.set("readFiles", std::move(reads));
    details.set("modifiedFiles", std::move(modified));
    output.details = std::move(details);
    return output;
  }

  RunResult runAgentPromptWithRetry(const std::function<RunResult()>& invoke) {
    retryAttempt_.store(0);
    retryCancelRequested_.store(false);
    fullAbortRequested_.store(false);
    pendingBoundaryContinue_.store(false);
    bool overflowRecoveryAttempted = false;
    RunResult result = invoke();
    int attempt = 0;
    while (true) {
      if (pendingBoundaryContinue_.exchange(false) &&
          result.stopReason != pi::ai::StopReason::Aborted &&
          !fullAbortRequested_.load()) {
        result = agent_->continueRun();
        continue;
      }
      if (result.stopReason == pi::ai::StopReason::Aborted) {
        if (attempt > 0) emitAutoRetryEnd(false, attempt, "Retry cancelled");
        retryAttempt_.store(0);
        retryCancelRequested_.store(false);
        fullAbortRequested_.store(false);
        return result;
      }
      const auto messages = agent_->messages();
      const pi::ai::AssistantMessage* assistant = latestAssistant(messages);
      const auto model = agent_->model();
      bool contextOverflow = false;
      bool recoverableLength = false;
      if (assistant && config_.compaction.enabled) {
        contextOverflow = pi::ai::isContextOverflow(*assistant, model.contextWindow);
        recoverableLength = pi::ai::isRecoverableLength(*assistant, model.maxTokens);
      }
      const bool isError = result.stopReason == pi::ai::StopReason::Error;
      const std::string errorText =
          !result.error.empty() ? result.error : std::string("Unknown error");
      const bool retryable =
          isError && !contextOverflow && !recoverableLength &&
          pi::ai::isRetryableErrorMessage(errorText);
      if (retryable) {
        if (!config_.autoRetry || attempt >= config_.retry.maxRetries) {
          if (attempt > 0) emitAutoRetryEnd(false, attempt, errorText);
          retryAttempt_.store(0);
          retryCancelRequested_.store(false);
          fullAbortRequested_.store(false);
          return result;
        }
        ++attempt;
        retryAttempt_.store(attempt);
        const int64_t delayMs = pi::ai::retryDelayMs(config_.retry, attempt);
        emitAutoRetryStart(attempt, config_.retry.maxRetries, delayMs, errorText);
        omitFailedAttemptFromContext();
        if (!sleepRetryDelay(delayMs)) {
          emitAutoRetryEnd(false, attempt, "Retry cancelled");
          if (fullAbortRequested_.load()) {
            result.stopReason = pi::ai::StopReason::Aborted;
            result.error = "Retry cancelled";
          }
          retryAttempt_.store(0);
          retryCancelRequested_.store(false);
          fullAbortRequested_.store(false);
          return result;
        }
        result = agent_->continueRun();
        continue;
      }
      if (attempt > 0) {
        if (isError) emitAutoRetryEnd(false, attempt, errorText);
        else emitAutoRetryEnd(true, attempt);
      }
      retryAttempt_.store(0);
      retryCancelRequested_.store(false);

      if ((contextOverflow || recoverableLength) && config_.compaction.enabled && session_) {
        const bool willRetry = assistant && assistant->stopReason != pi::ai::StopReason::Stop;
        if (!willRetry) {
          runAutoCompaction("overflow", false);
          fullAbortRequested_.store(false);
          return result;
        }
        if (!overflowRecoveryAttempted) {
          overflowRecoveryAttempted = true;
          omitFailedAttemptFromContext();
          auto compacted = runAutoCompaction("overflow", true);
          if (compacted) {
            result = agent_->continueRun();
            continue;
          }
          fullAbortRequested_.store(false);
          return result;
        }
        const std::string errorMessage =
            contextOverflow
                ? "Context overflow recovery failed after one compact-and-retry attempt. Try "
                  "reducing context or switching to a larger-context model."
                : "Truncated response recovery failed after one compact-and-retry attempt.";
        Json event = Json::object();
        event.set("type", "compaction_end");
        event.set("reason", "overflow");
        event.set("aborted", false);
        event.set("willRetry", false);
        event.set("errorMessage", errorMessage);
        emitLine(event);
        fullAbortRequested_.store(false);
        return result;
      }
      if (result.stopReason != pi::ai::StopReason::Aborted &&
          !fullAbortRequested_.load() && runBeforeSettleBoundary()) {
        result = agent_->continueRun();
        continue;
      }
      fullAbortRequested_.store(false);
      return result;
    }
  }

  void finishRun() {
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      running_ = false;
    }
    runCv_.notify_all();
  }

  struct PendingUiRequest {
    bool done = false;
    Json response;
  };

  void handleExtensionUiResponse(const Json& command) {
    std::string id;
    if (const Json* idValue = command.find("id")) {
      if (idValue->isString()) id = idValue->asString();
      else if (idValue->isNumber()) id = idValue->dump();
    }
    if (id.empty()) return;
    std::lock_guard<std::mutex> lock(uiMutex_);
    auto found = pendingUi_.find(id);
    if (found == pendingUi_.end()) return;
    found->second->response = command;
    found->second->done = true;
    uiCv_.notify_all();
  }

  Json dialogDefault(bool confirm) const {
    Json result = Json::object();
    if (confirm) result.set("confirmed", false);
    else result.set("value", Json());
    result.set("cancelled", true);
    return result;
  }

  Json requestExtensionUiDialog(const std::string& wireMethod, const Json& params,
                                bool confirm, int64_t timeoutMs) {
    if (!protocolOutput_) return dialogDefault(confirm);
    const std::string id = "ui-" + std::to_string(nowMs()) + "-" +
                           std::to_string(nextUiRequestId_.fetch_add(1));
    auto pending = std::make_shared<PendingUiRequest>();
    {
      std::lock_guard<std::mutex> lock(uiMutex_);
      pendingUi_[id] = pending;
    }
    Json event = Json::object();
    event.set("type", "extension_ui_request");
    event.set("id", id);
    event.set("method", wireMethod);
    for (const auto& kv : params.asObject()) event.set(kv.first, kv.second);
    if (timeoutMs > 0) event.set("timeout", timeoutMs);
    emitLine(event);
    {
      std::unique_lock<std::mutex> lock(uiMutex_);
      bool completed;
      if (timeoutMs > 0) {
        completed = uiCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                   [&]() { return pending->done || uiShuttingDown_; });
      } else {
        uiCv_.wait(lock, [&]() { return pending->done || uiShuttingDown_; });
        completed = true;
      }
      auto found = pendingUi_.find(id);
      if (completed && pending->done) {
        Json response = pending->response;
        if (found != pendingUi_.end()) pendingUi_.erase(found);
        const bool cancelled = response.boolOr("cancelled", false);
        Json result = Json::object();
        if (confirm) {
          result.set("confirmed", cancelled ? false : response.boolOr("confirmed", false));
        } else if (cancelled || !response.find("value") || !response.find("value")->isString()) {
          result.set("value", Json());
        } else {
          result.set("value", response.find("value")->asString());
        }
        result.set("cancelled", cancelled);
        return result;
      }
      if (found != pendingUi_.end()) pendingUi_.erase(found);
    }
    return dialogDefault(confirm);
  }

  Json handleExtensionUiRequest(const std::string& method, const Json& params) {
    auto emitPromptEvent = [&](const char* type, const std::string& kind,
                               const std::string& title) {
      Json event = Json::object();
      event.set("type", type);
      event.set("reason", "ui_prompt");
      event.set("kind", kind);
      if (!title.empty()) event.set("title", title);
      emitExtensionEvent(type, event);
    };
    if (method == "ui/select" || method == "ui/confirm" || method == "ui/input" ||
        method == "ui/editor") {
      const std::string kind = method.substr(3);
      const std::string title = params.stringOr("title");
      emitPromptEvent("ui_prompt_start", kind, title);
      struct PromptGuard {
        RpcServer* self;
        std::string kind;
        std::string title;
        ~PromptGuard() { self->emitExtensionEvent("ui_prompt_end", [&]() {
          Json event = Json::object();
          event.set("type", "ui_prompt_end");
          event.set("reason", "ui_prompt");
          event.set("kind", kind);
          if (!title.empty()) event.set("title", title);
          return event;
        }()); }
      } guard{this, kind, title};
      if (method == "ui/select") {
      Json fields = Json::object();
      fields.set("title", params.stringOr("title"));
      Json options = Json::array();
      if (const Json* raw = params.find("options"); raw && raw->isArray()) {
        for (const auto& item : raw->asArray()) {
          if (item.isString()) options.push(std::string(item.asString()));
        }
      }
      fields.set("options", std::move(options));
      const int64_t timeout = params.intOr("timeout", 0);
      return requestExtensionUiDialog("select", fields, false, timeout);
    }
    if (method == "ui/confirm") {
      Json fields = Json::object();
      fields.set("title", params.stringOr("title"));
      fields.set("message", params.stringOr("message"));
      const int64_t timeout = params.intOr("timeout", 0);
      return requestExtensionUiDialog("confirm", fields, true, timeout);
    }
    if (method == "ui/input") {
      Json fields = Json::object();
      fields.set("title", params.stringOr("title"));
      if (const Json* placeholder = params.find("placeholder");
          placeholder && placeholder->isString()) {
        fields.set("placeholder", placeholder->asString());
      }
      const int64_t timeout = params.intOr("timeout", 0);
      return requestExtensionUiDialog("input", fields, false, timeout);
    }
    if (method == "ui/editor") {
      Json fields = Json::object();
      fields.set("title", params.stringOr("title"));
      if (const Json* prefill = params.find("prefill"); prefill && prefill->isString()) {
        fields.set("prefill", prefill->asString());
      }
      return requestExtensionUiDialog("editor", fields, false, 0);
      }
    }
    if (method == "ui/notify") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "notify");
        event.set("message", params.stringOr("message"));
        if (const Json* notifyType = params.find("notifyType");
            notifyType && notifyType->isString()) {
          event.set("notifyType", notifyType->asString());
        }
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/setStatus") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "setStatus");
        event.set("statusKey", params.stringOr("statusKey", params.stringOr("key")));
        if (const Json* text = params.find("statusText");
            text && text->isString()) {
          event.set("statusText", text->asString());
        } else if (const Json* fallbackText = params.find("text"); fallbackText && fallbackText->isString()) {
          event.set("statusText", fallbackText->asString());
        }
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/setWidget") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "setWidget");
        event.set("widgetKey", params.stringOr("widgetKey", params.stringOr("key")));
        if (const Json* lines = params.find("widgetLines"); lines && lines->isArray()) {
          Json array = Json::array();
          for (const auto& item : lines->asArray()) {
            if (item.isString()) array.push(std::string(item.asString()));
          }
          event.set("widgetLines", std::move(array));
        }
        if (const Json* placement = params.find("widgetPlacement");
            placement && placement->isString()) {
          event.set("widgetPlacement", placement->asString());
        }
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/setTitle") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "setTitle");
        event.set("title", params.stringOr("title"));
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/setEditorText") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "set_editor_text");
        event.set("text", params.stringOr("text"));
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/custom") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "custom");
        event.set("customId", params.intOr("customId", 0));
        if (const Json* lines = params.find("lines"); lines && lines->isArray()) {
          event.set("lines", *lines);
        }
        event.set("overlay", params.boolOr("overlay", false));
        if (const Json* overlayOptions = params.find("overlayOptions");
            overlayOptions && !overlayOptions->isNull()) {
          event.set("overlayOptions", *overlayOptions);
        }
        event.set("initial", params.boolOr("initial", false));
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/custom.close") {
      if (protocolOutput_) {
        Json event = Json::object();
        event.set("type", "extension_ui_request");
        event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                             std::to_string(nextUiRequestId_.fetch_add(1)));
        event.set("method", "customClose");
        event.set("customId", params.intOr("customId", 0));
        if (const Json* result = params.find("result")) event.set("result", *result);
        emitLine(event);
      }
      return Json::object();
    }
    if (method == "ui/overlay") return Json();
    auto emitSimpleUi = [&](const std::string& eventMethod, const char* key1 = nullptr,
                            const char* key2 = nullptr) {
      if (!protocolOutput_) return;
      Json event = Json::object();
      event.set("type", "extension_ui_request");
      event.set("id", "ui-" + std::to_string(nowMs()) + "-" +
                           std::to_string(nextUiRequestId_.fetch_add(1)));
      event.set("method", eventMethod);
      for (const auto& kv : params.asObject()) event.set(kv.first, kv.second);
      (void)key1;
      (void)key2;
      emitLine(event);
    };
    if (method == "ui/terminalInput") { emitSimpleUi("terminalInput"); return Json::object(); }
    if (method == "ui/setWorkingMessage") { emitSimpleUi("setWorkingMessage"); return Json::object(); }
    if (method == "ui/setWorkingVisible") { emitSimpleUi("setWorkingVisible"); return Json::object(); }
    if (method == "ui/setWorkingIndicator") { emitSimpleUi("setWorkingIndicator"); return Json::object(); }
    if (method == "ui/setHiddenThinkingLabel") { emitSimpleUi("setHiddenThinkingLabel"); return Json::object(); }
    if (method == "ui/setFooter") { emitSimpleUi("setFooter"); return Json::object(); }
    if (method == "ui/setHeader") { emitSimpleUi("setHeader"); return Json::object(); }
    if (method == "ui/setEditorComponent") { emitSimpleUi("setEditorComponent"); return Json::object(); }
    if (method == "ui/addAutocompleteProvider") { emitSimpleUi("addAutocompleteProvider"); return Json::object(); }
    if (method == "ui/pasteToEditor") { emitSimpleUi("pasteToEditor"); return Json::object(); }
    if (method == "ui/setToolsExpanded") { emitSimpleUi("setToolsExpanded"); return Json::object(); }
    if (method == "ui/editorRender") { emitSimpleUi("editorRender"); return Json::object(); }
    if (method == "ui/editorEvent") { emitSimpleUi("editorEvent"); return Json::object(); }
    if (method == "ui/getEditorText") return Json("");
    throw std::runtime_error("Unknown extension UI method: " + method);
  }

  void handleLine(const std::string& line) {
    std::string parseError;
    Json command = Json::parse(line, &parseError);
    if (!parseError.empty() || !command.isObject()) {
      emitError(std::nullopt, "parse",
                "Failed to parse command: " + (parseError.empty() ? "expected object" : parseError));
      return;
    }
    std::optional<Json> id;
    if (const Json* idValue = command.find("id")) id = *idValue;
    const std::string type = command.stringOr("type");
    if (type == "extension_ui_response") {
      handleExtensionUiResponse(command);
      return;
    }
    if (type == "get_state") {
      handleGetState(id);
    } else if (type == "get_plugins") {
      handleGetPlugins(id);
    } else if (type == "get_ui_settings") {
      handleGetUiSettings(id);
    } else if (type == "get_messages") {
      handleGetMessages(id);
    } else if (type == "prompt") {
      handlePrompt(id, command);
    } else if (type == "steer") {
      handleQueue(id, command, "steer");
    } else if (type == "follow_up") {
      handleQueue(id, command, "follow_up");
    } else if (type == "abort") {
      handleAbort(id);
    } else if (type == "set_steering_mode") {
      handleSetSteeringMode(id, command);
    } else if (type == "set_model") {
      handleSetModel(id, command);
    } else if (type == "switch_session") {
      handleSwitchSession(id, command);
    } else if (type == "import_session") {
      handleImportSession(id, command);
    } else if (type == "compact") {
      handleCompact(id, command);
    } else if (type == "clear_queue") {
      handleClearQueue(id);
    } else if (type == "new_session") {
      handleNewSession(id, command);
    } else if (type == "cycle_model") {
      const bool backward = command.stringOr("direction") == "backward" ||
                            command.boolOr("backward", false);
      handleCycleModel(id, backward);
    } else if (type == "get_available_models") {
      handleGetAvailableModels(id);
    } else if (type == "set_thinking_level") {
      handleSetThinkingLevel(id, command);
    } else if (type == "cycle_thinking_level") {
      handleCycleThinkingLevel(id);
    } else if (type == "get_available_thinking_levels") {
      handleGetAvailableThinkingLevels(id);
    } else if (type == "set_follow_up_mode") {
      handleSetFollowUpMode(id, command);
    } else if (type == "set_auto_compaction") {
      handleSetAutoCompaction(id, command);
    } else if (type == "set_auto_retry") {
      handleSetAutoRetry(id, command);
    } else if (type == "update_settings") {
      handleUpdateSettings(id, command);
    } else if (type == "abort_retry") {
      handleAbortRetry(id);
    } else if (type == "bash") {
      handleBash(id, command);
    } else if (type == "generate_images") {
      handleGenerateImages(id, command);
    } else if (type == "classify") {
      handleClassify(id, command);
    } else if (type == "get_media_task") {
      handleGetMediaTask(id, command);
    } else if (type == "cancel_media") {
      handleCancelMedia(id, command);
    } else if (type == "abort_bash") {
      handleAbortBash(id);
    } else if (type == "get_session_stats") {
      handleGetSessionStats(id);
    } else if (type == "get_cache_warming_status") {
      handleGetCacheWarmingStatus(id);
    } else if (type == "export_html") {
      handleExportHtml(id, command);
    } else if (type == "create_bug_report") {
      handleCreateBugReport(id, command);
    } else if (type == "share_session") {
      handleShareSession(id, command);
    } else if (type == "get_trust_status") {
      handleGetTrustStatus(id);
    } else if (type == "set_project_trust") {
      handleSetProjectTrust(id, command);
    } else if (type == "fork") {
      handleFork(id, command);
    } else if (type == "clone") {
      handleClone(id);
    } else if (type == "get_fork_messages") {
      handleGetForkMessages(id);
    } else if (type == "get_entries") {
      handleGetEntries(id, command);
    } else if (type == "get_tree") {
      handleGetTree(id);
    } else if (type == "switch_leaf") {
      handleSwitchLeaf(id, command);
    } else if (type == "get_last_assistant_text") {
      handleGetLastAssistantText(id);
    } else if (type == "set_session_name") {
      handleSetSessionName(id, command);
    } else if (type == "set_label") {
      handleSetLabel(id, command);
    } else if (type == "get_shortcuts") {
      handleGetShortcuts(id);
    } else if (type == "invoke_shortcut") {
      handleInvokeShortcut(id, command);
    } else if (type == "get_commands") {
      handleGetCommands(id);
    } else if (type == "get_mcp_status") {
      handleGetMcpStatus(id);
    } else if (type == "reload") {
      handleReload(id, "reload");
    } else if (type == "render_message") {
      Json data = Json::object();
      if (pluginHost_) {
        data = pluginHost_->renderCustomMessage(
            command.stringOr("customType"), command.find("message") ? *command.find("message") : Json::object(),
            command.find("options") ? *command.find("options") : Json::object(),
            static_cast<int>(command.intOr("width", 80)));
      }
      emitSuccess(id, "render_message", &data);
    } else if (type == "render_entry") {
      Json data = Json::object();
      if (pluginHost_) {
        data = pluginHost_->renderCustomEntry(
            command.stringOr("customType"), command.find("entry") ? *command.find("entry") : Json::object(),
            command.find("options") ? *command.find("options") : Json::object(),
            static_cast<int>(command.intOr("width", 80)));
      }
      emitSuccess(id, "render_entry", &data);
    } else if (type == "render_tool") {
      Json data = Json::object();
      if (pluginHost_) {
        data = pluginHost_->renderTool(
            command.stringOr("toolName"), command.stringOr("phase", "call"),
            command.find("payload") ? *command.find("payload") : Json::object(),
            command.find("options") ? *command.find("options") : Json::object(),
            command.find("context") ? *command.find("context") : Json::object(),
            static_cast<int>(command.intOr("width", 80)));
      }
      emitSuccess(id, "render_tool", &data);
    } else if (type == "transform_markdown") {
      Json data = Json::object();
      std::string text = command.stringOr("text");
      if (pluginHost_) {
        text = pluginHost_->transformMarkdown(
            text, command.find("context") ? *command.find("context") : Json::object());
      }
      data.set("text", text);
      emitSuccess(id, "transform_markdown", &data);
    } else if (type == "autocomplete_get") {
      Json data = Json();
      if (pluginHost_) {
        data = pluginHost_->autocompleteGet(
            command.find("lines") ? *command.find("lines") : Json::array(),
            static_cast<int>(command.intOr("cursorLine", 0)),
            static_cast<int>(command.intOr("cursorCol", 0)),
            command.boolOr("force", false));
      }
      emitSuccess(id, "autocomplete_get", data.isNull() ? nullptr : &data);
    } else if (type == "autocomplete_apply") {
      Json data = Json::object();
      if (pluginHost_) {
        data = pluginHost_->autocompleteApply(
            command.find("lines") ? *command.find("lines") : Json::array(),
            static_cast<int>(command.intOr("cursorLine", 0)),
            static_cast<int>(command.intOr("cursorCol", 0)),
            command.find("item") ? *command.find("item") : Json::object(),
            command.stringOr("prefix"));
      }
      emitSuccess(id, "autocomplete_apply", &data);
    } else if (type == "terminal_input") {
      Json data = Json();
      if (pluginHost_) data = pluginHost_->terminalInput(command.stringOr("data"));
      emitSuccess(id, "terminal_input", data.isNull() ? nullptr : &data);
    } else if (type == "render_editor") {
      Json data = Json();
      if (pluginHost_) {
        data = pluginHost_->renderEditor(static_cast<int>(command.intOr("width", 80)),
                                           command.find("context") ? *command.find("context") : Json::object());
      }
      Json out = Json::object();
      if (data.isArray()) out.set("lines", data);
      emitSuccess(id, "render_editor", &out);
    } else if (type == "editor_input") {
      Json out = Json::object();
      out.set("handled", pluginHost_ ? pluginHost_->editorInput(command.stringOr("data")) : false);
      emitSuccess(id, "editor_input", &out);
    } else if (type == "custom_ui_input") {
      Json out = Json::object();
      out.set("handled", pluginHost_ &&
                              pluginHost_->customInput(command.intOr("customId", 0),
                                                         command.stringOr("data")));
      emitSuccess(id, "custom_ui_input", &out);
    } else if (type == "custom_ui_cancel") {
      Json out = Json::object();
      out.set("handled", pluginHost_ &&
                              pluginHost_->customCancel(command.intOr("customId", 0)));
      emitSuccess(id, "custom_ui_cancel", &out);
    } else {
      emitError(id, type, "Unknown command: " + type);
    }
  }

  struct BillingPoolState {
    std::string sessionId;
    std::string provider;
    std::string modelId;
    std::string pool;
  };

  struct CacheWarmDecisionData {
    std::string phase;
    double warmCost = 0.0;
    double missCost = 0.0;
    double continuationProbability = 0.0;
    double expectedSavings = 0.0;
    bool economicsAvailable = false;
    std::string action = "stop";
  };

  struct CacheWarmRunState {
    pi::ai::ProviderConfig provider;
    pi::ai::Model model;
    pi::ai::StreamRequest request;
    std::vector<AgentMessage> prefix;
    std::string sessionId;
    int64_t ttlMs = 0;
    int64_t delayMs = 0;
    int64_t refreshDeadlineAt = 0;
    int64_t startedAt = 0;
    int64_t nextWarmAt = 0;
    std::string phase = "streaming";
    bool timerActive = true;
    bool refreshing = false;
    bool extensionOverride = false;
    uint64_t generation = 0;
    std::shared_ptr<CancelToken> cancel;
  };

  struct CacheWarmStatusState {
    std::string state = "inactive";
    std::string reason = "waiting for first request";
    std::optional<int64_t> nextWarmAt;
    std::optional<CacheWarmDecisionData> decision;
    bool extensionOverride = false;
  };

  static constexpr int64_t kCacheWarmingMaxAgeMs = 60LL * 60LL * 1000LL;
  static constexpr int64_t kCacheWarmingMaxIdleAgeMs = 30LL * 60LL * 1000LL;
  static constexpr double kCacheWarmingMinimumExpectedSavings = 0.05;
  static constexpr double kCacheWarmingIdleContinuationProbability = 0.15;

  static int64_t cacheWarmingDelayMs(int64_t ttlMs) {
    if (ttlMs <= 10000) return -1;
    const double ninety = static_cast<double>(ttlMs) * 0.9;
    const int64_t margin = ttlMs - 10000;
    return std::max<int64_t>(1, static_cast<int64_t>(std::floor(std::min(ninety, static_cast<double>(margin)))));
  }

  double cacheWarmingPrice(const pi::ai::Model& model, int64_t input, int64_t output,
                           int64_t cacheRead, int64_t cacheWrite) const {
    const int64_t inputTokens = input + cacheRead + cacheWrite;
    double inputRate = model.cost.input;
    double outputRate = model.cost.output;
    double cacheReadRate = model.cost.cacheRead;
    double cacheWriteRate = model.cost.cacheWrite;
    const Json* cost = model.raw.isObject() ? model.raw.find("cost") : nullptr;
    if (cost && cost->isObject()) {
      const Json* tiers = cost->find("tiers");
      if (tiers && tiers->isArray()) {
        double matchedThreshold = -1.0;
        for (const auto& tier : tiers->asArray()) {
          if (!tier.isObject()) continue;
          const Json* aboveValue = tier.find("inputTokensAbove");
          if (!aboveValue || !aboveValue->isNumber()) continue;
          const double above = aboveValue->asDouble();
          if (static_cast<double>(inputTokens) > above && above > matchedThreshold) {
            matchedThreshold = above;
            inputRate = tier.doubleOr("input", inputRate);
            outputRate = tier.doubleOr("output", outputRate);
            cacheReadRate = tier.doubleOr("cacheRead", cacheReadRate);
            cacheWriteRate = tier.doubleOr("cacheWrite", cacheWriteRate);
          }
        }
      }
    }
    double imageRate = outputRate;
    bool hasImageRate = false;
    if (model.cost.imageOutput) {
      imageRate = *model.cost.imageOutput;
      hasImageRate = true;
    } else if (cost && cost->isObject()) {
      if (const Json* imageOutput = cost->find("imageOutput");
          imageOutput && imageOutput->isNumber()) {
        imageRate = imageOutput->asDouble();
        hasImageRate = true;
      }
    }
    const double inputCost = (inputRate / 1000000.0) * static_cast<double>(input);
    const double outputCost = hasImageRate
                                  ? (imageRate / 1000000.0) * static_cast<double>(output)
                                  : (outputRate / 1000000.0) * static_cast<double>(output);
    const double cacheReadCost = (cacheReadRate / 1000000.0) * static_cast<double>(cacheRead);
    const double cacheWriteCost = (cacheWriteRate / 1000000.0) * static_cast<double>(cacheWrite);
    return inputCost + outputCost + cacheReadCost + cacheWriteCost;
  }

  CacheWarmDecisionData cacheWarmingEvaluate(const pi::ai::Model& model,
                                             int64_t promptTokens,
                                             const std::string& phase) const {
    const double cacheHitCost = cacheWarmingPrice(model, 0, 0, promptTokens, 0);
    const double cacheMissCost = model.cost.cacheWrite > 0.0
                                     ? cacheWarmingPrice(model, 0, 0, 0, promptTokens)
                                     : cacheWarmingPrice(model, promptTokens, 0, 0, 0);
    const double warmCost = cacheWarmingPrice(model, 0, 1, promptTokens, 0);
    const double missCost = std::max(0.0, cacheMissCost - cacheHitCost);
    CacheWarmDecisionData decision;
    decision.phase = phase;
    decision.warmCost = warmCost;
    decision.missCost = missCost;
    decision.continuationProbability =
        phase == "idle" ? kCacheWarmingIdleContinuationProbability : 1.0;
    decision.economicsAvailable =
        promptTokens > 0 && (cacheHitCost > 0.0 || cacheMissCost > 0.0);
    decision.expectedSavings = decision.continuationProbability * missCost - warmCost;
    decision.action = decision.expectedSavings >= kCacheWarmingMinimumExpectedSavings ? "warm" : "stop";
    return decision;
  }

  static Json cacheWarmingDecisionJson(const CacheWarmDecisionData& decision) {
    Json json = Json::object();
    json.set("phase", decision.phase);
    json.set("warmCost", decision.warmCost);
    json.set("missCost", decision.missCost);
    json.set("continuationProbability", decision.continuationProbability);
    json.set("expectedSavings", decision.expectedSavings);
    json.set("economicsAvailable", decision.economicsAvailable);
    json.set("action", decision.action);
    return json;
  }

  static int64_t cacheWarmingPromptTokensFromMessages(const std::vector<AgentMessage>& messages) {
    for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
      if (it->role == AgentMessage::Role::Assistant && it->assistant) {
        const auto& usage = it->assistant->usage;
        return usage.input + usage.cacheRead + usage.cacheWrite;
      }
    }
    return 0;
  }

  bool cacheWarmingContextIsCurrent(const CacheWarmRunState& run) const {
    if (run.sessionId != (agent_ ? agent_->sessionId() : config_.sessionId)) return false;
    if (!agent_) return false;
    const pi::ai::Model currentModel = agent_->model();
    if (currentModel.provider != run.model.provider || currentModel.id != run.model.id) return false;
    const std::vector<AgentMessage> currentMessages = agent_->messages();
    if (currentMessages.size() < run.prefix.size()) return false;
    for (size_t i = 0; i < run.prefix.size(); ++i) {
      if (pi::agent::agentMessageToJson(run.prefix[i]).dump() !=
          pi::agent::agentMessageToJson(currentMessages[i]).dump()) {
        return false;
      }
    }
    return true;
  }

  void cacheWarmingStopLocked(const std::string& reason,
                              std::optional<CacheWarmDecisionData> decision = std::nullopt,
                              bool extensionOverride = false) {
    if (cacheWarmRun_ && cacheWarmRun_->cancel) cacheWarmRun_->cancel->cancel();
    cacheWarmRun_.reset();
    cacheWarmInactive_.state = "inactive";
    cacheWarmInactive_.reason = reason;
    cacheWarmInactive_.nextWarmAt.reset();
    cacheWarmInactive_.decision = std::move(decision);
    cacheWarmInactive_.extensionOverride = extensionOverride;
    cacheWarmCv_.notify_all();
  }

  void cacheWarmingScheduleLocked(CacheWarmRunState& run) {
    run.extensionOverride = false;
    const int64_t now = nowMs();
    run.nextWarmAt = now + run.delayMs;
    run.refreshDeadlineAt = run.nextWarmAt + (run.ttlMs - run.delayMs) / 2;
    const int64_t deadline =
        run.startedAt + (run.phase == "idle" ? kCacheWarmingMaxIdleAgeMs : kCacheWarmingMaxAgeMs);
    if (run.nextWarmAt > deadline || now >= deadline) {
      cacheWarmingStopLocked(run.phase == "idle" ? "30-minute idle safety limit reached"
                                                 : "one-hour safety limit reached");
      return;
    }
    run.timerActive = true;
    run.refreshing = false;
    cacheWarmCv_.notify_all();
  }

  void cacheWarmingStart(const pi::ai::ProviderConfig& provider,
                         const pi::ai::Model& model,
                         const pi::ai::StreamRequest& request) {
    if (!cacheWarmingLoopActive_.load()) return;
    const std::string sessionId = agent_ ? agent_->sessionId() : config_.sessionId;
    if (request.sessionId != sessionId) return;
    CacheWarmRunState run;
    run.provider = provider;
    run.model = model;
    run.request = request;
    run.sessionId = sessionId;
    if (agent_) run.prefix = agent_->messages();
    const int64_t promptTokens = cacheWarmingPromptTokensFromMessages(run.prefix);

    std::lock_guard<std::mutex> lock(cacheWarmMutex_);
    if (cacheWarmRun_ && cacheWarmRun_->cancel) cacheWarmRun_->cancel->cancel();
    cacheWarmRun_.reset();
    const uint64_t generation = ++cacheWarmGeneration_;
    cacheWarmLastPromptTokens_ = promptTokens;

    auto stopWith = [&](const std::string& reason) {
      cacheWarmInactive_.state = "inactive";
      cacheWarmInactive_.reason = reason;
      cacheWarmInactive_.nextWarmAt.reset();
      cacheWarmInactive_.decision.reset();
      cacheWarmInactive_.extensionOverride = false;
    };
    if (cacheWarmingMode_ == "off") {
      stopWith("cache warming disabled");
      cacheWarmCv_.notify_all();
      return;
    }
    const bool reasoning = !request.reasoningEffort.empty() && request.reasoningEffort != "off";
    if (reasoning && model.api == "anthropic-messages" &&
        !pi::ai::modelCompatBool(model, "forceAdaptiveThinking", false)) {
      stopWith("request cannot be replayed safely");
      cacheWarmCv_.notify_all();
      return;
    }
    std::string retention = request.cacheRetention;
    if (retention.empty()) {
      const char* envRetention = std::getenv("PI_CACHE_RETENTION");
      retention = (envRetention && std::string(envRetention) == "long") ? "long" : "short";
    }
    if (retention == "none") {
      stopWith("request disabled prompt caching");
      cacheWarmCv_.notify_all();
      return;
    }
    bool ttlFound = false;
    int64_t ttlMs = 0;
    if (model.raw.isObject()) {
      const Json* promptCache = model.raw.find("promptCache");
      if (promptCache && promptCache->isObject()) {
        const Json* seconds = promptCache->find(retention);
        if (seconds && seconds->isNumber()) {
          ttlFound = true;
          ttlMs = static_cast<int64_t>(std::floor(seconds->asDouble() * 1000.0));
        }
      }
    }
    if (!ttlFound) {
      stopWith("cache lifetime unavailable");
      cacheWarmCv_.notify_all();
      return;
    }
    const int64_t delayMs = cacheWarmingDelayMs(ttlMs);
    if (delayMs < 0) {
      stopWith("cache lifetime unavailable");
      cacheWarmCv_.notify_all();
      return;
    }
    const int64_t now = nowMs();
    run.ttlMs = ttlMs;
    run.delayMs = delayMs;
    run.startedAt = now;
    run.phase = "streaming";
    run.generation = generation;
    run.cancel = std::make_shared<CancelToken>();
    run.timerActive = true;
    run.nextWarmAt = now + delayMs;
    run.refreshDeadlineAt = run.nextWarmAt + (ttlMs - delayMs) / 2;
    const int64_t deadline = run.startedAt + kCacheWarmingMaxAgeMs;
    if (run.nextWarmAt > deadline || now >= deadline) {
      stopWith("one-hour safety limit reached");
      cacheWarmCv_.notify_all();
      return;
    }
    cacheWarmRun_ = std::move(run);
    cacheWarmInactive_.state = "inactive";
    cacheWarmInactive_.reason = "waiting for first request";
    cacheWarmInactive_.nextWarmAt.reset();
    cacheWarmInactive_.decision.reset();
    cacheWarmInactive_.extensionOverride = false;
    cacheWarmCv_.notify_all();
  }

  void cacheWarmingWorkerLoop() {
    std::unique_lock<std::mutex> lock(cacheWarmMutex_);
    for (;;) {
      if (cacheWarmStop_) return;
      if (!cacheWarmRun_) {
        cacheWarmCv_.wait(lock, [this]() { return cacheWarmStop_ || cacheWarmRun_.has_value(); });
        continue;
      }
      CacheWarmRunState& run = *cacheWarmRun_;
      if (run.refreshing || !run.timerActive) {
        cacheWarmCv_.wait(lock);
        continue;
      }
      const int64_t now = nowMs();
      if (now < run.nextWarmAt) {
        const int64_t waitMs = std::max<int64_t>(1, run.nextWarmAt - now);
        const uint64_t generation = run.generation;
        cacheWarmCv_.wait_for(lock, std::chrono::milliseconds(waitMs), [this, generation]() {
          return cacheWarmStop_ || !cacheWarmRun_ || cacheWarmRun_->generation != generation;
        });
        continue;
      }
      const uint64_t generation = run.generation;
      if (cacheWarmingMode_ == "off") {
        cacheWarmingStopLocked("cache warming disabled");
        continue;
      }
      if (cacheWarmingMode_ == "streaming" && run.phase == "idle") {
        cacheWarmingStopLocked("agent run settled");
        continue;
      }
      if (!cacheWarmingContextIsCurrent(run)) {
        cacheWarmingStopLocked("conversation context changed");
        continue;
      }
      if (now > run.refreshDeadlineAt) {
        cacheWarmingStopLocked("cache refresh deadline missed");
        continue;
      }
      const CacheWarmDecisionData decision =
          cacheWarmingEvaluate(run.model, cacheWarmLastPromptTokens_, run.phase);
      run.timerActive = false;
      run.refreshing = true;
      const std::string phase = run.phase;
      const pi::ai::ProviderConfig warmProvider = run.provider;
      const pi::ai::Model warmModel = run.model;
      pi::ai::StreamRequest warmRequest = run.request;
      const std::shared_ptr<CancelToken> cancel = run.cancel;
      lock.unlock();

      std::string overrideAction;
      if (pluginHost_) {
        Json event = Json::object();
        event.set("type", "cache_warming_decision");
        event.set("warmCost", decision.warmCost);
        event.set("missCost", decision.missCost);
        event.set("continuationProbability", decision.continuationProbability);
        event.set("action", decision.action);
        try {
          Json result = pluginHost_->runHook("cache_warming_decision", event);
          if (result.isObject()) {
            const Json* action = result.find("action");
            if (action && action->isString() &&
                (action->asString() == "warm" || action->asString() == "stop")) {
              overrideAction = action->asString();
            }
          }
        } catch (...) {
        }
      }

      lock.lock();
      if (cacheWarmStop_ || !cacheWarmRun_ || cacheWarmRun_->generation != generation) continue;
      if (nowMs() > cacheWarmRun_->refreshDeadlineAt) {
        cacheWarmingStopLocked("cache refresh deadline missed");
        continue;
      }
      const bool extensionOverride = !overrideAction.empty() && overrideAction != decision.action;
      const std::string action = overrideAction.empty() ? decision.action : overrideAction;
      if (action == "stop") {
        const std::string reason =
            extensionOverride ? "stopped by extension"
                              : (decision.economicsAvailable ? "expected savings below threshold"
                                                             : "cache economics unavailable");
        cacheWarmingStopLocked(reason, decision, extensionOverride);
        continue;
      }
      cacheWarmRun_->extensionOverride = extensionOverride;
      cacheWarmRun_->refreshing = true;
      cacheWarmRun_->timerActive = false;

      warmRequest.maxTokens = 1;
      warmRequest.disableContinuation = true;
      warmRequest.maxRetries = 0;
      lock.unlock();

      pi::ai::StreamClient::Result warmResult;
      try {
        pi::ai::StreamClient client;
        pi::ai::HttpOptions httpOptions;
        httpOptions.isCancelled = [cancel]() {
          return cancel && cancel->isCancelled();
        };
        warmResult = client.stream(warmProvider, warmModel, warmRequest, {}, httpOptions);
      } catch (...) {
      }
      lock.lock();
      if (cacheWarmStop_ || !cacheWarmRun_ || cacheWarmRun_->generation != generation) continue;
      if (warmResult.ok && warmResult.message.stopReason != pi::ai::StopReason::Error &&
          warmResult.message.stopReason != pi::ai::StopReason::Aborted) {
        const std::string provider = warmResult.message.provider.empty()
                                         ? warmModel.provider
                                         : warmResult.message.provider;
        const std::string responseModel =
            warmResult.message.responseModel.value_or(
                warmResult.message.model.empty() ? warmModel.id : warmResult.message.model);
        const Json usageJson = pi::ai::usageToJson(warmResult.message.usage);
        const std::string note = extensionOverride ? "extension override" : "";
        const std::string sessionId = cacheWarmRun_->sessionId;
        postLoopTask([this, provider, responseModel, usageJson, note, sessionId]() {
          if (!session_ || !sessionActive_ || session_->sessionId() != sessionId) return;
          const pi::session::SessionEntry entry =
              session_->appendUsage("cache_warm", provider, responseModel, usageJson, note);
          persistEntry(entry);
          Json event = Json::object();
          event.set("type", "entry_appended");
          event.set("entry", entry.toJson());
          emitLine(event);
          if (config_.notices.cacheWarming) {
            const Json* cost = usageJson.find("cost");
            const double total =
                cost && cost->isObject() ? cost->doubleOr("total", 0.0) : 0.0;
            Json extra = Json::object();
            extra.set("note", note);
            extra.set("amount", total);
            emitSessionNotice("cache_warming", formatCacheWarmingNoticeText(total, note),
                              &extra);
          }
        });
      }
      if (cacheWarmingMode_ == "off") {
        cacheWarmingStopLocked("cache warming disabled");
        continue;
      }
      if (cacheWarmingMode_ == "streaming" && cacheWarmRun_->phase == "idle") {
        cacheWarmingStopLocked("agent run settled");
        continue;
      }
      cacheWarmingScheduleLocked(*cacheWarmRun_);
    }
  }

  void startCacheWarmingThread() {
    if (cacheWarmThread_.joinable()) return;
    cacheWarmStop_ = false;
    cacheWarmThread_ = std::thread([this]() { cacheWarmingWorkerLoop(); });
  }

  void stopCacheWarmingThread() {
    {
      std::lock_guard<std::mutex> lock(cacheWarmMutex_);
      cacheWarmStop_ = true;
      if (cacheWarmRun_ && cacheWarmRun_->cancel) cacheWarmRun_->cancel->cancel();
      cacheWarmRun_.reset();
      cacheWarmCv_.notify_all();
    }
    if (cacheWarmThread_.joinable()) cacheWarmThread_.join();
  }

  void cacheWarmingOnAgentSettled() {
    std::lock_guard<std::mutex> lock(cacheWarmMutex_);
    if (!cacheWarmRun_) return;
    if (cacheWarmingMode_ == "streaming") {
      cacheWarmingStopLocked("agent run settled");
      return;
    }
    cacheWarmRun_->phase = "idle";
    const int64_t deadline = cacheWarmRun_->startedAt + kCacheWarmingMaxIdleAgeMs;
    if (cacheWarmRun_->nextWarmAt > deadline || nowMs() >= deadline) {
      cacheWarmingStopLocked("30-minute idle safety limit reached");
      return;
    }
    cacheWarmCv_.notify_all();
  }

  void cacheWarmingOnModeChanged() {
    std::lock_guard<std::mutex> lock(cacheWarmMutex_);
    cacheWarmingMode_ = config_.cacheWarming;
    if (!cacheWarmRun_) {
      cacheWarmCv_.notify_all();
      return;
    }
    if (cacheWarmingMode_ == "off") {
      cacheWarmingStopLocked("cache warming disabled");
      return;
    }
    if (cacheWarmingMode_ == "streaming" && cacheWarmRun_->phase == "idle") {
      cacheWarmingStopLocked("agent run settled");
      return;
    }
    cacheWarmCv_.notify_all();
  }

  void cacheWarmingCancel(const std::string& reason = "inactive") {
    std::lock_guard<std::mutex> lock(cacheWarmMutex_);
    cacheWarmingStopLocked(reason);
    cacheWarmLastPromptTokens_ =
        agent_ ? cacheWarmingPromptTokensFromMessages(agent_->messages()) : 0;
  }

  void cacheWarmingSetPromptTokens(int64_t tokens) {
    std::lock_guard<std::mutex> lock(cacheWarmMutex_);
    cacheWarmLastPromptTokens_ = tokens;
  }

  Json cacheWarmingStatusJson() const {
    std::lock_guard<std::mutex> lock(cacheWarmMutex_);
    auto render = [&](const CacheWarmStatusState& status) {
      Json json = Json::object();
      json.set("state", status.state);
      if (!status.reason.empty()) json.set("reason", status.reason);
      if (status.nextWarmAt) json.set("nextWarmAt", *status.nextWarmAt);
      if (status.decision) json.set("decision", cacheWarmingDecisionJson(*status.decision));
      if (status.extensionOverride) json.set("extensionOverride", true);
      return json;
    };
    if (cacheWarmingMode_ == "off") {
      CacheWarmStatusState status;
      status.state = "inactive";
      status.reason = "cache warming disabled";
      return render(status);
    }
    if (!cacheWarmRun_) return render(cacheWarmInactive_);
    const CacheWarmRunState& run = *cacheWarmRun_;
    if (!cacheWarmingContextIsCurrent(run)) {
      CacheWarmStatusState status;
      status.state = "inactive";
      status.reason = "conversation context changed";
      return render(status);
    }
    const CacheWarmDecisionData decision =
        cacheWarmingEvaluate(run.model, cacheWarmLastPromptTokens_, run.phase);
    CacheWarmStatusState status;
    const bool refreshing = run.refreshing;
    if (!decision.economicsAvailable && !refreshing) {
      status.state = "inactive";
      status.reason = "cache economics unavailable";
      return render(status);
    }
    status.state = refreshing ? "refreshing" : "scheduled";
    status.nextWarmAt = run.nextWarmAt;
    status.decision = decision;
    status.extensionOverride = run.extensionOverride;
    return render(status);
  }

  pi::agent::StreamResult piStreamFn(const pi::ai::ProviderConfig& providerIn,
                                    const pi::ai::Model& modelIn,
                                    const pi::ai::StreamRequest& requestIn,
                                    const pi::agent::StreamCallbacks& callbacks) {
    const pi::ai::ProviderConfig originalProviderIn = providerIn;
    const pi::ai::Model originalModelIn = modelIn;
    pi::ai::ProviderConfig provider = providerIn;
    pi::ai::Model model = modelIn;
    pi::ai::StreamRequest request = requestIn;
    request.transport = config_.transport;
    request.websocketConnectTimeoutMs = config_.websocketConnectTimeoutMs;
    request.identity = defaultCodingAgentIdentity();
    if (request.maxRetries < 0) request.maxRetries = config_.retry.providerMaxRetries;
    if (request.maxRetryDelayMs < 0) request.maxRetryDelayMs = config_.retry.maxRetryDelayMs;
    if (request.timeoutMs <= 0 && config_.retry.providerTimeoutMs > 0) {
      request.timeoutMs = config_.retry.providerTimeoutMs;
    }
    if (pluginHost_) {
      auto blockJson = [](const pi::ai::ContentBlock& block) {
        Json item = Json::object();
        switch (block.type) {
          case pi::ai::ContentType::Text:
            item.set("type", "text");
            item.set("text", block.text);
            break;
          case pi::ai::ContentType::Thinking:
            item.set("type", "thinking");
            item.set("thinking", block.text);
            break;
          case pi::ai::ContentType::Image:
            item.set("type", "image");
            item.set("data", block.imageData);
            item.set("mimeType", block.mimeType);
            break;
          case pi::ai::ContentType::ToolCall:
            item.set("type", "toolCall");
            item.set("id", block.toolCallId);
            item.set("name", block.toolName);
            item.set("arguments", block.arguments);
            break;
        }
        return item;
      };
      auto parseBlocks = [](const Json& arr) {
        std::vector<ContentBlock> blocks;
        if (!arr.isArray()) return blocks;
        for (const auto& item : arr.asArray()) {
          if (!item.isObject()) continue;
          const std::string type = item.stringOr("type");
          if (type == "text") {
            blocks.push_back(ContentBlock::makeText(item.stringOr("text")));
          } else if (type == "thinking") {
            blocks.push_back(ContentBlock::makeThinking(item.stringOr("thinking", item.stringOr("text"))));
          } else if (type == "image") {
            blocks.push_back(ContentBlock::makeImage(
                item.stringOr("data"), item.stringOr("mimeType", item.stringOr("mime"))));
          } else if (type == "toolCall" || type == "tool_call" || type == "tool_use") {
            Json args = Json::object();
            if (const Json* value = item.find("arguments"); value) args = *value;
            else if (const Json* inputValue = item.find("input"); inputValue) args = *inputValue;
            if (args.isString()) {
              std::string parseError;
              Json parsed = Json::parse(args.asString(), &parseError);
              if (parseError.empty()) args = parsed;
            }
            blocks.push_back(ContentBlock::makeToolCall(
                item.stringOr("id", item.stringOr("toolCallId")),
                item.stringOr("name", item.stringOr("toolName")), args));
          }
        }
        return blocks;
      };
      auto parseMessages = [&](const Json& arr) {
        std::vector<pi::ai::ChatMessage> out;
        if (!arr.isArray()) return out;
        for (const auto& item : arr.asArray()) {
          if (!item.isObject()) continue;
          pi::ai::ChatMessage message;
          message.role = item.stringOr("role");
          if (message.role == "toolResult" || message.role == "tool") message.role = "toolResult";
          const Json* content = item.find("content");
          if (content && content->isArray()) message.content = parseBlocks(*content);
          else if (content && content->isString()) {
            message.content.push_back(ContentBlock::makeText(content->asString()));
          }
          message.toolCallId = item.stringOr("toolCallId");
          message.toolName = item.stringOr("toolName");
          message.isError = item.boolOr("isError", false);
          out.push_back(std::move(message));
        }
        return out;
      };
      auto parseTools = [&](const Json& arr) {
        std::vector<pi::ai::ToolDefinition> out;
        if (!arr.isArray()) return out;
        for (const auto& item : arr.asArray()) {
          if (!item.isObject()) continue;
          pi::ai::ToolDefinition tool;
          tool.name = item.stringOr("name");
          tool.description = item.stringOr("description");
          if (const Json* params = item.find("parameters"); params) tool.parameters = *params;
          if (const Json* sampling = item.find("constrainedSampling"); sampling) {
            tool.constrainedSampling = *sampling;
          }
          out.push_back(std::move(tool));
        }
        return out;
      };
      if (!pendingSystemPromptOverride_.empty()) {
        request.systemPrompt = pendingSystemPromptOverride_;
      }
      Json payload = Json::object();
      payload.set("provider", provider.id);
      payload.set("model", model.id);
      payload.set("api", model.api.empty() ? provider.api : model.api);
      payload.set("systemPrompt", request.systemPrompt);
      payload.set("maxTokens", request.maxTokens);
      if (request.temperature) payload.set("temperature", *request.temperature);
      payload.set("reasoningEffort", request.reasoningEffort);
      payload.set("sessionId", request.sessionId);
      Json tools = Json::array();
      for (const auto& tool : request.tools) {
        Json item = Json::object();
        item.set("name", tool.name);
        item.set("description", tool.description);
        item.set("parameters", tool.parameters);
        if (tool.constrainedSampling.isObject()) {
          item.set("constrainedSampling", tool.constrainedSampling);
        }
        tools.push(std::move(item));
      }
      payload.set("tools", std::move(tools));
      Json messages = Json::array();
      for (const auto& message : request.messages) {
        Json item = Json::object();
        item.set("role", message.role);
        Json content = Json::array();
        for (const auto& block : message.content) content.push(blockJson(block));
        item.set("content", std::move(content));
        if (!message.toolCallId.empty()) item.set("toolCallId", message.toolCallId);
        if (!message.toolName.empty()) item.set("toolName", message.toolName);
        if (message.isError) item.set("isError", true);
        messages.push(std::move(item));
      }
      payload.set("messages", std::move(messages));

      // Virtual model routing: route to a physical model before provider hooks
      // and streaming. The selected virtual model never reaches the provider.
      if (model.api == "pi-virtual") {
        auto routeError = [&](const std::string& message) {
          pi::agent::StreamResult failed;
          failed.ok = false;
          failed.error = message;
          failed.message.api = model.api;
          failed.message.provider = model.provider;
          failed.message.model = model.id;
          failed.message.stopReason = pi::ai::StopReason::Error;
          failed.message.errorMessage = message;
          return failed;
        };
        const std::string virtualProvider = model.provider;
        const std::string virtualId = model.id;
        Json routeRequest = Json::object();
        routeRequest.set("model", detail::modelToJson(model));
        routeRequest.set("provider", virtualProvider);
        routeRequest.set("id", virtualId);
        routeRequest.set("thinkingLevel",
                         pi::agent::toString(agent_ ? agent_->thinkingLevel() : config_.thinkingLevel));
        routeRequest.set("messages", *payload.find("messages"));
        std::string reason = "direct";
        if (!request.messages.empty()) {
          const std::string lastRole = request.messages.back().role;
          if (lastRole == "user") reason = "user";
          else if (lastRole == "toolResult" || lastRole == "tool") reason = "continuation";
          else reason = "continuation";
        }
        routeRequest.set("reason", reason);
        if (auto state = virtualModelState(virtualProvider, virtualId)) {
          std::string parseError;
          Json parsedState = Json::parse(*state, &parseError);
          if (parseError.empty()) routeRequest.set("state", parsedState);
        }
        // Best-effort previous successful model from message provenance.
        for (auto it = request.messages.rbegin(); it != request.messages.rend(); ++it) {
          if (it->role == "assistant" && !it->sourceProvider.empty() && !it->sourceModel.empty()) {
            Json prevModel = Json::object();
            prevModel.set("provider", it->sourceProvider);
            prevModel.set("id", it->sourceModel);
            Json prev = Json::object();
            prev.set("model", std::move(prevModel));
            routeRequest.set("previous", std::move(prev));
            break;
          }
        }
        Json routeResult = pluginHost_->routeVirtualModel(routeRequest);
        if (!routeResult.isObject() || routeResult.find("error")) {
          const std::string message = routeResult.isObject()
                                          ? routeResult.stringOr("error", "Virtual model routing failed")
                                          : std::string("Virtual model routing failed");
          return routeError(message);
        }
        const Json* routedModel = routeResult.find("model");
        if (!routedModel || !routedModel->isObject()) {
          return routeError("Virtual model route result missing model");
        }
        const std::string physProviderId =
            routedModel->stringOr("provider", virtualProvider);
        const std::string physModelId = routedModel->stringOr("id");
        const pi::ai::ProviderConfig* physProvider =
            config_.registry.findProvider(physProviderId);
        const pi::ai::Model* physModel =
            config_.registry.findModel(physProviderId, physModelId);
        if (!physProvider || !physModel) {
          return routeError("Virtual model routed to unknown model: " + physProviderId + "/" +
                            physModelId);
        }
        provider = *physProvider;
        model = *physModel;
        if (const Json* level = routeResult.find("thinkingLevel");
            level && level->isString()) {
          if (level->asString() == "off") request.reasoningEffort.clear();
          else request.reasoningEffort = level->asString();
        }
        if (const Json* state = routeResult.find("state");
            state && !state->isNull()) {
          persistVirtualModelState(virtualProvider, virtualId, *state);
        }
        payload.set("provider", provider.id);
        payload.set("model", model.id);
        payload.set("api", model.api.empty() ? provider.api : model.api);
      }

      Json contextEvent = Json::object();
      contextEvent.set("type", "context");
      contextEvent.set("messages", *payload.find("messages"));
      Json contextResult = pluginHost_->runHook("context", contextEvent);
      if (contextResult.isObject()) {
        if (const Json* updatedMessages = contextResult.find("messages");
            updatedMessages && updatedMessages->isArray()) {
          request.messages = parseMessages(*updatedMessages);
          payload.set("messages", *updatedMessages);
        }
      }
      Json contextWithSystemEvent = Json::object();
      contextWithSystemEvent.set("type", "context_with_system");
      contextWithSystemEvent.set("messages", *payload.find("messages"));
      Json cwsResult = pluginHost_->runHook("context_with_system", contextWithSystemEvent);
      if (cwsResult.isObject()) {
        if (const Json* updatedMessages = cwsResult.find("messages");
            updatedMessages && updatedMessages->isArray()) {
          request.messages = parseMessages(*updatedMessages);
          payload.set("messages", *updatedMessages);
        }
      }

      Json requestEvent = Json::object();
      requestEvent.set("type", "before_provider_request");
      requestEvent.set("payload", payload);
      Json requestResult = pluginHost_->runHook("before_provider_request", requestEvent);
      if (requestResult.isObject()) {
        if (const Json* updated = requestResult.find("payload");
            updated && updated->isObject()) {
          if (const Json* value = updated->find("systemPrompt"); value && value->isString()) {
            request.systemPrompt = value->asString();
          }
          if (const Json* value = updated->find("maxTokens"); value && value->isNumber()) {
            request.maxTokens = static_cast<int64_t>(value->asDouble());
          }
          if (const Json* value = updated->find("temperature"); value && value->isNumber()) {
            request.temperature = value->asDouble();
          } else if (const Json* nullTemperature = updated->find("temperature");
                     nullTemperature && nullTemperature->isNull()) {
            request.temperature.reset();
          }
          if (const Json* value = updated->find("reasoningEffort");
              value && value->isString()) {
            request.reasoningEffort = value->asString();
          } else if (const Json* nullEffort = updated->find("reasoningEffort");
                     nullEffort && nullEffort->isNull()) {
            request.reasoningEffort.clear();
          }
          if (const Json* value = updated->find("messages"); value && value->isArray()) {
            request.messages = parseMessages(*value);
          }
          if (const Json* value = updated->find("tools"); value && value->isArray()) {
            request.tools = parseTools(*value);
          }
        }
      }

      Json headersJson = Json::object();
      for (const auto& header : provider.headers) headersJson.set(header.first, header.second);
      for (const auto& header : request.extraHeaders) headersJson.set(header.first, header.second);
      Json headerEvent = Json::object();
      headerEvent.set("type", "before_provider_headers");
      headerEvent.set("headers", headersJson);
      Json headerResult = pluginHost_->runHook("before_provider_headers", headerEvent);
      if (headerResult.isObject()) {
        if (const Json* headers = headerResult.find("headers");
            headers && headers->isObject()) {
          provider.headers.clear();
          request.extraHeaders.clear();
          for (const auto& entry : headers->asObject()) {
            if (entry.second.isString()) {
              provider.headers.emplace_back(entry.first, entry.second.asString());
            }
          }
        }
      }
    }

    pi::ai::StreamClient client;
    pi::ai::HttpOptions options;
    CancelToken* cancel = callbacks.cancel;
    if (cancel) {
      options.isCancelled = [cancel]() { return cancel->isCancelled(); };
    }
    pi::ai::StreamEventSink sink = [&](const pi::ai::StreamEvent& event) {
      // The transfer itself is cancelled through `options.isCancelled`, so the
      // closing events of an aborted stream still reach the caller. Upstream
      // closes the open content blocks on abort as well.
      if (pluginHost_) {
        Json payload = Json::object();
        payload.set("type", "provider_stream_event");
        payload.set("provider", provider.id);
        payload.set("api", model.api.empty() ? provider.api : model.api);
        payload.set("model", model.id);
        if (event.partial) {
          pi::agent::AgentMessage partial =
              pi::agent::AgentMessage::makeAssistant(*event.partial);
          payload.set("data",
                      pi::agent::assistantStreamEventToJson(event, &partial));
        } else {
          payload.set("data", pi::agent::assistantStreamEventToJson(event, nullptr));
        }
        pluginHost_->emitEvent("provider_stream_event", payload);
      }
      if (callbacks.onEvent) callbacks.onEvent(event);
    };
    if (originalModelIn.api != "pi-virtual" &&
        originalProviderIn.id == provider.id && originalModelIn.provider == model.provider &&
        originalModelIn.id == model.id) {
      cacheWarmingStart(provider, model, request);
    }
    pi::ai::StreamClient::RequestHooks requestHooks;
    requestHooks.onHeaders = [&](long status,
                                 const std::vector<std::pair<std::string, std::string>>& headers) {
      handleBillingHeaders(model, status, headers);
      if (!pluginHost_) return;
      Json responseEvent = Json::object();
      responseEvent.set("type", "after_provider_response");
      responseEvent.set("status", static_cast<int64_t>(status));
      Json headerObj = Json::object();
      for (const auto& header : headers) {
        std::string name = header.first;
        for (char& ch : name) {
          ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        headerObj.set(name, header.second);
      }
      responseEvent.set("headers", std::move(headerObj));
      pluginHost_->emitEvent("after_provider_response", responseEvent);
    };
    auto result = client.stream(provider, model, request, sink, options, requestHooks);
    pi::agent::StreamResult out;
    out.ok = result.ok;
    out.message = result.message;
    out.error = result.error;
    if (cancel && cancel->isCancelled()) {
      out.ok = false;
      out.message.stopReason = pi::ai::StopReason::Aborted;
      if (!out.message.errorMessage) out.message.errorMessage = "Request was aborted";
      if (out.error.empty()) out.error = *out.message.errorMessage;
    }
    return out;
  }

  Json buildSessionTreeJson() const {
    Json tree = Json::array();
    if (!session_) return tree;
    const auto& entries = session_->entries();
    struct Node {
      const pi::session::SessionEntry* entry = nullptr;
      std::vector<std::string> children;
      std::optional<std::string> label;
      std::optional<std::string> labelTimestamp;
    };
    std::map<std::string, Node> nodes;
    std::vector<std::string> roots;
    std::map<std::string, std::pair<std::string, std::string>> labels;
    for (const auto& entry : entries) {
      if (entry.type == "label") {
        const std::string target = entry.stringField("targetId");
        const Json* label = entry.raw.find("label");
        if (label && label->isString() && !label->asString().empty()) {
          labels[target] = {label->asString(), entry.timestamp};
        } else {
          labels.erase(target);
        }
      }
    }
    for (const auto& entry : entries) {
      Node node;
      node.entry = &entry;
      auto found = labels.find(entry.id);
      if (found != labels.end()) {
        node.label = found->second.first;
        node.labelTimestamp = found->second.second;
      }
      nodes[entry.id] = std::move(node);
    }
    for (const auto& entry : entries) {
      const std::string parentId = entry.parentId ? *entry.parentId : "";
      if (parentId.empty() || parentId == entry.id || !nodes.count(parentId)) {
        roots.push_back(entry.id);
      } else {
        nodes[parentId].children.push_back(entry.id);
      }
    }
    for (auto& kv : nodes) {
      auto& children = kv.second.children;
      std::sort(children.begin(), children.end(), [&](const std::string& a, const std::string& b) {
        return nodes[a].entry->timestamp < nodes[b].entry->timestamp;
      });
    }
    std::function<Json(const std::string&, int)> buildNode = [&](const std::string& nodeId,
                                                                 int depth) -> Json {
      const Node& node = nodes[nodeId];
      Json out = Json::object();
      out.set("entry", node.entry->raw);
      Json children = Json::array();
      if (depth < 2000) {
        for (const auto& child : node.children) children.push(buildNode(child, depth + 1));
      }
      out.set("children", std::move(children));
      if (node.label) out.set("label", *node.label);
      if (node.labelTimestamp) out.set("labelTimestamp", *node.labelTimestamp);
      return out;
    };
    for (const auto& root : roots) tree.push(buildNode(root, 0));
    return tree;
  }

  void runBeforeAgentStartHook(const std::string& prompt) {
    if (!pluginHost_) return;
    Json event = Json::object();
    event.set("type", "before_agent_start");
    event.set("messageType", "user");
    event.set("prompt", prompt);
    event.set("systemPrompt", renderSystemSections(composeSystemSections()));
    event.set("systemPromptOptions", composeSystemSections());
    Json result = pluginHost_->runHook("before_agent_start", event);
    if (!result.isObject()) return;
    if (const Json* systemPrompt = result.find("systemPrompt");
        systemPrompt && systemPrompt->isString()) {
      pendingSystemPromptOverride_ = systemPrompt->asString();
    }
  }

  Json buildPluginSnapshot() {
    Json patch = Json::object();
    patch.set("cwd", activeCwd().string());
    patch.set("mode", "rpc");
    patch.set("hasUI", true);
    patch.set("projectTrusted", config_.projectTrusted);
    patch.set("idle", !isBusy());
    patch.set("hasPendingMessages", agent_ && agent_->pendingMessageCount() > 0);
    patch.set("systemPrompt", renderSystemSections(composeSystemSections()));
    if (agent_) {
      if (config_.hasModel || !agent_->model().id.empty()) {
        patch.set("model", detail::modelToJson(agent_->model()));
      }
      patch.set("thinkingLevel", pi::agent::toString(agent_->thinkingLevel()));
      Json models = Json::array();
      for (const auto* model : detail::availableModels(config_)) {
        if (model) models.push(detail::modelToJson(*model));
      }
      patch.set("models", std::move(models));
      Json allModels = Json::array();
      for (const auto* model : detail::availableAllModels(config_)) {
        if (model) allModels.push(detail::modelToJson(*model));
      }
      patch.set("allModels", std::move(allModels));
      auto toolJson = [](const pi::agent::ToolPtr& tool) {
        Json item = Json::object();
        item.set("name", tool->name());
        item.set("label", tool->label());
        item.set("description", tool->description());
        item.set("parameters", tool->parameters());
        const std::string snippet = tool->promptSnippet();
        if (!snippet.empty()) item.set("promptSnippet", snippet);
        const auto guidelines = tool->promptGuidelines();
        if (!guidelines.empty()) {
          Json arr = Json::array();
          for (const auto& line : guidelines) arr.push(line);
          item.set("promptGuidelines", std::move(arr));
        }
        const Json outputSchema = tool->outputSchema();
        if (!outputSchema.isNull()) item.set("outputSchema", outputSchema);
        const std::string ns = tool->namespaceName();
        if (!ns.empty()) item.set("namespace", ns);
        const std::string exposure = tool->exposure();
        if (!exposure.empty()) item.set("exposure", exposure);
        if (const auto defaultActive = tool->defaultActive()) {
          item.set("defaultActive", *defaultActive);
        }
        const Json reaches = tool->reachesTools();
        if (!reaches.isNull()) item.set("reachesTools", reaches);
        return item;
      };
      const auto tools = agent_->tools();
      Json toolsJson = Json::array();
      Json activeNames = Json::array();
      std::set<std::string> seen;
      for (const auto& tool : tools) {
        if (!tool) continue;
        activeNames.push(tool->name());
        seen.insert(tool->name());
        toolsJson.push(toolJson(tool));
      }
      patch.set("tools", std::move(toolsJson));
      patch.set("activeToolNames", std::move(activeNames));
      Json allTools = Json::array();
      std::set<std::string> allSeen;
      for (const auto& tool : toolCatalog_) {
        if (!tool || allSeen.count(tool->name())) continue;
        allSeen.insert(tool->name());
        allTools.push(toolJson(tool));
      }
      for (const auto& tool : tools) {
        if (!tool || allSeen.count(tool->name())) continue;
        allSeen.insert(tool->name());
        allTools.push(toolJson(tool));
      }
      patch.set("allTools", std::move(allTools));
    }
    Json session = Json::object();
    session.set("id", session_ ? session_->sessionId() : config_.sessionId);
    session.set("file", sessionActive_ ? sessionFile_ : std::string());
    session.set("name", currentSessionName());
    session.set("cwd", config_.cwd);
    session.set("dir", config_.sessionDir);
    Json entries = Json::array();
    std::string leafId;
    if (session_) {
      const auto& all = session_->entries();
      for (const auto& entry : all) entries.push(entry.raw);
      if (session_->leafId()) leafId = *session_->leafId();
    }
    session.set("leafId", leafId);
    session.set("entries", entries);
    Json branch = Json::array();
    if (session_ && !leafId.empty()) {
      std::string current = leafId;
      int guard = 0;
      while (!current.empty() && guard++ < 10000) {
        const auto* entry = session_->findEntry(current);
        if (!entry) break;
        branch.push(entry->raw);
        if (!entry->parentId || entry->parentId->empty()) break;
        current = *entry->parentId;
      }
      std::reverse(branch.asArray().begin(), branch.asArray().end());
    }
    session.set("branch", branch);
    session.set("tree", buildSessionTreeJson());
    patch.set("session", std::move(session));
    patch.set("settings", settingsSummary());
    return patch;
  }

  void refreshPluginSnapshot() {
    if (!pluginHost_ || !agent_) return;
    pluginHost_->updateHostSnapshot(buildPluginSnapshot());
  }

  pi::ai::ProviderConfig providerConfigFromJson(const std::string& name, const Json& config) const {
    pi::ai::ProviderConfig provider;
    provider.id = name;
    provider.name = config.stringOr("name", name);
    provider.baseUrl = config.stringOr("baseUrl");
    provider.api = config.stringOr("api");
    provider.apiKey = config.stringOr("apiKey");
    if (provider.apiKey.empty()) provider.apiKey = "virtual";
    if (const Json* headers = config.find("headers"); headers && headers->isObject()) {
      for (const auto& kv : headers->asObject()) {
        if (kv.second.isString()) provider.headers.emplace_back(kv.first, kv.second.asString());
      }
    }
    if (const Json* models = config.find("models"); models && models->isArray()) {
      for (const auto& raw : models->asArray()) {
        if (!raw.isObject()) continue;
        pi::ai::Model model;
        model.id = raw.stringOr("id");
        if (model.id.empty()) continue;
        model.name = raw.stringOr("name", model.id);
        model.provider = name;
        model.api = raw.stringOr("api", provider.api);
        model.baseUrl = raw.stringOr("baseUrl", provider.baseUrl);
        model.reasoning = raw.boolOr("reasoning", false);
        model.contextWindow = raw.intOr("contextWindow", 128000);
        model.maxTokens = raw.intOr("maxTokens", 16384);
        if (const Json* input = raw.find("input"); input && input->isArray()) {
          model.input.clear();
          for (const auto& item : input->asArray()) {
            if (item.isString()) model.input.push_back(item.asString());
          }
        }
        if (const Json* cost = raw.find("cost"); cost && cost->isObject()) {
          model.cost.input = cost->doubleOr("input", 0.0);
          model.cost.output = cost->doubleOr("output", 0.0);
          model.cost.cacheRead = cost->doubleOr("cacheRead", 0.0);
          model.cost.cacheWrite = cost->doubleOr("cacheWrite", 0.0);
        }
        model.raw = raw;
        provider.models.push_back(std::move(model));
      }
    }
    return provider;
  }

  void syncExtensionRegistrations() {
    if (!pluginHost_) return;
    config_.registry = baseRegistry_;
    for (const auto& entry : pluginHost_->registeredProviders()) {
      const std::string name = entry.stringOr("name");
      const Json* config = entry.find("config");
      if (name.empty() || !config || !config->isObject()) continue;
      config_.registry.addProvider(providerConfigFromJson(name, *config));
    }
    std::map<std::string, std::vector<Json>> virtualGroups;
    for (const auto& entry : pluginHost_->registeredVirtualModels()) {
      const std::string provider = entry.stringOr("provider");
      const std::string id = entry.stringOr("id");
      if (provider.empty() || id.empty()) continue;
      virtualGroups[provider].push_back(entry);
    }
    static const char* const kLevels[] = {"off", "minimal", "low", "medium", "high", "xhigh", "max"};
    for (const auto& group : virtualGroups) {
      pi::ai::ProviderConfig provider;
      if (const auto* existing = config_.registry.findProvider(group.first)) {
        provider = *existing;
      } else {
        provider.id = group.first;
        provider.name = group.first;
        provider.api = "pi-virtual";
        provider.apiKey = "virtual";
      }
      for (const auto& entry : group.second) {
        const std::string id = entry.stringOr("id");
        const Json* def = entry.find("model");
        Json modelDef = def && def->isObject() ? *def : Json::object();
        pi::ai::Model model;
        model.id = id;
        model.name = modelDef.stringOr("name", id);
        model.type = "chat";
        model.provider = group.first;
        model.api = "pi-virtual";
        model.baseUrl = "";
        model.contextWindow = modelDef.intOr("contextWindow", 0);
        model.maxTokens = modelDef.intOr("maxTokens", 0);
        model.input.clear();
        if (const Json* input = modelDef.find("input"); input && input->isArray()) {
          for (const auto& item : input->asArray()) {
            if (item.isString()) model.input.push_back(item.asString());
          }
        }
        if (model.input.empty()) model.input = {"text", "image"};
        std::vector<std::string> thinkingLevels;
        if (const Json* levels = modelDef.find("thinkingLevels"); levels && levels->isArray()) {
          for (const auto& item : levels->asArray()) {
            if (item.isString()) thinkingLevels.push_back(item.asString());
          }
        }
        if (thinkingLevels.empty()) thinkingLevels.push_back("off");
        model.reasoning = false;
        Json mapJson = Json::object();
        for (const char* level : kLevels) {
          bool present = std::find(thinkingLevels.begin(), thinkingLevels.end(), level) != thinkingLevels.end();
          if (present && std::string(level) != "off") model.reasoning = true;
          mapJson.set(level, present ? Json(level) : Json());
        }
        Json raw = modelDef;
        raw.set("id", id);
        raw.set("name", model.name);
        raw.set("provider", group.first);
        raw.set("api", "pi-virtual");
        raw.set("baseUrl", "");
        raw.set("type", "chat");
        raw.set("reasoning", model.reasoning);
        raw.set("thinkingLevelMap", mapJson);
        Json inputArr = Json::array();
        for (const auto& item : model.input) inputArr.push(std::string(item));
        raw.set("input", std::move(inputArr));
        raw.set("contextWindow", model.contextWindow);
        raw.set("maxTokens", model.maxTokens);
        model.raw = raw;
        bool replaced = false;
        for (auto& existing : provider.models) {
          if (existing.id == model.id && existing.type == "chat") {
            existing = std::move(model);
            replaced = true;
            break;
          }
        }
        if (!replaced) provider.models.push_back(std::move(model));
      }
      config_.registry.addProvider(std::move(provider));
    }
  }

  std::optional<std::string> virtualModelState(const std::string& provider, const std::string& id) const {
    if (!session_) return std::nullopt;
    const auto& entries = session_->entries();
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
      if (it->type != "custom" || it->raw.stringOr("customType") != "pi-cpp.virtual-model-state") continue;
      const Json* data = it->raw.find("data");
      if (!data || !data->isObject()) continue;
      if (data->stringOr("provider") == provider && data->stringOr("modelId") == id) {
        if (const Json* state = data->find("state")) return state->dump();
      }
    }
    return std::nullopt;
  }

  void persistVirtualModelState(const std::string& provider, const std::string& id, const Json& state) {
    if (!session_ || !sessionActive_) return;
    const std::string dumped = state.dump();
    const auto previous = virtualModelState(provider, id);
    if (previous && *previous == dumped) return;
    Json data = Json::object();
    data.set("provider", provider);
    data.set("modelId", id);
    data.set("state", state);
    persistEntry(session_->appendCustom("pi-cpp.virtual-model-state", data));
  }

  struct HostSdkStreamPrepared {
    pi::ai::ProviderConfig provider;
    pi::ai::Model model;
    pi::ai::StreamRequest request;
    std::string providerId;
    std::string modelId;
    std::string error;
  };

  static Json defaultCodingAgentIdentity() {
    Json identity = Json::object();
    identity.set("userAgent", "detailed");
    identity.set("version", pi::ai::kPiCppVersion);
    identity.set("client", "pi-coding-agent");
    Json attribution = Json::object();
    attribution.set("name", "pi");
    attribution.set("url", "https://pi.dev");
    attribution.set("categories", Json::array({Json("cli-agent")}));
    identity.set("attribution", std::move(attribution));
    return identity;
  }

  HostSdkStreamPrepared prepareHostSdkStream(const Json& params) const {
    HostSdkStreamPrepared out;
    const Json* modelJson = params.find("model");
    if (modelJson && modelJson->isObject()) {
      out.providerId = modelJson->stringOr("provider");
      out.modelId = modelJson->stringOr("id");
    }
    if (out.providerId.empty()) out.providerId = params.stringOr("provider");
    if (out.modelId.empty()) out.modelId = params.stringOr("id");
    const pi::ai::ProviderConfig* foundProvider = config_.registry.findProvider(out.providerId);
    const pi::ai::Model* foundModel = config_.registry.findModel(out.providerId, out.modelId);
    if (!foundProvider || !foundModel) {
      out.error = "Model not found: " + out.providerId + "/" + out.modelId;
      return out;
    }
    out.provider = *foundProvider;
    out.model = *foundModel;
    const Json* options = params.find("options");
    const Json* context = params.find("context");
    if (options && options->isObject()) {
      if (const Json* apiKey = options->find("apiKey"); apiKey && apiKey->isString() && !apiKey->asString().empty()) {
        out.provider.apiKey = apiKey->asString();
      }
    }
    auto parseBlocks = [](const Json& arr) {
      std::vector<ContentBlock> blocks;
      if (!arr.isArray()) return blocks;
      for (const auto& item : arr.asArray()) {
        if (!item.isObject()) continue;
        const std::string type = item.stringOr("type");
        if (type == "text") {
          blocks.push_back(ContentBlock::makeText(item.stringOr("text")));
        } else if (type == "thinking") {
          blocks.push_back(ContentBlock::makeThinking(item.stringOr("thinking", item.stringOr("text"))));
        } else if (type == "image") {
          blocks.push_back(ContentBlock::makeImage(
              item.stringOr("data"), item.stringOr("mimeType", item.stringOr("mime"))));
        } else if (type == "toolCall" || type == "tool_call" || type == "tool_use") {
          Json args = Json::object();
          if (const Json* value = item.find("arguments"); value) args = *value;
          else if (const Json* inputValue = item.find("input"); inputValue) args = *inputValue;
          if (args.isString()) {
            std::string parseError;
            Json parsed = Json::parse(args.asString(), &parseError);
            if (parseError.empty()) args = parsed;
          }
          blocks.push_back(ContentBlock::makeToolCall(
              item.stringOr("id", item.stringOr("toolCallId")),
              item.stringOr("name", item.stringOr("toolName")), args));
        }
      }
      return blocks;
    };
    if (context && context->isObject()) {
      if (const Json* systemPrompt = context->find("systemPrompt");
          systemPrompt && systemPrompt->isString()) {
        out.request.systemPrompt = systemPrompt->asString();
      }
      if (const Json* messages = context->find("messages"); messages && messages->isArray()) {
        for (const auto& item : messages->asArray()) {
          if (!item.isObject()) continue;
          pi::ai::ChatMessage message;
          message.role = item.stringOr("role");
          if (message.role == "toolResult" || message.role == "tool") message.role = "toolResult";
          const Json* content = item.find("content");
          if (content && content->isArray()) message.content = parseBlocks(*content);
          else if (content && content->isString()) {
            message.content.push_back(ContentBlock::makeText(content->asString()));
          }
          message.toolCallId = item.stringOr("toolCallId");
          message.toolName = item.stringOr("toolName");
          message.isError = item.boolOr("isError", false);
          message.timestamp = item.intOr("timestamp", 0);
          out.request.messages.push_back(std::move(message));
        }
      }
      if (const Json* tools = context->find("tools"); tools && tools->isArray()) {
        for (const auto& item : tools->asArray()) {
          if (!item.isObject()) continue;
          pi::ai::ToolDefinition tool;
          tool.name = item.stringOr("name");
          tool.description = item.stringOr("description");
          if (const Json* parameters = item.find("parameters"); parameters) tool.parameters = *parameters;
          if (const Json* sampling = item.find("constrainedSampling"); sampling) {
            tool.constrainedSampling = *sampling;
          }
          if (!tool.name.empty()) out.request.tools.push_back(std::move(tool));
        }
      }
    }
    if (options && options->isObject()) {
      if (const Json* value = options->find("maxTokens"); value && value->isNumber()) {
        out.request.maxTokens = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* value = options->find("temperature"); value && value->isNumber()) {
        out.request.temperature = value->asDouble();
      }
      if (const Json* value = options->find("toolChoice"); value && value->isString()) {
        out.request.toolChoice = value->asString();
      }
      if (const Json* value = options->find("sessionId"); value && value->isString()) {
        out.request.sessionId = value->asString();
      }
      std::string reasoning;
      if (const Json* value = options->find("reasoningEffort"); value && value->isString()) reasoning = value->asString();
      if (reasoning.empty()) {
        if (const Json* value = options->find("reasoning"); value && value->isString()) reasoning = value->asString();
      }
      if (!reasoning.empty() && reasoning != "off") out.request.reasoningEffort = reasoning;
      if (const Json* headers = options->find("headers"); headers && headers->isObject()) {
        for (const auto& kv : headers->asObject()) {
          if (kv.second.isString()) out.request.extraHeaders.emplace_back(kv.first, kv.second.asString());
        }
      }
      if (const Json* value = options->find("cacheRetention"); value && value->isString()) {
        out.request.cacheRetention = value->asString();
      }
      if (const Json* value = options->find("metadata"); value && value->isObject()) {
        out.request.metadata = *value;
      }
      if (const Json* value = options->find("disableContinuation"); value && value->isBool()) {
        out.request.disableContinuation = value->asBool();
      }
      if (const Json* value = options->find("timeoutMs"); value && value->isNumber()) {
        out.request.timeoutMs = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* value = options->find("maxRetries"); value && value->isNumber()) {
        out.request.maxRetries = static_cast<int>(value->asDouble());
      }
      if (const Json* value = options->find("maxRetryDelayMs"); value && value->isNumber()) {
        out.request.maxRetryDelayMs = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* value = options->find("transport"); value && value->isString() && !value->asString().empty()) {
        out.request.transport = value->asString();
      } else {
        out.request.transport = config_.transport;
      }
      if (const Json* value = options->find("websocketConnectTimeoutMs"); value && value->isNumber()) {
        out.request.websocketConnectTimeoutMs = static_cast<int64_t>(value->asDouble());
      } else {
        out.request.websocketConnectTimeoutMs = config_.websocketConnectTimeoutMs;
      }
      if (const Json* value = options->find("identity"); value && value->isObject()) {
        out.request.identity = *value;
      }
      if (const Json* value = options->find("debug"); value && value->isBool()) {
        out.request.debug = value->asBool();
      }
      if (const Json* value = options->find("thinkingBudgets"); value && value->isObject()) {
        for (const auto& kv : value->asObject()) {
          if (kv.second.isNumber()) {
            out.request.thinkingBudgets[kv.first] = static_cast<int64_t>(kv.second.asDouble());
          }
        }
      }
    }
    auto mergeSampling = [&](const Json& source) {
      if (!source.isObject()) return;
      if (!out.request.samplingParams.isObject()) out.request.samplingParams = Json::object();
      for (const auto& kv : source.asObject()) out.request.samplingParams.set(kv.first, kv.second);
    };
    if (const Json* modelObj = params.find("model"); modelObj && modelObj->isObject()) {
      if (const Json* sampling = modelObj->find("samplingParams"); sampling) mergeSampling(*sampling);
      const Json* modelJsonForReasoning = modelObj;
      std::string reasoning;
      if (options && options->isObject()) {
        if (const Json* r = options->find("reasoningEffort"); r && r->isString()) reasoning = r->asString();
        if (reasoning.empty()) {
          if (const Json* r = options->find("reasoning"); r && r->isString()) reasoning = r->asString();
        }
      }
      if (!reasoning.empty() && modelJsonForReasoning->find("samplingParamsByThinkingLevel")) {
        if (const Json* byLevel = modelJsonForReasoning->find("samplingParamsByThinkingLevel");
            byLevel && byLevel->isObject()) {
          if (const Json* sampling = byLevel->find(reasoning); sampling) mergeSampling(*sampling);
        }
      }
    }
    if (out.model.raw.isObject()) {
      if (const Json* sampling = out.model.raw.find("samplingParams"); sampling) mergeSampling(*sampling);
    }
    if (options && options->isObject()) {
      if (const Json* sampling = options->find("samplingParams"); sampling) mergeSampling(*sampling);
    }
    if (out.request.maxRetries < 0) out.request.maxRetries = config_.retry.providerMaxRetries;
    if (out.request.maxRetryDelayMs < 0) out.request.maxRetryDelayMs = config_.retry.maxRetryDelayMs;
    if (out.request.timeoutMs <= 0 && config_.retry.providerTimeoutMs > 0) {
      out.request.timeoutMs = config_.retry.providerTimeoutMs;
    }
    return out;
  }

  Json hostSdkErrorAssistant(const std::string& message, const std::string& providerId,
                             const std::string& modelId) const {
    pi::ai::AssistantMessage failed;
    failed.api = "unknown";
    failed.provider = providerId;
    failed.model = modelId;
    failed.stopReason = pi::ai::StopReason::Error;
    failed.errorMessage = message;
    failed.timestamp = nowMs();
    return pi::agent::assistantMessageToJson(failed);
  }

  Json hostStreamSimple(const Json& params) {
    try {
      HostSdkStreamPrepared prepared = prepareHostSdkStream(params);
      if (!prepared.error.empty()) {
        return hostSdkErrorAssistant(prepared.error, prepared.providerId, prepared.modelId);
      }
      pi::ai::StreamClient client;
      pi::ai::HttpOptions httpOptions;
      auto result = client.stream(prepared.provider, prepared.model, prepared.request,
                                  [](const pi::ai::StreamEvent&) {}, httpOptions);
      if (!result.ok) {
        if (result.message.stopReason == pi::ai::StopReason::Pending ||
            result.message.stopReason == pi::ai::StopReason::Stop) {
          result.message.stopReason = pi::ai::StopReason::Error;
        }
        if ((!result.message.errorMessage || result.message.errorMessage->empty()) && !result.error.empty()) {
          result.message.errorMessage = result.error;
        }
      }
      if (result.message.timestamp == 0) result.message.timestamp = nowMs();
      return pi::agent::assistantMessageToJson(result.message);
    } catch (const std::exception& error) {
      return hostSdkErrorAssistant(error.what(), params.stringOr("provider"), params.stringOr("id"));
    }
  }

  struct HostSdkStreamState {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<Json> events;
    bool finished = false;
    std::shared_ptr<std::atomic<bool>> cancelFlag = std::make_shared<std::atomic<bool>>(false);
    std::string providerId;
    std::string modelId;
    bool wantPayloadHook = false;
    bool wantResponseHook = false;
    bool hookWaiting = false;
    bool hookReady = false;
    bool hookReplace = false;
    Json hookPayload;
    std::string hookError;
  };

  struct HostSdkStreamPreparedHolder {
    pi::ai::ProviderConfig provider;
    pi::ai::Model model;
    pi::ai::StreamRequest request;
  };

  static const char* hostSdkStreamEventType(pi::ai::StreamEvent::Type type) {
    switch (type) {
      case pi::ai::StreamEvent::Type::Start: return "start";
      case pi::ai::StreamEvent::Type::TextStart: return "text_start";
      case pi::ai::StreamEvent::Type::TextDelta: return "text_delta";
      case pi::ai::StreamEvent::Type::TextEnd: return "text_end";
      case pi::ai::StreamEvent::Type::ThinkingStart: return "thinking_start";
      case pi::ai::StreamEvent::Type::ThinkingDelta: return "thinking_delta";
      case pi::ai::StreamEvent::Type::ThinkingEnd: return "thinking_end";
      case pi::ai::StreamEvent::Type::ToolCallStart: return "toolcall_start";
      case pi::ai::StreamEvent::Type::ToolCallDelta: return "toolcall_delta";
      case pi::ai::StreamEvent::Type::ToolCallEnd: return "toolcall_end";
      case pi::ai::StreamEvent::Type::Done: return "done";
      case pi::ai::StreamEvent::Type::Error: return "error";
    }
    return "start";
  }

  Json hostSdkStreamStart(const Json& params) {
    HostSdkStreamPrepared prepared = prepareHostSdkStream(params);
    if (!prepared.error.empty()) {
      Json out = Json::object();
      out.set("error", prepared.error);
      out.set("message", hostSdkErrorAssistant(prepared.error, prepared.providerId, prepared.modelId));
      return out;
    }
    auto holder = std::make_shared<HostSdkStreamPreparedHolder>();
    holder->provider = std::move(prepared.provider);
    holder->model = std::move(prepared.model);
    holder->request = std::move(prepared.request);
    auto state = std::make_shared<HostSdkStreamState>();
    state->providerId = prepared.providerId;
    state->modelId = prepared.modelId;
    if (const Json* hooks = params.find("hooks"); hooks && hooks->isObject()) {
      state->wantPayloadHook = hooks->boolOr("onPayload", false);
      state->wantResponseHook = hooks->boolOr("onResponse", false);
    }
    int64_t streamId = 0;
    {
      std::lock_guard<std::mutex> lock(sdkStreamsMutex_);
      streamId = nextSdkStreamId_++;
      sdkStreams_[streamId] = state;
    }
    std::thread worker([holder, state]() {
      auto pushEvent = [&](Json event) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->events.push_back(std::move(event));
      };
      auto finishWith = [&](const pi::ai::AssistantMessage& message) {
        bool failed = message.stopReason == pi::ai::StopReason::Error ||
                      message.stopReason == pi::ai::StopReason::Aborted;
        Json event = Json::object();
        event.set("type", failed ? "error" : "done");
        event.set("reason", pi::ai::toString(message.stopReason));
        event.set("message", pi::agent::assistantMessageToJson(message));
        if (failed) {
          event.set("error", pi::agent::assistantMessageToJson(message));
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        state->events.push_back(std::move(event));
        state->finished = true;
      };
      auto waitForHook = [&](const std::string& kind, Json payload) -> Json {
        if (state->cancelFlag->load()) throw pi::ai::StreamClient::CancelException{};
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->hookWaiting = true;
          state->hookReady = false;
          state->hookReplace = false;
          state->hookPayload = Json();
          state->hookError.clear();
          Json event = Json::object();
          event.set("type", kind);
          if (kind == "payload") event.set("payload", std::move(payload));
          else event.set("response", std::move(payload));
          state->events.push_back(std::move(event));
        }
        std::unique_lock<std::mutex> lock(state->mutex);
        state->cv.wait(lock, [&]() { return state->hookReady || state->cancelFlag->load(); });
        state->hookWaiting = false;
        if (state->cancelFlag->load()) throw pi::ai::StreamClient::CancelException{};
        if (!state->hookError.empty()) {
          std::string error = state->hookError;
          state->hookError.clear();
          throw std::runtime_error(error);
        }
        return state->hookPayload;
      };
      try {
        pi::ai::StreamClient client;
        pi::ai::HttpOptions httpOptions;
        auto cancelFlag = state->cancelFlag;
        httpOptions.isCancelled = [cancelFlag]() { return cancelFlag->load(); };
        pi::ai::StreamClient::RequestHooks requestHooks;
        if (state->wantPayloadHook) {
          requestHooks.beforeSend = [&](pi::ai::PreparedRequest& preparedRequest) {
            std::string parseError;
            Json payload = Json::parse(preparedRequest.body, &parseError);
            const bool parsedOk = parseError.empty();
            if (!parsedOk) payload = Json(preparedRequest.body);
            Json replacement = waitForHook("payload", payload);
            bool replace = false;
            {
              std::lock_guard<std::mutex> lock(state->mutex);
              replace = state->hookReplace;
            }
            if (replace) {
              if (!parsedOk && replacement.isString()) preparedRequest.body = replacement.asString();
              else preparedRequest.body = replacement.dump();
            }
          };
        }
        if (state->wantResponseHook) {
          requestHooks.onHeaders = [&](long status,
                                       const std::vector<std::pair<std::string, std::string>>& headers) {
            Json response = Json::object();
            response.set("status", static_cast<int64_t>(status));
            Json headerObj = Json::object();
            for (const auto& header : headers) {
              std::string name = header.first;
              for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
              headerObj.set(name, header.second);
            }
            response.set("headers", std::move(headerObj));
            waitForHook("response", std::move(response));
          };
        }
        auto result = client.stream(
            holder->provider, holder->model, holder->request,
            [&](const pi::ai::StreamEvent& streamEvent) {
              if (cancelFlag->load()) throw pi::ai::StreamClient::CancelException{};
              if (streamEvent.type == pi::ai::StreamEvent::Type::Done ||
                  streamEvent.type == pi::ai::StreamEvent::Type::Error) {
                return;
              }
              Json event = Json::object();
              event.set("type", hostSdkStreamEventType(streamEvent.type));
              if (streamEvent.contentIndex >= 0) event.set("contentIndex", streamEvent.contentIndex);
              if (!streamEvent.delta.empty()) event.set("delta", streamEvent.delta);
              if (!streamEvent.content.empty()) event.set("content", streamEvent.content);
              if (streamEvent.partial) {
                event.set("partial", pi::agent::assistantMessageToJson(*streamEvent.partial));
              }
              if (streamEvent.toolCall) {
                pi::ai::AssistantMessage single;
                single.api = holder->model.api;
                single.provider = holder->model.provider;
                single.model = holder->model.id;
                single.content.push_back(*streamEvent.toolCall);
                Json tc = pi::agent::assistantMessageToJson(single);
                if (const Json* content = tc.find("content"); content && content->isArray() && !content->asArray().empty()) {
                  event.set("toolCall", content->asArray()[0]);
                }
              }
              pushEvent(std::move(event));
            },
            httpOptions, requestHooks);
        if (cancelFlag->load()) {
          result.ok = false;
          result.message.stopReason = pi::ai::StopReason::Aborted;
          result.message.errorMessage = "aborted";
        } else if (!result.ok) {
          if (result.message.stopReason == pi::ai::StopReason::Pending ||
              result.message.stopReason == pi::ai::StopReason::Stop) {
            result.message.stopReason = pi::ai::StopReason::Error;
          }
          if ((!result.message.errorMessage || result.message.errorMessage->empty()) && !result.error.empty()) {
            result.message.errorMessage = result.error;
          }
        }
        if (result.message.timestamp == 0) result.message.timestamp = nowMs();
        finishWith(result.message);
      } catch (const pi::ai::StreamClient::CancelException&) {
        pi::ai::AssistantMessage message;
        message.api = holder->model.api;
        message.provider = holder->model.provider;
        message.model = holder->model.id;
        message.stopReason = pi::ai::StopReason::Aborted;
        message.errorMessage = "aborted";
        message.timestamp = nowMs();
        finishWith(message);
      } catch (const std::exception& error) {
        pi::ai::AssistantMessage message;
        message.api = holder->model.api;
        message.provider = holder->model.provider;
        message.model = holder->model.id;
        message.stopReason = pi::ai::StopReason::Error;
        message.errorMessage = error.what();
        message.timestamp = nowMs();
        finishWith(message);
      }
    });
    worker.detach();
    Json out = Json::object();
    out.set("streamId", streamId);
    return out;
  }

  Json hostSdkStreamPoll(const Json& params) {
    const int64_t streamId = params.intOr("streamId", 0);
    std::shared_ptr<HostSdkStreamState> state;
    {
      std::lock_guard<std::mutex> lock(sdkStreamsMutex_);
      auto it = sdkStreams_.find(streamId);
      if (it == sdkStreams_.end()) {
        Json out = Json::object();
        out.set("events", Json::array());
        out.set("done", true);
        out.set("missing", true);
        return out;
      }
      state = it->second;
    }
    Json out = Json::object();
    Json events = Json::array();
    bool done = false;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      for (auto& event : state->events) events.push(std::move(event));
      state->events.clear();
      done = state->finished;
    }
    out.set("events", std::move(events));
    out.set("done", done);
    return out;
  }

  Json hostSdkStreamAbort(const Json& params) {
    const int64_t streamId = params.intOr("streamId", 0);
    std::shared_ptr<HostSdkStreamState> state;
    {
      std::lock_guard<std::mutex> lock(sdkStreamsMutex_);
      auto it = sdkStreams_.find(streamId);
      if (it != sdkStreams_.end()) state = it->second;
    }
    if (state) {
      state->cancelFlag->store(true);
      state->cv.notify_all();
    }
    return Json::object();
  }

  Json hostSdkStreamContinue(const Json& params) {
    const int64_t streamId = params.intOr("streamId", 0);
    std::shared_ptr<HostSdkStreamState> state;
    {
      std::lock_guard<std::mutex> lock(sdkStreamsMutex_);
      auto it = sdkStreams_.find(streamId);
      if (it != sdkStreams_.end()) state = it->second;
    }
    if (!state) return Json::object();
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (!state->hookWaiting) return Json::object();
      state->hookReplace = params.boolOr("replace", false);
      if (const Json* payload = params.find("payload"); payload) state->hookPayload = *payload;
      else state->hookPayload = Json();
      if (const Json* error = params.find("error"); error && error->isString()) {
        state->hookError = error->asString();
      } else if (error && !error->isString()) {
        state->hookError = error->dump();
      } else {
        state->hookError.clear();
      }
      state->hookReady = true;
    }
    state->cv.notify_all();
    return Json::object();
  }

  Json hostSdkStreamDispose(const Json& params) {
    const int64_t streamId = params.intOr("streamId", 0);
    std::shared_ptr<HostSdkStreamState> state;
    {
      std::lock_guard<std::mutex> lock(sdkStreamsMutex_);
      auto it = sdkStreams_.find(streamId);
      if (it != sdkStreams_.end()) {
        state = it->second;
        sdkStreams_.erase(it);
      }
    }
    if (state) {
      state->cancelFlag->store(true);
      state->cv.notify_all();
    }
    return Json::object();
  }

  Json pluginHostBridge(const std::string& op, const Json& params) {
    try {
      if (op == "sdk.streamSimple") return hostStreamSimple(params);
      if (op == "sdk.streamStart") return hostSdkStreamStart(params);
      if (op == "sdk.streamPoll") return hostSdkStreamPoll(params);
      if (op == "sdk.streamAbort") return hostSdkStreamAbort(params);
      if (op == "sdk.streamContinue") return hostSdkStreamContinue(params);
      if (op == "sdk.streamDispose") return hostSdkStreamDispose(params);
      if (op == "host.reload") {
        std::string error;
        ScopedOutputSuppress suppress;
        if (!performReload(&error)) {
          return Json::object({{"error", Json(error)}});
        }
        refreshPluginSnapshot();
        return Json::object();
      }
      if (op == "host.shutdown") return Json::object();
      if (op == "host.abort") {
        requestActiveAbort();
        return Json::object();
      }
      if (op == "host.compact") {
        Json command = Json::object();
        if (const Json* options = params.find("options"); options && options->isObject()) {
          if (const Json* custom = options->find("customInstructions");
              custom && custom->isString()) {
            command.set("customInstructions", *custom);
          }
        }
        ScopedOutputSuppress suppress;
        handleCompact(std::nullopt, command, "compact", false);
        refreshPluginSnapshot();
        return Json::object();
      }
      if (op == "session.new") {
        Json command = Json::object();
        if (const Json* options = params.find("options"); options && options->isObject()) {
          if (const Json* parent = options->find("parentSession");
              parent && parent->isString()) {
            command.set("parentSession", *parent);
          }
        }
        ScopedOutputSuppress suppress;
        handleNewSession(std::nullopt, command, "new_session", false);
        refreshPluginSnapshot();
        return Json::object({{"cancelled", Json(false)}});
      }
      if (op == "session.fork") {
        const std::string entryId = params.stringOr("entryId");
        if (entryId.empty()) return Json::object();
        ScopedOutputSuppress suppress;
        Json command = Json::object();
        command.set("entryId", entryId);
        handleFork(std::nullopt, command);
        refreshPluginSnapshot();
        return Json::object({{"cancelled", Json(false)}});
      }
      if (op == "session.navigateTree") {
        const std::string targetId = params.stringOr("targetId");
        if (targetId.empty()) return Json::object();
        ScopedOutputSuppress suppress;
        Json command = Json::object();
        command.set("entryId", targetId);
        handleSwitchLeaf(std::nullopt, command);
        refreshPluginSnapshot();
        return Json::object({{"cancelled", Json(false)}});
      }
      if (op == "session.switch") {
        const std::string path = params.stringOr("sessionPath");
        if (path.empty()) return Json::object();
        ScopedOutputSuppress suppress;
        Json command = Json::object();
        command.set("sessionPath", path);
        handleSwitchSession(std::nullopt, command);
        refreshPluginSnapshot();
        return Json::object({{"cancelled", Json(false)}});
      }
      if (op == "session.setName") {
        ScopedOutputSuppress suppress;
        Json command = Json::object();
        command.set("name", params.stringOr("name"));
        handleSetSessionName(std::nullopt, command);
        refreshPluginSnapshot();
        return Json::object();
      }
      if (op == "session.setLabel") {
        std::string error;
        std::optional<std::string> label;
        if (const Json* value = params.find("label"); value && value->isString()) {
          label = value->asString();
        }
        if (!setSessionLabel(params.stringOr("entryId"), label, &error)) {
          return Json::object({{ "error", Json(error) }});
        }
        return Json::object();
      }
      if (op == "tools.setActive") {
        std::vector<std::string> names;
        if (const Json* list = params.find("names"); list && list->isArray()) {
          for (const auto& item : list->asArray()) {
            if (item.isString()) names.push_back(item.asString());
          }
        }
        applyActiveToolNames(names);
        return Json::object();
      }
      if (op == "session.boundaryContext") {
        const Json* entries = params.find("entries");
        return boundaryContextJson(entries && entries->isArray() ? *entries : Json::array());
      }
      if (op == "session.appendEntry") {
        if (session_ && sessionActive_) {
          const std::string type = params.stringOr("type");
          const Json* data = params.find("data");
          persistEntry(session_->appendCustom(type, data ? *data : Json()));
          refreshPluginSnapshot();
        }
        return Json::object();
      }
      if (op == "session.appendUsage") {
        if (session_ && sessionActive_) {
          const std::string kind = params.stringOr("kind", "extension");
          const std::string provider = params.stringOr("provider");
          const std::string model = params.stringOr("model");
          const std::string note = params.stringOr("note");
          const Json* usage = params.find("usage");
          persistEntry(session_->appendUsage(kind.empty() ? "extension" : kind, provider, model,
                                             usage && usage->isObject() ? *usage : Json::object(), note));
          refreshPluginSnapshot();
        }
        return Json::object();
      }
      if (op == "host.sendMessage" || op == "host.sendUserMessage") {
        std::string text;
        std::string customType;
        if (op == "host.sendUserMessage") {
          text = params.stringOr("text");
        } else if (const Json* message = params.find("message"); message) {
          if (message->isString()) text = message->asString();
          else if (message->isObject()) {
            text = message->stringOr("text", message->stringOr("content"));
            customType = message->stringOr("customType");
          }
        }
        if (text.empty()) return Json::object();
        Json command = Json::object();
        command.set("message", text);
        if (const Json* options = params.find("options"); options && options->isObject()) {
          const std::string deliverAs = options->stringOr("deliverAs");
          if (deliverAs == "steer") command.set("streamingBehavior", "steer");
          else if (deliverAs == "followUp" || deliverAs == "followup") {
            command.set("streamingBehavior", "followUp");
          }
        }
        // Queue custom messages as entries when a custom type is provided.
        if (!customType.empty() && session_ && sessionActive_) {
          persistEntry(session_->appendCustomMessage(customType, Json(text), false, nullptr));
        }
        ScopedOutputSuppress suppress;
        handlePrompt(std::nullopt, command);
        refreshPluginSnapshot();
        return Json::object();
      }
      if (op == "model.set") {
        std::string provider;
        std::string modelId;
        if (const Json* model = params.find("model"); model) {
          if (model->isString()) {
            const std::string text = model->asString();
            const size_t slash = text.find('/');
            if (slash != std::string::npos) {
              provider = text.substr(0, slash);
              modelId = text.substr(slash + 1);
            }
          } else if (model->isObject()) {
            provider = model->stringOr("provider");
            modelId = model->stringOr("id");
          }
        }
        std::string error;
        const bool ok = setModelInternal(provider, modelId, &error);
        refreshPluginSnapshot();
        return Json(ok);
      }
      if (op == "thinking.set") {
        pi::agent::ThinkingLevel requested = pi::agent::ThinkingLevel::Off;
        if (!pi::agent::parseThinkingLevel(params.stringOr("level"), requested)) return Json(false);
        const auto effective = detail::clampThinkingLevel(agent_->model(), requested);
        const auto previous = agent_->thinkingLevel();
        agent_->setThinkingLevel(effective);
        config_.thinkingLevel = effective;
        if (effective != previous) {
          if (sessionActive_) {
            persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(effective)));
          }
          emitThinkingLevelChanged(effective, previous);
        }
        refreshPluginSnapshot();
        return Json(true);
      }
      if (op == "models.generateImages" || op == "models.classify") {
        try {
          return op == "models.generateImages" ? performGenerateImages(params) : performClassify(params);
        } catch (const std::exception& error) {
          Json out = Json::object();
          out.set("error", Json(error.what()));
          return out;
        }
      }
      if (op == "tools.execute") {
        const std::string name = params.stringOr("name");
        const Json* argsValue = params.find("args");
        const Json requestArgs = argsValue ? *argsValue : Json::object();
        // The id of the model-issued call that made this nested call. Nested
        // calls get `<parentToolCallId>/<n>` from the agent's runner and never
        // appear in the transcript.
        const std::string parentToolCallId = params.stringOr("toolCallId");
        const std::string cwdOverride = params.stringOr("cwd");
        std::optional<std::filesystem::path> cwd;
        if (!cwdOverride.empty()) cwd = std::filesystem::path(cwdOverride);

        // Run through the agent's nested-call pipeline so the call gets the
        // session hooks, `tool_execution_*` events carrying parentToolCallId,
        // and a `nestedCalls` record plus summed usage on the parent result.
        pi::agent::CancelToken cancel;
        pi::agent::NestedToolCallOutcome outcome =
            agent_->executeNestedToolCall(parentToolCallId, name, requestArgs, &cancel, {}, cwd);
        pi::agent::ToolResult result = outcome.result;
        result.isError = outcome.isError;
        Json out = pi::agent::toolResultToJson(result);
        if (outcome.durationMs) out.set("durationMs", *outcome.durationMs);
        return out;
      }
      if (op == "provider.register" || op == "provider.unregister") {
        syncExtensionRegistrations();
        refreshPluginSnapshot();
        return Json::object();
      }
      if (op == "model.registerVirtual" || op == "model.unregisterVirtual") {
        syncExtensionRegistrations();
        refreshPluginSnapshot();
        return Json::object();
      }
      if (op == "mcp.register") {
        const std::string name = params.stringOr("name");
        const Json* config = params.find("config");
        if (mcp_ && !name.empty() && config && config->isObject()) {
          std::set<std::string> reserved;
          auto collectReserved = [&](const std::vector<pi::agent::ToolPtr>& tools) {
            for (const auto& tool : tools) {
              if (!tool) continue;
              const std::string toolName = tool->name();
              if (!mcpToolNames_.count(toolName)) reserved.insert(toolName);
            }
          };
          if (agent_) collectReserved(agent_->tools());
          if (pluginHost_) collectReserved(pluginHost_->tools());
          mcp_->addServer(name, *config, reserved);
          syncMcpTools();
          refreshPluginSnapshot();
        }
        return Json::object();
      }
      if (op == "mcp.unregister") {
        const std::string name = params.stringOr("name");
        if (mcp_ && !name.empty()) {
          mcp_->removeServer(name);
          syncMcpTools();
          refreshPluginSnapshot();
        }
        return Json::object();
      }
      if (op == "mcp.manager") {
        if (!mcp_) {
          Json out = Json::object();
          out.set("servers", Json::array());
          out.set("serverCount", static_cast<int64_t>(0));
          out.set("toolCount", static_cast<int64_t>(0));
          return out;
        }
        Json out = mcp_->statusJson();
        out.set("projectTrusted", config_.projectTrusted);
        return out;
      }
      if (op == "mcp.reconnect") {
        if (mcp_) {
          mcp_->reconnectSignedIn();
          mcp_->refreshDirty();
          syncMcpTools();
          refreshPluginSnapshot();
          return mcp_->statusJson();
        }
        return Json::object();
      }
      if (op == "mcp.resources.list") {
        if (!mcp_) {
          Json out = Json::object();
          Json content = Json::array();
          content.push(Json::object({{"type", Json("text")}, {"text", Json("MCP is disabled")}}));
          out.set("content", std::move(content));
          out.set("isError", true);
          return out;
        }
        pi::agent::CancelToken cancel;
        const bool templates = params.boolOr("templates", false);
        return pi::agent::toolResultToJson(mcp_->listMcpResources(params, templates, cancel));
      }
      if (op == "mcp.resources.read") {
        if (!mcp_) {
          Json out = Json::object();
          Json content = Json::array();
          content.push(Json::object({{"type", Json("text")}, {"text", Json("MCP is disabled")}}));
          out.set("content", std::move(content));
          out.set("isError", true);
          return out;
        }
        pi::agent::CancelToken cancel;
        return pi::agent::toolResultToJson(mcp_->readMcpResource(params, cancel));
      }
      if (op == "resources.refresh") {
        loadResources();
        refreshPluginSnapshot();
        return Json::object();
      }
      return Json::object();
    } catch (const std::exception& error) {
      std::cerr << "pi-cpp: plugin bridge error (" << op << "): " << error.what() << "\n";
      return Json::object();
    }
  }

  void handleGetPlugins(const std::optional<Json>& id) {
    refreshPluginSnapshot();
    Json data = Json::object();
    Json plugins = Json::array();
    size_t loaded = 0;
    if (pluginHost_) {
      for (const auto& item : pluginHost_->diagnostics()) {
        Json entry = Json::object();
        entry.set("name", item.name);
        entry.set("path", item.path);
        entry.set("scope", item.scope);
        entry.set("project", item.project);
        entry.set("status", item.status);
        entry.set("loadMs", item.loadMs);
        if (!item.error.empty()) entry.set("error", item.error);
        if (item.status == "loaded") ++loaded;
        plugins.push(std::move(entry));
      }
      const auto stats = pluginHost_->cacheStats();
      Json cache = Json::object();
      cache.set("transpileFiles", static_cast<int64_t>(stats.transpileFiles));
      cache.set("transpileCacheHits", static_cast<int64_t>(stats.transpileCacheHits));
      cache.set("bytecodeHits", static_cast<int64_t>(stats.bytecodeHits));
      cache.set("bytecodeWrites", static_cast<int64_t>(stats.bytecodeWrites));
      data.set("cache", std::move(cache));
    } else {
      data.set("cache", Json::object());
    }
    data.set("loaded", static_cast<int64_t>(loaded));
    data.set("plugins", std::move(plugins));
    emitSuccess(id, "get_plugins", &data);
  }

  void handleGetState(const std::optional<Json>& id) {
    refreshPluginSnapshot();
    Json data = Json::object();
    if (config_.hasModel || !agent_->model().id.empty()) {
      data.set("model", detail::modelToJson(agent_->model()));
    }
    data.set("thinkingLevel", pi::agent::toString(agent_->thinkingLevel()));
    data.set("isStreaming", agent_->isStreaming());
    data.set("isCompacting", compacting_.load());
    data.set("steeringMode", pi::agent::toString(agent_->steeringMode()));
    data.set("followUpMode", pi::agent::toString(agent_->followUpMode()));
    data.set("sessionId", session_ ? session_->sessionId() : config_.sessionId);
    if (sessionActive_ && !sessionFile_.empty()) data.set("sessionFile", sessionFile_);
    const std::string name = currentSessionName();
    if (!name.empty()) data.set("sessionName", name);
    data.set("autoCompactionEnabled", config_.compaction.enabled);
    const std::string billingLabel = currentBillingLabel();
    if (!billingLabel.empty()) data.set("billingLabel", billingLabel);
    data.set("messageCount",
             static_cast<int64_t>(agent_->messageCount() + (systemMessageInTranscript_ ? 1 : 0)));
    data.set("pendingMessageCount", static_cast<int64_t>(agent_->pendingMessageCount()));
    emitSuccess(id, "get_state", &data);
  }

  void appendChangelogSettings(Json& data) const {
    data.set("collapseChangelog", config_.collapseChangelog);
    data.set("lastChangelogVersion", config_.lastChangelogVersion);
    data.set("radiusIntroShown", config_.radiusIntroShown);
    Json versions = Json::object();
    for (const auto& kv : config_.extensionChangelogVersions) {
      versions.set(kv.first, kv.second);
    }
    data.set("extensionChangelogVersions", std::move(versions));
    Json changelogs = Json::array();
    for (const auto& entry : config_.extensionChangelogs) {
      Json item = Json::object();
      item.set("key", entry.key);
      item.set("name", entry.name);
      item.set("version", entry.version);
      item.set("changelogPath", entry.changelogPath);
      changelogs.push(std::move(item));
    }
    data.set("extensionChangelogs", std::move(changelogs));
  }

  void handleGetUiSettings(const std::optional<Json>& id) {
    Json data = Json::object();
    appendChangelogSettings(data);
    data.set("sessionDir", config_.sessionDir);
    data.set("cacheWarming", config_.cacheWarming);
    {
      Json notices = Json::object();
      notices.set("cacheMisses", config_.notices.cacheMisses);
      notices.set("cacheWarming", config_.notices.cacheWarming);
      notices.set("compactionCosts", config_.notices.compactionCosts);
      notices.set("reasoningDrops", config_.notices.reasoningDrops);
      data.set("notices", std::move(notices));
    }
    data.set("showImages", config_.showImages);
    data.set("imageWidthCells", config_.imageWidthCells);
    data.set("hideThinkingBlock", config_.hideThinkingBlock);
    data.set("externalEditor", config_.externalEditor);
    data.set("theme", config_.theme);
    data.set("noThemes", config_.noThemes);
    data.set("tuiMode", config_.tuiMode);
    data.set("tuiModeEffective", config_.tuiModeEffective);
    data.set("doubleEscapeAction", config_.doubleEscapeAction);
    data.set("treeFilterMode", config_.treeFilterMode);
    data.set("sessionShareDestination", config_.sessionShareDestination);
    {
      Json warnings = Json::object();
      for (const auto& kv : config_.warnings) warnings.set(kv.first, kv.second);
      data.set("warnings", std::move(warnings));
    }
    data.set("fullscreenExitOutput", config_.fullscreenExitOutput);
    data.set("fullscreenScrollbar", config_.fullscreenScrollbar);
    data.set("fullscreenCopyOnSelect", config_.fullscreenCopyOnSelect);
    if (config_.fullscreenWheelScrollLines == "auto") {
      data.set("fullscreenWheelScrollLines", "auto");
    } else {
      try {
        data.set("fullscreenWheelScrollLines",
                 static_cast<int64_t>(std::stoll(config_.fullscreenWheelScrollLines)));
      } catch (...) {
        data.set("fullscreenWheelScrollLines", "auto");
      }
    }
    data.set("editorPaddingX", config_.editorPaddingX);
    data.set("outputPad", config_.outputPad);
    data.set("autocompleteMaxVisible", config_.autocompleteMaxVisible);
    data.set("showHardwareCursor", config_.showHardwareCursor);
    {
      Json diagnostics = Json::array();
      for (const auto& diagnostic : config_.settingsDiagnostics) diagnostics.push(diagnostic);
      data.set("settingsDiagnostics", std::move(diagnostics));
    }
    {
      Json themes = Json::array();
      for (const auto& themePath : config_.themes) themes.push(themePath);
      data.set("themes", std::move(themes));
    }
    {
      Json enabled = Json::array();
      for (const auto& pattern : config_.enabledModels) enabled.push(pattern);
      data.set("enabledModels", std::move(enabled));
    }
    // Mirrors the upstream settings value shape: false | "header" | true.
    switch (config_.quietStartup) {
      case detail::QuietStartup::All:
        data.set("quietStartup", true);
        break;
      case detail::QuietStartup::Header:
        data.set("quietStartup", "header");
        break;
      case detail::QuietStartup::Off:
        data.set("quietStartup", false);
        break;
    }
    detail::KeybindingsManager keybindings(config_.keybindings);
    Json keybindingDiagnostics = Json::array();
    for (const auto& diagnostic : config_.keybindingDiagnostics) {
      keybindingDiagnostics.push(diagnostic);
    }
    data.set("keybindings", config_.keybindings);
    data.set("keybindingResolved", keybindings.resolvedBindings());
    data.set("keybindingConflicts",
             detail::keybindingConflictsToJson(keybindings.conflicts()));
    data.set("keybindingDiagnostics", std::move(keybindingDiagnostics));
    data.set("keybindingCount", static_cast<int64_t>(
                                    config_.keybindings.isObject()
                                        ? config_.keybindings.asObject().size()
                                        : 0));
    emitSuccess(id, "get_ui_settings", &data);
  }

  void handleGetMessages(const std::optional<Json>& id) {
    Json messages = Json::array();
    if (systemMessageInTranscript_) messages.push(ensureSystemMessage());
    for (const auto& message : agent_->messages()) {
      messages.push(pi::agent::agentMessageToJson(message));
    }
    if (session_) {
      for (const auto* entry : session_->pathToLeaf()) {
        if (!entry || entry->type != "custom_message") continue;
        if (!entry->raw.boolOr("display", false)) continue;
        Json item = Json::object();
        item.set("role", "custom");
        item.set("customType", entry->raw.stringOr("customType"));
        if (const Json* content = entry->raw.find("content")) item.set("content", *content);
        else item.set("content", "");
        if (const Json* details = entry->raw.find("details")) item.set("details", *details);
        item.set("display", true);
        item.set("timestamp", entry->raw.stringOr("timestamp"));
        messages.push(std::move(item));
      }
    }
    Json data = Json::object();
    data.set("messages", std::move(messages));
    emitSuccess(id, "get_messages", &data);
  }

  std::string promptReadinessError() const {
    if (!config_.hasModel && agent_->model().id.empty()) {
      return "No model selected. Set a default model in settings.json or models.json.";
    }
    const auto provider = agent_->provider();
    const auto model = agent_->model();
    const auto authError = config_.authErrors.find(provider.id);
    if (authError != config_.authErrors.end() && !authError->second.empty()) {
      return authError->second;
    }
    const std::string apiType = !model.api.empty() ? model.api : provider.api;
    if (apiType == "bedrock-converse-stream") {
      auto bedrockEnv = [&](const char* name) -> std::string {
        auto found = provider.env.find(name);
        if (found != provider.env.end() && !found->second.empty()) return found->second;
        const char* value = std::getenv(name);
        return value ? std::string(value) : std::string();
      };
      const bool hasBearer =
          !provider.apiKey.empty() || !bedrockEnv("AWS_BEARER_TOKEN_BEDROCK").empty();
      const bool hasKeys = !bedrockEnv("AWS_ACCESS_KEY_ID").empty() &&
                           !bedrockEnv("AWS_SECRET_ACCESS_KEY").empty();
      const bool hasProfile = !bedrockEnv("AWS_PROFILE").empty();
      const bool hasContainer =
          !bedrockEnv("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI").empty() ||
          !bedrockEnv("AWS_CONTAINER_CREDENTIALS_FULL_URI").empty();
      const bool hasWebIdentity = !bedrockEnv("AWS_WEB_IDENTITY_TOKEN_FILE").empty();
      const bool skip = bedrockEnv("AWS_BEDROCK_SKIP_AUTH") == "1";
      if (!hasBearer && !hasKeys && !hasProfile && !hasContainer && !hasWebIdentity && !skip) {
        return "No AWS credentials found for provider \"" + provider.id +
               "\". Set AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY, or "
               "AWS_BEARER_TOKEN_BEDROCK, or add credentials in auth.json.";
      }
      return "";
    }
    if (provider.apiKey.empty()) {
      const std::string envName = pi::ai::apiKeyEnvVar(provider.id);
      return "No API key found for provider \"" + provider.id + "\". Set " + envName +
             " or add credentials in auth.json.";
    }
    return "";
  }

  bool validatePromptReady(const std::optional<Json>& id) {
    const std::string error = promptReadinessError();
    if (!error.empty()) {
      emitError(id, "prompt", error);
      return false;
    }
    return true;
  }

  std::string lastAssistantText() const {
    const auto messages = agent_->messages();
    for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
      if (it->role != AgentMessage::Role::Assistant || !it->assistant) continue;
      const auto& message = *it->assistant;
      bool hasText = false;
      std::string collected;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          collected += block.text;
          if (!trimAscii(block.text).empty()) hasText = true;
        }
      }
      if (message.stopReason != pi::ai::StopReason::Stop && !hasText) continue;
      const std::string trimmed = trimAscii(collected);
      if (!trimmed.empty()) return trimmed;
      break;
    }
    return {};
  }

  bool exportCurrentSession(const std::string& requestedFormat, const std::string& requestedPath,
                            Json* data, std::string* error) {
    if (!session_) {
      *error = "No active session to export";
      return false;
    }
    std::string format = requestedFormat;
    std::transform(format.begin(), format.end(), format.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (format.empty()) format = "html";
    if (format == "markdown") format = "md";
    if (format != "html" && format != "md" && format != "jsonl") {
      *error = "Unsupported export format: " + requestedFormat + " (use html, md, or jsonl)";
      return false;
    }
    std::filesystem::path output;
    if (!requestedPath.empty()) {
      output = requestedPath;
      if (output.is_relative()) output = std::filesystem::path(config_.cwd) / output;
    } else {
      std::string stem = session_->sessionId();
      if (!sessionFile_.empty()) {
        const std::string fileStem = std::filesystem::path(sessionFile_).stem().string();
        if (!fileStem.empty()) stem = fileStem;
      }
      output = std::filesystem::path(config_.cwd) /
               ("pi-cpp-session-" + stem + "." + format);
    }
    std::error_code ec;
    output = std::filesystem::absolute(output, ec).lexically_normal();
    std::string content;
    if (format == "html") {
      content = generateSessionHtml(*session_);
    } else if (format == "md") {
      content = detail::generateSessionMarkdown(*session_);
    } else {
      content = session_->header().toJson().dump() + "\n";
      for (const auto& entry : session_->entries()) content += entry.raw.dump() + "\n";
    }
    std::string writeError;
    if (!writeTextFile(output, content, &writeError)) {
      *error = writeError;
      return false;
    }
    data->set("path", output.string());
    data->set("format", format);
    data->set("bytes", static_cast<int64_t>(content.size()));
    return true;
  }

  Json settingsSummary() const {
    Json data = Json::object();
    appendChangelogSettings(data);
    data.set("cwd", config_.cwd);
    data.set("agentDir", config_.agentDir);
    data.set("sessionDir", config_.sessionDir);
    data.set("sessionId", session_ ? session_->sessionId() : config_.sessionId);
    if (config_.hasModel || !agent_->model().id.empty()) {
      data.set("model", detail::modelToJson(agent_->model()));
    }
    data.set("thinkingLevel", pi::agent::toString(agent_->thinkingLevel()));
    data.set("autoCompaction", config_.compaction.enabled);
    data.set("autoRetry", config_.autoRetry);
    data.set("steeringMode", pi::agent::toString(agent_->steeringMode()));
    data.set("followUpMode", pi::agent::toString(agent_->followUpMode()));
    data.set("transport", config_.transport);
    data.set("websocketConnectTimeoutMs", config_.websocketConnectTimeoutMs);
    data.set("httpIdleTimeoutMs", config_.httpIdleTimeoutMs);
    data.set("cacheWarming", config_.cacheWarming);
    {
      Json notices = Json::object();
      notices.set("cacheMisses", config_.notices.cacheMisses);
      notices.set("cacheWarming", config_.notices.cacheWarming);
      notices.set("compactionCosts", config_.notices.compactionCosts);
      notices.set("reasoningDrops", config_.notices.reasoningDrops);
      data.set("notices", std::move(notices));
    }
    data.set("showImages", config_.showImages);
    data.set("imageWidthCells", config_.imageWidthCells);
    data.set("hideThinkingBlock", config_.hideThinkingBlock);
    data.set("enableSkillCommands", config_.enableSkillCommands);
    data.set("externalEditor", config_.externalEditor);
    data.set("theme", config_.theme);
    data.set("noThemes", config_.noThemes);
    data.set("tuiMode", config_.tuiMode);
    data.set("tuiModeEffective", config_.tuiModeEffective);
    data.set("doubleEscapeAction", config_.doubleEscapeAction);
    data.set("treeFilterMode", config_.treeFilterMode);
    data.set("sessionShareDestination", config_.sessionShareDestination);
    {
      Json warnings = Json::object();
      for (const auto& kv : config_.warnings) warnings.set(kv.first, kv.second);
      data.set("warnings", std::move(warnings));
    }
    data.set("fullscreenExitOutput", config_.fullscreenExitOutput);
    data.set("fullscreenScrollbar", config_.fullscreenScrollbar);
    data.set("fullscreenCopyOnSelect", config_.fullscreenCopyOnSelect);
    if (config_.fullscreenWheelScrollLines == "auto") {
      data.set("fullscreenWheelScrollLines", "auto");
    } else {
      try {
        data.set("fullscreenWheelScrollLines",
                 static_cast<int64_t>(std::stoll(config_.fullscreenWheelScrollLines)));
      } catch (...) {
        data.set("fullscreenWheelScrollLines", "auto");
      }
    }
    data.set("editorPaddingX", config_.editorPaddingX);
    data.set("outputPad", config_.outputPad);
    data.set("autocompleteMaxVisible", config_.autocompleteMaxVisible);
    data.set("showHardwareCursor", config_.showHardwareCursor);
    data.set("httpProxy", config_.httpProxy);
    data.set("shellPath", config_.shellPath);
    data.set("shellCommandPrefix", config_.shellCommandPrefix);
    data.set("projectTrusted", config_.projectTrusted);
    {
      Json codemode = Json::object();
      codemode.set("mode", config_.codemodeMode);
      codemode.set("inlineBudget", config_.codemodeInlineBudget);
      codemode.set("timeoutMs", config_.codemodeTimeoutMs);
      codemode.set("memoryLimitMb", config_.codemodeMemoryLimitMb);
      data.set("codemode", std::move(codemode));
    }
    {
      Json compaction = Json::object();
      compaction.set("enabled", config_.compaction.enabled);
      compaction.set("reserveTokens", config_.compaction.reserveTokens);
      compaction.set("keepRecentTokens", config_.compaction.keepRecentTokens);
      Json overrides = Json::object();
      for (const auto& kv : config_.compactionModelOverrides) {
        Json item = Json::object();
        if (kv.second.reserveTokens) item.set("reserveTokens", *kv.second.reserveTokens);
        if (kv.second.keepRecentTokens) item.set("keepRecentTokens", *kv.second.keepRecentTokens);
        overrides.set(kv.first, std::move(item));
      }
      compaction.set("modelOverrides", std::move(overrides));
      data.set("compaction", std::move(compaction));
    }
    {
      Json branch = Json::object();
      branch.set("reserveTokens", config_.branchSummaryReserveTokens);
      branch.set("skipPrompt", config_.branchSummarySkipPrompt);
      data.set("branchSummary", std::move(branch));
    }
    {
      Json retry = Json::object();
      retry.set("enabled", config_.retry.enabled);
      retry.set("maxRetries", static_cast<int64_t>(config_.retry.maxRetries));
      retry.set("baseDelayMs", config_.retry.baseDelayMs);
      retry.set("maxAgentDelayMs", config_.retry.maxAgentDelayMs);
      Json provider = Json::object();
      provider.set("timeoutMs", config_.retry.providerTimeoutMs);
      provider.set("maxRetries", static_cast<int64_t>(config_.retry.providerMaxRetries));
      provider.set("maxRetryDelayMs", config_.retry.maxRetryDelayMs);
      retry.set("provider", std::move(provider));
      data.set("retry", std::move(retry));
    }
    {
      Json images = Json::object();
      images.set("autoResize", config_.imageAutoResize);
      images.set("blockImages", config_.blockImages);
      data.set("images", std::move(images));
    }
    data.set("noTools", config_.noTools);
    data.set("noBuiltinTools", config_.noBuiltinTools);
    data.set("noExtensions", config_.noExtensions);
    data.set("noMcp", config_.noMcp);
    data.set("noSkills", config_.noSkills);
    data.set("noPromptTemplates", config_.noPromptTemplates);
    data.set("noContextFiles", config_.noContextFiles);
    auto stringArray = [](const std::vector<std::string>& values) {
      Json array = Json::array();
      for (const auto& value : values) array.push(value);
      return array;
    };
    data.set("enabledModels", stringArray(config_.enabledModels));
    data.set("disabledProviders", stringArray(config_.disabledProviders));
    data.set("trustDiagnostics", stringArray(config_.trustDiagnostics));
    data.set("settingsDiagnostics", stringArray(config_.settingsDiagnostics));
    data.set("themes", stringArray(config_.themes));
    data.set("themeExcludePaths", stringArray(config_.themeExcludePaths));
    data.set("themeExcludePatterns", stringArray(config_.themeExcludePatterns));
    data.set("themeDiagnostics", stringArray(config_.themeDiagnostics));
    data.set("tuiDiagnostics", stringArray(config_.tuiDiagnostics));
    data.set("keybindingDiagnostics", stringArray(config_.keybindingDiagnostics));
    data.set("keybindings", config_.keybindings);
    data.set("keybindingCount", static_cast<int64_t>(config_.keybindings.isObject()
                                                            ? config_.keybindings.asObject().size()
                                                            : 0));
    {
      detail::KeybindingsManager keybindings(config_.keybindings);
      data.set("keybindingResolved", keybindings.resolvedBindings());
      data.set("keybindingConflicts",
               detail::keybindingConflictsToJson(keybindings.conflicts()));
    }
    {
      Json builtins = Json::object();
      for (const char* name : {"mcp", "llama.cpp", "codemode", "tool-search"}) {
        builtins.set(name, detail::builtinExtensionActive(config_, name));
      }
      data.set("builtinExtensions", std::move(builtins));
    }
    {
      Json packages = Json::array();
      for (const auto& pkg : config_.packages) {
        if (!pkg.hasFilter) {
          packages.push(pkg.source);
        } else {
          Json item = Json::object();
          item.set("source", pkg.source);
          item.set("autoload", pkg.autoload);
          auto optionalArray = [](const std::optional<std::vector<std::string>>& values) {
            if (!values) return Json();
            Json array = Json::array();
            for (const auto& value : *values) array.push(value);
            return array;
          };
          if (pkg.plugins) item.set("plugins", optionalArray(pkg.plugins));
          if (pkg.skills) item.set("skills", optionalArray(pkg.skills));
          if (pkg.prompts) item.set("prompts", optionalArray(pkg.prompts));
          if (pkg.themes) item.set("themes", optionalArray(pkg.themes));
          packages.push(item);
        }
      }
      data.set("packages", packages);
    }
    data.set("extensionCount", static_cast<int64_t>(
                                   pluginHost_ ? pluginHost_->commands().size() : 0));
    data.set("skillCount", static_cast<int64_t>(skills_.skills().size()));
    data.set("promptTemplateCount", static_cast<int64_t>(promptTemplates_.templates().size()));
    if (mcp_) {
      const Json mcpStatus = mcp_->statusJson();
      data.set("mcpServerCount", mcpStatus.intOr("serverCount", 0));
      data.set("mcpToolCount", mcpStatus.intOr("toolCount", 0));
    } else {
      data.set("mcpServerCount", static_cast<int64_t>(0));
      data.set("mcpToolCount", static_cast<int64_t>(0));
    }
    return data;
  }

  bool handleBuiltinSlashPrompt(const std::optional<Json>& id, const std::string& rawInput) {
    if (rawInput.empty() || rawInput[0] != '/') return false;
    size_t pos = 1;
    while (pos < rawInput.size() && !std::isspace(static_cast<unsigned char>(rawInput[pos]))) ++pos;
    const std::string name = rawInput.substr(1, pos - 1);
    std::string args;
    if (pos < rawInput.size()) args = trimAscii(rawInput.substr(pos + 1));
    auto handled = [&](Json data) {
      data.set("disposition", "handled");
      emitSuccess(id, "prompt", &data);
    };
    if (name == "reload") {
      handleReload(id, "prompt");
      return true;
    }
    if (name == "help") {
      Json data = Json::object();
      Json commands = Json::array();
      for (const char* item : {"bug", "clone", "compact", "copy", "export", "help", "login",
                               "logout", "mcp", "model", "name", "new", "reload", "settings",
                               "share", "status", "thinking", "trust"}) {
        commands.push(std::string(item));
      }
      data.set("commands", std::move(commands));
      data.set("message",
               "Built-in commands: /help /reload /compact [instructions] /model "
               "[<provider>/<model>] /thinking [<level>] /name <name> /new [name] /status "
               "/export [html|md|jsonl] [path] /mcp /settings /copy /login /logout [provider] "
               "/share [--gist] [--output <file>] /bug [message] [--json] [--output <file>] "
               "/trust");
      handled(std::move(data));
      return true;
    }
    if (name == "compact") {
      Json command = Json::object();
      if (!args.empty()) command.set("customInstructions", args);
      handleCompact(id, command, "prompt", true);
      return true;
    }
    if (name == "new") {
      Json command = Json::object();
      if (!args.empty()) command.set("name", args);
      handleNewSession(id, command, "prompt", true);
      return true;
    }
    if (name == "name") {
      if (args.empty()) {
        emitError(id, "prompt", "Usage: /name <name>");
        return true;
      }
      std::string cleaned;
      for (char c : args) {
        if (c == '\r' || c == '\n') {
          if (!cleaned.empty() && cleaned.back() != ' ') cleaned.push_back(' ');
        } else {
          cleaned.push_back(c);
        }
      }
      const std::string value = trimAscii(cleaned);
      sessionName_ = value;
      if (session_ && sessionActive_) {
        persistEntry(session_->appendSessionInfo(value));
      }
      Json event = Json::object();
      event.set("type", "session_info_changed");
      event.set("name", value);
      emitLine(event);
      Json data = Json::object();
      data.set("name", value);
      handled(std::move(data));
      return true;
    }
    if (name == "model") {
      Json data = Json::object();
      if (args.empty()) {
        if (config_.hasModel || !agent_->model().id.empty()) {
          data.set("model", detail::modelToJson(agent_->model()));
        }
        handled(std::move(data));
        return true;
      }
      const size_t slash = args.find('/');
      if (slash == std::string::npos || slash == 0 || slash + 1 >= args.size()) {
        emitError(id, "prompt", "Usage: /model <provider>/<model>");
        return true;
      }
      const std::string providerId = args.substr(0, slash);
      const std::string modelId = args.substr(slash + 1);
      std::string modelError;
      if (!setModelInternal(providerId, modelId, &modelError)) {
        emitError(id, "prompt", modelError);
        return true;
      }
      data.set("model", detail::modelToJson(agent_->model()));
      handled(std::move(data));
      return true;
    }
    if (name == "thinking") {
      Json data = Json::object();
      const auto available = detail::availableThinkingLevels(agent_->model());
      if (args.empty()) {
        data.set("thinkingLevel", pi::agent::toString(agent_->thinkingLevel()));
        Json levels = Json::array();
        for (const auto& level : available) levels.push(pi::agent::toString(level));
        data.set("availableLevels", std::move(levels));
        handled(std::move(data));
        return true;
      }
      pi::agent::ThinkingLevel requested = pi::agent::ThinkingLevel::Off;
      if (!pi::agent::parseThinkingLevel(args, requested)) {
        emitError(id, "prompt", "Invalid thinking level: " + args);
        return true;
      }
      const auto effective = detail::clampThinkingLevel(agent_->model(), requested);
      const auto previous = agent_->thinkingLevel();
      agent_->setThinkingLevel(effective);
      config_.thinkingLevel = effective;
      if (effective != previous) {
        if (sessionActive_) {
          persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(effective)));
        }
        emitThinkingLevelChanged(effective, previous);
      }
      data.set("thinkingLevel", pi::agent::toString(effective));
      handled(std::move(data));
      return true;
    }
    if (name == "export") {
      std::string format;
      std::string outputPath;
      std::istringstream tokens(args);
      std::string token;
      while (tokens >> token) {
        if (format.empty() && outputPath.empty()) {
          std::string lower = token;
          std::transform(lower.begin(), lower.end(), lower.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
          if (lower == "html" || lower == "md" || lower == "markdown" || lower == "jsonl") {
            format = lower;
          } else {
            outputPath = token;
          }
        } else {
          if (!outputPath.empty()) outputPath += " ";
          outputPath += token;
        }
      }
      Json data = Json::object();
      std::string exportError;
      if (!exportCurrentSession(format, outputPath, &data, &exportError)) {
        emitError(id, "prompt", exportError);
        return true;
      }
      handled(std::move(data));
      return true;
    }
    if (name == "mcp") {
      Json data = mcp_ ? mcp_->statusJson() : Json::object();
      if (!data.isObject()) data = Json::object();
      if (!data.has("servers")) data.set("servers", Json::array());
      if (!data.has("serverCount")) data.set("serverCount", static_cast<int64_t>(0));
      if (!data.has("toolCount")) data.set("toolCount", static_cast<int64_t>(0));
      handled(std::move(data));
      return true;
    }
    if (name == "settings") {
      handled(settingsSummary());
      return true;
    }
    if (name == "login") {
      emitError(id, "prompt",
                "Interactive login is available from the CLI: pi-cpp auth login <provider>");
      return true;
    }
    if (name == "share") {
      std::istringstream tokens(args);
      std::string token;
      bool gist = false;
      std::string outputPath;
      bool badUsage = false;
      while (tokens >> token) {
        if (token == "--gist") {
          gist = true;
        } else if (token == "--output" || token == "-o") {
          if (!(tokens >> token) || token.empty()) {
            badUsage = true;
            break;
          }
          outputPath = token;
        } else if (!token.empty() && token[0] == '-') {
          badUsage = true;
        } else {
          badUsage = true;
        }
      }
      if (badUsage) {
        emitError(id, "prompt", "Usage: /share [--gist] [--output <file>]");
        return true;
      }
      Json data = Json::object();
      std::string shareError;
      if (!shareCurrentSession(gist, outputPath, config_.sessionShareDestination, &data,
                               &shareError)) {
        emitError(id, "prompt", shareError.empty() ? "Failed to share session" : shareError);
        return true;
      }
      handled(std::move(data));
      return true;
    }
    if (name == "bug") {
      std::istringstream tokens(args);
      std::string token;
      bool jsonOutput = false;
      std::string outputPath;
      std::string hint;
      bool badUsage = false;
      while (tokens >> token) {
        if (token == "--json") {
          jsonOutput = true;
        } else if (token == "--output" || token == "-o") {
          if (!(tokens >> token) || token.empty()) {
            badUsage = true;
            break;
          }
          outputPath = token;
        } else if (!token.empty() && token[0] == '-') {
          badUsage = true;
        } else {
          if (!hint.empty()) hint += " ";
          hint += token;
        }
      }
      if (badUsage) {
        emitError(id, "prompt", "Usage: /bug [message] [--json] [--output <file>]");
        return true;
      }
      if (outputPath.empty()) {
        const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        outputPath = "pi-cpp-bug-report-" + std::to_string(stamp) +
                     (jsonOutput ? ".json" : ".md");
      }
      detail::BugReportResult result = detail::buildBugReport(
          hint, config_.cwd, config_.agentDir, outputPath, jsonOutput);
      if (!result.ok) {
        emitError(id, "prompt",
                  result.error.empty() ? "Failed to create bug report" : result.error);
        return true;
      }
      Json data = Json::object();
      data.set("path", result.path);
      data.set("format", jsonOutput ? "json" : "markdown");
      data.set("bytes", static_cast<int64_t>(result.content.size()));
      handled(std::move(data));
      return true;
    }
    if (name == "trust") {
      if (!args.empty()) {
        emitError(id, "prompt", "Usage: /trust");
        return true;
      }
      Json data = Json::object();
      std::string trustError;
      if (!buildTrustStatusJson(&data, &trustError)) {
        emitError(id, "prompt",
                  trustError.empty() ? "Failed to read project trust status" : trustError);
        return true;
      }
      handled(std::move(data));
      return true;
    }
    if (name == "copy") {
      const std::string text = lastAssistantText();
      if (text.empty()) {
        emitError(id, "prompt", "No assistant message to copy");
        return true;
      }
      Json data = Json::object();
      data.set("text", text);
      handled(std::move(data));
      return true;
    }
    if (name == "logout") {
      if (args.empty()) {
        emitError(id, "prompt", "Usage: /logout <provider>");
        return true;
      }
      const std::string provider = trimAscii(args);
      AuthStore store(config_.authWritePath, config_.authFallbackPath);
      AuthStore writeOnly(config_.authWritePath);
      std::optional<Json> entry;
      std::string authError;
      if (!writeOnly.readCredential(provider, &entry, &authError)) {
        emitError(id, "prompt", "Could not read stored credentials: " + authError);
        return true;
      }
      if (!entry.has_value()) {
        std::optional<Json> fallbackEntry;
        store.readCredential(provider, &fallbackEntry, &authError);
        if (fallbackEntry.has_value()) {
          emitError(id, "prompt",
                    "Stored credentials for \"" + provider + "\" are in " +
                        std::string(config_.authFallbackPath) +
                        " (read-only fallback). Pass --agent-dir to manage them.");
          return true;
        }
        Json data = Json::object();
        data.set("provider", provider);
        data.set("removed", false);
        data.set("message", "No stored credentials for " + provider);
        handled(std::move(data));
        return true;
      }
      if (!writeOnly.removeCredential(provider, &authError)) {
        emitError(id, "prompt", "Failed to remove credentials: " + authError);
        return true;
      }
      Json data = Json::object();
      data.set("provider", provider);
      data.set("removed", true);
      data.set("message", "Removed stored credentials for " + provider);
      handled(std::move(data));
      return true;
    }
    if (name == "status") {
      Json data = Json::object();
      if (config_.hasModel || !agent_->model().id.empty()) {
        data.set("model", detail::modelToJson(agent_->model()));
      }
      data.set("thinkingLevel", pi::agent::toString(agent_->thinkingLevel()));
      data.set("sessionId", session_ ? session_->sessionId() : config_.sessionId);
      if (sessionActive_ && !sessionFile_.empty()) data.set("sessionFile", sessionFile_);
      const std::string currentName = currentSessionName();
      if (!currentName.empty()) data.set("sessionName", currentName);
      data.set("messageCount",
               static_cast<int64_t>(agent_->messageCount() + (systemMessageInTranscript_ ? 1 : 0)));
      data.set("isStreaming", agent_->isStreaming());
      double cost = 0.0;
      for (const auto& message : agent_->messages()) {
        if (message.role != AgentMessage::Role::Assistant || !message.assistant) continue;
        if (const auto* costValue = message.assistant->usage.cost.total > 0
                                        ? &message.assistant->usage.cost
                                        : nullptr) {
          cost += costValue->total;
        }
      }
      data.set("cost", cost);
      handled(std::move(data));
      return true;
    }
    return false;
  }

  // Starts a run on its worker thread. The caller has already sealed the
  // initial steering poll on the command thread (or is an extension command
  // worker that starts its own run) and the thread is launched synchronously,
  // so waiting for `runReady` below never depends on the command loop
  // returning first.
  void startRunThread(const pi::agent::AgentMessage& message,
                      const pi::agent::Agent::InitialQueued& initialQueued) {
    runThread_ = std::thread([this, message, initialQueued]() {
      // The first attempt uses the steering poll that was sealed before the
      // run started; a retry re-polls, like upstream's fresh run.
      bool firstAttempt = true;
      RunResult result = runAgentPromptWithRetry([&]() {
        if (firstAttempt) {
          firstAttempt = false;
          return agent_->prompt(message, initialQueued);
        }
        return agent_->prompt(message);
      });
      const bool aborted = result.stopReason == pi::ai::StopReason::Aborted;
      if (!aborted) {
        try {
          maybeAutoCompact();
        } catch (const std::exception& error) {
          std::cerr << "pi-cpp: auto-compaction failed: " << error.what() << "\n";
          emitCompactionFailure("threshold", error.what());
        }
      }
      // pi marks the session idle before emitting agent_settled, so clients may
      // start the next prompt/compact from the settled handler.
      finishRun();
      emitAgentSettled(aborted);
      resolveRunReady();
    });
  }

  void handlePrompt(const std::optional<Json>& id, const Json& command,
                    std::shared_ptr<std::promise<void>> startedSignal = nullptr) {
    auto signalStarted = [&]() {
      if (!startedSignal) return;
      try {
        startedSignal->set_value();
      } catch (...) {
      }
      startedSignal.reset();
    };
    struct StartSignalGuard {
      std::function<void()> signal;
      ~StartSignalGuard() { signal(); }
    } startSignalGuard{signalStarted};

    // A cross-thread prompt (an extension bridge such as ctx.sendUserMessage)
    // still prepares its hooks on the calling thread (the extension runtime
    // may need re-entrant host access), but its steering poll and run start are
    // handed to the command loop. The prep barrier keeps queued RPC commands
    // out until that start is sealed, even while hooks run.
    struct PrepBarrierGuard {
      RpcServer* self = nullptr;
      ~PrepBarrierGuard() {
        if (!self) return;
        {
          std::lock_guard<std::mutex> lock(self->loopMutex_);
          --self->pendingPromptPrepCount_;
        }
        self->loopCv_.notify_all();
      }
    };
    std::unique_ptr<PrepBarrierGuard> prepBarrier;
    if (!onCommandThread()) {
      {
        std::lock_guard<std::mutex> lock(loopMutex_);
        ++pendingPromptPrepCount_;
      }
      loopCv_.notify_all();
      prepBarrier = std::make_unique<PrepBarrierGuard>();
      prepBarrier->self = this;
    }

    std::string text;
    try {
      std::string rawInput = requireMessageText(command);
      if (handleBuiltinSlashPrompt(id, rawInput)) {
        return;
      }
      if (pluginHost_ && !rawInput.empty() && rawInput[0] == '/') {
        const size_t spaceIndex = rawInput.find(' ');
        const std::string commandName =
            spaceIndex == std::string::npos ? rawInput.substr(1)
                                            : rawInput.substr(1, spaceIndex - 1);
        if (pluginHost_ && pluginHost_->hasCommand(commandName)) {
          const std::string args =
              spaceIndex == std::string::npos ? std::string() : rawInput.substr(spaceIndex + 1);
          if (!onCommandThread()) {
            auto commandCopy = command;
            auto signal = std::make_shared<std::promise<void>>();
            std::future<void> future = signal->get_future();
            postLoopTask([this, id, commandName, args, rawInput, signal]() {
              try {
                handleExtensionCommandPrompt(id, commandName, args, rawInput);
              } catch (const std::exception& error) {
                std::cerr << "pi-cpp: plugin command start failed: " << error.what()
                          << "\n";
              }
              try {
                signal->set_value();
              } catch (...) {
              }
            });
            while (future.wait_for(std::chrono::milliseconds(20)) !=
                   std::future_status::ready) {
              if (loopStopping_.load()) return;
            }
            return;
          }
          handleExtensionCommandPrompt(id, commandName, args, rawInput);
          return;
        }
      }
      if (pluginHost_) {
        Json inputEvent = Json::object();
        inputEvent.set("type", "input");
        inputEvent.set("text", rawInput);
        inputEvent.set("source", "rpc");
        Json hookResult = pluginHost_->runHook("input", inputEvent);
        if (hookResult.isObject()) {
          const std::string action = hookResult.stringOr("action");
          if (action == "handled") {
            Json data = Json::object();
            data.set("disposition", "handled");
            emitSuccess(id, "prompt", &data);
            return;
          }
          if (action == "transform") {
            const Json* transformed = hookResult.find("text");
            if (transformed && transformed->isString()) rawInput = transformed->asString();
          }
        }
      }
      text = expandInput(rawInput);
      auto images = parseImages(command);
      bool busy = [&]() {
        std::lock_guard<std::mutex> lock(runMutex_);
        return running_ || agent_->isStreaming();
      }();
      std::string behavior;
      if (const Json* value = command.find("streamingBehavior"); value && value->isString()) {
        behavior = value->asString();
      }
      if (!busy) {
        std::lock_guard<std::mutex> loopLock(loopMutex_);
        busy = !pendingPromptRuns_.empty();
      }
      if (busy) {
        if (behavior == "steer") {
          agent_->steer(makeUserMessage(text, std::move(images)));
          recordPromptHistory(text);
          Json data = Json::object();
          data.set("disposition", "queued");
          emitSuccess(id, "prompt", &data);
          return;
        }
        if (behavior == "followUp") {
          agent_->followUp(makeUserMessage(text, std::move(images)));
          recordPromptHistory(text);
          Json data = Json::object();
          data.set("disposition", "queued");
          emitSuccess(id, "prompt", &data);
          return;
        }
        emitError(id, "prompt",
                  "Agent is already processing. Specify streamingBehavior ('steer' or "
                  "'followUp') to queue the message.");
        return;
      }
      if (!validatePromptReady(id)) return;

      syncMcpTools();
      pendingSystemPromptOverride_.clear();
      runBeforeAgentStartHook(text);
      recordPromptHistory(text);
      AgentMessage message = makeUserMessage(text, std::move(images));

      if (!onCommandThread()) {
        auto signal = std::make_shared<std::promise<void>>();
        std::future<void> future = signal->get_future();
        postLoopTask([this, id, message = std::move(message), signal]() mutable {
          ScopedOutputSuppress suppress;
          try {
            startPromptRun(id, std::move(message), signal);
          } catch (const std::exception& error) {
            resolveRunReady();
            try {
              signal->set_value();
            } catch (...) {
            }
            emitError(id, "prompt", error.what());
          }
        });
        while (future.wait_for(std::chrono::milliseconds(20)) !=
               std::future_status::ready) {
          if (loopStopping_.load()) return;
        }
        return;
      }

      startPromptRun(id, std::move(message), startedSignal);
    } catch (const std::exception& error) {
      resolveRunReady();
      emitError(id, "prompt", error.what());
    }
  }

  void startPromptRun(const std::optional<Json>& id, AgentMessage message,
                      std::shared_ptr<std::promise<void>> startedSignal = nullptr) {
    // Upstream starts session.prompt() without blocking command handling: the
    // prompt yields while preflight runs, so commands from the same stdin batch
    // (steer, abort, switch_session, ...) are handled before the run starts.
    // Enqueue the run start behind already-readable input lines to reproduce
    // that ordering on the command loop. `sessionGeneration_` invalidates the
    // pending run if a session replacement happens first.
    {
      std::lock_guard<std::mutex> lock(loopMutex_);
      pendingPromptRuns_.push_back(PendingPromptRun{id, std::move(message), sessionGeneration_});
    }
    loopCv_.notify_all();
    if (startedSignal) {
      try {
        startedSignal->set_value();
      } catch (...) {
      }
    }
  }

  void executePendingPromptRun(PendingPromptRun pending) {
    if (pending.sessionGeneration != sessionGeneration_) {
      Json data = Json::object();
      data.set("disposition", "started");
      emitSuccess(pending.id, "prompt", &data);
      return;
    }
    if (runThread_.joinable()) runThread_.join();
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      running_ = true;
    }
    // Seal the initial steering poll on the command thread when the run starts.
    // Input lines from the same batch have been handled first, matching
    // upstream's preflight yield before the run's initial steering poll.
    const pi::agent::Agent::InitialQueued initialQueued = agent_->takeInitialSteering();
    Json data = Json::object();
    data.set("disposition", "started");
    emitSuccess(pending.id, "prompt", &data);
    startRunThread(pending.message, initialQueued);
  }

  void handleExtensionCommandPrompt(const std::optional<Json>& id,
                                    const std::string& commandName, const std::string& args,
                                    const std::string& rawInput) {
    auto cancel = std::make_shared<CancelToken>();
    {
      std::lock_guard<std::mutex> lock(commandMutex_);
      commandCancels_.push_back(cancel);
      ++activeCommands_;
    }
    // Extension commands execute on a worker thread while the command loop
    // stays live (so extension UI responses can be delivered). Commands that
    // arrive meanwhile wait behind this barrier so a {prompt} result can seal
    // its initial steering poll before the next RPC command is processed.
    extensionBarrierActive_ = true;
    try {
      std::thread([this, id, commandName, args, rawInput, cancel]() {
      bool responseEmitted = false;
      bool promptScheduled = false;
      try {
        Json context = Json::object();
        context.set("cwd", config_.cwd);
        context.set("sessionId", config_.sessionId);
        Json result;
        if (pluginHost_ && pluginHost_->hasCommand(commandName)) {
          result = pluginHost_->executeCommand(commandName, args, rawInput, context,
                                                 cancel.get());
        }
        std::string promptText;
        if (result.isString()) {
          promptText = result.asString();
        } else if (result.isObject()) {
          if (const Json* prompt = result.find("prompt"); prompt && prompt->isString()) {
            promptText = prompt->asString();
          } else if (result.stringOr("action") == "prompt") {
            const Json* text = result.find("text");
            if (text && text->isString()) promptText = text->asString();
          }
          if (const Json* error = result.find("error"); error && error->isString()) {
            throw std::runtime_error(error->asString());
          }
        }
        Json data = Json::object();
        data.set("disposition", "handled");
        emitSuccess(id, "prompt", &data);
        responseEmitted = true;
        if (!promptText.empty()) {
          promptScheduled = true;
          // Hand the run start back to the command loop. The loop seals the
          // initial steering poll there before it handles any queued command,
          // matching the normal prompt path and upstream's microtask ordering.
          postLoopTask([this, promptText]() mutable {
            try {
              syncMcpTools();
              recordPromptHistory(promptText);
              AgentMessage message = makeUserMessage(promptText, {});
              bool busy = false;
              {
                std::lock_guard<std::mutex> lock(runMutex_);
                busy = running_ || agent_->isStreaming();
              }
              if (busy) {
                agent_->followUp(message);
              } else {
                if (runThread_.joinable()) runThread_.join();
                {
                  std::lock_guard<std::mutex> lock(runMutex_);
                  running_ = true;
                }
                const pi::agent::Agent::InitialQueued initialQueued =
                    agent_->takeInitialSteering();
                armRunReady();
                startRunThread(message, initialQueued);
                awaitRunReady();
              }
            } catch (const std::exception& error) {
              resolveRunReady();
              std::cerr << "pi-cpp: plugin command failed: " << error.what() << "\n";
            }
            extensionBarrierActive_ = false;
          });
        }
      } catch (const std::exception& error) {
        if (!responseEmitted) {
          emitError(id, "prompt", error.what());
        } else {
          std::cerr << "pi-cpp: plugin command failed: " << error.what() << "\n";
        }
      }
      if (!promptScheduled) {
        postLoopTask([this]() { extensionBarrierActive_ = false; });
      }
      {
        std::lock_guard<std::mutex> lock(commandMutex_);
        for (auto it = commandCancels_.begin(); it != commandCancels_.end(); ++it) {
          if (it->get() == cancel.get()) {
            commandCancels_.erase(it);
            break;
          }
        }
        --activeCommands_;
      }
      commandCv_.notify_all();
      }).detach();
    } catch (...) {
      extensionBarrierActive_ = false;
      {
        std::lock_guard<std::mutex> lock(commandMutex_);
        for (auto it = commandCancels_.begin(); it != commandCancels_.end(); ++it) {
          if (it->get() == cancel.get()) {
            commandCancels_.erase(it);
            break;
          }
        }
        --activeCommands_;
      }
      commandCv_.notify_all();
      throw;
    }
  }

  void handleQueue(const std::optional<Json>& id, const Json& command,
                   const std::string& commandName) {
    try {
      const std::string text = expandInput(requireMessageText(command));
      auto images = parseImages(command);
      AgentMessage message = makeUserMessage(text, std::move(images));
      if (commandName == "steer") {
        agent_->steer(message);
      } else {
        agent_->followUp(message);
      }
      recordPromptHistory(text);
      Json data = Json::object();
      data.set("disposition", "queued");
      emitSuccess(id, commandName, &data);
    } catch (const std::exception& error) {
      emitError(id, commandName, error.what());
    }
  }

  void handleAbortRetry(const std::optional<Json>& id) {
    retryCancelRequested_.store(true);
    retryCv_.notify_all();
    emitSuccess(id, "abort_retry");
  }

  void handleAbort(const std::optional<Json>& id) {
    bool waitForRun = false;
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      waitForRun = running_;
    }
    // Upstream `session.abort()` is a no-op when no run is active: a prompt
    // still waiting in preflight can start afterwards and is not cancelled.
    // Once a run is active, abort cancels it and waits for settlement.
    if (waitForRun) {
      fullAbortRequested_.store(true);
      retryCancelRequested_.store(true);
      retryCv_.notify_all();
      requestActiveAbort();
      std::unique_lock<std::mutex> lock(runMutex_);
      runCv_.wait(lock, [this]() { return !running_; });
    }
    if (compactThread_.joinable()) {
      if (compacting_.load()) {
        fullAbortRequested_.store(true);
        retryCancelRequested_.store(true);
        retryCv_.notify_all();
      }
      compactThread_.join();
    }
    if (runThread_.joinable()) runThread_.join();
    emitSuccess(id, "abort");
  }

  void handleSetSteeringMode(const std::optional<Json>& id, const Json& command) {
    const Json* modeValue = command.find("mode");
    if (!modeValue || !modeValue->isString()) {
      emitError(id, "set_steering_mode", "Invalid arguments: 'mode' must be a string");
      return;
    }
    const std::string mode = modeValue->asString();
    if (mode == "all") {
      agent_->setSteeringMode(QueueMode::All);
    } else if (mode == "one-at-a-time") {
      agent_->setSteeringMode(QueueMode::OneAtATime);
    } else {
      emitError(id, "set_steering_mode", "Invalid steering mode: " + mode);
      return;
    }
    config_.steeringMode = agent_->steeringMode();
    emitSuccess(id, "set_steering_mode");
  }

  void handleSetModel(const std::optional<Json>& id, const Json& command) {
    const Json* providerValue = command.find("provider");
    const Json* modelValue = command.find("modelId");
    if (!providerValue || !providerValue->isString() || !modelValue || !modelValue->isString()) {
      emitError(id, "set_model", "Invalid arguments: provider and modelId must be strings");
      return;
    }
    const std::string providerId = providerValue->asString();
    const std::string modelId = modelValue->asString();
    std::string modelError;
    if (!setModelInternal(providerId, modelId, &modelError)) {
      emitError(id, "set_model", modelError);
      return;
    }
    Json data = detail::modelToJson(agent_->model());
    emitSuccess(id, "set_model", &data);
  }

  void applyLoadedContext(const pi::session::SessionContext& ctx) {
    agent_->setMessages(ctx.messages);
    if (!ctx.systemPrompt.empty()) agent_->setSystemPrompt(ctx.systemPrompt);
    const auto previousModel = agent_->model();
    if (ctx.provider && ctx.modelId) {
      const pi::ai::ProviderConfig* provider = config_.registry.findProvider(*ctx.provider);
      const pi::ai::Model* model = config_.registry.findModel(*ctx.provider, *ctx.modelId);
      if (provider && model) {
        agent_->setModel(*provider, *model);
        config_.provider = *provider;
        config_.model = *model;
        config_.hasModel = true;
        emitModelSelectEvent(*model, previousModel, "restore");
      }
    }
    const auto previousLevel = agent_->thinkingLevel();
    if (ctx.thinkingLevel) {
      pi::agent::ThinkingLevel level = pi::agent::ThinkingLevel::Off;
      if (pi::agent::parseThinkingLevel(*ctx.thinkingLevel, level)) {
        agent_->setThinkingLevel(level);
        config_.thinkingLevel = level;
        emitThinkingSelectEvent(level, previousLevel);
      }
    }
  }

  // Import a session JSONL into the store (shared logic with `pi-cpp import`).
  // The TUI follows up with `switch_session` when the user confirms.
  void handleImportSession(const std::optional<Json>& id, const Json& command) {
    const std::string path = command.stringOr("path");
    if (path.empty()) {
      emitError(id, "import_session", "Invalid arguments: 'path' must be a string");
      return;
    }
    const detail::ImportSessionResult result =
        detail::importSessionFile(path, config_.agentDir, std::string(),
                                  command.stringOr("sessionId"));
    if (!result.ok) {
      emitError(id, "import_session", result.error);
      return;
    }
    Json data = Json::object();
    data.set("id", result.id);
    data.set("path", result.path);
    data.set("cwd", result.cwd);
    data.set("timestamp", result.timestamp);
    data.set("entries", result.entries);
    emitSuccess(id, "import_session", &data);
  }

  void handleSwitchSession(const std::optional<Json>& id, const Json& command) {
    const Json* pathValue = command.find("sessionPath");
    if (!pathValue || !pathValue->isString()) {
      emitError(id, "switch_session", "Invalid arguments: 'sessionPath' must be a string");
      return;
    }
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      if (running_ || agent_->isStreaming()) {
        emitError(id, "switch_session", "Cannot switch session while agent is processing");
        return;
      }
    }
    const std::string path = pathValue->asString();
    {
      Json event = Json::object();
      event.set("type", "session_before_switch");
      event.set("reason", "resume");
      event.set("targetSessionFile", path);
      const Json result = runSessionBeforeHook("session_before_switch", event);
      if (result.isObject() && result.boolOr("cancel", false)) {
        Json data = Json::object();
        data.set("cancelled", true);
        emitSuccess(id, "switch_session", &data);
        return;
      }
    }
    pi::session::SessionStore loaded;
    std::string error;
    std::error_code pathEc;
    const bool exists = std::filesystem::exists(path, pathEc) && !pathEc;
    if (!exists) {
      // pi treats a nonexistent --session/switch_session path as a fresh session
      // that will be persisted at that explicit path on the first append.
      loaded = pi::session::SessionStore::create(config_.cwd);
    } else {
      const auto size = std::filesystem::file_size(path, pathEc);
      if (pathEc) {
        emitError(id, "switch_session", "Failed to load session: " + pathEc.message());
        return;
      }
      if (size == 0) {
        loaded = pi::session::SessionStore::create(config_.cwd);
        if (!loaded.writeHeaderToFile(path, &error)) {
          emitError(id, "switch_session", "Failed to load session: " + error);
          return;
        }
      } else if (!pi::session::SessionStore::loadFromFile(path, loaded, &error)) {
        emitError(id, "switch_session", "Failed to load session: " + error);
        return;
      }
    }
    if (runThread_.joinable()) runThread_.join();
    applySessionReplacement(std::move(loaded), path, "switch");

    Json data = Json::object();
    data.set("cancelled", false);
    emitSuccess(id, "switch_session", &data);
  }


  std::string currentSessionName() const {
    if (session_) {
      const std::string name = session_->sessionName();
      if (!name.empty()) return name;
    }
    return sessionName_;
  }

  bool isBusy() const {
    std::lock_guard<std::mutex> lock(const_cast<std::mutex&>(runMutex_));
    return running_ || agent_->isStreaming();
  }

  void stopActiveRunAndJoin() {
    bool waitForRun = false;
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      waitForRun = running_;
    }
    retryCancelRequested_.store(true);
    retryCv_.notify_all();
    if (waitForRun) {
      requestActiveAbort();
      std::unique_lock<std::mutex> lock(runMutex_);
      runCv_.wait(lock, [this]() { return !running_; });
    }
    if (runThread_.joinable()) runThread_.join();
  }

  void handleClearQueue(const std::optional<Json>& id) {
    // One atomic operation: the returned snapshot is exactly what was dropped.
    const pi::agent::Agent::QueueSnapshot snapshot = agent_->clearQueue();
    Json data = Json::object();
    Json steeringJson = Json::array();
    for (const auto& item : snapshot.steering) steeringJson.push(item);
    Json followUpJson = Json::array();
    for (const auto& item : snapshot.followUp) followUpJson.push(item);
    data.set("steering", std::move(steeringJson));
    data.set("followUp", std::move(followUpJson));
    emitSuccess(id, "clear_queue", &data);
  }

  void emitModelSelectEvent(const pi::ai::Model& model, const pi::ai::Model& previous,
                            const std::string& source) {
    // Pi-agent parity: model_select carries full model objects and the selection
    // source ("set" | "cycle" | "restore"); equal selections are not emitted.
    if (previous.id == model.id && previous.provider == model.provider) return;
    Json payload = Json::object();
    payload.set("model", detail::modelToJson(model));
    if (!previous.id.empty() || !previous.provider.empty()) {
      payload.set("previousModel", detail::modelToJson(previous));
    }
    payload.set("source", source);
    emitExtensionEvent("model_select", payload);
  }

  void emitThinkingSelectEvent(pi::agent::ThinkingLevel level,
                               pi::agent::ThinkingLevel previous) {
    if (level == previous) return;
    Json payload = Json::object();
    payload.set("level", pi::agent::toString(level));
    payload.set("previousLevel", pi::agent::toString(previous));
    emitExtensionEvent("thinking_level_select", payload);
  }

  bool setModelInternal(const std::string& providerId, const std::string& modelId,
                        std::string* error, const std::string& source = "set") {
    const pi::ai::ProviderConfig* provider = config_.registry.findProvider(providerId);
    const pi::ai::Model* model = config_.registry.findModel(providerId, modelId);
    if (!provider || !model) {
      if (error) *error = "Model not found: " + providerId + "/" + modelId;
      return false;
    }
    const auto previousModel = agent_->model();
    agent_->setModel(*provider, *model);
    config_.provider = *provider;
    config_.model = *model;
    config_.hasModel = true;
    if (previousModel.id != model->id || previousModel.provider != provider->id) {
      Json payload = Json::object();
      payload.set("provider", providerId);
      payload.set("model", modelId);
      payload.set("previousProvider", previousModel.provider);
      payload.set("previousModel", previousModel.id);
      emitExtensionEvent("model_changed", payload);
    }
    emitModelSelectEvent(*model, previousModel, source);
    if (sessionActive_) {
      persistEntry(session_->appendModelChange(providerId, modelId));
    }
    const auto previousLevel = agent_->thinkingLevel();
    const auto level = detail::clampThinkingLevel(*model, previousLevel);
    if (level != previousLevel) {
      agent_->setThinkingLevel(level);
      config_.thinkingLevel = level;
      if (sessionActive_) {
        persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(level)));
      }
      emitThinkingLevelChanged(level, previousLevel);
    }
    refreshPluginSnapshot();
    return true;
  }

  void emitThinkingLevelChanged(pi::agent::ThinkingLevel level,
                                pi::agent::ThinkingLevel previous) {
    Json event = Json::object();
    event.set("type", "thinking_level_changed");
    event.set("level", pi::agent::toString(level));
    emitLine(event);
    Json payload = Json::object();
    payload.set("level", pi::agent::toString(level));
    emitExtensionEvent("thinking_level_changed", payload);
    emitThinkingSelectEvent(level, previous);
  }

  void handleCycleModel(const std::optional<Json>& id, bool backward = false) {
    auto models = detail::availableModels(config_);
    if (models.size() <= 1) {
      emitSuccess(id, "cycle_model", nullptr);
      return;
    }
    const auto current = agent_->model();
    auto isCurrent = [&](const pi::ai::Model* model) {
      return model && model->id == current.id && model->provider == current.provider;
    };
    size_t index = models.size();
    for (size_t i = 0; i < models.size(); ++i) {
      if (isCurrent(models[i])) {
        index = i;
        break;
      }
    }
    size_t next = index == models.size()
                      ? 0
                      : (backward ? (index + models.size() - 1) % models.size()
                                  : (index + 1) % models.size());
    const pi::ai::Model* selected = models[next];
    std::string error;
    if (!setModelInternal(selected->provider, selected->id, &error, "cycle")) {
      emitError(id, "cycle_model", error);
      return;
    }
    Json data = Json::object();
    data.set("model", detail::modelToJson(agent_->model()));
    data.set("thinkingLevel", pi::agent::toString(agent_->thinkingLevel()));
    data.set("isScoped", !config_.enabledModels.empty());
    emitSuccess(id, "cycle_model", &data);
  }

  void handleGetAvailableModels(const std::optional<Json>& id) {
    Json models = Json::array();
    for (const auto* model : detail::availableModels(config_)) {
      if (model) models.push(detail::modelToJson(*model));
    }
    Json data = Json::object();
    data.set("models", std::move(models));
    Json enabled = Json::array();
    for (const auto& pattern : config_.enabledModels) enabled.push(pattern);
    data.set("enabledModels", std::move(enabled));
    emitSuccess(id, "get_available_models", &data);
  }

  void handleSetThinkingLevel(const std::optional<Json>& id, const Json& command) {
    const Json* levelValue = command.find("level");
    if (!levelValue || !levelValue->isString()) {
      emitError(id, "set_thinking_level", "Invalid arguments: 'level' must be a string");
      return;
    }
    pi::agent::ThinkingLevel requested = pi::agent::ThinkingLevel::Off;
    if (!pi::agent::parseThinkingLevel(levelValue->asString(), requested)) {
      emitError(id, "set_thinking_level", "Invalid thinking level: " + levelValue->asString());
      return;
    }
    const auto available = detail::availableThinkingLevels(agent_->model());
    pi::agent::ThinkingLevel effective = detail::clampThinkingLevel(agent_->model(), requested);
    (void)available;
    const auto previous = agent_->thinkingLevel();
    agent_->setThinkingLevel(effective);
    config_.thinkingLevel = effective;
    if (effective != previous) {
      if (sessionActive_) {
        persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(effective)));
      }
      emitThinkingLevelChanged(effective, previous);
    }
    emitSuccess(id, "set_thinking_level");
  }

  void handleCycleThinkingLevel(const std::optional<Json>& id) {
    if (!agent_->model().reasoning) {
      emitSuccess(id, "cycle_thinking_level", nullptr);
      return;
    }
    const auto levels = detail::availableThinkingLevels(agent_->model());
    if (levels.empty()) {
      emitSuccess(id, "cycle_thinking_level", nullptr);
      return;
    }
    const auto current = agent_->thinkingLevel();
    size_t index = levels.size();
    for (size_t i = 0; i < levels.size(); ++i) {
      if (levels[i] == current) {
        index = i;
        break;
      }
    }
    const auto next = index == levels.size() ? levels.front() : levels[(index + 1) % levels.size()];
    if (next != current) {
      agent_->setThinkingLevel(next);
      config_.thinkingLevel = next;
      if (sessionActive_) {
        persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(next)));
      }
      emitThinkingLevelChanged(next, current);
    }
    Json data = Json::object();
    data.set("level", pi::agent::toString(next));
    emitSuccess(id, "cycle_thinking_level", &data);
  }

  void handleGetAvailableThinkingLevels(const std::optional<Json>& id) {
    Json levels = Json::array();
    for (const auto level : detail::availableThinkingLevels(agent_->model())) {
      levels.push(pi::agent::toString(level));
    }
    Json data = Json::object();
    data.set("levels", std::move(levels));
    emitSuccess(id, "get_available_thinking_levels", &data);
  }

  void handleSetFollowUpMode(const std::optional<Json>& id, const Json& command) {
    const Json* modeValue = command.find("mode");
    if (!modeValue || !modeValue->isString()) {
      emitError(id, "set_follow_up_mode", "Invalid arguments: 'mode' must be a string");
      return;
    }
    const std::string mode = modeValue->asString();
    if (mode == "all") {
      agent_->setFollowUpMode(QueueMode::All);
    } else if (mode == "one-at-a-time") {
      agent_->setFollowUpMode(QueueMode::OneAtATime);
    } else {
      emitError(id, "set_follow_up_mode", "Invalid follow-up mode: " + mode);
      return;
    }
    config_.followUpMode = agent_->followUpMode();
    emitSuccess(id, "set_follow_up_mode");
  }

  void handleSetAutoCompaction(const std::optional<Json>& id, const Json& command) {
    const Json* enabled = command.find("enabled");
    if (!enabled || !enabled->isBool()) {
      emitError(id, "set_auto_compaction", "Invalid arguments: 'enabled' must be a boolean");
      return;
    }
    config_.compaction.enabled = enabled->asBool();
    emitSuccess(id, "set_auto_compaction");
  }

  void handleSetAutoRetry(const std::optional<Json>& id, const Json& command) {
    const Json* enabled = command.find("enabled");
    if (!enabled || !enabled->isBool()) {
      emitError(id, "set_auto_retry", "Invalid arguments: 'enabled' must be a boolean");
      return;
    }
    config_.autoRetry = enabled->asBool();
    config_.retry.enabled = config_.autoRetry;
    emitSuccess(id, "set_auto_retry");
  }

  static Json mergeSettingsJson(const Json& baseInput, const Json& overlay) {
    Json base = baseInput.isObject() ? baseInput : Json::object();
    if (!overlay.isObject()) return base;
    for (const auto& kv : overlay.asObject()) {
      const Json* existing = base.find(kv.first);
      if (existing && existing->isObject() && kv.second.isObject()) {
        base.set(kv.first, mergeSettingsJson(*existing, kv.second));
      } else {
        base.set(kv.first, kv.second);
      }
    }
    return base;
  }

  bool persistSettingsPatch(const Json& patch, std::string* error) {
    namespace fs = std::filesystem;
    const fs::path dir = !config_.sessionConfigDir.empty()
                             ? fs::path(config_.sessionConfigDir)
                             : fs::path(config_.piCppDir);
    const fs::path path = dir / "settings.json";
    Json current = Json::object();
    std::error_code ec;
    if (fs::is_regular_file(path, ec)) {
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        if (error) *error = "Cannot read " + path.string();
        return false;
      }
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      if (!text.empty()) {
        std::string parseError;
        Json parsed = Json::parse(text, &parseError);
        if (!parseError.empty() || !parsed.isObject()) {
          if (error) *error = "Invalid settings.json: " + (parseError.empty() ? "expected object" : parseError);
          return false;
        }
        current = std::move(parsed);
      }
    }
    Json merged = mergeSettingsJson(current, patch);
    // Legacy `queueMode` migrated to `steeringMode`; never persist both.
    if (merged.has("steeringMode")) merged.erase("queueMode");
    // Legacy `showCacheMissNotices` migrated to notices.*; explicit notice keys win.
    if (const Json* legacy = merged.find("showCacheMissNotices"); legacy && legacy->isBool()) {
      const bool shown = legacy->asBool();
      Json notices = Json::object();
      notices.set("cacheMisses", shown);
      notices.set("cacheWarming", shown);
      notices.set("compactionCosts", shown);
      notices.set("reasoningDrops", shown);
      if (const Json* existing = merged.find("notices"); existing && existing->isObject()) {
        notices = mergeSettingsJson(notices, *existing);
      }
      merged.set("notices", std::move(notices));
      merged.erase("showCacheMissNotices");
    } else if (const Json* legacyNotice = merged.find("showCacheMissNotices"); legacyNotice) {
      merged.erase("showCacheMissNotices");
    }
    fs::create_directories(dir, ec);
    const fs::path temp = path.string() + ".tmp";
    {
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      if (!out) {
        if (error) *error = "Cannot write " + temp.string();
        return false;
      }
      out << merged.dump() << "\n";
      if (!out.good()) {
        if (error) *error = "Cannot write " + temp.string();
        return false;
      }
    }
    fs::rename(temp, path, ec);
    if (ec) {
      std::error_code removeEc;
      fs::remove(path, removeEc);
      fs::rename(temp, path, ec);
    }
    if (ec) {
      if (error) *error = "Cannot replace settings.json: " + ec.message();
      return false;
    }
    return true;
  }

  void handleUpdateSettings(const std::optional<Json>& id, const Json& command) {
    const Json* patch = command.find("patch");
    if (!patch || !patch->isObject()) {
      emitError(id, "update_settings", "Invalid arguments: 'patch' must be an object");
      return;
    }
    auto fail = [&](const std::string& message) {
      emitError(id, "update_settings", message);
    };
    Json effectivePatch = *patch;
    std::vector<std::string> updateDiagnostics;
    auto noteUnsupportedPatch = [&](const std::string& key) {
      const std::string message =
          key + " is not supported by pi-cpp's line-based TUI; configured value is recorded " +
          "but has no effect";
      if (std::find(config_.settingsDiagnostics.begin(), config_.settingsDiagnostics.end(),
                    message) == config_.settingsDiagnostics.end()) {
        config_.settingsDiagnostics.push_back(message);
      }
      if (std::find(updateDiagnostics.begin(), updateDiagnostics.end(), message) ==
          updateDiagnostics.end()) {
        updateDiagnostics.push_back(message);
      }
    };
    auto section = [&](const char* name) -> const Json* {
      const Json* value = patch->find(name);
      if (!value) return nullptr;
      if (!value->isObject()) return nullptr;
      return value;
    };
    if (const Json* value = patch->find("transport"); value) {
      if (!value->isString() || (value->asString() != "auto" && value->asString() != "sse" &&
                                 value->asString() != "websocket" && value->asString() != "websocket-cached")) {
        return fail("Invalid transport setting");
      }
    }
    if (const Json* value = patch->find("steeringMode"); value) {
      if (!value->isString() || (value->asString() != "all" && value->asString() != "one-at-a-time")) {
        return fail("Invalid steeringMode setting");
      }
    }
    if (const Json* value = patch->find("followUpMode"); value) {
      if (!value->isString() || (value->asString() != "all" && value->asString() != "one-at-a-time")) {
        return fail("Invalid followUpMode setting");
      }
    }
    if (const Json* value = patch->find("doubleEscapeAction"); value) {
      if (!value->isString() ||
          (value->asString() != "fork" && value->asString() != "tree" &&
           value->asString() != "none")) {
        return fail("Invalid doubleEscapeAction setting");
      }
    }
    if (const Json* value = patch->find("treeFilterMode"); value) {
      if (!value->isString() ||
          (value->asString() != "default" && value->asString() != "no-tools" &&
           value->asString() != "user-only" && value->asString() != "labeled-only" &&
           value->asString() != "all")) {
        return fail("Invalid treeFilterMode setting");
      }
    }
    if (const Json* value = patch->find("sessionShareDestination"); value) {
      if (!value->isString() ||
          (value->asString() != "auto" && value->asString() != "gist" &&
           value->asString() != "radius")) {
        return fail("Invalid sessionShareDestination setting");
      }
    }
    if (const Json* warnings = patch->find("warnings"); warnings) {
      if (!warnings->isObject()) return fail("Invalid warnings setting");
      for (const auto& kv : warnings->asObject()) {
        if (!kv.second.isBool()) return fail("Invalid warnings setting");
      }
    }
    if (const Json* queueMode = patch->find("queueMode"); queueMode) {
      if (!queueMode->isString() ||
          (queueMode->asString() != "all" && queueMode->asString() != "one-at-a-time")) {
        return fail("Invalid queueMode setting");
      }
      const Json* steeringValue = patch->find("steeringMode");
      if (steeringValue && steeringValue->isString()) {
        updateDiagnostics.push_back(
            "queueMode is deprecated; ignoring because steeringMode is also set");
      } else {
        effectivePatch.set("steeringMode", queueMode->asString());
        updateDiagnostics.push_back("queueMode is deprecated; migrated to steeringMode=\"" +
                                    queueMode->asString() + "\"");
      }
      effectivePatch.erase("queueMode");
    }
    auto validNonNegInt = [](const Json* value) {
      if (!value || !value->isNumber()) return false;
      const double number = value->asDouble();
      return number >= 0 && number == static_cast<double>(static_cast<int64_t>(number));
    };
    if (const Json* value = patch->find("shellPath"); value && !value->isString()) {
      return fail("Invalid shellPath setting");
    }
    if (const Json* value = patch->find("shellCommandPrefix"); value && !value->isString()) {
      return fail("Invalid shellCommandPrefix setting");
    }
    if (const Json* value = patch->find("hideThinkingBlock"); value && !value->isBool()) {
      return fail("Invalid hideThinkingBlock setting");
    }
    if (const Json* value = patch->find("enableSkillCommands"); value && !value->isBool()) {
      return fail("Invalid enableSkillCommands setting");
    }
    if (const Json* value = patch->find("externalEditor"); value && !value->isString()) {
      return fail("Invalid externalEditor setting");
    }
    if (const Json* value = patch->find("enabledModels")) {
      if (!value->isArray()) return fail("Invalid enabledModels setting");
      for (const auto& item : value->asArray()) {
        if (!item.isString()) return fail("Invalid enabledModels setting");
      }
    }
    if (const Json* value = patch->find("httpProxy"); value && !value->isString()) {
      return fail("Invalid httpProxy setting");
    }
    if (const Json* value = patch->find("httpIdleTimeoutMs"); value) {
      const bool disabled = value->isString() && value->asString() == "disabled";
      if (!disabled && (!validNonNegInt(value))) return fail("Invalid httpIdleTimeoutMs setting");
    }
    if (const Json* value = patch->find("websocketConnectTimeoutMs");
        value && (!validNonNegInt(value) || value->asDouble() <= 0)) {
      return fail("Invalid websocketConnectTimeoutMs setting");
    }
    if (const Json* codemode = patch->find("codemode"); codemode) {
      if (!codemode->isObject()) return fail("Invalid codemode setting");
      if (const Json* mode = codemode->find("mode");
          mode && (!mode->isString() || (mode->asString() != "on" && mode->asString() != "only"))) {
        return fail("Invalid codemode.mode setting");
      }
      if (const Json* budget = codemode->find("inlineBudget"); budget && !validNonNegInt(budget)) {
        return fail("Invalid codemode.inlineBudget setting");
      }
      if (const Json* timeout = codemode->find("timeoutMs");
          timeout && (!validNonNegInt(timeout) || timeout->asDouble() < 100 ||
                      timeout->asDouble() > 600000)) {
        return fail("Invalid codemode.timeoutMs setting");
      }
      if (const Json* memory = codemode->find("memoryLimitMb");
          memory && (!validNonNegInt(memory) || memory->asDouble() < 16 ||
                     memory->asDouble() > 2048)) {
        return fail("Invalid codemode.memoryLimitMb setting");
      }
    }
    if (const Json* compaction = patch->find("compaction"); compaction) {
      if (!compaction->isObject()) return fail("Invalid compaction setting");
      if (const Json* enabled = compaction->find("enabled"); enabled && !enabled->isBool()) {
        return fail("Invalid compaction.enabled setting");
      }
      if (const Json* reserve = compaction->find("reserveTokens");
          reserve && !validNonNegInt(reserve)) {
        return fail("Invalid compaction.reserveTokens setting");
      }
      if (const Json* keep = compaction->find("keepRecentTokens");
          keep && !validNonNegInt(keep)) {
        return fail("Invalid compaction.keepRecentTokens setting");
      }
      if (const Json* overrides = compaction->find("modelOverrides"); overrides) {
        if (!overrides->isObject()) return fail("Invalid compaction.modelOverrides setting");
        for (const auto& kv : overrides->asObject()) {
          if (!kv.second.isObject()) return fail("Invalid compaction.modelOverrides entry");
          if (const Json* reserve = kv.second.find("reserveTokens");
              reserve && !validNonNegInt(reserve)) {
            return fail("Invalid compaction.modelOverrides.reserveTokens setting");
          }
          if (const Json* keep = kv.second.find("keepRecentTokens");
              keep && !validNonNegInt(keep)) {
            return fail("Invalid compaction.modelOverrides.keepRecentTokens setting");
          }
        }
      }
    }
    if (const Json* value = patch->find("collapseChangelog"); value && !value->isBool()) {
      return fail("Invalid collapseChangelog setting");
    }
    if (const Json* value = patch->find("lastChangelogVersion");
        value && !value->isString()) {
      return fail("Invalid lastChangelogVersion setting");
    }
    if (const Json* value = patch->find("radiusIntroShown"); value && !value->isBool()) {
      return fail("Invalid radiusIntroShown setting");
    }
    if (const Json* value = patch->find("extensionChangelogVersions"); value) {
      if (!value->isObject()) return fail("Invalid extensionChangelogVersions setting");
      for (const auto& kv : value->asObject()) {
        if (!kv.second.isString()) return fail("Invalid extensionChangelogVersions setting");
      }
    }
    if (const Json* value = patch->find("cacheWarming"); value) {
      if (!value->isString() || (value->asString() != "off" &&
                                 value->asString() != "streaming" &&
                                 value->asString() != "idle")) {
        return fail("Invalid cacheWarming setting");
      }
    }
    if (const Json* notices = patch->find("notices"); notices) {
      if (!notices->isObject()) return fail("Invalid notices setting");
      for (const char* key : {"cacheMisses", "cacheWarming", "compactionCosts", "reasoningDrops"}) {
        if (const Json* value = notices->find(key); value && !value->isBool()) {
          return fail(std::string("Invalid notices.") + key + " setting");
        }
      }
    }
    if (const Json* branch = patch->find("branchSummary"); branch) {
      if (!branch->isObject()) return fail("Invalid branchSummary setting");
      if (const Json* reserve = branch->find("reserveTokens");
          reserve && !validNonNegInt(reserve)) {
        return fail("Invalid branchSummary.reserveTokens setting");
      }
      if (const Json* skip = branch->find("skipPrompt"); skip && !skip->isBool()) {
        return fail("Invalid branchSummary.skipPrompt setting");
      }
    }
    if (const Json* retry = patch->find("retry"); retry) {
      if (!retry->isObject()) return fail("Invalid retry setting");
      if (const Json* enabled = retry->find("enabled"); enabled && !enabled->isBool()) {
        return fail("Invalid retry.enabled setting");
      }
      if (const Json* value = retry->find("maxRetries"); value && !validNonNegInt(value)) {
        return fail("Invalid retry.maxRetries setting");
      }
      if (const Json* value = retry->find("baseDelayMs"); value && !validNonNegInt(value)) {
        return fail("Invalid retry.baseDelayMs setting");
      }
      if (const Json* value = retry->find("maxAgentDelayMs"); value && !validNonNegInt(value)) {
        return fail("Invalid retry.maxAgentDelayMs setting");
      }
      if (const Json* provider = retry->find("provider"); provider) {
        if (!provider->isObject()) return fail("Invalid retry.provider setting");
        for (const char* key : {"timeoutMs", "maxRetries", "maxRetryDelayMs"}) {
          if (const Json* value = provider->find(key); value && !validNonNegInt(value)) {
            return fail(std::string("Invalid retry.provider.") + key + " setting");
          }
        }
      }
    }
    if (const Json* images = patch->find("images"); images) {
      if (!images->isObject()) return fail("Invalid images setting");
      if (const Json* value = images->find("autoResize"); value && !value->isBool()) {
        return fail("Invalid images.autoResize setting");
      }
      if (const Json* value = images->find("blockImages"); value && !value->isBool()) {
        return fail("Invalid images.blockImages setting");
      }
    }
    if (const Json* themes = patch->find("themes"); themes) {
      if (!themes->isArray()) return fail("Invalid themes setting");
      for (const auto& item : themes->asArray()) {
        if (!item.isString()) return fail("Invalid themes setting");
      }
    }
    if (const Json* terminal = patch->find("terminal"); terminal) {
      if (!terminal->isObject()) return fail("Invalid terminal setting");
      if (const Json* show = terminal->find("showImages"); show && !show->isBool()) {
        return fail("Invalid terminal.showImages setting");
      }
      if (const Json* width = terminal->find("imageWidthCells");
          width && (!width->isNumber() || width->asDouble() < 1)) {
        return fail("Invalid terminal.imageWidthCells setting");
      }
    }
    if (const Json* value = patch->find("fullscreenExitOutput"); value) {
      if (!value->isString() ||
          (value->asString() != "transcript" && value->asString() != "resume-hint")) {
        return fail("Invalid fullscreenExitOutput setting");
      }
      noteUnsupportedPatch("fullscreenExitOutput");
    }
    if (const Json* value = patch->find("fullscreenScrollbar"); value) {
      if (!value->isString() ||
          (value->asString() != "auto" && value->asString() != "always" &&
           value->asString() != "hidden")) {
        return fail("Invalid fullscreenScrollbar setting");
      }
      noteUnsupportedPatch("fullscreenScrollbar");
    }
    if (const Json* value = patch->find("fullscreenCopyOnSelect"); value) {
      if (!value->isBool()) return fail("Invalid fullscreenCopyOnSelect setting");
      noteUnsupportedPatch("fullscreenCopyOnSelect");
    }
    if (const Json* value = patch->find("fullscreenWheelScrollLines"); value) {
      if (!((value->isString() && value->asString() == "auto") || value->isNumber())) {
        return fail("Invalid fullscreenWheelScrollLines setting");
      }
      noteUnsupportedPatch("fullscreenWheelScrollLines");
    }
    if (const Json* value = patch->find("editorPaddingX"); value) {
      if (!value->isNumber()) return fail("Invalid editorPaddingX setting");
      noteUnsupportedPatch("editorPaddingX");
    }
    if (const Json* value = patch->find("outputPad"); value) {
      if (!value->isNumber() || (value->asDouble() != 0 && value->asDouble() != 1)) {
        return fail("Invalid outputPad setting");
      }
      noteUnsupportedPatch("outputPad");
    }
    if (const Json* value = patch->find("autocompleteMaxVisible"); value) {
      if (!value->isNumber()) return fail("Invalid autocompleteMaxVisible setting");
      noteUnsupportedPatch("autocompleteMaxVisible");
    }
    if (const Json* value = patch->find("showHardwareCursor"); value) {
      if (!value->isBool()) return fail("Invalid showHardwareCursor setting");
      noteUnsupportedPatch("showHardwareCursor");
    }
    std::string persistError;
    if (!persistSettingsPatch(effectivePatch, &persistError)) return fail(persistError);
    for (const auto& diagnostic : updateDiagnostics) {
      if (std::find(config_.settingsDiagnostics.begin(), config_.settingsDiagnostics.end(),
                    diagnostic) == config_.settingsDiagnostics.end()) {
        config_.settingsDiagnostics.push_back(diagnostic);
      }
    }

    if (const Json* value = effectivePatch.find("transport"); value && value->isString()) {
      config_.transport = value->asString();
    }
    if (const Json* value = effectivePatch.find("steeringMode"); value && value->isString()) {
      config_.steeringMode = value->asString() == "all" ? QueueMode::All : QueueMode::OneAtATime;
      agent_->setSteeringMode(config_.steeringMode);
    }
    if (const Json* value = patch->find("doubleEscapeAction"); value && value->isString()) {
      config_.doubleEscapeAction = value->asString();
    }
    if (const Json* value = patch->find("treeFilterMode"); value && value->isString()) {
      config_.treeFilterMode = value->asString();
    }
    if (const Json* value = patch->find("sessionShareDestination"); value && value->isString()) {
      config_.sessionShareDestination = value->asString();
    }
    if (const Json* warnings = section("warnings")) {
      for (const auto& kv : warnings->asObject()) {
        if (kv.second.isBool()) config_.warnings[kv.first] = kv.second.asBool();
      }
    }
    if (const Json* value = patch->find("collapseChangelog"); value && value->isBool()) {
      config_.collapseChangelog = value->asBool();
    }
    if (const Json* value = patch->find("lastChangelogVersion");
        value && value->isString()) {
      config_.lastChangelogVersion = value->asString();
    }
    if (const Json* value = patch->find("radiusIntroShown"); value && value->isBool()) {
      config_.radiusIntroShown = value->asBool();
    }
    if (const Json* versions = patch->find("extensionChangelogVersions");
        versions && versions->isObject()) {
      for (const auto& kv : versions->asObject()) {
        if (kv.second.isString()) {
          config_.extensionChangelogVersions[kv.first] = kv.second.asString();
        }
      }
    }
    if (const Json* value = effectivePatch.find("cacheWarming"); value && value->isString()) {
      config_.cacheWarming = value->asString();
      cacheWarmingOnModeChanged();
    }
    if (const Json* notices = effectivePatch.find("notices"); notices && notices->isObject()) {
      if (const Json* value = notices->find("cacheMisses"); value && value->isBool()) {
        config_.notices.cacheMisses = value->asBool();
      }
      if (const Json* value = notices->find("cacheWarming"); value && value->isBool()) {
        config_.notices.cacheWarming = value->asBool();
      }
      if (const Json* value = notices->find("compactionCosts"); value && value->isBool()) {
        config_.notices.compactionCosts = value->asBool();
      }
      if (const Json* value = notices->find("reasoningDrops"); value && value->isBool()) {
        config_.notices.reasoningDrops = value->asBool();
      }
    }
    if (const Json* legacy = effectivePatch.find("showCacheMissNotices"); legacy && legacy->isBool()) {
      const bool shown = legacy->asBool();
      config_.notices.cacheMisses = shown;
      config_.notices.cacheWarming = shown;
      config_.notices.compactionCosts = shown;
      config_.notices.reasoningDrops = shown;
      if (const Json* notices = effectivePatch.find("notices"); notices && notices->isObject()) {
        if (const Json* value = notices->find("cacheMisses"); value && value->isBool()) config_.notices.cacheMisses = value->asBool();
        if (const Json* value = notices->find("cacheWarming"); value && value->isBool()) config_.notices.cacheWarming = value->asBool();
        if (const Json* value = notices->find("compactionCosts"); value && value->isBool()) config_.notices.compactionCosts = value->asBool();
        if (const Json* value = notices->find("reasoningDrops"); value && value->isBool()) config_.notices.reasoningDrops = value->asBool();
      }
    }
    if (const Json* value = patch->find("fullscreenExitOutput"); value && value->isString()) {
      config_.fullscreenExitOutput = value->asString();
    }
    if (const Json* value = patch->find("fullscreenScrollbar"); value && value->isString()) {
      config_.fullscreenScrollbar = value->asString();
    }
    if (const Json* value = patch->find("fullscreenCopyOnSelect"); value && value->isBool()) {
      config_.fullscreenCopyOnSelect = value->asBool();
    }
    if (const Json* value = patch->find("fullscreenWheelScrollLines"); value) {
      if (value->isString() && value->asString() == "auto") {
        config_.fullscreenWheelScrollLines = "auto";
      } else if (value->isNumber()) {
        const int64_t clamped = std::max<int64_t>(
            1, std::min<int64_t>(100, static_cast<int64_t>(std::floor(value->asDouble()))));
        config_.fullscreenWheelScrollLines = std::to_string(clamped);
      }
    }
    if (const Json* value = patch->find("editorPaddingX"); value && value->isNumber()) {
      config_.editorPaddingX = std::max<int64_t>(
          0, std::min<int64_t>(3, static_cast<int64_t>(std::floor(value->asDouble()))));
    }
    if (const Json* value = patch->find("outputPad"); value && value->isNumber()) {
      config_.outputPad = static_cast<int64_t>(value->asDouble());
    }
    if (const Json* value = patch->find("autocompleteMaxVisible"); value && value->isNumber()) {
      config_.autocompleteMaxVisible = std::max<int64_t>(
          3, std::min<int64_t>(20, static_cast<int64_t>(std::floor(value->asDouble()))));
    }
    if (const Json* value = patch->find("showHardwareCursor"); value && value->isBool()) {
      config_.showHardwareCursor = value->asBool();
    }
    if (const Json* value = patch->find("followUpMode"); value && value->isString()) {
      config_.followUpMode = value->asString() == "all" ? QueueMode::All : QueueMode::OneAtATime;
      agent_->setFollowUpMode(config_.followUpMode);
    }
    if (const Json* value = patch->find("shellPath"); value && value->isString()) {
      config_.shellPath = value->asString();
    }
    if (const Json* value = patch->find("shellCommandPrefix"); value && value->isString()) {
      config_.shellCommandPrefix = value->asString();
    }
    if (const Json* value = patch->find("hideThinkingBlock"); value && value->isBool()) {
      config_.hideThinkingBlock = value->asBool();
    }
    if (const Json* value = patch->find("enableSkillCommands"); value && value->isBool()) {
      config_.enableSkillCommands = value->asBool();
    }
    if (const Json* value = patch->find("externalEditor"); value && value->isString()) {
      config_.externalEditor = value->asString();
    }
    if (const Json* value = patch->find("enabledModels"); value && value->isArray()) {
      config_.enabledModels.clear();
      for (const auto& item : value->asArray()) {
        if (item.isString() && !item.asString().empty()) {
          config_.enabledModels.push_back(item.asString());
        }
      }
    }
    if (const Json* value = patch->find("httpProxy"); value && value->isString()) {
      config_.httpProxy = value->asString();
    }
    if (const Json* value = patch->find("httpIdleTimeoutMs"); value) {
      if (value->isString() && value->asString() == "disabled") config_.httpIdleTimeoutMs = 0;
      else if (value->isNumber()) config_.httpIdleTimeoutMs =
          std::max<int64_t>(0, static_cast<int64_t>(value->asDouble()));
    }
    if (const Json* value = patch->find("websocketConnectTimeoutMs");
        value && value->isNumber()) {
      config_.websocketConnectTimeoutMs = static_cast<int64_t>(value->asDouble());
    }
    if (const Json* codemode = section("codemode")) {
      if (const Json* value = codemode->find("mode"); value && value->isString()) {
        config_.codemodeMode = value->asString();
      }
      if (const Json* value = codemode->find("inlineBudget"); value && value->isNumber()) {
        config_.codemodeInlineBudget = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* value = codemode->find("timeoutMs"); value && value->isNumber()) {
        config_.codemodeTimeoutMs = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* value = codemode->find("memoryLimitMb"); value && value->isNumber()) {
        config_.codemodeMemoryLimitMb = static_cast<int64_t>(value->asDouble());
      }
    }
    if (const Json* compaction = section("compaction")) {
      if (const Json* enabled = compaction->find("enabled"); enabled && enabled->isBool()) {
        config_.compaction.enabled = enabled->asBool();
      }
      if (const Json* reserve = compaction->find("reserveTokens");
          reserve && reserve->isNumber()) {
        config_.compaction.reserveTokens = static_cast<int64_t>(reserve->asDouble());
      }
      if (const Json* keep = compaction->find("keepRecentTokens");
          keep && keep->isNumber()) {
        config_.compaction.keepRecentTokens = static_cast<int64_t>(keep->asDouble());
      }
      if (const Json* overrides = compaction->find("modelOverrides");
          overrides && overrides->isObject()) {
        for (const auto& kv : overrides->asObject()) {
          if (!kv.second.isObject()) continue;
          auto& target = config_.compactionModelOverrides[kv.first];
          if (const Json* reserve = kv.second.find("reserveTokens");
              reserve && reserve->isNumber()) {
            target.reserveTokens = static_cast<int64_t>(reserve->asDouble());
          }
          if (const Json* keep = kv.second.find("keepRecentTokens");
              keep && keep->isNumber()) {
            target.keepRecentTokens = static_cast<int64_t>(keep->asDouble());
          }
        }
      }
    }
    if (const Json* branch = section("branchSummary")) {
      if (const Json* reserve = branch->find("reserveTokens");
          reserve && reserve->isNumber()) {
        config_.branchSummaryReserveTokens = static_cast<int64_t>(reserve->asDouble());
      }
      if (const Json* skip = branch->find("skipPrompt"); skip && skip->isBool()) {
        config_.branchSummarySkipPrompt = skip->asBool();
      }
    }
    if (const Json* retry = section("retry")) {
      if (const Json* enabled = retry->find("enabled"); enabled && enabled->isBool()) {
        config_.autoRetry = enabled->asBool();
        config_.retry.enabled = config_.autoRetry;
      }
      if (const Json* value = retry->find("maxRetries"); value && value->isNumber()) {
        config_.retry.maxRetries = static_cast<int>(value->asDouble());
      }
      if (const Json* value = retry->find("baseDelayMs"); value && value->isNumber()) {
        config_.retry.baseDelayMs = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* value = retry->find("maxAgentDelayMs"); value && value->isNumber()) {
        config_.retry.maxAgentDelayMs = static_cast<int64_t>(value->asDouble());
      }
      if (const Json* provider = retry->find("provider");
          provider && provider->isObject()) {
        if (const Json* value = provider->find("timeoutMs"); value && value->isNumber()) {
          config_.retry.providerTimeoutMs = static_cast<int64_t>(value->asDouble());
        }
        if (const Json* value = provider->find("maxRetries"); value && value->isNumber()) {
          config_.retry.providerMaxRetries = static_cast<int>(value->asDouble());
        }
        if (const Json* value = provider->find("maxRetryDelayMs"); value && value->isNumber()) {
          config_.retry.maxRetryDelayMs = static_cast<int64_t>(value->asDouble());
        }
      }
    }
    if (const Json* images = section("images")) {
      if (const Json* value = images->find("autoResize"); value && value->isBool()) {
        config_.imageAutoResize = value->asBool();
      }
      if (const Json* value = images->find("blockImages"); value && value->isBool()) {
        config_.blockImages = value->asBool();
      }
    }
    if (const Json* themes = patch->find("themes"); themes && themes->isArray()) {
      config_.themes.clear();
      config_.themeExcludePaths.clear();
      config_.themeExcludePatterns.clear();
      for (const auto& item : themes->asArray()) {
        if (!item.isString() || item.asString().empty()) continue;
        const std::string raw = item.asString();
        if (raw[0] == '!') {
          if (raw.size() > 1) config_.themeExcludePatterns.push_back(raw.substr(1));
        } else if (raw[0] == '-') {
          if (raw.size() > 1) config_.themeExcludePaths.push_back(raw.substr(1));
        } else {
          const std::string path = raw[0] == '+' ? raw.substr(1) : raw;
          if (!path.empty()) config_.themes.push_back(path);
        }
      }
    }
    if (const Json* terminal = section("terminal")) {
      if (const Json* show = terminal->find("showImages"); show && show->isBool()) {
        config_.showImages = show->asBool();
      }
      if (const Json* width = terminal->find("imageWidthCells"); width && width->isNumber()) {
        config_.imageWidthCells = std::max<int64_t>(1, static_cast<int64_t>(width->asDouble()));
      }
    }
    Json data = settingsSummary();
    if (!updateDiagnostics.empty()) {
      Json diagnostics = Json::array();
      for (const auto& diagnostic : updateDiagnostics) diagnostics.push(diagnostic);
      data.set("updateDiagnostics", std::move(diagnostics));
    }
    emitSuccess(id, "update_settings", &data);
  }


  void applySessionReplacement(pi::session::SessionStore&& loaded, const std::string& file,
                               const std::string& reason = "switch") {
    // Pending prompts belong to the old session; replacing the session makes
    // their deferred starts stale, mirroring upstream teardown of the old
    // session runtime. They still emit their accepted prompt response.
    {
      std::lock_guard<std::mutex> lock(loopMutex_);
      ++sessionGeneration_;
    }
    emitSessionLifecycle("session_shutdown", reason);
    session_ = std::make_unique<pi::session::SessionStore>(std::move(loaded));
    sessionFile_ = file;
    sessionActive_ = true;
    sessionLoadedFromFile_ = false;
    config_.noSession = false;
    config_.sessionId = session_->sessionId();
    cacheWarmingCancel();
    agent_->setSessionId(config_.sessionId);
    agent_->setCwd(activeCwd());
    agent_->setMessages({});
    agent_->setSystemPrompt(renderSystemSections(composeSystemSections()));
    syncStateFromSession();
    rebuildPromptHistory();
    emitSessionLifecycle("session_start", reason);
  }

  bool createBranchedSessionFile(const std::optional<std::string>& leafId,
                                 pi::session::SessionStore& out, std::string& outPath,
                                 std::string& error) {
    if (!session_) {
      error = "No active session";
      return false;
    }
    pi::session::SessionHeader header;
    header.version = 3;
    header.id = pi::session::generateSessionId();
    header.timestamp = pi::session::nowIso8601();
    header.cwd = activeCwd().string();
    if (!sessionFile_.empty()) {
      std::error_code existsEc;
      if (std::filesystem::exists(sessionFile_, existsEc)) header.parentSession = sessionFile_;
    }
    std::vector<Json> records;
    records.push_back(header.toJson());
    if (leafId) {
      const auto path = session_->pathTo(*leafId);
      if (path.empty()) {
        error = "Entry not found: " + *leafId;
        return false;
      }
      for (const auto* entry : path) records.push_back(entry->raw);
    }
    std::error_code ec;
    std::filesystem::create_directories(sessionDirectory(), ec);
    if (ec) {
      error = "cannot create session directory: " + ec.message();
      return false;
    }
    outPath = (sessionDirectory() /
               (sanitizedTimestampForFile(header.timestamp) + "_" + header.id + ".jsonl"))
                  .string();
    if (!pi::session::writeJsonlFile(outPath, records, &error)) return false;
    return pi::session::SessionStore::loadFromFile(outPath, out, &error);
  }

  void handleNewSession(const std::optional<Json>& id, const Json& command,
                        const std::string& responseCommand = "new_session",
                        bool promptDisposition = false) {
    std::optional<std::string> parentSession;
    if (const Json* parent = command.find("parentSession"); parent && parent->isString()) {
      parentSession = parent->asString();
    }
    std::string requestedName = command.stringOr("name");
    if (!requestedName.empty()) requestedName = trimAscii(requestedName);
    {
      Json event = Json::object();
      event.set("type", "session_before_switch");
      event.set("reason", "new");
      const Json result = runSessionBeforeHook("session_before_switch", event);
      if (result.isObject() && result.boolOr("cancel", false)) {
        Json data = Json::object();
        data.set("cancelled", true);
        if (promptDisposition) data.set("disposition", "handled");
        emitSuccess(id, responseCommand, &data);
        return;
      }
    }
    stopActiveRunAndJoin();
    cacheWarmingCancel();
    emitSessionLifecycle("session_shutdown", "new");
    if (!config_.noSession) {
      std::error_code ec;
      std::filesystem::create_directories(sessionDirectory(), ec);
      if (ec) {
        emitError(id, responseCommand, "cannot create session directory: " + ec.message());
        return;
      }
      session_ = std::make_unique<pi::session::SessionStore>(
          pi::session::SessionStore::create(config_.cwd, std::nullopt, parentSession));
      config_.sessionId = session_->sessionId();
      sessionFile_ = makeSessionFilePath(config_.sessionId);
      std::string error;
      if (!session_->writeHeaderToFile(sessionFile_, &error)) {
        session_.reset();
        sessionFile_.clear();
        sessionActive_ = false;
        emitError(id, responseCommand, "cannot create session file: " + error);
        return;
      }
      sessionActive_ = true;
      if (config_.hasModel && !config_.model.id.empty()) {
        const std::string providerId =
            config_.provider.id.empty() ? config_.model.provider : config_.provider.id;
        persistEntry(session_->appendModelChange(providerId, config_.model.id));
      }
      persistEntry(session_->appendThinkingLevelChange(pi::agent::toString(config_.thinkingLevel)));
      sessionName_ = requestedName.empty() ? config_.sessionName : requestedName;
      if (!sessionName_.empty()) persistEntry(session_->appendSessionInfo(sessionName_));
    } else {
      session_.reset();
      sessionFile_.clear();
      sessionActive_ = false;
      config_.sessionId = pi::session::generateSessionId();
      sessionName_ = requestedName.empty() ? config_.sessionName : requestedName;
    }
    sessionLoadedFromFile_ = false;
    agent_->setSessionId(config_.sessionId);
    agent_->setCwd(config_.cwd);
    agent_->setMessages({});
    agent_->setSystemPrompt(renderSystemSections(composeSystemSections()));
    resetSystemMessageState();
    rebuildPromptHistory();
    emitSessionLifecycle("session_start", "new");
    Json data = Json::object();
    data.set("cancelled", false);
    if (promptDisposition) data.set("disposition", "handled");
    emitSuccess(id, responseCommand, &data);
  }

  std::string entryUserText(const pi::session::SessionEntry& entry) const {
    if (!entry.isMessage() || entry.messageRole() != "user") return "";
    const Json* message = entry.message();
    return message ? jsonMessageText(*message) : "";
  }

  // Upstream `/bug` bundle: the redacted metadata, an optional LLM summary and
  // an optional session transcript, exported as a local zip archive. The upload
  // service is intentionally not implemented (see the parity status document).
  std::string bugReportTranscriptText() const {
    if (!session_) return std::string();
    std::string text;
    size_t budget = 40000;
    for (const pi::session::SessionEntry* entry : session_->pathToLeaf()) {
      if (!entry->isMessage()) continue;
      const std::string role = entry->messageRole();
      if (role != "user" && role != "assistant") continue;
      const Json* message = entry->message();
      if (!message) continue;
      std::string body = jsonMessageText(*message);
      if (body.empty()) continue;
      if (body.size() > 2000) body.resize(2000);
      if (text.size() + body.size() + role.size() > budget) break;
      text += role == "user" ? "user: " : "assistant: ";
      text += body;
      text += "\n";
    }
    return text;
  }

  std::string bugReportTranscriptJsonl() const {
    if (!session_) return std::string();
    std::string jsonl;
    for (const pi::session::SessionEntry* entry : session_->pathToLeaf()) {
      jsonl += entry->toJson().dump() + "\n";
    }
    return jsonl;
  }

  void handleCreateBugReport(const std::optional<Json>& id, const Json& command) {
    const std::string hint = command.stringOr("hint", "");
    const bool includeTranscript = command.boolOr("includeTranscript", false);
    const bool includeSummary = command.boolOr("includeSummary", false);
    const std::string outputPath = command.stringOr("outputPath", "");
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      if (running_ || agent_->isStreaming()) {
        emitError(id, "create_bug_report", "Cannot create a bug report while the agent is processing");
        return;
      }
    }
    const std::string transcriptText = bugReportTranscriptText();
    std::string summary;
    if (includeSummary) {
      std::string prompt =
          "You are writing a short bug report summary for a developer. Summarize what the user "
          "was trying to do, what went wrong, the exact error messages, and the last actions "
          "taken. Keep it under 200 words and do not invent details.";
      if (!hint.empty()) prompt += "\n\nThe user reported: " + hint;
      if (!transcriptText.empty()) prompt += "\n\nSession transcript:\n" + transcriptText;
      fullAbortRequested_.store(false);
      SummaryCallResult result =
          callSummarizationModel(prompt, "Bug report summary", "manual", "bugReport");
      if (result.aborted) {
        emitError(id, "create_bug_report", "Bug report cancelled");
        return;
      }
      if (!result.ok) {
        emitError(id, "create_bug_report", result.error);
        return;
      }
      summary = result.text;
    }
    const std::string transcript = includeTranscript ? bugReportTranscriptJsonl() : std::string();
    const detail::BugReportResult result = detail::buildBugReportArchive(
        hint, config_.cwd, config_.agentDir, outputPath, summary, transcript);
    if (!result.ok) {
      emitError(id, "create_bug_report", result.error.empty() ? "Failed to create bug report" : result.error);
      return;
    }
    Json data = Json::object();
    data.set("path", result.path);
    data.set("includedTranscript", includeTranscript && !transcript.empty());
    data.set("includedSummary", !summary.empty());
    emitSuccess(id, "create_bug_report", &data);
  }

  void handleFork(const std::optional<Json>& id, const Json& command) {
    const Json* entryValue = command.find("entryId");
    if (!entryValue || !entryValue->isString()) {
      emitError(id, "fork", "Invalid arguments: 'entryId' must be a string");
      return;
    }
    if (!session_) {
      emitError(id, "fork", "Invalid entry ID for forking");
      return;
    }
    const std::string entryId = entryValue->asString();
    const pi::session::SessionEntry* selected = session_->findEntry(entryId);
    if (!selected || !selected->isMessage() || selected->messageRole() != "user") {
      emitError(id, "fork", "Invalid entry ID for forking");
      return;
    }
    {
      Json event = Json::object();
      event.set("type", "session_before_fork");
      event.set("entryId", entryId);
      event.set("position", "before");
      const Json result = runSessionBeforeHook("session_before_fork", event);
      if (result.isObject() && result.boolOr("cancel", false)) {
        Json data = Json::object();
        data.set("cancelled", true);
        emitSuccess(id, "fork", &data);
        return;
      }
    }
    const std::string selectedText = entryUserText(*selected);
    const std::optional<std::string> targetLeaf = selected->parentId;
    stopActiveRunAndJoin();
    pi::session::SessionStore loaded;
    std::string path;
    std::string error;
    if (!createBranchedSessionFile(targetLeaf, loaded, path, error)) {
      emitError(id, "fork", error);
      return;
    }
    applySessionReplacement(std::move(loaded), path, "fork");
    Json data = Json::object();
    data.set("text", selectedText);
    data.set("cancelled", false);
    emitSuccess(id, "fork", &data);
  }

  void handleClone(const std::optional<Json>& id) {
    if (!session_ || !session_->leafId()) {
      emitError(id, "clone", "Cannot clone session: no current entry selected");
      return;
    }
    const std::string leafId = *session_->leafId();
    {
      Json event = Json::object();
      event.set("type", "session_before_fork");
      event.set("entryId", leafId);
      event.set("position", "at");
      const Json result = runSessionBeforeHook("session_before_fork", event);
      if (result.isObject() && result.boolOr("cancel", false)) {
        Json data = Json::object();
        data.set("cancelled", true);
        emitSuccess(id, "clone", &data);
        return;
      }
    }
    stopActiveRunAndJoin();
    pi::session::SessionStore loaded;
    std::string path;
    std::string error;
    if (!createBranchedSessionFile(leafId, loaded, path, error)) {
      emitError(id, "clone", error);
      return;
    }
    applySessionReplacement(std::move(loaded), path, "clone");
    Json data = Json::object();
    data.set("cancelled", false);
    emitSuccess(id, "clone", &data);
  }

  void handleGetForkMessages(const std::optional<Json>& id) {
    Json messages = Json::array();
    if (session_) {
      for (const auto& entry : session_->entries()) {
        if (!entry.isMessage() || entry.messageRole() != "user") continue;
        const std::string text = entryUserText(entry);
        if (text.empty()) continue;
        Json item = Json::object();
        item.set("entryId", entry.id);
        item.set("text", text);
        messages.push(std::move(item));
      }
    }
    Json data = Json::object();
    data.set("messages", std::move(messages));
    emitSuccess(id, "get_fork_messages", &data);
  }

  void handleGetEntries(const std::optional<Json>& id, const Json& command) {
    Json entries = Json::array();
    if (session_) {
      const auto& all = session_->entries();
      size_t start = 0;
      if (const Json* since = command.find("since"); since && since->isString()) {
        const std::string sinceId = since->asString();
        size_t index = all.size();
        for (size_t i = 0; i < all.size(); ++i) {
          if (all[i].id == sinceId) {
            index = i;
            break;
          }
        }
        if (index == all.size()) {
          emitError(id, "get_entries", "Entry not found: " + sinceId);
          return;
        }
        start = index + 1;
      }
      for (size_t i = start; i < all.size(); ++i) entries.push(all[i].raw);
    } else if (const Json* since = command.find("since"); since && since->isString()) {
      emitError(id, "get_entries", "Entry not found: " + since->asString());
      return;
    }
    Json data = Json::object();
    data.set("entries", std::move(entries));
    if (session_ && session_->leafId()) data.set("leafId", *session_->leafId());
    else data.set("leafId", Json());
    emitSuccess(id, "get_entries", &data);
  }

  void handleSwitchLeaf(const std::optional<Json>& id, const Json& command) {
    if (!session_) {
      emitError(id, "switch_leaf", "No active session");
      return;
    }
    const Json* entryValue = command.find("entryId");
    if (!entryValue || !entryValue->isString()) {
      emitError(id, "switch_leaf", "Invalid arguments: 'entryId' must be a string");
      return;
    }
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      if (running_ || agent_->isStreaming()) {
        emitError(id, "switch_leaf", "Cannot switch branch while agent is processing");
        return;
      }
    }
    if (compacting_) {
      emitError(id, "switch_leaf",
                "Wait for the current compaction or tree navigation to finish before navigating "
                "the session tree.");
      return;
    }
    const std::string targetId = entryValue->asString();
    const pi::session::SessionEntry* selected = session_->findEntry(targetId);
    if (!selected) {
      emitError(id, "switch_leaf", "Entry not found: " + targetId);
      return;
    }
    const bool wantSummary = command.boolOr("summarize", false);
    std::string customInstructions;
    if (const Json* instructions = command.find("customInstructions");
        instructions && instructions->isString()) {
      customInstructions = instructions->asString();
    }
    bool replaceInstructions = command.boolOr("replaceInstructions", false);
    std::optional<std::string> label;
    if (const Json* labelValue = command.find("label");
        labelValue && labelValue->isString() && !labelValue->asString().empty()) {
      label = labelValue->asString();
    }

    const std::optional<std::string> oldLeafId = session_->leafId();
    std::optional<std::string> newLeafId = targetId;
    std::string editorText;
    if (selected->isMessage() && selected->messageRole() == "user") {
      newLeafId = selected->parentId;
      editorText = entryUserText(*selected);
    } else if (selected->type == "custom_message") {
      newLeafId = selected->parentId;
      editorText = jsonMessageText(selected->raw);
    }
    if (oldLeafId && *oldLeafId == targetId && newLeafId && *newLeafId == targetId) {
      Json data = Json::object();
      data.set("cancelled", false);
      data.set("leafId", *oldLeafId);
      if (!editorText.empty()) data.set("editorText", editorText);
      emitSuccess(id, "switch_leaf", &data);
      return;
    }

    const int64_t contextWindow =
        agent_->model().contextWindow > 0 ? agent_->model().contextWindow : 128000;
    const int64_t tokenBudget =
        std::max<int64_t>(0, contextWindow - config_.branchSummaryReserveTokens);
    pi::session::BranchSummaryPreparation preparation =
        pi::session::prepareBranchSummary(*session_, oldLeafId, newLeafId, tokenBudget);
    Json entriesToSummarize = Json::array();
    for (const auto& entryId : preparation.entryIds) {
      if (const auto* entry = session_->findEntry(entryId)) entriesToSummarize.push(entry->raw);
    }

    Json hookResult;
    {
      Json prep = Json::object();
      prep.set("targetId", targetId);
      if (oldLeafId) prep.set("oldLeafId", *oldLeafId);
      else prep.set("oldLeafId", Json());
      if (preparation.commonAncestorId) prep.set("commonAncestorId", *preparation.commonAncestorId);
      else prep.set("commonAncestorId", Json());
      prep.set("entriesToSummarize", entriesToSummarize);
      prep.set("userWantsSummary", wantSummary);
      prep.set("customInstructions", customInstructions);
      prep.set("replaceInstructions", replaceInstructions);
      if (label) prep.set("label", *label);
      Json event = Json::object();
      event.set("type", "session_before_tree");
      event.set("preparation", std::move(prep));
      hookResult = runSessionBeforeHook("session_before_tree", event);
      if (hookResult.isObject() && hookResult.boolOr("cancel", false)) {
        Json data = Json::object();
        data.set("cancelled", true);
        if (oldLeafId) data.set("leafId", *oldLeafId);
        else data.set("leafId", Json());
        emitSuccess(id, "switch_leaf", &data);
        return;
      }
    }

    std::string summaryText;
    Json summaryDetails = Json::object();
    Json summaryUsage = Json::object();
    bool fromExtension = false;
    bool haveExtensionSummary = false;
    if (hookResult.isObject()) {
      if (const Json* value = hookResult.find("customInstructions");
          value && value->isString()) {
        customInstructions = value->asString();
      }
      if (const Json* value = hookResult.find("replaceInstructions");
          value && value->isBool()) {
        replaceInstructions = value->asBool();
      }
      if (const Json* value = hookResult.find("label");
          value && value->isString() && !value->asString().empty()) {
        label = value->asString();
      }
      if (wantSummary) {
        if (const Json* summaryValue = hookResult.find("summary"); summaryValue) {
          if (summaryValue->isObject()) {
            const std::string text = summaryValue->stringOr("summary");
            if (!text.empty()) {
              summaryText = text;
              fromExtension = true;
              haveExtensionSummary = true;
              if (const Json* details = summaryValue->find("details")) summaryDetails = *details;
              if (const Json* usage = summaryValue->find("usage");
                  usage && usage->isObject()) {
                summaryUsage = *usage;
              }
            }
          } else if (summaryValue->isString() && !summaryValue->asString().empty()) {
            summaryText = summaryValue->asString();
            fromExtension = true;
            haveExtensionSummary = true;
          }
        }
      }
    }

    if (wantSummary && !haveExtensionSummary && !preparation.entryIds.empty()) {
      if (preparation.messages.empty()) {
        summaryText = "No content to summarize";
      } else {
        const std::string prompt = pi::session::buildBranchSummaryPrompt(
            preparation, customInstructions, replaceInstructions);
        fullAbortRequested_.store(false);
        SummaryCallResult result = callSummarizationModel(prompt, "Branch summarization", "manual",
                                                          "branchSummary");
        if (result.aborted) {
          Json data = Json::object();
          data.set("cancelled", true);
          data.set("aborted", true);
          if (oldLeafId) data.set("leafId", *oldLeafId);
          else data.set("leafId", Json());
          emitSuccess(id, "switch_leaf", &data);
          return;
        }
        if (!result.ok) {
          emitError(id, "switch_leaf", result.error);
          return;
        }
        summaryText = result.text;
        summaryUsage = result.usage;
        Json details = Json::object();
        Json reads = Json::array();
        for (const auto& path : preparation.readFiles) reads.push(path);
        Json modified = Json::array();
        for (const auto& path : preparation.modifiedFiles) modified.push(path);
        details.set("readFiles", std::move(reads));
        details.set("modifiedFiles", std::move(modified));
        summaryDetails = std::move(details);
      }
    }

    std::optional<pi::session::SessionEntry> summaryEntry;
    if (!summaryText.empty()) {
      try {
        session_->setLeaf(newLeafId);
        const Json* detailsPtr =
            summaryDetails.isObject() && !summaryDetails.asObject().empty() ? &summaryDetails
                                                                             : nullptr;
        const Json* usagePtr =
            summaryUsage.isObject() && !summaryUsage.asObject().empty() ? &summaryUsage : nullptr;
        const std::string fromId = oldLeafId ? *oldLeafId : std::string("root");
        pi::session::SessionEntry entry = session_->appendBranchSummary(
            fromId, summaryText, detailsPtr, usagePtr, fromExtension);
        persistEntry(entry);
        summaryEntry = entry;
        if (label) {
          persistEntry(session_->appendLabel(entry.id, label));
        }
      } catch (const std::exception& error) {
        emitError(id, "switch_leaf", error.what());
        return;
      }
    } else {
      try {
        session_->setLeaf(newLeafId);
        if (label) persistEntry(session_->appendLabel(targetId, label));
      } catch (const std::exception& error) {
        emitError(id, "switch_leaf", error.what());
        return;
      }
    }
    syncStateFromSession();
    rebuildPromptHistory();
    {
      Json event = Json::object();
      event.set("type", "session_tree");
      if (session_->leafId()) event.set("newLeafId", *session_->leafId());
      else event.set("newLeafId", Json());
      if (oldLeafId) event.set("oldLeafId", *oldLeafId);
      else event.set("oldLeafId", Json());
      if (summaryEntry) {
        event.set("summaryEntry", summaryEntry->raw);
        event.set("fromExtension", fromExtension);
      }
      emitExtensionEvent("session_tree", event);
    }
    Json data = Json::object();
    data.set("cancelled", false);
    if (session_->leafId()) data.set("leafId", *session_->leafId());
    else data.set("leafId", Json());
    if (newLeafId) data.set("newLeafId", *newLeafId);
    else data.set("newLeafId", Json());
    if (!editorText.empty()) data.set("editorText", editorText);
    if (summaryEntry) {
      data.set("summaryEntry", summaryEntry->raw);
      data.set("fromExtension", fromExtension);
    }
    emitSuccess(id, "switch_leaf", &data);
    if (summaryEntry) {
      emitCompactionCostNotice("branch_summary", summaryEntry->raw.find("usage"));
    }
  }

  void handleGetTree(const std::optional<Json>& id) {
    Json tree = Json::array();
    if (session_) {
      const auto& entries = session_->entries();
      struct Node {
        const pi::session::SessionEntry* entry = nullptr;
        std::vector<std::string> children;
        std::optional<std::string> label;
        std::optional<std::string> labelTimestamp;
      };
      std::map<std::string, Node> nodes;
      std::vector<std::string> order;
      std::vector<std::string> roots;
      std::map<std::string, std::pair<std::string, std::string>> labels;
      for (const auto& entry : entries) {
        if (entry.type == "label") {
          const std::string target = entry.stringField("targetId");
          const Json* label = entry.raw.find("label");
          if (label && label->isString() && !label->asString().empty()) {
            labels[target] = {label->asString(), entry.timestamp};
          } else {
            labels.erase(target);
          }
        }
      }
      for (const auto& entry : entries) {
        Node node;
        node.entry = &entry;
        auto found = labels.find(entry.id);
        if (found != labels.end()) {
          node.label = found->second.first;
          node.labelTimestamp = found->second.second;
        }
        nodes[entry.id] = std::move(node);
        order.push_back(entry.id);
      }
      for (const auto& entry : entries) {
        const std::string parentId = entry.parentId ? *entry.parentId : "";
        if (parentId.empty() || parentId == entry.id || !nodes.count(parentId)) {
          roots.push_back(entry.id);
        } else {
          nodes[parentId].children.push_back(entry.id);
        }
      }
      for (auto& kv : nodes) {
        auto& children = kv.second.children;
        std::sort(children.begin(), children.end(), [&](const std::string& a, const std::string& b) {
          return nodes[a].entry->timestamp < nodes[b].entry->timestamp;
        });
      }
      std::function<Json(const std::string&, int)> buildNode = [&](const std::string& nodeId,
                                                                   int depth) -> Json {
        const Node& node = nodes[nodeId];
        Json out = Json::object();
        out.set("entry", node.entry->raw);
        Json children = Json::array();
        if (depth < 2000) {
          for (const auto& child : node.children) children.push(buildNode(child, depth + 1));
        }
        out.set("children", std::move(children));
        if (node.label) out.set("label", *node.label);
        if (node.labelTimestamp) out.set("labelTimestamp", *node.labelTimestamp);
        return out;
      };
      for (const auto& root : roots) tree.push(buildNode(root, 0));
    }
    Json data = Json::object();
    data.set("tree", std::move(tree));
    if (session_ && session_->leafId()) data.set("leafId", *session_->leafId());
    else data.set("leafId", Json());
    data.set("branchSummarySkipPrompt", config_.branchSummarySkipPrompt);
    emitSuccess(id, "get_tree", &data);
  }

  void handleGetLastAssistantText(const std::optional<Json>& id) {
    Json text = Json();
    const auto messages = agent_->messages();
    for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
      if (it->role != AgentMessage::Role::Assistant || !it->assistant) continue;
      const auto& message = *it->assistant;
      bool hasText = false;
      std::string collected;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          collected += block.text;
          if (!trimAscii(block.text).empty()) hasText = true;
        }
      }
      if (message.stopReason != pi::ai::StopReason::Stop && !hasText) continue;
      const std::string trimmed = trimAscii(collected);
      if (!trimmed.empty()) text = trimmed;
      break;
    }
    Json data = Json::object();
    data.set("text", std::move(text));
    emitSuccess(id, "get_last_assistant_text", &data);
  }

  bool setSessionLabel(const std::string& entryId, std::optional<std::string> label,
                       std::string* error) {
    if (!session_ || !sessionActive_) {
      if (error) *error = "No active session";
      return false;
    }
    if (entryId.empty() || !session_->findEntry(entryId)) {
      if (error) *error = "Entry not found: " + entryId;
      return false;
    }
    if (label && label->empty()) label.reset();
    try {
      persistEntry(session_->appendLabel(entryId, label));
    } catch (const std::exception& ex) {
      if (error) *error = ex.what();
      return false;
    }
    refreshPluginSnapshot();
    return true;
  }

  void handleSetLabel(const std::optional<Json>& id, const Json& command) {
    const std::string entryId = command.stringOr("entryId");
    std::optional<std::string> label;
    if (const Json* value = command.find("label"); value && value->isString()) {
      label = value->asString();
    } else if (value && !value->isNull()) {
      emitError(id, "set_label", "Invalid arguments: 'label' must be a string");
      return;
    }
    std::string error;
    if (!setSessionLabel(entryId, label, &error)) {
      emitError(id, "set_label", error);
      return;
    }
    emitSuccess(id, "set_label");
  }

  void handleGetShortcuts(const std::optional<Json>& id) {
    Json shortcuts = Json::array();
    if (pluginHost_) {
      for (const auto& item : pluginHost_->registeredShortcuts()) shortcuts.push(item);
    }
    Json data = Json::object();
    data.set("shortcuts", std::move(shortcuts));
    emitSuccess(id, "get_shortcuts", &data);
  }

  void handleInvokeShortcut(const std::optional<Json>& id, const Json& command) {
    const std::string key = command.stringOr("shortcut");
    if (key.empty()) {
      emitError(id, "invoke_shortcut", "Missing shortcut key");
      return;
    }
    Json context = Json::object();
    if (const Json* value = command.find("context"); value && value->isObject()) {
      context = *value;
    }
    Json result = pluginHost_ ? pluginHost_->invokeShortcut(key, context) : Json();
    if (result.isObject()) {
      const std::string error = result.stringOr("error");
      if (!error.empty()) {
        emitError(id, "invoke_shortcut", error);
        return;
      }
    }
    emitSuccess(id, "invoke_shortcut", result.isNull() ? nullptr : &result);
  }

  void handleSetSessionName(const std::optional<Json>& id, const Json& command) {
    const Json* nameValue = command.find("name");
    if (!nameValue || !nameValue->isString()) {
      emitError(id, "set_session_name", "Invalid arguments: 'name' must be a string");
      return;
    }
    std::string name = trimAscii(nameValue->asString());
    if (name.empty()) {
      emitError(id, "set_session_name", "Session name cannot be empty");
      return;
    }
    std::string cleaned;
    for (char c : name) {
      if (c == '\r' || c == '\n') {
        if (!cleaned.empty() && cleaned.back() != ' ') cleaned.push_back(' ');
      } else {
        cleaned.push_back(c);
      }
    }
    name = trimAscii(cleaned);
    sessionName_ = name;
    if (session_ && sessionActive_) {
      persistEntry(session_->appendSessionInfo(name));
    }
    Json event = Json::object();
    refreshPluginSnapshot();
    event.set("type", "session_info_changed");
    event.set("name", name);
    emitLine(event);
    emitSuccess(id, "set_session_name");
  }

  void handleGetCacheWarmingStatus(const std::optional<Json>& id) {
    Json data = Json::object();
    data.set("mode", config_.cacheWarming);
    data.set("cacheWarming", cacheWarmingStatusJson());
    emitSuccess(id, "get_cache_warming_status", &data);
  }

  void handleGetSessionStats(const std::optional<Json>& id) {
    int64_t userMessages = 0;
    int64_t assistantMessages = 0;
    int64_t toolCalls = 0;
    int64_t toolResults = 0;
    int64_t totalMessages = 0;
    // Independent usage totals model (upstream `usage-totals.ts`).
    pi::session::UsageTotals usageTotals = pi::session::createUsageTotals();
    auto addUsage = [&](const Json& usage) { pi::session::addUsageToTotals(&usageTotals, usage); };
    if (session_) {
      for (const auto& entry : session_->entries()) {
        if (entry.type == "usage") {
          if (const Json* usage = entry.raw.find("usage"); usage && usage->isObject()) addUsage(*usage);
        } else if ((entry.type == "branch_summary" || entry.type == "compaction")) {
          if (const Json* usage = entry.raw.find("usage"); usage && usage->isObject()) addUsage(*usage);
        }
        if (entry.type != "message") continue;
        totalMessages++;
        const Json* message = entry.message();
        if (!message || !message->isObject()) continue;
        const std::string role = message->stringOr("role");
        if (role == "user") {
          userMessages++;
        } else if (role == "toolResult") {
          toolResults++;
          if (const Json* usage = message->find("usage"); usage && usage->isObject()) addUsage(*usage);
        } else if (role == "assistant") {
          assistantMessages++;
          if (const Json* content = message->find("content"); content && content->isArray()) {
            for (const auto& block : content->asArray()) {
              if (block.isObject() && block.stringOr("type") == "toolCall") toolCalls++;
            }
          }
          if (const Json* usage = message->find("usage"); usage && usage->isObject()) addUsage(*usage);
        }
      }
    }
    Json data = Json::object();
    if (!sessionFile_.empty()) data.set("sessionFile", sessionFile_);
    data.set("sessionId", session_ ? session_->sessionId() : config_.sessionId);
    data.set("userMessages", userMessages);
    data.set("assistantMessages", assistantMessages);
    data.set("toolCalls", toolCalls);
    data.set("toolResults", toolResults);
    data.set("totalMessages", totalMessages);
    Json tokens = Json::object();
    tokens.set("input", usageTotals.input);
    tokens.set("output", usageTotals.output);
    tokens.set("cacheRead", usageTotals.cacheRead);
    tokens.set("cacheWrite", usageTotals.cacheWrite);
    tokens.set("total", usageTotals.tokens());
    data.set("tokens", std::move(tokens));
    data.set("cost", usageTotals.cost);
    if (session_) {
      // Cost/token totals per provider/model actually used.
      Json breakdown = Json::array();
      for (const auto& row : pi::session::getUsageCostBreakdown(session_->entries())) {
        Json item = Json::object();
        item.set("key", row.key);
        item.set("cost", row.cost);
        item.set("tokens", row.tokens);
        breakdown.push(std::move(item));
      }
      data.set("costBreakdown", std::move(breakdown));
    }
    const auto model = agent_->model();
    if (!model.id.empty() && model.contextWindow > 0) {
      bool usageUnknown = false;
      if (session_) {
        const auto path = session_->pathToLeaf();
        size_t latestCompaction = path.size();
        for (size_t i = 0; i < path.size(); ++i) {
          if (path[i]->type == "compaction") latestCompaction = i;
        }
        if (latestCompaction < path.size()) {
          bool hasPost = false;
          for (size_t i = latestCompaction + 1; i < path.size(); ++i) {
            const auto* entry = path[i];
            if (!entry->isMessage() || entry->messageRole() != "assistant") continue;
            const Json* message = entry->message();
            if (!message) continue;
            const std::string stop = message->stringOr("stopReason");
            if (stop == "aborted" || stop == "error") continue;
            const Json* usage = message->find("usage");
            if (usage && usage->isObject()) {
              const int64_t contextTokens = usage->intOr("input", 0) +
                                            usage->intOr("cacheRead", 0) +
                                            usage->intOr("cacheWrite", 0) +
                                            usage->intOr("output", 0);
              if (contextTokens > 0) hasPost = true;
            }
          }
          usageUnknown = !hasPost;
        }
      }
      Json contextUsage = Json::object();
      if (usageUnknown) {
        contextUsage.set("tokens", Json());
        contextUsage.set("contextWindow", model.contextWindow);
        contextUsage.set("percent", Json());
      } else {
        int64_t tokensEstimate = pi::session::estimateContextTokens(agent_->messages());
        if (systemMessageJson_) {
          tokensEstimate += pi::session::estimateTokens(*systemMessageJson_);
        }
        contextUsage.set("tokens", tokensEstimate);
        contextUsage.set("contextWindow", model.contextWindow);
        contextUsage.set("percent", static_cast<double>(tokensEstimate) * 100.0 /
                                       static_cast<double>(model.contextWindow));
      }
      data.set("contextUsage", std::move(contextUsage));
    }
    const std::string billingLabel = currentBillingLabel();
    if (!billingLabel.empty()) data.set("billingLabel", billingLabel);
    emitSuccess(id, "get_session_stats", &data);
  }

  bool buildTrustStatusJson(Json* data, std::string* error) const {
    pi::runtime::ProjectTrustStore store(config_.agentDir);
    std::string trustError;
    const auto entry = store.getEntry(config_.cwd, &trustError);
    if (!trustError.empty()) {
      if (error) *error = trustError;
      return false;
    }
    Json result = Json::object();
    result.set("cwd", config_.cwd);
    result.set("projectTrusted", config_.projectTrusted);
    result.set("hasTrustRequiringProjectResources",
               pi::runtime::hasTrustRequiringProjectResources(config_.cwd));
    if (entry) {
      Json saved = Json::object();
      saved.set("path", entry->path);
      saved.set("decision", entry->decision);
      result.set("savedDecision", std::move(saved));
    } else {
      result.set("savedDecision", nullptr);
    }
    Json options = Json::array();
    for (const auto& option : pi::runtime::projectTrustOptions(config_.cwd)) {
      Json item = Json::object();
      item.set("label", option.label);
      item.set("trusted", option.trusted);
      if (!option.savedPath.empty()) item.set("savedPath", option.savedPath);
      Json updates = Json::array();
      for (const auto& update : option.updates) {
        Json updateJson = Json::object();
        updateJson.set("path", update.path);
        if (update.decision.has_value()) updateJson.set("decision", *update.decision);
        else updateJson.set("decision", nullptr);
        updates.push(std::move(updateJson));
      }
      item.set("updates", std::move(updates));
      options.push(std::move(item));
    }
    result.set("options", std::move(options));
    *data = std::move(result);
    return true;
  }

  void handleGetTrustStatus(const std::optional<Json>& id) {
    Json data = Json::object();
    std::string trustError;
    if (!buildTrustStatusJson(&data, &trustError)) {
      emitError(id, "get_trust_status", trustError);
      return;
    }
    emitSuccess(id, "get_trust_status", &data);
  }

  void handleSetProjectTrust(const std::optional<Json>& id, const Json& command) {
    const Json* updatesValue = command.find("updates");
    if (!updatesValue || !updatesValue->isArray()) {
      emitError(id, "set_project_trust", "Invalid arguments: 'updates' must be an array");
      return;
    }
    std::vector<pi::runtime::ProjectTrustUpdate> updates;
    for (const auto& item : updatesValue->asArray()) {
      if (!item.isObject()) {
        emitError(id, "set_project_trust", "Invalid trust update: expected an object");
        return;
      }
      const Json* pathValue = item.find("path");
      if (!pathValue || !pathValue->isString() || pathValue->asString().empty()) {
        emitError(id, "set_project_trust", "Invalid trust update: 'path' must be a string");
        return;
      }
      pi::runtime::ProjectTrustUpdate update;
      update.path = pathValue->asString();
      if (const Json* decision = item.find("decision"); decision) {
        if (decision->isBool()) {
          update.decision = decision->asBool();
        } else if (decision->isNull()) {
          update.decision = std::nullopt;
        } else {
          emitError(id, "set_project_trust",
                    "Invalid trust update: 'decision' must be a boolean or null");
          return;
        }
      }
      updates.push_back(std::move(update));
    }
    pi::runtime::ProjectTrustStore store(config_.agentDir);
    std::string trustError;
    if (!store.setMany(updates, &trustError)) {
      emitError(id, "set_project_trust",
                trustError.empty() ? "Failed to update trust store" : trustError);
      return;
    }
    Json data = Json::object();
    data.set("trusted", command.boolOr("trusted", false));
    data.set("path", store.path().string());
    emitSuccess(id, "set_project_trust", &data);
  }

  // Uploads the session to the Radius gateway as an artifact. Returns false
  // with `error` when Radius is not configured or the upload fails.
  bool shareSessionViaRadius(std::string* url, std::string* error) {
    pi::runtime::AuthStore authStore(std::filesystem::path(config_.agentDir) / "auth.json");
    pi::runtime::ResolveOptions options;
    options.minExpiryMs = 5 * 60 * 1000;
    const pi::runtime::ResolvedCredential credential = pi::runtime::resolveProviderCredential(
        "radius", authStore, pi::runtime::builtinOAuthFlows(), options);
    if (credential.status != pi::runtime::CredentialStatus::Ready || credential.value.empty()) {
      if (error) {
        *error = credential.error.empty()
                     ? "Radius authentication is not configured. Run '/login radius' first."
                     : credential.error;
      }
      return false;
    }
    const std::string gateway = pi::runtime::resolveRadiusGatewayUrl(options.configuredBaseUrl);
    pi::ai::PreparedRequest request;
    request.url = gateway + "/v1/artifacts?visibility=organization&title=Pi%20session";
    request.headers = {{"Authorization", "Bearer " + credential.value},
                       {"Content-Type", "application/x-ndjson"}};
    request.body = session_->toJsonl();
    pi::ai::HttpClient client;
    const pi::ai::HttpResult response = client.post(request);
    if (!response.error.empty()) {
      if (error) *error = "Failed to upload Radius artifact: " + response.error;
      return false;
    }
    if (response.status < 200 || response.status >= 300) {
      std::string parseError;
      const Json json = Json::parse(response.body, &parseError);
      std::string message = json.isObject() ? json.stringOr("error") : std::string();
      if (message.empty()) message = "HTTP " + std::to_string(response.status);
      if (error) *error = "Failed to upload Radius artifact: " + message;
      return false;
    }
    std::string parseError;
    const Json json = Json::parse(response.body, &parseError);
    if (!parseError.empty() || !json.isObject()) {
      if (error) *error = "Failed to upload Radius artifact: invalid response";
      return false;
    }
    const Json* artifact = json.find("artifact");
    const std::string canonical =
        artifact && artifact->isObject() ? artifact->stringOr("canonical_url") : std::string();
    if (canonical.empty()) {
      if (error) *error = "Failed to upload Radius artifact: no share URL in the response";
      return false;
    }
    *url = canonical;
    return true;
  }

  bool shareCurrentSession(bool gist, const std::string& output, const std::string& destination,
                           Json* data, std::string* error) {
    if (!session_) {
      if (error) *error = "No active session to share";
      return false;
    }
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      if (running_ || agent_->isStreaming()) {
        if (error) *error = "Cannot share while agent is processing";
        return false;
      }
    }
    // Upstream `sessionShareDestination`: "auto" prefers Radius and falls back
    // to a gist, "gist" always uses a gist, "radius" only uses Radius. An
    // explicit output path means a local export.
    std::string target = gist ? "gist" : (destination.empty() ? "auto" : destination);
    if (!output.empty()) target = "local";
    Json payload = Json::object();
    if (target == "auto" || target == "radius") {
      std::string url;
      std::string radiusError;
      if (shareSessionViaRadius(&url, &radiusError)) {
        payload.set("url", url);
        payload.set("destination", "radius");
        payload.set("sessionId", session_->sessionId());
        *data = std::move(payload);
        return true;
      }
      if (target == "radius") {
        if (error) *error = radiusError;
        return false;
      }
    }
    if (target == "gist" || target == "auto") {
      detail::ShareSessionResult gistResult =
          detail::shareSessionStore(*session_, config_.cwd, output, true);
      if (gistResult.ok) {
        payload.set("path", gistResult.path);
        payload.set("url", gistResult.url);
        payload.set("destination", "gist");
        payload.set("sessionId", session_->sessionId());
        *data = std::move(payload);
        return true;
      }
      if (target == "gist") {
        if (error) *error = gistResult.error.empty() ? "Failed to share session" : gistResult.error;
        return false;
      }
      // "auto" without a working GitHub CLI: fall back to a local export.
      detail::ShareSessionResult local =
          detail::shareSessionStore(*session_, config_.cwd, output, false);
      if (!local.ok) {
        if (error) *error = local.error.empty() ? "Failed to share session" : local.error;
        return false;
      }
      payload.set("path", local.path);
      payload.set("destination", "local");
      payload.set("fallback", "local");
      payload.set("sessionId", session_->sessionId());
      *data = std::move(payload);
      return true;
    }
    // Local export (an explicit output path).
    detail::ShareSessionResult local =
        detail::shareSessionStore(*session_, config_.cwd, output, false);
    if (!local.ok) {
      if (error) *error = local.error.empty() ? "Failed to share session" : local.error;
      return false;
    }
    payload.set("path", local.path);
    payload.set("destination", "local");
    payload.set("sessionId", session_->sessionId());
    *data = std::move(payload);
    return true;
  }

  void handleShareSession(const std::optional<Json>& id, const Json& command) {
    const bool gist = command.boolOr("gist", false);
    const std::string output = command.stringOr("output");
    const std::string requested = command.stringOr("destination");
    const std::string destination = requested.empty() ? config_.sessionShareDestination : requested;
    Json data = Json::object();
    std::string shareError;
    if (!shareCurrentSession(gist, output, destination, &data, &shareError)) {
      emitError(id, "share_session", shareError);
      return;
    }
    emitSuccess(id, "share_session", &data);
  }

  void handleExportHtml(const std::optional<Json>& id, const Json& command) {
    if (!session_ || sessionFile_.empty()) {
      emitError(id, "export_html", "Cannot export in-memory session to HTML");
      return;
    }
    std::error_code existsEc;
    if (!std::filesystem::exists(sessionFile_, existsEc)) {
      emitError(id, "export_html", "Nothing to export yet - start a conversation first");
      return;
    }
    std::filesystem::path outputPath;
    if (const Json* value = command.find("outputPath"); value && value->isString()) {
      outputPath = value->asString();
      if (outputPath.is_relative()) outputPath = std::filesystem::path(config_.cwd) / outputPath;
    } else {
      std::string stem = std::filesystem::path(sessionFile_).stem().string();
      outputPath = std::filesystem::path(config_.cwd) / ("pi-cpp-session-" + stem + ".html");
    }
    outputPath = std::filesystem::absolute(outputPath, existsEc).lexically_normal();
    std::string html = generateSessionHtml(*session_);
    std::string error;
    if (!writeTextFile(outputPath, html, &error)) {
      emitError(id, "export_html", error);
      return;
    }
    Json data = Json::object();
    data.set("path", outputPath.string());
    emitSuccess(id, "export_html", &data);
  }

  void handleGetMcpStatus(const std::optional<Json>& id) {
    Json data = mcp_ ? mcp_->statusJson() : Json::object();
    if (!data.isObject()) data = Json::object();
    if (!data.has("servers")) data.set("servers", Json::array());
    if (!data.has("serverCount")) data.set("serverCount", static_cast<int64_t>(0));
    if (!data.has("toolCount")) data.set("toolCount", static_cast<int64_t>(0));
    emitSuccess(id, "get_mcp_status", &data);
  }

  void handleGetCommands(const std::optional<Json>& id) {
    Json commands = Json::array();
    if (pluginHost_) {
      for (const auto& command : pluginHost_->commands()) {
        Json item = Json::object();
        item.set("name", command.name);
        if (!command.description.empty()) item.set("description", command.description);
        if (!command.argumentHint.empty()) item.set("argumentHint", command.argumentHint);
        item.set("source", "extension");
        Json info = Json::object();
        info.set("path", command.manifestPath);
        info.set("source", "local");
        info.set("scope", command.scope);
        info.set("origin", "top-level");
        std::error_code ec;
        std::filesystem::path baseDir = std::filesystem::path(command.manifestPath).parent_path();
        if (!baseDir.empty()) {
          info.set("baseDir", std::filesystem::absolute(baseDir, ec).lexically_normal().string());
        }
        item.set("sourceInfo", std::move(info));
        commands.push(std::move(item));
      }
    }
    for (const auto& tpl : promptTemplates_.templates()) {
      Json item = Json::object();
      item.set("name", tpl.name);
      if (!tpl.description.empty()) item.set("description", tpl.description);
      item.set("source", "prompt");
      Json info = Json::object();
      info.set("path", tpl.filePath);
      info.set("source", tpl.source);
      info.set("scope", tpl.scope);
      info.set("origin", "top-level");
      if (!tpl.baseDir.empty()) info.set("baseDir", tpl.baseDir);
      item.set("sourceInfo", std::move(info));
      commands.push(std::move(item));
    }
    // `enableSkillCommands` gates discovery only; typing `/skill:<name>` still
    // expands (upstream `_expandSkillCommand` ignores the setting).
    if (config_.enableSkillCommands) {
      const std::filesystem::path cwdAbs =
          std::filesystem::absolute(std::filesystem::path(config_.cwd)).lexically_normal();
      for (const auto& skill : skills_.skills()) {
        Json item = Json::object();
        item.set("name", "skill:" + skill.name);
        if (!skill.description.empty()) item.set("description", skill.description);
        item.set("source", "skill");
        Json info = Json::object();
        info.set("path", skill.filePath);
        info.set("source", "local");
        std::string scope = "user";
        std::error_code ec;
        const std::filesystem::path skillAbs =
            std::filesystem::absolute(std::filesystem::path(skill.filePath), ec).lexically_normal();
        const std::string cwdPrefix = cwdAbs.string() + "/";
        if (!ec && skillAbs.string().rfind(cwdPrefix, 0) == 0) scope = "project";
        info.set("scope", scope);
        info.set("origin", "top-level");
        if (!skill.baseDir.empty()) info.set("baseDir", skill.baseDir);
        item.set("sourceInfo", std::move(info));
        commands.push(std::move(item));
      }
    }
    Json data = Json::object();
    data.set("commands", std::move(commands));
    emitSuccess(id, "get_commands", &data);
  }

  std::string bashExecutionText(const std::string& command, const pi::tools::BashCommandResult& result) {
    std::string text = "Ran `" + command + "`\\n";
    if (!result.output.empty()) {
      text += "```\\n" + result.output + "\\n```";
    } else {
      text += "(no output)";
    }
    if (result.cancelled) {
      text += "\\n\\n(command cancelled)";
    } else if (result.exitCode && *result.exitCode != 0) {
      text += "\\n\\nCommand exited with code " + std::to_string(*result.exitCode);
    }
    if (result.truncated) {
      if (result.fullOutputPath && !result.fullOutputPath->empty()) {
        text += "\\n\\n[Output truncated. Full output: " + *result.fullOutputPath + "]";
      } else if (result.fullOutputError && !result.fullOutputError->empty()) {
        text += "\\n\\n[Output truncated. Could not save the full output: " + *result.fullOutputError + "]";
      } else {
        text += "\\n\\n[Output truncated]";
      }
    }
    return text;
  }

  struct PreparedMediaJob {
    bool isImage = false;
    pi::ai::Model model;
    std::vector<pi::ai::ContentBlock> input;
    pi::ai::ImagesOptions imagesOptions;
    pi::ai::ClassifierContext context;
    pi::ai::ClassifierOptions classifierOptions;
  };

  struct MediaTask {
    std::string taskId;
    std::string command;
    std::optional<Json> requestId;
    std::string requestIdText;
    bool async = false;
    bool emitEvents = false;
    PreparedMediaJob prepared;
    std::shared_ptr<CancelToken> cancel = std::make_shared<CancelToken>();
    std::string status = "queued";
    int64_t createdAt = 0;
    int64_t startedAt = 0;
    int64_t finishedAt = 0;
    Json result;
    std::string error;
  };

  PreparedMediaJob prepareGenerateImages(const Json& command) {
    PreparedMediaJob job;
    job.isImage = true;
    if (const Json* prompt = command.find("prompt"); prompt && !prompt->isNull()) {
      if (!prompt->isString()) throw std::runtime_error("Invalid arguments: 'prompt' must be a string");
      if (!prompt->asString().empty()) {
        job.input.push_back(pi::ai::ContentBlock::makeText(prompt->asString()));
      }
    }
    if (const Json* rawInput = command.find("input"); rawInput && !rawInput->isNull()) {
      std::vector<pi::ai::ContentBlock> parsed;
      std::string parseError;
      if (!detail::parseMediaInputBlocks(*rawInput, &parsed, &parseError)) {
        throw std::runtime_error(parseError);
      }
      job.input.insert(job.input.end(), parsed.begin(), parsed.end());
    }
    if (job.input.empty()) {
      throw std::runtime_error("Invalid arguments: 'prompt' or non-empty 'input' is required");
    }
    const std::string modelArg = command.has("model") ? command.stringOr("model")
                                                       : command.stringOr("modelId");
    detail::ResolvedMediaModel selection;
    std::string resolveError;
    if (!detail::resolveMediaModel(config_.registry, config_.disabledProviders, "image",
                                   command.stringOr("provider"), modelArg, &selection,
                                   &resolveError)) {
      throw std::runtime_error(resolveError);
    }
    job.model = *selection.model;
    pi::ai::ImagesOptions& options = job.imagesOptions;
    if (selection.provider) {
      options.apiKey = selection.provider->apiKey.empty()
                           ? pi::ai::resolveApiKey(*selection.provider)
                           : selection.provider->apiKey;
      options.headers = detail::mediaProviderHeaders(*selection.provider);
    }
    if (const Json* aspect = command.find("aspectRatio"); aspect && aspect->isString() &&
                                                             !aspect->asString().empty()) {
      options.aspectRatio = aspect->asString();
    }
    if (const Json* size = command.find("size"); size && size->isString() &&
                                                     !size->asString().empty()) {
      options.size = size->asString();
    }
    const std::string requestedSession = command.stringOr("sessionId");
    const std::string sessionId =
        !requestedSession.empty() ? requestedSession
                                  : (session_ ? session_->sessionId() : config_.sessionId);
    if (!sessionId.empty()) options.sessionId = sessionId;
    if (const Json* metadata = command.find("metadata"); metadata && !metadata->isNull()) {
      if (!metadata->isObject()) throw std::runtime_error("Invalid arguments: 'metadata' must be an object");
      options.metadata = *metadata;
    }
    if (const Json* timeout = command.find("timeoutMs"); timeout && !timeout->isNull()) {
      if (!timeout->isNumber() || timeout->asDouble() <= 0) {
        throw std::runtime_error("Invalid arguments: 'timeoutMs' must be a positive number");
      }
      options.timeoutMs = static_cast<long>(timeout->asDouble());
    }
    return job;
  }

  PreparedMediaJob prepareClassify(const Json& command) {
    PreparedMediaJob job;
    job.isImage = false;
    Json contextJson = Json::object();
    if (const Json* context = command.find("context"); context && !context->isNull()) {
      if (!context->isObject()) throw std::runtime_error("Invalid arguments: 'context' must be an object");
      contextJson = *context;
    } else {
      for (const char* key : {"state", "images", "questions"}) {
        if (const Json* value = command.find(key); value && !value->isNull()) {
          contextJson.set(key, *value);
        }
      }
    }
    std::string parseError;
    if (!detail::parseClassifierContextJson(contextJson, &job.context, &parseError)) {
      throw std::runtime_error(parseError);
    }
    const std::string modelArg = command.has("model") ? command.stringOr("model")
                                                       : command.stringOr("modelId");
    detail::ResolvedMediaModel selection;
    std::string resolveError;
    if (!detail::resolveMediaModel(config_.registry, config_.disabledProviders, "classifier",
                                   command.stringOr("provider"), modelArg, &selection,
                                   &resolveError)) {
      throw std::runtime_error(resolveError);
    }
    job.model = *selection.model;
    pi::ai::ClassifierOptions& options = job.classifierOptions;
    if (selection.provider) {
      options.apiKey = selection.provider->apiKey.empty()
                           ? pi::ai::resolveApiKey(*selection.provider)
                           : selection.provider->apiKey;
      options.headers = detail::mediaProviderHeaders(*selection.provider);
      options.env = selection.provider->env;
    }
    const std::string requestedSession = command.stringOr("sessionId");
    const std::string sessionId =
        !requestedSession.empty() ? requestedSession
                                  : (session_ ? session_->sessionId() : config_.sessionId);
    if (!sessionId.empty()) options.sessionId = sessionId;
    if (const Json* temperature = command.find("temperature");
        temperature && !temperature->isNull()) {
      if (!temperature->isNumber() || temperature->asDouble() <= 0) {
        throw std::runtime_error("Invalid arguments: 'temperature' must be a positive number");
      }
      options.temperature = temperature->asDouble();
    }
    if (const Json* timeout = command.find("timeoutMs"); timeout && !timeout->isNull()) {
      if (!timeout->isNumber() || timeout->asDouble() <= 0) {
        throw std::runtime_error("Invalid arguments: 'timeoutMs' must be a positive number");
      }
      options.timeoutMs = static_cast<long>(timeout->asDouble());
    }
    return job;
  }

  // Blocking provider call; always invoked on a media worker thread for RPC
  // requests (or inline for the plugin host bridge).
  Json executePreparedMediaJob(const PreparedMediaJob& job,
                               const std::function<bool()>& isCancelled) {
    if (job.isImage) {
      pi::ai::ImagesOptions options = job.imagesOptions;
      options.isCancelled = isCancelled;
      pi::ai::AssistantImages images = pi::ai::generateImages(job.model, job.input, options);
      if (images.stopReason != pi::ai::StopReason::Stop) {
        throw std::runtime_error(images.errorMessage.value_or("Image generation failed"));
      }
      return pi::ai::assistantImagesToJson(images);
    }
    pi::ai::ClassifierOptions options = job.classifierOptions;
    options.isCancelled = isCancelled;
    pi::ai::ClassifierResult result = pi::ai::classify(job.model, job.context, options);
    if (result.stopReason != pi::ai::StopReason::Stop) {
      throw std::runtime_error(result.errorMessage.value_or("Classification failed"));
    }
    return result.toJson();
  }

  Json performGenerateImages(const Json& command) {
    PreparedMediaJob job = prepareGenerateImages(command);
    return executePreparedMediaJob(job, {});
  }

  Json performClassify(const Json& command) {
    PreparedMediaJob job = prepareClassify(command);
    return executePreparedMediaJob(job, {});
  }

  Json mediaTaskSnapshotLocked(const MediaTask& task) const {
    Json out = Json::object();
    out.set("taskId", task.taskId);
    out.set("command", task.command);
    out.set("status", task.status);
    out.set("async", task.async);
    if (!task.requestIdText.empty()) out.set("requestId", task.requestIdText);
    out.set("createdAt", task.createdAt);
    if (task.startedAt > 0) out.set("startedAt", task.startedAt);
    if (task.finishedAt > 0) {
      out.set("finishedAt", task.finishedAt);
      const int64_t started = task.startedAt > 0 ? task.startedAt : task.createdAt;
      out.set("durationMs", task.finishedAt - started);
    }
    if (task.status == "completed") out.set("result", task.result);
    if (!task.error.empty()) out.set("error", task.error);
    return out;
  }

  Json mediaTaskSnapshot(const std::shared_ptr<MediaTask>& task) {
    std::lock_guard<std::mutex> lock(mediaMutex_);
    return mediaTaskSnapshotLocked(*task);
  }

  std::shared_ptr<MediaTask> createMediaTask(const std::string& commandName,
                                             const std::optional<Json>& id,
                                             PreparedMediaJob prepared, bool asyncMode,
                                             bool emitProgress) {
    auto task = std::make_shared<MediaTask>();
    task->command = commandName;
    task->requestId = id;
    if (id) task->requestIdText = id->isString() ? id->asString() : id->dump();
    task->async = asyncMode;
    task->emitEvents = emitProgress;
    task->prepared = std::move(prepared);
    std::lock_guard<std::mutex> lock(mediaMutex_);
    task->taskId = "media-" + std::to_string(nextMediaTaskId_++);
    task->createdAt = nowMs();
    // Bound memory/result retention: evict the oldest finished task once the
    // registry reaches the cap. Running/queued tasks are never evicted.
    constexpr size_t kMaxRetainedMediaTasks = 32;
    while (mediaTasks_.size() >= kMaxRetainedMediaTasks) {
      auto oldest = mediaTasks_.end();
      for (auto it = mediaTasks_.begin(); it != mediaTasks_.end(); ++it) {
        const std::string& status = it->second->status;
        if (status == "queued" || status == "running") continue;
        if (oldest == mediaTasks_.end() ||
            it->second->createdAt < oldest->second->createdAt) {
          oldest = it;
        }
      }
      if (oldest == mediaTasks_.end()) break;
      mediaTasks_.erase(oldest);
    }
    mediaTasks_[task->taskId] = task;
    ++activeMediaCount_;
    return task;
  }

  std::shared_ptr<MediaTask> findMediaTask(const Json& command) {
    const std::string taskId = command.stringOr("taskId");
    const std::string requestId = command.stringOr("requestId");
    std::lock_guard<std::mutex> lock(mediaMutex_);
    if (!taskId.empty()) {
      auto it = mediaTasks_.find(taskId);
      return it == mediaTasks_.end() ? nullptr : it->second;
    }
    if (!requestId.empty()) {
      std::shared_ptr<MediaTask> found;
      for (const auto& kv : mediaTasks_) {
        if (kv.second->requestIdText == requestId) {
          if (!found || kv.second->createdAt >= found->createdAt) found = kv.second;
        }
      }
      return found;
    }
    return nullptr;
  }

  void emitMediaTaskUpdate(const std::shared_ptr<MediaTask>& task) {
    Json event;
    {
      std::lock_guard<std::mutex> lock(mediaMutex_);
      if (!task->async && !task->emitEvents) return;
      event = mediaTaskSnapshotLocked(*task);
    }
    event.set("type", "media_task_update");
    emitLine(event);
  }

  void completeMediaTask(const std::shared_ptr<MediaTask>& task) {
    const Json snapshot = mediaTaskSnapshot(task);
    const std::string status = snapshot.stringOr("status");
    const bool eventsEnabled = task->async || task->emitEvents;
    if (eventsEnabled) {
      Json event = snapshot;
      event.set("type", "media_task_update");
      emitLine(event);
    }
    if (!task->async) {
      if (status == "completed") {
        const Json* result = snapshot.find("result");
        emitSuccess(task->requestId, task->command, result);
      } else {
        std::string message = snapshot.stringOr("error");
        if (message.empty()) {
          message = status == "cancelled" ? "Request cancelled" : "Media request failed";
        }
        emitError(task->requestId, task->command, message);
      }
    }
    {
      std::lock_guard<std::mutex> lock(mediaMutex_);
      --activeMediaCount_;
    }
    mediaCv_.notify_all();
  }

  void runMediaTask(std::shared_ptr<MediaTask> task) {
    bool startCancelled = false;
    {
      std::lock_guard<std::mutex> lock(mediaMutex_);
      if (task->cancel->isCancelled()) {
        task->status = "cancelled";
        task->error = "Request cancelled";
        task->finishedAt = nowMs();
        startCancelled = true;
      } else {
        task->status = "running";
        task->startedAt = nowMs();
      }
    }
    if (startCancelled) {
      completeMediaTask(task);
      return;
    }
    emitMediaTaskUpdate(task);
    Json result;
    std::string error;
    bool cancelled = false;
    try {
      result = executePreparedMediaJob(task->prepared,
                                       [task]() { return task->cancel->isCancelled(); });
      if (task->cancel->isCancelled()) cancelled = true;
    } catch (const std::exception& err) {
      if (task->cancel->isCancelled()) {
        cancelled = true;
      } else {
        error = err.what();
      }
    }
    {
      std::lock_guard<std::mutex> lock(mediaMutex_);
      task->finishedAt = nowMs();
      if (cancelled) {
        task->status = "cancelled";
        task->error = "Request cancelled";
      } else if (!error.empty()) {
        task->status = "failed";
        task->error = error;
      } else {
        task->status = "completed";
        task->result = std::move(result);
      }
    }
    completeMediaTask(task);
  }

  void submitMediaTask(const std::shared_ptr<MediaTask>& task, const std::optional<Json>& id) {
    if (task->async) {
      Json data = mediaTaskSnapshot(task);
      emitSuccess(id, task->command, &data);
    }
    try {
      std::thread([this, task]() { runMediaTask(task); }).detach();
    } catch (const std::exception& error) {
      {
        std::lock_guard<std::mutex> lock(mediaMutex_);
        task->status = "failed";
        task->error = std::string("Failed to start media worker: ") + error.what();
        task->finishedAt = nowMs();
      }
      completeMediaTask(task);
    }
  }

  void shutdownMediaTasks() {
    {
      std::lock_guard<std::mutex> lock(mediaMutex_);
      for (auto& kv : mediaTasks_) {
        const std::string& status = kv.second->status;
        if (status == "queued" || status == "running") kv.second->cancel->cancel();
      }
    }
    std::unique_lock<std::mutex> lock(mediaMutex_);
    mediaCv_.wait(lock, [this]() { return activeMediaCount_ == 0; });
  }

  void handleMediaRequest(const std::string& commandName, const std::optional<Json>& id,
                          const Json& command) {
    bool asyncMode = false;
    bool progress = false;
    if (const Json* value = command.find("async"); value && !value->isNull()) {
      if (!value->isBool()) {
        emitError(id, commandName, "Invalid arguments: 'async' must be a boolean");
        return;
      }
      asyncMode = value->asBool();
    }
    if (const Json* value = command.find("progress"); value && !value->isNull()) {
      if (!value->isBool()) {
        emitError(id, commandName, "Invalid arguments: 'progress' must be a boolean");
        return;
      }
      progress = value->asBool();
    }
    PreparedMediaJob job;
    try {
      job = commandName == "generate_images" ? prepareGenerateImages(command)
                                             : prepareClassify(command);
    } catch (const std::exception& error) {
      emitError(id, commandName, error.what());
      return;
    }
    auto task = createMediaTask(commandName, id, std::move(job), asyncMode, progress);
    submitMediaTask(task, id);
  }

  void handleGenerateImages(const std::optional<Json>& id, const Json& command) {
    handleMediaRequest("generate_images", id, command);
  }

  void handleClassify(const std::optional<Json>& id, const Json& command) {
    handleMediaRequest("classify", id, command);
  }

  void handleGetMediaTask(const std::optional<Json>& id, const Json& command) {
    auto task = findMediaTask(command);
    if (!task) {
      emitError(id, "get_media_task", "Media task not found");
      return;
    }
    Json data = mediaTaskSnapshot(task);
    emitSuccess(id, "get_media_task", &data);
  }

  void handleCancelMedia(const std::optional<Json>& id, const Json& command) {
    auto task = findMediaTask(command);
    if (!task) {
      emitError(id, "cancel_media", "Media task not found");
      return;
    }
    bool active = false;
    std::string status;
    {
      std::lock_guard<std::mutex> lock(mediaMutex_);
      status = task->status;
      if (status == "queued" || status == "running") {
        task->cancel->cancel();
        active = true;
      }
    }
    Json data = Json::object();
    data.set("taskId", task->taskId);
    data.set("cancelled", active);
    data.set("status", active ? "cancelling" : status);
    emitSuccess(id, "cancel_media", &data);
  }

  void handleBash(const std::optional<Json>& id, const Json& command) {
    const Json* commandValue = command.find("command");
    if (!commandValue || !commandValue->isString()) {
      emitError(id, "bash", "Invalid arguments: 'command' must be a string");
      return;
    }
    const std::string commandText = commandValue->asString();
    const bool exclude = command.boolOr("excludeFromContext", false);
    auto cancel = std::make_shared<CancelToken>();
    {
      std::lock_guard<std::mutex> lock(bashMutex_);
      bashCancels_.push_back(cancel);
      ++activeBashCount_;
    }
    std::thread([this, id, commandText, exclude, cancel]() {
      pi::tools::BashCommandResult result;
      bool failed = false;
      std::string failure;
      try {
        bool handledByExtension = false;
        auto emitDelta = [&](const std::string& delta) {
          if (delta.empty()) return;
          Json event = Json::object();
          event.set("type", "bash_execution_update");
          if (id) event.set("id", *id);
          event.set("delta", delta);
          emitLine(event);
        };
        if (pluginHost_) {
          Json bashEvent = Json::object();
          bashEvent.set("type", "user_bash");
          bashEvent.set("command", commandText);
          bashEvent.set("cwd", config_.cwd);
          bashEvent.set("excludeFromContext", exclude);
          Json hookResult = pluginHost_->runUserBashHook(bashEvent);
          if (hookResult.isObject()) {
            if (const Json* replacement = hookResult.find("result");
                replacement && replacement->isObject()) {
              result.output = replacement->stringOr("output");
              if (const Json* exitCode = replacement->find("exitCode");
                  exitCode && exitCode->isNumber()) {
                result.exitCode = static_cast<int>(exitCode->asDouble());
              }
              result.cancelled = replacement->boolOr("cancelled", false);
              result.truncated = replacement->boolOr("truncated", false);
              if (const Json* path = replacement->find("fullOutputPath");
                  path && path->isString()) {
                result.fullOutputPath = path->asString();
              }
              if (const Json* err = replacement->find("fullOutputError");
                  err && err->isString()) {
                result.fullOutputError = err->asString();
              }
              handledByExtension = true;
            } else if (const Json* opsHandle = hookResult.find("operationsHandle");
                       opsHandle && opsHandle->isString()) {
              std::string rawOutput;
              auto onChunk = [&](const std::string& chunk) {
                std::string cleaned;
                cleaned.reserve(chunk.size());
                for (char ch : chunk) {
                  if (ch != '\r') cleaned.push_back(ch);
                }
                if (cleaned.empty()) return;
                rawOutput += cleaned;
                emitDelta(cleaned);
              };
              Json opsResult = pluginHost_->executeUserBashOperations(
                  opsHandle->asString(), commandText, config_.cwd, cancel.get(), onChunk);
              const bool cancelled =
                  cancel->isCancelled() || opsResult.boolOr("cancelled", false);
              std::optional<int> exitCode;
              if (!cancelled) {
                if (const Json* code = opsResult.find("exitCode");
                    code && code->isNumber()) {
                  exitCode = static_cast<int>(code->asDouble());
                }
              }
              result = pi::tools::finalizeBashCommandResult(rawOutput, exitCode, cancelled);
              handledByExtension = true;
            } else if (const Json* operations = hookResult.find("operations");
                       operations && !operations->isNull()) {
              throw std::runtime_error(
                  "user_bash custom operations are not supported by pi-cpp; return { result } instead");
            }
          }
        }
        if (!handledByExtension) {
          pi::tools::BashOptions options = bashOptionsForConfig();
          result = pi::tools::executeBashCommand(
              commandText, options, *cancel, emitDelta);
        }
      } catch (const std::exception& error) {
        failed = true;
        failure = error.what();
      }
      if (failed) {
        emitError(id, "bash", failure);
      } else {
        Json data = Json::object();
        data.set("output", result.output);
        if (result.exitCode) data.set("exitCode", *result.exitCode);
        data.set("cancelled", result.cancelled);
        data.set("truncated", result.truncated);
        if (result.fullOutputPath && !result.fullOutputPath->empty()) {
          data.set("fullOutputPath", *result.fullOutputPath);
        }
        if (result.fullOutputError && !result.fullOutputError->empty()) {
          data.set("fullOutputError", *result.fullOutputError);
        }
        const int64_t timestamp = nowMs();
        Json message = Json::object();
        message.set("role", "bashExecution");
        message.set("command", commandText);
        message.set("output", result.output);
        if (result.exitCode) message.set("exitCode", *result.exitCode);
        message.set("cancelled", result.cancelled);
        message.set("truncated", result.truncated);
        if (result.fullOutputPath && !result.fullOutputPath->empty()) {
          message.set("fullOutputPath", *result.fullOutputPath);
        }
        if (result.fullOutputError && !result.fullOutputError->empty()) {
          message.set("fullOutputError", *result.fullOutputError);
        }
        message.set("timestamp", timestamp);
        if (exclude) message.set("excludeFromContext", true);
        if (sessionActive_ && session_) {
          persistEntry(session_->appendMessage(message));
        }
        if (!exclude) {
          auto messages = agent_->messages();
          AgentMessage userMessage =
              AgentMessage::makeUser(bashExecutionText(commandText, result));
          userMessage.timestamp = timestamp;
          messages.push_back(std::move(userMessage));
          agent_->setMessages(std::move(messages));
        }
        emitSuccess(id, "bash", &data);
      }
      {
        std::lock_guard<std::mutex> lock(bashMutex_);
        for (auto it = bashCancels_.begin(); it != bashCancels_.end(); ++it) {
          if (it->get() == cancel.get()) {
            bashCancels_.erase(it);
            break;
          }
        }
        --activeBashCount_;
      }
      bashCv_.notify_all();
    }).detach();
  }

  void handleAbortBash(const std::optional<Json>& id) {
    std::vector<std::shared_ptr<CancelToken>> cancels;
    {
      std::lock_guard<std::mutex> lock(bashMutex_);
      cancels = bashCancels_;
    }
    for (const auto& cancel : cancels) cancel->cancel();
    emitSuccess(id, "abort_bash");
  }

  void updateSystemMessageFromContext(const pi::session::SessionContext& ctx) {
    Json systemJson = Json::object();
    systemJson.set("role", "system");
    systemJson.set("content", ctx.systemContent.empty() ? ctx.systemPrompt : ctx.systemContent);
    Json sections = Json::object();
    for (const auto& kv : ctx.sections) sections.set(kv.first, kv.second);
    systemJson.set("sections", std::move(sections));
    systemJson.set("timestamp", nowMs());
    systemMessageJson_ = std::move(systemJson);
    systemMessageTimestamp_ = nowMs();
    systemMessageEmitted_ = true;
    systemMessageInTranscript_ = true;
    sessionSystemPersisted_ = true;
  }

  void emitCompactionStart(const std::string& reason) {
    Json event = Json::object();
    event.set("type", "compaction_start");
    event.set("reason", reason);
    emitLine(event);
  }

  void emitCompactionFailure(const std::string& reason, const std::string& errorMessage) {
    Json event = Json::object();
    event.set("type", "compaction_end");
    event.set("reason", reason);
    event.set("aborted", false);
    event.set("willRetry", false);
    event.set("errorMessage", errorMessage);
    emitLine(event);
  }

  void emitSessionCompactFailed(const std::string& reason, const std::string& errorMessage,
                                bool aborted, bool willRetry, bool fromExtension) {
    Json payload = Json::object();
    payload.set("type", "session_compact_failed");
    payload.set("reason", reason);
    payload.set("aborted", aborted);
    payload.set("willRetry", willRetry);
    payload.set("fromExtension", fromExtension);
    if (!aborted && !errorMessage.empty()) payload.set("errorMessage", errorMessage);
    emitExtensionEvent("session_compact_failed", payload);
  }

  pi::tools::BashOptions bashOptionsForConfig() const {
    return bashOptionsForConfig(config_);
  }

  pi::session::CompactionSettings effectiveCompactionSettings() const {
    pi::session::CompactionSettings settings = config_.compaction;
    const auto model = agent_ ? agent_->model() : config_.model;
    if (model.contextWindow > 0) settings.contextWindow = model.contextWindow;
    const std::string key = model.provider + "/" + model.id;
    const auto found = config_.compactionModelOverrides.find(key);
    if (found != config_.compactionModelOverrides.end()) {
      if (found->second.reserveTokens) settings.reserveTokens = *found->second.reserveTokens;
      if (found->second.keepRecentTokens) {
        settings.keepRecentTokens = *found->second.keepRecentTokens;
      }
    }
    return settings;
  }

  std::optional<Json> runAutoCompaction(const std::string& reason, bool willRetry,
                                        const std::string& customInstructions = {}) {
    if (!session_) return std::nullopt;
    pi::session::CompactionSettings settings = effectiveCompactionSettings();
    auto preparation = pi::session::prepareCompaction(*session_, settings);
    if (!preparation) return std::nullopt;
    emitCompactionStart(reason);
    pi::session::CompactionSummaryOutput summaryOutput;
    bool fromExtension = false;
    {
      Json event = Json::object();
      event.set("type", "session_before_compact");
      event.set("preparation", compactionPreparationJson(*preparation, settings));
      event.set("branchEntries", branchEntriesJson());
      if (!customInstructions.empty()) event.set("customInstructions", customInstructions);
      event.set("reason", reason);
      event.set("willRetry", willRetry);
      const Json hookResult = runSessionBeforeHook("session_before_compact", event);
      if (hookResult.isObject() && hookResult.boolOr("cancel", false)) {
        emitCompactionFailure(reason, "Compaction cancelled");
        emitSessionCompactFailed(reason, "Compaction cancelled", true, willRetry, false);
        return std::nullopt;
      }
      applyCompactionHookResult(hookResult, &summaryOutput, &fromExtension);
    }
    std::optional<pi::session::SessionEntry> entry;
    try {
      if (!fromExtension) summaryOutput = generateCompactionOutput(*preparation, customInstructions, reason);
      entry = pi::session::compactSessionWithSummarizer(
          *session_, settings,
          [&](const pi::session::CompactionPreparation&) { return summaryOutput; });
    } catch (const std::exception& error) {
      const bool aborted = fullAbortRequested_.load() != 0;
      if (aborted) {
        Json event = Json::object();
        event.set("type", "compaction_end");
        event.set("reason", reason);
        event.set("aborted", true);
        event.set("willRetry", false);
        emitLine(event);
        emitSessionCompactFailed(reason, "Compaction cancelled", true, willRetry, fromExtension);
      } else {
        const std::string message = error.what();
        const std::string prefix =
            reason == "overflow" ? "Context overflow recovery failed: " : "Auto-compaction failed: ";
        Json event = Json::object();
        event.set("type", "compaction_end");
        event.set("reason", reason);
        event.set("aborted", false);
        event.set("willRetry", false);
        event.set("errorMessage", prefix + message);
        emitLine(event);
        emitSessionCompactFailed(reason, prefix + message, false, willRetry, fromExtension);
      }
      return std::nullopt;
    }
    if (!entry) {
      emitCompactionFailure(reason, "Nothing to compact");
      emitSessionCompactFailed(reason, "Nothing to compact", false, willRetry, fromExtension);
      return std::nullopt;
    }
    if (sessionActive_) persistEntry(*entry);
    pi::session::SessionContext ctx = pi::session::buildContext(*session_);
    applyLoadedContext(ctx);
    updateSystemMessageFromContext(ctx);
    int64_t tokensAfter = pi::session::estimateContextTokens(ctx.messages);
    if (systemMessageJson_) tokensAfter += pi::session::estimateTokens(*systemMessageJson_);
    Json result = Json::object();
    result.set("summary", entry->stringField("summary"));
    result.set("firstKeptEntryId", entry->stringField("firstKeptEntryId"));
    result.set("tokensBefore", entry->raw.intOr("tokensBefore", 0));
    result.set("estimatedTokensAfter", tokensAfter);
    if (const Json* usage = entry->raw.find("usage"); usage && usage->isObject()) {
      result.set("usage", *usage);
    }
    if (const Json* details = entry->raw.find("details"); details && details->isObject()) {
      result.set("details", *details);
    }
    Json event = Json::object();
    event.set("type", "compaction_end");
    event.set("reason", reason);
    event.set("result", result);
    event.set("aborted", false);
    event.set("willRetry", willRetry);
    emitLine(event);
    if (const Json* usage = entry->raw.find("usage"); usage && usage->isObject()) {
      emitCompactionCostNotice("compaction", usage);
    }
    {
      Json compactEvent = Json::object();
      compactEvent.set("type", "session_compact");
      compactEvent.set("compactionEntry", entry->raw);
      compactEvent.set("fromExtension", fromExtension);
      compactEvent.set("reason", reason);
      compactEvent.set("willRetry", willRetry);
      emitExtensionEvent("session_compact", compactEvent);
    }
    return entry->raw;
  }

  void maybeAutoCompact() {
    if (!session_ || !config_.compaction.enabled) return;
    pi::session::CompactionSettings settings = effectiveCompactionSettings();
    int64_t contextTokens = pi::session::estimateContextTokens(agent_->messages());
    if (systemMessageJson_) contextTokens += pi::session::estimateTokens(*systemMessageJson_);
    if (!pi::session::shouldCompact(contextTokens, settings.contextWindow, settings)) return;
    if (!pi::session::prepareCompaction(*session_, settings)) return;
    runAutoCompaction("threshold", false);
  }

  void handleCompact(const std::optional<Json>& id, const Json& command,
                     const std::string& responseCommand = "compact",
                     bool promptDisposition = false) {
    {
      std::lock_guard<std::mutex> lock(runMutex_);
      if (running_ || agent_->isStreaming()) {
        emitError(id, responseCommand, "Cannot compact while agent is processing");
        return;
      }
    }
    if (!session_) {
      emitError(id, responseCommand, "No active session");
      return;
    }
    if (compacting_.load()) {
      emitError(id, responseCommand, "Compaction is already in progress");
      return;
    }
    if (compactThread_.joinable()) compactThread_.join();
    compacting_.store(true);
    fullAbortRequested_.store(false);
    std::string customInstructions;
    if (const Json* instr = command.find("customInstructions"); instr && instr->isString()) {
      customInstructions = instr->asString();
    }
    compactThread_ = std::thread([this, id, responseCommand, promptDisposition,
                                  customInstructions]() {
      const std::string reason = "manual";
      pi::session::CompactionSettings settings = effectiveCompactionSettings();
      auto preparation = pi::session::prepareCompaction(*session_, settings);
      if (!preparation) {
        compacting_.store(false);
        emitError(id, responseCommand, "Nothing to compact");
        return;
      }
      pi::session::CompactionSummaryOutput summaryOutput;
      bool fromExtension = false;
      {
        Json event = Json::object();
        event.set("type", "session_before_compact");
        event.set("preparation", compactionPreparationJson(*preparation, settings));
        event.set("branchEntries", branchEntriesJson());
        if (!customInstructions.empty()) event.set("customInstructions", customInstructions);
        event.set("reason", reason);
        event.set("willRetry", false);
        const Json hookResult = runSessionBeforeHook("session_before_compact", event);
        if (hookResult.isObject() && hookResult.boolOr("cancel", false)) {
          Json end = Json::object();
          end.set("type", "compaction_end");
          end.set("reason", reason);
          end.set("aborted", true);
          end.set("willRetry", false);
          emitLine(end);
          emitSessionCompactFailed(reason, "Compaction cancelled", true, false, false);
          compacting_.store(false);
          emitError(id, responseCommand, "Compaction cancelled");
          return;
        }
        applyCompactionHookResult(hookResult, &summaryOutput, &fromExtension);
      }
      emitCompactionStart(reason);
      std::optional<pi::session::SessionEntry> entry;
      std::string failure;
      bool aborted = false;
      try {
        if (!fromExtension) {
          summaryOutput = generateCompactionOutput(*preparation, customInstructions, reason);
        }
        if (fullAbortRequested_.load()) throw std::runtime_error("Compaction cancelled");
        entry = pi::session::compactSessionWithSummarizer(
            *session_, settings,
            [&](const pi::session::CompactionPreparation&) { return summaryOutput; });
      } catch (const std::exception& error) {
        failure = error.what();
        aborted = fullAbortRequested_.load() ||
                  failure.find("cancelled") != std::string::npos;
      }
      if (!entry) {
        Json event = Json::object();
        event.set("type", "compaction_end");
        event.set("reason", reason);
        event.set("aborted", aborted);
        event.set("willRetry", false);
        if (!aborted) {
          const std::string errorMessage =
              "Compaction failed: " + (failure.empty() ? std::string("Nothing to compact") : failure);
          event.set("errorMessage", errorMessage);
          emitSessionCompactFailed(reason, errorMessage, false, false, fromExtension);
        } else {
          emitSessionCompactFailed(reason, "", true, false, fromExtension);
        }
        emitLine(event);
        compacting_.store(false);
        emitError(id, responseCommand,
                  aborted ? "Compaction cancelled"
                          : (failure.empty() ? "Nothing to compact" : failure));
        return;
      }
      if (sessionActive_) persistEntry(*entry);
      pi::session::SessionContext ctx = pi::session::buildContext(*session_);
      applyLoadedContext(ctx);
      updateSystemMessageFromContext(ctx);
      int64_t tokensAfter = pi::session::estimateContextTokens(ctx.messages);
      if (systemMessageJson_) tokensAfter += pi::session::estimateTokens(*systemMessageJson_);

      Json data = Json::object();
      data.set("summary", entry->stringField("summary"));
      data.set("firstKeptEntryId", entry->stringField("firstKeptEntryId"));
      data.set("tokensBefore", entry->raw.intOr("tokensBefore", 0));
      data.set("estimatedTokensAfter", tokensAfter);
      if (const Json* usage = entry->raw.find("usage"); usage && usage->isObject()) {
        data.set("usage", *usage);
      }
      Json details = Json::object();
      if (const Json* storedDetails = entry->raw.find("details");
          storedDetails && storedDetails->isObject()) {
        details = *storedDetails;
      }
      data.set("details", std::move(details));
      {
        Json event = Json::object();
        event.set("type", "compaction_end");
        event.set("reason", reason);
        event.set("result", data);
        event.set("aborted", false);
        event.set("willRetry", false);
        emitLine(event);
      }
      if (const Json* usage = entry->raw.find("usage"); usage && usage->isObject()) {
        emitCompactionCostNotice("compaction", usage);
      }
      if (promptDisposition) data.set("disposition", "handled");
      {
        Json compactEvent = Json::object();
        compactEvent.set("type", "session_compact");
        compactEvent.set("compactionEntry", entry->raw);
        compactEvent.set("fromExtension", fromExtension);
        compactEvent.set("reason", reason);
        compactEvent.set("willRetry", false);
        emitExtensionEvent("session_compact", compactEvent);
      }
      compacting_.store(false);
      emitSuccess(id, responseCommand, &data);
      refreshPluginSnapshot();
    });
  }

  // Handshake between the command thread and the run thread. Upstream runs the
  // prompt's initial events and first model request inside one microtask chain,
  // so the next queued command is handled only after the first request is
  // issued. pi-cpp starts the run thread synchronously from handlePrompt and
  // waits for the run thread to resolve this handshake at its first model
  // request (`options.streamFn`), keeping the same ordering.
  std::mutex loopMutex_;
  std::condition_variable loopCv_;
  std::deque<std::string> inputLines_;
  std::deque<std::string> deferredLines_;
  std::deque<std::function<void()>> postedTasks_;
  std::deque<PendingPromptRun> pendingPromptRuns_;
  uint64_t sessionGeneration_ = 0;
  bool inputEof_ = false;
  std::atomic<bool> loopStopping_{false};
  bool runReadyArmed_ = false;
  bool extensionBarrierActive_ = false;
  int pendingPromptPrepCount_ = 0;
  std::thread::id commandThreadId_;

  detail::RuntimeConfig config_;
  pi::ai::ExternalSchemaResolver schemaResolver_;
  std::mutex sdkStreamsMutex_;
  std::map<int64_t, std::shared_ptr<HostSdkStreamState>> sdkStreams_;
  int64_t nextSdkStreamId_ = 1;
  pi::ai::ModelRegistry baseRegistry_;
  detail::CliOptions cliOptions_;
  pi::session::SkillRegistry skills_;
  pi::session::PromptTemplateRegistry promptTemplates_;
  pi::session::PromptHistory promptHistory_;
  std::unique_ptr<detail::PluginHost> pluginHost_;
  std::unique_ptr<detail::McpHost> mcp_;
  std::set<std::string> mcpToolNames_;
  std::vector<pi::agent::ToolPtr> toolCatalog_;
  std::set<std::string> activeToolNames_;
  std::optional<std::vector<std::string>> pendingActiveTools_;
  std::shared_ptr<detail::DeferredToolRegistry> deferredTools_;
  std::unique_ptr<pi::session::SessionStore> session_;
  std::string sessionFile_;
  std::string sessionName_;
  bool sessionActive_ = false;
  bool projectTrustEventSent_ = false;
  bool sessionLoadedFromFile_ = false;
  bool sessionSystemPersisted_ = false;
  std::unique_ptr<Agent> agent_;
  std::atomic<bool> cacheWarmingLoopActive_{false};
  mutable std::mutex cacheWarmMutex_;
  mutable std::mutex billingMutex_;
  std::optional<BillingPoolState> billingPool_;
  std::string lastBillingLabel_;
  std::condition_variable cacheWarmCv_;
  std::thread cacheWarmThread_;
  bool cacheWarmStop_ = false;
  uint64_t cacheWarmGeneration_ = 0;
  std::string cacheWarmingMode_ = "idle";
  std::optional<CacheWarmRunState> cacheWarmRun_;
  CacheWarmStatusState cacheWarmInactive_;
  int64_t cacheWarmLastPromptTokens_ = 0;
  std::mutex runMutex_;
  std::condition_variable runCv_;
  bool running_ = false;
  std::thread runThread_;
  std::string lastAssistantEntryId_;
  std::mutex retryMutex_;
  std::condition_variable retryCv_;
  std::atomic<int> retryAttempt_{0};
  std::atomic<bool> retryCancelRequested_{false};
  std::atomic<bool> fullAbortRequested_{false};
  bool protocolOutput_ = true;
  std::string pendingSystemPromptOverride_;
  std::atomic<bool> compacting_{false};
  std::thread compactThread_;
  std::atomic<bool> pendingBoundaryContinue_{false};
  int64_t turnIndex_ = 0;
  std::vector<std::string> extensionSkillPaths_;
  std::vector<std::string> extensionPromptPaths_;
  std::vector<std::string> extensionThemePaths_;
  std::mutex uiMutex_;
  std::condition_variable uiCv_;
  std::map<std::string, std::shared_ptr<PendingUiRequest>> pendingUi_;
  std::atomic<uint64_t> nextUiRequestId_{1};
  bool uiShuttingDown_ = false;
  std::mutex commandMutex_;
  std::condition_variable commandCv_;
  std::vector<std::shared_ptr<CancelToken>> commandCancels_;
  int activeCommands_ = 0;
  std::mutex bashMutex_;
  std::condition_variable bashCv_;
  std::vector<std::shared_ptr<CancelToken>> bashCancels_;
  int activeBashCount_ = 0;
  std::mutex mediaMutex_;
  std::condition_variable mediaCv_;
  std::map<std::string, std::shared_ptr<MediaTask>> mediaTasks_;
  int64_t nextMediaTaskId_ = 1;
  int activeMediaCount_ = 0;
  bool systemMessageEmitted_ = false;
  bool systemMessageInTranscript_ = false;
  bool systemEmittedThisRun_ = false;
  int64_t systemMessageTimestamp_ = 0;
  std::optional<Json> systemMessageJson_;
};

}  // namespace

int runRpcMode(const RpcRunOptions& options) {
  detail::CliOptions cli;
  cli.mode = "rpc";
  cli.agentDir = options.agentDir;
  cli.provider = options.provider;
  cli.model = options.model;
  cli.cwd = options.cwd;
  cli.noSession = options.noSession;
  cli.noExtensions = options.noExtensions;
  cli.noMcp = options.noMcp;
  std::string configError;
  detail::RuntimeConfig config = detail::loadConfig(cli, &configError);
  if (!configError.empty()) {
    std::cerr << "pi-cpp: " << configError << "\n";
    return 2;
  }
  RpcServer server(std::move(config), cli);
  return server.run();
}

std::string layerVersion() { return "pi-cpp-runtime/phase-3"; }

namespace {

bool stdinIsTty() {
#ifdef _WIN32
  return _isatty(_fileno(stdin)) != 0;
#else
  return ::isatty(STDIN_FILENO) != 0;
#endif
}

std::string readAllStdin() {
  std::string content;
  char buffer[4096];
  for (;;) {
#ifdef _WIN32
    int bytes = _read(_fileno(stdin), buffer, sizeof(buffer));
#else
    ssize_t bytes = ::read(STDIN_FILENO, buffer, sizeof(buffer));
#endif
    if (bytes > 0) content.append(buffer, static_cast<size_t>(bytes));
    else if (bytes == 0) break;
    else if (errno != EINTR) break;
  }
  return content;
}

int runExportCli(const detail::CliOptions& options) {
  std::filesystem::path cwd =
      options.cwd.empty() ? std::filesystem::current_path() : std::filesystem::path(options.cwd);
  std::filesystem::path input = options.exportInput;
  if (input.is_relative()) input = cwd / input;
  pi::session::SessionStore store;
  std::string error;
  if (!pi::session::SessionStore::loadFromFile(input, store, &error)) {
    std::cerr << "pi-cpp: cannot export session: " << error << "\n";
    return 1;
  }
  std::filesystem::path output;
  if (!options.positional.empty()) {
    output = options.positional.front();
    if (output.is_relative()) output = cwd / output;
  } else {
    output = cwd / ("pi-cpp-session-" + input.stem().string() + ".html");
  }
  output = std::filesystem::absolute(output).lexically_normal();
  std::string extension = output.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::string content;
  if (extension == ".md" || extension == ".markdown") {
    content = detail::generateSessionMarkdown(store);
  } else if (extension == ".jsonl") {
    std::vector<Json> records;
    records.push_back(store.header().toJson());
    for (const auto& entry : store.entries()) records.push_back(entry.raw);
    std::filesystem::path temp = output;
    temp += ".tmp";
    if (!pi::session::writeJsonlFile(temp, records, &error)) {
      std::error_code removeEc;
      std::filesystem::remove(temp, removeEc);
      std::cerr << "pi-cpp: " << error << "\n";
      return 1;
    }
    std::error_code renameEc;
    std::filesystem::rename(temp, output, renameEc);
    if (renameEc) {
      std::error_code removeEc;
      std::filesystem::remove(output, removeEc);
      renameEc.clear();
      std::filesystem::rename(temp, output, renameEc);
    }
    if (renameEc) {
      std::cerr << "pi-cpp: cannot write export file: " << renameEc.message() << "\n";
      return 1;
    }
    std::cout << output.string() << "\n";
    return 0;
  } else if (extension == ".html" || extension == ".htm" || extension.empty()) {
    content = generateSessionHtml(store);
  } else {
    std::cerr << "pi-cpp: unsupported export format '" << extension
              << "' (use .html, .md, or .jsonl)\n";
    return 2;
  }
  if (!writeTextFile(output, content, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  std::cout << output.string() << "\n";
  return 0;
}

int runListModelsCli(const detail::CliOptions& options) {
  std::string error;
  detail::RuntimeConfig config = detail::loadConfig(options, &error);
  if (!error.empty()) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  std::string search = options.listModelsSearch;
  std::transform(search.begin(), search.end(), search.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  for (const auto* model : detail::availableModels(config)) {
    if (!model) continue;
    const std::string line = model->provider + "/" + model->id;
    if (!search.empty()) {
      std::string lower = line + " " + model->name;
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (lower.find(search) == std::string::npos) continue;
    }
    std::cout << line << "\n";
  }
  return 0;
}

}  // namespace

int runCli(int argc, char** argv) {
  // Upstream parity: install top-level crash handlers and surface an
  // un-notified crash from the previous run before any mode starts.
  installCrashHandlers();
  {
    pi::runtime::CrashRecord previousCrash;
    if (takeUnnotifiedCrash(&previousCrash)) {
      std::cerr << "pi-cpp: previous run crashed (" << previousCrash.kind
                << "): " << previousCrash.message << "\n";
    }
  }
  // `--offline` is taken in every mode before anything can start a network
  // operation (upstream main() does the same): it is the PI_OFFLINE switch plus
  // the version-check opt-out.
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--") break;
    if (arg != "--offline") continue;
#ifdef _WIN32
    _putenv_s("PI_OFFLINE", "1");
    _putenv_s("PI_SKIP_VERSION_CHECK", "1");
#else
    setenv("PI_OFFLINE", "1", 1);
    setenv("PI_SKIP_VERSION_CHECK", "1", 1);
#endif
    break;
  }
  if (argc >= 2 && std::string(argv[1]) == "auth") {
    return detail::runAuthCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "mcp") {
    return detail::runMcpCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "sessions") {
    return detail::runSessionsCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "stats") {
    return detail::runStatsCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "doctor") {
    return detail::runDoctorCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "completion") {
    return detail::runCompletionCli(argc, argv);
  }
  // Upstream exposes the package commands at the top level: map
  // `install|remove|uninstall|list` onto `packages <command>` (and
  // `update <source>` onto `packages update <source>`; pi-cpp keeps its own
  // `update [self|models|packages|all]` actions).
  if (argc >= 2) {
    static const std::map<std::string, std::string> kPackageAliases = {
        {"install", "install"}, {"remove", "remove"}, {"uninstall", "remove"},
        {"list", "list"}};
    std::string mapped;
    const auto alias = kPackageAliases.find(argv[1]);
    if (alias != kPackageAliases.end()) {
      mapped = alias->second;
    } else if (std::string(argv[1]) == "update" && argc >= 3) {
      const std::string action = argv[2];
      if (action != "self" && action != "models" && action != "packages" && action != "all") {
        mapped = "update";
      }
    }
    if (!mapped.empty()) {
      std::vector<std::string> rewritten;
      rewritten.reserve(static_cast<size_t>(argc) + 1);
      rewritten.emplace_back(argv[0]);
      rewritten.emplace_back("packages");
      rewritten.emplace_back(mapped);
      for (int i = 2; i < argc; ++i) rewritten.emplace_back(argv[i]);
      std::vector<char*> raw;
      raw.reserve(rewritten.size());
      for (auto& item : rewritten) raw.push_back(item.data());
      return detail::runPackagesCli(static_cast<int>(raw.size()), raw.data());
    }
  }
  if (argc >= 2 && std::string(argv[1]) == "packages") {
    return detail::runPackagesCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "config") {
    return detail::runConfigCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "extensions") {
    std::cerr << "pi-cpp: 'extensions' was renamed to 'plugins'; use "
                 "'pi-cpp plugins <list|info|validate>'\n";
    return 2;
  }
  if (argc >= 2 && std::string(argv[1]) == "plugins") {
    return detail::runPluginsCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "import") {
    return detail::runImportCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "share") {
    return detail::runShareCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "bug") {
    return detail::runBugCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "update") {
    return detail::runUpdateCli(argc, argv);
  }
  if (argc >= 2 && std::string(argv[1]) == "usage") {
    return detail::runUsageCli(argc, argv);
  }
  detail::CliOptions options = detail::parseCli(argc, argv);
  if (!options.cliDiagnostics.empty()) {
    for (const auto& diagnostic : options.cliDiagnostics) {
      std::cerr << "pi-cpp: " << diagnostic << "\n";
    }
    return 2;
  }
  if (options.help) {
    std::cout << "pi-cpp " << layerVersion() << "\n"
              << "Usage: pi-cpp [options] [messages...]\n"
              << "  -p, --print                 run one prompt and print the final assistant text\n"
              << "  --mode text|json|rpc        output interface (default: interactive when tty)\n"
              << "  --provider <id> --model <id> --thinking <level> --api-key <key>\n"
              << "  --agent-dir <dir> --session <path|id> --session-id <id> --session-dir <dir>\n"
              << "  -c, --continue              continue the most recent session for the current directory\n"
              << "  -r, --resume               pick a session to resume (interactive)\n"
              << "  --fork <path|id>            fork a session into the current directory\n"
              << "  -n, --name <name> --no-session --no-plugins --no-mcp\n"
              << "  --plugin <path|builtin:name>  load a plugin explicitly (repeatable)\n"
              << "  --offline                   disable startup network operations (same as PI_OFFLINE=1)\n"
              << "  --verbose                   print startup details (overrides quietStartup)\n"
              << "  --theme <path>              load a theme file or directory (repeatable; recorded, not rendered by pi-cpp)\n"
              << "  --use-theme <name>          set the initial interactive theme for this run (recorded, not rendered by pi-cpp)\n"
              << "  --no-themes                 disable configured theme discovery (explicit --theme paths are still recorded)\n"
              << "  --tui-mode regular|fullscreen  TUI mode (fullscreen is accepted but pi-cpp renders regular)\n"

              << "  @path                       include a text file or image in the first prompt\n"
              << "  --no-skills --no-prompt-templates --skill <path> --prompt-template <path>\n"
              << "  --export <input> [output]    export a session JSONL file to HTML, Markdown (.md), or JSONL\n"
              << "  --list-models [search]       list configured models\n"
              << "  --max-turns <n> --max-cost <usd>  per-run limits (Agent loop)\n"
              << "  --output-schema <json|file>  validate final JSON output (retries twice; exit 4 on failure)\n"
              << "  sessions [list|rm|prune]     list or delete saved sessions\n"
              << "  stats [--all] [--since 7d]   aggregate session usage and cost\n"
              << "  doctor [--json]              check configuration, credentials, and MCP commands\n"
              << "  completion bash|zsh|fish|powershell  print a shell completion script\n"
              << "  packages add|remove|list|info|enable|disable|update|validate ...\n"
              << "  config [-l]                 enable or disable plugins, skills, prompts, themes\n"
              << "  install|remove|uninstall|update|list ...  aliases for the package commands\n"
              << "  plugins list|info|validate ...\n"
              << "  import <session.jsonl>       import a session JSONL file\n"
              << "  share [session] [--gist]     export session to shareable HTML (optional gist)\n"
              << "  bug [--json] [--output <f>]  collect redacted local bug report\n"
              << "  usage [--all] [--json]       local token/cost usage by provider\n"
              << "  update [self|models|packages|all]  run configured update actions\n"
              << "  auth login|logout|check|print-api-key|print-bearer-token ...\n"
              << "  mcp login|logout|list <server> ...\n"
              << "  --help --version\n";
    return 0;
  }
  if (options.version) {
    std::cout << layerVersion() << "\n";
    return 0;
  }
  if (options.exportMode) return runExportCli(options);
  if (options.listModels) return runListModelsCli(options);
  if (options.mode == "rpc" && !options.fileArgs.empty()) {
    std::cerr << "pi-cpp: @file arguments are not supported in RPC mode\n";
    return 1;
  }
  if (options.mode == "rpc") {
    std::string error;
    detail::RuntimeConfig config = detail::loadConfig(options, &error);
    if (!error.empty()) {
      std::cerr << "pi-cpp: " << error << "\n";
      return 2;
    }
    RpcServer server(std::move(config), options);
    return server.run();
  }
  if (options.mode == "text" || options.mode == "json") {
    const bool oneShot =
        options.mode == "json" || options.print || !options.positional.empty() ||
        (!stdinIsTty() && options.mode == "text");
    if (!oneShot) {
      return detail::runTui(options, argc > 0 ? argv[0] : "pi-cpp");
    }
    std::string error;
    detail::RuntimeConfig config = detail::loadConfig(options, &error);
    if (!error.empty()) {
      std::cerr << "pi-cpp: " << error << "\n";
      return 2;
    }
    detail::ProcessedFileArgs processedFiles;
    if (!options.fileArgs.empty()) {
      std::string fileError;
      if (!detail::processFileArguments(options.fileArgs, config.cwd, &processedFiles,
                                        &fileError)) {
        std::cerr << "pi-cpp: " << fileError << "\n";
        return 1;
      }
    }
    std::vector<std::string> prompts = options.positional;
    std::string initialPrefix;
    if (!stdinIsTty()) {
      const std::string stdinContent = readAllStdin();
      if (!stdinContent.empty()) initialPrefix += stdinContent;
    }
    if (!processedFiles.text.empty()) initialPrefix += processedFiles.text;
    if (!prompts.empty()) {
      prompts.front() = initialPrefix + prompts.front();
    } else if (!initialPrefix.empty() || !processedFiles.images.empty()) {
      prompts.push_back(initialPrefix);
    }
    RpcServer server(std::move(config), options);
    return server.runOneShot(options.mode, prompts, processedFiles.images);
  }
  std::cerr << "pi-cpp: unknown mode: " << options.mode << "\n";
  return 2;
}

namespace detail {
std::string generateSessionHtml(const pi::session::SessionStore& store) {
  return ::pi::runtime::generateSessionHtml(store);
}
}  // namespace detail

}  // namespace pi::runtime
