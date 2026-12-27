#include <iostream>
#include <string>
#include <vector>

#include "pi/agent/agent.hpp"

using namespace pi::agent;
using pi::ai::ContentBlock;
using pi::ai::Json;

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

class FileReadTool : public Tool {
 public:
  std::string name() const override { return "read"; }
  std::string description() const override { return "Read a file"; }
  Json parameters() const override {
    return Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  }
  ToolResult execute(const std::string&, const Json& args, CancelToken&,
                     const ToolUpdateCallback& onUpdate) override {
    if (args.stringOr("path") != "a.txt") return ToolResult::error("unexpected path");
    if (onUpdate) onUpdate(ToolResult::text("partial"));
    return ToolResult::text("file contents");
  }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: test_agent_http <base-url>\n";
    return 2;
  }
  const std::string baseUrl = argv[1];

  AgentOptions options;
  options.systemPrompt = "sys";
  options.provider.id = "mock-openai";
  options.provider.api = "openai-completions";
  options.provider.baseUrl = baseUrl + "/agent-openai/v1";
  options.provider.apiKey = "test-openai-key";
  options.model.id = "gpt-mock";
  options.model.provider = "mock-openai";
  options.model.api = "openai-completions";
  options.tools = {std::make_shared<FileReadTool>()};

  Agent agent(options);
  std::vector<AgentEvent> events;
  agent.addEventListener([&](const AgentEvent& event) { events.push_back(event); });

  RunResult result = agent.prompt("read a.txt");
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "agent http error: " << result.error << "\n";
  }
  CHECK_EQ(agent.messageCount(), static_cast<size_t>(4));
  auto messages = agent.messages();
  if (messages.size() == 4) {
    CHECK(messages[1].assistant.has_value());
    CHECK_EQ(messages[1].assistant->content[0].type, pi::ai::ContentType::ToolCall);
    CHECK(messages[2].toolResult.has_value());
    CHECK_EQ(messages[2].toolResult->content[0].text, std::string("file contents"));
    CHECK(messages[3].assistant.has_value());
    CHECK_EQ(messages[3].assistant->content[0].text, std::string("done"));
  }
  bool sawToolEnd = false;
  for (const auto& event : events) {
    if (event.type == AgentEvent::Type::ToolExecutionEnd && !event.isError &&
        event.toolCallId == "call_agent_1") {
      sawToolEnd = true;
    }
  }
  CHECK(sawToolEnd);

  if (failures == 0) {
    std::cout << "agent http test passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
