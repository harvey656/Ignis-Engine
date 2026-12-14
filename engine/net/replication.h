// Entity replication over net::Host (docs/NETWORKING.md): a server owns the authoritative World; clients receive the entities that carry a
// NetIdentity as delta snapshots and mirror them into their own World.
//
//   * Which components / fields replicate is declared in `Rules` (by schema names), with optional per-field quantisation and interpolation.
//   * Snapshots are unreliable datagrams. The server tracks, per client and entity, the newest tick the client acknowledged (the transport reports
//     it per datagram) and sends every field changed after that tick. Nothing is ever retransmitted as such: a lost snapshot just means the next one
//     still carries those fields. Spawns and despawns ride along until acknowledged.
//   * Interest management: NetIdentity.radius / group, a per-client view position, an optional callback; ordering by priority; a per-client
//     byte budget per second.
//   * Clients buffer the replicated state of interpolated fields and play it back `interp_delay` behind the newest snapshot.
//
// Everything runs from update(now): no threads, no clocks, so tests drive it with a SimNetwork.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "net/host.h"
#include "scene/scene.h"

namespace ignis::net {

// Put on an entity to have the server replicate it. net_id is assigned by the server; owner is the connection id that controls it (0 = the server).
struct NetIdentity {
  uint32_t net_id = 0;
  uint32_t owner = 0;
  uint32_t group = 0;     // 0 = every client; otherwise only clients whose group mask contains bit (group & 31)
  float priority = 1.f;   // relative share of the bandwidth when the budget is tight
  float radius = 0.f;     // 0 = relevant everywhere; else relevant to clients whose view position is within this distance
};

// Registers NetIdentity in the schema ("NetIdentity"). Returns its component id.
ComponentId register_net_components(World& world, SceneSchema& schema);

enum class Interp : uint8_t { None, Linear, Slerp };   // Slerp needs 4 floats (a quaternion)

struct FieldRule {
  std::string field;
  float quant = 0.f;         // F32 only: step of the grid the value is rounded to on the wire (0 = exact 32 bit)
  Interp interp = Interp::None;
};

struct Rules {
  struct Comp { std::string component; std::vector<FieldRule> fields; bool all_fields = true; bool predicted = false; };
  std::vector<Comp> components;
  double tick_rate = 20.0;               // snapshots per second (server)
  double interp_delay = 0.1;             // seconds clients render behind the newest snapshot
  size_t max_snapshot_bytes = 1100;      // one snapshot datagram's payload; bigger sets are split over several messages
  int max_messages_per_tick = 4;
  double max_bytes_per_second = 0;       // per client, 0 = unlimited
  // Rules::replicate("Transform", {{"position", 0.01f, Interp::Linear}, {"rotation", 0.f, Interp::Slerp}}): fields not listed still replicate
  // exactly unless all_fields is false.
  Rules& replicate(const std::string& component, std::vector<FieldRule> fields = {}, bool all_fields = true) {
    components.push_back({component, std::move(fields), all_fields, false});
    return *this;
  }
  // Marks an already declared component as client-predicted: the owning client always receives all of its fields (so a wrong prediction is
  // corrected even when the server's value did not change), and interpolation never touches it on that client.
  Rules& predict(const std::string& component) {
    for (auto& c : components) if (c.component == component) c.predicted = true;
    return *this;
  }
};

struct ReplicationStats {
  uint64_t snapshots_sent = 0, snapshot_bytes = 0, records_sent = 0, spawns_sent = 0, despawns_sent = 0;
  uint64_t snapshots_received = 0, bytes_received = 0, records_applied = 0, records_stale = 0;
  uint64_t snapshots_too_old = 0;   // client: snapshots older than the despawn memory (kTombstoneSeconds), dropped whole
  uint32_t tombstones = 0;          // client: despawned entities still remembered (so late records cannot bring them back)
  uint32_t entities = 0;       // server: replicated entities; client: mirrored entities
  uint32_t known = 0;          // server (per client): entities the client has
  double bytes_per_second = 0; // smoothed
};

namespace detail {
struct Layout;
struct LayoutDeleter { void operator()(Layout*) const; };
}  // namespace detail

class ReplicationServer {
public:
  ReplicationServer(Host& host, World& world, const SceneSchema& schema, const Rules& rules);
  ~ReplicationServer();

  // Pumps the host (Host::update + events) and, at tick_rate, captures the world and sends snapshots.
  void update(double now);

  std::function<void(uint32_t conn)> on_connect;      // after the Welcome message was queued
  std::function<void(uint32_t conn)> on_disconnect;
  // Application messages: first byte >= 16 (the types below that belong to replication).
  std::function<void(uint32_t conn, Channel, const uint8_t* data, size_t size)> on_message;
  // Per-client interest callback; when set it replaces the radius / group test (owned entities are always relevant).
  std::function<bool(uint32_t conn, Entity)> relevant;
  // Handler for one application message type (first byte, >= 16): wins over on_message. Used by the RPC, prediction and lag compensation helpers.
  using TypeHandler = std::function<void(uint32_t conn, Channel, const uint8_t* data, size_t size)>;
  void handle(uint8_t type, TypeHandler fn);
  // The entity whose NetIdentity.owner is `conn` (first one found), or an invalid Entity.
  Entity owned_entity(uint32_t conn) const;
  // Sends an application message to one client / all clients. False when the message was not accepted.
  bool send(uint32_t conn, Channel ch, const uint8_t* data, size_t size) { return host_.send(conn, ch, data, size); }
  void broadcast(Channel ch, const uint8_t* data, size_t size) { host_.broadcast(ch, data, size); }

  void set_view(uint32_t conn, const float position[3]);   // centre for NetIdentity.radius (default: the position of the client's owned entity)
  void set_groups(uint32_t conn, uint32_t mask);
  void set_input_ack(uint32_t conn, uint32_t value);       // echoed to the client in every snapshot (last processed input, Net 3)

  Entity entity_of(uint32_t net_id) const;
  uint32_t net_id_of(Entity e) const;
  uint32_t tick() const { return tick_; }
  double tick_time() const { return tick_ / rules_.tick_rate; }
  double tick_rate() const { return rules_.tick_rate; }
  const ReplicationStats& stats() const { return stats_; }
  bool client_stats(uint32_t conn, ReplicationStats* out) const;
  Host& host() { return host_; }
  World& world() { return world_; }

private:
  struct Impl;
  Host& host_;
  World& world_;
  Rules rules_;
  uint32_t tick_ = 0;
  ReplicationStats stats_;
  std::unique_ptr<Impl> impl_;
  friend struct Impl;
};

class ReplicationClient {
public:
  ReplicationClient(Host& host, World& world, const SceneSchema& schema, const Rules& rules);
  ~ReplicationClient();

  // Pumps the host and applies snapshots, then plays the interpolation buffers back into the world.
  void update(double now);

  std::function<void()> on_welcome;
  std::function<void(DisconnectReason)> on_disconnect;
  std::function<void(Channel, const uint8_t* data, size_t size)> on_message;   // application messages (first byte >= 16)
  using TypeHandler = std::function<void(Channel, const uint8_t* data, size_t size)>;
  void handle(uint8_t type, TypeHandler fn);
  // After every applied snapshot: its tick, the input the server had processed (set_input_ack) and whether the entity we own was part of it
  // (then its predicted state was overwritten with the server's).
  std::function<void(uint32_t tick, uint32_t input_ack, bool owned_updated)> on_snapshot;
  Entity owned_entity() const;
  // The (fractional) server tick the interpolated world is showing right now: what a client sends along with a shot for lag compensation.
  double view_tick() const { return render_time() * rules_.tick_rate; }
  double tick_rate() const { return rules_.tick_rate; }  std::function<void(Entity)> on_spawn;
  std::function<void(Entity)> on_despawn;                                        // called before the entity is destroyed

  bool welcomed() const { return welcomed_; }
  uint32_t client_id() const { return client_id_; }   // our connection id on the server (NetIdentity.owner of our entities)
  uint32_t server_conn() const { return conn_; }
  uint32_t server_tick() const { return server_tick_; }
  uint32_t input_ack() const { return input_ack_; }
  double server_time() const { return clock_; }       // estimate of the server time of the newest snapshot
  double render_time() const { return clock_ - rules_.interp_delay; }
  Entity entity_of(uint32_t net_id) const;
  uint32_t net_id_of(Entity e) const;
  // Entities that are predicted locally (Net 3) keep the values the client computed: snapshots still apply, interpolation does not write.
  void set_predicted(Entity e, bool on);
  size_t entity_count() const;
  const ReplicationStats& stats() const { return stats_; }
  bool layout_mismatch() const { return mismatch_; }
  Host& host() { return host_; }
  World& world() { return world_; }
  // Sends an application message (first byte must be >= 16).
  bool send(Channel ch, const uint8_t* data, size_t size);

private:
  struct Impl;
  Host& host_;
  World& world_;
  Rules rules_;
  uint32_t conn_ = 0, client_id_ = 0, server_tick_ = 0, input_ack_ = 0;
  bool welcomed_ = false, mismatch_ = false;
  double clock_ = 0;
  ReplicationStats stats_;
  std::unique_ptr<Impl> impl_;
  friend struct Impl;
};

}  // namespace ignis::net
