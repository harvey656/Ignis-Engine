// Brushes: shapes, face polygons, the ordered add / subtract CSG (areas of the visible result), texture alignment, and the BrushSystem (generated surfaces,
// mesh slots reused on edits, colliders, removal, detach).
#include <cmath>
#include <cstdio>
#include <string>

#include "brush/brush_scene.h"
#include "check.h"
#include "physics/physics.h"
#include "scene/transform.h"
using namespace ignis;
using namespace ignis::brush;

static bool near(double a, double b, double e = 1e-3) { return std::fabs(a - b) < e; }

static double poly_area(const std::vector<Vec3d>& p) {
  double nx = 0, ny = 0, nz = 0;
  for (size_t i = 0; i < p.size(); ++i) {
    const Vec3d a = p[i], b = p[(i + 1) % p.size()];
    nx += (a.y - b.y) * (a.z + b.z);
    ny += (a.z - b.z) * (a.x + b.x);
    nz += (a.x - b.x) * (a.y + b.y);
  }
  return 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
}

// the signed Newell normal agrees with the stated facing
static bool faces(const CsgPolygon& p) {
  double nx = 0, ny = 0, nz = 0;
  for (size_t i = 0; i < p.world.size(); ++i) {
    const Vec3d a = p.world[i], b = p.world[(i + 1) % p.world.size()];
    nx += (a.y - b.y) * (a.z + b.z);
    ny += (a.z - b.z) * (a.x + b.x);
    nz += (a.x - b.x) * (a.y + b.y);
  }
  return nx * p.normal[0] + ny * p.normal[1] + nz * p.normal[2] > 0;
}

static double area(const std::vector<CsgPolygon>& ps) {
  double s = 0;
  for (const CsgPolygon& p : ps) { CHECK(faces(p)); s += poly_area(p.world); }
  return s;
}

static Mat4 at(float x, float y, float z, float sx = 1.f, float sy = 1.f, float sz = 1.f) {
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  t.scale[0] = sx; t.scale[1] = sy; t.scale[2] = sz;
  return compose(t);
}

static Brush box(float hx, float hy, float hz, BrushOp op = BrushOp::Add, uint32_t order = 0) {
  const float h[3] = {hx, hy, hz};
  Brush b = make_box(h);
  b.op = uint32_t(op);
  b.order = order;
  return b;
}

static double total(const std::vector<std::vector<CsgPolygon>>& r) {
  double s = 0;
  for (const auto& v : r) s += area(v);
  return s;
}

int main() {
  // ---- shapes
  {
    const Brush b = box(1.f, 2.f, 3.f);
    CHECK(brush_valid(b) && b.face_count == 6);
    float mn[3], mx[3];
    CHECK(brush_bounds(b, mn, mx) && near(mn[0], -1) && near(mx[1], 2) && near(mx[2], 3));
    double s = 0;
    for (uint32_t f = 0; f < 6; ++f) { const auto p = face_polygon(b, f); CHECK(p.size() == 4); s += poly_area(p); }
    CHECK(near(s, 2 * (2 * 4 + 4 * 6 + 2 * 6)));
    const float in[3] = {0.5f, 1.9f, -2.9f}, out[3] = {0.f, 2.1f, 0.f};
    CHECK(point_inside(b, in) && !point_inside(b, out));

    const float h[3] = {1.f, 1.f, 1.f};
    const Brush w = make_wedge(h);
    CHECK(brush_valid(w) && w.face_count == 5);
    CHECK(brush_bounds(w, mn, mx) && near(mn[1], -1) && near(mx[1], 1) && near(mx[0], 1));
    const float under_slope[3] = {-0.5f, 0.f, 0.f}, over_slope[3] = {0.5f, 0.5f, 0.f};
    CHECK(point_inside(w, under_slope) && !point_inside(w, over_slope));

    const Brush c = make_cylinder(2.f, 1.f, 12);
    CHECK(brush_valid(c) && c.face_count == 14);
    CHECK(brush_bounds(c, mn, mx) && near(mx[0], 2.f) && near(mx[1], 1.f));  // a corner sits on +x
    CHECK(make_cylinder(1.f, 1.f, 100).face_count == kMaxBrushFaces);

    const Brush k = make_cone(1.f, 1.f, 8);
    CHECK(brush_valid(k) && k.face_count == 9);
    CHECK(brush_bounds(k, mn, mx) && near(mx[1], 1.f, 1e-3) && near(mn[1], -1.f));
    const float apex_below[3] = {0.f, 0.95f, 0.f}, side[3] = {0.9f, 0.5f, 0.f};
    CHECK(point_inside(k, apex_below) && !point_inside(k, side));

    const auto st = make_stairs(4.f, 2.f, 1.f, 4);
    CHECK(st.size() == 4);
    for (const Brush& s1 : st) CHECK(brush_valid(s1));
    CHECK(brush_bounds(st[3], mn, mx) && near(mn[0], 3.f) && near(mx[1], 2.f) && near(mn[1], 0.f));

    // not solids: too few faces, an open one, a flat one
    Brush open;
    const float n1[3] = {1, 0, 0}, n2[3] = {-1, 0, 0}, n3[3] = {0, 1, 0}, n4[3] = {0, -1, 0};
    add_face(open, n1, 1); add_face(open, n2, 1); add_face(open, n3, 1);
    CHECK(!brush_valid(open));
    add_face(open, n4, 1);  // still open along z
    CHECK(!brush_valid(open));
    Brush flat = box(1.f, 0.f, 1.f);
    CHECK(!brush_valid(flat));
    const float zero[3] = {0, 0, 0};
    CHECK(!add_face(open, zero, 1));
  }

  // ---- editing helpers
  {
    float mn[3], mx[3];
    const float lo[3] = {1, 0, -2}, hi[3] = {5, 3, 2};
    for (uint32_t k = 0; k < uint32_t(BrushShape::Count); ++k) {
      const auto bs = make_shape(BrushShape(k), lo, hi, 8, 4);
      CHECK(!bs.empty() && std::string(shape_name(BrushShape(k))) != "?");
      float a[3] = {1e9f, 1e9f, 1e9f}, z[3] = {-1e9f, -1e9f, -1e9f};
      for (const Brush& b : bs) {
        CHECK(brush_valid(b) && brush_bounds(b, mn, mx));
        for (int i = 0; i < 3; ++i) { a[i] = std::min(a[i], mn[i]); z[i] = std::max(z[i], mx[i]); }
      }
      // fits the box (the octagon's corners sit on the x axis, so z of an 8-sided shape reaches cos(22.5 deg) of the box at least)
      for (int i = 0; i < 3; ++i) CHECK(a[i] >= lo[i] - 1e-3f && z[i] <= hi[i] + 1e-3f);
      CHECK(near(a[0], 1) && near(z[0], 5) && near(a[1], 0) && near(z[1], 3, 1e-3));
    }
    CHECK(make_shape(BrushShape::Stairs, lo, hi, 8, 4).size() == 4);

    Brush b = box(1, 1, 1);
    CHECK(move_face(b, 0, 2.f));            // +x out to 3
    CHECK(brush_bounds(b, mn, mx) && near(mx[0], 3) && near(mn[0], -1));
    CHECK(!move_face(b, 0, -5.f));          // past the -x face: inside out
    CHECK(brush_bounds(b, mn, mx) && near(mx[0], 3));
    CHECK(!move_face(b, 9, 1.f) && !move_face(b, 0, NAN));
    // a cut corner that a face move would swallow
    Brush w = box(1, 1, 1);
    const float diag[3] = {1, 1, 0};
    add_face(w, diag, 1.2f);
    CHECK(brush_valid(w) && !face_polygon(w, 6).empty());
    CHECK(!move_face(w, 0, -0.9f));         // +x in to 0.1: the cut would vanish
    const float off[3] = {10, 0, 0};
    translate_brush(b, off);
    CHECK(brush_bounds(b, mn, mx) && near(mn[0], 9) && near(mx[0], 13));

    // ray hits: in through -x of a box at (5, 0, 0), out through +x
    Brush r = box(1, 1, 1);
    BrushRayHit h;
    const float o[3] = {0, 0, 0}, dx[3] = {1, 0, 0}, dy[3] = {0, 1, 0};
    CHECK(ray_brush(r, at(5, 0, 0), o, dx, &h) && near(h.t_enter, 4) && near(h.t_exit, 6) && h.face_enter == 1 && h.face_exit == 0);
    CHECK(!ray_brush(r, at(5, 0, 0), o, dy, &h));
    const float back[3] = {-1, 0, 0};
    CHECK(!ray_brush(r, at(5, 0, 0), o, back, &h));
    CHECK(ray_brush(r, at(0, 0, 0, 2, 2, 2), o, dx, &h) && h.t_enter == 0 && h.face_enter == ~0u && near(h.t_exit, 2));  // from inside, scaled

    // fit: the texture spans the face once
    Brush f = box(2, 1, 0.5f);
    const FaceUV fu = fit_face_uv(f, 2);  // +y: 4 x 1
    CHECK(near(fu.scale[0], 4) && near(fu.scale[1], 1));
    const float c0[3] = {-2, 1, 0.5f}, c1[3] = {2, 1, -0.5f};
    float t0[2], t1[2];
    face_texcoord(f.planes + 2 * 4, fu, c0, t0);
    face_texcoord(f.planes + 2 * 4, fu, c1, t1);
    CHECK(near(std::min(t0[0], t1[0]), 0) && near(std::max(t0[0], t1[0]), 1) && near(std::min(t0[1], t1[1]), 0) && near(std::max(t0[1], t1[1]), 1));
  }

  // ---- texture alignment
  {
    const float up[3] = {0, 1, 0}, p[3] = {2.f, 0.f, 3.f};
    float uv[2];
    face_texcoord(up, FaceUV{}, p, uv);
    CHECK(near(uv[0], 2) && near(uv[1], -3));
    FaceUV f;
    f.scale[0] = 2.f; f.scale[1] = 0.5f; f.shift[0] = 0.25f;
    face_texcoord(up, f, p, uv);
    CHECK(near(uv[0], 1.25) && near(uv[1], -6));
    f = FaceUV{};
    f.rotation = 90.f;
    face_texcoord(up, f, p, uv);
    CHECK(near(uv[0], 3) && near(uv[1], 2));
    // walls: v runs down, u runs to the right seen from outside
    const float px[3] = {1, 0, 0}, nx[3] = {-1, 0, 0}, q[3] = {0.f, 1.f, 2.f};
    face_texcoord(px, FaceUV{}, q, uv);
    CHECK(near(uv[0], -2) && near(uv[1], -1));
    face_texcoord(nx, FaceUV{}, q, uv);
    CHECK(near(uv[0], 2) && near(uv[1], -1));
    Brush b = box(1, 1, 1);
    set_face_uv(b, 2, f);
    CHECK(face_uv(b, 2).rotation == 90.f && face_uv(b, 0).scale[0] == 1.f);
  }

  // ---- CSG
  {
    // one box: all six faces
    Brush a = box(1, 1, 1);
    std::vector<CsgBrush> in{{&a, at(0, 0, 0), true}};
    CsgStats st;
    auto r = csg(in, &st);
    CHECK(r[0].size() == 6 && near(total(r), 24) && st.visible == 6);

    // two overlapping boxes: the surface of the union, coplanar tops shown once
    Brush b = box(1, 1, 1);
    in = {{&a, at(0, 0, 0), true}, {&b, at(1, 0, 0), true}};
    r = csg(in);
    CHECK(near(total(r), 2 * (3 * 2 + 2 * 2 + 3 * 2)));
    CHECK(near(area(r[0]) + area(r[1]), 32));

    // touching face to face: the shared faces disappear
    in = {{&a, at(0, 0, 0), true}, {&b, at(2, 0, 0), true}};
    r = csg(in);
    CHECK(near(total(r), 2 * 24 - 2 * 4));

    // the same box twice: shown once
    in = {{&a, at(0, 0, 0), true}, {&b, at(0, 0, 0), true}};
    r = csg(in);
    CHECK(near(total(r), 24) && r[0].empty() && r[1].size() == 6);

    // a room: a subtraction inside a bigger box shows its walls facing in
    Brush big = box(2, 2, 2), room = box(1, 1, 1, BrushOp::Subtract, 1);
    in = {{&big, at(0, 0, 0), true}, {&room, at(0, 0, 0), true}};
    r = csg(in);
    CHECK(near(area(r[0]), 96) && near(area(r[1]), 24) && r[1].size() == 6);
    for (const CsgPolygon& p : r[1]) {
      const Vec3d c = p.world[0];
      CHECK(p.normal[0] * c.x + p.normal[1] * c.y + p.normal[2] * c.z < 0);  // faces the centre
    }

    // a tunnel through it
    Brush tunnel = box(1, 1, 3, BrushOp::Subtract, 1);
    in = {{&big, at(0, 0, 0), true}, {&tunnel, at(0, 0, 0), true}};
    r = csg(in);
    CHECK(near(area(r[0]), 96 - 2 * 4) && near(area(r[1]), 4 * 2 * 4) && r[1].size() == 4);

    // order matters: a subtraction before the box carves nothing
    room.order = 0;
    big.order = 1;
    in = {{&room, at(0, 0, 0), true}, {&big, at(0, 0, 0), true}};
    r = csg(in);
    CHECK(r[0].empty() && near(area(r[1]), 96));

    // a subtraction in empty space leaves nothing
    in = {{&room, at(10, 0, 0), true}};
    r = csg(in);
    CHECK(r[0].empty());

    // a pit cut into the top of a slab: the top loses the opening, the pit's four walls (2 x 1 each) and its floor appear
    Brush slab = box(2, 1, 2), dent = box(1, 1, 1, BrushOp::Subtract, 1);
    in = {{&slab, at(0, 0, 0), true}, {&dent, at(0, 1, 0), true}};  // dent from y 0 to 2
    r = csg(in);
    CHECK(near(area(r[0]), 64 - 4) && near(area(r[1]), 4 * 2 + 4) && r[1].size() == 5);
    // a subtraction whose bottom lies on a box's top: nothing to cut, its bottom would face up over the top: the later brush shows it, once
    Brush lid = box(1, 1, 1, BrushOp::Subtract, 1);
    in = {{&slab, at(0, 0, 0), true}, {&lid, at(0, 2, 0), true}};
    r = csg(in);
    CHECK(near(total(r), 64) && near(area(r[1]), 4) && near(area(r[0]), 60));

    // only the wanted brushes are built, the others still take part
    in = {{&a, at(0, 0, 0), false}, {&b, at(1, 0, 0), true}};
    r = csg(in, &st);
    CHECK(r[0].empty() && st.built == 1 && near(area(r[1]), 20));  // b: the four sides over x 0..2 and its +x face

    // scaled: the transform is applied
    in = {{&a, at(0, 0, 0, 2, 1, 1), true}};
    r = csg(in);
    CHECK(near(total(r), 2 * (4 * 2 + 2 * 2 + 4 * 2)));
    // mirrored: still a closed, outward-facing solid
    in = {{&a, at(0, 0, 0, -1, 1, 1), true}};
    r = csg(in);
    CHECK(near(total(r), 24));

    // the mesh of a brush: local space, outward normals, counter-clockwise, one submesh per material
    Brush m = box(1, 1, 1);
    m.materials[0] = 3;
    in = {{&m, at(5, 0, 0), true}};
    r = csg(in);
    Mat4 inv;
    CHECK(invert(at(5, 0, 0), &inv));
    MeshData md = brush_mesh(m, r[0], inv, 4, 0);
    CHECK(md.submeshes.size() == 2 && md.indices.size() == 6 * 6 && md.vertices.size() == 24);
    CHECK(md.submeshes[0].material == 0 && md.submeshes[1].material == 3 && md.submeshes[1].index_count == 6);
    for (size_t t = 0; t < md.indices.size(); t += 3) {
      const Vertex &v0 = md.vertices[md.indices[t]], &v1 = md.vertices[md.indices[t + 1]], &v2 = md.vertices[md.indices[t + 2]];
      const float e1[3] = {v1.pos[0] - v0.pos[0], v1.pos[1] - v0.pos[1], v1.pos[2] - v0.pos[2]}, e2[3] = {v2.pos[0] - v0.pos[0], v2.pos[1] - v0.pos[1], v2.pos[2] - v0.pos[2]};
      const float c[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      CHECK(c[0] * v0.normal[0] + c[1] * v0.normal[1] + c[2] * v0.normal[2] > 0);
      CHECK(std::fabs(v0.pos[0]) <= 1.0001f && std::fabs(v0.pos[1]) <= 1.0001f);  // local
    }
    // a material past the end falls back to the default
    md = brush_mesh(m, r[0], inv, 2, 1);
    CHECK(md.submeshes.size() == 1 && md.submeshes[0].material == 1);
  }

  // ---- the system
  {
    World world;
    SceneSchema schema;
    const BrushComponents bc = register_brush_components(world, schema);
    CHECK(schema.find("Brush") == bc.brush);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});  // an imported material, index 0
    PhysicsWorld pw;
    const float origin[3] = {0, 0, 0};
    const Entity floor = spawn_brushes(world, {box(4, 0.5f, 4)}, origin, "floor")[0];
    const float pit_at[3] = {0, 0.5f, 0};
    Brush pit = box(1, 0.25f, 1, BrushOp::Subtract, 1);
    pit.collide = 1;
    const Entity hole = spawn_brushes(world, {pit}, pit_at, "pit")[0];
    const float far_at[3] = {20, 0, 0};
    const Entity lone = spawn_brushes(world, {box(1, 1, 1)}, far_at)[0];
    BrushSystem sys;
    CHECK(!sys.update(world, assets, &pw));  // no world matrices yet
    propagate_transforms(world);
    const size_t meshes0 = assets.meshes.size(), materials0 = assets.materials.size(), textures0 = assets.textures.size();
    CHECK(sys.update(world, assets, &pw));
    CHECK(sys.stats().brushes == 3 && sys.stats().rebuilt == 3 && sys.stats().surfaces == 3);
    CHECK(assets.materials.size() == materials0 + 1 && assets.textures.size() == textures0 + 1 && assets.meshes.size() == meshes0 + 3);
    CHECK(sys.default_material() == materials0);
    size_t surfaces = 0;
    world.each<BrushSurface>([&](Entity s, BrushSurface& bs) {
      ++surfaces;
      const Parent* p = world.get<Parent>(s);
      CHECK(p && p->entity == bs.brush);
      const MeshRenderer* mr = world.get<MeshRenderer>(s);
      CHECK(mr && mr->mesh < assets.meshes.size() && !assets.meshes[mr->mesh].submeshes.empty());
    });
    CHECK(surfaces == 3);
    CHECK(!sys.update(world, assets, &pw));  // nothing changed
    // colliders: a ray down the middle lands on the floor of the pit, one at the side on the top
    CHECK(world.has<Collider>(floor) && world.has<Collider>(hole) && pw.mesh_count() == 3);
    propagate_transforms(world);
    RayHit h;
    const float down[3] = {0, -1, 0}, mid[3] = {0, 10, 0}, side[3] = {3, 10, 0};
    CHECK(pw.raycast(world, mid, down, 20.f, &h) && near(h.point[1], 0.25f, 1e-3));
    CHECK(pw.raycast(world, side, down, 20.f, &h) && near(h.point[1], 0.5f, 1e-3));

    // moving the pit rebuilds the floor with it, not the lone box; mesh slots are reused
    const size_t meshes1 = assets.meshes.size();
    const uint32_t rev = assets.meshes[world.get<MeshRenderer>([&] { Entity s; world.each<BrushSurface>([&](Entity e, BrushSurface& bs) { if (bs.brush == floor) s = e; }); return s; }())->mesh].revision;
    world.get<Transform>(hole)->position[0] = 2.f;
    propagate_transforms(world);
    CHECK(sys.update(world, assets, &pw));
    CHECK(sys.stats().rebuilt == 2 && assets.meshes.size() == meshes1 && pw.mesh_count() == 3);
    uint32_t rev2 = 0;
    world.each<BrushSurface>([&](Entity s, BrushSurface& bs) { if (bs.brush == floor) rev2 = assets.meshes[world.get<MeshRenderer>(s)->mesh].revision; });
    CHECK(rev2 == rev + 1);
    propagate_transforms(world);
    CHECK(pw.raycast(world, mid, down, 20.f, &h) && near(h.point[1], 0.5f, 1e-3));  // solid again where the pit was
    const float new_mid[3] = {2, 10, 0};
    CHECK(pw.raycast(world, new_mid, down, 20.f, &h) && near(h.point[1], 0.25f, 1e-3));

    // a collider set up by hand keeps its layer
    world.get<Collider>(floor)->layer = 4;
    world.get<Brush>(floor)->materials[0] = 0;  // an edit: the +x face takes the imported material
    CHECK(sys.update(world, assets, &pw));
    CHECK(world.get<Collider>(floor)->layer == 4);
    bool has_imported = false;
    world.each<BrushSurface>([&](Entity s, BrushSurface& bs) {
      if (bs.brush != floor) return;
      for (const SubMesh& sm : assets.meshes[world.get<MeshRenderer>(s)->mesh].submeshes) has_imported |= sm.material == 0;
    });
    CHECK(has_imported);

    // collide off: the collider goes
    world.get<Brush>(lone)->collide = 0;
    CHECK(sys.update(world, assets, &pw));
    CHECK(!world.has<Collider>(lone) && pw.mesh_count() == 2 && sys.stats().colliders == 2);

    // removing the pit: its surface and collider go, the floor closes
    world.destroy(hole);
    CHECK(sys.update(world, assets, &pw));
    surfaces = 0;
    world.each<BrushSurface>([&](Entity, BrushSurface&) { ++surfaces; });
    CHECK(surfaces == 2 && pw.mesh_count() == 1 && sys.stats().brushes == 2);
    propagate_transforms(world);
    CHECK(pw.raycast(world, new_mid, down, 20.f, &h) && near(h.point[1], 0.5f, 1e-3));

    // a brush fully inside another: no surface mesh
    const float inner_at[3] = {0, 0, 0};
    const Entity inner = spawn_brushes(world, {box(0.2f, 0.2f, 0.2f, BrushOp::Add, 0)}, inner_at)[0];
    propagate_transforms(world);
    CHECK(sys.update(world, assets, &pw));
    world.each<BrushSurface>([&](Entity s, BrushSurface& bs) { if (bs.brush == inner) CHECK(world.get<MeshRenderer>(s)->mesh == kNoAsset); });
    CHECK(!world.has<Collider>(inner));

    // detach: generated assets and surfaces go; the next update brings them back
    sys.detach(world, assets);
    CHECK(assets.meshes.size() == meshes0 && assets.materials.size() == materials0 && assets.textures.size() == textures0);
    surfaces = 0;
    world.each<BrushSurface>([&](Entity, BrushSurface&) { ++surfaces; });
    CHECK(surfaces == 0);
    CHECK(sys.update(world, assets, &pw));
    surfaces = 0;
    world.each<BrushSurface>([&](Entity, BrushSurface&) { ++surfaces; });
    CHECK(surfaces == 3 && assets.materials.size() == materials0 + 1);
  }
  // ---- vertex editing, extrude, clip (stage 2)
  {
    float mn[3], mx[3];
    Brush b = box(1, 1, 1);
    b.materials[2] = 7;   // +y (top)
    const std::vector<Vec3d> v = brush_vertices(b);
    CHECK(v.size() == 8);
    CHECK(brush_edges(b, v).size() == 12);
    CHECK(face_vertices(b, 2, v).size() == 4);
    // rebuilding a box from its corners gives the same box, faces in the same order
    Brush r;
    CHECK(brush_from_points(v, b, &r) && r.face_count == 6 && r.materials[2] == 7);
    for (uint32_t f = 0; f < 6; ++f) CHECK(near(r.planes[f * 4], b.planes[f * 4]) && near(r.planes[f * 4 + 1], b.planes[f * 4 + 1]) && near(r.planes[f * 4 + 3], b.planes[f * 4 + 3]));
    // too few / flat points
    const std::vector<Vec3d> flat = {{0, 0, 0}, {1, 0, 0}, {0, 0, 1}, {1, 0, 1}};
    CHECK(!brush_from_points(flat, b, &r));
    // one top corner up by 1: the top splits into two triangles, the box gets taller there
    int top = -1;
    for (uint32_t i = 0; i < v.size(); ++i)
      if (v[i].x > 0.5 && v[i].y > 0.5 && v[i].z > 0.5) top = int(i);
    CHECK(top >= 0);
    Brush m = b;
    const float up[3] = {0, 1, 0};
    CHECK(move_vertices(m, {uint32_t(top)}, up));
    CHECK(m.face_count == 7 && brush_bounds(m, mn, mx) && near(mx[1], 2) && near(mn[1], -1));
    CHECK(brush_vertices(m).size() == 8);
    // the new top faces keep the top's material; the sides theirs
    uint32_t tops = 0;
    for (uint32_t f = 0; f < m.face_count; ++f) tops += m.planes[f * 4 + 1] > 0.3f && m.materials[f] == 7 ? 1u : 0u;
    CHECK(tops == 2);
    // moving a top corner down into the box makes it concave: refused, unchanged
    Brush c = b;
    const float in[3] = {-0.5f, -1.5f, -0.5f};
    CHECK(!move_vertices(c, {uint32_t(top)}, in) && c.face_count == 6);
    CHECK(!move_vertices(c, {99}, up));
    // an edge (two top corners at +x) up: a ramp-topped box
    std::vector<uint32_t> edge;
    for (uint32_t i = 0; i < v.size(); ++i)
      if (v[i].x > 0.5 && v[i].y > 0.5) edge.push_back(i);
    CHECK(edge.size() == 2);
    Brush e = b;
    CHECK(move_vertices(e, edge, up) && e.face_count == 6 && brush_bounds(e, mn, mx) && near(mx[1], 2));
    // the whole top face (all four corners) up: same as move_face
    Brush t = b;
    CHECK(move_vertices(t, face_vertices(b, 2, v), up) && t.face_count == 6 && brush_bounds(t, mn, mx) && near(mx[1], 2) && near(mn[1], -1));

    // extrude the +x face by 2: a 2 x 2 x 2 box from x 1 to 3, cap and base with the face's material
    Brush b2 = box(1, 1, 1);
    b2.materials[0] = 3;
    Brush x;
    CHECK(extrude_face(b2, 0, 2.f, &x) && x.face_count == 6 && brush_bounds(x, mn, mx));
    CHECK(near(mn[0], 1) && near(mx[0], 3) && near(mn[1], -1) && near(mx[1], 1));
    uint32_t caps = 0;
    for (uint32_t f = 0; f < x.face_count; ++f) caps += std::fabs(x.planes[f * 4]) > 0.99f && x.materials[f] == 3 ? 1u : 0u;
    CHECK(caps == 2);
    CHECK(!extrude_face(b2, 0, 0.f, &x) && !extrude_face(b2, 40, 1.f, &x));
    // extruding a cylinder's top: a prism with as many sides
    Brush cyl = make_cylinder(1.f, 1.f, 8);
    CHECK(extrude_face(cyl, 0, 1.f, &x) && x.face_count == 10 && brush_bounds(x, mn, mx) && near(mn[1], 1) && near(mx[1], 2));

    // clip the box by x = 0.25: back from -1 to 0.25, front from 0.25 to 1
    Brush bk, fr;
    const float nx[3] = {1, 0, 0};
    CHECK(clip_brush(b2, nx, 0.25f, &bk, &fr) == 3);
    CHECK(brush_bounds(bk, mn, mx) && near(mn[0], -1) && near(mx[0], 0.25f) && bk.face_count == 6);
    CHECK(brush_bounds(fr, mn, mx) && near(mn[0], 0.25f) && near(mx[0], 1) && fr.face_count == 6);
    // the new face of the back part faces +x and copies the +x face's material
    CHECK(bk.planes[(bk.face_count - 1) * 4] > 0.99f && bk.materials[bk.face_count - 1] == 3);
    // a diagonal cut of the box gives two prisms with 5 faces each
    const float nd[3] = {1, 1, 0};
    CHECK(clip_brush(b2, nd, 0.f, &bk, &fr) == 3 && bk.face_count == 5 && fr.face_count == 5);
    // a plane that misses: everything on one side
    CHECK(clip_brush(b2, nx, 5.f, &bk, &fr) == 1 && bk.face_count == 6);
    CHECK(clip_brush(b2, nx, -5.f, &bk, &fr) == 2);
    // a plane on a face: the whole brush behind it, no duplicate face
    CHECK(clip_brush(b2, nx, 1.f, &bk, &fr) == 1 && bk.face_count == 6);
    // compact drops a plane that does not touch the solid
    Brush cc = box(1, 1, 1);
    const float far[3] = {0, 1, 0};
    add_face(cc, far, 5.f);
    CHECK(cc.face_count == 7);
    compact_brush(cc);
    CHECK(cc.face_count == 6 && brush_valid(cc));
  }
  std::printf("brush OK\n");
  return 0;
}
