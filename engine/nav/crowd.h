// Agents that walk the navmesh: path following, arrival, off-mesh link traversal and reciprocal collision avoidance (ORCA) between agents.
//
// The crowd owns no geometry: it reads a NavMesh (set_mesh), plans paths with NavMesh::find_path, slides agents along the mesh surface each step, and
// re-plans when the mesh changes (obstacles, rebuilt tiles) or an agent is pushed far off its path. Positions are world space; y follows the surface.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "nav/nav.h"

namespace ignis::nav {

struct AgentParams {
  float radius = 0.4f;           // for avoidance (the mesh itself was eroded by the baked agent radius)
  float height = 1.8f;
  float max_speed = 3.5f;        // m/s
  float max_accel = 12.f;        // m/s^2
  float stopping_distance = 0.1f;   // arrival: closer than this to the goal = arrived
  float slow_radius = 1.2f;      // starts slowing down this far from the goal
  float neighbor_dist = 4.f;     // other agents farther than this are ignored
  uint32_t max_neighbors = 8;
  float time_horizon = 2.f;      // seconds of look-ahead for avoidance
  bool avoid = true;             // false: the agent ignores others (but they still avoid it)
  float priority = 1.f;          // higher = others give way to it (shares the avoidance effort by weight)
  Filter filter;                 // areas it may use, with costs
};

enum class AgentState : uint32_t { Idle = 0, Moving = 1, Arrived = 2, NoPath = 3, OffMesh = 4, Lost = 5 };
// Lost: not on the mesh (no polygon within reach); it keeps trying to find one each update.

struct AgentInfo {
  float position[3] = {0, 0, 0};
  float velocity[3] = {0, 0, 0};
  float destination[3] = {0, 0, 0};
  AgentState state = AgentState::Idle;
  bool partial = false;          // the path ends short of the destination (unreachable): Arrived then means "as close as it gets"
  float remaining = 0;           // metres of path left (0 when idle)
  float next_corner[3] = {0, 0, 0};
  PolyRef poly = 0;
};

class Crowd {
 public:
  void set_mesh(const NavMesh* mesh) { mesh_ = mesh; }
  const NavMesh* mesh() const { return mesh_; }

  // Handles are non-zero and never reused. The agent starts Idle (Lost if the position is nowhere near the mesh).
  uint32_t add_agent(const float pos[3], const AgentParams& params);
  bool remove_agent(uint32_t id);
  bool warp(uint32_t id, const float pos[3]);                        // teleport (clears the path and the velocity)
  bool set_destination(uint32_t id, const float dest[3]);            // plans on the next update; a goal that moved less than 0.25 m keeps the path
  bool stop(uint32_t id);
  AgentParams* params(uint32_t id);
  const AgentInfo* info(uint32_t id) const;
  size_t size() const { return agents_.size(); }
  std::vector<uint32_t> ids() const;

  uint32_t max_plans_per_update = 24;   // path searches per update(); the rest wait their turn
  // Advances every agent by dt seconds.
  void update(float dt);

 private:
  struct Agent {
    uint32_t id = 0;
    AgentParams p;
    AgentInfo info;
    std::vector<PathPoint> path;
    size_t corner = 1;
    bool want_plan = false;
    bool has_dest = false;
    uint32_t plan_revision = 0;
    float plan_timer = 0;
    float link_t = 0, link_len = 0;
    float link_from[3] = {}, link_to[3] = {};
    PolyRef link_poly = 0;
    float vel[2] = {0, 0};
  };
  const NavMesh* mesh_ = nullptr;
  std::unordered_map<uint32_t, Agent> agents_;
  std::vector<uint32_t> order_;   // update order = insertion order (deterministic)
  uint32_t next_ = 1;

  void resolve_poly(Agent& a) const;
  bool plan(Agent& a) const;
};

// Reciprocal velocity obstacles in 2D (van den Berg et al.): the velocity nearest to `pref` that is outside every neighbour's forbidden cone.
struct OrcaNeighbor { float pos[2]; float vel[2]; float radius; float share; };   // share: the fraction of the avoidance this agent takes (0.5 = fair, 1 = the other is static)
void orca_velocity(const float pos[2], const float vel[2], float radius, const float pref[2], float max_speed, const OrcaNeighbor* neighbors, size_t count,
                   float time_horizon, float dt, float out[2]);

}  // namespace ignis::nav
