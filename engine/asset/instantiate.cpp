#include <algorithm>
#include "asset/instantiate.h"

#include "physics/physics.h"

#include <cstring>

namespace ignis {

std::vector<Entity> instantiate(World& world, const gltf::Asset& asset, int scene, const InstantiateOptions& opt) {
  std::vector<Entity> out(asset.nodes.size());
  if (scene < 0) scene = asset.default_scene >= 0 ? asset.default_scene : 0;
  if (scene >= int(asset.scenes.size())) return out;

  std::vector<int> stack(asset.scenes[size_t(scene)].roots.rbegin(), asset.scenes[size_t(scene)].roots.rend());
  std::vector<int> order;
  while (!stack.empty()) {
    int n = stack.back();
    stack.pop_back();
    order.push_back(n);
    const auto& ch = asset.nodes[size_t(n)].children;
    stack.insert(stack.end(), ch.rbegin(), ch.rend());
  }
  for (int n : order) {  // parents precede children in DFS order
    const gltf::Node& node = asset.nodes[size_t(n)];
    Transform t;
    if (node.has_matrix) {
      Mat4 m;
      std::memcpy(m.m, node.local, sizeof m.m);
      t = decompose(m);
    } else {
      std::memcpy(t.position, node.translation, sizeof t.position);
      std::memcpy(t.rotation, node.rotation, sizeof t.rotation);
      std::memcpy(t.scale, node.scale, sizeof t.scale);
    }
    Entity e = world.create(t);
    if (node.parent >= 0 && out[size_t(node.parent)].valid()) world.add(e, Parent{out[size_t(node.parent)]});
    if (node.mesh >= 0) {
      uint32_t mesh_index = opt.mesh_base + uint32_t(node.mesh);
      const gltf::Mesh& gm = asset.meshes[size_t(node.mesh)];
      if (opt.assets && gm.target_count() > 0 && mesh_index < opt.assets->meshes.size() && !opt.assets->meshes[mesh_index].morphs.empty()) {
        // a morphing node gets its own copy of the mesh: its vertices are rewritten per entity
        opt.assets->meshes.push_back(opt.assets->meshes[mesh_index]);
        mesh_index = uint32_t(opt.assets->meshes.size() - 1);
        MorphWeights mw;
        const std::vector<float>& w = node.weights.empty() ? gm.weights : node.weights;
        mw.count = uint32_t(std::min<size_t>(gm.target_count(), kMaxMorphTargets));
        for (size_t i = 0; i < mw.count && i < w.size(); ++i) mw.w[i] = w[i];
        world.add(e, mw);
      }
      world.add(e, MeshRenderer{mesh_index, kNoAsset});
      if (opt.mesh_collider >= 0 && node.skin < 0) {
        MeshCollider mc;
        mc.kind = uint32_t(std::min(opt.mesh_collider, 3));
        mc.max_hulls = opt.collider_hulls;
        world.add(e, mc);
      }
    }
    if (node.camera >= 0) {
      const gltf::Camera& gc = asset.cameras[size_t(node.camera)];
      Camera c;
      c.near_plane = gc.znear;
      if (gc.zfar > 0) c.far_plane = gc.zfar;
      if (gc.perspective) c.fov_y = gc.yfov;
      else { c.projection = uint32_t(Projection::Orthographic); c.ortho_height = gc.ymag * 2.f; }
      world.add(e, c);
    }
    if (node.light >= 0) {
      const gltf::Light& gl = asset.lights[size_t(node.light)];
      Light l;
      l.type = uint32_t(gl.type);
      std::copy(gl.color, gl.color + 3, l.color);
      l.intensity = gl.intensity;
      l.range = gl.range;
      l.inner_cone = gl.inner_cone;
      l.outer_cone = gl.outer_cone;
      world.add(e, l);
    }
    out[size_t(n)] = e;
  }
  if (opt.assets) {  // skins: one instance per glTF skin that a node in this scene uses (joints may be outside the scene: then they are skipped)
    std::vector<uint32_t> skin_instance(asset.skins.size(), kNoAsset);
    for (int n : order) {
      const gltf::Node& node = asset.nodes[size_t(n)];
      if (node.skin < 0 || node.mesh < 0) continue;
      uint32_t& id = skin_instance[size_t(node.skin)];
      if (id == kNoAsset) {
        const gltf::Skin& gs = asset.skins[size_t(node.skin)];
        SkinInstance si;
        for (size_t j = 0; j < gs.joints.size(); ++j) {
          si.joints.push_back(out[size_t(gs.joints[j])]);
          Mat4 ibm;
          std::memcpy(ibm.m, &gs.inverse_bind[j * 16], sizeof ibm.m);
          si.inverse_bind.push_back(ibm);
        }
        opt.assets->skins.push_back(std::move(si));
        id = uint32_t(opt.assets->skins.size() - 1);
      }
      world.add(out[size_t(n)], SkinRef{id});
    }
  }
  return out;
}

void collision_triangles(const gltf::Asset& asset, int scene, std::vector<float>* xyz, std::vector<uint32_t>* indices) {
  if (scene < 0) scene = asset.default_scene >= 0 ? asset.default_scene : 0;
  if (scene >= int(asset.scenes.size())) return;
  const std::vector<float> wm = asset.world_matrices(scene);
  std::vector<char> seen(asset.nodes.size(), 0);
  std::vector<int> stack(asset.scenes[size_t(scene)].roots.begin(), asset.scenes[size_t(scene)].roots.end());
  while (!stack.empty()) {
    const int n = stack.back();
    stack.pop_back();
    if (n < 0 || n >= int(asset.nodes.size()) || seen[size_t(n)]) continue;
    seen[size_t(n)] = 1;
    const gltf::Node& node = asset.nodes[size_t(n)];
    for (int c : node.children) stack.push_back(c);
    if (node.mesh < 0 || node.mesh >= int(asset.meshes.size()) || node.skin >= 0) continue;
    const float* m = &wm[size_t(n) * 16];
    for (const gltf::Primitive& prim : asset.meshes[size_t(node.mesh)].primitives) {
      const uint32_t base = uint32_t(xyz->size() / 3);
      for (size_t i = 0; i + 2 < prim.positions.size(); i += 3) {
        const float x = prim.positions[i], y = prim.positions[i + 1], z = prim.positions[i + 2];
        xyz->push_back(m[0] * x + m[4] * y + m[8] * z + m[12]);
        xyz->push_back(m[1] * x + m[5] * y + m[9] * z + m[13]);
        xyz->push_back(m[2] * x + m[6] * y + m[10] * z + m[14]);
      }
      for (size_t i = 0; i + 2 < prim.indices.size(); i += 3) {
        indices->push_back(base + prim.indices[i]);
        indices->push_back(base + prim.indices[i + 1]);
        indices->push_back(base + prim.indices[i + 2]);
      }
    }
  }
}

}  // namespace ignis
