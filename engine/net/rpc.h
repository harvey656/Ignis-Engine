// Named remote procedure calls over the replication session (docs/NETWORKING.md): a call carries a name hash and an opaque payload; the other side
// runs the handler registered for that name. Server -> client calls go to one client or to all; client -> server calls are rate limited per client.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include "net/replication.h"

namespace ignis::net {

constexpr uint8_t kRpcMessage = 16;       // application message type used by the RPC layer
constexpr uint8_t kInputMessage = 17;     // ... by client prediction (input commands)
uint32_t rpc_hash(const std::string& name);

class ServerRpc {
 public:
  using Handler = std::function<void(uint32_t conn, const uint8_t* data, size_t size)>;
  explicit ServerRpc(ReplicationServer& server);
  void on(const std::string& name, Handler fn) { handlers_[rpc_hash(name)] = std::move(fn); }
  bool call(uint32_t conn, const std::string& name, const uint8_t* data, size_t size, Channel ch = Channel::Reliable);
  bool call(uint32_t conn, const std::string& name, const std::vector<uint8_t>& d, Channel ch = Channel::Reliable) { return call(conn, name, d.data(), d.size(), ch); }
  void call_all(const std::string& name, const uint8_t* data, size_t size, Channel ch = Channel::Reliable);
  double max_calls_per_second = 100;   // per client; more are dropped and counted
  uint64_t dropped_rate = 0, dropped_unknown = 0, received = 0;

 private:
  struct Bucket { double tokens = 0, last = -1; };
  ReplicationServer& server_;
  std::unordered_map<uint32_t, Handler> handlers_;
  std::unordered_map<uint32_t, Bucket> buckets_;
  double now_ = 0;
  friend class ServerRpcAccess;
};

class ClientRpc {
 public:
  using Handler = std::function<void(const uint8_t* data, size_t size)>;
  explicit ClientRpc(ReplicationClient& client);
  void on(const std::string& name, Handler fn) { handlers_[rpc_hash(name)] = std::move(fn); }
  bool call(const std::string& name, const uint8_t* data, size_t size, Channel ch = Channel::Reliable);
  bool call(const std::string& name, const std::vector<uint8_t>& d, Channel ch = Channel::Reliable) { return call(name, d.data(), d.size(), ch); }
  uint64_t dropped_unknown = 0, received = 0;

 private:
  ReplicationClient& client_;
  std::unordered_map<uint32_t, Handler> handlers_;
};

}  // namespace ignis::net
