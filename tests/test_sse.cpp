#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/ai/sse.hpp"
#include "pi/ai/types.hpp"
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
                << #a << " == " << #b << "\n";                                   \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

#define CHECK_NEAR(a, b)                                                         \
  do {                                                                           \
    double _a = (a);                                                             \
    double _b = (b);                                                             \
    if (std::fabs(_a - _b) > 1e-9) {                                             \
      std::cerr << "CHECK_NEAR failed at " << __FILE__ << ":" << __LINE__ << ": "\
                << #a << "=" << _a << " vs " << #b << "=" << _b << "\n";         \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

void testSseBasicFraming() {
  SseParser parser;
  std::string stream =
      ": comment line\n"
      "event: message_start\n"
      "data: {\"a\":1}\n"
      "id: 42\n"
      "\n"
      "data: line1\n"
      "data: line2\n"
      "\n"
      "data:no-space\n"
      "\n";
  // Feed one byte at a time to verify incremental handling.
  std::vector<SseEvent> events;
  for (char c : stream) {
    auto batch = parser.feed(std::string_view(&c, 1));
    events.insert(events.end(), batch.begin(), batch.end());
  }
  auto tail = parser.end();
  events.insert(events.end(), tail.begin(), tail.end());
  CHECK_EQ(events.size(), static_cast<size_t>(3));
  if (events.size() == 3) {
    CHECK_EQ(events[0].event, std::string("message_start"));
    CHECK_EQ(events[0].data, std::string("{\"a\":1}"));
    CHECK_EQ(events[0].id, std::string("42"));
    CHECK_EQ(events[1].event, std::string(""));
    CHECK_EQ(events[1].data, std::string("line1\nline2"));
    CHECK_EQ(events[2].data, std::string("no-space"));
  }
}

void testSseCrLfAndUnicodeSeparators() {
  SseParser parser;
  // U+2028 / U+2029 inside a JSON string must stay in the same record.
  std::string payload = "{\"text\":\"a\xE2\x80\xA8\x62\xE2\x80\xA9""c\"}";
  std::string stream = "event: delta\r\ndata: " + payload + "\r\n\r\n";
  auto events = parser.feed(stream);
  auto tail = parser.end();
  events.insert(events.end(), tail.begin(), tail.end());
  CHECK_EQ(events.size(), static_cast<size_t>(1));
  if (events.size() == 1) {
    CHECK_EQ(events[0].event, std::string("delta"));
    CHECK_EQ(events[0].data, payload);
  }
}

void testSseEofFlush() {
  SseParser parser;
  auto events = parser.feed("data: tail");
  CHECK(events.empty());
  auto tail = parser.end();
  CHECK_EQ(tail.size(), static_cast<size_t>(1));
  if (tail.size() == 1) CHECK_EQ(tail[0].data, std::string("tail"));
}

void testJsonRoundTrip() {
  Json value = Json::parse(
      "{\"z\":1,\"a\":[true,false,null,1.5,\"hi\\n\\u2028\"],\"obj\":{\"k\":\"v\"}}");
  CHECK(value.isObject());
  CHECK_EQ(value.at("z").asInt(), static_cast<int64_t>(1));
  CHECK(value.at("a").isArray());
  CHECK_EQ(value.at("a").asArray().size(), static_cast<size_t>(5));
  CHECK_EQ(value.at("a").asArray()[3].asDouble(), 1.5);
  CHECK_EQ(value.at("a").asArray()[4].asString(), std::string("hi\n\xE2\x80\xA8"));
  // Round-trip and check key order is preserved.
  Json reparsed = Json::parse(value.dump());
  CHECK_EQ(reparsed.dump(), value.dump());
  CHECK(reparsed.dump().find("\"z\":1,\"a\":") == 1);

  std::string error;
  Json bad = Json::parse("{not json", &error);
  CHECK(!error.empty());
  CHECK(bad.isNull());
}

void testCostCalculation() {
  Model model;
  model.id = "m";
  model.cost.input = 2.0;
  model.cost.output = 8.0;
  model.cost.cacheRead = 0.5;
  model.cost.cacheWrite = 1.0;

  Usage usage;
  usage.input = 90;
  usage.output = 20;
  usage.cacheRead = 10;
  usage.cacheWrite = 0;
  applyCost(model, usage);
  CHECK_NEAR(usage.cost.input, 0.00018);
  CHECK_NEAR(usage.cost.output, 0.00016);
  CHECK_NEAR(usage.cost.cacheRead, 0.000005);
  CHECK_NEAR(usage.cost.total, 0.000345);

  Usage withWrite;
  withWrite.input = 0;
  withWrite.cacheWrite = 1000000;
  withWrite.cacheWrite1h = 500000;
  applyCost(model, withWrite);
  // 0.5M short writes at $1/M + 0.5M long writes at 2x input ($4/M).
  CHECK_NEAR(withWrite.cost.cacheWrite, 0.5 + 2.0);
}

void testModelRegistry() {
  const char* json = R"({
    "providers": {
      "mock": {
        "baseUrl": "http://127.0.0.1:1234/v1",
        "api": "openai-completions",
        "apiKey": "$MOCK_API_KEY",
        "headers": {"X-Test": "v"},
        "models": [
          {"id": "m1", "cost": {"input": 1, "output": 2, "cacheRead": 0.5, "cacheWrite": 0.25},
           "contextWindow": 64000, "maxTokens": 4096},
          {"id": "m2", "type": "image", "api": "openai-images"}
        ]
      },
      "azure": {
        "baseUrl": "https://example.openai.azure.com/openai/v1",
        "api": "openai-completions",
        "models": [{"id": "dep1"}]
      }
    }
  })";
  testSetEnv("MOCK_API_KEY", "secret-from-env");
  ModelRegistry registry;
  std::string error;
  CHECK(registry.loadFromJsonString(json, &error));
  CHECK(error.empty());
  const ProviderConfig* mock = registry.findProvider("mock");
  CHECK(mock != nullptr);
  if (mock) {
    CHECK_EQ(resolveApiKey(*mock), std::string("secret-from-env"));
    CHECK_EQ(mock->models.size(), static_cast<size_t>(2));
  }
  CHECK(registry.findModel("mock", "m2") == nullptr);
  const Model* m2 = registry.findModelOfType("mock", "m2", "image");
  CHECK(m2 != nullptr);
  if (m2) {
    CHECK_EQ(m2->type, std::string("image"));
    CHECK_EQ(m2->api, std::string("openai-images"));
  }
  const Model* m1 = registry.findModel("mock", "m1");
  CHECK(m1 != nullptr);
  if (m1) {
    CHECK_EQ(m1->contextWindow, static_cast<int64_t>(64000));
    CHECK_EQ(m1->maxTokens, static_cast<int64_t>(4096));
    CHECK_NEAR(m1->cost.input, 1.0);
  }
  const ProviderConfig* azure = registry.findProvider("azure");
  CHECK(azure != nullptr);
  if (azure) CHECK_EQ(azure->authScheme, std::string("api-key"));
  CHECK_EQ(ModelRegistry::resolveEnvTemplate("pre-${MOCK_API_KEY}-post"),
           std::string("pre-secret-from-env-post"));
}

}  // namespace

int main() {
  testSseBasicFraming();
  testSseCrLfAndUnicodeSeparators();
  testSseEofFlush();
  testJsonRoundTrip();
  testCostCalculation();
  testModelRegistry();
  if (failures == 0) {
    std::cout << "sse/json/cost/registry tests passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
