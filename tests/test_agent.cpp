#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "pi/agent/agent.hpp"

using namespace pi::agent;
using pi::ai::ContentBlock;
using pi::ai::ContentType;
using pi::ai::Json;
using pi::ai::StopReason;

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": "     \
                << #cond << "\n";                                                \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

#define CHECK_EQ(a, b)                                                           \
  do {                                                                           \
    auto _a = (a);                                                               \
    auto _b = (b);                                                               \
    if (!(_a == _b)) {                                                           \
      std::cerr << "CHECK_EQ failed at " << __FILE__ << ":" << __LINE__ << ": "  \
                << #a << " == " << #b << "\n";                                   \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

struct ScriptedResponse {
  std::string text;
  std::vector<ContentBlock> toolCalls;
  StopReason stopReason = StopReason::Stop;
  bool failBeforeStart = false;
  std::string error;
  std::function<void(const Agent&)> duringStream;  // optional side effect
};

struct FakeModel {
  std::vector<ScriptedResponse> responses;
  std::vector<pi::ai::StreamRequest> requests;
  size_t next = 0;
  const Agent* agent = nullptr;

  StreamFn fn() {
    return [this](const pi::ai::ProviderConfig& provider, const pi::ai::Model& model,
                  const pi::ai::StreamRequest& request, const StreamCallbacks& callbacks) {
      requests.push_back(request);
      size_t index = next++;
      ScriptedResponse empty;
      ScriptedResponse response = index < responses.size() ? responses[index] : empty;
      pi::ai::AssistantMessage partial;
      partial.api = model.api;
      partial.provider = model.provider;
      partial.model = model.id;
      partial.timestamp = nowMs();
      partial.stopReason = StopReason::Pending;

      if (callbacks.cancel && callbacks.cancel->isCancelled()) {
        StreamResult aborted;
        aborted.ok = false;
        aborted.error = "Request was aborted";
        aborted.message = partial;
        aborted.message.stopReason = StopReason::Aborted;
        aborted.message.errorMessage = aborted.error;
        return aborted;
      }

      if (response.failBeforeStart) {
        StreamResult failed;
        failed.ok = false;
        failed.error = response.error.empty() ? "provider failed" : response.error;
        failed.message = partial;
        failed.message.stopReason = StopReason::Error;
        failed.message.errorMessage = failed.error;
        return failed;
      }

      if (response.duringStream && agent) response.duringStream(*agent);
      if (callbacks.cancel && callbacks.cancel->isCancelled()) {
        StreamResult aborted;
        aborted.ok = false;
        aborted.error = "Request was aborted";
        aborted.message = partial;
        aborted.message.stopReason = StopReason::Aborted;
        aborted.message.errorMessage = aborted.error;
        return aborted;
      }

      auto emit = [&](pi::ai::StreamEvent::Type type, int contentIndex, const std::string& delta,
                      const std::string& content) {
        if (!callbacks.onEvent) return;
        pi::ai::StreamEvent event;
        event.type = type;
        event.contentIndex = contentIndex;
        event.delta = delta;
        event.content = content;
        event.partial = &partial;
        callbacks.onEvent(event);
      };

      emit(pi::ai::StreamEvent::Type::Start, -1, "", "");
      if (!response.text.empty()) {
        partial.content.push_back(ContentBlock::makeText(""));
        int idx = static_cast<int>(partial.content.size()) - 1;
        emit(pi::ai::StreamEvent::Type::TextStart, idx, "", "");
        size_t split = response.text.size() / 2;
        if (split == 0) split = response.text.size();
        std::vector<std::string> chunks{response.text.substr(0, split),
                                        response.text.substr(split)};
        for (const auto& chunk : chunks) {
          if (chunk.empty()) continue;
          partial.content[static_cast<size_t>(idx)].text += chunk;
          emit(pi::ai::StreamEvent::Type::TextDelta, idx, chunk, "");
        }
        emit(pi::ai::StreamEvent::Type::TextEnd, idx, "", response.text);
      }
      for (const auto& call : response.toolCalls) {
        partial.content.push_back(call);
        int idx = static_cast<int>(partial.content.size()) - 1;
        emit(pi::ai::StreamEvent::Type::ToolCallStart, idx, "", "");
        emit(pi::ai::StreamEvent::Type::ToolCallDelta, idx, call.arguments.dump(), "");
        pi::ai::StreamEvent endEvent;
        endEvent.type = pi::ai::StreamEvent::Type::ToolCallEnd;
        endEvent.contentIndex = idx;
        endEvent.toolCall = &partial.content.back();
        endEvent.partial = &partial;
        if (callbacks.onEvent) callbacks.onEvent(endEvent);
      }

      StopReason stopReason = response.stopReason;
      if (stopReason == StopReason::Pending) {
        stopReason = response.toolCalls.empty() ? StopReason::Stop : StopReason::ToolUse;
      }
      partial.stopReason = stopReason;

      StreamResult out;
      out.ok = true;
      out.message = partial;
      out.message.stopReason = stopReason;
      if (!response.toolCalls.empty() && out.message.stopReason == StopReason::Stop) {
        out.message.stopReason = StopReason::ToolUse;
      }
      return out;
    };
  }
};

struct ScriptedTool : Tool {
  std::string toolName;
  std::string toolDescription = "test tool";
  std::optional<ToolExecutionMode> mode;
  std::function<ToolResult(const std::string&, const Json&, CancelToken&, const ToolUpdateCallback&)>
      body;
  std::atomic<int> calls{0};
  std::vector<Json> receivedArgs;

  ScriptedTool(std::string name,
               std::function<ToolResult(const std::string&, const Json&, CancelToken&,
                                        const ToolUpdateCallback&)>
                   fn)
      : toolName(std::move(name)), body(std::move(fn)) {}

  std::string name() const override { return toolName; }
  std::string description() const override { return toolDescription; }
  Json parameters() const override {
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", Json::object());
    return schema;
  }
  std::optional<ToolExecutionMode> executionMode() const override { return mode; }
  ToolResult execute(const std::string& id, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    ++calls;
    receivedArgs.push_back(args);
    return body(id, args, cancel, onUpdate);
  }
};

std::vector<std::string> eventTypes(const std::vector<AgentEvent>& events) {
  std::vector<std::string> types;
  for (const auto& event : events) types.push_back(agentEventTypeName(event.type));
  return types;
}

std::string join(const std::vector<std::string>& values) {
  std::string out;
  for (const auto& value : values) {
    if (!out.empty()) out += ",";
    out += value;
  }
  return out;
}

ContentBlock makeToolCall(std::string id, std::string name, Json args) {
  return ContentBlock::makeToolCall(std::move(id), std::move(name), std::move(args));
}

AgentOptions baseOptions(FakeModel& fake, std::vector<ToolPtr> tools = {}) {
  AgentOptions options;
  options.systemPrompt = "sys";
  options.provider.id = "mock";
  options.provider.api = "openai-completions";
  options.provider.baseUrl = "http://127.0.0.1:1";
  options.provider.apiKey = "test";
  options.model.id = "mock-model";
  options.model.provider = "mock";
  options.model.api = "openai-completions";
  options.tools = std::move(tools);
  options.streamFn = fake.fn();
  return options;
}

void testBasicText() {
  FakeModel fake;
  ScriptedResponse response;
  response.text = "Hello";
  fake.responses.push_back(response);
  Agent agent(baseOptions(fake));
  fake.agent = &agent;
  std::vector<AgentEvent> events;
  agent.addEventListener([&](const AgentEvent& event) { events.push_back(event); });

  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(result.stopReason, StopReason::Stop);
  CHECK_EQ(agent.messageCount(), static_cast<size_t>(2));
  CHECK_EQ(result.newMessages.size(), static_cast<size_t>(2));
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(1));
  if (fake.requests.size() == 1) {
    CHECK_EQ(fake.requests[0].systemPrompt, std::string("sys"));
    CHECK_EQ(fake.requests[0].messages.size(), static_cast<size_t>(1));
    CHECK_EQ(fake.requests[0].messages[0].role, std::string("user"));
  }
  const std::string expected =
      "agent_start,turn_start,message_start,message_end,message_start,message_update,message_update,"
      "message_update,message_update,message_end,turn_end,agent_end";
  const std::string actual = join(eventTypes(events));
  if (actual != expected) {
    std::cerr << "basic event sequence mismatch:\n  expected: " << expected << "\n  actual:   "
              << actual << "\n";
    ++failures;
  }
  // Verify pi-compatible JSON structure on key events.
  CHECK(events.front().toJson().at("type").asString() == "agent_start");
  bool sawDelta = false;
  bool sawToolCallEnd = false;
  for (const auto& event : events) {
    if (event.type == AgentEvent::Type::MessageUpdate && event.streamEvent) {
      Json json = event.toJson();
      const Json& update = json.at("assistantMessageEvent");
      if (update.stringOr("type") == "text_delta") {
        sawDelta = true;
        CHECK(update.at("delta").asString() == "He" || update.at("delta").asString() == "llo");
        CHECK(update.at("partial").at("role").asString() == "assistant");
      }
      if (update.stringOr("type") == "toolcall_end") sawToolCallEnd = true;
    }
  }
  CHECK(sawDelta);
  CHECK(!sawToolCallEnd);
  const AgentEvent& end = events.back();
  CHECK_EQ(end.messages.size(), static_cast<size_t>(2));
  const Json endJson = end.toJson();
  CHECK_EQ(endJson.at("messages").asArray().size(), static_cast<size_t>(2));
  CHECK_EQ(endJson.at("messages").asArray()[1].at("role").asString(), std::string("assistant"));
  CHECK_EQ(endJson.at("messages").asArray()[1].at("stopReason").asString(), std::string("stop"));
  CHECK_EQ(endJson.at("messages").asArray()[1].at("content").asArray()[0].at("text").asString(),
           std::string("Hello"));
}

void testToolLoop() {
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::ToolUse;
  first.toolCalls.push_back(makeToolCall("call_1", "echo", Json::object({{"text", "hi"}})));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "done";
  fake.responses.push_back(second);

  auto echo = std::make_shared<ScriptedTool>(
      "echo", [](const std::string&, const Json& args, CancelToken&, const ToolUpdateCallback& onUpdate) {
        if (onUpdate) onUpdate(ToolResult::text("partial"));
        return ToolResult::text("echo:" + args.stringOr("text"));
      });
  Agent agent(baseOptions(fake, {echo}));
  fake.agent = &agent;
  std::vector<AgentEvent> events;
  agent.addEventListener([&](const AgentEvent& event) { events.push_back(event); });

  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(echo->calls.load(), 1);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(2));
  CHECK_EQ(agent.messageCount(), static_cast<size_t>(4));
  CHECK_EQ(result.newMessages.size(), static_cast<size_t>(4));
  if (fake.requests.size() == 2) {
    CHECK_EQ(fake.requests[0].tools.size(), static_cast<size_t>(1));
    CHECK_EQ(fake.requests[0].tools[0].name, std::string("echo"));
    const auto& msgs = fake.requests[1].messages;
    CHECK_EQ(msgs.size(), static_cast<size_t>(3));
    if (msgs.size() == 3) {
      CHECK_EQ(msgs[1].role, std::string("assistant"));
      CHECK_EQ(msgs[1].content.size(), static_cast<size_t>(1));
      CHECK_EQ(msgs[1].content[0].type, ContentType::ToolCall);
      CHECK_EQ(msgs[2].role, std::string("toolResult"));
      CHECK_EQ(msgs[2].toolCallId, std::string("call_1"));
      CHECK_EQ(msgs[2].content[0].text, std::string("echo:hi"));
    }
  }
  bool sawStart = false;
  bool sawUpdate = false;
  bool sawEnd = false;
  bool sawToolMessageEnd = false;
  for (const auto& event : events) {
    if (event.type == AgentEvent::Type::ToolExecutionStart) sawStart = true;
    if (event.type == AgentEvent::Type::ToolExecutionUpdate) {
      sawUpdate = true;
      CHECK_EQ(event.toJson().at("partialResult").at("content").asArray()[0].at("text").asString(),
               std::string("partial"));
    }
    if (event.type == AgentEvent::Type::ToolExecutionEnd) {
      sawEnd = true;
      CHECK(!event.isError);
      Json json = event.toJson();
      CHECK_EQ(json.at("toolCallId").asString(), std::string("call_1"));
      CHECK_EQ(json.at("result").at("content").asArray()[0].at("text").asString(),
               std::string("echo:hi"));
    }
    if (event.type == AgentEvent::Type::MessageEnd && event.message &&
        event.message->role == AgentMessage::Role::ToolResult) {
      sawToolMessageEnd = true;
    }
  }
  CHECK(sawStart);
  CHECK(sawUpdate);
  CHECK(sawEnd);
  CHECK(sawToolMessageEnd);

  bool sawTurnEndWithToolResults = false;
  for (const auto& event : events) {
    if (event.type == AgentEvent::Type::TurnEnd && event.toolResults.size() == 1) {
      sawTurnEndWithToolResults = true;
      CHECK_EQ(event.toolResults[0].toolCallId, std::string("call_1"));
      CHECK_EQ(event.toolResults[0].content[0].text, std::string("echo:hi"));
    }
  }
  CHECK(sawTurnEndWithToolResults);
}

void testHooks() {
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::ToolUse;
  first.toolCalls.push_back(makeToolCall("b1", "blocked", Json::object()));
  first.toolCalls.push_back(makeToolCall("e1", "echo", Json::object({{"text", "original"}})));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "done";
  fake.responses.push_back(second);

  auto blocked = std::make_shared<ScriptedTool>(
      "blocked", [](const std::string&, const Json&, CancelToken&, const ToolUpdateCallback&) {
        return ToolResult::text("should not run");
      });
  auto echo = std::make_shared<ScriptedTool>(
      "echo", [](const std::string&, const Json& args, CancelToken&, const ToolUpdateCallback&) {
        return ToolResult::text("echo:" + args.stringOr("text"));
      });

  AgentOptions options = baseOptions(fake, {blocked, echo});
  options.beforeToolCall = [](const BeforeToolCallContext& context, CancelToken&) {
    BeforeToolCallResult result;
    if (context.toolCall->toolName == "blocked") {
      result.block = true;
      result.reason = "nope";
    } else if (context.toolCall->toolName == "echo") {
      Json args = *context.args;
      args.set("text", "modified");
      result.args = args;
    }
    return result;
  };
  options.afterToolCall = [](const AfterToolCallContext& context, CancelToken&) {
    AfterToolCallResult result;
    if (context.toolCall->toolName == "echo") {
      result.content = std::vector<ContentBlock>{ContentBlock::makeText("after")};
      result.isError = true;
    }
    return result;
  };
  Agent agent(options);
  fake.agent = &agent;
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(blocked->calls.load(), 0);
  CHECK_EQ(echo->calls.load(), 1);
  if (echo->calls.load() == 1) {
    CHECK_EQ(echo->receivedArgs[0].stringOr("text"), std::string("modified"));
  }
  CHECK_EQ(agent.messageCount(), static_cast<size_t>(5));
  auto messages = agent.messages();
  if (messages.size() == 5) {
    const auto& toolResults = messages[2].toolResult;
    CHECK(toolResults.has_value());
    if (toolResults) {
      CHECK_EQ(toolResults->toolCallId, std::string("b1"));
      CHECK(toolResults->isError);
      CHECK_EQ(toolResults->content[0].text, std::string("nope"));
    }
    const auto& echoResult = messages[3].toolResult;
    CHECK(echoResult.has_value());
    if (echoResult) {
      CHECK_EQ(echoResult->toolCallId, std::string("e1"));
      CHECK(echoResult->isError);
      CHECK_EQ(echoResult->content[0].text, std::string("after"));
    }
  }
}

void testParallelAndSequential() {
  auto run = [](bool forceSequential, bool toolSequential) {
    FakeModel fake;
    ScriptedResponse first;
    first.stopReason = StopReason::ToolUse;
    first.toolCalls.push_back(makeToolCall("a", "toolA", Json::object()));
    first.toolCalls.push_back(makeToolCall("b", "toolB", Json::object()));
    fake.responses.push_back(first);
    ScriptedResponse second;
    second.text = "done";
    fake.responses.push_back(second);

    const bool expectParallel = !forceSequential && !toolSequential;
    std::mutex mutex;
    std::condition_variable cv;
    int active = 0;
    int maxActive = 0;
    std::vector<std::string> order;
    auto makeTool = [&](const std::string& name) {
      auto tool = std::make_shared<ScriptedTool>(
          name, [&, name](const std::string&, const Json&, CancelToken&, const ToolUpdateCallback&) {
            {
              std::unique_lock<std::mutex> lock(mutex);
              ++active;
              maxActive = std::max(maxActive, active);
              order.push_back("start:" + name);
              if (expectParallel) {
                cv.notify_all();
                cv.wait_for(lock, std::chrono::seconds(2), [&]() { return active >= 2; });
              }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            {
              std::lock_guard<std::mutex> lock(mutex);
              --active;
              order.push_back("end:" + name);
            }
            return ToolResult::text("ok:" + name);
          });
      if (toolSequential && name == "toolA") tool->mode = ToolExecutionMode::Sequential;
      return tool;
    };
    AgentOptions options = baseOptions(fake, {makeTool("toolA"), makeTool("toolB")});
    options.toolExecutionMode = forceSequential ? ToolExecutionMode::Sequential : ToolExecutionMode::Parallel;
    Agent agent(options);
    auto started = std::chrono::steady_clock::now();
    RunResult result = agent.prompt("hi");
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - started)
                       .count();
    CHECK(result.ok);
    CHECK_EQ(agent.messageCount(), static_cast<size_t>(5));
    auto messages = agent.messages();
    if (messages.size() == 5) {
      CHECK_EQ(messages[2].toolResult->toolCallId, std::string("a"));
      CHECK_EQ(messages[3].toolResult->toolCallId, std::string("b"));
    }
    return std::make_tuple(maxActive, order, elapsed);
  };

  auto parallel = run(false, false);
  CHECK(std::get<0>(parallel) >= 2);
  CHECK(std::get<2>(parallel) < 2000);

  auto sequentialByMode = run(true, false);
  CHECK_EQ(std::get<0>(sequentialByMode), 1);
  auto sequentialByTool = run(false, true);
  CHECK_EQ(std::get<0>(sequentialByTool), 1);

  const auto& seqOrder = std::get<1>(sequentialByTool);
  CHECK_EQ(seqOrder.size(), static_cast<size_t>(4));
  if (seqOrder.size() == 4) {
    CHECK_EQ(seqOrder[0], std::string("start:toolA"));
    CHECK_EQ(seqOrder[1], std::string("end:toolA"));
    CHECK_EQ(seqOrder[2], std::string("start:toolB"));
    CHECK_EQ(seqOrder[3], std::string("end:toolB"));
  }
}

void testMissingToolAndArgumentsError() {
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::ToolUse;
  first.toolCalls.push_back(makeToolCall("m1", "unknown", Json::object()));
  ContentBlock bad = makeToolCall("b1", "echo", Json::object());
  bad.argumentsError = "Invalid tool arguments JSON";
  first.toolCalls.push_back(bad);
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "done";
  fake.responses.push_back(second);

  auto echo = std::make_shared<ScriptedTool>(
      "echo", [](const std::string&, const Json&, CancelToken&, const ToolUpdateCallback&) {
        return ToolResult::text("ran");
      });
  Agent agent(baseOptions(fake, {echo}));
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(echo->calls.load(), 0);
  auto messages = agent.messages();
  CHECK_EQ(messages.size(), static_cast<size_t>(5));
  if (messages.size() == 5) {
    CHECK(messages[2].toolResult->isError);
    CHECK(messages[2].toolResult->content[0].text.find("Tool unknown not found") !=
          std::string::npos);
    CHECK(messages[3].toolResult->isError);
    CHECK(messages[3].toolResult->content[0].text.find("Invalid tool arguments JSON") !=
          std::string::npos);
  }
}

void testTruncatedToolCalls() {
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::Length;
  first.toolCalls.push_back(makeToolCall("t1", "echo", Json::object({{"text", "x"}})));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "recovered";
  fake.responses.push_back(second);

  auto echo = std::make_shared<ScriptedTool>(
      "echo", [](const std::string&, const Json&, CancelToken&, const ToolUpdateCallback&) {
        return ToolResult::text("ran");
      });
  Agent agent(baseOptions(fake, {echo}));
  std::vector<AgentEvent> events;
  agent.addEventListener([&](const AgentEvent& event) { events.push_back(event); });
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(echo->calls.load(), 0);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(2));
  auto messages = agent.messages();
  CHECK_EQ(messages.size(), static_cast<size_t>(4));
  if (messages.size() == 4) {
    CHECK(messages[2].toolResult.has_value());
    CHECK(messages[2].toolResult->isError);
    CHECK(messages[2].toolResult->content[0].text.find("output token limit") != std::string::npos);
    CHECK_EQ(messages[3].assistant->content[0].text, std::string("recovered"));
  }
  bool sawErrorEnd = false;
  for (const auto& event : events) {
    if (event.type == AgentEvent::Type::ToolExecutionEnd) {
      sawErrorEnd = event.isError;
    }
  }
  CHECK(sawErrorEnd);
}

void testTerminate() {
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::ToolUse;
  first.toolCalls.push_back(makeToolCall("x1", "stop", Json::object()));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "should not run";
  fake.responses.push_back(second);

  auto stopTool = std::make_shared<ScriptedTool>(
      "stop", [](const std::string&, const Json&, CancelToken&, const ToolUpdateCallback&) {
        ToolResult result = ToolResult::text("stopped");
        result.terminate = true;
        return result;
      });
  Agent agent(baseOptions(fake, {stopTool}));
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(1));
  CHECK_EQ(agent.messageCount(), static_cast<size_t>(3));
}

void testCancelTokenStandalone() {
  CancelToken token;
  CHECK(!token.isCancelled());
  int calls = 0;
  token.onCancel([&]() { ++calls; });
  token.onCancel([&]() { ++calls; });
  token.cancel();
  token.cancel();
  CHECK(token.isCancelled());
  CHECK_EQ(calls, 2);
  bool immediate = false;
  token.onCancel([&]() { immediate = true; });
  CHECK(immediate);
  CHECK(token.waitFor(std::chrono::milliseconds(1)));
}

void testAbortDuringTool() {
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::ToolUse;
  first.toolCalls.push_back(makeToolCall("c1", "wait", Json::object()));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "after";
  fake.responses.push_back(second);

  std::atomic<bool> toolStarted{false};
  auto waitTool = std::make_shared<ScriptedTool>(
      "wait", [&](const std::string&, const Json&, CancelToken& cancel, const ToolUpdateCallback&) {
        toolStarted = true;
        while (!cancel.isCancelled()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return ToolResult::error("Operation aborted");
      });
  Agent agent(baseOptions(fake, {waitTool}));
  fake.agent = &agent;

  RunResult result;
  std::thread runner([&]() { result = agent.prompt("hi"); });
  for (int i = 0; i < 200 && !toolStarted.load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(toolStarted.load());
  CHECK(agent.isStreaming());
  agent.abort();
  runner.join();
  CHECK(!result.ok);
  CHECK_EQ(result.stopReason, StopReason::Aborted);
  CHECK(result.error.find("aborted") != std::string::npos ||
        result.error.find("Aborted") != std::string::npos);
  CHECK(!agent.isStreaming());
  CHECK(!agent.isAborted());
}

void testAbortDuringStream() {
  FakeModel fake;
  Agent agent(baseOptions(fake));
  fake.agent = &agent;
  ScriptedResponse response;
  response.text = "streamed";
  response.duringStream = [](const Agent& current) { const_cast<Agent&>(current).abort(); };
  fake.responses.push_back(response);
  RunResult result = agent.prompt("hi");
  CHECK(!result.ok);
  CHECK_EQ(result.stopReason, StopReason::Aborted);
}

void testSteeringModes() {
  auto run = [](QueueMode mode, int expectedRequests, size_t expectedFirstRequestMessages) {
    FakeModel fake;
    ScriptedResponse r1;
    r1.text = "a1";
    ScriptedResponse r2;
    r2.text = "a2";
    r2.duringStream = [](const Agent& current) {
      // During a1's stream we already had s1/s2 queued before prompt; nothing to do here.
      (void)current;
    };
    fake.responses.push_back(r1);
    fake.responses.push_back(r2);
    AgentOptions options = baseOptions(fake);
    options.steeringMode = mode;
    Agent agent(options);
    agent.steer("s1");
    agent.steer("s2");
    RunResult result = agent.prompt("hi");
    CHECK(result.ok);
    CHECK_EQ(fake.requests.size(), static_cast<size_t>(expectedRequests));
    if (fake.requests.size() > 0) {
      CHECK_EQ(fake.requests[0].messages.size(), expectedFirstRequestMessages);
    }
    return agent.messages();
  };

  auto oneAtATime = run(QueueMode::OneAtATime, 2, 2);
  CHECK_EQ(oneAtATime.size(), static_cast<size_t>(5));
  if (oneAtATime.size() == 5) {
    CHECK_EQ(oneAtATime[0].content[0].text, std::string("hi"));
    CHECK_EQ(oneAtATime[1].content[0].text, std::string("s1"));
    CHECK_EQ(oneAtATime[2].assistant->content[0].text, std::string("a1"));
    CHECK_EQ(oneAtATime[3].content[0].text, std::string("s2"));
    CHECK_EQ(oneAtATime[4].assistant->content[0].text, std::string("a2"));
  }
  auto all = run(QueueMode::All, 1, 3);
  CHECK_EQ(all.size(), static_cast<size_t>(4));
}

void testFollowUp() {
  FakeModel fake;
  ScriptedResponse r1;
  r1.text = "a1";
  ScriptedResponse r2;
  r2.text = "a2";
  ScriptedResponse r3;
  r3.text = "a3";
  fake.responses.push_back(r1);
  fake.responses.push_back(r2);
  fake.responses.push_back(r3);
  Agent agent(baseOptions(fake));
  agent.followUp("f1");
  agent.followUp("f2");
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(3));
  auto messages = agent.messages();
  CHECK_EQ(messages.size(), static_cast<size_t>(6));
  if (messages.size() == 6) {
    CHECK_EQ(messages[2].content[0].text, std::string("f1"));
    CHECK_EQ(messages[4].content[0].text, std::string("f2"));
  }
}

void testContinueRunErrors() {
  FakeModel fake;
  Agent agent(baseOptions(fake));
  RunResult emptyResult = agent.continueRun();
  CHECK(!emptyResult.ok);
  CHECK(emptyResult.error.find("no messages") != std::string::npos);

  ScriptedResponse r1;
  r1.text = "a1";
  fake.responses.push_back(r1);
  CHECK(agent.prompt("hi").ok);
  RunResult afterAssistant = agent.continueRun();
  CHECK(!afterAssistant.ok);
  CHECK(afterAssistant.error.find("assistant") != std::string::npos);
}

void testErrorStreamPath() {
  FakeModel fake;
  ScriptedResponse failed;
  failed.failBeforeStart = true;
  failed.error = "provider boom";
  fake.responses.push_back(failed);
  Agent agent(baseOptions(fake));
  std::vector<AgentEvent> events;
  agent.addEventListener([&](const AgentEvent& event) { events.push_back(event); });
  RunResult result = agent.prompt("hi");
  CHECK(!result.ok);
  CHECK_EQ(result.stopReason, StopReason::Error);
  CHECK(result.error.find("provider boom") != std::string::npos);
  CHECK(agent.errorMessage().find("provider boom") != std::string::npos);
  // message_start must still precede message_end for the failed assistant message.
  std::vector<std::string> types = eventTypes(events);
  bool sawStart = false;
  bool sawEnd = false;
  for (const auto& type : types) {
    if (type == "message_start") sawStart = true;
    if (type == "message_end" && sawStart) sawEnd = true;
  }
  CHECK(sawStart);
  CHECK(sawEnd);
  CHECK_EQ(types.back(), std::string("agent_end"));
}

void testToolArgumentValidation() {
  struct SchemaTool : Tool {
    std::atomic<int> calls{0};
    std::vector<Json> received;
    std::string name() const override { return "schema_tool"; }
    std::string description() const override { return "schema test"; }
    Json parameters() const override {
      return Json::parse(R"json({
        "type":"object",
        "properties":{
          "count":{"type":"integer","minimum":1},
          "tags":{"type":"array","items":{"type":"string"}}
        },
        "required":["count"],
        "additionalProperties":false
      })json");
    }
    ToolResult execute(const std::string&, const Json& args, CancelToken&,
                       const ToolUpdateCallback&) override {
      ++calls;
      received.push_back(args);
      return ToolResult::text("valid:" + std::to_string(args.at("count").asInt()));
    }
  };
  auto tool = std::make_shared<SchemaTool>();
  FakeModel fake;
  ScriptedResponse first;
  first.stopReason = StopReason::ToolUse;
  first.toolCalls.push_back(makeToolCall("v1", "schema_tool",
                                         Json::parse(R"json({"count":"42","tags":"x"})json")));
  first.toolCalls.push_back(makeToolCall("v2", "schema_tool", Json::parse(R"json({"tags":[]})json")));
  first.toolCalls.push_back(makeToolCall("v3", "schema_tool", Json::parse(R"json({"count":1,"extra":2})json")));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "validated";
  fake.responses.push_back(second);

  AgentOptions options = baseOptions(fake, {tool});
  Json seenBefore;
  options.beforeToolCall = [&](const BeforeToolCallContext& ctx, CancelToken&) {
    seenBefore = *ctx.args;
    return BeforeToolCallResult{};
  };
  Agent agent(options);
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  CHECK_EQ(tool->calls.load(), 1);
  CHECK_EQ(tool->received.size(), static_cast<size_t>(1));
  if (!tool->received.empty()) {
    CHECK(tool->received[0].at("count").isInt());
    CHECK_EQ(tool->received[0].at("count").asInt(), static_cast<int64_t>(42));
    CHECK(tool->received[0].at("tags").isArray());
  }
  CHECK(seenBefore.isObject() && seenBefore.at("count").asInt() == 42);
  auto messages = agent.messages();
  CHECK_EQ(messages.size(), static_cast<size_t>(6));
  if (messages.size() == 6) {
    CHECK(messages[2].toolResult && !messages[2].toolResult->isError);
    CHECK_EQ(messages[2].toolResult->content[0].text, std::string("valid:42"));
    CHECK(messages[3].toolResult && messages[3].toolResult->isError);
    CHECK(messages[3].toolResult->content[0].text.find(
              "Validation failed for tool \"schema_tool\":") != std::string::npos);
    CHECK(messages[3].toolResult->content[0].text.find("count: Missing required property") !=
          std::string::npos);
    CHECK(messages[4].toolResult && messages[4].toolResult->isError);
    CHECK(messages[4].toolResult->content[0].text.find("extra: Unexpected property") !=
          std::string::npos);
  }
}

}  // namespace

int main() {
  testBasicText();
  testToolLoop();
  testHooks();
  testParallelAndSequential();
  testMissingToolAndArgumentsError();
  testTruncatedToolCalls();
  testTerminate();
  testCancelTokenStandalone();
  testAbortDuringTool();
  testAbortDuringStream();
  testSteeringModes();
  testFollowUp();
  testContinueRunErrors();
  testErrorStreamPath();
  testToolArgumentValidation();
  if (failures == 0) {
    std::cout << "agent tests passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
