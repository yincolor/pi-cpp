#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"

namespace pi::session {

std::string layerVersion();

// ---------------------------------------------------------------------------
// Strict LF JSONL (LF only; CR before LF tolerated; U+2028/U+2029 never split)
// ---------------------------------------------------------------------------

std::vector<std::string> splitJsonlStrict(std::string_view content);
bool readJsonlFile(const std::filesystem::path& path, std::vector<pi::ai::Json>& records,
                   std::string* error = nullptr);
std::string serializeJsonLine(const pi::ai::Json& record);
bool writeJsonlFile(const std::filesystem::path& path,
                    const std::vector<pi::ai::Json>& records, std::string* error = nullptr);
bool appendJsonlLine(const std::filesystem::path& path, const pi::ai::Json& record,
                     std::string* error = nullptr);

// ---------------------------------------------------------------------------
// Timestamps / identifiers / default session paths
// ---------------------------------------------------------------------------

std::string nowIso8601();
std::string generateSessionId();
std::string generateShortId();
// Encodes cwd like pi: --<cwd with leading slash removed and / \ : replaced by ->--
std::filesystem::path defaultSessionDir(const std::filesystem::path& cwd,
                                        const std::filesystem::path& agentDir);
std::filesystem::path sessionFilePath(const std::filesystem::path& cwd,
                                      const std::filesystem::path& agentDir,
                                      const std::string& sessionId);

// ---------------------------------------------------------------------------
// Session tree (pi session format v3)
// ---------------------------------------------------------------------------

struct SessionHeader {
  int version = 3;
  std::string id;
  std::string timestamp;
  std::string cwd;
  std::optional<std::string> parentSession;

  pi::ai::Json toJson() const;
  static bool fromJson(const pi::ai::Json& json, SessionHeader& out,
                       std::string* error = nullptr);
};

struct SessionEntry {
  std::string type;
  std::string id;
  std::optional<std::string> parentId;
  std::string timestamp;
  pi::ai::Json raw = pi::ai::Json::object();

  const pi::ai::Json* get(const char* key) const;
  std::string stringField(const char* key, const std::string& fallback = "") const;
  bool isMessage() const;
  std::string messageRole() const;
  const pi::ai::Json* message() const;
  // Concatenated text content for message entries (user/assistant/toolResult).
  std::string text() const;
  pi::ai::Json toJson() const { return raw; }
};

class SessionStore {
 public:
  SessionStore() = default;

  static SessionStore create(std::string cwd,
                             std::optional<std::string> sessionId = std::nullopt,
                             std::optional<std::string> parentSession = std::nullopt);
  static bool loadFromFile(const std::filesystem::path& path, SessionStore& out,
                           std::string* error = nullptr);
  static bool loadFromString(std::string_view content, SessionStore& out,
                             std::string* error = nullptr);

  bool saveToFile(const std::filesystem::path& path, std::string* error = nullptr) const;
  // Serializes the header and all entries as JSONL (same shape as saveToFile).
  std::string toJsonl() const;
  bool writeHeaderToFile(const std::filesystem::path& path, std::string* error = nullptr) const;
  bool appendToFile(const std::filesystem::path& path, const SessionEntry& entry,
                    std::string* error = nullptr) const;

  const SessionHeader& header() const { return header_; }
  const std::string& sessionId() const { return header_.id; }
  std::string sessionName() const;
  const std::vector<SessionEntry>& entries() const { return entries_; }
  const SessionEntry* findEntry(const std::string& id) const;
  const std::optional<std::string>& leafId() const { return leaf_; }
  void setLeaf(std::optional<std::string> leafId);
  void resetLeaf() { leaf_.reset(); }

  std::vector<const SessionEntry*> pathTo(const std::optional<std::string>& leafId) const;
  std::vector<const SessionEntry*> pathToLeaf() const { return pathTo(leaf_); }
  std::vector<const SessionEntry*> childrenOf(const std::optional<std::string>& parentId) const;
  // Active path honoring the latest compaction (latest compaction first, kept
  // entries starting at firstKeptEntryId, then entries after compaction).
  std::vector<const SessionEntry*> buildContextEntries() const;
  std::vector<const SessionEntry*> buildContextEntries(
      const std::optional<std::string>& leafId) const;

  // Appends a child of the current leaf and advances the leaf.
  SessionEntry appendEntry(const std::string& type, const pi::ai::Json& fields);
  SessionEntry appendMessage(const pi::ai::Json& messageJson);
  SessionEntry appendMessage(const pi::agent::AgentMessage& message);
  SessionEntry appendModelChange(const std::string& provider, const std::string& modelId);
  SessionEntry appendThinkingLevelChange(const std::string& thinkingLevel);
  SessionEntry appendCompaction(const std::string& summary, const std::string& firstKeptEntryId,
                                int64_t tokensBefore, const pi::ai::Json* details = nullptr,
                                const pi::ai::Json* systemMessage = nullptr,
                                const pi::ai::Json* usage = nullptr);
  SessionEntry appendBranchSummary(const std::string& fromId, const std::string& summary,
                                   const pi::ai::Json* details = nullptr,
                                   const pi::ai::Json* usage = nullptr,
                                   bool fromHook = false);
  SessionEntry appendCustom(const std::string& customType, const pi::ai::Json& data);
  SessionEntry appendCustomMessage(const std::string& customType, const pi::ai::Json& content,
                                   bool display, const pi::ai::Json* details = nullptr);
  SessionEntry appendUsage(const std::string& kind, const std::string& provider,
                           const std::string& model, const pi::ai::Json& usage,
                           const std::string& note = "");
  SessionEntry appendContextEdit(const std::string& targetId,
                                 const std::optional<pi::ai::Json>& replacementContent);
  SessionEntry appendLabel(const std::string& targetId, const std::optional<std::string>& label);
  SessionEntry appendSessionInfo(const std::string& name);

  // Branching: next append becomes a child of parentId (nullopt => new root).
  void forkFrom(const std::optional<std::string>& parentId);

 private:
  std::string generateEntryId() const;
  std::vector<const SessionEntry*> pathToUnchecked(const std::optional<std::string>& leafId) const;

  SessionHeader header_;
  std::vector<SessionEntry> entries_;
  std::optional<std::string> leaf_;
};

// ---------------------------------------------------------------------------
// Session context projection
// ---------------------------------------------------------------------------

struct SessionContext {
  std::string systemPrompt;
  std::map<std::string, std::string> sections;
  std::string systemContent;
  std::vector<pi::agent::AgentMessage> messages;
  std::optional<std::string> provider;
  std::optional<std::string> modelId;
  std::optional<std::string> thinkingLevel;
  std::optional<std::string> sessionName;
  std::optional<std::string> compactionSummary;
};

SessionContext buildContext(const SessionStore& store,
                            const std::optional<std::string>& leafId = std::nullopt);

// ---------------------------------------------------------------------------
// Compaction
// ---------------------------------------------------------------------------

inline constexpr int64_t kDefaultReserveTokens = 16384;
inline constexpr int64_t kDefaultKeepRecentTokens = 20000;

struct CompactionSettings {
  bool enabled = true;
  int64_t reserveTokens = kDefaultReserveTokens;
  int64_t keepRecentTokens = kDefaultKeepRecentTokens;
  int64_t contextWindow = 200000;
};

int64_t estimateTokens(const pi::ai::Json& messageJson);
int64_t estimateTokens(const pi::agent::AgentMessage& message);
int64_t estimateContextTokens(const std::vector<pi::agent::AgentMessage>& messages);
bool shouldCompact(int64_t contextTokens, int64_t contextWindow,
                   const CompactionSettings& settings = {});

struct CompactionPreparation {
  std::string firstKeptEntryId;
  int64_t tokensBefore = 0;
  std::vector<pi::agent::AgentMessage> messagesToSummarize;
  std::vector<pi::agent::AgentMessage> turnPrefixMessages;
  bool isSplitTurn = false;
  std::optional<std::string> previousSummary;
  std::vector<std::string> readFiles;
  std::vector<std::string> modifiedFiles;
};

struct CompactionSummaryOutput {
  std::string summary;
  // Optional extension-supplied overrides for session_before_compact.
  std::optional<std::string> firstKeptEntryId;
  std::optional<int64_t> tokensBefore;
  pi::ai::Json usage = pi::ai::Json::object();
  pi::ai::Json details = pi::ai::Json::object();
};

// Parse a session-style message JSON object into an AgentMessage.
pi::agent::AgentMessage agentMessageFromJson(const pi::ai::Json& json);

// Shared summarization helpers (match pi compaction prompts/serialization).
std::string summarizationSystemPrompt();
std::string serializeConversationForSummary(const std::vector<pi::agent::AgentMessage>& messages);
std::string formatCompactionFileOperations(const std::vector<std::string>& readFiles,
                                           const std::vector<std::string>& modifiedFiles);
std::string buildCompactionSummaryPrompt(const CompactionPreparation& preparation,
                                         const std::string& customInstructions);
std::string buildTurnPrefixSummaryPrompt(const std::vector<pi::agent::AgentMessage>& messages,
                                         const std::string& customInstructions);

std::optional<CompactionPreparation> prepareCompaction(const SessionStore& store,
                                                       const CompactionSettings& settings = {});
using CompactionSummarizer = std::function<std::string(const CompactionPreparation&)>;
// Deterministic fallback summarizer used when no LLM summarizer is supplied.
std::string defaultCompactionSummary(const CompactionPreparation& preparation);
using CompactionRichSummarizer =
    std::function<CompactionSummaryOutput(const CompactionPreparation&)>;
// Appends a compaction checkpoint; returns nullopt when there is nothing to compact.
std::optional<SessionEntry> compactSession(SessionStore& store,
                                           const CompactionSettings& settings = {},
                                           const CompactionSummarizer& summarizer = {});
std::optional<SessionEntry> compactSessionWithSummarizer(
    SessionStore& store, const CompactionSettings& settings,
    const CompactionRichSummarizer& summarizer);

// ---------------------------------------------------------------------------
// Branch summarization
// ---------------------------------------------------------------------------

struct BranchSummaryPreparation {
  std::vector<std::string> entryIds;
  std::vector<pi::agent::AgentMessage> messages;
  std::vector<std::string> readFiles;
  std::vector<std::string> modifiedFiles;
  int64_t totalTokens = 0;
  std::optional<std::string> commonAncestorId;
};

BranchSummaryPreparation prepareBranchSummary(const SessionStore& store,
                                              const std::optional<std::string>& oldLeafId,
                                              const std::optional<std::string>& newLeafId,
                                              int64_t tokenBudget = 0);
std::string buildBranchSummaryPrompt(const BranchSummaryPreparation& preparation,
                                     const std::string& customInstructions = {},
                                     bool replaceInstructions = false);
std::string branchSummaryPreamble();

// System message checkpoint helpers used by compaction.
std::optional<pi::ai::Json> currentSystemMessageJson(const SessionStore& store,
                                                     const std::optional<std::string>& leafId = std::nullopt);

}  // namespace pi::session
