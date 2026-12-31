#include "pi/ai/pi_messages.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "pi/ai/identity.hpp"

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string trimCopy(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

Json convertContentBlock(const ContentBlock& block) {
  Json item = Json::object();
  switch (block.type) {
    case ContentType::Text:
      item.set("type", "text");
      item.set("text", block.text);
      break;
    case ContentType::Thinking:
      item.set("type", "thinking");
      item.set("thinking", block.text);
      if (!block.thinkingSignature.empty()) item.set("thinkingSignature", block.thinkingSignature);
      if (block.redacted) item.set("redacted", true);
      break;
    case ContentType::Image:
      item.set("type", "image");
      item.set("data", block.imageData);
      item.set("mimeType", block.mimeType);
      break;
    case ContentType::ToolCall:
      item.set("type", "toolCall");
      item.set("id", block.toolCallId);
      item.set("name", block.toolName);
      item.set("arguments", block.arguments.isObject() ? block.arguments : Json::object());
      if (!block.argumentsError.empty()) item.set("argumentsError", block.argumentsError);
      break;
  }
  return item;
}

Json convertTools(const std::vector<ToolDefinition>& tools) {
  Json result = Json::array();
  for (const auto& tool : tools) {
    Json entry = Json::object();
    entry.set("name", tool.name);
    entry.set("description", tool.description);
    entry.set("parameters", tool.parameters.isObject() ? tool.parameters : Json::object());
    if (tool.constrainedSampling.isObject()) {
      entry.set("constrainedSampling", tool.constrainedSampling);
    }
    result.push(std::move(entry));
  }
  return result;
}

// pi's TranscriptContext messages: the leading system message carries the prompt
// and the tool declarations, tool results are `toolResult` entries.
Json convertMessages(const Model& model, const StreamRequest& request) {
  Json messages = Json::array();
  if (!request.systemPrompt.empty() || !request.tools.empty()) {
    Json system = Json::object();
    system.set("role", "system");
    system.set("content", request.systemPrompt);
    if (!request.tools.empty()) system.set("toolsAdded", convertTools(request.tools));
    system.set("timestamp", 0);
    messages.push(std::move(system));
  }
  for (const auto& message : request.messages) {
    Json entry = Json::object();
    entry.set("role", message.role);
    Json content = Json::array();
    for (const auto& block : message.content) content.push(convertContentBlock(block));
    entry.set("content", std::move(content));
    if (message.role == "toolResult") {
      entry.set("toolCallId", message.toolCallId);
      entry.set("toolName", message.toolName);
      entry.set("isError", message.isError);
    } else if (message.role == "assistant") {
      // Historical assistant messages keep their provenance; the gateway
      // replays them to the upstream provider.
      entry.set("api", message.sourceApi.empty() ? model.api : message.sourceApi);
      entry.set("provider", message.sourceProvider.empty() ? model.provider : message.sourceProvider);
      entry.set("model", message.sourceModel.empty() ? model.id : message.sourceModel);
      Json usage = Json::object();
      usage.set("input", 0);
      usage.set("output", 0);
      usage.set("cacheRead", 0);
      usage.set("cacheWrite", 0);
      usage.set("totalTokens", 0);
      entry.set("usage", std::move(usage));
      entry.set("stopReason", "stop");
    }
    entry.set("timestamp", message.timestamp > 0 ? message.timestamp : nowMs());
    messages.push(std::move(entry));
  }
  return messages;
}

class PiMessagesStreamDecoder final : public StreamDecoder {
 public:
  explicit PiMessagesStreamDecoder(const Model& model) : model_(model) {
    message_.api = model.api.empty() ? "pi-messages" : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    const std::string data = trimCopy(event.data);
    if (data.empty() || data == "[DONE]") return;
    std::string parseError;
    Json parsed = Json::parse(data, &parseError);
    if (!parseError.empty() || !parsed.isObject()) {
      fail("Invalid pi-messages event" + (parseError.empty() ? std::string() : ": " + parseError));
      return;
    }
    if (!started_) {
      started_ = true;
      emit(sink, StreamEvent::Type::Start, -1);
    }
    handleEvent(parsed, sink);
  }

  void finish(const StreamEventSink& sink) override {
    if (finished_) return;
    finished_ = true;
    if (failed_) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (terminal_) return;
    // pi treats a stream without a terminal event as a provider error.
    message_.stopReason = StopReason::Error;
    message_.errorMessage = message_.provider + " stream ended without a terminal event";
    StreamEvent event;
    event.type = StreamEvent::Type::Error;
    event.reason = StopReason::Error;
    event.partial = &message_;
    sink(event);
  }

  void failWith(const std::string& error, StopReason reason) override {
    failed_ = true;
    error_ = error;
    message_.stopReason = reason;
    message_.errorMessage = error;
  }

  void abortWith(const std::string& error) override {
    error_ = error;
    message_.stopReason = StopReason::Aborted;
    message_.errorMessage = error;
  }

  const AssistantMessage& message() const override { return message_; }
  bool finished() const override { return finished_; }
  bool failed() const override { return failed_; }
  const std::string& error() const override { return error_; }

 private:
  void fail(std::string error) {
    if (failed_) return;
    failed_ = true;
    error_ = std::move(error);
  }

  void emit(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex,
            const std::string& delta = std::string()) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    if (!delta.empty()) event.delta = delta;
    event.partial = &message_;
    sink(event);
  }

  // The wire index keys the content array: a start adds (or replaces) a block,
  // every other event needs one.
  bool resolveIndex(const Json& event, bool isStart, int* index) {
    const Json* value = event.find("contentIndex");
    if (!value || !value->isNumber() || value->isDouble()) {
      fail("Invalid contentIndex in pi-messages " + event.stringOr("type") + " event");
      return false;
    }
    const int64_t raw = value->asInt();
    const int64_t limit = isStart ? static_cast<int64_t>(message_.content.size())
                                  : static_cast<int64_t>(message_.content.size()) - 1;
    if (raw < 0 || raw > limit) {
      fail("Invalid contentIndex " + std::to_string(raw) + " in pi-messages " +
           event.stringOr("type") + " event");
      return false;
    }
    *index = static_cast<int>(raw);
    return true;
  }

  ContentBlock& blockAt(size_t index) { return message_.content[index]; }

  void handleEvent(const Json& event, const StreamEventSink& sink) {
    const std::string type = event.stringOr("type");
    if (type == "start") return;

    if (type == "done") {
      message_.stopReason = mapStopReason(event.stringOr("reason"));
      if (message_.stopReason == StopReason::Error) {
        message_.errorMessage = "Provider stopped with: " + event.stringOr("reason");
      }
      applyTerminalMetadata(event);
      terminal_ = true;
      finished_ = true;
      StreamEvent done;
      done.type = StreamEvent::Type::Done;
      done.reason = message_.stopReason;
      done.partial = &message_;
      sink(done);
      return;
    }
    if (type == "error") {
      const std::string reason = event.stringOr("reason");
      message_.stopReason = reason == "aborted" ? StopReason::Aborted : StopReason::Error;
      if (const Json* errorMessage = event.find("errorMessage");
          errorMessage && errorMessage->isString()) {
        message_.errorMessage = errorMessage->asString();
      }
      if (!message_.errorMessage || message_.errorMessage->empty()) {
        message_.errorMessage = "An unknown error occurred";
      }
      applyTerminalMetadata(event);
      terminal_ = true;
      finished_ = true;
      StreamEvent error;
      error.type = StreamEvent::Type::Error;
      error.reason = message_.stopReason;
      error.partial = &message_;
      sink(error);
      return;
    }

    if (type.rfind("text_", 0) == 0) {
      handleTextBlock(event, type, ContentType::Text, sink);
      return;
    }
    if (type.rfind("thinking_", 0) == 0) {
      handleTextBlock(event, type, ContentType::Thinking, sink);
      return;
    }
    if (type.rfind("toolcall_", 0) == 0) {
      handleToolCall(event, type, sink);
      return;
    }
    // Unknown event types are ignored (a gateway may add informational ones).
  }

  void handleTextBlock(const Json& event, const std::string& type, ContentType contentType,
                       const StreamEventSink& sink) {
    const bool isStart = type.find("_start") != std::string::npos;
    const bool isEnd = type.find("_end") != std::string::npos;
    int index = 0;
    if (!resolveIndex(event, isStart, &index)) return;
    if (isStart) {
      if (index == static_cast<int>(message_.content.size())) {
        message_.content.push_back(contentType == ContentType::Text
                                       ? ContentBlock::makeText("")
                                       : ContentBlock::makeThinking(""));
      } else {
        message_.content[static_cast<size_t>(index)] =
            contentType == ContentType::Text ? ContentBlock::makeText("")
                                             : ContentBlock::makeThinking("");
      }
      emit(sink, contentType == ContentType::Text ? StreamEvent::Type::TextStart
                                                  : StreamEvent::Type::ThinkingStart,
           index);
      return;
    }
    ContentBlock& block = blockAt(static_cast<size_t>(index));
    if (isEnd) {
      if (const Json* content = event.find("content"); content && content->isString()) {
        block.text = content->asString();
      }
      if (const Json* signature = event.find("contentSignature");
          signature && signature->isString()) {
        block.thinkingSignature = signature->asString();
      }
      if (const Json* redacted = event.find("redacted"); redacted && redacted->isBool()) {
        block.redacted = redacted->asBool();
      }
      StreamEvent end;
      end.type = contentType == ContentType::Text ? StreamEvent::Type::TextEnd
                                                  : StreamEvent::Type::ThinkingEnd;
      end.contentIndex = index;
      end.content = block.text;
      end.partial = &message_;
      sink(end);
      return;
    }
    const std::string delta = event.stringOr("delta");
    if (delta.empty()) {
      emit(sink, contentType == ContentType::Text ? StreamEvent::Type::TextDelta
                                                  : StreamEvent::Type::ThinkingDelta,
           index);
      return;
    }
    block.text += delta;
    emit(sink, contentType == ContentType::Text ? StreamEvent::Type::TextDelta
                                                : StreamEvent::Type::ThinkingDelta,
         index, delta);
  }

  void handleToolCall(const Json& event, const std::string& type, const StreamEventSink& sink) {
    const bool isStart = type.find("_start") != std::string::npos;
    int index = 0;
    if (!resolveIndex(event, isStart, &index)) return;
    if (isStart) {
      const ContentBlock block = ContentBlock::makeToolCall(event.stringOr("id"),
                                                            event.stringOr("toolName"),
                                                            Json::object());
      if (index == static_cast<int>(message_.content.size())) {
        message_.content.push_back(block);
      } else {
        message_.content[static_cast<size_t>(index)] = block;
      }
      rawArguments_[index].clear();
      emit(sink, StreamEvent::Type::ToolCallStart, index);
      return;
    }
    ContentBlock& block = blockAt(static_cast<size_t>(index));
    if (type.find("_end") != std::string::npos) {
      if (const Json* toolCall = event.find("toolCall"); toolCall && toolCall->isObject()) {
        if (const Json* id = toolCall->find("id"); id && id->isString()) {
          block.toolCallId = id->asString();
        }
        const std::string name = toolCall->stringOr("name");
        if (!name.empty()) block.toolName = name;
        if (const Json* arguments = toolCall->find("arguments"); arguments && arguments->isObject()) {
          block.arguments = *arguments;
        }
        if (const Json* argumentsError = toolCall->find("argumentsError");
            argumentsError && argumentsError->isString()) {
          block.argumentsError = argumentsError->asString();
        }
      }
      rawArguments_.erase(index);
      StreamEvent end;
      end.type = StreamEvent::Type::ToolCallEnd;
      end.contentIndex = index;
      end.toolCall = &block;
      end.partial = &message_;
      sink(end);
      return;
    }
    const std::string delta = event.stringOr("delta");
    if (delta.empty()) return;
    std::string& raw = rawArguments_[index];
    raw += delta;
    std::string parseError;
    Json parsed = Json::parse(raw, &parseError);
    if (parseError.empty() && parsed.isObject()) block.arguments = std::move(parsed);
    emit(sink, StreamEvent::Type::ToolCallDelta, index, delta);
  }

  void applyTerminalMetadata(const Json& event) {
    if (const Json* usage = event.find("usage"); usage && usage->isObject()) parseUsage(*usage);
    if (const Json* responseId = event.find("responseId");
        responseId && responseId->isString() && !responseId->asString().empty()) {
      message_.responseId = responseId->asString();
    }
    if (const Json* responseModel = event.find("responseModel");
        responseModel && responseModel->isString() && !responseModel->asString().empty()) {
      message_.responseModel = responseModel->asString();
    }
    if (const Json* level = event.find("providerThinkingLevel");
        level && level->isString() && !level->asString().empty()) {
      message_.thinkingLevel = level->asString();
    }
    if (const Json* rewrite = event.find("rewrite"); rewrite && rewrite->isObject()) {
      Json diagnostic = Json::object();
      diagnostic.set("type", "pi_messages_rewrite");
      diagnostic.set("timestamp", nowMs());
      diagnostic.set("details", *rewrite);
      if (!message_.diagnostics.isArray()) message_.diagnostics = Json::array();
      message_.diagnostics.push(std::move(diagnostic));
    }
  }

  static StopReason mapStopReason(const std::string& reason) {
    if (reason == "stop") return StopReason::Stop;
    if (reason == "length") return StopReason::Length;
    if (reason == "toolUse") return StopReason::ToolUse;
    if (reason == "aborted") return StopReason::Aborted;
    return StopReason::Error;
  }

  void parseUsage(const Json& usage) {
    message_.usage.input = usage.intOr("input", 0);
    message_.usage.output = usage.intOr("output", 0);
    message_.usage.cacheRead = usage.intOr("cacheRead", 0);
    message_.usage.cacheWrite = usage.intOr("cacheWrite", 0);
    if (const Json* cacheWrite1h = usage.find("cacheWrite1h"); cacheWrite1h && cacheWrite1h->isNumber()) {
      message_.usage.cacheWrite1h = cacheWrite1h->asInt();
    }
    const int64_t total = usage.intOr("totalTokens", 0);
    message_.usage.totalTokens =
        total > 0 ? total
                  : message_.usage.input + message_.usage.output + message_.usage.cacheRead +
                        message_.usage.cacheWrite;
    if (const Json* cost = usage.find("cost"); cost && cost->isObject()) {
      message_.usage.cost.input = cost->doubleOr("input", 0.0);
      message_.usage.cost.output = cost->doubleOr("output", 0.0);
      message_.usage.cost.cacheRead = cost->doubleOr("cacheRead", 0.0);
      message_.usage.cost.cacheWrite = cost->doubleOr("cacheWrite", 0.0);
      message_.usage.cost.total = cost->doubleOr("total", 0.0);
      message_.usage.cost.totalFromProvider = message_.usage.cost.total != 0.0;
    } else {
      applyCost(model_, message_.usage);
    }
  }

  Model model_;
  AssistantMessage message_;
  bool started_ = false;
  bool terminal_ = false;
  bool finished_ = false;
  bool failed_ = false;
  std::string error_;
  std::map<int, std::string> rawArguments_;
};

Json buildOptions(const Model& model, const StreamRequest& request) {
  Json options = Json::object();
  if (request.temperature) options.set("temperature", *request.temperature);
  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  if (maxTokens > 0) options.set("maxTokens", maxTokens);
  if (!request.reasoningEffort.empty()) options.set("reasoning", request.reasoningEffort);

  std::string cacheRetention = request.cacheRetention;
  if (cacheRetention.empty()) {
    const char* env = std::getenv("PI_CACHE_RETENTION");
    if (env && std::string(env) == "long") cacheRetention = "long";
  }
  if (!cacheRetention.empty() && cacheRetention != "none") {
    options.set("cacheRetention", cacheRetention);
  }
  if (!request.sessionId.empty()) options.set("sessionId", request.sessionId);
  if (!request.toolChoice.empty()) {
    if (request.toolChoice == "auto" || request.toolChoice == "none" ||
        request.toolChoice == "required") {
      options.set("toolChoice", request.toolChoice);
    } else {
      Json fn = Json::object();
      fn.set("name", request.toolChoice);
      Json choice = Json::object();
      choice.set("type", "function");
      choice.set("function", std::move(fn));
      options.set("toolChoice", std::move(choice));
    }
  }
  return options;
}

}  // namespace

PreparedRequest PiMessagesAdapter::buildRequest(const ProviderConfig& provider,
                                                const Model& model,
                                                const StreamRequest& request) const {
  PreparedRequest prepared;
  const std::string baseUrl = trimTrailingSlash(!model.baseUrl.empty() ? model.baseUrl : provider.baseUrl);
  prepared.url = baseUrl + "/messages";
  if (request.debug) prepared.url += "?debug=1";
  const std::string apiKey = resolveApiKey(provider);
  if (apiKey.empty()) throw std::runtime_error("No API key for provider: " + model.provider);

  prepared.headers.emplace_back("content-type", "application/json");
  prepared.headers.emplace_back("accept", "text/event-stream");
  prepared.headers.emplace_back("authorization", "Bearer " + apiKey);
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);

  Json context = Json::object();
  context.set("messages", convertMessages(model, request));

  Json body = Json::object();
  body.set("model", model.id);
  body.set("context", std::move(context));
  body.set("options", buildOptions(model, request));
  prepared.body = body.dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> PiMessagesAdapter::createDecoder(const Model& model) const {
  return std::make_unique<PiMessagesStreamDecoder>(model);
}

std::string PiMessagesAdapter::formatHttpError(const HttpResult& result) const {
  if (result.status < 400) {
    return result.error.empty() ? "pi-messages request failed" : result.error;
  }
  std::string message = "HTTP " + std::to_string(result.status);
  if (!result.error.empty()) message += ": " + result.error;
  std::string detail;
  std::string code;
  std::string parseError;
  Json parsed = Json::parse(result.body, &parseError);
  if (parseError.empty() && parsed.isObject()) {
    if (const Json* error = parsed.find("error"); error && error->isObject()) {
      detail = error->stringOr("message");
      code = error->stringOr("code");
    }
    if (detail.empty()) detail = parsed.stringOr("error");
  }
  if (detail.empty()) detail = result.body;
  if (detail.size() > 4000) detail.resize(4000);
  if (!detail.empty()) message += ": " + detail;
  if (!code.empty()) message += " (" + code + ")";
  return message;
}

}  // namespace pi::ai
