#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"
#include "pi/session/session.hpp"

namespace pi::session::detail {

using pi::ai::Json;

pi::agent::AgentMessage agentMessageFromJson(const Json& json);
Json systemMessageFromPath(const std::vector<const SessionEntry*>& path,
                           bool* hadSystemMessage = nullptr);
std::vector<pi::agent::AgentMessage> projectEntryMessages(
    const SessionEntry& entry, const std::map<std::string, const SessionEntry*>& edits);
std::string compactionSummaryText(const std::string& summary);
std::string branchSummaryText(const std::string& summary);
int64_t isoToMs(const std::string& iso, int64_t fallback = 0);
Json makeUserMessageJson(const std::string& text, int64_t timestamp);
std::string contentToText(const Json& content);
std::vector<Json> contentToBlocks(const Json& content);

}  // namespace pi::session::detail
