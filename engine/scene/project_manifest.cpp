#include "scene/project_manifest.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "scene/json.h"

namespace ignis {

bool project_path_is_safe(const std::string& rel) {
  if (rel.empty() || rel.front() == '/' || rel.back() == '/') return false;
  for (char c : rel)
    if (c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20) return false;
  size_t i = 0;
  while (i <= rel.size()) {
    size_t j = rel.find('/', i);
    if (j == std::string::npos) j = rel.size();
    const std::string part = rel.substr(i, j - i);
    if (part.empty() || part == "." || part == "..") return false;
    i = j + 1;
  }
  return true;
}

std::string expand_script_path(const std::string& script) {
  const std::string key = "{lib:";
  const size_t a = script.find(key);
  if (a == std::string::npos) return script;
  const size_t b = script.find('}', a);
  if (b == std::string::npos) return script;
  const std::string name = script.substr(a + key.size(), b - a - key.size());
#if defined(_WIN32)
  const std::string file = name + ".dll";
#elif defined(__APPLE__)
  const std::string file = "lib" + name + ".dylib";
#else
  const std::string file = "lib" + name + ".so";
#endif
  return script.substr(0, a) + file + script.substr(b + 1);
}

bool parse_version(const std::string& s, int out[3]) {
  size_t i = 0;
  for (int k = 0; k < 3; ++k) {
    if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    long v = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
      v = v * 10 + (s[i++] - '0');
      if (v > 1000000) return false;
    }
    out[k] = int(v);
    if (k < 2) { if (i >= s.size() || s[i] != '.') return false; ++i; }
  }
  return i == s.size();
}

namespace {
bool fail(std::string* e, const std::string& m) { if (e) *e = m; return false; }
}  // namespace

bool parse_project_manifest(const std::string& text, ProjectManifest* out, std::string* error) {
  json::Value doc;
  try { doc = json::Value::parse(text); } catch (const std::exception& e) { return fail(error, std::string("not valid JSON: ") + e.what()); }
  if (!doc.is_object()) return fail(error, "the manifest must be a JSON object");
  ProjectManifest m;
  bool has_format = false, has_name = false, has_engine = false;
  for (const auto& [k, v] : doc.as_object()) {
    auto str = [&](std::string* dst) {
      if (!v.is_string()) return fail(error, "'" + k + "' must be a string");
      *dst = v.as_string();
      return true;
    };
    auto path = [&](std::string* dst) {
      if (!str(dst)) return false;
      if (dst->empty()) return true;
      const std::string probe = expand_script_path(*dst);
      std::string flat = probe;
      for (char& c : flat) if (c == '{' || c == '}') c = '_';   // the {lib:NAME} template is checked after expansion
      if (!project_path_is_safe(flat)) return fail(error, "'" + k + "' must be a relative path inside the project (no '..', no absolute path, '/' separators): " + *dst);
      return true;
    };
    if (k == "format") { std::string f; if (!str(&f)) return false; if (f != "ignis-project") return fail(error, "'format' must be \"ignis-project\""); has_format = true; }
    else if (k == "version") {
      if (!v.is_number() || v.as_number() != 1) return fail(error, "unsupported manifest 'version' (this build reads version 1)");
    }
    else if (k == "name") { if (!str(&m.name)) return false; has_name = true; }
    else if (k == "description") { if (!str(&m.description)) return false; }
    else if (k == "engine") { if (!str(&m.engine)) return false; has_engine = true; }
    else if (k == "main_scene") { if (!path(&m.main_scene)) return false; }
    else if (k == "editor_project") { if (!path(&m.editor_project)) return false; }
    else if (k == "script") { if (!path(&m.script)) return false; }
    else if (k == "thumbnail") { if (!path(&m.thumbnail)) return false; }
    else return fail(error, "unknown key '" + k + "'");
  }
  if (!has_format) return fail(error, "missing 'format'");
  if (!has_name || m.name.empty() || m.name.size() > 80) return fail(error, "'name' is required (1 to 80 characters)");
  for (char c : m.name) if (static_cast<unsigned char>(c) < 0x20) return fail(error, "'name' has control characters");
  int ver[3];
  if (!has_engine || !parse_version(m.engine, ver)) return fail(error, "'engine' must be a version like 0.0.1");
  if (out) *out = m;
  return true;
}

bool load_project_manifest(const std::string& path, ProjectManifest* out, std::string* error) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return fail(error, "cannot open " + path);
  std::ostringstream ss;
  ss << f.rdbuf();
  return parse_project_manifest(ss.str(), out, error);
}

std::string project_manifest_to_string(const ProjectManifest& m) {
  json::Value o = json::Value::object();
  o.set("format", json::Value(std::string("ignis-project")));
  o.set("version", json::Value(1.0));
  o.set("name", json::Value(m.name));
  if (!m.description.empty()) o.set("description", json::Value(m.description));
  o.set("engine", json::Value(m.engine));
  if (!m.main_scene.empty()) o.set("main_scene", json::Value(m.main_scene));
  if (!m.editor_project.empty()) o.set("editor_project", json::Value(m.editor_project));
  if (!m.script.empty()) o.set("script", json::Value(m.script));
  if (!m.thumbnail.empty()) o.set("thumbnail", json::Value(m.thumbnail));
  return o.dump(2);
}

}  // namespace ignis
