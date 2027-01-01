#include <algorithm>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include <asio.hpp>

#include "pi/ai/aws_auth.hpp"
#include "pi/ai/azure.hpp"
#include "pi/ai/cloudflare.hpp"
#include "pi/ai/google_vertex_auth.hpp"
#include "pi/ai/llama_cpp.hpp"
#include "pi/ai/pi_ai.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/constrained_sampling.hpp"
#include "pi/ai/sha256.hpp"
#include "pi/ai/strict_tool_rejections.hpp"
#include "pi/ai/websocket.hpp"
#include "test_compat.hpp"

using namespace pi::ai;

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
                << #a << " == " << #b << "\n";\
      ++failures;                                                                \
    }                                                                            \
  } while (false)

#define CHECK_NEAR(a, b)                                                         \
  do {                                                                           \
    double _a = (a);                                                             \
    double _b = (b);                                                             \
    if (std::fabs(_a - _b) > 1e-7) {                                             \
      std::cerr << "CHECK_NEAR failed at " << __FILE__ << ":" << __LINE__ << ": "\
                << #a << "=" << _a << " vs " << #b << "=" << _b << "\n";         \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

struct RecordedEvent {
  StreamEvent::Type type;
  int contentIndex;
  std::string delta;
  StopReason reason;
};

const char* eventName(StreamEvent::Type type) {
  switch (type) {
    case StreamEvent::Type::Start: return "start";
    case StreamEvent::Type::TextStart: return "text_start";
    case StreamEvent::Type::TextDelta: return "text_delta";
    case StreamEvent::Type::TextEnd: return "text_end";
    case StreamEvent::Type::ThinkingStart: return "thinking_start";
    case StreamEvent::Type::ThinkingDelta: return "thinking_delta";
    case StreamEvent::Type::ThinkingEnd: return "thinking_end";
    case StreamEvent::Type::ToolCallStart: return "toolcall_start";
    case StreamEvent::Type::ToolCallDelta: return "toolcall_delta";
    case StreamEvent::Type::ToolCallEnd: return "toolcall_end";
    case StreamEvent::Type::Done: return "done";
    case StreamEvent::Type::Error: return "error";
  }
  return "?";
}

StreamEventSink recordSink(std::vector<RecordedEvent>& events) {
  return [&](const StreamEvent& event) {
    events.push_back({event.type, event.contentIndex, event.delta, event.reason});
  };
}

std::string sequenceToString(const std::vector<RecordedEvent>& events) {
  std::string out;
  for (const auto& event : events) {
    if (!out.empty()) out += ",";
    out += eventName(event.type);
    if (!event.delta.empty()) out += "(" + event.delta + ")";
  }
  return out;
}

void testOpenAiCompletions(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "mock-openai";
  provider.baseUrl = baseUrl + "/openai/v1";
  provider.api = "openai-completions";
  provider.apiKey = "test-openai-key";
  provider.authScheme = "bearer";

  Model model;
  model.id = "gpt-mock";
  model.provider = "mock-openai";
  model.api = "openai-completions";
  model.maxTokens = 1000;
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;
  model.cost.cacheWrite = 1.0;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 321;
  request.messages.push_back([] {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("hi"));
    return m;
  }());
  {
    ChatMessage m;
    m.role = "assistant";
    m.content.push_back(ContentBlock::makeText("prev"));
    m.content.push_back(ContentBlock::makeToolCall("call_prev", "read", Json::object({{"path", "x"}})));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "toolResult";
    m.toolCallId = "call_prev";
    m.toolName = "read";
    m.content.push_back(ContentBlock::makeText("result"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("next"));
    request.messages.push_back(m);
  }
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));

  const std::string expected =
      "start,thinking_start,thinking_delta(think ),thinking_delta(more),text_start,text_delta(Hello ),"
      "text_delta(world),toolcall_start,toolcall_delta({\"path\":),toolcall_delta(\"a.txt\"}),"
      "thinking_end,text_end,toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "openai event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "openai error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "tool_calls");
  CHECK(message.responseId.has_value() && *message.responseId == "chatcmpl-1");
  CHECK(message.responseModel.has_value() && *message.responseModel == "gpt-mock-2025");
  CHECK_EQ(message.content.size(), static_cast<size_t>(3));
  if (message.content.size() == 3) {
    CHECK_EQ(message.content[0].type, ContentType::Thinking);
    CHECK_EQ(message.content[0].text, std::string("think more"));
    CHECK_EQ(message.content[0].thinkingSignature, std::string("reasoning_content"));
    CHECK_EQ(message.content[1].type, ContentType::Text);
    CHECK_EQ(message.content[1].text, std::string("Hello world"));
    CHECK_EQ(message.content[2].type, ContentType::ToolCall);
    CHECK_EQ(message.content[2].toolCallId, std::string("call_1"));
    CHECK_EQ(message.content[2].toolName, std::string("read"));
    CHECK_EQ(message.content[2].arguments.dump(), std::string("{\"path\":\"a.txt\"}"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(90));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(20));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(10));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(120));
  CHECK(message.usage.reasoning.has_value() && *message.usage.reasoning == 5);
  CHECK_NEAR(message.usage.cost.total, 0.000345);
}

void testAnthropicMessages(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "anthropic";
  provider.baseUrl = baseUrl + "/anthropic";
  provider.api = "anthropic-messages";
  provider.apiKey = "test-anthropic-key";
  provider.authScheme = "x-api-key";

  Model model;
  model.id = "claude-mock";
  model.provider = "anthropic";
  model.api = "anthropic-messages";
  model.maxTokens = 1024;
  model.cost.input = 1.0;
  model.cost.output = 2.0;
  model.cost.cacheRead = 0.1;
  model.cost.cacheWrite = 0.2;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 512;
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));

  const std::string expected =
      "start,thinking_start,thinking_delta(plan),thinking_end,text_start,text_delta(Hi ),"
      "text_delta(there),text_end,toolcall_start,toolcall_delta({\"path\":),"
      "toolcall_delta(\"b.txt\"}),toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "anthropic event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "anthropic error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "tool_use");
  CHECK(message.responseId.has_value() && *message.responseId == "msg_1");
  CHECK(message.responseModel.has_value() && *message.responseModel == "claude-mock-1");
  CHECK_EQ(message.content.size(), static_cast<size_t>(3));
  if (message.content.size() == 3) {
    CHECK_EQ(message.content[0].type, ContentType::Thinking);
    CHECK_EQ(message.content[0].text, std::string("plan"));
    CHECK_EQ(message.content[0].thinkingSignature, std::string("sig-1"));
    CHECK_EQ(message.content[1].type, ContentType::Text);
    CHECK_EQ(message.content[1].text, std::string("Hi there"));
    CHECK_EQ(message.content[2].type, ContentType::ToolCall);
    CHECK_EQ(message.content[2].toolCallId, std::string("toolu_1"));
    CHECK_EQ(message.content[2].toolName, std::string("read"));
    CHECK_EQ(message.content[2].arguments.dump(), std::string("{\"path\":\"b.txt\"}"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(50));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(30));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(5));
  CHECK_EQ(message.usage.cacheWrite, static_cast<int64_t>(2));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(87));
  CHECK_NEAR(message.usage.cost.total, (50 * 1.0 + 30 * 2.0 + 5 * 0.1 + 2 * 0.2) / 1000000.0);
}

void testGoogleGenerativeAi(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "google";
  provider.baseUrl = baseUrl + "/google";
  provider.api = "google-generative-ai";
  provider.apiKey = "test-google-key";

  Model model;
  model.id = "gemini-mock";
  model.provider = "google";
  model.api = "google-generative-ai";
  model.maxTokens = 1000;
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 321;
  request.messages.push_back([] {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("hi"));
    return m;
  }());
  {
    ChatMessage m;
    m.role = "assistant";
    m.content.push_back(ContentBlock::makeText("prev"));
    m.content.push_back(ContentBlock::makeToolCall("call_prev", "read", Json::object({{"path", "x"}})));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "toolResult";
    m.toolCallId = "call_prev";
    m.toolName = "read";
    m.content.push_back(ContentBlock::makeText("result"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("next"));
    request.messages.push_back(m);
  }
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));

  const std::string expected =
      "start,thinking_start,thinking_delta(think ),thinking_delta(more),thinking_end,text_start,"
      "text_delta(Hello ),text_delta(world),text_end,toolcall_start,toolcall_delta({\"path\":\"a.txt\"}),"
      "toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "google event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "google error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "STOP");
  CHECK(message.responseId.has_value() && *message.responseId == "resp-google-1");
  CHECK(message.responseModel.has_value() && *message.responseModel == "gemini-mock-2025");
  CHECK_EQ(message.content.size(), static_cast<size_t>(3));
  if (message.content.size() == 3) {
    CHECK_EQ(message.content[0].type, ContentType::Thinking);
    CHECK_EQ(message.content[0].text, std::string("think more"));
    CHECK_EQ(message.content[0].thinkingSignature, std::string("sig-think"));
    CHECK_EQ(message.content[1].type, ContentType::Text);
    CHECK_EQ(message.content[1].text, std::string("Hello world"));
    CHECK_EQ(message.content[1].thinkingSignature, std::string("sig-text"));
    CHECK_EQ(message.content[2].type, ContentType::ToolCall);
    CHECK(message.content[2].toolCallId.rfind("read_", 0) == 0);
    CHECK_EQ(message.content[2].toolName, std::string("read"));
    CHECK_EQ(message.content[2].arguments.dump(), std::string("{\"path\":\"a.txt\"}"));
    CHECK_EQ(message.content[2].thinkingSignature, std::string("sig-fc"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(90));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(25));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(10));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(125));
  CHECK(message.usage.reasoning.has_value() && *message.usage.reasoning == 5);
  CHECK_NEAR(message.usage.cost.total, (90 * 2.0 + 25 * 8.0 + 10 * 0.5) / 1000000.0);
}

void testGoogleVertexAdc(const std::string& baseUrl) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / ("pi-cpp-vertex-adc-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  clearGoogleVertexTokenCache();

  ProviderConfig provider;
  provider.id = "google-vertex";
  provider.api = "google-vertex";
  provider.baseUrl = baseUrl + "/google-vertex-adc";
  provider.apiKey = "gcp-vertex-credentials";
  provider.env["GOOGLE_CLOUD_PROJECT"] = "proj";
  provider.env["GOOGLE_CLOUD_LOCATION"] = "us-central1";

  Model model;
  model.id = "gemini-vertex-mock";
  model.provider = "google-vertex";
  model.api = "google-vertex";
  model.maxTokens = 1000;

  StreamRequest request;
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  const fs::path authUserPath = dir / "adc-authorized-user.json";
  {
    std::ofstream out(authUserPath);
    out << "{\"type\":\"authorized_user\",\"client_id\":\"cid\",\"client_secret\":\"csecret\","
           "\"refresh_token\":\"r1\",\"token_uri\":\"" << baseUrl << "/gcp/token\","
           "\"quota_project_id\":\"billing-q\"}";
  }
  provider.env["GOOGLE_APPLICATION_CREDENTIALS"] = authUserPath.string();
  {
    std::vector<RecordedEvent> events;
    StreamClient client;
    auto result = client.stream(provider, model, request, recordSink(events));
    CHECK(result.ok);
    if (!result.ok) {
      std::cerr << "vertex adc error: " << result.error << "\n";
    } else {
      CHECK_EQ(sequenceToString(events), std::string("start,text_start,text_delta(vertex adc ok),text_end,done"));
      CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp-vertex-adc");
      CHECK_EQ(result.message.usage.input, static_cast<int64_t>(3));
      CHECK_EQ(result.message.usage.output, static_cast<int64_t>(2));
    }
  }

  {
    clearGoogleVertexTokenCache();
    const fs::path failingPath = dir / "adc-error.json";
    {
      std::ofstream out(failingPath);
      out << "{\"type\":\"authorized_user\",\"client_id\":\"cid\",\"client_secret\":\"csecret\","
             "\"refresh_token\":\"r1\",\"token_uri\":\"" << baseUrl << "/gcp/token-error\"}";
    }
    ProviderConfig failing = provider;
    failing.env["GOOGLE_APPLICATION_CREDENTIALS"] = failingPath.string();
    std::vector<RecordedEvent> events;
    StreamClient client;
    auto result = client.stream(failing, model, request, recordSink(events));
    CHECK(!result.ok);
    CHECK(result.error.find("Failed to refresh Google access token (400): invalid_grant: bad refresh") != std::string::npos);
  }

  {
    clearGoogleVertexTokenCache();
    const fs::path saPath = dir / "adc-sa.json";
    {
      std::ofstream out(saPath);
      out << R"JSON({"type":"service_account","project_id":"p","private_key_id":"k1","private_key":")JSON"
          << R"PEM(-----BEGIN PRIVATE KEY-----\nMIIEvwIBADANBgkqhkiG9w0BAQEFAASCBKkwggSlAgEAAoIBAQDWMhdzJ0KG5rdj\nLQuGmZMv+KSlMwjSl5FRomYWHXU9No8T+1vM4Ri82X+VAf0exdkZ7RoEBTnlMf5S\nDCddO1Ms+TEt1IsW43KBHun5YdkYQnBYP5EsmYqK3Y1Vgi2rWlrHOmL4taCzV0wh\nOJPwWfF7R3OQtaaUY758bAy3m+B4NFf2h7dxpOSo7Zc70UR+Hg18KGLgKyNgN3kO\n8YCJ3RUMEPKKGsHmDNfMifD7/IADSiiuV+D2T430whCzOH5vrjkmSq2O9BW7LgIH\nlShpbrHy1afQebiOuBbuXajq5yF+No3ezQI8OKtTNx0vawAvL6J93HaVk+CbPlkA\nYHnXP4yPAgMBAAECggEAHGq7ibTPsq4GmSBvbbAPmEcDMOzluBVmW3o8KPryLujU\nxUXia/qrxCzm1udTTt3YwQPKdnYVtD6UYGDpvV4S2YibPwVPs/2rl03OpMiX0LbK\nc4AbdoX4R2wVRXQ73YaN50NBFitNN/3WRSIIc9QQTCwH56RHMVtPo5os0GncYetG\n5MlsDFRm++pIuzYtxQ1/31KRlbeEBk52WQ1Y6edhUWJmUTFD5nONMBPGreJ01U/v\nDDmyJ0kfKlvPhKaY+qY+EfKbSI442mAfxEnjy3O4KYU6xMhfv1c94TpuPbvyW23a\ncYl+iYFT69eCP7eT0ybFBvRKoSnORy8cxnUk1oShoQKBgQD7o5zkNRTmuWTSMKPS\n696yeaRyX80XAgmjqeR1Qw8qhXhTVY3QilENWGaqmN6f0MdFDCunl5Uh5iWVEwwf\nyNEJlKt8LYUXxbdk4+VUve4otS+DGGSg8CjfJxSJ2C3EeRQNZSmc08BbT3D6HlNi\n15KkN8dxF6FDvjJKDCfigY7OzQKBgQDZ6FzEEhyOFLaaj9yVPW7Uhxh21Unvsf/s\nBYGpCVFp0PVvowjE2S2mJrFsu33mF8EQG51LhHnti2cTiip6BFwVxVf7dw89ddjG\nErfLMKO48Rg30U+mNkgB8TQsYG3oPxzBHIVIgSrGk/wODCGZfj665VnzY/xJX02A\nmSo+WOfQywKBgQCM8x89QHJdrjjH91C8IzxRUguHuRuiqJSHpPD/sbk8Axjb7M8L\noX428G5JXmlMsV/80A1fyWtSWpxwfQPMhep46FqJquGi6C+KhpB9QAm3qY1ca/xp\nnTv3iudZMsqoA3305tZBLubO/pd0sinY8pEEBO5k7Wx6Cn4WtepdWF6KfQKBgQDI\nB4Ugd3++7USynVzfooUakujiLOiyH7PN9UAQ63zQpgCnegGSsco1u08jgPkRPrz7\nDF5X9EP4yv7T8QENAPOHCKC7NY/H22YibQxKeVvRaX/RvVJgQXPYVJKQKfS6PTUo\nEAZJiEi8ARxfyMMPI9RxvBfWVPJCaDm80tz0XqhuAQKBgQChA5cOolLnHNMMlgFf\nGvltPeBLl7+PBTrKGHkaHIS3upa+sqsUktKRpxuoiZDLh+nbSOFal3D7Ba6M+0SW\nDIKoYxxfFa8KvlBtSeMHYGWA2BQ8axdwu/U/7OgTe1rD7kCLt5tF2ZO+vW+R7s+H\nJFI9Mqow6p8UIEuUjGoFAU9NDg==\n-----END PRIVATE KEY-----\n)PEM"
          << R"JSON(","client_email":"bot@p.iam.gserviceaccount.com","token_uri":")JSON"
          << baseUrl << R"JSON(/gcp/token","quota_project_id":"billing-project"})JSON";
    }
    ProviderConfig sa = provider;
    sa.baseUrl = baseUrl + "/google-vertex-sa";
    sa.env["GOOGLE_APPLICATION_CREDENTIALS"] = saPath.string();
    std::vector<RecordedEvent> events;
    StreamClient client;
    auto result = client.stream(sa, model, request, recordSink(events));
    CHECK(result.ok);
    if (!result.ok) {
      std::cerr << "vertex sa error: " << result.error << "\n";
    } else {
      CHECK_EQ(sequenceToString(events), std::string("start,text_start,text_delta(vertex sa ok),text_end,done"));
      CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp-vertex-sa");
    }
  }

  {
    ProviderConfig missing = provider;
    missing.env.erase("GOOGLE_CLOUD_PROJECT");
    std::vector<RecordedEvent> events;
    StreamClient client;
    auto result = client.stream(missing, model, request, recordSink(events));
    CHECK(!result.ok);
    CHECK(result.error.find("Vertex AI requires a project ID") != std::string::npos);
  }
  {
    ProviderConfig missing = provider;
    missing.env.erase("GOOGLE_CLOUD_LOCATION");
    std::vector<RecordedEvent> events;
    StreamClient client;
    auto result = client.stream(missing, model, request, recordSink(events));
    CHECK(!result.ok);
    CHECK(result.error.find("Vertex AI requires a location") != std::string::npos);
  }

  fs::remove_all(dir);
  clearGoogleVertexTokenCache();
}

void testGoogleVertex(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "google-vertex";
  provider.baseUrl = baseUrl + "/google-vertex";
  provider.api = "google-vertex";
  provider.apiKey = "test-vertex-key";

  Model model;
  model.id = "gemini-vertex-mock";
  model.provider = "google-vertex";
  model.api = "google-vertex";
  model.maxTokens = 1000;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));

  const std::string expected =
      "start,text_start,text_delta(vertex ok),text_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "vertex event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "vertex error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::Stop);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "STOP");
  CHECK(message.responseId.has_value() && *message.responseId == "resp-vertex-1");
  CHECK_EQ(message.content.size(), static_cast<size_t>(1));
  if (message.content.size() == 1) {
    CHECK_EQ(message.content[0].type, ContentType::Text);
    CHECK_EQ(message.content[0].text, std::string("vertex ok"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(5));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(2));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(7));
}

void testGoogleInteractions(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "google-ai-ultra";
  provider.baseUrl = baseUrl + "/google-interactions/v1beta";
  provider.api = "google-interactions";
  provider.headers.emplace_back("Authorization", "Bearer interactions-token");

  Model model;
  model.id = "gemini-4-hydrogen";
  model.provider = "google-ai-ultra";
  model.api = "google-interactions";
  model.reasoning = true;
  model.maxTokens = 65536;
  Json thinkingMap = Json::object();
  thinkingMap.set("off", Json());
  thinkingMap.set("minimal", Json());
  thinkingMap.set("low", Json("low"));
  thinkingMap.set("medium", Json("medium"));
  thinkingMap.set("high", Json("high"));
  thinkingMap.set("xhigh", Json("xhigh"));
  thinkingMap.set("max", Json());
  Json raw = Json::object();
  raw.set("thinkingLevelMap", std::move(thinkingMap));
  model.raw = std::move(raw);

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 321;
  request.reasoningEffort = "low";
  request.temperature = 0.5;
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("Hi"));
    m.content.push_back(ContentBlock::makeImage("aGVsbG8=", "image/png"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "assistant";
    m.sourceProvider = "google-ai-ultra";
    m.sourceApi = "google-interactions";
    m.sourceModel = "gemini-4-hydrogen";
    m.content.push_back(ContentBlock::makeThinking("plan", "sig-plan"));
    m.content.push_back(ContentBlock::makeText("prev"));
    m.content.push_back(ContentBlock::makeToolCall("call_prev", "read_file", Json::object({{"path", "a.py"}})));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "toolResult";
    m.toolCallId = "call_prev";
    m.toolName = "read_file";
    m.content.push_back(ContentBlock::makeText("x = 1"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("next"));
    request.messages.push_back(m);
  }
  ToolDefinition tool;
  tool.name = "read_file";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  const std::string expected =
      "start,thinking_start,thinking_delta(Need the file.),thinking_end,text_start,"
      "text_delta(Reading it.),text_end,toolcall_start,toolcall_delta({\"path\":),"
      "toolcall_delta(\"a.py\"}),toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "google interactions event sequence mismatch:\n  expected: " << expected
              << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "google interactions error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "requires_action");
  CHECK(message.responseId.has_value() && *message.responseId == "inter-1");
  CHECK_EQ(message.content.size(), static_cast<size_t>(3));
  if (message.content.size() == 3) {
    CHECK_EQ(message.content[0].type, ContentType::Thinking);
    CHECK_EQ(message.content[0].text, std::string("Need the file."));
    CHECK_EQ(message.content[0].thinkingSignature, std::string("c2ln"));
    CHECK_EQ(message.content[1].type, ContentType::Text);
    CHECK_EQ(message.content[1].text, std::string("Reading it."));
    CHECK_EQ(message.content[2].type, ContentType::ToolCall);
    CHECK_EQ(message.content[2].toolCallId, std::string("call_1"));
    CHECK_EQ(message.content[2].toolName, std::string("read_file"));
    CHECK_EQ(message.content[2].arguments.stringOr("path"), std::string("a.py"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(104));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(10));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(70));
  CHECK_EQ(message.usage.reasoning, std::optional<int64_t>(44));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(184));

  // Cross-model replay drops foreign thinking and inserts Google's skip sentinel.
  {
    StreamRequest foreign;
    foreign.systemPrompt = "system prompt";
    foreign.reasoningEffort = "low";
    foreign.maxTokens = 321;
    {
      ChatMessage m;
      m.role = "user";
      m.content.push_back(ContentBlock::makeText("foreign"));
      foreign.messages.push_back(m);
    }
    {
      ChatMessage m;
      m.role = "assistant";
      m.sourceProvider = "anthropic";
      m.sourceApi = "anthropic-messages";
      m.sourceModel = "claude-opus-5-5";
      m.content.push_back(ContentBlock::makeThinking("foreign think", "foreign-sig"));
      m.content.push_back(ContentBlock::makeToolCall("call_f", "read_file", Json::object({{"path", "b.py"}})));
      foreign.messages.push_back(m);
    }
    {
      ChatMessage m;
      m.role = "toolResult";
      m.toolCallId = "call_f";
      m.toolName = "read_file";
      m.content.push_back(ContentBlock::makeText("y = 2"));
      foreign.messages.push_back(m);
    }
    foreign.tools.push_back(tool);
    std::vector<RecordedEvent> foreignEvents;
    auto foreignResult = client.stream(provider, model, foreign, recordSink(foreignEvents));
    CHECK(foreignResult.ok);
    const std::string foreignExpected = "start,text_start,text_delta(ok),text_end,done";
    const std::string foreignActual = sequenceToString(foreignEvents);
    if (foreignActual != foreignExpected) {
      std::cerr << "google interactions foreign sequence mismatch:\n  expected: "
                << foreignExpected << "\n  actual:   " << foreignActual << "\n";
      ++failures;
    }
    CHECK_EQ(foreignResult.message.stopReason, StopReason::Stop);
  }

  // Missing Authorization header fails before HTTP.
  {
    ProviderConfig unauth = provider;
    unauth.headers.clear();
    StreamClient::Result noAuth;
    noAuth = client.stream(unauth, model, request);
    CHECK(!noAuth.ok);
    CHECK(noAuth.error.find("No credentials for provider: google-ai-ultra") != std::string::npos);
  }

  // Stream closes before interaction.completed.
  {
    ProviderConfig incomplete = provider;
    incomplete.baseUrl = baseUrl + "/google-interactions-incomplete/v1beta";
    std::vector<RecordedEvent> incompleteEvents;
    auto incompleteResult = client.stream(incomplete, model, request, recordSink(incompleteEvents));
    CHECK(!incompleteResult.ok);
    CHECK(incompleteResult.error.find("Google stream ended before interaction.completed") !=
          std::string::npos);
    CHECK_EQ(incompleteResult.message.stopReason, StopReason::Error);
  }

  // SSE error event.
  {
    ProviderConfig sseError = provider;
    sseError.baseUrl = baseUrl + "/google-interactions-sse-error/v1beta";
    auto errorResult = client.stream(sseError, model, request);
    CHECK(!errorResult.ok);
    CHECK_EQ(errorResult.error, std::string("Function call is missing a thought_signature."));
  }

  // Error classification messages.
  {
    auto errorFor = [&](const std::string& suffix) {
      ProviderConfig errorProvider = provider;
      errorProvider.baseUrl = baseUrl + suffix;
      return client.stream(errorProvider, model, request);
    };
    auto allowance = errorFor("/google-interactions-allowance/v1beta");
    CHECK(!allowance.ok);
    CHECK_EQ(allowance.error,
             std::string("429 You've reached your monthly Google AI Ultra allowance in third-party "
                         "apps. Switch to a Gemini API key or wait for it to reset. Resets in 12d "
                         "3h. Learn more: https://ai.dev/connect"));
    auto notOnPlan = errorFor("/google-interactions-not-on-plan/v1beta");
    CHECK(!notOnPlan.ok);
    CHECK_EQ(notOnPlan.error,
             std::string("429 Resource exhausted. gemini-4-hydrogen is not available on the Google "
                         "AI Ultra plan. Choose another model."));
    auto signIn = errorFor("/google-interactions-signin/v1beta");
    CHECK(!signIn.ok);
    CHECK_EQ(signIn.error,
             std::string("401 Request had invalid authentication credentials. Run /login to sign "
                         "in again."));
  }
}

void testOpenAiResponses(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "openai-responses-mock";
  provider.baseUrl = baseUrl + "/openai-responses/v1";
  provider.api = "openai-responses";
  provider.apiKey = "test-responses-key";

  Model model;
  model.id = "gpt-responses-mock";
  model.provider = "openai-responses-mock";
  model.api = "openai-responses";
  model.reasoning = true;
  model.maxTokens = 1000;
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;
  model.cost.cacheWrite = 1.0;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 321;
  request.reasoningEffort = "high";
  request.sessionId = "sess-123";
  request.messages.push_back([] {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("hi"));
    return m;
  }());
  {
    ChatMessage m;
    m.role = "assistant";
    ContentBlock thinking = ContentBlock::makeThinking(
        "old plan",
        "{\"type\":\"reasoning\",\"id\":\"rs_prev\",\"summary\":[{\"type\":\"summary_text\",\"text\":\"old plan\"}],\"encrypted_content\":\"enc_old\"}");
    m.content.push_back(thinking);
    m.content.push_back(ContentBlock::makeText("prev"));
    m.content.push_back(ContentBlock::makeToolCall("call_prev|fc_prev", "read", Json::object({{"path", "x"}})));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "toolResult";
    m.toolCallId = "call_prev|fc_prev";
    m.toolName = "read";
    m.content.push_back(ContentBlock::makeText("result"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("next"));
    request.messages.push_back(m);
  }
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));

  const std::string expected =
      "start,thinking_start,thinking_delta(plan ),thinking_delta(step),thinking_delta(\n\n),"
      "thinking_end,text_start,text_delta(Hello ),text_delta(world),text_end,toolcall_start,"
      "toolcall_delta({\"path\":),toolcall_delta(\"a.txt\"}),toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "responses event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "responses error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "completed");
  CHECK(message.responseId.has_value() && *message.responseId == "resp_1");
  CHECK(message.responseModel.has_value() && *message.responseModel == "gpt-responses-mock-2025");
  CHECK_EQ(message.content.size(), static_cast<size_t>(3));
  if (message.content.size() == 3) {
    CHECK_EQ(message.content[0].type, ContentType::Thinking);
    CHECK_EQ(message.content[0].text, std::string("plan step"));
    CHECK(message.content[0].thinkingSignature.find("rs_1") != std::string::npos);
    CHECK(message.content[0].thinkingSignature.find("enc_1") != std::string::npos);
    CHECK_EQ(message.content[1].type, ContentType::Text);
    CHECK_EQ(message.content[1].text, std::string("Hello world"));
    CHECK_EQ(message.content[2].type, ContentType::ToolCall);
    CHECK_EQ(message.content[2].toolCallId, std::string("call_1|fc_1"));
    CHECK_EQ(message.content[2].toolName, std::string("read"));
    CHECK_EQ(message.content[2].arguments.dump(), std::string("{\"path\":\"a.txt\"}"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(88));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(30));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(10));
  CHECK_EQ(message.usage.cacheWrite, static_cast<int64_t>(2));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(130));
  CHECK(message.usage.reasoning.has_value() && *message.usage.reasoning == 7);
  CHECK_NEAR(message.usage.cost.total, (88 * 2.0 + 30 * 8.0 + 10 * 0.5 + 2 * 1.0) / 1000000.0);
}

void setTestEnv(const char* name, const char* value) {
  testSetEnv(name, value);
}


std::string codexTestToken(const std::string& accountId) {
  const std::string payload =
      "{\"https://api.openai.com/auth\":{\"chatgpt_account_id\":\"" + accountId + "\"}}";
  return "aaa." + base64UrlEncode(payload) + ".bbb";
}

void testOpenAiCodexResponses(const std::string& baseUrl) {
  const std::string token = codexTestToken("acc_codex");
  ProviderConfig provider;
  provider.id = "openai-codex";
  provider.baseUrl = baseUrl + "/codex/v1";
  provider.api = "openai-codex-responses";
  provider.apiKey = token;
  provider.headers.emplace_back("x-provider", "yes");
  provider.headers.emplace_back("chatgpt-account-id", "stale-account");

  Model model;
  model.id = "gpt-codex-mock";
  model.provider = "openai-codex";
  model.api = "openai-codex-responses";
  model.reasoning = true;
  model.maxTokens = 1000;
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;
  model.cost.cacheWrite = 1.0;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 321;
  request.reasoningEffort = "xhigh";
  request.sessionId = std::string(80, 's');
  ChatMessage userMessage;
  userMessage.role = "user";
  userMessage.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(userMessage);
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  const std::string expected =
      "start,text_start,text_delta(Hello codex),text_end,toolcall_start,"
      "toolcall_delta({\"path\":),toolcall_delta(\"a.txt\"}),toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "codex event sequence mismatch:\n  expected: " << expected
              << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "codex error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.api, std::string("openai-codex-responses"));
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "completed");
  CHECK(message.responseId.has_value() && *message.responseId == "resp_codex");
  CHECK(message.responseModel.has_value() && *message.responseModel == "gpt-codex-mock-2025");
  CHECK_EQ(message.content.size(), static_cast<size_t>(2));
  if (message.content.size() == 2) {
    CHECK_EQ(message.content[0].type, ContentType::Text);
    CHECK_EQ(message.content[0].text, std::string("Hello codex"));
    CHECK_EQ(message.content[1].type, ContentType::ToolCall);
    CHECK_EQ(message.content[1].toolCallId, std::string("call_9|fc_9"));
    CHECK_EQ(message.content[1].toolName, std::string("read"));
    CHECK_EQ(message.content[1].arguments.dump(), std::string("{\"path\":\"a.txt\"}"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(45));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(20));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(5));
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(70));

  auto adapter = createProtocolAdapter("openai-codex-responses");
  CHECK(adapter != nullptr);
  if (adapter) {
    StreamRequest offRequest;
    offRequest.messages.push_back(userMessage);
    PreparedRequest prepared = adapter->buildRequest(provider, model, offRequest);
    std::string parseError;
    Json body = Json::parse(prepared.body, &parseError);
    CHECK(parseError.empty());
    CHECK(body.find("reasoning") != nullptr);
    if (const Json* reasoning = body.find("reasoning")) {
      CHECK_EQ(reasoning->stringOr("effort"), std::string("none"));
      CHECK_EQ(reasoning->stringOr("summary"), std::string("auto"));
    }
    CHECK(body.find("prompt_cache_key") == nullptr);
    bool sawSessionHeader = false;
    for (const auto& header : prepared.headers) {
      if (header.first == "session-id" || header.first == "x-client-request-id") sawSessionHeader = true;
    }
    CHECK(!sawSessionHeader);

    ProviderConfig badProvider = provider;
    badProvider.apiKey = "not-a-jwt";
    bool threw = false;
    try {
      adapter->buildRequest(badProvider, model, offRequest);
    } catch (const std::exception& error) {
      threw = std::string(error.what()).find("Failed to extract accountId from token") != std::string::npos;
    }
    CHECK(threw);
  }

  // response.done with status=incomplete maps max_output_tokens to length.
  ProviderConfig incompleteProvider = provider;
  incompleteProvider.baseUrl = baseUrl + "/codex-incomplete/v1";
  events.clear();
  auto incomplete = client.stream(incompleteProvider, model, request, recordSink(events));
  CHECK(incomplete.ok);
  CHECK_EQ(incomplete.message.stopReason, StopReason::Length);
  CHECK_EQ(incomplete.message.content.size(), static_cast<size_t>(1));
  if (!incomplete.message.content.empty()) {
    CHECK_EQ(incomplete.message.content[0].text, std::string("partial"));
  }

  // Top-level Codex error event surfaces "Codex error: <message>".
  ProviderConfig errorProvider = provider;
  errorProvider.baseUrl = baseUrl + "/codex-error/v1";
  events.clear();
  auto errored = client.stream(errorProvider, model, request, recordSink(events));
  CHECK(!errored.ok);
  CHECK(errored.error.find("Codex error: slow down") != std::string::npos);
  CHECK_EQ(errored.message.stopReason, StopReason::Error);
}

void testIdentityBuildRequest() {
  auto adapter = createProtocolAdapter("openai-completions");
  CHECK(adapter != nullptr);
  if (!adapter) return;

  ProviderConfig provider;
  provider.id = "openrouter";
  provider.baseUrl = "https://openrouter.ai/api/v1";
  provider.apiKey = "or-key";
  Model model;
  model.id = "m";
  model.provider = "openrouter";
  model.api = "openai-completions";

  auto findHeader = [](const PreparedRequest& request, const std::string& name) -> std::string {
    for (const auto& header : request.headers) {
      std::string lower = header.first;
      for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      std::string target = name;
      for (char& c : target) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (lower == target) return header.second;
    }
    return "";
  };

  {
    StreamRequest request;
    request.identity = Json::parse(R"({"userAgent":{"custom":"acme/1.0"},"attribution":{"name":"Acme","url":"https://acme.test","categories":["cli-agent","test"]}})");
    PreparedRequest prepared = adapter->buildRequest(provider, model, request);
    CHECK_EQ(findHeader(prepared, "user-agent"), std::string("acme/1.0"));
    CHECK_EQ(findHeader(prepared, "HTTP-Referer"), std::string("https://acme.test"));
    CHECK_EQ(findHeader(prepared, "X-OpenRouter-Title"), std::string("Acme"));
    CHECK_EQ(findHeader(prepared, "X-OpenRouter-Categories"), std::string("cli-agent,test"));
  }
  {
    // Configured model/provider headers override identity defaults.
    Model customized = model;
    customized.headers.emplace_back("User-Agent", "custom-model-ua");
    customized.headers.emplace_back("HTTP-Referer", "https://model.test");
    StreamRequest request;
    request.identity = Json::parse(R"({"userAgent":{"custom":"acme/1.0"},"attribution":{"name":"Acme","url":"https://acme.test"}})");
    PreparedRequest prepared = adapter->buildRequest(provider, customized, request);
    CHECK_EQ(findHeader(prepared, "user-agent"), std::string("custom-model-ua"));
    CHECK_EQ(findHeader(prepared, "HTTP-Referer"), std::string("https://model.test"));
  }
  {
    // Detailed default version/override and first-party client suffix.
    provider.id = "custom";
    provider.baseUrl = "https://pi.dev/api";
    StreamRequest request;
    request.identity = Json::parse(R"({"version":"9.9.9","client":"my-app","attribution":null})");
    PreparedRequest prepared = adapter->buildRequest(provider, model, request);
    CHECK(findHeader(prepared, "user-agent").find("pi/9.9.9 (") == 0);
    CHECK(findHeader(prepared, "user-agent").find(" my-app") != std::string::npos);
    CHECK(findHeader(prepared, "HTTP-Referer").empty());

    provider.baseUrl = "https://third-party.test/v1";
    request.identity = Json::parse(R"({"userAgent":"short","client":"my-app"})");
    PreparedRequest shortPrepared = adapter->buildRequest(provider, model, request);
    CHECK_EQ(findHeader(shortPrepared, "user-agent"), std::string("pi"));
  }
  {
    // OpenCode attribution + session header.
    ProviderConfig opencode;
    opencode.id = "opencode";
    opencode.baseUrl = "https://opencode.ai/zen/v1";
    opencode.apiKey = "oc-key";
    Model opencodeModel;
    opencodeModel.id = "m";
    opencodeModel.provider = "opencode";
    opencodeModel.api = "openai-completions";
    StreamRequest request;
    request.sessionId = "sess-1";
    request.identity = Json::parse(R"({"attribution":{"name":"pi","url":"https://pi.dev"}})");
    PreparedRequest prepared = adapter->buildRequest(opencode, opencodeModel, request);
    CHECK_EQ(findHeader(prepared, "x-opencode-client"), std::string("pi"));
    CHECK_EQ(findHeader(prepared, "x-opencode-session"), std::string("sess-1"));
  }
}

void testOpenAiCodexWebSocket(const std::string& baseUrl) {
  const std::string token = codexTestToken("acc_codex");
  auto makeProvider = [&](const std::string& baseUrlSuffix) {
    ProviderConfig provider;
    provider.id = "openai-codex";
    provider.baseUrl = baseUrl + baseUrlSuffix;
    provider.api = "openai-codex-responses";
    provider.apiKey = token;
    provider.headers.emplace_back("x-provider", "yes");
    provider.headers.emplace_back("chatgpt-account-id", "stale-account");
    return provider;
  };
  Model model;
  model.id = "gpt-codex-mock";
  model.provider = "openai-codex";
  model.api = "openai-codex-responses";
  model.reasoning = true;
  model.maxTokens = 1000;
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");

  auto buildRequest = [&](const std::string& lastUserText) {
    StreamRequest request;
    request.systemPrompt = "system prompt";
    request.maxTokens = 321;
    request.reasoningEffort = "xhigh";
    request.sessionId = "ws-session-1";
    request.transport = "auto";
    ChatMessage userMessage;
    userMessage.role = "user";
    userMessage.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(userMessage);
    if (lastUserText != "hi") {
      ChatMessage assistantMessage;
      assistantMessage.role = "assistant";
      assistantMessage.content.push_back(ContentBlock::makeText("WS hello"));
      request.messages.push_back(assistantMessage);
      ChatMessage second;
      second.role = "user";
      second.content.push_back(ContentBlock::makeText(lastUserText));
      request.messages.push_back(second);
    }
    request.tools.push_back(tool);
    return request;
  };

  ProviderConfig provider = makeProvider("/codex-ws/v1");
  StreamClient client;
  if (!pi::ai::webSocketSupported()) {
    // libcurl on some distros (e.g. Debian 12) ships headers with the ws API
    // but compiles WebSocket support out. Verify graceful SSE fallback.
    StreamRequest request = buildRequest("hi");
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp_codex");
  } else {
  {
    StreamRequest request = buildRequest("hi");
    std::vector<RecordedEvent> events;
    auto result = client.stream(provider, model, request, recordSink(events));
    CHECK(result.ok);
    CHECK_EQ(result.message.stopReason, StopReason::Stop);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp_ws_1");
    CHECK(!result.message.content.empty() && result.message.content[0].text == "WS hello");
    const std::string expected =
        "start,text_start,text_delta(WS hello),text_end,done";
    CHECK_EQ(sequenceToString(events), expected);
  }
  {
    StreamRequest request = buildRequest("second");
    std::vector<RecordedEvent> events;
    auto result = client.stream(provider, model, request, recordSink(events));
    CHECK(result.ok);
    CHECK_EQ(result.message.stopReason, StopReason::Stop);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp_ws_2");
    CHECK(!result.message.content.empty() && result.message.content[0].text == "WS second");
  }

  // Connection-limit error before output start retries once with a fresh socket.
  {
    StreamRequest request = buildRequest("hi");
    request.sessionId = "ws-limit-session";
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp_ws_1");
    CHECK(!result.message.content.empty() && result.message.content[0].text == "WS hello");
  }
  // previous_response_not_found retries with full context.
  {
    StreamRequest first = buildRequest("hi");
    first.sessionId = "ws-missing-session";
    auto firstResult = client.stream(provider, model, first);
    CHECK(firstResult.ok);
    StreamRequest second = buildRequest("second");
    second.sessionId = "ws-missing-session";
    auto secondResult = client.stream(provider, model, second);
    CHECK(secondResult.ok);
    CHECK(secondResult.message.responseId.has_value() && *secondResult.message.responseId == "resp_ws_1");
    CHECK(!secondResult.message.content.empty() && secondResult.message.content[0].text == "WS hello");
  }
  }

  // Transport sse must not attempt WebSocket even for the codex adapter.
  {
    ProviderConfig sseProvider = makeProvider("/codex/v1");
    StreamRequest request = buildRequest("hi");
    request.transport = "sse";
    request.sessionId = "ws-sse-session";
    auto result = client.stream(sseProvider, model, request);
    CHECK(result.ok);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp_codex");
  }

  // WebSocket handshake failure falls back to SSE and caches the fallback per session.
  {
    ProviderConfig failProvider = makeProvider("/codex-fail-ws/v1");
    StreamRequest request = buildRequest("hi");
    request.sessionId = "ws-fallback-session";
    auto result = client.stream(failProvider, model, request);
    CHECK(result.ok);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp_codex");
    StreamRequest second = buildRequest("hi");
    second.sessionId = "ws-fallback-session";
    auto secondResult = client.stream(failProvider, model, second);
    CHECK(secondResult.ok);
  }
}

void testBedrockSigV4(const std::string& baseUrl) {
  setTestEnv("AWS_ACCESS_KEY_ID", "AKIDTEST");
  setTestEnv("AWS_SECRET_ACCESS_KEY", "SECRETTEST");
  setTestEnv("AWS_SESSION_TOKEN", "TOKENTEST");
  setTestEnv("AWS_REGION", "us-west-2");
  setTestEnv("AWS_BEARER_TOKEN_BEDROCK", nullptr);
  setTestEnv("AWS_BEDROCK_SKIP_AUTH", nullptr);

  ProviderConfig provider;
  provider.id = "amazon-bedrock";
  provider.baseUrl = baseUrl + "/bedrock";
  provider.api = "bedrock-converse-stream";
  provider.headers.emplace_back("x-custom", "yes");

  Model model;
  model.id = "mock-model";
  model.provider = "amazon-bedrock";
  model.api = "bedrock-converse-stream";
  model.maxTokens = 1000;
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;
  model.cost.cacheWrite = 1.0;

  StreamRequest request;
  request.systemPrompt = "system prompt";
  request.maxTokens = 321;
  request.temperature = 0.5;
  request.messages.push_back([] {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("hi"));
    return m;
  }());
  {
    ChatMessage m;
    m.role = "assistant";
    m.content.push_back(ContentBlock::makeThinking("plan", "sig-plan"));
    m.content.push_back(ContentBlock::makeText("prev"));
    m.content.push_back(ContentBlock::makeToolCall("call_prev", "read", Json::object({{"path", "x"}})));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "toolResult";
    m.toolCallId = "call_prev";
    m.toolName = "read";
    m.content.push_back(ContentBlock::makeText("result"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("next"));
    request.messages.push_back(m);
  }
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::parse("{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));

  const std::string expected =
      "start,thinking_start,thinking_delta(think ),thinking_delta(more),thinking_end,"
      "text_start,text_delta(Hello ),text_delta(world),text_end,toolcall_start,"
      "toolcall_delta({\"path\":),toolcall_delta(\"a.txt\"}),toolcall_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "bedrock sigv4 event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "bedrock sigv4 error: " << result.error << "\n";
    return;
  }
  const AssistantMessage& message = result.message;
  CHECK_EQ(message.stopReason, StopReason::ToolUse);
  CHECK(message.rawStopReason.has_value() && *message.rawStopReason == "tool_use");
  CHECK_EQ(message.content.size(), static_cast<size_t>(3));
  if (message.content.size() == 3) {
    CHECK_EQ(message.content[0].type, ContentType::Thinking);
    CHECK_EQ(message.content[0].text, std::string("think more"));
    CHECK_EQ(message.content[0].thinkingSignature, std::string("sig-think"));
    CHECK_EQ(message.content[1].type, ContentType::Text);
    CHECK_EQ(message.content[1].text, std::string("Hello world"));
    CHECK_EQ(message.content[2].type, ContentType::ToolCall);
    CHECK_EQ(message.content[2].toolCallId, std::string("tool_1"));
    CHECK_EQ(message.content[2].toolName, std::string("read"));
    CHECK_EQ(message.content[2].arguments.dump(), std::string("{\"path\":\"a.txt\"}"));
  }
  CHECK_EQ(message.usage.input, static_cast<int64_t>(100));
  CHECK_EQ(message.usage.output, static_cast<int64_t>(30));
  CHECK_EQ(message.usage.cacheRead, static_cast<int64_t>(10));
  CHECK_EQ(message.usage.cacheWrite, static_cast<int64_t>(2));
  CHECK(message.usage.cacheWrite1h.has_value() && *message.usage.cacheWrite1h == 1);
  CHECK_EQ(message.usage.totalTokens, static_cast<int64_t>(142));
  CHECK_NEAR(message.usage.cost.total, (100 * 2.0 + 30 * 8.0 + 10 * 0.5 + 1 * 1.0 + 2 * 2.0 * 1.0) / 1000000.0);
}

void testBedrockBearer(const std::string& baseUrl) {
  setTestEnv("AWS_ACCESS_KEY_ID", nullptr);
  setTestEnv("AWS_SECRET_ACCESS_KEY", nullptr);
  setTestEnv("AWS_SESSION_TOKEN", nullptr);

  ProviderConfig provider;
  provider.id = "amazon-bedrock";
  provider.baseUrl = baseUrl + "/bedrock";
  provider.api = "bedrock-converse-stream";
  provider.apiKey = "test-bearer-key";

  Model model;
  model.id = "mock-bearer-model";
  model.provider = "amazon-bedrock";
  model.api = "bedrock-converse-stream";
  model.maxTokens = 500;

  StreamRequest request;
  request.systemPrompt = "sys";
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  const std::string expected = "start,text_start,text_delta(ok),text_end,done";
  const std::string actual = sequenceToString(events);
  if (actual != expected) {
    std::cerr << "bedrock bearer event sequence mismatch:\n  expected: " << expected << "\n  actual:   " << actual << "\n";
    ++failures;
  }
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "bedrock bearer error: " << result.error << "\n";
    return;
  }
  CHECK_EQ(result.message.stopReason, StopReason::Stop);
  CHECK(result.message.rawStopReason.has_value() && *result.message.rawStopReason == "end_turn");
  CHECK_EQ(result.message.content.size(), static_cast<size_t>(1));
  if (result.message.content.size() == 1) {
    CHECK_EQ(result.message.content[0].text, std::string("ok"));
  }
  CHECK_EQ(result.message.usage.input, static_cast<int64_t>(5));
  CHECK_EQ(result.message.usage.output, static_cast<int64_t>(2));
  CHECK_EQ(result.message.usage.totalTokens, static_cast<int64_t>(7));
}

void testAwsCredentialChain(const std::string& baseUrl) {
  namespace fs = std::filesystem;
  struct SavedEnv {
    std::string name;
    bool had = false;
    std::string value;
  };
  const char* names[] = {
      "HOME",
      "USERPROFILE",
      "AWS_CONFIG_FILE",
      "AWS_SHARED_CREDENTIALS_FILE",
      "AWS_PROFILE",
      "AWS_ACCESS_KEY_ID",
      "AWS_SECRET_ACCESS_KEY",
      "AWS_SESSION_TOKEN",
      "AWS_REGION",
      "AWS_DEFAULT_REGION",
      "AWS_ENDPOINT_URL_STS",
      "AWS_ENDPOINT_URL_SSO",
      "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI",
      "AWS_CONTAINER_CREDENTIALS_FULL_URI",
      "AWS_CONTAINER_AUTHORIZATION_TOKEN",
      "AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE",
      "AWS_EC2_METADATA_DISABLED",
      "AWS_EC2_METADATA_SERVICE_ENDPOINT",
      "AWS_WEB_IDENTITY_TOKEN_FILE",
      "AWS_ROLE_ARN",
      "AWS_ROLE_SESSION_NAME",
      "AWS_CREDENTIAL_EXPIRATION",
  };
  std::vector<SavedEnv> saved;
  for (const char* name : names) {
    SavedEnv entry;
    entry.name = name;
    const char* value = std::getenv(name);
    entry.had = value != nullptr;
    if (value) entry.value = value;
    saved.push_back(entry);
  }
  auto restoreEnv = [&]() {
    for (const auto& entry : saved) {
      setTestEnv(entry.name.c_str(), entry.had ? entry.value.c_str() : nullptr);
    }
  };

  const fs::path temp = fs::temp_directory_path() / "pi-cpp-aws-test";
  std::error_code ec;
  fs::remove_all(temp, ec);
  fs::create_directories(temp);
  const std::string configPath = (temp / "config").string();
  const std::string credentialsPath = (temp / "credentials").string();
  auto writeFile = [&](const fs::path& path, const std::string& content) {
    std::error_code dirEc;
    fs::create_directories(path.parent_path(), dirEc);
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << content;
  };
  auto writeAwsFiles = [&](const std::string& config, const std::string& credentials) {
    writeFile(configPath, config);
    writeFile(credentialsPath, credentials);
  };

  setTestEnv("HOME", temp.string().c_str());
  setTestEnv("USERPROFILE", temp.string().c_str());
  setTestEnv("AWS_CONFIG_FILE", configPath.c_str());
  setTestEnv("AWS_SHARED_CREDENTIALS_FILE", credentialsPath.c_str());
  for (const char* name : {"AWS_PROFILE", "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY",
                           "AWS_SESSION_TOKEN", "AWS_REGION", "AWS_DEFAULT_REGION",
                           "AWS_ENDPOINT_URL_STS", "AWS_ENDPOINT_URL_SSO",
                           "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI",
                           "AWS_CONTAINER_CREDENTIALS_FULL_URI",
                           "AWS_CONTAINER_AUTHORIZATION_TOKEN",
                           "AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE",
                           "AWS_EC2_METADATA_SERVICE_ENDPOINT", "AWS_WEB_IDENTITY_TOKEN_FILE",
                           "AWS_ROLE_ARN", "AWS_ROLE_SESSION_NAME", "AWS_CREDENTIAL_EXPIRATION"}) {
    setTestEnv(name, nullptr);
  }
  setTestEnv("AWS_EC2_METADATA_DISABLED", "true");

  // 1. Environment keys.
  writeAwsFiles("", "");
  setTestEnv("AWS_ACCESS_KEY_ID", "AKIAENV");
  setTestEnv("AWS_SECRET_ACCESS_KEY", "env-secret");
  setTestEnv("AWS_SESSION_TOKEN", "env-token");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    CHECK(resolveAwsCredentials({}, "", "us-east-1", &credentials, &error));
    CHECK_EQ(credentials.accessKeyId, std::string("AKIAENV"));
    CHECK_EQ(credentials.secretAccessKey, std::string("env-secret"));
    CHECK_EQ(credentials.sessionToken, std::string("env-token"));
  }

  // 2. Shared profile wins over environment keys when AWS_PROFILE is set.
  writeAwsFiles("[profile dev]\nregion = eu-west-1\n",
                "[dev]\naws_access_key_id = AKIADEV\naws_secret_access_key = dev-secret\n"
                "[base]\naws_access_key_id = AKIABASE\naws_secret_access_key = base-secret\n");
  setTestEnv("AWS_PROFILE", "dev");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    CHECK(resolveAwsCredentials({}, "", "us-east-1", &credentials, &error));
    CHECK_EQ(credentials.accessKeyId, std::string("AKIADEV"));
    CHECK_EQ(credentials.secretAccessKey, std::string("dev-secret"));
    CHECK_EQ(resolveAwsRegion({}, "", ""), std::string("eu-west-1"));
    CHECK_EQ(resolveAwsProfileRegion("dev", {}), std::string("eu-west-1"));
  }

  // 3. AssumeRole through source_profile with signed STS request.
  writeAwsFiles(
      "[profile app]\nrole_arn = arn:aws:iam::123:role/app\nsource_profile = base\n"
      "region = eu-west-1\nexternal_id = ext 1\n",
      "[base]\naws_access_key_id = AKIABASE\naws_secret_access_key = base-secret\n");
  setTestEnv("AWS_PROFILE", "app");
  const std::string stsUrl = baseUrl + "/sts";
  setTestEnv("AWS_ENDPOINT_URL_STS", stsUrl.c_str());
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "", "us-east-1", &credentials, &error);
    if (!ok) std::cerr << "assume role error: " << error << "\n";
    CHECK(ok);
    CHECK_EQ(credentials.accessKeyId, std::string("ASIAROLE"));
    CHECK_EQ(credentials.secretAccessKey, std::string("role&secret"));
    CHECK_EQ(credentials.sessionToken, std::string("role-token"));
    CHECK(credentials.expirationMs > 0);
  }

  // 4. Source profile cycle detection.
  writeAwsFiles(
      "[profile a]\nrole_arn = arn:aws:iam::1:role/a\nsource_profile = b\n"
      "[profile b]\nrole_arn = arn:aws:iam::1:role/b\nsource_profile = a\n",
      "");
  setTestEnv("AWS_PROFILE", nullptr);
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "a", "us-east-1", &credentials, &error);
    CHECK(!ok);
    CHECK(error.find("Detected a cycle") != std::string::npos);
  }

#ifndef _WIN32
  // 5. credential_process.
  writeAwsFiles(
      "[profile proc]\ncredential_process = printf '%s' "
      "'{\"Version\":1,\"AccessKeyId\":\"AKIAPROC\",\"SecretAccessKey\":\"proc-secret\","
      "\"SessionToken\":\"proc-token\",\"Expiration\":\"2099-01-01T00:00:00Z\"}'\n",
      "");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    CHECK(resolveAwsCredentials({}, "proc", "us-east-1", &credentials, &error));
    CHECK_EQ(credentials.accessKeyId, std::string("AKIAPROC"));
    CHECK_EQ(credentials.sessionToken, std::string("proc-token"));
  }
  writeAwsFiles("[profile proc]\ncredential_process = printf '{\"Version\":2}'\n", "");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    CHECK(!resolveAwsCredentials({}, "proc", "us-east-1", &credentials, &error));
    CHECK(error.find("did not return Version 1.") != std::string::npos);
  }
#endif

  // 6. Web identity environment chain.
  writeAwsFiles("", "");
  setTestEnv("AWS_ACCESS_KEY_ID", nullptr);
  setTestEnv("AWS_SECRET_ACCESS_KEY", nullptr);
  setTestEnv("AWS_SESSION_TOKEN", nullptr);
  const fs::path tokenPath = temp / "token";
  writeFile(tokenPath, "jwt-token\n");
  setTestEnv("AWS_WEB_IDENTITY_TOKEN_FILE", tokenPath.string().c_str());
  setTestEnv("AWS_ROLE_ARN", "arn:aws:iam::1:role/web");
  setTestEnv("AWS_ROLE_SESSION_NAME", "pi");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "", "us-east-1", &credentials, &error);
    if (!ok) std::cerr << "web identity error: " << error << "\n";
    CHECK(ok);
    CHECK_EQ(credentials.accessKeyId, std::string("ASIAROLE"));
  }

  // 7. ECS container credentials with authorization token.
  setTestEnv("AWS_WEB_IDENTITY_TOKEN_FILE", nullptr);
  setTestEnv("AWS_ROLE_ARN", nullptr);
  setTestEnv("AWS_ROLE_SESSION_NAME", nullptr);
  setTestEnv("AWS_CONTAINER_CREDENTIALS_FULL_URI", (baseUrl + "/ecs/creds").c_str());
  setTestEnv("AWS_CONTAINER_AUTHORIZATION_TOKEN", "Bearer pod");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "", "us-east-1", &credentials, &error);
    if (!ok) std::cerr << "ecs error: " << error << "\n";
    CHECK(ok);
    CHECK_EQ(credentials.accessKeyId, std::string("AKIAECS"));
    CHECK_EQ(credentials.sessionToken, std::string("ecs-token"));
  }

  // 8. EC2 IMDSv2.
  setTestEnv("AWS_CONTAINER_CREDENTIALS_FULL_URI", nullptr);
  setTestEnv("AWS_CONTAINER_AUTHORIZATION_TOKEN", nullptr);
  setTestEnv("AWS_EC2_METADATA_DISABLED", "false");
  setTestEnv("AWS_EC2_METADATA_SERVICE_ENDPOINT", (baseUrl + "/imds").c_str());
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "", "us-east-1", &credentials, &error);
    if (!ok) std::cerr << "imds error: " << error << "\n";
    CHECK(ok);
    CHECK_EQ(credentials.accessKeyId, std::string("AKIAEC2"));
    CHECK_EQ(credentials.secretAccessKey, std::string("ec2-secret"));
  }
  setTestEnv("AWS_EC2_METADATA_DISABLED", "true");
  setTestEnv("AWS_EC2_METADATA_SERVICE_ENDPOINT", nullptr);

  // 9. AWS CLI login cache.
  writeAwsFiles("[profile login]\nlogin_session = arn:aws:iam::1:user/me\n", "");
  const fs::path loginCache = temp / ".aws" / "login" / "cache";
  fs::create_directories(loginCache, ec);
  writeFile(loginCache / (sha256Hex("arn:aws:iam::1:user/me") + ".json"),
            "{\"accessToken\":{\"accessKeyId\":\"ASIALOGIN\",\"secretAccessKey\":\"s\","
            "\"sessionToken\":\"t\",\"expiresAt\":\"2099-01-01T00:00:00Z\"}}");
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "login", "us-east-1", &credentials, &error);
    if (!ok) std::cerr << "login cache error: " << error << "\n";
    CHECK(ok);
    CHECK_EQ(credentials.accessKeyId, std::string("ASIALOGIN"));
  }

  // 10. SSO cached token.
  writeAwsFiles(
      "[profile sso]\nsso_start_url = https://corp/start\nsso_region = us-east-1\n"
      "sso_account_id = 1\nsso_role_name = Dev\n",
      "");
  const fs::path ssoCache = temp / ".aws" / "sso" / "cache";
  fs::create_directories(ssoCache, ec);
  writeFile(ssoCache / "token.json",
            "{\"startUrl\":\"https://corp/start\",\"accessToken\":\"sso-access\","
            "\"expiresAt\":\"2099-01-01T00:00:00Z\"}");
  setTestEnv("AWS_ENDPOINT_URL_SSO", (baseUrl + "/sso").c_str());
  clearAwsCredentialCache();
  {
    AwsCredentials credentials;
    std::string error;
    const bool ok = resolveAwsCredentials({}, "sso", "us-east-1", &credentials, &error);
    if (!ok) std::cerr << "sso error: " << error << "\n";
    CHECK(ok);
    CHECK_EQ(credentials.accessKeyId, std::string("AKIASS O"));
  }

  // 11. Bedrock adapter end-to-end through profile + STS.
  writeAwsFiles(
      "[profile app]\nrole_arn = arn:aws:iam::123:role/app\nsource_profile = base\n"
      "region = eu-west-1\nexternal_id = ext 1\n",
      "[base]\naws_access_key_id = AKIABASE\naws_secret_access_key = base-secret\n");
  setTestEnv("AWS_PROFILE", nullptr);
  setTestEnv("AWS_ENDPOINT_URL_SSO", nullptr);
  clearAwsCredentialCache();
  {
    ProviderConfig provider;
    provider.id = "amazon-bedrock";
    provider.baseUrl = baseUrl + "/bedrock-profile";
    provider.api = "bedrock-converse-stream";
    provider.env["AWS_PROFILE"] = "app";
    Model model;
    model.id = "mock-model";
    model.provider = "amazon-bedrock";
    model.api = "bedrock-converse-stream";
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("profile hi"));
    request.messages.push_back(user);
    std::vector<RecordedEvent> events;
    StreamClient client;
    auto result = client.stream(provider, model, request, recordSink(events));
    if (!result.ok) std::cerr << "bedrock profile error: " << result.error << "\n";
    CHECK(result.ok);
    CHECK_EQ(result.message.stopReason, StopReason::Stop);
    CHECK_EQ(result.message.content.size(), static_cast<size_t>(1));
    if (result.message.content.size() == 1) {
      CHECK_EQ(result.message.content[0].text, std::string("profile ok"));
    }
  }

  restoreEnv();
  clearAwsCredentialCache();
  fs::remove_all(temp, ec);
}

void testBedrockErrorAndMissingCredentials(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "amazon-bedrock";
  provider.baseUrl = baseUrl + "/bedrock-error";
  provider.api = "bedrock-converse-stream";
  provider.apiKey = "test-key";
  Model model;
  model.id = "mock-model";
  model.provider = "amazon-bedrock";
  model.api = "bedrock-converse-stream";
  StreamRequest request;
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  StreamClient client;
  auto errorResult = client.stream(provider, model, request);
  CHECK(!errorResult.ok);
  CHECK(errorResult.error.find("HTTP 400") != std::string::npos);
  CHECK(errorResult.error.find("bad input") != std::string::npos);
  CHECK(errorResult.message.diagnostics.isArray() &&
        errorResult.message.diagnostics.asArray().size() == 1);
  if (errorResult.message.diagnostics.isArray() &&
      !errorResult.message.diagnostics.asArray().empty()) {
    const Json& diag = errorResult.message.diagnostics.asArray()[0];
    CHECK(diag.stringOr("type") == "bedrock_response_failure");
    CHECK(diag.find("details") && diag.find("details")->intOr("status", 0) == 400);
  }

  // Missing credentials: no bearer token and no AWS keys.
  setTestEnv("AWS_ACCESS_KEY_ID", nullptr);
  setTestEnv("AWS_SECRET_ACCESS_KEY", nullptr);
  setTestEnv("AWS_SESSION_TOKEN", nullptr);
  setTestEnv("AWS_BEARER_TOKEN_BEDROCK", nullptr);
  setTestEnv("AWS_BEDROCK_SKIP_AUTH", nullptr);
  ProviderConfig noAuthProvider = provider;
  noAuthProvider.apiKey.clear();
  noAuthProvider.baseUrl = baseUrl + "/bedrock";
  auto missing = client.stream(noAuthProvider, model, request);
  CHECK(!missing.ok);
  CHECK(missing.error.find("AWS credentials") != std::string::npos);
}


std::string httpGet(const std::string& url, int* statusOut = nullptr) {
  const size_t scheme = url.find("://");
  const std::string rest = url.substr(scheme + 3);
  const size_t slash = rest.find('/');
  const std::string hostPort = slash == std::string::npos ? rest : rest.substr(0, slash);
  const std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
  const size_t colon = hostPort.find(':');
  const std::string host = colon == std::string::npos ? hostPort : hostPort.substr(0, colon);
  const std::string port = colon == std::string::npos ? "80" : hostPort.substr(colon + 1);
  asio::io_context io;
  asio::ip::tcp::resolver resolver(io);
  asio::ip::tcp::socket socket(io);
  asio::connect(socket, resolver.resolve(host, port));
  const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " + hostPort +
                              "\r\nConnection: close\r\n\r\n";
  asio::write(socket, asio::buffer(request));
  std::string response;
  asio::error_code ec;
  char buffer[1024];
  while (true) {
    const size_t n = socket.read_some(asio::buffer(buffer), ec);
    if (ec) break;
    response.append(buffer, n);
  }
  if (statusOut) {
    const size_t space = response.find(' ');
    *statusOut = space == std::string::npos ? 0 : std::atoi(response.c_str() + space + 1);
  }
  return response;
}

void testOAuthHelpers() {
  const std::string encoded = base64UrlEncode(std::string("hello"));
  CHECK_EQ(encoded, std::string("aGVsbG8"));
  const std::string random = randomBase64Url(32);
  CHECK_EQ(random.size(), static_cast<size_t>(43));
  CHECK(random.find('+') == std::string::npos && random.find('/') == std::string::npos &&
        random.find('=') == std::string::npos);
  const PkcePair pkce = generatePkce();
  CHECK_EQ(pkce.verifier.size(), static_cast<size_t>(43));
  const auto digest = sha256(reinterpret_cast<const uint8_t*>(pkce.verifier.data()),
                             pkce.verifier.size());
  CHECK_EQ(pkce.challenge, base64UrlEncode(digest.data(), digest.size()));
  CHECK_EQ(formUrlEncode({{"a", "b c"}, {"x", "!*"}}), std::string("a=b+c&x=%21%2A"));

  Json raw = Json::object();
  raw.set("type", "oauth");
  raw.set("access", "a1");
  raw.set("refresh", "r1");
  raw.set("expires", static_cast<int64_t>(1000));
  raw.set("clientId", "cid");
  raw.set("nested", Json::object({{"k", Json("v")}}));
  std::string error;
  auto credential = Credential::fromJson(raw, &error);
  CHECK(credential.has_value());
  if (credential) {
    CHECK(credential->isOAuth());
    CHECK_EQ(credential->access, std::string("a1"));
    CHECK_EQ(credential->refresh, std::string("r1"));
    CHECK_EQ(credential->expires, static_cast<int64_t>(1000));
    CHECK(credential->isExpired(2000));
    CHECK(!credential->isExpired(500));
    CHECK(credential->isExpired(500, 600));
    Json round = credential->toJson();
    CHECK_EQ(round.stringOr("type"), std::string("oauth"));
    CHECK_EQ(round.stringOr("access"), std::string("a1"));
    CHECK_EQ(round.stringOr("clientId"), std::string("cid"));
    const Json* nested = round.find("nested");
    CHECK(nested && nested->isObject() && nested->stringOr("k") == "v");
  }
  Json apiRaw = Json::object();
  apiRaw.set("type", "api_key");
  apiRaw.set("key", "k1");
  apiRaw.set("env", Json::object({{"CLOUDFLARE_ACCOUNT_ID", Json("acc")}}));
  auto apiCredential = Credential::fromJson(apiRaw, &error);
  CHECK(apiCredential.has_value());
  if (apiCredential) {
    CHECK(apiCredential->isApiKey());
    CHECK_EQ(apiCredential->key, std::string("k1"));
    CHECK_EQ(apiCredential->env["CLOUDFLARE_ACCOUNT_ID"], std::string("acc"));
    Json round = apiCredential->toJson();
    const Json* env = round.find("env");
    CHECK(env && env->isObject() && env->stringOr("CLOUDFLARE_ACCOUNT_ID") == "acc");
  }
  auto bad = Credential::fromJson(Json::object(), &error);
  CHECK(!bad.has_value());
}

void testOAuthToken(const std::string& baseUrl) {
  const int64_t before = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
  OAuthTokenRequestOptions request;
  request.tokenUrl = baseUrl + "/oauth/token";
  request.expiryMarginMs = 180000;
  request.form = {
      {"grant_type", "authorization_code"},
      {"client_id", "test-client"},
      {"code", "good-code"},
      {"redirect_uri", "http://127.0.0.1:1455/callback"},
      {"code_verifier", "verifier-value"},
  };
  OAuthTokens tokens;
  std::string error;
  CHECK(requestOAuthToken(request, &tokens, &error));
  CHECK_EQ(tokens.access, std::string("access-1"));
  CHECK_EQ(tokens.refresh, std::string("refresh-1"));
  CHECK_EQ(tokens.raw.stringOr("scope"), std::string("read write"));
  CHECK(tokens.expiresAt >= before + 3600000 - 180000 - 50);
  CHECK(tokens.expiresAt <= before + 3600000 - 180000 + 5000);

  OAuthTokenRequestOptions badRequest = request;
  badRequest.tokenUrl = baseUrl + "/oauth/error-token";
  OAuthTokens badTokens;
  error.clear();
  CHECK(!requestOAuthToken(badRequest, &badTokens, &error));
  CHECK(error.find("invalid_grant") != std::string::npos);
  CHECK(error.find("bad code") != std::string::npos);

  OAuthTokens refreshed;
  error.clear();
  CHECK(refreshOAuthToken(baseUrl + "/oauth/refresh", "refresh-1", "test-client", "",
                          {{"extra", "yes"}}, 60000, &refreshed, &error));
  CHECK_EQ(refreshed.access, std::string("access-2"));
  CHECK_EQ(refreshed.refresh, std::string("refresh-2"));
  CHECK(error.empty());
}

void testOAuthCallback() {
  OAuthCallbackOptions options;
  options.providerName = "Mock";
  options.host = "127.0.0.1";
  options.port = 0;
  options.path = "/callback";
  options.state = "state-1";
  options.timeoutMs = 5000;
  OAuthCallbackServer server(options);
  std::string error;
  CHECK(server.start(&error));
  CHECK(server.redirectUri().rfind("http://127.0.0.1:", 0) == 0);
  CHECK(server.redirectUri().find("/callback") != std::string::npos);

  int status = 0;
  std::string response = httpGet(server.redirectUri() + "?code=nope&state=wrong", &status);
  CHECK_EQ(status, 400);
  response = httpGet(server.redirectUri() + "?code=abc123&state=state-1", &status);
  CHECK_EQ(status, 200);
  CHECK(response.find("Signed in to Mock") != std::string::npos);
  std::string code;
  CHECK(server.waitForCode(&code, &error));
  CHECK_EQ(code, std::string("abc123"));
  server.close();

  OAuthCallbackServer errorServer(options);
  CHECK(errorServer.start(&error));
  response = httpGet(errorServer.redirectUri() + "?error=access_denied&error_description=denied&state=state-1", &status);
  CHECK_EQ(status, 400);
  code.clear();
  error.clear();
  CHECK(!errorServer.waitForCode(&code, &error));
  CHECK(error.find("access_denied") != std::string::npos || error.find("denied") != std::string::npos);
  errorServer.close();

  OAuthCallbackOptions timeoutOptions = options;
  timeoutOptions.timeoutMs = 100;
  OAuthCallbackServer timeoutServer(timeoutOptions);
  CHECK(timeoutServer.start(&error));
  error.clear();
  CHECK(!timeoutServer.waitForCode(&code, &error));
  CHECK(error.find("timed out") != std::string::npos);
  timeoutServer.close();

  OAuthCallbackServer cancelServer(options);
  CHECK(cancelServer.start(&error));
  std::thread canceller([&]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    cancelServer.cancel();
  });
  error.clear();
  CHECK(!cancelServer.waitForCode(&code, &error));
  canceller.join();
  CHECK(error.find("cancelled") != std::string::npos);
  cancelServer.close();

  std::string parsed;
  CHECK(authorizationCodeFromRedirect("http://127.0.0.1:1455/callback?code=xyz&state=s",
                                      "Mock", "s", &parsed, &error));
  CHECK_EQ(parsed, std::string("xyz"));
  CHECK(!authorizationCodeFromRedirect("http://127.0.0.1:1455/callback?code=xyz&state=bad",
                                       "Mock", "s", &parsed, &error));
  CHECK(error.find("State mismatch") != std::string::npos);
}

void testDevicePoll() {
  int attempts = 0;
  OAuthDevicePollOptions options;
  options.intervalMs = 10;
  options.expiresInMs = 1000;
  std::string value;
  std::string error;
  CHECK(pollOAuthDeviceCode(
      [&]() {
        ++attempts;
        OAuthDevicePollResult result;
        if (attempts < 3) {
          result.status = OAuthDevicePollResult::Status::Pending;
        } else {
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = "done";
        }
        return result;
      },
      options, &value, &error));
  CHECK_EQ(value, std::string("done"));
  CHECK_EQ(attempts, 3);

  attempts = 0;
  error.clear();
  CHECK(!pollOAuthDeviceCode(
      [&]() {
        ++attempts;
        OAuthDevicePollResult result;
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = "denied";
        return result;
      },
      options, &value, &error));
  CHECK_EQ(error, std::string("denied"));

  OAuthDevicePollOptions timeoutOptions;
  timeoutOptions.intervalMs = 20;
  timeoutOptions.expiresInMs = 50;
  error.clear();
  CHECK(!pollOAuthDeviceCode(
      [&]() {
        OAuthDevicePollResult result;
        result.status = OAuthDevicePollResult::Status::Pending;
        return result;
      },
      timeoutOptions, &value, &error));
  CHECK(error.find("timed out") != std::string::npos);
}

void testAzureAuth(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "azure";
  provider.baseUrl = baseUrl + "/azure/openai/v1";
  provider.api = "openai-completions";
  provider.apiKey = "test-azure-key";
  provider.authScheme = "api-key";

  Model model;
  model.id = "deployment-1";
  model.provider = "azure";
  model.api = "openai-completions";

  StreamRequest request;
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "azure error: " << result.error << "\n";
    return;
  }
  CHECK_EQ(result.message.stopReason, StopReason::Stop);
  CHECK_EQ(result.message.content.size(), static_cast<size_t>(1));
  if (result.message.content.size() == 1) {
    CHECK_EQ(result.message.content[0].text, std::string("ok"));
  }
  CHECK_EQ(result.message.usage.totalTokens, static_cast<int64_t>(4));
}

void testAzureResponses(const std::string& baseUrl) {
  for (const auto& pair : std::vector<std::pair<std::string, std::string>>{
           {"https://r.cognitiveservices.azure.com", "https://r.cognitiveservices.azure.com/openai/v1"},
           {"https://r.ai.azure.com", "https://r.ai.azure.com/openai/v1"},
           {"https://r.openai.azure.com/", "https://r.openai.azure.com/openai/v1"},
           {"https://r.cognitiveservices.azure.com/openai", "https://r.cognitiveservices.azure.com/openai/v1"},
           {"https://r.cognitiveservices.azure.com/openai/v1", "https://r.cognitiveservices.azure.com/openai/v1"},
           {"https://r.services.ai.azure.com/openai/v1/responses", "https://r.services.ai.azure.com/openai/v1"},
           {"https://r.openai.azure.com/openai?api-version=2024-12-01", "https://r.openai.azure.com/openai/v1"},
           {"https://my-proxy.example.com/v1", "https://my-proxy.example.com/v1"},
           {"https://my-proxy.example.com/v1?custom=true", "https://my-proxy.example.com/v1?custom=true"},
       }) {
    CHECK_EQ(normalizeAzureBaseUrl(pair.first), pair.second);
  }
  bool invalidThrew = false;
  try {
    normalizeAzureBaseUrl("not-a-url");
  } catch (const std::exception& error) {
    invalidThrew = std::string(error.what()).find("Invalid Azure OpenAI base URL") != std::string::npos;
  }
  CHECK(invalidThrew);

  struct SavedEnv {
    std::string name;
    bool had = false;
    std::string value;
  };
  std::vector<SavedEnv> saved;
  const char* names[] = {"AZURE_OPENAI_BASE_URL", "AZURE_OPENAI_RESOURCE_NAME", "AZURE_OPENAI_API_KEY",
                         "AZURE_OPENAI_API_VERSION", "AZURE_OPENAI_DEPLOYMENT_NAME_MAP"};
  for (const char* name : names) {
    SavedEnv entry;
    entry.name = name;
    const char* value = std::getenv(name);
    entry.had = value != nullptr;
    if (value) entry.value = value;
    saved.push_back(entry);
  }
  auto restoreEnv = [&]() {
    for (const auto& entry : saved) {
      setTestEnv(entry.name.c_str(), entry.had ? entry.value.c_str() : nullptr);
    }
  };

  setTestEnv("AZURE_OPENAI_BASE_URL", (baseUrl + "/azure-responses/openai/v1").c_str());
  setTestEnv("AZURE_OPENAI_RESOURCE_NAME", nullptr);
  setTestEnv("AZURE_OPENAI_API_KEY", nullptr);
  setTestEnv("AZURE_OPENAI_API_VERSION", "2025-04-01-preview");
  setTestEnv("AZURE_OPENAI_DEPLOYMENT_NAME_MAP", "gpt-5-mini=mini-prod");

  ProviderConfig provider;
  provider.id = "azure";
  provider.api = "azure-openai-responses";
  provider.apiKey = "azure-key";

  Model model;
  model.id = "gpt-5-mini";
  model.provider = "azure";
  model.api = "azure-openai-responses";
  model.reasoning = true;
  model.maxTokens = 4096;
  model.cost.input = 2.0;
  model.cost.output = 8.0;

  {
    // Per-request Azure options take precedence over environment variables.
    ProviderConfig emptyProvider;
    StreamRequest options;
    options.azureBaseUrl = "https://option.openai.azure.com/";
    options.azureDeploymentName = "option-deployment";
    options.azureApiVersion = "2025-05-01";
    CHECK_EQ(resolveAzureBaseUrl(model, emptyProvider, &options),
             std::string("https://option.openai.azure.com/openai/v1"));
    CHECK_EQ(resolveAzureDeploymentName(model, emptyProvider, &options),
             std::string("option-deployment"));
    CHECK_EQ(resolveAzureApiVersion(emptyProvider, &options), std::string("2025-05-01"));
    options.azureBaseUrl.clear();
    options.azureResourceName = "option-resource";
    const char* savedBase = std::getenv("AZURE_OPENAI_BASE_URL");
    const std::string savedBaseValue = savedBase ? savedBase : "";
    setTestEnv("AZURE_OPENAI_BASE_URL", nullptr);
    CHECK_EQ(resolveAzureBaseUrl(model, emptyProvider, &options),
             std::string("https://option-resource.openai.azure.com/openai/v1"));
    setTestEnv("AZURE_OPENAI_BASE_URL", savedBase ? savedBaseValue.c_str() : nullptr);
  }

  StreamRequest request;
  request.systemPrompt = "Be brief";
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hello"));
  request.messages.push_back(user);
  request.sessionId = std::string(67, 'x');
  request.reasoningEffort = "high";
  ToolDefinition tool;
  tool.name = "read";
  tool.description = "Read a file";
  tool.parameters = Json::object();
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  CHECK(result.ok);
  if (!result.ok) std::cerr << "azure responses error: " << result.error << "\n";
  CHECK_EQ(result.message.stopReason, StopReason::Stop);
  CHECK_EQ(result.message.responseId, std::string("resp_azure"));
  CHECK_EQ(result.message.responseModel, std::string("gpt-5-mini-2025"));
  CHECK_EQ(result.message.content.size(), static_cast<size_t>(1));
  if (result.message.content.size() == 1) {
    CHECK_EQ(result.message.content[0].type, ContentType::Text);
    CHECK_EQ(result.message.content[0].text, std::string("Hello azure"));
  }
  CHECK_EQ(result.message.usage.input, static_cast<int64_t>(12));
  CHECK_EQ(result.message.usage.output, static_cast<int64_t>(3));
  CHECK_EQ(result.message.usage.totalTokens, static_cast<int64_t>(15));
  CHECK_NEAR(result.message.usage.cost.total, (12 * 2.0 + 3 * 8.0) / 1000000.0);

  // Query strings on non-Azure proxy base URLs are preserved when appending the endpoint.
  setTestEnv("AZURE_OPENAI_BASE_URL", "https://my-proxy.example.com/v1?custom=true");
  setTestEnv("AZURE_OPENAI_API_VERSION", "v1");
  CHECK_EQ(buildAzureResponsesUrl(model, provider),
           std::string("https://my-proxy.example.com/v1/responses?custom=true&api-version=v1"));

  // Resource name fallback and deployment/version defaults.
  setTestEnv("AZURE_OPENAI_BASE_URL", nullptr);
  setTestEnv("AZURE_OPENAI_RESOURCE_NAME", "my-resource");
  setTestEnv("AZURE_OPENAI_API_VERSION", nullptr);
  setTestEnv("AZURE_OPENAI_DEPLOYMENT_NAME_MAP", nullptr);
  CHECK_EQ(buildAzureResponsesUrl(model, provider),
           std::string("https://my-resource.openai.azure.com/openai/v1/responses?api-version=v1"));
  CHECK_EQ(resolveAzureDeploymentName(model), std::string("gpt-5-mini"));

  // Error formatting: JSON error object and plain-text body.
  setTestEnv("AZURE_OPENAI_BASE_URL", (baseUrl + "/azure-responses-error/openai/v1").c_str());
  setTestEnv("AZURE_OPENAI_RESOURCE_NAME", nullptr);
  setTestEnv("AZURE_OPENAI_DEPLOYMENT_NAME_MAP", nullptr);
  StreamRequest plainRequest;
  ChatMessage plainUser;
  plainUser.role = "user";
  plainUser.content.push_back(ContentBlock::makeText("hi"));
  plainRequest.messages.push_back(plainUser);
  auto errorResult = client.stream(provider, model, plainRequest);
  CHECK(!errorResult.ok);
  CHECK_EQ(errorResult.error, std::string("Azure OpenAI API error (400): {\"message\":\"Bad input\",\"code\":\"bad\"}"));

  setTestEnv("AZURE_OPENAI_BASE_URL", (baseUrl + "/azure-responses-plain/openai/v1").c_str());
  auto plainError = client.stream(provider, model, plainRequest);
  CHECK(!plainError.ok);
  CHECK_EQ(plainError.error, std::string("Azure OpenAI API error (502): 502 upstream down"));

  // Missing key and invalid/missing base URL.
  ProviderConfig noKey = provider;
  noKey.apiKey.clear();
  setTestEnv("AZURE_OPENAI_BASE_URL", (baseUrl + "/azure-responses/openai/v1").c_str());
  auto noKeyResult = client.stream(noKey, model, plainRequest);
  CHECK(!noKeyResult.ok);
  CHECK(noKeyResult.error.find("No API key for provider: azure") != std::string::npos);

  setTestEnv("AZURE_OPENAI_BASE_URL", "not-a-url");
  auto invalidResult = client.stream(provider, model, plainRequest);
  CHECK(!invalidResult.ok);
  CHECK(invalidResult.error.find("Invalid Azure OpenAI base URL") != std::string::npos);

  setTestEnv("AZURE_OPENAI_BASE_URL", nullptr);
  setTestEnv("AZURE_OPENAI_RESOURCE_NAME", nullptr);
  Model noBaseModel = model;
  noBaseModel.baseUrl.clear();
  ProviderConfig noBaseProvider = provider;
  noBaseProvider.baseUrl.clear();
  auto missingResult = client.stream(noBaseProvider, noBaseModel, plainRequest);
  CHECK(!missingResult.ok);
  CHECK(missingResult.error.find("Azure OpenAI base URL is required") != std::string::npos);

  restoreEnv();
}

void testAzureCompletions(const std::string& baseUrl) {
  CHECK(createProtocolAdapter("openai-completions") != nullptr);
  CHECK_EQ(normalizeAzureBaseUrl("https://my-resource.services.ai.azure.com"),
           std::string("https://my-resource.services.ai.azure.com/openai/v1"));

  ProviderConfig provider;
  provider.id = "azure";
  provider.api = "openai-completions";
  provider.apiKey = "azure-chat-key";
  provider.authScheme = "bearer";
  provider.env["AZURE_OPENAI_BASE_URL"] = baseUrl + "/azure-chat/v1";
  provider.env["AZURE_OPENAI_DEPLOYMENT_NAME_MAP"] = "deepseek-v4-pro=deepseek-prod";

  Model model;
  model.id = "deepseek-v4-pro";
  model.name = "DeepSeek V4 Pro";
  model.provider = "azure";
  model.api = "openai-completions";
  model.reasoning = true;
  model.maxTokens = 384000;
  Json raw = Json::object();
  Json compat = Json::object();
  compat.set("supportsStrictMode", true);
  compat.set("requiresReasoningContentOnAssistantMessages", true);
  compat.set("thinkingFormat", "openai");
  compat.set("supportsDeveloperRole", false);
  compat.set("supportsMidConvoSystemMessages", true);
  compat.set("supportsLongCacheRetention", false);
  raw.set("compat", std::move(compat));
  Json thinkingMap = Json::object();
  thinkingMap.set("minimal", Json());
  thinkingMap.set("low", "low");
  thinkingMap.set("medium", "medium");
  thinkingMap.set("high", "high");
  thinkingMap.set("xhigh", Json());
  thinkingMap.set("max", Json());
  raw.set("thinkingLevelMap", std::move(thinkingMap));
  model.raw = std::move(raw);

  StreamRequest request;
  request.systemPrompt = "sys";
  request.reasoningEffort = "high";
  request.maxTokens = 2048;
  ChatMessage user1;
  user1.role = "user";
  user1.content.push_back(ContentBlock::makeText("AZURE_HISTORY"));
  ChatMessage assistant;
  assistant.role = "assistant";
  assistant.content.push_back(ContentBlock::makeThinking("internal reasoning"));
  assistant.content.push_back(ContentBlock::makeText("answer"));
  ChatMessage midSystem;
  midSystem.role = "system";
  midSystem.content.push_back(ContentBlock::makeText("second"));
  ChatMessage user2;
  user2.role = "user";
  user2.content.push_back(ContentBlock::makeText("again"));
  request.messages = {user1, assistant, midSystem, user2};

  StreamClient client;
  std::vector<RecordedEvent> events;
  auto result = client.stream(provider, model, request, recordSink(events));
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "azure completions error: " << result.error << "\n";
  } else {
    CHECK_EQ(result.message.stopReason, StopReason::Stop);
    CHECK_EQ(result.message.content[0].text, std::string("azure chat ok"));
    CHECK_EQ(result.message.usage.input, static_cast<int64_t>(4));
    CHECK_EQ(result.message.usage.output, static_cast<int64_t>(2));
    CHECK_EQ(result.message.usage.totalTokens, static_cast<int64_t>(6));
    CHECK_EQ(result.message.model, std::string("deepseek-v4-pro"));
  }

  ProviderConfig noBase;
  noBase.id = "azure";
  noBase.api = "openai-completions";
  noBase.apiKey = "azure-chat-key";
  noBase.authScheme = "bearer";
  Model noBaseModel;
  noBaseModel.id = "deepseek-v4-pro";
  noBaseModel.provider = "azure";
  noBaseModel.api = "openai-completions";
  StreamRequest plain;
  ChatMessage plainUser;
  plainUser.role = "user";
  plainUser.content.push_back(ContentBlock::makeText("hi"));
  plain.messages.push_back(plainUser);
  auto missing = client.stream(noBase, noBaseModel, plain);
  CHECK(!missing.ok);
  CHECK(missing.error.find("Azure OpenAI base URL is required") != std::string::npos);
}

void testMistralConversations(const std::string& baseUrl) {
  CHECK(createProtocolAdapter("mistral-conversations") != nullptr);

  ProviderConfig provider;
  provider.id = "mistral";
  provider.baseUrl = baseUrl + "/mistral";
  provider.api = "mistral-conversations";
  provider.apiKey = "test-mistral-key";
  provider.headers.emplace_back("X-Custom", "value");

  Model model;
  model.id = "mistral-large-latest";
  model.provider = "mistral";
  model.api = "mistral-conversations";
  model.reasoning = true;
  model.maxTokens = 1000;
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;
  Json raw = Json::object();
  raw.set("input", Json::array({Json("text"), Json("image")}));
  Json thinkingMap = Json::object();
  thinkingMap.set("off", "none");
  thinkingMap.set("high", "high");
  thinkingMap.set("max", "max");
  raw.set("thinkingLevelMap", std::move(thinkingMap));
  model.raw = raw;

  StreamRequest request;
  request.systemPrompt = "Be precise";
  request.maxTokens = 123;
  request.temperature = 0.25;
  request.reasoningEffort = "high";
  request.sessionId = "session-1";
  {
    ChatMessage m;
    m.role = "user";
    m.content.push_back(ContentBlock::makeText("describe"));
    m.content.push_back(ContentBlock::makeImage("aGVsbG8=", "image/png"));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "assistant";
    m.content.push_back(ContentBlock::makeThinking("reason"));
    m.content.push_back(ContentBlock::makeText("answer"));
    m.content.push_back(ContentBlock::makeToolCall("abc123456", "lookup", Json::object({{"query", "pi"}})));
    request.messages.push_back(m);
  }
  {
    ChatMessage m;
    m.role = "toolResult";
    m.toolCallId = "abc123456";
    m.toolName = "lookup";
    m.content.push_back(ContentBlock::makeText("found"));
    m.content.push_back(ContentBlock::makeImage("aGVsbG8=", "image/png"));
    request.messages.push_back(m);
  }
  ToolDefinition tool;
  tool.name = "lookup";
  tool.description = "Look something up";
  tool.parameters = Json::object({
      {"type", "object"},
      {"properties", Json::object({{"query", Json::object({{"type", "string"}})}})},
      {"required", Json::array({Json("query")})},
  });
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "mistral error: " << result.error << "\n";
  } else {
    const std::string expectedSeq =
        "start,thinking_start,thinking_delta(reason),thinking_end,text_start,"
        "text_delta(Hello ),text_delta(mistral),text_end,toolcall_start,"
        "toolcall_delta({\"query\":),toolcall_delta(\"pi\"}),toolcall_end,done";
    CHECK_EQ(sequenceToString(events), expectedSeq);
    CHECK_EQ(result.message.api, std::string("mistral-conversations"));
    CHECK_EQ(result.message.stopReason, StopReason::ToolUse);
    CHECK(result.message.rawStopReason.has_value() && *result.message.rawStopReason == "tool_calls");
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "mistral-response-id");
    CHECK_EQ(result.message.content.size(), static_cast<size_t>(3));
    if (result.message.content.size() == 3) {
      CHECK_EQ(result.message.content[0].type, ContentType::Thinking);
      CHECK_EQ(result.message.content[0].text, std::string("reason"));
      CHECK_EQ(result.message.content[1].type, ContentType::Text);
      CHECK_EQ(result.message.content[1].text, std::string("Hello mistral"));
      CHECK_EQ(result.message.content[2].type, ContentType::ToolCall);
      CHECK_EQ(result.message.content[2].toolName, std::string("lookup"));
      CHECK_EQ(result.message.content[2].toolCallId, std::string("stream123"));
      CHECK_EQ(result.message.content[2].arguments.dump(), std::string("{\"query\":\"pi\"}"));
    }
    CHECK_EQ(result.message.usage.input, static_cast<int64_t>(7));
    CHECK_EQ(result.message.usage.output, static_cast<int64_t>(4));
    CHECK_EQ(result.message.usage.cacheRead, static_cast<int64_t>(3));
    CHECK_EQ(result.message.usage.cacheWrite, static_cast<int64_t>(0));
    CHECK_EQ(result.message.usage.totalTokens, static_cast<int64_t>(14));
    CHECK_NEAR(result.message.usage.cost.total,
               (7 * 2.0 + 4 * 8.0 + 3 * 0.5) / 1000000.0);
  }

  auto adapter = createProtocolAdapter("mistral-conversations");
  CHECK(adapter != nullptr);
  if (adapter) {
    // Reasoning models without a thinkingLevelMap use prompt_mode.
    ProviderConfig promptProvider = provider;
    promptProvider.headers.clear();
    Model magistral = model;
    magistral.id = "magistral-medium-latest";
    magistral.raw = Json::object();
    StreamRequest promptRequest;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hello"));
    promptRequest.messages.push_back(user);
    promptRequest.reasoningEffort = "medium";
    promptRequest.sessionId = "s1";
    setTestEnv("PI_CACHE_RETENTION", nullptr);
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, magistral, promptRequest);
      std::string parseError;
      Json body = Json::parse(prepared.body, &parseError);
      CHECK(parseError.empty());
      CHECK_EQ(body.stringOr("prompt_mode"), std::string("reasoning"));
      CHECK(body.find("reasoning_effort") == nullptr);
      CHECK_EQ(body.stringOr("prompt_cache_key"), std::string("s1"));
      CHECK(body.find("max_tokens") != nullptr);
      CHECK(body.find("max_tokens") == nullptr || body.intOr("max_tokens") == 1000);
      bool sawAffinity = false;
      for (const auto& header : prepared.headers) {
        if (header.first == "x-affinity" && header.second == "s1") sawAffinity = true;
      }
      CHECK(sawAffinity);
      Json messages = *body.find("messages");
      CHECK(messages.isArray() && messages.asArray().size() == 1);
      if (messages.isArray() && messages.asArray().size() == 1) {
        CHECK_EQ(messages.asArray()[0].stringOr("content"), std::string("hello"));
      }
    }
    promptRequest.reasoningEffort.clear();
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, magistral, promptRequest);
      Json body = Json::parse(prepared.body);
      CHECK(body.find("prompt_mode") == nullptr);
      CHECK(body.find("reasoning_effort") == nullptr);
    }
    // thinkingLevelMap maps to reasoning_effort, including off -> map["off"].
    StreamRequest mapRequest;
    mapRequest.messages.push_back(user);
    mapRequest.reasoningEffort.clear();
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, model, mapRequest);
      Json body = Json::parse(prepared.body);
      CHECK_EQ(body.stringOr("reasoning_effort"), std::string("none"));
      CHECK(body.find("prompt_mode") == nullptr);
    }
    mapRequest.reasoningEffort = "low";
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, model, mapRequest);
      Json body = Json::parse(prepared.body);
      CHECK_EQ(body.stringOr("reasoning_effort"), std::string("high"));
    }
    mapRequest.reasoningEffort = "max";
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, model, mapRequest);
      Json body = Json::parse(prepared.body);
      CHECK_EQ(body.stringOr("reasoning_effort"), std::string("max"));
    }
    // cache retention none disables prompt caching + affinity; explicit x-affinity wins.
    setTestEnv("PI_CACHE_RETENTION", "none");
    mapRequest.sessionId = "session-2";
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, model, mapRequest);
      Json body = Json::parse(prepared.body);
      CHECK(body.find("prompt_cache_key") == nullptr);
      for (const auto& header : prepared.headers) {
        CHECK(header.first != "x-affinity");
      }
    }
    setTestEnv("PI_CACHE_RETENTION", nullptr);
    ProviderConfig affinityProvider = promptProvider;
    affinityProvider.headers.emplace_back("x-affinity", "custom-affinity");
    {
      PreparedRequest prepared = adapter->buildRequest(affinityProvider, model, mapRequest);
      int affinityCount = 0;
      std::string affinityValue;
      for (const auto& header : prepared.headers) {
        if (header.first == "x-affinity") {
          ++affinityCount;
          affinityValue = header.second;
        }
      }
      CHECK_EQ(affinityCount, 1);
      CHECK_EQ(affinityValue, std::string("custom-affinity"));
      Json body = Json::parse(prepared.body);
      CHECK_EQ(body.stringOr("prompt_cache_key"), std::string("session-2"));
    }
    // Tool call IDs are normalized consistently for assistant calls and tool results.
    StreamRequest idRequest;
    ChatMessage idUser;
    idUser.role = "user";
    idUser.content.push_back(ContentBlock::makeText("hi"));
    idRequest.messages.push_back(idUser);
    {
      ChatMessage assistant;
      assistant.role = "assistant";
      assistant.content.push_back(
          ContentBlock::makeToolCall("toolu!bad/id", "lookup", Json::object({{"query", "x"}})));
      idRequest.messages.push_back(assistant);
      ChatMessage toolResult;
      toolResult.role = "toolResult";
      toolResult.toolCallId = "toolu!bad/id";
      toolResult.toolName = "lookup";
      toolResult.content.push_back(ContentBlock::makeText("ok"));
      idRequest.messages.push_back(toolResult);
    }
    {
      PreparedRequest prepared = adapter->buildRequest(promptProvider, magistral, idRequest);
      Json body = Json::parse(prepared.body);
      const Json* messages = body.find("messages");
      CHECK(messages && messages->isArray() && messages->asArray().size() == 3);
      if (messages && messages->isArray() && messages->asArray().size() == 3) {
        const Json& assistant = messages->asArray()[1];
        const Json& toolResult = messages->asArray()[2];
        const Json* calls = assistant.find("tool_calls");
        CHECK(calls && calls->isArray() && calls->asArray().size() == 1);
        if (calls && calls->isArray() && !calls->asArray().empty()) {
          const std::string normalized = calls->asArray()[0].stringOr("id");
          CHECK_EQ(normalized.size(), static_cast<size_t>(9));
          CHECK_EQ(toolResult.stringOr("tool_call_id"), normalized);
          for (char c : normalized) {
            CHECK(std::isalnum(static_cast<unsigned char>(c)) != 0);
          }
        }
      }
    }
  }

  // Provider error finish reason maps to Error and preserves rawStopReason.
  ProviderConfig errorProvider = provider;
  errorProvider.baseUrl = baseUrl + "/mistral-error";
  StreamRequest simpleRequest;
  ChatMessage simpleUser;
  simpleUser.role = "user";
  simpleUser.content.push_back(ContentBlock::makeText("hi"));
  simpleRequest.messages.push_back(simpleUser);
  auto errorResult = client.stream(errorProvider, model, simpleRequest);
  CHECK(!errorResult.ok);
  CHECK_EQ(errorResult.message.stopReason, StopReason::Error);
  CHECK(errorResult.message.rawStopReason.has_value() && *errorResult.message.rawStopReason == "error");
  CHECK(errorResult.error.find("Provider stopped with: error") != std::string::npos);

  // HTTP error formatting matches Mistral's "Mistral API error (status): body".
  ProviderConfig httpErrorProvider = provider;
  httpErrorProvider.baseUrl = baseUrl + "/mistral-http-error";
  auto httpError = client.stream(httpErrorProvider, model, simpleRequest);
  CHECK(!httpError.ok);
  CHECK_EQ(httpError.error, std::string("Mistral API error (422): bad tool schema"));

  // Missing API key.
  ProviderConfig noKey = provider;
  noKey.apiKey.clear();
  noKey.id = "mistral-mock";
  Model noKeyModel = model;
  noKeyModel.provider = "mistral-mock";
  auto noKeyResult = client.stream(noKey, noKeyModel, simpleRequest);
  CHECK(!noKeyResult.ok);
  CHECK(noKeyResult.error.find("No API key for provider: mistral-mock") != std::string::npos);
}

void testPiMessages(const std::string& baseUrl) {
  CHECK(createProtocolAdapter("pi-messages") != nullptr);

  ProviderConfig provider;
  provider.id = "radius";
  provider.baseUrl = baseUrl + "/pi-messages";
  provider.api = "pi-messages";
  provider.apiKey = "test-pi-messages-key";
  provider.headers.emplace_back("X-Custom", "value");

  Model model;
  model.id = "clef-chat";
  model.provider = "radius";
  model.api = "pi-messages";
  model.reasoning = true;
  model.maxTokens = 1000;

  StreamRequest request;
  request.systemPrompt = "Be precise";
  request.maxTokens = 256;
  request.temperature = 0.2;
  request.reasoningEffort = "high";
  request.sessionId = "session-pm";
  request.toolChoice = "lookup";
  {
    ChatMessage message;
    message.role = "user";
    message.timestamp = 111;
    message.content.push_back(ContentBlock::makeText("describe"));
    request.messages.push_back(message);
  }
  {
    ChatMessage message;
    message.role = "assistant";
    message.content.push_back(ContentBlock::makeThinking("reason"));
    message.content.push_back(ContentBlock::makeText("answer"));
    message.content.push_back(
        ContentBlock::makeToolCall("prev-call", "lookup", Json::object({{"query", "pi"}})));
    request.messages.push_back(message);
  }
  {
    ChatMessage message;
    message.role = "toolResult";
    message.toolCallId = "prev-call";
    message.toolName = "lookup";
    message.content.push_back(ContentBlock::makeText("found"));
    request.messages.push_back(message);
  }
  ToolDefinition tool;
  tool.name = "lookup";
  tool.description = "Look something up";
  tool.parameters = Json::object({
      {"type", "object"},
      {"properties", Json::object({{"query", Json::object({{"type", "string"}})}})},
      {"required", Json::array({Json("query")})},
  });
  request.tools.push_back(tool);

  std::vector<RecordedEvent> events;
  StreamClient client;
  auto result = client.stream(provider, model, request, recordSink(events));
  CHECK(result.ok);
  if (!result.ok) {
    std::cerr << "pi-messages error: " << result.error << "\n";
  } else {
    const std::string expectedSeq =
        "start,thinking_start,thinking_delta(think),thinking_end,text_start,"
        "text_delta(Hello ),text_delta(radius),text_end,toolcall_start,"
        "toolcall_delta({\"query\":),toolcall_delta(\"pi\"}),toolcall_end,done";
    CHECK_EQ(sequenceToString(events), expectedSeq);
    CHECK_EQ(result.message.api, std::string("pi-messages"));
    CHECK_EQ(result.message.stopReason, StopReason::ToolUse);
    CHECK(result.message.responseId.has_value() && *result.message.responseId == "resp-1");
    CHECK(result.message.responseModel.has_value() && *result.message.responseModel == "clef-chat-2026");
    CHECK_EQ(result.message.content.size(), static_cast<size_t>(3));
    if (result.message.content.size() == 3) {
      CHECK_EQ(result.message.content[0].type, ContentType::Thinking);
      CHECK_EQ(result.message.content[0].text, std::string("think"));
      CHECK_EQ(result.message.content[0].thinkingSignature, std::string("sig-1"));
      CHECK_EQ(result.message.content[1].type, ContentType::Text);
      CHECK_EQ(result.message.content[1].text, std::string("Hello radius"));
      CHECK_EQ(result.message.content[2].type, ContentType::ToolCall);
      CHECK_EQ(result.message.content[2].toolName, std::string("lookup"));
      CHECK_EQ(result.message.content[2].toolCallId, std::string("call-1"));
      CHECK_EQ(result.message.content[2].arguments.dump(), std::string("{\"query\":\"pi\"}"));
    }
    CHECK_EQ(result.message.usage.input, static_cast<int64_t>(11));
    CHECK_EQ(result.message.usage.output, static_cast<int64_t>(7));
    CHECK_EQ(result.message.usage.cacheRead, static_cast<int64_t>(2));
    CHECK_EQ(result.message.usage.cacheWrite, static_cast<int64_t>(1));
    CHECK_EQ(result.message.usage.totalTokens, static_cast<int64_t>(21));
    CHECK_NEAR(result.message.usage.cost.total, 0.0035);
    // The rewrite impact is kept as a redacted diagnostic.
    bool hasRewrite = false;
    if (result.message.diagnostics.isArray()) {
      for (const auto& diagnostic : result.message.diagnostics.asArray()) {
        if (diagnostic.stringOr("type") != "pi_messages_rewrite") continue;
        const Json* details = diagnostic.find("details");
        hasRewrite = details && details->isObject() && details->stringOr("policyId") == "p1" &&
                     details->intOr("tokenCountChange", 0) == -5;
      }
    }
    CHECK(hasRewrite);
  }

  // A terminal `error` event ends the stream with the provider's message.
  ProviderConfig errorProvider = provider;
  errorProvider.baseUrl = baseUrl + "/pi-messages-error";
  StreamRequest simpleRequest;
  ChatMessage simpleUser;
  simpleUser.role = "user";
  simpleUser.content.push_back(ContentBlock::makeText("hi"));
  simpleRequest.messages.push_back(simpleUser);
  auto errorResult = client.stream(errorProvider, model, simpleRequest);
  CHECK(!errorResult.ok);
  CHECK_EQ(errorResult.message.stopReason, StopReason::Error);
  CHECK(errorResult.error.find("boom") != std::string::npos);

  // HTTP errors keep the envelope's message and code.
  ProviderConfig httpErrorProvider = provider;
  httpErrorProvider.baseUrl = baseUrl + "/pi-messages-http-error";
  auto httpError = client.stream(httpErrorProvider, model, simpleRequest);
  CHECK(!httpError.ok);
  CHECK_EQ(httpError.error, std::string("HTTP 400: bad request body (invalid_request)"));

  // A stream without a terminal event is a provider error, as in pi.
  ProviderConfig noTerminalProvider = provider;
  noTerminalProvider.baseUrl = baseUrl + "/pi-messages-no-terminal";
  auto noTerminal = client.stream(noTerminalProvider, model, simpleRequest);
  CHECK(!noTerminal.ok);
  CHECK(noTerminal.error.find("stream ended without a terminal event") != std::string::npos);

  // debug=1 appends the query parameter and the mock validates its receipt.
  {
    ProviderConfig debugProvider = provider;
    debugProvider.baseUrl = baseUrl + "/pi-messages-debug";
    StreamRequest debugRequest = request;
    debugRequest.debug = true;
    auto debugResult = client.stream(debugProvider, model, debugRequest);
    CHECK(debugResult.ok);
    if (!debugResult.ok) std::cerr << "pi-messages debug error: " << debugResult.error << "\n";
  }

  // Request-level onPayload receives the assembled payload/model and replaces it.
  {
    ProviderConfig payloadProvider = provider;
    payloadProvider.baseUrl = baseUrl + "/pi-messages-payload";
    StreamRequest payloadRequest = simpleRequest;
    bool hookCalled = false;
    payloadRequest.onPayload = [&](const Json& payload, const Model& hookModel)
        -> std::optional<Json> {
      hookCalled = true;
      CHECK_EQ(hookModel.id, std::string("clef-chat"));
      CHECK_EQ(payload.stringOr("model"), std::string("clef-chat"));
      const Json* context = payload.find("context");
      CHECK(context && context->isObject());
      Json rewritten = payload;
      rewritten.set("rewritten", true);
      if (const Json* options = payload.find("options"); options && options->isObject()) {
        Json newOptions = *options;
        newOptions.set("payloadRewrite", "yes");
        rewritten.set("options", std::move(newOptions));
      }
      return rewritten;
    };
    auto payloadResult = client.stream(payloadProvider, model, payloadRequest);
    CHECK(hookCalled);
    CHECK(payloadResult.ok);
    if (!payloadResult.ok) std::cerr << "pi-messages payload error: " << payloadResult.error << "\n";
  }

  // Request shape: baseUrl resolution, debug query, and provider headers.
  auto adapter = createProtocolAdapter("pi-messages");
  CHECK(adapter != nullptr);
  if (adapter) {
    ProviderConfig plainProvider = provider;
    plainProvider.headers.clear();
    Model plainModel = model;
    plainModel.baseUrl = "https://radius.example.dev/v1/";
    plainProvider.headers.emplace_back("X-Custom", "value");
    PreparedRequest prepared = adapter->buildRequest(plainProvider, plainModel, simpleRequest);
    CHECK_EQ(prepared.url, std::string("https://radius.example.dev/v1/messages"));
    StreamRequest debugRequest = simpleRequest;
    debugRequest.debug = true;
    PreparedRequest debugPrepared = adapter->buildRequest(plainProvider, plainModel, debugRequest);
    CHECK_EQ(debugPrepared.url, std::string("https://radius.example.dev/v1/messages?debug=1"));
    Json body = Json::parse(prepared.body);
    const Json* context = body.find("context");
    CHECK(context && context->isObject());
    const Json* messages = context ? context->find("messages") : nullptr;
    CHECK(messages && messages->isArray() && messages->asArray().size() == 1);
    if (messages && messages->isArray() && !messages->asArray().empty()) {
      const Json& user = messages->asArray()[0];
      CHECK_EQ(user.stringOr("role"), std::string("user"));
      const Json* blocks = user.find("content");
      CHECK(blocks && blocks->isArray() && blocks->asArray().size() == 1);
      if (blocks && blocks->isArray() && !blocks->asArray().empty()) {
        CHECK_EQ(blocks->asArray()[0].stringOr("type"), std::string("text"));
        CHECK_EQ(blocks->asArray()[0].stringOr("text"), std::string("hi"));
      }
    }
  }
}

void testLlamaCpp(const std::string& baseUrl) {
  CHECK_EQ(normalizeLlamaServerUrl("http://127.0.0.1:9931/v1"), std::string("http://127.0.0.1:9931"));
  CHECK_EQ(normalizeLlamaServerUrl("http://127.0.0.1:9931/v1/"), std::string("http://127.0.0.1:9931"));
  CHECK_EQ(normalizeLlamaServerUrl("https://example.com/base/?q=1#frag"), std::string("https://example.com/base"));
  CHECK_EQ(normalizeLlamaServerUrl("http://[::1]:8080/v1"), std::string("http://[::1]:8080"));
  bool threw = false;
  try {
    normalizeLlamaServerUrl("ftp://example.com");
  } catch (const std::exception&) {
    threw = true;
  }
  CHECK(threw);

  const std::string llamaBase = baseUrl + "/llama";
  LlamaCatalog catalog;
  std::string error;
  CHECK(fetchLlamaCatalog(llamaBase + "/v1", "llama-key", &catalog, &error, 3000));
  CHECK_EQ(catalog.models.size(), static_cast<size_t>(5));
  CHECK(error.empty());

  std::string buildError;
  ProviderConfig provider = buildLlamaProvider(llamaBase, "llama-key", catalog, &buildError, 3000);
  CHECK(buildError.empty());
  CHECK_EQ(provider.id, std::string("llama.cpp"));
  CHECK_EQ(provider.baseUrl, std::string(llamaBase + "/v1"));
  CHECK_EQ(provider.models.size(), static_cast<size_t>(2));
  if (provider.models.size() == 2) {
    CHECK_EQ(provider.models[0].id, std::string("qwen-effort"));
    CHECK_EQ(provider.models[0].contextWindow, static_cast<int64_t>(8192));
    CHECK_EQ(provider.models[0].maxTokens, static_cast<int64_t>(8192));
    CHECK(provider.models[0].reasoning);
    CHECK_EQ(provider.models[1].id, std::string("qwen-simple"));
    CHECK_EQ(provider.models[1].contextWindow, static_cast<int64_t>(128000));
    CHECK(provider.models[1].reasoning);

    const Json* compat0 = provider.models[0].raw.find("compat");
    CHECK(compat0 != nullptr && compat0->stringOr("thinkingFormat") == "chat-template");
    CHECK_EQ(modelCompatString(provider.models[0], "maxTokensField", ""), std::string("max_tokens"));
    CHECK(modelCompatBool(provider.models[0], "supportsReasoningEffort", true) == false);
    const Json* map0 = provider.models[0].raw.find("thinkingLevelMap");
    CHECK(map0 != nullptr && map0->stringOr("off") == "none" && map0->stringOr("low") == "low" &&
          map0->stringOr("medium") == "medium" && map0->stringOr("high") == "high");
    if (map0) {
      const Json* minimal = map0->find("minimal");
      const Json* xhigh = map0->find("xhigh");
      CHECK(minimal != nullptr && minimal->isNull());
      CHECK(xhigh != nullptr && xhigh->isNull());
    }
    const Json* compat1 = provider.models[1].raw.find("compat");
    CHECK(compat1 != nullptr && compat1->stringOr("thinkingFormat") == "qwen-chat-template");

    auto adapter = createProtocolAdapter("openai-completions");
    CHECK(adapter != nullptr);
    if (adapter) {
      StreamRequest request;
      ChatMessage msg;
      msg.role = "user";
      msg.content.push_back(ContentBlock::makeText("hi"));
      request.messages.push_back(msg);

      request.reasoningEffort = "high";
      PreparedRequest prepared = adapter->buildRequest(provider, provider.models[0], request);
      std::string parseError;
      Json body = Json::parse(prepared.body, &parseError);
      CHECK(parseError.empty());
      const Json* kwargs = body.find("chat_template_kwargs");
      CHECK(kwargs != nullptr && kwargs->boolOr("enable_thinking", false) &&
            kwargs->stringOr("reasoning_effort") == "high");
      CHECK(body.find("reasoning_effort") == nullptr);
      CHECK(body.find("store") == nullptr);
      CHECK_EQ(body.intOr("max_tokens", 0), static_cast<int64_t>(8192));
      CHECK(body.find("max_completion_tokens") == nullptr);

      request.reasoningEffort = "";
      prepared = adapter->buildRequest(provider, provider.models[0], request);
      body = Json::parse(prepared.body, &parseError);
      kwargs = body.find("chat_template_kwargs");
      CHECK(kwargs != nullptr && !kwargs->boolOr("enable_thinking", true) &&
            kwargs->stringOr("reasoning_effort") == "none");

      request.reasoningEffort = "high";
      prepared = adapter->buildRequest(provider, provider.models[1], request);
      body = Json::parse(prepared.body, &parseError);
      kwargs = body.find("chat_template_kwargs");
      CHECK(kwargs != nullptr && kwargs->boolOr("enable_thinking", false) &&
            kwargs->boolOr("preserve_thinking", false));
      CHECK(kwargs->find("reasoning_effort") == nullptr);

      request.reasoningEffort = "";
      prepared = adapter->buildRequest(provider, provider.models[1], request);
      body = Json::parse(prepared.body, &parseError);
      kwargs = body.find("chat_template_kwargs");
      CHECK(kwargs != nullptr && !kwargs->boolOr("enable_thinking", true) &&
            kwargs->boolOr("preserve_thinking", false));
    }
  }

  LlamaCatalog autoloadCatalog;
  error.clear();
  CHECK(fetchLlamaCatalog(baseUrl + "/llama-autoload", "llama-key", &autoloadCatalog, &error, 3000));
  buildError.clear();
  ProviderConfig autoloadProvider =
      buildLlamaProvider(baseUrl + "/llama-autoload", "llama-key", autoloadCatalog, &buildError, 3000);
  CHECK(buildError.empty());
  CHECK_EQ(autoloadProvider.models.size(), static_cast<size_t>(1));
  if (!autoloadProvider.models.empty()) {
    CHECK_EQ(autoloadProvider.models[0].id, std::string("qwen-unloaded"));
    CHECK_EQ(autoloadProvider.models[0].contextWindow, static_cast<int64_t>(32768));
  }

  LlamaCatalog badCatalog;
  error.clear();
  CHECK(!fetchLlamaCatalog(baseUrl + "/llama-bad", "llama-key", &badCatalog, &error, 3000));
  CHECK_EQ(error, std::string("Server is not running in llama.cpp router mode"));
}

void testHttpError(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "error-provider";
  provider.baseUrl = baseUrl + "/error";
  provider.api = "openai-completions";
  provider.apiKey = "error-key";

  Model model;
  model.id = "m";
  model.provider = "error-provider";
  model.api = "openai-completions";

  StreamRequest request;
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  StreamClient client;
  auto result = client.stream(provider, model, request);
  CHECK(!result.ok);
  CHECK_EQ(result.message.stopReason, StopReason::Error);
  CHECK(result.error.find("HTTP 401") != std::string::npos);
  CHECK(result.error.find("invalid api key") != std::string::npos);

  auto adapter = createProtocolAdapter("openai-completions");
  CHECK(adapter != nullptr);
  if (adapter) {
    HttpResult cloudflare;
    cloudflare.status = 400;
    cloudflare.body =
        R"({"success":false,"errors":[{"code":1000,"message":"No such model"}]})";
    const std::string cloudflareError = adapter->formatHttpError(cloudflare);
    CHECK(cloudflareError.find("HTTP 400: No such model") != std::string::npos);

    HttpResult huge;
    huge.status = 500;
    huge.body = std::string(5000, 'x');
    const std::string hugeError = adapter->formatHttpError(huge);
    CHECK(hugeError.find("... [truncated 1000 chars]") != std::string::npos);

    HttpResult errorString;
    errorString.status = 401;
    errorString.body = R"({"error":"token expired"})";
    CHECK(adapter->formatHttpError(errorString).find("token expired") != std::string::npos);

    HttpResult messageField;
    messageField.status = 502;
    messageField.body = R"({"Message":"upstream unavailable"})";
    CHECK(adapter->formatHttpError(messageField).find("upstream unavailable") != std::string::npos);
  }
}

void testSinkCancellation(const std::string& baseUrl) {
  ProviderConfig provider;
  provider.id = "azure";
  provider.baseUrl = baseUrl + "/azure/openai/v1";
  provider.api = "openai-completions";
  provider.apiKey = "test-azure-key";
  provider.authScheme = "api-key";

  Model model;
  model.id = "deployment-1";
  model.provider = "azure";
  model.api = "openai-completions";

  StreamRequest request;
  ChatMessage user;
  user.role = "user";
  user.content.push_back(ContentBlock::makeText("hi"));
  request.messages.push_back(user);

  StreamClient client;
  auto result = client.stream(provider, model, request, [](const StreamEvent& event) {
    if (event.type == StreamEvent::Type::TextDelta) {
      throw StreamClient::CancelException{};
    }
  });
  CHECK(!result.ok);
  CHECK(!result.error.empty());
}


void testCloudflare() {
  auto headerValue = [](const PreparedRequest& request, const std::string& lowerName) {
    for (const auto& header : request.headers) {
      std::string name = header.first;
      for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (name == lowerName) return header.second;
    }
    return std::string();
  };
  auto hasHeader = [&](const PreparedRequest& request, const std::string& lowerName) {
    for (const auto& header : request.headers) {
      std::string name = header.first;
      for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (name == lowerName) return true;
    }
    return false;
  };

  ProviderConfig provider;
  provider.id = "cloudflare-ai-gateway";
  provider.apiKey = "cf-key";
  provider.env["CLOUDFLARE_ACCOUNT_ID"] = "acct-1";
  provider.env["CLOUDFLARE_GATEWAY_ID"] = "gw-1";
  provider.headers.emplace_back("cf-aig-authorization", "Bearer cf-key");
  provider.suppressedHeaders = {"authorization", "x-api-key"};

  // URL placeholder materialization / preservation.
  CHECK_EQ(resolveCloudflareBaseUrl(kCloudflareWorkersAiBaseUrl, provider),
           std::string("https://api.cloudflare.com/client/v4/accounts/acct-1/ai/v1"));
  ProviderConfig noEnv;
  CHECK_EQ(resolveCloudflareBaseUrl(kCloudflareWorkersAiBaseUrl, noEnv),
           std::string(kCloudflareWorkersAiBaseUrl));

  // AI Gateway + OpenAI Responses.
  {
    provider.baseUrl = kCloudflareAiGatewayOpenAiBaseUrl;
    provider.api = "openai-responses";
    Model model;
    model.id = "gpt-5";
    model.provider = provider.id;
    model.api = "openai-responses";
    StreamRequest request;
    request.sessionId = "sess-1";
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    auto adapter = createProtocolAdapter("openai-responses");
    PreparedRequest prepared = adapter->buildRequest(provider, model, request);
    CHECK_EQ(prepared.url,
             std::string("https://gateway.ai.cloudflare.com/v1/acct-1/gw-1/openai/responses"));
    CHECK_EQ(headerValue(prepared, "cf-aig-authorization"), std::string("Bearer cf-key"));
    CHECK(!hasHeader(prepared, "authorization"));
    CHECK_EQ(headerValue(prepared, "session-id"), std::string("sess-1"));
    CHECK_EQ(headerValue(prepared, "x-client-request-id"), std::string("sess-1"));
  }

  // AI Gateway + Anthropic Messages.
  {
    provider.baseUrl = kCloudflareAiGatewayAnthropicBaseUrl;
    provider.api = "anthropic-messages";
    Model model;
    model.id = "claude-sonnet-4-5";
    model.provider = provider.id;
    model.api = "anthropic-messages";
    Json compat = Json::object();
    compat.set("sendSessionAffinityHeaders", true);
    Json raw = Json::object();
    raw.set("compat", std::move(compat));
    model.raw = std::move(raw);
    StreamRequest request;
    request.sessionId = "sess-a";
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    auto adapter = createProtocolAdapter("anthropic-messages");
    PreparedRequest prepared = adapter->buildRequest(provider, model, request);
    CHECK_EQ(prepared.url,
             std::string("https://gateway.ai.cloudflare.com/v1/acct-1/gw-1/anthropic/v1/messages"));
    CHECK_EQ(headerValue(prepared, "cf-aig-authorization"), std::string("Bearer cf-key"));
    CHECK(!hasHeader(prepared, "x-api-key"));
    CHECK(!hasHeader(prepared, "authorization"));
    CHECK_EQ(headerValue(prepared, "x-session-affinity"), std::string("sess-a"));
  }

  // AI Gateway + OpenAI Completions (reasoning effort disabled, max_tokens, affinity).
  {
    provider.baseUrl = kCloudflareAiGatewayCompatBaseUrl;
    provider.api = "openai-completions";
    Model model;
    model.id = "workers-ai/@cf/zai-org/glm-5.3";
    model.provider = provider.id;
    model.api = "openai-completions";
    model.reasoning = true;
    model.maxTokens = 100;
    Json compat = Json::object();
    compat.set("supportsReasoningEffort", false);
    compat.set("supportsDeveloperRole", false);
    compat.set("maxTokensField", "max_tokens");
    compat.set("sendSessionAffinityHeaders", true);
    Json raw = Json::object();
    raw.set("compat", std::move(compat));
    model.raw = std::move(raw);
    StreamRequest request;
    request.systemPrompt = "sys";
    request.sessionId = "sess-c";
    request.reasoningEffort = "high";
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    auto adapter = createProtocolAdapter("openai-completions");
    PreparedRequest prepared = adapter->buildRequest(provider, model, request);
    CHECK_EQ(prepared.url,
             std::string("https://gateway.ai.cloudflare.com/v1/acct-1/gw-1/compat/chat/completions"));
    CHECK_EQ(headerValue(prepared, "cf-aig-authorization"), std::string("Bearer cf-key"));
    CHECK(!hasHeader(prepared, "authorization"));
    CHECK_EQ(headerValue(prepared, "session_id"), std::string("sess-c"));
    CHECK_EQ(headerValue(prepared, "x-client-request-id"), std::string("sess-c"));
    CHECK_EQ(headerValue(prepared, "x-session-affinity"), std::string("sess-c"));
    std::string parseError;
    Json body = Json::parse(prepared.body, &parseError);
    CHECK(parseError.empty());
    CHECK(!body.has("reasoning_effort"));
    CHECK(body.has("max_tokens"));
    CHECK(!body.has("max_completion_tokens"));
    CHECK_EQ(body.intOr("max_tokens", 0), static_cast<int64_t>(100));
    const Json* messages = body.find("messages");
    CHECK(messages && messages->isArray() && !messages->asArray().empty());
    if (messages && messages->isArray() && !messages->asArray().empty()) {
      CHECK_EQ(messages->asArray().front().stringOr("role"), std::string("system"));
    }
  }

  // Workers AI: Bearer auth, non-null assistant tool-call content, affinity.
  {
    ProviderConfig workers;
    workers.id = "cloudflare-workers-ai";
    workers.apiKey = "cf-workers";
    workers.baseUrl = kCloudflareWorkersAiBaseUrl;
    workers.api = "openai-completions";
    workers.env["CLOUDFLARE_ACCOUNT_ID"] = "acct-2";
    Model model;
    model.id = "@cf/zai-org/glm-5.3";
    model.provider = workers.id;
    model.api = "openai-completions";
    model.reasoning = true;
    model.maxTokens = 200;
    Json compat = Json::object();
    compat.set("supportsDeveloperRole", false);
    compat.set("requiresNonNullAssistantContent", true);
    compat.set("sendSessionAffinityHeaders", true);
    Json raw = Json::object();
    raw.set("compat", std::move(compat));
    model.raw = std::move(raw);
    StreamRequest request;
    request.sessionId = "sess-w";
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content.push_back(ContentBlock::makeToolCall("call_1", "read", Json::object()));
    request.messages.push_back(assistant);
    ChatMessage tool;
    tool.role = "toolResult";
    tool.toolCallId = "call_1";
    tool.content.push_back(ContentBlock::makeText("ok"));
    request.messages.push_back(tool);
    auto adapter = createProtocolAdapter("openai-completions");
    PreparedRequest prepared = adapter->buildRequest(workers, model, request);
    CHECK_EQ(prepared.url,
             std::string("https://api.cloudflare.com/client/v4/accounts/acct-2/ai/v1/chat/completions"));
    CHECK_EQ(headerValue(prepared, "authorization"), std::string("Bearer cf-workers"));
    CHECK(!hasHeader(prepared, "cf-aig-authorization"));
    CHECK_EQ(headerValue(prepared, "x-session-affinity"), std::string("sess-w"));
    std::string parseError;
    Json body = Json::parse(prepared.body, &parseError);
    CHECK(parseError.empty());
    const Json* messages = body.find("messages");
    CHECK(messages && messages->isArray());
    if (messages && messages->isArray()) {
      bool foundAssistantEmpty = false;
      for (const auto& message : messages->asArray()) {
        if (message.stringOr("role") == "assistant" && message.has("tool_calls")) {
          const Json* content = message.find("content");
          foundAssistantEmpty = content && content->isString() && content->asString().empty();
        }
      }
      CHECK(foundAssistantEmpty);
    }
  }
}

void testImageGeneration(const std::string& baseUrl) {
  // openrouter-chat-images: chat completions with modalities + image config.
  {
    Model model;
    model.type = "image";
    model.id = "google/gemini-2.5-flash-image";
    model.name = model.id;
    model.api = "openrouter-chat-images";
    model.provider = "openrouter";
    model.baseUrl = baseUrl + "/or-chat";
    model.input = {"text", "image"};
    model.output = {"image", "text"};
    ImagesOptions options;
    options.apiKey = "or-key";
    options.aspectRatio = "16:9";
    options.size = "2K";
    std::vector<ContentBlock> input = {ContentBlock::makeText("draw a circle"),
                                       ContentBlock::makeImage("aW5wdXQ=", "image/png")};
    AssistantImages result = generateImages(model, input, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    CHECK(!result.errorMessage.has_value());
    CHECK_EQ(result.responseId.value_or(""), std::string("or-img-1"));
    CHECK_EQ(result.output.size(), static_cast<size_t>(2));
    if (result.output.size() == 2) {
      CHECK(result.output[0].type == ContentType::Text);
      CHECK_EQ(result.output[0].text, std::string("Here it is"));
      CHECK(result.output[1].type == ContentType::Image);
      CHECK_EQ(result.output[1].imageData, std::string("aGVsbG8="));
      CHECK_EQ(result.output[1].mimeType, std::string("image/png"));
    }
    CHECK(result.usage.has_value());
    if (result.usage) {
      CHECK_EQ(result.usage->input, static_cast<int64_t>(16));
      CHECK_EQ(result.usage->output, static_cast<int64_t>(10));
      CHECK_EQ(result.usage->cacheRead, static_cast<int64_t>(4));
      CHECK_EQ(result.usage->totalTokens, static_cast<int64_t>(30));
      CHECK_EQ(result.usage->reasoning.value_or(-1), static_cast<int64_t>(2));
      CHECK_EQ(result.usage->imageOutput.value_or(-1), static_cast<int64_t>(7));
      CHECK_NEAR(result.usage->cost.total, 0.0123);
      CHECK(result.usage->cost.totalFromProvider);
    }
    Json json = assistantImagesToJson(result);
    CHECK_EQ(json.stringOr("stopReason"), std::string("stop"));
    CHECK_EQ(json.stringOr("responseId"), std::string("or-img-1"));
    const Json* output = json.find("output");
    CHECK(output && output->isArray() && output->asArray().size() == 2);
  }

  // openrouter-images: /images with prompt/input_references.
  {
    Model model;
    model.type = "image";
    model.id = "flux-pro";
    model.api = "openrouter-images";
    model.provider = "openrouter";
    model.baseUrl = baseUrl + "/or-img";
    model.input = {"text", "image"};
    model.output = {"image"};
    ImagesOptions options;
    options.apiKey = "or-key";
    options.aspectRatio = "16:9";
    options.size = "2K";
    std::vector<ContentBlock> input = {ContentBlock::makeText("A mountain lake at dawn."),
                                       ContentBlock::makeImage("aW5wdXQ=", "image/jpeg")};
    AssistantImages result = generateImages(model, input, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    CHECK_EQ(result.output.size(), static_cast<size_t>(1));
    if (!result.output.empty()) {
      CHECK(result.output[0].type == ContentType::Image);
      CHECK_EQ(result.output[0].imageData, std::string("aGVsbG8="));
      CHECK_EQ(result.output[0].mimeType, std::string("image/png"));
    }
    CHECK(result.usage.has_value());
    if (result.usage) {
      CHECK_EQ(result.usage->input, static_cast<int64_t>(5));
      CHECK_NEAR(result.usage->cost.total, 0.005);
      CHECK(result.usage->cost.totalFromProvider);
    }
    // Missing text prompt fails before dispatch.
    std::vector<ContentBlock> noText = {ContentBlock::makeImage("aW5wdXQ=", "image/png")};
    AssistantImages bad = generateImages(model, noText, options);
    CHECK_EQ(toString(bad.stopReason), std::string("error"));
    CHECK(bad.errorMessage && bad.errorMessage->find("requires a text prompt") != std::string::npos);
  }

  // pi-image canonical protocol.
  {
    Model model;
    model.type = "image";
    model.id = "gateway-image";
    model.api = "pi-image";
    model.provider = "gateway";
    model.baseUrl = baseUrl + "/pi-image";
    model.input = {"text", "image"};
    model.output = {"image", "text"};
    ImagesOptions options;
    options.apiKey = "pi-image-key";
    options.aspectRatio = "1:1";
    options.size = "1K";
    options.sessionId = "s1";
    options.metadata = Json::object({{"trace", "x"}});
    std::vector<ContentBlock> input = {ContentBlock::makeText("make blue"),
                                       ContentBlock::makeImage("aW5wdXQ=", "image/png")};
    AssistantImages result = generateImages(model, input, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    CHECK_EQ(result.responseId.value_or(""), std::string("pi-img-1"));
    CHECK_EQ(result.output.size(), static_cast<size_t>(2));
    if (result.output.size() == 2) {
      CHECK_EQ(result.output[0].text, std::string("caption"));
      CHECK(result.output[1].type == ContentType::Image);
      CHECK_EQ(result.output[1].mimeType, std::string("image/png"));
    }
    CHECK(result.usage.has_value());
    if (result.usage) {
      CHECK_EQ(result.usage->input, static_cast<int64_t>(10));
      CHECK_EQ(result.usage->output, static_cast<int64_t>(20));
      CHECK_EQ(result.usage->totalTokens, static_cast<int64_t>(30));
      CHECK_NEAR(result.usage->cost.total, 0.25);
      CHECK(result.usage->cost.totalFromProvider);
    }
    // Image input on a text-only model fails client-side.
    Model textOnly = model;
    textOnly.input = {"text"};
    AssistantImages unsupported = generateImages(textOnly, input, options);
    CHECK_EQ(toString(unsupported.stopReason), std::string("error"));
    CHECK(unsupported.errorMessage &&
          unsupported.errorMessage->find("does not support image input") != std::string::npos);
    // HTTP error body becomes readable error.
    Model errorModel = model;
    errorModel.id = "pi-img";
    errorModel.baseUrl = baseUrl + "/pi-image-error";
    AssistantImages failed = generateImages(errorModel, {ContentBlock::makeText("x")}, options);
    CHECK_EQ(toString(failed.stopReason), std::string("error"));
    CHECK(failed.errorMessage && failed.errorMessage->find("bad prompt") != std::string::npos);
    CHECK(failed.errorMessage && failed.errorMessage->find("HTTP 400") != std::string::npos);
    // Wrong model type / unknown api.
    Model chat = model;
    chat.type = "chat";
    AssistantImages wrongType = generateImages(chat, input, options);
    CHECK(wrongType.errorMessage && wrongType.errorMessage->find("not an image model") != std::string::npos);
    Model unknown = model;
    unknown.baseUrl = baseUrl + "/pi-image";
    unknown.api = "nope-images";
    AssistantImages noApi = generateImages(unknown, input, options);
    CHECK(noApi.errorMessage && noApi.errorMessage->find("No API provider registered") != std::string::npos);
  }
}

ClassifierContext makeClassifierContext(bool withImages) {
  ClassifierContext context;
  context.state = Json::object({{"message", "great"}});
  if (withImages) context.images.push_back(ContentBlock::makeImage("aW1n", "image/png"));
  context.questions.emplace_back(
      "cat", ClassifierQuestion::makeChoice("Classify the message.",
                                             {{"approval", "yes"}, {"correction", ""}}));
  context.questions.emplace_back("sat", ClassifierQuestion::makeScore("Rate satisfaction.", {"bad", "mid", "good"}));
  context.questions.emplace_back("ok", ClassifierQuestion::makeBool("approved?", "approved", "not approved"));
  return context;
}

const ClassifierAnswer* findAnswer(const ClassifierResult& result, const std::string& id) {
  for (const auto& entry : result.answers) {
    if (entry.first == id) return &entry.second;
  }
  return nullptr;
}

void testClassification(const std::string& baseUrl) {
  // pi-decision canonical protocol.
  {
    Model model;
    model.type = "classifier";
    model.id = "gateway-decision";
    model.api = "pi-decision";
    model.provider = "gateway";
    model.baseUrl = baseUrl + "/pi-decision";
    model.input = {"text", "image"};
    ClassifierOptions options;
    options.apiKey = "pi-decision-key";
    options.sessionId = "sess-d";
    ClassifierContext context = makeClassifierContext(true);
    ClassifierResult result = classify(model, context, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    CHECK(!result.errorMessage.has_value());
    CHECK_EQ(result.responseId.value_or(""), std::string("pd-1"));
    const ClassifierAnswer* cat = findAnswer(result, "cat");
    const ClassifierAnswer* sat = findAnswer(result, "sat");
    const ClassifierAnswer* ok = findAnswer(result, "ok");
    CHECK(cat && sat && ok);
    if (cat && sat && ok) {
      CHECK(cat->type == ClassifierAnswer::Type::Choice);
      CHECK_EQ(cat->choice, std::string("approval"));
      CHECK_NEAR(cat->confidence.value_or(0.0), 0.6);
      CHECK_EQ(cat->probabilities.size(), static_cast<size_t>(2));
      if (cat->probabilities.size() == 2) {
        CHECK_NEAR(cat->probabilities[0].second, 0.8);
        CHECK_NEAR(cat->probabilities[1].second, 0.2);
      }
      CHECK(sat->type == ClassifierAnswer::Type::Score);
      CHECK_NEAR(sat->score, 1.5);
      CHECK_NEAR(sat->confidence.value_or(0.0), 0.7);
      CHECK(ok->type == ClassifierAnswer::Type::Bool);
      CHECK_NEAR(ok->probability, 0.9);
    }
    CHECK(result.usage.has_value());
    if (result.usage) {
      CHECK_EQ(result.usage->input, static_cast<int64_t>(11));
      CHECK_EQ(result.usage->output, static_cast<int64_t>(3));
      CHECK_EQ(result.usage->cacheRead, static_cast<int64_t>(1));
      CHECK_EQ(result.usage->totalTokens, static_cast<int64_t>(15));
    }
    Json json = result.toJson();
    CHECK_EQ(json.stringOr("stopReason"), std::string("stop"));
    CHECK(json.find("answers") && json.find("answers")->isObject());
    Json contextJson = classifierContextToJson(context);
    CHECK(contextJson.find("questions") && contextJson.find("questions")->isObject());

    model.baseUrl = baseUrl + "/pi-decision-error";
    ClassifierResult failed = classify(model, context, options);
    CHECK_EQ(toString(failed.stopReason), std::string("error"));
    CHECK(failed.errorMessage && failed.errorMessage->find("decision boom") != std::string::npos);

    Model textOnly = model;
    textOnly.baseUrl = baseUrl + "/pi-decision";
    textOnly.input = {"text"};
    ClassifierResult imageRejected = classify(textOnly, context, options);
    CHECK_EQ(toString(imageRejected.stopReason), std::string("error"));
    CHECK(imageRejected.errorMessage &&
          imageRejected.errorMessage->find("does not support image input") != std::string::npos);
  }

  // openai-decisions.
  {
    Model model;
    model.type = "classifier";
    model.id = "gpt-6-luna";
    model.api = "openai-decisions";
    model.provider = "openai";
    model.baseUrl = baseUrl + "/openai-decisions";
    model.input = {"text"};
    ClassifierOptions options;
    options.apiKey = "openai-key";
    ClassifierContext context = makeClassifierContext(false);
    ClassifierResult result = classify(model, context, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    const ClassifierAnswer* cat = findAnswer(result, "cat");
    const ClassifierAnswer* sat = findAnswer(result, "sat");
    const ClassifierAnswer* ok = findAnswer(result, "ok");
    CHECK(cat && sat && ok);
    if (cat && sat && ok) {
      CHECK_EQ(cat->choice, std::string("approval"));
      CHECK_NEAR(cat->confidence.value_or(0), 0.6);
      CHECK_EQ(cat->probabilities.size(), static_cast<size_t>(2));
      CHECK_NEAR(sat->score, 1.0);
      CHECK_NEAR(ok->probability, 0.75);
    }
    CHECK(result.usage.has_value());
    if (result.usage) {
      CHECK_EQ(result.usage->input, static_cast<int64_t>(30));
      CHECK_EQ(result.usage->output, static_cast<int64_t>(5));
      CHECK_EQ(result.usage->totalTokens, static_cast<int64_t>(35));
    }
    model.baseUrl = baseUrl + "/openai-decisions-refusal";
    ClassifierResult refused = classify(model, context, options);
    CHECK_EQ(toString(refused.stopReason), std::string("error"));
    CHECK(refused.errorMessage && refused.errorMessage->find("refused to answer cat") != std::string::npos);
  }

  // typesafe-system-one (assets + opt-in header).
  {
    Model model;
    model.type = "classifier";
    model.id = "jev-latest";
    model.api = "typesafe-system-one";
    model.provider = "typesafe";
    model.baseUrl = baseUrl + "/systemone";
    model.input = {"text", "image"};
    ClassifierOptions options;
    options.apiKey = "typesafe-key";
    ClassifierContext context = makeClassifierContext(true);
    ClassifierResult result = classify(model, context, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    const ClassifierAnswer* cat = findAnswer(result, "cat");
    const ClassifierAnswer* ok = findAnswer(result, "ok");
    CHECK(cat && ok);
    if (cat && ok) {
      CHECK_EQ(cat->choice, std::string("approval"));
      CHECK_NEAR(ok->probability, 0.85);
    }
    CHECK(result.usage.has_value() && result.usage->input == 12);
  }

  // cloudflare-workers-ai-system-one (images list + URL placeholder + run envelope).
  {
    Model model;
    model.type = "classifier";
    model.id = "@cf/cloudflare/clef";
    model.api = "cloudflare-workers-ai-system-one";
    model.provider = "cloudflare-workers-ai";
    model.baseUrl = baseUrl + "/cfclassify/accounts/{CLOUDFLARE_ACCOUNT_ID}/ai";
    model.input = {"text", "image"};
    ClassifierOptions options;
    options.apiKey = "cf-key";
    options.env["CLOUDFLARE_ACCOUNT_ID"] = "acct-123";
    ClassifierContext context = makeClassifierContext(true);
    context.images[0].mimeType = "image/webp";
    context.questions[0].second = ClassifierQuestion::makeChoice(
        "Classify the message.", {{"a", "yes"}, {"b", ""}});
    ClassifierResult result = classify(model, context, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    const ClassifierAnswer* cat = findAnswer(result, "cat");
    const ClassifierAnswer* ok = findAnswer(result, "ok");
    CHECK(cat && ok);
    if (cat && ok) {
      CHECK_EQ(cat->choice, std::string("a"));
      CHECK_NEAR(ok->probability, 0.6);
    }
    CHECK(result.usage.has_value() && result.usage->input == 8);
  }

  // llama-cpp-classify (tokenize/apply-template/completion + label softmax).
  {
    Model model;
    model.type = "classifier";
    model.id = "qwen-classify";
    model.api = "llama-cpp-classify";
    model.provider = "llama.cpp";
    model.baseUrl = baseUrl + "/llama-classify/v1";
    model.input = {"text"};
    ClassifierOptions options;
    ClassifierContext context = makeClassifierContext(false);
    ClassifierResult result = classify(model, context, options);
    CHECK_EQ(toString(result.stopReason), std::string("stop"));
    const ClassifierAnswer* cat = findAnswer(result, "cat");
    const ClassifierAnswer* sat = findAnswer(result, "sat");
    const ClassifierAnswer* ok = findAnswer(result, "ok");
    CHECK(cat && sat && ok);
    if (cat && sat && ok) {
      const double expectedChoice = 1.0 / (1.0 + std::exp(-2.2));
      CHECK_EQ(cat->choice, std::string("approval"));
      CHECK_NEAR(cat->confidence.value_or(0.0), 2.0 * expectedChoice - 1.0);
      CHECK(cat->probabilities.size() == 2);
      if (cat->probabilities.size() == 2) {
        CHECK_NEAR(cat->probabilities[0].second, expectedChoice);
      }
      CHECK_NEAR(ok->probability, 1.0 / (1.0 + std::exp(-1.4)));
      // score: softmax over (-1, -0.1, -2) -> index1 dominates.
      CHECK(sat->score > 0.8 && sat->score < 0.9);
      CHECK(sat->confidence.has_value());
    }
    options.temperature = 2.0;
    ClassifierResult softened = classify(model, context, options);
    const ClassifierAnswer* softOk = findAnswer(softened, "ok");
    const ClassifierAnswer* hardOk = findAnswer(result, "ok");
    CHECK(softOk && hardOk);
    if (softOk && hardOk) {
      CHECK(softOk->probability < hardOk->probability);
      CHECK_NEAR(softOk->probability, 1.0 / (1.0 + std::exp(-0.7)));
    }
    options.temperature = 0.0;
    ClassifierResult badTemp = classify(model, context, options);
    CHECK_EQ(toString(badTemp.stopReason), std::string("error"));
    CHECK(badTemp.errorMessage &&
          badTemp.errorMessage->find("Temperature must be a positive number") != std::string::npos);
    options.temperature.reset();
    ClassifierContext withImage = makeClassifierContext(true);
    ClassifierResult imageRejected = classify(model, withImage, options);
    CHECK_EQ(toString(imageRejected.stopReason), std::string("error"));
    CHECK(imageRejected.errorMessage &&
          imageRejected.errorMessage->find("does not support image input") != std::string::npos);
  }

  // Wrong model type / unknown api.
  {
    Model model;
    model.type = "chat";
    model.id = "m";
    ClassifierResult wrong = classify(model, makeClassifierContext(false));
    CHECK(wrong.errorMessage && wrong.errorMessage->find("not a classifier model") != std::string::npos);
    model.type = "classifier";
    model.api = "unknown-classifier";
    ClassifierResult unknown = classify(model, makeClassifierContext(false));
    CHECK(unknown.errorMessage &&
          unknown.errorMessage->find("No API provider registered") != std::string::npos);
  }
}

void testProviderRetry(const std::string& baseUrl) {
  auto makeRequest = [](int maxRetries, int64_t maxDelay) {
    ProviderConfig provider;
    provider.id = "mock-retry";
    provider.api = "openai-completions";
    provider.apiKey = "retry-key";
    provider.authScheme = "bearer";
    Model model;
    model.id = "m";
    model.provider = provider.id;
    model.api = "openai-completions";
    model.maxTokens = 100;
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    request.maxRetries = maxRetries;
    request.maxRetryDelayMs = maxDelay;
    return std::make_tuple(provider, model, request);
  };
  {
    auto [provider, model, request] = makeRequest(2, 60000);
    provider.baseUrl = baseUrl + "/retry/v1";
    request.messages[0].content[0].text = "retry success";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
    CHECK(!result.ok || result.message.content.empty() ||
          result.message.content[0].text == "retry ok");
  }
  {
    auto [provider, model, request] = makeRequest(1, 60000);
    provider.baseUrl = baseUrl + "/retry-after/v1";
    request.messages[0].content[0].text = "retry after zero";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
  }
  {
    auto [provider, model, request] = makeRequest(1, 60000);
    provider.baseUrl = baseUrl + "/retry-date/v1";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
  }
  {
    auto [provider, model, request] = makeRequest(1, 60000);
    provider.baseUrl = baseUrl + "/retry-true/v1";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
  }
  {
    auto [provider, model, request] = makeRequest(1, 60000);
    provider.baseUrl = baseUrl + "/retry-409/v1";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
  }
  {
    auto [provider, model, request] = makeRequest(2, 60000);
    provider.baseUrl = baseUrl + "/retry-nope/v1";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(!result.ok);
    CHECK(!result.ok && result.error.find("500") != std::string::npos);
  }
  {
    auto [provider, model, request] = makeRequest(2, 60000);
    provider.baseUrl = baseUrl + "/retry-cap/v1";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(!result.ok);
    CHECK(!result.ok && result.error.find("Server requested 120s retry delay (max: 60s)") !=
                           std::string::npos);
  }
}

void testMediaModelRegistry() {
  ModelRegistry registry;
  const char* json = R"({
    "providers": {
      "media": {
        "api": "openai-completions",
        "baseUrl": "https://example.test/v1",
        "models": [
          {"id": "chat-1", "name": "Chat 1", "reasoning": true},
          {"id": "img-1", "type": "image", "api": "pi-image", "input": ["text", "image"], "output": ["image", "text"], "headers": {"X-Model": "img"}},
          {"id": "cls-1", "type": "classifier", "api": "pi-decision", "input": ["text", "image"]}
        ]
      }
    }
  })";
  std::string error;
  CHECK(registry.loadFromJsonString(json, &error));
  CHECK(error.empty());
  CHECK(registry.hasProvider("media"));
  CHECK(registry.findModel("media", "chat-1") != nullptr);
  CHECK(registry.findModel("media", "img-1") == nullptr);
  const Model* image = registry.findModelOfType("media", "img-1", "image");
  CHECK(image != nullptr);
  if (image) {
    CHECK_EQ(image->type, std::string("image"));
    CHECK_EQ(image->api, std::string("pi-image"));
    CHECK(image->input.size() == 2 && image->input[1] == "image");
    CHECK(image->output.size() == 2 && image->output[0] == "image");
    CHECK(image->headers.size() == 1 && image->headers[0].first == "X-Model");
  }
  const Model* classifier = registry.findModelOfType("media", "cls-1", "classifier");
  CHECK(classifier != nullptr);
  if (classifier) {
    CHECK_EQ(classifier->api, std::string("pi-decision"));
    CHECK_EQ(classifier->baseUrl, std::string("https://example.test/v1"));
  }
  CHECK_EQ(registry.chatModels().size(), static_cast<size_t>(1));
  CHECK_EQ(registry.allModels().size(), static_cast<size_t>(3));
  CHECK(registry.findModelOfType("media", "chat-1", "image") == nullptr);
}


void testProviderCompatMatrix() {
  // Anthropic OAuth Claude Code tool-name casing + reverse mapping on responses.
  {
    ProviderConfig provider;
    provider.id = "anthropic";
    provider.baseUrl = "https://anthropic.example";
    provider.api = "anthropic-messages";
    provider.apiKey = "sk-ant-oat-test-token";
    Model model;
    model.id = "claude-test";
    model.provider = "anthropic";
    model.api = "anthropic-messages";
    model.maxTokens = 256;
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content.push_back(ContentBlock::makeToolCall(
        "toolu_1", "read", Json::object({{"path", "a.txt"}})));
    assistant.content.push_back(ContentBlock::makeToolCall(
        "toolu_2", "todowrite", Json::object({{"task", "x"}})));
    request.messages.push_back(assistant);
    for (const char* name : {"read", "todowrite", "find", "my_custom_tool"}) {
      ToolDefinition tool;
      tool.name = name;
      tool.description = "desc";
      tool.parameters = Json::object({{"type", "object"}});
      if (std::string(name) == "read") {
        tool.constrainedSampling = Json::object(
            {{"type", "json_schema"}, {"strict", "prefer"}});
      }
      request.tools.push_back(tool);
    }
    model.raw = Json::object();
    model.raw.set("compat", Json::object({{"supportsStrictTools", true}}));
    auto adapter = createProtocolAdapter("anthropic-messages");
    CHECK(adapter != nullptr);
    if (adapter) {
      PreparedRequest prepared = adapter->buildRequest(provider, model, request);
      std::string parseError;
      Json body = Json::parse(prepared.body, &parseError);
      CHECK(parseError.empty());
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 4);
      if (tools && tools->isArray() && tools->asArray().size() == 4) {
        CHECK_EQ(tools->asArray()[0].stringOr("name"), std::string("Read"));
        CHECK(tools->asArray()[0].boolOr("strict", false));
        CHECK_EQ(tools->asArray()[1].stringOr("name"), std::string("TodoWrite"));
        CHECK(!tools->asArray()[1].find("strict"));
        CHECK_EQ(tools->asArray()[2].stringOr("name"), std::string("find"));
        CHECK_EQ(tools->asArray()[3].stringOr("name"), std::string("my_custom_tool"));
      }
      const Json* messages = body.find("messages");
      CHECK(messages && messages->isArray() && messages->asArray().size() >= 2);
      if (messages && messages->isArray() && messages->asArray().size() >= 2) {
        const Json& content = messages->asArray()[1].at("content");
        CHECK(content.isArray() && content.asArray().size() == 2);
        if (content.isArray() && content.asArray().size() == 2) {
          CHECK_EQ(content.asArray()[0].stringOr("name"), std::string("Read"));
          CHECK_EQ(content.asArray()[1].stringOr("name"), std::string("TodoWrite"));
        }
      }
      auto decoder = adapter->createDecoderForRequest(provider, model, request);
      CHECK(decoder != nullptr);
      if (decoder) {
        auto send = [&](const std::string& name, const std::string& data) {
          SseEvent event;
          event.event = name;
          event.data = data;
          decoder->onSse(event, [](const StreamEvent&) {});
        };
        send("message_start", R"({"type":"message_start","message":{"id":"msg_1","model":"claude-test","usage":{"input_tokens":5,"output_tokens":0}}})");
        send("content_block_start", R"({"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"toolu_r","name":"Read","input":{}}})");
        send("content_block_delta", R"({"type":"content_block_delta","index":0,"delta":{"type":"input_json_delta","partial_json":"{\"path\":\"b.txt\"}"}})");
        send("content_block_stop", R"({"type":"content_block_stop","index":0})");
        send("message_delta", R"({"type":"message_delta","delta":{"stop_reason":"tool_use"},"usage":{"output_tokens":3}})");
        send("message_stop", R"({"type":"message_stop"})");
        decoder->finish([](const StreamEvent&) {});
        const AssistantMessage& message = decoder->message();
        CHECK_EQ(message.content.size(), static_cast<size_t>(1));
        if (message.content.size() == 1) {
          CHECK_EQ(message.content[0].toolName, std::string("read"));
          CHECK_EQ(message.content[0].arguments.dump(), std::string("{\"path\":\"b.txt\"}"));
        }

        // Non-OAuth tokens keep user tool names untouched.
        ProviderConfig apiKeyProvider = provider;
        apiKeyProvider.apiKey = "sk-ant-api-key";
        PreparedRequest apiKeyRequest = adapter->buildRequest(apiKeyProvider, model, request);
        Json apiKeyBody = Json::parse(apiKeyRequest.body, &parseError);
        const Json* apiKeyTools = apiKeyBody.find("tools");
        CHECK(apiKeyTools && apiKeyTools->isArray() && !apiKeyTools->asArray().empty());
        if (apiKeyTools && apiKeyTools->isArray() && !apiKeyTools->asArray().empty()) {
          CHECK_EQ(apiKeyTools->asArray()[0].stringOr("name"), std::string("read"));
        }
        // Explicit compat opt-out.
        Model optOutModel = model;
        optOutModel.raw.set("compat", Json::object(
            {{"supportsStrictTools", true}, {"claudeCodeToolNames", false}}));
        PreparedRequest optOut = adapter->buildRequest(provider, optOutModel, request);
        Json optOutBody = Json::parse(optOut.body, &parseError);
        const Json* optOutTools = optOutBody.find("tools");
        if (optOutTools && optOutTools->isArray() && !optOutTools->asArray().empty()) {
          CHECK_EQ(optOutTools->asArray()[0].stringOr("name"), std::string("read"));
        }
      }
    }
  }

  // Mistral strict tools opted-in via model compat supportsStrictMode.
  {
    ProviderConfig provider;
    provider.id = "mistral";
    provider.baseUrl = "https://api.mistral.ai";
    provider.api = "mistral-conversations";
    provider.apiKey = "k";
    Model model;
    model.id = "mistral-large-4";
    model.provider = "mistral";
    model.api = "mistral-conversations";
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    ToolDefinition tool;
    tool.name = "inspect_schema";
    tool.description = "Inspect";
    tool.parameters = Json::object({{"type", "object"}});
    tool.constrainedSampling = Json::object(
        {{"type", "json_schema"}, {"strict", "require"}});
    request.tools.push_back(tool);
    request.toolChoice = "required";
    auto adapter = createProtocolAdapter("mistral-conversations");
    CHECK(adapter != nullptr);
    if (adapter) {
      PreparedRequest off = adapter->buildRequest(provider, model, request);
      std::string error;
      Json offBody = Json::parse(off.body, &error);
      CHECK(offBody.find("tools") && offBody.find("tools")->isArray());
      if (offBody.find("tools") && offBody.find("tools")->isArray()) {
        const Json* fn = offBody.find("tools")->asArray()[0].find("function");
        CHECK(fn && !fn->boolOr("strict", true));
      }
      model.raw = Json::object();
      model.raw.set("compat", Json::object({{"supportsStrictMode", true}}));
      PreparedRequest on = adapter->buildRequest(provider, model, request);
      Json onBody = Json::parse(on.body, &error);
      if (onBody.find("tools") && onBody.find("tools")->isArray()) {
        const Json* fn = onBody.find("tools")->asArray()[0].find("function");
        CHECK(fn && fn->boolOr("strict", false));
      }
      CHECK_EQ(onBody.stringOr("tool_choice"), std::string("required"));
    }
  }

  // Google Interactions tool_choice + minimal thinking clamp.
  {
    ProviderConfig provider;
    provider.id = "google-ai-ultra";
    provider.baseUrl = "https://google.example/v1beta";
    provider.api = "google-interactions";
    provider.apiKey = "token";
    provider.headers.emplace_back("Authorization", "Bearer token");
    Model model;
    model.id = "gemini-test";
    model.provider = "google-ai-ultra";
    model.api = "google-interactions";
    model.reasoning = true;
    model.raw.set("thinkingLevelMap", Json::parse(R"({"minimal":null})"));
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    ToolDefinition tool;
    tool.name = "lookup";
    tool.description = "Lookup";
    tool.parameters = Json::object({{"type", "object"}});
    request.tools.push_back(tool);
    request.toolChoice = "required";
    request.reasoningEffort = "minimal";
    auto adapter = createProtocolAdapter("google-interactions");
    CHECK(adapter != nullptr);
    if (adapter) {
      PreparedRequest prepared = adapter->buildRequest(provider, model, request);
      std::string error;
      Json body = Json::parse(prepared.body, &error);
      const Json* generation = body.find("generation_config");
      CHECK(generation && generation->isObject());
      if (generation && generation->isObject()) {
        CHECK_EQ(generation->stringOr("tool_choice"), std::string("required"));
        CHECK_EQ(generation->stringOr("thinking_level"), std::string("low"));
        CHECK(!generation->find("temperature"));
      }
      request.toolChoice.clear();
      PreparedRequest noChoice = adapter->buildRequest(provider, model, request);
      Json noChoiceBody = Json::parse(noChoice.body, &error);
      const Json* noChoiceGeneration = noChoiceBody.find("generation_config");
      CHECK(noChoiceGeneration && !noChoiceGeneration->find("tool_choice"));
    }
  }
}



void testProviderRemainingEdges(const std::string& baseUrl) {
  clearStrictToolsRejectedForTests();
  auto headerValue = [](const PreparedRequest& request, const std::string& lowerName) {
    std::string found;
    for (const auto& header : request.headers) {
      std::string name = header.first;
      for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (name == lowerName) return header.second;
    }
    return found;
  };
  auto userRequest = [](const std::string& text) {
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText(text));
    request.messages.push_back(user);
    return request;
  };
  auto validStrictTool = [](const std::string& name) {
    ToolDefinition tool;
    tool.name = name;
    tool.description = "Lookup";
    tool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"query", Json::object({{"type", "string"}})}})},
        {"required", Json::array({Json("query")})},
    });
    tool.constrainedSampling = Json::object({{"type", "json_schema"}, {"strict", "prefer"}});
    return tool;
  };

  // Anthropic prompt caching matrix + Anthropic-specific strict keyword fallback.
  {
    ProviderConfig provider;
    provider.id = "anthropic";
    provider.baseUrl = "https://anthropic.example";
    provider.api = "anthropic-messages";
    provider.apiKey = "sk-ant-api-key";
    Model model;
    model.id = "claude-cache-test";
    model.provider = "anthropic";
    model.api = "anthropic-messages";
    model.maxTokens = 512;
    model.raw = Json::object();
    model.raw.set("compat", Json::object({{"supportsStrictTools", true}}));
    auto adapter = createProtocolAdapter("anthropic-messages");
    CHECK(adapter != nullptr);
    if (adapter) {
      ToolDefinition lookup = validStrictTool("lookup");
      StreamRequest request = userRequest("hi");
      request.systemPrompt = "sys";
      request.sessionId = "anthropic-cache-session";
      request.cacheRetention = "long";
      request.tools = {lookup};
      PreparedRequest prepared = adapter->buildRequest(provider, model, request);
      Json body = Json::parse(prepared.body);
      const Json* system = body.find("system");
      CHECK(system && system->isArray() && !system->asArray().empty());
      if (system && system->isArray() && !system->asArray().empty()) {
        const Json* cache = system->asArray().back().find("cache_control");
        CHECK(cache && cache->stringOr("ttl") == "1h" && cache->stringOr("type") == "ephemeral");
      }
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 1);
      if (tools && tools->isArray() && !tools->asArray().empty()) {
        const Json& tool = tools->asArray()[0];
        CHECK(tool.boolOr("strict", false));
        const Json* cache = tool.find("cache_control");
        CHECK(cache && cache->stringOr("ttl") == "1h");
      }
      const Json* messages = body.find("messages");
      CHECK(messages && messages->isArray() && !messages->asArray().empty());
      if (messages && messages->isArray() && !messages->asArray().empty()) {
        const Json& last = messages->asArray().back();
        const Json* content = last.find("content");
        CHECK(content && content->isArray() && !content->asArray().empty());
        if (content && content->isArray() && !content->asArray().empty()) {
          const Json* cache = content->asArray().back().find("cache_control");
          CHECK(cache && cache->stringOr("ttl") == "1h");
        }
      }

      // supportsCacheControlOnTools=false omits only the tool marker.
      Model noToolCache = model;
      noToolCache.raw.set("compat", Json::object(
          {{"supportsStrictTools", true}, {"supportsCacheControlOnTools", false}}));
      Json noToolBody = Json::parse(adapter->buildRequest(provider, noToolCache, request).body);
      const Json* noToolTools = noToolBody.find("tools");
      if (noToolTools && noToolTools->isArray() && !noToolTools->asArray().empty()) {
        CHECK(noToolTools->asArray()[0].find("cache_control") == nullptr);
      }
      const Json* noToolSystem = noToolBody.find("system");
      if (noToolSystem && noToolSystem->isArray() && !noToolSystem->asArray().empty()) {
        CHECK(noToolSystem->asArray().back().find("cache_control") != nullptr);
      }

      // cacheRetention none disables markers and session affinity.
      StreamRequest uncached = request;
      uncached.cacheRetention = "none";
      PreparedRequest uncachedPrepared = adapter->buildRequest(provider, model, uncached);
      Json uncachedBody = Json::parse(uncachedPrepared.body);
      const Json* uncachedTools = uncachedBody.find("tools");
      if (uncachedTools && uncachedTools->isArray() && !uncachedTools->asArray().empty()) {
        CHECK(uncachedTools->asArray()[0].find("cache_control") == nullptr);
      }
      const Json* uncachedSystem = uncachedBody.find("system");
      if (uncachedSystem && uncachedSystem->isArray() && !uncachedSystem->asArray().empty()) {
        CHECK(uncachedSystem->asArray().back().find("cache_control") == nullptr);
      }
      CHECK(headerValue(uncachedPrepared, "x-session-affinity").empty());

      // Anthropic rejects minimum in strict schemas: prefer falls back, require throws.
      ToolDefinition minTool = validStrictTool("min_tool");
      minTool.parameters = Json::object({
          {"type", "object"},
          {"properties", Json::object({{"count", Json::object({{"type", "integer"}, {"minimum", 1}})}})},
          {"required", Json::array({Json("count")})},
      });
      StreamRequest preferRequest = userRequest("hi");
      preferRequest.tools = {minTool};
      Json preferBody = Json::parse(adapter->buildRequest(provider, model, preferRequest).body);
      const Json* preferTools = preferBody.find("tools");
      if (preferTools && preferTools->isArray() && !preferTools->asArray().empty()) {
        CHECK(!preferTools->asArray()[0].boolOr("strict", false));
      }
      minTool.constrainedSampling = Json::object({{"type", "json_schema"}, {"strict", "require"}});
      preferRequest.tools = {minTool};
      bool threw = false;
      try {
        adapter->buildRequest(provider, model, preferRequest);
      } catch (const std::exception& error) {
        threw = std::string(error.what()).find("requires JSON-schema constrained sampling") != std::string::npos &&
                std::string(error.what()).find("minimum") != std::string::npos;
      }
      CHECK(threw);
    }
  }

  // Anthropic strict rejection fallback + diagnostics + session memory.
  {
    ProviderConfig provider;
    provider.id = "anthropic";
    provider.baseUrl = baseUrl + "/anthropic-strict";
    provider.api = "anthropic-messages";
    provider.apiKey = "test-anthropic-key";
    provider.authScheme = "x-api-key";
    Model model;
    model.id = "claude-strict";
    model.provider = "anthropic";
    model.api = "anthropic-messages";
    model.maxTokens = 256;
    model.raw = Json::object();
    model.raw.set("compat", Json::object({{"supportsStrictTools", true}}));
    StreamRequest request = userRequest("hi");
    request.tools = {validStrictTool("lookup")};
    request.sessionId = "strict-fallback-anthropic";
    StreamClient client;
    auto result = client.stream(provider, model, request);
    CHECK(result.ok);
    if (!result.ok) {
      std::cerr << "anthropic strict fallback error: " << result.error << "\n";
    } else {
      CHECK(result.message.content.size() == 1 && result.message.content[0].text == "fallback ok");
      CHECK(result.message.diagnostics.isArray() && result.message.diagnostics.asArray().size() == 1);
      if (result.message.diagnostics.isArray() && !result.message.diagnostics.asArray().empty()) {
        const Json& diag = result.message.diagnostics.asArray()[0];
        CHECK(diag.stringOr("type") == "anthropic_strict_tools_fallback");
        CHECK(diag.find("details") && diag.find("details")->stringOr("reason") == "strict_tool_limits_exceeded");
        CHECK(diag.find("error") && diag.find("error")->stringOr("message").find("Too many strict tools") != std::string::npos);
      }
    }
    auto adapter = createProtocolAdapter("anthropic-messages");
    if (adapter) {
      Json nextBody = Json::parse(adapter->buildRequest(provider, model, request).body);
      const Json* tools = nextBody.find("tools");
      if (tools && tools->isArray() && !tools->asArray().empty()) {
        CHECK(!tools->asArray()[0].boolOr("strict", false));
      }
    }

    // schema_enforcement_failed diagnostic and exact error text.
    ProviderConfig schemaProvider = provider;
    schemaProvider.baseUrl = baseUrl + "/anthropic-schema";
    Model schemaModel = model;
    schemaModel.id = "claude-schema";
    StreamRequest schemaRequest = userRequest("hi");
    schemaRequest.tools = {validStrictTool("lookup")};
    schemaRequest.sessionId = "strict-schema-anthropic";
    auto schemaResult = client.stream(schemaProvider, schemaModel, schemaRequest);
    CHECK(!schemaResult.ok);
    CHECK(schemaResult.error.find(
              "Claude's output did not match a strict schema (schema_enforcement_failed); the request can be sent again") !=
          std::string::npos);
    CHECK(schemaResult.message.diagnostics.isArray() &&
          schemaResult.message.diagnostics.asArray().size() == 1);
    if (schemaResult.message.diagnostics.isArray() && !schemaResult.message.diagnostics.asArray().empty()) {
      const Json& diag = schemaResult.message.diagnostics.asArray()[0];
      CHECK(diag.stringOr("type") == "anthropic_strict_tools_fallback");
      CHECK(diag.find("details") && diag.find("details")->stringOr("reason") == "schema_enforcement_failed");
    }
    if (adapter) {
      Json nextBody = Json::parse(adapter->buildRequest(schemaProvider, schemaModel, schemaRequest).body);
      const Json* tools = nextBody.find("tools");
      if (tools && tools->isArray() && !tools->asArray().empty()) {
        CHECK(!tools->asArray()[0].boolOr("strict", false));
      }
    }
  }

  // Bedrock cache/strict request shape + strict rejection fallback.
  {
    ProviderConfig provider;
    provider.id = "amazon-bedrock";
    provider.baseUrl = "https://bedrock-runtime.us-east-1.amazonaws.com";
    provider.api = "bedrock-converse-stream";
    provider.apiKey = "bedrock-key";
    provider.env["AWS_BEDROCK_FORCE_CACHE"] = "1";
    Model model;
    model.id = "anthropic.claude-sonnet-4-6";
    model.provider = "amazon-bedrock";
    model.api = "bedrock-converse-stream";
    model.maxTokens = 512;
    model.raw = Json::object();
    model.raw.set("compat", Json::object({{"supportsStrictMode", true}}));
    auto adapter = createProtocolAdapter("bedrock-converse-stream");
    CHECK(adapter != nullptr);
    if (adapter) {
      StreamRequest request = userRequest("hi");
      request.systemPrompt = "sys";
      request.cacheRetention = "long";
      request.toolChoice = "required";
      request.tools = {validStrictTool("lookup")};
      Json body = Json::parse(adapter->buildRequest(provider, model, request).body);
      const Json* system = body.find("system");
      CHECK(system && system->isArray() && system->asArray().size() == 2 &&
            system->asArray()[1].find("cachePoint") &&
            system->asArray()[1].find("cachePoint")->stringOr("ttl") == "ONE_HOUR");
      const Json* messages = body.find("messages");
      if (messages && messages->isArray() && !messages->asArray().empty()) {
        const Json* lastContent = messages->asArray().back().find("content");
        CHECK(lastContent && lastContent->isArray() && !lastContent->asArray().empty() &&
              lastContent->asArray().back().find("cachePoint") &&
              lastContent->asArray().back().find("cachePoint")->stringOr("ttl") == "ONE_HOUR");
      }
      const Json* toolConfig = body.find("toolConfig");
      CHECK(toolConfig && toolConfig->isObject());
      if (toolConfig && toolConfig->isObject()) {
        const Json* tools = toolConfig->find("tools");
        CHECK(tools && tools->isArray() && tools->asArray().size() == 1 &&
              tools->asArray()[0].find("toolSpec") &&
              tools->asArray()[0].find("toolSpec")->boolOr("strict", false));
        const Json* choice = toolConfig->find("toolChoice");
        CHECK(choice && choice->find("any"));
      }

      StreamRequest uncached = request;
      uncached.cacheRetention = "none";
      Json uncachedBody = Json::parse(adapter->buildRequest(provider, model, uncached).body);
      const Json* uncachedSystem = uncachedBody.find("system");
      CHECK(uncachedSystem && uncachedSystem->isArray() && uncachedSystem->asArray().size() == 1 &&
            uncachedSystem->asArray()[0].find("cachePoint") == nullptr);
      const Json* uncachedMessages = uncachedBody.find("messages");
      if (uncachedMessages && uncachedMessages->isArray() && !uncachedMessages->asArray().empty()) {
        const Json* content = uncachedMessages->asArray().back().find("content");
        if (content && content->isArray() && !content->asArray().empty()) {
          CHECK(content->asArray().back().find("cachePoint") == nullptr);
        }
      }
    }

    ProviderConfig fallbackProvider = provider;
    fallbackProvider.baseUrl = baseUrl + "/bedrock-strict";
    fallbackProvider.env.clear();
    fallbackProvider.apiKey = "bedrock-strict-key";
    Model fallbackModel = model;
    fallbackModel.id = "mock-strict-model";
    fallbackModel.raw = Json::object();
    fallbackModel.raw.set("compat", Json::object({{"supportsStrictMode", true}}));
    StreamRequest request = userRequest("hi");
    request.tools = {validStrictTool("lookup")};
    request.sessionId = "strict-fallback-bedrock";
    StreamClient client;
    auto result = client.stream(fallbackProvider, fallbackModel, request);
    CHECK(result.ok);
    if (!result.ok) {
      std::cerr << "bedrock strict fallback error: " << result.error << "\n";
    } else {
      CHECK(result.message.content.size() == 1 && result.message.content[0].text == "bedrock fallback");
      CHECK(result.message.diagnostics.isArray() && result.message.diagnostics.asArray().size() == 1);
      if (result.message.diagnostics.isArray() && !result.message.diagnostics.asArray().empty()) {
        const Json& diag = result.message.diagnostics.asArray()[0];
        CHECK(diag.stringOr("type") == "bedrock_strict_tools_fallback");
        CHECK(diag.find("details") && diag.find("details")->stringOr("reason") == "strict_tool_limits_exceeded");
      }
    }
    if (adapter) {
      Json nextBody = Json::parse(adapter->buildRequest(fallbackProvider, fallbackModel, request).body);
      const Json* tools = nextBody.find("toolConfig") ? nextBody.find("toolConfig")->find("tools") : nullptr;
      if (tools && tools->isArray() && !tools->asArray().empty()) {
        CHECK(!tools->asArray()[0].find("toolSpec")->boolOr("strict", false));
      }
    }
  }

  // Cloudflare AI Gateway Anthropic caching + Workers/Gateway strict matrix.
  {
    ProviderConfig gateway;
    gateway.id = "cloudflare-ai-gateway";
    gateway.apiKey = "cf-key";
    gateway.env["CLOUDFLARE_ACCOUNT_ID"] = "acct-cf";
    gateway.env["CLOUDFLARE_GATEWAY_ID"] = "gw-cf";
    gateway.headers.emplace_back("cf-aig-authorization", "Bearer cf-key");
    gateway.suppressedHeaders = {"authorization", "x-api-key"};
    Model anthropicModel;
    anthropicModel.id = "claude-sonnet-4-6";
    anthropicModel.provider = "cloudflare-ai-gateway";
    anthropicModel.api = "anthropic-messages";
    anthropicModel.baseUrl = kCloudflareAiGatewayAnthropicBaseUrl;
    anthropicModel.maxTokens = 256;
    anthropicModel.raw = Json::object();
    anthropicModel.raw.set("compat", Json::object(
        {{"sendSessionAffinityHeaders", true}, {"supportsStrictTools", true}}));
    auto anthropicAdapter = createProtocolAdapter("anthropic-messages");
    if (anthropicAdapter) {
      StreamRequest request = userRequest("hi");
      request.systemPrompt = "sys";
      request.sessionId = "cf-cache-session";
      request.cacheRetention = "short";
      request.tools = {validStrictTool("lookup")};
      PreparedRequest prepared = anthropicAdapter->buildRequest(gateway, anthropicModel, request);
      CHECK(prepared.url.find("/acct-cf/gw-cf/anthropic/v1/messages") != std::string::npos);
      Json body = Json::parse(prepared.body);
      const Json* system = body.find("system");
      CHECK(system && system->isArray() && !system->asArray().empty() &&
            system->asArray().back().find("cache_control") &&
            system->asArray().back().find("cache_control")->stringOr("type") == "ephemeral");
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 1 &&
            tools->asArray()[0].boolOr("strict", false));
      CHECK(headerValue(prepared, "x-session-affinity") == "cf-cache-session");
    }

    // Cloudflare Workers OpenAI Completions strict + no long cache retention.
    ProviderConfig workers;
    workers.id = "cloudflare-workers-ai";
    workers.apiKey = "cf-workers";
    workers.baseUrl = kCloudflareWorkersAiBaseUrl;
    workers.env["CLOUDFLARE_ACCOUNT_ID"] = "acct-cf";
    Model workersModel;
    workersModel.id = "@cf/zai-org/glm-5.3";
    workersModel.provider = "cloudflare-workers-ai";
    workersModel.api = "openai-completions";
    workersModel.maxTokens = 128;
    workersModel.reasoning = true;
    workersModel.raw = Json::object();
    workersModel.raw.set("compat", Json::object(
        {{"supportsStrictMode", true}, {"supportsLongCacheRetention", false},
         {"sendSessionAffinityHeaders", true}}));
    auto completions = createProtocolAdapter("openai-completions");
    if (completions) {
      StreamRequest request = userRequest("hi");
      request.sessionId = "cf-workers-session";
      request.cacheRetention = "long";
      request.tools = {validStrictTool("lookup")};
      PreparedRequest prepared = completions->buildRequest(workers, workersModel, request);
      Json body = Json::parse(prepared.body);
      CHECK(body.find("prompt_cache_retention") == nullptr);
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 1 &&
            tools->asArray()[0].find("function") &&
            tools->asArray()[0].find("function")->boolOr("strict", false));
      CHECK(tools && tools->asArray()[0].find("cache_control") == nullptr);
    }

    // Cloudflare AI Gateway OpenAI Responses: strict enabled by compat, no long retention.
    ProviderConfig responsesProvider = gateway;
    responsesProvider.baseUrl = kCloudflareAiGatewayOpenAiBaseUrl;
    responsesProvider.api = "openai-responses";
    Model responsesModel;
    responsesModel.id = "gpt-5.1";
    responsesModel.provider = "cloudflare-ai-gateway";
    responsesModel.api = "openai-responses";
    responsesModel.maxTokens = 256;
    responsesModel.raw = Json::object();
    responsesModel.raw.set("compat", Json::object(
        {{"supportsStrictMode", true}, {"supportsLongCacheRetention", false}}));
    auto responses = createProtocolAdapter("openai-responses");
    if (responses) {
      StreamRequest request = userRequest("hi");
      request.sessionId = "cf-responses-session";
      request.cacheRetention = "long";
      request.tools = {validStrictTool("lookup")};
      PreparedRequest prepared = responses->buildRequest(responsesProvider, responsesModel, request);
      CHECK(prepared.url.find("/acct-cf/gw-cf/openai/responses") != std::string::npos);
      Json body = Json::parse(prepared.body);
      CHECK(body.find("prompt_cache_retention") == nullptr);
      CHECK(body.stringOr("prompt_cache_key") == "cf-responses-session");
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 1 &&
            tools->asArray()[0].boolOr("strict", false));
    }
  }
}

void testP05Matrix() {
  auto makeUserRequest = []() {
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    return request;
  };

  // OpenAI Completions: grammar custom tool, strict JSON schema transform,
  // Anthropic cache_control matrix, prompt cache key/retention, custom replay.
  {
    ProviderConfig provider;
    provider.id = "openrouter";
    provider.baseUrl = "https://example.com/v1";
    provider.api = "openai-completions";
    provider.apiKey = "k";
    Model model;
    model.id = "anthropic/claude-test";
    model.provider = "openrouter";
    model.api = "openai-completions";
    model.maxTokens = 256;
    model.raw = Json::object();
    model.raw.set("compat", Json::object({
        {"supportsOpenAIGrammarTools", true},
        {"supportsStrictMode", true},
        {"supportsLongCacheRetention", true},
    }));

    StreamRequest request = makeUserRequest();
    request.systemPrompt = "sys";
    request.sessionId = std::string(70, 'x');
    request.cacheRetention = "long";
    ToolDefinition grammarTool;
    grammarTool.name = "grammar_tool";
    grammarTool.description = "Grammar tool";
    grammarTool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"payload", Json::object({{"type", "string"}})}})},
        {"required", Json::array({Json("payload")})},
    });
    grammarTool.constrainedSampling = Json::object({
        {"type", "grammar"},
        {"variants", Json::object({{"openai_lark", "start: /[a-z]+/"}})},
    });
    ToolDefinition strictTool;
    strictTool.name = "strict_tool";
    strictTool.description = "Strict tool";
    strictTool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"path", Json::object({{"type", "string"}})}})},
    });
    strictTool.constrainedSampling = Json::object({
        {"type", "json_schema"},
        {"strict", "require"},
    });
    request.tools = {grammarTool, strictTool};

    auto adapter = createProtocolAdapter("openai-completions");
    CHECK(adapter != nullptr);
    if (adapter) {
      PreparedRequest prepared = adapter->buildRequest(provider, model, request);
      std::string error;
      Json body = Json::parse(prepared.body, &error);
      CHECK(error.empty());
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 2);
      if (tools && tools->isArray() && tools->asArray().size() == 2) {
        const Json& custom = tools->asArray()[0];
        CHECK_EQ(custom.stringOr("type"), std::string("custom"));
        const Json* customObj = custom.find("custom");
        CHECK(customObj && customObj->isObject());
        if (customObj && customObj->isObject()) {
          CHECK_EQ(customObj->stringOr("name"), std::string("grammar_tool"));
          const Json* format = customObj->find("format");
          CHECK(format && format->isObject());
          if (format && format->isObject()) {
            CHECK_EQ(format->stringOr("type"), std::string("grammar"));
            const Json* grammar = format->find("grammar");
            CHECK(grammar && grammar->isObject());
            if (grammar && grammar->isObject()) {
              CHECK_EQ(grammar->stringOr("syntax"), std::string("lark"));
              CHECK_EQ(grammar->stringOr("definition"), std::string("start: /[a-z]+/"));
            }
          }
        }
        const Json& fn = tools->asArray()[1];
        CHECK_EQ(fn.stringOr("type"), std::string("function"));
        const Json* fnObj = fn.find("function");
        CHECK(fnObj && fnObj->isObject());
        if (fnObj && fnObj->isObject()) {
          CHECK(fnObj->boolOr("strict", false));
          const Json* params = fnObj->find("parameters");
          CHECK(params && params->isObject());
          if (params && params->isObject()) {
            CHECK(params->find("additionalProperties") && params->find("additionalProperties")->isBool() &&
                  !params->find("additionalProperties")->asBool());
            const Json* required = params->find("required");
            CHECK(required && required->isArray() && required->asArray().size() == 1 &&
                  required->asArray()[0].asString() == "path");
            const Json* props = params->find("properties");
            const Json* path = props && props->isObject() ? props->find("path") : nullptr;
            CHECK(path && path->isObject() && path->find("anyOf") && path->find("anyOf")->isArray());
          }
        }
        const Json* cache = tools->asArray()[1].find("cache_control");
        CHECK(cache && cache->isObject() && cache->stringOr("type") == "ephemeral" &&
              cache->stringOr("ttl") == "1h");
      }
      const Json* messages = body.find("messages");
      CHECK(messages && messages->isArray() && messages->asArray().size() >= 2);
      if (messages && messages->isArray() && messages->asArray().size() >= 2) {
        const Json& sys = messages->asArray()[0];
        const Json* sysContent = sys.find("content");
        CHECK(sysContent && sysContent->isArray() && !sysContent->asArray().empty() &&
              sysContent->asArray()[0].find("cache_control"));
        const Json& user = messages->asArray().back();
        const Json* userContent = user.find("content");
        CHECK(userContent && userContent->isArray() && !userContent->asArray().empty() &&
              userContent->asArray()[0].find("cache_control"));
      }
      CHECK(body.find("prompt_cache_key"));
      if (body.find("prompt_cache_key")) {
        CHECK_EQ(body.find("prompt_cache_key")->asString(), std::string(64, 'x'));
      }
      CHECK_EQ(body.stringOr("prompt_cache_retention"), std::string("24h"));

      auto decoder = adapter->createDecoderForRequest(provider, model, request);
      CHECK(decoder != nullptr);
      if (decoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        auto send = [&](const std::string& data) {
          SseEvent event;
          event.data = data;
          decoder->onSse(event, sink);
        };
        send(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_g","type":"custom","custom":{"name":"grammar_tool","input":"abc"}}]}}]})");
        send(R"({"choices":[{"delta":{},"finish_reason":"tool_calls"}]})");
        decoder->finish(sink);
        const AssistantMessage& msg = decoder->message();
        CHECK_EQ(msg.stopReason, StopReason::ToolUse);
        CHECK_EQ(msg.content.size(), static_cast<size_t>(1));
        if (msg.content.size() == 1) {
          CHECK_EQ(msg.content[0].arguments.dump(), std::string("{\"payload\":\"abc\"}"));
        }
        std::string argsDeltas;
        for (const auto& ev : events) {
          if (ev.type == StreamEvent::Type::ToolCallDelta) argsDeltas += ev.delta;
        }
        CHECK_EQ(argsDeltas, std::string("{\"payload\":\"abc\"}"));
      }

      // Assistant grammar tool replay uses custom tool calls.
      StreamRequest replay = request;
      ChatMessage assistant;
      assistant.role = "assistant";
      assistant.content.push_back(ContentBlock::makeText("calling"));
      assistant.content.push_back(ContentBlock::makeToolCall(
          "call_g", "grammar_tool", Json::object({{"payload", "abc"}})));
      replay.messages.push_back(assistant);
      ChatMessage tool;
      tool.role = "toolResult";
      tool.toolCallId = "call_g";
      tool.toolName = "grammar_tool";
      tool.content.push_back(ContentBlock::makeText("ok"));
      replay.messages.push_back(tool);
      PreparedRequest replayPrepared = adapter->buildRequest(provider, model, replay);
      Json replayBody = Json::parse(replayPrepared.body);
      const Json* replayMessages = replayBody.find("messages");
      bool foundCustom = false;
      if (replayMessages && replayMessages->isArray()) {
        for (const auto& message : replayMessages->asArray()) {
          if (!message.isObject() || message.stringOr("role") != "assistant") continue;
          const Json* calls = message.find("tool_calls");
          if (!calls || !calls->isArray() || calls->asArray().empty()) continue;
          const Json& call = calls->asArray()[0];
          const Json* custom = call.find("custom");
          if (call.stringOr("type") == "custom" && custom && custom->isObject() &&
              custom->stringOr("input") == "abc") {
            foundCustom = true;
          }
        }
      }
      CHECK(foundCustom);

      // cacheRetention none drops markers, prompt cache and affinity headers.
      StreamRequest uncached = request;
      uncached.cacheRetention = "none";
      PreparedRequest uncachedPrepared = adapter->buildRequest(provider, model, uncached);
      Json uncachedBody = Json::parse(uncachedPrepared.body);
      CHECK(uncachedBody.find("prompt_cache_key") == nullptr);
      CHECK(uncachedBody.find("prompt_cache_retention") == nullptr);
      const Json* uncachedTools = uncachedBody.find("tools");
      if (uncachedTools && uncachedTools->isArray() && uncachedTools->asArray().size() == 2) {
        CHECK(uncachedTools->asArray()[1].find("cache_control") == nullptr);
      }
      for (const auto& header : uncachedPrepared.headers) {
        CHECK(header.first != "session_id" && header.first != "x-client-request-id" &&
              header.first != "x-session-affinity" && header.first != "x-session-id");
      }

      // Strict "prefer" falls back to non-strict when the schema is unsupported;
      // "require" throws a readable tool-specific error.
      ToolDefinition refTool;
      refTool.name = "ref_tool";
      refTool.description = "Ref";
      refTool.parameters = Json::object({
          {"type", "object"},
          {"properties", Json::object({{"x", Json::object({{"$ref", "#/$defs/x"}})}})},
          {"$defs", Json::object({{"x", Json::object({{"type", "string"}})}})},
      });
      refTool.constrainedSampling = Json::object({{"type", "json_schema"}, {"strict", "prefer"}});
      StreamRequest preferRequest = makeUserRequest();
      preferRequest.tools = {refTool};
      Json preferBody = Json::parse(adapter->buildRequest(provider, model, preferRequest).body);
      const Json* preferTools = preferBody.find("tools");
      if (preferTools && preferTools->isArray() && !preferTools->asArray().empty()) {
        const Json* fn = preferTools->asArray()[0].find("function");
        CHECK(fn && !fn->boolOr("strict", true));
      }
      refTool.constrainedSampling = Json::object({{"type", "json_schema"}, {"strict", "require"}});
      StreamRequest requireRequest = makeUserRequest();
      requireRequest.tools = {refTool};
      bool threw = false;
      try {
        adapter->buildRequest(provider, model, requireRequest);
      } catch (const std::exception& ex) {
        threw = std::string(ex.what()).find("requires JSON-schema constrained sampling") != std::string::npos;
      }
      CHECK(threw);
    }
  }

  // OpenAI Responses: custom_tool_call streaming/replay, strict tools, prompt cache.
  {
    ProviderConfig provider;
    provider.id = "openai";
    provider.baseUrl = "https://api.openai.com/v1";
    provider.api = "openai-responses";
    provider.apiKey = "sk-test";
    Model model;
    model.id = "gpt-5-test";
    model.provider = "openai";
    model.api = "openai-responses";
    model.maxTokens = 256;
    model.raw = Json::object();
    model.raw.set("compat", Json::object({
        {"supportsOpenAIGrammarTools", true},
        {"supportsStrictMode", true},
        {"supportsLongCacheRetention", true},
    }));
    StreamRequest request = makeUserRequest();
    request.systemPrompt = "sys";
    request.sessionId = std::string(70, 'x');
    request.cacheRetention = "long";
    ToolDefinition grammarTool;
    grammarTool.name = "grammar_tool";
    grammarTool.description = "Grammar tool";
    grammarTool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"payload", Json::object({{"type", "string"}})}})},
        {"required", Json::array({Json("payload")})},
    });
    grammarTool.constrainedSampling = Json::object({
        {"type", "grammar"},
        {"variants", Json::object({{"openai_regex", "^[a-z]+$"}})},
    });
    ToolDefinition strictTool;
    strictTool.name = "strict_tool";
    strictTool.description = "Strict tool";
    strictTool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"path", Json::object({{"type", "string"}})}})},
    });
    strictTool.constrainedSampling = Json::object({
        {"type", "json_schema"},
        {"strict", "require"},
    });
    request.tools = {grammarTool, strictTool};
    auto adapter = createProtocolAdapter("openai-responses");
    CHECK(adapter != nullptr);
    if (adapter) {
      PreparedRequest prepared = adapter->buildRequest(provider, model, request);
      Json body = Json::parse(prepared.body);
      CHECK_EQ(body.stringOr("prompt_cache_key"), std::string(64, 'x'));
      CHECK_EQ(body.stringOr("prompt_cache_retention"), std::string("24h"));
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && tools->asArray().size() == 2);
      if (tools && tools->isArray() && tools->asArray().size() == 2) {
        CHECK_EQ(tools->asArray()[0].stringOr("type"), std::string("custom"));
        const Json* format = tools->asArray()[0].find("format");
        CHECK(format && format->isObject() && format->stringOr("type") == "grammar" &&
              format->stringOr("syntax") == "regex");
        const Json& fn = tools->asArray()[1];
        CHECK_EQ(fn.stringOr("type"), std::string("function"));
        CHECK(fn.boolOr("strict", false));
        const Json* params = fn.find("parameters");
        CHECK(params && params->isObject() && params->find("additionalProperties") &&
              !params->find("additionalProperties")->asBool());
        const Json* props = params && params->isObject() ? params->find("properties") : nullptr;
        const Json* pathProp = props && props->isObject() ? props->find("path") : nullptr;
        CHECK(pathProp && pathProp->isObject() && pathProp->find("anyOf"));
      }

      auto decoder = adapter->createDecoderForRequest(provider, model, request);
      CHECK(decoder != nullptr);
      if (decoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        auto send = [&](const std::string& data) {
          SseEvent event;
          event.data = data;
          decoder->onSse(event, sink);
        };
        send(R"({"type":"response.created","response":{"id":"resp_1","model":"gpt-5-test"}})");
        send(R"({"type":"response.output_item.added","output_index":0,"item":{"type":"custom_tool_call","id":"ctc_1","call_id":"call_1","name":"grammar_tool","input":"he"}})");
        send(R"({"type":"response.custom_tool_call_input.delta","output_index":0,"delta":"llo"})");
        send(R"({"type":"response.custom_tool_call_input.done","output_index":0,"input":"hello"})");
        send(R"({"type":"response.output_item.done","output_index":0,"item":{"type":"custom_tool_call","id":"ctc_1","call_id":"call_1","name":"grammar_tool","input":"hello","status":"completed"}})");
        send(R"({"type":"response.completed","response":{"id":"resp_1","status":"completed","usage":{"input_tokens":10,"output_tokens":5,"total_tokens":15}}})");
        decoder->finish(sink);
        const AssistantMessage& msg = decoder->message();
        CHECK_EQ(msg.stopReason, StopReason::ToolUse);
        CHECK_EQ(msg.content.size(), static_cast<size_t>(1));
        if (msg.content.size() == 1) {
          CHECK_EQ(msg.content[0].toolCallId, std::string("call_1|ctc_1"));
          CHECK_EQ(msg.content[0].arguments.dump(), std::string("{\"payload\":\"hello\"}"));
        }
        std::string argsDeltas;
        for (const auto& ev : events) {
          if (ev.type == StreamEvent::Type::ToolCallDelta) argsDeltas += ev.delta;
        }
        CHECK_EQ(argsDeltas, std::string("{\"payload\":\"hello\"}"));
      }

      StreamRequest replay = request;
      ChatMessage assistant;
      assistant.role = "assistant";
      assistant.content.push_back(ContentBlock::makeToolCall(
          "call_1|ctc_1", "grammar_tool", Json::object({{"payload", "hello"}})));
      replay.messages.push_back(assistant);
      ChatMessage tool;
      tool.role = "toolResult";
      tool.toolCallId = "call_1|ctc_1";
      tool.toolName = "grammar_tool";
      tool.content.push_back(ContentBlock::makeText("ok"));
      replay.messages.push_back(tool);
      Json replayBody = Json::parse(adapter->buildRequest(provider, model, replay).body);
      const Json* input = replayBody.find("input");
      bool foundCall = false;
      bool foundOutput = false;
      if (input && input->isArray()) {
        for (const auto& item : input->asArray()) {
          if (!item.isObject()) continue;
          const std::string type = item.stringOr("type");
          if (type == "custom_tool_call" && item.stringOr("input") == "hello" &&
              item.stringOr("id") == "ctc_1") {
            foundCall = true;
          }
          if (type == "custom_tool_call_output" && item.stringOr("call_id") == "call_1") {
            foundOutput = true;
          }
        }
      }
      CHECK(foundCall);
      CHECK(foundOutput);
    }
  }

  // Google native: Gemini 3 VALIDATED workspace/function calling, strict tool
  // schema + const rewrite, and server-side executable code parts.
  {
    ProviderConfig provider;
    provider.id = "google";
    provider.baseUrl = "https://example.com/v1beta";
    provider.api = "google-generative-ai";
    provider.apiKey = "k";
    Model model;
    model.id = "gemini-3-pro-preview";
    model.provider = "google";
    model.api = "google-generative-ai";
    model.maxTokens = 256;
    StreamRequest request = makeUserRequest();
    ToolDefinition strictTool;
    strictTool.name = "strict_tool";
    strictTool.description = "Strict";
    strictTool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"x", Json::object({{"type", "string"}})}})},
        {"required", Json::array({Json("x")})},
    });
    strictTool.constrainedSampling = Json::object({{"type", "json_schema"}, {"strict", "require"}});
    ToolDefinition constTool;
    constTool.name = "const_tool";
    constTool.description = "Const";
    constTool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{"mode", Json::object({{"const", "fast"}})}})},
    });
    request.tools = {strictTool, constTool};
    auto adapter = createProtocolAdapter("google-generative-ai");
    CHECK(adapter != nullptr);
    if (adapter) {
      Json body = Json::parse(adapter->buildRequest(provider, model, request).body);
      const Json* toolConfig = body.find("toolConfig");
      CHECK(toolConfig && toolConfig->isObject());
      if (toolConfig && toolConfig->isObject()) {
        const Json* fcc = toolConfig->find("functionCallingConfig");
        CHECK(fcc && fcc->isObject() && fcc->stringOr("mode") == "VALIDATED");
      }
      const Json* tools = body.find("tools");
      CHECK(tools && tools->isArray() && !tools->asArray().empty());
      if (tools && tools->isArray() && !tools->asArray().empty()) {
        const Json* decls = tools->asArray()[0].find("functionDeclarations");
        CHECK(decls && decls->isArray() && decls->asArray().size() == 2);
        if (decls && decls->isArray() && decls->asArray().size() == 2) {
          const Json* strictParams = decls->asArray()[0].find("parametersJsonSchema");
          CHECK(strictParams && strictParams->isObject() &&
                strictParams->find("additionalProperties") &&
                !strictParams->find("additionalProperties")->asBool());
          const Json* constParams = decls->asArray()[1].find("parametersJsonSchema");
          const Json* props = constParams && constParams->isObject() ? constParams->find("properties") : nullptr;
          const Json* mode = props && props->isObject() ? props->find("mode") : nullptr;
          const Json* enumVal = mode && mode->isObject() ? mode->find("enum") : nullptr;
          CHECK(enumVal && enumVal->isArray() && enumVal->asArray().size() == 1 &&
                enumVal->asArray()[0].asString() == "fast");
          CHECK(mode && mode->isObject() && !mode->find("const"));
        }
      }

      auto decoder = adapter->createDecoder(model);
      CHECK(decoder != nullptr);
      if (decoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        SseEvent event;
        event.data = R"JSON({"candidates":[{"content":{"parts":[{"executableCode":{"language":"python","code":"print(1)"}},{"codeExecutionResult":{"outcome":"OUTCOME_OK","output":"1"}},{"text":"done"}]},"finishReason":"STOP"}]})JSON";
        decoder->onSse(event, sink);
        decoder->finish(sink);
        const AssistantMessage& msg = decoder->message();
        CHECK_EQ(msg.stopReason, StopReason::Stop);
        std::string allText;
        for (const auto& block : msg.content) {
          if (block.type == ContentType::Text) allText += block.text;
        }
        CHECK(allText.find("```python") != std::string::npos);
        CHECK(allText.find("print(1)") != std::string::npos);
        CHECK(allText.find("done") != std::string::npos);
        CHECK(allText.find("1") != std::string::npos);
      }
    }
  }

  // Google Interactions: server-side tool steps are not shown, and final 429
  // allowance errors are not retried.
  {
    ProviderConfig provider;
    provider.id = "google-ai-ultra";
    provider.baseUrl = "https://google.example/v1beta";
    provider.api = "google-interactions";
    provider.apiKey = "token";
    provider.headers.emplace_back("Authorization", "Bearer token");
    Model model;
    model.id = "gemini-4-hydrogen";
    model.provider = "google-ai-ultra";
    model.api = "google-interactions";
    model.reasoning = true;
    StreamRequest request = makeUserRequest();
    auto adapter = createProtocolAdapter("google-interactions");
    CHECK(adapter != nullptr);
    if (adapter) {
      auto decoder = adapter->createDecoder(model);
      CHECK(decoder != nullptr);
      if (decoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        auto send = [&](const std::string& data) {
          SseEvent event;
          event.data = data;
          decoder->onSse(event, sink);
        };
        send(R"({"event_type":"step.start","index":0,"step":{"type":"google_search_call"}})");
        send(R"({"event_type":"step.delta","index":0,"delta":{"type":"text","text":"search-result"}})");
        send(R"({"event_type":"step.stop","index":0})");
        send(R"({"event_type":"step.start","index":1,"step":{"type":"model_output"}})");
        send(R"({"event_type":"step.delta","index":1,"delta":{"type":"text","text":" answer"}})");
        send(R"({"event_type":"step.stop","index":1})");
        send(R"({"event_type":"interaction.completed","interaction":{"id":"int_1","status":"completed"}})");
        decoder->finish(sink);
        const AssistantMessage& msg = decoder->message();
        CHECK_EQ(msg.stopReason, StopReason::Stop);
        std::string allText;
        for (const auto& block : msg.content) {
          if (block.type == ContentType::Text) allText += block.text;
        }
        CHECK(allText.find("search-result") == std::string::npos);
        CHECK(allText.find("answer") != std::string::npos);
      }
      HttpResult allowance;
      allowance.status = 429;
      allowance.body = R"({"error":{"message":"You've reached your monthly Google AI Ultra allowance in third-party apps.","details":[{"@type":"type.googleapis.com/google.rpc.QuotaFailure","violations":[{"quotaId":"GoogleUltra_Month","quotaValue":"100"}]}]}})";
      allowance.headers.emplace_back("Retry-After", "600");
      std::string formatted = adapter->formatHttpError(allowance);
      CHECK(formatted.find("Resets in") != std::string::npos);
      CHECK(adapter->shouldSkipHttpRetry(allowance, formatted));
      HttpResult minute;
      minute.status = 429;
      minute.body = R"JSON({"error":{"message":"rate limit exceeded (tokens per minute)"}})JSON";
      std::string minuteFormatted = adapter->formatHttpError(minute);
      CHECK(!adapter->shouldSkipHttpRetry(minute, minuteFormatted));

      HttpResult unsupported;
      unsupported.status = 400;
      unsupported.body = R"JSON({"error":{"message":"Function is not supported for per-user quota."}})JSON";
      std::string unsupportedFormatted = adapter->formatHttpError(unsupported);
      CHECK(unsupportedFormatted.find("not available on the Google AI Ultra plan") != std::string::npos);

      HttpResult scopes;
      scopes.status = 403;
      scopes.body = R"JSON({"error":{"message":"Request had insufficient authentication scopes."}})JSON";
      CHECK(adapter->formatHttpError(scopes).find("Run /login to sign in again.") != std::string::npos);

      HttpResult scopeReason;
      scopeReason.status = 403;
      scopeReason.body = R"JSON({"error":{"message":"denied","details":[{"@type":"type.googleapis.com/google.rpc.ErrorInfo","reason":"ACCESS_TOKEN_SCOPE_INSUFFICIENT"}]}})JSON";
      CHECK(adapter->formatHttpError(scopeReason).find("Run /login to sign in again.") != std::string::npos);

      HttpResult disabled;
      disabled.status = 403;
      disabled.body = R"JSON({"error":{"message":"denied","details":[{"@type":"type.googleapis.com/google.rpc.ErrorInfo","reason":"SERVICE_DISABLED"}]}})JSON";
      CHECK(adapter->formatHttpError(disabled).find("Google AI Ultra plan is currently unavailable") !=
            std::string::npos);

      HttpResult upgrade;
      upgrade.status = 402;
      upgrade.body = R"JSON({"error":{"message":"payment required"}})JSON";
      std::string upgradeFormatted = adapter->formatHttpError(upgrade);
      CHECK(upgradeFormatted.find("Upgrade at https://ai.dev/ultra") != std::string::npos);
    }
  }

  // Google native compat: disabled thinking fallback, thought signatures,
  // image downgrade and finish-reason mapping.
  {
    ProviderConfig provider;
    provider.id = "google";
    provider.baseUrl = "https://generativelanguage.googleapis.com/v1beta";
    provider.api = "google-generative-ai";
    provider.apiKey = "key";
    Model model;
    model.id = "gemini-3-pro";
    model.provider = "google";
    model.api = "google-generative-ai";
    model.reasoning = true;
    model.maxTokens = 4096;
    model.input = {"text"};
    model.raw.set("thinkingLevelMap",
                  Json::parse(R"({"off":null,"minimal":null})"));
    auto adapter = createProtocolAdapter("google-generative-ai");
    CHECK(adapter != nullptr);
    if (adapter) {
      // Empty effort means disabled; when off/minimal are unsupported, clamp
      // upward to low and send an explicit thinkingLevel.
      StreamRequest request = makeUserRequest();
      PreparedRequest prepared = adapter->buildRequest(provider, model, request);
      Json body = Json::parse(prepared.body);
      const Json* generation = body.find("generationConfig");
      const Json* thinking = generation ? generation->find("thinkingConfig") : nullptr;
      CHECK(thinking && thinking->stringOr("thinkingLevel") == "LOW");

      // Invalid base64 signatures are dropped; cross-model thinking is dropped;
      // same-model valid signatures are retained. Unsupported images become
      // placeholders.
      ChatMessage assistant;
      assistant.role = "assistant";
      assistant.content.push_back(ContentBlock::makeThinking("same-model thought"));
      assistant.content.back().thinkingSignature = "YWJj";
      assistant.content.push_back(ContentBlock::makeText("visible"));
      assistant.content.back().thinkingSignature = "not base64!";
      request.messages.clear();
      request.messages.push_back(assistant);
      ChatMessage user;
      user.role = "user";
      user.content.push_back(ContentBlock::makeText("look"));
      user.content.push_back(ContentBlock::makeImage("aGVsbG8=", "image/png"));
      request.messages.push_back(user);
      body = Json::parse(adapter->buildRequest(provider, model, request).body);
      const Json* contents = body.find("contents");
      CHECK(contents && contents->isArray() && contents->asArray().size() == 2);
      if (contents && contents->isArray() && contents->asArray().size() == 2) {
        const Json& modelParts = contents->asArray()[0].find("parts")->asArray()[0];
        CHECK(modelParts.boolOr("thought", false));
        CHECK(modelParts.stringOr("thoughtSignature") == "YWJj");
        const Json& textPart = contents->asArray()[0].find("parts")->asArray()[1];
        CHECK(textPart.find("thoughtSignature") == nullptr);
        bool foundPlaceholder = false;
        for (const auto& part : contents->asArray()[1].find("parts")->asArray()) {
          if (part.stringOr("text").find("image omitted: model does not support images") !=
              std::string::npos) {
            foundPlaceholder = true;
          }
        }
        CHECK(foundPlaceholder);
      }

      auto decoder = adapter->createDecoder(model);
      CHECK(decoder != nullptr);
      if (decoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        SseEvent prompt;
        prompt.data = R"({"promptFeedback":{"blockReason":"SAFETY","safetyRatings":[{"category":"HARM_CATEGORY_HATE_SPEECH","probability":"HIGH"}]}})";
        decoder->onSse(prompt, sink);
        decoder->finish(sink);
        const std::string message = decoder->message().errorMessage.value_or("");
        CHECK(message.find("Google prompt blocked: SAFETY") != std::string::npos);
        CHECK(message.find("Safety rating: HARM_CATEGORY_HATE_SPEECH (HIGH)") !=
              std::string::npos);
      }
      auto finishDecoder = adapter->createDecoder(model);
      if (finishDecoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        SseEvent finish;
        finish.data = R"({"candidates":[{"finishReason":"PROHIBITED_CONTENT"}]})";
        finishDecoder->onSse(finish, sink);
        finishDecoder->finish(sink);
        CHECK_EQ(finishDecoder->message().stopReason, StopReason::Error);
        CHECK(finishDecoder->message().errorMessage.value_or("").find("PROHIBITED_CONTENT") !=
              std::string::npos);
      }
      auto unknownFinishDecoder = adapter->createDecoder(model);
      if (unknownFinishDecoder) {
        std::vector<RecordedEvent> events;
        auto sink = recordSink(events);
        SseEvent finish;
        finish.data = R"({"candidates":[{"finishReason":"NEW_REASON"}]})";
        unknownFinishDecoder->onSse(finish, sink);
        unknownFinishDecoder->finish(sink);
        CHECK_EQ(unknownFinishDecoder->message().stopReason, StopReason::Error);
        CHECK(unknownFinishDecoder->message().errorMessage.value_or("").find("Unhandled stop reason") !=
              std::string::npos);
      }
    }
  }

  // Provider error classification edges.
  {
    CHECK(isRetryableErrorMessage("Invalid key ERR_EPIPE_ID") == false);
    CHECK(isRetryableErrorMessage("write EPIPE") == true);
    CHECK(isRetryableErrorMessage("connect ETIMEDOUT 140.82.113.3:443") == true);
    CHECK(isRetryableErrorMessage("Throttling error: Too many tokens, please wait before trying again."));
    CHECK(isRetryableErrorMessage("Validation error: unexpected Throttling error: prefix") == false);
    AssistantMessage overflow;
    overflow.stopReason = StopReason::Error;
    overflow.provider = "anthropic";
    overflow.errorMessage = R"(413 {"error":{"type":"request_too_large","message":"Request exceeds the maximum size"}})";
    CHECK(isContextOverflow(overflow, 200000));
    overflow.errorMessage = "xrequest_too_largey";
    CHECK(!isContextOverflow(overflow, 200000));
  }
}

void testOpenAIThinkingFormatsAndCompat() {
  auto adapter = createProtocolAdapter("openai-completions");
  CHECK(adapter != nullptr);
  if (!adapter) return;

  auto providerFor = [](const std::string& id, const std::string& baseUrl) {
    ProviderConfig provider;
    provider.id = id;
    provider.baseUrl = baseUrl;
    provider.api = "openai-completions";
    provider.apiKey = "test-key";
    return provider;
  };
  auto modelFor = [](const std::string& id, const std::string& provider, const Json& compat,
                     const Json& map, bool reasoning = true) {
    Model model;
    model.id = id;
    model.provider = provider;
    model.api = "openai-completions";
    model.maxTokens = 16384;
    model.contextWindow = 128000;
    model.reasoning = reasoning;
    if (!compat.asObject().empty()) model.raw.set("compat", compat);
    if (!map.asObject().empty()) model.raw.set("thinkingLevelMap", map);
    return model;
  };
  auto build = [&](const ProviderConfig& provider, const Model& model,
                   const std::string& effort, int64_t maxTokens = 0) {
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    request.reasoningEffort = effort;
    request.maxTokens = maxTokens;
    std::string parseError;
    Json body = Json::parse(adapter->buildRequest(provider, model, request).body, &parseError);
    CHECK(parseError.empty());
    return body;
  };

  // Default deepseek detection: thinking enabled/disabled and strict off map.
  {
    auto provider = providerFor("deepseek", "https://api.deepseek.com/v1");
    auto model = modelFor("deepseek-reasoner", "deepseek",
                          Json::object(),
                          Json::object({{"high", "max"}}));
    Json body = build(provider, model, "high");
    const Json* thinking = body.find("thinking");
    CHECK(thinking && thinking->stringOr("type") == "enabled");
    CHECK(body.stringOr("reasoning_effort") == "max");
    body = build(provider, model, "");
    thinking = body.find("thinking");
    CHECK(thinking && thinking->stringOr("type") == "disabled");

    auto nullOffModel = modelFor("deepseek-reasoner", "deepseek", Json::object(),
                                 Json::object({{"off", nullptr}}));
    body = build(provider, nullOffModel, "");
    CHECK(body.find("thinking") == nullptr);

    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content.push_back(ContentBlock::makeThinking("plan"));
    assistant.content.push_back(ContentBlock::makeText("answer"));
    request.messages.push_back(assistant);
    request.reasoningEffort = "high";
    Json bodyWithAssistant = Json::parse(adapter->buildRequest(provider, model, request).body);
    const Json* messages = bodyWithAssistant.find("messages");
    CHECK(messages && messages->isArray() && messages->asArray().size() == 2);
    if (messages && messages->isArray() && messages->asArray().size() == 2) {
      CHECK_EQ(messages->asArray()[1].stringOr("reasoning_content"), std::string("plan"));
    }
  }

  // zai: default supportsReasoningEffort is false; explicit override + null map strictness.
  {
    auto provider = providerFor("zai", "https://api.z.ai/v1");
    auto model = modelFor("glm-4", "zai", Json::object(), Json::object());
    Json body = build(provider, model, "high");
    const Json* thinking = body.find("thinking");
    CHECK(thinking && thinking->stringOr("type") == "enabled" &&
          thinking->find("clear_thinking") && thinking->find("clear_thinking")->isBool() &&
          !thinking->boolOr("clear_thinking", true));
    CHECK(body.find("reasoning_effort") == nullptr);
    body = build(provider, model, "");
    thinking = body.find("thinking");
    CHECK(thinking && thinking->stringOr("type") == "disabled");

    auto strictModel = modelFor(
        "glm-4", "zai",
        Json::object({{"thinkingFormat", "zai"}, {"supportsReasoningEffort", true}}),
        Json::object({{"high", nullptr}, {"off", "low"}}));
    body = build(provider, strictModel, "high");
    CHECK(body.find("reasoning_effort") == nullptr);
    body = build(provider, strictModel, "");
    CHECK(body.find("reasoning") == nullptr);
  }

  // qwen: enable_thinking and reasoning_effort mapping.
  {
    auto provider = providerFor("qwen", "https://dashscope.example/v1");
    auto model = modelFor("qwen3", "qwen",
                          Json::object({{"thinkingFormat", "qwen"}}),
                          Json::object({{"high", "medium"}}));
    Json body = build(provider, model, "high");
    CHECK(body.boolOr("enable_thinking", false));
    CHECK(body.stringOr("reasoning_effort") == "medium");
    body = build(provider, model, "");
    CHECK(!body.boolOr("enable_thinking", true));
    CHECK(body.find("reasoning_effort") == nullptr);
  }

  // chat-template: $var + omitWhenOff + mapping + clamped budget.
  {
    auto provider = providerFor("custom", "https://custom.example/v1");
    Json kwargs = Json::object({
        {"enabled", Json::object({{"$var", "thinking.enabled"}})},
        {"budget", Json::object({{"$var", "thinking.budget"}})},
        {"only_on", Json::object({{"$var", "thinking.enabled"}, {"omitWhenOff", true}})},
        {"mapped", Json::object()},
        {"raw", true}});
    auto model = modelFor("custom-1", "custom",
                          Json::object({{"thinkingFormat", "chat-template"},
                                        {"chatTemplateKwargs", kwargs}}),
                          Json::object({{"high", "H"}, {"off", "O"}}));
    Json body = build(provider, model, "high", 4096);
    const Json* values = body.find("chat_template_kwargs");
    CHECK(values && values->isObject());
    if (values && values->isObject()) {
      CHECK(values->boolOr("enabled", false));
      CHECK_EQ(values->intOr("budget", 0), static_cast<int64_t>(3072));
      CHECK(values->boolOr("only_on", false));
      CHECK(values->stringOr("mapped") == "H");
      CHECK(values->boolOr("raw", false));
    }
    body = build(provider, model, "", 4096);
    values = body.find("chat_template_kwargs");
    CHECK(values && values->isObject());
    if (values && values->isObject()) {
      CHECK(!values->boolOr("enabled", true));
      CHECK(values->find("budget") == nullptr);
      CHECK(values->find("only_on") == nullptr);
      CHECK(values->stringOr("mapped") == "O");
    }
  }

  // baseten: chat_template_args plus strict reasoning_effort including off.
  {
    auto provider = providerFor("baseten", "https://baseten.example/v1");
    Json args = Json::object({
        {"enable_thinking", Json::object({{"$var", "thinking.enabled"}})}});
    auto model = modelFor(
        "baseten-1", "baseten",
        Json::object({{"thinkingFormat", "baseten"},
                      {"supportsReasoningEffort", true},
                      {"chatTemplateArgs", args}}),
        Json::object({{"high", "high-effort"}, {"off", "none"}}));
    Json body = build(provider, model, "high");
    const Json* values = body.find("chat_template_args");
    CHECK(values && values->isObject() && values->boolOr("enable_thinking", false));
    CHECK(body.stringOr("reasoning_effort") == "high-effort");
    body = build(provider, model, "");
    values = body.find("chat_template_args");
    CHECK(values && values->isObject() && !values->boolOr("enable_thinking", true));
    CHECK(body.stringOr("reasoning_effort") == "none");
  }

  // openrouter: reasoning.effort with off fallback and explicit null suppression.
  {
    auto provider = providerFor("openrouter", "https://openrouter.ai/api/v1");
    auto model = modelFor("or-model", "openrouter", Json::object(),
                          Json::object({{"high", "xhigh-custom"}}));
    Json body = build(provider, model, "high");
    const Json* reasoning = body.find("reasoning");
    CHECK(reasoning && reasoning->stringOr("effort") == "xhigh-custom");
    body = build(provider, model, "");
    reasoning = body.find("reasoning");
    CHECK(reasoning && reasoning->stringOr("effort") == "none");

    auto nullOff = modelFor("or-model", "openrouter", Json::object(),
                            Json::object({{"off", nullptr}}));
    body = build(provider, nullOff, "");
    CHECK(body.find("reasoning") == nullptr);
  }

  // together: reasoning.enabled + strict reasoning_effort when enabled.
  {
    auto provider = providerFor("together", "https://api.together.xyz/v1");
    auto model = modelFor("together-1", "together",
                          Json::object({{"supportsReasoningEffort", true}}),
                          Json::object({{"high", "H"}}));
    Json body = build(provider, model, "high");
    const Json* reasoning = body.find("reasoning");
    CHECK(reasoning && reasoning->boolOr("enabled", false));
    CHECK(body.stringOr("reasoning_effort") == "H");
    body = build(provider, model, "");
    reasoning = body.find("reasoning");
    CHECK(reasoning && !reasoning->boolOr("enabled", true));
  }

  // string-thinking and default openai fallback with off map.
  {
    auto provider = providerFor("custom", "https://custom.example/v1");
    auto model = modelFor("string-think", "custom",
                          Json::object({{"thinkingFormat", "string-thinking"}}),
                          Json::object({{"high", "think"}, {"off", "off-str"}}));
    Json body = build(provider, model, "high");
    CHECK(body.stringOr("thinking") == "think");
    body = build(provider, model, "");
    CHECK(body.stringOr("thinking") == "off-str");

    auto openaiModel = modelFor(
        "gpt-x", "openai",
        Json::object({{"thinkingTokenBudgetField", "reasoning_budget"}}),
        Json::object({{"off", "none"}}));
    auto openaiProvider = providerFor("openai", "https://api.openai.com/v1");
    body = build(openaiProvider, openaiModel, "high", 4096);
    CHECK(body.stringOr("reasoning_effort") == "high");
    CHECK_EQ(body.intOr("reasoning_budget", 0), static_cast<int64_t>(3072));
    body = build(openaiProvider, openaiModel, "", 4096);
    CHECK(body.stringOr("reasoning_effort") == "none");
    CHECK(body.find("reasoning_budget") == nullptr);
  }

  // Extended compat fields for tool/thinking/system-message replay.
  {
    auto provider = providerFor("custom", "https://custom.example/v1");
    Json compat = Json::object({
        {"requiresToolResultName", true},
        {"requiresToolsWithToolHistory", true},
        {"zaiToolStream", true},
        {"vllmPriority", 5},
        {"requiresThinkingAsText", true},
        {"requiresAssistantAfterToolResult", true},
        {"requiresNonNullAssistantContent", true},
    });
    auto model = modelFor("compat-replay", "custom", compat, Json::object());
    ToolDefinition tool;
    tool.name = "tool_a";
    tool.description = "Tool A";
    tool.parameters = Json::object({
        {"type", "object"},
        {"properties", Json::object({{ "x", Json::object({{ "type", "string" }}) }})},
    });
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hello"));
    ChatMessage assistant;
    assistant.role = "assistant";
    assistant.content.push_back(ContentBlock::makeThinking("plan"));
    assistant.content.push_back(ContentBlock::makeToolCall("call_1", "tool_a", Json::object({{ "x", "y" }})));
    ChatMessage toolMsg;
    toolMsg.role = "toolResult";
    toolMsg.toolCallId = "call_1";
    toolMsg.toolName = "tool_a";
    toolMsg.content.push_back(ContentBlock::makeText("ok"));
    ChatMessage user2;
    user2.role = "user";
    user2.content.push_back(ContentBlock::makeText("again"));
    StreamRequest request;
    request.messages = {user, assistant, toolMsg, user2};
    request.tools = {tool};
    PreparedRequest prepared = adapter->buildRequest(provider, model, request);
    Json body = Json::parse(prepared.body);
    CHECK(body.boolOr("tool_stream", false));
    CHECK_EQ(body.intOr("priority", 0), static_cast<int64_t>(5));
    const Json* messages = body.find("messages");
    CHECK(messages && messages->isArray());
    if (messages && messages->isArray()) {
      bool foundToolName = false;
      bool foundThinkingText = false;
      bool foundBridge = false;
      for (const auto& message : messages->asArray()) {
        if (message.stringOr("role") == "tool" && message.stringOr("name") == "tool_a") {
          foundToolName = true;
        }
        if (message.stringOr("role") == "assistant") {
          const Json* content = message.find("content");
          if (content && content->isArray()) {
            for (const auto& part : content->asArray()) {
              if (part.isObject() && part.stringOr("type") == "text" &&
                  part.stringOr("text") == "plan") {
                foundThinkingText = true;
              }
            }
          } else if (content && content->isString() &&
                     content->asString() == "I have processed the tool results.") {
            foundBridge = true;
          }
        }
      }
      CHECK(foundToolName);
      CHECK(foundThinkingText);
      CHECK(foundBridge);
    }

    StreamRequest historyOnly;
    historyOnly.messages = {user, assistant, toolMsg};
    Json historyBody = Json::parse(adapter->buildRequest(provider, model, historyOnly).body);
    const Json* emptyTools = historyBody.find("tools");
    CHECK(emptyTools && emptyTools->isArray() && emptyTools->asArray().empty());

    Json systemCompat = Json::object({{"supportsMidConvoSystemMessages", false}});
    auto systemModel = modelFor("compat-system", "custom", systemCompat, Json::object(), false);
    ChatMessage midSystem;
    midSystem.role = "system";
    midSystem.content.push_back(ContentBlock::makeText("mid"));
    StreamRequest systemRequest;
    systemRequest.systemPrompt = "front";
    systemRequest.messages = {user, midSystem, user2};
    Json systemBody = Json::parse(adapter->buildRequest(provider, systemModel, systemRequest).body);
    const Json* systemMessages = systemBody.find("messages");
    CHECK(systemMessages && systemMessages->isArray() &&
          systemMessages->asArray().size() == 3);
    if (systemMessages && systemMessages->isArray() && systemMessages->asArray().size() == 3) {
      CHECK(systemMessages->asArray()[0].stringOr("role") == "system");
      CHECK(systemMessages->asArray()[0].stringOr("content").find("front") != std::string::npos);
      CHECK(systemMessages->asArray()[0].stringOr("content").find("mid") != std::string::npos);
    }

    // Explicit boundary: supportsMidConvoToolAdditions is accepted in compat data
    // but cannot be expressed by the current ChatMessage transcript model, so the
    // top-level tools list stays authoritative and no per-message tools are emitted.
    Json toolAddCompat = Json::object({
        {"supportsMidConvoSystemMessages", true},
        {"supportsMidConvoToolAdditions", true},
    });
    auto toolAddModel = modelFor("compat-tool-add", "custom", toolAddCompat, Json::object());
    StreamRequest toolAddRequest;
    toolAddRequest.systemPrompt = "front";
    toolAddRequest.messages = {user, midSystem, user2};
    toolAddRequest.tools = {tool};
    Json toolAddBody = Json::parse(adapter->buildRequest(provider, toolAddModel, toolAddRequest).body);
    const Json* topLevelTools = toolAddBody.find("tools");
    CHECK(topLevelTools && topLevelTools->isArray() && topLevelTools->asArray().size() == 1);
    if (topLevelTools && topLevelTools->isArray() && topLevelTools->asArray().size() == 1) {
      const Json* fn = topLevelTools->asArray()[0].find("function");
      CHECK(fn && fn->stringOr("name") == "tool_a");
    }
    const Json* toolAddMessages = toolAddBody.find("messages");
    CHECK(toolAddMessages && toolAddMessages->isArray() &&
          toolAddMessages->asArray().size() == 4);
    if (toolAddMessages && toolAddMessages->isArray()) {
      bool sawMidSystem = false;
      for (const auto& message : toolAddMessages->asArray()) {
        if (message.stringOr("role") == "system" &&
            message.stringOr("content").find("mid") != std::string::npos) {
          sawMidSystem = true;
          CHECK(message.find("tools") == nullptr);
        }
      }
      CHECK(sawMidSystem);
    }
  }

  // Missing finish_reason is tolerated when compat.supportsFinishReason is false.
  {
    auto provider = providerFor("custom", "https://custom.example/v1");
    auto model = modelFor("finishless", "custom",
                          Json::object({{"supportsFinishReason", false}}),
                          Json::object(), false);
    auto decoder = adapter->createDecoder(model);
    CHECK(decoder != nullptr);
    if (decoder) {
      std::vector<RecordedEvent> events;
      auto sink = recordSink(events);
      SseEvent chunk;
      chunk.data = R"({"choices":[{"delta":{"content":"hi"}}]})";
      decoder->onSse(chunk, sink);
      decoder->finish(sink);
      CHECK(decoder->message().stopReason == StopReason::Stop);
      std::string text;
      for (const auto& block : decoder->message().content) {
        if (block.type == ContentType::Text) text += block.text;
      }
      CHECK_EQ(text, std::string("hi"));
    }
  }

  // Routing compat fields.
  {
    auto provider = providerFor("openrouter", "https://openrouter.ai/api/v1");
    Json gateway = Json::object({{"only", Json::array({"baseten"})},
                                 {"order", Json::array({"baseten", "together"})}});
    auto model = modelFor(
        "routed", "openrouter",
        Json::object({{"openRouterRouting", Json::object({{"order", Json::array({"x"})}})},
                      {"vercelGatewayRouting", gateway}}),
        Json::object());
    Json body = build(provider, model, "");
    const Json* route = body.find("provider");
    CHECK(route && route->isObject());
    if (route && route->isObject()) {
      const Json* order = route->find("order");
      CHECK(order && order->isArray() && order->asArray().size() == 1 &&
            order->asArray()[0].asString() == "x");
    }
    const Json* options = body.find("providerOptions");
    const Json* gatewayOut = options ? options->find("gateway") : nullptr;
    CHECK(gatewayOut && gatewayOut->isObject());
    if (gatewayOut && gatewayOut->isObject()) {
      const Json* only = gatewayOut->find("only");
      const Json* order = gatewayOut->find("order");
      CHECK(only && only->isArray() && only->asArray().size() == 1 &&
            only->asArray()[0].asString() == "baseten");
      CHECK(order && order->isArray() && order->asArray().size() == 2);
    }
  }
}

}  // namespace

void testModelHeaderNullOverrides() {
  auto hasHeader = [](const PreparedRequest& request, const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& header : request.headers) {
      std::string actual = header.first;
      std::transform(actual.begin(), actual.end(), actual.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (actual == lower) return true;
    }
    return false;
  };
  auto findHeader = [](const PreparedRequest& request, const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& header : request.headers) {
      std::string actual = header.first;
      std::transform(actual.begin(), actual.end(), actual.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (actual == lower) return header.second;
    }
    return std::string();
  };

  ProviderConfig provider;
  provider.id = "mock";
  provider.api = "openai-completions";
  provider.baseUrl = "http://127.0.0.1:1/v1";
  provider.apiKey = "secret-key";
  provider.authScheme = "bearer";

  auto model = modelFromJsonEntry(
      Json::parse(R"({
        "id": "null-header-model",
        "name": "Null Header Model",
        "api": "openai-completions",
        "provider": "mock",
        "baseUrl": "http://127.0.0.1:1/v1",
        "input": ["text"],
        "headers": {"Authorization": null, "User-Agent": null, "X-Keep": "yes"}
      })"),
      "mock", "openai-completions", "http://127.0.0.1:1/v1");
  CHECK(model.rawCompact);
  CHECK_EQ(model.headers.size(), static_cast<size_t>(1));
  auto openai = createProtocolAdapter("openai-completions");
  CHECK(openai != nullptr);
  if (openai) {
    StreamRequest request;
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    PreparedRequest prepared = openai->buildRequest(provider, model, request);
    CHECK(!hasHeader(prepared, "authorization"));
    CHECK(!hasHeader(prepared, "user-agent"));
    CHECK_EQ(findHeader(prepared, "x-keep"), std::string("yes"));
  }

  // Mistral uses the same model-level null suppression, including x-affinity
  // (null suppresses automatic affinity injection, matching upstream).
  ProviderConfig mistralProvider = provider;
  mistralProvider.id = "mistral";
  mistralProvider.api = "mistral-conversations";
  mistralProvider.baseUrl = "http://127.0.0.1:1";
  auto mistral = modelFromJsonEntry(
      Json::parse(R"({
        "id": "null-header-mistral",
        "name": "Null Header Mistral",
        "api": "mistral-conversations",
        "provider": "mistral",
        "baseUrl": "http://127.0.0.1:1",
        "input": ["text"],
        "headers": {"Authorization": null, "X-Affinity": null, "X-Model": "yes"}
      })"),
      "mistral", "mistral-conversations", "http://127.0.0.1:1");
  auto mistralAdapter = createProtocolAdapter("mistral-conversations");
  CHECK(mistralAdapter != nullptr);
  if (mistralAdapter) {
    StreamRequest request;
    request.sessionId = "sess-null-header";
    ChatMessage user;
    user.role = "user";
    user.content.push_back(ContentBlock::makeText("hi"));
    request.messages.push_back(user);
    PreparedRequest prepared = mistralAdapter->buildRequest(mistralProvider, mistral, request);
    CHECK(!hasHeader(prepared, "authorization"));
    CHECK(!hasHeader(prepared, "x-affinity"));
    CHECK_EQ(findHeader(prepared, "x-model"), std::string("yes"));
  }
}

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: test_ai_client <base-url>\n";
    return 2;
  }
  const std::string baseUrl = argv[1];
  testOpenAiCompletions(baseUrl);
  testAnthropicMessages(baseUrl);
  testGoogleGenerativeAi(baseUrl);
  testGoogleVertex(baseUrl);
  testGoogleVertexAdc(baseUrl);
  testGoogleInteractions(baseUrl);
  testOpenAiResponses(baseUrl);
  testOpenAiCodexResponses(baseUrl);
  testOpenAiCodexWebSocket(baseUrl);
  testIdentityBuildRequest();
  testModelHeaderNullOverrides();
  testBedrockSigV4(baseUrl);
  testBedrockBearer(baseUrl);
  testBedrockErrorAndMissingCredentials(baseUrl);
  testAwsCredentialChain(baseUrl);
  testAzureAuth(baseUrl);
  testAzureResponses(baseUrl);
  testAzureCompletions(baseUrl);
  testMistralConversations(baseUrl);
  testPiMessages(baseUrl);
  testCloudflare();
  testLlamaCpp(baseUrl);
  testHttpError(baseUrl);
  testSinkCancellation(baseUrl);
  testOAuthHelpers();
  testOAuthToken(baseUrl);
  testOAuthCallback();
  testDevicePoll();
  testImageGeneration(baseUrl);
  testClassification(baseUrl);
  testMediaModelRegistry();
  testProviderCompatMatrix();
  testProviderRetry(baseUrl);
  testP05Matrix();
  testProviderRemainingEdges(baseUrl);
  testOpenAIThinkingFormatsAndCompat();
  if (failures == 0) {
    std::cout << "ai mock SSE tests passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
