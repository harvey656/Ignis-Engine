// Sculpting and painting: brushes that edit a TerrainData in place, plus an undo history made of rectangular patches. Everything is CPU-side and
// independent of the editor UI, so tools, scripts and tests share it.
//
// A brush works in the terrain's local space (x, z in metres from the minimum corner). `strength` is a rate: raise / lower move the surface by `strength`
// metres per second at full weight, smooth / flatten / paint approach their target by `strength` (0..1+) of the way per second. Callers pass the frame's
// `dt`, so a held brush behaves the same at any frame rate.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "terrain/terrain.h"

namespace ignis::terrain {

enum class BrushMode : uint32_t { Raise = 0, Lower = 1, Smooth = 2, Flatten = 3, Paint = 4 };

struct Brush {
  BrushMode mode = BrushMode::Raise;
  float radius = 10.f;         // metres
  float strength = 0.5f;       // see the file comment
  float hardness = 0.25f;      // 0 = weight falls off from the centre, 1 = full weight up to the rim
  uint32_t layer = 1;          // Paint: the layer that grows (0..7; layers 4..7 show with TerrainLayers)
  float flatten_height = 0.f;  // Flatten: the height (terrain-local metres) the ground is pulled to
};

// Weight in [0, 1] of the brush at distance `d` metres from its centre (smoothstep from 1 at hardness * radius down to 0 at the rim).
float brush_weight(const Brush& b, float d);

class TerrainHistory;
struct BrushResult {
  DirtyRect heights, splat;  // what changed (empty when nothing did)
};
// Applies one dab centred on local (x, z). With a history, the cells about to change are recorded first (see TerrainHistory). Bumps hf.revision /
// splat_revision when it changed that data.
BrushResult apply_brush(TerrainData* data, const Brush& brush, float x, float z, float dt, TerrainHistory* history = nullptr);

// Undo / redo of brush strokes. A stroke (begin_stroke .. end_stroke) becomes one patch: the bounding rectangle of what it touched, with the heights and
// splat weights from before and after, so memory grows with the area edited, not the terrain size.
class TerrainHistory {
 public:
  void begin_stroke();
  // Records the current values of the cells in `r` that this stroke has not captured yet. apply_brush() calls it before it writes.
  void capture(const TerrainData& data, const DirtyRect& r);
  // Closes the stroke; returns false (and records nothing) when no cell changed.
  bool end_stroke(const TerrainData& data);
  bool in_stroke() const { return stroking_; }
  bool can_undo() const { return !undo_.empty(); }
  bool can_redo() const { return !redo_.empty(); }
  // Restore the previous / next state; the returned rectangle is what changed (also bumping the data's revisions).
  BrushResult undo(TerrainData* data);
  BrushResult redo(TerrainData* data);
  void clear() { undo_.clear(); redo_.clear(); saved_.clear(); stroking_ = false; }
  size_t depth() const { return undo_.size(); }
  size_t max_depth = 64;  // older strokes are dropped beyond this

 private:
  struct Saved { float h; uint8_t s[kMaxTerrainLayers]; };
  struct Patch {
    DirtyRect rect;
    uint32_t w = 0;  // rect width in samples
    std::vector<float> h_before, h_after;
    std::vector<uint8_t> s_before, s_after;  // kMaxTerrainLayers per sample
    bool heights_changed = false, splat_changed = false;
  };
  BrushResult apply_patch(const Patch& p, bool before, TerrainData* data);
  std::unordered_map<uint64_t, Saved> saved_;
  std::vector<Patch> undo_, redo_;
  bool stroking_ = false;
};

}  // namespace ignis::terrain
