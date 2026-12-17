// Content browser thumbnails (docs/EDITOR.md#content-browser). Images are decoded and scaled on the CPU; models (.gltf / .glb), prefabs and
// scenes (.ignis) are loaded into a document of their own and rendered by the host (both backends) with a second scene renderer, one per
// frame. Every result is kept in memory as an ImGui texture and on disk as a PNG in the thumbnail folder (next to the settings file), named by
// a hash of the file's path, size and modification time, so an edited file gets a new picture and the old one is simply never read again.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include <imgui_internal.h>

#include "asset/import_settings.h"
#include "asset/image.h"
#include "asset/image_formats.h"
#include "editor_ui.h"
#include "png_write.h"
#include "scene/transform.h"

namespace ignis::editor {
namespace fs = std::filesystem;

namespace {
constexpr size_t kMaxThumbTextures = 400;   // GPU textures (64 KiB each); beyond this tiles keep their icons
constexpr const char* kThumbVersion = "2";   // bump when the look of thumbnails changes

enum class ThumbKind { None, Image, Model };
ThumbKind thumb_kind(const std::string& path) {
  std::string ext = fs::path(path).extension().string();
  for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
  if (is_image_file(path) && ext != ".hdr" && ext != ".exr") return ThumbKind::Image;   // float images: decode_image() clamps them, which shows little of a sky
  if (ext == ".gltf" || ext == ".glb" || ext == ".fbx" || ext == ".obj" || ext == ".prefab" || ext == ".ignis") return ThumbKind::Model;
  return ThumbKind::None;
}

bool read_file(const std::string& path, std::vector<uint8_t>* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

// Fits `src` into a size x size square (box filter, aspect kept, transparent borders).
std::vector<uint8_t> fit_square(const DecodedImage& src, uint32_t size) {
  std::vector<uint8_t> out(size_t(size) * size * 4, 0);
  if (!src.width || !src.height) return out;
  const float s = std::min(float(size) / float(src.width), float(size) / float(src.height));
  const uint32_t w = std::max(1u, uint32_t(std::lround(float(src.width) * s))), h = std::max(1u, uint32_t(std::lround(float(src.height) * s)));
  const uint32_t ox = (size - w) / 2, oy = (size - h) / 2;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t x0 = x * src.width / w, x1 = std::max(x0 + 1, (x + 1) * src.width / w);
      const uint32_t y0 = y * src.height / h, y1 = std::max(y0 + 1, (y + 1) * src.height / h);
      uint32_t acc[4] = {0, 0, 0, 0}, n = 0;
      for (uint32_t sy = y0; sy < y1 && sy < src.height; ++sy)
        for (uint32_t sx = x0; sx < x1 && sx < src.width; ++sx, ++n)
          for (int c = 0; c < 4; ++c) acc[c] += src.rgba[(size_t(sy) * src.width + sx) * 4 + c];
      uint8_t* d = &out[(size_t(y + oy) * size + x + ox) * 4];
      for (int c = 0; c < 4; ++c) d[c] = uint8_t(n ? acc[c] / n : 0);
    }
  return out;
}

uint64_t fnv1a(const std::string& s) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
  return h;
}

// Frames every mesh of a document from above and to the side.
bool frame_document(Document& doc, ViewSpec* v) {
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  bool any = false;
  doc.world.each<MeshRenderer, WorldMatrix>([&](Entity, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= doc.assets.meshes.size()) return;
    for (const SubMesh& sm : doc.assets.meshes[mr.mesh].submeshes)
      for (int k = 0; k < 8; ++k) {
        const float p[3] = {(k & 1) ? sm.bmax[0] : sm.bmin[0], (k & 2) ? sm.bmax[1] : sm.bmin[1], (k & 4) ? sm.bmax[2] : sm.bmin[2]};
        float w[3];
        for (int r = 0; r < 3; ++r) w[r] = wm.m.at(r, 0) * p[0] + wm.m.at(r, 1) * p[1] + wm.m.at(r, 2) * p[2] + wm.m.at(r, 3);
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], w[a]); hi[a] = std::max(hi[a], w[a]); }
        any = true;
      }
  });
  if (!any) return false;
  const float c[3] = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f};
  const float dx = hi[0] - lo[0], dy = hi[1] - lo[1], dz = hi[2] - lo[2];
  const float r = std::max(0.5f * std::sqrt(dx * dx + dy * dy + dz * dz), 0.05f);
  const float fov = 35.f * 3.14159265f / 180.f;
  const float dist = r / std::sin(fov * 0.5f) * 0.85f;   // the bounding sphere is loose: a little tighter fills the tile
  float dir[3] = {0.62f, 0.48f, 0.62f};
  const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
  FlyCamera cam;
  for (int i = 0; i < 3; ++i) cam.position[i] = c[i] + dir[i] / dl * dist;
  cam.look_at(c);
  v->view = affine_inverse(compose(cam.transform()));
  v->proj = perspective(fov, 1.f, std::max(0.01f, dist - r * 1.5f), dist + r * 1.5f);
  for (int i = 0; i < 3; ++i) v->position[i] = cam.position[i];
  return true;
}
}  // namespace

std::string EditorUi::thumb_cache_path(const std::string& path) const {
  std::string dir = thumb_dir_;
  if (!thumb_dir_set_) dir = settings_path_.empty() ? std::string() : (fs::path(settings_path_).parent_path() / "thumbnails").string();
  if (dir.empty()) return {};
  std::error_code ec;
  const fs::path abs = fs::absolute(fs::path(path), ec);
  const auto size = fs::file_size(path, ec);
  if (ec) return {};
  const auto mtime = fs::last_write_time(path, ec).time_since_epoch().count();
  if (ec) return {};
  std::error_code ec2;   // a model's import settings change its picture too
  const auto side = fs::last_write_time(import_settings_path(path), ec2).time_since_epoch().count();
  char name[40];
  std::snprintf(name, sizeof name, "%016llx.png",
                (unsigned long long)fnv1a(abs.generic_string() + "|" + std::to_string(size) + "|" + std::to_string(mtime) + "|" + (ec2 ? std::string() : std::to_string(side)) + "|" +
                                          kThumbVersion));
  return (fs::path(dir) / name).string();
}

bool EditorUi::thumb_make_texture(Thumb& t, const uint8_t* rgba, uint32_t w, uint32_t h) {
  if (thumb_textures_ >= kMaxThumbTextures) { t.state = 2; return false; }
  static uint8_t to_linear[256];
  static bool lut = false;
  if (!lut) {   // the ImGui backends sample UNORM textures: on an sRGB target the pixels must be linear already
    for (int i = 0; i < 256; ++i) {
      const float c = float(i) / 255.f;
      to_linear[i] = uint8_t(std::lround(255.f * (c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f))));
    }
    lut = true;
  }
  auto* tex = new ImTextureData();
  tex->Create(ImTextureFormat_RGBA32, int(w), int(h));
  tex->UseColors = true;
  auto* px = static_cast<uint8_t*>(tex->GetPixels());
  for (size_t i = 0; i < size_t(w) * h; ++i)
    for (int c = 0; c < 4; ++c) px[i * 4 + c] = (c < 3 && srgb_target_) ? to_linear[rgba[i * 4 + c]] : rgba[i * 4 + c];
  ImGui::RegisterUserTexture(tex);
  t.tex = tex;
  t.state = 1;
  ++thumb_textures_;
  return true;
}

bool EditorUi::thumbnail(const std::string& path, ImTextureRef* out) {
  auto [it, inserted] = thumbs_.try_emplace(path);
  if (inserted) {
    if (thumb_kind(path) == ThumbKind::None) it->second.state = 2;
    else thumb_queue_.push_back(path);
  }
  if (it->second.state != 1) return false;
  *out = it->second.tex->GetTexRef();
  return true;
}

void EditorUi::thumb_update() {
  // a few CPU items per frame (cache hits, images); at most one model is handed to the host at a time
  for (int budget = 3; budget > 0 && !thumb_queue_.empty();) {
    const std::string path = thumb_queue_.front();
    auto it = thumbs_.find(path);
    if (it == thumbs_.end() || it->second.state != 0) { thumb_queue_.pop_front(); continue; }
    Thumb& t = it->second;
    const std::string cached = thumb_cache_path(path);
    std::vector<uint8_t> bytes;
    if (!cached.empty() && read_file(cached, &bytes)) {
      thumb_queue_.pop_front();
      --budget;
      try {
        const DecodedImage img = decode_image(bytes.data(), bytes.size());
        if (img.width == kThumbSize && img.height == kThumbSize && thumb_make_texture(t, img.rgba.data(), img.width, img.height)) { ++thumb_from_cache_; continue; }
      } catch (const std::exception&) {
      }
      std::error_code ec;
      fs::remove(cached, ec);   // unreadable: make it again
      thumb_queue_.push_back(path);
      continue;
    }
    if (thumb_kind(path) == ThumbKind::Image) {
      thumb_queue_.pop_front();
      --budget;
      try {
        if (!read_file(path, &bytes)) throw std::runtime_error("unreadable");
        const DecodedImage img = decode_image(bytes.data(), bytes.size());
        const std::vector<uint8_t> px = fit_square(img, kThumbSize);
        if (thumb_make_texture(t, px.data(), kThumbSize, kThumbSize)) {
          if (!cached.empty()) {
            std::error_code ec;
            fs::create_directories(fs::path(cached).parent_path(), ec);
            write_png_rgba(cached, px.data(), kThumbSize, kThumbSize);
          }
        }
      } catch (const std::exception&) {
        t.state = 2;
      }
      continue;
    }
    // a model: needs the GPU
    if (thumb_job_) break;   // the host has not rendered the previous one yet
    thumb_queue_.pop_front();
    --budget;
    auto job = std::make_unique<ThumbJob>();
    job->id = thumb_next_id_++;
    job->path = path;
    job->doc = std::make_unique<Document>();
    std::string err;
    std::string ext = fs::path(path).extension().string();
    for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
    bool ok = false;
    try {
      if (ext == ".ignis") ok = job->doc->load_project(path, &err);
      else if (ext == ".prefab") ok = job->doc->instantiate_prefab(path, 0, nullptr, &err) != 0;
      else ok = job->doc->import_gltf(path, 0, &err) != 0;
    } catch (const std::exception& e) {
      err = e.what();
      ok = false;
    }
    if (ok) {
      job->doc->update();
      bool framed = false;
      if (ext == ".ignis") {   // a scene: through its own camera when it has one
        Entity cam{};
        job->doc->world.each<Camera>([&](Entity e, Camera&) { if (!cam.valid()) cam = e; });
        framed = cam.valid() && view_from_camera(job->doc->world, cam, 1.f, &job->view);
        job->env = job->doc->environment;
        job->env.draw_background = true;
      }
      if (!framed) framed = frame_document(*job->doc, &job->view);
      ok = framed;
    }
    if (!ok) {
      t.state = 2;
      log("thumbnail: " + fs::path(path).filename().string() + ": " + (err.empty() ? std::string("nothing to draw") : err));
      continue;
    }
    thumb_job_ = std::move(job);
  }
}

void EditorUi::thumbnail_rendered(const uint8_t* rgba, uint32_t w, uint32_t h, size_t row_pitch) {
  if (!thumb_job_) return;
  std::vector<uint8_t> px(size_t(w) * h * 4);
  for (uint32_t y = 0; y < h; ++y) std::memcpy(&px[size_t(y) * w * 4], rgba + size_t(y) * row_pitch, size_t(w) * 4);
  auto it = thumbs_.find(thumb_job_->path);
  if (it != thumbs_.end() && it->second.state == 0 && thumb_make_texture(it->second, px.data(), w, h)) {
    ++thumb_rendered_;
    const std::string cached = thumb_cache_path(thumb_job_->path);
    if (!cached.empty()) {
      std::error_code ec;
      fs::create_directories(fs::path(cached).parent_path(), ec);
      write_png_rgba(cached, px.data(), w, h);
    }
  }
  thumb_retired_ = std::move(thumb_job_);   // the host's renderer may still point at its assets until the next job replaces them
}

void EditorUi::thumbnail_failed() {
  if (!thumb_job_) return;
  if (auto it = thumbs_.find(thumb_job_->path); it != thumbs_.end()) it->second.state = 2;
  thumb_retired_ = std::move(thumb_job_);
}

std::string EditorUi::thumbnail_report() const {
  size_t ready = 0, none = 0;
  for (const auto& [p, t] : thumbs_) {
    if (t.state == 1) ++ready;
    else if (t.state == 2) ++none;
  }
  char buf[128];
  std::snprintf(buf, sizeof buf, "thumbnails: %zu ready (%zu rendered, %zu from the cache), %zu without, %zu queued", ready, thumb_rendered_, thumb_from_cache_, none,
                thumbs_.size() - ready - none);
  return buf;
}

void EditorUi::release_thumbnails() {
  for (auto& [p, t] : thumbs_)
    if (t.tex) {
      if (ImGui::GetCurrentContext()) ImGui::UnregisterUserTexture(t.tex);
      delete t.tex;
      t.tex = nullptr;
    }
  thumbs_.clear();
  thumb_textures_ = 0;
}

}  // namespace ignis::editor
