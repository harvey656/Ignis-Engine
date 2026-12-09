// Particle effects: the data model (EffectDef / EmitterDef, curves, gradients) and the `.vfx` JSON format.
//
// An effect is a set of emitters that share a clock. Each emitter spawns particles (a rate, per-metre emission, timed bursts, or sub-emitter
// triggers) from a shape, moves them with forces (gravity, drag, turbulence, attractors), optionally collides them with a plane or the physics world,
// and describes how they are drawn (billboards, stretched billboards, meshes, ribbons; blend mode, flipbook, soft particles, lit) and which
// lights / sounds they carry. Curves multiply a particle's size, speed and spin over its normalised lifetime; a gradient colours it.
//
// `.vfx` file (every key is optional; unknown keys are an error so typos do not pass silently; angles in degrees, [lo, hi] = rolled per particle):
//   { "format": "ignis-vfx", "version": 1, "simulation": "cpu" | "gpu", "duration": 2, "loop": true, "prewarm": false, "seed": 1,
//     "emitters": [ { "name": "sparks", "max_particles": 500, "rate": 100, "rate_over_distance": 0,
//                     "bursts": [ { "time": 0, "count": [10, 20], "cycles": 1, "interval": 0.5, "probability": 1 } ],
//                     "start_delay": 0, "local_space": false, "inherit_velocity": 0,
//                     "shape": { "type": "cone", "radius": 0.1, "angle": 25, "size": [1, 1, 1], "surface": false, "direction": "shape", "spread": 0,
//                                "positions": [...], "indices": [...] },
//                     "lifetime": [0.5, 1], "speed": [2, 4], "size": [0.1, 0.2], "rotation": [0, 360], "angular_velocity": [-90, 90],
//                     "color": [1, 0.6, 0.2, 1], "color_b": [1, 0.2, 0, 1],
//                     "gravity": [0, -9.81, 0], "drag": 0.5,
//                     "turbulence": { "strength": 2, "frequency": 0.5, "scroll": [0, 1, 0], "octaves": 2 },
//                     "attractors": [ { "position": [0, 2, 0], "strength": 5, "radius": 4, "swirl": 0, "kill_radius": 0.1 } ],
//                     "collision": { "mode": "plane" | "world", "normal": [0, 1, 0], "offset": 0, "bounce": 0.5, "friction": 0.1, "lifetime_loss": 0,
//                                    "radius": 0.02, "kill": false, "max_hits": 0, "mask": 4294967295 },
//                     "size_over_life": [[0, 1], [1, 0]], "speed_over_life": 1, "spin_over_life": 1,
//                     "color_over_life": [[0, 1, 1, 1, 1], [1, 1, 1, 1, 0]],
//                     "sub_emitters": [ { "on": "death", "emitter": "smoke", "count": [3, 5], "probability": 1, "inherit_velocity": 0.2 } ],
//                     "sounds": [ { "on": "collision", "sound": "audio/tick.sound", "volume_db": 0, "min_interval": 0.05, "min_speed": 1 } ],
//                     "events": ["death"],
//                     "render": { "mode": "billboard" | "stretched" | "mesh" | "ribbon" | "none", "blend": "alpha" | "additive" | "premultiplied",
//                                 "texture": "fx/spark.png", "flipbook": { "columns": 4, "rows": 4, "fps": 0 }, "soft_distance": 0.3, "lit": false,
//                                 "stretch": { "speed_scale": 0.05, "length_scale": 1 }, "mesh": "", "sort": false,
//                                 "trail": { "lifetime": 0.5, "width": 1, "min_distance": 0.02, "max_points": 32 } },
//                     "light": { "intensity": 5, "range": 3, "fraction": 0.1, "max_lights": 8, "color": [1, 0.5, 0.2] } } ] }
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "scene/json.h"

namespace ignis::vfx {

// ---- value types ----
struct Range {
  float lo = 0.f, hi = 0.f;
  float pick(float u) const { return lo + (hi - lo) * u; }
};

struct CurveKey { float t, v; };
// Piecewise curve over t in [0, 1]. No keys = the constant 1 (neutral multiplier). `smooth` eases each segment (smoothstep, no overshoot).
struct Curve {
  std::vector<CurveKey> keys;
  bool smooth = false;
  bool empty() const { return keys.empty(); }
  float eval(float t) const;
};

struct GradientKey { float t; float c[4]; };
// Linear RGBA over t in [0, 1]. No keys = opaque white.
struct Gradient {
  std::vector<GradientKey> keys;
  bool empty() const { return keys.empty(); }
  void eval(float t, float out[4]) const;
};

// ---- emitter ----
enum class ShapeType : uint32_t { Point = 0, Sphere = 1, Box = 2, Cone = 3, Disc = 4, Mesh = 5 };
enum class Direction : uint32_t { Shape = 0, Up = 1, Outward = 2, Random = 3 };

struct ShapeDef {
  ShapeType type = ShapeType::Point;
  float radius = 1.f;            // sphere / disc / cone base
  float size[3] = {1.f, 1.f, 1.f};  // box: full extents
  float angle = 25.f;            // cone half angle (degrees)
  bool surface = false;          // sphere/box/disc/cone: only the surface / rim; mesh is always surface
  Direction direction = Direction::Shape;
  float spread = 0.f;            // degrees: extra random deviation of the direction
  std::vector<float> positions;  // mesh: xyz triplets
  std::vector<uint32_t> indices; // mesh: triangle list (empty: positions are consecutive triangles)
};

struct Burst {
  float time = 0.f;
  Range count{0.f, 0.f};
  uint32_t cycles = 1;           // 0 = repeat until the effect ends
  float interval = 0.f;
  float probability = 1.f;
};

struct Turbulence {
  float strength = 0.f;          // acceleration, m/s^2
  float frequency = 1.f;         // 1/m
  float scroll[3] = {0.f, 0.f, 0.f};  // m/s the noise field drifts
  uint32_t octaves = 1;          // 1..4
};

struct Attractor {
  float position[3] = {0.f, 0.f, 0.f};  // in the emitter's frame
  float strength = 0.f;          // acceleration toward the point (negative repels)
  float radius = 0.f;            // linear falloff to zero at this distance; 0 = softened inverse square
  float swirl = 0.f;             // acceleration around the +Y axis through the point
  float kill_radius = 0.f;       // particles closer than this die
};

enum class CollisionMode : uint32_t { None = 0, Plane = 1, World = 2 };
struct Collision {
  CollisionMode mode = CollisionMode::None;
  float normal[3] = {0.f, 1.f, 0.f};  // plane, in the simulation space (world unless local_space)
  float offset = 0.f;                 // dot(normal, p) == offset
  float bounce = 0.5f;                // restitution of the normal velocity
  float friction = 0.f;               // fraction of tangential velocity lost per hit
  float lifetime_loss = 0.f;          // fraction of the particle's lifetime consumed per hit
  float radius = 0.f;                 // particle radius for contact
  bool kill = false;                  // die on the first hit
  uint32_t max_hits = 0;              // 0 = unlimited; die after this many hits
  uint32_t mask = ~0u;                // physics layers for mode "world"
};

enum class EventKind : uint32_t { Birth = 0, Death = 1, Collision = 2 };
enum : uint32_t { kEventBirth = 1, kEventDeath = 2, kEventCollision = 4 };

struct SubEmitter {
  EventKind on = EventKind::Death;
  std::string emitter;           // name of another emitter of the same effect
  Range count{1.f, 1.f};
  float probability = 1.f;
  float inherit_velocity = 0.f;  // fraction of the parent's velocity given to the children
  int target = -1;               // resolved index (EffectDef::finalize)
};

struct SoundHook {
  EventKind on = EventKind::Collision;
  std::string sound;
  float volume_db = 0.f;
  float min_interval = 0.05f;    // seconds between two of this hook's sounds
  float min_speed = 0.f;         // collision: ignore softer hits (m/s)
  float probability = 1.f;
};

enum class RenderMode : uint32_t { Billboard = 0, Stretched = 1, Mesh = 2, Ribbon = 3, None = 4 };
enum class BlendMode : uint32_t { Alpha = 0, Additive = 1, Premultiplied = 2 };

struct RenderDef {
  RenderMode mode = RenderMode::Billboard;
  BlendMode blend = BlendMode::Alpha;
  std::string texture;           // empty = a soft round dot
  uint32_t flipbook_columns = 1, flipbook_rows = 1;
  float flipbook_fps = 0.f;      // 0 = play once over the particle's lifetime
  float soft_distance = 0.f;     // fade out within this depth distance of opaque geometry (0 = hard)
  bool lit = false;
  float stretch_speed = 0.05f, stretch_length = 1.f;  // stretched billboards: length = size * stretch_length + speed * stretch_speed
  std::string mesh;              // mode "mesh": glTF path
  bool sort = false;             // back-to-front (alpha blend only)
  float trail_lifetime = 0.5f, trail_width = 1.f, trail_min_distance = 0.02f;
  uint32_t trail_max_points = 32;
};

struct LightDef {
  float color[3] = {0.f, 0.f, 0.f};  // zero = use the particle's colour
  float intensity = 0.f;         // 0 = no lights
  float range = 3.f;
  float fraction = 1.f;          // share of the particles that carry a light (by id)
  uint32_t max_lights = 8;
  Curve intensity_over_life;
};

struct EmitterDef {
  std::string name;
  uint32_t max_particles = 1000;
  float rate = 0.f;              // per second
  float rate_over_distance = 0.f; // per metre the emitter moves
  std::vector<Burst> bursts;
  float start_delay = 0.f;
  bool local_space = false;      // particles move with the emitter
  float inherit_velocity = 0.f;  // fraction of the emitter's own velocity added to the spawn velocity
  ShapeDef shape;
  Range lifetime{1.f, 1.f}, speed{0.f, 0.f}, size{1.f, 1.f};
  Range rotation{0.f, 0.f}, angular_velocity{0.f, 0.f};  // radians, radians/s
  float color[4] = {1.f, 1.f, 1.f, 1.f}, color_b[4] = {1.f, 1.f, 1.f, 1.f};
  bool random_color = false;     // lerp between color and color_b by a per-particle random
  float gravity[3] = {0.f, 0.f, 0.f};
  float drag = 0.f;              // 1/s, linear
  float wind = 0.f;              // 0..1: how much the global wind carries the particles (the air moves; drag pulls them to it, so it needs drag > 0)
  Turbulence turbulence;
  std::vector<Attractor> attractors;
  Collision collision;
  Curve size_over_life, speed_over_life, spin_over_life;
  Gradient color_over_life;
  std::vector<SubEmitter> sub_emitters;
  std::vector<SoundHook> sounds;
  uint32_t event_mask = 0;       // kEvent* bits recorded in the instance's event list (finalize() adds those the hooks and sub-emitters need)
  RenderDef render;
  LightDef light;
};

// Where the particles of an effect are integrated. `Gpu` keeps the spawning on the CPU (so emission is the same as on the CPU path, bit for bit) and runs
// the per-particle motion on the GPU in compute shaders; it supports gravity, drag, turbulence, attractors (at most kGpuMaxAttractors), plane collisions,
// the over-life curves (at most kGpuMaxKeys keys each) and sprite rendering (billboards / stretched). finalize() rejects an effect that asks for more.
enum class Simulation : uint32_t { Cpu = 0, Gpu = 1 };
constexpr uint32_t kGpuMaxAttractors = 4, kGpuMaxKeys = 8;

struct EffectDef {
  Simulation simulation = Simulation::Cpu;
  float duration = 5.f;
  bool loop = true;
  bool prewarm = false;          // a looping effect starts as if it had already run for one duration
  uint64_t seed = 1;
  std::vector<EmitterDef> emitters;
  std::string dir;               // directory of the file it was loaded from (not stored in the file): relative texture / mesh / sound paths resolve against it
  // Resolves sub-emitter names, fills the event masks and validates; throws std::runtime_error naming the problem.
  void finalize();
  int find(const std::string& emitter_name) const;
};

// Parse / write `.vfx` JSON. Both throw std::runtime_error / json::ParseError with a message naming the offending key.
EffectDef effect_from_json(const json::Value& v);
json::Value effect_to_json(const EffectDef& d);
EffectDef load_effect(const std::string& path);   // reads a file
void save_effect(const EffectDef& d, const std::string& path);

}  // namespace ignis::vfx
