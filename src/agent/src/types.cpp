#include "pi/agent/types.hpp"

#include <chrono>
#include <utility>

namespace pi::agent {

using pi::ai::Json;

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

Json imageBlockToJson(const pi::ai::ContentBlock& block) {
  Json out = Json::object();
  out.set("type", "image");
  out.set("data", block.imageData);
  out.set("mimeType", block.mimeType);
  return out;
}

}  // namespace

std::string toString(ThinkingLevel level) {
  switch (level) {
    case ThinkingLevel::Off:
      return "off";
    case ThinkingLevel::Minimal:
      return "minimal";
    case ThinkingLevel::Low:
      return "low";
    case ThinkingLevel::Medium:
      return "medium";
    case ThinkingLevel::High:
      return "high";
    case ThinkingLevel::Xhigh:
      return "xhigh";
    case ThinkingLevel::Max:
      return "max";
  }
  return "off";
}

bool parseThinkingLevel(std::string_view value, ThinkingLevel& out) {
  if (value == "off") {
    out = ThinkingLevel::Off;
    return true;
  }
  if (value == "minimal") {
    out = ThinkingLevel::Minimal;
    return true;
  }
  if (value == "low") {
    out = ThinkingLevel::Low;
    return true;
  }
  if (value == "medium") {
    out = ThinkingLevel::Medium;
    return true;
  }
  if (value == "high") {
    out = ThinkingLevel::High;
    return true;
  }
  if (value == "xhigh") {
    out = ThinkingLevel::Xhigh;
    return true;
  }
  if (value == "max") {
    out = ThinkingLevel::Max;
    return true;
  }
  return false;
}

std::string thinkingLevelToEffort(ThinkingLevel level) {
  if (level == ThinkingLevel::Off) return "";
  return toString(level);
}

std::string toString(QueueMode mode) {
  return mode == QueueMode::All ? "all" : "one-at-a-time";
}

std::string toString(ToolExecutionMode mode) {
  return mode == ToolExecutionMode::Sequential ? "sequential" : "parallel";
}

ToolResult ToolResult::text(std::string value) {
  ToolResult result;
  result.content.push_back(pi::ai::ContentBlock::makeText(std::move(value)));
  return result;
}

ToolResult ToolResult::error(std::string message) {
  ToolResult result = text(std::move(message));
  result.details = pi::ai::Json::object();
  result.isError = true;
  return result;
}

AgentMessage AgentMessage::makeSystem(std::string text) {
  AgentMessage message;
  message.role = Role::System;
  message.systemText = std::move(text);
  message.timestamp = nowMs();
  return message;
}

AgentMessage AgentMessage::makeUser(std::string text) {
  AgentMessage message;
  message.role = Role::User;
  message.content.push_back(pi::ai::ContentBlock::makeText(std::move(text)));
  message.timestamp = nowMs();
  return message;
}

AgentMessage AgentMessage::makeUser(std::vector<pi::ai::ContentBlock> blocks) {
  AgentMessage message;
  message.role = Role::User;
  message.content = std::move(blocks);
  message.timestamp = nowMs();
  return message;
}

AgentMessage AgentMessage::makeAssistant(pi::ai::AssistantMessage assistant) {
  AgentMessage message;
  message.role = Role::Assistant;
  if (assistant.timestamp == 0) assistant.timestamp = nowMs();
  message.timestamp = assistant.timestamp;
  message.assistant = std::move(assistant);
  return message;
}

AgentMessage AgentMessage::makeToolResult(ToolResultMessage result) {
  AgentMessage message;
  message.role = Role::ToolResult;
  if (result.timestamp == 0) result.timestamp = nowMs();
  message.timestamp = result.timestamp;
  message.toolResult = std::move(result);
  return message;
}

std::string AgentMessage::roleName() const {
  switch (role) {
    case Role::System:
      return "system";
    case Role::User:
      return "user";
    case Role::Assistant:
      return "assistant";
    case Role::ToolResult:
      return "toolResult";
  }
  return "user";
}

const std::vector<pi::ai::ContentBlock>& AgentMessage::assistantContent() const {
  static const std::vector<pi::ai::ContentBlock> kEmpty;
  return assistant ? assistant->content : kEmpty;
}

pi::ai::ChatMessage AgentMessage::toChatMessage() const {
  pi::ai::ChatMessage chat;
  chat.role = roleName();
  chat.timestamp = timestamp;
  switch (role) {
    case Role::System:
      chat.content.push_back(pi::ai::ContentBlock::makeText(systemText));
      break;
    case Role::User:
      chat.content = content;
      break;
    case Role::Assistant:
      if (assistant) {
        chat.content = assistant->content;
        chat.sourceProvider = assistant->provider;
        chat.sourceApi = assistant->api;
        chat.sourceModel = assistant->model;
      }
      break;
    case Role::ToolResult:
      if (toolResult) {
        chat.content = toolResult->content;
        chat.toolCallId = toolResult->toolCallId;
        chat.toolName = toolResult->toolName;
        chat.isError = toolResult->isError;
      }
      break;
  }
  return chat;
}

Json contentBlockToJson(const pi::ai::ContentBlock& block) {
  Json out = Json::object();
  switch (block.type) {
    case pi::ai::ContentType::Text:
      out.set("type", "text");
      out.set("text", block.text);
      break;
    case pi::ai::ContentType::Thinking:
      out.set("type", "thinking");
      out.set("thinking", block.text);
      if (!block.thinkingSignature.empty()) out.set("thinkingSignature", block.thinkingSignature);
      if (block.redacted) out.set("redacted", true);
      break;
    case pi::ai::ContentType::ToolCall:
      out.set("type", "toolCall");
      out.set("id", block.toolCallId);
      out.set("name", block.toolName);
      out.set("arguments", block.arguments);
      if (!block.argumentsError.empty()) out.set("argumentsError", block.argumentsError);
      break;
    case pi::ai::ContentType::Image:
      out = imageBlockToJson(block);
      break;
  }
  return out;
}

Json assistantMessageToJson(const pi::ai::AssistantMessage& message) {
  Json content = Json::array();
  for (const auto& block : message.content) {
    content.push(contentBlockToJson(block));
  }
  Json out = Json::object();
  out.set("role", "assistant");
  out.set("content", std::move(content));
  out.set("api", message.api);
  out.set("provider", message.provider);
  out.set("model", message.model);
  if (message.responseModel) out.set("responseModel", *message.responseModel);
  if (message.responseId) out.set("responseId", *message.responseId);
  out.set("usage", pi::ai::usageToJson(message.usage));
  out.set("stopReason", pi::ai::toString(message.stopReason));
  if (message.errorMessage) out.set("errorMessage", *message.errorMessage);
  if (message.rawStopReason) out.set("rawStopReason", *message.rawStopReason);
  if (message.thinkingLevel) out.set("thinkingLevel", *message.thinkingLevel);
  if (message.durationMs) out.set("durationMs", *message.durationMs);
  if (message.diagnostics.isArray() && !message.diagnostics.asArray().empty()) {
    out.set("diagnostics", message.diagnostics);
  }
  out.set("timestamp", message.timestamp);
  return out;
}

Json toolResultToJson(const ToolResult& result) {
  Json content = Json::array();
  for (const auto& block : result.content) {
    if (block.type == pi::ai::ContentType::Image) {
      content.push(imageBlockToJson(block));
    } else {
      content.push(contentBlockToJson(block));
    }
  }
  Json out = Json::object();
  out.set("content", std::move(content));
  if (!result.details.isNull()) out.set("details", result.details);
  if (result.structuredContent) out.set("structuredContent", *result.structuredContent);
  if (result.usage) out.set("usage", pi::ai::usageToJson(*result.usage));
  if (result.isError) out.set("isError", true);
  if (result.terminate) out.set("terminate", true);
  return out;
}

Json nestedToolCallsToJson(const NestedToolCalls& nested) {
  Json calls = Json::array();
  for (const auto& call : nested.calls) {
    Json item = Json::object();
    item.set("id", call.id);
    item.set("name", call.name);
    if (call.arguments) item.set("arguments", *call.arguments);
    if (call.argumentsBytes) item.set("argumentsBytes", *call.argumentsBytes);
    item.set("status", call.status);
    if (call.durationMs) item.set("durationMs", *call.durationMs);
    if (call.error) item.set("error", *call.error);
    calls.push(std::move(item));
  }
  Json out = Json::object();
  out.set("calls", std::move(calls));
  out.set("complete", nested.complete);
  return out;
}

Json agentMessageToJson(const AgentMessage& message) {
  switch (message.role) {
    case AgentMessage::Role::System: {
      Json out = Json::object();
      out.set("role", "system");
      out.set("content", message.systemText);
      out.set("timestamp", message.timestamp);
      return out;
    }
    case AgentMessage::Role::User: {
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == pi::ai::ContentType::Image) {
          content.push(imageBlockToJson(block));
        } else {
          content.push(contentBlockToJson(block));
        }
      }
      Json out = Json::object();
      out.set("role", "user");
      out.set("content", std::move(content));
      out.set("timestamp", message.timestamp);
      return out;
    }
    case AgentMessage::Role::Assistant: {
      if (!message.assistant) {
        Json out = Json::object();
        out.set("role", "assistant");
        out.set("timestamp", message.timestamp);
        return out;
      }
      return assistantMessageToJson(*message.assistant);
    }
    case AgentMessage::Role::ToolResult: {
      Json content = Json::array();
      Json out = Json::object();
      out.set("role", "toolResult");
      if (message.toolResult) {
        const auto& result = *message.toolResult;
        for (const auto& block : result.content) {
          if (block.type == pi::ai::ContentType::Image) {
            content.push(imageBlockToJson(block));
          } else {
            content.push(contentBlockToJson(block));
          }
        }
        out.set("toolCallId", result.toolCallId);
        out.set("toolName", result.toolName);
        out.set("content", std::move(content));
        if (!result.details.isNull()) out.set("details", result.details);
        if (result.usage) out.set("usage", pi::ai::usageToJson(*result.usage));
        if (result.nestedCalls) out.set("nestedCalls", nestedToolCallsToJson(*result.nestedCalls));
        out.set("isError", result.isError);
        out.set("timestamp", result.timestamp);
        if (result.durationMs) out.set("durationMs", *result.durationMs);
      } else {
        out.set("content", std::move(content));
        out.set("isError", false);
        out.set("timestamp", message.timestamp);
      }
      return out;
    }
  }
  return Json::object();
}

Json assistantStreamEventToJson(const pi::ai::StreamEvent& event, const AgentMessage* partialMessage) {
  using T = pi::ai::StreamEvent::Type;
  auto partialJson = [&]() {
    Json out = Json::object();
    if (partialMessage && partialMessage->assistant) {
      out = assistantMessageToJson(*partialMessage->assistant);
    }
    return out;
  };
  Json out = Json::object();
  switch (event.type) {
    case T::Start:
      out.set("type", "start");
      out.set("partial", partialJson());
      break;
    case T::TextStart:
      out.set("type", "text_start");
      out.set("contentIndex", event.contentIndex);
      out.set("partial", partialJson());
      break;
    case T::TextDelta:
      out.set("type", "text_delta");
      out.set("contentIndex", event.contentIndex);
      out.set("delta", event.delta);
      out.set("partial", partialJson());
      break;
    case T::TextEnd:
      out.set("type", "text_end");
      out.set("contentIndex", event.contentIndex);
      out.set("content", event.content);
      out.set("partial", partialJson());
      break;
    case T::ThinkingStart:
      out.set("type", "thinking_start");
      out.set("contentIndex", event.contentIndex);
      out.set("partial", partialJson());
      break;
    case T::ThinkingDelta:
      out.set("type", "thinking_delta");
      out.set("contentIndex", event.contentIndex);
      out.set("delta", event.delta);
      out.set("partial", partialJson());
      break;
    case T::ThinkingEnd:
      out.set("type", "thinking_end");
      out.set("contentIndex", event.contentIndex);
      out.set("content", event.content);
      out.set("partial", partialJson());
      break;
    case T::ToolCallStart:
      out.set("type", "toolcall_start");
      out.set("contentIndex", event.contentIndex);
      out.set("partial", partialJson());
      break;
    case T::ToolCallDelta:
      out.set("type", "toolcall_delta");
      out.set("contentIndex", event.contentIndex);
      out.set("delta", event.delta);
      out.set("partial", partialJson());
      break;
    case T::ToolCallEnd: {
      out.set("type", "toolcall_end");
      out.set("contentIndex", event.contentIndex);
      Json toolCall = Json::object();
      if (partialMessage && partialMessage->assistant && event.contentIndex >= 0 &&
          event.contentIndex < static_cast<int>(partialMessage->assistant->content.size())) {
        toolCall = contentBlockToJson(
            partialMessage->assistant->content[static_cast<size_t>(event.contentIndex)]);
      }
      out.set("toolCall", toolCall);
      out.set("partial", partialJson());
      break;
    }
    case T::Done:
      out.set("type", "done");
      out.set("reason", pi::ai::toString(event.reason));
      out.set("message", partialJson());
      break;
    case T::Error:
      out.set("type", "error");
      out.set("reason", pi::ai::toString(event.reason));
      out.set("error", partialJson());
      break;
  }
  return out;
}

pi::ai::Usage combineUsage(const pi::ai::Usage& first, const pi::ai::Usage& second) {
  pi::ai::Usage out;
  out.input = first.input + second.input;
  out.output = first.output + second.output;
  out.cacheRead = first.cacheRead + second.cacheRead;
  out.cacheWrite = first.cacheWrite + second.cacheWrite;
  // Keep the optional splits only when either side reports them.
  if (first.cacheWrite1h || second.cacheWrite1h) {
    out.cacheWrite1h = first.cacheWrite1h.value_or(0) + second.cacheWrite1h.value_or(0);
  }
  if (first.reasoning || second.reasoning) {
    out.reasoning = first.reasoning.value_or(0) + second.reasoning.value_or(0);
  }
  if (first.imageOutput || second.imageOutput) {
    out.imageOutput = first.imageOutput.value_or(0) + second.imageOutput.value_or(0);
  }
  out.totalTokens = first.totalTokens + second.totalTokens;
  out.cost.input = first.cost.input + second.cost.input;
  out.cost.output = first.cost.output + second.cost.output;
  out.cost.cacheRead = first.cost.cacheRead + second.cost.cacheRead;
  out.cost.cacheWrite = first.cost.cacheWrite + second.cost.cacheWrite;
  out.cost.total = first.cost.total + second.cost.total;
  // A sum is provider-reported only when every part is.
  out.cost.totalFromProvider =
      first.cost.totalFromProvider && second.cost.totalFromProvider;
  return out;
}

std::string agentEventTypeName(AgentEvent::Type type) {
  switch (type) {
    case AgentEvent::Type::AgentStart:
      return "agent_start";
    case AgentEvent::Type::AgentEnd:
      return "agent_end";
    case AgentEvent::Type::TurnStart:
      return "turn_start";
    case AgentEvent::Type::TurnEnd:
      return "turn_end";
    case AgentEvent::Type::MessageStart:
      return "message_start";
    case AgentEvent::Type::MessageUpdate:
      return "message_update";
    case AgentEvent::Type::MessageEnd:
      return "message_end";
    case AgentEvent::Type::ToolExecutionStart:
      return "tool_execution_start";
    case AgentEvent::Type::ToolExecutionUpdate:
      return "tool_execution_update";
    case AgentEvent::Type::ToolExecutionEnd:
      return "tool_execution_end";
  }
  return "agent_start";
}

Json AgentEvent::toJson() const {
  Json out = Json::object();
  out.set("type", agentEventTypeName(type));
  switch (type) {
    case Type::AgentStart:
    case Type::TurnStart:
      break;
    case Type::AgentEnd: {
      Json list = Json::array();
      for (const auto& item : messages) list.push(agentMessageToJson(item));
      out.set("messages", std::move(list));
      break;
    }
    case Type::TurnEnd: {
      if (message) out.set("message", agentMessageToJson(*message));
      Json list = Json::array();
      for (const auto& toolResult : toolResults) {
        list.push(agentMessageToJson(AgentMessage::makeToolResult(toolResult)));
      }
      out.set("toolResults", std::move(list));
      break;
    }
    case Type::MessageStart:
    case Type::MessageEnd:
      if (message) out.set("message", agentMessageToJson(*message));
      break;
    case Type::MessageUpdate:
      if (message) out.set("message", agentMessageToJson(*message));
      if (streamEvent) {
        out.set("assistantMessageEvent",
                assistantStreamEventToJson(*streamEvent, message ? &(*message) : nullptr));
      }
      break;
    case Type::ToolExecutionStart:
      out.set("toolCallId", toolCallId);
      out.set("toolName", toolName);
      out.set("args", args);
      if (!parentToolCallId.empty()) out.set("parentToolCallId", parentToolCallId);
      break;
    case Type::ToolExecutionUpdate:
      out.set("toolCallId", toolCallId);
      out.set("toolName", toolName);
      out.set("args", args);
      out.set("partialResult", toolResultToJson(result));
      if (!parentToolCallId.empty()) out.set("parentToolCallId", parentToolCallId);
      break;
    case Type::ToolExecutionEnd:
      out.set("toolCallId", toolCallId);
      out.set("toolName", toolName);
      out.set("result", toolResultToJson(result));
      out.set("isError", isError);
      if (durationMs) out.set("durationMs", *durationMs);
      if (!parentToolCallId.empty()) out.set("parentToolCallId", parentToolCallId);
      break;
  }
  return out;
}

}  // namespace pi::agent
