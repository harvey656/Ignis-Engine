#include "d3d12_scene_renderer.h"

#include "render/cluster_jobs.h"
#include "render/occlusion.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

namespace ignis {

namespace {

constexpr uint32_t kNone = ~0u;

// Morph targets: dst[v] = base[v] + sum_t w[t] * delta[t][v] on raw buffers (vertex = 8 floats, delta = 6 floats per vertex and target, [target][vertex]).
// Root constants (32 dwords): c[0] = dst, base, delta, nv; c[1] = nt, flags (1 = renormalise normals); then 24 weights as six float4.
const char* kMorphHlsl = R"(
RWByteAddressBuffer gBuf[4096] : register(u0, space1);
cbuffer PC : register(b0) { uint4 h0; uint4 h1; float4 wts[6]; };
[numthreads(64, 1, 1)]
void MorphCS(uint3 id : SV_DispatchThreadID) {
  const uint v = id.x, nv = h0.w, nt = h1.x;
  if (v >= nv) return;
  const uint o = v * 32;
  float3 p = asfloat(gBuf[h0.y].Load3(o));
  float3 n = asfloat(gBuf[h0.y].Load3(o + 12));
  const float2 uv = asfloat(gBuf[h0.y].Load2(o + 24));
  for (uint t = 0; t < nt; ++t) {
    const float w = wts[t >> 2][t & 3];
    if (w == 0.0) continue;
    const uint k = (t * nv + v) * 24;
    p += w * asfloat(gBuf[h0.z].Load3(k));
    n += w * asfloat(gBuf[h0.z].Load3(k + 12));
  }
  if ((h1.y & 1) != 0) {
    const float l = length(n);
    n = l > 1e-8 ? n / l : float3(0, 1, 0);
  }
  gBuf[h0.x].Store3(o, asuint(p));
  gBuf[h0.x].Store3(o + 12, asuint(n));
  gBuf[h0.x].Store2(o + 24, asuint(uv));
}
)";

// GPU Hi-Z build: HLSL twin of shaders/hiz_build.comp. Root constants: c0 = pyramid slot (bindless buffer), depth slot (bindless texture), level, dst word offset;
// c1 = src word offset, dst width, dst height, src width; c2 = src height.
const char* kHizBuildHlsl = R"(
Texture2D<float4> gTextures[4096] : register(t0, space0);
RWByteAddressBuffer gBuf[4096] : register(u0, space1);
cbuffer PC : register(b0) { uint4 c0; uint4 c1; uint c2; uint c3; uint c4; };   // c3, c4: top-left of the source region (a shadow tile in the atlas)
[numthreads(8, 8, 1)]
void HizBuildCS(uint3 t : SV_DispatchThreadID) {
  const uint dst_w = c1.y, dst_h = c1.z, src_w = c1.w, src_h = c2;
  if (t.x >= dst_w || t.y >= dst_h) return;
  float m = 0.0;
  if (c0.z == 0) {
    const uint x0 = t.x * src_w / dst_w, x1 = min(((t.x + 1) * src_w + dst_w - 1) / dst_w, src_w);
    const uint y0 = t.y * src_h / dst_h, y1 = min(((t.y + 1) * src_h + dst_h - 1) / dst_h, src_h);
    for (uint y = y0; y < max(y1, y0 + 1); ++y)
      for (uint x = x0; x < max(x1, x0 + 1); ++x)
        m = max(m, gTextures[NonUniformResourceIndex(c0.y)].Load(int3(int(c3 + x), int(c4 + src_h - 1 - y), 0)).r);
  } else {
    // 2x2 texels of the level before; the last texel of a row / column also takes an odd leftover one (a level is src >> 1 wide, rounded down)
    const uint xe = t.x + 1 == dst_w ? src_w - 1 : min(t.x * 2 + 1, src_w - 1);
    const uint ye = t.y + 1 == dst_h ? src_h - 1 : min(t.y * 2 + 1, src_h - 1);
    for (uint y = min(t.y * 2, src_h - 1); y <= ye; ++y)
      for (uint x = min(t.x * 2, src_w - 1); x <= xe; ++x)
        m = max(m, asfloat(gBuf[NonUniformResourceIndex(c0.x)].Load((c1.x + y * src_w + x) * 4)));
  }
  gBuf[NonUniformResourceIndex(c0.x)].Store((c0.w + t.y * dst_w + t.x) * 4, asuint(m));
}
)";

// GPU cluster selection: HLSL twin of shaders/cluster_cull.comp (read that for the job layout: 72 words per job). Root constants: c0 = jobs, cmds, counts (bindless buffer slots),
// job count; c1.x = mode (0: zero the counters, one thread per counter; 1: select, one thread per cluster, group y = job; 2: the second phase of the two-phase Hi-Z, one thread per
// queued cluster, see shaders/cluster_cull.comp), c1.y = commands per region, c1.z = pyramid buffer slot, c1.w = pyramid width | height << 12 | levels << 24 (mode 2), vp = this frame's
// view-projection rows (mode 2). The command buffer holds [commands | late commands | late list], the counter buffer [phase 1 | queued | phase 2].
const char* kClusterCullHlsl = R"(
RWByteAddressBuffer gBuf[4096] : register(u0, space1);
cbuffer PC : register(b0) { uint4 c0; uint4 c1; float4 vp[4]; };
float F(uint buf, uint i) { return asfloat(gBuf[NonUniformResourceIndex(buf)].Load(i * 4)); }
[numthreads(64, 1, 1)]
void ClusterCullCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {
  const uint id = gid.x * 64 + tid.x;
  if (c1.x == 0) {
    if (id < c0.w * 3) gBuf[c0.z].Store(id * 4, 0);
    return;
  }
  const uint job = gid.y;
  if (job >= c0.w) return;
  const uint jb = job * 72;
  const uint cslot = gBuf[c0.x].Load((jb + 0) * 4);
  const uint ccount = gBuf[c0.x].Load((jb + 1) * 4);
  const uint cbase = gBuf[c0.x].Load((jb + 2) * 4);
  const uint flags = gBuf[c0.x].Load((jb + 3) * 4);
  uint cid = id;
  if (c1.x == 2) {
    uint queued;
    queued = gBuf[c0.z].Load((c0.w + job) * 4);
    if (id >= queued) return;
    cid = gBuf[c0.y].Load((c1.y * 10 + cbase + id) * 4);
  } else if (id >= ccount) return;
  const float px_scale = F(c0.x, jb + 4), max_px = F(c0.x, jb + 5), ws = F(c0.x, jb + 6);
  const float3 cam = float3(F(c0.x, jb + 8), F(c0.x, jb + 9), F(c0.x, jb + 10));
  const float4 m0 = float4(F(c0.x, jb + 12), F(c0.x, jb + 13), F(c0.x, jb + 14), F(c0.x, jb + 15));
  const float4 m1 = float4(F(c0.x, jb + 16), F(c0.x, jb + 17), F(c0.x, jb + 18), F(c0.x, jb + 19));
  const float4 m2 = float4(F(c0.x, jb + 20), F(c0.x, jb + 21), F(c0.x, jb + 22), F(c0.x, jb + 23));
  const uint cb = cid * 12 + gBuf[c0.x].Load((jb + 69) * 4);   // item jobs keep their one record inside the jobs buffer
  const float3 c = float3(F(cslot, cb + 0), F(cslot, cb + 1), F(cslot, cb + 2));
  const float r = F(cslot, cb + 3);
  const float3 pc3 = float3(F(cslot, cb + 4), F(cslot, cb + 5), F(cslot, cb + 6));
  const float pr = F(cslot, cb + 7);
  const float err = F(cslot, cb + 8), perr = F(cslot, cb + 9);
  const uint first = gBuf[NonUniformResourceIndex(cslot)].Load((cb + 10) * 4), count = gBuf[NonUniformResourceIndex(cslot)].Load((cb + 11) * 4);
  const float3 wc = float3(dot(m0, float4(c, 1.0)), dot(m1, float4(c, 1.0)), dot(m2, float4(c, 1.0)));
  const float wr = r * ws;
  const float own = err * ws / max(length(wc - cam) - wr, 1e-4) * px_scale;
  if (c1.x == 1 && own > max_px) return;
  if (c1.x == 1 && perr < 3.0e38) {
    const float3 wp = float3(dot(m0, float4(pc3, 1.0)), dot(m1, float4(pc3, 1.0)), dot(m2, float4(pc3, 1.0)));
    const float parent = perr * ws / max(length(wp - cam) - pr * ws, 1e-4) * px_scale;
    if (parent <= max_px) return;
  }
  if (c1.x == 1 && (flags & 9) == 1) {   // frustum test (bit 3: a shadow-tile job)
    for (uint k = 0; k < 6; ++k) {
      const uint pb = jb + 24 + k * 4;
      if (dot(float3(F(c0.x, pb), F(c0.x, pb + 1), F(c0.x, pb + 2)), wc) + F(c0.x, pb + 3) < -wr) return;
    }
  }
  const bool late = c1.x == 2;
  if (late || ((flags & 1) != 0 && gBuf[c0.x].Load((jb + 51) * 4) != 0)) {  // occluded by the depth pyramid (see shaders/cluster_cull.comp)
    const uint pword = gBuf[c0.x].Load((jb + 68) * 4);
    const uint poff = late ? 0 : gBuf[c0.x].Load((jb + 48) * 4);
    const uint pw = late ? (c1.w & 4095) : gBuf[c0.x].Load((jb + 49) * 4);
    const uint ph = late ? ((c1.w >> 12) & 4095) : gBuf[c0.x].Load((jb + 50) * 4);
    const uint plevels = late ? (c1.w >> 24) : gBuf[c0.x].Load((jb + 51) * 4);
    const uint pslot = late ? c1.z : (pword == 0 ? c0.x : pword - 1);
    float4 v0, v1, v2, v3;
    if (late) { v0 = vp[0]; v1 = vp[1]; v2 = vp[2]; v3 = vp[3]; }
    else {
      v0 = float4(F(c0.x, jb + 52), F(c0.x, jb + 53), F(c0.x, jb + 54), F(c0.x, jb + 55));
      v1 = float4(F(c0.x, jb + 56), F(c0.x, jb + 57), F(c0.x, jb + 58), F(c0.x, jb + 59));
      v2 = float4(F(c0.x, jb + 60), F(c0.x, jb + 61), F(c0.x, jb + 62), F(c0.x, jb + 63));
      v3 = float4(F(c0.x, jb + 64), F(c0.x, jb + 65), F(c0.x, jb + 66), F(c0.x, jb + 67));
    }
    float2 lo = float2(1e30, 1e30), hi = float2(-1e30, -1e30);
    float zmin = 1e30;
    bool behind = false;
    const float bias = (!late && pword == 0) ? 0.0 : 2.0e-4;  // a pyramid from another frame (or built at low resolution from this one) gets some slack
    [loop] for (uint k = 0; k < 8; ++k) {
      const float4 p = float4(wc + float3((k & 1) != 0 ? wr : -wr, (k & 2) != 0 ? wr : -wr, (k & 4) != 0 ? wr : -wr), 1.0);
      const float4 cl = float4(dot(v0, p), dot(v1, p), dot(v2, p), dot(v3, p));
      if (cl.w <= 1e-4) { behind = true; break; }
      const float2 sc = (cl.xy / cl.w * 0.5 + 0.5) * float2(pw, ph);
      lo = min(lo, sc); hi = max(hi, sc);
      zmin = min(zmin, cl.z / cl.w);
    }
    if (!behind && zmin >= 0.0) {
      const int2 x0 = max(int2(floor(lo)) - 1, int2(0, 0)), x1 = min(int2(floor(hi)) + 1, int2(int(pw) - 1, int(ph) - 1));
      if (x1.x >= x0.x && x1.y >= x0.y) {
        uint l = 0;
        while (l + 1 < plevels && (((x1.x >> l) - (x0.x >> l)) > 1 || ((x1.y >> l) - (x0.y >> l)) > 1)) ++l;
        uint lofs = poff;
        for (uint k2 = 0; k2 < l; ++k2) lofs += max(pw >> k2, 1u) * max(ph >> k2, 1u);
        const uint lw = max(pw >> l, 1u), lh = max(ph >> l, 1u);
        const int ye = min(x1.y >> l, int(lh) - 1), xe = min(x1.x >> l, int(lw) - 1);   // the last texel of a level also covers an odd leftover row / column
        bool hidden = true;
        for (int y = min(x0.y >> l, ye); y <= ye && hidden; ++y)
          for (int x = min(x0.x >> l, xe); x <= xe; ++x)
            if (!(F(pslot, lofs + uint(y) * lw + uint(x)) < zmin - bias)) { hidden = false; break; }
        if (hidden) {
          if (!late && (flags & 2) != 0) {   // only the old pyramid hides it: queue it for the second look
            uint q;
            gBuf[c0.z].InterlockedAdd((c0.w + job) * 4, 1, q);
            gBuf[c0.y].Store((c1.y * 10 + cbase + q) * 4, cid);
          }
          return;
        }
      }
    }
  }
  uint slot;
  gBuf[c0.z].InterlockedAdd((late ? c0.w * 2 + job : job) * 4, 1, slot);
  const uint o = ((late ? c1.y : 0) + cbase + slot) * 20;
  gBuf[c0.y].Store(o + 0, count);
  gBuf[c0.y].Store(o + 4, 1);
  gBuf[c0.y].Store(o + 8, first);
  gBuf[c0.y].Store(o + 12, (flags & 4) != 0 ? gBuf[NonUniformResourceIndex(cslot)].Load((cb + 4) * 4) : 0);   // item job: base vertex rides in parent_center.x
  gBuf[c0.y].Store(o + 16, 0);
}
)";

// GPU particle simulation: HLSL twin of shaders/particle_sim.comp (layouts: render/particle_gpu.h). Root constants: c0 = state, data, inst, capacity (bindless
// buffer slots / slot count); c1 = mode, paramOff, stepOff, count (float offsets into the data buffer). Modes 0 advance, 1 spawn, 2 build instances, 3 clear state.
const char* kParticleSimHlsl = R"(
RWByteAddressBuffer gBuf[4096] : register(u0, space1);
cbuffer PC : register(b0) { uint4 c0; uint4 c1; };
static const uint P_Gravity = 0, P_Drag = 3, P_TurbStrength = 4, P_TurbFreq = 5, P_TurbScroll = 6, P_TurbOctaves = 9, P_AttCount = 10, P_Att = 11,
  P_ColMode = 27, P_ColNormal = 28, P_ColOffset = 31, P_ColBounce = 32, P_ColFriction = 33, P_ColLifeLoss = 34, P_ColRadius = 35,
  P_ColKill = 36, P_ColMaxHits = 37, P_SpeedCurve = 38, P_SpinCurve = 56, P_SizeCurve = 74, P_Gradient = 92, P_FlipCols = 133,
  P_FlipRows = 134, P_FlipFps = 135, P_Local = 136, P_Tint = 137, P_World = 141;
static const uint kStateWords = 18, kInstanceWords = 16, kSpawnWords = 21, kStepWords = 16;
static const float kMaxSub = 1.0 / 60.0;

float D(uint i) { return asfloat(gBuf[c0.y].Load((c1.y + i) * 4)); }
uint DU(uint i) { return gBuf[c0.y].Load((c1.y + i) * 4); }
float Dabs(uint i) { return asfloat(gBuf[c0.y].Load(i * 4)); }

uint hash3(int x, int y, int z, uint s) {
  uint v = uint(x) * 0x8da6b343u ^ uint(y) * 0xd8163841u ^ uint(z) * 0xcb1ab31fu ^ s * 0x9E3779B9u;
  v ^= v >> 16;
  v *= 0x7feb352du;
  v ^= v >> 15;
  v *= 0x846ca68bu;
  v ^= v >> 16;
  return v;
}
float lattice(int x, int y, int z, uint s) { return float(hash3(x, y, z, s) >> 8) * (2.0 / 16777216.0) - 1.0; }
float vnoise(float x, float y, float z, uint s) {
  float fx = floor(x), fy = floor(y), fz = floor(z);
  int ix = int(fx), iy = int(fy), iz = int(fz);
  float u = x - fx, v = y - fy, w = z - fz;
  u = u * u * (3.0 - 2.0 * u);
  v = v * v * (3.0 - 2.0 * v);
  w = w * w * (3.0 - 2.0 * w);
  float x00 = lattice(ix, iy, iz, s), x10 = lattice(ix, iy + 1, iz, s), x01 = lattice(ix, iy, iz + 1, s), x11 = lattice(ix, iy + 1, iz + 1, s);
  x00 = x00 + (lattice(ix + 1, iy, iz, s) - x00) * u;
  x10 = x10 + (lattice(ix + 1, iy + 1, iz, s) - x10) * u;
  x01 = x01 + (lattice(ix + 1, iy, iz + 1, s) - x01) * u;
  x11 = x11 + (lattice(ix + 1, iy + 1, iz + 1, s) - x11) * u;
  float y0 = x00 + (x10 - x00) * v, y1 = x01 + (x11 - x01) * v;
  return y0 + (y1 - y0) * w;
}
float3 turbulenceAccel(float3 p, float time) {
  float strength = D(P_TurbStrength);
  float3 sum = float3(0, 0, 0);
  float amp = 1.0, freq = D(P_TurbFreq), total = 0.0;
  float3 scroll = float3(D(P_TurbScroll), D(P_TurbScroll + 1), D(P_TurbScroll + 2));
  uint oct = DU(P_TurbOctaves);
  for (uint o = 0; o < oct; ++o) {
    float x = (p.x + scroll.x * time) * freq, y = (p.y + scroll.y * time) * freq, z = (p.z + scroll.z * time) * freq;
    sum.x += amp * vnoise(x, y, z, 11 + o);
    sum.y += amp * vnoise(x + 31.4, y + 17.2, z + 5.9, 23 + o);
    sum.z += amp * vnoise(x - 12.7, y + 44.1, z + 27.3, 37 + o);
    total += amp;
    amp *= 0.5;
    freq *= 2.0;
  }
  return sum * (strength / total);
}

float curveEval(uint base, float t) {
  uint n = DU(base);
  if (n == 0) return 1.0;
  bool smoothed = DU(base + 1) != 0;
  float t0 = D(base + 2), v0 = D(base + 3);
  if (t <= t0) return v0;
  float tl = D(base + 2 + 2 * (n - 1)), vl = D(base + 3 + 2 * (n - 1));
  if (t >= tl) return vl;
  uint i = 1;
  while (i + 1 < n && D(base + 2 + 2 * i) < t) ++i;
  float ta = D(base + 2 + 2 * (i - 1)), va = D(base + 3 + 2 * (i - 1));
  float tb = D(base + 2 + 2 * i), vb = D(base + 3 + 2 * i);
  float span = tb - ta;
  if (span <= 0.0) return vb;
  float u = (t - ta) / span;
  if (smoothed) u = u * u * (3.0 - 2.0 * u);
  return va + (vb - va) * u;
}
float4 gradKey(uint i) { uint b = P_Gradient + 1 + 5 * i; return float4(D(b + 1), D(b + 2), D(b + 3), D(b + 4)); }
float4 gradientEval(float t) {
  uint n = DU(P_Gradient);
  if (n == 0) return float4(1, 1, 1, 1);
  if (t <= D(P_Gradient + 1) || n == 1) return gradKey(0);
  if (t >= D(P_Gradient + 1 + 5 * (n - 1))) return gradKey(n - 1);
  uint i = 1;
  while (i + 1 < n && D(P_Gradient + 1 + 5 * i) < t) ++i;
  float ta = D(P_Gradient + 1 + 5 * (i - 1)), tb = D(P_Gradient + 1 + 5 * i);
  float span = tb - ta;
  float u = span > 0.0 ? (t - ta) / span : 1.0;
  return lerp(gradKey(i - 1), gradKey(i), u);
}

struct Particle {
  float3 pos; float age; float3 vel; float life; float4 color; float size, rot, angvel; uint id, hits; float rnd;
};
float SF(uint b, uint o) { return asfloat(gBuf[b].Load(o * 4)); }
Particle loadState(uint o) {
  Particle p;
  uint b = c0.x;
  p.pos = float3(SF(b, o), SF(b, o + 1), SF(b, o + 2));
  p.age = SF(b, o + 3);
  p.vel = float3(SF(b, o + 4), SF(b, o + 5), SF(b, o + 6));
  p.life = SF(b, o + 7);
  p.color = float4(SF(b, o + 8), SF(b, o + 9), SF(b, o + 10), SF(b, o + 11));
  p.size = SF(b, o + 12);
  p.rot = SF(b, o + 13);
  p.angvel = SF(b, o + 14);
  p.id = gBuf[b].Load((o + 15) * 4);
  p.hits = gBuf[b].Load((o + 16) * 4);
  p.rnd = SF(b, o + 17);
  return p;
}
void storeState(uint o, Particle p) {
  uint b = c0.x;
  gBuf[b].Store3(o * 4, asuint(p.pos));
  gBuf[b].Store((o + 3) * 4, asuint(p.age));
  gBuf[b].Store3((o + 4) * 4, asuint(p.vel));
  gBuf[b].Store((o + 7) * 4, asuint(p.life));
  gBuf[b].Store4((o + 8) * 4, asuint(p.color));
  gBuf[b].Store((o + 12) * 4, asuint(p.size));
  gBuf[b].Store((o + 13) * 4, asuint(p.rot));
  gBuf[b].Store((o + 14) * 4, asuint(p.angvel));
  gBuf[b].Store((o + 15) * 4, p.id);
  gBuf[b].Store((o + 16) * 4, p.hits);
  gBuf[b].Store((o + 17) * 4, asuint(p.rnd));
}

// EffectInstance::advance: true when the particle died. `sbase` = absolute float index of the step block (attractor positions).
bool advanceParticle(inout Particle p, float hFull, float tNow, uint sbase) {
  float room = p.life - p.age;
  bool dies = hFull >= room;
  float h = dies ? max(room, 0.0) : hFull;
  float turb = D(P_TurbStrength);
  uint attCount = DU(P_AttCount);
  uint colMode = DU(P_ColMode);
  bool needsSub = turb != 0.0 || attCount > 0 || colMode != 0;
  int n = needsSub ? max(1, int(ceil(h / kMaxSub - 1e-4))) : 1;
  float hs = h / float(n);
  float drag = D(P_Drag);
  float3 gravity = float3(D(P_Gravity), D(P_Gravity + 1), D(P_Gravity + 2));
  bool dead = false;
  for (int s = 0; s < n && !dead; ++s) {
    float t0 = p.age / p.life, t1 = (p.age + hs) / p.life;
    float3 a = gravity;
    if (turb != 0.0) a += turbulenceAccel(p.pos, tNow + float(s) * hs);
    if (attCount > 0) {
      float3 aa = float3(0, 0, 0);
      bool kill = false;
      for (uint i = 0; i < attCount; ++i) {
        uint ab = P_Att + 4 * i;
        float strength = D(ab), radius = D(ab + 1), swirl = D(ab + 2), killR = D(ab + 3);
        uint sb = sbase + 4 + 3 * i;
        float3 dv = float3(Dabs(sb), Dabs(sb + 1), Dabs(sb + 2)) - p.pos;
        float dist = length(dv);
        if (killR > 0.0 && dist < killR) kill = true;
        float w = radius > 0.0 ? max(0.0, 1.0 - dist / radius) : 1.0 / (1.0 + dist * dist);
        if (w <= 0.0 || dist < 1e-6) continue;
        float inv = 1.0 / dist;
        aa += strength * w * dv * inv;
        if (swirl != 0.0) aa += float3(swirl * w * (-dv.z * inv), 0.0, swirl * w * (dv.x * inv));
      }
      a += aa;
      if (kill) { dead = true; break; }
    }
    float3 np, nv;
    if (drag > 1e-6) {
      float e = exp(-drag * hs);
      float3 vt = a / drag;
      np = p.pos + vt * hs + (p.vel - vt) * (1.0 - e) / drag;
      nv = vt + (p.vel - vt) * e;
    } else {
      np = p.pos + p.vel * hs + 0.5 * a * hs * hs;
      nv = p.vel + a * hs;
    }
    if (DU(P_SpeedCurve) != 0) {
      float sc = 0.5 * (curveEval(P_SpeedCurve, t0) + curveEval(P_SpeedCurve, t1));
      np = p.pos + (np - p.pos) * sc;
    }
    if (colMode == 1) {
      float3 cn = float3(D(P_ColNormal), D(P_ColNormal + 1), D(P_ColNormal + 2));
      float off = D(P_ColOffset), rad = D(P_ColRadius);
      float d0 = dot(cn, p.pos) - off - rad, d1 = dot(cn, np) - off - rad;
      if (d0 >= 0.0 && d1 < 0.0) {
        float f = d0 / (d0 - d1);
        float3 hit = p.pos + (np - p.pos) * f;
        float vn = dot(nv, cn);
        if (vn < 0.0) {
          float bounce = D(P_ColBounce), friction = D(P_ColFriction);
          float an = abs(dot(a, cn));
          float rest = 2.0 * an * hs + 0.05;
          float speedIn = -vn;
          float3 vtan = nv - cn * vn;
          if (speedIn * (1.0 + bounce) <= rest || speedIn <= rest) {
            float damp = max(0.0, 1.0 - friction * hs * 10.0);
            nv = vtan * damp;
          } else {
            float damp = 1.0 - clamp(friction, 0.0, 1.0);
            nv = vtan * damp - cn * vn * bounce;
            p.hits++;
            p.age += D(P_ColLifeLoss) * p.life;
            p.pos = hit;
            uint maxHits = DU(P_ColMaxHits);
            if (DU(P_ColKill) != 0 || (maxHits != 0 && p.hits >= maxHits)) dead = true;
          }
          float rem = hs * (1.0 - f);
          np = hit + nv * rem;
          float pen = dot(cn, np) - off - rad;
          if (pen < 0.0) np -= cn * pen;
        }
      }
    }
    p.pos = np;
    p.vel = nv;
    float spin = DU(P_SpinCurve) == 0 ? 1.0 : curveEval(P_SpinCurve, 0.5 * (t0 + t1));
    p.rot += p.angvel * spin * hs;
    p.age += hs;
  }
  if (dies || dead) {
    p.age = p.life;
    return true;
  }
  return false;
}

[numthreads(64, 1, 1)]
void ParticleSimCS(uint3 gid : SV_DispatchThreadID) {
  const uint i = gid.x, mode = c1.x, stepOff = c1.z, capacity = c0.w;
  if (mode == 0) {
    if (i >= capacity) return;
    Particle p = loadState(i * kStateWords);
    if (p.age >= p.life) return;
    advanceParticle(p, Dabs(stepOff), Dabs(stepOff + 1), stepOff);
    storeState(i * kStateWords, p);
  } else if (mode == 1) {
    if (i >= c1.w) return;
    uint so = stepOff + kStepWords + i * kSpawnWords;
    uint slot = gBuf[c0.y].Load(so * 4);
    float adv = Dabs(so + 1), tNow = Dabs(so + 2);
    Particle p;
    p.pos = float3(Dabs(so + 3), Dabs(so + 4), Dabs(so + 5));
    p.age = Dabs(so + 6);
    p.vel = float3(Dabs(so + 7), Dabs(so + 8), Dabs(so + 9));
    p.life = Dabs(so + 10);
    p.color = float4(Dabs(so + 11), Dabs(so + 12), Dabs(so + 13), Dabs(so + 14));
    p.size = Dabs(so + 15); p.rot = Dabs(so + 16); p.angvel = Dabs(so + 17);
    p.id = gBuf[c0.y].Load((so + 18) * 4); p.hits = gBuf[c0.y].Load((so + 19) * 4); p.rnd = Dabs(so + 20);
    if (adv > 0.0) advanceParticle(p, adv, tNow, stepOff);
    storeState(slot * kStateWords, p);
  } else if (mode == 3) {
    if (i >= capacity) return;
    for (uint k = 0; k < kStateWords; ++k) gBuf[c0.x].Store((i * kStateWords + k) * 4, 0);
  } else {
    if (i >= capacity) return;
    Particle p = loadState(i * kStateWords);
    uint o = i * kInstanceWords, b = c0.z;
    if (p.age >= p.life) {
      gBuf[b].Store4(o * 4, uint4(0, 0, 0, 0));
      gBuf[b].Store4((o + 4) * 4, uint4(0, 0, 0, 0));
      gBuf[b].Store4((o + 8) * 4, uint4(0, 0, 0, 0));
      gBuf[b].Store4((o + 12) * 4, uint4(0, 0, 0, 0));
      return;
    }
    float t = clamp(p.age / p.life, 0.0, 1.0);
    float size = p.size * curveEval(P_SizeCurve, t);
    float4 tint = float4(D(P_Tint), D(P_Tint + 1), D(P_Tint + 2), D(P_Tint + 3));
    float4 color = p.color * gradientEval(t) * tint;
    float3 pos = p.pos, vel = p.vel;
    if (DU(P_Local) != 0) {
      float4 m0 = float4(D(P_World), D(P_World + 1), D(P_World + 2), D(P_World + 3));
      float4 m1 = float4(D(P_World + 4), D(P_World + 5), D(P_World + 6), D(P_World + 7));
      float4 m2 = float4(D(P_World + 8), D(P_World + 9), D(P_World + 10), D(P_World + 11));
      float4 m3 = float4(D(P_World + 12), D(P_World + 13), D(P_World + 14), D(P_World + 15));
      pos = (m0 * p.pos.x + m1 * p.pos.y + m2 * p.pos.z + m3).xyz;
      vel = (m0 * p.vel.x + m1 * p.vel.y + m2 * p.vel.z).xyz;
    }
    uint cols = DU(P_FlipCols), rows = DU(P_FlipRows), frames = cols * rows;
    float frame = 0.0;
    if (frames > 1) {
      float fps = D(P_FlipFps);
      float x = p.age * fps, fr = float(frames);
      frame = fps > 0.0 ? x - fr * floor(x / fr) : min(t * fr, fr - 0.001);
    }
    gBuf[b].Store4(o * 4, asuint(float4(pos, size)));
    gBuf[b].Store4((o + 4) * 4, asuint(color));
    gBuf[b].Store4((o + 8) * 4, asuint(float4(vel, p.rot)));
    gBuf[b].Store4((o + 12) * 4, asuint(float4(frame, 0, 0, 0)));
  }
}
)";

// Particle quads (own source so that a problem here cannot take the mesh shaders down): mirrors shaders/particle.vert + particle.frag. Root constants =
// ParticleConstants (render/particle_view.h), read as c[0..5]; the scene block is the root SRV at t0/space1 like in kMeshHlsl.
const char* kParticleHlsl = R"(
Texture2D<float4> gTextures[4096] : register(t0, space0);
ByteAddressBuffer gScene : register(t0, space1);
SamplerState sClamp  : register(s0);
SamplerState sRepeat : register(s1);
SamplerState sMirror : register(s2);
cbuffer PC : register(b0) { uint4 c[7]; };
static const uint kCamera = 4, kCameraFwd = 5;
float4 S(uint i) { return asfloat(gScene.Load4(i * 16)); }
float mf(uint i) { return asfloat(c[i >> 2][i & 3]); }

float4 transform(uint first, float3 w) { return S(first) * w.x + S(first + 1) * w.y + S(first + 2) * w.z + S(first + 3); }

struct PVIn { float4 ps : POSITION; float4 col : COLOR; float4 vr : TEXCOORD1; float4 fr : TEXCOORD2; uint vid : SV_VertexID; };
struct PVOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR; nointerpolation float frame : TEXCOORD1; float3 world : TEXCOORD2; };
static const float2 kCorner[6] = { float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1) };
PVOut ParticleVS(PVIn i) {
  float2 q = kCorner[i.vid];
  float3 right = float3(mf(0), mf(1), mf(2)), up = float3(mf(4), mf(5), mf(6));
  uint flags = c[3].w;
  float3 center = i.ps.xyz;
  float size = i.ps.w;
  float3 offs;
  if ((flags & 4u) != 0u) {
    float3 v = i.vr.xyz;
    float sp = length(v);
    float3 axis = sp > 1e-4 ? v / sp : up;
    float3 toCam = (flags & 1u) != 0u ? S(kCameraFwd).xyz : center - S(kCamera).xyz;
    float3 side = cross(axis, toCam);
    float sl = length(side);
    side = sl > 1e-6 ? side / sl : right;
    float len = size * mf(14) + sp * mf(13);
    offs = axis * (q.y * 0.5 * len) + side * (q.x * 0.5 * size);
  } else {
    float cs = cos(i.vr.w), sn = sin(i.vr.w);
    float2 r = float2(cs * q.x - sn * q.y, sn * q.x + cs * q.y) * (0.5 * size);
    offs = right * r.x + up * r.y;
  }
  PVOut o;
  o.world = center + offs;
  o.pos = transform(0, o.world);
  o.uv = float2(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
  o.col = i.col;
  o.frame = i.fr.x;
  return o;
}
float pLinearDepth(float z) {
  float n = mf(3), f = mf(7);
  return (c[3].w & 1u) != 0u ? n + z * (f - n) : n * f / (f - z * (f - n));
}
float4 pSprite(float2 uv, float frame) {
  uint tex = c[2].x;
  if (tex == 0xFFFFFFFFu) {
    float2 p = uv * 2.0 - 1.0;
    float d = (c[3].w & 16u) != 0u ? p.x * p.x : dot(p, p);  // ribbons: fade across the width only
    float a = d >= 1.0 ? 0.0 : (1.0 - d) * (1.0 - d);
    return float4(1.0, 1.0, 1.0, a);
  }
  uint cols = max(c[2].z, 1u), rows = max(c[2].w, 1u), n = cols * rows;
  if (n <= 1u) return gTextures[NonUniformResourceIndex(tex)].Sample(sClamp, uv);
  float f0 = floor(frame);
  float t = frame - f0;
  uint a = uint(max(f0, 0.0)) % n, b = (a + 1u) % n;
  float2 cell = 1.0 / float2(cols, rows);
  float4 ca = gTextures[NonUniformResourceIndex(tex)].Sample(sClamp, (uv + float2(a % cols, a / cols)) * cell);
  if (t <= 0.0) return ca;
  float4 cb = gTextures[NonUniformResourceIndex(tex)].Sample(sClamp, (uv + float2(b % cols, b / cols)) * cell);
  return lerp(ca, cb, t);
}
// ---- lit particles: shaded as a camera-facing sphere with the scene block's lights (mirrors shade() in shaders/particle.frag) ----
static const float PI = 3.14159265359;
static const uint kCounts = 9, kEnvTop = 6, kEnvHorizon = 7, kEnvGround = 8, kEnvParams = 12, kEnvSH = 13, kLights = 84, kLightStride = 4;
float3 shCoef(uint i) {
  float3 r;
  [unroll] for (uint c = 0; c < 3; ++c) { uint k = 3 * i + c; r[c] = S(kEnvSH + (k >> 2))[k & 3]; }
  return r;
}
float3 shIrradiance(float3 n) {
  return shCoef(0) * 0.282095 + shCoef(1) * (0.488603 * n.y) + shCoef(2) * (0.488603 * n.z) + shCoef(3) * (0.488603 * n.x) +
         shCoef(4) * (1.092548 * n.x * n.y) + shCoef(5) * (1.092548 * n.y * n.z) + shCoef(6) * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
         shCoef(7) * (1.092548 * n.x * n.z) + shCoef(8) * (0.546274 * (n.x * n.x - n.y * n.y));
}
float3 ambientLight(float3 n) {
  uint4 ep = asuint(S(kEnvParams));
  if ((ep.w & 1u) != 0u) {
    float rot = S(kEnvParams).z, cs = cos(rot), sn = sin(rot);
    return max(shIrradiance(float3(cs * n.x - sn * n.z, n.y, sn * n.x + cs * n.z)), 0.0);
  }
  float t = clamp(n.y, -1.0, 1.0);
  return t >= 0.0 ? lerp(S(kEnvHorizon).rgb, S(kEnvTop).rgb, sqrt(t)) : lerp(S(kEnvHorizon).rgb, S(kEnvGround).rgb, sqrt(-t));
}
float3 pShade(float3 albedo, float2 uv, float3 world) {
  float2 p = uv * 2.0 - 1.0;
  p.y = -p.y;
  float r2 = min(dot(p, p), 1.0);
  float3 right = float3(mf(0), mf(1), mf(2)), up = float3(mf(4), mf(5), mf(6));
  float3 V = (c[3].w & 1u) != 0u ? -S(kCameraFwd).xyz : normalize(S(kCamera).xyz - world);
  float3 N = normalize(right * p.x + up * p.y + V * sqrt(1.0 - r2));
  float3 Lo = float3(0, 0, 0);
  uint count = asuint(S(kCounts).x);
  for (uint i = 0; i < count; ++i) {
    uint lb = kLights + i * kLightStride;
    float4 l0 = S(lb), l1 = S(lb + 1), l2 = S(lb + 2), l3 = S(lb + 3);
    uint type = uint(l1.w + 0.5);
    float3 L;
    float att = 1.0;
    if (type == 0u) {
      L = -l1.xyz;
    } else {
      float3 d = l0.xyz - world;
      float dist2 = max(dot(d, d), 1e-4);
      L = d * rsqrt(dist2);
      att = 1.0 / dist2;
      if (l0.w > 0.0) { float r = dist2 / (l0.w * l0.w); float w = clamp(1.0 - r * r, 0.0, 1.0); att *= w * w; }
      if (type == 2u) { float cd = dot(l1.xyz, -L); float s = clamp(cd * l3.x + l3.y, 0.0, 1.0); att *= s * s; }
    }
    float nl = clamp((dot(N, L) + 0.5) / 1.5, 0.0, 1.0);
    Lo += l2.rgb * (att * nl);
  }
  return albedo * (Lo / PI + ambientLight(N));
}
float4 ParticlePS(PVOut i) : SV_Target {
  float4 col = pSprite(i.uv, i.frame) * i.col;
  if ((c[3].w & 8u) != 0u) col.rgb = pShade(col.rgb, i.uv, i.world);
  float fade = 1.0;
  if (mf(12) > 0.0 && c[2].y != 0xFFFFFFFFu) {
    float scene = gTextures[NonUniformResourceIndex(c[2].y)].Load(int3(int2(i.pos.xy), 0)).r;
    fade = clamp((pLinearDepth(scene) - pLinearDepth(i.pos.z)) / mf(12), 0.0, 1.0);
  }
  return (c[3].w & 2u) != 0u ? col * fade : float4(col.rgb, col.a * fade);
}

)";

// Root constants = DrawConstants (24 dwords, render/scene_view.h) read as uint4 c[6] (the depth pre-pass uses PrepassConstants: 26 dwords, c[7]); the scene block (layout:
// render/scene_view.h, namespace sceneblock) is the root SRV at t0/space1. The wrap mode picks one of the three static
// samplers per material. Mirrors shaders/mesh.vert + mesh.frag + shadow.* (GLSL).
const char* kMeshHlsl = R"(
Texture2D<float4> gTextures[4096] : register(t0, space0);
ByteAddressBuffer gScene : register(t0, space1);
SamplerState sClamp  : register(s0);
SamplerState sRepeat : register(s1);
SamplerState sMirror : register(s2);
cbuffer PC : register(b0) { uint4 c[7]; };

static const float PI = 3.14159265359;
static const uint kCamera = 4, kCameraFwd = 5, kEnvTop = 6, kEnvHorizon = 7, kEnvGround = 8, kCounts = 9, kShadowParams = 10, kSplits = 11,
                  kEnvParams = 12, kEnvSH = 13, kSkyInv = 20, kShadowVP = 24, kTileParams = 64, kTileRects = 74, kLights = 84, kLightStride = 4,
                  kPost = 148, kMotion = 149, kWind = 157, kSky = 161, kMaterials = 175, kMaterialStride = 6;

float4 S(uint i) { return asfloat(gScene.Load4(i * 16)); }
uint4 SU(uint i) { return gScene.Load4(i * 16); }
float mf(uint i) { return asfloat(c[i >> 2][i & 3]); }

struct VIn  { float3 pos : POSITION; float3 nrm : NORMAL; float2 uv : TEXCOORD0; };
struct VInS { float3 pos : POSITION; float3 nrm : NORMAL; float2 uv : TEXCOORD0; uint4 joints : BLENDINDICES; float4 weights : BLENDWEIGHT; };
struct VOut { float4 pos : SV_Position; float3 world : TEXCOORD1; float3 nrm : NORMAL; float2 uv : TEXCOORD0; };

float3 model_pos(float3 p) {
  float3 c0 = float3(mf(0), mf(1), mf(2)), c1 = float3(mf(3), mf(4), mf(5)), c2 = float3(mf(6), mf(7), mf(8)), c3 = float3(mf(9), mf(10), mf(11));
  return c0 * p.x + c1 * p.y + c2 * p.z + c3;
}
float4 transform(uint first, float3 w) { return S(first) * w.x + S(first + 1) * w.y + S(first + 2) * w.z + S(first + 3); }

// Vertex sway in the global wind (mirrors windSway in shaders/mesh.vert): uv.y = stiffness, uv.x within the palette block = phase.
float3 wind_sway(float3 world, float2 uv, uint material) {
  uint mb = kMaterials + material * kMaterialStride;
  float k = S(mb + 5).z;
  if ((SU(mb + 4).y & 64u) == 0u || k <= 0.0) return world;
  float4 w0 = S(kWind), w1 = S(kWind + 1), w2 = S(kWind + 2);
  float t = w1.w;
  float stiff = saturate((uv.y * 8.0 - 0.5) / 7.0);
  float phase = saturate((frac(uv.x * 8.0) * 8.0 - 1.0) / 6.0);
  float4 w3 = S(kWind + 3);
  float2 d = w0.xy;
  float s = w0.w;
  float g = 0.5 + 0.5 * sin(dot(d, world.xz) * w1.z - t * w1.y);
  g *= g;
  float tm = 1.0;
  uint mnx = asuint(w2.z), mnz = asuint(w2.w);
  if (mnx != 0u && mnz != 0u) {  // shelter map (see shaders/mesh.vert)
    uint mbase = asuint(w3.w);
    float2 q = clamp((world.xz - w3.xy) / w3.z - 0.5, float2(0.0, 0.0), float2(float(mnx - 1u), float(mnz - 1u)));
    uint2 i0 = uint2(floor(q));
    float2 fr = q - float2(i0);
    uint2 i1 = min(i0 + 1u, uint2(mnx - 1u, mnz - 1u));
    uint ia = i0.y * mnx + i0.x, ib = i0.y * mnx + i1.x, ic = i1.y * mnx + i0.x, ie = i1.y * mnx + i1.x;
    float4 va = S(mbase + (ia >> 1u)), vb = S(mbase + (ib >> 1u)), vc = S(mbase + (ic >> 1u)), ve = S(mbase + (ie >> 1u));
    float2 ma = (ia & 1u) == 0u ? va.xy : va.zw, mb2 = (ib & 1u) == 0u ? vb.xy : vb.zw, mc = (ic & 1u) == 0u ? vc.xy : vc.zw, me = (ie & 1u) == 0u ? ve.xy : ve.zw;
    d = lerp(lerp(ma, mb2, fr.x), lerp(mc, me, fr.x), fr.y);
    tm = length(d);
  }
  float2 w = d * s * (1.0 + w1.x * (g * 2.0 - 1.0));
  float2 tp = world.xz * w2.y;
  float ph = phase * 6.2831853;
  w += float2(sin(tp.x * 1.7 + t * 1.9 + ph + sin(tp.y)), sin(tp.y * 1.3 - t * 1.4 + ph + sin(tp.x * 0.8))) * w2.x * s * tm;
  float f = stiff * stiff * k;
  return world + float3(w.x * f, -0.2 * length(w) * f, w.y * f);
}

// Linear-blend skinning (mirrors skin() in shaders/mesh.vert): the palette (3 float4 per joint = rows of jointWorld * inverseBind) starts at
// float4 `base`; returns the world position, `n` the blended normal (rotation part only).
float3 skin_world(uint base, VInS i, out float3 n) {
  float4 ph = float4(i.pos, 1.0);
  float3 w = float3(0, 0, 0);
  n = float3(0, 0, 0);
  [unroll] for (uint k = 0; k < 4; ++k) {
    uint j = base + i.joints[k] * 3;
    float4 r0 = S(j), r1 = S(j + 1), r2 = S(j + 2);
    float wt = i.weights[k];
    w += wt * float3(dot(r0, ph), dot(r1, ph), dot(r2, ph));
    n += wt * float3(dot(r0.xyz, i.nrm), dot(r1.xyz, i.nrm), dot(r2.xyz, i.nrm));
  }
  return w;
}

VOut VSMain(VIn i) {
  VOut o;
  o.world = wind_sway(model_pos(i.pos), i.uv, c[5].y);
  o.pos = transform(0, o.world);
  float3 n0 = float3(mf(12), mf(13), mf(14)), n1 = float3(mf(15), mf(16), mf(17)), n2 = float3(mf(18), mf(19), mf(20));
  o.nrm = n0 * i.nrm.x + n1 * i.nrm.y + n2 * i.nrm.z;
  o.uv = i.uv;
  return o;
}

VOut VSMainSkin(VInS i) {  // palette offset: DrawConstants.tile (word 22)
  VOut o;
  float3 n;
  o.world = skin_world(SU(kPost).w + c[5].z, i, n);
  o.pos = transform(0, o.world);
  o.nrm = n;
  o.uv = i.uv;
  return o;
}

float4 Tex(uint slot, float2 uv, float2 dx, float2 dy, uint wrap) {
  uint ti = NonUniformResourceIndex(slot);
  if (wrap == 1) return gTextures[ti].SampleGrad(sClamp, uv, dx, dy);
  if (wrap == 2) return gTextures[ti].SampleGrad(sMirror, uv, dx, dy);
  return gTextures[ti].SampleGrad(sRepeat, uv, dx, dy);
}

float3 envRotate(float3 d) {
  float rot = S(kEnvParams).z, cs = cos(rot), sn = sin(rot);
  return float3(cs * d.x - sn * d.z, d.y, sn * d.x + cs * d.z);
}
float2 equirect(float3 d) { return float2(atan2(d.x, -d.z) / (2.0 * PI) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / PI); }
float shc(uint i, uint ch) { uint k = 3 * i + ch; return S(kEnvSH + (k >> 2))[k & 3]; }
float3 shCoef(uint i) { return float3(shc(i, 0), shc(i, 1), shc(i, 2)); }
float3 shIrradiance(float3 n) {
  return shCoef(0) * 0.282095 + shCoef(1) * (0.488603 * n.y) + shCoef(2) * (0.488603 * n.z) + shCoef(3) * (0.488603 * n.x) +
         shCoef(4) * (1.092548 * n.x * n.y) + shCoef(5) * (1.092548 * n.y * n.z) + shCoef(6) * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
         shCoef(7) * (1.092548 * n.x * n.z) + shCoef(8) * (0.546274 * (n.x * n.x - n.y * n.y));
}
float3 gradient(float3 d, float rough) {
  float t = clamp(d.y, -1.0, 1.0);
  float3 g = t >= 0.0 ? lerp(S(kEnvHorizon).rgb, S(kEnvTop).rgb, sqrt(t)) : lerp(S(kEnvHorizon).rgb, S(kEnvGround).rgb, sqrt(-t));
  float3 avg = (S(kEnvTop).rgb + S(kEnvHorizon).rgb + S(kEnvGround).rgb) * (1.0 / 3.0);
  return lerp(g, avg, rough * rough);
}
// ---- physical sky (Lumina; render/scene_view.h SkyFrame). Mirrors the sky block of shaders/mesh.frag + sky.frag ----------------------
bool skyOn() { return (SU(kSky + 1).w & 1u) != 0u; }
float2 skyUV(float3 d) {
  float lat = asin(clamp(d.y, -1.0, 1.0));
  float x = sqrt(abs(lat) / (0.5 * PI));
  return float2(atan2(d.x, -d.z) / (2.0 * PI) + 0.5, 0.5 + 0.5 * (lat < 0.0 ? -x : x));
}
float4 aerialAlong(float3 dir, float len) {
  float dist = len * S(kSky + 4).z;
  float2 uv = skyUV(dir);
  const float N = 32.0, SL = 16.0;
  float u = clamp(uv.x, 0.5 / N, 1.0 - 0.5 / N), w = clamp(uv.y, 0.5 / N, 1.0 - 0.5 / N);
  float sl = sqrt(min(dist / S(kSky + 4).w, 1.0)) * SL - 1.0;
  float s0 = floor(sl), f = sl - s0;
  uint slot = SU(kSky + 4).y;
  float4 a = s0 < 0.0 ? float4(0.0, 0.0, 0.0, 1.0) : gTextures[NonUniformResourceIndex(slot)].SampleLevel(sClamp, float2((s0 + u) / SL, w), 0.0);
  float4 b = gTextures[NonUniformResourceIndex(slot)].SampleLevel(sClamp, float2((min(s0 + 1.0, SL - 1.0) + u) / SL, w), 0.0);
  return lerp(a, b, f);
}
float3 aerial(float3 col, float3 wpos) {
  if (!skyOn()) return col;
  float3 v = wpos - S(kCamera).xyz;
  float len = length(v);
  if (len < 1e-4) return col;
  float4 r = aerialAlong(v / len, len);
  return col * r.a + r.rgb;
}
float skyHash(float3 p) { p = frac(p * 0.1031); p += dot(p, p.zyx + 31.32); return frac((p.x + p.y) * p.z); }
float skyNoise(float3 p) {
  float3 i = floor(p), f = frac(p);
  f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(lerp(skyHash(i), skyHash(i + float3(1, 0, 0)), f.x), lerp(skyHash(i + float3(0, 1, 0)), skyHash(i + float3(1, 1, 0)), f.x), f.y),
              lerp(lerp(skyHash(i + float3(0, 0, 1)), skyHash(i + float3(1, 0, 1)), f.x), lerp(skyHash(i + float3(0, 1, 1)), skyHash(i + float3(1, 1, 1)), f.x), f.y), f.z);
}
float3 skyStars(float3 e, float tw) {
  float3 q = e * 180.0, c = floor(q);
  if (skyHash(c) > 0.03) return float3(0.0, 0.0, 0.0);
  float3 o = float3(skyHash(c + 17.1), skyHash(c + 41.7), skyHash(c + 73.3)) * 0.6 + 0.2;
  float3 p = normalize(c + o);
  float3 dv = e - p;
  float b = exp(-dot(dv, dv) / (0.0011 * 0.0011));
  float mag = pow(skyHash(c + 5.3), 10.0) * 30.0 + 0.3;
  float3 tint = lerp(float3(1.0, 0.82, 0.62), float3(0.72, 0.82, 1.0), skyHash(c + 9.9));
  float t = S(kSky + 3).w, h1 = skyHash(c + 2.7), h2 = skyHash(c + 8.1);
  float flicker = 1.0 + tw * (0.6 * sin(t * (5.0 + 6.0 * h1) + 6.283 * h2) + 0.4 * sin(t * (11.0 + 9.0 * h2) + 6.283 * h1));
  return tint * (b * mag * 0.01 * max(flicker, 0.0));
}
float3 skyNight(float3 d) {
  float3 e = float3(dot(S(kSky + 5).xyz, d), dot(S(kSky + 6).xyz, d), dot(S(kSky + 7).xyz, d));
  float cz = max(d.y, 0.0);
  float X = 1.0 / (cz + 0.025 * exp(-11.0 * cz));
  float ext = exp(-0.22 * max(S(kSky + 13).w, 0.0) * X);
  if (ext < 1e-4) return float3(0.0, 0.0, 0.0);
  float3 col = skyStars(e, 0.15 + 0.45 * (1.0 - smoothstep(0.05, 0.5, cz)));
  const float3 ngp = float3(-0.86767, -0.19808, 0.45598), gcen = float3(-0.05488, -0.87344, -0.48383);
  float sb = dot(e, ngp), bulge = exp((dot(e, gcen) - 1.0) * 5.0);
  float band = exp(-sb * sb / (2.0 * 0.11 * 0.11));
  if (band > 0.002 || bulge > 0.01) {
    float n = 0.5 * skyNoise(e * 7.0) + 0.3 * skyNoise(e * 15.0) + 0.2 * skyNoise(e * 31.0);
    float glow = band * (0.3 + 0.7 * n) * (0.4 + 1.6 * bulge) + 0.25 * bulge * exp(-sb * sb / (2.0 * 0.25 * 0.25));
    float lane = exp(-sb * sb / (2.0 * 0.035 * 0.035)) * smoothstep(0.35, 0.75, skyNoise(e * 11.0 + 3.1));
    glow *= 1.0 - 0.75 * lane * min(0.5 + bulge, 1.0);
    col += lerp(float3(0.62, 0.72, 1.0), float3(1.0, 0.85, 0.66), bulge) * (glow * 0.004);
  }
  return col * ext;
}
float3 skyBackground(float3 d, float discs) {
  uint vs = SU(kSky + 4).x;
  float2 uv = skyUV(d);
  uv.y = clamp(uv.y, 0.5 + 0.5 / 108.0, 1.0 - 0.5 / 108.0);  // below the horizon: the horizon colour, darkening towards the ground
  float3 col = gTextures[NonUniformResourceIndex(vs)].SampleLevel(sRepeat, uv, 0.0).rgb * (1.0 - 0.65 * smoothstep(0.0, 0.2, -d.y));
  float horizon = smoothstep(-0.01, 0.02, d.y);
  float sb = S(kSky + 5).w;
  if (sb > 0.0 && discs > 0.0) col += skyNight(d) * (sb * horizon * discs);
  float3 m = S(kSky + 2).xyz;
  float mc = S(kSky + 2).w, dm = dot(d, m);
  if (dm > mc && discs > 0.0) {
    float sr2 = 1.0 - mc * mc;
    float3 t = d - m * dm;
    float x2 = clamp(dot(t, t) / sr2, 0.0, 1.0);
    float3 n = t * rsqrt(sr2) - m * sqrt(1.0 - x2);
    col = lerp(col, col * 0.2 + S(kSky + 3).rgb * (0.02 + max(dot(n, S(kSky).xyz), 0.0)) * horizon, discs);
  }
  float3 s = S(kSky).xyz;
  float sc = S(kSky).w, ds = dot(d, s);
  if (ds > sc && discs > 0.0) {
    float x2 = clamp((1.0 - ds * ds) / (1.0 - sc * sc), 0.0, 1.0);
    col += S(kSky + 1).rgb * (1.0 - 0.6 * (1.0 - sqrt(1.0 - x2))) * (horizon * discs);
  }
  return col;
}

// ---- clouds (twins of sky.frag / mesh.frag; sky/clouds.h, SkyFrame [8..13]) ----
float4 cloudNoise(float2 xz, float lod) {
  return gTextures[NonUniformResourceIndex(SU(kSky + 8).w)].SampleLevel(sRepeat, (xz + S(kSky + 10).xy) * S(kSky + 9).z, lod);
}
float cloudShapeN(float4 n) {
  float cov = S(kSky + 8).y;
  return clamp((n.r - (1.0 - cov)) / max(cov, 0.05), 0.0, 1.0);
}
static const float kEarthR = 6360000.0;
float cloudAlt(float3 p) { float2 r = p.xz - S(kCamera).xz; return p.y + dot(r, r) * (0.5 / kEarthR); }
float2 cloudShellRoots(float3 ro, float3 d, float H) {
  float k = dot(d.xz, d.xz) * (0.5 / kEarthR), c = ro.y - H;
  if (k < 1e-12) { float t = abs(d.y) > 1e-6 ? -c / d.y : -1.0; return float2(t, t); }
  float disc = d.y * d.y - 4.0 * k * c;
  if (disc < 0.0) return float2(-1.0, -1.0);
  float q = sqrt(disc);
  return float2((-d.y - q) / (2.0 * k), (-d.y + q) / (2.0 * k));
}
float cloudGround(float3 ro, float3 d) { float2 g = cloudShellRoots(ro, d, 0.0); return ro.y > 0.0 && g.x > 0.0 ? g.x : 1e30; }
float2 cloudShellSpan(float3 ro, float3 d, float lo, float hi) {
  float2 a = cloudShellRoots(ro, d, lo), b = cloudShellRoots(ro, d, hi), r;
  if (ro.y < lo) r = float2(max(a.y, 0.0), b.y);
  else if (ro.y < hi) r = float2(0.0, a.x > 0.0 ? min(a.x, b.y) : b.y);
  else if (b.x <= 0.0) r = float2(0.0, -1.0);
  else r = float2(b.x, a.x > 0.0 ? a.x : b.y);
  r.y = min(r.y, cloudGround(ro, d));
  return r;
}
float4 cloudType() {
  float t = clamp(S(kSky + 12).w, 0.0, 3.0);
  const float4 r0 = float4(0.12, 0.10, 0.25, 0.0), r1 = float4(0.20, 0.30, 0.55, 0.0), r2 = float4(0.0, 1.0, 0.80, 0.0), r3 = float4(0.35, 0.65, 0.60, 1.0);
  return t < 1.0 ? lerp(r0, r1, t) : t < 2.0 ? lerp(r1, r2, t - 1.0) : lerp(r2, r3, t - 2.0);
}
float cloudColumn(float sh) {
  if (sh <= 0.0) return 0.0;
  float4 tp = cloudType();
  float x = min(sh / 0.25, 1.0);
  return min(tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh, 1.0);
}
float cloudShadow(float3 P, float3 L) {
  if (!skyOn() || S(kSky + 8).x < 0.5 || S(kSky + 9).w <= 0.0 || L.y <= 0.02) return 1.0;
  float t = (S(kSky + 9).x + 0.5 * S(kSky + 9).y - P.y) / L.y;
  if (t < 0.0) return 1.0;
  float3 p = P + L * t;
  float sh = cloudShapeN(cloudNoise(p.xz, 2.0));
  return lerp(1.0, exp(-cloudColumn(sh) * S(kSky + 8).z * S(kSky + 9).y * 0.15), S(kSky + 9).w);
}
bool cloud3DOn() { return SU(kSky + 11).w != 0xFFFFFFFFu; }
float4 cloud3D(float3 p) {
  uint slot = SU(kSky + 11).w;
  float3 q = frac(p) * 32.0;
  float zf = q.z - 0.5, z0 = floor(zf), fz = zf - z0;
  int s0 = int(z0) & 31, s1 = (int(z0) + 1) & 31;
  const float2 inv = float2(1.0 / 272.0, 1.0 / 136.0);
  float2 a = (float2(float(s0 % 8), float(s0 / 8)) * 34.0 + 1.0 + q.xy) * inv;
  float2 b = (float2(float(s1 % 8), float(s1 / 8)) * 34.0 + 1.0 + q.xy) * inv;
  return lerp(gTextures[NonUniformResourceIndex(slot)].SampleLevel(sClamp, a, 0.0), gTextures[NonUniformResourceIndex(slot)].SampleLevel(sClamp, b, 0.0), fz);
}
float cloudSigma(float3 p, float lod, bool full) {
  float base = S(kSky + 9).x, thick = S(kSky + 9).y;
  float h = (cloudAlt(p) - base) / thick;
  if (h <= 0.0 || h >= 1.0) return 0.0;
  float4 tp = cloudType();
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  float x = min(sh / 0.25, 1.0);
  float d = sh > 0.0 ? (tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh - h) * 4.0 : -1.0;
  float an = tp.w * smoothstep(0.6, 0.85, h) * (1.0 - smoothstep(0.92, 1.0, h));
  if (an > 0.0) d = max(d, an * smoothstep(0.0, 0.3, cloudShapeN(cloudNoise(p.xz, lod + 2.5))) * 1.5);
  if (d <= 0.0) return 0.0;
  d *= smoothstep(0.0, 0.08, h);
  if (full && cloud3DOn()) {
    float3 q = float3(p.x + S(kSky + 10).x, p.y, p.z + S(kSky + 10).y) * (S(kSky + 9).z * 12.0);
    float fb = (1.0 - smoothstep(1.5, 3.0, lod)) * tp.z;
    if (fb > 0.0 && d < 1.6) d -= (1.0 - cloud3D(q).r) * fb * 1.5;
    d = clamp(d, 0.0, 1.0);
    float det = S(kSky + 10).z * (1.0 - smoothstep(0.5, 2.0, lod));
    if (d > 0.0 && d < 1.0 && det > 0.0) {
      float4 e = cloud3D(q * 4.3 + float3(0.0, -0.4 * h, 0.0));
      d = clamp(d - det * 0.45 * (0.6 * e.g + 0.4 * e.b) * (1.0 - d), 0.0, 1.0);
    }
  }
  return clamp(d, 0.0, 1.0) * S(kSky + 8).z;
}
float hgPhase(float c, float g) { float g2 = g * g; return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5)); }
// A strong forward lobe (the silver lining round a cloud in front of the sun), a broad one and a little back-scatter. k < 1 widens the
// lobes for the higher orders of scattering, which spread the light out.
float cloudPhase(float c, float k) { return 0.4 * hgPhase(c, 0.85 * k) + 0.3 * hgPhase(c, 0.35 * k) + 0.3 * hgPhase(c, -0.25 * k); }
float3 cloudPhases(float c) { return float3(cloudPhase(c, 1.0), cloudPhase(c, 0.5), 0.08); }   // the third order: about isotropic (1 / 4 pi)
// Light scattered towards the eye per unit of extinction, at a point with `od` of cloud towards the light, at height h (0 base .. 1 top), of
// local density dn (0..1 of the full density), seen at cos `cv` from the light:
// - the direct light in three orders of scattering (each weaker, through less of the optical depth, with a wider phase: the light that
//   wanders through a cloud lights its inside and its shaded side);
// - powder: the sunlit skin of a dense cloud is darker than just inside it, where scattered light has built up (not seen against the light);
// - the sky's light from above, dimmer towards the base and inside dense cloud, and a little light bounced up from the ground below.
float3 cloudLight(float od, float h, float dn, float3 ph, float cv) {
  float direct = ph.x * exp(-od) + 0.5 * ph.y * exp(-0.5 * od) + ph.z * exp(-0.25 * od);
  float pw = 1.0 - exp(-1.5 * od - 6.0 * dn);
  direct *= lerp(1.0, 0.7 + 0.3 * pw, 1.0 - smoothstep(-0.3, 0.7, cv));
  float3 Lc = S(kSky + 12).rgb;
  float3 amb = S(kSky + 11).rgb * (lerp(0.45, 1.0, pow(clamp(h, 0.0, 1.0), 0.7)) * (1.0 - 0.2 * dn));
  float3 bounce = Lc * (0.02 * max(S(kSky + 13).y, 0.0) * (1.0 - 0.6 * S(kSky + 8).y) * (1.0 - h) * (1.0 - h));   // the ground under a deck is in shade
  return Lc * direct + amb + bounce;
}
int cloudSteps() { int q = int(S(kSky + 10).w + 0.5); return q <= 0 ? 32 : q == 1 ? 48 : q == 2 ? 64 : 128; }
int cloudLightSteps() { int q = int(S(kSky + 10).w + 0.5); return q <= 0 ? 2 : q == 1 ? 3 : q == 2 ? 3 : 5; }
float cloudIGN(float2 px) { return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715)))); }
// The sky and cloud passes' constants (PostConstants, as sky.frag's): c[0].x the cloud image (~0u: march here), .y the frame, .z flags
// (1: move the ray offsets every frame, 2: jitter inside the pixel), .w the history; c[1].xy the cloud pass's size; c[2..5] the previous
// frame's view-projection.
float cloudJitter(float2 px) {
  float j = cloudIGN(px);
  return (c[0].z & 1u) != 0u ? frac(j + 0.618034 * float(c[0].y & 1023u)) : j;
}
float cloudLod(float len) { return clamp(log2(max(len * S(kSky + 9).z * 128.0, 1.0)), 0.0, 5.0); }
float cloudCoarse(float3 ro, float3 d) {
  float2 r = cloudShellRoots(ro, d, S(kSky + 9).x + 0.5 * S(kSky + 9).y);
  float t = ro.y < S(kSky + 9).x + 0.5 * S(kSky + 9).y ? r.y : r.x;
  if (t <= 0.0 || t > 400000.0 || t > cloudGround(ro, d)) return 0.0;
  return cloudShapeN(cloudNoise((ro + d * t).xz, max(cloudLod(t * 0.004), 2.5)));
}
float4 cloudLayer(float3 ro, float3 d, out float T, out float tm) {
  T = 1.0;
  tm = 0.0;
  float base = S(kSky + 9).x, thick = S(kSky + 9).y;
  float4 tp = cloudType();
  float hm = 0.5 * min(tp.x + tp.y, 1.0);
  float2 rr = cloudShellRoots(ro, d, base + hm * thick);
  float t = ro.y < base + hm * thick ? rr.y : rr.x;
  if (t <= 0.0 || t > 400000.0 || t > cloudGround(ro, d)) return float4(0.0, 0.0, 0.0, 1.0);
  tm = t;
  float3 p = ro + d * t;
  float lod = max(clamp(log2(t / 4000.0 + 1.0), 0.0, 4.0), cloudLod(t * 0.002 / max(abs(d.y), 0.05)));
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  if (sh <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);
  float det = S(kSky + 10).z * (1.0 - smoothstep(1.0, 3.5, lod));
  float lump = 0.5;
  if (det > 0.0) {
    float4 e = cloudNoise(p.xz * 5.3 + float2(0.37, 0.71) * thick, lod);
    lump = 0.6 * e.b + 0.4 * e.a;
    sh = clamp(sh - det * 0.6 * lump * (1.0 - sh), 0.0, 1.0);
    if (sh <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);
  }
  float sg = S(kSky + 8).z, col = cloudColumn(sh);
  float3 L = S(kSky + 13).xyz;
  // the light's path from the plane up and out of the cloud, sideways: read the shape a third and all the way along it
  float2 run = L.xz / max(L.y, 0.15) * (max(tp.x + tp.y - hm, 0.1) * thick);
  float l1 = cloudColumn(cloudShapeN(cloudNoise(p.xz + run * 0.35, lod + 0.5)));
  float l2 = cloudColumn(cloudShapeN(cloudNoise(p.xz + run, lod + 1.0)));
  // looking up, the base shows: lit through the whole column; low over the horizon, the sides: lit along the path towards the light
  float up = smoothstep(0.08, 0.5, abs(d.y));
  float od = lerp(0.6 * l1 + 0.4 * l2 + 0.2 * col, col, up) * sg * thick * 0.25 * (0.6 + 0.8 * det * lump);
  float cv = dot(d, L);
  float h = d.y > 0.0 ? lerp(0.5, 0.1 + 0.4 * (1.0 - col), up) : 0.85;
  float3 c = cloudLight(od, h, min(col * 1.5, 1.0), cloudPhases(cv), cv);
  T = exp(-col * sg * thick * 0.5 / max(abs(d.y), 0.08));
  return float4(c * (1.0 - T), T);
}
float4 cloudVolume(float3 ro, float3 d, float2 px, out float T, out float tm) {
  T = 1.0;
  tm = 0.0;
  float base = S(kSky + 9).x, thick = S(kSky + 9).y;
  float2 sp = cloudShellSpan(ro, d, base, base + thick);
  float t0 = sp.x, t1 = min(sp.y, min(t0 + 120000.0, 400000.0));
  if (t1 <= t0) return float4(0.0, 0.0, 0.0, 1.0);
  int N = cloudSteps(), NL = cloudLightSteps();
  float len = t1 - t0, j = cloudJitter(px);
  float3 L = S(kSky + 13).xyz;
  float cv = dot(d, L), ls = thick * 0.4 / (exp2(float(NL)) - 1.0);
  float3 ph = cloudPhases(cv);
  float isg = 1.0 / max(S(kSky + 8).z, 1e-6);
  float3 acc = float3(0.0, 0.0, 0.0);
  float wt = 0.0, wsum = 0.0;
  for (int i = 0; i < N && T > 0.01; ++i) {
    float u = (float(i) + j) / float(N);
    float t = t0 + len * u * u, dt = len * 2.0 * u / float(N) + len / float(N * N);
    float3 p = ro + d * t;
    float lod = max(clamp(log2(t / 4000.0 + 1.0), 0.0, 4.0), cloudLod(dt * 0.5));
    float sg = cloudSigma(p, lod, true);
    if (sg <= 0.0) continue;
    float od = 0.0;
    for (int k = 0; k < NL; ++k) {
      float l = ls * exp2(float(k));
      od += cloudSigma(p + L * (ls * (exp2(float(k)) - 1.0) + 0.5 * l), lod + min(float(k), 2.0), false) * l;
    }
    float tr = exp(-min(sg * dt, 1.5));
    acc += T * cloudLight(od, (cloudAlt(p) - base) / thick, min(sg * isg, 1.0), ph, cv) * (1.0 - tr);
    wt += T * (1.0 - tr) * t;
    wsum += T * (1.0 - tr);
    T *= tr;
  }
  tm = wsum > 0.0 ? wt / wsum : t0;
  return float4(acc, T);
}
static float cloudDist = 0.0;   // cloudTerm's distance to the clouds, for the cloud pass's reprojection
float4 cloudTerm(float3 ro, float3 d, float2 px) {
  float T, tm;
  float4 lc = S(kSky + 8).x < 1.5 ? cloudLayer(ro, d, T, tm) : cloudVolume(ro, d, px, T, tm);
  cloudDist = tm;
  if (T >= 1.0) return float4(0.0, 0.0, 0.0, 1.0);
  float4 ap = aerialAlong(d, tm);
  float3 cl = lc.rgb * ap.a + ap.rgb * (1.0 - T);
  float range = S(kSky + 4).w / max(S(kSky + 4).z, 1e-9);
  float far = 1.0 - exp(-max(tm - range, 0.0) / (2.0 * range));
  return float4(lerp(cl, skyBackground(d, 0.0) * (1.0 - T), far), T);
}
float3 skyWithClouds(float3 d, float2 px, float2 uv) {
  float m = S(kSky + 8).x;
  if (m < 0.5) return skyBackground(d, 1.0);
  float3 ro = S(kCamera).xyz;
  uint ct = c[0].x;
  float4 cc = ct != 0xFFFFFFFFu ? gTextures[NonUniformResourceIndex(ct)].SampleLevel(sClamp, uv, 0.0) : cloudTerm(ro, d, px);
  float T = saturate(cc.a);
  float discs = T * T * (1.0 - smoothstep(0.0, 0.35, cloudCoarse(ro, d)));
  return skyBackground(d, discs) * T + cc.rgb;
}
bool hasMap() { return (SU(kEnvParams).w & 1u) != 0u; }
float3 envDiffuseMap(float3 n) { return hasMap() ? max(shIrradiance(envRotate(n)), float3(0, 0, 0)) : gradient(n, 1.0); }
float3 envSpecularMap(float3 r, float rough) {
  if (!hasMap()) return gradient(r, rough);
  uint slot = SU(kEnvParams).x;
  return gTextures[NonUniformResourceIndex(slot)].SampleLevel(sRepeat, equirect(envRotate(r)), rough * S(kEnvParams).y).rgb * S(kCameraFwd).w;
}
// ---- the clouds in the ambient light and in reflections (twin of mesh.frag) ----
bool cloudsLit() { return skyOn() && S(kSky + 8).x >= 0.5; }
float3 cloudBase() { return S(kSky + 11).rgb + S(kSky + 12).rgb * S(kSky + 7).w; }
float4 cloudReflect(float3 P, float3 r, float rough) {
  float thick = S(kSky + 9).y, mid = S(kSky + 9).x + 0.5 * thick;
  if (r.y <= 0.01 || P.y >= mid) return float4(0.0, 0.0, 0.0, 1.0);
  float t = (mid - P.y) / r.y;
  float lod = min(clamp(log2(max(t * 0.004 * S(kSky + 9).z * 128.0, 1.0)), 2.5, 4.0) + rough * 4.0, 4.5);
  float3 p = P + r * t;
  float col = cloudColumn(cloudShapeN(cloudNoise(p.xz, lod)));
  float od = col * S(kSky + 8).z * thick;
  float T = lerp(1.0, exp(-0.5 * od / max(r.y, 0.08)), exp(-t / 20000.0));
  float cv = max(dot(r, S(kSky + 13).xyz), 0.0);
  float3 cl = cloudBase() + S(kSky + 12).rgb * (0.3 * pow(cv, 12.0) * exp(-0.3 * od));
  return float4(cl * (1.0 - T), T);
}
float3 envDiffuse(float3 n) {
  float3 e = envDiffuseMap(n);
  if (!cloudsLit()) return e;
  return lerp(e, cloudBase(), S(kSky + 6).w * saturate(0.5 + 0.5 * n.y));
}
float3 envSpecular(float3 P, float3 r, float rough) {
  float3 e = envSpecularMap(r, rough);
  if (!cloudsLit()) return e;
  float4 cl = cloudReflect(P, r, rough);
  return e * cl.a + cl.rgb;
}

// ---- shadows: atlas of tiles (sun cascades, spot, six point-light faces); rects come from the block ---------------------------------
static float2 gFrag;  // pixel position of the fragment being shaded (noise seed)
float linearDepth(float4 tp, float z) { return tp.z > 0.5 ? tp.x * tp.y / (tp.y - z * (tp.y - tp.x)) : tp.x + z * (tp.y - tp.x); }
float shadowTile(uint tile, float3 P, float3 N, float ndl, uint slot) {
  float4 tp = S(kTileParams + tile);
  float4 rect = S(kTileRects + tile);
  uint vb = kShadowVP + tile * 4;
  float texel = tp.z > 0.5 ? tp.w * transform(vb, P).w : tp.w;
  float3 Po = P + N * (texel * (1.5 * (1.0 - saturate(ndl)) + 0.75));
  float4 cl = transform(vb, Po);
  float3 ndc = cl.xyz / cl.w;
  float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0 || ndc.z > 1.0 || ndc.z < 0.0) return 1.0;
  int tsz = int(rect.z);
  int2 origin = int2(int(rect.x), int(rect.y));
  int2 base = int2(uv * float(tsz));
  float recv = linearDepth(tp, ndc.z) - texel * 1.5;
  float soft = S(kPost).z;
  if (soft <= 0.0) {
    float lit = 0.0;
    for (int y = -1; y <= 1; ++y)
      for (int x = -1; x <= 1; ++x) {
        int2 p = origin + clamp(base + int2(x, y), int2(0, 0), int2(tsz - 1, tsz - 1));
        float d = gTextures[NonUniformResourceIndex(slot)].Load(int3(p, 0)).r;
        lit += (recv <= linearDepth(tp, d)) ? 1.0 : 0.0;
      }
    return lit / 9.0;
  }
  // PCSS: average blocker depth -> penumbra width -> filter with that radius
  bool persp = tp.z > 0.5;
  float phi = frac(52.9829189 * frac(dot(gFrag, float2(0.06711056, 0.00583715)))) * 6.2831853;
  float2 fuv = uv * float(tsz);
  float search = persp ? soft * 0.5 * max(recv - tp.x, 0.0) / max(recv, 1e-3) : soft * 2.0;
  float searchT = clamp(search / texel, 1.5, 16.0);
  float bsum = 0.0, bn = 0.0;
  for (int bi = 0; bi < 16; ++bi) {
    float t = float(bi) * 2.39996323 + phi;
    float2 o = sqrt((float(bi) + 0.5) / 16.0) * float2(cos(t), sin(t)) * searchT;
    int2 p = origin + clamp(int2(floor(fuv + o)), int2(0, 0), int2(tsz - 1, tsz - 1));
    float d = linearDepth(tp, gTextures[NonUniformResourceIndex(slot)].Load(int3(p, 0)).r);
    if (d < recv) { bsum += d; bn += 1.0; }
  }
  if (bn < 0.5) return 1.0;
  float avg = bsum / bn;
  float width = persp ? soft * 0.5 * (recv - avg) / max(avg, 1e-3) : soft * 0.1 * (recv - avg);
  float rad = clamp(width / texel, 1.0, 16.0);
  float lit = 0.0;
  for (int fi = 0; fi < 24; ++fi) {
    float t = float(fi) * 2.39996323 + phi;
    float2 o = sqrt((float(fi) + 0.5) / 24.0) * float2(cos(t), sin(t)) * rad;
    int2 p = origin + clamp(int2(floor(fuv + o)), int2(0, 0), int2(tsz - 1, tsz - 1));
    float d = gTextures[NonUniformResourceIndex(slot)].Load(int3(p, 0)).r;
    lit += (recv <= linearDepth(tp, d)) ? 1.0 : 0.0;
  }
  return lit / 24.0;
}
float sunShadow(float3 P, float3 N, float ndl, uint slot) {
  float vd = dot(P - S(kCamera).xyz, S(kCameraFwd).xyz);
  float4 sp = S(kSplits);
  float sv[4] = {sp.x, sp.y, sp.z, 1e30};
  uint count = uint(S(kShadowParams).x + 0.5);
  uint ci = 0;
  [unroll] for (uint k = 0; k < 3; ++k) ci += (k < count && vd >= sv[k]) ? 1u : 0u;
  if (ci >= count) return 1.0;
  float fend = sv[ci];
  float begin = ci == 0 ? 0.0 : sv[ci - 1];
  float sh = shadowTile(ci, P, N, ndl, slot);
  float fstart = lerp(begin, fend, 0.9);
  float fade = (vd - fstart) / max(fend - fstart, 1e-4);
  if (ci + 1 < count && fade > 0.0) sh = lerp(sh, shadowTile(ci + 1, P, N, ndl, slot), saturate(fade));
  return sh;
}
float pointShadow(uint first, float3 lightPos, float3 P, float3 N, float ndl, uint slot) {
  float3 d = P - lightPos, a = abs(d);
  uint face = (a.x >= a.y && a.x >= a.z) ? (d.x > 0.0 ? 0u : 1u) : ((a.y >= a.z) ? (d.y > 0.0 ? 2u : 3u) : (d.z > 0.0 ? 4u : 5u));
  return shadowTile(first + face, P, N, ndl, slot);
}

float distGGX(float nh, float a) { float a2 = a * a; float d = nh * nh * (a2 - 1.0) + 1.0; return a2 / (PI * d * d); }
float visSmith(float nv, float nl, float a) {
  float a2 = a * a;
  float gv = nl * sqrt(nv * nv * (1.0 - a2) + a2);
  float gl = nv * sqrt(nl * nl * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-5);
}
float3 fresnel(float3 f0, float vh) { return f0 + (1.0 - f0) * pow(saturate(1.0 - vh), 5.0); }

// Texture layers (terrain, kFlagLayers): one layer's albedo and world-space normal, triplanar by world position (whiteout normal blend).
void layerSample(uint aslot, uint nslot, float sc, float nst, float3 an, float3 n, float3 wp, float3 dp1, float3 dp2, out float3 alb, out float3 nrm) {
  float2 uy = wp.xz * sc, ux = wp.zy * sc, uz = wp.xy * sc;
  alb = float3(1.0, 1.0, 1.0);
  if (aslot != 0xFFFFFFFFu) {
    uint ai = NonUniformResourceIndex(aslot);
    alb = float3(0.0, 0.0, 0.0);
    float tw = 0.0;
    if (an.y > 0.01) { alb += gTextures[ai].SampleGrad(sRepeat, uy, dp1.xz * sc, dp2.xz * sc).rgb * an.y; tw += an.y; }
    if (an.x > 0.01) { alb += gTextures[ai].SampleGrad(sRepeat, ux, dp1.zy * sc, dp2.zy * sc).rgb * an.x; tw += an.x; }
    if (an.z > 0.01) { alb += gTextures[ai].SampleGrad(sRepeat, uz, dp1.xy * sc, dp2.xy * sc).rgb * an.z; tw += an.z; }
    alb /= max(tw, 1e-4);
  }
  nrm = n;
  if (nslot != 0xFFFFFFFFu) {
    uint ni = NonUniformResourceIndex(nslot);
    float3 tx = float3(0.0, 0.0, 1.0), ty = tx, tz = tx;
    if (an.y > 0.01) ty = gTextures[ni].SampleGrad(sRepeat, uy, dp1.xz * sc, dp2.xz * sc).xyz * 2.0 - 1.0;
    if (an.x > 0.01) tx = gTextures[ni].SampleGrad(sRepeat, ux, dp1.zy * sc, dp2.zy * sc).xyz * 2.0 - 1.0;
    if (an.z > 0.01) tz = gTextures[ni].SampleGrad(sRepeat, uz, dp1.xy * sc, dp2.xy * sc).xyz * 2.0 - 1.0;
    tx.xy *= nst; ty.xy *= nst; tz.xy *= nst;
    tx = float3(tx.xy + n.zy, abs(tx.z) * n.x);
    ty = float3(ty.xy + n.xz, abs(ty.z) * n.y);
    tz = float3(tz.xy + n.xy, abs(tz.z) * n.z);
    nrm = normalize(tx.zyx * an.x + ty.xzy * an.y + tz.xyz * an.z);
  }
}

float4 PSMain(VOut i, bool front : SV_IsFrontFace) : SV_Target {
  gFrag = i.pos.xy;
  uint mb = kMaterials + c[5].y * kMaterialStride;
  float4 baseF = S(mb), emisN = S(mb + 1), mrc = S(mb + 2);
  uint4 tex = SU(mb + 3), tex2 = SU(mb + 4);
  uint flags = tex2.y;
  uint wrap = (flags >> 4) & 3;
  // derivatives first: they are undefined once neighbouring lanes have discarded
  float3 dp1 = ddx(i.world), dp2 = ddy(i.world);
  float2 dx = ddx(i.uv), dy = ddy(i.uv);

  float4 base = baseF * Tex(tex.x, i.uv, dx, dy, wrap);
  if ((flags & 8u) != 0u) {  // detail layer: four tiling patterns, triplanar by world position, weighted by the splat map
    float4 dp = S(mb + 5);
    float3 an = pow(abs(normalize(i.nrm)), float3(4.0, 4.0, 4.0));
    an /= max(an.x + an.y + an.z, 1e-4);
    uint ti = NonUniformResourceIndex(tex2.z);
    float4 pat = gTextures[ti].SampleGrad(sRepeat, i.world.xz * dp.x, dp1.xz * dp.x, dp2.xz * dp.x) * an.y +
                 gTextures[ti].SampleGrad(sRepeat, i.world.xy * dp.x, dp1.xy * dp.x, dp2.xy * dp.x) * an.z +
                 gTextures[ti].SampleGrad(sRepeat, i.world.zy * dp.x, dp1.zy * dp.x, dp2.zy * dp.x) * an.x;
    float4 w = gTextures[NonUniformResourceIndex(tex2.w)].SampleGrad(sClamp, i.uv, dx, dy);
    base.rgb *= max(1.0 + dp.y * (dot(pat, w) * 2.0 - 1.0), 0.0);
  }
  float3 layerN = float3(0.0, 0.0, 0.0);
  if ((flags & 128u) != 0u) {  // texture layers blended by the splat weights
    uint lt = asuint(S(mb + 5).w);
    uint4 hd = SU(lt);
    float4 wa = gTextures[NonUniformResourceIndex(hd.y)].SampleGrad(sClamp, i.uv, dx, dy);
    float4 wb = hd.z != 0xFFFFFFFFu ? gTextures[NonUniformResourceIndex(hd.z)].SampleGrad(sClamp, i.uv, dx, dy) : float4(0.0, 0.0, 0.0, 0.0);
    float ws[8] = {wa.x, wa.y, wa.z, wa.w, wb.x, wb.y, wb.z, wb.w};
    float3 n0 = normalize(i.nrm);
    float3 an = pow(abs(n0), float3(4.0, 4.0, 4.0));
    an /= max(an.x + an.y + an.z, 1e-4);
    float3 alb = float3(0.0, 0.0, 0.0), nsum = float3(0.0, 0.0, 0.0);
    float wsum = 0.0;
    uint cnt = min(hd.x, 8u);
    for (uint l = 0u; l < cnt; ++l) {
      float w = ws[l];
      if (w < 0.02) continue;
      float4 lp = S(lt + 1u + l);
      float3 a, nn;
      layerSample(asuint(lp.x), asuint(lp.y), lp.z, lp.w, an, n0, i.world, dp1, dp2, a, nn);
      alb += a * w; nsum += nn * w; wsum += w;
    }
    if (wsum > 0.0) { base.rgb = baseF.rgb * alb / wsum; layerN = nsum; }
    else base.rgb = baseF.rgb;
    base.a = baseF.a;
  }
  if ((flags & 1u) != 0u && base.a < mrc.z) discard;
  if ((flags & 2u) != 0u) return base;

  float3 N = normalize(i.nrm);
  if (!front) N = -N;
  if ((flags & 4u) != 0u) {
    float det = dx.x * dy.y - dy.x * dx.y;
    if (abs(det) > 1e-20) {
      float3 T = (dp1 * dy.y - dp2 * dx.y) / det;
      T = normalize(T - N * dot(N, T));
      float3 B = cross(N, T);
      float3 tn = Tex(tex.z, i.uv, dx, dy, wrap).xyz * 2.0 - 1.0;
      if (tn.z < -0.99) tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));  // BC5 (two channels, blue reads 0): rebuild z
      tn.xy *= emisN.w;
      N = normalize(T * tn.x + B * tn.y + N * tn.z);
    }
  }
  if ((flags & 128u) != 0u && dot(layerN, layerN) > 1e-8) N = normalize(front ? layerN : -layerN);
  float3 mr = Tex(tex.y, i.uv, dx, dy, wrap).rgb;
  float metallic = saturate(mrc.x * mr.b);
  float rough = clamp(mrc.y * mr.g, 0.045, 1.0);
  float ao = 1.0 + mrc.w * (Tex(tex.w, i.uv, dx, dy, wrap).r - 1.0);
  if (c[5].w != 0xFFFFFFFFu) ao *= lerp(1.0, gTextures[NonUniformResourceIndex(c[5].w)].Load(int3(int2(i.pos.xy), 0)).r, S(kPost).y);
  float3 emissive = emisN.rgb * Tex(tex2.x, i.uv, dx, dy, wrap).rgb;

  float3 V = normalize(S(kCamera).xyz - i.world);
  float nv = max(dot(N, V), 1e-4);
  float3 f0 = lerp(float3(0.04, 0.04, 0.04), base.rgb, metallic);
  float3 diffuseColor = base.rgb * (1.0 - metallic);
  float a = rough * rough;

  float3 Lo = float3(0, 0, 0);
  uint count = SU(kCounts).x;
  uint shadowSlot = SU(kCounts).y;
  uint sunLight = SU(kCounts).z;
  bool haveShadow = shadowSlot != 0xFFFFFFFFu;
  for (uint li = 0; li < count; ++li) {
    uint lb = kLights + li * kLightStride;
    float4 l0 = S(lb), l1 = S(lb + 1), l2 = S(lb + 2), l3 = S(lb + 3);
    uint type = uint(l1.w + 0.5);
    float3 L;
    float att = 1.0;
    if (type == 0) {
      L = -l1.xyz;
    } else {
      float3 d = l0.xyz - i.world;
      float dist2 = max(dot(d, d), 1e-4);
      L = d * rsqrt(dist2);
      att = 1.0 / dist2;
      if (l0.w > 0.0) { float r = dist2 / (l0.w * l0.w); float w = saturate(1.0 - r * r); att *= w * w; }
      if (type == 2) { float cd = dot(l1.xyz, -L); float sc = saturate(cd * l3.x + l3.y); att *= sc * sc; }
    }
    float nl = dot(N, L);
    if (nl <= 0.0 || att <= 0.0) continue;
    float3 H = normalize(L + V);
    float nh = max(dot(N, H), 0.0), vh = max(dot(V, H), 0.0);
    float3 F = fresnel(f0, vh);
    float3 spec = F * (distGGX(nh, a) * visSmith(nv, nl, a));
    float3 diff = (1.0 - F) * diffuseColor / PI;
    float sh = 1.0;
    if (haveShadow) {
      if (li == sunLight) sh = sunShadow(i.world, N, nl, shadowSlot);
      else if (l3.z >= 0.0) sh = (type == 1) ? pointShadow(uint(l3.z + 0.5), l0.xyz, i.world, N, nl, shadowSlot) : shadowTile(uint(l3.z + 0.5), i.world, N, nl, shadowSlot);
    }
    if (type == 0) sh *= cloudShadow(i.world, L);
    Lo += (diff + spec) * l2.rgb * (att * nl * sh);
  }

  float3 R = reflect(-V, N);
  const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022), c1 = float4(1.0, 0.0425, 1.04, -0.04);
  float4 r = rough * c0 + c1;
  float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
  float2 AB = float2(-1.04, 1.04) * a004 + r.zw;
  float3 ambient = diffuseColor * envDiffuse(N) * ao + envSpecular(i.world, R, rough) * (f0 * AB.x + AB.y) * ao;
  return float4(aerial(Lo + ambient + emissive, i.world), base.a);
}

struct SOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
SOut ShadowVS(VIn i) {
  SOut o;
  o.pos = transform(kShadowVP + c[5].z * 4, wind_sway(model_pos(i.pos), i.uv, c[5].y));
  o.uv = i.uv;
  return o;
}
SOut ShadowVSSkin(VInS i) {  // palette offset: DrawConstants.aux (word 23)
  SOut o;
  float3 n;
  o.pos = transform(kShadowVP + c[5].z * 4, skin_world(SU(kPost).w + c[5].w, i, n));
  o.uv = i.uv;
  return o;
}
float ShadowPS(SOut i) : SV_Target {
  uint mb = kMaterials + c[5].y * kMaterialStride;
  uint4 tex = SU(mb + 3);
  uint flags = SU(mb + 4).y;
  float2 dx = ddx(i.uv), dy = ddy(i.uv);
  if ((flags & 1u) != 0u) {
    float a = S(mb).a * Tex(tex.x, i.uv, dx, dy, (flags >> 4) & 3).a;
    if (a < S(mb + 2).z) discard;
  }
  return i.pos.z;
}

struct KOut { float4 pos : SV_Position; float2 ndc : TEXCOORD0; };
KOut SkyVS(uint id : SV_VertexID) {
  float2 ndc = float2((id << 1) & 2, id & 2) * 2.0 - 1.0;
  KOut o; o.ndc = ndc; o.pos = float4(ndc, 1.0, 1.0); return o;
}
float4 SkyPS(KOut i) : SV_Target {
  float4 w = S(kSkyInv) * i.ndc.x + S(kSkyInv + 1) * i.ndc.y + S(kSkyInv + 2) + S(kSkyInv + 3);
  float3 d = normalize(w.xyz / w.w - S(kCamera).xyz);
  float3 col;
  if (skyOn()) {
    col = skyWithClouds(d, i.pos.xy, float2(0.5 + 0.5 * i.ndc.x, 0.5 - 0.5 * i.ndc.y));
  } else if (hasMap()) {
    float3 r = envRotate(d);
    col = gTextures[NonUniformResourceIndex(SU(kEnvParams).x)].SampleLevel(sRepeat, equirect(r), 0.0).rgb * S(kCameraFwd).w;
  } else {
    col = gradient(d, 0.0);
  }
  return float4(col, 1.0);
}
// The clouds' own pass (sky.frag CLOUD_PASS): rgb their light, a their transmittance, blended with the last frame's when there is a history.
float4 CloudPS(KOut i) : SV_Target {
  float2 size = float2(float(c[1].x), float(c[1].y));
  float2 ndc = i.ndc;
  if ((c[0].z & 2u) != 0u) ndc += (frac(float2(0.7548777, 0.5698403) * float(c[0].y & 1023u) + 0.5) - 0.5) * float2(2.0, -2.0) / size;
  float4 w = S(kSkyInv) * ndc.x + S(kSkyInv + 1) * ndc.y + S(kSkyInv + 2) + S(kSkyInv + 3);
  float3 ro = S(kCamera).xyz;
  float3 d = normalize(w.xyz / w.w - ro);
  float4 cur = skyOn() && S(kSky + 8).x >= 0.5 ? cloudTerm(ro, d, i.pos.xy) : float4(0.0, 0.0, 0.0, 1.0);
  uint hs = c[0].w;
  if (hs != 0xFFFFFFFFu && all(cur == cur)) {
    float tm = cur.a < 0.999 ? cloudDist : 0.0;
    float4 P = tm > 0.0 ? float4(ro + d * tm, 1.0) : float4(d, 0.0);
    float4 hp = asfloat(c[2]) * P.x + asfloat(c[3]) * P.y + asfloat(c[4]) * P.z + asfloat(c[5]) * P.w;
    if (hp.w > 1e-6) {
      float2 uv = float2(0.5 + 0.5 * hp.x / hp.w, 0.5 - 0.5 * hp.y / hp.w);
      if (all(uv >= 0.0) && all(uv <= 1.0)) {
        float4 h = gTextures[NonUniformResourceIndex(hs)].SampleLevel(sClamp, uv, 0.0);
        if (all(h == h)) cur = lerp(h, cur, 0.1);
      }
    }
  }
  return cur;
}

// ---- depth pre-pass, SSAO, blur, bloom, tone mapping (fullscreen; constants = PostConstants: tex[0..7] then p[0..15]) ----
// Depth + motion pre-pass: constants = PrepassConstants (model mf(0..11), previous model mf(12..23), material c[6].x). Output: r clip depth,
// gb uv-space offset to where this surface point was on the previous frame (both unjittered). Mirrors shaders/prepass.*.
struct POut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 cur : TEXCOORD1; float4 prev : TEXCOORD2; };
float3 prev_model_pos(float3 p) {
  float3 c0 = float3(mf(12), mf(13), mf(14)), c1 = float3(mf(15), mf(16), mf(17)), c2 = float3(mf(18), mf(19), mf(20)), c3 = float3(mf(21), mf(22), mf(23));
  return c0 * p.x + c1 * p.y + c2 * p.z + c3;
}
POut PrepassVS(VIn i) {
  POut o;
  float3 w = wind_sway(model_pos(i.pos), i.uv, c[6].x);
  o.pos = transform(0, w);
  o.uv = i.uv;
  o.cur = transform(kMotion, w);
  o.prev = transform(kMotion + 4, wind_sway(prev_model_pos(i.pos), i.uv, c[6].x));
  return o;
}
POut PrepassVSSkin(VInS i) {  // palette offset: PrepassConstants.skin (word 25)
  POut o;
  float3 n;
  float3 w = skin_world(SU(kPost).w + c[6].y, i, n);
  o.pos = transform(0, w);
  o.uv = i.uv;
  o.cur = transform(kMotion, w);
  o.prev = transform(kMotion + 4, skin_world(SU(kPost).x + c[6].y, i, n));
  return o;
}
float4 PrepassPS(POut i) : SV_Target {
  uint mb = kMaterials + c[6].x * kMaterialStride;
  uint4 tex = SU(mb + 3);
  uint flags = SU(mb + 4).y;
  float2 dx = ddx(i.uv), dy = ddy(i.uv);
  if ((flags & 1u) != 0u) {
    float a = S(mb).a * Tex(tex.x, i.uv, dx, dy, (flags >> 4) & 3).a;
    if (a < S(mb + 2).z) discard;
  }
  float2 d = i.prev.xy / i.prev.w - i.cur.xy / i.cur.w;  // NDC delta (Y up) -> uv delta (Y down)
  return float4(i.pos.z, d.x * 0.5, -d.y * 0.5, 0.0);
}
struct FOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
FOut FullVS(uint id : SV_VertexID) {
  float2 uv = float2((id << 1) & 2, id & 2);
  FOut o; o.uv = uv; o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); return o;
}
float prm(uint i) { return mf(8 + i); }
static int2 gSize;
float depthAt(int2 p) { return gTextures[NonUniformResourceIndex(c[0].x)].Load(int3(clamp(p, int2(0, 0), gSize - 1), 0)).r; }
float3 worldAt(int2 p, float d) {
  float2 uv = (float2(p) + 0.5) / float2(gSize);
  float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - 2.0 * uv.y);
  float4 w = S(kSkyInv) * ndc.x + S(kSkyInv + 1) * ndc.y + S(kSkyInv + 2) * d + S(kSkyInv + 3);
  return w.xyz / w.w;
}
float SsaoPS(FOut i) : SV_Target {
  gSize = int2(int(prm(0)), int(prm(1)));
  float radius = prm(2);
  int2 px = int2(i.pos.xy);
  float d = depthAt(px);
  if (d >= 1.0) return 1.0;
  float3 cam = S(kCamera).xyz;
  float3 p = worldAt(px, d);
  float dr = depthAt(px + int2(1, 0)), dl = depthAt(px - int2(1, 0)), du = depthAt(px - int2(0, 1)), dd = depthAt(px + int2(0, 1));
  float3 ex = abs(dr - d) < abs(d - dl) ? worldAt(px + int2(1, 0), dr) - p : p - worldAt(px - int2(1, 0), dl);
  float3 ey = abs(dd - d) < abs(d - du) ? worldAt(px + int2(0, 1), dd) - p : p - worldAt(px - int2(0, 1), du);
  float3 N = normalize(cross(ex, ey));
  if (dot(N, cam - p) < 0.0) N = -N;
  float3 T = normalize(cross(N, abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
  float3 B = cross(N, T);
  float phi = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715)))) * 6.2831853;
  float dp = distance(cam, p);
  float bias = 0.01 + 0.05 * radius;
  float occ = 0.0;
  for (int k = 0; k < 12; ++k) {
    float s = (float(k) + 0.5) / 12.0;
    float t = float(k) * 2.39996323 + phi;
    float z = 0.25 + 0.75 * frac(s * 7.0 + 0.37);
    float r = sqrt(1.0 - z * z);
    float3 dir = T * (r * cos(t)) + B * (r * sin(t)) + N * z;
    float3 sp = p + dir * (radius * lerp(0.1, 1.0, s * s));
    float4 cp = transform(0, sp);
    if (cp.w <= 1e-4) continue;
    float2 uv = float2(cp.x / cp.w * 0.5 + 0.5, 0.5 - cp.y / cp.w * 0.5);
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) continue;
    int2 q = int2(uv * float2(gSize));
    float d2 = depthAt(q);
    if (d2 >= 1.0) continue;
    float dscene = distance(cam, worldAt(q, d2));
    float dsample = distance(cam, sp);
    if (dscene < dsample - bias) occ += smoothstep(0.0, 1.0, radius / max(abs(dp - dscene), 1e-4));
  }
  return clamp(1.0 - occ / 12.0, 0.0, 1.0);
}
float BlurPS(FOut i) : SV_Target {
  int2 sz = int2(int(prm(0)), int(prm(1)));
  float n = prm(2), f = prm(3);
  int2 px = int2(i.pos.xy);
  float zc = gTextures[NonUniformResourceIndex(c[0].y)].Load(int3(px, 0)).r;
  float lc = n * f / (f - zc * (f - n));
  float sum = 0.0, wsum = 0.0;
  for (int y = -2; y <= 2; ++y)
    for (int x = -2; x <= 2; ++x) {
      int2 q = clamp(px + int2(x, y), int2(0, 0), sz - 1);
      float z = gTextures[NonUniformResourceIndex(c[0].y)].Load(int3(q, 0)).r;
      float l = n * f / (f - z * (f - n));
      float w = abs(l - lc) < 0.03 * lc + 0.02 ? 1.0 : 0.0;
      sum += w * gTextures[NonUniformResourceIndex(c[0].x)].Load(int3(q, 0)).r;
      wsum += w;
    }
  return wsum > 0.0 ? sum / wsum : 1.0;
}
float3 bsample(float2 uv) { return gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, uv, 0.0).rgb; }
float4 BloomPS(FOut i) : SV_Target {
  float2 t = float2(prm(0), prm(1));
  float thr = prm(2), knee = prm(3);
  float2 u = i.uv;
  float3 a = bsample(u + t * float2(-2, -2)), b = bsample(u + t * float2(0, -2)), cc = bsample(u + t * float2(2, -2));
  float3 d = bsample(u + t * float2(-2, 0)), e = bsample(u), f = bsample(u + t * float2(2, 0));
  float3 g = bsample(u + t * float2(-2, 2)), h = bsample(u + t * float2(0, 2)), ii = bsample(u + t * float2(2, 2));
  float3 j = bsample(u + t * float2(-1, -1)), k = bsample(u + t * float2(1, -1));
  float3 l = bsample(u + t * float2(-1, 1)), m = bsample(u + t * float2(1, 1));
  float3 col = e * 0.125 + (a + cc + g + ii) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
  if (thr >= 0.0) {
    float br = max(max(col.r, col.g), col.b);
    float kk = clamp(br - thr + knee, 0.0, 2.0 * knee);
    float soft = kk * kk / (4.0 * knee + 1e-4);
    col *= max(soft, br - thr) / max(br, 1e-4);
  }
  return float4(col, 1.0);
}
float4 TaaPS(FOut i) : SV_Target {
  int2 px = int2(i.pos.xy);
  uint tw, th;
  gTextures[NonUniformResourceIndex(c[0].x)].GetDimensions(tw, th);
  int2 sz = int2(tw, th);
  float3 cur = gTextures[NonUniformResourceIndex(c[0].x)].Load(int3(px, 0)).rgb;
  if (c[1].x == 0u) return float4(cur, 1.0);
  float3 lo = cur, hi = cur;
  float3 zv = gTextures[NonUniformResourceIndex(c[0].z)].Load(int3(px, 0)).rgb;
  float2 mv = zv.yz;
  float z = zv.x;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) {
      int2 q = clamp(px + int2(x, y), int2(0, 0), sz - 1);
      float3 s = gTextures[NonUniformResourceIndex(c[0].x)].Load(int3(q, 0)).rgb;
      lo = min(lo, s);
      hi = max(hi, s);
      float3 n = gTextures[NonUniformResourceIndex(c[0].z)].Load(int3(q, 0)).rgb;
      if (n.x < z) { z = n.x; mv = n.yz; }  // closest surface in the neighbourhood
    }
  float2 puv = (float2(px) + 0.5) / float2(sz) + mv;
  if (z >= 1.0) {  // background: no motion vector was written, reproject with the camera matrices (p[]: unjittered clip -> previous clip)
    float2 ndc = float2((float(px.x) + 0.5) / float(sz.x) * 2.0 - 1.0, 1.0 - (float(px.y) + 0.5) / float(sz.y) * 2.0);
    float4 p4 = float4(prm(0), prm(1), prm(2), prm(3)) * ndc.x + float4(prm(4), prm(5), prm(6), prm(7)) * ndc.y +
                float4(prm(8), prm(9), prm(10), prm(11)) * 1.0 + float4(prm(12), prm(13), prm(14), prm(15));
    if (p4.w <= 0.0) return float4(cur, 1.0);
    puv = float2(p4.x / p4.w * 0.5 + 0.5, 0.5 - p4.y / p4.w * 0.5);
  }
  if (puv.x < 0.0 || puv.y < 0.0 || puv.x > 1.0 || puv.y > 1.0) return float4(cur, 1.0);
  float3 hist = gTextures[NonUniformResourceIndex(c[0].y)].SampleLevel(sClamp, puv, 0.0).rgb;
  hist = clamp(hist, lo, hi);
  return float4(lerp(hist, cur, asfloat(c[1].y)), 1.0);
}
float3 acesTone(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }
float4 PostTonePS(FOut i) : SV_Target {
  float3 col = gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, i.uv, 0.0).rgb;
  if (c[0].y != 0xFFFFFFFFu) {
    float3 b = float3(0, 0, 0);
    for (uint k = 0; k < 4; ++k) b += gTextures[NonUniformResourceIndex(c[(1 + k) >> 2][(1 + k) & 3])].SampleLevel(sClamp, i.uv, 0.0).rgb;
    col += b * (0.25 * prm(0));
  }
  float exposure = prm(1), contrast = prm(2), saturation = prm(3), vignette = prm(4);
  if (c[1].y != 0xFFFFFFFFu) exposure *= exp2(gTextures[NonUniformResourceIndex(c[1].y)].Load(int3(0, 0, 0)).r);
  if (exposure != 1.0) col *= exposure;
  col = acesTone(col);
  if (saturation != 1.0) { float l = dot(col, float3(0.2126, 0.7152, 0.0722)); col = max(lerp(float3(l, l, l), col, saturation), 0.0); }
  if (contrast != 1.0) col = clamp(0.18 * pow(col / 0.18, float3(contrast, contrast, contrast)), 0.0, 1.0);
  if (vignette > 0.0) { float2 d = (i.uv - 0.5) * 1.4142; col *= 1.0 - vignette * smoothstep(0.35, 1.2, length(d)); }
  return float4(col, 1.0);
}
// Auto exposure (twins of exposure_lum.frag / exposure_adapt.frag): a 64 x 64 grid of average log2 luminance, then the adapted exposure.
float4 AeLumPS(FOut i) : SV_Target {
  const float cell = 1.0 / 64.0;
  float2 base = floor(i.uv * 64.0) * cell;
  float s = 0.0;
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x) {
      float3 cc = gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, base + (float2(x, y) + 0.5) * (0.25 * cell), 0.0).rgb;
      float l = dot(cc, float3(0.2126, 0.7152, 0.0722));
      s += log2(clamp(l, 1e-5, 6.0e4));
    }
  return float4(s / 16.0, 0.0, 0.0, 1.0);
}
float4 AeAdaptPS(FOut i) : SV_Target {
  float sum = 0.0, wsum = 0.0;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      float2 d = (float2(x, y) + 0.5) / 64.0 - 0.5;
      float w = 1.0 - 0.75 * smoothstep(0.1, 0.7, length(d));
      sum += gTextures[NonUniformResourceIndex(c[0].x)].Load(int3(x, y, 0)).r * w;
      wsum += w;
    }
  float ev = log2(prm(0)) - sum / wsum;
  if (ev > 0.0) ev *= 0.55;
  ev = clamp(ev, prm(1), prm(2)) + prm(3);
  if (c[0].z != 0u && prm(4) > 0.0) {
    float prev = gTextures[NonUniformResourceIndex(c[0].y)].Load(int3(0, 0, 0)).r;
    if (!isnan(prev) && !isinf(prev)) {
      float sp = ev > prev ? 0.5 * prm(5) : prm(5);
      ev = prev + (ev - prev) * (1.0 - exp(-prm(4) * sp));
    }
  }
  return float4(ev, 0.0, 0.0, 1.0);
}
float DofCoc(int2 q, int2 sz) {
  float z = gTextures[NonUniformResourceIndex(c[0].y)].Load(int3(clamp(q, int2(0, 0), sz - 1), 0)).r;
  float n = prm(2), f = prm(3);
  float l = z >= 1.0 ? f : n * f / (f - z * (f - n));
  float d = abs(l - prm(4)) - prm(5);
  return prm(6) * clamp(d / (0.5 * prm(4) + 1.0), 0.0, 1.0);
}
float4 DofPS(FOut i) : SV_Target {
  int2 sz = int2(int(prm(0)), int(prm(1)));
  int2 px = int2(i.pos.xy);
  float c0 = DofCoc(px, sz);
  float3 sum = gTextures[NonUniformResourceIndex(c[0].x)].Load(int3(px, 0)).rgb;
  if (c0 < 0.5) return float4(sum, 1.0);
  float wsum = 1.0;
  sum = gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, i.uv, 0.0).rgb;
  for (int k = 0; k < 32; ++k) {
    float r = sqrt((float(k) + 0.5) / 32.0) * c0;
    float a = float(k) * 2.39996323;
    float2 off = float2(cos(a), sin(a)) * r;
    int2 q = clamp(px + int2(round(off)), int2(0, 0), sz - 1);
    float cs = DofCoc(q, sz);
    float w = clamp(cs - r + 1.0, 0.0, 1.0);
    sum += w * gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, (float2(q) + 0.5) / float2(sz), 0.0).rgb;
    wsum += w;
  }
  return float4(sum / wsum, 1.0);
}
// Light shafts (twin of shaders/shafts.frag): c[0].w = 0 the rays (half size; x lit, y depth), 1 the composite (x lit, y rays).
float4 ShaftsPS(FOut i) : SV_Target {
  if (c[0].w == 1u)
    return float4(gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, i.uv, 0.0).rgb +
                  gTextures[NonUniformResourceIndex(c[0].y)].SampleLevel(sClamp, i.uv, 0.0).rgb, 1.0);
  const int N = 48;
  uint dw, dh;
  gTextures[NonUniformResourceIndex(c[0].y)].GetDimensions(dw, dh);
  float2 sun = float2(prm(0), prm(1));
  float2 dlt = (sun - i.uv) * (0.85 / float(N));
  float j = frac(52.9829189 * frac(dot(i.pos.xy, float2(0.06711056, 0.00583715))) + 0.618034 * float(c[1].x & 1023u));
  float2 uv = i.uv + dlt * j;
  float3 cap = float3(prm(5), prm(6), prm(7));
  float3 acc = 0.0;
  float w = 1.0;
  for (int k = 0; k < N; ++k) {
    int2 q = clamp(int2(uv * float2(dw, dh)), int2(0, 0), int2(dw, dh) - 1);
    if (gTextures[NonUniformResourceIndex(c[0].y)].Load(int3(q, 0)).r >= 1.0) {
      float2 o = (uv - sun) * float2(prm(4), 1.0);
      acc += min(gTextures[NonUniformResourceIndex(c[0].x)].SampleLevel(sClamp, uv, 0.0).rgb, cap) * (w * exp(-dot(o, o) * 8.0));
    }
    w *= 0.96;
    uv += dlt;
  }
  return float4(acc * (prm(2) * (1.0 - prm(3)) / float(N)), 1.0);
}
)";


D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = r;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = from;
  b.Transition.StateAfter = to;
  return b;
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) throw std::runtime_error(std::string(what) + " failed, HRESULT 0x" + std::to_string(unsigned(hr)));
}

ComPtr<ID3D12Resource> make_upload(ID3D12Device* dev, uint64_t size, void** mapped) {
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = std::max<uint64_t>(size, 4);
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> r;
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r)), "CreateCommittedResource(upload)");
  D3D12_RANGE none{0, 0};
  check(r->Map(0, &none, mapped), "Map");
  return r;
}

ComPtr<ID3D12PipelineState> make_mesh_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, bool blend, bool double_sided,
                                          DXGI_FORMAT rtv = DXGI_FORMAT_R16G16B16A16_FLOAT, bool skinned = false) {
  const D3D12_INPUT_ELEMENT_DESC layout[5] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, UINT(offsetof(Vertex, pos)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, UINT(offsetof(Vertex, normal)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, UINT(offsetof(Vertex, uv)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 1, UINT(offsetof(SkinVertex, joints)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, UINT(offsetof(SkinVertex, weights)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.InputLayout = {layout, skinned ? 5u : 3u};
  // CCW as seen on screen is the front face (clip space is Y-up on every backend)
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, double_sided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, 0,
                       D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  if (blend) {
    bd.BlendEnable = TRUE;
    bd.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    bd.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    bd.BlendOp = D3D12_BLEND_OP_ADD;
    bd.SrcBlendAlpha = D3D12_BLEND_ONE;
    bd.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  } else {
    bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
    bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
    bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  }
  d.BlendState.RenderTarget[0] = bd;
  d.DepthStencilState.DepthEnable = TRUE;
  d.DepthStencilState.DepthWriteMask = blend ? D3D12_DEPTH_WRITE_MASK_ZERO : D3D12_DEPTH_WRITE_MASK_ALL;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
  d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = rtv;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

// Particle quads: per-instance vertex input (ParticleInstance), blended, depth-tested (LESS_EQUAL) without writing; kind 0 alpha, 1 additive, 2 premultiplied.
ComPtr<ID3D12PipelineState> make_particle_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, int kind) {
  const D3D12_INPUT_ELEMENT_DESC layout[4] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, pos)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, color)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, vel)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, frame)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.InputLayout = {layout, 4u};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.BlendEnable = TRUE;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  bd.SrcBlend = kind == 2 ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA;
  bd.DestBlend = kind == 1 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
  bd.SrcBlendAlpha = kind == 1 ? D3D12_BLEND_ZERO : D3D12_BLEND_ONE;
  bd.DestBlendAlpha = kind == 1 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
  d.BlendState.RenderTarget[0] = bd;
  d.DepthStencilState.DepthEnable = TRUE;
  d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
  d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

// Background triangle: no vertex input, depth tested LESS_EQUAL at z = 1 without writing depth.
ComPtr<ID3D12PipelineState> make_sky_pso(D3D12Backend& be, ID3DBlob* vs, ID3DBlob* ps) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
  bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  d.BlendState.RenderTarget[0] = bd;
  d.DepthStencilState.DepthEnable = TRUE;
  d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
  d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(L"pbr_sky", d);
}

ComPtr<ID3D12PipelineState> make_post_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, DXGI_FORMAT rtv) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
  bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  d.BlendState.RenderTarget[0] = bd;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = rtv;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

}  // namespace

D3D12SceneRenderer::D3D12SceneRenderer(D3D12Backend& be) : be_(&be) {
  if (!be.bindless_supported()) throw std::runtime_error("D3D12SceneRenderer needs resource binding tier 3 (bindless)");
  const uint8_t white[4] = {255, 255, 255, 255};
  white_ = upload_texture(be, make_texture(white, 1, 1, true));
  white_slot_ = be.bindless_add_image(white_.Get());

  auto vs = D3D12Backend::compile_hlsl(kMeshHlsl, "VSMain", "vs_5_1");
  auto ps = D3D12Backend::compile_hlsl(kMeshHlsl, "PSMain", "ps_5_1");
  static const wchar_t* names[2][2] = {{L"pbr_opaque", L"pbr_opaque_ds"}, {L"pbr_blend", L"pbr_blend_ds"}};
  for (int blend = 0; blend < 2; ++blend)
    for (int dbl = 0; dbl < 2; ++dbl) pso_[blend][dbl] = make_mesh_pso(be, names[blend][dbl], vs.Get(), ps.Get(), blend != 0, dbl != 0);
  {
    auto kvs = D3D12Backend::compile_hlsl(kMeshHlsl, "VSMainSkin", "vs_5_1");
    static const wchar_t* snames[2][2] = {{L"pbr_skin_opaque", L"pbr_skin_opaque_ds"}, {L"pbr_skin_blend", L"pbr_skin_blend_ds"}};
    for (int blend = 0; blend < 2; ++blend)
      for (int dbl = 0; dbl < 2; ++dbl)
        skin_pso_[blend][dbl] = make_mesh_pso(be, snames[blend][dbl], kvs.Get(), ps.Get(), blend != 0, dbl != 0, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
  }
  {
    auto svs = D3D12Backend::compile_hlsl(kMeshHlsl, "ShadowVS", "vs_5_1");
    auto sps = D3D12Backend::compile_hlsl(kMeshHlsl, "ShadowPS", "ps_5_1");
    shadow_pso_ = make_mesh_pso(be, L"pbr_shadow", svs.Get(), sps.Get(), false, true, DXGI_FORMAT_R32_FLOAT);
    auto ssvs = D3D12Backend::compile_hlsl(kMeshHlsl, "ShadowVSSkin", "vs_5_1");
    shadow_skin_pso_ = make_mesh_pso(be, L"pbr_shadow_skin", ssvs.Get(), sps.Get(), false, true, DXGI_FORMAT_R32_FLOAT, true);
  }
  {
    auto kvs = D3D12Backend::compile_hlsl(kMeshHlsl, "SkyVS", "vs_5_1");
    auto kps = D3D12Backend::compile_hlsl(kMeshHlsl, "SkyPS", "ps_5_1");
    sky_pso_ = make_sky_pso(be, kvs.Get(), kps.Get());
    auto cps = D3D12Backend::compile_hlsl(kMeshHlsl, "CloudPS", "ps_5_1");
    cloud_pso_ = make_post_pso(be, L"clouds", kvs.Get(), cps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
  }
  {
    try {  // particles are optional: if this does not build, scenes render without them
      auto pvs = D3D12Backend::compile_hlsl(kParticleHlsl, "ParticleVS", "vs_5_1");
      auto pps = D3D12Backend::compile_hlsl(kParticleHlsl, "ParticlePS", "ps_5_1");
      static const wchar_t* pnames[3] = {L"particle_alpha", L"particle_additive", L"particle_premultiplied"};
      for (int k = 0; k < 3; ++k) particle_pso_[k] = make_particle_pso(be, pnames[k], pvs.Get(), pps.Get(), k);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "particle shaders unavailable (%s); particles are not drawn\n", e.what());
    }
  }
  tone_vs_ = D3D12Backend::compile_hlsl(kMeshHlsl, "FullVS", "vs_5_1");
  tone_ps_ = D3D12Backend::compile_hlsl(kMeshHlsl, "PostTonePS", "ps_5_1");
  try {  // morph targets on the GPU; if this does not build, the CPU path stays in use
    auto cs = D3D12Backend::compile_hlsl(kMorphHlsl, "MorphCS", "cs_5_1");
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = be.bindless_root_signature();
    cd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    morph_pso_ = be.create_compute_pso(L"morph", cd);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "morph compute shader unavailable (%s); morph targets use the CPU path\n", e.what());
  }
  try {  // GPU particle simulation; if this does not build, GPU effects are not simulated
    auto cs = D3D12Backend::compile_hlsl(kParticleSimHlsl, "ParticleSimCS", "cs_5_1");
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = be.bindless_root_signature();
    cd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    psim_pso_ = be.create_compute_pso(L"particle_sim", cd);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "particle simulation shader unavailable (%s); GPU particle effects are not simulated\n", e.what());
  }
  try {  // GPU cluster culling + indirect draws; if this does not build, clustered meshes draw their full-detail level
    auto cs = D3D12Backend::compile_hlsl(kClusterCullHlsl, "ClusterCullCS", "cs_5_1");
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = be.bindless_root_signature();
    cd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    cull_pso_ = be.create_compute_pso(L"cluster_cull", cd);
    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC sd{};
    sd.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    sd.NumArgumentDescs = 1;
    sd.pArgumentDescs = &arg;
    check(be.device()->CreateCommandSignature(&sd, nullptr, IID_PPV_ARGS(&cl_sig_)), "CreateCommandSignature");
  } catch (const std::exception& e) {
    cull_pso_.Reset();
    cl_sig_.Reset();
    std::fprintf(stderr, "cluster culling unavailable (%s); clustered meshes draw at full detail\n", e.what());
  }
  try {  // GPU Hi-Z pyramid (SceneRenderOptions::gpu_hiz); without it the option does nothing
    auto hs = D3D12Backend::compile_hlsl(kHizBuildHlsl, "HizBuildCS", "cs_5_1");
    D3D12_COMPUTE_PIPELINE_STATE_DESC hd{};
    hd.pRootSignature = be.bindless_root_signature();
    hd.CS = {hs->GetBufferPointer(), hs->GetBufferSize()};
    hiz_pso_ = be.create_compute_pso(L"hiz_build", hd);
  } catch (const std::exception& e) {
    hiz_pso_.Reset();
    std::fprintf(stderr, "GPU Hi-Z unavailable (%s)\n", e.what());
  }
  {
    auto pvs = D3D12Backend::compile_hlsl(kMeshHlsl, "PrepassVS", "vs_5_1");
    auto pps = D3D12Backend::compile_hlsl(kMeshHlsl, "PrepassPS", "ps_5_1");
    prepass_pso_ = make_mesh_pso(be, L"pbr_prepass", pvs.Get(), pps.Get(), false, true, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto spvs = D3D12Backend::compile_hlsl(kMeshHlsl, "PrepassVSSkin", "vs_5_1");
    prepass_skin_pso_ = make_mesh_pso(be, L"pbr_prepass_skin", spvs.Get(), pps.Get(), false, true, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
    auto sps = D3D12Backend::compile_hlsl(kMeshHlsl, "SsaoPS", "ps_5_1");
    auto bps = D3D12Backend::compile_hlsl(kMeshHlsl, "BlurPS", "ps_5_1");
    auto kps = D3D12Backend::compile_hlsl(kMeshHlsl, "BloomPS", "ps_5_1");
    ssao_pso_ = make_post_pso(be, L"post_ssao", tone_vs_.Get(), sps.Get(), DXGI_FORMAT_R32_FLOAT);
    blur_pso_ = make_post_pso(be, L"post_blur", tone_vs_.Get(), bps.Get(), DXGI_FORMAT_R32_FLOAT);
    auto tps = D3D12Backend::compile_hlsl(kMeshHlsl, "TaaPS", "ps_5_1");
    taa_pso_ = make_post_pso(be, L"post_taa", tone_vs_.Get(), tps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto dps = D3D12Backend::compile_hlsl(kMeshHlsl, "DofPS", "ps_5_1");
    dof_pso_ = make_post_pso(be, L"post_dof", tone_vs_.Get(), dps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto shps = D3D12Backend::compile_hlsl(kMeshHlsl, "ShaftsPS", "ps_5_1");
    shafts_pso_ = make_post_pso(be, L"post_shafts", tone_vs_.Get(), shps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    bloom_pso_ = make_post_pso(be, L"post_bloom", tone_vs_.Get(), kps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto als = D3D12Backend::compile_hlsl(kMeshHlsl, "AeLumPS", "ps_5_1");
    auto aas = D3D12Backend::compile_hlsl(kMeshHlsl, "AeAdaptPS", "ps_5_1");
    ae_lum_pso_ = make_post_pso(be, L"post_ae_lum", tone_vs_.Get(), als.Get(), DXGI_FORMAT_R32_FLOAT);
    ae_adapt_pso_ = make_post_pso(be, L"post_ae_adapt", tone_vs_.Get(), aas.Get(), DXGI_FORMAT_R32_FLOAT);
  }
  tonemap_pso(D3D12Backend::kBackbufferFormat);
}

D3D12SceneRenderer::D3D12SceneRenderer(D3D12Backend& be, const SceneAssets& assets) : D3D12SceneRenderer(be) {
  set_assets(&assets);
  sync();
}

void D3D12SceneRenderer::release_history() {
  if (!hist_) return;
  be_->wait_idle();
  be_->forget_resource(hist_.Get());
  hist_.Reset();
  hist_w_ = hist_h_ = 0;
  hist_valid_ = false;
}

void D3D12SceneRenderer::release_ae() {
  if (!ae_hist_) return;
  be_->wait_idle();
  be_->forget_resource(ae_hist_.Get());
  ae_hist_.Reset();
  ae_valid_ = false;
}

void D3D12SceneRenderer::ensure_ae() {
  if (ae_hist_) return;
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = 1;
  rd.Height = 1;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R32_FLOAT;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  check(be_->device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&ae_hist_)), "auto exposure");
  ae_valid_ = false;
}

void D3D12SceneRenderer::release_cloud_history() {
  if (!cloud_hist_) return;
  be_->wait_idle();
  be_->forget_resource(cloud_hist_.Get());
  cloud_hist_.Reset();
  cloud_hist_w_ = cloud_hist_h_ = 0;
  cloud_hist_valid_ = false;
}

void D3D12SceneRenderer::ensure_cloud_history(uint32_t w, uint32_t h) {
  if (cloud_hist_ && cloud_hist_w_ == w && cloud_hist_h_ == h) return;
  release_cloud_history();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = w;
  rd.Height = h;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  check(be_->device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&cloud_hist_)), "cloud history");
  cloud_hist_w_ = w;
  cloud_hist_h_ = h;
  cloud_hist_valid_ = false;
}

void D3D12SceneRenderer::ensure_history(uint32_t w, uint32_t h) {
  if (hist_ && hist_w_ == w && hist_h_ == h) return;
  release_history();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = w;
  rd.Height = h;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  check(be_->device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&hist_)), "taa history");
  hist_w_ = w;
  hist_h_ = h;
  hist_valid_ = false;
}

// Replaced while rendering (the sky's images several times a second while its clock runs): the old texture is released once the frames in flight that
// may still sample it have retired, its bindless slot likewise -- no wait for the GPU.
void D3D12SceneRenderer::release_clouds() {
  if (cloud_slot_ != ~0u) be_->bindless_remove_image(cloud_slot_);
  cloud_slot_ = ~0u;
  be_->retire_resource(std::move(cloud_tex_));
  cloud_tex_.Reset();
  if (cloud_detail_slot_ != ~0u) be_->bindless_remove_image(cloud_detail_slot_);
  cloud_detail_slot_ = ~0u;
  if (cloud_detail_tex_) be_->retire_resource(std::move(cloud_detail_tex_));
  cloud_detail_tex_.Reset();
  cloud_id_ = 0;
}

void D3D12SceneRenderer::release_sky() {
  for (uint32_t* s : {&sky_view_slot_, &sky_aer_slot_}) {
    if (*s != ~0u) be_->bindless_remove_image(*s);
    *s = ~0u;
  }
  be_->retire_resource(std::move(sky_view_tex_));
  be_->retire_resource(std::move(sky_aer_tex_));
  sky_view_tex_.Reset();
  sky_aer_tex_.Reset();
  sky_id_ = 0;
}

void D3D12SceneRenderer::release_env() {
  if (env_slot_ != ~0u) be_->bindless_remove_image(env_slot_);
  env_slot_ = ~0u;
  be_->retire_resource(std::move(env_tex_));
  env_tex_.Reset();
  env_id_ = 0;
}

void D3D12SceneRenderer::release_clusters() {
  for (uint32_t* slot : {&cl_slot_jobs_, &cl_slot_cmds_, &cl_slot_counts_})
    if (*slot != ~0u) { be_->bindless_remove_buffer(*slot); *slot = ~0u; }
  for (D3D12BufferRef* b : {&cl_jobs_, &cl_cmds_, &cl_counts_})
    if (b->resource) { be_->destroy_device_buffer(*b); *b = {}; }
  cl_indirect_ = false;
  if (hiz_slot_ != ~0u) { be_->bindless_remove_buffer(hiz_slot_); hiz_slot_ = ~0u; }
  if (hiz_buf_.resource) { be_->destroy_device_buffer(hiz_buf_); hiz_buf_ = {}; }
  if (hiz2_slot_ != ~0u) { be_->bindless_remove_buffer(hiz2_slot_); hiz2_slot_ = ~0u; }
  if (hiz2_buf_.resource) { be_->destroy_device_buffer(hiz2_buf_); hiz2_buf_ = {}; }
  for (ShadowHiz& sh : hiz_sh_) {
    if (sh.slot != ~0u) be_->bindless_remove_buffer(sh.slot);
    if (sh.buf.resource) be_->destroy_device_buffer(sh.buf);
  }
  hiz_sh_.clear();
  hiz_ready_ = false;
}

// Size of the GPU pyramid's level 0 (powers of two, so every level halves exactly) and its level count.
static void hiz_dims(uint32_t width, uint32_t height, uint32_t* pw, uint32_t* ph, uint32_t* levels) {
  auto half_pow2 = [](uint32_t n) { uint32_t p = 1; while (p < n) p <<= 1; return std::clamp(p / 2, 16u, 512u); };
  *pw = half_pow2(width);
  *ph = half_pow2(height);
  uint32_t l = 1;
  for (uint32_t m = std::max(*pw, *ph); m > 1; m >>= 1) ++l;
  *levels = l;
}

GpuCullReport D3D12SceneRenderer::cull_report() {
  GpuCullReport r;
  const std::vector<uint32_t> sel = cluster_selected();
  for (size_t i = 0; i < sel.size() && i < last_job_kind_.size(); ++i) {
    const uint8_t k = last_job_kind_[i];
    ++r.jobs[k];
    r.empty[k] += sel[i] == 0;
  }
  return r;
}

std::vector<uint32_t> D3D12SceneRenderer::cluster_selected() {
  be_->wait_idle();
  std::vector<uint32_t> out(cl_job_count_, 0);
  if (cl_readback_.ptr && cl_job_count_ && cl_readback_.size >= size_t(cl_job_count_) * 12) {
    const uint32_t* c = static_cast<const uint32_t*>(cl_readback_.ptr);
    for (uint32_t j = 0; j < cl_job_count_; ++j) out[j] = c[j] + c[2 * cl_job_count_ + j];
  }
  return out;
}

std::vector<uint32_t> D3D12SceneRenderer::cluster_late() {
  be_->wait_idle();
  std::vector<uint32_t> out(cl_job_count_, 0);
  if (cl_readback_.ptr && cl_job_count_ && cl_readback_.size >= size_t(cl_job_count_) * 12) {
    const uint32_t* c = static_cast<const uint32_t*>(cl_readback_.ptr);
    for (uint32_t j = 0; j < cl_job_count_; ++j) out[j] = c[2 * cl_job_count_ + j];
  }
  return out;
}

D3D12SceneRenderer::~D3D12SceneRenderer() {
  be_->wait_idle();
  release_clusters();
  for (auto& kv : gpu_sets_) release_gpu_set(kv.second);
  gpu_sets_.clear();
  if (gpu_data_slot_ != ~0u) be_->bindless_remove_buffer(gpu_data_slot_);
  if (gpu_data_.resource) be_->destroy_device_buffer(gpu_data_);
  release_content();
  release_env();
  release_sky();
  release_clouds();
  release_history();
  release_cloud_history();
  release_ae();
  be_->bindless_remove_image(white_slot_);
}

ID3D12PipelineState* D3D12SceneRenderer::tonemap_pso(DXGI_FORMAT fmt) {
  auto it = tone_pso_.find(int(fmt));
  if (it != tone_pso_.end()) return it->second.Get();
  const std::wstring name = L"scene_tonemap_" + std::to_wstring(int(fmt));
  return (tone_pso_[int(fmt)] = make_post_pso(*be_, name.c_str(), tone_vs_.Get(), tone_ps_.Get(), fmt)).Get();
}

void D3D12SceneRenderer::release_content() {
  be_->wait_idle();
  for (uint32_t s : slots_) be_->bindless_remove_image(s);
  slots_.clear();
  tex_slot_.clear();
  tex_rev_.clear();
  textures_.clear();
  for (GpuMesh& m : meshes_)
    for (uint32_t slot : {m.slot_dst, m.slot_base, m.slot_delta, m.slot_clusters})
      if (slot != ~0u) be_->bindless_remove_buffer(slot);
  meshes_.clear();
  morph_pending_.clear();
}

void D3D12SceneRenderer::set_assets(const SceneAssets* assets) {
  release_content();
  assets_ = assets;
}

void D3D12SceneRenderer::create_mesh_buffers(const MeshData& m, GpuMesh* out) {
  D3D12Backend& be = *be_;
  GpuMesh& g = *out;
  g.icount = m.indices.size(); g.ccount = m.clusters.size(); g.layout_rev = m.layout_revision;
  if (!m.vertices.empty() && !m.indices.empty()) {
    const size_t vb = m.vertices.size() * sizeof(Vertex), ib = m.indices.size() * sizeof(uint32_t);
    ++up_meshes_;
    up_bytes_ += vb + ib + m.clusters.size() * sizeof(ClusterInfo) + m.skin.size() * sizeof(SkinVertex);
    g.vertices = upload_buffer(be, m.vertices.data(), vb, !m.morphs.empty());
    g.indices = upload_buffer(be, m.indices.data(), ib);
    g.vbv = {g.vertices->GetGPUVirtualAddress(), UINT(vb), UINT(sizeof(Vertex))};
    g.ibv = {g.indices->GetGPUVirtualAddress(), UINT(ib), DXGI_FORMAT_R32_UINT};
    if (!m.clusters.empty()) {
      const size_t cb = m.clusters.size() * sizeof(ClusterInfo);
      g.clusters = upload_buffer(be, m.clusters.data(), cb, true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      g.slot_clusters = be.bindless_add_buffer(g.clusters.Get(), cb);
    }
    if (m.skin.size() == m.vertices.size()) {
      const size_t sb = m.skin.size() * sizeof(SkinVertex);
      g.skin = upload_buffer(be, m.skin.data(), sb);
      g.skin_vbv = {g.skin->GetGPUVirtualAddress(), UINT(sb), UINT(sizeof(SkinVertex))};
    }
  }
  g.vertex_count = m.vertices.size();
}

void D3D12SceneRenderer::sync() {
  if (!assets_) return;
  struct Timer {
    double* acc;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Timer() { *acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
  } sync_timer{&sync_ms_};
  D3D12Backend& be = *be_;
  for (size_t i = meshes_.size(); i < assets_->meshes.size(); ++i) {
    const MeshData& m = assets_->meshes[i];
    GpuMesh g;
    create_mesh_buffers(m, &g);
    g.revision = m.morph_gpu ? m.revision - 1 : m.revision;  // (a GPU-morphed mesh still needs its first blend)
    g.vertex_count = m.vertices.size();
    meshes_.push_back(std::move(g));
  }
  for (size_t i = 0; i < meshes_.size() && i < assets_->meshes.size(); ++i) {  // morphed meshes
    const MeshData& m = assets_->meshes[i];
    GpuMesh& g = meshes_[i];
    if (g.revision == m.revision) continue;
    g.revision = m.revision;
    if (m.morph_gpu && morph_pso_ && g.vertices && !m.base.empty() && m.base.size() == g.vertex_count && !m.morphs.empty()) {  // blended by a compute pass in the next frame
      if (!g.base) {
        const size_t nv = m.base.size(), nt = std::min<size_t>(m.morphs.size(), 24);
        std::vector<float> deltas(nt * nv * 6, 0.f);
        for (size_t t = 0; t < nt; ++t) {
          const MorphTargetData& mt = m.morphs[t];
          for (size_t v = 0; v < nv; ++v)
            for (size_t a = 0; a < 3; ++a) {
              if (mt.dpos.size() == nv * 3) deltas[(t * nv + v) * 6 + a] = mt.dpos[v * 3 + a];
              if (mt.dnorm.size() == nv * 3) { deltas[(t * nv + v) * 6 + 3 + a] = mt.dnorm[v * 3 + a]; g.morph_flags |= 1u; }
            }
        }
        g.base = upload_buffer(be, m.base.data(), nv * sizeof(Vertex), true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g.deltas = upload_buffer(be, deltas.data(), std::max<size_t>(deltas.size(), 1) * 4, true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g.slot_dst = be.bindless_add_buffer(g.vertices.Get(), nv * sizeof(Vertex));
        g.slot_base = be.bindless_add_buffer(g.base.Get(), nv * sizeof(Vertex));
        g.slot_delta = be.bindless_add_buffer(g.deltas.Get(), std::max<size_t>(deltas.size(), 1) * 4);
        g.targets = uint32_t(nt);
      }
      std::fill(std::begin(g.pending_w), std::end(g.pending_w), 0.f);
      for (size_t t = 0; t < m.morph_applied.size() && t < 24; ++t) g.pending_w[t] = m.morph_applied[t];
      if (std::find(morph_pending_.begin(), morph_pending_.end(), uint32_t(i)) == morph_pending_.end()) morph_pending_.push_back(uint32_t(i));
    } else if (m.vertices.size() != g.vertex_count || m.indices.size() != g.icount || m.clusters.size() != g.ccount || m.layout_revision != g.layout_rev) {  // rebuilt (re-clustered): new buffers
      if (g.slot_clusters != ~0u) be.bindless_remove_buffer(g.slot_clusters);
      be.retire_resource(std::move(g.vertices)); be.retire_resource(std::move(g.indices)); be.retire_resource(std::move(g.skin)); be.retire_resource(std::move(g.clusters));  // freed once the frames in flight are done with them
      g.vertices.Reset(); g.indices.Reset(); g.skin.Reset(); g.clusters.Reset();
      g.slot_clusters = ~0u;
      create_mesh_buffers(m, &g);
    } else if (g.vertices && m.vertices.size() == g.vertex_count) {  // CPU morphing: a fresh vertex buffer, the old one is retired
      const size_t vb = m.vertices.size() * sizeof(Vertex);
      be.retire_resource(std::move(g.vertices));   // frames in flight may still read the old buffer
      g.vertices = upload_buffer(be, m.vertices.data(), vb);
      g.vbv = {g.vertices->GetGPUVirtualAddress(), UINT(vb), UINT(sizeof(Vertex))};
    }
  }
  tex_slot_.resize(textures_.size(), kNone);
  for (size_t i = 0; i < textures_.size() && i < assets_->textures.size(); ++i) {  // textures rewritten in place (TextureData::revision, e.g. a painted terrain): upload again
    const TextureData& td = assets_->textures[i];
    if (td.revision == tex_rev_[i] || td.mips.empty()) continue;
    if (tex_slot_[i] != kNone) {
      be.bindless_remove_image(tex_slot_[i]);
      slots_.erase(std::remove(slots_.begin(), slots_.end(), tex_slot_[i]), slots_.end());
      tex_slot_[i] = kNone;
    }
    be.retire_resource(std::move(textures_[i]));   // frames in flight may still sample the old resource: freed after they retire
    textures_[i] = upload_texture(be, td);
    tex_rev_[i] = td.revision;
  }
  for (size_t i = textures_.size(); i < assets_->textures.size(); ++i) {
    textures_.push_back(upload_texture(be, assets_->textures[i]));
    tex_rev_.push_back(assets_->textures[i].revision);
  }
  tex_slot_.resize(assets_->textures.size(), kNone);
  for (const MaterialData& m : assets_->materials)
    for (int t : {m.texture, m.mr_texture, m.normal_texture, m.occlusion_texture, m.emissive_texture}) {
      if (t < 0 || size_t(t) >= textures_.size() || tex_slot_[size_t(t)] != kNone) continue;
      tex_slot_[size_t(t)] = be.bindless_add_image(textures_[size_t(t)].Get());
      slots_.push_back(tex_slot_[size_t(t)]);
    }
  for (const MaterialData& m : assets_->materials)  // detail pattern and its weights (the shader picks their samplers itself)
    for (int t : {m.detail_texture, m.splat_texture, m.splat_texture2, m.layers[0].albedo, m.layers[0].normal, m.layers[1].albedo, m.layers[1].normal,
                  m.layers[2].albedo, m.layers[2].normal, m.layers[3].albedo, m.layers[3].normal, m.layers[4].albedo, m.layers[4].normal,
                  m.layers[5].albedo, m.layers[5].normal, m.layers[6].albedo, m.layers[6].normal, m.layers[7].albedo, m.layers[7].normal}) {
      if (t < 0 || size_t(t) >= textures_.size() || tex_slot_[size_t(t)] != kNone) continue;
      tex_slot_[size_t(t)] = be.bindless_add_image(textures_[size_t(t)].Get());
      slots_.push_back(tex_slot_[size_t(t)]);
    }
}

ComPtr<ID3D12Resource> D3D12SceneRenderer::upload_buffer(D3D12Backend& be, const void* data, size_t size, bool uav, D3D12_RESOURCE_STATES final_state) {
  ID3D12Device* dev = be.device();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = size;
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (uav) bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ComPtr<ID3D12Resource> dst;
  // Buffers always start in COMMON; the first CopyBufferRegion promotes them to COPY_DEST implicitly.
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&dst)), "CreateCommittedResource(buffer)");
  void* mapped = nullptr;
  ComPtr<ID3D12Resource> staging = make_upload(dev, size, &mapped);
  std::memcpy(mapped, data, size);
  be.submit_async([&](ID3D12GraphicsCommandList* cl) {
    cl->CopyBufferRegion(dst.Get(), 0, staging.Get(), 0, size);
    D3D12_RESOURCE_BARRIER b = transition(dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, final_state);
    cl->ResourceBarrier(1, &b);
  }, {staging});
  return dst;
}

ComPtr<ID3D12Resource> D3D12SceneRenderer::upload_texture(D3D12Backend& be, const TextureData& t) {
  if (t.mips.empty() || t.width == 0 || t.height == 0) throw std::runtime_error("empty texture");
  ID3D12Device* dev = be.device();
  D3D12_RESOURCE_DESC td{};
  td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  td.Width = t.width;
  td.Height = t.height;
  td.DepthOrArraySize = 1;
  td.MipLevels = UINT16(t.mips.size());
  switch (t.format) {  // block-compressed formats need a top level that is a multiple of 4 (asset/texture_process.h only compresses those)
    case TextureFormat::BC1: td.Format = t.srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM; break;
    case TextureFormat::BC3: td.Format = t.srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM; break;
    case TextureFormat::BC4: td.Format = DXGI_FORMAT_BC4_UNORM; break;
    case TextureFormat::BC5: td.Format = DXGI_FORMAT_BC5_UNORM; break;
    case TextureFormat::BC7: td.Format = t.srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM; break;
    case TextureFormat::RGBA8:
      td.Format = t.half_float ? DXGI_FORMAT_R16G16B16A16_FLOAT : (t.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
      break;
  }
  td.SampleDesc = {1, 0};
  td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> tex;
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tex)), "CreateCommittedResource(texture)");

  const UINT n = UINT(t.mips.size());
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fp(n);
  std::vector<UINT> rows(n);
  std::vector<UINT64> row_bytes(n);
  UINT64 total = 0;
  dev->GetCopyableFootprints(&td, 0, n, 0, fp.data(), rows.data(), row_bytes.data(), &total);
  void* mapped = nullptr;
  ComPtr<ID3D12Resource> staging = make_upload(dev, total, &mapped);
  for (UINT m = 0; m < n; ++m) {
    uint8_t* dst = static_cast<uint8_t*>(mapped) + fp[m].Offset;
    const uint8_t* src = t.mips[m].data();
    for (UINT r = 0; r < rows[m]; ++r) std::memcpy(dst + size_t(r) * fp[m].Footprint.RowPitch, src + size_t(r) * row_bytes[m], size_t(row_bytes[m]));
  }
  be.submit_async([&](ID3D12GraphicsCommandList* cl) {
    for (UINT m = 0; m < n; ++m) {
      D3D12_TEXTURE_COPY_LOCATION dl{}, sl{};
      dl.pResource = tex.Get();
      dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      dl.SubresourceIndex = m;
      sl.pResource = staging.Get();
      sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      sl.PlacedFootprint = fp[m];
      cl->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    }
    D3D12_RESOURCE_BARRIER b = transition(tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cl->ResourceBarrier(1, &b);
  }, {staging});
  return tex;
}

uint32_t D3D12SceneRenderer::texture_slot(int texture) const {
  if (texture >= 0 && size_t(texture) < tex_slot_.size() && tex_slot_[size_t(texture)] != kNone) return tex_slot_[size_t(texture)];
  return white_slot_;
}

D3D12_GPU_VIRTUAL_ADDRESS D3D12SceneRenderer::upload_block(const std::vector<float>& data) {
  BlockBuf& b = blocks_[block_next_++ % kBlockRing];
  const size_t bytes = data.size() * sizeof(float);
  if (b.capacity < bytes) {
    be_->retire_resource(std::move(b.resource));   // frames in flight may still read it
    size_t cap = std::max<size_t>(b.capacity * 2, 64 * 1024);
    while (cap < bytes) cap *= 2;
    b.resource = make_upload(be_->device(), cap, &b.ptr);
    b.capacity = cap;
  }
  std::memcpy(b.ptr, data.data(), bytes);
  return b.resource->GetGPUVirtualAddress();
}

D3D12BufferRef D3D12SceneRenderer::make_uav_buffer(uint64_t bytes) {
  D3D12BufferRef b = be_->create_device_buffer(bytes);
  be_->submit_async([&](ID3D12GraphicsCommandList* cl) {
    D3D12_RESOURCE_BARRIER bar = transition(b.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cl->ResourceBarrier(1, &bar);
  });
  return b;  // (bindless buffers are UAV views: this class keeps them in UNORDERED_ACCESS by hand, outside the graph's tracking)
}

void D3D12SceneRenderer::release_gpu_set(GpuSet& s) {
  for (GpuEmitter& e : s.em) {
    if (e.slot_state != ~0u) be_->bindless_remove_buffer(e.slot_state);
    if (e.slot_inst != ~0u) be_->bindless_remove_buffer(e.slot_inst);
    if (e.state.resource) be_->destroy_device_buffer(e.state);
    if (e.inst.resource) be_->destroy_device_buffer(e.inst);
    e = GpuEmitter{};
  }
  s.em.clear();
}

bool D3D12SceneRenderer::particle_state(uint64_t key, uint32_t emitter, std::vector<float>* words) {
  auto it = gpu_sets_.find(key);
  if (it == gpu_sets_.end() || emitter >= it->second.em.size() || !it->second.em[emitter].readback.ptr) return false;
  be_->wait_idle();
  const GpuEmitter& e = it->second.em[emitter];
  words->resize(size_t(e.capacity) * gpu_particles::kStateWords);
  std::memcpy(words->data(), e.readback.ptr, words->size() * sizeof(float));
  return true;
}

D3D12_VERTEX_BUFFER_VIEW D3D12SceneRenderer::upload_particles(const std::vector<ParticleInstance>& inst) {
  ParticleBuf& b = particle_bufs_[particle_next_++ % 4];
  const size_t bytes = inst.size() * sizeof(ParticleInstance);
  if (b.capacity < bytes) {
    be_->wait_idle();
    size_t cap = std::max<size_t>(b.capacity * 2, 256 * 1024);
    while (cap < bytes) cap *= 2;
    b.resource = make_upload(be_->device(), cap, &b.ptr);
    b.capacity = cap;
  }
  std::memcpy(b.ptr, inst.data(), bytes);
  return {b.resource->GetGPUVirtualAddress(), UINT(bytes), UINT(sizeof(ParticleInstance))};
}

SceneRenderStats D3D12SceneRenderer::render(D3D12Backend& be, World& world, Entity camera, const float clear[3]) {
  SceneRenderOptions opt;
  if (clear)
    for (int i = 0; i < 3; ++i) opt.clear_color[i] = clear[i];
  return render(be, world, camera, opt);
}

SceneRenderStats D3D12SceneRenderer::render(D3D12Backend& be, World& world, Entity camera, const SceneRenderOptions& options) {
  const float aspect = float(be.width()) / float(std::max(be.height(), 1u));
  ViewSpec view;
  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  SceneRenderOptions opt = options;
  opt.draw_scene = view_from_camera(world, camera, aspect, &view);  // no usable camera: just the cleared background
  SceneRenderStats stats = add_passes(g, world, view, bb, be.width(), be.height(), opt);
  be.bind_backbuffer(bb);
  CompiledGraph plan = g.compile();
  g.execute(plan, be);
  return stats;
}

SceneRenderStats D3D12SceneRenderer::add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle bb, uint32_t width,
                                                uint32_t height, const SceneRenderOptions& opt) {
  struct FrameState {
    DrawList dl;
    std::vector<SceneLight> lights;
    std::vector<std::vector<DrawItem>> tile_casters;  // per shadow-atlas tile
    Environment env;
    ShadowSetup shadow;
    uint32_t shadow_slot = ~0u;
    uint32_t env_slot = ~0u;
    uint32_t ao_slot = ~0u;
    bool two_phase = false;  // late re-test of the clusters only the old pyramid hid (SceneRenderOptions::hiz_two_phase)
    Mat4 unjit_vp, prev_vp;  // TAA: this and the previous frame's view-projection without jitter
    SkinPalette palette;     // joint matrices of the skins in use
    std::vector<uint32_t> transient_slots;  // bindless slots added this frame; freed together once the last pass has recorded
    D3D12_GPU_VIRTUAL_ADDRESS block = 0;
    ParticleFrame particles;
    WindFrame wind;
    SkyFrame sky;   // valid when has_sky (its table pointers are not used after the upload)
    bool has_sky = false;
    std::vector<MaterialData> extra_materials;  // tinted copies of materials made for mesh particles (indices follow the assets')
    struct GpuJob {
      GpuEmitter* em;
      const GpuEmitterRun* run;
      uint32_t base;   // float offset of the run's data in the frame's upload
      bool clear;      // zero the state before the steps (new buffers, play())
    };
    std::vector<GpuJob> gpu_jobs;
    ID3D12Resource* gpu_upload = nullptr;
    size_t gpu_upload_bytes = 0;
    // GPU cluster culling: one job per (clustered draw, view); draws find theirs by the DrawItem's address (the lists are not modified after this point)
    std::unordered_map<const DrawItem*, uint32_t> cl_job_of;
    std::vector<float> cl_data;          // 72 floats per job, then the depth pyramid (see shaders/cluster_cull.comp)
    std::vector<uint32_t> cl_cmd_base;   // per job: first command of its slice
    uint32_t cl_commands = 0;
    std::vector<uint8_t> job_kind;   // GpuCullReport kind per job
    uint32_t first_item_job = 0, item_jobs = 0;   // whole-item occlusion jobs (non-clustered submeshes), the last jobs
    ID3D12Resource* cl_upload = nullptr;
  };
  auto st = std::make_shared<FrameState>();
  st->env = opt.env;
  const bool scene = assets_ && opt.draw_scene;
  if (scene && opt.particles) st->particles = *opt.particles;
  if (scene && opt.wind) st->wind = *opt.wind;
  if (scene && psim_pso_ && !st->particles.gpu.empty()) {  // GPU particles: make sure every emitter has its buffers and gather this frame's data into one upload
    using namespace gpu_particles;
    ++gpu_frame_;
    size_t total = 0;
    for (const GpuParticleSet& set : st->particles.gpu)
      for (const GpuEmitterRun& run : set.emitters) total += run.data.size();
    ParticleBuf& up = gpu_upload_[gpu_upload_next_++ % 4];
    const size_t bytes = std::max<size_t>(total * sizeof(float), 4);
    if (up.capacity < bytes) {
      be_->retire_resource(std::move(up.resource));
      size_t cap = std::max<size_t>(up.capacity * 2, 256 * 1024);
      while (cap < bytes) cap *= 2;
      up.resource = make_upload(be_->device(), cap, &up.ptr);
      up.capacity = cap;
    }
    if (gpu_data_.size < bytes) {  // the device-side copy of the upload
      if (gpu_data_slot_ != ~0u) be_->bindless_remove_buffer(gpu_data_slot_);
      if (gpu_data_.resource) be_->retire_device_buffer(gpu_data_);
      size_t cap = std::max<size_t>(gpu_data_.size * 2, 256 * 1024);
      while (cap < bytes) cap *= 2;
      gpu_data_ = make_uav_buffer(cap);
      gpu_data_slot_ = be_->bindless_add_buffer(gpu_data_.resource, gpu_data_.size);
    }
    uint32_t base = 0;
    for (const GpuParticleSet& set : st->particles.gpu) {
      GpuSet& gs = gpu_sets_[set.key];
      gs.last_frame = gpu_frame_;
      if (gs.em.size() != set.emitters.size()) {
        release_gpu_set(gs);
        gs.em.resize(set.emitters.size());
      }
      for (size_t i = 0; i < set.emitters.size(); ++i) {
        const GpuEmitterRun& run = set.emitters[i];
        GpuEmitter& e = gs.em[i];
        bool fresh = false;
        if (e.capacity != run.capacity) {
          if (e.slot_state != ~0u) be_->bindless_remove_buffer(e.slot_state);
          if (e.slot_inst != ~0u) be_->bindless_remove_buffer(e.slot_inst);
          if (e.state.resource) be_->destroy_device_buffer(e.state);
          if (e.inst.resource) be_->destroy_device_buffer(e.inst);
          e.state = make_uav_buffer(uint64_t(run.capacity) * kStateWords * 4);
          e.inst = make_uav_buffer(uint64_t(run.capacity) * kInstanceWords * 4);
          e.slot_state = be_->bindless_add_buffer(e.state.resource, e.state.size);
          e.slot_inst = be_->bindless_add_buffer(e.inst.resource, e.inst.size);
          e.capacity = run.capacity;
          e.inst_vb = false;
          e.readback = {};
          fresh = true;
        }
        if (gpu_readback_ && !e.readback.ptr) e.readback = be_->create_host_buffer(uint64_t(run.capacity) * kStateWords * 4);
        std::memcpy(static_cast<float*>(up.ptr) + base, run.data.data(), run.data.size() * sizeof(float));
        st->gpu_jobs.push_back({&e, &run, base, set.reset || fresh});
        base += uint32_t(run.data.size());
      }
    }
    st->gpu_upload = up.resource.Get();
    st->gpu_upload_bytes = size_t(base) * sizeof(float);
    for (auto it = gpu_sets_.begin(); it != gpu_sets_.end();) {  // effects that stopped appearing
      if (it->second.last_frame + 4 < gpu_frame_) {
        be_->wait_idle();
        release_gpu_set(it->second);
        it = gpu_sets_.erase(it);
      } else ++it;
    }
  }
  Mat4 unjit_vp{};
  uint32_t occluded = 0, lod_draws = 0;
  // HDR environment: (re)upload when the map changed
  if (opt.env.map && opt.env.map->id != env_id_) {
    release_env();
    env_tex_ = upload_texture(*be_, opt.env.map->texture);
    env_slot_ = be_->bindless_add_image(env_tex_.Get());
    env_id_ = opt.env.map->id;
  } else if (!opt.env.map && env_tex_) {
    release_env();
  }
  st->env_slot = opt.env.map ? env_slot_ : ~0u;
  // physical sky: (re)upload its tables when they changed
  if (opt.sky && opt.sky->view_lut && opt.sky->aerial_lut && opt.sky->lut_id != sky_id_) {
    release_sky();
    sky_view_tex_ = upload_texture(*be_, *opt.sky->view_lut);
    sky_view_slot_ = be_->bindless_add_image(sky_view_tex_.Get());
    sky_aer_tex_ = upload_texture(*be_, *opt.sky->aerial_lut);
    sky_aer_slot_ = be_->bindless_add_image(sky_aer_tex_.Get());
    sky_id_ = opt.sky->lut_id;
  } else if (!opt.sky && sky_view_tex_) {
    release_sky();
  }
  if (opt.sky && opt.sky->cloud_noise && opt.sky->cloud_noise_id != cloud_id_) {
    release_clouds();
    cloud_tex_ = upload_texture(*be_, *opt.sky->cloud_noise);
    cloud_slot_ = be_->bindless_add_image(cloud_tex_.Get());
    if (opt.sky->cloud_detail) {
      cloud_detail_tex_ = upload_texture(*be_, *opt.sky->cloud_detail);
      cloud_detail_slot_ = be_->bindless_add_image(cloud_detail_tex_.Get());
    }
    cloud_id_ = opt.sky->cloud_noise_id;
  }
  st->has_sky = opt.sky && sky_view_tex_;
  if (st->has_sky) st->sky = *opt.sky;
  if (scene) {
    st->palette = build_skin_palette(world, *assets_);
    ViewSpec lod_view = view;
    lod_view.lod_scale = opt.lod_scale;
    lod_view.force_lod = opt.force_lod;
    st->dl = build_draw_list(world, *assets_, lod_view, &st->palette);
    for (const DrawItem& it : st->dl.opaque) lod_draws += it.lod > 0;
    for (const DrawItem& it : st->dl.blend) lod_draws += it.lod > 0;
    if (!st->particles.meshes.empty()) append_particle_meshes(&st->dl, *assets_, st->particles, &st->extra_materials);
    if (opt.occlusion) {
      const size_t before = st->dl.opaque.size();
      opt.occlusion->cull(&st->dl, *assets_, width, height);
      occluded = uint32_t(before - st->dl.opaque.size());
    }
    if (opt.taa) {
      unjit_vp = st->dl.view_proj;
      st->unjit_vp = unjit_vp;
      const float jx = (halton(taa_frame_ % 8, 2) - 0.5f) * 2.f / float(width), jy = (halton(taa_frame_ % 8, 3) - 0.5f) * 2.f / float(height);
      st->dl.proj = jitter_projection(st->dl.proj, jx, jy);
      st->dl.view_proj = st->dl.proj * st->dl.view;
    }
    if (opt.taa) motion_.apply(&st->dl, &st->palette);
    else motion_.reset();
    st->lights = gather_lights(world, opt.env, opt.shadows);
    append_particle_lights(&st->lights, st->particles);
    const std::vector<DrawItem> casters = opt.shadows ? build_shadow_casters(world, *assets_, &st->palette, &lod_view) : std::vector<DrawItem>{};
    st->shadow = build_shadow_setup(world, *assets_, st->lights, view, casters, opt.shadows);
    for (const ShadowTile& t : st->shadow.tiles) st->tile_casters.push_back(cull_casters(casters, *assets_, t.view_proj));
  }
  if (scene && opt.clusters && gpu_clusters()) {  // GPU cluster culling jobs
    const float pxs = 0.5f * float(height) * st->dl.proj.at(1, 1);
    float planes[6][4];
    frustum_planes_normalized(st->dl.view_proj, planes);
    auto add = [&](const DrawItem& it, bool frustum) {
      if (it.mesh >= meshes_.size() || it.mesh >= assets_->meshes.size() || it.submesh >= assets_->meshes[it.mesh].submeshes.size()) return;
      const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
      const GpuMesh& gm = meshes_[it.mesh];
      if (!sm.cluster_count || gm.slot_clusters == ~0u || !gm.vertices) return;
      if (it.skin_offset != ~0u && sm.skinned) return;
      const uint32_t job = uint32_t(st->cl_cmd_base.size());
      st->cl_job_of[&it] = job;
      st->cl_cmd_base.push_back(st->cl_commands);
      st->cl_commands += sm.cluster_count;
      cluster_jobs::append_job(&st->cl_data, gm.slot_clusters, sm.cluster_count, st->cl_cmd_base.back(), frustum ? cluster_jobs::kFlagFrustumOcclusion : 0u, it.model, pxs,
                               opt.cluster_pixels, st->dl.camera_position, planes);
    };
    for (const DrawItem& it : st->dl.opaque) add(it, true);
    for (const DrawItem& it : st->dl.blend) add(it, true);
    st->job_kind.assign(st->cl_cmd_base.size(), 0);
    // Shadow tiles: a pyramid per tile from last frame's shadow atlas (see the hiz_build_shadow pass), valid while the light looks the same way
    std::vector<uint8_t> sh_use(st->tile_casters.size(), 0);
    const bool sh_hiz = opt.gpu_hiz && opt.shadows && cull_pso_ && hiz_pso_ && !st->shadow.tiles.empty() && st->tile_casters.size() == st->shadow.tiles.size();
    if (sh_hiz) {
      if (hiz_sh_.size() < st->shadow.tiles.size()) hiz_sh_.resize(st->shadow.tiles.size());
      for (size_t t = 0; t < st->shadow.tiles.size(); ++t) {
        ShadowHiz& sh = hiz_sh_[t];
        const ShadowTile& tile = st->shadow.tiles[t];
        uint32_t pw = 0, ph = 0, pl = 0;
        hiz_dims(tile.rect[2], tile.rect[2], &pw, &ph, &pl);
        if (sh.w != pw || sh.h != ph || !sh.buf.resource) {
          if (sh.slot != ~0u) be_->bindless_remove_buffer(sh.slot);
          if (sh.buf.resource) be_->retire_device_buffer(sh.buf);
          size_t words = 0;
          for (uint32_t l = 0; l < pl; ++l) words += size_t(std::max(pw >> l, 1u)) * std::max(ph >> l, 1u);
          sh.buf = make_uav_buffer(words * 4);
          sh.slot = be_->bindless_add_buffer(sh.buf.resource, sh.buf.size);
          sh.w = pw; sh.h = ph; sh.levels = pl;
          sh.ready = false;
        }
        sh_use[t] = sh.ready && cluster_jobs::shadow_view_compatible(sh.vp, sh.perspective, tile.view_proj, tile.perspective != 0.f);
      }
    }
    auto fill_tile_job = [&](float* f, const ShadowHiz& sh) { cluster_jobs::set_tile_pyramid(f, sh.w, sh.h, sh.levels, sh.vp, sh.slot); };
    for (size_t t = 0; t < st->tile_casters.size(); ++t) {
      const uint32_t j0 = uint32_t(st->cl_cmd_base.size());
      for (const DrawItem& it : st->tile_casters[t]) add(it, false);
      st->job_kind.resize(st->cl_cmd_base.size(), 2);
      if (sh_use[t]) for (uint32_t j = j0; j < st->cl_cmd_base.size(); ++j) fill_tile_job(st->cl_data.data() + size_t(j) * 72, hiz_sh_[t]);
    }
    // GPU Hi-Z: the pyramid of the previous frame's depth, in its own buffer (kHizBuildHlsl writes it at the end of this frame's passes)
    uint32_t hiz_pw = 0, hiz_ph = 0, hiz_pl = 0;
    hiz_dims(width, height, &hiz_pw, &hiz_ph, &hiz_pl);
    // Item jobs: plain (non-clustered) opaque and blended submeshes of the main view, and the casters of every shadow tile that has a pyramid, get one job with one synthetic
    // cluster so the same shader occlusion-tests them as a whole
    const bool main_items = opt.gpu_hiz && cull_pso_ && hiz_pso_ && hiz_ready_ && hiz_w_ == hiz_pw && hiz_h_ == hiz_ph;
    bool any_tile = false;
    for (uint8_t u : sh_use) any_tile = any_tile || u;
    if (main_items || any_tile) {
      struct ItemRef { const DrawItem* it; int tile; };
      std::vector<ItemRef> items;
      auto eligible = [&](const DrawItem& it) {
        if (it.mesh >= meshes_.size() || it.mesh >= assets_->meshes.size() || it.submesh >= assets_->meshes[it.mesh].submeshes.size()) return false;
        const MeshData& md = assets_->meshes[it.mesh];
        const SubMesh& sm = md.submeshes[it.submesh];
        return !(sm.cluster_count || sm.index_count == 0 || sm.skinned || !md.morphs.empty() || !meshes_[it.mesh].vertices);
      };
      if (main_items) {
        for (const DrawItem& it : st->dl.opaque) if (eligible(it)) items.push_back({&it, -1});
        for (const DrawItem& it : st->dl.blend) if (eligible(it)) items.push_back({&it, -1});
      }
      for (size_t t = 0; t < st->tile_casters.size(); ++t)
        if (sh_use[t]) for (const DrawItem& it : st->tile_casters[t]) if (eligible(it)) items.push_back({&it, int(t)});
      st->first_item_job = uint32_t(st->cl_cmd_base.size());
      st->item_jobs = uint32_t(items.size());
      for (const ItemRef& ir : items) {
        const DrawItem& it = *ir.it;
        const uint32_t job = uint32_t(st->cl_cmd_base.size());
        st->cl_job_of[&it] = job;
        st->cl_cmd_base.push_back(st->cl_commands);
        st->job_kind.push_back(ir.tile >= 0 ? 3 : 1);
        st->cl_commands += 1;
        float* f = cluster_jobs::append_job(&st->cl_data, cl_slot_jobs_, 1, st->cl_cmd_base.back(), cluster_jobs::kFlagFrustumOcclusion | cluster_jobs::kFlagItem, it.model,
                                            pxs, opt.cluster_pixels, st->dl.camera_position, planes);
        if (ir.tile >= 0) fill_tile_job(f, hiz_sh_[size_t(ir.tile)]);
      }
      // their records follow the last job: bounding sphere, error 0 (always accepted), no parent, the submesh's index range and base vertex
      const uint32_t rec0 = uint32_t(st->cl_data.size());
      for (size_t k = 0; k < items.size(); ++k) {
        const MeshData& imd = assets_->meshes[items[k].it->mesh];
        const SubMesh& sm = imd.submeshes[items[k].it->submesh];
        uint32_t first = 0, count = 0;
        lod_range(imd, sm, items[k].it->lod, &first, &count);
        cluster_jobs::append_item_record(&st->cl_data, sm, first, count);
        const uint32_t off = rec0 + uint32_t(k) * 12;
        std::memcpy(st->cl_data.data() + (st->first_item_job + k) * 72 + 69, &off, 4);
      }
    }
    if (opt.gpu_hiz && hiz_pso_ && !st->cl_cmd_base.empty() && (hiz_w_ != hiz_pw || hiz_h_ != hiz_ph || !hiz_buf_.resource)) {
      be_->wait_idle();
      if (hiz_slot_ != ~0u) be_->bindless_remove_buffer(hiz_slot_);
      if (hiz_buf_.resource) be_->destroy_device_buffer(hiz_buf_);
      size_t words = 0;
      for (uint32_t l = 0; l < hiz_pl; ++l) words += size_t(std::max(hiz_pw >> l, 1u)) * std::max(hiz_ph >> l, 1u);
      hiz_buf_ = make_uav_buffer(words * 4);
      hiz_slot_ = be_->bindless_add_buffer(hiz_buf_.resource, hiz_buf_.size);
      hiz_w_ = hiz_pw; hiz_h_ = hiz_ph; hiz_levels_ = hiz_pl;
      hiz_ready_ = false;
      if (hiz2_slot_ != ~0u) { be_->bindless_remove_buffer(hiz2_slot_); hiz2_slot_ = ~0u; }
      if (hiz2_buf_.resource) { be_->destroy_device_buffer(hiz2_buf_); hiz2_buf_ = {}; }
    }
    if (opt.gpu_hiz && hiz_pso_ && opt.hiz_two_phase && hiz_buf_.resource && !hiz2_buf_.resource && !st->cl_cmd_base.empty()) {
      size_t words = 0;
      for (uint32_t l = 0; l < hiz_pl; ++l) words += size_t(std::max(hiz_pw >> l, 1u)) * std::max(hiz_ph >> l, 1u);
      hiz2_buf_ = make_uav_buffer(words * 4);
      hiz2_slot_ = be_->bindless_add_buffer(hiz2_buf_.resource, hiz2_buf_.size);
    }
    st->two_phase = opt.gpu_hiz && opt.hiz_two_phase && hiz_pso_ && hiz2_buf_.resource && !st->cl_cmd_base.empty();
    if (opt.gpu_hiz && hiz_pso_ && hiz_ready_ && hiz_w_ == hiz_pw && hiz_h_ == hiz_ph && !st->cl_cmd_base.empty()) {
      for (uint32_t j = 0; j < st->cl_cmd_base.size(); ++j) {
        float* f = st->cl_data.data() + size_t(j) * 72;
        uint32_t fl;
        std::memcpy(&fl, f + 3, 4);
        if (!(fl & 1u) || (fl & 8u)) continue;
        const uint32_t w[4] = {0, hiz_w_, hiz_h_, hiz_levels_};
        std::memcpy(f + 48, w, sizeof w);
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) f[52 + r * 4 + c] = hiz_vp_.at(r, c);
        const uint32_t slot1 = hiz_slot_ + 1;
        std::memcpy(f + 68, &slot1, 4);
        if (st->two_phase) { fl |= 2u; std::memcpy(f + 3, &fl, 4); }   // queue what only the old pyramid hides
      }
    } else if (opt.occlusion && !st->cl_cmd_base.empty()) {  // the occluders' depth pyramid, appended to the jobs: main-view jobs test their clusters against it
      OcclusionDepth od;
      if (opt.occlusion->depth_pyramid(&od) && od.levels > 0) {
        const uint32_t jobs_n = uint32_t(st->cl_cmd_base.size()), poff = uint32_t(st->cl_data.size());
        st->cl_data.insert(st->cl_data.end(), od.data.begin(), od.data.end());
        for (uint32_t j = 0; j < jobs_n; ++j) {
          float* f = st->cl_data.data() + size_t(j) * 72;
          uint32_t fl;
          std::memcpy(&fl, f + 3, 4);
          if (!(fl & 1u) || (fl & 8u)) continue;
          const uint32_t w[4] = {poff, od.width, od.height, od.levels};
          std::memcpy(f + 48, w, sizeof w);
          for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) f[52 + r * 4 + c] = od.view_proj.at(r, c);
        }
      }
    }
    cl_job_count_ = uint32_t(st->cl_cmd_base.size());
    last_job_kind_ = st->job_kind;
    if (!st->cl_cmd_base.empty()) {
      const size_t need_jobs = st->cl_data.size() * 4, need_cmds = size_t(st->cl_commands) * 44 /* commands | late commands | late list */, need_counts = st->cl_cmd_base.size() * 12 /* phase 1 | queued | phase 2 */;
      if (cl_jobs_.size < need_jobs || cl_cmds_.size < need_cmds || cl_counts_.size < need_counts) {
        if (cl_indirect_) {  // bring the pair back to UAV before any of it is replaced
          be_->submit_async([&](ID3D12GraphicsCommandList* cl) {
            D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                                              transition(cl_counts_.resource, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
            cl->ResourceBarrier(2, bars);
          });
          cl_indirect_ = false;
        }
        auto grow = [&](D3D12BufferRef* b, uint32_t* slot, size_t bytes) {
          if (b->size >= bytes) return;
          if (*slot != ~0u) be_->bindless_remove_buffer(*slot);
          if (b->resource) be_->retire_device_buffer(*b);   // in-flight frames keep using the old one
          size_t cap = std::max<size_t>(b->size * 2, 64 * 1024);
          while (cap < bytes) cap *= 2;
          *b = make_uav_buffer(cap);
          *slot = be_->bindless_add_buffer(b->resource, b->size);
        };
        grow(&cl_jobs_, &cl_slot_jobs_, need_jobs);
        grow(&cl_cmds_, &cl_slot_cmds_, need_cmds);
        grow(&cl_counts_, &cl_slot_counts_, need_counts);
      }
      ParticleBuf& up = cl_upload_[cl_upload_next_++ % 4];
      const size_t jb = st->cl_data.size() * 4;
      if (up.capacity < jb) {
        be_->retire_resource(std::move(up.resource));
        size_t cap = std::max<size_t>(up.capacity * 2, 64 * 1024);
        while (cap < jb) cap *= 2;
        up.resource = make_upload(be_->device(), cap, &up.ptr);
        up.capacity = cap;
      }
      for (uint32_t k = 0; k < st->item_jobs; ++k) std::memcpy(st->cl_data.data() + size_t(st->first_item_job + k) * 72, &cl_slot_jobs_, 4);   // item jobs read their record from the jobs buffer
      std::memcpy(up.ptr, st->cl_data.data(), jb);
      st->cl_upload = up.resource.Get();
      if (cl_readback_on_ && cl_readback_.size < cl_job_count_ * 12) cl_readback_ = be_->create_host_buffer(std::max<size_t>(size_t(cl_job_count_) * 12, 4096));
    }
  }
  SceneRenderStats stats;
  stats.cluster_jobs = uint32_t(st->cl_cmd_base.size());
  stats.mesh_uploads = up_meshes_; stats.mesh_upload_bytes = up_bytes_;
  stats.sync_ms = float(sync_ms_);
  up_meshes_ = 0; up_bytes_ = 0; sync_ms_ = 0.0;
  stats.occluded = occluded;
  stats.lod_draws = lod_draws;
  stats.culled = uint32_t(st->dl.culled);
  stats.opaque = uint32_t(st->dl.opaque.size());
  stats.blend = uint32_t(st->dl.blend.size());
  stats.particles = uint32_t(st->particles.instances.size() + st->particles.meshes.size());
  for (const auto& j : st->gpu_jobs) stats.particles += j.em->capacity;
  stats.lights = uint32_t(st->lights.size());
  stats.shadow = !st->shadow.empty();
  stats.shadow_tiles = uint32_t(st->shadow.tiles.size());
  stats.ibl = opt.env.map != nullptr;
  for (const auto& tc : st->tile_casters) stats.shadow_draws += uint32_t(tc.size());
  for (const auto* list : {&st->dl.opaque, &st->dl.blend})
    for (const DrawItem& it : *list)
      if (it.mesh < meshes_.size() && meshes_[it.mesh].vertices) ++stats.draws;
  const float cc[4] = {opt.clear_color[0], opt.clear_color[1], opt.clear_color[2], 1.f};
  const bool background = scene && opt.env.draw_background;
  const bool use_shadow = !st->shadow.empty();
  const bool want_ssao = scene && opt.ssao && !st->dl.opaque.empty();
  const bool want_bloom = opt.bloom;
  const bool want_taa = scene && opt.taa;
  const bool want_soft = scene && (!st->particles.empty() || !st->particles.gpu.empty()) && st->particles.any_soft();  // soft particles read the pre-pass depth
  const bool want_dof = scene && opt.dof && opt.dof_blur > 0.f && !st->dl.opaque.empty();
  const bool want_prepass = want_ssao || want_taa || want_soft || want_dof || st->two_phase;
  stats.taa = want_taa;
  stats.ssao = want_ssao;
  stats.bloom = want_bloom;
  stats.post_passes = (want_ssao ? 3u : 0u) + (want_bloom ? uint32_t(kBloomLevels) : 0u) + (want_taa ? 2u : 0u);
  if ((want_taa || want_soft || want_dof || st->two_phase) && !want_ssao) stats.post_passes += 1;  // depth pre-pass only
  if (want_dof) stats.post_passes += 1;
  stats.dof = want_dof;
  auto hdr = g.create_image("hdr", {width, height, Format::RGBA16_FLOAT});
  auto depth = g.create_image("depth", {width, height, Format::D32_FLOAT});
  ResourceHandle sh_color{}, sh_depth{};
  if (use_shadow) {
    sh_color = g.create_image("shadow_atlas", {sceneblock::kShadowAtlasW, sceneblock::kShadowAtlasH, Format::R32_FLOAT});
    sh_depth = g.create_image("shadow_depth", {sceneblock::kShadowAtlasW, sceneblock::kShadowAtlasH, Format::D32_FLOAT});
  }
  ResourceHandle ao_depth{}, ao_z{}, ao_raw{}, ao_img{}, bloom_img[kBloomLevels]{};
  if (want_prepass) {
    ao_depth = g.create_image("ao_depth", {width, height, Format::RGBA32_FLOAT});  // r depth, gb motion vector
    ao_z = g.create_image("ao_z", {width, height, Format::D32_FLOAT});
  }
  ResourceHandle taa_out{}, taa_hist{};
  Mat4 taa_reproj{};
  bool taa_valid = false;
  if (want_taa) {
    ensure_history(width, height);
    taa_valid = hist_valid_;
    if (taa_valid) {
      Mat4 inv;
      if (invert(unjit_vp, &inv)) taa_reproj = prev_vp_ * inv;
      else taa_valid = false;
    }
    st->prev_vp = taa_valid ? prev_vp_ : unjit_vp;
    prev_vp_ = unjit_vp;
    ++taa_frame_;
    hist_valid_ = true;
    taa_out = g.create_image("taa", {width, height, Format::RGBA16_FLOAT});
    // Undefined on entry: the backend tracks the real state (COMMON the first time), so the first use gets an explicit barrier
    taa_hist = g.import_resource("taa_history", Usage::Undefined, Usage::ShaderRead);
    be_->bind_image(taa_hist, D3D12ImageRef{hist_.Get(), {}, {}, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height});
  } else {
    hist_valid_ = false;
  }
  if (want_ssao) {
    ao_raw = g.create_image("ao_raw", {width, height, Format::R32_FLOAT});
    ao_img = g.create_image("ao", {width, height, Format::R32_FLOAT});
  }
  if (want_bloom)
    for (int i = 0; i < kBloomLevels; ++i) {
      uint32_t bw, bh;
      bloom_level_size(width, height, i, &bw, &bh);
      bloom_img[i] = g.create_image("bloom", {bw, bh, Format::RGBA16_FLOAT});
    }

  auto ensure_block = [this, st, ao_strength = opt.ssao_strength, softness = opt.shadow_softness](uint32_t shadow_slot) {
    if (st->block) return;
    SceneBlockInputs in;
    in.list = &st->dl;
    in.assets = assets_;
    in.extra_materials = &st->extra_materials;
    in.lights = &st->lights;
    in.env = &st->env;
    in.shadow = &st->shadow;
    in.shadow_slot = shadow_slot;
    in.env_slot = st->env_slot;
    in.ao_strength = ao_strength;
    in.shadow_softness = softness;
    in.palette = &st->palette;
    in.wind = &st->wind;
    in.sky = st->has_sky ? &st->sky : nullptr;
    in.sky_view_slot = sky_view_slot_;
    in.sky_aerial_slot = sky_aer_slot_;
    in.sky_noise_slot = cloud_slot_;
    in.sky_detail_slot = cloud_detail_slot_;
    in.unjit_vp = &st->unjit_vp;
    in.prev_vp = &st->prev_vp;
    std::vector<float> data;
    pack_scene_block(in, [this](const MaterialData&, int t) { return texture_slot(t); }, &data);
    st->block = upload_block(data);
  };

  if (!morph_pending_.empty() && morph_pso_) {  // morph targets: blend base + deltas into the vertex buffers before anything draws from them
    g.add_pass("morph", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 constexpr D3D12_RESOURCE_STATES kVb = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER;
                 std::vector<D3D12_RESOURCE_BARRIER> bars;
                 for (uint32_t mi : morph_pending_) bars.push_back(transition(meshes_[mi].vertices.Get(), kVb, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                 cl->ResourceBarrier(UINT(bars.size()), bars.data());
                 cl->SetPipelineState(morph_pso_.Get());
                 for (uint32_t mi : morph_pending_) {
                   const GpuMesh& m = meshes_[mi];
                   const uint32_t nv = uint32_t(m.vertex_count);
                   uint32_t k[32] = {m.slot_dst, m.slot_base, m.slot_delta, nv, m.targets, m.morph_flags, 0, 0};
                   std::memcpy(k + 8, m.pending_w, sizeof m.pending_w);
                   d.bind_bindless_compute(k, 32);
                   cl->Dispatch((nv + 63) / 64, 1, 1);
                 }
                 for (D3D12_RESOURCE_BARRIER& b : bars) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
                 cl->ResourceBarrier(UINT(bars.size()), bars.data());
                 morph_pending_.clear();
               });
  }
  if (!st->gpu_jobs.empty()) {  // GPU particles: replay the recorded steps, then build the instance buffers the draw reads
    g.add_pass("particle_sim", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this, st, readback = gpu_readback_](PassContext& c) {
                 using namespace gpu_particles;
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 constexpr D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kVb = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                 auto uav_barrier = [&] {
                   D3D12_RESOURCE_BARRIER b{};
                   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                   cl->ResourceBarrier(1, &b);
                 };
                 {  // the frame's data into the device buffer; instance buffers back to UAV
                   std::vector<D3D12_RESOURCE_BARRIER> bars;
                   bars.push_back(transition(gpu_data_.resource, kUav, D3D12_RESOURCE_STATE_COPY_DEST));
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->inst_vb) { bars.push_back(transition(j.em->inst.resource, kVb, kUav)); j.em->inst_vb = false; }
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                   if (st->gpu_upload_bytes) cl->CopyBufferRegion(gpu_data_.resource, 0, st->gpu_upload, 0, st->gpu_upload_bytes);
                   D3D12_RESOURCE_BARRIER back = transition(gpu_data_.resource, D3D12_RESOURCE_STATE_COPY_DEST, kUav);
                   cl->ResourceBarrier(1, &back);
                 }
                 cl->SetPipelineState(psim_pso_.Get());
                 auto dispatch = [&](const FrameState::GpuJob& j, uint32_t mode, uint32_t step_off, uint32_t count) {
                   const uint32_t k[8] = {j.em->slot_state, gpu_data_slot_, j.em->slot_inst, j.em->capacity, mode, j.base, step_off, count};
                   d.bind_bindless_compute(k, 8);
                   const uint32_t items = mode == 1 ? count : j.em->capacity;
                   cl->Dispatch((items + 63) / 64, 1, 1);
                   uav_barrier();
                 };
                 for (const auto& j : st->gpu_jobs) {
                   if (j.clear) dispatch(j, 3, 0, 0);
                   for (const GpuEmitterRun::Step& step : j.run->steps) {
                     if (step.dt > 0.f) dispatch(j, 0, j.base + step.offset, 0);
                     if (step.spawns) dispatch(j, 1, j.base + step.offset, step.spawns);
                   }
                   dispatch(j, 2, j.base, 0);
                 }
                 std::vector<D3D12_RESOURCE_BARRIER> bars;
                 if (readback)
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->readback.resource) bars.push_back(transition(j.em->state.resource, kUav, D3D12_RESOURCE_STATE_COPY_SOURCE));
                 if (!bars.empty()) {
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->readback.resource) cl->CopyBufferRegion(j.em->readback.resource, 0, j.em->state.resource, 0, uint64_t(j.em->capacity) * kStateWords * 4);
                   for (D3D12_RESOURCE_BARRIER& b : bars) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                 }
                 bars.clear();  // instance buffers become vertex buffers for the draw
                 for (const auto& j : st->gpu_jobs) { bars.push_back(transition(j.em->inst.resource, kUav, kVb)); j.em->inst_vb = true; }
                 cl->ResourceBarrier(UINT(bars.size()), bars.data());
               });
  }
  if (!st->cl_cmd_base.empty()) {  // GPU cluster culling: choose each clustered draw's cut and build its indirect commands
    g.add_pass("cluster_cull", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this, st](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 constexpr D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kInd = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                 kCnt = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE;
                 const uint32_t jobs = uint32_t(st->cl_cmd_base.size());
                 auto uav_barrier = [&] {
                   D3D12_RESOURCE_BARRIER b{};
                   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                   cl->ResourceBarrier(1, &b);
                 };
                 {  // last frame's draws are over (same list order): back to UAV; the jobs from the upload buffer
                   std::vector<D3D12_RESOURCE_BARRIER> bars;
                   if (cl_indirect_) { bars.push_back(transition(cl_cmds_.resource, kInd, kUav)); bars.push_back(transition(cl_counts_.resource, kCnt, kUav)); }
                   bars.push_back(transition(cl_jobs_.resource, kUav, D3D12_RESOURCE_STATE_COPY_DEST));
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                   cl->CopyBufferRegion(cl_jobs_.resource, 0, st->cl_upload, 0, st->cl_data.size() * 4);
                   D3D12_RESOURCE_BARRIER back = transition(cl_jobs_.resource, D3D12_RESOURCE_STATE_COPY_DEST, kUav);
                   cl->ResourceBarrier(1, &back);
                 }
                 cl->SetPipelineState(cull_pso_.Get());
                 const uint32_t clear_k[24] = {cl_slot_jobs_, cl_slot_cmds_, cl_slot_counts_, jobs, 0, st->cl_commands};
                 d.bind_bindless_compute(clear_k, 24);
                 cl->Dispatch((jobs * 3 + 63) / 64, 1, 1);
                 uav_barrier();
                 const uint32_t cull_k[24] = {cl_slot_jobs_, cl_slot_cmds_, cl_slot_counts_, jobs, 1, st->cl_commands};
                 d.bind_bindless_compute(cull_k, 24);
                 uint32_t widest = 1;
                 for (size_t j = 0; j < jobs; ++j) { uint32_t n; std::memcpy(&n, st->cl_data.data() + j * 72 + 1, 4); widest = std::max(widest, n); }
                 cl->Dispatch((widest + 63) / 64, jobs, 1);
                 uav_barrier();
                 D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, kUav, kInd), transition(cl_counts_.resource, kUav, kCnt)};
                 cl->ResourceBarrier(2, bars);
                 cl_indirect_ = true;
                 if (cl_readback_on_ && cl_readback_.resource && !st->two_phase) cl->CopyBufferRegion(cl_readback_.resource, 0, cl_counts_.resource, 0, jobs * 12);   // (two-phase: after the second phase)
               });
  }
  auto draw_items = [this, st](D3D12Backend& d, ID3D12GraphicsCommandList* cl, const std::vector<DrawItem>& items, int blend, int mode, uint32_t tile,
                           bool* bound, uint32_t* bound_mesh, ID3D12PipelineState** bound_pso, D3D12_GPU_VIRTUAL_ADDRESS block,
                           uint32_t aux = ~0u) {
    for (const DrawItem& it : items) {
      if (it.mesh >= meshes_.size()) continue;
      const GpuMesh& gm = meshes_[it.mesh];
      if (!gm.vertices) continue;
      const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
      const MaterialData& mat = material_at(*assets_, st->extra_materials, it.material);
      const bool skinned = it.skin_offset != ~0u && sm.skinned && gm.skin;
      uint32_t words[26] = {};
      uint32_t nwords = 24;
      if (mode == 2) {
        PrepassConstants pc = make_prepass_constants(it, it.material);
        if (!skinned) pc.skin = ~0u;
        static_assert(sizeof(pc) == sizeof(words));
        std::memcpy(words, &pc, sizeof words);
        nwords = 26;
      } else {
        DrawConstants dc = make_draw_constants(it, it.material, tile);
        dc.aux = aux;
        if (skinned) (mode == 1 ? dc.aux : dc.tile) = it.skin_offset;  // palette offset: forward in `tile` (unused there), shadow in `aux`
        static_assert(sizeof(dc) == 24 * sizeof(uint32_t));
        std::memcpy(words, &dc, sizeof dc);
      }
      if (!*bound) {
        d.bind_bindless_graphics(words, nwords);
        cl->SetGraphicsRootShaderResourceView(3, block);
        *bound = true;
      } else {
        cl->SetGraphicsRoot32BitConstants(2, nwords, words, 0);
      }
      ID3D12PipelineState* pso = mode == 1   ? (skinned ? shadow_skin_pso_ : shadow_pso_).Get()
                                 : mode == 2 ? (skinned ? prepass_skin_pso_ : prepass_pso_).Get()
                                             : (skinned ? skin_pso_ : pso_)[blend][mat.double_sided ? 1 : 0].Get();
      if (pso != *bound_pso) { cl->SetPipelineState(pso); *bound_pso = pso; }
      if (it.mesh != *bound_mesh) {
        const D3D12_VERTEX_BUFFER_VIEW vbvs[2] = {gm.vbv, gm.skin ? gm.skin_vbv : gm.vbv};  // stream 1 is only read by skinned pipelines
        cl->IASetVertexBuffers(0, 2, vbvs);
        cl->IASetIndexBuffer(&gm.ibv);
        *bound_mesh = it.mesh;
      }
      if (sm.cluster_count || st->item_jobs) {
        auto jit = st->cl_job_of.find(&it);
        if (jit != st->cl_job_of.end()) {  // GPU-selected clusters (or the one command of an item job)
          const uint32_t maxn = sm.cluster_count ? sm.cluster_count : 1u;
          cl->ExecuteIndirect(cl_sig_.Get(), maxn, cl_cmds_.resource, uint64_t(st->cl_cmd_base[jit->second]) * 20, cl_counts_.resource,
                              uint64_t(jit->second) * 4);
          if (st->two_phase && mode == 0)   // the clusters the second phase rescued
            cl->ExecuteIndirect(cl_sig_.Get(), maxn, cl_cmds_.resource, uint64_t(st->cl_commands + st->cl_cmd_base[jit->second]) * 20, cl_counts_.resource,
                                uint64_t(2 * st->cl_cmd_base.size() + jit->second) * 4);
          continue;
        }
      }
      uint32_t first = 0, count = 0;
      lod_range(assets_->meshes[it.mesh], sm, it.lod, &first, &count);
      cl->DrawIndexedInstanced(count, 1, first, sm.base_vertex, 0);
    }
  };

  if (use_shadow) {
    g.add_pass("shadow", QueueType::Graphics, [=](PassBuilder& b) { b.write(sh_color, Usage::ColorTarget); b.write(sh_depth, Usage::DepthTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 D3D12ImageRef color = d.image(sh_color), dep = d.image(sh_depth);
                 st->shadow_slot = d.bindless_add_image(color.resource);
                 st->transient_slots.push_back(st->shadow_slot);
                 ensure_block(st->shadow_slot);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 cl->OMSetRenderTargets(1, &color.rtv, FALSE, &dep.dsv);
                 const float far_clear[4] = {1, 0, 0, 0};  // depth 1, no motion
                 cl->ClearRenderTargetView(color.rtv, far_clear, 0, nullptr);
                 cl->ClearDepthStencilView(dep.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                 cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                 bool bound = false;
                 uint32_t bound_mesh = kNone;
                 ID3D12PipelineState* bound_pso = nullptr;
                 for (uint32_t t = 0; t < st->tile_casters.size(); ++t) {
                   const uint32_t* r = st->shadow.tiles[t].rect;
                   D3D12_VIEWPORT vp{float(r[0]), float(r[1]), float(r[2]), float(r[2]), 0, 1};
                   D3D12_RECT sc{LONG(r[0]), LONG(r[1]), LONG(r[0] + r[2]), LONG(r[1] + r[2])};
                   cl->RSSetViewports(1, &vp);
                   cl->RSSetScissorRects(1, &sc);
                   draw_items(d, cl, st->tile_casters[t], 0, 1, t, &bound, &bound_mesh, &bound_pso, st->block);
                 }
               });
  }

  // Fullscreen pass helper: one triangle into `tgt`, PostConstants as root constants, bindless textures + scene block bound.
  auto run_post = [st](D3D12Backend& d, ID3D12PipelineState* pso, const D3D12ImageRef& tgt, const PostConstants& pcs) {
    ID3D12GraphicsCommandList* cl = d.cmd();
    cl->OMSetRenderTargets(1, &tgt.rtv, FALSE, nullptr);
    const float zero[4] = {0, 0, 0, 0};
    cl->ClearRenderTargetView(tgt.rtv, zero, 0, nullptr);  // transient (placed) targets must be initialised before first use
    D3D12_VIEWPORT vp{0, 0, float(tgt.width), float(tgt.height), 0, 1};
    D3D12_RECT sc{0, 0, LONG(tgt.width), LONG(tgt.height)};
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &sc);
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    uint32_t words[24];
    static_assert(sizeof(pcs) == sizeof(words));
    std::memcpy(words, &pcs, sizeof words);
    d.bind_bindless_graphics(words, 24);
    cl->SetGraphicsRootShaderResourceView(3, st->block);
    cl->SetPipelineState(pso);
    cl->DrawInstanced(3, 1, 0, 0);
  };
  auto sampled = [st](D3D12Backend& d, ResourceHandle h) {
    const uint32_t slot = d.bindless_add_image(d.image(h).resource);
    st->transient_slots.push_back(slot);
    return slot;
  };
  auto blank = []() {
    PostConstants pcs{};
    for (uint32_t& t : pcs.tex) t = ~0u;
    return pcs;
  };

  // ---- GPU Hi-Z: reduce a depth image to a pyramid (in `buf_slot`'s buffer) ----
  // One or more pyramids from regions of one image (the depth image; the shadow atlas, one region per tile)
  struct HizTarget { uint32_t slot, w, h, levels, x, y, rw, rh; };  // rw = 0: the whole image
  auto add_hiz_pass = [&](const char* name, ResourceHandle img, std::vector<HizTarget> targets) {
    g.add_pass(name, QueueType::Graphics, [=](PassBuilder& b) { b.read(img, Usage::ShaderRead); b.side_effect(); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 const auto di = d.image(img);
                 const uint32_t dslot = d.bindless_add_image(di.resource, DXGI_FORMAT_R32_FLOAT);
                 st->transient_slots.push_back(dslot);
                 auto uav_barrier = [&] {
                   D3D12_RESOURCE_BARRIER b{};
                   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                   cl->ResourceBarrier(1, &b);
                 };
                 uav_barrier();  // the previous frame's cull pass may still be reading the pyramid
                 cl->SetPipelineState(hiz_pso_.Get());
                 for (const HizTarget& t : targets) {
                   uint32_t off = 0, prev_off = 0;
                   for (uint32_t l = 0; l < t.levels; ++l) {
                     const uint32_t lw = std::max(t.w >> l, 1u), lh = std::max(t.h >> l, 1u);
                     const uint32_t sw = l == 0 ? (t.rw ? t.rw : di.width) : std::max(t.w >> (l - 1), 1u), sh = l == 0 ? (t.rw ? t.rh : di.height) : std::max(t.h >> (l - 1), 1u);
                     const uint32_t k[11] = {t.slot, dslot, l, off, prev_off, lw, lh, sw, sh, t.x, t.y};
                     d.bind_bindless_compute(k, 11);
                     cl->Dispatch((lw + 7) / 8, (lh + 7) / 8, 1);
                     uav_barrier();
                     prev_off = off;
                     off += lw * lh;
                   }
                 }
               });
  };

  // ---- shadow tiles: pyramids of this frame's shadow depth for the next frame's caster culling ----
  if (use_shadow && opt.gpu_hiz && opt.shadows && hiz_pso_ && cull_pso_ && hiz_sh_.size() >= st->shadow.tiles.size() && st->tile_casters.size() == st->shadow.tiles.size()) {
    std::vector<HizTarget> targets;
    for (size_t t = 0; t < st->shadow.tiles.size(); ++t) {
      ShadowHiz& sh = hiz_sh_[t];
      const ShadowTile& tile = st->shadow.tiles[t];
      if (!sh.buf.resource) continue;
      targets.push_back({sh.slot, sh.w, sh.h, sh.levels, tile.rect[0], tile.rect[1], tile.rect[2], tile.rect[2]});
      sh.vp = tile.view_proj;
      sh.perspective = tile.perspective != 0.f;
      sh.ready = true;
    }
    for (size_t t = st->shadow.tiles.size(); t < hiz_sh_.size(); ++t) hiz_sh_[t].ready = false;   // the light is gone
    if (!targets.empty()) add_hiz_pass("hiz_build_shadow", sh_color, targets);
  } else {
    for (ShadowHiz& sh : hiz_sh_) sh.ready = false;
  }

  // ---- ambient occlusion: depth pre-pass -> SSAO -> depth-aware blur (read by the forward pass) ----
  if (want_prepass) {
    g.add_pass("ssao_depth", QueueType::Graphics, [=](PassBuilder& b) { b.write(ao_depth, Usage::ColorTarget); b.write(ao_z, Usage::DepthTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ensure_block(~0u);
                 D3D12ImageRef color = d.image(ao_depth), dep = d.image(ao_z);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 cl->OMSetRenderTargets(1, &color.rtv, FALSE, &dep.dsv);
                 const float one[4] = {1, 1, 1, 1};
                 cl->ClearRenderTargetView(color.rtv, one, 0, nullptr);
                 cl->ClearDepthStencilView(dep.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                 D3D12_VIEWPORT vp{0, 0, float(color.width), float(color.height), 0, 1};
                 D3D12_RECT sc{0, 0, LONG(color.width), LONG(color.height)};
                 cl->RSSetViewports(1, &vp);
                 cl->RSSetScissorRects(1, &sc);
                 cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                 bool bound = false;
                 uint32_t bound_mesh = kNone;
                 ID3D12PipelineState* bound_pso = nullptr;
                 draw_items(d, cl, st->dl.opaque, 0, 2, 0, &bound, &bound_mesh, &bound_pso, st->block);
               });
  }
  if (st->two_phase && want_prepass && !st->cl_cmd_base.empty()) {
    // phase 2: a pyramid from the pre-pass depth (everything the previous pyramid let through), then the queued clusters are tested again with this frame's matrix
    add_hiz_pass("hiz_build_early", ao_z, {{hiz2_slot_, hiz_w_, hiz_h_, hiz_levels_, 0, 0, 0, 0}});
    const uint32_t hw = hiz_w_, hh = hiz_h_, hl = hiz_levels_;
    g.add_pass("cluster_cull_late", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 constexpr D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kInd = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                 kCnt = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE;
                 const uint32_t jobs = uint32_t(st->cl_cmd_base.size());
                 {  // the pre-pass drew the first phase's commands: back to UAV to append the second phase's
                   D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, kInd, kUav), transition(cl_counts_.resource, kCnt, kUav)};
                   cl->ResourceBarrier(2, bars);
                 }
                 cl->SetPipelineState(cull_pso_.Get());
                 uint32_t k[24] = {cl_slot_jobs_, cl_slot_cmds_, cl_slot_counts_, jobs, 2, st->cl_commands, hiz2_slot_, hw | (hh << 12) | (hl << 24)};
                 for (int r = 0; r < 4; ++r) for (int e = 0; e < 4; ++e) { const float v = st->dl.view_proj.at(r, e); std::memcpy(&k[8 + r * 4 + e], &v, 4); }
                 d.bind_bindless_compute(k, 24);
                 uint32_t widest = 1;
                 for (size_t j = 0; j < jobs; ++j) { uint32_t n; std::memcpy(&n, st->cl_data.data() + j * 72 + 1, 4); widest = std::max(widest, n); }
                 cl->Dispatch((widest + 63) / 64, jobs, 1);
                 D3D12_RESOURCE_BARRIER ub{};
                 ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                 cl->ResourceBarrier(1, &ub);
                 D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, kUav, kInd), transition(cl_counts_.resource, kUav, kCnt)};
                 cl->ResourceBarrier(2, bars);
                 if (cl_readback_on_ && cl_readback_.resource) cl->CopyBufferRegion(cl_readback_.resource, 0, cl_counts_.resource, 0, jobs * 12);
               });
  }
  if (want_ssao) {
    float znear = 0.1f, zfar = 100.f;
    projection_near_far(view.proj, &znear, &zfar);
    g.add_pass("ssao", QueueType::Graphics, [=](PassBuilder& b) { b.read(ao_depth, Usage::ShaderRead); b.write(ao_raw, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, ao_depth);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = opt.ssao_radius;
                 run_post(d, ssao_pso_.Get(), d.image(ao_raw), pcs);
               });
    g.add_pass("ssao_blur", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(ao_raw, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(ao_img, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, ao_raw);
                 pcs.tex[1] = sampled(d, ao_depth);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = znear;
                 pcs.p[3] = zfar;
                 run_post(d, blur_pso_.Get(), d.image(ao_img), pcs);
                 st->ao_slot = sampled(d, ao_img);
               });
  }

  // ---- the clouds in their own pass: smaller than the screen and/or blended with the last frame's; the sky pass scales them up ----
  const bool sky_clouds = background && st->has_sky && st->sky.v[32] >= 0.5f;
  const bool want_clouds = sky_clouds && cloud_pso_ && (st->sky.cloud_resolution > 0 || st->sky.cloud_temporal);
  const bool cloud_temporal = want_clouds && st->sky.cloud_temporal;
  const uint32_t cloud_frame = cloud_frame_++;
  ResourceHandle cloud_img{}, cloud_hist{};
  bool cloud_hist_ok = false;
  const Mat4 cloud_pvp = cloud_prev_vp_;
  cloud_prev_vp_ = st->dl.view_proj;
  if (want_clouds) {
    const uint32_t div = 1u << std::min(st->sky.cloud_resolution, 2u);
    const uint32_t cw = std::max(1u, (width + div - 1) / div), ch = std::max(1u, (height + div - 1) / div);
    cloud_img = g.create_image("clouds", {cw, ch, Format::RGBA16_FLOAT});
    if (cloud_temporal) {
      ensure_cloud_history(cw, ch);
      cloud_hist_ok = cloud_hist_valid_;
      cloud_hist = g.import_resource("cloud_history", Usage::Undefined, Usage::ShaderRead);
      be_->bind_image(cloud_hist, D3D12ImageRef{cloud_hist_.Get(), {}, {}, DXGI_FORMAT_R16G16B16A16_FLOAT, cw, ch});
      cloud_hist_valid_ = true;
    }
    g.add_pass("clouds", QueueType::Graphics,
               [=](PassBuilder& b) { if (cloud_temporal) b.read(cloud_hist, Usage::ShaderRead); b.write(cloud_img, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ensure_block(~0u);
                 PostConstants pcs = blank();
                 pcs.tex[1] = cloud_frame;
                 pcs.tex[2] = cloud_temporal ? 3u : 0u;
                 pcs.tex[3] = cloud_hist_ok ? sampled(d, cloud_hist) : ~0u;
                 pcs.tex[4] = cw;
                 pcs.tex[5] = ch;
                 std::memcpy(pcs.p, cloud_pvp.m, 64);
                 run_post(d, cloud_pso_.Get(), d.image(cloud_img), pcs);
               });
    if (cloud_temporal)
      g.add_pass("clouds_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(cloud_img, Usage::TransferSrc); b.write(cloud_hist, Usage::TransferDst); },
                 [=](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   d.cmd()->CopyResource(d.image(cloud_hist).resource, d.image(cloud_img).resource);
                 });
  } else {
    cloud_hist_valid_ = false;
  }

  float shafts_p[8] = {};
  const bool want_shafts = background && st->has_sky && shafts_pso_ &&
                           light_shafts_params(st->sky, st->dl.view_proj, width, height, shafts_p);
  if (want_shafts) stats.post_passes += 2;
  g.add_pass("forward", QueueType::Graphics,
             [=](PassBuilder& b) {
               b.write(hdr, Usage::ColorTarget);
               if (want_clouds) b.read(cloud_img, Usage::ShaderRead);
               b.write(depth, Usage::DepthTarget);
               if (use_shadow) b.read(sh_color, Usage::ShaderRead);
               if (want_ssao) b.read(ao_img, Usage::ShaderRead);
               if (want_soft) b.read(ao_depth, Usage::ShaderRead);
             },
             [=, this](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               D3D12ImageRef color = d.image(hdr), dep = d.image(depth);
               ensure_block(~0u);
               ID3D12GraphicsCommandList* cl = d.cmd();
               cl->OMSetRenderTargets(1, &color.rtv, FALSE, &dep.dsv);
               cl->ClearRenderTargetView(color.rtv, cc, 0, nullptr);
               cl->ClearDepthStencilView(dep.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
               D3D12_VIEWPORT vp{0, 0, float(color.width), float(color.height), 0, 1};
               D3D12_RECT sc{0, 0, LONG(color.width), LONG(color.height)};
               cl->RSSetViewports(1, &vp);
               cl->RSSetScissorRects(1, &sc);
               cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
               bool bound = false;  // heap, root signature and tables are set once; after that only the constants change
               uint32_t bound_mesh = kNone;
               ID3D12PipelineState* bound_pso = nullptr;
               draw_items(d, cl, st->dl.opaque, 0, 0, 0, &bound, &bound_mesh, &bound_pso, st->block, st->ao_slot);
               if (background) {
                 if (!bound) {
                   const uint32_t zero[24] = {};
                   d.bind_bindless_graphics(zero, 24);
                   cl->SetGraphicsRootShaderResourceView(3, st->block);
                   bound = true;
                 }
                 // the cloud pass's image, or march the clouds here (their ray offsets move every frame under TAA, which averages them)
                 PostConstants sp = blank();
                 sp.tex[0] = want_clouds ? sampled(d, cloud_img) : ~0u;
                 sp.tex[1] = cloud_frame;
                 sp.tex[2] = want_taa && !want_clouds ? 1u : 0u;
                 cl->SetGraphicsRoot32BitConstants(2, 24, &sp, 0);
                 cl->SetPipelineState(sky_pso_.Get());
                 bound_pso = sky_pso_.Get();
                 cl->DrawInstanced(3, 1, 0, 0);
               }
               draw_items(d, cl, st->dl.blend, 1, 0, 0, &bound, &bound_mesh, &bound_pso, st->block);
               if ((!st->particles.empty() || !st->gpu_jobs.empty()) && particle_pso_[0]) {
                 if (!bound) {
                   const uint32_t zero[24] = {};
                   d.bind_bindless_graphics(zero, 24);
                   cl->SetGraphicsRootShaderResourceView(3, st->block);
                   bound = true;
                 }
                 const uint32_t depth_slot = want_soft ? sampled(d, ao_depth) : kNone;
                 ParticleConstants pc{};
                 bool ortho = false;
                 float pn = 0.1f, pf = 100.f;
                 if (!particle_near_far(st->dl.proj.m, &pn, &pf, &ortho)) { pn = 0.1f; pf = 100.f; }
                 const Mat4& v = st->dl.view;  // rows of the view matrix are the camera's axes
                 pc.right[0] = v.m[0]; pc.right[1] = v.m[4]; pc.right[2] = v.m[8];
                 pc.up[0] = v.m[1]; pc.up[1] = v.m[5]; pc.up[2] = v.m[9];
                 pc.near_plane = pn;
                 pc.far_plane = pf;
                 auto draw_batch = [&](const ParticleBatch& pb) {
                   const MaterialData* pm = pb.material < assets_->materials.size() ? &assets_->materials[pb.material] : nullptr;
                   pc.texture = pm && pm->texture >= 0 ? texture_slot(pm->texture) : kNone;
                   pc.depth = depth_slot;
                   pc.columns = std::max(pb.columns, 1u);
                   pc.rows = std::max(pb.rows, 1u);
                   pc.soft_distance = pb.soft_distance;
                   pc.stretch_speed = pb.stretch_speed;
                   pc.stretch_length = pb.stretch_length;
                   pc.flags = (ortho ? kParticleOrtho : 0u) | (pb.blend == ParticleBlend::Premultiplied ? kParticlePremultiplied : 0u) |
                              (pb.mode == ParticleMode::Stretched ? kParticleStretched : 0u) | (pb.lit ? kParticleLit : 0u) | (pb.ribbon ? kParticleRibbon : 0u);
                   static_assert(sizeof(pc) == 24 * sizeof(uint32_t));
                   cl->SetGraphicsRoot32BitConstants(2, 24, &pc, 0);
                   cl->SetPipelineState(particle_pso_[std::min<uint32_t>(uint32_t(pb.blend), 2u)].Get());
                   cl->DrawInstanced(6, pb.count, 0, pb.first);
                 };
                 if (!st->particles.empty()) {
                   const D3D12_VERTEX_BUFFER_VIEW pvb = upload_particles(st->particles.instances);
                   cl->IASetVertexBuffers(0, 1, &pvb);
                   for (const ParticleBatch& pb : st->particles.batches)
                     if (pb.count && pb.first + pb.count <= st->particles.instances.size()) draw_batch(pb);
                 }
                 for (const auto& j : st->gpu_jobs) {  // GPU-simulated emitters: the instance buffer was written by the sim pass
                   ParticleBatch pb = j.run->batch;
                   pb.first = 0;
                   pb.count = j.em->capacity;
                   const D3D12_VERTEX_BUFFER_VIEW gvb = {j.em->inst.resource->GetGPUVirtualAddress(), UINT(j.em->inst.size), UINT(sizeof(ParticleInstance))};
                   cl->IASetVertexBuffers(0, 1, &gvb);
                   draw_batch(pb);
                 }
               }
             });

  // ---- GPU Hi-Z for the next frame: this frame's depth ----
  if (scene && opt.gpu_hiz && opt.clusters && hiz_buf_.resource && hiz_pso_) {
    add_hiz_pass("hiz_build", depth, {{hiz_slot_, hiz_w_, hiz_h_, hiz_levels_, 0, 0, 0, 0}});
    hiz_vp_ = st->dl.view_proj;  // what the depth is rendered with (jittered with TAA)
    hiz_ready_ = true;
  }

  // ---- temporal AA: resolve against the history, then copy the result back into it ----
  if (want_taa) {
    g.add_pass("taa_resolve", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.read(taa_hist, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(taa_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, hdr);
                 pcs.tex[1] = sampled(d, taa_hist);
                 pcs.tex[2] = sampled(d, ao_depth);
                 pcs.tex[4] = taa_valid ? 1u : 0u;
                 std::memcpy(&pcs.tex[5], &opt.taa_blend, 4);
                 std::memcpy(pcs.p, taa_reproj.m, 64);
                 run_post(d, taa_pso_.Get(), d.image(taa_out), pcs);
               });
    g.add_pass("taa_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(taa_out, Usage::TransferSrc); b.write(taa_hist, Usage::TransferDst); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 d.cmd()->CopyResource(d.image(taa_hist).resource, d.image(taa_out).resource);
               });
  }
  const ResourceHandle taa_lit = want_taa ? taa_out : hdr;
  // ---- depth of field: blur by the circle of confusion of the pre-pass depth ----
  ResourceHandle dof_out{};
  if (want_dof) {
    dof_out = g.create_image("dof", {width, height, Format::RGBA16_FLOAT});
    float znear = 0.1f, zfar = 100.f;
    projection_near_far(view.proj, &znear, &zfar);
    g.add_pass("dof", QueueType::Graphics, [=](PassBuilder& b) { b.read(taa_lit, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(dof_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, taa_lit);
                 pcs.tex[1] = sampled(d, ao_depth);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = znear;
                 pcs.p[3] = zfar;
                 pcs.p[4] = opt.dof_focus;
                 pcs.p[5] = opt.dof_range;
                 pcs.p[6] = opt.dof_blur;
                 run_post(d, dof_pso_.Get(), d.image(dof_out), pcs);
               });
  }
  const ResourceHandle lit_dof = want_dof ? dof_out : taa_lit;
  // ---- light shafts: the bright sky round the light blurred towards it (half size), then added on ----
  ResourceHandle lit = lit_dof;
  if (want_shafts) {
    const ResourceHandle rays = g.create_image("shafts", {std::max(1u, width / 2), std::max(1u, height / 2), Format::RGBA16_FLOAT});
    const ResourceHandle out = g.create_image("shafted", {width, height, Format::RGBA16_FLOAT});
    const uint32_t frame = cloud_frame;
    g.add_pass("shafts", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit_dof, Usage::ShaderRead); b.read(depth, Usage::ShaderRead); b.write(rays, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, lit_dof);
                 pcs.tex[1] = d.bindless_add_image(d.image(depth).resource, DXGI_FORMAT_R32_FLOAT);
                 st->transient_slots.push_back(pcs.tex[1]);
                 pcs.tex[3] = 0u;
                 pcs.tex[4] = frame;
                 std::memcpy(pcs.p, shafts_p, sizeof shafts_p);
                 run_post(d, shafts_pso_.Get(), d.image(rays), pcs);
               });
    g.add_pass("shafts_add", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit_dof, Usage::ShaderRead); b.read(rays, Usage::ShaderRead); b.write(out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, lit_dof);
                 pcs.tex[1] = sampled(d, rays);
                 pcs.tex[3] = 1u;
                 run_post(d, shafts_pso_.Get(), d.image(out), pcs);
               });
    lit = out;
  }

  // ---- auto exposure: meter the image, adapt last frame's exposure towards the target (stored after tone mapping) ----
  ResourceHandle ae_out{}, ae_hist{};
  if (opt.auto_exposure && opt.draw_scene && ae_adapt_pso_) {
    ensure_ae();
    const bool had = ae_valid_;
    ae_valid_ = true;
    const ResourceHandle ae_grid = g.create_image("ae_grid", {64, 64, Format::R32_FLOAT});
    ae_out = g.create_image("ae", {1, 1, Format::R32_FLOAT});
    ae_hist = g.import_resource("ae_history", Usage::Undefined, Usage::ShaderRead);
    be_->bind_image(ae_hist, D3D12ImageRef{ae_hist_.Get(), {}, {}, DXGI_FORMAT_R32_FLOAT, 1, 1});
    g.add_pass("ae_meter", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit, Usage::ShaderRead); b.write(ae_grid, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, lit);
                 run_post(d, ae_lum_pso_.Get(), d.image(ae_grid), pcs);
               });
    g.add_pass("ae_adapt", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(ae_grid, Usage::ShaderRead); b.read(ae_hist, Usage::ShaderRead); b.write(ae_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, ae_grid);
                 pcs.tex[1] = sampled(d, ae_hist);
                 pcs.tex[2] = had ? 1u : 0u;
                 auto_exposure_constants(opt, pcs.p);
                 run_post(d, ae_adapt_pso_.Get(), d.image(ae_out), pcs);
               });
  } else {
    ae_valid_ = false;
  }

  // ---- bloom: threshold + 13-tap downsample chain, composited during tone mapping ----
  if (want_bloom)
    for (int i = 0; i < kBloomLevels; ++i) {
      const ResourceHandle src = i == 0 ? lit : bloom_img[i - 1], dst = bloom_img[i];
      g.add_pass("bloom_down", QueueType::Graphics, [=](PassBuilder& b) { b.read(src, Usage::ShaderRead); b.write(dst, Usage::ColorTarget); },
                 [=, this](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   D3D12ImageRef si = d.image(src);
                   PostConstants pcs = blank();
                   pcs.tex[0] = sampled(d, src);
                   pcs.p[0] = 1.f / float(si.width);
                   pcs.p[1] = 1.f / float(si.height);
                   pcs.p[2] = i == 0 ? opt.bloom_threshold : -1.f;
                   pcs.p[3] = 0.5f * opt.bloom_threshold + 0.01f;
                   run_post(d, bloom_pso_.Get(), d.image(dst), pcs);
                 });
    }

  g.add_pass("tonemap", QueueType::Graphics,
             [=](PassBuilder& b) {
               b.read(lit, Usage::ShaderRead);
               if (want_bloom)
                 for (int i = 0; i < kBloomLevels; ++i) b.read(bloom_img[i], Usage::ShaderRead);
               if (ae_out.valid()) b.read(ae_out, Usage::ShaderRead);
               b.write(bb, Usage::ColorTarget);
             },
             [=, this](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               PostConstants pcs = blank();
               pcs.tex[0] = sampled(d, lit);
               if (want_bloom) {
                 for (int i = 0; i < kBloomLevels; ++i) pcs.tex[1 + i] = sampled(d, bloom_img[i]);
                 pcs.p[0] = opt.bloom_intensity;
               }
               pcs.p[1] = opt.exposure; pcs.p[2] = opt.contrast; pcs.p[3] = opt.saturation; pcs.p[4] = opt.vignette;
               if (ae_out.valid()) pcs.tex[5] = sampled(d, ae_out);
               D3D12ImageRef target = d.image(bb);
               run_post(d, tonemap_pso(target.format), target, pcs);
               for (uint32_t slot : st->transient_slots) d.bindless_remove_image(slot);
               st->transient_slots.clear();
             });
  if (ae_out.valid())
    g.add_pass("ae_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(ae_out, Usage::TransferSrc); b.write(ae_hist, Usage::TransferDst); },
               [=](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 d.cmd()->CopyResource(d.image(ae_hist).resource, d.image(ae_out).resource);
               });
  return stats;
}

}  // namespace ignis
