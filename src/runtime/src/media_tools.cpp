#include "media_tools.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/image_generation.hpp"

namespace pi::runtime::detail {

namespace {

using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolResult;
using pi::agent::ToolUpdateCallback;
using pi::ai::ClassifierContext;
using pi::ai::ClassifierOptions;
using pi::ai::ClassifierQuestion;
using pi::ai::ContentBlock;
using pi::ai::Json;
using pi::ai::Model;
using pi::ai::ModelRegistry;
using pi::ai::ProviderConfig;

bool isProviderDisabled(const std::vector<std::string>& disabledProviders,
                        const std::string& providerId) {
  return std::find(disabledProviders.begin(), disabledProviders.end(), providerId) !=
         disabledProviders.end();
}

bool isProviderAvailable(const ModelRegistry& registry, const std::string& providerId) {
  const ProviderConfig* provider = registry.findProvider(providerId);
  return !provider || provider->available;
}


std::string typeLabel(const std::string& type) {
  if (type == "image") return "image";
  if (type == "classifier") return "classifier";
  return type;
}

std::string notTypeMessage(const std::string& modelName, const std::string& type) {
  if (type == "image") return "Model " + modelName + " is not an image model";
  if (type == "classifier") return "Model " + modelName + " is not a classifier model";
  return "Model " + modelName + " is not a " + type + " model";
}

std::string resolvedApiKey(const ProviderConfig* provider) {
  if (!provider) return {};
  if (!provider->apiKey.empty()) return provider->apiKey;
  return pi::ai::resolveApiKey(*provider);
}

std::string stringField(const Json& args, const char* key) {
  const Json* value = args.find(key);
  return value && value->isString() ? value->asString() : std::string();
}

std::optional<long> timeoutField(const Json& args) {
  const Json* value = args.find("timeoutMs");
  if (!value || value->isNull()) return std::nullopt;
  if (!value->isNumber() || !std::isfinite(value->asDouble()) || value->asDouble() <= 0) {
    throw std::runtime_error("timeoutMs must be a positive number");
  }
  return static_cast<long>(std::min(value->asDouble(), 3600000.0));
}

void appendInputBlocks(const Json& container, std::vector<ContentBlock>* out,
                       std::string* error) {
  if (const Json* prompt = container.find("prompt"); prompt && !prompt->isNull()) {
    if (!prompt->isString()) {
      if (error) *error = "'prompt' must be a string";
      return;
    }
    if (!prompt->asString().empty()) out->push_back(ContentBlock::makeText(prompt->asString()));
  }
  if (const Json* input = container.find("input"); input && !input->isNull()) {
    std::vector<ContentBlock> parsed;
    std::string parseError;
    if (!parseMediaInputBlocks(*input, &parsed, &parseError)) {
      if (error) *error = parseError;
      return;
    }
    out->insert(out->end(), parsed.begin(), parsed.end());
  }
}

bool parseQuestion(const Json& question, const std::string& id,
                   ClassifierQuestion* out, std::string* error) {
  if (!question.isObject()) {
    if (error) *error = "Question '" + id + "' must be an object";
    return false;
  }
  const std::string type = question.stringOr("type");
  const std::string instructions = question.stringOr("instructions");
  const Json* criteria = question.find("criteria");
  if (type == "choice") {
    if (!criteria || !criteria->isObject()) {
      if (error) *error = "Choice question '" + id + "' requires object criteria";
      return false;
    }
    std::vector<std::pair<std::string, std::string>> entries;
    for (const auto& kv : criteria->asObject()) {
      if (!kv.second.isString()) {
        if (error) {
          *error = "Choice question '" + id + "' criteria values must be strings";
        }
        return false;
      }
      entries.emplace_back(kv.first, kv.second.asString());
    }
    if (entries.empty()) {
      if (error) *error = "Choice question '" + id + "' requires at least one criterion";
      return false;
    }
    *out = ClassifierQuestion::makeChoice(instructions, std::move(entries));
    return true;
  }
  if (type == "score") {
    if (!criteria || !criteria->isArray()) {
      if (error) *error = "Score question '" + id + "' requires array criteria";
      return false;
    }
    std::vector<std::string> entries;
    for (const auto& item : criteria->asArray()) {
      if (!item.isString()) {
        if (error) *error = "Score question '" + id + "' criteria must be strings";
        return false;
      }
      entries.push_back(item.asString());
    }
    if (entries.empty()) {
      if (error) *error = "Score question '" + id + "' requires at least one criterion";
      return false;
    }
    *out = ClassifierQuestion::makeScore(instructions, std::move(entries));
    return true;
  }
  if (type == "bool") {
    std::string whenTrue;
    std::string whenFalse;
    if (criteria && criteria->isObject()) {
      whenTrue = criteria->stringOr("true");
      whenFalse = criteria->stringOr("false");
    }
    if (whenTrue.empty()) whenTrue = question.stringOr("whenTrue");
    if (whenFalse.empty()) whenFalse = question.stringOr("whenFalse");
    if (whenTrue.empty() || whenFalse.empty()) {
      if (error) {
        *error = "Bool question '" + id + "' requires criteria.true and criteria.false";
      }
      return false;
    }
    *out = ClassifierQuestion::makeBool(instructions, whenTrue, whenFalse);
    return true;
  }
  if (error) *error = "Question '" + id + "' has unsupported type: " + type;
  return false;
}

class GenerateImagesTool : public Tool {
 public:
  GenerateImagesTool(ModelRegistry registry, std::vector<std::string> disabledProviders,
                     std::string defaultSessionId)
      : registry_(std::move(registry)),
        disabledProviders_(std::move(disabledProviders)),
        defaultSessionId_(std::move(defaultSessionId)) {}

  std::string name() const override { return "generate_images"; }
  std::string label() const override { return "Generate Images"; }
  std::string description() const override {
    return "Generate images (and optionally text) using a configured image model "
           "(models.json entry with type \"image\"). Provide a text prompt and/or input "
           "content blocks. Returns generated image/text content blocks and metadata.";
  }

  Json parameters() const override {
    std::string parseError;
    Json schema = Json::parse(
        R"({"type":"object","properties":{"
        "\"prompt\":{\"type\":\"string\",\"description\":\"Text prompt for image generation.\"},"
        "\"input\":{\"type\":\"array\",\"description\":\"Optional input blocks: {type:'text',text} or {type:'image',data,mimeType}.\",\"items\":{\"type\":\"object\",\"properties\":{\"type\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"},\"data\":{\"type\":\"string\"},\"mimeType\":{\"type\":\"string\"}}}}},"
        "\"provider\":{\"type\":\"string\",\"description\":\"Optional provider id.\"},"
        "\"model\":{\"type\":\"string\",\"description\":\"Optional model id (or provider/id). Defaults to the first configured image model.\"},"
        "\"aspectRatio\":{\"type\":\"string\",\"description\":\"Optional aspect ratio, e.g. 16:9.\"},"
        "\"size\":{\"type\":\"string\",\"description\":\"Optional output size hint, e.g. 1K or 2K.\"},"
        "\"timeoutMs\":{\"type\":\"number\",\"description\":\"Optional request timeout in milliseconds.\"}"
        "}})",
        &parseError);
    if (!parseError.empty()) return Json::object();
    return schema;
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    std::vector<ContentBlock> input;
    std::string parseError;
    appendInputBlocks(args, &input, &parseError);
    if (!parseError.empty()) return ToolResult::error(parseError);
    if (input.empty()) {
      return ToolResult::error("generate_images requires 'prompt' or non-empty 'input'");
    }
    ResolvedMediaModel selection;
    std::string resolveError;
    if (!resolveMediaModel(registry_, disabledProviders_, "image",
                           stringField(args, "provider"), stringField(args, "model"),
                           &selection, &resolveError)) {
      return ToolResult::error(resolveError);
    }
    pi::ai::ImagesOptions options;
    options.apiKey = resolvedApiKey(selection.provider);
    if (selection.provider) options.headers = mediaProviderHeaders(*selection.provider);
    const Json* aspect = args.find("aspectRatio");
    if (aspect && aspect->isString() && !aspect->asString().empty()) {
      options.aspectRatio = aspect->asString();
    }
    const Json* size = args.find("size");
    if (size && size->isString() && !size->asString().empty()) options.size = size->asString();
    std::string sessionId = stringField(args, "sessionId");
    if (sessionId.empty()) sessionId = defaultSessionId_;
    if (!sessionId.empty()) options.sessionId = sessionId;
    if (const Json* metadata = args.find("metadata"); metadata && metadata->isObject()) {
      options.metadata = *metadata;
    }
    try {
      if (auto timeout = timeoutField(args)) options.timeoutMs = *timeout;
    } catch (const std::exception& error) {
      return ToolResult::error(error.what());
    }
    options.isCancelled = [&cancel]() { return cancel.isCancelled(); };

    pi::ai::AssistantImages images = pi::ai::generateImages(*selection.model, input, options);
    Json details = pi::ai::assistantImagesToJson(images);
    if (images.stopReason != pi::ai::StopReason::Stop) {
      ToolResult result = ToolResult::error(
          images.errorMessage.value_or(images.stopReason == pi::ai::StopReason::Aborted
                                           ? "Image generation aborted"
                                           : "Image generation failed"));
      result.details = std::move(details);
      result.usage = images.usage;
      return result;
    }
    ToolResult result;
    result.content = images.output;
    if (result.content.empty()) {
      result.content.push_back(ContentBlock::makeText("Image model returned no output."));
    }
    result.details = details;
    result.structuredContent = details;
    result.usage = images.usage;
    return result;
  }

 private:
  ModelRegistry registry_;
  std::vector<std::string> disabledProviders_;
  std::string defaultSessionId_;
};

class ClassifyTool : public Tool {
 public:
  ClassifyTool(ModelRegistry registry, std::vector<std::string> disabledProviders,
               std::string defaultSessionId)
      : registry_(std::move(registry)),
        disabledProviders_(std::move(disabledProviders)),
        defaultSessionId_(std::move(defaultSessionId)) {}

  std::string name() const override { return "classify"; }
  std::string label() const override { return "Classify"; }
  std::string description() const override {
    return "Answer typed choice/score/bool questions about JSON state (and optional images) "
           "using a configured classifier model (models.json entry with type \"classifier\"). "
           "Accepts either a 'context' object {state, images?, questions} or top-level "
           "state/images/questions.";
  }

  Json parameters() const override {
    std::string parseError;
    Json schema = Json::parse(
        R"({"type":"object","properties":{"
        "\"provider\":{\"type\":\"string\",\"description\":\"Optional provider id.\"},"
        "\"model\":{\"type\":\"string\",\"description\":\"Optional model id (or provider/id). Defaults to the first configured classifier model.\"},"
        "\"context\":{\"type\":\"object\",\"description\":\"Classifier context {state, images?, questions}.\"},"
        "\"state\":{\"description\":\"JSON state to classify (when not using context).\"},"
        "\"images\":{\"type\":\"array\",\"description\":\"Optional image blocks {type:'image',data,mimeType}.\"},"
        "\"questions\":{\"type\":\"object\",\"description\":\"Map<id, {type:'choice'|'score'|'bool', instructions, criteria}>.\"},"
        "\"sessionId\":{\"type\":\"string\"},"
        "\"temperature\":{\"type\":\"number\"},"
        "\"timeoutMs\":{\"type\":\"number\"}"
        "}})",
        &parseError);
    if (!parseError.empty()) return Json::object();
    return schema;
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    Json contextJson = Json::object();
    if (const Json* context = args.find("context"); context && context->isObject()) {
      contextJson = *context;
    } else {
      for (const char* key : {"state", "images", "questions"}) {
        if (const Json* value = args.find(key); value && !value->isNull()) {
          contextJson.set(key, *value);
        }
      }
    }
    ClassifierContext context;
    std::string parseError;
    if (!parseClassifierContextJson(contextJson, &context, &parseError)) {
      return ToolResult::error(parseError);
    }
    ResolvedMediaModel selection;
    std::string resolveError;
    if (!resolveMediaModel(registry_, disabledProviders_, "classifier",
                           stringField(args, "provider"), stringField(args, "model"),
                           &selection, &resolveError)) {
      return ToolResult::error(resolveError);
    }
    ClassifierOptions options;
    options.apiKey = resolvedApiKey(selection.provider);
    if (selection.provider) {
      options.headers = mediaProviderHeaders(*selection.provider);
      options.env = selection.provider->env;
    }
    std::string sessionId = stringField(args, "sessionId");
    if (sessionId.empty()) sessionId = defaultSessionId_;
    if (!sessionId.empty()) options.sessionId = sessionId;
    if (const Json* temperature = args.find("temperature");
        temperature && !temperature->isNull()) {
      if (!temperature->isNumber() || !std::isfinite(temperature->asDouble()) ||
          temperature->asDouble() <= 0) {
        return ToolResult::error("temperature must be a positive number");
      }
      options.temperature = temperature->asDouble();
    }
    try {
      if (auto timeout = timeoutField(args)) options.timeoutMs = *timeout;
    } catch (const std::exception& error) {
      return ToolResult::error(error.what());
    }
    options.isCancelled = [&cancel]() { return cancel.isCancelled(); };

    pi::ai::ClassifierResult result =
        pi::ai::classify(*selection.model, context, options);
    Json details = result.toJson();
    if (result.stopReason != pi::ai::StopReason::Stop) {
      ToolResult out = ToolResult::error(
          result.errorMessage.value_or(result.stopReason == pi::ai::StopReason::Aborted
                                           ? "Classification aborted"
                                           : "Classification failed"));
      out.details = std::move(details);
      out.usage = result.usage;
      return out;
    }
    ToolResult out = ToolResult::text(details.dump());
    out.details = details;
    out.structuredContent = details;
    out.usage = result.usage;
    return out;
  }

 private:
  ModelRegistry registry_;
  std::vector<std::string> disabledProviders_;
  std::string defaultSessionId_;
};

}  // namespace

bool resolveMediaModel(const ModelRegistry& registry,
                       const std::vector<std::string>& disabledProviders,
                       const std::string& type, const std::string& providerArg,
                       const std::string& modelArg, ResolvedMediaModel* out,
                       std::string* error) {
  std::string provider = providerArg;
  std::string modelId = modelArg;
  if (provider.empty() && !modelId.empty()) {
    const size_t slash = modelId.find('/');
    if (slash != std::string::npos) {
      provider = modelId.substr(0, slash);
      modelId = modelId.substr(slash + 1);
    }
  }
  if (out) *out = ResolvedMediaModel{};
  if (!provider.empty() && isProviderDisabled(disabledProviders, provider)) {
    if (error) *error = "Provider is disabled: " + provider;
    return false;
  }
  const Model* selected = nullptr;
  if (!provider.empty() && !modelId.empty()) {
    selected = registry.findModelOfType(provider, modelId, type);
    if (!selected) {
      if (const Model* other = registry.findModel(provider, modelId)) {
        if (error) {
          *error = notTypeMessage(provider + "/" + modelId, type) + " (type: " + other->type +
                   ")";
        }
        return false;
      }
      if (error) *error = "Model not found: " + provider + "/" + modelId;
      return false;
    }
  } else if (!provider.empty()) {
    for (const Model* candidate : registry.modelsForProvider(provider)) {
      if (candidate && candidate->type == type) {
        selected = candidate;
        break;
      }
    }
    if (!selected) {
      if (error) {
        *error = "No " + typeLabel(type) + " models are configured for provider: " + provider;
      }
      return false;
    }
  } else if (!modelId.empty()) {
    for (const Model* candidate : registry.allModels()) {
      if (candidate && candidate->id == modelId && candidate->type == type &&
          !isProviderDisabled(disabledProviders, candidate->provider) &&
          isProviderAvailable(registry, candidate->provider)) {
        selected = candidate;
        break;
      }
    }
    if (!selected) {
      for (const Model* candidate : registry.allModels()) {
        if (candidate && candidate->id == modelId) {
          if (error) {
            *error = notTypeMessage(modelId, type) + " (type: " + candidate->type + ")";
          }
          return false;
        }
      }
      if (error) *error = "Model not found: " + modelId;
      return false;
    }
  } else {
    for (const Model* candidate : registry.allModels()) {
      if (!candidate || candidate->type != type) continue;
      if (isProviderDisabled(disabledProviders, candidate->provider)) continue;
      if (!isProviderAvailable(registry, candidate->provider)) continue;
      selected = candidate;
      break;
    }
    if (!selected) {
      if (error) {
        *error = "No " + typeLabel(type) + " models are configured (add a model with type \"" +
                 type + "\" to models.json)";
      }
      return false;
    }
  }
  if (out) {
    out->model = selected;
    out->provider = registry.findProvider(selected->provider);
  }
  return true;
}

bool hasMediaModel(const ModelRegistry& registry,
                   const std::vector<std::string>& disabledProviders,
                   const std::string& type) {
  for (const Model* candidate : registry.allModels()) {
    if (!candidate || candidate->type != type) continue;
    if (isProviderDisabled(disabledProviders, candidate->provider)) continue;
    if (!isProviderAvailable(registry, candidate->provider)) continue;
    return true;
  }
  return false;
}

bool parseMediaInputBlocks(const Json& input, std::vector<ContentBlock>* out,
                           std::string* error) {
  if (!input.isArray()) {
    if (error) *error = "'input' must be an array of content blocks";
    return false;
  }
  std::vector<ContentBlock> blocks;
  for (const auto& item : input.asArray()) {
    if (!item.isObject()) {
      if (error) *error = "Each input block must be an object";
      return false;
    }
    const std::string type = item.stringOr("type");
    if (type == "text") {
      const Json* text = item.find("text");
      if (!text || !text->isString()) {
        if (error) *error = "Text input block requires string 'text'";
        return false;
      }
      blocks.push_back(ContentBlock::makeText(text->asString()));
    } else if (type == "image") {
      const Json* data = item.find("data");
      const Json* mime = item.find("mimeType");
      if (!data || !data->isString() || !mime || !mime->isString() ||
          data->asString().empty() || mime->asString().empty()) {
        if (error) *error = "Image input block requires string 'data' and 'mimeType'";
        return false;
      }
      blocks.push_back(ContentBlock::makeImage(data->asString(), mime->asString()));
    } else {
      if (error) *error = "Unsupported input block type: " + type;
      return false;
    }
  }
  if (out) *out = std::move(blocks);
  return true;
}

bool parseClassifierContextJson(const Json& value, ClassifierContext* out,
                                std::string* error) {
  if (!value.isObject()) {
    if (error) *error = "Classifier context must be an object";
    return false;
  }
  ClassifierContext context;
  if (const Json* state = value.find("state"); state && !state->isNull()) {
    context.state = *state;
  } else {
    context.state = Json::object();
  }
  if (const Json* images = value.find("images"); images && !images->isNull()) {
    if (!images->isArray()) {
      if (error) *error = "'images' must be an array";
      return false;
    }
    for (const auto& item : images->asArray()) {
      if (!item.isObject()) {
        if (error) *error = "Each image must be an object";
        return false;
      }
      const std::string type = item.stringOr("type");
      if (!type.empty() && type != "image") {
        if (error) *error = "Unsupported image block type: " + type;
        return false;
      }
      const Json* data = item.find("data");
      const Json* mime = item.find("mimeType");
      if (!data || !data->isString() || !mime || !mime->isString() ||
          data->asString().empty() || mime->asString().empty()) {
        if (error) *error = "Image requires string 'data' and 'mimeType'";
        return false;
      }
      context.images.push_back(ContentBlock::makeImage(data->asString(), mime->asString()));
    }
  }
  const Json* questions = value.find("questions");
  if (!questions || !questions->isObject()) {
    if (error) *error = "Classifier context requires object 'questions'";
    return false;
  }
  if (questions->asObject().empty()) {
    if (error) *error = "Classifier context requires at least one question";
    return false;
  }
  for (const auto& kv : questions->asObject()) {
    ClassifierQuestion question;
    std::string questionError;
    if (!parseQuestion(kv.second, kv.first, &question, &questionError)) {
      if (error) *error = questionError;
      return false;
    }
    context.questions.emplace_back(kv.first, std::move(question));
  }
  if (out) *out = std::move(context);
  return true;
}

std::vector<std::pair<std::string, std::string>> mediaProviderHeaders(
    const ProviderConfig& provider) {
  std::vector<std::pair<std::string, std::string>> headers;
  for (const auto& header : provider.headers) {
    if (pi::ai::isHeaderSuppressed(provider, header.first)) continue;
    headers.push_back(header);
  }
  return headers;
}

pi::agent::ToolPtr createGenerateImagesTool(ModelRegistry registry,
                                            std::vector<std::string> disabledProviders,
                                            std::string defaultSessionId) {
  return std::make_shared<GenerateImagesTool>(
      std::move(registry), std::move(disabledProviders), std::move(defaultSessionId));
}

pi::agent::ToolPtr createClassifyTool(ModelRegistry registry,
                                      std::vector<std::string> disabledProviders,
                                      std::string defaultSessionId) {
  return std::make_shared<ClassifyTool>(
      std::move(registry), std::move(disabledProviders), std::move(defaultSessionId));
}

}  // namespace pi::runtime::detail
