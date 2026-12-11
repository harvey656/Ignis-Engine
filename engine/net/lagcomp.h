// Server-side lag compensation (docs/NETWORKING.md): the server remembers where every replicated entity was for the last second, so a shot that a
// client fired at what it saw `view_tick` (ReplicationClient::view_tick) can be tested against the world as that client saw it.
#pragma once
#include <deque>
#include <functional>
#include <vector>

#include "net/replication.h"

namespace ignis::net {

class LagCompensator {
 public:
  // `history` seconds of positions are kept; shots are never rewound further than `max_rewind` seconds.
  LagCompensator(ReplicationServer& server, double history = 1.0, double max_rewind = 0.3);

  // Call after every ReplicationServer::update: records the world once per server tick.
  void update();

  // Hit volume of an entity: a vertical capsule around its position (centre of the capsule at the entity position).
  struct Shape { float radius = 0.5f, half_height = 0.9f; };
  std::function<Shape(Entity)> shape_of;   // default: radius 0.5, half height 0.9

  // The tick a shot is tested at: view_tick, but not older than max_rewind and never in the future.
  double clamp_tick(double view_tick) const;

  struct Hit { bool hit = false; uint32_t net_id = 0; Entity entity; float distance = 0, point[3] = {0, 0, 0}; };
  // Casts a ray against the world as it was at `tick` (fractional). `ignore` is the shooter's own entity.
  Hit raycast(double tick, const float origin[3], const float dir[3], float max_distance, Entity ignore = Entity{}) const;

  // Moves every recorded entity's Transform.position/rotation to where it was at `tick`, runs `fn` (e.g. a physics raycast), and puts them back.
  void with_rewound(double tick, const std::function<void()>& fn);

  size_t frames() const { return frames_.size(); }

 private:
  struct Sample { uint32_t net_id; Entity e; float pos[3]; float rot[4]; };
  struct Frame { uint32_t tick; std::vector<Sample> s; };
  ReplicationServer& server_;
  double history_, max_rewind_;
  uint32_t last_tick_ = 0;
  std::deque<Frame> frames_;
  // interpolated samples at `tick`
  std::vector<Sample> at(double tick) const;
};

}  // namespace ignis::net
