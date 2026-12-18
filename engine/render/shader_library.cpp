#include "render/shader_library.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

namespace ignis {
namespace {

constexpr uint64_t kFnvBasis = 1469598103934665603ull, kFnvPrime = 1099511628211ull;
uint64_t fnv(const void* data, size_t n, uint64_t h = kFnvBasis) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * kFnvPrime;
  return h;
}
uint64_t fnv(const std::string& s, uint64_t h = kFnvBasis) { return fnv(s.data(), s.size(), fnv("\0", 1, h)); }

bool read_file(const fs::path& p, std::string& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

// Changes when any of the files changes, appears or disappears.
uint64_t stamp_of(const std::vector<fs::path>& files) {
  uint64_t h = kFnvBasis;
  for (const fs::path& p : files) {
    h = fnv(p.string(), h);
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    const int64_t tv = ec ? -1 : int64_t(t.time_since_epoch().count());
    const uint64_t sz = ec ? 0 : uint64_t(fs::file_size(p, ec));
    h = fnv(&tv, sizeof tv, h);
    h = fnv(&sz, sizeof sz, h);
  }
  return h;
}

std::vector<fs::path> headers_in(const fs::path& dir) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec))
    if (e.path().extension() == ".hlsli") out.push_back(e.path());
  std::sort(out.begin(), out.end());
  return out;
}

ShaderStage stage_of(const std::string& file_stage) {
  const size_t dot = file_stage.rfind('.');
  const std::string ext = dot == std::string::npos ? std::string() : file_stage.substr(dot + 1);
  if (ext == "vert") return ShaderStage::Vertex;
  if (ext == "comp") return ShaderStage::Compute;
  return ShaderStage::Pixel;
}

template <class T> void put(std::string& s, const T& v) { s.append(reinterpret_cast<const char*>(&v), sizeof v); }
template <class T> bool get(const std::string& s, size_t& at, T& v) {
  if (at + sizeof v > s.size()) return false;
  std::memcpy(&v, s.data() + at, sizeof v);
  at += sizeof v;
  return true;
}

}  // namespace

ShaderDesc engine_shader_desc(ShaderTarget target, const std::string& file_stage, const std::string& define) {
  ShaderDesc d;
  d.target = target;
  d.stage = stage_of(file_stage);
  d.shader_model = target == ShaderTarget::Spirv ? "6_6" : "6_0";
  if (!define.empty()) d.defines.push_back({define, ""});
  return d;
}

// ---- ShaderCache ----------------------------------------------------------------------------------------------------------------

ShaderResult ShaderCache::compile(const ShaderDesc& desc, bool* hit) {
  if (hit) *hit = false;
  fs::path file;
  if (!dir_.empty()) {
    uint64_t key = fnv(desc.source);
    for (const std::string& a : dxc_arguments(desc)) key = fnv(a, key);
    char name[32];
    std::snprintf(name, sizeof name, "%016llx.bin", static_cast<unsigned long long>(key));
    file = dir_ / name;
    // entry: "IGSC" u32 version | u32 includes, each u32 length + path + u64 content hash | u64 code size + code
    std::string blob;
    if (read_file(file, blob) && blob.size() > 8 && blob.compare(0, 4, "IGSC") == 0) {
      size_t at = 4;
      uint32_t ver = 0, n = 0;
      bool good = get(blob, at, ver) && ver == 1 && get(blob, at, n);
      std::vector<std::string> incs;
      for (uint32_t i = 0; good && i < n; ++i) {
        uint32_t len = 0;
        uint64_t h = 0;
        good = get(blob, at, len) && at + len <= blob.size();
        if (!good) break;
        std::string path = blob.substr(at, len);
        at += len;
        good = get(blob, at, h);
        std::string text;
        good = good && read_file(path, text) && fnv(text) == h;
        incs.push_back(std::move(path));
      }
      uint64_t size = 0;
      good = good && get(blob, at, size) && at + size == blob.size();
      if (good) {
        ShaderResult r;
        r.ok = true;
        r.code.assign(blob.begin() + std::ptrdiff_t(at), blob.end());
        r.includes = std::move(incs);
        ++hits_;
        if (hit) *hit = true;
        return r;
      }
    }
  }
  ShaderResult r = ShaderCompiler::get().compile(desc);
  ++misses_;
  if (r.ok && !file.empty()) {
    std::string blob = "IGSC";
    put(blob, uint32_t(1));
    put(blob, uint32_t(r.includes.size()));
    for (const std::string& inc : r.includes) {
      std::string text;
      read_file(inc, text);
      put(blob, uint32_t(inc.size()));
      blob += inc;
      put(blob, fnv(text));
    }
    put(blob, uint64_t(r.code.size()));
    blob.append(reinterpret_cast<const char*>(r.code.data()), r.code.size());
    std::error_code ec;
    fs::create_directories(dir_, ec);
    const fs::path tmp = file.string() + ".tmp";
    {
      std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
      f.write(blob.data(), std::streamsize(blob.size()));
    }
    fs::rename(tmp, file, ec);   // a failed cache write only costs a compile next time
    if (ec) fs::remove(tmp, ec);
  }
  return r;
}

// ---- ShaderLibrary --------------------------------------------------------------------------------------------------------------

ShaderLibrary::ShaderLibrary(ShaderTarget target, std::span<const BuiltinShader> builtins) : target_(target) {
  entries_.reserve(builtins.size());
  for (const BuiltinShader& b : builtins) {
    index_[b.name] = entries_.size();
    entries_.push_back(Entry{b, {}, {}, {}, {}, 0, {}, {}});
  }
}

ShaderCode ShaderLibrary::get(const std::string& name) const {
  auto it = index_.find(name);
  if (it == index_.end()) throw std::out_of_range("no shader named " + name);
  const Entry& e = entries_[it->second];
  if (!e.code.empty()) return {e.code.data(), e.code.size()};
  return {e.builtin.data, e.builtin.size};
}

std::string ShaderLibrary::origin(const std::string& name) const {
  auto it = index_.find(name);
  if (it == index_.end()) return {};
  const Entry& e = entries_[it->second];
  return e.code.empty() ? std::string("built-in") : e.source.string();
}

std::vector<std::string> ShaderLibrary::names() const {
  std::vector<std::string> out;
  for (const Entry& e : entries_) out.push_back(e.builtin.name);
  return out;
}

void ShaderLibrary::set_source_dirs(std::vector<fs::path> dirs) {
  dirs_.clear();
  for (fs::path& d : dirs) {
    std::error_code ec;
    if (d.empty()) continue;
    fs::path a = fs::weakly_canonical(d, ec);
    dirs_.push_back(ec ? d : a);
  }
}

fs::path ShaderLibrary::find_source(const std::string& file) const {
  for (const fs::path& d : dirs_) {
    std::error_code ec;
    const fs::path p = d / file;
    if (fs::is_regular_file(p, ec)) return p;
  }
  return {};
}

ShaderLibrary::Refresh ShaderLibrary::refresh(bool force) {
  Refresh out;
  std::vector<size_t> changed;
  const bool first = first_refresh_;
  first_refresh_ = false;
  std::vector<std::string> inc_dirs;
  for (const fs::path& d : dirs_) inc_dirs.push_back(d.string());
  for (size_t i = 0; i < entries_.size(); ++i) {
    Entry& e = entries_[i];
    const std::string file = std::string(e.builtin.file) + ".hlsl";
    const fs::path src = find_source(file);
    if (src.empty()) {   // no source (any more): the built-in
      if (!e.code.empty()) {
        e.prev_code = std::move(e.code);
        e.prev_source = e.source;
        e.code.clear();
        ++out.reverted;
        changed.push_back(i);
      }
      e.source.clear();
      e.seen.clear();
      e.deps.clear();
      e.stamp = 0;
      continue;
    }
    const bool same_source = src == e.seen && !e.deps.empty();
    std::vector<fs::path> deps = same_source ? e.deps : std::vector<fs::path>{src};
    if (!same_source) {   // includes not known yet: every header in the shader's folder
      std::vector<fs::path> h = headers_in(src.parent_path());
      deps.insert(deps.end(), h.begin(), h.end());
    }
    const uint64_t st = stamp_of(deps);
    if (!force && same_source && st == e.stamp) continue;
    if (first && !force && !dirs_.empty() && src.parent_path() == dirs_.back()) {   // the engine's own source: assume it is what was built
      e.seen = src;
      e.deps = std::move(deps);
      e.stamp = st;
      continue;
    }
    std::string text;
    if (!read_file(src, text)) continue;   // being written: next time
    ShaderDesc d = engine_shader_desc(target_, e.builtin.file, e.builtin.define);
    d.source = std::move(text);
    d.path = src.string();
    d.include_dirs = inc_dirs;
    ShaderResult r = cache_.compile(d);
    e.seen = src;
    if (!r.ok) {
      ++out.failed;
      out.log += std::string(e.builtin.name) + " (" + src.string() + "):\n" + r.log + "\n";
      e.deps = std::move(deps);
      e.stamp = st;
      continue;
    }
    if (!r.log.empty()) out.log += std::string(e.builtin.name) + ": " + r.log + "\n";
    std::vector<fs::path> nd{src};
    for (const std::string& inc : r.includes) nd.push_back(fs::path(inc).lexically_normal());
    e.deps = std::move(nd);
    e.stamp = stamp_of(e.deps);
    const bool differs = e.code.empty() ? !(r.code.size() == e.builtin.size && std::memcmp(r.code.data(), e.builtin.data, e.builtin.size) == 0)
                                        : r.code != e.code;
    if (!differs) continue;
    e.prev_code = std::move(e.code);
    e.prev_source = e.source;
    e.code = std::move(r.code);
    e.source = src;
    ++out.compiled;
    changed.push_back(i);
  }
  if (!changed.empty()) {
    last_changed_ = std::move(changed);
    ++generation_;
  }
  return out;
}

ShaderResult ShaderLibrary::compile_graph(const matgraph::Compiled& graph, const std::string& pass) {
  ShaderResult r;
  std::vector<fs::path> dirs = dirs_;
  if (dirs.empty())
    if (fs::path e = engine_shader_dir(); !e.empty()) dirs.push_back(e);
  if (dirs.empty()) { r.log = "the engine's shader sources (shaders/) were not found, so material graphs cannot be compiled"; return r; }
  if (!graph.ok) { r.log = "the material graph has errors"; return r; }
  ShaderDesc d = engine_shader_desc(target_, pass, "");
  d.source = matgraph::pass_shader_source(graph, pass + ".hlsl");
  d.path = (dirs.back() / ("material_graph_" + pass + ".hlsl")).string();   // only names it in messages
  for (const fs::path& p : dirs) d.include_dirs.push_back(p.string());
  return cache_.compile(d);
}

void ShaderLibrary::revert_last() {
  if (last_changed_.empty()) return;
  for (size_t i : last_changed_) {
    Entry& e = entries_[i];
    std::swap(e.code, e.prev_code);
    std::swap(e.source, e.prev_source);
    e.prev_code.clear();
    e.prev_source.clear();
  }
  last_changed_.clear();
  ++generation_;
}

fs::path engine_shader_dir() {
  std::vector<fs::path> tries;
  if (const char* env = std::getenv("IGNIS_SHADER_DIR"); env && *env) tries.emplace_back(env);
  if (const fs::path exe = executable_directory(); !exe.empty()) {
    tries.push_back(exe / "shaders");
    tries.push_back(exe.parent_path() / "shaders");   // build/<config>/ on multi-config generators
  }
#ifdef IGNIS_SOURCE_SHADER_DIR
  tries.emplace_back(IGNIS_SOURCE_SHADER_DIR);
#endif
  for (const fs::path& t : tries) {
    std::error_code ec;
    if (fs::is_regular_file(t / "ignis.hlsli", ec)) return fs::weakly_canonical(t, ec);
  }
  return {};
}

}  // namespace ignis
