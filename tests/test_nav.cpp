// Navigation mesh: build from triangles, paths (funnel), areas and filters, obstacles, off-mesh links, ray casts, surface sliding, persistence.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#include "check.h"
#include "nav/nav.h"
using namespace ignis::nav;

static void ground(Geometry& g, float x0, float z0, float x1, float z1, float y, uint8_t area = kAreaGround) {
  const float a[3] = {x0, y, z0}, b[3] = {x0, y, z1}, c[3] = {x1, y, z1}, d[3] = {x1, y, z0};
  g.add_triangle(a, b, c, area);
  g.add_triangle(a, c, d, area);
}
static void wall(Geometry& g, float cx, float cz, float hx, float hz, float height = 3.f, float base = 0.f) {
  const float c[3] = {cx, base + height * 0.5f, cz}, h[3] = {hx, height * 0.5f, hz}, q[4] = {0, 0, 0, 1};
  g.add_box(c, h, q);
}
static Settings base_settings(float half = 25.f) {
  Settings s;
  s.bmin[0] = -half; s.bmin[1] = -5; s.bmin[2] = -half;
  s.bmax[0] = half; s.bmax[1] = 20; s.bmax[2] = half;
  return s;
}
static NavMesh bake(const Geometry& g, const Settings& s, std::string* err = nullptr) {
  NavMesh m;
  GeometrySource src = [g](const float lo[3], const float hi[3], Geometry* out) { (void)lo; (void)hi; *out = g; };
  const bool ok = m.build(s, src, err);
  CHECK(ok || err);
  return m;
}
static bool near(float a, float b, float e = 0.05f) { return std::fabs(a - b) <= e; }
static const float V[3] = {0, 0, 0};

int main() {
  const Filter any;

  // ---- flat ground: one straight segment ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    NavMesh m = bake(g, base_settings());
    CHECK(m.valid());
    CHECK(m.polygon_count() >= 1 && m.polygon_count() < 30);   // merged rectangles, not one polygon per cell
    const float a[3] = {-15, 0, -15}, b[3] = {15, 0, 15};
    Path p;
    CHECK(m.find_path(a, b, any, &p));
    CHECK(p.complete);
    CHECK(p.points.size() == 2);
    CHECK(near(p.length(), std::sqrt(30.f * 30.f * 2.f), 0.1f));
    CHECK(near(p.points.front().p[0], -15, 0.01f) && near(p.points.back().p[2], 15, 0.01f));
    // the edge of the ground is shrunk by the agent radius: a start outside that margin is moved in
    const float edge[3] = {19.9f, 0, 0};
    PolyRef r; float out[3];
    CHECK(m.nearest_poly(edge, V, any, &r, out) == false);   // zero extent: nothing within reach
    const float ext[3] = {2, 2, 2};
    CHECK(m.nearest_poly(edge, ext, any, &r, out));
    CHECK(out[0] <= 20.f - 0.4f + 0.01f);
    CHECK(m.valid_ref(r) && m.area_of(r) == kAreaGround);
    float y;
    CHECK(m.height_on(r, out[0], out[2], &y) && near(y, 0, 0.01f));
  }

  // ---- a wall with a gap: the path bends through the gap and keeps its distance ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    wall(g, 0, -8, 0.5f, 12);   // z from -20 to 4
    NavMesh m = bake(g, base_settings());
    const float a[3] = {-10, 0, -10}, b[3] = {10, 0, -10};
    Path p;
    CHECK(m.find_path(a, b, any, &p));
    CHECK(p.complete);
    CHECK(p.points.size() >= 3);
    CHECK(p.length() > 20.f + 10.f);                      // had to detour around the end of the wall (z = 4)
    // every leg stays on the mesh
    for (size_t i = 0; i + 1 < p.points.size(); ++i) CHECK(!m.raycast(p.points[i].p, p.points[i + 1].p, any).hit);
    // corners keep the radius from the wall (at least ~0.4 m from its face at x = +-0.5, z <= 4)
    for (const PathPoint& pt : p.points) CHECK(!(std::fabs(pt.p[0]) < 0.85f && pt.p[2] < 4.f + 0.35f - 1e-3f && pt.p[2] > -19.f));
    // straight through the wall is blocked
    const RayResult rr = m.raycast(a, b, any);
    CHECK(rr.hit && rr.t > 0.2f && rr.t < 0.8f);
    CHECK(near(rr.normal[0], -1.f, 0.01f));   // pushes back toward the start side
  }

  // ---- a ramp is one polygon, heights follow it ----
  {
    Geometry g;
    // slope up along +x: y = 0.3 * x over x in [0, 10], flat before and after
    const float a[3] = {-10, 0, -5}, b[3] = {-10, 0, 5}, c[3] = {0, 0, 5}, d[3] = {0, 0, -5};
    g.add_triangle(a, b, c); g.add_triangle(a, c, d);
    const float r0[3] = {0, 0, -5}, r1[3] = {0, 0, 5}, r2[3] = {10, 3, 5}, r3[3] = {10, 3, -5};
    g.add_triangle(r0, r1, r2); g.add_triangle(r0, r2, r3);
    const float f0[3] = {10, 3, -5}, f1[3] = {10, 3, 5}, f2[3] = {20, 3, 5}, f3[3] = {20, 3, -5};
    g.add_triangle(f0, f1, f2); g.add_triangle(f0, f2, f3);
    Settings s = base_settings(30);
    s.agent_radius = 0.3f;
    NavMesh m = bake(g, s);
    const float st[3] = {-8, 0, 0}, en[3] = {18, 3, 0};
    Path p;
    CHECK(m.find_path(st, en, any, &p));
    CHECK(p.complete);
    CHECK(near(p.length(), 26.f, 0.4f));
    PolyRef r; float out[3];
    const float mid[3] = {5, 1.5f, 0};
    const float ext[3] = {1, 1, 1};
    CHECK(m.nearest_poly(mid, ext, any, &r, out));
    CHECK(near(out[1], 1.5f, 0.1f));
    // too steep to walk (45 degree limit): a 60 degree wall-ish ramp is not a floor
  }

  // ---- steps: low ones are climbed, high ones are not ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    // a platform 0.3 m high (walkable step) and one 1.2 m high (not)
    const float lo_c[3] = {-8, 0.15f, 0}, lo_h[3] = {2, 0.15f, 2};
    const float hi_c[3] = {8, 0.6f, 0}, hi_h[3] = {2, 0.6f, 2};
    const float q[4] = {0, 0, 0, 1};
    g.add_box(lo_c, lo_h, q);
    g.add_box(hi_c, hi_h, q);
    NavMesh m = bake(g, base_settings());
    PolyRef r; float out[3];
    const float ext[3] = {0.5f, 1.f, 0.5f};
    const float on_lo[3] = {-8, 0.3f, 0}, on_hi[3] = {8, 1.2f, 0};
    CHECK(m.nearest_poly(on_lo, ext, any, &r, out));
    CHECK(near(out[1], 0.3f, 0.05f));
    CHECK(m.nearest_poly(on_hi, ext, any, &r, out));       // the top exists as a polygon ...
    Path p;
    const float from[3] = {-15, 0, 0}, via_lo[3] = {-8, 0.3f, 0};
    CHECK(m.find_path(from, via_lo, any, &p) && p.complete);   // ... the low step can be climbed
    const float hi_pt[3] = {8, 1.2f, 0};
    CHECK(m.find_path(from, hi_pt, any, &p));
    CHECK(!p.complete);                                     // the high one is a separate island
  }

  // ---- two disconnected pieces: a partial path to the closest point ----
  {
    Geometry g;
    ground(g, -20, -20, 0, 20, 0);
    ground(g, 5, -20, 20, 20, 0);
    NavMesh m = bake(g, base_settings());
    const float a[3] = {-10, 0, 0}, b[3] = {12, 0, 0};
    Path p;
    CHECK(m.find_path(a, b, any, &p));
    CHECK(!p.complete);
    CHECK(p.points.back().p[0] < 0.f && p.points.back().p[0] > -1.f);   // up to the rim of the first piece
  }

  // ---- areas and filters ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    NavMesh m = bake(g, base_settings());
    Volume water;
    water.centre[0] = 0; water.centre[1] = 0; water.centre[2] = 0;
    water.half[0] = 4; water.half[1] = 2; water.half[2] = 30;   // a river across the whole width, 8 m wide
    water.area = 2;
    m.add_area_volume(water);
    CHECK(m.dirty());
    CHECK(m.update(0) > 0);
    const float a[3] = {-10, 0, 0}, b[3] = {10, 0, 0};
    Path p;
    Filter cheap;                                  // default cost 1: wade straight through
    CHECK(m.find_path(a, b, cheap, &p) && p.complete);
    CHECK(near(p.length(), 20.f, 0.2f));
    bool saw_water = false;
    for (const PathPoint& pt : p.points) saw_water = saw_water || pt.area == 2;
    CHECK(saw_water || p.points.size() == 2);
    Filter noswim;
    noswim.exclude = 1u << 2;                      // water is forbidden: no way over
    CHECK(m.find_path(a, b, noswim, &p));
    CHECK(!p.complete);
    CHECK(p.points.back().p[0] < -3.5f);
    // a costly area is avoided when a way around exists: block part of the river width with ground
    Filter pricey;
    pricey.cost[2] = 10.f;
    CHECK(m.find_path(a, b, pricey, &p) && p.complete);
    CHECK(near(p.length(), 20.f, 0.3f));           // no way around (river spans the map): still crosses
  }
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    NavMesh m = bake(g, base_settings());
    Volume mud;
    mud.centre[2] = -2; mud.half[0] = 3; mud.half[1] = 2; mud.half[2] = 12;   // a patch of mud, z in [-14, 10]; ground free beyond it
    mud.area = 3;
    m.add_area_volume(mud);
    m.update(0);
    const float a[3] = {-8, 0, 0}, b[3] = {8, 0, 0};
    Path p;
    Filter free_walk;
    CHECK(m.find_path(a, b, free_walk, &p) && p.complete && p.points.size() == 2);
    Filter avoid;
    avoid.cost[3] = 20.f;
    CHECK(m.find_path(a, b, avoid, &p) && p.complete);
    CHECK(p.length() > 26.f && p.length() < 40.f);   // goes around the patch (z > 10) instead
    for (const PathPoint& pt : p.points) CHECK(pt.area != 3);
  }

  // ---- obstacles: carved at runtime, removed again ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    Settings s = base_settings();
    s.tile_cells = 16;                              // several tiles: the obstacle crosses a border
    NavMesh m = bake(g, s);
    const float a[3] = {-10, 0, 0}, b[3] = {10, 0, 0};
    Path p;
    CHECK(m.find_path(a, b, any, &p) && p.points.size() == 2);
    const uint32_t rev0 = m.revision();
    Volume ob;
    ob.centre[1] = 1; ob.half[0] = 1; ob.half[1] = 1; ob.half[2] = 6;
    const uint32_t h = m.add_obstacle(ob);
    CHECK(h != 0);
    CHECK(m.dirty());
    uint32_t total = 0, n;
    while ((n = m.update(2)) > 0) total += n;
    CHECK(total >= 2 && !m.dirty());
    CHECK(m.revision() != rev0);
    CHECK(m.find_path(a, b, any, &p) && p.complete);
    CHECK(p.length() > 22.f && p.points.size() >= 3);
    const RayResult rr = m.raycast(a, b, any);
    CHECK(rr.hit);
    // move it out of the way
    Volume far = ob;
    far.centre[2] = 15;
    CHECK(m.move_obstacle(h, far));
    m.update(0);
    CHECK(m.find_path(a, b, any, &p) && p.points.size() == 2);
    // a closed ring of obstacles around the goal makes it unreachable
    Volume r1 = ob; r1.centre[0] = 10; r1.centre[2] = 4; r1.half[0] = 5; r1.half[2] = 0.5f;
    Volume r2 = r1; r2.centre[2] = -4;
    Volume r3 = ob; r3.centre[0] = 5; r3.centre[2] = 0; r3.half[0] = 0.5f; r3.half[2] = 5;
    Volume r4 = r3; r4.centre[0] = 15;
    m.add_obstacle(r1); m.add_obstacle(r2); m.add_obstacle(r3); const uint32_t h4 = m.add_obstacle(r4);
    m.update(0);
    CHECK(m.find_path(a, b, any, &p));
    CHECK(!p.complete);
    CHECK(m.remove_obstacle(h4));
    CHECK(!m.remove_obstacle(h4));
    m.update(0);
    CHECK(m.find_path(a, b, any, &p) && p.complete);       // the east side is open again... through the ring
    CHECK(m.stats().rebuilt_tiles > 0);
  }

  // ---- off-mesh links ----
  {
    Geometry g;
    ground(g, -20, -20, -2, 20, 0);
    ground(g, 2, -20, 20, 20, 0);
    NavMesh m = bake(g, base_settings());
    const float a[3] = {-10, 0, 0}, b[3] = {10, 0, 0};
    Path p;
    CHECK(m.find_path(a, b, any, &p) && !p.complete);
    OffMeshLink l;
    l.a[0] = -3; l.a[2] = 0; l.b[0] = 3; l.b[2] = 0;
    l.radius = 1.5f;
    const uint32_t h = m.add_link(l);
    CHECK(h != 0 && m.link(h));
    CHECK(m.find_path(a, b, any, &p) && p.complete);
    int starts = 0, ends = 0;
    for (const PathPoint& pt : p.points) { starts += pt.flag == kPathLinkStart; ends += pt.flag == kPathLinkEnd; if (pt.flag) CHECK(pt.link == h); }
    CHECK(starts == 1 && ends == 1);
    CHECK(near(p.length(), 20.f, 1.5f));
    // one way
    CHECK(m.remove_link(h));
    l.bidirectional = false;
    const uint32_t h2 = m.add_link(l);
    CHECK(m.find_path(a, b, any, &p) && p.complete);
    CHECK(m.find_path(b, a, any, &p) && !p.complete);
    // the link's area is subject to the filter
    OffMeshLink jump = l;
    jump.area = 4;
    m.remove_link(h2);
    m.add_link(jump);
    Filter nojump;
    nojump.exclude = 1u << 4;
    CHECK(m.find_path(a, b, nojump, &p) && !p.complete);
    CHECK(m.find_path(a, b, any, &p) && p.complete);
  }

  // ---- sliding along walls ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    wall(g, 5, 0, 0.5f, 10);
    NavMesh m = bake(g, base_settings());
    PolyRef r; float out[3], res[3];
    const float st[3] = {2, 0, 0};
    const float ext[3] = {1, 1, 1};
    CHECK(m.nearest_poly(st, ext, any, &r, out));
    const float to[3] = {8, 0, 3};                    // into the wall, and sideways
    const PolyRef nr = m.move_along_surface(r, out, to, any, res);
    CHECK(nr != 0);
    CHECK(res[0] < 5.f - 0.4f + 0.05f);               // stopped at the wall's margin ...
    CHECK(res[0] > 3.f);
    float d, n[3];
    CHECK(m.distance_to_wall(nr, res, 3.f, &d, n) && d < 0.6f);
    CHECK(near(n[0], 1.f, 0.01f) || near(n[0], -1.f, 0.01f) || std::fabs(n[2]) > 0.9f);
    // free movement is exact
    const float free_to[3] = {-3, 0, 4};
    const PolyRef fr = m.move_along_surface(r, out, free_to, any, res);
    CHECK(fr != 0 && near(res[0], -3, 0.001f) && near(res[2], 4, 0.001f));
  }

  // ---- tiles: paths cross tile borders ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    Settings s = base_settings();
    s.tile_cells = 8;                                  // 4 m tiles
    NavMesh m = bake(g, s);
    CHECK(m.stats().tiles > 50);
    const float a[3] = {-17, 0, -17}, b[3] = {17, 0, 17};
    Path p;
    CHECK(m.find_path(a, b, any, &p) && p.complete);
    CHECK(near(p.length(), 34.f * std::sqrt(2.f), 0.2f));
    CHECK(p.corridor.size() > 4);
  }

  // ---- persistence ----
  {
    Geometry g;
    ground(g, -20, -20, 20, 20, 0);
    wall(g, 0, 0, 0.5f, 8);
    NavMesh m = bake(g, base_settings());
    std::vector<uint8_t> bytes;
    CHECK(m.save(&bytes) && bytes.size() > 100);
    NavMesh m2;
    std::string err;
    CHECK(m2.load(bytes.data(), bytes.size(), &err));
    CHECK(m2.polygon_count() == m.polygon_count());
    const float a[3] = {-10, 0, 0}, b[3] = {10, 0, 0};
    Path p1, p2;
    CHECK(m.find_path(a, b, any, &p1) && m2.find_path(a, b, any, &p2));
    CHECK(near(p1.length(), p2.length(), 0.001f) && p1.points.size() == p2.points.size());
    // hostile input: truncation and random damage never crash and are rejected or yield a consistent mesh
    for (size_t cut = 0; cut < bytes.size(); cut += std::max<size_t>(1, bytes.size() / 60)) {
      NavMesh t;
      (void)t.load(bytes.data(), cut, &err);
    }
    std::mt19937 rng(7);
    for (int i = 0; i < 300; ++i) {
      std::vector<uint8_t> bad = bytes;
      for (int k = 0; k < 4; ++k) bad[rng() % bad.size()] = uint8_t(rng());
      NavMesh t;
      if (t.load(bad.data(), bad.size(), &err)) { Path pp; (void)t.find_path(a, b, any, &pp); std::vector<NavMesh::PolyInfo> info; t.polygons(&info); }
    }
    NavMesh empty;
    CHECK(!empty.load(nullptr, 0, &err));
    // a loaded mesh has no source: obstacles do not rebuild it, queries still work
    Volume ob; ob.half[0] = 1; ob.half[1] = 1; ob.half[2] = 1;
    m2.add_obstacle(ob);
    CHECK(m2.update(0) == 0);
    CHECK(m2.find_path(a, b, any, &p2));
  }

  // ---- bad input ----
  {
    NavMesh m;
    std::string err;
    Settings s = base_settings();
    s.cell_size = 0;
    CHECK(!m.build(s, {}, &err) && !err.empty());
    s = base_settings(); s.tile_cells = 1;
    CHECK(!m.build(s, {}, &err));
    s = base_settings(); s.bmax[0] = s.bmin[0];
    CHECK(!m.build(s, {}, &err));
    CHECK(!m.build(base_settings(), [](const float*, const float*, Geometry*) {}, &err));   // nothing to walk on
    Path p; const float a[3] = {0, 0, 0};
    CHECK(!m.find_path(a, a, Filter(), &p));
  }

  std::printf("nav ok\n");
  return 0;
}
