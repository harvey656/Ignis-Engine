// Brushes and BSP visibility through the script host ABI (IgnisHost::brush_spawn / brush_info / brush_set_material / bsp_info / bsp_locate /
// bsp_can_see / bsp_box_visible): two rooms carved from a block are sealed from each other, a corridor joins them, a gate spawned in the corridor
// seals them again and destroying it opens them.
#include <cmath>
#include <cstdio>

#include "brush/brush_scene.h"
#include "check.h"
#include "physics/character.h"
#include "script/script_host.h"
using namespace ignis;

static IgnisEntity spawn_box(const IgnisHost& h, float x0, float y0, float z0, float x1, float y1, float z1, uint32_t op) {
  const float mn[3] = {x0, y0, z0}, mx[3] = {x1, y1, z1};
  IgnisEntity e{};
  CHECK(h.brush_spawn(h.user, IGNIS_BRUSH_BOX, mn, mx, op, &e, 1) == 1);
  return e;
}

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  brush::register_brush_components(world, schema);
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, bsp_box_visible) + sizeof(void*));

  const float a[3] = {10, 5, 10}, b[3] = {30, 5, 10}, a2[3] = {4, 2, 4}, wall[3] = {20, 5, 10}, far[3] = {500, 5, 10};
  // no brushes: no tree, and nothing is ruled out
  IgnisBspInfo info{};
  IgnisBspPoint pt{};
  CHECK(host.bsp_info(host.user, &info) == 0);
  CHECK(host.bsp_locate(host.user, a, &pt) == 0 && pt.leaf == -1);
  CHECK(host.bsp_can_see(host.user, a, b) == 1);

  // bad arguments make nothing
  const float mn[3] = {0, 0, 0}, mx[3] = {1, 1, 1}, flat[3] = {1, 0, 1}, nan[3] = {NAN, 0, 0};
  CHECK(host.brush_spawn(host.user, 9, mn, mx, 0, nullptr, 0) == 0);
  CHECK(host.brush_spawn(host.user, IGNIS_BRUSH_BOX, mn, mx, 2, nullptr, 0) == 0);
  CHECK(host.brush_spawn(host.user, IGNIS_BRUSH_BOX, mn, flat, 0, nullptr, 0) == 0);
  CHECK(host.brush_spawn(host.user, IGNIS_BRUSH_BOX, nan, mx, 0, nullptr, 0) == 0);
  CHECK(ignis_entity_count(cworld) == 0);

  // a solid block with two rooms carved out of it
  const IgnisEntity block = spawn_box(host, 0, 0, 0, 40, 10, 20, 0);
  IgnisBrushInfo bi{};
  CHECK(host.brush_info(host.user, block, &bi) == 1);
  CHECK(bi.faces == 6 && bi.op == 0 && bi.collide == 1);
  CHECK(std::fabs(bi.min[0]) < 1e-4f && std::fabs(bi.max[0] - 40.f) < 1e-4f && std::fabs(bi.max[1] - 10.f) < 1e-4f && std::fabs(bi.max[2] - 20.f) < 1e-4f);
  const Transform* bt = world.get<Transform>(Entity{block.index, block.generation});
  CHECK(bt && std::fabs(bt->position[0] - 20.f) < 1e-4f && std::fabs(bt->position[1] - 5.f) < 1e-4f);   // the entity sits at the box's centre
  const IgnisEntity room_a = spawn_box(host, 2, 1, 2, 18, 9, 18, 1);
  const IgnisEntity room_b = spawn_box(host, 22, 1, 2, 38, 9, 18, 1);
  IgnisBrushInfo ra{}, rb{};
  CHECK(host.brush_info(host.user, room_a, &ra) == 1 && host.brush_info(host.user, room_b, &rb) == 1);
  CHECK(ra.op == 1 && ra.order > bi.order && rb.order > ra.order);   // after every brush already there

  CHECK(host.bsp_info(host.user, &info) == 1);
  std::printf("block + 2 rooms: %u leaves (%u empty), %u portals, %u areas (%u leaked), built in %.2f ms\n", info.leaves, info.empty_leaves, info.portals,
              info.areas, info.leaked_areas, double(info.build_ms));
  CHECK(info.areas >= 2 && info.leaked_areas < info.areas && info.empty_leaves > 0 && info.solid_leaves > 0);
  CHECK(host.bsp_locate(host.user, a, &pt) == 1 && pt.leaf >= 0 && pt.solid == 0 && pt.visible_leaves > 0 && pt.leaked == 0);
  const uint32_t area_a = pt.area;
  CHECK(host.bsp_locate(host.user, b, &pt) == 1 && pt.solid == 0 && pt.area != area_a);
  CHECK(host.bsp_locate(host.user, wall, &pt) == 1 && pt.solid == 1 && pt.area == 0xFFFFFFFFu && pt.visible_leaves == 0);
  CHECK(host.bsp_can_see(host.user, a, a2) == 1);     // the same room
  CHECK(host.bsp_can_see(host.user, a, b) == 0);      // sealed from each other
  CHECK(host.bsp_can_see(host.user, wall, a) == 0);   // inside the wall
  CHECK(host.bsp_can_see(host.user, a, far) == 1);    // outside the tree: unknown
  const float bmn[3] = {25, 2, 5}, bmx[3] = {27, 4, 7}, amn[3] = {5, 2, 5}, amx[3] = {7, 4, 7};
  CHECK(host.bsp_box_visible(host.user, a, bmn, bmx) == 0 && host.bsp_box_visible(host.user, a, amn, amx) == 1);
  CHECK(host.bsp_box_visible(host.user, wall, amn, amx) == 0);

  // a corridor joins them
  spawn_box(host, 17, 1, 8, 23, 5, 12, 1);
  CHECK(host.bsp_can_see(host.user, a, b) == 1);
  CHECK(host.bsp_box_visible(host.user, a, bmn, bmx) == 1);
  IgnisBspInfo joined{};
  CHECK(host.bsp_info(host.user, &joined) == 1 && joined.areas < info.areas);
  CHECK(host.bsp_locate(host.user, a, &pt) == 1 && host.bsp_locate(host.user, b, &pt) == 1);

  // a gate added in the corridor (after the corridor in CSG order, so it fills what the corridor carved) seals them again
  const IgnisEntity gate = spawn_box(host, 19.5f, 1, 8, 20.5f, 5, 12, 0);
  CHECK(host.bsp_can_see(host.user, a, b) == 0);
  // destroying it opens the way
  CHECK(ignis_entity_destroy(cworld, gate) == IGNIS_OK);
  CHECK(host.bsp_can_see(host.user, a, b) == 1);
  CHECK(host.brush_info(host.user, gate, &bi) == 0);

  // face materials
  assets.materials.resize(3);
  CHECK(host.brush_set_material(host.user, room_a, 2, 1) == IGNIS_OK);
  const brush::Brush* br = world.get<brush::Brush>(Entity{room_a.index, room_a.generation});
  CHECK(br->materials[2] == 1 && br->materials[0] == kNoAsset);
  CHECK(host.brush_set_material(host.user, room_a, 0xFFFFFFFFu, 2) == IGNIS_OK);
  for (uint32_t f = 0; f < br->face_count; ++f) CHECK(br->materials[f] == 2);
  CHECK(host.brush_set_material(host.user, room_a, 0xFFFFFFFFu, IGNIS_NO_ASSET) == IGNIS_OK && br->materials[3] == kNoAsset);
  CHECK(host.brush_set_material(host.user, room_a, 6, 1) == IGNIS_ERR_INVALID_ARG);   // a box has 6 faces
  CHECK(host.brush_set_material(host.user, room_a, 0, 7) == IGNIS_ERR_INVALID_ARG);   // no such material
  CHECK(host.brush_set_material(host.user, IgnisEntity{9999, 0}, 0, 1) == IGNIS_ERR_INVALID_ARG);
  CHECK(host.brush_info(host.user, room_b, nullptr) == 0);

  // stairs: one brush per step; only `max_out` of them are written
  const float smn[3] = {3, 1, 3}, smx[3] = {9, 4, 6};
  IgnisEntity steps[4]{};
  const uint32_t n = host.brush_spawn(host.user, IGNIS_BRUSH_STAIRS, smn, smx, 0, steps, 4);
  CHECK(n == 8);
  for (const IgnisEntity& s : steps) CHECK(host.brush_info(host.user, s, &bi) == 1 && bi.op == 0);
  // every other shape makes one brush
  for (uint32_t shape : {IGNIS_BRUSH_WEDGE, IGNIS_BRUSH_CYLINDER, IGNIS_BRUSH_CONE}) {
    const float cmn[3] = {12, 1, 12}, cmx[3] = {14, 3, 14};
    IgnisEntity e{};
    CHECK(host.brush_spawn(host.user, shape, cmn, cmx, 0, &e, 1) == 1);
    CHECK(host.brush_info(host.user, e, &bi) == 1 && bi.faces >= 5 && bi.min[1] >= 1.f - 1e-3f && bi.max[1] <= 3.f + 1e-3f);
  }
  CHECK(host.bsp_info(host.user, &info) == 1);
  std::printf("with stairs and props: %u leaves, %u portals, %u areas\n", info.leaves, info.portals, info.areas);

  // ---- character controllers through the ABI: add, move, info ----
  {
    CHECK(host.size >= offsetof(IgnisHost, character_info) + sizeof(void*));
    World& w = cpp_world(cworld);
    Entity floor = w.create();
    Transform ft;
    ft.position[0] = 1000; ft.position[1] = -0.5f;
    w.add<Transform>(floor, ft);
    Collider fc;
    fc.shape = uint32_t(ColliderShape::Box);
    fc.size[0] = 50; fc.size[1] = 0.5f; fc.size[2] = 50;
    w.add<Collider>(floor, fc);
    Entity ch = w.create();
    Transform ct;
    ct.position[0] = 1000; ct.position[1] = 0.2f;
    w.add<Transform>(ch, ct);
    const IgnisEntity ich{ch.index, ch.generation};
    IgnisCharacterInfo ci{};
    CHECK(host.character_info(host.user, ich, &ci) == 0);
    const float dir[3] = {1, 0, 0}, bad[3] = {NAN, 0, 0};
    CHECK(host.character_move(host.user, ich, dir, 0, 0) == IGNIS_ERR_INVALID_ARG);   // no controller yet
    CHECK(host.character_add(host.user, ich, 0.4f, 0, 1) == IGNIS_OK);
    CHECK(w.get<Collider>(ch) && w.get<Collider>(ch)->shape == uint32_t(ColliderShape::Capsule));
    CHECK(w.get<CharacterController>(ch)->player == 1 && std::fabs(w.get<CharacterController>(ch)->radius - 0.4f) < 1e-6f);
    CHECK(host.character_move(host.user, ich, bad, 0, 0) == IGNIS_ERR_INVALID_ARG);
    CHECK(host.character_move(host.user, ich, dir, 1, 0) == IGNIS_OK);
    CharacterSystem cs;
    for (int i = 0; i < 60; ++i) { hs.physics.update(w, 1.f / 60.f); cs.update(w, hs.physics, 1.f / 60.f); }
    CHECK(host.character_info(host.user, ich, &ci) == 1);
    CHECK(ci.grounded == 1 && std::fabs(ci.position[1]) < 0.02f);
    CHECK(ci.position[0] > 1004.f && ci.velocity[0] > 7.f);
    std::printf("character: x %.2f, speed %.2f\n", ci.position[0] - 1000.f, ci.velocity[0]);
  }
  ignis_world_destroy(cworld);
  std::printf("brush_host: all passed\n");
  return 0;
}
