#include "pi/session/session.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

#include "internal.hpp"

namespace pi::session {

using pi::agent::AgentMessage;
using pi::ai::ContentBlock;
using pi::ai::ContentType;
using pi::ai::Json;

namespace {

int64_t charsToTokens(int64_t chars) {
  // Conservative chars/4 heuristic matching pi.
  return (chars + 3) / 4;
}

int64_t blockChars(const std::vector<ContentBlock>& blocks) {
  int64_t chars = 0;
  for (const auto& block : blocks) {
    switch (block.type) {
      case ContentType::Text:
      case ContentType::Thinking:
        chars += static_cast<int64_t>(block.text.size());
        break;
      case ContentType::Image:
        chars += 4800;
        break;
      case ContentType::ToolCall:
        chars += static_cast<int64_t>(block.toolCallId.size() + block.toolName.size() +
                                      block.arguments.dump().size());
        break;
    }
  }
  return chars;
}

int64_t jsonContentChars(const Json* content) {
  if (!content) return 0;
  if (content->isString()) return static_cast<int64_t>(content->asString().size());
  int64_t chars = 0;
  if (content->isArray()) {
    for (const auto& block : content->asArray()) {
      if (!block.isObject()) continue;
      const std::string type = block.stringOr("type");
      if (type == "text") {
        chars += static_cast<int64_t>(block.stringOr("text").size());
      } else if (type == "thinking") {
        chars += static_cast<int64_t>(block.stringOr("thinking").size());
      } else if (type == "image") {
        chars += 4800;
      } else if (type == "toolCall") {
        chars += static_cast<int64_t>(block.stringOr("id").size() + block.stringOr("name").size());
        if (const Json* args = block.find("arguments")) chars += static_cast<int64_t>(args->dump().size());
      }
    }
  }
  return chars;
}


std::string assistantText(const AgentMessage& message) {
  if (!message.assistant) return "";
  std::string text;
  for (const auto& block : message.assistant->content) {
    if (block.type == ContentType::Text) {
      if (!text.empty()) text += " ";
      text += block.text;
    } else if (block.type == ContentType::ToolCall) {
      if (!text.empty()) text += " ";
      text += "[tool " + block.toolName + " " + block.arguments.dump() + "]";
    }
  }
  return text;
}

std::string userText(const AgentMessage& message) {
  std::string text;
  for (const auto& block : message.content) {
    if (block.type == ContentType::Text) {
      if (!text.empty()) text += " ";
      text += block.text;
    }
  }
  return text;
}

std::string messageText(const AgentMessage& message) {
  switch (message.role) {
    case AgentMessage::Role::User:
      return userText(message);
    case AgentMessage::Role::Assistant:
      return assistantText(message);
    case AgentMessage::Role::ToolResult: {
      if (!message.toolResult) return "";
      std::string text;
      for (const auto& block : message.toolResult->content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text += " ";
          text += block.text;
        }
      }
      return text;
    }
    case AgentMessage::Role::System:
      return message.systemText;
  }
  return "";
}

std::string summarizeSnippet(std::string text, size_t maxLength = 400) {
  for (char& c : text) {
    if (c == '\n' || c == '\r') c = ' ';
  }
  if (text.size() > maxLength) {
    text.resize(maxLength);
    text += "...";
  }
  return text;
}

std::string truncateText(const std::string& text, size_t maxLength) {
  if (text.size() <= maxLength) return text;
  return text.substr(0, maxLength) + "\n... (truncated)";
}

struct FileOperationSets {
  std::set<std::string> read;
  std::set<std::string> written;
  std::set<std::string> edited;
};

void extractFileOperations(const AgentMessage& message, FileOperationSets& ops) {
  if (message.role != AgentMessage::Role::Assistant || !message.assistant) return;
  for (const auto& block : message.assistant->content) {
    if (block.type != ContentType::ToolCall) continue;
    const Json* pathValue = block.arguments.find("path");
    if (!pathValue || !pathValue->isString()) continue;
    const std::string& path = pathValue->asString();
    if (path.empty()) continue;
    if (block.toolName == "read") ops.read.insert(path);
    else if (block.toolName == "write") ops.written.insert(path);
    else if (block.toolName == "edit") ops.edited.insert(path);
  }
}

void collectFileLists(const FileOperationSets& ops, std::vector<std::string>& readFiles,
                      std::vector<std::string>& modifiedFiles) {
  std::set<std::string> modified = ops.edited;
  modified.insert(ops.written.begin(), ops.written.end());
  readFiles.clear();
  modifiedFiles.clear();
  for (const auto& path : ops.read) {
    if (!modified.count(path)) readFiles.push_back(path);
  }
  std::sort(readFiles.begin(), readFiles.end());
  modifiedFiles.assign(modified.begin(), modified.end());
  std::sort(modifiedFiles.begin(), modifiedFiles.end());
}

std::string contentTextFromBlocks(const std::vector<ContentBlock>& blocks) {
  std::string text;
  for (const auto& block : blocks) {
    if (block.type != ContentType::Text) continue;
    if (!text.empty()) text += "\n";
    text += block.text;
  }
  return text;
}

std::string truncateForSummary(const std::string& text, size_t maxChars) {
  if (text.size() <= maxChars) return text;
  const size_t truncated = text.size() - maxChars;
  return text.substr(0, maxChars) + "\n\n[... " + std::to_string(truncated) +
         " more characters truncated]";
}

const char* kSummarizationSystemPrompt =
    "You are a context summarization assistant. Your task is to read a conversation between a user "
    "and an AI assistant, then produce a structured summary following the exact format specified.\n\n"
    "Do NOT continue the conversation. Do NOT respond to any questions in the conversation. ONLY "
    "output the structured summary.";

const char* kSummarizationPrompt =
    "The messages above are a conversation to summarize. Create a structured context checkpoint "
    "summary that another LLM will use to continue the work.\n\n"
    "Use this EXACT format:\n\n"
    "## Goal\n[What is the user trying to accomplish? Can be multiple items if the session covers "
    "different tasks.]\n\n"
    "## Constraints & Preferences\n- [Any constraints, preferences, or requirements mentioned by "
    "user]\n- [Or \"(none)\" if none were mentioned]\n\n"
    "## Progress\n### Done\n- [x] [Completed tasks/changes]\n\n"
    "### In Progress\n- [ ] [Current work]\n\n"
    "### Blocked\n- [Issues preventing progress, if any]\n\n"
    "## Key Decisions\n- **[Decision]**: [Brief rationale]\n\n"
    "## Next Steps\n1. [Ordered list of what should happen next]\n\n"
    "## Critical Context\n- [Any data, examples, or references needed to continue]\n- [Or "
    "\"(none)\" if not applicable]\n\n"
    "Keep each section concise. Preserve exact file paths, function names, and error messages.";

const char* kUpdateSummarizationPrompt =
    "The messages above are NEW conversation messages to incorporate into the existing summary "
    "provided in <previous-summary> tags.\n\n"
    "Update the existing structured summary with new information. RULES:\n"
    "- PRESERVE all existing information from the previous summary\n"
    "- ADD new progress, decisions, and context from the new messages\n"
    "- UPDATE the Progress section: move items from \"In Progress\" to \"Done\" when completed\n"
    "- UPDATE \"Next Steps\" based on what was accomplished\n"
    "- PRESERVE exact file paths, function names, and error messages\n"
    "- If something is no longer relevant, you may remove it\n\n"
    "Use this EXACT format:\n\n"
    "## Goal\n[Preserve existing goals, add new ones if the task expanded]\n\n"
    "## Constraints & Preferences\n- [Preserve existing, add new ones discovered]\n\n"
    "## Progress\n### Done\n- [x] [Include previously done items AND newly completed items]\n\n"
    "### In Progress\n- [ ] [Current work - update based on progress]\n\n"
    "### Blocked\n- [Current blockers - remove if resolved]\n\n"
    "## Key Decisions\n- **[Decision]**: [Brief rationale] (preserve all previous, add new)\n\n"
    "## Next Steps\n1. [Update based on current state]\n\n"
    "## Critical Context\n- [Preserve important context, add new if needed]\n\n"
    "Keep each section concise. Preserve exact file paths, function names, and error messages.";

const char* kTurnPrefixPrompt =
    "The messages above are earlier context from an ongoing conversation. Later messages are "
    "stored separately and do not need to be reconstructed.\n\n"
    "Create a concise checkpoint of the user's request and the progress shown above. This "
    "checkpoint will be placed before the later messages so the conversation can continue with the "
    "necessary context.\n\n"
    "## Original Request\n[What did the user ask for?]\n\n"
    "## Progress So Far\n- [Key decisions and work completed in these messages]\n\n"
    "## Context Needed to Continue\n- [Information from these messages needed to understand the "
    "later work]\n\n"
    "Only summarize information explicitly present above. Do not infer or recreate later "
    "messages.";

const char* kBranchSummaryPrompt =
    "Create a structured summary of this conversation branch for context when returning later.\n\n"
    "Use this EXACT format:\n\n"
    "## Goal\n[What was the user trying to accomplish in this branch?]\n\n"
    "## Constraints & Preferences\n- [Any constraints, preferences, or requirements mentioned]\n"
    "- [Or \"(none)\" if none were mentioned]\n\n"
    "## Progress\n### Done\n- [x] [Completed tasks/changes]\n\n"
    "### In Progress\n- [ ] [Work that was started but not finished]\n\n"
    "### Blocked\n- [Issues preventing progress, if any]\n\n"
    "## Key Decisions\n- **[Decision]**: [Brief rationale]\n\n"
    "## Next Steps\n1. [What should happen next to continue this work]\n\n"
    "Keep each section concise. Preserve exact file paths, function names, and error messages.";

const char* kBranchSummaryPreamble =
    "The user explored a different conversation branch before returning here.\nSummary of that "
    "exploration:\n\n";

}  // namespace

std::string summarizationSystemPrompt() { return kSummarizationSystemPrompt; }

std::string serializeConversationForSummary(const std::vector<AgentMessage>& messages) {
  std::vector<std::string> parts;
  for (const auto& message : messages) {
    if (message.role == AgentMessage::Role::User) {
      const std::string text = contentTextFromBlocks(message.content);
      if (!text.empty()) parts.push_back("[User]: " + text);
    } else if (message.role == AgentMessage::Role::Assistant) {
      if (!message.assistant) continue;
      const auto& content = message.assistant->content;
      std::vector<std::string> toolCalls;
      bool hasText = false;
      std::string text;
      for (const auto& block : content) {
        if (block.type == ContentType::Text) {
          hasText = true;
          if (!text.empty()) text += "\n";
          text += block.text;
        } else if (block.type == ContentType::ToolCall) {
          std::string args;
          if (block.arguments.isObject()) {
            for (const auto& kv : block.arguments.asObject()) {
              if (!args.empty()) args += ", ";
              args += kv.first + "=" + kv.second.dump();
            }
          }
          toolCalls.push_back(block.toolName + "(" + args + ")");
        }
      }
      if (hasText) parts.push_back("[Assistant]: " + text);
      if (!toolCalls.empty()) {
        std::string joined;
        for (size_t i = 0; i < toolCalls.size(); ++i) {
          if (i) joined += "; ";
          joined += toolCalls[i];
        }
        parts.push_back("[Assistant tool calls]: " + joined);
      }
    } else if (message.role == AgentMessage::Role::ToolResult) {
      if (!message.toolResult) continue;
      const std::string text = contentTextFromBlocks(message.toolResult->content);
      if (!text.empty()) parts.push_back("[Tool result]: " + truncateForSummary(text, 2000));
    }
  }
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i) out += "\n\n";
    out += parts[i];
  }
  return out;
}

std::string formatCompactionFileOperations(const std::vector<std::string>& readFiles,
                                           const std::vector<std::string>& modifiedFiles) {
  std::vector<std::string> sections;
  if (!readFiles.empty()) {
    std::string section = "<read-files>\n";
    for (size_t i = 0; i < readFiles.size(); ++i) {
      if (i) section += "\n";
      section += readFiles[i];
    }
    section += "\n</read-files>";
    sections.push_back(std::move(section));
  }
  if (!modifiedFiles.empty()) {
    std::string section = "<modified-files>\n";
    for (size_t i = 0; i < modifiedFiles.size(); ++i) {
      if (i) section += "\n";
      section += modifiedFiles[i];
    }
    section += "\n</modified-files>";
    sections.push_back(std::move(section));
  }
  if (sections.empty()) return "";
  std::string out = "\n\n";
  for (size_t i = 0; i < sections.size(); ++i) {
    if (i) out += "\n\n";
    out += sections[i];
  }
  return out;
}

std::string buildCompactionSummaryPrompt(const CompactionPreparation& preparation,
                                         const std::string& customInstructions) {
  const std::string conversation = serializeConversationForSummary(preparation.messagesToSummarize);
  std::string basePrompt = preparation.previousSummary ? kUpdateSummarizationPrompt
                                                       : kSummarizationPrompt;
  if (!customInstructions.empty()) basePrompt += "\n\nAdditional focus: " + customInstructions;
  std::string prompt = "<conversation>\n" + conversation + "\n</conversation>\n\n";
  if (preparation.previousSummary) {
    prompt += "<previous-summary>\n" + *preparation.previousSummary + "\n</previous-summary>\n\n";
  }
  prompt += basePrompt;
  return prompt;
}

std::string buildTurnPrefixSummaryPrompt(const std::vector<AgentMessage>& messages,
                                         const std::string& customInstructions) {
  std::string instructions = kTurnPrefixPrompt;
  if (!customInstructions.empty()) instructions += "\n\nAdditional focus: " + customInstructions;
  return "# Conversation\n" + serializeConversationForSummary(messages) +
         "\n\n# Instructions\n" + instructions;
}

std::string branchSummaryPreamble() { return kBranchSummaryPreamble; }

int64_t estimateTokens(const AgentMessage& message) {
  switch (message.role) {
    case AgentMessage::Role::System:
      return charsToTokens(static_cast<int64_t>(message.systemText.size()));
    case AgentMessage::Role::User:
      return charsToTokens(blockChars(message.content));
    case AgentMessage::Role::Assistant:
      return charsToTokens(message.assistant ? blockChars(message.assistant->content) : 0);
    case AgentMessage::Role::ToolResult:
      return charsToTokens(message.toolResult ? blockChars(message.toolResult->content) : 0);
  }
  return 0;
}

int64_t estimateTokens(const Json& messageJson) {
  if (!messageJson.isObject()) return charsToTokens(static_cast<int64_t>(messageJson.dump().size()));
  const std::string role = messageJson.stringOr("role");
  if (role == "system") {
    int64_t chars = jsonContentChars(messageJson.find("content"));
    if (const Json* sections = messageJson.find("sections"); sections && sections->isObject()) {
      for (const auto& kv : sections->asObject()) {
        if (kv.second.isString()) chars += static_cast<int64_t>(kv.second.asString().size());
      }
    }
    if (const Json* tools = messageJson.find("toolsAdded"); tools && tools->isArray()) {
      chars += static_cast<int64_t>(tools->dump().size());
    }
    return charsToTokens(chars);
  }
  if (role == "assistant") {
    int64_t chars = jsonContentChars(messageJson.find("content"));
    return charsToTokens(chars);
  }
  if (role == "toolResult" || role == "user") {
    return charsToTokens(jsonContentChars(messageJson.find("content")));
  }
  // custom / compactionSummary / branchSummary
  if (const Json* summary = messageJson.find("summary"); summary && summary->isString()) {
    return charsToTokens(static_cast<int64_t>(summary->asString().size()));
  }
  return charsToTokens(jsonContentChars(messageJson.find("content")));
}

int64_t estimateContextTokens(const std::vector<AgentMessage>& messages) {
  int64_t tokens = 0;
  for (const auto& message : messages) tokens += estimateTokens(message);
  return tokens;
}

bool shouldCompact(int64_t contextTokens, int64_t contextWindow,
                   const CompactionSettings& settings) {
  if (!settings.enabled) return false;
  return contextTokens > contextWindow - settings.reserveTokens;
}

std::optional<CompactionPreparation> prepareCompaction(const SessionStore& store,
                                                       const CompactionSettings& settings) {
  const auto path = store.pathToLeaf();
  if (path.empty()) return std::nullopt;
  if (path.back()->type == "compaction") return std::nullopt;

  const auto contextEntries = store.buildContextEntries();
  if (contextEntries.empty()) return std::nullopt;

  bool firstIsCompaction = contextEntries[0]->type == "compaction";
  size_t startIndex = firstIsCompaction ? 1 : 0;

  std::map<std::string, const SessionEntry*> edits;
  for (const auto* entry : contextEntries) {
    if (entry->type == "context_edit") {
      const std::string targetId = entry->stringField("targetId");
      if (!targetId.empty()) edits[targetId] = entry;
    }
  }

  std::vector<std::vector<AgentMessage>> projected(contextEntries.size());
  for (size_t i = 0; i < contextEntries.size(); ++i) {
    const SessionEntry* entry = contextEntries[i];
    if (entry->type == "compaction") continue;
    projected[i] = detail::projectEntryMessages(*entry, edits);
  }

  auto isValidCut = [&](size_t index) {
    if (index >= contextEntries.size()) return false;
    if (contextEntries[index]->type == "compaction") return false;
    for (const auto& message : projected[index]) {
      if (message.role == AgentMessage::Role::User || message.role == AgentMessage::Role::Assistant) {
        return true;
      }
      if (message.role == AgentMessage::Role::ToolResult) return false;
    }
    return false;
  };

  std::vector<size_t> cutPoints;
  for (size_t i = startIndex; i < contextEntries.size(); ++i) {
    if (isValidCut(i)) cutPoints.push_back(i);
  }
  if (cutPoints.empty()) return std::nullopt;

  int64_t accumulated = 0;
  size_t cutIndex = cutPoints.front();
  for (size_t i = contextEntries.size(); i-- > startIndex;) {
    int64_t messageTokens = 0;
    for (const auto& message : projected[i]) messageTokens += estimateTokens(message);
    if (messageTokens == 0) continue;
    accumulated += messageTokens;
    if (accumulated >= settings.keepRecentTokens) {
      auto found = std::find_if(cutPoints.begin(), cutPoints.end(),
                                [&](size_t candidate) { return candidate >= i; });
      cutIndex = found != cutPoints.end() ? *found : cutPoints.back();
      break;
    }
  }

  // Recovery omissions: if the suffix after the cut consists only of an omitted
  // assistant attempt (and context edits/invisible entries), advance the kept
  // boundary so that abandoned attempt and its prompt can be summarized.
  if (cutIndex + 1 < contextEntries.size()) {
    bool suffixAllowed = true;
    bool hasOmittedAssistant = false;
    for (size_t j = cutIndex + 1; j < contextEntries.size(); ++j) {
      const SessionEntry* entry = contextEntries[j];
      if (entry->type == "compaction") {
        suffixAllowed = false;
        break;
      }
      const bool emptyProjection = projected[j].empty();
      if (!emptyProjection) {
        suffixAllowed = false;
        break;
      }
      if (entry->type == "message" && entry->messageRole() == "assistant") {
        hasOmittedAssistant = true;
      }
    }
    if (suffixAllowed && hasOmittedAssistant) ++cutIndex;
  }

  // Determine split-turn prefix when cut lands inside a user-message span.
  bool isSplitTurn = false;
  size_t turnStartIndex = 0;
  const bool cutStartsTurn = !projected[cutIndex].empty() &&
                             projected[cutIndex][0].role == AgentMessage::Role::User;
  if (!cutStartsTurn && cutIndex > startIndex) {
    for (size_t j = cutIndex; j-- > startIndex;) {
      bool hasUser = false;
      for (const auto& message : projected[j]) {
        if (message.role == AgentMessage::Role::User) hasUser = true;
      }
      if (hasUser) {
        isSplitTurn = true;
        turnStartIndex = j;
        break;
      }
    }
    if (!isSplitTurn) {
      // No user turn start in range: treat the whole kept prefix as history.
      turnStartIndex = cutIndex;
    }
  }

  // Include adjacent metadata entries in the kept range (but do not move back past
  // an omitted recovery attempt boundary we intentionally landed on).
  const size_t originalCut = cutIndex;
  while (cutIndex > startIndex) {
    if (contextEntries[cutIndex - 1]->type == "compaction" || !projected[cutIndex - 1].empty()) break;
    if (cutIndex == originalCut && isSplitTurn) break;
    --cutIndex;
  }
  if (cutIndex <= startIndex) return std::nullopt;

  CompactionPreparation preparation;
  const size_t historyEnd = isSplitTurn ? turnStartIndex : cutIndex;
  for (size_t i = startIndex; i < historyEnd; ++i) {
    for (const auto& message : projected[i]) {
      if (message.role != AgentMessage::Role::System) {
        preparation.messagesToSummarize.push_back(message);
      }
    }
  }
  if (isSplitTurn) {
    for (size_t i = turnStartIndex; i < cutIndex; ++i) {
      for (const auto& message : projected[i]) {
        if (message.role != AgentMessage::Role::System) {
          preparation.turnPrefixMessages.push_back(message);
        }
      }
    }
  }
  if (preparation.messagesToSummarize.empty() && preparation.turnPrefixMessages.empty()) {
    return std::nullopt;
  }

  FileOperationSets fileOps;
  if (firstIsCompaction) {
    const SessionEntry* prev = contextEntries[0];
    if (!prev->raw.boolOr("fromHook", false)) {
      if (const Json* details = prev->raw.find("details"); details && details->isObject()) {
        if (const Json* reads = details->find("readFiles"); reads && reads->isArray()) {
          for (const auto& item : reads->asArray()) {
            if (item.isString()) fileOps.read.insert(item.asString());
          }
        }
        if (const Json* modified = details->find("modifiedFiles");
            modified && modified->isArray()) {
          for (const auto& item : modified->asArray()) {
            if (item.isString()) fileOps.edited.insert(item.asString());
          }
        }
      }
    }
  }
  for (const auto& message : preparation.messagesToSummarize) extractFileOperations(message, fileOps);
  for (const auto& message : preparation.turnPrefixMessages) extractFileOperations(message, fileOps);
  collectFileLists(fileOps, preparation.readFiles, preparation.modifiedFiles);

  preparation.isSplitTurn = isSplitTurn;
  preparation.firstKeptEntryId = contextEntries[cutIndex]->id;
  if (firstIsCompaction) {
    preparation.previousSummary = contextEntries[0]->stringField("summary");
  }
  const SessionContext context = buildContext(store);
  preparation.tokensBefore =
      estimateContextTokens(context.messages) +
      charsToTokens(static_cast<int64_t>(context.systemPrompt.size()));
  return preparation;
}

std::string defaultCompactionSummary(const CompactionPreparation& preparation) {
  std::ostringstream out;
  std::string goal;
  std::vector<std::string> progress;
  for (const auto& message : preparation.messagesToSummarize) {
    const std::string text = summarizeSnippet(messageText(message), 160);
    if (text.empty()) continue;
    if (message.role == AgentMessage::Role::User) {
      if (goal.empty()) goal = summarizeSnippet(text, 240);
      progress.push_back("- User: " + text);
    } else if (message.role == AgentMessage::Role::Assistant) {
      progress.push_back("- Assistant: " + text);
    } else if (message.role == AgentMessage::Role::ToolResult) {
      progress.push_back("- Tool result: " + text);
    }
  }

  out << "## Goal\n" << (goal.empty() ? "(none)" : goal) << "\n\n";
  out << "## Constraints & Preferences\n- (none)\n\n";
  out << "## Progress\n- Summarized " << preparation.messagesToSummarize.size()
      << " earlier message(s).\n";
  if (preparation.previousSummary && !preparation.previousSummary->empty()) {
    out << "\n## Previous Summary\n" << truncateText(*preparation.previousSummary, 1000) << "\n";
  }
  out << "\n## Key Context\n";
  // Keep the fallback compact: include a few representative entries (first and latest).
  size_t maxLines = 4;
  for (size_t i = 0; i < progress.size(); ++i) {
    if (i >= maxLines && i + 1 != progress.size()) continue;
    out << progress[i] << "\n";
  }
  return out.str();
}

std::optional<SessionEntry> compactSessionWithSummarizer(
    SessionStore& store, const CompactionSettings& settings,
    const CompactionRichSummarizer& summarizer) {
  auto preparation = prepareCompaction(store, settings);
  if (!preparation) return std::nullopt;
  CompactionSummaryOutput output;
  if (summarizer) {
    output = summarizer(*preparation);
  }
  if (output.summary.empty()) output.summary = defaultCompactionSummary(*preparation);
  if (!output.summary.empty() &&
      output.summary.find("<read-files>") == std::string::npos &&
      output.summary.find("<modified-files>") == std::string::npos) {
    output.summary += formatCompactionFileOperations(preparation->readFiles,
                                                     preparation->modifiedFiles);
  }
  if (!output.details.isObject() || output.details.asObject().empty()) {
    Json details = Json::object();
    Json reads = Json::array();
    for (const auto& path : preparation->readFiles) reads.push(std::string(path));
    Json modified = Json::array();
    for (const auto& path : preparation->modifiedFiles) modified.push(std::string(path));
    details.set("readFiles", std::move(reads));
    details.set("modifiedFiles", std::move(modified));
    output.details = std::move(details);
  }
  std::optional<Json> systemMessage = currentSystemMessageJson(store);
  if (systemMessage && systemMessage->isObject()) {
    systemMessage->set("timestamp", detail::isoToMs(nowIso8601()));
  }
  const std::string firstKept = output.firstKeptEntryId && !output.firstKeptEntryId->empty()
                                    ? *output.firstKeptEntryId
                                    : preparation->firstKeptEntryId;
  const int64_t tokensBefore =
      output.tokensBefore && *output.tokensBefore >= 0 ? *output.tokensBefore : preparation->tokensBefore;
  return store.appendCompaction(output.summary, firstKept, tokensBefore,
                                output.details.isObject() ? &output.details : nullptr,
                                systemMessage ? &(*systemMessage) : nullptr,
                                output.usage.isObject() ? &output.usage : nullptr);
}

std::optional<SessionEntry> compactSession(SessionStore& store,
                                           const CompactionSettings& settings,
                                           const CompactionSummarizer& summarizer) {
  if (!summarizer) return compactSessionWithSummarizer(store, settings, {});
  CompactionRichSummarizer rich = [&](const CompactionPreparation& preparation) {
    CompactionSummaryOutput output;
    output.summary = summarizer(preparation);
    return output;
  };
  return compactSessionWithSummarizer(store, settings, rich);
}

BranchSummaryPreparation prepareBranchSummary(const SessionStore& store,
                                              const std::optional<std::string>& oldLeafId,
                                              const std::optional<std::string>& newLeafId,
                                              int64_t tokenBudget) {
  BranchSummaryPreparation preparation;
  if (!oldLeafId) return preparation;
  const auto oldPath = store.pathTo(oldLeafId);
  if (oldPath.empty()) return preparation;
  std::set<std::string> oldIds;
  for (const auto* entry : oldPath) oldIds.insert(entry->id);
  const auto newPath = store.pathTo(newLeafId);
  for (size_t i = newPath.size(); i-- > 0;) {
    if (oldIds.count(newPath[i]->id)) {
      preparation.commonAncestorId = newPath[i]->id;
      break;
    }
  }
  std::vector<const SessionEntry*> entries;
  std::optional<std::string> current = oldLeafId;
  while (current && (!preparation.commonAncestorId || *current != *preparation.commonAncestorId)) {
    const SessionEntry* entry = store.findEntry(*current);
    if (!entry) break;
    entries.push_back(entry);
    current = entry->parentId;
  }
  std::reverse(entries.begin(), entries.end());
  for (const auto* entry : entries) preparation.entryIds.push_back(entry->id);

  FileOperationSets fileOps;
  for (const auto* entry : entries) {
    if (entry->type == "branch_summary" && !entry->raw.boolOr("fromHook", false)) {
      if (const Json* details = entry->raw.find("details"); details && details->isObject()) {
        if (const Json* reads = details->find("readFiles"); reads && reads->isArray()) {
          for (const auto& item : reads->asArray()) {
            if (item.isString()) fileOps.read.insert(item.asString());
          }
        }
        if (const Json* modified = details->find("modifiedFiles");
            modified && modified->isArray()) {
          for (const auto& item : modified->asArray()) {
            if (item.isString()) fileOps.edited.insert(item.asString());
          }
        }
      }
    }
  }
  std::map<std::string, const SessionEntry*> edits;
  for (const auto* entry : entries) {
    if (entry->type == "context_edit") {
      const std::string target = entry->stringField("targetId");
      if (!target.empty()) edits[target] = entry;
    }
  }
  auto messageFromEntry = [&](const SessionEntry* entry) -> std::optional<AgentMessage> {
    if (entry->type == "message") {
      const std::string role = entry->messageRole();
      if (role == "toolResult" || role == "system") return std::nullopt;
      auto messages = detail::projectEntryMessages(*entry, edits);
      if (messages.empty()) return std::nullopt;
      return messages.front();
    }
    if (entry->type == "custom_message" || entry->type == "branch_summary" ||
        entry->type == "compaction") {
      auto messages = detail::projectEntryMessages(*entry, edits);
      if (!messages.empty()) return messages.front();
    }
    return std::nullopt;
  };
  for (size_t i = entries.size(); i-- > 0;) {
    auto message = messageFromEntry(entries[i]);
    if (!message) continue;
    if (message->role == AgentMessage::Role::ToolResult) continue;
    extractFileOperations(*message, fileOps);
    const int64_t tokens = estimateTokens(*message);
    if (tokenBudget > 0 && preparation.totalTokens + tokens > tokenBudget) {
      const std::string type = entries[i]->type;
      if ((type == "compaction" || type == "branch_summary") &&
          preparation.totalTokens < static_cast<int64_t>(tokenBudget * 0.9)) {
        preparation.messages.insert(preparation.messages.begin(), std::move(*message));
        preparation.totalTokens += tokens;
      }
      break;
    }
    preparation.messages.insert(preparation.messages.begin(), std::move(*message));
    preparation.totalTokens += tokens;
  }
  collectFileLists(fileOps, preparation.readFiles, preparation.modifiedFiles);
  return preparation;
}

std::string buildBranchSummaryPrompt(const BranchSummaryPreparation& preparation,
                                     const std::string& customInstructions,
                                     bool replaceInstructions) {
  const std::string conversation = serializeConversationForSummary(preparation.messages);
  std::string instructions;
  if (replaceInstructions && !customInstructions.empty()) {
    instructions = customInstructions;
  } else {
    instructions = kBranchSummaryPrompt;
    if (!customInstructions.empty()) instructions += "\n\nAdditional focus: " + customInstructions;
  }
  return "<conversation>\n" + conversation + "\n</conversation>\n\n" + instructions;
}

}  // namespace pi::session
