// Water for terrains: a wave-animated surface at the height of a Water entity, with a shoreline baked from the terrain underneath (opacity and colour follow the
// depth, a foam band where the water gets shallow). Plain SceneAssets content: one alpha-blended material, one texture, one mesh whose vertices are rewritten every
// update (constant vertex count, so renderers re-upload it by `MeshData::revision`). The surface entity is generated (never saved).
#pragma once
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/scene.h"
#include "terrain/terrain_scene.h"

namespace ignis::terrain {

struct Water {
  float size_x = 256.f, size_z = 256.f;            // metres, from the entity's origin along its local +x / +z
  float deep_color[3] = {0.03f, 0.16f, 0.26f};     // sRGB display colours
  float shallow_color[3] = {0.16f, 0.48f, 0.46f};
  float clarity = 6.f;                             // metres of depth where the water is fully deep-coloured and opaque
  float opacity = 0.88f;                           // deep-water opacity (0..1)
  float foam_width = 1.2f;                         // metres of depth with foam at the shore (0 = none)
  float wave_amp = 0.25f, wave_length = 14.f, wave_speed = 1.2f, wave_dir = 0.6f;  // metres, metres, m/s, radians around +y
  uint32_t grid = 64;                              // surface cells per side (8..256)
  uint32_t texture_size = 512;                     // shoreline texture over the whole surface (64..2048)
  uint32_t rebuild = 0;                            // 1: rebuild (cleared by the system)
  uint32_t ready = 0;                              // state, written by the system
};
struct WaterSurface { Entity water; };
struct WaterComponents { ComponentId water, surface; };
WaterComponents register_water_components(World& world, SceneSchema& schema);

// Height of the wave field at local (x, z) and time t, and its surface normal (local space, unit).
float wave_height(const Water& w, float x, float z, float t, float normal[3]);
// The shoreline texture: RGBA8 (sRGB colour, alpha = opacity) over the surface, depth(x, z) in metres of water above the ground at that local position
// (<= 0: no water there, large: open water).
TextureData bake_shoreline(const Water& w, const std::vector<float>& depth, uint32_t size);

class WaterSystem {
 public:
  // Call after TerrainSystem::update. A surface is built on the first update after its entity (and the terrain under it) has a WorldMatrix, rebuilt when the
  // parameters change, and its shoreline re-baked when the terrain heights under it change. Returns true when assets changed (the waves move every update:
  // call the renderer's sync()).
  bool update(World& world, SceneAssets& assets, const TerrainSystem* terrain, float dt);
  void reset() { inst_.clear(); time_ = 0.f; }
  void detach(World& world, SceneAssets& assets);
  float time() const { return time_; }

  struct Instance {
    Entity entity, surface;
    Water params;
    uint32_t mesh = kNoAsset, material = kNoAsset, texture = kNoAsset;
    size_t base_mesh = ~size_t(0), base_material = ~size_t(0), base_texture = ~size_t(0);
    std::vector<uint32_t> terrain_revs;  // revision of each terrain the shoreline was baked from, in world order
    bool detached = false;
  };

 private:
  void build(World&, SceneAssets&, const TerrainSystem*, Instance&, const Water&);
  void bake(World&, SceneAssets&, const TerrainSystem*, Instance&);
  std::unordered_map<uint64_t, std::unique_ptr<Instance>> inst_;
  float time_ = 0.f;
};

}  // namespace ignis::terrain
