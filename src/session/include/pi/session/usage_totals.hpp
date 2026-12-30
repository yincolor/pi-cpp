#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/session/session.hpp"

namespace pi::session {

// Aggregated usage for a session. Mirrors upstream `UsageTotals`.
struct UsageTotals {
  int64_t input = 0;
  int64_t output = 0;
  int64_t cacheRead = 0;
  int64_t cacheWrite = 0;
  double cost = 0.0;

  int64_t tokens() const { return input + output + cacheRead + cacheWrite; }
};

// A fresh, zeroed totals accumulator.
UsageTotals createUsageTotals();

// Adds one usage payload to the totals. `usage` is the JSON shape of
// `pi::ai::Usage` (as stored in session entries).
void addUsageToTotals(UsageTotals* totals, const pi::ai::Json& usage);

// One row of the per-model cost breakdown.
struct UsageCostBreakdownEntry {
  std::string key;
  double cost = 0.0;
  int64_t tokens = 0;
};

// Groups model-attributed usage by model and keeps tool/summary usage in a
// separate bucket, so the breakdown reconciles with the session total.
// Mirrors upstream `getUsageCostBreakdown`.
std::vector<UsageCostBreakdownEntry> getUsageCostBreakdown(
    const std::vector<SessionEntry>& entries);

}  // namespace pi::session
