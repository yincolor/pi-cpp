#include "pi/ai/mistral.hpp"

#include "pi/ai/identity.hpp"
#include "pi/ai/config_value.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string trimCopy(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool isBlank(const std::string& value) { return trimCopy(value).empty(); }

bool modelSupportsImages(const Model& model) {
  for (const auto& item : model.input) {
    if (item == "image") return true;
  }
  if (const Json* input = model.raw.find("input"); input && input->isArray()) {
    for (const auto& item : input->asArray()) {
      if (item.isString() && item.asString() == "image") return true;
    }
  }
  return false;
}

bool modelSupportsMidConvoSystemMessages(const Model& model) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    const Json* value = compat->find("supportsMidConvoSystemMessages");
    if (value && value->isBool()) return value->asBool();
  }
  return false;
}

std::string toBase36(uint32_t value) {
  if (value == 0) return "0";
  static const char* digits = "0123456789abcdefghijklmnopqrstuvwxyz";
  std::string out;
  while (value > 0) {
    out.push_back(digits[value % 36]);
    value /= 36;
  }
  std::reverse(out.begin(), out.end());
  return out;
}

std::vector<uint16_t> utf16CodeUnits(const std::string& text) {
  std::vector<uint16_t> units;
  size_t i = 0;
  while (i < text.size()) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    uint32_t codepoint = 0;
    size_t length = 1;
    if (c < 0x80) {
      codepoint = c;
    } else if ((c >> 5) == 0x6 && i + 1 < text.size()) {
      codepoint = ((c & 0x1f) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3f);
      length = 2;
    } else if ((c >> 4) == 0xe && i + 2 < text.size()) {
      codepoint = ((c & 0x0f) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3f) << 6) |
                  (static_cast<unsigned char>(text[i + 2]) & 0x3f);
      length = 3;
    } else if ((c >> 3) == 0x1e && i + 3 < text.size()) {
      codepoint = ((c & 0x07) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3f) << 12) |
                  ((static_cast<unsigned char>(text[i + 2]) & 0x3f) << 6) |
                  (static_cast<unsigned char>(text[i + 3]) & 0x3f);
      length = 4;
    } else {
      codepoint = 0xfffd;
    }
    i += length;
    if (codepoint <= 0xffff) {
      units.push_back(static_cast<uint16_t>(codepoint));
    } else {
      codepoint -= 0x10000;
      units.push_back(static_cast<uint16_t>(0xd800 + (codepoint >> 10)));
      units.push_back(static_cast<uint16_t>(0xdc00 + (codepoint & 0x3ff)));
    }
  }
  return units;
}

std::string shortHash(const std::string& text) {
  uint32_t h1 = 0xdeadbeefu;
  uint32_t h2 = 0x41c6ce57u;
  for (uint16_t ch : utf16CodeUnits(text)) {
    h1 = static_cast<uint32_t>((h1 ^ ch) * 2654435761u);
    h2 = static_cast<uint32_t>((h2 ^ ch) * 1597334677u);
  }
  uint32_t nextH1 = static_cast<uint32_t>((h1 ^ (h1 >> 16)) * 2246822507u) ^
                    static_cast<uint32_t>((h2 ^ (h2 >> 13)) * 3266489909u);
  uint32_t nextH2 = static_cast<uint32_t>((h2 ^ (h2 >> 16)) * 2246822507u) ^
                    static_cast<uint32_t>((h1 ^ (h1 >> 13)) * 3266489909u);
  h1 = nextH1;
  h2 = nextH2;
  return toBase36(h2) + toBase36(h1);
}

std::string alnumOnly(const std::string& value) {
  std::string out;
  for (unsigned char c : value) {
    if (std::isalnum(c)) out.push_back(static_cast<char>(c));
  }
  return out;
}

std::string deriveMistralToolCallId(const std::string& id, int attempt) {
  const std::string normalized = alnumOnly(id);
  if (attempt == 0 && normalized.size() == 9) return normalized;
  const std::string seedBase = normalized.empty() ? id : normalized;
  const std::string seed = attempt == 0 ? seedBase : seedBase + ":" + std::to_string(attempt);
  std::string candidate = alnumOnly(shortHash(seed));
  if (candidate.size() > 9) candidate.resize(9);
  return candidate;
}

class MistralToolCallIdNormalizer {
 public:
  std::string normalize(const std::string& id) {
    auto existing = idMap_.find(id);
    if (existing != idMap_.end()) return existing->second;
    for (int attempt = 0;; ++attempt) {
      const std::string candidate = deriveMistralToolCallId(id, attempt);
      auto owner = reverseMap_.find(candidate);
      if (owner == reverseMap_.end() || owner->second == id) {
        idMap_[id] = candidate;
        reverseMap_[candidate] = id;
        return candidate;
      }
    }
  }

 private:
  std::map<std::string, std::string> idMap_;
  std::map<std::string, std::string> reverseMap_;
};

std::string toolResultText(const std::string& text, bool hasImages, bool supportsImages,
                           bool isError) {
  const std::string trimmed = trimCopy(text);
  const std::string errorPrefix = isError ? "[tool error] " : "";
  if (!trimmed.empty()) {
    const std::string imageSuffix =
        hasImages && !supportsImages ? "\n[tool image omitted: model does not support images]" : "";
    return errorPrefix + trimmed + imageSuffix;
  }
  if (hasImages) {
    if (supportsImages) {
      return isError ? "[tool error] (see attached image)" : "(see attached image)";
    }
    return isError ? "[tool error] (image omitted: model does not support images)"
                   : "(image omitted: model does not support images)";
  }
  return isError ? "[tool error] (no tool output)" : "(no tool output)";
}

Json convertMessages(const Model& model, const StreamRequest& request) {
  const bool supportsImages = modelSupportsImages(model);
  const bool supportsMidSystem = modelSupportsMidConvoSystemMessages(model);
  MistralToolCallIdNormalizer ids;

  Json messages = Json::array();
  bool hasSystem = false;
  auto addSystem = [&](const std::string& text) {
    if (text.empty()) return;
    if (!supportsMidSystem && hasSystem) {
      Json& first = messages.asArray().front();
      std::string existing = first.stringOr("content");
      if (!existing.empty()) existing += "\n\n";
      first.set("content", existing + text);
    } else {
      Json entry = Json::object();
      entry.set("role", "system");
      entry.set("content", text);
      messages.push(std::move(entry));
      hasSystem = true;
    }
  };

  if (!request.systemPrompt.empty()) addSystem(request.systemPrompt);

  for (const auto& message : request.messages) {
    if (message.role == "system") {
      std::string text;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        }
      }
      addSystem(text);
      continue;
    }
    if (message.role == "user") {
      bool hadImages = false;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Image) hadImages = true;
      }
      if (!hadImages) {
        std::string text;
        for (const auto& block : message.content) {
          if (block.type == ContentType::Text) {
            if (!text.empty()) text.push_back('\n');
            text += block.text;
          }
        }
        Json entry = Json::object();
        entry.set("role", "user");
        if (!text.empty()) {
          entry.set("content", text);
          messages.push(std::move(entry));
        }
        continue;
      }
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          Json item = Json::object();
          item.set("type", "text");
          item.set("text", block.text);
          content.push(std::move(item));
        } else if (block.type == ContentType::Image && supportsImages) {
          Json item = Json::object();
          item.set("type", "image_url");
          item.set("image_url", "data:" + block.mimeType + ";base64," + block.imageData);
          content.push(std::move(item));
        }
      }
      if (!content.asArray().empty()) {
        Json entry = Json::object();
        entry.set("role", "user");
        entry.set("content", std::move(content));
        messages.push(std::move(entry));
      } else if (hadImages && !supportsImages) {
        Json entry = Json::object();
        entry.set("role", "user");
        entry.set("content", "(image omitted: model does not support images)");
        messages.push(std::move(entry));
      }
      continue;
    }
    if (message.role == "assistant") {
      Json content = Json::array();
      Json toolCalls = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (isBlank(block.text)) continue;
          Json item = Json::object();
          item.set("type", "text");
          item.set("text", block.text);
          content.push(std::move(item));
        } else if (block.type == ContentType::Thinking) {
          if (isBlank(block.text)) continue;
          Json inner = Json::object();
          inner.set("type", "text");
          inner.set("text", block.text);
          Json item = Json::object();
          item.set("type", "thinking");
          item.set("thinking", Json::array({std::move(inner)}));
          content.push(std::move(item));
        } else if (block.type == ContentType::ToolCall) {
          Json fn = Json::object();
          fn.set("name", block.toolName);
          fn.set("arguments", block.arguments.isObject() ? block.arguments.dump() : std::string("{}"));
          Json call = Json::object();
          call.set("id", ids.normalize(block.toolCallId));
          call.set("type", "function");
          call.set("function", std::move(fn));
          call.set("index", 0);
          toolCalls.push(std::move(call));
        }
      }
      if (content.asArray().empty() && toolCalls.asArray().empty()) continue;
      Json entry = Json::object();
      entry.set("role", "assistant");
      entry.set("prefix", false);
      if (!content.asArray().empty()) entry.set("content", std::move(content));
      if (!toolCalls.asArray().empty()) entry.set("tool_calls", std::move(toolCalls));
      messages.push(std::move(entry));
      continue;
    }
    if (message.role == "toolResult") {
      std::string text;
      bool hasImages = false;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        } else if (block.type == ContentType::Image) {
          hasImages = true;
        }
      }
      Json content = Json::array();
      Json textItem = Json::object();
      textItem.set("type", "text");
      textItem.set("text", toolResultText(text, hasImages, supportsImages, message.isError));
      content.push(std::move(textItem));
      if (supportsImages) {
        for (const auto& block : message.content) {
          if (block.type != ContentType::Image) continue;
          Json item = Json::object();
          item.set("type", "image_url");
          item.set("image_url", "data:" + block.mimeType + ";base64," + block.imageData);
          content.push(std::move(item));
        }
      }
      Json entry = Json::object();
      entry.set("role", "tool");
      entry.set("tool_call_id", ids.normalize(message.toolCallId));
      entry.set("name", message.toolName);
      entry.set("content", std::move(content));
      messages.push(std::move(entry));
    }
  }
  return messages;
}

bool hasStrictConstrainedSampling(const ToolDefinition& tool) {
  if (!tool.constrainedSampling.isObject()) return false;
  if (tool.constrainedSampling.stringOr("type") != "json_schema") return false;
  const std::string strict = tool.constrainedSampling.stringOr("strict");
  return strict == "require" || strict == "prefer";
}

Json convertTools(const Model& model, const std::vector<ToolDefinition>& tools) {
  Json result = Json::array();
  const bool supportsStrict = modelCompatBool(model, "supportsStrictMode", false);
  for (const auto& tool : tools) {
    Json fn = Json::object();
    fn.set("name", tool.name);
    fn.set("description", tool.description);
    fn.set("parameters", tool.parameters.isObject() ? tool.parameters : Json::object());
    fn.set("strict", supportsStrict && hasStrictConstrainedSampling(tool));
    Json entry = Json::object();
    entry.set("type", "function");
    entry.set("function", std::move(fn));
    result.push(std::move(entry));
  }
  return result;
}

void applyHeaderOverride(std::vector<std::pair<std::string, std::string>>& headers,
                         const std::string& name, const Json* value) {
  const std::string lower = toLowerAscii(name);
  auto remove = [&]() {
    headers.erase(std::remove_if(headers.begin(), headers.end(),
                                 [&](const auto& header) {
                                   return toLowerAscii(header.first) == lower;
                                 }),
                  headers.end());
  };
  if (!value || value->isNull()) {
    remove();
    return;
  }
  if (!value->isString()) return;
  remove();
  headers.emplace_back(name, value->asString());
}

void applyHeaderMap(std::vector<std::pair<std::string, std::string>>& headers,
                    const Json* map, std::vector<std::string>* seenNames) {
  if (!map || !map->isObject()) return;
  for (const auto& kv : map->asObject()) {
    applyHeaderOverride(headers, kv.first, &kv.second);
    if (seenNames) seenNames->push_back(toLowerAscii(kv.first));
  }
}

// ---------------------------------------------------------------------------
// Response decoder
// ---------------------------------------------------------------------------

class MistralStreamDecoder final : public StreamDecoder {
 public:
  explicit MistralStreamDecoder(const Model& model) : model_(model) {
    message_.api = model.api.empty() ? "mistral-conversations" : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    const std::string data = trimCopy(event.data);
    if (data.empty()) return;
    if (data == "[DONE]") return;
    std::string parseError;
    Json chunk = Json::parse(data, &parseError);
    if (!parseError.empty() || !chunk.isObject()) {
      fail("Invalid Mistral streaming event" +
           (parseError.empty() ? std::string() : ": " + parseError));
      return;
    }
    if (!started_) {
      started_ = true;
      emit(sink, StreamEvent::Type::Start, -1);
    }

    if (auto* id = chunk.find("id"); id && id->isString() && !id->asString().empty() &&
                                     !message_.responseId.has_value()) {
      message_.responseId = id->asString();
    }

    if (const Json* usage = chunk.find("usage"); usage && usage->isObject()) {
      parseUsage(*usage);
    }

    const Json* choices = chunk.find("choices");
    if (!choices || !choices->isArray()) {
      fail("Invalid Mistral streaming event");
      return;
    }
    if (choices->asArray().empty()) return;
    const Json& choice = choices->asArray().front();
    if (!choice.isObject()) return;

    if (const Json* finishReason = choice.find("finish_reason");
        finishReason && finishReason->isString() && !finishReason->asString().empty()) {
      message_.rawStopReason = finishReason->asString();
      std::string errorMessage;
      message_.stopReason = mapStopReason(finishReason->asString(), &errorMessage);
      if (!errorMessage.empty()) message_.errorMessage = errorMessage;
      hasFinishReason_ = true;
    }

    const Json* delta = choice.find("delta");
    if (!delta || !delta->isObject()) return;

    if (const Json* content = delta->find("content");
        content && !content->isNull() && !content->isBool()) {
      if (content->isString()) {
        handleContentItem(Json(content->asString()), sink);
      } else if (content->isArray()) {
        for (const auto& item : content->asArray()) handleContentItem(item, sink);
      }
    }

    if (const Json* toolCalls = delta->find("tool_calls");
        toolCalls && toolCalls->isArray()) {
      for (const auto& toolCall : toolCalls->asArray()) {
        if (!toolCall.isObject()) continue;
        handleToolCall(toolCall, sink);
      }
    }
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

    finishCurrentBlock(sink);
    finalizeToolCalls(sink);

    if (message_.stopReason == StopReason::Error || message_.stopReason == StopReason::Aborted) {
      if (!message_.errorMessage || message_.errorMessage->empty()) {
        message_.errorMessage = "An unknown error occurred";
      }
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = message_.stopReason;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (!hasFinishReason_) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = "Mistral stream ended without a finish reason";
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (message_.stopReason == StopReason::Pending) {
      message_.stopReason = StopReason::Stop;
    }
    StreamEvent done;
    done.type = StreamEvent::Type::Done;
    done.reason = message_.stopReason;
    done.partial = &message_;
    sink(done);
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
  struct OpenToolCall {
    int contentIndex = -1;
    std::string rawArgs;
  };

  static StopReason mapStopReason(const std::string& reason, std::string* errorMessage) {
    if (reason == "stop") return StopReason::Stop;
    if (reason == "length" || reason == "model_length") return StopReason::Length;
    if (reason == "tool_calls") return StopReason::ToolUse;
    if (errorMessage) *errorMessage = "Provider stopped with: " + reason;
    return StopReason::Error;
  }

  void fail(std::string error) {
    if (failed_) return;
    failed_ = true;
    error_ = std::move(error);
  }

  void emit(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.partial = &message_;
    sink(event);
  }

  void emitDelta(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex,
                 const std::string& delta) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.delta = delta;
    event.partial = &message_;
    sink(event);
  }

  void finishCurrentBlock(const StreamEventSink& sink) {
    if (currentBlockIndex_ < 0) return;
    const int index = currentBlockIndex_;
    currentBlockIndex_ = -1;
    ContentBlock& block = message_.content[static_cast<size_t>(index)];
    StreamEvent event;
    event.contentIndex = index;
    event.partial = &message_;
    if (block.type == ContentType::Text) {
      event.type = StreamEvent::Type::TextEnd;
      event.content = block.text;
    } else if (block.type == ContentType::Thinking) {
      event.type = StreamEvent::Type::ThinkingEnd;
      event.content = block.text;
    } else {
      return;
    }
    sink(event);
  }

  void ensureBlock(ContentType type, const StreamEventSink& sink) {
    if (currentBlockIndex_ >= 0 &&
        message_.content[static_cast<size_t>(currentBlockIndex_)].type == type) {
      return;
    }
    finishCurrentBlock(sink);
    message_.content.push_back(type == ContentType::Text ? ContentBlock::makeText("")
                                                         : ContentBlock::makeThinking(""));
    currentBlockIndex_ = static_cast<int>(message_.content.size()) - 1;
    emit(sink, type == ContentType::Text ? StreamEvent::Type::TextStart
                                         : StreamEvent::Type::ThinkingStart,
         currentBlockIndex_);
  }

  void appendText(const std::string& text, const StreamEventSink& sink) {
    if (text.empty()) return;
    ensureBlock(ContentType::Text, sink);
    ContentBlock& block = message_.content[static_cast<size_t>(currentBlockIndex_)];
    block.text += text;
    emitDelta(sink, StreamEvent::Type::TextDelta, currentBlockIndex_, text);
  }

  void appendThinking(const std::string& text, const StreamEventSink& sink) {
    if (text.empty()) return;
    ensureBlock(ContentType::Thinking, sink);
    ContentBlock& block = message_.content[static_cast<size_t>(currentBlockIndex_)];
    block.text += text;
    emitDelta(sink, StreamEvent::Type::ThinkingDelta, currentBlockIndex_, text);
  }

  void handleContentItem(const Json& item, const StreamEventSink& sink) {
    if (item.isString()) {
      appendText(item.asString(), sink);
      return;
    }
    if (!item.isObject()) return;
    const std::string type = item.stringOr("type");
    if (type == "text") {
      appendText(item.stringOr("text"), sink);
      return;
    }
    if (type == "thinking") {
      std::string combined;
      if (const Json* parts = item.find("thinking"); parts && parts->isArray()) {
        for (const auto& part : parts->asArray()) {
          if (!part.isObject()) continue;
          const std::string text = part.stringOr("text");
          if (!text.empty()) combined += text;
        }
      }
      appendThinking(combined, sink);
    }
  }

  void handleToolCall(const Json& toolCall, const StreamEventSink& sink) {
    if (currentBlockIndex_ >= 0) finishCurrentBlock(sink);

    const Json* fn = toolCall.find("function");
    const std::string id = toolCall.stringOr("id");
    int indexValue = 0;
    bool hasIndex = false;
    if (const Json* index = toolCall.find("index"); index && index->isNumber()) {
      indexValue = static_cast<int>(index->asInt());
      hasIndex = true;
    }
    const std::string callId = (!id.empty() && id != "null")
                                   ? id
                                   : deriveMistralToolCallId("toolcall:" + std::to_string(indexValue), 0);
    const std::string key = hasIndex ? ("i:" + std::to_string(indexValue)) : ("id:" + callId);

    std::string name;
    std::string argsDelta;
    if (fn && fn->isObject()) {
      name = fn->stringOr("name");
      if (const Json* args = fn->find("arguments")) {
        if (args->isString()) {
          argsDelta = args->asString();
        } else if (!args->isNull()) {
          argsDelta = args->dump();
        }
      }
    }

    auto found = openToolCalls_.find(key);
    if (found == openToolCalls_.end()) {
      message_.content.push_back(ContentBlock::makeToolCall(callId, name, Json::object()));
      OpenToolCall open;
      open.contentIndex = static_cast<int>(message_.content.size()) - 1;
      open.rawArgs = argsDelta;
      openToolCalls_[key] = open;
      toolCallOrder_.push_back(key);
      emit(sink, StreamEvent::Type::ToolCallStart, open.contentIndex);
      if (!argsDelta.empty()) {
        emitDelta(sink, StreamEvent::Type::ToolCallDelta, open.contentIndex, argsDelta);
      }
      return;
    }
    OpenToolCall& open = found->second;
    open.rawArgs += argsDelta;
    ContentBlock& block = message_.content[static_cast<size_t>(open.contentIndex)];
    if (block.toolName.empty() && !name.empty()) block.toolName = name;
    emitDelta(sink, StreamEvent::Type::ToolCallDelta, open.contentIndex, argsDelta);
  }

  void finalizeToolCalls(const StreamEventSink& sink) {
    for (const auto& key : toolCallOrder_) {
      auto found = openToolCalls_.find(key);
      if (found == openToolCalls_.end()) continue;
      OpenToolCall& open = found->second;
      ContentBlock& block = message_.content[static_cast<size_t>(open.contentIndex)];
      if (open.rawArgs.empty()) {
        block.arguments = Json::object();
      } else {
        std::string parseError;
        Json parsed = Json::parse(open.rawArgs, &parseError);
        if (!parseError.empty() || !parsed.isObject()) {
          block.arguments = Json::object();
          block.argumentsError =
              parseError.empty() ? ("Tool arguments must be a JSON object: " + open.rawArgs)
                                 : ("Invalid tool arguments JSON: " + parseError + "; raw=" + open.rawArgs);
        } else {
          block.arguments = std::move(parsed);
        }
      }
      StreamEvent event;
      event.type = StreamEvent::Type::ToolCallEnd;
      event.contentIndex = open.contentIndex;
      event.toolCall = &block;
      event.partial = &message_;
      sink(event);
    }
  }

  void parseUsage(const Json& usage) {
    const int64_t promptTokens = usage.intOr("prompt_tokens", 0);
    int64_t cached = 0;
    auto readCached = [&](const Json* details, const char* key) {
      if (!details || !details->isObject()) return false;
      const Json* value = details->find(key);
      if (!value || !value->isNumber()) return false;
      cached = value->asInt();
      return true;
    };
    if (readCached(usage.find("prompt_tokens_details"), "cached_tokens") ||
        readCached(usage.find("promptTokensDetails"), "cachedTokens") ||
        readCached(usage.find("prompt_token_details"), "cached_tokens") ||
        readCached(usage.find("promptTokenDetails"), "cachedTokens") ||
        readCached(usage.find("prompt_tokens_details"), "cached_tokens")) {
    } else if (const Json* value = usage.find("num_cached_tokens"); value && value->isNumber()) {
      cached = value->asInt();
    } else if (const Json* cachedValue = usage.find("numCachedTokens"); cachedValue && cachedValue->isNumber()) {
      cached = cachedValue->asInt();
    }
    cached = std::min(promptTokens, std::max<int64_t>(0, cached));
    message_.usage.input = std::max<int64_t>(0, promptTokens - cached);
    message_.usage.output = usage.intOr("completion_tokens", 0);
    message_.usage.cacheRead = cached;
    message_.usage.cacheWrite = 0;
    const int64_t total = usage.intOr("total_tokens", 0);
    if (total > 0) {
      message_.usage.totalTokens = total;
    } else {
      message_.usage.totalTokens = message_.usage.input + message_.usage.output +
                                   message_.usage.cacheRead + message_.usage.cacheWrite;
    }
    applyCost(model_, message_.usage);
  }

  Model model_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool hasFinishReason_ = false;
  std::string error_;
  int currentBlockIndex_ = -1;
  std::map<std::string, OpenToolCall> openToolCalls_;
  std::vector<std::string> toolCallOrder_;
};

}  // namespace

PreparedRequest MistralConversationsAdapter::buildRequest(const ProviderConfig& provider,
                                                          const Model& model,
                                                          const StreamRequest& request) const {
  PreparedRequest prepared;
  const std::string baseUrl = trimTrailingSlash(!model.baseUrl.empty() ? model.baseUrl : provider.baseUrl);
  prepared.url = baseUrl + "/v1/chat/completions";
  const std::string apiKey = resolveApiKey(provider);
  if (apiKey.empty()) throw std::runtime_error("No API key for provider: " + model.provider);

  prepared.headers.emplace_back("content-type", "application/json");
  prepared.headers.emplace_back("accept", "text/event-stream");
  prepared.headers.emplace_back("authorization", "Bearer " + apiKey);
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);

  std::vector<std::string> overridden;
  auto resolveHeader = [&](const std::string& name, const std::string& raw) {
    std::string value;
    std::string error;
    if (!resolveConfigValue(raw, provider.env, &value, nullptr, &error, false)) {
      throw std::runtime_error("Failed to resolve header \"" + name + "\": " +
                               (error.empty() ? "unknown error" : error));
    }
    return value;
  };
  Json modelHeaderMap = Json::object();
  const Json* rawModelHeaders = model.raw.isObject() ? model.raw.find("headers") : nullptr;
  if (rawModelHeaders && rawModelHeaders->isObject()) {
    for (const auto& kv : rawModelHeaders->asObject()) {
      if (kv.second.isNull()) {
        modelHeaderMap.set(kv.first, Json());
      } else if (kv.second.isString()) {
        modelHeaderMap.set(kv.first, resolveHeader(kv.first, kv.second.asString()));
      }
    }
    for (const auto& header : model.headers) {
      bool present = false;
      const std::string lower = toLowerAscii(header.first);
      for (const auto& kv : rawModelHeaders->asObject()) {
        if (toLowerAscii(kv.first) == lower) {
          present = true;
          break;
        }
      }
      if (!present) {
        modelHeaderMap.set(header.first, resolveHeader(header.first, header.second));
      }
    }
  } else {
    for (const auto& header : model.headers) {
      modelHeaderMap.set(header.first, resolveHeader(header.first, header.second));
    }
  }
  applyHeaderMap(prepared.headers, &modelHeaderMap, &overridden);
  // Provider headers (resolved config values) overlay defaults/model headers.
  Json providerHeaderMap = Json::object();
  for (const auto& header : provider.headers) {
    providerHeaderMap.set(header.first, resolveHeader(header.first, header.second));
  }
  applyHeaderMap(prepared.headers, &providerHeaderMap, &overridden);
  Json requestHeaderMap = Json::object();
  for (const auto& header : request.extraHeaders) requestHeaderMap.set(header.first, header.second);
  applyHeaderMap(prepared.headers, &requestHeaderMap, &overridden);

  bool explicitAffinity = false;
  for (const auto& name : overridden) {
    if (name == "x-affinity") explicitAffinity = true;
  }
  const char* cacheRetentionEnv = std::getenv("PI_CACHE_RETENTION");
  const bool cacheEnabled =
      cacheRetentionEnv == nullptr || std::string(cacheRetentionEnv) != "none";
  const bool promptCaching = cacheEnabled && !request.sessionId.empty();
  if (promptCaching && !explicitAffinity) {
    prepared.headers.emplace_back("x-affinity", request.sessionId);
  }

  Json body = Json::object();
  body.set("model", model.id);
  body.set("stream", true);
  body.set("messages", convertMessages(model, request));

  if (!request.tools.empty()) body.set("tools", convertTools(model, request.tools));
  if (!request.toolChoice.empty()) {
    if (request.toolChoice == "auto" || request.toolChoice == "none" ||
        request.toolChoice == "any" || request.toolChoice == "required") {
      body.set("tool_choice", request.toolChoice);
    } else {
      Json choice = Json::object();
      Json fn = Json::object();
      fn.set("name", request.toolChoice);
      choice.set("type", "function");
      choice.set("function", std::move(fn));
      body.set("tool_choice", std::move(choice));
    }
  }
  if (request.temperature) body.set("temperature", *request.temperature);
  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  if (maxTokens > 0) body.set("max_tokens", maxTokens);

  bool effortMapPresent = false;
  const Json* effortMap = model.raw.find("thinkingLevelMap");
  if (effortMap && effortMap->isObject()) effortMapPresent = true;
  const std::string& effort = request.reasoningEffort;
  if (model.reasoning) {
    if (effortMapPresent) {
      if (effort.empty()) {
        if (const Json* mapped = effortMap->find("off"); mapped && mapped->isString()) {
          if (!mapped->asString().empty()) body.set("reasoning_effort", mapped->asString());
        }
      } else {
        std::string mappedValue = "high";
        if (const Json* mapped = effortMap->find(effort); mapped && mapped->isString() &&
                                                             !mapped->asString().empty()) {
          mappedValue = mapped->asString();
        }
        body.set("reasoning_effort", mappedValue);
      }
    } else if (!effort.empty()) {
      body.set("prompt_mode", "reasoning");
    }
  }
  if (promptCaching) body.set("prompt_cache_key", request.sessionId);

  prepared.body = body.dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> MistralConversationsAdapter::createDecoder(const Model& model) const {
  return std::make_unique<MistralStreamDecoder>(model);
}

std::string MistralConversationsAdapter::formatHttpError(const HttpResult& result) const {
  if (result.status >= 400) {
    std::string body = trimCopy(result.body);
    if (body.size() > 4000) body.resize(4000);
    if (!body.empty()) {
      return "Mistral API error (" + std::to_string(result.status) + "): " + body;
    }
    std::string fallback = result.error.empty()
                               ? "Request failed with status " + std::to_string(result.status)
                               : result.error;
    return "Mistral API error (" + std::to_string(result.status) + "): " + fallback;
  }
  return result.error.empty() ? "Mistral request failed" : result.error;
}

}  // namespace pi::ai
