// A small procedural scene (checker floor, three boxes, one translucent) shared by tests and the fly-camera sample.
#pragma once
#include <cmath>
#include <vector>

#include "render/scene_assets.h"
#include "scene/transform.h"

namespace ignis {

struct DemoScene {
  SceneAssets assets;
  Entity camera;
};

inline DemoScene make_demo_scene(World& world) {
  DemoScene d;
  SceneAssets& a = d.assets;
  const uint8_t light[4] = {235, 235, 230, 255}, dark[4] = {70, 75, 85, 255};
  a.textures.push_back(make_checker_texture(256, 16, light, dark));
  MaterialData floor;
  floor.texture = 0;
  MaterialData red; red.base_color[0] = 0.9f; red.base_color[1] = 0.15f; red.base_color[2] = 0.1f;
  MaterialData blue; blue.base_color[0] = 0.1f; blue.base_color[1] = 0.25f; blue.base_color[2] = 0.9f;
  MaterialData glass; glass.base_color[0] = 0.1f; glass.base_color[1] = 0.9f; glass.base_color[2] = 0.2f; glass.base_color[3] = 0.5f;
  glass.alpha = MaterialAlpha::Blend;
  a.materials = {floor, red, blue, glass};
  a.meshes.push_back(make_plane_mesh(24, 24, 12, 0));      // 0: floor
  a.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 1));  // 1: red box
  a.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 2));  // 2: blue box
  a.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 3));  // 3: glass box

  auto spawn = [&](uint32_t mesh, float x, float y, float z, float yaw = 0.f) {
    Transform t;
    t.position[0] = x; t.position[1] = y; t.position[2] = z;
    t.rotation[1] = std::sin(yaw / 2); t.rotation[3] = std::cos(yaw / 2);
    return world.create(t, MeshRenderer{mesh, kNoAsset});
  };
  spawn(0, 0, 0, 0);
  spawn(1, -1.5f, 0.5f, 0);
  spawn(2, 1.5f, 0.5f, 0, 0.6f);
  spawn(3, 0, 0.5f, 2);
  spawn(1, 0, 0.5f, 60);  // behind a default camera: exercises culling

  Transform ct;
  ct.position[1] = 3; ct.position[2] = 8;
  const float pitch = -std::atan2(3.f, 8.f);
  ct.rotation[0] = std::sin(pitch / 2); ct.rotation[3] = std::cos(pitch / 2);
  d.camera = world.create(ct, Camera{});
  return d;
}

// Appends a PBR showcase to a demo scene: a roughness/metal sphere row, a normal-mapped (bumpy) sphere, an emissive box, a
// sun with a shadow map, a warm point light and a cool spot light. Used by `fly_camera --lights`.
inline void add_pbr_showcase(World& world, SceneAssets& a) {
  // procedural bump normal map: a grid of domes encoded as a tangent-space normal map (linear RGB8)
  const uint32_t n = 128;
  std::vector<uint8_t> px(size_t(n) * n * 4);
  for (uint32_t y = 0; y < n; ++y)
    for (uint32_t x = 0; x < n; ++x) {
      const float u = (float(x % 32) + 0.5f) / 32.f * 2.f - 1.f, v = (float(y % 32) + 0.5f) / 32.f * 2.f - 1.f;
      const float r2 = u * u + v * v;
      float nx = 0, ny = 0, nz = 1;
      if (r2 < 0.8f) { nx = -u * 0.9f; ny = v * 0.9f; nz = 1.f; const float l = std::sqrt(nx * nx + ny * ny + nz * nz); nx /= l; ny /= l; nz /= l; }
      uint8_t* p = &px[(size_t(y) * n + x) * 4];
      p[0] = uint8_t((nx * 0.5f + 0.5f) * 255.f); p[1] = uint8_t((ny * 0.5f + 0.5f) * 255.f); p[2] = uint8_t((nz * 0.5f + 0.5f) * 255.f); p[3] = 255;
    }
  const int normal_tex = int(a.textures.size());
  a.textures.push_back(make_texture(px.data(), n, n, false));
  const uint32_t mat0 = uint32_t(a.materials.size()), mesh0 = uint32_t(a.meshes.size());
  for (int i = 0; i < 5; ++i) {
    MaterialData m;
    m.base_color[0] = 0.95f; m.base_color[1] = 0.64f; m.base_color[2] = 0.54f;  // copper-ish
    m.metallic = 1.f;
    m.roughness = 0.1f + 0.2f * float(i);
    a.materials.push_back(m);
    a.meshes.push_back(make_sphere_mesh(0.45f, 32, mat0 + uint32_t(i)));
  }
  MaterialData bumpy; bumpy.base_color[0] = 0.8f; bumpy.base_color[1] = 0.8f; bumpy.base_color[2] = 0.85f; bumpy.roughness = 0.35f;
  bumpy.normal_texture = normal_tex; bumpy.normal_scale = 1.f;
  a.materials.push_back(bumpy);
  a.meshes.push_back(make_sphere_mesh(0.7f, 48, mat0 + 5));
  MaterialData glow; glow.base_color[0] = glow.base_color[1] = glow.base_color[2] = 0.05f;
  glow.emissive[0] = 4.f; glow.emissive[1] = 1.2f; glow.emissive[2] = 0.3f;
  a.materials.push_back(glow);
  a.meshes.push_back(make_box_mesh(0.3f, 0.3f, 0.3f, mat0 + 6));
  auto spawn = [&](uint32_t mesh, float x, float y, float z) {
    Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
    world.create(t, MeshRenderer{mesh, kNoAsset});
  };
  for (int i = 0; i < 5; ++i) spawn(mesh0 + uint32_t(i), -2.4f + 1.2f * float(i), 0.45f, -2.5f);
  spawn(mesh0 + 5, -3.f, 0.7f, 1.2f);
  spawn(mesh0 + 6, 3.f, 0.3f, 1.f);
  Light sun; sun.type = uint32_t(LightType::Directional); sun.intensity = 2.5f;
  Transform st; const float pitch = -0.9f, yaw = 0.5f;  // yaw about Y then pitch about X
  const float sp = std::sin(pitch / 2), cp = std::cos(pitch / 2), sy = std::sin(yaw / 2), cy = std::cos(yaw / 2);
  st.rotation[0] = cy * sp; st.rotation[1] = sy * cp; st.rotation[2] = -sy * sp; st.rotation[3] = cy * cp;
  world.create(st, sun);
  Light lamp; lamp.type = uint32_t(LightType::Point); lamp.intensity = 25.f; lamp.color[0] = 1.f; lamp.color[1] = 0.6f; lamp.color[2] = 0.3f; lamp.range = 8.f;
  Transform lt; lt.position[0] = 3.f; lt.position[1] = 1.2f; lt.position[2] = 1.f;
  world.create(lt, lamp);
  Light spot; spot.type = uint32_t(LightType::Spot); spot.intensity = 120.f; spot.color[0] = 0.5f; spot.color[1] = 0.7f; spot.color[2] = 1.f;
  spot.inner_cone = 0.25f; spot.outer_cone = 0.45f;
  Transform pt; pt.position[0] = -3.f; pt.position[1] = 3.5f; pt.position[2] = 1.2f;
  const float a2 = -1.5707963f * 0.5f;  // straight down
  pt.rotation[0] = std::sin(a2); pt.rotation[3] = std::cos(a2);
  world.create(pt, spot);
}

}  // namespace ignis
