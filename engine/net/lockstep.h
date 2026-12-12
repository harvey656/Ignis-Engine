// Deterministic lockstep (docs/NETWORKING.md): every peer runs the same simulation and only inputs cross the network. Each player's input for frame F is
// sampled `input_delay` frames early, sent redundantly (every datagram carries all inputs the peer has not acknowledged), and frame F is simulated once the
// inputs of all players are in; until then the simulation stalls. Peers exchange a checksum of the simulation every few frames, so a divergence is found
// within a fraction of a second (and the frame, and which peer disagrees, are reported).
//
// The session does not own a transport: you give it a `send` function and feed it the messages that arrive (P2PSession in p2p.h wires it to Host
// connections). Everything runs from update(now); no threads, no clocks.
//
//   LockstepSession ls(cfg, send);
//   ls.set_step([&](uint32_t frame, const std::vector<PlayerInput>& in) { ... simulate one fixed step ... });
//   ls.set_checksum([&] { return world_checksum(...); });
//   each frame: ls.set_local_input(bytes); ls.update(now);
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace ignis::net {

struct LockstepConfig {
  uint32_t players = 2;
  uint32_t local = 0;               // this peer's slot (0 .. players-1)
  uint32_t input_delay = 3;         // frames between sampling an input and simulating it (hides latency: delay / frame_rate >= one-way trip)
  double frame_rate = 60;           // simulation steps per second
  uint32_t checksum_interval = 30;  // frames between desync checks (0 = never)
  uint32_t max_input_bytes = 64;    // largest input of one player for one frame
  uint32_t max_catchup = 4;         // frames simulated per update when behind (after a stall)
  uint32_t history = 0;             // frames of past inputs kept (rollback needs them)
};

struct PlayerInput {
  bool active = true;               // false once the player has left (data is empty)
  std::vector<uint8_t> data;
};

struct LockstepStats {
  uint32_t frame = 0;               // the next frame to simulate
  uint32_t local_ahead = 0;         // local inputs created beyond `frame`
  uint32_t frames_stalled = 0;      // updates that could not advance for lack of inputs
  double stall_seconds = 0;         // current wait (0 when running)
  uint32_t slowest = 0;             // the player whose input is missing (when stalled)
  uint64_t checks = 0;              // checksums compared
  bool desynced = false;
  uint32_t desync_frame = 0, desync_player = 0;
  uint64_t packets_in = 0, packets_out = 0, rejected = 0;
};

class LockstepSession {
 public:
  using SendFn = std::function<void(uint32_t slot, bool reliable, const uint8_t* data, size_t size)>;
  using StepFn = std::function<void(uint32_t frame, const std::vector<PlayerInput>& inputs)>;
  using ChecksumFn = std::function<uint64_t()>;
  using DesyncFn = std::function<void(uint32_t frame, uint32_t player, uint64_t local, uint64_t remote)>;

  LockstepSession(const LockstepConfig& cfg, SendFn send);

  void set_step(StepFn f) { step_ = std::move(f); }
  void set_checksum(ChecksumFn f) { checksum_ = std::move(f); }
  void on_desync(DesyncFn f) { desync_ = std::move(f); }
  // The input this peer applies to the frame it samples next (hold the latest state of the controls; bytes <= max_input_bytes).
  void set_local_input(const uint8_t* data, size_t size);
  void set_local_input(const std::vector<uint8_t>& v) { set_local_input(v.data(), v.size()); }

  // A message from player `slot` (the transport maps connections to slots). False if it was malformed.
  bool on_message(uint32_t slot, const uint8_t* data, size_t size);
  // Advances by real time: simulates every frame that is due and has all its inputs. Returns the number simulated.
  uint32_t update(double now);

  // Player `slot` is gone from frame `effective` on (inactive, empty input). Every peer must use the same frame (P2PSession agrees on it). False if that
  // frame has been simulated already.
  bool remove_player(uint32_t slot, uint32_t effective);
  bool active(uint32_t slot, uint32_t frame) const;
  // Pauses the clock (inputs keep flowing); useful while a peer is joining.
  void set_paused(bool p) { paused_ = p; }

  uint32_t frame() const { return frame_; }
  double step_dt() const { return 1.0 / cfg_.frame_rate; }
  const LockstepConfig& config() const { return cfg_; }
  LockstepStats stats() const;
  // Highest frame for which all inputs have arrived (the simulation may run up to it).
  uint32_t ready_frame() const;
  // The first frame of player `slot`'s input that has not arrived (everything below it has).
  uint32_t received_until(uint32_t slot) const { return slot < peers_.size() ? peers_[slot].next : 0; }

 private:
  struct Peer {
    std::map<uint32_t, std::vector<uint8_t>> inputs;   // frame -> input
    uint32_t next = 0;                                  // first frame not yet received contiguously
    uint32_t acked = 0;                                 // first frame of ours the peer has not acknowledged
    uint32_t left = ~0u;                                // first frame without this player
    std::map<uint32_t, uint64_t> checksums;
    double last_send = -1e9;
    bool dirty = false;
  };
  LockstepConfig cfg_;
  SendFn send_;
  StepFn step_;
  ChecksumFn checksum_;
  DesyncFn desync_;
  std::vector<Peer> peers_;            // indexed by slot (own entry holds local inputs)
  std::vector<uint8_t> local_input_;
  uint32_t frame_ = 0, created_ = 0;
  bool paused_ = false, started_ = false;
  double last_ = 0, acc_ = 0, stall_ = 0, now_ = 0;
  uint32_t stalled_updates_ = 0, slowest_ = 0;
  std::map<uint32_t, uint64_t> local_sums_;
  LockstepStats st_;

  bool inputs_ready(uint32_t frame, uint32_t* missing) const;
  void create_local();
  uint32_t min_acked() const;
  void send_inputs(uint32_t slot, bool force);
  void simulate();
  void check_sum(uint32_t player, uint32_t frame, uint64_t sum);
};

}  // namespace ignis::net
