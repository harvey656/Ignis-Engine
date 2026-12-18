// GPU cluster selection (cluster/cluster.h is the CPU reference): one invocation per cluster of one job (group y = job). A cluster is drawn when its
// own screen-space error is within the threshold and its parent's is not (so the chosen clusters form a crack-free cut of the hierarchy), and, for views with a
// frustum, when its bounding sphere is not outside it. Selected clusters append a VkDrawIndexedIndirectCommand to the job's slice of the command buffer; the
// job's counter (counts[job]) is read by vkCmdDrawIndexedIndirectCount.
// Two-phase occlusion (SceneRenderOptions::hiz_two_phase): mode 0 tests against the previous frame's pyramid and, when flag bit 1 is set, queues the clusters that failed ONLY
// that test in a late list (words 10N + base + i of the command buffer, counter counts[jobs + job]); mode 2 runs after this frame's depth pre-pass built a fresh pyramid: it
// re-tests the queued clusters against it with this frame's matrix (push constants) and appends the survivors to the second command region (command N + base + i, counter
// counts[2 jobs + job]). N = n_cmds = commands per region. The command buffer holds [commands | late commands | late list], the counter buffer [phase 1 | queued | phase 2].
//   job (72 words = 18 float4): [0] cluster slot, cluster count, command base, flags (bit 0: frustum + occlusion tests, bit 1: queue occluded clusters for phase 2, bit 2: item job, bit 3: no frustum test - shadow tile jobs) | [1] px scale, max pixels, world scale, 0 |
//   [2] camera xyz (world) | [3..5] rows of the 3x4 model matrix | [6..11] frustum planes (world, normalised, pointing inwards) |
//   [12] occlusion: depth pyramid offset (words, inside the jobs buffer), width, height, levels (0 = off) | [13..16] rows of the pyramid's view-projection | [17] x: bindless slot + 1 of the buffer holding the pyramid (0 = the jobs buffer itself), y: word offset of the job's cluster records inside `cslot`
// Item jobs (SceneRenderOptions::gpu_hiz): a plain, non-clustered submesh is one job with one synthetic cluster (its bounding sphere, error 0, no parent) stored in the jobs buffer
// (cslot = the jobs buffer, word 69 = offset); it is frustum + occlusion tested like a cluster and its single command carries the submesh's base vertex.
#include "ignis.hlsli"
struct PC {
  uint jobs, cmds, counts, job_count;      // bindless buffer slots
  uint mode, n_cmds, pyr_slot, pyr_dims;   // mode 0 / 2 (1: zero the 3 * job_count counters, for D3D12, which has no buffer fill); commands per region; mode 2: pyramid buffer slot, width | height << 12 | levels << 24
  float4 vp[4];                            // mode 2: this frame's view-projection rows
};
IG_PUSH(PC, pc);
float F(uint buf, uint i) { return buf_f(buf, i); }
uint atomic_add1(uint buf, uint i) { uint old; IG_BUF(buf).InterlockedAdd(i * 4, 1u, old); return old; }

[numthreads(64, 1, 1)] void main(uint3 gid : SV_GroupID, uint3 dtid : SV_DispatchThreadID) {
  if (pc.mode == 1u) {
    if (dtid.x < pc.job_count * 3u) buf_set_u(pc.counts, dtid.x, 0u);
    return;
  }
  uint job = gid.y;
  if (job >= pc.job_count) return;
  uint jb = job * 72u;
  uint cslot = buf_u(pc.jobs, jb + 0u);
  uint ccount = buf_u(pc.jobs, jb + 1u);
  uint cbase = buf_u(pc.jobs, jb + 2u);
  uint flags = buf_u(pc.jobs, jb + 3u);
  uint id = dtid.x;
  if (pc.mode == 2u) {
    if (id >= buf_u(pc.counts, pc.job_count + job)) return;                    // the job's queue
    id = buf_u(pc.cmds, pc.n_cmds * 10u + cbase + id);
  } else if (id >= ccount) return;
  float px_scale = F(pc.jobs, jb + 4u), max_px = F(pc.jobs, jb + 5u), ws = F(pc.jobs, jb + 6u);
  float3 cam = float3(F(pc.jobs, jb + 8u), F(pc.jobs, jb + 9u), F(pc.jobs, jb + 10u));
  float4 m0 = float4(F(pc.jobs, jb + 12u), F(pc.jobs, jb + 13u), F(pc.jobs, jb + 14u), F(pc.jobs, jb + 15u));
  float4 m1 = float4(F(pc.jobs, jb + 16u), F(pc.jobs, jb + 17u), F(pc.jobs, jb + 18u), F(pc.jobs, jb + 19u));
  float4 m2 = float4(F(pc.jobs, jb + 20u), F(pc.jobs, jb + 21u), F(pc.jobs, jb + 22u), F(pc.jobs, jb + 23u));

  uint cb = id * 12u + buf_u(pc.jobs, jb + 69u);   // item jobs keep their one record inside the jobs buffer (word 69 = its offset)
  float3 c = float3(F(cslot, cb + 0u), F(cslot, cb + 1u), F(cslot, cb + 2u));
  float r = F(cslot, cb + 3u);
  float3 pc3 = float3(F(cslot, cb + 4u), F(cslot, cb + 5u), F(cslot, cb + 6u));
  float pr = F(cslot, cb + 7u);
  float err = F(cslot, cb + 8u), perr = F(cslot, cb + 9u);
  uint first = buf_u(cslot, cb + 10u), count = buf_u(cslot, cb + 11u);

  float3 wc = float3(dot(m0, float4(c, 1.0)), dot(m1, float4(c, 1.0)), dot(m2, float4(c, 1.0)));
  float wr = r * ws;
  // own error within the threshold ...
  float own = err * ws / max(length(wc - cam) - wr, 1e-4) * px_scale;
  if (pc.mode == 0u && own > max_px) return;
  // ... and the parent's is not (roots have no parent)
  if (pc.mode == 0u && perr < 3.0e38) {
    float3 wp = float3(dot(m0, float4(pc3, 1.0)), dot(m1, float4(pc3, 1.0)), dot(m2, float4(pc3, 1.0)));
    float parent = perr * ws / max(length(wp - cam) - pr * ws, 1e-4) * px_scale;
    if (parent <= max_px) return;
  }
  if (pc.mode == 0u && (flags & 9u) == 1u) {   // frustum test (bit 3: a shadow-tile job, already culled against its tile on the CPU)
    for (uint k = 0u; k < 6u; ++k) {
      uint pb = jb + 24u + k * 4u;
      if (dot(float3(F(pc.jobs, pb), F(pc.jobs, pb + 1u), F(pc.jobs, pb + 2u)), wc) + F(pc.jobs, pb + 3u) < -wr) return;
    }
  }
  bool late = pc.mode == 2u;
  if (late || ((flags & 1u) != 0u && buf_u(pc.jobs, jb + 51u) != 0u)) {  // occluded by the depth pyramid?
    uint pword = buf_u(pc.jobs, jb + 68u);
    uint poff = late ? 0u : buf_u(pc.jobs, jb + 48u);
    uint pw = late ? (pc.pyr_dims & 4095u) : buf_u(pc.jobs, jb + 49u);
    uint ph = late ? ((pc.pyr_dims >> 12) & 4095u) : buf_u(pc.jobs, jb + 50u);
    uint plevels = late ? (pc.pyr_dims >> 24) : buf_u(pc.jobs, jb + 51u);
    uint pslot = late ? pc.pyr_slot : (pword == 0u ? pc.jobs : pword - 1u);
    float4 v0, v1, v2, v3;
    if (late) { v0 = pc.vp[0]; v1 = pc.vp[1]; v2 = pc.vp[2]; v3 = pc.vp[3]; }
    else {
      v0 = float4(F(pc.jobs, jb + 52u), F(pc.jobs, jb + 53u), F(pc.jobs, jb + 54u), F(pc.jobs, jb + 55u));
      v1 = float4(F(pc.jobs, jb + 56u), F(pc.jobs, jb + 57u), F(pc.jobs, jb + 58u), F(pc.jobs, jb + 59u));
      v2 = float4(F(pc.jobs, jb + 60u), F(pc.jobs, jb + 61u), F(pc.jobs, jb + 62u), F(pc.jobs, jb + 63u));
      v3 = float4(F(pc.jobs, jb + 64u), F(pc.jobs, jb + 65u), F(pc.jobs, jb + 66u), F(pc.jobs, jb + 67u));
    }
    float2 lo = float2(1e30, 1e30), hi = float2(-1e30, -1e30);
    float zmin = 1e30;
    bool behind = false;
    float bias = (!late && pword == 0u) ? 0.0 : 2.0e-4;  // a pyramid from another frame (or built at low resolution from this one) gets some slack
    for (uint k = 0u; k < 8u; ++k) {
      float4 p = float4(wc + float3((k & 1u) != 0u ? wr : -wr, (k & 2u) != 0u ? wr : -wr, (k & 4u) != 0u ? wr : -wr), 1.0);
      float4 cl = float4(dot(v0, p), dot(v1, p), dot(v2, p), dot(v3, p));
      if (cl.w <= 1e-4) { behind = true; break; }
      float2 sc = (cl.xy / cl.w * 0.5 + 0.5) * float2(float(pw), float(ph));
      lo = min(lo, sc); hi = max(hi, sc);
      zmin = min(zmin, cl.z / cl.w);
    }
    if (!behind && zmin >= 0.0) {
      int2 x0 = max(int2(floor(lo)) - 1, int2(0, 0)), x1 = min(int2(floor(hi)) + 1, int2(int(pw) - 1, int(ph) - 1));
      if (x1.x >= x0.x && x1.y >= x0.y) {
        uint l = 0u;
        while (l + 1u < plevels && (((x1.x >> l) - (x0.x >> l)) > 1 || ((x1.y >> l) - (x0.y >> l)) > 1)) ++l;
        uint lofs = poff;
        for (uint k = 0u; k < l; ++k) lofs += max(pw >> k, 1u) * max(ph >> k, 1u);
        uint lw = max(pw >> l, 1u), lh = max(ph >> l, 1u);
        int ye = min(x1.y >> l, int(lh) - 1), xe = min(x1.x >> l, int(lw) - 1);   // the last texel of a level also covers an odd leftover row / column
        bool hidden = true;
        for (int y = min(x0.y >> l, ye); y <= ye && hidden; ++y)
          for (int x = min(x0.x >> l, xe); x <= xe; ++x)
            if (!(F(pslot, lofs + uint(y) * lw + uint(x)) < zmin - bias)) { hidden = false; break; }
        if (hidden) {
          if (!late && (flags & 2u) != 0u) {   // only the old pyramid hides it: queue it for the second look
            uint q = atomic_add1(pc.counts, pc.job_count + job);
            buf_set_u(pc.cmds, pc.n_cmds * 10u + cbase + q, id);
          }
          return;
        }
      }
    }
  }
  uint slot = atomic_add1(pc.counts, late ? pc.job_count * 2u + job : job);
  uint o = ((late ? pc.n_cmds : 0u) + cbase + slot) * 5u;
  buf_set_u(pc.cmds, o + 0u, count);
  buf_set_u(pc.cmds, o + 1u, 1u);
  buf_set_u(pc.cmds, o + 2u, first);
  buf_set_u(pc.cmds, o + 3u, (flags & 4u) != 0u ? buf_u(cslot, cb + 4u) : 0u);   // item job: the submesh's base vertex rides in parent_center.x
  buf_set_u(pc.cmds, o + 4u, 0u);
}
