#pragma once
// Shared by the voxel and scatter residency: content entirely behind the camera plane may be given back at a shorter distance than content in front.
namespace ignis {

// True when every corner of the axis-aligned box [lo, hi] lies behind the plane through `cam` facing along `dir` (all in the same space).
inline bool box_behind(const float lo[3], const float hi[3], const float cam[3], const float dir[3]) {
  for (int k = 0; k < 8; ++k) {
    const float p[3] = {(k & 1) ? hi[0] : lo[0], (k & 2) ? hi[1] : lo[1], (k & 4) ? hi[2] : lo[2]};
    if ((p[0] - cam[0]) * dir[0] + (p[1] - cam[1]) * dir[1] + (p[2] - cam[2]) * dir[2] >= 0.f) return false;
  }
  return true;
}

}  // namespace ignis
