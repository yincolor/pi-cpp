#include "pi/session/usage_totals.hpp"

#include <algorithm>
#include <map>

namespace pi::session {
namespace {

// The bucket used for tool results and summarization usage, which has no
// model attribution of its own.
constexpr const char* kToolsBucket = "Tools/summaries";

std::string modelKey(const pi::ai::Json& message) {
  const std::string provider = message.stringOr("provider");
  std::string model = message.stringOr("responseModel");
  if (model.empty()) model = message.stringOr("model");
  if (provider.empty() && model.empty()) return std::string();
  return provider + "/" + model;
}

}  // namespace

UsageTotals createUsageTotals() { return UsageTotals(); }

void addUsageToTotals(UsageTotals* totals, const pi::ai::Json& usage) {
  if (!totals || !usage.isObject()) return;
  totals->input += usage.intOr("input", 0);
  totals->output += usage.intOr("output", 0);
  totals->cacheRead += usage.intOr("cacheRead", 0);
  totals->cacheWrite += usage.intOr("cacheWrite", 0);
  if (const pi::ai::Json* cost = usage.find("cost"); cost && cost->isObject()) {
    totals->cost += cost->doubleOr("total", 0.0);
  }
}

std::vector<UsageCostBreakdownEntry> getUsageCostBreakdown(
    const std::vector<SessionEntry>& entries) {
  std::map<std::string, UsageTotals> totalsByKey;
  for (const SessionEntry& entry : entries) {
    std::string key;
    const pi::ai::Json* usage = nullptr;
    if (entry.type == "message" && entry.isMessage()) {
      const pi::ai::Json* message = entry.message();
      if (!message) continue;
      const std::string role = entry.messageRole();
      if (role == "assistant") {
        key = modelKey(*message);
        usage = message->find("usage");
      } else if (role == "toolResult") {
        key = kToolsBucket;
        usage = message->find("usage");
      } else {
        continue;
      }
    } else if (entry.type == "usage") {
      const std::string provider = entry.stringField("provider");
      const std::string model = entry.stringField("model");
      if (provider.empty() && model.empty()) continue;
      key = provider + "/" + model;
      usage = entry.raw.find("usage");
    } else if (entry.type == "branch_summary" || entry.type == "compaction") {
      key = kToolsBucket;
      usage = entry.raw.find("usage");
    }
    if (key.empty() || !usage || !usage->isObject()) continue;
    UsageTotals& totals = totalsByKey[key];
    addUsageToTotals(&totals, *usage);
  }

  std::vector<UsageCostBreakdownEntry> rows;
  rows.reserve(totalsByKey.size());
  for (const auto& [key, totals] : totalsByKey) {
    if (totals.cost <= 0 && totals.tokens() <= 0) continue;
    UsageCostBreakdownEntry row;
    row.key = key;
    row.cost = totals.cost;
    row.tokens = totals.tokens();
    rows.push_back(std::move(row));
  }
  std::stable_sort(rows.begin(), rows.end(),
                   [](const UsageCostBreakdownEntry& a, const UsageCostBreakdownEntry& b) {
                     return a.cost > b.cost;
                   });
  return rows;
}

}  // namespace pi::session
