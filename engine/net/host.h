// A small reliable-UDP layer: connection handshake (with a challenge, so spoofed addresses cannot connect or be used for amplification), acked packets, and three kinds of
// message channel. Everything runs from `Host::update(now)`; there are no threads and no clocks inside, so tests are deterministic.
//
//   Unreliable   one datagram, may be lost, never duplicated, may arrive out of order
//   Sequenced    like Unreliable, but a message older than one already delivered is dropped
//   Reliable     delivered exactly once, in order, however large (fragmented); the sender gets backpressure (send() returns false) when too much is unacknowledged
//
// A Host is a server (listen()), a client (connect()), or both.
#pragma once
#include <cstdint>
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "net/link.h"

namespace ignis::net {

enum class Channel : uint8_t { Unreliable = 0, Sequenced = 1, Reliable = 2 };
enum class DisconnectReason : uint8_t { Requested, Remote, TimedOut, Rejected, Full, BadProtocol };
const char* reason_name(DisconnectReason r);

// Transport security (docs/NETWORKING.md): with `enabled` every datagram after the handshake is encrypted and authenticated (X25519 key exchange, XChaCha20-Poly1305,
// replay protection; Monocypher). Both ends must agree on `enabled`.
//   server_public   a client that knows the server's public key (hand it out with the server's address, or ship it in the game) refuses any other server: that is what stops a
//                   man in the middle. Left zero, the client accepts whatever key the server presents: traffic is still encrypted against eavesdroppers.
//   identity_secret the server's long-term secret key (keep it private; make_identity creates one). Left zero, the server makes a fresh key per run: clients then cannot pin it.
//   auth_secret     a password both ends must know; a client without it is refused during the handshake (it never costs the server a key exchange or a connection slot).
struct Security {
  bool enabled = false;
  std::array<uint8_t, 32> identity_secret{};
  std::array<uint8_t, 32> server_public{};
  std::string auth_secret;
};
void make_identity(std::array<uint8_t, 32>* secret, std::array<uint8_t, 32>* pub);    // a new random server identity
std::string key_to_hex(const std::array<uint8_t, 32>& key);
bool key_from_hex(const std::string& hex, std::array<uint8_t, 32>* key);              // 64 hex digits

struct Config {
  uint32_t protocol = 1;          // both ends must agree (game id / version)
  uint32_t max_clients = 16;
  double timeout = 10.0;          // seconds of silence before a connection is dropped
  double keepalive = 0.25;
  double connect_retry = 0.25;
  double connect_timeout = 5.0;
  uint32_t mtu = 1200;            // largest datagram sent (576 .. 1472)
  uint32_t max_message = 1u << 20;
  uint32_t max_pending = 64;      // half-open handshakes remembered by a server
  uint32_t send_window = 1024;    // unacknowledged reliable frames per connection before send() refuses
  double min_rto = 0.05;
  double max_bandwidth = 0.0;     // bytes per second of outgoing datagrams per connection (0 = unlimited)
  uint64_t seed = 0;              // 0 = random (handshake salts)
  Security security;
};

struct Stats {
  double rtt = 0, rtt_var = 0;    // seconds
  double loss = 0;                // recent fraction of packets lost (0..1)
  uint64_t bytes_sent = 0, bytes_received = 0, packets_sent = 0, packets_received = 0, packets_lost = 0;
  uint32_t reliable_pending = 0;  // frames waiting for an ack
  double since_received = 0;      // seconds since anything arrived
};

struct Event {
  // Acked / Lost report on messages sent with send_tracked (`tag`): the datagram that carried it was acknowledged, or fell out of the ack window.
  enum class Type : uint8_t { Connected, Disconnected, Message, Acked, Lost };
  Type type = Type::Message;
  uint32_t conn = 0;
  Channel channel = Channel::Reliable;
  DisconnectReason reason = DisconnectReason::Requested;
  uint32_t tag = 0;
  std::vector<uint8_t> data;
};

class Host {
 public:
  explicit Host(Link* link, const Config& cfg = Config());
  ~Host();
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;

  void listen() { listening_ = true; }
  // Starts a handshake with a server; returns the connection id (events follow: Connected, or Disconnected on failure). 0 if the address is invalid.
  uint32_t connect(const Address& server, double now);
  // Pumps the link, runs handshakes and timers, sends everything that is due.
  void update(double now);
  bool poll(Event* e);

  // False if the connection is unknown or not established, the message is too big for the channel, or (Reliable) too much is waiting for acks.
  bool send(uint32_t conn, Channel ch, const uint8_t* data, size_t size);
  bool send(uint32_t conn, Channel ch, const std::vector<uint8_t>& v) { return send(conn, ch, v.data(), v.size()); }
  // Unreliable / Sequenced send that reports back: returns a tag (never 0) and later an Acked or Lost event with it; 0 if the message was not accepted.
  uint32_t send_tracked(uint32_t conn, Channel ch, const uint8_t* data, size_t size);
  void broadcast(Channel ch, const uint8_t* data, size_t size);
  // Tells the other end and forgets the connection (a Disconnected event follows).
  void disconnect(uint32_t conn, double now);
  void disconnect_all(double now);

  bool connected(uint32_t conn) const;
  bool stats(uint32_t conn, Stats* out) const;
  Address address_of(uint32_t conn) const;
  std::vector<uint32_t> connections() const;      // established ones
  size_t client_count() const;                    // established connections that connected to us
  const Config& config() const { return cfg_; }
  bool secure() const { return cfg_.security.enabled; }
  // The public half of this host's identity (a server's key for clients to pin); zeros when security is off.
  std::array<uint8_t, 32> public_key() const { return id_pk_; }
  uint64_t rejected_packets() const { return rejected_; }   // datagrams that were malformed or failed validation

 private:
  struct Conn;
  struct Pending { uint64_t client_salt = 0, server_salt = 0; double created = 0; std::array<uint8_t, 32> eph{}; };
  Link* link_;
  Config cfg_;
  bool listening_ = false;
  uint32_t next_id_ = 1;
  uint64_t rng_;
  double now_ = 0;
  uint64_t rejected_ = 0;
  std::map<uint32_t, std::unique_ptr<Conn>> conns_;
  std::map<Address, uint32_t> by_addr_;
  std::map<Address, Pending> pending_;
  std::deque<Event> events_;

  std::array<uint8_t, 32> id_sk_{}, id_pk_{};
  std::array<uint8_t, 32> auth_key_{};
  size_t overhead_ = 0;
  uint64_t random64();
  void seal(Conn& c, std::vector<uint8_t>* pkt);
  bool open(Conn& c, const std::vector<uint8_t>& datagram, std::vector<uint8_t>* plain);
  bool derive_keys(Conn& c, bool is_server, const uint8_t* server_eph, const uint8_t* static_pk, const uint8_t* client_eph, uint8_t mac_out[16]);
  void handle(const Datagram& d);
  void handle_payload(Conn& c, const uint8_t* p, size_t n);
  void flush(Conn& c);
  bool build_packet(Conn& c, std::vector<uint8_t>* out, bool force);
  void drop(uint32_t id, DisconnectReason why, bool notify_remote);
  void send_raw(const Address& to, const std::vector<uint8_t>& pkt) { link_->send(to, pkt.data(), pkt.size()); }
};

}  // namespace ignis::net
