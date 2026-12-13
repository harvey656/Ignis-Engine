// Peer-to-peer lockstep testing inside the editor (docs/NETWORKING.md): while the scene plays, the document's world is peer 0 of a lockstep match and a few
// headless peers join it over a simulated network with adjustable latency, jitter and packet loss. Each hidden peer has a world of its own (a copy of the scene when the
// match starts) and runs the project's script, so every peer really simulates; the panel compares them frame by frame and the checksums show a desync at once.
// Hidden peers wander by pressing random movement keys.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "editor/document.h"
#include "net/p2p.h"
#include "script/script_host.h"
#include "script/script_runtime.h"

namespace ignis::editor {

struct LockstepPlayConfig {
  int peers = 3;                  // total players, the editor's included (2..8)
  double latency_ms = 40, jitter_ms = 5, loss_percent = 2;   // one way; applied to every path
  bool rollback = false;          // rollback netcode (the script must implement p2p_save / p2p_load)
  int input_delay = 3;            // frames
  int checksum_interval = 30;     // frames between desync checks
  bool bots = true;               // hidden peers press random movement keys
  bool late_join = false;         // two more slots stay open and add_late_joiner() fills them while the match runs (the script must implement p2p_save / p2p_load)
};

class LockstepPlay {
 public:
  // The script is loaded into every hidden peer. Throws std::runtime_error (no script, bad settings) with a message fit for the console.
  LockstepPlay(Document& doc, const LockstepPlayConfig& cfg, const std::string& script_path);
  ~LockstepPlay();
  LockstepPlay(const LockstepPlay&) = delete;
  LockstepPlay& operator=(const LockstepPlay&) = delete;

  // The editor's own session (peer 0, the lobby host). Give it to Simulation::set_p2p before start_script.
  net::P2PSession& local() { return *local_; }
  // Advances the simulated network, every session and every hidden peer's script by `dt`. Call before the simulation's tick.
  void update(double dt);
  void set_conditions(double latency_ms, double jitter_ms, double loss_percent);
  const LockstepPlayConfig& config() const { return cfg_; }

  struct PeerInfo {
    uint32_t slot = 0;
    bool local = false, alive = true, cut = false;
    net::P2PSession::Phase phase = net::P2PSession::Phase::Lobby;
    uint32_t frame = 0, confirmed = 0, stalls = 0;
    uint64_t rollbacks = 0, resimulated = 0, checks = 0;
    bool desynced = false;
    uint32_t desync_frame = 0;
    double rtt = 0, loss = 0;
  };
  std::vector<PeerInfo> peers() const;
  // Makes peer `slot` report a wrong checksum at its next check (a test of desync detection; its simulation is not touched).
  void corrupt_checksum(uint32_t slot);
  // Cuts peer `slot` off the network (hidden peers only); the others remove it after the transport timeout.
  void drop(uint32_t slot);
  // A new hidden peer joins the running match (needs `late_join`); false if the match is not running or no slot is free.
  bool add_late_joiner();
  double time() const { return now_; }

 private:
  struct Hidden {
    IgnisWorld* cworld = nullptr;
    SceneAssets assets;
    HostState hs;
    IgnisHost host{};
    std::unique_ptr<ScriptRuntime> rt;
    std::unique_ptr<net::P2PSession> session;
    net::Link* link = nullptr;
    bool cut = false;
    uint32_t key = 0;
    double key_until = 0;
    uint32_t rng = 1;
    ~Hidden();
  };
  Document& doc_;
  LockstepPlayConfig cfg_;
  std::unique_ptr<net::SimNetwork> net_;
  std::unique_ptr<net::P2PSession> local_;
  std::vector<std::unique_ptr<Hidden>> hidden_;
  double now_ = 0;
  std::string script_;
  void build_hidden();
  void make_hidden(int index);
  std::string scene_;
  int next_index_ = 1;
  Hidden* hidden_at(uint32_t slot) const;
};

}  // namespace ignis::editor
