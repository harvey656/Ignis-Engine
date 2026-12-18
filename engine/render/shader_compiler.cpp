#include "render/shader_compiler.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif
#if defined(_WIN32) && !defined(_MSC_VER)   // MinGW's SAL lacks a few annotations dxcapi.h uses
#ifndef _Maybenull_
#define _Maybenull_
#endif
#endif
#include "dxcapi.h"
#if defined(__MINGW32__)   // MinGW's __uuidof needs each interface's GUID declared (MSVC reads __declspec(uuid))
__CRT_UUID_DECL(IDxcBlob, 0x8BA5FB08, 0x5195, 0x40e2, 0xAC, 0x58, 0x0D, 0x98, 0x9C, 0x3A, 0x01, 0x02)
__CRT_UUID_DECL(IDxcBlobUtf8, 0x3DA636C9, 0xBA71, 0x4024, 0xA3, 0x01, 0x30, 0xCB, 0xF1, 0x25, 0x30, 0x5B)
__CRT_UUID_DECL(IDxcIncludeHandler, 0x7f61fc7d, 0x950d, 0x467f, 0xb3, 0xe3, 0x3c, 0x02, 0xfb, 0x49, 0x18, 0x7c)
__CRT_UUID_DECL(IDxcUtils, 0x4605C4CB, 0x2019, 0x492A, 0xAD, 0xA4, 0x65, 0xF2, 0x0B, 0xB7, 0xD6, 0x7F)
__CRT_UUID_DECL(IDxcResult, 0x58346CDA, 0xDDE7, 0x4497, 0x94, 0x61, 0x6F, 0x87, 0xAF, 0x5E, 0x06, 0x59)
__CRT_UUID_DECL(IDxcCompiler3, 0x228B4687, 0x5A6A, 0x4730, 0x90, 0x0C, 0x97, 0x02, 0xB2, 0x20, 0x3F, 0x54)
#endif

namespace fs = std::filesystem;

namespace ignis {
namespace {

#ifdef _WIN32
constexpr const char* kLibName = "dxcompiler.dll";
#elif defined(__APPLE__)
constexpr const char* kLibName = "libdxcompiler.dylib";
#else
constexpr const char* kLibName = "libdxcompiler.so";
#endif

fs::path executable_dir() {
#ifdef _WIN32
  wchar_t buf[MAX_PATH * 4];
  const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof buf / sizeof *buf));
  if (n == 0) return {};
  return fs::path(std::wstring(buf, n)).parent_path();
#else
  std::error_code ec;
  const fs::path p = fs::read_symlink("/proc/self/exe", ec);
  return ec ? fs::path{} : p.parent_path();
#endif
}

void* open_library(const fs::path& p) {
#ifdef _WIN32
  // dxcompiler.dll finds dxil.dll in its own folder only if that folder is searched
  return reinterpret_cast<void*>(LoadLibraryExW(p.wstring().c_str(), nullptr, p.has_parent_path() ? LOAD_WITH_ALTERED_SEARCH_PATH : 0));
#else
  return dlopen(p.string().c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}
void* find_symbol(void* lib, const char* name) {
#ifdef _WIN32
  return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(lib), name));
#else
  return dlsym(lib, name);
#endif
}
void close_library(void* lib) {
#ifdef _WIN32
  FreeLibrary(reinterpret_cast<HMODULE>(lib));
#else
  dlclose(lib);
#endif
}

std::wstring widen(const std::string& s) {   // UTF-8 -> what DXC's LPCWSTR holds (UTF-16 on Windows, UTF-32 elsewhere)
#ifdef _WIN32
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
#else
  std::wstring w;
  w.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = c;
    size_t len = 1;
    if (c >= 0xF0 && i + 3 < s.size() + 0) { cp = c & 0x07u; len = 4; }
    else if (c >= 0xE0) { cp = c & 0x0Fu; len = 3; }
    else if (c >= 0xC0) { cp = c & 0x1Fu; len = 2; }
    for (size_t k = 1; k < len && i + k < s.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
    w.push_back(static_cast<wchar_t>(cp));
    i += len;
  }
  return w;
#endif
}
std::string narrow(const wchar_t* w) {
  if (!w) return {};
#ifdef _WIN32
  const int len = int(std::wcslen(w));
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, len, s.data(), n, nullptr, nullptr);
  return s;
#else
  std::string s;
  for (; *w; ++w) {
    const uint32_t cp = static_cast<uint32_t>(*w);
    if (cp < 0x80) s.push_back(char(cp));
    else if (cp < 0x800) { s.push_back(char(0xC0 | (cp >> 6))); s.push_back(char(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) { s.push_back(char(0xE0 | (cp >> 12))); s.push_back(char(0x80 | ((cp >> 6) & 0x3F))); s.push_back(char(0x80 | (cp & 0x3F))); }
    else { s.push_back(char(0xF0 | (cp >> 18))); s.push_back(char(0x80 | ((cp >> 12) & 0x3F))); s.push_back(char(0x80 | ((cp >> 6) & 0x3F))); s.push_back(char(0x80 | (cp & 0x3F))); }
  }
  return s;
#endif
}

// A minimal owning pointer for DXC's COM-style objects.
template <class T> struct Com {
  T* p = nullptr;
  Com() = default;
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
  ~Com() { if (p) p->Release(); }
  T* operator->() const { return p; }
  T** put() { if (p) { p->Release(); p = nullptr; } return &p; }
  explicit operator bool() const { return p != nullptr; }
};

// #include "x": the including file's folder (DXC passes the resolved candidate path), then the include dirs, which DXC tries itself
// through -I. Every file opened is recorded for hot reload.
class IncludeHandler final : public IDxcIncludeHandler {
 public:
  explicit IncludeHandler(IDxcUtils* utils) : utils_(utils) {}
  HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR filename, IDxcBlob** out) override {
    if (!out) return E_INVALIDARG;
    *out = nullptr;
    const fs::path p = fs::path(narrow(filename)).lexically_normal();
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return E_FAIL;
    std::ifstream f(p, std::ios::binary);
    if (!f) return E_FAIL;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    IDxcBlobEncoding* blob = nullptr;
    const HRESULT hr = utils_->CreateBlob(text.data(), UINT32(text.size()), DXC_CP_UTF8, &blob);
    if (FAILED(hr)) return hr;
    const std::string abs = fs::absolute(p, ec).lexically_normal().string();
    bool seen = false;
    for (const std::string& s : includes) seen = seen || s == abs;
    if (!seen) includes.push_back(abs);
    *out = blob;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (!out) return E_POINTER;
    if (riid == __uuidof(IDxcIncludeHandler) || riid == __uuidof(IUnknown)) { *out = static_cast<IDxcIncludeHandler*>(this); AddRef(); return S_OK; }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { return --refs_; }   // lives on compile()'s stack
  std::vector<std::string> includes;

 private:
  IDxcUtils* utils_;
  std::atomic<ULONG> refs_{1};
};

}  // namespace

std::string shader_profile(ShaderStage stage, const std::string& shader_model) {
  const char* p = stage == ShaderStage::Vertex ? "vs_" : stage == ShaderStage::Compute ? "cs_" : "ps_";
  return p + shader_model;
}

std::filesystem::path executable_directory() { return executable_dir(); }

std::vector<std::string> dxc_arguments(const ShaderDesc& d) {
  std::vector<std::string> a;
  if (!d.path.empty()) a.push_back(d.path);   // the source's name: errors and #include "x" relative to it
  a.insert(a.end(), {"-E", d.entry, "-T", shader_profile(d.stage, d.shader_model), "-HV", "2021"});
  if (d.target == ShaderTarget::Spirv) {
    a.insert(a.end(), {"-spirv", "-fspv-target-env=vulkan1.3", "-fspv-preserve-interface"});
    a.push_back("-D");
    a.push_back("IGNIS_SPIRV=1");
  } else {
    a.push_back("-D");
    a.push_back("IGNIS_DXIL=1");
  }
  if (!d.path.empty()) {
    const fs::path dir = fs::path(d.path).parent_path();
    if (!dir.empty()) { a.push_back("-I"); a.push_back(dir.string()); }
  }
  for (const std::string& inc : d.include_dirs) { a.push_back("-I"); a.push_back(inc); }
  for (const auto& [k, v] : d.defines) { a.push_back("-D"); a.push_back(v.empty() ? k : k + "=" + v); }
  if (d.debug) { a.push_back("-Zi"); a.push_back("-Od"); if (d.target == ShaderTarget::Dxil) a.push_back("-Qembed_debug"); }
  else { a.push_back("-O3"); if (d.target == ShaderTarget::Dxil) { a.push_back("-Qstrip_debug"); a.push_back("-Qstrip_reflect"); } }
  a.insert(a.end(), d.extra_args.begin(), d.extra_args.end());
  return a;
}

ShaderCompiler& ShaderCompiler::get() {
  static ShaderCompiler c;
  return c;
}

ShaderCompiler::ShaderCompiler() {
  std::vector<fs::path> tries;
  if (const char* env = std::getenv("IGNIS_DXC"); env && *env) {
    std::error_code ec;
    const fs::path p(env);
    tries.push_back(fs::is_directory(p, ec) ? p / kLibName : p);
  }
  if (const fs::path dir = executable_dir(); !dir.empty()) tries.push_back(dir / kLibName);
  tries.push_back(kLibName);   // the system's search path
  std::string why;
  for (const fs::path& p : tries) {
    if (p.has_parent_path()) { std::error_code ec; if (!fs::exists(p, ec)) continue; }
    lib_ = open_library(p);
    if (!lib_) {
#ifndef _WIN32
      if (const char* e = dlerror()) why = e;
#endif
      continue;
    }
    create_ = find_symbol(lib_, "DxcCreateInstance");
    if (create_) { library_ = p.string(); return; }
    close_library(lib_);
    lib_ = nullptr;
    why = p.string() + " has no DxcCreateInstance";
  }
  error_ = std::string("the DirectX Shader Compiler (") + kLibName + ") was not found next to the executable or on the library path" +
           " (set IGNIS_DXC to its file or folder)" + (why.empty() ? "" : ": " + why);
}

ShaderCompiler::~ShaderCompiler() {
  // DXC is left loaded: shaders compiled by it may still be referenced while static objects are destroyed, and unloading a
  // library with live threads (DXC keeps none, but its runtime may) is not worth the risk at exit.
}

ShaderResult ShaderCompiler::compile(const ShaderDesc& desc) const {
  ShaderResult r;
  if (!create_) { r.log = error_; return r; }
  auto create = reinterpret_cast<DxcCreateInstanceProc>(create_);
  Com<IDxcUtils> utils;
  Com<IDxcCompiler3> compiler;
  if (FAILED(create(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(utils.put()))) ||
      FAILED(create(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void**>(compiler.put())))) {
    r.log = "DXC: could not create the compiler";
    return r;
  }
  const std::vector<std::string> args = dxc_arguments(desc);
  std::vector<std::wstring> wargs;
  wargs.reserve(args.size());
  for (const std::string& s : args) wargs.push_back(widen(s));
  std::vector<LPCWSTR> argv;
  argv.reserve(wargs.size());
  for (const std::wstring& w : wargs) argv.push_back(w.c_str());

  DxcBuffer src{desc.source.data(), desc.source.size(), DXC_CP_UTF8};
  IncludeHandler includes(utils.p);
  Com<IDxcResult> res;
  if (FAILED(compiler->Compile(&src, argv.data(), UINT32(argv.size()), &includes, __uuidof(IDxcResult), reinterpret_cast<void**>(res.put()))) || !res) {
    r.log = "DXC: compile call failed";
    return r;
  }
  Com<IDxcBlobUtf8> errors;
  if (SUCCEEDED(res->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8), reinterpret_cast<void**>(errors.put()), nullptr)) && errors && errors->GetStringLength())
    r.log.assign(errors->GetStringPointer(), errors->GetStringLength());
  HRESULT status = E_FAIL;
  res->GetStatus(&status);
  Com<IDxcBlob> obj;
  if (SUCCEEDED(status) && SUCCEEDED(res->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void**>(obj.put()), nullptr)) && obj && obj->GetBufferSize()) {
    const auto* b = static_cast<const uint8_t*>(obj->GetBufferPointer());
    r.code.assign(b, b + obj->GetBufferSize());
    r.ok = true;
  } else if (r.log.empty()) {
    r.log = "DXC: compilation failed";
  }
  r.includes = std::move(includes.includes);
  return r;
}

}  // namespace ignis
