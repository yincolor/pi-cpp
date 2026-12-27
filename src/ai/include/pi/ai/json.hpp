#pragma once

#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::ai {

// Minimal JSON value with insertion-ordered objects. Parsing uses simdjson;
// serialization is hand-written so output stays deterministic.
class Json {
 public:
  enum class Type { Null, Bool, Int, Double, String, Array, Object };
  using Array = std::vector<Json>;
  using Object = std::vector<std::pair<std::string, Json>>;

  Json() : type_(Type::Null) {}
  Json(std::nullptr_t) : type_(Type::Null) {}
  Json(bool value) : type_(Type::Bool), bool_(value) {}
  Json(int value) : type_(Type::Int), int_(value) {}
  Json(int64_t value) : type_(Type::Int), int_(value) {}
  Json(uint64_t value);
  Json(double value) : type_(Type::Double), double_(value) {}
  Json(const char* value) : type_(Type::String), string_(value ? value : "") {}
  Json(std::string value) : type_(Type::String), string_(std::move(value)) {}
  Json(std::string_view value) : type_(Type::String), string_(value) {}
  Json(Array value) : type_(Type::Array), array_(std::move(value)) {}
  Json(Object value) : type_(Type::Object), object_(std::move(value)) {}

  static Json array(std::initializer_list<Json> values = {});
  static Json object(std::initializer_list<std::pair<std::string, Json>> values = {});
  static Json parse(std::string_view text);
  static Json parse(std::string_view text, std::string* error);

  Type type() const { return type_; }
  bool isNull() const { return type_ == Type::Null; }
  bool isBool() const { return type_ == Type::Bool; }
  bool isInt() const { return type_ == Type::Int; }
  bool isDouble() const { return type_ == Type::Double; }
  bool isNumber() const { return type_ == Type::Int || type_ == Type::Double; }
  bool isString() const { return type_ == Type::String; }
  bool isArray() const { return type_ == Type::Array; }
  bool isObject() const { return type_ == Type::Object; }

  bool asBool() const;
  int64_t asInt() const;
  double asDouble() const;
  const std::string& asString() const;
  const Array& asArray() const;
  Array& asArray();
  const Object& asObject() const;
  Object& asObject();

  // Convenience accessors that throw std::out_of_range / std::runtime_error.
  bool has(std::string_view key) const;
  const Json& at(std::string_view key) const;
  const Json* find(std::string_view key) const;
  // Returns value or fallback (never throws).
  std::string stringOr(std::string_view key, const std::string& fallback = "") const;
  int64_t intOr(std::string_view key, int64_t fallback = 0) const;
  double doubleOr(std::string_view key, double fallback = 0.0) const;
  bool boolOr(std::string_view key, bool fallback = false) const;

  void set(std::string key, Json value);
  void push(Json value);
  void erase(std::string_view key);

  std::string dump() const;
  void dumpTo(std::string& out) const;

 private:
  Type type_;
  bool bool_ = false;
  int64_t int_ = 0;
  double double_ = 0.0;
  std::string string_;
  Array array_;
  Object object_;
};

}  // namespace pi::ai
