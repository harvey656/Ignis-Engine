// Tools for deterministic simulation (lockstep / rollback play, docs/NETWORKING.md): a seeded random generator whose output is identical on every platform, a
// state hasher that treats equal floats as equal bytes, and a checksum of selected components of a World for desync detection.
//
// Lockstep only works when every peer computes exactly the same state from the same inputs. The engine's own fixed-step physics and navigation are
// single-threaded and deterministic on one machine and compiler; across different compilers or CPUs float results can differ in the last bits (fused
// multiply-add, x87, libm), so a cross-platform game should keep the simulated state in integers / Fixed32, or ship the same binary to everyone and use the
// checksums to find out if it drifts.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/ecs.h"
#include "scene/scene.h"

namespace ignis::net {

// PCG32 (O'Neill): 64-bit state, 32-bit output, no platform-dependent behaviour. Floats are built from integers only.
class DetRng {
 public:
  explicit DetRng(uint64_t seed = 1, uint64_t stream = 54) { reseed(seed, stream); }
  void reseed(uint64_t seed, uint64_t stream = 54) {
    state_ = 0;
    inc_ = (stream << 1u) | 1u;
    next();
    state_ += seed;
    next();
  }
  uint32_t next() {
    const uint64_t old = state_;
    state_ = old * 6364136223846793005ULL + inc_;
    const uint32_t xorshifted = static_cast<uint32_t>(((old >> 18u) ^ old) >> 27u);
    const uint32_t rot = static_cast<uint32_t>(old >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((~rot + 1u) & 31u));
  }
  // [0, n) without modulo bias (n > 0).
  uint32_t below(uint32_t n) {
    if (n <= 1) return 0;
    const uint32_t threshold = (~n + 1u) % n;
    for (;;) {
      const uint32_t r = next();
      if (r >= threshold) return r % n;
    }
  }
  int32_t range(int32_t lo, int32_t hi) { return hi <= lo ? lo : lo + static_cast<int32_t>(below(static_cast<uint32_t>(hi - lo + 1))); }   // inclusive
  float next01() { return static_cast<float>(next() >> 8) * (1.0f / 16777216.0f); }   // [0, 1), exact
  float uniform(float lo, float hi) { return lo + (hi - lo) * next01(); }
  uint64_t state() const { return state_; }
  void set_state(uint64_t s) { state_ = s; }

 private:
  uint64_t state_ = 0, inc_ = 1;
};

// 64-bit FNV-1a with a final avalanche; floats are hashed in a canonical form (-0 == +0, every NaN the same).
class Hasher {
 public:
  void bytes(const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) h_ = (h_ ^ b[i]) * 0x100000001b3ULL;
  }
  void u8(uint8_t v) { bytes(&v, 1); }
  void u32(uint32_t v) { u8(uint8_t(v)); u8(uint8_t(v >> 8)); u8(uint8_t(v >> 16)); u8(uint8_t(v >> 24)); }
  void u64(uint64_t v) { u32(uint32_t(v)); u32(uint32_t(v >> 32)); }
  void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
  void f32(float v) {
    uint32_t b;
    if (v != v) b = 0x7FC00000u;
    else if (v == 0.0f) b = 0;
    else std::memcpy(&b, &v, 4);
    u32(b);
  }
  void f64(double v) {
    uint64_t b;
    if (v != v) b = 0x7FF8000000000000ULL;
    else if (v == 0.0) b = 0;
    else std::memcpy(&b, &v, 8);
    u64(b);
  }
  void str(const std::string& s) { u32(uint32_t(s.size())); bytes(s.data(), s.size()); }
  uint64_t digest() const {
    uint64_t x = h_;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33;
    return x;
  }

 private:
  uint64_t h_ = 0xcbf29ce484222325ULL;
};

// Checksum of `components` over every entity that has any of them (fields as the schema lists them, so padding and unlisted bytes do not count). It does not
// depend on the order entities are stored in, only on their index / generation and values. `skip_entities_with` leaves out entities with any of those
// components (e.g. client-only visuals). Components without a schema are ignored.
uint64_t world_checksum(World& world, const SceneSchema& schema, const std::vector<ComponentId>& components,
                        const std::vector<ComponentId>& skip_entities_with = {});

// Quick determinism audit: runs `run()` twice (each call must build the same state from scratch and return its checksum) and reports whether the results
// agree. Returns false and fills `*why` otherwise. A cheap way to catch uninitialised memory, address-dependent ordering or time/random leaks in a step function.
bool check_repeatable(const std::function<uint64_t()>& run, std::string* why = nullptr, int runs = 2);

}  // namespace ignis::net
