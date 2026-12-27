#include "pi/ai/image_generation.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "media_common.hpp"

namespace pi::ai {

namespace {

using namespace detail;

int64_t currentTimeMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

AssistantImages makeBase(const Model& model) {
  AssistantImages base;
  base.api = model.api;
  base.provider = model.provider;
  base.model = model.id;
  base.timestamp = currentTimeMs();
  return base;
}

std::string resolveImageApiKey(const Model& model, const ImagesOptions& options) {
  if (!options.apiKey.empty()) return options.apiKey;
  const std::string envName = apiKeyEnvVar(model.provider);
  const char* value = envName.empty() ? nullptr : std::getenv(envName.c_str());
  return value ? std::string(value) : std::string();
}

std::string trimTrailingSlashes(std::string url) {
  while (!url.empty() && url.back() == '/') url.pop_back();
  return url;
}

bool hasOutputText(const Model& model) {
  return std::find(model.output.begin(), model.output.end(), "text") != model.output.end();
}

bool modelSupportsImageInput(const Model& model) {
  return std::find(model.input.begin(), model.input.end(), "image") != model.input.end();
}

AssistantImages failImage(AssistantImages base, const std::string& message, bool aborted) {
  base.output.clear();
  base.stopReason = aborted ? StopReason::Aborted : StopReason::Error;
  base.errorMessage = message;
  return base;
}

Json inputToPiImageJson(const std::vector<ContentBlock>& input) {
  Json out = Json::array();
  for (const auto& block : input) {
    if (block.type == ContentType::Text) {
      Json item = Json::object();
      item.set("type", "text");
      item.set("text", block.text);
      out.push(std::move(item));
    } else if (block.type == ContentType::Image) {
      Json item = Json::object();
      item.set("type", "image");
      item.set("data", block.imageData);
      item.set("mimeType", block.mimeType);
      out.push(std::move(item));
    }
  }
  return out;
}

AssistantImages generateOpenRouterChatImages(const Model& model, const std::vector<ContentBlock>& input,
                                             const ImagesOptions& options) {
  AssistantImages result = makeBase(model);
  const std::string apiKey = resolveImageApiKey(model, options);
  Json content = Json::array();
  for (const auto& block : input) {
    if (block.type == ContentType::Text) {
      Json item = Json::object();
      item.set("type", "text");
      item.set("text", block.text);
      content.push(std::move(item));
    } else if (block.type == ContentType::Image) {
      Json imageUrl = Json::object();
      imageUrl.set("url", "data:" + block.mimeType + ";base64," + block.imageData);
      Json item = Json::object();
      item.set("type", "image_url");
      item.set("image_url", std::move(imageUrl));
      content.push(std::move(item));
    }
  }
  Json message = Json::object();
  message.set("role", "user");
  message.set("content", std::move(content));
  Json messages = Json::array();
  messages.push(std::move(message));
  Json modalities = Json::array();
  modalities.push("image");
  if (hasOutputText(model)) modalities.push("text");
  Json body = Json::object();
  body.set("model", model.id);
  body.set("messages", std::move(messages));
  body.set("stream", false);
  body.set("modalities", std::move(modalities));
  if (options.aspectRatio || options.size) {
    Json imageConfig = Json::object();
    if (options.aspectRatio && !options.aspectRatio->empty()) {
      imageConfig.set("aspect_ratio", *options.aspectRatio);
    }
    if (options.size && !options.size->empty()) {
      imageConfig.set("image_size", *options.size);
    }
    if (!imageConfig.asObject().empty()) body.set("image_config", std::move(imageConfig));
  }
  const std::string url = trimTrailingSlashes(model.baseUrl) + "/chat/completions";
  JsonPostResult response = postJsonRequest("OpenRouter Images", url, model, body, apiKey,
                                            options.headers, options.timeoutMs, options.isCancelled);
  if (!response.ok) {
    return failImage(std::move(result), response.error,
                     options.isCancelled && options.isCancelled());
  }
  const Json& data = response.body;
  if (const Json* id = data.find("id"); id && id->isString() && !id->asString().empty()) {
    result.responseId = id->asString();
  }
  if (auto usage = parseOpenRouterImageUsage(data.find("usage"), model, false)) {
    result.usage = *usage;
  }
  const Json* choices = data.find("choices");
  const Json* choice = choices && choices->isArray() && !choices->asArray().empty() &&
                               choices->asArray()[0].isObject()
                           ? &choices->asArray()[0]
                           : nullptr;
  if (!choice) {
    std::string missingChoiceMessage = "Provider returned no choices";
    if (const Json* error = data.find("error"); error && error->isObject()) {
      const std::string msg = error->stringOr("message");
      if (!msg.empty()) missingChoiceMessage = trimText(msg);
    }
    return failImage(std::move(result), missingChoiceMessage, false);
  }
  const std::string finishReason = choice->stringOr("finish_reason");
  if (!finishReason.empty() && finishReason != "stop" && finishReason != "end") {
    return failImage(std::move(result), "Provider finish_reason: " + finishReason, false);
  }
  const Json* messageNode = choice->find("message");
  if (messageNode && messageNode->isObject()) {
    if (const Json* text = messageNode->find("content"); text && text->isString() && !text->asString().empty()) {
      result.output.push_back(ContentBlock::makeText(text->asString()));
    }
    if (const Json* images = messageNode->find("images"); images && images->isArray()) {
      for (const auto& image : images->asArray()) {
        if (!image.isObject()) continue;
        std::string urlValue;
        const Json* imageUrl = image.find("image_url");
        if (imageUrl && imageUrl->isString()) urlValue = imageUrl->asString();
        else if (imageUrl && imageUrl->isObject()) urlValue = imageUrl->stringOr("url");
        std::string mime, bytes;
        if (parseDataUrl(urlValue, &mime, &bytes)) {
          result.output.push_back(ContentBlock::makeImage(bytes, mime));
        }
      }
    }
  }
  return result;
}

AssistantImages generateOpenRouterImages(const Model& model, const std::vector<ContentBlock>& input,
                                         const ImagesOptions& options) {
  AssistantImages result = makeBase(model);
  const std::string apiKey = resolveImageApiKey(model, options);
  std::vector<std::string> promptParts;
  Json references = Json::array();
  for (const auto& block : input) {
    if (block.type == ContentType::Text) {
      promptParts.push_back(block.text);
    } else if (block.type == ContentType::Image) {
      Json imageUrl = Json::object();
      imageUrl.set("url", "data:" + block.mimeType + ";base64," + block.imageData);
      Json item = Json::object();
      item.set("type", "image_url");
      item.set("image_url", std::move(imageUrl));
      references.push(std::move(item));
    }
  }
  std::string prompt;
  for (const auto& part : promptParts) {
    if (!prompt.empty()) prompt += "\n\n";
    prompt += part;
  }
  prompt = trimText(prompt);
  if (prompt.empty()) {
    return failImage(std::move(result), "Image generation request requires a text prompt", false);
  }
  Json body = Json::object();
  body.set("model", model.id);
  body.set("prompt", prompt);
  body.set("response_format", "b64_json");
  if (options.aspectRatio && !options.aspectRatio->empty()) body.set("aspect_ratio", *options.aspectRatio);
  if (options.size && !options.size->empty()) body.set("resolution", *options.size);
  if (!references.asArray().empty()) body.set("input_references", std::move(references));
  const std::string url = trimTrailingSlashes(model.baseUrl) + "/images";
  JsonPostResult response = postJsonRequest("OpenRouter Images", url, model, body, apiKey,
                                            options.headers, options.timeoutMs, options.isCancelled);
  if (!response.ok) {
    return failImage(std::move(result), response.error,
                     options.isCancelled && options.isCancelled());
  }
  const Json& data = response.body;
  if (auto usage = parseOpenRouterImageUsage(data.find("usage"), model, true)) result.usage = *usage;
  if (const Json* error = data.find("error"); error && error->isObject()) {
    const std::string msg = trimText(error->stringOr("message"));
    if (!msg.empty()) return failImage(std::move(result), msg, false);
  }
  const Json* list = data.find("data");
  if (!list || !list->isArray() || list->asArray().empty()) {
    return failImage(std::move(result), "Provider returned no images", false);
  }
  std::vector<ContentBlock> images;
  for (const auto& item : list->asArray()) {
    if (!item.isObject()) continue;
    const std::string b64 = item.stringOr("b64_json");
    if (b64.empty()) continue;
    std::string mime, bytes;
    if (parseDataUrl(b64, &mime, &bytes)) {
      images.push_back(ContentBlock::makeImage(bytes, mime));
      continue;
    }
    const std::string mediaType = trimText(item.stringOr("media_type"));
    if (mediaType.empty()) {
      return failImage(std::move(result), "Provider returned an image without a media type", false);
    }
    images.push_back(ContentBlock::makeImage(b64, mediaType));
  }
  if (images.empty()) {
    return failImage(std::move(result), "Provider returned no inline image data", false);
  }
  result.output = std::move(images);
  return result;
}

AssistantImages generatePiImage(const Model& model, const std::vector<ContentBlock>& input,
                                const ImagesOptions& options) {
  AssistantImages result = makeBase(model);
  bool hasInputImages = false;
  for (const auto& block : input) {
    if (block.type == ContentType::Image) hasInputImages = true;
  }
  if (hasInputImages && !modelSupportsImageInput(model)) {
    return failImage(std::move(result),
                     "Pi Image error: Pi Image model " + model.id + " does not support image input",
                     false);
  }
  const std::string apiKey = resolveImageApiKey(model, options);
  Json context = Json::object();
  context.set("input", inputToPiImageJson(input));
  Json body = Json::object();
  body.set("model", model.id);
  body.set("context", std::move(context));
  Json wireOptions = Json::object();
  if (options.aspectRatio && !options.aspectRatio->empty()) wireOptions.set("aspectRatio", *options.aspectRatio);
  if (options.size && !options.size->empty()) wireOptions.set("size", *options.size);
  if (options.sessionId && !options.sessionId->empty()) wireOptions.set("sessionId", *options.sessionId);
  if (options.metadata.isObject() && !options.metadata.asObject().empty()) {
    wireOptions.set("metadata", options.metadata);
  }
  if (!wireOptions.asObject().empty()) body.set("options", std::move(wireOptions));
  const std::string url = trimTrailingSlashes(model.baseUrl) + "/image";
  JsonPostResult response = postJsonRequest("Pi Image", url, model, body, apiKey,
                                            options.headers, options.timeoutMs, options.isCancelled);
  if (!response.ok) {
    return failImage(std::move(result), response.error,
                     options.isCancelled && options.isCancelled());
  }
  const Json& data = response.body;
  if (const Json* id = data.find("responseId"); id && id->isString() && !id->asString().empty()) {
    result.responseId = id->asString();
  }
  if (auto usage = parsePiUsage(data.find("usage"), model)) result.usage = *usage;
  const Json* output = data.find("output");
  if (!output || !output->isArray()) {
    return failImage(std::move(result), "Pi Image error: Pi Image returned an unexpected response", false);
  }
  std::vector<ContentBlock> blocks;
  for (size_t index = 0; index < output->asArray().size(); ++index) {
    const Json& item = output->asArray()[index];
    if (!item.isObject()) {
      return failImage(std::move(result),
                       "Pi Image error: Pi Image returned an invalid output block at index " +
                           std::to_string(index),
                       false);
    }
    const std::string type = item.stringOr("type");
    if (type == "text") {
      if (!item.find("text") || !item.find("text")->isString()) {
        return failImage(std::move(result),
                         "Pi Image error: Pi Image returned an invalid text block at index " +
                             std::to_string(index),
                         false);
      }
      blocks.push_back(ContentBlock::makeText(item.stringOr("text")));
    } else if (type == "image") {
      const std::string dataValue = item.stringOr("data");
      const std::string mime = item.stringOr("mimeType");
      if (dataValue.empty() || mime.empty()) {
        return failImage(std::move(result),
                         "Pi Image error: Pi Image returned an invalid image block at index " +
                             std::to_string(index),
                         false);
      }
      blocks.push_back(ContentBlock::makeImage(dataValue, mime));
    } else {
      return failImage(std::move(result),
                       "Pi Image error: Pi Image returned an unknown output block type at index " +
                           std::to_string(index),
                       false);
    }
  }
  result.output = std::move(blocks);
  return result;
}

}  // namespace

AssistantImages generateImages(const Model& model, const std::vector<ContentBlock>& input,
                               const ImagesOptions& options) {
  if (model.type != "image") {
    AssistantImages result = makeBase(model);
    return failImage(std::move(result),
                     "Model " + model.id + " is not an image model (type: " + model.type + ")", false);
  }
  AssistantImages result;
  try {
    if (model.api == "openrouter-chat-images") {
      result = generateOpenRouterChatImages(model, input, options);
    } else if (model.api == "openrouter-images") {
      result = generateOpenRouterImages(model, input, options);
    } else if (model.api == "pi-image") {
      result = generatePiImage(model, input, options);
    } else {
      result = makeBase(model);
      result = failImage(std::move(result), "No API provider registered for api: " + model.api, false);
    }
  } catch (const std::exception& error) {
    result = makeBase(model);
    result = failImage(std::move(result), std::string("Image generation error: ") + error.what(), false);
  }
  if (options.isCancelled && options.isCancelled() && result.stopReason == StopReason::Error) {
    result.stopReason = StopReason::Aborted;
  }
  return result;
}

Json assistantImagesToJson(const AssistantImages& images) {
  Json json = Json::object();
  json.set("api", images.api);
  json.set("provider", images.provider);
  json.set("model", images.model);
  Json output = Json::array();
  for (const auto& block : images.output) output.push(detail::contentBlockToJson(block));
  json.set("output", std::move(output));
  if (images.responseId) json.set("responseId", *images.responseId);
  if (images.usage) json.set("usage", usageToJson(*images.usage));
  json.set("stopReason", toString(images.stopReason));
  if (images.errorMessage) json.set("errorMessage", *images.errorMessage);
  json.set("timestamp", images.timestamp);
  return json;
}

}  // namespace pi::ai
