#include "pi/ai/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>

#include "simdjson.h"

namespace pi::ai {

Json::Json(uint64_t value) : type_(Type::Int) {
  if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    type_ = Type::Double;
    double_ = static_cast<double>(value);
  } else {
    int_ = static_cast<int64_t>(value);
  }
}

Json Json::array(std::initializer_list<Json> values) {
  Json result;
  result.type_ = Type::Array;
  result.array_.assign(values.begin(), values.end());
  return result;
}

Json Json::object(std::initializer_list<std::pair<std::string, Json>> values) {
  Json result;
  result.type_ = Type::Object;
  result.object_.assign(values.begin(), values.end());
  return result;
}

namespace {

void convertElement(simdjson::dom::element element, Json& out);

void convertObject(simdjson::dom::object object, Json& out) {
  out = Json::object();
  auto& target = out.asObject();
  for (auto field : object) {
    Json value;
    convertElement(field.value, value);
    target.emplace_back(std::string(field.key), std::move(value));
  }
}

void convertArray(simdjson::dom::array array, Json& out) {
  out = Json(Json::Array{});
  auto& target = out.asArray();
  for (auto element : array) {
    Json value;
    convertElement(element, value);
    target.push_back(std::move(value));
  }
}

void convertElement(simdjson::dom::element element, Json& out) {
  switch (element.type()) {
    case simdjson::dom::element_type::NULL_VALUE:
      out = Json();
      break;
    case simdjson::dom::element_type::BOOL:
      out = Json(element.get_bool());
      break;
    case simdjson::dom::element_type::INT64:
      out = Json(element.get_int64());
      break;
    case simdjson::dom::element_type::UINT64:
      out = Json(element.get_uint64());
      break;
    case simdjson::dom::element_type::DOUBLE:
      out = Json(element.get_double());
      break;
    case simdjson::dom::element_type::STRING: {
      std::string_view view;
      auto stringError = element.get_string().get(view);
      if (!stringError) {
        out = Json(view);
      } else {
        out = Json("");
      }
      break;
    }
    case simdjson::dom::element_type::BIGINT: {
      std::string_view view;
      auto bigintError = element.get_bigint().get(view);
      out = Json(bigintError ? std::string("0") : std::string(view));
      break;
    }
    case simdjson::dom::element_type::ARRAY:
      convertArray(element.get_array(), out);
      break;
    case simdjson::dom::element_type::OBJECT:
      convertObject(element.get_object(), out);
      break;
  }
}

void dumpString(const std::string& value, std::string& out) {
  out.push_back('"');
  for (unsigned char c : value) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[7];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
}

void dumpDouble(double value, std::string& out) {
  if (!std::isfinite(value)) {
    out += "null";
    return;
  }
  std::ostringstream stream;
  stream.precision(17);
  stream << value;
  std::string text = stream.str();
  // Prefer the shorter representation when it round-trips.
  for (int precision = 1; precision <= 17; ++precision) {
    std::ostringstream candidate;
    candidate.precision(precision);
    candidate << value;
    double parsed = 0.0;
    try {
      parsed = std::stod(candidate.str());
    } catch (...) {
      continue;
    }
    if (parsed == value) {
      text = candidate.str();
      break;
    }
  }
  out += text;
}

}  // namespace

Json Json::parse(std::string_view text) {
  std::string error;
  Json result = parse(text, &error);
  if (!error.empty()) {
    throw std::runtime_error("JSON parse error: " + error);
  }
  return result;
}

Json Json::parse(std::string_view text, std::string* error) {
  simdjson::dom::parser parser;
  simdjson::dom::element document;
  auto parseError = parser.parse(text.data(), text.size()).get(document);
  if (parseError) {
    if (error) {
      *error = std::string(simdjson::error_message(parseError));
    }
    return Json();
  }
  if (error) {
    error->clear();
  }
  Json result;
  convertElement(document, result);
  return result;
}

bool Json::asBool() const {
  if (type_ != Type::Bool) {
    throw std::runtime_error("JSON value is not a bool");
  }
  return bool_;
}

int64_t Json::asInt() const {
  if (type_ == Type::Int) {
    return int_;
  }
  if (type_ == Type::Double) {
    return static_cast<int64_t>(double_);
  }
  throw std::runtime_error("JSON value is not a number");
}

double Json::asDouble() const {
  if (type_ == Type::Double) {
    return double_;
  }
  if (type_ == Type::Int) {
    return static_cast<double>(int_);
  }
  throw std::runtime_error("JSON value is not a number");
}

const std::string& Json::asString() const {
  if (type_ != Type::String) {
    throw std::runtime_error("JSON value is not a string");
  }
  return string_;
}

const Json::Array& Json::asArray() const {
  if (type_ != Type::Array) {
    throw std::runtime_error("JSON value is not an array");
  }
  return array_;
}

Json::Array& Json::asArray() {
  if (type_ != Type::Array) {
    throw std::runtime_error("JSON value is not an array");
  }
  return array_;
}

const Json::Object& Json::asObject() const {
  if (type_ != Type::Object) {
    throw std::runtime_error("JSON value is not an object");
  }
  return object_;
}

Json::Object& Json::asObject() {
  if (type_ != Type::Object) {
    throw std::runtime_error("JSON value is not an object");
  }
  return object_;
}

bool Json::has(std::string_view key) const {
  return find(key) != nullptr;
}

const Json* Json::find(std::string_view key) const {
  if (type_ != Type::Object) {
    return nullptr;
  }
  for (const auto& entry : object_) {
    if (entry.first == key) {
      return &entry.second;
    }
  }
  return nullptr;
}

const Json& Json::at(std::string_view key) const {
  const Json* value = find(key);
  if (!value) {
    throw std::out_of_range("JSON object has no key: " + std::string(key));
  }
  return *value;
}

std::string Json::stringOr(std::string_view key, const std::string& fallback) const {
  const Json* value = find(key);
  return value && value->isString() ? value->asString() : fallback;
}

int64_t Json::intOr(std::string_view key, int64_t fallback) const {
  const Json* value = find(key);
  return value && value->isNumber() ? value->asInt() : fallback;
}

double Json::doubleOr(std::string_view key, double fallback) const {
  const Json* value = find(key);
  return value && value->isNumber() ? value->asDouble() : fallback;
}

bool Json::boolOr(std::string_view key, bool fallback) const {
  const Json* value = find(key);
  return value && value->isBool() ? value->asBool() : fallback;
}

void Json::set(std::string key, Json value) {
  if (type_ != Type::Object) {
    type_ = Type::Object;
    object_.clear();
  }
  for (auto& entry : object_) {
    if (entry.first == key) {
      entry.second = std::move(value);
      return;
    }
  }
  object_.emplace_back(std::move(key), std::move(value));
}

void Json::push(Json value) {
  if (type_ != Type::Array) {
    type_ = Type::Array;
    array_.clear();
  }
  array_.push_back(std::move(value));
}

void Json::erase(std::string_view key) {
  if (type_ != Type::Object) {
    return;
  }
  for (auto it = object_.begin(); it != object_.end(); ++it) {
    if (it->first == key) {
      object_.erase(it);
      return;
    }
  }
}

std::string Json::dump() const {
  std::string out;
  dumpTo(out);
  return out;
}

void Json::dumpTo(std::string& out) const {
  switch (type_) {
    case Type::Null:
      out += "null";
      break;
    case Type::Bool:
      out += bool_ ? "true" : "false";
      break;
    case Type::Int:
      out += std::to_string(int_);
      break;
    case Type::Double:
      dumpDouble(double_, out);
      break;
    case Type::String:
      dumpString(string_, out);
      break;
    case Type::Array:
      out.push_back('[');
      for (size_t i = 0; i < array_.size(); ++i) {
        if (i > 0) {
          out.push_back(',');
        }
        array_[i].dumpTo(out);
      }
      out.push_back(']');
      break;
    case Type::Object:
      out.push_back('{');
      for (size_t i = 0; i < object_.size(); ++i) {
        if (i > 0) {
          out.push_back(',');
        }
        dumpString(object_[i].first, out);
        out.push_back(':');
        object_[i].second.dumpTo(out);
      }
      out.push_back('}');
      break;
  }
}

}  // namespace pi::ai
