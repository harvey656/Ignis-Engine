// Builds the depth pyramid of the previous frame for the cluster cull pass (SceneRenderOptions::gpu_hiz). One dispatch per level, one invocation per texel of that level.
// Level 0 takes the maximum (farthest) depth over the footprint of the texel in the depth image; the next levels take the maximum of 2x2 texels of the one before. The
// pyramid lives in a bindless buffer, levels one after the other, row-major, in the layout OcclusionDepth describes; the row index follows clip-space y (row 0 = bottom),
// so image rows are read flipped.
#include "ignis.hlsli"
struct PC {
  uint pyramid, depth;        // bindless slots: pyramid buffer, depth image (level 0 only)
  uint level, dst_offset;     // level to build; word offset of that level in the pyramid
  uint src_offset;            // word offset of level - 1 (level > 0)
  uint dst_w, dst_h;          // size of this level
  uint src_w, src_h;          // size of the source: the depth image region (level 0) or the previous level
  uint src_x, src_y;          // level 0: top-left of that region in the depth image (a shadow tile inside the atlas)
};
IG_PUSH(PC, pc);
[numthreads(8, 8, 1)] void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 t = tid.xy;
  if (t.x >= pc.dst_w || t.y >= pc.dst_h) return;
  float m = 0.0;
  if (pc.level == 0u) {
    const uint x0 = t.x * pc.src_w / pc.dst_w, x1 = min(((t.x + 1u) * pc.src_w + pc.dst_w - 1u) / pc.dst_w, pc.src_w);
    const uint y0 = t.y * pc.src_h / pc.dst_h, y1 = min(((t.y + 1u) * pc.src_h + pc.dst_h - 1u) / pc.dst_h, pc.src_h);
    for (uint y = y0; y < max(y1, y0 + 1u); ++y)
      for (uint x = x0; x < max(x1, x0 + 1u); ++x)
        m = max(m, tex_load(pc.depth, int2(int(pc.src_x + x), int(pc.src_y + pc.src_h - 1u - y))).r);
  } else {
    // 2x2 texels of the level before; the last texel of a row / column also takes an odd leftover one (a level is src >> 1 wide, rounded down)
    const uint xe = t.x + 1u == pc.dst_w ? pc.src_w - 1u : min(t.x * 2u + 1u, pc.src_w - 1u);
    const uint ye = t.y + 1u == pc.dst_h ? pc.src_h - 1u : min(t.y * 2u + 1u, pc.src_h - 1u);
    for (uint y = min(t.y * 2u, pc.src_h - 1u); y <= ye; ++y)
      for (uint x = min(t.x * 2u, pc.src_w - 1u); x <= xe; ++x)
        m = max(m, buf_f(pc.pyramid, pc.src_offset + y * pc.src_w + x));
  }
  buf_set_f(pc.pyramid, pc.dst_offset + t.y * pc.dst_w + t.x, m);
}
