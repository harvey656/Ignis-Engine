// Minimal JSON value / parser / writer (RFC 8259 subset: no surrogate-pair decoding beyond BMP escapes).
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace ignis::json {

struct ParseError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Value {
public:
  enum class Type { Null, Bool, Number, String, Array, Object };
  using Array = std::vector<Value>;
  using Object = std::vector<std::pair<std::string, Value>>;  // insertion-ordered, stable output

  Value() = default;
  Value(bool b) : type_(Type::Bool), b_(b) {}
  Value(double n) : type_(Type::Number), n_(n) {}
  Value(int n) : type_(Type::Number), n_(n) {}
  Value(const char* s) : type_(Type::String), s_(s) {}
  Value(std::string s) : type_(Type::String), s_(std::move(s)) {}
  static Value array() { Value v; v.type_ = Type::Array; return v; }
  static Value object() { Value v; v.type_ = Type::Object; return v; }

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_number() const { return type_ == Type::Number; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }
  bool is_bool() const { return type_ == Type::Bool; }

  bool as_bool() const { expect(Type::Bool); return b_; }
  double as_number() const { expect(Type::Number); return n_; }
  const std::string& as_string() const { expect(Type::String); return s_; }
  const Array& as_array() const { expect(Type::Array); return a_; }
  Array& as_array() { expect(Type::Array); return a_; }
  const Object& as_object() const { expect(Type::Object); return o_; }
  Object& as_object() { expect(Type::Object); return o_; }

  const Value* find(const std::string& key) const;
  void push(Value v) { as_array().push_back(std::move(v)); }
  void set(const std::string& key, Value v);

  std::string dump(int indent = 2) const;
  static Value parse(const std::string& text);

private:
  void expect(Type t) const { if (type_ != t) throw ParseError("json: unexpected value type"); }
  void write(std::string& out, int indent, int depth) const;
  Type type_ = Type::Null;
  bool b_ = false;
  double n_ = 0;
  std::string s_;
  Array a_;
  Object o_;
};

}  // namespace ignis::json
