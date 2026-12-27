#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/ai/types.hpp"

namespace pi::ai {

struct BoolCriteria {
  std::string whenTrue;
  std::string whenFalse;
};

enum class ClassifierQuestionType { Choice, Score, Bool };

struct ClassifierQuestion {
  ClassifierQuestionType type = ClassifierQuestionType::Bool;
  std::string instructions;
  // Choice: ordered criteria key -> description.
  std::vector<std::pair<std::string, std::string>> criteria;
  // Bool criteria.
  BoolCriteria boolCriteria;

  static ClassifierQuestion makeChoice(std::string instructions,
                                       std::vector<std::pair<std::string, std::string>> criteria);
  static ClassifierQuestion makeScore(std::string instructions, std::vector<std::string> criteria);
  static ClassifierQuestion makeBool(std::string instructions, const std::string& whenTrue,
                                     const std::string& whenFalse);
  Json toJson() const;
};

struct ClassifierContext {
  Json state = Json::object();
  // Image blocks (ContentType::Image) judged together with the state.
  std::vector<ContentBlock> images;
  std::vector<std::pair<std::string, ClassifierQuestion>> questions;

  Json toJson() const;
};

struct ClassifierAnswer {
  enum class Type { Choice, Score, Bool };
  Type type = Type::Bool;
  std::string choice;
  std::vector<std::pair<std::string, double>> probabilities;
  std::optional<double> confidence;
  double score = 0.0;
  double probability = 0.0;
  Json toJson() const;
};

struct ClassifierResult {
  std::string api;
  std::string provider;
  std::string model;
  std::vector<std::pair<std::string, ClassifierAnswer>> answers;
  std::optional<Usage> usage;
  std::optional<std::string> responseId;
  StopReason stopReason = StopReason::Stop;
  std::optional<std::string> errorMessage;
  int64_t timestamp = 0;
  Json toJson() const;
};

struct ClassifierOptions {
  std::string apiKey;
  std::vector<std::pair<std::string, std::string>> headers;
  std::optional<std::string> sessionId;
  // Divides label logits before normalizing (values above 1 soften). > 0.
  std::optional<double> temperature;
  std::map<std::string, std::string> env;
  long timeoutMs = 60000;
  std::function<bool()> isCancelled;
};

// Classifier API ids:
//   typesafe-system-one
//   cloudflare-workers-ai-system-one
//   openai-decisions
//   pi-decision
//   llama-cpp-classify
ClassifierResult classify(const Model& model, const ClassifierContext& context,
                          const ClassifierOptions& options = ClassifierOptions());

Json classifierContextToJson(const ClassifierContext& context);

}  // namespace pi::ai
