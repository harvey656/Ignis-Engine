#include "net/link.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX   // windows.h's min / max macros break std::min / std::max below
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace ignis::net {

std::string Address::to_string() const {
  char b[32];
  std::snprintf(b, sizeof b, "%u.%u.%u.%u:%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port);
  return b;
}

bool Address::parse(const std::string& text, uint16_t default_port, Address* out) {
  unsigned a, b, c, d, p = default_port;
  char tail;
  int n = std::sscanf(text.c_str(), "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &p, &tail);
  if (n != 5) { p = default_port; n = std::sscanf(text.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail); if (n != 4) return false; }
  if (a > 255 || b > 255 || c > 255 || d > 255 || p > 65535) return false;
  out->ip = (a << 24) | (b << 16) | (c << 8) | d;
  out->port = uint16_t(p);
  return true;
}

// ---------------------------------------------------------------------------------------------- UDP

namespace {
#if defined(_WIN32)
bool winsock_ready() {
  static const bool ok = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
  return ok;
}
using sock_t = SOCKET;
inline void close_socket(long long s) { closesocket(SOCKET(s)); }
#else
bool winsock_ready() { return true; }
using sock_t = int;
inline void close_socket(long long s) { ::close(int(s)); }
#endif
}  // namespace

UdpLink::UdpLink(uint16_t port, bool loopback_only) {
  if (!winsock_ready()) return;
  const sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#if defined(_WIN32)
  if (s == INVALID_SOCKET) return;
  u_long nb = 1;
  if (ioctlsocket(s, FIONBIO, &nb) != 0) { close_socket(s); return; }
#else
  if (s < 0) return;
  const int fl = fcntl(s, F_GETFL, 0);
  if (fl < 0 || fcntl(s, F_SETFL, fl | O_NONBLOCK) < 0) { close_socket(s); return; }
#endif
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(port);
  sa.sin_addr.s_addr = htonl(loopback_only ? 0x7F000001u : 0u);
  if (::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) { close_socket(s); return; }
  socklen_t len = sizeof sa;
  if (::getsockname(s, reinterpret_cast<sockaddr*>(&sa), &len) != 0) { close_socket(s); return; }
  local_.port = ntohs(sa.sin_port);
  local_.ip = loopback_only ? 0x7F000001u : 0u;
  socket_ = static_cast<long long>(s);
}

UdpLink::~UdpLink() { if (socket_ >= 0) close_socket(socket_); }

bool UdpLink::send(const Address& to, const uint8_t* data, size_t size) {
  if (socket_ < 0 || size == 0 || size > 65000) return false;
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_port = htons(to.port);
  sa.sin_addr.s_addr = htonl(to.ip);
  const auto r = ::sendto(sock_t(socket_), reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
  if (r < 0) return false;
  bytes_sent_ += size;
  return true;
}

bool UdpLink::receive(Datagram* out) {
  if (socket_ < 0) return false;
  static thread_local std::vector<uint8_t> buf(65536);
  sockaddr_in sa{};
  socklen_t len = sizeof sa;
  const auto r = ::recvfrom(sock_t(socket_), reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&sa), &len);
  if (r <= 0) return false;   // nothing waiting (or an ICMP error such as a refused port on Windows: ignored)
  out->from.ip = ntohl(sa.sin_addr.s_addr);
  out->from.port = ntohs(sa.sin_port);
  out->data.assign(buf.begin(), buf.begin() + r);
  bytes_received_ += size_t(r);
  return true;
}

// ---------------------------------------------------------------------------------------------- simulated network

class SimNetwork::SimLink : public Link {
 public:
  SimLink(SimNetwork* n, Address a) : net_(n), addr_(a) {}
  bool send(const Address& to, const uint8_t* data, size_t size) override { net_->route(addr_, to, data, size); return true; }
  bool receive(Datagram* out) override {
    if (inbox_.empty()) return false;
    *out = std::move(inbox_.front());
    inbox_.pop_front();
    return true;
  }
  Address local() const override { return addr_; }
  std::deque<Datagram> inbox_;
 private:
  SimNetwork* net_;
  Address addr_;
};

SimNetwork::SimNetwork(uint32_t seed) : rng_(seed ? seed : 1) {}
SimNetwork::~SimNetwork() = default;

Link* SimNetwork::create(uint16_t port) {
  auto& slot = links_[port];
  if (!slot) slot = std::make_unique<SimLink>(this, Address{0x0A000001u, port});
  return slot.get();
}

double SimNetwork::rand01() {
  rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
  return double(rng_ & 0xFFFFFF) / 16777216.0;
}

void SimNetwork::route(const Address& from, const Address& to, const uint8_t* data, size_t size) {
  ++sent_;
  auto pit = paths_.find({from, to});
  const SimConditions& c = pit != paths_.end() ? pit->second : all_;
  if (size > c.mtu || size == 0) { ++dropped_; return; }
  if (c.bandwidth > 0) {
    double& free_at = bw_free_[{from, to}];
    const double start = std::max(free_at, now_);
    if (start - now_ > 0.25) { ++dropped_; return; }   // the path's queue is full
    free_at = start + double(size) / c.bandwidth;
  }
  if (rand01() < c.loss) { ++dropped_; return; }
  const int copies = rand01() < c.duplicate ? 2 : 1;
  for (int i = 0; i < copies; ++i) {
    double delay = c.latency + (rand01() * 2 - 1) * c.jitter;
    if (rand01() < c.reorder) delay += rand01() * 3 * c.latency;
    if (i) delay += rand01() * c.latency;
    InFlight f;
    f.ready = now_ + std::max(delay, 0.0);
    f.order = order_++;
    f.d.from = from;
    f.d.data.assign(data, data + size);
    f.to = to;
    flight_.push_back(std::move(f));
  }
}

void SimNetwork::advance(double now) {
  now_ = std::max(now_, now);
  std::stable_sort(flight_.begin(), flight_.end(), [](const InFlight& a, const InFlight& b) { return a.ready != b.ready ? a.ready < b.ready : a.order < b.order; });
  size_t i = 0;
  while (i < flight_.size() && flight_[i].ready <= now_) {
    auto it = links_.find(flight_[i].to.port);
    if (it != links_.end() && it->second->local() == flight_[i].to) { it->second->inbox_.push_back(std::move(flight_[i].d)); ++delivered_; }
    ++i;
  }
  flight_.erase(flight_.begin(), flight_.begin() + long(i));
}

}  // namespace ignis::net
