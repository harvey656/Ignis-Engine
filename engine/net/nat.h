// NAT traversal for the network layer (docs/NETWORKING.md): a small rendezvous-and-relay server (RelayServer, run by tools/relay as `ignis_relay`) and a Link
// wrapper (NatLink) that lets two hosts behind NATs reach each other without port forwarding.
//
//   - every NatLink registers with the server and gets a peer id; the id is its address on the network ("virtual address" 254.x.y.z:1, see Address helpers)
//   - sending to a virtual address goes through the server straight away (so connecting is instant) while both sides try to punch a hole through their NATs;
//     once a punch is acknowledged the traffic moves to the direct path, and if the NATs do not allow it (symmetric NATs) it simply stays relayed
//   - the relay only forwards datagrams. Turn on Config::security of the transport and it sees nothing but ciphertext.
//
// Anything built on a Link works unchanged on top of a NatLink: Host, NetSession (SessionOptions::relay), P2PSession (P2POptions::relay). Call update(now) regularly.
// IPv4 only. The server is a plain UDP service: it cannot tell a forged source address from a real one, so its replies are never larger than the request that
// caused them, and every client is limited to RelayConfig::max_bytes_per_second.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "net/link.h"

namespace ignis::net {

// Virtual addresses of NatLink peers.
constexpr uint32_t kVirtualNet = 0xFE000000u;
inline Address virtual_address(uint32_t id) { return Address{kVirtualNet | (id & 0xFFFFFFu), 1}; }
inline bool is_virtual(const Address& a) { return (a.ip >> 24) == 0xFE && a.port == 1; }
inline uint32_t virtual_id(const Address& a) { return a.ip & 0xFFFFFFu; }
// A peer given as a plain number ("123456") or as a virtual address text ("254.1.226.64:1"); false if neither.
bool parse_peer(const std::string& text, Address* out);

struct RelayConfig {
  double peer_timeout = 30.0;               // a client silent for this long is forgotten
  double max_bytes_per_second = 256 * 1024; // per client, relayed traffic (bursts up to one second's worth)
  size_t max_clients = 4096;
  uint64_t seed = 0;                        // 0 = random
};

// The rendezvous and relay service. Give it a link bound to a well-known port and call update(now).
class RelayServer {
 public:
  RelayServer(Link* link, const RelayConfig& cfg = {});
  void update(double now);
  size_t clients() const { return clients_.size(); }
  uint64_t relayed_packets() const { return relayed_; }
  uint64_t relayed_bytes() const { return relayed_bytes_; }
  uint64_t dropped_packets() const { return dropped_; }   // malformed, unknown sender, over a client's limit
  uint64_t introductions() const { return introductions_; }

 private:
  struct Client { uint32_t id = 0; Address addr; double last = 0; double budget = 0, budget_t = 0; };
  Link* link_;
  RelayConfig cfg_;
  uint64_t rng_;
  double now_ = 0;
  std::map<uint64_t, Client> clients_;     // by secret token
  std::map<uint32_t, uint64_t> by_id_;     // id -> token
  uint64_t relayed_ = 0, relayed_bytes_ = 0, dropped_ = 0, introductions_ = 0;
  uint64_t next_random();
  void handle(const Datagram& d);
};

struct NatConfig {
  Address server;                      // the relay server
  double register_interval = 3.0;      // keepalive towards the server (also keeps the NAT binding open)
  double punch_interval = 0.1;
  double punch_timeout = 2.5;          // give up on the direct path after this and stay relayed
  double retry_interval = 20.0;        // a relayed peer is tried for a direct path again this often
  double direct_timeout = 3.0;         // a direct path that stays silent this long after we sent on it falls back to the relay
  bool allow_direct = true;            // false: relay only (tests, or when hole punching is unwanted)
  uint64_t seed = 0;                   // 0 = random
};

class NatLink : public Link {
 public:
  enum class Path : uint8_t { None, Punching, Direct, Relayed };
  // `inner` is the real socket (not owned, must outlive this).
  NatLink(Link* inner, const NatConfig& cfg);
  void update(double now);
  bool registered() const { return id_ != 0; }
  uint32_t id() const { return id_; }                 // our peer id (the "room code" others connect to)
  Address reflexive() const { return reflexive_; }    // our address as the server sees it
  Path path(const Address& peer) const;
  uint64_t relayed_out() const { return relayed_out_; }   // datagrams sent through the server
  uint64_t direct_out() const { return direct_out_; }

  bool send(const Address& to, const uint8_t* data, size_t size) override;
  bool receive(Datagram* out) override;
  Address local() const override { return id_ ? virtual_address(id_) : Address{}; }

 private:
  struct Peer {
    Path path = Path::None;
    Address real;                  // where the direct path goes
    uint64_t nonce = 0;            // issued by the server for this pair
    double started = 0, last_punch = 0, last_tx = -1e9, last_rx = -1e9, retry_at = 0;
    bool asked = false;
  };
  Link* inner_;
  NatConfig cfg_;
  uint64_t token_;
  uint32_t id_ = 0;
  Address reflexive_;
  double now_ = 0, last_register_ = -1e9;
  std::map<uint32_t, Peer> peers_;
  std::map<Address, uint32_t> by_real_;
  std::vector<Datagram> inbox_;
  uint64_t relayed_out_ = 0, direct_out_ = 0;
  void send_register();
  void ask(uint32_t id, Peer& p);
  void punch(uint32_t id, Peer& p, bool ack, const Address& to);
  void handle(const Datagram& d);
  void pump();   // reads the inner link: control packets are handled, the rest queued for receive()
};

}  // namespace ignis::net
