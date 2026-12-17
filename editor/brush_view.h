// Small viewport helpers shared by the Brush tool's files (brush_tools.cpp, brush_edit.cpp): projecting world points into the viewport, clipped
// lines, snapping, and a brush's faces in world space.
#pragma once
#include <array>
#include <cmath>
#include <vector>

#include <imgui.h>

#include "brush/brush.h"
#include "editor/document.h"
#include "scene/transform.h"

namespace ignis::editor::brushview {

struct Proj {
  Mat4 vp;
  ImVec2 origin, size;
  void clip(const float p[3], float c[4]) const {
    for (int r = 0; r < 4; ++r) c[r] = vp.at(r, 0) * p[0] + vp.at(r, 1) * p[1] + vp.at(r, 2) * p[2] + vp.at(r, 3);
  }
  ImVec2 screen(const float c[4]) const {
    return ImVec2(origin.x + (c[0] / c[3] * 0.5f + 0.5f) * size.x, origin.y + (1.f - (c[1] / c[3] * 0.5f + 0.5f)) * size.y);
  }
  bool point(const float p[3], ImVec2* out) const {
    float c[4];
    clip(p, c);
    if (c[2] < 0 || c[3] <= 1e-6f) return false;
    *out = screen(c);
    return true;
  }
  void line(ImDrawList* dl, const float a[3], const float b[3], ImU32 col, float th = 1.f) const {
    float ca[4], cb[4];
    clip(a, ca);
    clip(b, cb);
    if (ca[2] < 0 && cb[2] < 0) return;
    if (ca[2] < 0 || cb[2] < 0) {
      float* out = ca[2] < 0 ? ca : cb;
      const float* in = ca[2] < 0 ? cb : ca;
      const float t = in[2] / (in[2] - out[2]);
      for (int i = 0; i < 4; ++i) out[i] = in[i] + (out[i] - in[i]) * t;
    }
    if (ca[3] <= 1e-6f || cb[3] <= 1e-6f) return;
    dl->AddLine(screen(ca), screen(cb), col, th);
  }
};

inline void xform(const Mat4& m, const float p[3], float out[3]) {
  for (int r = 0; r < 3; ++r) out[r] = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2] + m.m[12 + r];
}

inline float snap(float v, float step) { return step > 0.f ? std::round(v / step) * step : v; }

// The faces of a brush as world-space polygons (empty for faces that do not touch the solid).
inline std::vector<std::vector<std::array<float, 3>>> world_faces(const brush::Brush& b, const Mat4& m) {
  std::vector<std::vector<std::array<float, 3>>> out(b.face_count);
  for (uint32_t f = 0; f < b.face_count; ++f)
    for (const brush::Vec3d& v : brush::face_polygon(b, f)) {
      const float p[3] = {float(v.x), float(v.y), float(v.z)};
      std::array<float, 3> w;
      xform(m, p, w.data());
      out[f].push_back(w);
    }
  return out;
}

// Moves a brush entity's origin to the middle of its brush (the brush shifts the other way) so its gizmo sits inside it; part of the open edit
// (brush_edit.cpp).
void recentre_brush(Document& doc, uint64_t uid);

}  // namespace ignis::editor::brushview
