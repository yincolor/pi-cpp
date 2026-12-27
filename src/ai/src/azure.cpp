#include "pi/ai/azure.hpp"
#include "pi/ai/adapter.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

std::string trim(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool endsWith(const std::string& value, const std::string& suffix) {
  return value.size() >= suffix.size() &&
         value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string envValue(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string envValue(const ProviderConfig& provider, const char* name) {
  auto found = provider.env.find(name);
  if (found != provider.env.end() && !found->second.empty()) return found->second;
  return envValue(name);
}

std::string percentEncodeQuery(const std::string& value) {
  static const char* digits = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : value) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(digits[c >> 4]);
      out.push_back(digits[c & 0x0f]);
    }
  }
  return out;
}

struct ParsedBaseUrl {
  std::string scheme;
  std::string authority;
  std::string path;
  std::string query;
};

ParsedBaseUrl parseBaseUrl(const std::string& raw, const std::string& original) {
  const std::string trimmed = trim(raw);
  const size_t schemeEnd = trimmed.find("://");
  if (schemeEnd == std::string::npos) {
    throw std::runtime_error("Invalid Azure OpenAI base URL: " + original);
  }
  ParsedBaseUrl parsed;
  parsed.scheme = toLowerAscii(trimmed.substr(0, schemeEnd));
  if (parsed.scheme != "http" && parsed.scheme != "https") {
    throw std::runtime_error("Invalid Azure OpenAI base URL: " + original);
  }
  const size_t authorityStart = schemeEnd + 3;
  const size_t pathStart = trimmed.find_first_of("/?#", authorityStart);
  const size_t authorityEnd = pathStart == std::string::npos ? trimmed.size() : pathStart;
  parsed.authority = toLowerAscii(trimmed.substr(authorityStart, authorityEnd - authorityStart));
  if (parsed.authority.empty()) {
    throw std::runtime_error("Invalid Azure OpenAI base URL: " + original);
  }
  if (pathStart == std::string::npos) {
    parsed.path = "";
    return parsed;
  }
  std::string rest = trimmed.substr(pathStart);
  const size_t fragment = rest.find('#');
  if (fragment != std::string::npos) rest = rest.substr(0, fragment);
  const size_t question = rest.find('?');
  if (question == std::string::npos) {
    parsed.path = rest;
  } else {
    parsed.path = rest.substr(0, question);
    parsed.query = rest.substr(question + 1);
  }
  while (!parsed.path.empty() && parsed.path.back() == '/') parsed.path.pop_back();
  return parsed;
}

bool isAzureHost(const std::string& authority) {
  std::string host = authority;
  const size_t colon = host.find(':');
  if (colon != std::string::npos) host = host.substr(0, colon);
  return endsWith(host, ".openai.azure.com") || endsWith(host, ".cognitiveservices.azure.com") ||
         endsWith(host, ".ai.azure.com");
}

}  // namespace

std::string normalizeAzureBaseUrl(const std::string& baseUrl) {
  const std::string original = baseUrl;
  ParsedBaseUrl parsed = parseBaseUrl(baseUrl, original);
  std::string normalizedPath = parsed.path;
  if (normalizedPath.empty() || normalizedPath == "/") normalizedPath = "";
  if (isAzureHost(parsed.authority) &&
      (normalizedPath.empty() || normalizedPath == "/openai" ||
       normalizedPath == "/openai/v1/responses")) {
    normalizedPath = "/openai/v1";
    parsed.query.clear();
  }
  std::string result = parsed.scheme + "://" + parsed.authority + normalizedPath;
  if (!parsed.query.empty()) result += "?" + parsed.query;
  while (!result.empty() && result.back() == '/') result.pop_back();
  return result;
}

std::string resolveAzureBaseUrl(const Model& model, const ProviderConfig& provider,
                                const StreamRequest* request) {
  const std::string optionBase = request ? trim(request->azureBaseUrl) : std::string();
  if (!optionBase.empty()) return normalizeAzureBaseUrl(optionBase);
  const std::string envBase = trim(envValue(provider, "AZURE_OPENAI_BASE_URL"));
  if (!envBase.empty()) return normalizeAzureBaseUrl(envBase);
  const std::string optionResource =
      request ? trim(request->azureResourceName) : std::string();
  const std::string resource =
      !optionResource.empty() ? optionResource : trim(envValue(provider, "AZURE_OPENAI_RESOURCE_NAME"));
  if (!resource.empty()) {
    return normalizeAzureBaseUrl("https://" + resource + ".openai.azure.com/openai/v1");
  }
  const std::string modelBase = trim(model.baseUrl);
  if (!modelBase.empty()) return normalizeAzureBaseUrl(modelBase);
  const std::string providerBase = trim(provider.baseUrl);
  if (!providerBase.empty()) return normalizeAzureBaseUrl(providerBase);
  throw std::runtime_error(
      "Azure OpenAI base URL is required. Set AZURE_OPENAI_BASE_URL or "
      "AZURE_OPENAI_RESOURCE_NAME, or pass azureBaseUrl, azureResourceName, or model.baseUrl.");
}

std::string resolveAzureDeploymentName(const Model& model) {
  ProviderConfig emptyProvider;
  return resolveAzureDeploymentName(model, emptyProvider);
}

std::string resolveAzureDeploymentName(const Model& model, const ProviderConfig& provider,
                                       const StreamRequest* request) {
  if (request && !trim(request->azureDeploymentName).empty()) {
    return trim(request->azureDeploymentName);
  }
  const std::string map = envValue(provider, "AZURE_OPENAI_DEPLOYMENT_NAME_MAP");
  if (!map.empty()) {
    size_t start = 0;
    while (start <= map.size()) {
      const size_t comma = map.find(',', start);
      std::string entry =
          comma == std::string::npos ? map.substr(start) : map.substr(start, comma - start);
      const std::string trimmedEntry = trim(entry);
      const size_t eq = trimmedEntry.find('=');
      if (eq != std::string::npos) {
        const std::string id = trim(trimmedEntry.substr(0, eq));
        const std::string deployment = trim(trimmedEntry.substr(eq + 1));
        if (!id.empty() && !deployment.empty() && id == model.id) return deployment;
      }
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
  }
  return model.id;
}

std::string resolveAzureApiVersion() {
  ProviderConfig emptyProvider;
  return resolveAzureApiVersion(emptyProvider);
}

std::string resolveAzureApiVersion(const ProviderConfig& provider,
                                   const StreamRequest* request) {
  if (request && !trim(request->azureApiVersion).empty()) {
    return trim(request->azureApiVersion);
  }
  const std::string version = trim(envValue(provider, "AZURE_OPENAI_API_VERSION"));
  return version.empty() ? std::string("v1") : version;
}

std::string buildAzureResponsesUrl(const Model& model, const ProviderConfig& provider,
                                   const StreamRequest* request) {
  const std::string base = resolveAzureBaseUrl(model, provider, request);
  const size_t question = base.find('?');
  const std::string pathPart = question == std::string::npos ? base : base.substr(0, question);
  const std::string query = question == std::string::npos ? std::string() : base.substr(question + 1);
  std::string url = pathPart + "/responses";
  if (!query.empty()) url += "?" + query + "&";
  else url += "?";
  url += "api-version=" + percentEncodeQuery(resolveAzureApiVersion(provider, request));
  return url;
}

}  // namespace pi::ai
