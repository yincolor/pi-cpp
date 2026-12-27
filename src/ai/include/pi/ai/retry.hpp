#pragma once

#include <cstdint>
#include <string>

#include "pi/ai/types.hpp"

namespace pi::ai {

struct RetryPolicy {
  bool enabled = true;
  int maxRetries = 3;
  int64_t baseDelayMs = 2000;
  int64_t maxAgentDelayMs = 60000;
  int64_t maxRetryDelayMs = 60000;
  int64_t providerTimeoutMs = 0;
  int providerMaxRetries = 0;
};

// Exponential backoff: baseDelayMs * 2^(attempt-1), capped at maxAgentDelayMs.
int64_t retryDelayMs(const RetryPolicy& policy, int attempt);

// Classify transient provider/transport errors using the same non-retryable
// quota/billing exclusions and retryable patterns as pi-ai's retry utils.
bool isRetryableErrorMessage(const std::string& errorMessage);
bool isRetryableAssistantError(const AssistantMessage& message);
bool isRetryableAssistantError(StopReason stopReason, const std::string& errorMessage);

}  // namespace pi::ai
