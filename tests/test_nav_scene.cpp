// Navigation in the scene: baking from colliders and terrain, agents driving Transforms, obstacles / areas / links as components, terrain edits, baked files.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "check.h"
#include "nav/nav_scene.h"
#include "render/scene_assets.h"
#include "terrain/terrain_scene.h"
using namespace ignis;
using namespace ignis::nav;

static bool near(float a, float b, float e = 0.05f) { return std::fabs(a - b) <= e; }
static float dxz(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[2] - b[2]) * (a[2] - b[2])); }

struct Scene {
  World world;
  SceneSchema schema;
  CoreComponents core;
  NavComponents nav;
  Scene() { core = register_core_components(world, schema); nav = register_nav_components(world, schema); }
};

static void step(Scene& s, NavSystem& n, const NavInputs& in, float seconds, float dt = 1.f / 30.f) {
  for (float t = 0; t < seconds; t += dt) { propagate_transforms(s.world); n.update(s.world, dt, in); }
}

static const char* kLevel = R"({"format":"ignis-scene","version":1,"entities":[
  {"components":{"Name":{"text":"nav"},"Transform":{"position":[0,10,0]},"NavMesh":{"size":[80,40,80]}}},
  {"components":{"Transform":{"position":[0,-0.5,0]},"Collider":{"shape":0,"size":[30,0.5,30]}}},
  {"components":{"Name":{"text":"wall"},"Transform":{"position":[0,2,0]},"Collider":{"shape":0,"size":[0.5,2,10]}}},
  {"components":{"Name":{"text":"agent"},"Transform":{"position":[-10,0,0]},"NavAgent":{"move":1,"destination":[10,0,0]}}}
]})";

int main() {
  // ---- bake from static colliders; an agent walks around the wall ----
  {
    Scene s;
    std::vector<Entity> es = scene_from_string(s.world, s.schema, kLevel);
    CHECK(es.size() == 4);
    NavSystem nav(s.nav.mesh == 0 ? s.nav : s.nav);
    NavInputs in;
    propagate_transforms(s.world);
    nav.update(s.world, 1.f / 30, in);
    CHECK(nav.ready() && nav.volume() == es[0] && nav.baked_count() == 1);
    const NavMeshVolume* vol = s.world.get<NavMeshVolume>(es[0]);
    CHECK(vol->ready == 1 && vol->polygons > 0 && vol->tiles > 0);
    Entity agent = es[3];
    CHECK(nav.agent_of(agent) != 0);
    float max_z = 0;
    bool facing = false;
    for (int i = 0; i < 30 * 15; ++i) {
      propagate_transforms(s.world);
      nav.update(s.world, 1.f / 30, in);
      const Transform* t = s.world.get<Transform>(agent);
      max_z = std::max(max_z, std::fabs(t->position[2]));
      if (std::fabs(t->rotation[1]) > 0.1f) facing = true;
      CHECK(near(t->position[1], 0.f, 0.15f));
    }
    const NavAgent* a = s.world.get<NavAgent>(agent);
    const Transform* t = s.world.get<Transform>(agent);
    CHECK(a->state == uint32_t(AgentState::Arrived));
    CHECK(near(t->position[0], 10.f, 0.2f) && near(t->position[2], 0.f, 0.2f));
    CHECK(max_z > 9.f);                       // around the end of the 20 m wall
    CHECK(facing);
    CHECK(std::fabs(t->rotation[0]) < 1e-5f && std::fabs(t->rotation[2]) < 1e-5f);

    // move: stop standing still; a new destination re-plans
    s.world.get<NavAgent>(agent)->move = 0;
    step(s, nav, in, 0.3f);
    s.world.get<NavAgent>(agent)->destination[0] = -10.f;
    s.world.get<NavAgent>(agent)->move = 1;
    step(s, nav, in, 1.f);
    CHECK(s.world.get<NavAgent>(agent)->state == uint32_t(AgentState::Moving));
    CHECK(s.world.get<NavAgent>(agent)->remaining > 10.f);
    // teleporting the entity is noticed
    s.world.get<Transform>(agent)->position[0] = -9.f; s.world.get<Transform>(agent)->position[2] = 5.f;
    step(s, nav, in, 12.f);
    CHECK(s.world.get<NavAgent>(agent)->state == uint32_t(AgentState::Arrived));
    CHECK(near(s.world.get<Transform>(agent)->position[0], -10.f, 0.2f));

    // an obstacle entity appears across the straight line (the wall now has no gap that way): the route lengthens
    NavObstacle ob; ob.size[0] = 1; ob.size[1] = 2; ob.size[2] = 6;
    Transform ot; ot.position[0] = -4; ot.position[1] = 1;
    const Entity oe = s.world.create(ot, ob);
    s.world.get<NavAgent>(agent)->destination[0] = -2.f; s.world.get<NavAgent>(agent)->destination[2] = 0.f;
    s.world.get<Transform>(agent)->position[0] = -10.f; s.world.get<Transform>(agent)->position[2] = 0.f;
    step(s, nav, in, 0.5f);
    const uint32_t rev = nav.mesh.revision();
    float max_z2 = 0;
    for (int i = 0; i < 30 * 15; ++i) { step(s, nav, in, 1.f / 30, 1.f / 30); max_z2 = std::max(max_z2, std::fabs(s.world.get<Transform>(agent)->position[2])); }
    CHECK(max_z2 > 5.f);                      // it went around the obstacle (z half size 6)
    (void)rev;
    // moving the obstacle away clears the way; destroying it too
    s.world.get<Transform>(oe)->position[2] = 40.f;
    step(s, nav, in, 0.5f);
    s.world.destroy(oe);
    step(s, nav, in, 0.5f);
    const float a_from[3] = {-10, 0, 0}, a_to[3] = {-2, 0, 0};
    Path p;
    CHECK(nav.mesh.find_path(a_from, a_to, Filter(), &p) && p.points.size() == 2);

    // an area entity: expensive mud in the middle
    NavArea mud; mud.size[0] = 2; mud.size[1] = 2; mud.size[2] = 2; mud.area = 3;
    Transform mt; mt.position[0] = -6; mt.position[1] = 1;
    s.world.get<NavMeshVolume>(es[0])->area_cost[3] = 50.f;
    const Entity mudE = s.world.create(mt, mud);
    step(s, nav, in, 0.5f);
    PolyRef r; float out[3];
    const float mid[3] = {-6, 0, 0}, ext[3] = {1, 1, 1};
    CHECK(nav.mesh.nearest_poly(mid, ext, Filter(), &r, out) && nav.mesh.area_of(r) == 3);
    s.world.destroy(mudE);
    step(s, nav, in, 0.5f);
    CHECK(nav.mesh.nearest_poly(mid, ext, Filter(), &r, out) && nav.mesh.area_of(r) == 1);

    // an agent entity destroyed: its crowd agent goes
    const size_t before = nav.crowd.size();
    s.world.destroy(agent);
    step(s, nav, in, 0.1f);
    CHECK(nav.crowd.size() == before - 1);
    // disabling the volume drops the mesh
    s.world.get<NavMeshVolume>(es[0])->enabled = 0;
    step(s, nav, in, 0.1f);
    CHECK(!nav.ready());
    s.world.get<NavMeshVolume>(es[0])->enabled = 1;
    step(s, nav, in, 0.1f);
    CHECK(nav.ready() && nav.baked_count() >= 2);
  }

  // ---- links as components ----
  {
    Scene s;
    const char* text = R"({"format":"ignis-scene","version":1,"entities":[
      {"components":{"Transform":{"position":[0,5,0]},"NavMesh":{"size":[60,30,60]}}},
      {"components":{"Transform":{"position":[-16,-0.5,0]},"Collider":{"shape":0,"size":[14,0.5,20]}}},
      {"components":{"Transform":{"position":[16,-0.5,0]},"Collider":{"shape":0,"size":[14,0.5,20]}}},
      {"components":{"Transform":{"position":[-3,0,0]},"NavLink":{"end":[3,0,0],"radius":1.5}}},
      {"components":{"Transform":{"position":[-10,0,0]},"NavAgent":{"move":1,"destination":[10,0,0]}}}
    ]})";
    std::vector<Entity> es = scene_from_string(s.world, s.schema, text);
    NavSystem nav(s.nav);
    NavInputs in;
    bool jumped = false;
    for (int i = 0; i < 30 * 15; ++i) {
      propagate_transforms(s.world);
      nav.update(s.world, 1.f / 30, in);
      jumped = jumped || s.world.get<NavAgent>(es[4])->state == uint32_t(AgentState::OffMesh);
    }
    CHECK(jumped && s.world.get<NavAgent>(es[4])->state == uint32_t(AgentState::Arrived));
    CHECK(near(s.world.get<Transform>(es[4])->position[0], 10.f, 0.3f));
  }

  // ---- terrain: baked from the heightfield, re-baked where it is edited; baked file round trip ----
  {
    Scene s;
    terrain::TerrainComponents tc = terrain::register_terrain_components(s.world, s.schema);
    (void)tc;
    const char* text = R"({"format":"ignis-scene","version":1,"entities":[
      {"components":{"Transform":{"position":[0,0,0]},"Terrain":{"samples_x":65,"samples_z":65,"cell":2,"chunk_cells":16,"max_lod":2,"amplitude":0,"offset":2,"texture_size":64}}},
      {"components":{"Transform":{"position":[64,5,64]},"NavMesh":{"size":[140,40,140],"cell_size":0.5}}},
      {"components":{"Transform":{"position":[10,2,64]},"NavAgent":{"move":1,"destination":[118,2,64]}}}
    ]})";
    std::vector<Entity> es = scene_from_string(s.world, s.schema, text);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    terrain::TerrainSystem ts;
    terrain::TerrainView view;
    view.position[0] = 64; view.position[1] = 30; view.position[2] = 64;
    propagate_transforms(s.world);
    ts.update(s.world, assets, view);
    NavSystem nav(s.nav);
    NavInputs in;
    in.terrain = &ts;
    nav.update(s.world, 1.f / 30, in);
    CHECK(nav.ready());
    const Entity agent = es[2], terrain_e = es[0];
    for (int i = 0; i < 30 * 40 && s.world.get<NavAgent>(agent)->state != uint32_t(AgentState::Arrived); ++i) { propagate_transforms(s.world); nav.update(s.world, 1.f / 30, in); }
    CHECK(s.world.get<NavAgent>(agent)->state == uint32_t(AgentState::Arrived));
    CHECK(near(s.world.get<Transform>(agent)->position[1], 2.f, 0.15f));
    // raise a ridge across the whole terrain at x ~ 64 except a gap, through the system so it knows
    terrain::TerrainData* d = ts.data(terrain_e);
    CHECK(d != nullptr);
    terrain::DirtyRect rect;
    for (uint32_t j = 0; j < 65; ++j)
      for (uint32_t i = 31; i <= 33; ++i)
        if (j < 50 || j > 56) { d->hf.set(i, j, 12.f); rect.add(i, j); }
    d->hf.touch();
    terrain::BrushResult br;
    br.heights = rect;
    const uint32_t rebuilt0 = nav.mesh.stats().rebuilt_tiles;
    ts.mark_dirty(terrain_e, br);
    s.world.get<NavAgent>(agent)->move = 0;
    step(s, nav, in, 0.2f);
    s.world.get<Transform>(agent)->position[0] = 10.f; s.world.get<Transform>(agent)->position[1] = 2.f; s.world.get<Transform>(agent)->position[2] = 20.f;
    s.world.get<NavAgent>(agent)->destination[0] = 118.f; s.world.get<NavAgent>(agent)->destination[2] = 20.f;
    s.world.get<NavAgent>(agent)->move = 1;
    for (int i = 0; i < 30 * 60; ++i) { propagate_transforms(s.world); nav.update(s.world, 1.f / 30, in); }
    CHECK(nav.mesh.stats().rebuilt_tiles > rebuilt0);
    CHECK(nav.mesh.stats().rebuilt_tiles < rebuilt0 + 60);       // only the tiles around the ridge, not the whole map
    CHECK(s.world.get<NavAgent>(agent)->state == uint32_t(AgentState::Arrived));
    CHECK(near(s.world.get<Transform>(agent)->position[0], 118.f, 0.3f));

    // baked file: save, then a fresh system loads it instead of rasterising
    const std::string file = (std::filesystem::temp_directory_path() / "ignis_test_nav.ignisnav").string();
    std::string err;
    CHECK(nav.save(s.world, file, &err));
    NavMeshVolume* v = s.world.get<NavMeshVolume>(es[1]);
    std::snprintf(v->file, sizeof(v->file), "%s", file.c_str());
    Scene s2;
    terrain::register_terrain_components(s2.world, s2.schema);
    std::vector<Entity> es2 = scene_from_string(s2.world, s2.schema, text);
    std::snprintf(s2.world.get<NavMeshVolume>(es2[1])->file, sizeof(NavMeshVolume::file), "%s", file.c_str());
    NavSystem nav2(s2.nav);
    propagate_transforms(s2.world);
    nav2.update(s2.world, 1.f / 30, NavInputs{});
    CHECK(nav2.ready() && nav2.mesh.polygon_count() == nav.mesh.polygon_count());
    std::filesystem::remove(file);
  }

  // ---- render meshes as ground (no colliders) ----
  {
    Scene s;
    SceneAssets assets;
    assets.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 0));
    Transform floor_t; floor_t.position[1] = -0.5f; floor_t.scale[0] = 40; floor_t.scale[1] = 1; floor_t.scale[2] = 40;
    s.world.create(floor_t, MeshRenderer{0, 0});
    Transform vt; vt.position[1] = 5;
    NavMeshVolume vol; vol.size[0] = 30; vol.size[1] = 20; vol.size[2] = 30;
    const Entity ve = s.world.create(vt, vol);
    propagate_transforms(s.world);
    NavSystem nav(s.nav);
    NavInputs in;
    in.assets = &assets;
    step(s, nav, in, 0.2f);
    CHECK(!nav.ready());                                  // meshes are not used unless asked for
    s.world.get<NavMeshVolume>(ve)->use_render_meshes = 1;
    s.world.get<NavMeshVolume>(ve)->rebuild = 1;
    step(s, nav, in, 0.2f);
    CHECK(nav.ready());
    const float a[3] = {-10, 0, -10}, b[3] = {10, 0, 10};
    Path p;
    CHECK(nav.mesh.find_path(a, b, Filter(), &p) && p.complete);
  }

  // ---- schema round trip and bad input ----
  {
    Scene s;
    scene_from_string(s.world, s.schema, kLevel);
    const std::string text = scene_to_string(s.world, s.schema, 2, SaveOptions{false, {s.core.world_matrix}});
    CHECK(text.find("\"NavAgent\"") != std::string::npos && text.find("destination") != std::string::npos && text.find("area_cost") != std::string::npos);
    Scene s2;
    CHECK(scene_from_string(s2.world, s2.schema, text).size() == 4);
    // a system with no volume does nothing
    Scene s3;
    s3.world.create(Transform{}, NavAgent{});
    NavSystem nav(s3.nav);
    step(s3, nav, NavInputs{}, 0.2f);
    CHECK(!nav.ready());
    // a volume with nothing under it reports an error and does not rebake every frame
    s3.world.create(Transform{}, NavMeshVolume{});
    step(s3, nav, NavInputs{}, 0.2f);
    CHECK(!nav.ready() && !nav.last_error().empty() && nav.baked_count() == 0);
  }

  std::printf("nav_scene ok\n");
  return 0;
}
