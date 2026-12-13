// Peer-to-peer matches on top of LockstepSession (docs/NETWORKING.md). One peer hosts the lobby (slot 0); the others join it with its address. The host hands
// out slots and the addresses of the peers, every pair of peers then connects directly (one UDP socket per peer), and when the whole mesh is up the host
// starts the match: everybody gets the same seed, player count and lockstep settings. During play the session notices peers that leave or time out and
// removes them at one agreed frame on every remaining peer, relaying inputs the others have not received; the match goes on without them.
//
//   host:   P2PSession s({.listen = ":7777", .players = 4});          // waits for 3 joiners
//   joiner: P2PSession s({.listen = ":0", .join = "10.0.0.5:7777"});
//   each frame: s.set_local_input(bytes); s.update(now);  (the step callback runs inside update once phase() == Running)
//
// The lobby host is a rendezvous point and referee for departures, not a simulation server: if it leaves, the next slot takes over that role (P2POptions::host_migration) and the match goes on. Peers must be reachable at the
// addresses they see each other at (LAN, VPN, port forwarding), or go through an ignis_relay server (P2POptions::relay: NAT hole punching with relay fallback);
// IPv4 only.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "net/host.h"
#include "net/lockstep.h"
#include "net/nat.h"

namespace ignis::net {

struct P2POptions {
  std::string listen = ":0";         // "[ip]:port" to bind (ip ignored); port 0 = any
  std::string join;                  // empty: host the lobby; else "ip:port" of the lobby host
  uint32_t players = 2;              // host: match size (2 .. 16); joiners learn it from the host
  bool auto_start = true;            // host: start as soon as the lobby is full and the mesh is up (else call start())
  uint64_t seed = 0;                 // host: the match's random seed (0 = pick one)
  LockstepConfig lockstep;           // host's settings are used by everyone (frame_rate, input_delay, rollback, ...); players / local are filled in
  // Late join: a peer that joins a match that is already running gets a snapshot of the simulation (the state callbacks set_state_io are required on every
  // peer) and enters at an agreed frame; everybody else pauses for about a round trip while they agree. Slots that are empty, or whose player left, can be filled.
  bool late_join = false;            // host: let peers join while the match runs
  uint32_t min_players = 0;          // host: start the match when this many have joined (0 = all `players`); the other slots stay empty until somebody joins
  bool host_migration = true;        // when the lobby host (or a later coordinator) leaves mid-match, the next slot takes over refereeing departures and the match goes on
  Config transport;                  // protocol, timeout (a silent peer is dropped after this), ...
  Link* link = nullptr;              // use this link (tests: SimNetwork); not owned
  std::string relay;                 // "host:port" of an ignis_relay server: peers behind NATs reach each other (hole punching, relay fallback). `join` is then the host's room code
};

class P2PSession {
 public:
  enum class Phase : uint8_t { Connecting, Lobby, Running, Ended, Failed };
  explicit P2PSession(const P2POptions& opt);
  ~P2PSession();
  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }   // why the session failed or ended ("" while fine)

  // Callbacks (set before the first update; the lockstep ones are applied when the match starts).
  void set_step(LockstepSession::StepFn f) { step_ = std::move(f); }
  void set_checksum(LockstepSession::ChecksumFn f) { checksum_ = std::move(f); }
  void set_state_io(LockstepSession::SaveFn s, LockstepSession::LoadFn l) { save_ = std::move(s); load_ = std::move(l); }
  void on_desync(LockstepSession::DesyncFn f) { desync_ = std::move(f); }
  void on_start(std::function<void(uint32_t slot, uint32_t players, uint64_t seed)> f) { start_cb_ = std::move(f); }
  void on_peer_left(std::function<void(uint32_t slot, uint32_t frame)> f) { left_cb_ = std::move(f); }   // `frame`: first frame without them
  void on_host_change(std::function<void(uint32_t slot)> f) { host_cb_ = std::move(f); }   // a new coordinator took over (also called on the new one itself)
  void on_peer_joined(std::function<void(uint32_t slot, uint32_t frame)> f) { joined_cb_ = std::move(f); }   // `frame`: the first frame with them
  void on_end(std::function<void(const std::string& why)> f) { end_cb_ = std::move(f); }

  void update(double now);
  void set_local_input(const uint8_t* data, size_t size) { input_.assign(data, data + size); if (ls_) ls_->set_local_input(data, size); }
  void set_local_input(const std::vector<uint8_t>& v) { set_local_input(v.data(), v.size()); }
  // Host, auto_start off: starts the match once the lobby is full and connected (returns false if not yet possible).
  bool start();
  // Leaves the match (the others carry on without you).
  void leave();

  Phase phase() const { return phase_; }
  uint32_t slot() const { return slot_; }                // this peer's player slot (valid in the lobby once joined)
  uint32_t players() const { return players_; }
  uint32_t joined() const;                               // players in the lobby so far
  uint64_t seed() const { return seed_; }
  // The peer that referees departures: the lobby host (slot 0) at first, then the lowest slot still in the match once it has left.
  bool is_host() const { return is_coord(); }
  uint32_t coordinator() const { return coord_; }
  bool alive(uint32_t slot) const { return slot < members_.size() && members_[slot].alive && members_[slot].used; }
  Address local_address() const { return link_ ? link_->local() : Address{}; }
  // With a relay: the code others pass as `join` to reach this peer ("" until the relay has answered).
  std::string room_code() const { return nat_ && nat_->registered() ? std::to_string(nat_->id()) : std::string(); }
  NatLink* nat() { return nat_.get(); }
  LockstepSession* lockstep() { return ls_.get(); }
  Host& transport() { return *host_; }
  bool rtt_of(uint32_t slot, double* rtt, double* loss = nullptr) const;

 private:
  struct Member { bool used = false, alive = true, ready = false; Address addr; uint32_t conn = 0; };
  struct Departure { double started = 0; std::map<uint32_t, uint32_t> reports; bool decided = false; };
  P2POptions opt_;
  std::string error_;
  std::unique_ptr<Link> own_link_;
  std::unique_ptr<NatLink> nat_;
  Link* link_ = nullptr;
  std::unique_ptr<Host> host_;
  bool host_role_ = false;                               // started as the lobby host
  uint32_t coord_ = 0;                                   // who referees departures (see is_host)
  uint32_t coord_wait_ = 0xFFFFFFFFu;                    // the successor we are waiting on to take over
  double suspect_since_ = -1;                            // we alone saw the coordinator go and are next in line: waiting for another peer to say so too
  std::function<void(uint32_t)> host_cb_;
  std::function<void(uint32_t, uint32_t)> joined_cb_;
  // Late join. Every peer tracks the join in progress (so a new coordinator can finish it); the coordinator drives it, and sends the snapshot.
  struct JoinOp {
    bool active = false, go = false, have_blob = false;
    uint32_t slot = 0, frame = 0, conn = 0;
    double started = 0, go_at = 0;
    std::map<uint32_t, bool> acks;
    std::vector<uint8_t> blob;
    size_t sent = 0;
    uint64_t hash = 0;
  };
  JoinOp join_;
  bool late_join_ = false;                               // the match takes late joiners (the host's setting, told to everybody)
  bool joining_ = false;                                 // joiner: waiting for the snapshot
  uint32_t join_frame_ = 0, join_mask_ = 0;
  LockstepConfig join_cfg_;
  std::vector<uint8_t> state_;
  size_t state_have_ = 0;
  uint64_t state_hash_ = 0;
  double joining_since_ = 0;
  void begin_join(uint32_t conn);
  void cancel_join(const char* why);
  void apply_join(uint32_t slot, uint32_t frame);
  void join_tick();
  void finish_join();
  bool is_coord() const { return phase_ == Phase::Running || phase_ == Phase::Ended ? slot_ == coord_ : host_role_; }
  Phase phase_ = Phase::Connecting;
  uint32_t slot_ = 0, players_ = 2;
  uint64_t seed_ = 0;
  double now_ = 0, last_dial_ = -1e9;
  std::vector<Member> members_;                          // by slot
  std::map<uint32_t, uint32_t> slot_of_conn_;            // identified connections
  std::map<uint32_t, uint32_t> dialled_;                 // connections we opened -> slot (or kHostSlotJoin)
  Address host_addr_;
  uint32_t host_conn_ = 0;
  bool sent_ready_ = false;
  std::vector<uint8_t> input_;
  std::unique_ptr<LockstepSession> ls_;
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> early_;   // lockstep messages that arrived before our start
  std::map<uint32_t, Departure> departing_;              // host: leavers being agreed
  std::map<uint32_t, double> rejected_;                  // host: refused joiners and when
  std::map<uint32_t, uint32_t> awaiting_relay_;          // leaver -> frame we wait to be able to remove them at
  LockstepSession::StepFn step_;
  LockstepSession::ChecksumFn checksum_;
  LockstepSession::SaveFn save_;
  LockstepSession::LoadFn load_;
  LockstepSession::DesyncFn desync_;
  std::function<void(uint32_t, uint32_t, uint64_t)> start_cb_;
  std::function<void(uint32_t, uint32_t)> left_cb_;
  std::function<void(const std::string&)> end_cb_;

  void on_connected(uint32_t conn);
  void on_message(uint32_t conn, const std::vector<uint8_t>& data);
  void on_disconnected(uint32_t conn, DisconnectReason why);
  void send_ctl(uint32_t conn, const std::vector<uint8_t>& msg) { if (conn) host_->send(conn, Channel::Reliable, msg); }
  void broadcast_roster();
  void dial_missing();
  bool mesh_complete() const;
  void maybe_ready();
  void maybe_start();
  void begin(uint64_t seed, const LockstepConfig& cfg, const std::vector<uint8_t>* state = nullptr);
  void gone(uint32_t slot);
  void start_departure(uint32_t slot);
  void check_departures();
  void apply_leave(uint32_t slot, uint32_t frame, uint32_t holder);
  void finish(Phase p, const std::string& why);
  uint32_t next_coordinator(uint32_t after) const;
  void coordinator_lost(uint32_t old, uint32_t reporter, bool confirmed);
};

}  // namespace ignis::net
