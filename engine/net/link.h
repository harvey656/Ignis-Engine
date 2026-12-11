// Datagram links under the network layer: a real UDP socket, and an in-memory simulated network (latency, jitter, loss, duplication, reordering; deterministic) for tests.
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ignis::net {

// IPv4 address and port (host byte order).
struct Address {
  uint32_t ip = 0;
  uint16_t port = 0;
  bool valid() const { return port != 0; }
  friend bool operator==(const Address& a, const Address& b) { return a.ip == b.ip && a.port == b.port; }
  friend bool operator!=(const Address& a, const Address& b) { return !(a == b); }
  friend bool operator<(const Address& a, const Address& b) { return a.ip != b.ip ? a.ip < b.ip : a.port < b.port; }
  std::string to_string() const;
  static Address loopback(uint16_t port) { return Address{0x7F000001u, port}; }
  // "a.b.c.d:port" (or just "a.b.c.d" with `default_port`); false if malformed.
  static bool parse(const std::string& text, uint16_t default_port, Address* out);
};

struct Datagram {
  Address from;
  std::vector<uint8_t> data;
};

// A way to send and receive datagrams. Sends never block and may be dropped.
class Link {
 public:
  virtual ~Link() = default;
  virtual bool send(const Address& to, const uint8_t* data, size_t size) = 0;
  // The next received datagram, or false when none is waiting.
  virtual bool receive(Datagram* out) = 0;
  virtual Address local() const = 0;
};

// A non-blocking UDP socket (IPv4). `port` 0 picks a free one (see local()). Construction failure leaves valid() false.
class UdpLink : public Link {
 public:
  explicit UdpLink(uint16_t port = 0, bool loopback_only = false);
  ~UdpLink() override;
  UdpLink(const UdpLink&) = delete;
  UdpLink& operator=(const UdpLink&) = delete;
  bool valid() const { return socket_ >= 0; }
  bool send(const Address& to, const uint8_t* data, size_t size) override;
  bool receive(Datagram* out) override;
  Address local() const override { return local_; }
  uint64_t bytes_sent() const { return bytes_sent_; }
  uint64_t bytes_received() const { return bytes_received_; }

 private:
  long long socket_ = -1;
  Address local_;
  uint64_t bytes_sent_ = 0, bytes_received_ = 0;
};

// Conditions of one direction of a simulated path.
struct SimConditions {
  double latency = 0.03;       // seconds, one way
  double jitter = 0.0;         // uniform +- seconds on top of latency
  double loss = 0.0;           // probability a datagram is dropped
  double duplicate = 0.0;      // probability a delivered datagram arrives twice
  double reorder = 0.0;        // probability a datagram gets extra random delay (up to 3x latency)
  size_t mtu = 1500;           // larger datagrams are dropped (like a real path)
  double bandwidth = 0.0;      // bytes per second (0 = unlimited); excess is dropped
};

// An in-memory network. Create links with `create`, set conditions (for all paths or between two addresses), and call `advance(now)` to deliver what has arrived.
class SimNetwork {
 public:
  explicit SimNetwork(uint32_t seed = 1);
  ~SimNetwork();
  // A link at `port` on 10.0.0.1 (ports are unique per network).
  Link* create(uint16_t port);
  SimConditions& conditions() { return all_; }                                   // default for every path
  SimConditions& conditions(const Address& from, const Address& to) { return paths_[{from, to}]; }   // override for one direction
  void advance(double now);
  double now() const { return now_; }
  uint64_t sent() const { return sent_; }
  uint64_t dropped() const { return dropped_; }
  uint64_t delivered() const { return delivered_; }

 private:
  class SimLink;
  struct InFlight { double ready; uint64_t order; Datagram d; Address to; };
  std::map<uint16_t, std::unique_ptr<SimLink>> links_;
  std::map<std::pair<Address, Address>, SimConditions> paths_;
  SimConditions all_;
  std::vector<InFlight> flight_;
  std::map<std::pair<Address, Address>, double> bw_free_;   // when the path's bandwidth budget is next free
  uint32_t rng_;
  double now_ = 0;
  uint64_t sent_ = 0, dropped_ = 0, delivered_ = 0, order_ = 0;
  double rand01();
  void route(const Address& from, const Address& to, const uint8_t* data, size_t size);
};

}  // namespace ignis::net
