#include "tool_search.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

namespace {

using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolResult;
using pi::agent::ToolUpdateCallback;
using pi::ai::Json;

constexpr const char* kToolSearchName = "tool_search";
constexpr const char* kToolSearchDescription =
    "# Tool discovery\n\n"
    "Searches over deferred tool metadata with BM25 and exposes matching tools for the next model call.\n\n"
    "Some of the tools, such as tools of MCP servers, may not have been provided to you upfront, and you "
    "should use this tool (`tool_search`) to search for the required tools. For MCP tool discovery, always "
    "use `tool_search`.";
constexpr int kDefaultLimit = 8;

std::string toLower(const std::string& value) {
  std::string out = value;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

std::string stemWord(const std::string& word) {
  if (word.size() > 4 && word.size() >= 3 &&
      word.compare(word.size() - 3, 3, "ies") == 0) {
    return word.substr(0, word.size() - 3) + "y";
  }
  auto endsWith = [&](const char* suffix) {
    const size_t len = std::char_traits<char>::length(suffix);
    return word.size() >= len && word.compare(word.size() - len, len, suffix) == 0;
  };
  if (word.size() > 4 &&
      (endsWith("ches") || endsWith("shes") || endsWith("sses") || endsWith("xes") ||
       endsWith("zes"))) {
    return word.substr(0, word.size() - 2);
  }
  if (word.size() > 3 && endsWith("s") && !endsWith("ss")) {
    return word.substr(0, word.size() - 1);
  }
  return word;
}

std::vector<std::string> tokenize(const std::string& text) {
  static const std::set<std::string> kStopWords = {
      "a",   "an",  "and", "are", "as",  "at", "be",  "by",  "for", "from",
      "in",  "is",  "it",  "of",  "on",  "or", "that", "the", "this", "to",
      "with"};
  std::string spaced;
  spaced.reserve(text.size() * 2);
  for (size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (i > 0 && std::isupper(c) && std::islower(static_cast<unsigned char>(text[i - 1]))) {
      spaced.push_back(' ');
    }
    spaced.push_back(static_cast<char>(c));
  }
  std::vector<std::string> words;
  std::string current;
  for (unsigned char c : spaced) {
    if (std::isalnum(c)) {
      current.push_back(static_cast<char>(std::tolower(c)));
    } else if (c >= 0x80) {
      current.push_back(static_cast<char>(c));
    } else if (!current.empty()) {
      words.push_back(current);
      current.clear();
    }
  }
  if (!current.empty()) words.push_back(current);
  std::vector<std::string> out;
  for (auto& word : words) {
    if (word.empty() || kStopWords.count(word)) continue;
    bool ascii = true;
    for (unsigned char c : word) {
      if (c >= 0x80) ascii = false;
    }
    out.push_back(ascii ? stemWord(word) : word);
  }
  return out;
}

std::string normalizeName(const std::string& name) {
  std::string trimmed;
  for (unsigned char c : name) {
    if (!std::isspace(c)) trimmed.push_back(static_cast<char>(c));
  }
  trimmed = toLower(trimmed);
  std::string out;
  for (unsigned char c : trimmed) {
    if (std::isalnum(c) || c == '_' || c == '$') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('_');
    }
  }
  return out;
}

void schemaText(const Json& schema, const Json& root, std::vector<std::string>& parts,
                std::set<const Json*>& seen) {
  if (!schema.isObject()) return;
  if (const Json* ref = schema.find("$ref"); ref && ref->isString()) {
    const std::string& target = ref->asString();
    if (target.rfind("#/", 0) == 0) {
      std::string pointer = target.substr(2);
      const Json* current = &root;
      size_t start = 0;
      bool ok = true;
      while (start <= pointer.size() && ok) {
        size_t slash = pointer.find('/', start);
        std::string token = slash == std::string::npos ? pointer.substr(start)
                                                       : pointer.substr(start, slash - start);
        if (current && current->isObject()) {
          current = current->find(token);
          if (!current) ok = false;
        } else {
          ok = false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
      }
      if (ok && current && !seen.count(current)) {
        seen.insert(current);
        schemaText(*current, root, parts, seen);
      }
    }
  }
  if (const Json* description = schema.find("description"); description && description->isString()) {
    parts.push_back(description->asString());
  }
  if (const Json* properties = schema.find("properties"); properties && properties->isObject()) {
    for (const auto& kv : properties->asObject()) {
      parts.push_back(kv.first);
      schemaText(kv.second, root, parts, seen);
    }
  }
  if (const Json* items = schema.find("items")) schemaText(*items, root, parts, seen);
  for (const char* key : {"anyOf", "oneOf", "allOf"}) {
    if (const Json* variants = schema.find(key); variants && variants->isArray()) {
      for (const auto& variant : variants->asArray()) schemaText(variant, root, parts, seen);
    }
  }
}

std::string toolText(const Tool& tool) {
  std::vector<std::string> parts;
  if (!tool.description().empty()) parts.push_back(tool.description());
  const Json schema = tool.parameters();
  std::set<const Json*> seen;
  seen.insert(&schema);
  schemaText(schema, schema, parts, seen);
  std::string out;
  for (const auto& part : parts) {
    if (part.empty()) continue;
    if (!out.empty()) out.push_back(' ');
    out += part;
  }
  return out;
}

struct IndexedDoc {
  DeferredToolRegistry::Entry entry;
  std::set<std::string> nameTerms;
  std::vector<std::string> localNameTerms;
  std::map<std::string, int> textCounts;
  int textLength = 0;
  std::set<std::string> namespaceTerms;
};

std::vector<std::string> rankDeferred(const std::string& query,
                                      const std::vector<DeferredToolRegistry::Entry>& entries,
                                      int limit) {
  const std::vector<std::string> queryTokens = tokenize(query);
  std::set<std::string> queryTerms(queryTokens.begin(), queryTokens.end());
  if (queryTerms.empty() || entries.empty() || limit <= 0) return {};
  constexpr double k1 = 1.2;
  constexpr double b = 0.75;
  constexpr double kNameWeight = 3.0;
  constexpr double kNamespaceWeight = 0.5;
  std::vector<IndexedDoc> docs;
  docs.reserve(entries.size());
  for (const auto& entry : entries) {
    IndexedDoc doc;
    doc.entry = entry;
    for (const auto& term : tokenize(entry.tool->name())) doc.nameTerms.insert(term);
    std::string name = entry.tool->name();
    const size_t sep = name.rfind("__");
    const std::string local = sep == std::string::npos ? name : name.substr(sep + 2);
    for (const auto& term : tokenize(local)) doc.localNameTerms.push_back(term);
    std::sort(doc.localNameTerms.begin(), doc.localNameTerms.end());
    doc.localNameTerms.erase(std::unique(doc.localNameTerms.begin(), doc.localNameTerms.end()),
                             doc.localNameTerms.end());
    for (const auto& term : tokenize(toolText(*entry.tool))) {
      ++doc.textCounts[term];
      ++doc.textLength;
    }
    for (const auto& term : tokenize(entry.namespaceName)) doc.namespaceTerms.insert(term);
    docs.push_back(std::move(doc));
  }
  double totalLength = 0;
  for (const auto& doc : docs) totalLength += doc.textLength;
  const double averageLength = docs.empty() || totalLength <= 0 ? 1.0 : totalLength / docs.size();
  std::map<std::string, double> idf;
  for (const auto& term : queryTerms) {
    int frequency = 0;
    for (const auto& doc : docs) {
      if (doc.nameTerms.count(term) || doc.textCounts.count(term) ||
          doc.namespaceTerms.count(term)) {
        ++frequency;
      }
    }
    idf[term] = std::log(1.0 + (static_cast<double>(docs.size()) - frequency + 0.5) /
                                   (frequency + 0.5));
  }
  double fullNameBonus = 0;
  for (const auto& kv : idf) fullNameBonus += kv.second;
  const std::string exactQuery = normalizeName(query);
  struct Match {
    std::string name;
    double score;
    int covered;
    bool exact;
    size_t order;
  };
  std::vector<Match> matches;
  for (size_t index = 0; index < docs.size(); ++index) {
    const auto& doc = docs[index];
    const double norm = k1 * (1.0 - b + (b * doc.textLength) / averageLength);
    double score = 0;
    int covered = 0;
    for (const auto& term : queryTerms) {
      const int count = doc.textCounts.count(term) ? doc.textCounts.at(term) : 0;
      const double weight =
          (doc.nameTerms.count(term) ? kNameWeight : 0.0) +
          (doc.namespaceTerms.count(term) ? kNamespaceWeight : 0.0) +
          (count > 0 ? (count * (k1 + 1.0)) / (count + norm) : 0.0);
      if (weight > 0) ++covered;
      score += idf[term] * weight;
    }
    if (score == 0) continue;
    if (!doc.localNameTerms.empty()) {
      bool all = true;
      for (const auto& term : doc.localNameTerms) {
        if (!queryTerms.count(term)) {
          all = false;
          break;
        }
      }
      if (all) score += fullNameBonus;
    }
    const std::string normalized = normalizeName(doc.entry.tool->name());
    const bool exact = normalized == exactQuery ||
                       (normalized.size() > exactQuery.size() &&
                        normalized.compare(normalized.size() - exactQuery.size() - 2, 2, "__") == 0 &&
                        normalized.compare(normalized.size() - exactQuery.size(), exactQuery.size(),
                                          exactQuery) == 0);
    matches.push_back({doc.entry.tool->name(), score, covered, exact, index});
  }
  std::sort(matches.begin(), matches.end(), [](const Match& left, const Match& right) {
    if (left.exact != right.exact) return left.exact > right.exact;
    if (left.covered != right.covered) return left.covered > right.covered;
    if (left.score != right.score) return left.score > right.score;
    return left.order < right.order;
  });
  std::vector<std::string> result;
  for (const auto& match : matches) {
    if (static_cast<int>(result.size()) >= limit) break;
    result.push_back(match.name);
  }
  return result;
}

class ToolSearchTool final : public Tool {
 public:
  ToolSearchTool(std::shared_ptr<DeferredToolRegistry> registry,
                 std::function<void(const pi::agent::ToolPtr&)> activate)
      : registry_(std::move(registry)), activate_(std::move(activate)) {}

  std::string name() const override { return kToolSearchName; }
  std::string label() const override { return kToolSearchName; }
  std::string description() const override { return kToolSearchDescription; }

  Json parameters() const override {
    std::string parseError;
    Json schema = Json::parse(
        R"({"type":"object","properties":{"query":{"type":"string","description":"Search query for deferred tools."},"limit":{"type":"number","description":"Maximum number of tools to return. Defaults to 8."}},"required":["query"]})",
        &parseError);
    return schema;
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    (void)cancel;
    const std::string query = args.stringOr("query");
    bool blank = true;
    for (unsigned char c : query) {
      if (!std::isspace(c)) {
        blank = false;
        break;
      }
    }
    if (blank) throw std::runtime_error("query must not be empty");
    int limit = kDefaultLimit;
    if (const Json* limitValue = args.find("limit")) {
      if (!limitValue->isNumber()) throw std::runtime_error("limit must be a positive integer");
      const double raw = limitValue->asDouble();
      if (raw <= 0 || std::floor(raw) != raw) {
        throw std::runtime_error("limit must be a positive integer");
      }
      limit = static_cast<int>(std::min(raw, 100.0));
    }

    auto activeEntries = registry_->entries();
    
    std::vector<DeferredToolRegistry::Entry> candidates;
    for (const auto& entry : activeEntries) {
      if (!entry.tool || registry_->isLoaded(entry.tool->name())) continue;
      candidates.push_back(entry);
    }
    const std::vector<std::string> names = rankDeferred(query, candidates, limit);
    Json loaded = Json::array();
    std::string text;
    if (names.empty()) {
      text = "No matching tools found.";
    } else {
      text = "Loaded " + std::to_string(names.size()) +
             (names.size() == 1 ? " tool. They are available from your next call:\n"
                                : " tools. They are available from your next call:\n");
      for (size_t i = 0; i < names.size(); ++i) {
        const std::string& name = names[i];
        registry_->markLoaded(name);
        pi::agent::ToolPtr tool;
        std::string description;
        for (const auto& entry : candidates) {
          if (entry.tool && entry.tool->name() == name) {
            tool = entry.tool;
            description = entry.tool->description();
            break;
          }
        }
        if (tool && activate_) activate_(tool);
        loaded.push(std::string(name));
        std::string firstLine = description;
        const size_t newline = firstLine.find('\n');
        if (newline != std::string::npos) firstLine = firstLine.substr(0, newline);
        while (!firstLine.empty() &&
               (firstLine.back() == '\r' || firstLine.back() == ' ' || firstLine.back() == '\t')) {
          firstLine.pop_back();
        }
        if (i > 0) text += "\n";
        text += "- " + name + ": " + firstLine;
      }
    }
    ToolResult result = ToolResult::text(text);
    Json details = Json::object();
    details.set("loaded", std::move(loaded));
    result.details = std::move(details);
    return result;
  }

 private:
  std::shared_ptr<DeferredToolRegistry> registry_;
  std::function<void(const pi::agent::ToolPtr&)> activate_;
};

}  // namespace

void DeferredToolRegistry::add(const pi::agent::ToolPtr& tool, const std::string& exposure,
                               const std::string& namespaceName) {
  if (!tool) return;
  std::lock_guard<std::mutex> lock(mutex_);
  entries_[tool->name()] = Entry{tool, exposure, namespaceName};
}

std::vector<DeferredToolRegistry::Entry> DeferredToolRegistry::entries() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<Entry> out;
  out.reserve(entries_.size());
  for (const auto& kv : entries_) out.push_back(kv.second);
  return out;
}

bool DeferredToolRegistry::isLoaded(const std::string& name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return loaded_.count(name) > 0;
}

void DeferredToolRegistry::markLoaded(const std::string& name) {
  std::lock_guard<std::mutex> lock(mutex_);
  loaded_.insert(name);
}
void DeferredToolRegistry::resetLoaded() {
  std::lock_guard<std::mutex> lock(mutex_);
  loaded_.clear();
}

pi::agent::ToolPtr createToolSearchTool(std::shared_ptr<DeferredToolRegistry> registry,
                                       std::function<void(const pi::agent::ToolPtr&)> activate) {
  return std::make_shared<ToolSearchTool>(std::move(registry), std::move(activate));
}

}  // namespace pi::runtime::detail
