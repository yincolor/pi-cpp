#include "pi/session/session.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

#include "internal.hpp"

namespace pi::session {

using pi::agent::AgentMessage;
using pi::agent::ToolResultMessage;
using pi::ai::ContentBlock;
using pi::ai::ContentType;
using pi::ai::Json;
using pi::ai::StopReason;

namespace detail {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string jsonStringValue(const Json& object, const char* key, const std::string& fallback = "") {
  if (const Json* value = object.find(key); value && value->isString()) return value->asString();
  return fallback;
}

int64_t jsonNumValue(const Json& object, const char* key, int64_t fallback = 0) {
  if (const Json* value = object.find(key); value && value->isNumber()) return value->asInt();
  return fallback;
}

double jsonDoubleValue(const Json& object, const char* key, double fallback = 0.0) {
  if (const Json* value = object.find(key); value && value->isNumber()) return value->asDouble();
  return fallback;
}

ContentBlock parseBlock(const Json& block) {
  const std::string type = block.stringOr("type");
  if (type == "text") {
    return ContentBlock::makeText(block.stringOr("text"));
  }
  if (type == "thinking") {
    ContentBlock out = ContentBlock::makeThinking(block.stringOr("thinking"), block.stringOr("thinkingSignature"));
    out.redacted = block.boolOr("redacted", false);
    return out;
  }
  if (type == "toolCall") {
    ContentBlock out = ContentBlock::makeToolCall(block.stringOr("id"), block.stringOr("name"),
                                                   block.find("arguments") && block.at("arguments").isObject()
                                                       ? block.at("arguments")
                                                       : Json::object());
    out.argumentsError = block.stringOr("argumentsError");
    return out;
  }
  if (type == "image") {
    return ContentBlock::makeImage(block.stringOr("data"), block.stringOr("mimeType"));
  }
  return ContentBlock::makeText(block.dump());
}

std::vector<ContentBlock> parseBlocks(const Json* content) {
  std::vector<ContentBlock> blocks;
  if (!content) return blocks;
  if (content->isString()) {
    blocks.push_back(ContentBlock::makeText(content->asString()));
    return blocks;
  }
  if (content->isArray()) {
    for (const auto& item : content->asArray()) {
      if (item.isObject()) blocks.push_back(parseBlock(item));
    }
  }
  return blocks;
}

pi::ai::Usage parseUsage(const Json& usageJson) {
  pi::ai::Usage usage;
  if (!usageJson.isObject()) return usage;
  usage.input = jsonNumValue(usageJson, "input");
  usage.output = jsonNumValue(usageJson, "output");
  usage.cacheRead = jsonNumValue(usageJson, "cacheRead");
  usage.cacheWrite = jsonNumValue(usageJson, "cacheWrite");
  if (const Json* v = usageJson.find("cacheWrite1h"); v && v->isNumber()) usage.cacheWrite1h = v->asInt();
  if (const Json* v = usageJson.find("reasoning"); v && v->isNumber()) usage.reasoning = v->asInt();
  if (const Json* v = usageJson.find("imageOutput"); v && v->isNumber()) usage.imageOutput = v->asInt();
  usage.totalTokens = jsonNumValue(usageJson, "totalTokens");
  if (const Json* cost = usageJson.find("cost"); cost && cost->isObject()) {
    usage.cost.input = jsonDoubleValue(*cost, "input");
    usage.cost.output = jsonDoubleValue(*cost, "output");
    usage.cost.cacheRead = jsonDoubleValue(*cost, "cacheRead");
    usage.cost.cacheWrite = jsonDoubleValue(*cost, "cacheWrite");
    usage.cost.total = jsonDoubleValue(*cost, "total");
    usage.cost.totalFromProvider = cost->boolOr("totalFromProvider", false);
  }
  return usage;
}

}  // namespace

std::string contentToText(const Json& content) {
  if (content.isString()) return content.asString();
  std::string text;
  if (content.isArray()) {
    for (const auto& block : content.asArray()) {
      if (!block.isObject()) continue;
      const std::string type = block.stringOr("type");
      if (type == "text") {
        text += block.stringOr("text");
      } else if (type == "thinking") {
        text += block.stringOr("thinking");
      }
    }
  }
  return text;
}

std::vector<Json> contentToBlocks(const Json& content) {
  if (content.isString()) {
    Json block = Json::object();
    block.set("type", "text");
    block.set("text", content.asString());
    return {block};
  }
  if (content.isArray()) {
    std::vector<Json> blocks;
    for (const auto& item : content.asArray()) {
      if (item.isObject()) blocks.push_back(item);
    }
    return blocks;
  }
  return {};
}

int64_t isoToMs(const std::string& iso, int64_t fallback) {
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6) {
    return fallback;
  }
  // Howard Hinnant's days_from_civil (proleptic Gregorian, UTC).
  int y = year - (month <= 2 ? 1 : 0);
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = static_cast<unsigned>(y - era * 400);
  unsigned doy = (153 * static_cast<unsigned>(month + (month > 2 ? -3 : 9)) + 2) / 5 +
                 static_cast<unsigned>(day) - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
  int64_t ms = (days * 86400 + hour * 3600 + minute * 60 + second) * 1000;
  size_t pos = iso.find('.');
  if (pos != std::string::npos) {
    int millis = 0;
    int digits = 0;
    ++pos;
    while (pos < iso.size() && iso[pos] >= '0' && iso[pos] <= '9' && digits < 3) {
      millis = millis * 10 + (iso[pos] - '0');
      ++pos;
      ++digits;
    }
    while (digits < 3) {
      millis *= 10;
      ++digits;
    }
    ms += millis;
  }
  return ms;
}

AgentMessage agentMessageFromJson(const Json& json) {
  const std::string role = json.stringOr("role");
  if (role == "bashExecution") {
    const std::string command = json.stringOr("command");
    const std::string output = json.stringOr("output");
    std::string text = "Ran `" + command + "`\n";
    if (!output.empty()) {
      text += "```\n" + output + "\n```";
    } else {
      text += "(no output)";
    }
    if (json.boolOr("cancelled", false)) {
      text += "\n\n(command cancelled)";
    } else if (const Json* exitCode = json.find("exitCode");
               exitCode && exitCode->isNumber() && exitCode->asInt() != 0) {
      text += "\n\nCommand exited with code " + std::to_string(exitCode->asInt());
    }
    if (json.boolOr("truncated", false)) {
      const std::string fullPath = json.stringOr("fullOutputPath");
      const std::string fullError = json.stringOr("fullOutputError");
      if (!fullPath.empty()) text += "\n\n[Output truncated. Full output: " + fullPath + "]";
      else if (!fullError.empty()) text += "\n\n[Output truncated. Could not save the full output: " + fullError + "]";
      else text += "\n\n[Output truncated]";
    }
    AgentMessage msg = AgentMessage::makeUser(text);
    msg.timestamp = jsonNumValue(json, "timestamp", msg.timestamp);
    return msg;
  }
  if (role == "system") {
    AgentMessage msg = AgentMessage::makeSystem(contentToText(json.find("content") ? json.at("content") : Json()));
    msg.timestamp = jsonNumValue(json, "timestamp", msg.timestamp);
    return msg;
  }
  if (role == "user") {
    std::vector<ContentBlock> blocks = parseBlocks(json.find("content"));
    AgentMessage msg = AgentMessage::makeUser(std::move(blocks));
    msg.timestamp = jsonNumValue(json, "timestamp", msg.timestamp);
    return msg;
  }
  if (role == "assistant") {
    pi::ai::AssistantMessage assistant;
    assistant.content = parseBlocks(json.find("content"));
    assistant.api = jsonStringValue(json, "api");
    assistant.provider = jsonStringValue(json, "provider");
    assistant.model = jsonStringValue(json, "model");
    if (const Json* v = json.find("responseModel"); v && v->isString()) assistant.responseModel = v->asString();
    if (const Json* v = json.find("responseId"); v && v->isString()) assistant.responseId = v->asString();
    assistant.usage = parseUsage(json.find("usage") ? json.at("usage") : Json());
    assistant.stopReason = pi::ai::stopReasonFromString(jsonStringValue(json, "stopReason", "stop"));
    if (const Json* v = json.find("errorMessage"); v && v->isString()) assistant.errorMessage = v->asString();
    if (const Json* v = json.find("rawStopReason"); v && v->isString()) assistant.rawStopReason = v->asString();
    if (const Json* v = json.find("thinkingLevel"); v && v->isString()) assistant.thinkingLevel = v->asString();
    if (const Json* v = json.find("durationMs"); v && v->isNumber()) assistant.durationMs = v->asInt();
    if (const Json* v = json.find("diagnostics"); v && v->isArray()) assistant.diagnostics = *v;
    assistant.timestamp = jsonNumValue(json, "timestamp", nowMs());
    return AgentMessage::makeAssistant(std::move(assistant));
  }
  if (role == "toolResult") {
    ToolResultMessage result;
    result.toolCallId = jsonStringValue(json, "toolCallId");
    result.toolName = jsonStringValue(json, "toolName");
    result.content = parseBlocks(json.find("content"));
    if (const Json* d = json.find("details"); d && !d->isNull()) result.details = *d;
    if (const Json* u = json.find("usage"); u && u->isObject()) result.usage = parseUsage(*u);
    // Sessions written before nested-call records existed simply lack the key.
    if (const Json* n = json.find("nestedCalls"); n && n->isObject()) {
      pi::agent::NestedToolCalls nested;
      if (const Json* calls = n->find("calls"); calls && calls->isArray()) {
        for (const auto& item : calls->asArray()) {
          if (!item.isObject()) continue;
          pi::agent::NestedToolCallRecord record;
          record.id = jsonStringValue(item, "id");
          record.name = jsonStringValue(item, "name");
          if (const Json* args = item.find("arguments"); args && !args->isNull()) {
            record.arguments = *args;
          }
          if (const Json* bytes = item.find("argumentsBytes"); bytes && bytes->isNumber()) {
            record.argumentsBytes = bytes->asInt();
          }
          record.status = jsonStringValue(item, "status", "unfinished");
          if (const Json* duration = item.find("durationMs"); duration && duration->isNumber()) {
            record.durationMs = duration->asInt();
          }
          if (const Json* error = item.find("error"); error && error->isString()) {
            record.error = error->asString();
          }
          nested.calls.push_back(std::move(record));
        }
      }
      nested.complete = n->boolOr("complete", true);
      result.nestedCalls = std::move(nested);
    }
    result.isError = json.boolOr("isError", false);
    result.timestamp = jsonNumValue(json, "timestamp", nowMs());
    if (const Json* v = json.find("durationMs"); v && v->isNumber()) result.durationMs = v->asInt();
    return AgentMessage::makeToolResult(std::move(result));
  }
  // Unknown/custom role persisted in a session: expose as user text so it
  // still reaches the model safely.
  AgentMessage msg = AgentMessage::makeUser(contentToText(json.find("content") ? json.at("content") : Json(json.dump())));
  msg.timestamp = jsonNumValue(json, "timestamp", msg.timestamp);
  return msg;
}

std::string compactionSummaryText(const std::string& summary) {
  return "The conversation history before this point was compacted into the following summary:\n\n"
         "<summary>\n" +
         summary + "\n</summary>";
}

std::string branchSummaryText(const std::string& summary) {
  return "The following is a summary of a branch that this conversation came back from:\n\n"
         "<summary>\n" +
         summary + "\n</summary>";
}

Json makeUserMessageJson(const std::string& text, int64_t timestamp) {
  Json block = Json::object();
  block.set("type", "text");
  block.set("text", text);
  Json content = Json::array();
  content.push(std::move(block));
  Json message = Json::object();
  message.set("role", "user");
  message.set("content", std::move(content));
  message.set("timestamp", timestamp);
  return message;
}

Json systemMessageFromPath(const std::vector<const SessionEntry*>& path, bool* hadSystemMessage) {
  std::string content;
  std::map<std::string, std::string> sections;
  std::vector<std::string> order;
  std::map<std::string, Json> tools;
  bool any = false;
  int64_t timestamp = nowMs();

  for (const SessionEntry* entry : path) {
    if (!entry || !entry->isMessage() || entry->messageRole() != "system") continue;
    const Json& message = *entry->message();
    any = true;
    if (const Json* ts = message.find("timestamp"); ts && ts->isNumber()) timestamp = ts->asInt();
    std::string text = contentToText(message.find("content") ? message.at("content") : Json());
    if (!text.empty()) {
      if (!content.empty()) content += "\n\n";
      content += text;
    }
    if (const Json* secs = message.find("sections"); secs && secs->isObject()) {
      for (const auto& kv : secs->asObject()) {
        if (kv.second.isNull()) {
          sections.erase(kv.first);
          order.erase(std::remove(order.begin(), order.end(), kv.first), order.end());
        } else if (kv.second.isString()) {
          if (!sections.count(kv.first)) order.push_back(kv.first);
          sections[kv.first] = kv.second.asString();
        }
      }
    }
    if (const Json* removed = message.find("toolsRemoved"); removed && removed->isArray()) {
      for (const auto& tool : removed->asArray()) {
        if (tool.isObject() && tool.has("name")) tools.erase(tool.stringOr("name"));
      }
    }
    if (const Json* added = message.find("toolsAdded"); added && added->isArray()) {
      for (const auto& tool : added->asArray()) {
        if (tool.isObject() && tool.has("name")) tools[tool.stringOr("name")] = tool;
      }
    }
  }
  if (hadSystemMessage) *hadSystemMessage = any;
  if (!any && tools.empty()) return Json();

  Json json = Json::object();
  json.set("role", "system");
  json.set("content", content);
  if (!sections.empty()) {
    Json secs = Json::object();
    // Preserve order through a map of sections for deterministic output.
    for (const auto& key : order) {
      auto found = sections.find(key);
      if (found != sections.end()) secs.set(key, found->second);
    }
    json.set("sections", std::move(secs));
  }
  if (!tools.empty()) {
    Json added = Json::array();
    for (const auto& kv : tools) added.push(kv.second);
    json.set("toolsAdded", std::move(added));
  }
  json.set("timestamp", timestamp);
  return json;
}

std::vector<AgentMessage> projectEntryMessages(const SessionEntry& entry,
                                               const std::map<std::string, const SessionEntry*>& edits) {
  std::vector<AgentMessage> out;
  auto applyEdit = [&](const Json& message) -> std::optional<Json> {
    auto found = edits.find(entry.id);
    if (found == edits.end()) return message;
    const SessionEntry* edit = found->second;
    const Json* replacement = edit->raw.find("replacement");
    if (!replacement || replacement->isNull()) return std::nullopt;
    if (!replacement->isObject()) return message;
    const Json* content = replacement->find("content");
    if (!content) return message;
    Json changed = message;
    if (content->isString() && (message.stringOr("role") == "assistant" ||
                                message.stringOr("role") == "toolResult")) {
      Json block = Json::object();
      block.set("type", "text");
      block.set("text", content->asString());
      Json array = Json::array();
      array.push(std::move(block));
      changed.set("content", std::move(array));
    } else {
      changed.set("content", *content);
    }
    return changed;
  };

  if (entry.type == "message") {
    const Json* message = entry.message();
    if (!message || !message->isObject()) return out;
    const std::string role = message->stringOr("role");
    if (role == "system") return out;
    if (role == "bashExecution" && message->boolOr("excludeFromContext", false)) return out;
    auto projected = applyEdit(*message);
    if (!projected) return out;
    out.push_back(agentMessageFromJson(*projected));
    return out;
  }
  if (entry.type == "custom_message") {
    const Json* content = entry.raw.find("content");
    if (!content) return out;
    Json message = Json::object();
    message.set("role", "user");
    message.set("content", *content);
    message.set("timestamp", isoToMs(entry.timestamp, nowMs()));
    auto projected = applyEdit(message);
    if (!projected) return out;
    out.push_back(agentMessageFromJson(*projected));
    return out;
  }
  if (entry.type == "branch_summary") {
    const std::string summary = entry.stringField("summary");
    Json message = Json::object();
    message.set("role", "user");
    Json content = Json::array();
    Json block = Json::object();
    block.set("type", "text");
    block.set("text", branchSummaryText(summary));
    content.push(std::move(block));
    message.set("content", std::move(content));
    message.set("timestamp", isoToMs(entry.timestamp, nowMs()));
    out.push_back(agentMessageFromJson(message));
    return out;
  }
  return out;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Strict JSONL + identifiers
// ---------------------------------------------------------------------------

std::vector<std::string> splitJsonlStrict(std::string_view content) {
  std::vector<std::string> lines;
  size_t start = 0;
  for (size_t i = 0; i < content.size(); ++i) {
    if (content[i] != '\n') continue;
    std::string line(content.substr(start, i - start));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
    start = i + 1;
  }
  if (start < content.size()) {
    std::string line(content.substr(start));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
  }
  return lines;
}

bool readJsonlFile(const std::filesystem::path& path, std::vector<Json>& records,
                   std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open " + path.string();
    return false;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  const std::string content = buffer.str();
  const auto lines = splitJsonlStrict(content);
  records.clear();
  size_t lineNumber = 0;
  for (const auto& line : lines) {
    ++lineNumber;
    if (line.empty()) {
      if (error) *error = "empty JSONL line at line " + std::to_string(lineNumber);
      return false;
    }
    std::string parseError;
    Json record = Json::parse(line, &parseError);
    if (!parseError.empty()) {
      if (error) {
        *error = "JSON parse error at line " + std::to_string(lineNumber) + ": " + parseError;
      }
      return false;
    }
    records.push_back(std::move(record));
  }
  return true;
}

std::string serializeJsonLine(const Json& record) {
  std::string out = record.dump();
  out.push_back('\n');
  return out;
}

bool writeJsonlFile(const std::filesystem::path& path, const std::vector<Json>& records,
                    std::string* error) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      if (error) *error = "cannot create directory " + path.parent_path().string() + ": " + ec.message();
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write " + path.string();
    return false;
  }
  for (const auto& record : records) {
    const std::string line = serializeJsonLine(record);
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    if (!out) {
      if (error) *error = "write failed for " + path.string();
      return false;
    }
  }
  out.flush();
  if (!out) {
    if (error) *error = "flush failed for " + path.string();
    return false;
  }
  return true;
}

bool appendJsonlLine(const std::filesystem::path& path, const Json& record,
                     std::string* error) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      if (error) *error = "cannot create directory: " + ec.message();
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::app);
  if (!out) {
    if (error) *error = "cannot open " + path.string() + " for append";
    return false;
  }
  const std::string line = serializeJsonLine(record);
  out.write(line.data(), static_cast<std::streamsize>(line.size()));
  out.flush();
  if (!out) {
    if (error) *error = "append failed for " + path.string();
    return false;
  }
  return true;
}

std::string nowIso8601() {
  using namespace std::chrono;
  auto now = system_clock::now();
  auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
  if (ms < 0) ms += 1000;
  std::time_t seconds = system_clock::to_time_t(now);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &seconds);
#else
  gmtime_r(&seconds, &tm);
#endif
  char buffer[96];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                static_cast<int>(ms));
  return buffer;
}

std::string generateSessionId() {
  static std::mt19937_64 generator(std::random_device{}());
  std::uniform_int_distribution<uint64_t> distribution;
  uint64_t a = distribution(generator);
  uint64_t b = distribution(generator);
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%08llx-%04llx-%04llx-%04llx-%012llx",
                static_cast<unsigned long long>(a >> 32),
                static_cast<unsigned long long>((a >> 16) & 0xFFFF),
                static_cast<unsigned long long>(a & 0xFFFF),
                static_cast<unsigned long long>((b >> 48) & 0xFFFF),
                static_cast<unsigned long long>(b & 0xFFFFFFFFFFFFULL));
  return buffer;
}

std::string generateShortId() {
  static std::mt19937_64 generator(std::random_device{}());
  std::uniform_int_distribution<uint32_t> distribution(0, 0xFFFFFFFFu);
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%08x", distribution(generator));
  return buffer;
}

std::filesystem::path defaultSessionDir(const std::filesystem::path& cwd,
                                        const std::filesystem::path& agentDir) {
  std::error_code ec;
  std::filesystem::path resolved = std::filesystem::weakly_canonical(cwd, ec);
  if (ec) resolved = std::filesystem::absolute(cwd, ec);
  std::string text = resolved.generic_string();
  if (!text.empty() && text.front() == '/') text.erase(0, 1);
  for (char& c : text) {
    if (c == '/' || c == '\\' || c == ':') c = '-';
  }
  return agentDir / "sessions" / ("--" + text + "--");
}

std::filesystem::path sessionFilePath(const std::filesystem::path& cwd,
                                      const std::filesystem::path& agentDir,
                                      const std::string& sessionId) {
  std::string timestamp = nowIso8601();
  for (char& c : timestamp) {
    if (c == ':' || c == '.') c = '-';
  }
  return defaultSessionDir(cwd, agentDir) / (timestamp + "_" + sessionId + ".jsonl");
}

// ---------------------------------------------------------------------------
// SessionHeader / SessionEntry
// ---------------------------------------------------------------------------

Json SessionHeader::toJson() const {
  Json json = Json::object();
  json.set("type", "session");
  json.set("version", version);
  json.set("id", id);
  json.set("timestamp", timestamp);
  json.set("cwd", cwd);
  if (parentSession) json.set("parentSession", *parentSession);
  return json;
}

bool SessionHeader::fromJson(const Json& json, SessionHeader& out, std::string* error) {
  if (!json.isObject() || json.stringOr("type") != "session") {
    if (error) *error = "first JSONL record must be a session header";
    return false;
  }
  out.version = static_cast<int>(json.intOr("version", 1));
  out.id = json.stringOr("id");
  out.timestamp = json.stringOr("timestamp");
  out.cwd = json.stringOr("cwd");
  if (const Json* parent = json.find("parentSession"); parent && parent->isString()) {
    out.parentSession = parent->asString();
  } else {
    out.parentSession.reset();
  }
  if (out.id.empty()) {
    if (error) *error = "session header missing id";
    return false;
  }
  return true;
}

const Json* SessionEntry::get(const char* key) const { return raw.find(key); }

std::string SessionEntry::stringField(const char* key, const std::string& fallback) const {
  if (const Json* value = raw.find(key); value && value->isString()) return value->asString();
  return fallback;
}

bool SessionEntry::isMessage() const { return type == "message"; }

std::string SessionEntry::messageRole() const {
  const Json* msg = message();
  return msg && msg->isObject() ? msg->stringOr("role") : "";
}

const Json* SessionEntry::message() const {
  if (type != "message") return nullptr;
  const Json* msg = raw.find("message");
  return msg && msg->isObject() ? msg : nullptr;
}

std::string SessionEntry::text() const {
  const Json* msg = message();
  if (!msg) return "";
  const Json* content = msg->find("content");
  return content ? detail::contentToText(*content) : "";
}

// ---------------------------------------------------------------------------
// SessionStore
// ---------------------------------------------------------------------------

SessionStore SessionStore::create(std::string cwd, std::optional<std::string> sessionId,
                                  std::optional<std::string> parentSession) {
  SessionStore store;
  store.header_.version = 3;
  store.header_.id = sessionId && !sessionId->empty() ? *sessionId : generateSessionId();
  store.header_.timestamp = nowIso8601();
  store.header_.cwd = std::move(cwd);
  store.header_.parentSession = std::move(parentSession);
  store.leaf_.reset();
  return store;
}

bool SessionStore::loadFromString(std::string_view content, SessionStore& out,
                                  std::string* error) {
  const auto lines = splitJsonlStrict(content);
  if (lines.empty()) {
    if (error) *error = "empty session file";
    return false;
  }
  std::string parseError;
  Json headerJson = Json::parse(lines[0], &parseError);
  if (!parseError.empty()) {
    if (error) *error = "session header parse error: " + parseError;
    return false;
  }
  SessionStore store;
  if (!SessionHeader::fromJson(headerJson, store.header_, error)) return false;
  const int originalVersion = store.header_.version;
  store.header_.version = 3;

  std::set<std::string> ids;
  std::string prevId;
  bool havePrev = false;

  for (size_t i = 1; i < lines.size(); ++i) {
    if (lines[i].empty()) continue;
    Json raw = Json::parse(lines[i], &parseError);
    if (!parseError.empty()) {
      if (error) *error = "session entry parse error at line " + std::to_string(i + 1) + ": " + parseError;
      return false;
    }
    if (!raw.isObject()) {
      if (error) *error = "session entry line " + std::to_string(i + 1) + " is not an object";
      return false;
    }
    SessionEntry entry;
    entry.type = raw.stringOr("type");
    entry.id = raw.stringOr("id");
    if (originalVersion < 2 && entry.id.empty()) {
      do {
        entry.id = generateShortId();
      } while (ids.count(entry.id));
      raw.set("id", entry.id);
      if (havePrev) {
        raw.set("parentId", prevId);
        entry.parentId = prevId;
      } else {
        raw.set("parentId", Json());
      }
      if (entry.type == "compaction" && raw.has("firstKeptEntryIndex")) {
        // Legacy migration is best-effort: resolve against already parsed entries.
        int64_t index = raw.intOr("firstKeptEntryIndex", -1);
        if (index >= 1 && static_cast<size_t>(index) <= store.entries_.size()) {
          raw.set("firstKeptEntryId", store.entries_[static_cast<size_t>(index - 1)].id);
        }
      }
    } else {
      if (const Json* parent = raw.find("parentId"); parent && parent->isString()) {
        entry.parentId = parent->asString();
      } else {
        entry.parentId.reset();
      }
    }
    entry.timestamp = raw.stringOr("timestamp");
    if (originalVersion < 3 && entry.type == "message") {
      if (const Json* msg = raw.find("message"); msg && msg->isObject() &&
          msg->stringOr("role") == "hookMessage") {
        Json patched = raw;
        Json message = msg->isObject() ? *msg : Json::object();
        message.set("role", "custom");
        patched.set("message", std::move(message));
        raw = std::move(patched);
      }
    }
    entry.raw = std::move(raw);
    if (entry.id.empty()) {
      do {
        entry.id = generateShortId();
      } while (ids.count(entry.id));
      entry.raw.set("id", entry.id);
    }
    ids.insert(entry.id);
    if (originalVersion < 2) {
      prevId = entry.id;
      havePrev = true;
    }
    store.entries_.push_back(std::move(entry));
  }
  store.leaf_.reset();
  if (!store.entries_.empty()) store.leaf_ = store.entries_.back().id;
  out = std::move(store);
  return true;
}

bool SessionStore::loadFromFile(const std::filesystem::path& path, SessionStore& out,
                                std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open session file: " + path.string();
    return false;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return loadFromString(buffer.str(), out, error);
}

bool SessionStore::saveToFile(const std::filesystem::path& path, std::string* error) const {
  std::vector<Json> records;
  records.push_back(header_.toJson());
  for (const auto& entry : entries_) records.push_back(entry.raw);
  return writeJsonlFile(path, records, error);
}

std::string SessionStore::toJsonl() const {
  std::string out = serializeJsonLine(header_.toJson()) + "\n";
  for (const auto& entry : entries_) out += serializeJsonLine(entry.raw) + "\n";
  return out;
}

bool SessionStore::writeHeaderToFile(const std::filesystem::path& path,
                                     std::string* error) const {
  return writeJsonlFile(path, {header_.toJson()}, error);
}

bool SessionStore::appendToFile(const std::filesystem::path& path, const SessionEntry& entry,
                                std::string* error) const {
  return appendJsonlLine(path, entry.raw, error);
}

std::string SessionStore::sessionName() const {
  std::string name;
  for (const auto& entry : entries_) {
    if (entry.type == "session_info") {
      if (const Json* value = entry.raw.find("name"); value && value->isString()) name = value->asString();
    }
  }
  return name;
}

const SessionEntry* SessionStore::findEntry(const std::string& id) const {
  for (const auto& entry : entries_) {
    if (entry.id == id) return &entry;
  }
  return nullptr;
}

void SessionStore::setLeaf(std::optional<std::string> leafId) {
  if (leafId && !findEntry(*leafId)) {
    throw std::invalid_argument("Unknown session entry: " + *leafId);
  }
  leaf_ = std::move(leafId);
}

std::vector<const SessionEntry*> SessionStore::pathToUnchecked(
    const std::optional<std::string>& leafId) const {
  std::vector<const SessionEntry*> path;
  std::set<std::string> seen;
  std::optional<std::string> current = leafId;
  while (current) {
    if (seen.count(*current)) break;
    seen.insert(*current);
    const SessionEntry* entry = findEntry(*current);
    if (!entry) break;
    path.push_back(entry);
    current = entry->parentId;
  }
  std::reverse(path.begin(), path.end());
  return path;
}

std::vector<const SessionEntry*> SessionStore::pathTo(
    const std::optional<std::string>& leafId) const {
  if (!leafId) return {};
  return pathToUnchecked(leafId);
}

std::vector<const SessionEntry*> SessionStore::childrenOf(
    const std::optional<std::string>& parentId) const {
  std::vector<const SessionEntry*> result;
  for (const auto& entry : entries_) {
    if (entry.parentId == parentId) result.push_back(&entry);
  }
  return result;
}

std::vector<const SessionEntry*> SessionStore::buildContextEntries() const {
  return buildContextEntries(leaf_);
}

std::vector<const SessionEntry*> SessionStore::buildContextEntries(
    const std::optional<std::string>& leafId) const {
  const auto path = pathTo(leafId);
  const SessionEntry* compaction = nullptr;
  size_t compactionIndex = 0;
  for (size_t i = 0; i < path.size(); ++i) {
    if (path[i]->type == "compaction") {
      compaction = path[i];
      compactionIndex = i;
    }
  }
  if (!compaction) return path;

  std::vector<const SessionEntry*> contextEntries;
  contextEntries.push_back(compaction);
  const std::string firstKept = compaction->stringField("firstKeptEntryId");
  bool foundFirstKept = false;
  if (!firstKept.empty() && firstKept != compaction->id) {
    for (size_t i = 0; i < compactionIndex; ++i) {
      const SessionEntry* entry = path[i];
      if (entry->id == firstKept) foundFirstKept = true;
      if (foundFirstKept && !(entry->isMessage() && entry->messageRole() == "system")) {
        contextEntries.push_back(entry);
      }
    }
  }
  for (size_t i = compactionIndex + 1; i < path.size(); ++i) {
    contextEntries.push_back(path[i]);
  }
  return contextEntries;
}

void SessionStore::forkFrom(const std::optional<std::string>& parentId) {
  if (parentId && !findEntry(*parentId)) {
    throw std::invalid_argument("Unknown session entry: " + *parentId);
  }
  leaf_ = parentId;
}

std::string SessionStore::generateEntryId() const {
  for (int attempt = 0; attempt < 100; ++attempt) {
    std::string id = generateShortId();
    if (!findEntry(id)) return id;
  }
  return generateSessionId();
}

SessionEntry SessionStore::appendEntry(const std::string& type, const Json& fields) {
  SessionEntry entry;
  entry.type = type;
  entry.id = generateEntryId();
  entry.parentId = leaf_;
  entry.timestamp = nowIso8601();
  Json raw = fields.isObject() ? fields : Json::object();
  raw.set("type", type);
  raw.set("id", entry.id);
  raw.set("parentId", entry.parentId ? Json(*entry.parentId) : Json());
  raw.set("timestamp", entry.timestamp);
  entry.raw = std::move(raw);
  entries_.push_back(entry);
  leaf_ = entry.id;
  return entry;
}

SessionEntry SessionStore::appendMessage(const Json& messageJson) {
  Json fields = Json::object();
  fields.set("message", messageJson);
  return appendEntry("message", fields);
}

SessionEntry SessionStore::appendMessage(const AgentMessage& message) {
  return appendMessage(pi::agent::agentMessageToJson(message));
}

SessionEntry SessionStore::appendModelChange(const std::string& provider,
                                             const std::string& modelId) {
  Json fields = Json::object();
  fields.set("provider", provider);
  fields.set("modelId", modelId);
  return appendEntry("model_change", fields);
}

SessionEntry SessionStore::appendThinkingLevelChange(const std::string& thinkingLevel) {
  Json fields = Json::object();
  fields.set("thinkingLevel", thinkingLevel);
  return appendEntry("thinking_level_change", fields);
}

SessionEntry SessionStore::appendCompaction(const std::string& summary,
                                            const std::string& firstKeptEntryId,
                                            int64_t tokensBefore, const Json* details,
                                            const Json* systemMessage, const Json* usage) {
  Json fields = Json::object();
  fields.set("summary", summary);
  fields.set("firstKeptEntryId", firstKeptEntryId);
  fields.set("tokensBefore", tokensBefore);
  if (details && !details->isNull()) fields.set("details", *details);
  if (systemMessage && systemMessage->isObject()) fields.set("systemMessage", *systemMessage);
  if (usage && usage->isObject() && !usage->asObject().empty()) fields.set("usage", *usage);
  return appendEntry("compaction", fields);
}

SessionEntry SessionStore::appendBranchSummary(const std::string& fromId,
                                               const std::string& summary,
                                               const Json* details, const Json* usage,
                                               bool fromHook) {
  Json fields = Json::object();
  fields.set("fromId", fromId);
  fields.set("summary", summary);
  if (details && !details->isNull()) fields.set("details", *details);
  if (usage && usage->isObject() && !usage->asObject().empty()) fields.set("usage", *usage);
  if (fromHook) fields.set("fromHook", true);
  return appendEntry("branch_summary", fields);
}

SessionEntry SessionStore::appendCustom(const std::string& customType, const Json& data) {
  Json fields = Json::object();
  fields.set("customType", customType);
  fields.set("data", data);
  return appendEntry("custom", fields);
}

SessionEntry SessionStore::appendUsage(const std::string& kind, const std::string& provider,
                                       const std::string& model, const Json& usage,
                                       const std::string& note) {
  Json fields = Json::object();
  fields.set("kind", kind.empty() ? "extension" : kind);
  fields.set("provider", provider);
  fields.set("model", model);
  fields.set("usage", usage.isObject() ? usage : Json::object());
  if (!note.empty()) fields.set("note", note);
  return appendEntry("usage", fields);
}

SessionEntry SessionStore::appendCustomMessage(const std::string& customType, const Json& content,
                                               bool display, const Json* details) {
  Json fields = Json::object();
  fields.set("customType", customType);
  fields.set("content", content);
  fields.set("display", display);
  if (details && !details->isNull()) fields.set("details", *details);
  return appendEntry("custom_message", fields);
}

SessionEntry SessionStore::appendContextEdit(const std::string& targetId,
                                             const std::optional<Json>& replacementContent) {
  Json fields = Json::object();
  fields.set("targetId", targetId);
  if (replacementContent) {
    Json replacement = Json::object();
    replacement.set("content", *replacementContent);
    fields.set("replacement", std::move(replacement));
  } else {
    fields.set("replacement", Json());
  }
  return appendEntry("context_edit", fields);
}

SessionEntry SessionStore::appendLabel(const std::string& targetId,
                                       const std::optional<std::string>& label) {
  Json fields = Json::object();
  fields.set("targetId", targetId);
  if (label) fields.set("label", *label);
  else fields.set("label", Json());
  return appendEntry("label", fields);
}

SessionEntry SessionStore::appendSessionInfo(const std::string& name) {
  Json fields = Json::object();
  fields.set("name", name);
  return appendEntry("session_info", fields);
}

// ---------------------------------------------------------------------------
// Context building
// ---------------------------------------------------------------------------

namespace {

std::string mergeSystemState(const std::vector<const SessionEntry*>& entries,
                             bool skipSystemMessages, std::map<std::string, std::string>& sections,
                             std::string& systemContent) {
  std::vector<std::string> order;
  for (const auto& kv : sections) order.push_back(kv.first);

  auto applySystem = [&](const Json& message) {
    std::string text = detail::contentToText(message.find("content") ? message.at("content") : Json());
    if (!text.empty()) {
      if (!systemContent.empty()) systemContent += "\n\n";
      systemContent += text;
    }
    if (const Json* secs = message.find("sections"); secs && secs->isObject()) {
      for (const auto& kv : secs->asObject()) {
        if (kv.second.isNull()) {
          sections.erase(kv.first);
          order.erase(std::remove(order.begin(), order.end(), kv.first), order.end());
        } else if (kv.second.isString()) {
          if (!sections.count(kv.first)) order.push_back(kv.first);
          sections[kv.first] = kv.second.asString();
        }
      }
    }
  };

  if (!entries.empty() && entries[0]->type == "compaction") {
    const Json* checkpoint = entries[0]->raw.find("systemMessage");
    if (checkpoint && checkpoint->isObject()) {
      applySystem(*checkpoint);
      for (size_t i = 1; i < entries.size(); ++i) {
        if (entries[i]->isMessage() && entries[i]->messageRole() == "system") {
          // Dropped in favor of the compaction checkpoint.
        }
      }
    } else {
      for (const auto* entry : entries) {
        if (entry->isMessage() && entry->messageRole() == "system") applySystem(*entry->message());
      }
    }
  } else {
    for (const auto* entry : entries) {
      if (entry->isMessage() && entry->messageRole() == "system") applySystem(*entry->message());
    }
  }
  (void)skipSystemMessages;

  std::string prompt = systemContent;
  for (const auto& key : order) {
    auto found = sections.find(key);
    if (found == sections.end() || found->second.empty()) continue;
    if (!prompt.empty()) prompt += "\n\n";
    prompt += found->second;
  }
  return prompt;
}

}  // namespace

SessionContext buildContext(const SessionStore& store,
                            const std::optional<std::string>& leafId) {
  SessionContext ctx;
  const std::optional<std::string>& activeLeaf = leafId ? leafId : store.leafId();
  if (!leafId && !store.leafId()) return ctx;

  const auto fullPath = store.pathTo(activeLeaf);
  for (const auto* entry : fullPath) {
    if (entry->type == "model_change") {
      ctx.provider = entry->stringField("provider");
      ctx.modelId = entry->stringField("modelId");
    } else if (entry->type == "thinking_level_change") {
      ctx.thinkingLevel = entry->stringField("thinkingLevel");
    } else if (entry->type == "session_info") {
      ctx.sessionName = entry->stringField("name");
    }
  }

  const auto contextEntries = store.buildContextEntries(activeLeaf);
  ctx.systemPrompt = mergeSystemState(contextEntries, false, ctx.sections, ctx.systemContent);

  std::map<std::string, const SessionEntry*> edits;
  for (const auto* entry : contextEntries) {
    if (entry->type == "context_edit") {
      const std::string targetId = entry->stringField("targetId");
      if (!targetId.empty()) edits[targetId] = entry;
    }
  }

  size_t startIndex = 0;
  if (!contextEntries.empty() && contextEntries[0]->type == "compaction") {
    const SessionEntry* compaction = contextEntries[0];
    ctx.compactionSummary = compaction->stringField("summary");
    Json summaryMessage = detail::makeUserMessageJson(
        detail::compactionSummaryText(*ctx.compactionSummary),
        detail::isoToMs(compaction->timestamp, 0));
    ctx.messages.push_back(detail::agentMessageFromJson(summaryMessage));
    startIndex = 1;
  }

  for (size_t i = startIndex; i < contextEntries.size(); ++i) {
    const SessionEntry* entry = contextEntries[i];
    if (entry->type == "compaction") continue;  // older retained compaction contributes nothing
    auto messages = detail::projectEntryMessages(*entry, edits);
    for (auto& message : messages) ctx.messages.push_back(std::move(message));
  }
  return ctx;
}

std::optional<Json> currentSystemMessageJson(const SessionStore& store,
                                             const std::optional<std::string>& leafId) {
  const auto path = store.pathTo(leafId ? leafId : store.leafId());
  bool had = false;
  Json message = detail::systemMessageFromPath(path, &had);
  if (!had && (!message.isObject() || !message.has("toolsAdded"))) return std::nullopt;
  return message;
}

pi::agent::AgentMessage agentMessageFromJson(const Json& json) {
  return detail::agentMessageFromJson(json);
}

std::string layerVersion() { return "pi-cpp-session/phase-1"; }

}  // namespace pi::session
