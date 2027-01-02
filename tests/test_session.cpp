#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "pi/session/session.hpp"
#include "pi/session/prompt_history.hpp"
#include "pi/session/prompt_templates.hpp"
#include "pi/session/skills.hpp"
#include "pi/session/usage_totals.hpp"

using namespace pi::session;
using pi::agent::AgentMessage;
using pi::ai::Json;
namespace fs = std::filesystem;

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

#define CHECK_CONTAINS(haystack, needle)                                         \
  do {                                                                           \
    const std::string _h = (haystack);                                           \
    const std::string _n = (needle);                                             \
    if (_h.find(_n) == std::string::npos) {                                      \
      std::cerr << "CHECK_CONTAINS failed at " << __FILE__ << ":" << __LINE__     \
                << ": missing [" << _n << "] in:\n" << _h << "\n";              \
      ++failures;                                                                \
    }                                                                            \
  } while (false)

struct TempDir {
  fs::path path;
  TempDir() {
    static std::atomic<uint64_t> counter{0};
    path = fs::temp_directory_path() /
           ("pi-cpp-session-test-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
            std::to_string(++counter));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void writeFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

Json userMessageJson(const std::string& text) {
  Json block = Json::object();
  block.set("type", "text");
  block.set("text", text);
  Json content = Json::array();
  content.push(std::move(block));
  Json message = Json::object();
  message.set("role", "user");
  message.set("content", std::move(content));
  message.set("timestamp", static_cast<int64_t>(1700000000000LL));
  return message;
}

Json assistantMessageJson(const std::string& text) {
  Json block = Json::object();
  block.set("type", "text");
  block.set("text", text);
  Json content = Json::array();
  content.push(std::move(block));
  Json message = Json::object();
  message.set("role", "assistant");
  message.set("content", std::move(content));
  message.set("api", "openai-completions");
  message.set("provider", "mock");
  message.set("model", "mock-model");
  Json usage = Json::object();
  usage.set("input", 10);
  usage.set("output", 5);
  usage.set("cacheRead", 0);
  usage.set("cacheWrite", 0);
  usage.set("totalTokens", 15);
  Json cost = Json::object();
  cost.set("input", 0.0);
  cost.set("output", 0.0);
  cost.set("cacheRead", 0.0);
  cost.set("cacheWrite", 0.0);
  cost.set("total", 0.0);
  usage.set("cost", std::move(cost));
  message.set("usage", std::move(usage));
  message.set("stopReason", "stop");
  message.set("timestamp", static_cast<int64_t>(1700000001000LL));
  return message;
}

void testStrictJsonl() {
  // LF only split; U+2028 / U+2029 stay inside the JSON string; CR before LF stripped.
  const std::string content =
      "{\"a\":\"x\xE2\x80\xA8y\xE2\x80\xA9z\"}\r\n"
      "{\"b\":2}\n"
      "{\"c\":3}";
  auto lines = splitJsonlStrict(content);
  CHECK_EQ(lines.size(), static_cast<size_t>(3));
  if (lines.size() == 3) {
    CHECK_CONTAINS(lines[0], "\xE2\x80\xA8");
    CHECK_CONTAINS(lines[0], "\xE2\x80\xA9");
    CHECK(lines[0].find('\r') == std::string::npos);
    CHECK_EQ(lines[2], std::string("{\"c\":3}"));
  }

  TempDir temp;
  fs::path file = temp.path / "out.jsonl";
  std::vector<Json> records;
  records.push_back(Json::parse(lines[0]));
  records.push_back(Json::parse(lines[1]));
  std::string error;
  CHECK(writeJsonlFile(file, records, &error));
  const std::string written = readFile(file);
  CHECK(written.find('\r') == std::string::npos);
  CHECK_EQ(serializeJsonLine(records[1]), written.substr(written.find('\n') + 1));
  CHECK(appendJsonlLine(file, Json::parse("{\"d\":4}"), &error));
  std::vector<Json> loaded;
  CHECK(readJsonlFile(file, loaded, &error));
  CHECK_EQ(loaded.size(), static_cast<size_t>(3));
  if (loaded.size() == 3) {
    CHECK_EQ(loaded[0].at("a").asString(), std::string("x\xE2\x80\xA8y\xE2\x80\xA9z"));
    CHECK_EQ(loaded[2].intOr("d"), static_cast<int64_t>(4));
  }

  fs::path bad = temp.path / "bad.jsonl";
  writeFile(bad, "{\"ok\":1}\nnot json\n");
  std::vector<Json> badRecords;
  CHECK(!readJsonlFile(bad, badRecords, &error));
  CHECK_CONTAINS(error, "line 2");
}

void testSessionTreeAndPiFormat() {
  TempDir temp;
  SessionStore store = SessionStore::create("/tmp/project", "session-abc");
  CHECK_EQ(store.header().version, 3);
  CHECK_EQ(store.header().id, std::string("session-abc"));

  std::string systemMessage =
      R"({"role":"system","content":"","sections":{"preamble":"You are an expert coding assistant.","tools":"<tools>\n- read: Read files\n</tools>","cwd":"/tmp/project"},"timestamp":1700000000000})";
  SessionEntry sysEntry = store.appendMessage(Json::parse(systemMessage));
  SessionEntry user1 = store.appendMessage(userMessageJson("First question"));
  SessionEntry modelChange = store.appendModelChange("mock", "mock-model");
  SessionEntry thinking = store.appendThinkingLevelChange("high");
  SessionEntry assistant1 = store.appendMessage(assistantMessageJson("First answer"));
  SessionEntry custom = store.appendCustom("ext-state", Json::parse(R"({"count":42})"));
  SessionEntry info = store.appendSessionInfo("My Session");

  CHECK_EQ(sysEntry.parentId, std::optional<std::string>());
  CHECK_EQ(user1.parentId, std::optional<std::string>(sysEntry.id));
  CHECK_EQ(modelChange.parentId, std::optional<std::string>(user1.id));
  CHECK_EQ(thinking.parentId, std::optional<std::string>(modelChange.id));
  CHECK_EQ(assistant1.parentId, std::optional<std::string>(thinking.id));
  CHECK_EQ(custom.parentId, std::optional<std::string>(assistant1.id));
  CHECK_EQ(info.parentId, std::optional<std::string>(custom.id));
  CHECK_EQ(store.sessionName(), std::string("My Session"));

  // Branch from user1: create second turn without assistant1.
  store.forkFrom(user1.id);
  SessionEntry user2 = store.appendMessage(userMessageJson("Branch question"));
  CHECK_EQ(user2.parentId, std::optional<std::string>(user1.id));
  CHECK_EQ(store.pathToLeaf().size(), static_cast<size_t>(3));
  if (store.pathToLeaf().size() == 3) {
    CHECK_EQ(store.pathToLeaf()[0]->id, sysEntry.id);
    CHECK_EQ(store.pathToLeaf()[1]->id, user1.id);
    CHECK_EQ(store.pathToLeaf()[2]->id, user2.id);
  }
  auto siblings = store.childrenOf(user1.id);
  CHECK_EQ(siblings.size(), static_cast<size_t>(2));
  // Old branch still addressable.
  store.setLeaf(assistant1.id);
  CHECK_EQ(store.pathToLeaf().size(), static_cast<size_t>(5));
  CHECK_EQ(store.pathToLeaf().back()->id, assistant1.id);

  // Save and reload (strict LF) with the original turn active.
  fs::path file = temp.path / "session.jsonl";
  store.setLeaf(assistant1.id);
  std::string error;
  CHECK(store.saveToFile(file, &error));
  const std::string raw = readFile(file);
  CHECK(raw.find('\r') == std::string::npos);
  CHECK_CONTAINS(raw, "\"version\":3");
  CHECK(raw.find("\"parentSession\"") == std::string::npos);

  SessionStore loaded;
  CHECK(SessionStore::loadFromFile(file, loaded, &error));
  CHECK_EQ(loaded.entries().size(), store.entries().size());
  // The file has no leaf field: loading selects the last entry (the fork).
  CHECK_EQ(loaded.leafId(), std::optional<std::string>(user2.id));
  CHECK_EQ(loaded.header().cwd, std::string("/tmp/project"));
  CHECK_EQ(loaded.findEntry(user2.id)->parentId, std::optional<std::string>(user1.id));

  SessionContext branchCtx = buildContext(loaded);
  CHECK_CONTAINS(branchCtx.systemPrompt, "You are an expert coding assistant.");
  CHECK_CONTAINS(branchCtx.systemPrompt, "<tools>");
  CHECK_EQ(branchCtx.messages.size(), static_cast<size_t>(2));
  if (branchCtx.messages.size() == 2) {
    CHECK_EQ(branchCtx.messages[0].role, AgentMessage::Role::User);
    CHECK_EQ(branchCtx.messages[1].role, AgentMessage::Role::User);
    CHECK_EQ(branchCtx.messages[0].content[0].text, std::string("First question"));
    CHECK_EQ(branchCtx.messages[1].content[0].text, std::string("Branch question"));
  }

  // Switch to the original branch (leaf at session_info after assistant1).
  loaded.setLeaf(info.id);
  SessionContext ctx = buildContext(loaded);
  CHECK_EQ(ctx.provider, std::optional<std::string>("mock"));
  CHECK_EQ(ctx.modelId, std::optional<std::string>("mock-model"));
  CHECK_EQ(ctx.thinkingLevel, std::optional<std::string>("high"));
  CHECK_EQ(ctx.sessionName, std::optional<std::string>("My Session"));
  CHECK_EQ(ctx.messages.size(), static_cast<size_t>(2));
  if (ctx.messages.size() == 2) {
    CHECK_EQ(ctx.messages[0].role, AgentMessage::Role::User);
    CHECK_EQ(ctx.messages[1].role, AgentMessage::Role::Assistant);
    CHECK_EQ(ctx.messages[0].content[0].text, std::string("First question"));
    CHECK_EQ(ctx.messages[1].assistant->content[0].text, std::string("First answer"));
  }

  // A root-to-leaf pi-style transcript with tool result and compaction-compatible schema.
  std::string piSample =
      R"({"type":"session","version":3,"id":"01a2a72d-3d94-7494-b458-a3353d08b109","timestamp":"2026-12-24T08:31:29.685Z","cwd":"/home/sinan/.code/pi-cpp"})"
      "\n"
      R"({"type":"model_change","id":"c872225e","parentId":null,"timestamp":"2026-12-24T08:31:30.087Z","provider":"deepseek","modelId":"deepseek-v4-pro"})"
      "\n"
      R"({"type":"message","id":"msg00001","parentId":"c872225e","timestamp":"2026-12-24T08:31:30.100Z","message":{"role":"system","content":"","sections":{"preamble":"Preamble text","tools":"- read: Read files","cwd":"/home/sinan/.code/pi-cpp"},"toolsAdded":[{"name":"read","description":"Read files","parameters":{"type":"object"}}],"timestamp":1700000000000}})"
      "\n"
      R"({"type":"message","id":"msg00002","parentId":"msg00001","timestamp":"2026-12-24T08:31:31.000Z","message":{"role":"user","content":[{"type":"text","text":"List files"}],"timestamp":1700000001000}})"
      "\n"
      R"({"type":"message","id":"msg00003","parentId":"msg00002","timestamp":"2026-12-24T08:31:32.000Z","message":{"role":"assistant","content":[{"type":"toolCall","id":"call_1","name":"read","arguments":{"path":"a.txt"}}],"api":"openai-completions","provider":"deepseek","model":"deepseek-v4-pro","usage":{"input":1,"output":2,"cacheRead":0,"cacheWrite":0,"totalTokens":3,"cost":{"input":0,"output":0,"cacheRead":0,"cacheWrite":0,"total":0}},"stopReason":"toolUse","timestamp":1700000002000}})"
      "\n"
      R"({"type":"message","id":"msg00004","parentId":"msg00003","timestamp":"2026-12-24T08:31:33.000Z","message":{"role":"toolResult","toolCallId":"call_1","toolName":"read","content":[{"type":"text","text":"hello"}],"isError":false,"timestamp":1700000003000}})"
      "\n"
      R"({"type":"custom","id":"cust0001","parentId":"msg00004","timestamp":"2026-12-24T08:31:34.000Z","customType":"ext-state","data":{"count":1}})";
  SessionStore piStore;
  CHECK(SessionStore::loadFromString(piSample, piStore, &error));
  CHECK_EQ(piStore.entries().size(), static_cast<size_t>(6));
  SessionContext piCtx = buildContext(piStore);
  CHECK_CONTAINS(piCtx.systemPrompt, "Preamble text");
  CHECK_CONTAINS(piCtx.systemPrompt, "Read files");
  CHECK_EQ(piCtx.provider, std::optional<std::string>("deepseek"));
  CHECK_EQ(piCtx.modelId, std::optional<std::string>("deepseek-v4-pro"));
  CHECK_EQ(piCtx.messages.size(), static_cast<size_t>(3));
  if (piCtx.messages.size() == 3) {
    CHECK_EQ(piCtx.messages[1].assistant->content[0].type, pi::ai::ContentType::ToolCall);
    CHECK_EQ(piCtx.messages[1].assistant->content[0].toolCallId, std::string("call_1"));
    CHECK_EQ(piCtx.messages[2].role, AgentMessage::Role::ToolResult);
    CHECK_EQ(piCtx.messages[2].toolResult->toolCallId, std::string("call_1"));
    CHECK_EQ(piCtx.messages[2].toolResult->content[0].text, std::string("hello"));
  }

  // v1 migration: entries without id/parentId gain tree links.
  std::string v1 =
      "{\"type\":\"session\",\"version\":1,\"id\":\"old-session\",\"timestamp\":\"2024-01-01T00:00:00.000Z\",\"cwd\":\"/x\"}\n"
      "{\"type\":\"message\",\"timestamp\":\"2024-01-01T00:00:01.000Z\",\"message\":{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"hi\"}],\"timestamp\":1}}\n"
      "{\"type\":\"message\",\"timestamp\":\"2024-01-01T00:00:02.000Z\",\"message\":{\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"hello\"}],\"stopReason\":\"stop\",\"timestamp\":2}}\n";
  SessionStore old;
  CHECK(SessionStore::loadFromString(v1, old, &error));
  CHECK_EQ(old.header().version, 3);
  CHECK_EQ(old.entries().size(), static_cast<size_t>(2));
  if (old.entries().size() == 2) {
    CHECK_EQ(old.entries()[0].id.empty(), false);
    CHECK_EQ(old.entries()[1].parentId, std::optional<std::string>(old.entries()[0].id));
  }
}

void testContextEditsAndCustomMessages() {
  SessionStore store = SessionStore::create("/tmp/x", "ctx-test");
  store.appendMessage(Json::parse(
      R"({"role":"system","content":"","sections":{"preamble":"Keep me","skills":"old skills"},"timestamp":1})"));
  SessionEntry u1 = store.appendMessage(userMessageJson("first"));
  SessionEntry a1 = store.appendMessage(assistantMessageJson("answer one"));
  SessionEntry u2 = store.appendMessage(userMessageJson("second"));
  // System patch removes skills and adds another section (late system message).
  store.appendMessage(Json::parse(
      R"({"role":"system","content":"Later instruction","sections":{"skills":null,"extra":"Extra section"},"timestamp":2})"));
  store.appendCustomMessage("ext", Json::parse(R"([{"type":"text","text":"injected context"}])"), true);
  store.appendBranchSummary(a1.id, "summary of abandoned branch");
  store.appendContextEdit(u1.id, std::nullopt);  // omit first user
  SessionContext ctx = buildContext(store);
  CHECK_CONTAINS(ctx.systemPrompt, "Keep me");
  CHECK(ctx.systemPrompt.find("old skills") == std::string::npos);
  CHECK_CONTAINS(ctx.systemPrompt, "Later instruction");
  CHECK_CONTAINS(ctx.systemPrompt, "Extra section");
  CHECK_EQ(ctx.messages.size(), static_cast<size_t>(4));
  if (ctx.messages.size() == 4) {
    CHECK_EQ(ctx.messages[0].assistant->content[0].text, std::string("answer one"));
    CHECK_EQ(ctx.messages[1].content[0].text, std::string("second"));
    CHECK_EQ(ctx.messages[2].content[0].text, std::string("injected context"));
    CHECK_CONTAINS(ctx.messages[3].content[0].text, "summary of abandoned branch");
  }
  CHECK_EQ(store.findEntry(u1.id)->text(), std::string("first"));  // raw entry unchanged

  // Replacement edit on assistant content.
  store.forkFrom(a1.id);
  SessionEntry u3 = store.appendMessage(userMessageJson("third"));
  store.appendContextEdit(a1.id, Json("replaced answer"));
  SessionContext ctx2 = buildContext(store);
  if (ctx2.messages.size() >= 2) {
    CHECK_EQ(ctx2.messages[1].role, AgentMessage::Role::Assistant);
    CHECK_EQ(ctx2.messages[1].assistant->content[0].text, std::string("replaced answer"));
  }
  (void)u2;
  (void)u3;
}

void testCompactionPreservesSystemPrompt() {
  TempDir temp;
  SessionStore store = SessionStore::create(temp.path.string(), "compact-test");
  store.appendMessage(Json::parse(
      R"({"role":"system","content":"","sections":{"preamble":"You are an expert coding assistant.","tools":"<tools>\n- read: Read files\n</tools>","cwd":"/tmp/project"},"toolsAdded":[{"name":"read","description":"Read files","parameters":{"type":"object"}}],"timestamp":1700000000000})"));
  for (int i = 0; i < 8; ++i) {
    store.appendMessage(userMessageJson("User turn " + std::to_string(i) +
                                        " asks about feature alpha beta gamma delta epsilon zeta eta theta."));
    store.appendMessage(assistantMessageJson("Assistant response " + std::to_string(i) +
                                             " with implementation details and verification steps."));
  }

  CHECK_EQ(estimateTokens(Json(userMessageJson("1234567890"))), static_cast<int64_t>(3));
  CompactionSettings settings;
  settings.keepRecentTokens = 55;
  settings.reserveTokens = 16;
  settings.contextWindow = 1000;

  auto preparation = prepareCompaction(store, settings);
  CHECK(preparation.has_value());
  if (preparation) {
    CHECK(!preparation->messagesToSummarize.empty());
    CHECK(!preparation->firstKeptEntryId.empty());
    CHECK(store.findEntry(preparation->firstKeptEntryId) != nullptr);
  }
  auto compaction = compactSession(store, settings);
  CHECK(compaction.has_value());
  if (!compaction) return;
  CHECK_EQ(compaction->type, std::string("compaction"));
  CHECK(compaction->get("summary") && compaction->get("summary")->isString());
  CHECK(!compaction->stringField("summary").empty());
  CHECK_CONTAINS(compaction->stringField("summary"), "User turn");
  CHECK_EQ(compaction->stringField("firstKeptEntryId"),
           preparation ? preparation->firstKeptEntryId : std::string());
  CHECK(compaction->get("tokensBefore") != nullptr);
  CHECK(compaction->get("systemMessage") != nullptr);
  CHECK_EQ(compaction->stringField("firstKeptEntryId").empty(), false);

  SessionContext ctx = buildContext(store);
  CHECK_CONTAINS(ctx.systemPrompt, "You are an expert coding assistant.");
  CHECK_CONTAINS(ctx.systemPrompt, "<tools>");
  CHECK_CONTAINS(ctx.systemPrompt, "Read files");
  CHECK(ctx.compactionSummary.has_value());
  CHECK(!ctx.messages.empty());
  if (!ctx.messages.empty()) {
    CHECK_EQ(ctx.messages[0].role, AgentMessage::Role::User);
    CHECK_CONTAINS(ctx.messages[0].content[0].text, "compacted into the following summary");
    CHECK_CONTAINS(ctx.messages[0].content[0].text, "User turn");
  }
  // Kept range no longer includes the earliest summarized user turn verbatim.
  bool sawEarlyVerbatim = false;
  for (size_t i = 1; i < ctx.messages.size(); ++i) {
    const auto& message = ctx.messages[i];
    if (message.role == AgentMessage::Role::User && !message.content.empty()) {
      if (message.content[0].text.rfind("User turn 0 ", 0) == 0) sawEarlyVerbatim = true;
    }
  }
  CHECK(!sawEarlyVerbatim);
  // Context tokens after compaction are smaller than before.
  auto beforeCtxTokens = estimateContextTokens([&]() {
    // Rebuild a fresh store copy without compaction to compare.
    SessionStore copy = SessionStore::create("/tmp/x", "copy");
    for (const auto& entry : store.entries()) {
      if (entry.type == "compaction") break;
      copy.appendEntry(entry.type, entry.raw);
    }
    return buildContext(copy).messages;
  }());
  CHECK(estimateContextTokens(ctx.messages) < beforeCtxTokens);

  // Persist/reload compaction entry and verify checkpoint.
  fs::path file = temp.path / "compacted.jsonl";
  std::string error;
  CHECK(store.saveToFile(file, &error));
  SessionStore loaded;
  CHECK(SessionStore::loadFromFile(file, loaded, &error));
  SessionContext loadedCtx = buildContext(loaded);
  CHECK_CONTAINS(loadedCtx.systemPrompt, "You are an expert coding assistant.");
  CHECK(loadedCtx.compactionSummary.has_value());
  CHECK_EQ(loadedCtx.messages.size(), ctx.messages.size());

  // Repeated compaction records the previous summary and keeps new messages.
  store.appendMessage(userMessageJson("After compaction user turn with new information."));
  store.appendMessage(assistantMessageJson("After compaction assistant reply."));
  auto preparation2 = prepareCompaction(store, settings);
  if (preparation2) {
    CHECK(preparation2->previousSummary.has_value());
  }
  auto compaction2 = compactSession(store, settings);
  // It may or may not find enough messages to compact under the budget; if it
  // does, the new summary includes the previous summary section.
  if (compaction2) {
    CHECK_CONTAINS(compaction2->stringField("summary"), "Previous Summary");
    SessionContext ctx3 = buildContext(store);
    CHECK_CONTAINS(ctx3.systemPrompt, "You are an expert coding assistant.");
  }

  CHECK(shouldCompact(100, 100, CompactionSettings{true, 16, 20, 100}));
  CHECK(!shouldCompact(80, 100, CompactionSettings{true, 16, 20, 100}));
  CHECK(!shouldCompact(100, 100, CompactionSettings{false, 16, 20, 100}));
}

void testSkills() {
  TempDir temp;
  fs::path projectSkill = temp.path / ".pi-cpp" / "skills" / "pdf-tools" / "SKILL.md";
  writeFile(projectSkill,
            "---\n"
            "name: pdf-tools\n"
            "description: Extract text and tables from PDF files.\n"
            "whenToUse: Use when a PDF is mentioned.\n"
            "---\n"
            "\n"
            "# PDF tools\n"
            "\n"
            "Read `references/formats.md` before converting.\n");
  fs::path userSkill = temp.path / "agent" / "skills" / "secret-skill" / "SKILL.md";
  writeFile(userSkill,
            "---\n"
            "name: secret-skill\n"
            "description: Hidden from automatic model invocation.\n"
            "disable-model-invocation: true\n"
            "---\n"
            "Secret instructions.\n");
  fs::path duplicate = temp.path / ".agents" / "skills" / "pdf-tools" / "SKILL.md";
  writeFile(duplicate,
            "---\n"
            "name: pdf-tools\n"
            "description: Duplicate name.\n"
            "---\n"
            "Duplicate body.\n");
  fs::path missingDesc = temp.path / ".pi-cpp" / "skills" / "broken" / "SKILL.md";
  writeFile(missingDesc, "---\nname: broken\n---\nBody without description.\n");
  fs::path rootMd = temp.path / ".pi-cpp" / "skills" / "standalone.md";
  writeFile(rootMd, "---\nname: standalone\ndescription: Standalone skill.\n---\nStandalone body.\n");
  fs::path rootNoDesc = temp.path / ".pi-cpp" / "skills" / "nodesc.md";
  writeFile(rootNoDesc, "# Just markdown\nNo description.\n");

  LoadSkillsOptions options;
  options.cwd = temp.path;
  options.agentDir = temp.path / "agent";
  options.includeDefaults = true;
  SkillRegistry registry = SkillRegistry::load(options);

  auto slashPaths = [](std::string value) {
    for (char& ch : value) {
      if (ch == '\\') ch = '/';
    }
    return value;
  };
  const Skill* pdf = registry.find("pdf-tools");
  CHECK(pdf != nullptr);
  if (pdf) {
    CHECK_EQ(pdf->description, std::string("Extract text and tables from PDF files."));
    CHECK_EQ(pdf->whenToUse, std::string("Use when a PDF is mentioned."));
    CHECK_CONTAINS(pdf->body, "# PDF tools");
    CHECK(pdf->body.find("---") == std::string::npos);
    CHECK_CONTAINS(slashPaths(pdf->filePath), "pdf-tools/SKILL.md");
  }
  const Skill* secret = registry.find("secret-skill");
  CHECK(secret != nullptr);
  if (secret) CHECK(secret->disableModelInvocation);
  CHECK(registry.find("broken") == nullptr);
  CHECK(registry.find("standalone") != nullptr);
  CHECK(registry.find("nodesc") == nullptr);

  bool sawCollision = false;
  for (const auto& diag : registry.diagnostics()) {
    if (diag.message.find("collision") != std::string::npos) sawCollision = true;
  }
  CHECK(sawCollision);

  const std::string index = registry.systemPromptIndex();
  const std::string slashIndex = slashPaths(index);
  CHECK_CONTAINS(index, "<available_skills>");
  CHECK_CONTAINS(index, "<name>pdf-tools</name>");
  CHECK_CONTAINS(index, "Extract text and tables from PDF files.");
  CHECK_CONTAINS(index, "<whenToUse>Use when a PDF is mentioned.</whenToUse>");
  CHECK_CONTAINS(slashIndex, "pdf-tools/SKILL.md");
  CHECK_CONTAINS(index, "<name>standalone</name>");
  CHECK(index.find("secret-skill") == std::string::npos);

  std::string expanded;
  CHECK(registry.expandCommand("/skill:pdf-tools extract report.pdf", &expanded));
  CHECK_CONTAINS(expanded, "<skill name=\"pdf-tools\"");
  CHECK_CONTAINS(expanded, "References are relative to");
  CHECK_CONTAINS(expanded, "# PDF tools");
  CHECK_CONTAINS(expanded, "extract report.pdf");
  CHECK(registry.expandCommand("/skill:secret-skill do it", &expanded));
  CHECK_CONTAINS(expanded, "Secret instructions.");
  CHECK(!registry.expandCommand("/skill:missing args", &expanded));

  ParsedFrontmatter parsed;
  CHECK(parseSkillFrontmatter(
      "\xEF\xBB\xBF---\r\nname: x\r\ndescription: \"Quoted: value\"\r\n---\r\nBody\r\n", parsed));
  CHECK_EQ(parsed.values["name"], std::string("x"));
  CHECK_EQ(parsed.values["description"], std::string("Quoted: value"));
  CHECK_EQ(parsed.body, std::string("Body"));
  CHECK(!parseSkillFrontmatter("---\nname: unterminated\nBody", parsed));
}

void testPromptTemplates() {
  using pi::session::parsePromptTemplateArgs;
  using pi::session::substitutePromptTemplateArgs;

  auto args = parsePromptTemplateArgs(R"(one "two words" 'three four' doesn't "say \"hi\"")");
  CHECK_EQ(args.size(), static_cast<size_t>(5));
  if (args.size() == 5) {
    CHECK_EQ(args[0], std::string("one"));
    CHECK_EQ(args[1], std::string("two words"));
    CHECK_EQ(args[2], std::string("three four"));
    CHECK_EQ(args[3], std::string("doesn't"));
    CHECK_EQ(args[4], std::string("say \"hi\""));
  }
  auto quoted = parsePromptTemplateArgs(R"("say \"hi\"" tail)");
  CHECK_EQ(quoted.size(), static_cast<size_t>(2));
  if (quoted.size() == 2) {
    CHECK_EQ(quoted[0], std::string("say \"hi\""));
    CHECK_EQ(quoted[1], std::string("tail"));
  }
  auto unmatched = parsePromptTemplateArgs(R"("unclosed rest)");
  CHECK_EQ(unmatched.size(), static_cast<size_t>(2));
  if (unmatched.size() == 2) {
    CHECK_EQ(unmatched[0], std::string("\"unclosed"));
    CHECK_EQ(unmatched[1], std::string("rest"));
  }

  std::vector<std::string> values = {"a", "b c", "d"};
  CHECK_EQ(substitutePromptTemplateArgs("$1|$2|$@|$ARGUMENTS|$9", values),
           std::string("a|b c|a b c d|a b c d|"));
  CHECK_EQ(substitutePromptTemplateArgs("${1:-x}|${2:-x}|${4:-fallback}|${@:-none}", values),
           std::string("a|b c|fallback|a b c d"));
  CHECK_EQ(substitutePromptTemplateArgs("${@:2}|${@:2:1}|${@:9}", values),
           std::string("b c d|b c|"));
  CHECK_EQ(substitutePromptTemplateArgs("${1:-$2} $1", {"$2"}),
           std::string("$2 $2"));

  TempDir temp;
  fs::path userDir = temp.path / "agent" / "prompts";
  writeFile(userDir / "review.md",
            "---\ndescription: Review changes\nargument-hint: \"[focus]\"\n---\n"
            "Review ${1:-everything} for $@.\n");
  writeFile(userDir / "fallback.md", "First non-empty line description.\nBody.\n");
  fs::path projectDir = temp.path / ".pi-cpp" / "prompts";
  writeFile(projectDir / "fix.md", "---\ndescription: Fix it\n---\nFix $1.\n");
  fs::path explicitFile = temp.path / "extra.md";
  writeFile(explicitFile, "---\ndescription: Extra\n---\nExtra body.\n");

  LoadPromptTemplatesOptions options;
  options.cwd = temp.path;
  options.agentDir = temp.path / "agent";
  options.promptPaths = {explicitFile.string()};
  options.includeDefaults = true;
  auto registry = PromptTemplateRegistry::load(options);
  CHECK(registry.find("review") != nullptr);
  CHECK(registry.find("fix") != nullptr);
  CHECK(registry.find("extra") != nullptr);
  CHECK(registry.find("fallback") != nullptr);
  if (const auto* review = registry.find("review")) {
    CHECK_EQ(review->description, std::string("Review changes"));
    CHECK_EQ(review->argumentHint, std::string("[focus]"));
    CHECK_EQ(review->scope, std::string("user"));
  }
  if (const auto* fix = registry.find("fix")) {
    CHECK_EQ(fix->scope, std::string("project"));
  }
  if (const auto* fallback = registry.find("fallback")) {
    CHECK_EQ(fallback->description, std::string("First non-empty line description."));
  }
  std::string expanded;
  CHECK(registry.expandCommand("/review tests", &expanded));
  CHECK_EQ(expanded, std::string("Review tests for tests."));
  CHECK(registry.expandCommand("/review", &expanded));
  CHECK_EQ(expanded, std::string("Review everything for ."));
  CHECK(!registry.expandCommand("/missing x", &expanded));
  CHECK(!registry.expandCommand("not a command", &expanded));

  // bashExecution session messages project into user context.
  SessionStore store = SessionStore::create("/tmp/project");
  pi::ai::Json bashMessage = pi::ai::Json::object();
  bashMessage.set("role", "bashExecution");
  bashMessage.set("command", "echo hi");
  bashMessage.set("output", "hi\n");
  bashMessage.set("exitCode", 0);
  bashMessage.set("cancelled", false);
  bashMessage.set("truncated", false);
  bashMessage.set("timestamp", static_cast<int64_t>(1234));
  store.appendMessage(bashMessage);
  auto ctx = buildContext(store);
  CHECK_EQ(ctx.messages.size(), static_cast<size_t>(1));
  if (ctx.messages.size() == 1 && !ctx.messages[0].content.empty()) {
    CHECK_CONTAINS(ctx.messages[0].content[0].text, "Ran `echo hi`");
    CHECK_CONTAINS(ctx.messages[0].content[0].text, "hi\n");
  }
}

void testCompactionHelpersAndBranchSummary() {
  using pi::agent::AgentMessage;
  using pi::ai::ContentBlock;
  using pi::ai::Json;

  // Serialization: thinking omitted, tool calls summarized, long tool result truncated.
  AgentMessage user = AgentMessage::makeUser("inspect files");
  AgentMessage assistant;
  assistant.role = AgentMessage::Role::Assistant;
  assistant.assistant = pi::ai::AssistantMessage{};
  assistant.assistant->content.push_back(ContentBlock::makeThinking("hidden reasoning"));
  assistant.assistant->content.push_back(ContentBlock::makeText("checking"));
  assistant.assistant->content.push_back(
      ContentBlock::makeToolCall("call_1", "read", Json::object({{"path", "a.txt"}})));
  assistant.assistant->content.push_back(
      ContentBlock::makeToolCall("call_2", "edit", Json::object({{"path", "b.txt"}})));
  pi::agent::ToolResultMessage toolResultMessage;
  toolResultMessage.toolCallId = "call_1";
  toolResultMessage.toolName = "read";
  toolResultMessage.content.push_back(ContentBlock::makeText(std::string(2500, 'x')));
  AgentMessage result = AgentMessage::makeToolResult(toolResultMessage);
  const std::string serialized =
      pi::session::serializeConversationForSummary({user, assistant, result});
  CHECK(serialized.find("[User]: inspect files") != std::string::npos);
  CHECK(serialized.find("[Assistant]: checking") != std::string::npos);
  CHECK(serialized.find("read(path=\"a.txt\")") != std::string::npos);
  CHECK(serialized.find("edit(path=\"b.txt\")") != std::string::npos);
  CHECK(serialized.find("hidden reasoning") == std::string::npos);
  CHECK(serialized.find("[... 500 more characters truncated]") != std::string::npos);

  // Branch summary preparation and prompt.
  SessionStore store = SessionStore::create("/tmp/project");
  SessionEntry root = store.appendMessage(AgentMessage::makeUser("root prompt"));
  store.appendMessage(AgentMessage::makeUser("root answer"));
  // Build a branch from root with file operations.
  store.forkFrom(root.id);
  store.appendMessage(AgentMessage::makeUser("branch work"));
  AgentMessage branchAssistant;
  branchAssistant.role = AgentMessage::Role::Assistant;
  branchAssistant.assistant = pi::ai::AssistantMessage{};
  branchAssistant.assistant->content.push_back(ContentBlock::makeText("branch result"));
  branchAssistant.assistant->content.push_back(
      ContentBlock::makeToolCall("call_r", "read", Json::object({{"path", "read.txt"}})));
  branchAssistant.assistant->content.push_back(
      ContentBlock::makeToolCall("call_e", "edit", Json::object({{"path", "edited.txt"}})));
  SessionEntry branchAssistantEntry = store.appendMessage(branchAssistant);
  const std::string oldLeaf = branchAssistantEntry.id;
  auto prepared = pi::session::prepareBranchSummary(store, oldLeaf, root.id, 0);
  CHECK_EQ(prepared.messages.size(), static_cast<size_t>(2));
  CHECK_EQ(prepared.readFiles.size(), static_cast<size_t>(1));
  if (!prepared.readFiles.empty()) CHECK_EQ(prepared.readFiles[0], std::string("read.txt"));
  CHECK_EQ(prepared.modifiedFiles.size(), static_cast<size_t>(1));
  if (!prepared.modifiedFiles.empty()) CHECK_EQ(prepared.modifiedFiles[0], std::string("edited.txt"));
  CHECK(prepared.commonAncestorId && *prepared.commonAncestorId == root.id);
  const std::string branchPrompt = pi::session::buildBranchSummaryPrompt(
      prepared, "focus on tests", false);
  CHECK(branchPrompt.find("<conversation>") != std::string::npos);
  CHECK(branchPrompt.find("[User]: branch work") != std::string::npos);
  CHECK(branchPrompt.find("edit(path=\"edited.txt\")") != std::string::npos);
  CHECK(branchPrompt.find("Additional focus: focus on tests") != std::string::npos);
  CHECK(branchPrompt.find("Create a structured summary of this conversation branch") !=
        std::string::npos);
  const std::string replacedPrompt = pi::session::buildBranchSummaryPrompt(prepared, "only this", true);
  CHECK(replacedPrompt.find("only this") != std::string::npos);
  CHECK(replacedPrompt.find("Create a structured summary") == std::string::npos);

  Json details = Json::object();
  details.set("readFiles", Json::array({Json("read.txt")}));
  details.set("modifiedFiles", Json::array({Json("edited.txt")}));
  Json usage = Json::object();
  usage.set("input", static_cast<int64_t>(10));
  usage.set("output", static_cast<int64_t>(5));
  usage.set("totalTokens", static_cast<int64_t>(15));
  SessionEntry summaryEntry =
      store.appendBranchSummary(oldLeaf, "branch summary text", &details, &usage);
  CHECK(summaryEntry.raw.find("details") != nullptr);
  CHECK(summaryEntry.raw.find("usage") != nullptr);
  const auto projects = pi::session::buildContext(store);
  bool foundBranchSummary = false;
  for (const auto& message : projects.messages) {
    std::string text;
    for (const auto& block : message.content) {
      if (block.type == pi::ai::ContentType::Text) text += block.text;
    }
    if (text.find("branch summary text") != std::string::npos) foundBranchSummary = true;
  }
  CHECK(foundBranchSummary);
}

void testPromptHistory() {
  using pi::session::PromptHistory;

  auto userMessage = [](const std::string& text) {
    Json message = Json::object();
    message.set("role", "user");
    message.set("timestamp", static_cast<int64_t>(42));
    Json block = Json::object();
    block.set("type", "text");
    block.set("text", text);
    message.set("content", Json::array({block}));
    return message;
  };
  auto assistantMessage = []() {
    Json message = Json::object();
    message.set("role", "assistant");
    Json block = Json::object();
    block.set("type", "text");
    block.set("text", "reply");
    message.set("content", Json::array({block}));
    return message;
  };

  SessionStore store = SessionStore::create("/tmp/project");
  store.appendMessage(userMessage("one"));
  store.appendMessage(assistantMessage());
  store.appendMessage(userMessage("two"));
  PromptHistory history = PromptHistory::fromSession(store);
  CHECK_EQ(history.size(), static_cast<size_t>(2));
  if (history.size() == 2) {
    CHECK_EQ(history.entries()[0].text, std::string("one"));
    CHECK_EQ(history.entries()[1].text, std::string("two"));
    CHECK_EQ(history.entries()[1].timestamp, static_cast<int64_t>(42));
    CHECK(!history.entries()[1].entryId.empty());
  }

  history.add("three");
  CHECK_EQ(history.size(), static_cast<size_t>(3));
  history.add("three");
  CHECK_EQ(history.size(), static_cast<size_t>(3));
  history.add("");

  std::string current = "draft text";
  CHECK(!history.next(current));
  CHECK(history.previous(current));
  CHECK_EQ(current, std::string("three"));
  CHECK(history.previous(current));
  CHECK_EQ(current, std::string("two"));
  CHECK(history.previous(current));
  CHECK_EQ(current, std::string("one"));
  CHECK(!history.previous(current));
  CHECK_EQ(current, std::string("one"));
  CHECK(history.next(current));
  CHECK_EQ(current, std::string("two"));
  CHECK(history.next(current));
  CHECK_EQ(current, std::string("three"));
  CHECK(history.next(current));
  CHECK_EQ(current, std::string("draft text"));
  CHECK(!history.navigating());
  CHECK(!history.next(current));

  history.clear();
  CHECK(history.empty());
  CHECK(!history.previous(current));
}

}  // namespace

void testUsageTotals() {
  // Usage totals accumulate across the session entries.
  UsageTotals totals = createUsageTotals();
  CHECK_EQ(totals.tokens(), 0);
  Json usage = Json::object();
  usage.set("input", 10);
  usage.set("output", 4);
  usage.set("cacheRead", 2);
  usage.set("cacheWrite", 1);
  Json cost = Json::object();
  cost.set("total", 0.25);
  usage.set("cost", cost);
  addUsageToTotals(&totals, usage);
  addUsageToTotals(&totals, usage);
  CHECK_EQ(totals.input, 20);
  CHECK_EQ(totals.output, 8);
  CHECK_EQ(totals.cacheRead, 4);
  CHECK_EQ(totals.cacheWrite, 2);
  CHECK_EQ(totals.tokens(), 34);
  CHECK(totals.cost > 0.49 && totals.cost < 0.51);

  // The breakdown groups by provider/model and keeps tool usage separate.
  std::vector<SessionEntry> entries;
  auto assistant = [&](const char* provider, const char* model, double costValue) {
    SessionEntry entry;
    entry.type = "message";
    Json message = Json::object();
    message.set("role", "assistant");
    message.set("provider", provider);
    message.set("model", model);
    message.set("responseModel", model);
    Json usageValue = Json::object();
    usageValue.set("input", 5);
    usageValue.set("output", 3);
    Json usageCost = Json::object();
    usageCost.set("total", costValue);
    usageValue.set("cost", usageCost);
    message.set("usage", usageValue);
    entry.raw = Json::object();
    entry.raw.set("type", "message");
    entry.raw.set("message", message);
    entries.push_back(entry);
  };
  assistant("openai", "gpt-5", 1.5);
  assistant("openai", "gpt-5", 0.5);
  assistant("anthropic", "claude", 2.0);

  SessionEntry toolEntry;
  toolEntry.type = "message";
  Json toolMessage = Json::object();
  toolMessage.set("role", "toolResult");
  Json toolUsage = Json::object();
  toolUsage.set("input", 1);
  toolUsage.set("output", 1);
  toolMessage.set("usage", toolUsage);
  toolEntry.raw = Json::object();
  toolEntry.raw.set("type", "message");
  toolEntry.raw.set("message", toolMessage);
  entries.push_back(toolEntry);

  const auto rows = getUsageCostBreakdown(entries);
  CHECK_EQ(rows.size(), static_cast<size_t>(3));
  CHECK_EQ(rows[0].key, std::string("anthropic/claude"));
  CHECK(rows[0].cost > 1.99);
  CHECK_EQ(rows[1].key, std::string("openai/gpt-5"));
  CHECK(rows[1].cost > 1.99);
  CHECK_EQ(rows[2].key, std::string("Tools/summaries"));
  CHECK_EQ(rows[2].tokens, static_cast<int64_t>(2));
}

int main() {
  testStrictJsonl();
  testSessionTreeAndPiFormat();
  testContextEditsAndCustomMessages();
  testCompactionPreservesSystemPrompt();
  testSkills();
  testPromptTemplates();
  testPromptHistory();
  testCompactionHelpersAndBranchSummary();
  testUsageTotals();
  if (failures == 0) {
    std::cout << "session tests passed\n";
    return 0;
  }
  std::cerr << failures << " check(s) failed\n";
  return 1;
}
