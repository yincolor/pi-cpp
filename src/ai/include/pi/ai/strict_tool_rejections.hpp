#pragma once

#include <string>

#include "pi/ai/types.hpp"

namespace pi::ai {

// Why Claude refused/could not enforce a request's strict tools.
// Returns empty string for unrelated errors.
std::string strictToolRejectionReason(const std::string& message);

// Session-scoped memory of rejected preferred strict tools (max 10k sessions).
void markStrictToolsRejected(const std::string& sessionId);
bool haveStrictToolsBeenRejected(const std::string& sessionId);
void clearStrictToolsRejectedForTests();

// Build/append an AssistantMessage diagnostic object.
Json makeStrictToolFallbackDiagnostic(const std::string& providerPrefix,
                                      const std::string& reason,
                                      const std::string& errorMessage,
                                      int64_t timestamp);
void appendAssistantMessageDiagnostic(AssistantMessage& message, Json diagnostic);

}  // namespace pi::ai
