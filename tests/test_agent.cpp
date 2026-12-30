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

void testInitialSteeringQueueUpdates() {
  FakeModel fake;
  ScriptedResponse r1;
  r1.text = "a1";
  fake.responses.push_back(r1);
  AgentOptions options = baseOptions(fake);
  options.steeringMode = QueueMode::All;
  std::vector<std::string> log;
  options.onQueueChanged = [&log](const std::vector<std::string>& steering,
                                  const std::vector<std::string>& followUp) {
    std::string entry = "queue:";
    for (size_t i = 0; i < steering.size(); ++i) {
      if (i > 0) entry += ",";
      entry += steering[i];
    }
    if (!followUp.empty()) {
      entry += "|follow:";
      for (size_t i = 0; i < followUp.size(); ++i) {
        if (i > 0) entry += ",";
        entry += followUp[i];
      }
    }
    log.push_back(entry);
  };
  Agent agent(options);
  agent.steer("s1");
  agent.steer("s2");
  agent.addEventListener([&log](const AgentEvent& event) {
    if (event.type == AgentEvent::Type::MessageStart && event.message &&
        event.message->role == AgentMessage::Role::User &&
        !event.message->content.empty()) {
      log.push_back("start:" + event.message->content[0].text);
    }
  });
  RunResult result = agent.prompt("hi");
  CHECK(result.ok);
  // Enqueue updates first, then the prompt starts, then the sealed steering
  // messages drain from the pending mirror one by one: each removes one entry
  // and emits its own queue_update before its message_start.
  auto find_log = [&](const std::string& entry) {
    for (size_t i = 0; i < log.size(); ++i) {
      if (log[i] == entry) return static_cast<int>(i);
    }
    return -1;
  };
  const int steer1Queued = find_log("queue:s1");
  const int steer2Queued = find_log("queue:s1,s2");
  const int promptStart = find_log("start:hi");
  const int afterFirst = find_log("queue:s2");
  const int steer1Start = find_log("start:s1");
  const int afterSecond = find_log("queue:");
  const int steer2Start = find_log("start:s2");
  CHECK(steer1Queued >= 0 && steer2Queued > steer1Queued);
  CHECK(promptStart > steer2Queued);
  CHECK(afterFirst > promptStart && afterFirst < steer1Start);
  CHECK(afterSecond > steer1Start && afterSecond < steer2Start);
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

// ---------------------------------------------------------------------------
// A1: nested tool calls (ctx.executeTool())
// ---------------------------------------------------------------------------

namespace {

// A tool that calls other tools through the agent's nested-call pipeline.
struct NestedCallerTool : Tool {
  Agent* agent = nullptr;
  std::string callerId;
  std::vector<std::pair<std::string, Json>> calls;
  std::vector<NestedToolCallOutcome> outcomes;

  std::string name() const override { return "nested_caller"; }
  std::string description() const override { return "calls other tools"; }
  Json parameters() const override {
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", Json::object());
    return schema;
  }
  ToolResult execute(const std::string& id, const Json&, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    callerId = id;
    for (const auto& call : calls) {
      outcomes.push_back(agent->executeNestedToolCall(id, call.first, call.second, &cancel));
    }
    return ToolResult::text("nested done");
  }
};

void testNestedToolCallsRecordAndUsage() {
  FakeModel fake;
  ScriptedResponse first;
  first.toolCalls.push_back(makeToolCall("call_parent", "nested_caller", Json::object()));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "done";
  fake.responses.push_back(second);

  auto leaf = std::make_shared<ScriptedTool>("leaf", [](const std::string&, const Json& args,
                                                        CancelToken&, const ToolUpdateCallback&) {
    ToolResult result = ToolResult::text("leaf:" + args.stringOr("v", "?"));
    pi::ai::Usage usage;
    usage.input = 3;
    usage.output = 4;
    usage.totalTokens = 7;
    usage.cost.total = 0.5;
    result.usage = usage;
    return result;
  });
  auto caller = std::make_shared<NestedCallerTool>();
  caller->calls.emplace_back("leaf", Json::object({{"v", Json("a")}}));
  caller->calls.emplace_back("leaf", Json::object({{"v", Json("b")}}));

  Agent agent(baseOptions(fake, {caller, leaf}));
  caller->agent = &agent;
  fake.agent = &agent;

  std::vector<AgentEvent> events;
  agent.addEventListener([&](const AgentEvent& event) { events.push_back(event); });

  RunResult result = agent.prompt("go");
  CHECK(result.ok);
  CHECK_EQ(caller->outcomes.size(), static_cast<size_t>(2));
  if (caller->outcomes.size() == 2) {
    CHECK(!caller->outcomes[0].isError);
    CHECK_EQ(caller->outcomes[0].result.content[0].text, std::string("leaf:a"));
  }

  // Nested ids are `<parent>/<n>` and events carry parentToolCallId.
  int nestedStarts = 0;
  int nestedEnds = 0;
  for (const auto& event : events) {
    if (event.type != AgentEvent::Type::ToolExecutionStart &&
        event.type != AgentEvent::Type::ToolExecutionEnd) {
      continue;
    }
    if (event.parentToolCallId.empty()) continue;
    CHECK_EQ(event.parentToolCallId, std::string("call_parent"));
    CHECK(event.toolCallId == "call_parent/1" || event.toolCallId == "call_parent/2");
    if (event.type == AgentEvent::Type::ToolExecutionStart) ++nestedStarts;
    else ++nestedEnds;
  }
  CHECK_EQ(nestedStarts, 2);
  CHECK_EQ(nestedEnds, 2);

  // The record lands on the parent tool result message, with summed usage.
  auto messages = agent.messages();
  const AgentMessage* parentResult = nullptr;
  for (const auto& message : messages) {
    if (message.toolResult && message.toolResult->toolCallId == "call_parent") {
      parentResult = &message;
      break;
    }
  }
  CHECK(parentResult != nullptr);
  if (parentResult) {
    const ToolResultMessage& toolResult = *parentResult->toolResult;
    CHECK(toolResult.nestedCalls.has_value());
    if (toolResult.nestedCalls) {
      CHECK_EQ(toolResult.nestedCalls->calls.size(), static_cast<size_t>(2));
      CHECK(toolResult.nestedCalls->complete);
      if (toolResult.nestedCalls->calls.size() == 2) {
        CHECK_EQ(toolResult.nestedCalls->calls[0].id, std::string("call_parent/1"));
        CHECK_EQ(toolResult.nestedCalls->calls[0].name, std::string("leaf"));
        CHECK_EQ(toolResult.nestedCalls->calls[0].status, std::string("ok"));
        CHECK(toolResult.nestedCalls->calls[0].arguments.has_value());
        CHECK(toolResult.nestedCalls->calls[0].durationMs.has_value());
        CHECK_EQ(toolResult.nestedCalls->calls[1].id, std::string("call_parent/2"));
      }
    }
    // Two nested results of 3 in / 4 out / $0.5 each.
    CHECK(toolResult.usage.has_value());
    if (toolResult.usage) {
      CHECK_EQ(toolResult.usage->input, static_cast<int64_t>(6));
      CHECK_EQ(toolResult.usage->output, static_cast<int64_t>(8));
      CHECK_EQ(toolResult.usage->totalTokens, static_cast<int64_t>(14));
      CHECK(std::abs(toolResult.usage->cost.total - 1.0) < 1e-9);
    }
  }

  // Nested calls never appear as transcript messages of their own.
  for (const auto& message : messages) {
    if (!message.toolResult) continue;
    CHECK(message.toolResult->toolCallId.find('/') == std::string::npos);
  }

  // Serialization carries nestedCalls for the session record.
  if (parentResult) {
    Json json = agentMessageToJson(*parentResult);
    CHECK(json.has("nestedCalls"));
    if (json.has("nestedCalls")) {
      const Json& nested = json.at("nestedCalls");
      CHECK(nested.at("calls").isArray());
      CHECK_EQ(nested.at("calls").asArray().size(), static_cast<size_t>(2));
      CHECK(nested.at("complete").asBool());
    }
  }
}

void testNestedToolCallErrorsAndLimits() {
  FakeModel fake;
  ScriptedResponse first;
  first.toolCalls.push_back(makeToolCall("call_p2", "nested_caller", Json::object()));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "done";
  fake.responses.push_back(second);

  auto failing = std::make_shared<ScriptedTool>("failing", [](const std::string&, const Json&,
                                                             CancelToken&, const ToolUpdateCallback&) {
    return ToolResult::error(std::string(900, 'x'));
  });
  auto caller = std::make_shared<NestedCallerTool>();
  caller->calls.emplace_back("failing", Json::object());
  caller->calls.emplace_back("does_not_exist", Json::object());

  Agent agent(baseOptions(fake, {caller, failing}));
  caller->agent = &agent;
  fake.agent = &agent;

  RunResult result = agent.prompt("go");
  CHECK(result.ok);
  CHECK_EQ(caller->outcomes.size(), static_cast<size_t>(2));
  if (caller->outcomes.size() == 2) {
    // Tool failures come back as isError rather than throwing.
    CHECK(caller->outcomes[0].isError);
    CHECK(caller->outcomes[1].isError);
  }

  auto messages = agent.messages();
  const AgentMessage* parentResult = nullptr;
  for (const auto& message : messages) {
    if (message.toolResult && message.toolResult->toolCallId == "call_p2") {
      parentResult = &message;
      break;
    }
  }
  CHECK(parentResult != nullptr);
  if (parentResult && parentResult->toolResult->nestedCalls) {
    const NestedToolCalls& nested = *parentResult->toolResult->nestedCalls;
    CHECK_EQ(nested.calls.size(), static_cast<size_t>(2));
    if (nested.calls.size() == 2) {
      CHECK_EQ(nested.calls[0].status, std::string("error"));
      CHECK(nested.calls[0].error.has_value());
      // Error text is truncated to NestedCallLimits::maxErrorChars.
      if (nested.calls[0].error) {
        CHECK_EQ(nested.calls[0].error->size(), NestedCallLimits::maxErrorChars);
      }
      CHECK_EQ(nested.calls[1].status, std::string("error"));
    }
  }
}

void testNestedRecorderLimits() {
  NestedCallRecorder recorder;
  // Oversized arguments are omitted but their byte size is kept.
  Json big = Json::object();
  big.set("blob", std::string(NestedCallLimits::maxArgumentBytesPerCall + 16, 'y'));
  NestedToolCallRecord* record = recorder.start("c/1", "tool", big);
  CHECK(record != nullptr);
  if (record) {
    CHECK(!record->arguments.has_value());
    CHECK(record->argumentsBytes.has_value());
  }
  recorder.finish(record, false, "");
  std::optional<NestedToolCalls> snapshot = recorder.snapshot();
  CHECK(snapshot.has_value());
  if (snapshot) {
    CHECK(!snapshot->complete);
    CHECK_EQ(snapshot->calls.size(), static_cast<size_t>(1));
  }

  // Calls beyond maxCalls are dropped and mark the record incomplete.
  NestedCallRecorder many;
  for (size_t i = 0; i < NestedCallLimits::maxCalls + 3; ++i) {
    many.start("c/" + std::to_string(i), "tool", Json::object());
  }
  std::optional<NestedToolCalls> manySnapshot = many.snapshot();
  CHECK(manySnapshot.has_value());
  if (manySnapshot) {
    CHECK_EQ(manySnapshot->calls.size(), NestedCallLimits::maxCalls);
    CHECK(!manySnapshot->complete);
  }

  // An unfinished call marks the record incomplete.
  NestedCallRecorder pending;
  pending.start("c/1", "tool", Json::object());
  std::optional<NestedToolCalls> pendingSnapshot = pending.snapshot();
  CHECK(pendingSnapshot.has_value());
  if (pendingSnapshot) {
    CHECK(!pendingSnapshot->complete);
    CHECK_EQ(pendingSnapshot->calls[0].status, std::string("unfinished"));
  }

  // No nested call at all yields no record.
  NestedCallRecorder empty;
  CHECK(!empty.snapshot().has_value());
}

void testCombineUsage() {
  pi::ai::Usage a;
  a.input = 1;
  a.output = 2;
  a.cacheRead = 3;
  a.cacheWrite = 4;
  a.totalTokens = 10;
  a.cost.total = 0.25;
  a.cost.totalFromProvider = true;
  pi::ai::Usage b;
  b.input = 10;
  b.output = 20;
  b.cacheRead = 30;
  b.cacheWrite = 40;
  b.totalTokens = 100;
  b.cost.total = 0.75;
  b.reasoning = 5;

  pi::ai::Usage sum = combineUsage(a, b);
  CHECK_EQ(sum.input, static_cast<int64_t>(11));
  CHECK_EQ(sum.output, static_cast<int64_t>(22));
  CHECK_EQ(sum.cacheRead, static_cast<int64_t>(33));
  CHECK_EQ(sum.cacheWrite, static_cast<int64_t>(44));
  CHECK_EQ(sum.totalTokens, static_cast<int64_t>(110));
  CHECK(std::abs(sum.cost.total - 1.0) < 1e-9);
  // Optional splits survive when either side reports them.
  CHECK(sum.reasoning.has_value());
  if (sum.reasoning) CHECK_EQ(*sum.reasoning, static_cast<int64_t>(5));
  CHECK(!sum.cacheWrite1h.has_value());
  // A sum is provider-reported only when every part is.
  CHECK(!sum.cost.totalFromProvider);

  pi::ai::Usage both = combineUsage(a, a);
  CHECK(both.cost.totalFromProvider);
}

void testNestedHooksSeeParentId() {
  FakeModel fake;
  ScriptedResponse first;
  first.toolCalls.push_back(makeToolCall("call_p3", "nested_caller", Json::object()));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "done";
  fake.responses.push_back(second);

  std::vector<std::string> beforeParents;
  std::vector<std::string> afterParents;
  auto leaf = std::make_shared<ScriptedTool>("leaf", [](const std::string&, const Json&,
                                                       CancelToken&, const ToolUpdateCallback&) {
    return ToolResult::text("ok");
  });
  auto caller = std::make_shared<NestedCallerTool>();
  caller->calls.emplace_back("leaf", Json::object());

  AgentOptions options = baseOptions(fake, {caller, leaf});
  options.beforeToolCall = [&](const BeforeToolCallContext& context, CancelToken&) {
    beforeParents.push_back(context.parentToolCallId);
    return BeforeToolCallResult();
  };
  options.afterToolCall = [&](const AfterToolCallContext& context, CancelToken&) {
    afterParents.push_back(context.parentToolCallId);
    return AfterToolCallResult();
  };

  Agent agent(std::move(options));
  caller->agent = &agent;
  fake.agent = &agent;

  RunResult result = agent.prompt("go");
  CHECK(result.ok);
  // The model-issued call has no parent; the nested call reports call_p3.
  // `before` runs parent-then-nested, `after` runs nested-then-parent because
  // the nested call finishes inside the parent's execute().
  CHECK_EQ(beforeParents.size(), static_cast<size_t>(2));
  if (beforeParents.size() == 2) {
    CHECK(beforeParents[0].empty());
    CHECK_EQ(beforeParents[1], std::string("call_p3"));
  }
  CHECK_EQ(afterParents.size(), static_cast<size_t>(2));
  if (afterParents.size() == 2) {
    CHECK_EQ(afterParents[0], std::string("call_p3"));
    CHECK(afterParents[1].empty());
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// A2: AgentOptions loop hooks
// ---------------------------------------------------------------------------

namespace {

void testConvertToLlmAndTransformContext() {
  FakeModel fake;
  ScriptedResponse response;
  response.text = "ok";
  fake.responses.push_back(response);

  int transformCalls = 0;
  int convertCalls = 0;
  AgentOptions options = baseOptions(fake);
  options.transformContext = [&](const std::vector<AgentMessage>& messages, CancelToken&) {
    ++transformCalls;
    // Drop the leading user message, keeping the rest.
    std::vector<AgentMessage> out;
    for (size_t i = 1; i < messages.size(); ++i) out.push_back(messages[i]);
    out.push_back(AgentMessage::makeUser("injected"));
    return out;
  };
  options.convertToLlm = [&](const std::vector<AgentMessage>& messages) {
    ++convertCalls;
    std::vector<pi::ai::ChatMessage> out;
    for (const auto& message : messages) out.push_back(message.toChatMessage());
    return out;
  };

  Agent agent(std::move(options));
  fake.agent = &agent;
  RunResult result = agent.prompt("hello");
  CHECK(result.ok);
  CHECK_EQ(transformCalls, 1);
  CHECK_EQ(convertCalls, 1);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(1));
  if (!fake.requests.empty()) {
    // The request carries the transformed context, not the raw transcript.
    CHECK_EQ(fake.requests[0].messages.size(), static_cast<size_t>(1));
    if (!fake.requests[0].messages.empty()) {
      CHECK_EQ(fake.requests[0].messages[0].role, std::string("user"));
    }
  }
  // The transcript itself is untouched by the hooks.
  CHECK_EQ(agent.messageCount(), static_cast<size_t>(2));
}

void testHooksMustNotThrow() {
  FakeModel fake;
  ScriptedResponse response;
  response.text = "ok";
  fake.responses.push_back(response);

  AgentOptions options = baseOptions(fake);
  options.transformContext = [](const std::vector<AgentMessage>& messages,
                                CancelToken&) -> std::vector<AgentMessage> {
    throw std::runtime_error("transform boom");
    return messages;
  };
  options.convertToLlm = [](const std::vector<AgentMessage>&) -> std::vector<pi::ai::ChatMessage> {
    throw std::runtime_error("convert boom");
  };
  options.prepareRequest = [](const PrepareRequestContext&,
                              CancelToken&) -> AgentRequestUpdate {
    throw std::runtime_error("prepareRequest boom");
  };
  options.finishTurn = [](const AgentTurnContext&, CancelToken&) -> std::optional<AgentTurnDecision> {
    throw std::runtime_error("finishTurn boom");
  };
  options.prepareNextTurn = [](const AgentTurnContext&) -> std::optional<AgentLoopTurnUpdate> {
    throw std::runtime_error("prepareNextTurn boom");
  };

  Agent agent(std::move(options));
  fake.agent = &agent;
  // A throwing hook must not interrupt the loop without a normal event sequence.
  RunResult result = agent.prompt("hello");
  CHECK(result.ok);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(1));
}

void testPrepareRequestAndFinishTurnEnd() {
  FakeModel fake;
  ScriptedResponse first;
  first.toolCalls.push_back(makeToolCall("call_finish", "noop", Json::object()));
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "never reached";
  fake.responses.push_back(second);

  auto noop = std::make_shared<ScriptedTool>("noop", [](const std::string&, const Json&,
                                                        CancelToken&, const ToolUpdateCallback&) {
    return ToolResult::text("noop");
  });

  int prepareRequestCalls = 0;
  int finishTurnCalls = 0;
  bool sawToolResults = false;
  AgentOptions options = baseOptions(fake, {noop});
  options.prepareRequest = [&](const PrepareRequestContext& context, CancelToken&) {
    ++prepareRequestCalls;
    AgentRequestUpdate update;
    // Replace the model for this and later requests.
    pi::ai::Model next = context.model;
    next.id = "swapped-model";
    update.model = next;
    return update;
  };
  options.finishTurn = [&](const AgentTurnContext& turn, CancelToken&) {
    ++finishTurnCalls;
    sawToolResults = !turn.toolResults.empty();
    AgentTurnDecision decision;
    decision.action = AgentTurnDecision::Action::End;
    return std::optional<AgentTurnDecision>(decision);
  };

  Agent agent(std::move(options));
  fake.agent = &agent;
  RunResult result = agent.prompt("go");
  CHECK(result.ok);
  CHECK_EQ(prepareRequestCalls, 1);
  CHECK_EQ(finishTurnCalls, 1);
  CHECK(sawToolResults);
  // `end` stops the run without another provider request.
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(1));
  if (!fake.requests.empty()) {
    CHECK_EQ(fake.requests[0].messages.size(), static_cast<size_t>(1));
  }
  CHECK_EQ(agent.model().id, std::string("swapped-model"));
}

void testFinishTurnContinueAddsOneRequest() {
  FakeModel fake;
  ScriptedResponse first;
  first.text = "first";
  fake.responses.push_back(first);
  ScriptedResponse second;
  second.text = "second";
  fake.responses.push_back(second);

  int finishTurnCalls = 0;
  AgentOptions options = baseOptions(fake);
  options.finishTurn = [&](const AgentTurnContext&, CancelToken&) {
    ++finishTurnCalls;
    if (finishTurnCalls > 1) return std::optional<AgentTurnDecision>();
    AgentTurnDecision decision;
    decision.action = AgentTurnDecision::Action::Continue;
    return std::optional<AgentTurnDecision>(decision);
  };

  Agent agent(std::move(options));
  fake.agent = &agent;
  RunResult result = agent.prompt("go");
  CHECK(result.ok);
  // `continue` on a turn with no tool calls ensures exactly one more request.
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(2));
  CHECK_EQ(finishTurnCalls, 2);
}

void testPrepareNextTurnVariants() {
  for (int variant = 0; variant < 2; ++variant) {
    FakeModel fake;
    ScriptedResponse first;
    first.toolCalls.push_back(makeToolCall("call_next", "noop", Json::object()));
    fake.responses.push_back(first);
    ScriptedResponse second;
    second.text = "done";
    fake.responses.push_back(second);

    auto noop = std::make_shared<ScriptedTool>("noop", [](const std::string&, const Json&,
                                                          CancelToken&, const ToolUpdateCallback&) {
      return ToolResult::text("noop");
    });

    int calls = 0;
    AgentOptions options = baseOptions(fake, {noop});
    if (variant == 0) {
      options.prepareNextTurn = [&](const AgentTurnContext&) -> std::optional<AgentLoopTurnUpdate> {
        ++calls;
        AgentLoopTurnUpdate update;
        update.messages = std::vector<AgentMessage>{AgentMessage::makeUser("prepared")};
        return update;
      };
    } else {
      options.prepareNextTurnWithContext =
          [&](const AgentTurnContext&, CancelToken&) -> std::optional<AgentLoopTurnUpdate> {
        ++calls;
        AgentLoopTurnUpdate update;
        update.messages = std::vector<AgentMessage>{AgentMessage::makeUser("prepared")};
        return update;
      };
      // The with-context variant wins when both are set.
      options.prepareNextTurn = [](const AgentTurnContext&) -> std::optional<AgentLoopTurnUpdate> {
        AgentLoopTurnUpdate update;
        update.messages = std::vector<AgentMessage>{AgentMessage::makeUser("wrong")};
        return update;
      };
    }

    Agent agent(std::move(options));
    fake.agent = &agent;
    RunResult result = agent.prompt("go");
    CHECK(result.ok);
    CHECK_EQ(calls, 1);
    CHECK_EQ(fake.requests.size(), static_cast<size_t>(2));
    if (fake.requests.size() == 2) {
      // The prepared message is appended before the second request.
      bool sawPrepared = false;
      for (const auto& message : fake.requests[1].messages) {
        if (message.role == "user" && message.content.size() == 1 &&
            message.content[0].text == "prepared") {
          sawPrepared = true;
        }
      }
      CHECK(sawPrepared);
    }
  }
}

void testTransportIdentityAndRetryDelay() {
  FakeModel fake;
  ScriptedResponse response;
  response.text = "ok";
  fake.responses.push_back(response);

  AgentOptions options = baseOptions(fake);
  options.transport = "websocket";
  options.maxRetryDelayMs = 1234;
  options.identity = Json::object({{"userAgent", Json("pi-cpp-test")}});

  Agent agent(std::move(options));
  fake.agent = &agent;
  RunResult result = agent.prompt("go");
  CHECK(result.ok);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(1));
  if (!fake.requests.empty()) {
    CHECK_EQ(fake.requests[0].transport, std::string("websocket"));
    CHECK_EQ(fake.requests[0].maxRetryDelayMs, static_cast<int64_t>(1234));
    CHECK(fake.requests[0].identity.isObject());
    if (fake.requests[0].identity.isObject()) {
      CHECK_EQ(fake.requests[0].identity.stringOr("userAgent"), std::string("pi-cpp-test"));
    }
  }

  // The setters apply to later requests too.
  agent.setTransport("sse");
  agent.setMaxRetryDelayMs(42);
  ScriptedResponse again;
  again.text = "ok2";
  fake.responses.push_back(again);
  RunResult second = agent.prompt("go again");
  CHECK(second.ok);
  CHECK_EQ(fake.requests.size(), static_cast<size_t>(2));
  if (fake.requests.size() == 2) {
    CHECK_EQ(fake.requests[1].transport, std::string("sse"));
    CHECK_EQ(fake.requests[1].maxRetryDelayMs, static_cast<int64_t>(42));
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
  testInitialSteeringQueueUpdates();
  testFollowUp();
  testContinueRunErrors();
  testErrorStreamPath();
  testToolArgumentValidation();
  testNestedToolCallsRecordAndUsage();
  testNestedToolCallErrorsAndLimits();
  testNestedRecorderLimits();
  testCombineUsage();
  testNestedHooksSeeParentId();
  testConvertToLlmAndTransformContext();
  testHooksMustNotThrow();
  testPrepareRequestAndFinishTurnEnd();
  testFinishTurnContinueAddsOneRequest();
  testPrepareNextTurnVariants();
  testTransportIdentityAndRetryDelay();
  if (failures == 0) {
    std::cout << "agent tests passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
