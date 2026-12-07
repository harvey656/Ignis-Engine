// A small procedural scene (checker floor, three boxes, one translucent) shared by tests and the fly-camera sample.
#pragma once
#include <cmath>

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

}  // namespace ignis
