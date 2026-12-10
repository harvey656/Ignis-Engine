#include "terrain/height_tiles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>

#include "terrain/heightfield.h"

namespace ignis::terrain {
namespace {

constexpr uint32_t kMagic = 0x4C544849;  // "IHTL"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxSamples = 1u << 16;

template <class T>
void put(std::vector<uint8_t>* out, T v) {
  const size_t o = out->size();
  out->resize(o + sizeof(T));
  std::memcpy(out->data() + o, &v, sizeof(T));
}
template <class T>
bool get(const std::vector<uint8_t>& in, size_t* pos, T* v) {
  if (*pos + sizeof(T) > in.size()) return false;
  std::memcpy(v, in.data() + *pos, sizeof(T));
  *pos += sizeof(T);
  return true;
}
uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

struct Layout {
  uint32_t tiles_x, tiles_z, coarse_w, coarse_h;
};
Layout layout_of(uint32_t width, uint32_t height, uint32_t tile, uint32_t step) {
  return {ceil_div(width - 1, tile), ceil_div(height - 1, tile), ceil_div(width - 1, step) + 1, ceil_div(height - 1, step) + 1};
}
constexpr size_t kHeaderBytes = 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4;
constexpr size_t kEntryBytes = 8 + 4 + 4 + 4;

}  // namespace

bool write_height_tiles(const Heightfield& hf, const std::string& path, uint32_t tile_cells, uint32_t coarse_step, std::string* err) {
  if (!hf.valid()) { if (err) *err = "no heights"; return false; }
  if (tile_cells < 2 || coarse_step < 1 || hf.width() > kMaxSamples || hf.height() > kMaxSamples) { if (err) *err = "bad tile size / coarse step / grid size"; return false; }
  float lo = 0.f, hi = 0.f;
  hf.range(0, 0, hf.width() - 1, hf.height() - 1, &lo, &hi);
  const float scale = std::max(hi - lo, 1e-3f);
  const Layout L = layout_of(hf.width(), hf.height(), tile_cells, coarse_step);

  std::vector<uint8_t> head;
  put<uint32_t>(&head, kMagic); put<uint32_t>(&head, kVersion);
  put<uint32_t>(&head, hf.width()); put<uint32_t>(&head, hf.height());
  put<float>(&head, hf.cell());
  put<uint32_t>(&head, tile_cells); put<uint32_t>(&head, coarse_step);
  put<float>(&head, lo); put<float>(&head, scale);
  put<uint32_t>(&head, L.tiles_x); put<uint32_t>(&head, L.tiles_z);

  std::vector<uint8_t> coarse;
  for (uint32_t kj = 0; kj < L.coarse_h; ++kj)
    for (uint32_t ki = 0; ki < L.coarse_w; ++ki) put<float>(&coarse, hf.at(std::min(ki * coarse_step, hf.width() - 1), std::min(kj * coarse_step, hf.height() - 1)));

  const size_t table_off = head.size() + coarse.size();
  const size_t payload_off = table_off + size_t(L.tiles_x) * L.tiles_z * kEntryBytes;
  std::vector<uint8_t> table, payload;
  for (uint32_t tz = 0; tz < L.tiles_z; ++tz)
    for (uint32_t tx = 0; tx < L.tiles_x; ++tx) {
      const uint32_t i0 = tx * tile_cells, j0 = tz * tile_cells;
      const uint32_t i1 = std::min(i0 + tile_cells, hf.width() - 1), j1 = std::min(j0 + tile_cells, hf.height() - 1);
      float tlo = 0.f, thi = 0.f;
      hf.range(i0, j0, i1, j1, &tlo, &thi);
      const size_t start = payload.size();
      for (uint32_t j = j0; j <= j1; ++j)
        for (uint32_t i = i0; i <= i1; ++i) put<uint16_t>(&payload, uint16_t(std::lround(std::clamp((hf.at(i, j) - lo) / scale, 0.f, 1.f) * 65535.f)));
      put<uint64_t>(&table, payload_off + start);
      put<uint32_t>(&table, uint32_t(payload.size() - start));
      put<float>(&table, tlo); put<float>(&table, thi);
    }

  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) { if (err) *err = "cannot write " + tmp; return false; }
    f.write(reinterpret_cast<const char*>(head.data()), std::streamsize(head.size()));
    f.write(reinterpret_cast<const char*>(coarse.data()), std::streamsize(coarse.size()));
    f.write(reinterpret_cast<const char*>(table.data()), std::streamsize(table.size()));
    f.write(reinterpret_cast<const char*>(payload.data()), std::streamsize(payload.size()));
    if (!f) { if (err) *err = "write failed: " + tmp; return false; }
  }
  std::remove(path.c_str());
  if (std::rename(tmp.c_str(), path.c_str()) != 0) { if (err) *err = "cannot rename onto " + path; return false; }
  return true;
}

std::shared_ptr<HeightPager> HeightPager::open(const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) { if (err) *err = "cannot open " + path; return nullptr; }
  const uint64_t file_size = uint64_t(f.tellg());
  f.seekg(0);
  std::vector<uint8_t> head(std::min<uint64_t>(file_size, kHeaderBytes));
  f.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()));
  size_t pos = 0;
  uint32_t magic = 0, version = 0;
  std::shared_ptr<HeightPager> p(new HeightPager());
  HeightTileInfo& I = p->info_;
  bool ok = get(head, &pos, &magic) && get(head, &pos, &version) && get(head, &pos, &I.width) && get(head, &pos, &I.height) && get(head, &pos, &I.cell) &&
            get(head, &pos, &I.tile_cells) && get(head, &pos, &I.coarse_step) && get(head, &pos, &I.base) && get(head, &pos, &I.scale) && get(head, &pos, &I.tiles_x) &&
            get(head, &pos, &I.tiles_z);
  if (!ok || magic != kMagic || version != kVersion) { if (err) *err = "not an IHTL v1 file: " + path; return nullptr; }
  if (I.width < 2 || I.height < 2 || I.width > kMaxSamples || I.height > kMaxSamples || !(I.cell > 0.f) || !std::isfinite(I.cell) || I.tile_cells < 2 || I.coarse_step < 1 ||
      !std::isfinite(I.base) || !std::isfinite(I.scale)) {
    if (err) *err = "bad header: " + path;
    return nullptr;
  }
  const Layout L = layout_of(I.width, I.height, I.tile_cells, I.coarse_step);
  if (L.tiles_x != I.tiles_x || L.tiles_z != I.tiles_z) { if (err) *err = "tile counts do not match the grid: " + path; return nullptr; }
  I.coarse_w = L.coarse_w; I.coarse_h = L.coarse_h;
  const uint64_t coarse_bytes = uint64_t(L.coarse_w) * L.coarse_h * 4, table_bytes = uint64_t(L.tiles_x) * L.tiles_z * kEntryBytes;
  if (kHeaderBytes + coarse_bytes + table_bytes > file_size) { if (err) *err = "truncated file: " + path; return nullptr; }
  p->coarse_.resize(size_t(L.coarse_w) * L.coarse_h);
  f.seekg(std::streamoff(kHeaderBytes));
  f.read(reinterpret_cast<char*>(p->coarse_.data()), std::streamsize(coarse_bytes));
  std::vector<uint8_t> tbl; tbl.resize(size_t(table_bytes));
  f.read(reinterpret_cast<char*>(tbl.data()), std::streamsize(table_bytes));
  if (!f) { if (err) *err = "read failed: " + path; return nullptr; }
  p->tiles_.resize(size_t(L.tiles_x) * L.tiles_z);
  size_t tp = 0;
  for (uint32_t tz = 0; tz < L.tiles_z; ++tz)
    for (uint32_t tx = 0; tx < L.tiles_x; ++tx) {
      Tile& t = p->tiles_[size_t(tz) * L.tiles_x + tx];
      get(tbl, &tp, &t.offset); get(tbl, &tp, &t.bytes); get(tbl, &tp, &t.lo); get(tbl, &tp, &t.hi);
      const uint32_t nx = std::min((tx + 1) * I.tile_cells, I.width - 1) - tx * I.tile_cells, nz = std::min((tz + 1) * I.tile_cells, I.height - 1) - tz * I.tile_cells;
      if (t.bytes != (nx + 1) * (nz + 1) * 2 || t.offset > file_size || uint64_t(t.bytes) > file_size - t.offset) {
        if (err) *err = "bad tile table entry in " + path;
        return nullptr;
      }
    }
  for (float v : p->coarse_) if (!std::isfinite(v)) { if (err) *err = "bad coarse grid: " + path; return nullptr; }
  p->path_ = path;
  p->worker_ = std::thread([raw = p.get()] { raw->worker_main(); });
  return p;
}

HeightPager::~HeightPager() {
  {
    std::lock_guard<std::mutex> l(m_);
    stop_ = true;
  }
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

void HeightPager::tile_samples(uint32_t tx, uint32_t tz, uint32_t* i0, uint32_t* j0, uint32_t* i1, uint32_t* j1) const {
  *i0 = tx * info_.tile_cells; *j0 = tz * info_.tile_cells;
  *i1 = std::min(*i0 + info_.tile_cells, info_.width - 1); *j1 = std::min(*j0 + info_.tile_cells, info_.height - 1);
}

void HeightPager::tile_range(uint32_t tx, uint32_t tz, float* lo, float* hi) const {
  const Tile& t = tiles_[tile_index(tx, tz)];
  *lo = t.lo; *hi = t.hi;
}

float HeightPager::coarse_sample(uint32_t i, uint32_t j) const {
  const uint32_t step = info_.coarse_step;
  const uint32_t ki = std::min(i / step, info_.coarse_w - 2), kj = std::min(j / step, info_.coarse_h - 2);
  const uint32_t i0 = ki * step, i1 = std::min((ki + 1) * step, info_.width - 1), j0 = kj * step, j1 = std::min((kj + 1) * step, info_.height - 1);
  const float fx = i1 > i0 ? float(i - i0) / float(i1 - i0) : 0.f, fz = j1 > j0 ? float(j - j0) / float(j1 - j0) : 0.f;
  auto c = [&](uint32_t a, uint32_t b) { return coarse_[size_t(b) * info_.coarse_w + a]; };
  const float top = c(ki, kj) + fx * (c(ki + 1, kj) - c(ki, kj)), bot = c(ki, kj + 1) + fx * (c(ki + 1, kj + 1) - c(ki, kj + 1));
  return top + fz * (bot - top);
}

float HeightPager::sample(uint32_t i, uint32_t j) const {
  i = std::min(i, info_.width - 1);
  j = std::min(j, info_.height - 1);
  const uint32_t tx = std::min(i / info_.tile_cells, info_.tiles_x - 1), tz = std::min(j / info_.tile_cells, info_.tiles_z - 1);
  const Tile& t = tiles_[tile_index(tx, tz)];
  if (!t.data.empty()) {
    const uint32_t i0 = tx * info_.tile_cells, j0 = tz * info_.tile_cells;
    const uint32_t nx = std::min(i0 + info_.tile_cells, info_.width - 1) - i0;
    return t.data[size_t(j - j0) * (nx + 1) + (i - i0)];
  }
  return coarse_sample(i, j);
}

bool HeightPager::region_resident(uint32_t i0, uint32_t j0, uint32_t i1, uint32_t j1) const {
  i1 = std::min(i1, info_.width - 1); j1 = std::min(j1, info_.height - 1);
  for (uint32_t tz = j0 / info_.tile_cells; tz <= std::min(j1 / info_.tile_cells, info_.tiles_z - 1); ++tz)
    for (uint32_t tx = i0 / info_.tile_cells; tx <= std::min(i1 / info_.tile_cells, info_.tiles_x - 1); ++tx)
      if (!tile_resident(tx, tz)) return false;
  return true;
}

void HeightPager::touch(uint32_t tx, uint32_t tz) {
  if (tx < info_.tiles_x && tz < info_.tiles_z) tiles_[tile_index(tx, tz)].used = tick_ + 1;
}

void HeightPager::request(uint32_t tx, uint32_t tz) {
  if (tx >= info_.tiles_x || tz >= info_.tiles_z) return;
  const uint32_t idx = tile_index(tx, tz);
  Tile& t = tiles_[idx];
  t.used = tick_ + 1;
  if (!t.data.empty() || t.requested) return;
  t.requested = true;
  {
    std::lock_guard<std::mutex> l(m_);
    queue_.push_back(idx);
  }
  cv_.notify_one();
}

bool HeightPager::decode_tile(std::ifstream& f, uint32_t index, std::vector<float>* out) const {
  const Tile& t = tiles_[index];
  std::vector<uint16_t> raw(t.bytes / 2);
  f.clear();
  f.seekg(std::streamoff(t.offset));
  f.read(reinterpret_cast<char*>(raw.data()), std::streamsize(t.bytes));
  if (!f) return false;
  out->resize(raw.size());
  for (size_t k = 0; k < raw.size(); ++k) (*out)[k] = info_.base + info_.scale * (float(raw[k]) / 65535.f);
  return true;
}

void HeightPager::worker_main() {
  std::ifstream f(path_, std::ios::binary);
  for (;;) {
    uint32_t idx = 0;
    {
      std::unique_lock<std::mutex> l(m_);
      cv_.wait(l, [&] { return stop_ || !queue_.empty(); });
      if (stop_) return;
      idx = queue_.front();
      queue_.erase(queue_.begin());
      ++inflight_;
    }
    Loaded r{idx, {}, false};
    r.ok = f && decode_tile(f, idx, &r.data);   // tiles_[idx] offset / bytes are immutable after open()
    {
      std::lock_guard<std::mutex> l(m_);
      done_.push_back(std::move(r));
      --inflight_;
    }
    idle_cv_.notify_all();
  }
}

void HeightPager::wait_idle() {
  std::unique_lock<std::mutex> l(m_);
  idle_cv_.wait(l, [&] { return queue_.empty() && inflight_ == 0; });
}

HeightPager::Update HeightPager::poll() {
  Update u;
  std::vector<Loaded> got;
  {
    std::lock_guard<std::mutex> l(m_);
    got.swap(done_);
  }
  for (Loaded& r : got) {
    Tile& t = tiles_[r.index];
    if (!r.ok) { ++failures_; continue; }   // stays `requested`: not retried
    t.data = std::move(r.data);
    ++resident_; ++loads_;
    bytes_resident_ += t.data.size() * 4;
    u.arrived.push_back(r.index);
  }
  if (budget_ && resident_ > budget_) {
    std::vector<uint32_t> order;
    for (uint32_t k = 0; k < tiles_.size(); ++k) if (!tiles_[k].data.empty()) order.push_back(k);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return tiles_[a].used < tiles_[b].used; });
    for (uint32_t k : order) {
      if (resident_ <= budget_) break;
      Tile& t = tiles_[k];
      bytes_resident_ -= t.data.size() * 4;
      std::vector<float>().swap(t.data);
      t.requested = false;
      --resident_; ++evictions_;
      u.evicted.push_back(k);
    }
  }
  ++tick_;
  return u;
}

HeightPagerStats HeightPager::stats() const {
  HeightPagerStats s;
  s.resident = resident_; s.budget = budget_; s.loads = loads_; s.evictions = evictions_; s.failures = failures_; s.bytes_resident = bytes_resident_;
  std::lock_guard<std::mutex> l(m_);
  s.pending = uint32_t(queue_.size()) + inflight_;
  return s;
}

}  // namespace ignis::terrain
