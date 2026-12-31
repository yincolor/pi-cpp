#include "pi/ai/openai_responses.hpp"

#include "pi/ai/identity.hpp"
#include "pi/ai/cloudflare.hpp"
#include "pi/ai/constrained_sampling.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "pi/ai/azure.hpp"
#include "pi/ai/oauth.hpp"

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string splitCallId(const std::string& id) {
  const size_t pipe = id.find('|');
  return pipe == std::string::npos ? id : id.substr(0, pipe);
}

std::string splitItemId(const std::string& id) {
  const size_t pipe = id.find('|');
  return pipe == std::string::npos ? std::string() : id.substr(pipe + 1);
}

bool compatBool(const Model& model, const char* key, bool fallback) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* value = compat->find(key); value && value->isBool()) return value->asBool();
  }
  return fallback;
}

std::string compatString(const Model& model, const char* key, const std::string& fallback) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* value = compat->find(key); value && value->isString()) return value->asString();
  }
  return fallback;
}

std::string mapThinkingEffort(const Model& model, const std::string& effort) {
  if (effort.empty()) return effort;
  if (const Json* map = model.raw.find("thinkingLevelMap"); map && map->isObject()) {
    if (const Json* mapped = map->find(effort); mapped && mapped->isString()) {
      return mapped->asString();
    }
  }
  return effort;
}

bool disableReasoningWhenOff(const Model& model, std::string* effortOut) {
  if (const Json* map = model.raw.find("thinkingLevelMap"); map && map->isObject()) {
    if (const Json* off = map->find("off")) {
      if (off->isNull()) return false;
      if (off->isString()) {
        *effortOut = off->asString();
        return true;
      }
    }
  }
  *effortOut = "none";
  return true;
}

Json parseOrDefault(const std::string& raw) {
  if (raw.empty()) return Json::object();
  std::string parseError;
  Json parsed = Json::parse(raw, &parseError);
  if (!parseError.empty() || !parsed.isObject()) return Json::object();
  return parsed;
}

void setToolArguments(ContentBlock& block, const std::string& raw) {
  if (raw.empty()) {
    block.arguments = Json::object();
    return;
  }
  std::string parseError;
  Json parsed = Json::parse(raw, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    block.argumentsError = parseError.empty()
                               ? ("Tool arguments must be a JSON object: " + raw)
                               : ("Invalid tool arguments JSON: " + parseError + "; raw=" + raw);
    return;
  }
  block.arguments = std::move(parsed);
}

Json convertTools(const std::vector<ToolDefinition>& tools, const Model& model) {
  Json result = Json::array();
  const bool supportsStrict = compatBool(model, "supportsStrictMode", false);
  const bool supportsGrammar = compatBool(model, "supportsOpenAIGrammarTools", false);
  for (const auto& tool : tools) {
    GrammarConstrainedSampling grammar;
    std::string grammarError;
    if (resolveGrammarConstrainedSampling(tool, supportsGrammar, &grammar, &grammarError)) {
      Json format = Json::object();
      format.set("type", "grammar");
      format.set("syntax", grammar.format);
      format.set("definition", grammar.definition);
      Json entry = Json::object();
      entry.set("type", "custom");
      entry.set("name", tool.name);
      entry.set("description", tool.description);
      entry.set("format", std::move(format));
      result.push(std::move(entry));
      continue;
    }
    if (!grammarError.empty()) throw std::runtime_error(grammarError);
    StrictToolResolution strict = resolveJsonSchemaStrictSampling(tool, supportsStrict);
    if (!strict.error.empty()) throw std::runtime_error(strict.error);
    Json entry = Json::object();
    entry.set("type", "function");
    entry.set("name", tool.name);
    entry.set("description", tool.description);
    entry.set("parameters", strict.parameters);
    if (supportsStrict) entry.set("strict", strict.strict);
    result.push(std::move(entry));
  }
  return result;
}

Json buildToolGrammarProperties(const std::vector<ToolDefinition>& tools, const Model& model) {
  Json result = Json::object();
  const bool supportsGrammar = compatBool(model, "supportsOpenAIGrammarTools", false);
  for (const auto& tool : tools) {
    GrammarConstrainedSampling grammar;
    std::string error;
    if (resolveGrammarConstrainedSampling(tool, supportsGrammar, &grammar, &error)) {
      result.set(tool.name, grammar.inputProperty);
    } else if (!error.empty()) {
      throw std::runtime_error(error);
    }
  }
  return result;
}

Json convertInput(const StreamRequest& request, const std::string& instructionRole,
                  const Json& grammarProperties = Json()) {
  Json input = Json::array();

  std::string systemText = request.systemPrompt;
  auto appendSystem = [&](const std::string& text) {
    if (text.empty()) return;
    if (!systemText.empty()) systemText += "\n\n";
    systemText += text;
  };
  for (const auto& message : request.messages) {
    if (message.role != "system") continue;
    std::string text;
    for (const auto& block : message.content) {
      if (block.type == ContentType::Text) {
        if (!text.empty()) text.push_back('\n');
        text += block.text;
      }
    }
    appendSystem(text);
  }
  if (!systemText.empty()) {
    Json instruction = Json::object();
    instruction.set("role", instructionRole);
    instruction.set("content", systemText);
    input.push(std::move(instruction));
  }

  int messageIndex = 0;
  for (const auto& message : request.messages) {
    if (message.role == "system") continue;
    if (message.role == "user") {
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          Json item = Json::object();
          item.set("type", "input_text");
          item.set("text", block.text);
          content.push(std::move(item));
        } else if (block.type == ContentType::Image) {
          Json item = Json::object();
          item.set("type", "input_image");
          item.set("detail", "auto");
          item.set("image_url", "data:" + block.mimeType + ";base64," + block.imageData);
          content.push(std::move(item));
        }
      }
      if (!content.asArray().empty()) {
        Json entry = Json::object();
        entry.set("role", "user");
        entry.set("content", std::move(content));
        input.push(std::move(entry));
      }
    } else if (message.role == "assistant") {
      Json output = Json::array();
      int textBlockIndex = 0;
      std::string fallbackMessageId = "msg_pi_" + std::to_string(messageIndex);
      for (const auto& block : message.content) {
        if (block.type == ContentType::Thinking) {
          if (block.thinkingSignature.empty()) continue;
          std::string parseError;
          Json parsed = Json::parse(block.thinkingSignature, &parseError);
          if (parseError.empty() && parsed.isObject()) {
            output.push(std::move(parsed));
          } else {
            Json item = Json::object();
            item.set("type", "reasoning");
            Json summaryText = Json::object();
            summaryText.set("type", "summary_text");
            summaryText.set("text", block.text);
            item.set("summary", Json::array({std::move(summaryText)}));
            output.push(std::move(item));
          }
        } else if (block.type == ContentType::Text) {
          Json textItem = Json::object();
          textItem.set("type", "output_text");
          textItem.set("text", block.text);
          textItem.set("annotations", Json::array());
          Json item = Json::object();
          item.set("type", "message");
          item.set("role", "assistant");
          item.set("content", Json::array({std::move(textItem)}));
          item.set("status", "completed");
          const std::string id = textBlockIndex == 0
                                     ? fallbackMessageId
                                     : fallbackMessageId + "_" + std::to_string(textBlockIndex);
          item.set("id", id);
          ++textBlockIndex;
          output.push(std::move(item));
        } else if (block.type == ContentType::ToolCall) {
          const std::string callId = splitCallId(block.toolCallId);
          const std::string itemId = splitItemId(block.toolCallId);
          const Json* grammarProp = grammarProperties.find(block.toolName);
          Json item = Json::object();
          if (grammarProp && grammarProp->isString()) {
            const std::string key = grammarProp->asString();
            std::string grammarInput;
            if (const Json* value = block.arguments.find(key); value && value->isString()) {
              grammarInput = value->asString();
            }
            item.set("type", "custom_tool_call");
            if (itemId.rfind("ctc_", 0) == 0 && itemId.size() <= 64) item.set("id", itemId);
            item.set("call_id", callId);
            item.set("name", block.toolName);
            item.set("input", grammarInput);
            item.set("status", "completed");
          } else {
            item.set("type", "function_call");
            if (itemId.rfind("fc_", 0) == 0 && itemId.size() <= 64) item.set("id", itemId);
            item.set("call_id", callId);
            item.set("name", block.toolName);
            item.set("arguments", block.arguments.dump());
            item.set("status", "completed");
          }
          output.push(std::move(item));
        }
      }
      for (auto& item : output.asArray()) input.push(std::move(item));
    } else if (message.role == "toolResult") {
      const std::string callId = splitCallId(message.toolCallId);
      std::string textResult;
      std::vector<const ContentBlock*> images;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!textResult.empty()) textResult.push_back('\n');
          textResult += block.text;
        } else if (block.type == ContentType::Image) {
          images.push_back(&block);
        }
      }
      const bool hasText = !textResult.empty();
      Json item = Json::object();
      if (grammarProperties.find(message.toolName)) {
        item.set("type", "custom_tool_call_output");
      } else {
        item.set("type", "function_call_output");
      }
      item.set("call_id", callId);
      if (images.empty()) {
        item.set("output", hasText ? textResult : std::string("(no tool output)"));
      } else {
        Json content = Json::array();
        if (hasText) {
          Json textItem = Json::object();
          textItem.set("type", "input_text");
          textItem.set("text", textResult);
          content.push(std::move(textItem));
        }
        for (const ContentBlock* image : images) {
          Json imageItem = Json::object();
          imageItem.set("type", "input_image");
          imageItem.set("detail", "auto");
          imageItem.set("image_url", "data:" + image->mimeType + ";base64," + image->imageData);
          content.push(std::move(imageItem));
        }
        item.set("output", std::move(content));
      }
      input.push(std::move(item));
    }
    ++messageIndex;
  }
  return input;
}

void parseResponsesUsage(const Json& raw, const Model& model, Usage& usage) {
  const int64_t inputTokens = raw.intOr("input_tokens", 0);
  int64_t cached = 0;
  int64_t cacheWrite = 0;
  if (const Json* details = raw.find("input_tokens_details"); details && details->isObject()) {
    cached = details->intOr("cached_tokens", 0);
    cacheWrite = details->intOr("cache_write_tokens", 0);
  }
  int64_t reasoning = 0;
  if (const Json* details = raw.find("output_tokens_details"); details && details->isObject()) {
    reasoning = details->intOr("reasoning_tokens", 0);
  }
  usage.input = std::max<int64_t>(0, inputTokens - cached - cacheWrite);
  usage.output = raw.intOr("output_tokens", 0);
  usage.cacheRead = cached;
  usage.cacheWrite = cacheWrite;
  usage.reasoning = reasoning;
  usage.totalTokens = raw.intOr("total_tokens", 0);
  applyCost(model, usage);
}

class ResponsesStreamDecoder final : public StreamDecoder {
 public:
  explicit ResponsesStreamDecoder(const Model& model, bool codex = false,
                                  std::map<std::string, std::string> grammarProperties = {})
      : model_(model), codex_(codex), grammarProperties_(std::move(grammarProperties)) {
    message_.api = model.api.empty()
                       ? (codex ? "openai-codex-responses" : "openai-responses")
                       : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    if (event.data.empty() || event.data == "[DONE]") return;
    if (!started_) {
      started_ = true;
      emit(sink, StreamEvent::Type::Start, -1);
    }
    std::string parseError;
    Json json = Json::parse(event.data, &parseError);
    if (!parseError.empty()) {
      fail("Failed to parse OpenAI Responses event: " + parseError);
      return;
    }
    if (!json.isObject()) return;
    const std::string type = json.stringOr("type", event.event);
    if (type.empty()) return;

    if (type == "response.created") {
      if (const Json* response = json.find("response"); response && response->isObject()) {
        const std::string id = response->stringOr("id");
        if (!id.empty()) message_.responseId = id;
        const std::string responseModel = response->stringOr("model");
        if (!responseModel.empty() && responseModel != model_.id && !message_.responseModel) {
          message_.responseModel = responseModel;
        }
      }
    } else if (type == "response.output_item.added") {
      if (const Json* item = json.find("item"); item && item->isObject()) {
        const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
        if (outputIndex >= 0) createSlot(outputIndex, *item, sink);
      }
    } else if (type == "response.output_text.delta" || type == "response.refusal.delta") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::Text);
      if (slot) {
        const std::string delta = json.stringOr("delta");
        message_.content[static_cast<size_t>(slot->contentIndex)].text += delta;
        emitDelta(sink, StreamEvent::Type::TextDelta, slot->contentIndex, delta);
      }
    } else if (type == "response.reasoning_summary_text.delta" ||
               type == "response.reasoning_text.delta") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::Thinking);
      if (slot) {
        const std::string delta = json.stringOr("delta");
        message_.content[static_cast<size_t>(slot->contentIndex)].text += delta;
        emitDelta(sink, StreamEvent::Type::ThinkingDelta, slot->contentIndex, delta);
      }
    } else if (type == "response.reasoning_summary_part.done") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::Thinking);
      if (slot) {
        message_.content[static_cast<size_t>(slot->contentIndex)].text += "\n\n";
        emitDelta(sink, StreamEvent::Type::ThinkingDelta, slot->contentIndex, "\n\n");
      }
    } else if (type == "response.function_call_arguments.delta") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::ToolCall);
      if (slot) {
        const std::string delta = json.stringOr("delta");
        slot->rawArgs += delta;
        ContentBlock& block = message_.content[static_cast<size_t>(slot->contentIndex)];
        setToolArguments(block, slot->rawArgs);
        emitDelta(sink, StreamEvent::Type::ToolCallDelta, slot->contentIndex, delta);
      }
    } else if (type == "response.custom_tool_call_input.delta") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::ToolCall);
      if (slot && slot->custom) {
        const std::string delta = json.stringOr("delta");
        emitCustomInput(*slot, delta, false, nullptr, sink);
      }
    } else if (type == "response.custom_tool_call_input.done") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::ToolCall);
      if (slot && slot->custom) {
        const Json* input = json.find("input");
        if (input && input->isString()) {
          emitCustomInput(*slot, std::string(), true, &input->asString(), sink);
        }
      }
    } else if (type == "response.function_call_arguments.done") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      Slot* slot = findSlot(outputIndex, Slot::Kind::ToolCall);
      if (slot) {
        const std::string replaced = json.stringOr("arguments");
        const std::string old = slot->rawArgs;
        slot->rawArgs = replaced;
        ContentBlock& block = message_.content[static_cast<size_t>(slot->contentIndex)];
        setToolArguments(block, slot->rawArgs);
        if (replaced != old) {
          std::string delta;
          if (replaced.rfind(old, 0) == 0) {
            delta = replaced.substr(old.size());
          } else {
            delta = replaced;
          }
          if (!delta.empty()) emitDelta(sink, StreamEvent::Type::ToolCallDelta, slot->contentIndex, delta);
        }
      }
    } else if (type == "response.output_item.done") {
      const int outputIndex = static_cast<int>(json.intOr("output_index", -1));
      const Json* item = json.find("item");
      if (item && item->isObject() && outputIndex >= 0) {
        finishSlot(outputIndex, *item, sink);
      }
    } else if (type == "response.completed" || type == "response.incomplete" ||
               (codex_ && type == "response.done")) {
      if (const Json* response = json.find("response"); response && response->isObject()) {
        finalizeResponse(*response);
      } else {
        finalizeResponse(Json::object());
      }
    } else if (type == "response.failed") {
      sawTerminal_ = true;
      const Json* response = json.find("response");
      std::string errorMessage = "Unknown error (no error details in response)";
      if (codex_) {
        errorMessage = "Codex response failed";
        if (response && response->isObject()) {
          if (const Json* error = response->find("error"); error && error->isObject()) {
            const std::string msg = error->stringOr("message");
            if (!msg.empty()) errorMessage = msg;
          }
          const std::string status = response->stringOr("status");
          if (!status.empty()) message_.rawStopReason = status;
        }
        fail(errorMessage);
        return;
      }
      if (response && response->isObject()) {
        const std::string status = response->stringOr("status");
        if (!status.empty()) message_.rawStopReason = status;
        if (const Json* error = response->find("error"); error && error->isObject()) {
          const std::string code = error->stringOr("code", "unknown");
          const std::string msg = error->stringOr("message", "no message");
          errorMessage = code + ": " + msg;
        } else if (const Json* details = response->find("incomplete_details");
                   details && details->isObject()) {
          const std::string reason = details->stringOr("reason");
          if (!reason.empty()) errorMessage = "incomplete: " + reason;
        }
      }
      fail(errorMessage);
    } else if (type == "error") {
      if (codex_) {
        std::string code = json.stringOr("code");
        std::string msg = json.stringOr("message");
        if (const Json* error = json.find("error"); error && error->isObject()) {
          if (code.empty()) code = error->stringOr("code");
          if (msg.empty()) msg = error->stringOr("message");
        }
        if (!msg.empty()) fail("Codex error: " + msg);
        else if (!code.empty()) fail("Codex error: " + code);
        else fail("Codex error: " + json.dump());
      } else {
        const std::string code = json.stringOr("code");
        const std::string msg = json.stringOr("message", "Unknown error");
        fail(code.empty() ? msg : ("Error Code " + code + ": " + msg));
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
    if (!sawTerminal_) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = "OpenAI Responses stream ended before a terminal response event";
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }

    // Close any blocks whose output_item.done was not delivered.
    for (auto& entry : slots_) {
      Slot& slot = entry.second;
      if (slot.ended) continue;
      if (slot.kind == Slot::Kind::Text || slot.kind == Slot::Kind::Thinking) {
        ContentBlock& block = message_.content[static_cast<size_t>(slot.contentIndex)];
        StreamEvent event;
        event.type = slot.kind == Slot::Kind::Text ? StreamEvent::Type::TextEnd
                                                   : StreamEvent::Type::ThinkingEnd;
        event.contentIndex = slot.contentIndex;
        event.content = block.text;
        event.partial = &message_;
        sink(event);
        slot.ended = true;
      }
    }

    if (message_.stopReason == StopReason::ToolUse) {
      for (const auto& entry : slots_) {
        const Slot& slot = entry.second;
        if (slot.kind == Slot::Kind::ToolCall && !slot.ended) {
          const ContentBlock& block = message_.content[static_cast<size_t>(slot.contentIndex)];
          const std::string errorMessage = "OpenAI Responses stream completed with an unfinished tool call: " +
                                           block.toolName + " (" + block.toolCallId + ")";
          message_.stopReason = StopReason::Error;
          message_.errorMessage = errorMessage;
          StreamEvent event;
          event.type = StreamEvent::Type::Error;
          event.reason = StopReason::Error;
          event.partial = &message_;
          sink(event);
          return;
        }
      }
    }

    if (message_.stopReason == StopReason::Error || message_.stopReason == StopReason::Aborted) {
      if (!message_.errorMessage || message_.errorMessage->empty()) {
        message_.errorMessage = "OpenAI Responses stream ended with an error";
      }
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = message_.stopReason;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (message_.stopReason == StopReason::Pending) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = "OpenAI Responses stream ended without a stop reason";
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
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
  struct Slot {
    enum class Kind { Text, Thinking, ToolCall };
    Kind kind = Kind::Text;
    int contentIndex = -1;
    bool ended = false;
    bool toolDeltaSeen = false;
    std::string rawArgs;
    bool custom = false;
    std::string grammarProperty;
    GrammarToolInputBuffer grammarBuffer;
    std::string unsentDelta;
  };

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

  Slot* findSlot(int outputIndex, Slot::Kind kind) {
    auto it = slots_.find(outputIndex);
    if (it == slots_.end() || it->second.kind != kind) return nullptr;
    return &it->second;
  }

  void createSlot(int outputIndex, const Json& item, const StreamEventSink& sink) {
    if (slots_.find(outputIndex) != slots_.end()) return;
    const std::string type = item.stringOr("type");
    if (type == "reasoning") {
      message_.content.push_back(ContentBlock::makeThinking(""));
      const int index = static_cast<int>(message_.content.size()) - 1;
      Slot slot;
      slot.kind = Slot::Kind::Thinking;
      slot.contentIndex = index;
      slots_[outputIndex] = slot;
      emit(sink, StreamEvent::Type::ThinkingStart, index);
    } else if (type == "message") {
      if (item.stringOr("phase") == "final_answer") message_.stopReason = StopReason::Stop;
      message_.content.push_back(ContentBlock::makeText(""));
      const int index = static_cast<int>(message_.content.size()) - 1;
      Slot slot;
      slot.kind = Slot::Kind::Text;
      slot.contentIndex = index;
      slots_[outputIndex] = slot;
      emit(sink, StreamEvent::Type::TextStart, index);
    } else if (type == "function_call") {
      const std::string callId = item.stringOr("call_id");
      const std::string itemId = item.stringOr("id");
      const std::string id = itemId.empty() ? callId : (callId + "|" + itemId);
      const std::string args = item.stringOr("arguments");
      ContentBlock block = ContentBlock::makeToolCall(id, item.stringOr("name"), parseOrDefault(args));
      setToolArguments(block, args);
      message_.content.push_back(std::move(block));
      const int index = static_cast<int>(message_.content.size()) - 1;
      Slot slot;
      slot.kind = Slot::Kind::ToolCall;
      slot.contentIndex = index;
      slot.rawArgs = args;
      slots_[outputIndex] = slot;
      emit(sink, StreamEvent::Type::ToolCallStart, index);
    } else if (type == "custom_tool_call") {
      const std::string callId = item.stringOr("call_id");
      const std::string itemId = item.stringOr("id");
      const std::string id = itemId.empty() ? callId : (callId + "|" + itemId);
      const std::string name = item.stringOr("name");
      auto propIt = grammarProperties_.find(name);
      const std::string prop = propIt == grammarProperties_.end() ? "input" : propIt->second;
      const std::string initial = item.stringOr("input");
      Json args = Json::object({{prop, initial}});
      ContentBlock block = ContentBlock::makeToolCall(id, name, args);
      message_.content.push_back(std::move(block));
      const int index = static_cast<int>(message_.content.size()) - 1;
      Slot slot;
      slot.kind = Slot::Kind::ToolCall;
      slot.contentIndex = index;
      slot.custom = true;
      slot.grammarProperty = prop;
      slot.grammarBuffer.inputProperty = prop;
      try {
        slot.unsentDelta = slot.grammarBuffer.append(initial);
      } catch (const std::exception& error) {
        fail(error.what());
        return;
      }
      slots_[outputIndex] = std::move(slot);
      emit(sink, StreamEvent::Type::ToolCallStart, index);
    }
  }

  void emitCustomInput(Slot& slot, const std::string& delta, bool close,
                       const std::string* finalInput, const StreamEventSink& sink) {
    ContentBlock& block = message_.content[static_cast<size_t>(slot.contentIndex)];
    std::string jsonDelta;
    try {
      if (close) {
        std::string error;
        jsonDelta = slot.grammarBuffer.close(finalInput, &error);
        if (!error.empty()) {
          fail(error);
          return;
        }
      } else {
        jsonDelta = slot.grammarBuffer.append(delta);
      }
    } catch (const std::exception& error) {
      fail(error.what());
      return;
    }
    jsonDelta = slot.unsentDelta + jsonDelta;
    slot.unsentDelta.clear();
    block.arguments = Json::object({{slot.grammarProperty, slot.grammarBuffer.input}});
    if (!jsonDelta.empty()) {
      emitDelta(sink, StreamEvent::Type::ToolCallDelta, slot.contentIndex, jsonDelta);
    }
  }

  Slot* getOrCreateSlot(int outputIndex, const Json& item, const StreamEventSink& sink) {
    auto it = slots_.find(outputIndex);
    if (it != slots_.end()) return &it->second;
    createSlot(outputIndex, item, sink);
    it = slots_.find(outputIndex);
    return it == slots_.end() ? nullptr : &it->second;
  }

  void finishSlot(int outputIndex, const Json& item, const StreamEventSink& sink) {
    if (item.stringOr("type") == "message" && item.stringOr("phase") == "final_answer") {
      message_.stopReason = StopReason::Stop;
    }
    Slot* slot = getOrCreateSlot(outputIndex, item, sink);
    if (!slot) return;
    const std::string type = item.stringOr("type");
    ContentBlock& block = message_.content[static_cast<size_t>(slot->contentIndex)];
    if (type == "reasoning" && slot->kind == Slot::Kind::Thinking) {
      std::string text;
      if (const Json* summary = item.find("summary"); summary && summary->isArray()) {
        for (const auto& part : summary->asArray()) {
          if (!part.isObject()) continue;
          const std::string value = part.stringOr("text");
          if (!text.empty()) text += "\n\n";
          text += value;
        }
      }
      if (text.empty()) {
        if (const Json* content = item.find("content"); content && content->isArray()) {
          for (const auto& part : content->asArray()) {
            if (!part.isObject()) continue;
            const std::string value = part.stringOr("text");
            if (!text.empty()) text += "\n\n";
            text += value;
          }
        }
      }
      if (!text.empty()) block.text = text;
      block.thinkingSignature = item.dump();
      StreamEvent event;
      event.type = StreamEvent::Type::ThinkingEnd;
      event.contentIndex = slot->contentIndex;
      event.content = block.text;
      event.partial = &message_;
      sink(event);
      slot->ended = true;
      slots_.erase(outputIndex);
    } else if (type == "message" && slot->kind == Slot::Kind::Text) {
      std::string text;
      if (const Json* content = item.find("content"); content && content->isArray()) {
        for (const auto& part : content->asArray()) {
          if (!part.isObject()) continue;
          if (part.stringOr("type") == "output_text") {
            text += part.stringOr("text");
          } else if (part.stringOr("type") == "refusal") {
            text += part.stringOr("refusal");
          }
        }
      }
      if (!text.empty()) block.text = text;
      StreamEvent event;
      event.type = StreamEvent::Type::TextEnd;
      event.contentIndex = slot->contentIndex;
      event.content = block.text;
      event.partial = &message_;
      sink(event);
      slot->ended = true;
      slots_.erase(outputIndex);
    } else if (type == "custom_tool_call" && slot->kind == Slot::Kind::ToolCall && slot->custom) {
      if (const Json* input = item.find("input"); input && input->isString()) {
        emitCustomInput(*slot, std::string(), true, &input->asString(), sink);
      } else {
        emitCustomInput(*slot, std::string(), true, nullptr, sink);
      }
      if (failed_) return;
      const std::string callId = item.stringOr("call_id");
      const std::string itemId = item.stringOr("id");
      if (!callId.empty() || !itemId.empty()) {
        block.toolCallId = itemId.empty() ? callId : (callId + "|" + itemId);
      }
      if (!item.stringOr("name").empty()) block.toolName = item.stringOr("name");
      StreamEvent event;
      event.type = StreamEvent::Type::ToolCallEnd;
      event.contentIndex = slot->contentIndex;
      event.toolCall = &block;
      event.partial = &message_;
      sink(event);
      slot->ended = true;
      slots_.erase(outputIndex);
    } else if (type == "function_call" && slot->kind == Slot::Kind::ToolCall) {
      const std::string itemArgs = item.stringOr("arguments");
      if (!itemArgs.empty()) {
        const std::string old = slot->rawArgs;
        slot->rawArgs = itemArgs;
        setToolArguments(block, slot->rawArgs);
        if (itemArgs != old) {
          const std::string delta = itemArgs.rfind(old, 0) == 0 ? itemArgs.substr(old.size()) : itemArgs;
          if (!delta.empty()) emitDelta(sink, StreamEvent::Type::ToolCallDelta, slot->contentIndex, delta);
        }
      }
      const std::string callId = item.stringOr("call_id");
      const std::string itemId = item.stringOr("id");
      if (!callId.empty() || !itemId.empty()) {
        block.toolCallId = itemId.empty() ? callId : (callId + "|" + itemId);
      }
      if (!item.stringOr("name").empty()) block.toolName = item.stringOr("name");
      StreamEvent event;
      event.type = StreamEvent::Type::ToolCallEnd;
      event.contentIndex = slot->contentIndex;
      event.toolCall = &block;
      event.partial = &message_;
      sink(event);
      slot->ended = true;
      slots_.erase(outputIndex);
    }
  }

  void finalizeResponse(const Json& response) {
    sawTerminal_ = true;
    if (const Json* id = response.find("id"); id && id->isString() && !id->asString().empty()) {
      message_.responseId = id->asString();
    }
    if (const Json* responseModel = response.find("model");
        responseModel && responseModel->isString() && !responseModel->asString().empty() &&
        !message_.responseModel && responseModel->asString() != model_.id) {
      message_.responseModel = responseModel->asString();
    }
    if (const Json* usage = response.find("usage"); usage && usage->isObject()) {
      parseResponsesUsage(*usage, model_, message_.usage);
    }
    const std::string status = response.stringOr("status");
    std::string incompleteReason;
    if (const Json* details = response.find("incomplete_details"); details && details->isObject()) {
      incompleteReason = details->stringOr("reason");
    }
    message_.rawStopReason = incompleteReason.empty() ? status : (status + "." + incompleteReason);
    if (status.empty()) {
      message_.stopReason = StopReason::Stop;
    } else if (status == "completed") {
      message_.stopReason = StopReason::Stop;
    } else if (status == "incomplete") {
      if (incompleteReason == "max_output_tokens") {
        message_.stopReason = StopReason::Length;
      } else {
        message_.stopReason = StopReason::Error;
        message_.errorMessage = incompleteReason.empty()
                                    ? "Response incomplete without a provider reason"
                                    : ("Response incomplete: " + incompleteReason);
      }
    } else if (status == "failed" || status == "cancelled") {
      message_.stopReason = StopReason::Error;
    } else if (status == "in_progress" || status == "queued") {
      message_.stopReason = StopReason::Stop;
    } else {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = "Unhandled response status: " + status;
    }
    bool hasToolCall = false;
    for (const auto& block : message_.content) {
      if (block.type == ContentType::ToolCall) {
        hasToolCall = true;
        break;
      }
    }
    if (hasToolCall && message_.stopReason == StopReason::Stop) {
      message_.stopReason = StopReason::ToolUse;
    }
  }

  Model model_;
  bool codex_ = false;
  std::map<std::string, std::string> grammarProperties_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool sawTerminal_ = false;
  std::string error_;
  std::map<int, Slot> slots_;
};

Json buildResponsesBody(const Model& model, const StreamRequest& request,
                         const std::string& modelName) {
  const bool supportsDeveloperRole = compatBool(model, "supportsDeveloperRole", true);
  const std::string instructionRole =
      (model.reasoning && supportsDeveloperRole) ? "developer" : "system";

  const Json grammarProperties = buildToolGrammarProperties(request.tools, model);
  Json body = Json::object();
  body.set("model", modelName);
  body.set("input", convertInput(request, instructionRole, grammarProperties));
  body.set("stream", true);
  body.set("store", false);
  std::string cacheRetention = request.cacheRetention;
  if (cacheRetention.empty()) {
    const char* envRetention = std::getenv("PI_CACHE_RETENTION");
    if (envRetention && std::string(envRetention) == "long") cacheRetention = "long";
    else if (envRetention && std::string(envRetention) == "none") cacheRetention = "none";
    else cacheRetention = "short";
  }
  const bool cacheDisabled = cacheRetention == "none";
  std::string promptCacheKeyMode = compatString(model, "promptCacheKeyMode", "");
  if (promptCacheKeyMode.empty()) promptCacheKeyMode = "auto";
  const bool supportsLongCache = compatBool(model, "supportsLongCacheRetention", true);
  const bool supportsExplicitPromptCacheMode =
      compatBool(model, "supportsExplicitPromptCacheMode", false);
  const bool sendPromptCacheKey =
      !cacheDisabled && promptCacheKeyMode != "disabled" &&
      (promptCacheKeyMode == "enabled" || promptCacheKeyMode == "auto");
  if (!request.sessionId.empty() && sendPromptCacheKey) {
    body.set("prompt_cache_key", clampPromptCacheKey(request.sessionId));
  }
  if (!cacheDisabled && cacheRetention == "long" && supportsLongCache && !supportsExplicitPromptCacheMode) {
    body.set("prompt_cache_retention", "24h");
  }
  if (supportsExplicitPromptCacheMode) {
    if (cacheDisabled) {
      body.set("prompt_cache_options", Json::object({{"mode", "explicit"}}));
    } else if (cacheRetention == "long" && supportsLongCache) {
      body.set("prompt_cache_options", Json::object({{"ttl", "30m"}}));
    }
  }
  if (compatBool(model, "supportsMaxOutputTokens", true)) {
    const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
    if (maxTokens > 0) {
      body.set("max_output_tokens", std::max<int64_t>(16, maxTokens));
    }
  }
  if (request.temperature) body.set("temperature", *request.temperature);
  if (!request.tools.empty()) body.set("tools", convertTools(request.tools, model));
  if (model.reasoning) {
    if (!request.reasoningEffort.empty()) {
      const std::string effort = mapThinkingEffort(model, request.reasoningEffort);
      Json reasoning = Json::object();
      reasoning.set("effort", effort);
      reasoning.set("summary", "auto");
      body.set("reasoning", std::move(reasoning));
      body.set("include", Json::array({Json("reasoning.encrypted_content")}));
    } else {
      std::string offEffort;
      if (disableReasoningWhenOff(model, &offEffort)) {
        Json reasoning = Json::object();
        reasoning.set("effort", offEffort);
        body.set("reasoning", std::move(reasoning));
      }
    }
  }
  if (request.samplingParams.isObject()) {
    for (const auto& kv : request.samplingParams.asObject()) body.set(kv.first, kv.second);
  }
  return body;
}

}  // namespace

PreparedRequest OpenAiResponsesAdapter::buildRequest(const ProviderConfig& provider,
                                                     const Model& model,
                                                     const StreamRequest& request) const {
  const std::string apiKey = resolveApiKey(provider);
  if (apiKey.empty()) {
    throw std::runtime_error("No API key for provider: " + provider.id);
  }
  std::string baseUrl = trimTrailingSlash(resolveCloudflareBaseUrl(
      !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl, provider));
  if (baseUrl.empty()) baseUrl = "https://api.openai.com/v1";
  PreparedRequest prepared;
  if (baseUrl.size() >= 10 && baseUrl.compare(baseUrl.size() - 10, 10, "/responses") == 0) {
    prepared.url = baseUrl;
  } else {
    prepared.url = baseUrl + "/responses";
  }
  prepared.headers.emplace_back("Content-Type", "application/json");
  prepared.headers.emplace_back("Accept", "text/event-stream");
  appendAuthHeaders(provider, apiKey, prepared.headers);
  std::string cacheRetention = request.cacheRetention;
  if (cacheRetention.empty()) {
    const char* envRetention = std::getenv("PI_CACHE_RETENTION");
    if (envRetention && std::string(envRetention) == "long") cacheRetention = "long";
    else if (envRetention && std::string(envRetention) == "none") cacheRetention = "none";
  }
  if (!request.sessionId.empty() && cacheRetention != "none") {
    const bool openrouter = provider.id == "openrouter" || baseUrl.find("openrouter.ai") != std::string::npos;
    const std::string format = compatString(model, "sessionAffinityFormat",
                                            openrouter ? "openrouter" : "openai");
    if (format == "openrouter") {
      prepared.headers.emplace_back("x-session-id", request.sessionId);
    } else {
      if (format == "openai") prepared.headers.emplace_back("session-id", request.sessionId);
      prepared.headers.emplace_back("x-client-request-id", request.sessionId);
    }
  }
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);

  Json body = buildResponsesBody(model, request, model.id);
  prepared.body = body.dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> OpenAiResponsesAdapter::createDecoder(const Model& model) const {
  return std::make_unique<ResponsesStreamDecoder>(model);
}

std::unique_ptr<StreamDecoder> OpenAiResponsesAdapter::createDecoderForRequest(
    const ProviderConfig& provider, const Model& model, const StreamRequest& request) const {
  (void)provider;
  Json grammarProperties = buildToolGrammarProperties(request.tools, model);
  std::map<std::string, std::string> map;
  if (grammarProperties.isObject()) {
    for (const auto& kv : grammarProperties.asObject()) {
      if (kv.second.isString()) map[kv.first] = kv.second.asString();
    }
  }
  return std::make_unique<ResponsesStreamDecoder>(model, false, std::move(map));
}


namespace {

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

void setHeader(std::vector<std::pair<std::string, std::string>>& headers, const std::string& name,
               const std::string& value) {
  const std::string lower = lowerAscii(name);
  for (auto& header : headers) {
    if (lowerAscii(header.first) == lower) {
      header.second = value;
      return;
    }
  }
  headers.emplace_back(name, value);
}

std::string extractCodexAccountId(const std::string& token) {
  const size_t first = token.find('.');
  if (first == std::string::npos) return {};
  const size_t second = token.find('.', first + 1);
  if (second == std::string::npos) return {};
  const std::string payloadPart = token.substr(first + 1, second - first - 1);
  std::vector<uint8_t> bytes;
  if (!base64UrlDecode(payloadPart, &bytes)) return {};
  const std::string payloadText(bytes.begin(), bytes.end());
  std::string parseError;
  Json payload = Json::parse(payloadText, &parseError);
  if (!parseError.empty() || !payload.isObject()) return {};
  const Json* auth = payload.find("https://api.openai.com/auth");
  if (!auth || !auth->isObject()) return {};
  const Json* accountId = auth->find("chatgpt_account_id");
  if (!accountId || !accountId->isString() || accountId->asString().empty()) return {};
  return accountId->asString();
}

std::string resolveCodexUrl(const std::string& baseUrl) {
  std::string normalized = trimTrailingSlash(baseUrl);
  if (normalized.empty()) normalized = "https://chatgpt.com/backend-api";
  if (normalized.size() >= 16 &&
      normalized.compare(normalized.size() - 16, 16, "/codex/responses") == 0) {
    return normalized;
  }
  if (normalized.size() >= 6 && normalized.compare(normalized.size() - 6, 6, "/codex") == 0) {
    return normalized + "/responses";
  }
  return normalized + "/codex/responses";
}

}  // namespace

PreparedRequest AzureOpenAiResponsesAdapter::buildRequest(const ProviderConfig& provider,
                                                          const Model& model,
                                                          const StreamRequest& request) const {
  const std::string apiKey = resolveApiKey(provider);
  if (apiKey.empty()) {
    const std::string providerName = model.provider.empty() ? provider.id : model.provider;
    throw std::runtime_error("No API key for provider: " + providerName);
  }
  PreparedRequest prepared;
  prepared.url = buildAzureResponsesUrl(model, provider, &request);
  prepared.headers.emplace_back("Content-Type", "application/json");
  prepared.headers.emplace_back("Accept", "text/event-stream");
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);
  if (provider.authScheme == "entra") {
    for (auto it = prepared.headers.begin(); it != prepared.headers.end();) {
      const std::string lower = lowerAscii(it->first);
      if (lower == "api-key" || lower == "authorization") {
        it = prepared.headers.erase(it);
      } else {
        ++it;
      }
    }
    if (!isHeaderSuppressed(provider, "authorization")) {
      prepared.headers.emplace_back("Authorization", "Bearer " + apiKey);
    }
  } else {
    bool replaced = false;
    for (auto& header : prepared.headers) {
      if (lowerAscii(header.first) == "api-key") {
        header.second = apiKey;
        replaced = true;
        break;
      }
    }
    if (!replaced) prepared.headers.emplace_back("api-key", apiKey);
    for (auto it = prepared.headers.begin(); it != prepared.headers.end();) {
      if (lowerAscii(it->first) == "authorization") {
        it = prepared.headers.erase(it);
      } else {
        ++it;
      }
    }
  }
  const std::string deploymentName = resolveAzureDeploymentName(model, provider, &request);
  Json body = buildResponsesBody(model, request, deploymentName);
  prepared.body = body.dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> AzureOpenAiResponsesAdapter::createDecoder(
    const Model& model) const {
  return std::make_unique<ResponsesStreamDecoder>(model);
}

std::unique_ptr<StreamDecoder> AzureOpenAiResponsesAdapter::createDecoderForRequest(
    const ProviderConfig& provider, const Model& model, const StreamRequest& request) const {
  (void)provider;
  Json grammarProperties = buildToolGrammarProperties(request.tools, model);
  std::map<std::string, std::string> map;
  if (grammarProperties.isObject()) {
    for (const auto& kv : grammarProperties.asObject()) {
      if (kv.second.isString()) map[kv.first] = kv.second.asString();
    }
  }
  return std::make_unique<ResponsesStreamDecoder>(model, false, std::move(map));
}

std::string AzureOpenAiResponsesAdapter::formatHttpError(const HttpResult& result) const {
  auto truncateBody = [](const std::string& text) {
    constexpr size_t kMaxProviderErrorBodyChars = 4000;
    if (text.size() <= kMaxProviderErrorBodyChars) return text;
    return text.substr(0, kMaxProviderErrorBodyChars) + "... [truncated " +
           std::to_string(text.size() - kMaxProviderErrorBodyChars) + " chars]";
  };
  std::string body = result.body;
  while (!body.empty() && std::isspace(static_cast<unsigned char>(body.front()))) {
    body.erase(body.begin());
  }
  std::string parsedError;
  bool hasErrorField = false;
  std::string parseError;
  Json parsed = Json::parse(body, &parseError);
  if (parseError.empty() && parsed.isObject()) {
    if (const Json* error = parsed.find("error")) {
      hasErrorField = true;
      if (error->isObject() && !error->asObject().empty()) {
        parsedError = error->dump();
      } else if (error->isString()) {
        parsedError = error->asString();
      } else if (error->isObject()) {
        parsedError.clear();
      }
    }
  }
  std::string detail;
  if (!parsedError.empty()) {
    parsedError = truncateBody(parsedError);
    detail = "Azure OpenAI API error (" + std::to_string(result.status) + "): " + parsedError;
  } else {
    std::string message;
    if (parseError.empty() && parsed.isObject()) {
      if (const Json* error = parsed.find("error"); error && error->isObject()) {
        message = error->stringOr("message");
        if (message.empty() && hasErrorField) message = error->dump();
      }
      if (message.empty()) message = parsed.stringOr("message");
    }
    if (message.empty()) {
      const std::string trimmed = truncateBody(body);
      if (!trimmed.empty()) {
        message = std::to_string(result.status) + " " + trimmed;
      } else {
        message = std::to_string(result.status) + " status code (no body)";
      }
    } else {
      message = std::to_string(result.status) + " " + truncateBody(message);
    }
    detail = "Azure OpenAI API error (" + std::to_string(result.status) + "): " + message;
  }
  return detail;
}

PreparedRequest OpenAiCodexResponsesAdapter::buildRequest(const ProviderConfig& provider,
                                                          const Model& model,
                                                          const StreamRequest& request) const {
  const std::string apiKey = resolveApiKey(provider);
  if (apiKey.empty()) {
    throw std::runtime_error("No API key for provider: " + provider.id);
  }
  const std::string accountId = extractCodexAccountId(apiKey);
  if (accountId.empty()) {
    throw std::runtime_error("Failed to extract accountId from token");
  }

  const std::string baseUrl = !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl;
  PreparedRequest prepared;
  prepared.url = resolveCodexUrl(baseUrl);

  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  prepared.headers.emplace_back("originator", "pi");
  appendProviderHeaders(provider, request, prepared.headers, &model);
  setHeader(prepared.headers, "Authorization", "Bearer " + apiKey);
  setHeader(prepared.headers, "chatgpt-account-id", accountId);
  setHeader(prepared.headers, "OpenAI-Beta", "responses=experimental");
  setHeader(prepared.headers, "accept", "text/event-stream");
  setHeader(prepared.headers, "content-type", "application/json");
  if (!request.sessionId.empty()) {
    const std::string sessionId = clampPromptCacheKey(request.sessionId);
    setHeader(prepared.headers, "session-id", sessionId);
    setHeader(prepared.headers, "x-client-request-id", sessionId);
  }

  const bool supportsDeveloperRole = compatBool(model, "supportsDeveloperRole", true);
  const std::string instructionRole =
      (model.reasoning && supportsDeveloperRole) ? "developer" : "system";

  Json body = Json::object();
  body.set("model", model.id);
  body.set("store", false);
  body.set("stream", true);
  const Json grammarProperties = buildToolGrammarProperties(request.tools, model);
  body.set("input", convertInput(request, instructionRole, grammarProperties));
  {
    Json text = Json::object();
    text.set("verbosity", "low");
    body.set("text", std::move(text));
  }
  body.set("include", Json::array({Json("reasoning.encrypted_content")}));
  if (!request.sessionId.empty()) {
    body.set("prompt_cache_key", clampPromptCacheKey(request.sessionId));
  }
  body.set("tool_choice", "auto");
  body.set("parallel_tool_calls", true);

  if (compatBool(model, "supportsMaxOutputTokens", true)) {
    const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
    if (maxTokens > 0) {
      body.set("max_output_tokens", std::max<int64_t>(16, maxTokens));
    }
  }
  if (request.temperature) body.set("temperature", *request.temperature);
  if (!request.tools.empty()) body.set("tools", convertTools(request.tools, model));

  if (request.samplingParams.isObject()) {
    for (const auto& kv : request.samplingParams.asObject()) body.set(kv.first, kv.second);
  }
  const std::string& effortInput = request.reasoningEffort;
  const bool isOff = effortInput.empty() || effortInput == "off" || effortInput == "none";
  if (!isOff) {
    std::string effort = mapThinkingEffort(model, effortInput);
    if (!effort.empty()) {
      Json reasoning = Json::object();
      reasoning.set("effort", effort);
      reasoning.set("summary", "auto");
      body.set("reasoning", std::move(reasoning));
    }
  } else if (model.reasoning) {
    bool omit = false;
    std::string effort = "none";
    if (const Json* map = model.raw.find("thinkingLevelMap"); map && map->isObject()) {
      if (const Json* off = map->find("off")) {
        if (off->isNull()) omit = true;
        else if (off->isString()) effort = off->asString();
      }
    }
    if (!omit) {
      Json reasoning = Json::object();
      reasoning.set("effort", effort);
      reasoning.set("summary", "auto");
      body.set("reasoning", std::move(reasoning));
    }
  }
  prepared.body = body.dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> OpenAiCodexResponsesAdapter::createDecoder(
    const Model& model) const {
  return std::make_unique<ResponsesStreamDecoder>(model, true);
}

std::unique_ptr<StreamDecoder> OpenAiCodexResponsesAdapter::createDecoderForRequest(
    const ProviderConfig& provider, const Model& model, const StreamRequest& request) const {
  (void)provider;
  Json grammarProperties = buildToolGrammarProperties(request.tools, model);
  std::map<std::string, std::string> map;
  if (grammarProperties.isObject()) {
    for (const auto& kv : grammarProperties.asObject()) {
      if (kv.second.isString()) map[kv.first] = kv.second.asString();
    }
  }
  return std::make_unique<ResponsesStreamDecoder>(model, true, std::move(map));
}

}  // namespace pi::ai
