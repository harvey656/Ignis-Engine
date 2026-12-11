#include "net/rpc.h"

#include <algorithm>
#include <cstring>

namespace ignis::net {

uint32_t rpc_hash(const std::string& name) {
  uint32_t h = 2166136261u;
  for (unsigned char c : name) { h ^= c; h *= 16777619u; }
  return h ? h : 1;
}

static void put_u32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
static std::vector<uint8_t> pack(uint32_t hash, const uint8_t* data, size_t size) {
  std::vector<uint8_t> b;
  b.reserve(5 + size);
  b.push_back(kRpcMessage);
  put_u32(b, hash);
  if (size) b.insert(b.end(), data, data + size);
  return b;
}

ServerRpc::ServerRpc(ReplicationServer& server) : server_(server) {
  server_.handle(kRpcMessage, [this](uint32_t conn, Channel, const uint8_t* d, size_t n) {
    if (n < 5) return;
    uint32_t hash;
    std::memcpy(&hash, d + 1, 4);
    // token bucket per client, refilled from the server's own clock (tick time)
    Bucket& b = buckets_[conn];
    const double t = server_.tick_time();
    if (b.last < 0) { b.last = t; b.tokens = max_calls_per_second; }
    b.tokens = std::min(max_calls_per_second, b.tokens + (t - b.last) * max_calls_per_second);
    b.last = t;
    if (b.tokens < 1.0) { ++dropped_rate; return; }
    b.tokens -= 1.0;
    auto it = handlers_.find(hash);
    if (it == handlers_.end()) { ++dropped_unknown; return; }
    ++received;
    it->second(conn, d + 5, n - 5);
  });
}

bool ServerRpc::call(uint32_t conn, const std::string& name, const uint8_t* data, size_t size, Channel ch) {
  const auto b = pack(rpc_hash(name), data, size);
  return server_.send(conn, ch, b.data(), b.size());
}

void ServerRpc::call_all(const std::string& name, const uint8_t* data, size_t size, Channel ch) {
  const auto b = pack(rpc_hash(name), data, size);
  server_.broadcast(ch, b.data(), b.size());
}

ClientRpc::ClientRpc(ReplicationClient& client) : client_(client) {
  client_.handle(kRpcMessage, [this](Channel, const uint8_t* d, size_t n) {
    if (n < 5) return;
    uint32_t hash;
    std::memcpy(&hash, d + 1, 4);
    auto it = handlers_.find(hash);
    if (it == handlers_.end()) { ++dropped_unknown; return; }
    ++received;
    it->second(d + 5, n - 5);
  });
}

bool ClientRpc::call(const std::string& name, const uint8_t* data, size_t size, Channel ch) {
  const auto b = pack(rpc_hash(name), data, size);
  return client_.send(ch, b.data(), b.size());
}

}  // namespace ignis::net
