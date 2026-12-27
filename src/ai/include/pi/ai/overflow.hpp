#pragma once

#include <cstdint>
#include <string>

#include "pi/ai/types.hpp"

namespace pi::ai {

// Detect provider context-overflow errors (error message patterns, silent usage
// overflow, and zero-output length stops), matching pi-ai's overflow utilities.
bool isContextOverflow(const AssistantMessage& message, int64_t contextWindow = 0);

// A length stop is recoverable when generation ended below the model's intended
// output limit (before any context clamping).
bool isRecoverableLength(const AssistantMessage& message, int64_t desiredMaxOutput);

}  // namespace pi::ai
