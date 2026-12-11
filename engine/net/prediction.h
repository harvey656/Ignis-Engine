// Client-side prediction with server reconciliation (docs/NETWORKING.md).
//
// The client applies its own input immediately with a deterministic `step` function and sends the input to the server, which applies the same function
// to the authoritative entity and reports the last input it processed in every snapshot (Rules::predict marks the components that are always sent in
// full to their owner). When a snapshot arrives the client's entity holds the server's state as of that input; the client throws away the inputs the
// server has seen and replays the rest on top, so a correct prediction does not move at all and a wrong one is corrected without waiting a round trip.
//
// `step` must depend only on replicated state, the input and dt.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <unordered_map>
#include <vector>

#include "net/replication.h"
#include "net/rpc.h"

namespace ignis::net {

using StepFn = std::function<void(World&, Entity, const uint8_t* input, size_t size, float dt)>;

class PredictionClient {
 public:
  PredictionClient(ReplicationClient& client, StepFn step);
  // Applies `input` to our entity now and sends it. Returns the command's sequence number (0 if we own no entity yet).
  uint32_t submit(const uint8_t* input, size_t size, float dt);
  uint32_t submit(const std::vector<uint8_t>& v, float dt) { return submit(v.data(), v.size(), dt); }
  // Call once per frame: decays the visual correction.
  void update(double dt);

  // Rendered position = Transform.position + offset(): after a correction the entity jumps to the corrected place at once and the offset hides the
  // jump (it starts at the error and fades out over `smooth_time`). Corrections bigger than `snap_distance` are not smoothed.
  const float* offset() const { return offset_; }
  float smooth_time = 0.12f, snap_distance = 2.0f;
  size_t redundancy = 4;          // unacknowledged commands resent in every packet
  size_t max_history = 512;

  struct Stats { uint64_t submitted = 0, reconciled = 0, replayed = 0, corrections = 0; float last_error = 0; size_t pending = 0; };
  const Stats& stats() const { return stats_; }

 private:
  struct Cmd { uint32_t seq; float dt; std::vector<uint8_t> data; };
  ReplicationClient& client_;
  StepFn step_;
  std::deque<Cmd> history_;
  uint32_t next_seq_ = 1;
  float predicted_[3] = {0, 0, 0};
  bool have_predicted_ = false;
  float offset_[3] = {0, 0, 0};
  Stats stats_;
  void on_snapshot(uint32_t tick, uint32_t ack, bool owned_updated);
  void send();
};

class PredictionServer {
 public:
  PredictionServer(ReplicationServer& server, StepFn step);
  // Applies queued commands to the clients' entities; call once per frame (before or after ReplicationServer::update).
  void update(double now);
  // A client may not run its input faster than real time by more than this factor (anti speed-hack), and may bank at most `max_lead` seconds.
  double speed_limit = 1.1, max_lead = 0.25;
  float max_dt = 0.1f;            // one command's dt is clamped to this
  size_t max_queue = 128;
  uint32_t last_processed(uint32_t conn) const;
  uint64_t dropped_old = 0, clamped = 0, skipped = 0;

 private:
  struct Cmd { uint32_t seq; float dt; std::vector<uint8_t> data; };
  struct State { std::deque<Cmd> queue; uint32_t received = 0, processed = 0; double allowance = 0; double last = -1; };
  ReplicationServer& server_;
  StepFn step_;
  std::unordered_map<uint32_t, State> clients_;
};

}  // namespace ignis::net
