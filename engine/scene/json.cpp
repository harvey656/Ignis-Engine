#include "scene/json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ignis::json {

const Value* Value::find(const std::string& key) const {
  if (type_ != Type::Object) return nullptr;
  for (auto& [k, v] : o_)
    if (k == key) return &v;
  return nullptr;
}

void Value::set(const std::string& key, Value v) {
  for (auto& [k, x] : as_object())
    if (k == key) { x = std::move(v); return; }
  o_.emplace_back(key, std::move(v));
}

namespace {
void write_string(std::string& out, const std::string& s) {
  out += '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += char(c);
    }
  }
  out += '"';
}

void write_number(std::string& out, double n) {
  if (!std::isfinite(n)) { out += "null"; return; }
  char b[40];
  if (n == std::floor(n) && std::fabs(n) < 1e15) std::snprintf(b, sizeof b, "%.0f", n);
  else {  // shortest representation that round-trips the double exactly
    for (int prec = 1; prec <= 17; ++prec) {
      std::snprintf(b, sizeof b, "%.*g", prec, n);
      if (std::strtod(b, nullptr) == n) break;
    }
  }
  out += b;
}

struct Parser {
  const std::string& s;
  size_t i = 0;
  [[noreturn]] void fail(const char* m) {
    int line = 1;
    for (size_t k = 0; k < i && k < s.size(); ++k) line += s[k] == '\n';
    throw ParseError("json parse error at line " + std::to_string(line) + ": " + m);
  }
  void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i; }
  bool lit(const char* w) {
    size_t n = std::char_traits<char>::length(w);
    if (s.compare(i, n, w) == 0) { i += n; return true; }
    return false;
  }
  std::string str() {
    ++i;  // opening quote
    std::string r;
    while (true) {
      if (i >= s.size()) fail("unterminated string");
      char c = s[i++];
      if (c == '"') return r;
      if (static_cast<unsigned char>(c) < 0x20) fail("control character in string");
      if (c != '\\') { r += c; continue; }
      if (i >= s.size()) fail("bad escape");
      char e = s[i++];
      switch (e) {
        case '"': r += '"'; break; case '\\': r += '\\'; break; case '/': r += '/'; break;
        case 'b': r += '\b'; break; case 'f': r += '\f'; break; case 'n': r += '\n'; break;
        case 'r': r += '\r'; break; case 't': r += '\t'; break;
        case 'u': {
          if (i + 4 > s.size()) fail("bad \\u escape");
          unsigned cp = 0;
          for (int k = 0; k < 4; ++k) {
            char h = s[i++]; cp <<= 4;
            if (h >= '0' && h <= '9') cp |= h - '0'; else if (h >= 'a' && h <= 'f') cp |= h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') cp |= h - 'A' + 10; else fail("bad \\u escape");
          }
          if (cp < 0x80) r += char(cp);
          else if (cp < 0x800) { r += char(0xC0 | cp >> 6); r += char(0x80 | (cp & 0x3F)); }
          else { r += char(0xE0 | cp >> 12); r += char(0x80 | ((cp >> 6) & 0x3F)); r += char(0x80 | (cp & 0x3F)); }
          break;
        }
        default: fail("bad escape");
      }
    }
  }
  Value value(int depth) {
    if (depth > 128) fail("nesting too deep");
    ws();
    if (i >= s.size()) fail("unexpected end");
    char c = s[i];
    if (c == '{') {
      ++i; Value v = Value::object(); ws();
      if (i < s.size() && s[i] == '}') { ++i; return v; }
      while (true) {
        ws();
        if (i >= s.size() || s[i] != '"') fail("expected object key");
        std::string k = str(); ws();
        if (i >= s.size() || s[i] != ':') fail("expected ':'");
        ++i;
        v.as_object().emplace_back(std::move(k), value(depth + 1)); ws();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == '}') { ++i; return v; }
        fail("expected ',' or '}'");
      }
    }
    if (c == '[') {
      ++i; Value v = Value::array(); ws();
      if (i < s.size() && s[i] == ']') { ++i; return v; }
      while (true) {
        v.push(value(depth + 1)); ws();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == ']') { ++i; return v; }
        fail("expected ',' or ']'");
      }
    }
    if (c == '"') return Value(str());
    if (lit("true")) return Value(true);
    if (lit("false")) return Value(false);
    if (lit("null")) return Value();
    if (c == '-' || (c >= '0' && c <= '9')) {
      const char* b = s.c_str() + i; char* end = nullptr;
      double n = std::strtod(b, &end);
      if (end == b) fail("bad number");
      i += size_t(end - b);
      return Value(n);
    }
    fail("unexpected character");
  }
};
}  // namespace

void Value::write(std::string& out, int indent, int depth) const {
  auto nl = [&](int d) { if (indent > 0) { out += '\n'; out.append(size_t(indent) * d, ' '); } };
  switch (type_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += b_ ? "true" : "false"; break;
    case Type::Number: write_number(out, n_); break;
    case Type::String: write_string(out, s_); break;
    case Type::Array: {
      if (a_.empty()) { out += "[]"; break; }
      bool flat = true;  // short numeric arrays stay on one line
      for (auto& v : a_) flat = flat && (v.is_number() || v.is_bool());
      out += '[';
      for (size_t k = 0; k < a_.size(); ++k) {
        if (k) out += flat && indent > 0 ? ", " : ",";
        if (!flat) nl(depth + 1);
        a_[k].write(out, indent, depth + 1);
      }
      if (!flat) nl(depth);
      out += ']';
      break;
    }
    case Type::Object: {
      if (o_.empty()) { out += "{}"; break; }
      out += '{';
      for (size_t k = 0; k < o_.size(); ++k) {
        if (k) out += ',';
        nl(depth + 1);
        write_string(out, o_[k].first);
        out += indent > 0 ? ": " : ":";
        o_[k].second.write(out, indent, depth + 1);
      }
      nl(depth);
      out += '}';
      break;
    }
  }
}

std::string Value::dump(int indent) const { std::string out; write(out, indent, 0); if (indent > 0) out += '\n'; return out; }

Value Value::parse(const std::string& text) {
  Parser p{text};
  Value v = p.value(0);
  p.ws();
  if (p.i != text.size()) p.fail("trailing characters");
  return v;
}

}  // namespace ignis::json
