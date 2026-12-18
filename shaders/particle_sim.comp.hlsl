// GPU particle simulation (see render/particle_gpu.h for the layouts; vfx/sim.cpp EffectInstance::advance is the CPU reference this ports line by line).
//   mode 0: advance every live slot of the emitter by dt            (one invocation per slot)
//   mode 1: create the step's spawns, each advanced by its `adv`    (one invocation per spawn)
//   mode 2: write the ParticleInstance records the draw reads       (one invocation per slot)
#include "ignis.hlsli"
struct PC {
  uint state, data, inst, capacity;   // bindless buffer slots, slot count
  uint mode, paramOff, stepOff, count;  // float offsets into the data buffer; spawn count (mode 1)
};
IG_PUSH(PC, pc);

// parameter block offsets (render/particle_gpu.h gpu_particles::param)
static const uint P_Gravity = 0u, P_Drag = 3u, P_TurbStrength = 4u, P_TurbFreq = 5u, P_TurbScroll = 6u, P_TurbOctaves = 9u, P_AttCount = 10u, P_Att = 11u,
           P_ColMode = 27u, P_ColNormal = 28u, P_ColOffset = 31u, P_ColBounce = 32u, P_ColFriction = 33u, P_ColLifeLoss = 34u, P_ColRadius = 35u,
           P_ColKill = 36u, P_ColMaxHits = 37u, P_SpeedCurve = 38u, P_SpinCurve = 56u, P_SizeCurve = 74u, P_Gradient = 92u, P_FlipCols = 133u,
           P_FlipRows = 134u, P_FlipFps = 135u, P_Local = 136u, P_Tint = 137u, P_World = 141u;
static const uint kStateWords = 18u, kInstanceWords = 16u, kSpawnWords = 21u, kStepWords = 16u;
static const float kMaxSub = 1.0 / 60.0;

float D(uint i) { return buf_f(pc.data, pc.paramOff + i); }
uint DU(uint i) { return asuint(D(i)); }
float Dabs(uint i) { return buf_f(pc.data, i); }  // absolute float index (steps / spawns)

// ---- noise: vfx/sim.cpp hash3 / vnoise / turbulence_accel ----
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
  float3 sum = ((float3)(0.0));
  float amp = 1.0, freq = D(P_TurbFreq), total = 0.0;
  float3 scroll = float3(D(P_TurbScroll), D(P_TurbScroll + 1u), D(P_TurbScroll + 2u));
  uint oct = DU(P_TurbOctaves);
  for (uint o = 0u; o < oct; ++o) {
    float x = (p.x + scroll.x * time) * freq, y = (p.y + scroll.y * time) * freq, z = (p.z + scroll.z * time) * freq;
    sum.x += amp * vnoise(x, y, z, 11u + o);
    sum.y += amp * vnoise(x + 31.4, y + 17.2, z + 5.9, 23u + o);
    sum.z += amp * vnoise(x - 12.7, y + 44.1, z + 27.3, 37u + o);
    total += amp;
    amp *= 0.5;
    freq *= 2.0;
  }
  return sum * (strength / total);
}

// ---- curves and gradients (vfx.cpp Curve::eval / Gradient::eval) ----
float curveEval(uint base, float t) {
  uint n = DU(base);
  if (n == 0u) return 1.0;
  bool smoothed = DU(base + 1u) != 0u;
  float t0 = D(base + 2u), v0 = D(base + 3u);
  if (t <= t0) return v0;
  float tl = D(base + 2u + 2u * (n - 1u)), vl = D(base + 3u + 2u * (n - 1u));
  if (t >= tl) return vl;
  uint i = 1u;
  while (i + 1u < n && D(base + 2u + 2u * i) < t) ++i;
  float ta = D(base + 2u + 2u * (i - 1u)), va = D(base + 3u + 2u * (i - 1u));
  float tb = D(base + 2u + 2u * i), vb = D(base + 3u + 2u * i);
  float span = tb - ta;
  if (span <= 0.0) return vb;
  float u = (t - ta) / span;
  if (smoothed) u = u * u * (3.0 - 2.0 * u);
  return va + (vb - va) * u;
}
float4 gradKey(uint i) { uint b = P_Gradient + 1u + 5u * i; return float4(D(b + 1u), D(b + 2u), D(b + 3u), D(b + 4u)); }
float4 gradientEval(float t) {
  uint n = DU(P_Gradient);
  if (n == 0u) return ((float4)(1.0));
  if (t <= D(P_Gradient + 1u) || n == 1u) return gradKey(0u);
  if (t >= D(P_Gradient + 1u + 5u * (n - 1u))) return gradKey(n - 1u);
  uint i = 1u;
  while (i + 1u < n && D(P_Gradient + 1u + 5u * i) < t) ++i;
  float ta = D(P_Gradient + 1u + 5u * (i - 1u)), tb = D(P_Gradient + 1u + 5u * i);
  float span = tb - ta;
  float u = span > 0.0 ? (t - ta) / span : 1.0;
  return lerp(gradKey(i - 1u), gradKey(i), u);
}

// ---- particle state ----
struct P {
  float3 pos; float age; float3 vel; float life; float4 color; float size, rot, angvel; uint id, hits; float rnd;
};
P loadState(uint o) {
  P p;
  uint b = pc.state;
  p.pos = float3(buf_f(b, o), buf_f(b, o + 1u), buf_f(b, o + 2u));
  p.age = buf_f(b, o + 3u);
  p.vel = float3(buf_f(b, o + 4u), buf_f(b, o + 5u), buf_f(b, o + 6u));
  p.life = buf_f(b, o + 7u);
  p.color = float4(buf_f(b, o + 8u), buf_f(b, o + 9u), buf_f(b, o + 10u), buf_f(b, o + 11u));
  p.size = buf_f(b, o + 12u);
  p.rot = buf_f(b, o + 13u);
  p.angvel = buf_f(b, o + 14u);
  p.id = asuint(buf_f(b, o + 15u));
  p.hits = asuint(buf_f(b, o + 16u));
  p.rnd = buf_f(b, o + 17u);
  return p;
}
void storeState(uint o, P p) {
  uint b = pc.state;
  buf_set_f(b, o, p.pos.x); buf_set_f(b, o + 1u, p.pos.y); buf_set_f(b, o + 2u, p.pos.z);
  buf_set_f(b, o + 3u, p.age);
  buf_set_f(b, o + 4u, p.vel.x); buf_set_f(b, o + 5u, p.vel.y); buf_set_f(b, o + 6u, p.vel.z);
  buf_set_f(b, o + 7u, p.life);
  buf_set_f(b, o + 8u, p.color.x); buf_set_f(b, o + 9u, p.color.y); buf_set_f(b, o + 10u, p.color.z); buf_set_f(b, o + 11u, p.color.w);
  buf_set_f(b, o + 12u, p.size); buf_set_f(b, o + 13u, p.rot); buf_set_f(b, o + 14u, p.angvel);
  buf_set_f(b, o + 15u, asfloat(p.id)); buf_set_f(b, o + 16u, asfloat(p.hits));
  buf_set_f(b, o + 17u, p.rnd);
}

// EffectInstance::advance: true when the particle died. `step` = absolute float index of the step block (attractor positions).
bool advanceParticle(inout P p, float hFull, float tNow, uint step) {
  float room = p.life - p.age;
  bool dies = hFull >= room;
  float h = dies ? max(room, 0.0) : hFull;
  float turb = D(P_TurbStrength);
  uint attCount = DU(P_AttCount);
  uint colMode = DU(P_ColMode);
  bool needsSub = turb != 0.0 || attCount > 0u || colMode != 0u;
  int n = needsSub ? max(1, int(ceil(h / kMaxSub - 1e-4))) : 1;
  float hs = h / float(n);
  float drag = D(P_Drag);
  float3 gravity = float3(D(P_Gravity), D(P_Gravity + 1u), D(P_Gravity + 2u));
  bool dead = false;
  for (int s = 0; s < n && !dead; ++s) {
    float t0 = p.age / p.life, t1 = (p.age + hs) / p.life;
    float3 a = gravity;
    if (turb != 0.0) a += turbulenceAccel(p.pos, tNow + float(s) * hs);
    if (attCount > 0u) {
      float3 aa = ((float3)(0.0));
      bool kill = false;
      for (uint i = 0u; i < attCount; ++i) {
        uint ab = P_Att + 4u * i;
        float strength = D(ab), radius = D(ab + 1u), swirl = D(ab + 2u), killR = D(ab + 3u);
        uint sb = step + 4u + 3u * i;
        float3 dv = float3(Dabs(sb), Dabs(sb + 1u), Dabs(sb + 2u)) - p.pos;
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
    if (DU(P_SpeedCurve) != 0u) {
      float sc = 0.5 * (curveEval(P_SpeedCurve, t0) + curveEval(P_SpeedCurve, t1));
      np = p.pos + (np - p.pos) * sc;
    }
    if (colMode == 1u) {
      float3 cn = float3(D(P_ColNormal), D(P_ColNormal + 1u), D(P_ColNormal + 2u));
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
            if (DU(P_ColKill) != 0u || (maxHits != 0u && p.hits >= maxHits)) dead = true;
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
    float spin = DU(P_SpinCurve) == 0u ? 1.0 : curveEval(P_SpinCurve, 0.5 * (t0 + t1));
    p.rot += p.angvel * spin * hs;
    p.age += hs;
  }
  if (dies || dead) {
    p.age = p.life;  // dead: age >= life marks a free slot
    return true;
  }
  return false;
}

[numthreads(64, 1, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
  uint i = dtid.x;
  if (pc.mode == 0u) {
    if (i >= pc.capacity) return;
    P p = loadState(i * kStateWords);
    if (p.age >= p.life) return;  // free slot
    float dt = Dabs(pc.stepOff), t0 = Dabs(pc.stepOff + 1u);
    advanceParticle(p, dt, t0, pc.stepOff);
    storeState(i * kStateWords, p);
  } else if (pc.mode == 1u) {
    if (i >= pc.count) return;
    uint so = pc.stepOff + kStepWords + i * kSpawnWords;
    uint slot = asuint(Dabs(so));
    float adv = Dabs(so + 1u), tNow = Dabs(so + 2u);
    P p;
    p.pos = float3(Dabs(so + 3u), Dabs(so + 4u), Dabs(so + 5u));
    p.age = Dabs(so + 6u);
    p.vel = float3(Dabs(so + 7u), Dabs(so + 8u), Dabs(so + 9u));
    p.life = Dabs(so + 10u);
    p.color = float4(Dabs(so + 11u), Dabs(so + 12u), Dabs(so + 13u), Dabs(so + 14u));
    p.size = Dabs(so + 15u); p.rot = Dabs(so + 16u); p.angvel = Dabs(so + 17u);
    p.id = asuint(Dabs(so + 18u)); p.hits = asuint(Dabs(so + 19u)); p.rnd = Dabs(so + 20u);
    if (adv > 0.0) advanceParticle(p, adv, tNow, pc.stepOff);
    storeState(slot * kStateWords, p);
  } else {
    if (i >= pc.capacity) return;
    P p = loadState(i * kStateWords);
    uint o = i * kInstanceWords;
    uint b = pc.inst;
    if (p.age >= p.life) {
      for (uint k = 0u; k < kInstanceWords; ++k) buf_set_f(b, o + k, 0.0);
      return;
    }
    float t = clamp(p.age / p.life, 0.0, 1.0);
    float size = p.size * curveEval(P_SizeCurve, t);
    float4 tint = float4(D(P_Tint), D(P_Tint + 1u), D(P_Tint + 2u), D(P_Tint + 3u));
    float4 color = p.color * gradientEval(t) * tint;
    float3 pos = p.pos, vel = p.vel;
    if (DU(P_Local) != 0u) {
      float4 m0 = float4(D(P_World), D(P_World + 1u), D(P_World + 2u), D(P_World + 3u)), m1 = float4(D(P_World + 4u), D(P_World + 5u), D(P_World + 6u), D(P_World + 7u));
      float4 m2 = float4(D(P_World + 8u), D(P_World + 9u), D(P_World + 10u), D(P_World + 11u)), m3 = float4(D(P_World + 12u), D(P_World + 13u), D(P_World + 14u), D(P_World + 15u));
      pos = mulc(m0, m1, m2, m3, float4(p.pos, 1.0)).xyz;
      vel = mulc(m0, m1, m2, m3, float4(p.vel, 0.0)).xyz;
    }
    uint cols = DU(P_FlipCols), rows = DU(P_FlipRows), frames = cols * rows;
    float frame = 0.0;
    if (frames > 1u) {
      float fps = D(P_FlipFps);
      frame = fps > 0.0 ? gmod(p.age * fps, float(frames)) : min(t * float(frames), float(frames) - 0.001);
    }
    buf_set_f(b, o, pos.x); buf_set_f(b, o + 1u, pos.y); buf_set_f(b, o + 2u, pos.z);
    buf_set_f(b, o + 3u, size);
    buf_set_f(b, o + 4u, color.x); buf_set_f(b, o + 5u, color.y); buf_set_f(b, o + 6u, color.z); buf_set_f(b, o + 7u, color.w);
    buf_set_f(b, o + 8u, vel.x); buf_set_f(b, o + 9u, vel.y); buf_set_f(b, o + 10u, vel.z);
    buf_set_f(b, o + 11u, p.rot);
    buf_set_f(b, o + 12u, frame);
    buf_set_f(b, o + 13u, 0.0); buf_set_f(b, o + 14u, 0.0); buf_set_f(b, o + 15u, 0.0);
  }
}
