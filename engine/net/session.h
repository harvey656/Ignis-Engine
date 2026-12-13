// One object that runs a multiplayer session for an application (docs/NETWORKING.md): a UDP link, the host, replication, RPCs, and (optionally) client
// prediction and server-side lag compensation, driven by a single update(now).
//
//   server:  NetSession s(world, schema, {Mode::Server, ":7777", rules});     s.update(now) each frame
//   client:  NetSession s(world, schema, {Mode::Client, "10.0.0.5:7777", rules}); s.update(now) each frame
//
// A listen server is a Server session in a process that also renders and plays: its own player entity has NetIdentity.owner = 0.
#pragma once
#include <memory>
#include <string>

#include "net/lagcomp.h"
#include "net/nat.h"
#include "net/prediction.h"
#include "net/replication.h"
#include "net/rpc.h"
#include "scene/json.h"

namespace ignis::net {

// Replication rules from JSON ({"format":"ignis-net", "tick_rate":20, "interp_delay":0.1, "max_bytes_per_second":0, "components":[{"name":"Transform",
// "predicted":false, "all_fields":true, "fields":{"position":{"quant":0.01,"interp":"linear"}}}]}). Throws std::runtime_error on a bad document.
Rules rules_from_json(const json::Value& doc);
Rules rules_from_file(const std::string& path);
// Transform only: position on a 1 cm grid and interpolated, rotation interpolated with slerp.
Rules default_rules();

struct SessionOptions {
  enum class Mode : uint8_t { Server, Client };
  Mode mode = Mode::Server;
  std::string address;              // server: "[ip]:port" to bind (ip ignored); client: the server to connect to
  Rules rules = default_rules();
  Config host;                      // transport settings (protocol, max_clients, timeout, ...)
  Link* link = nullptr;             // use this link instead of a UDP socket (tests: SimNetwork); not owned
  std::string relay;                // "host:port" of an ignis_relay server: NAT traversal with relay fallback. A client's `address` is then the server's room code (see room_code())
  double lag_history = 1.0;         // server: seconds of positions kept for lag compensation (0 = off)
};

struct SessionStats {
  bool connected = false;
  double rtt = 0, loss = 0;
  double bytes_out_per_second = 0, bytes_in_per_second = 0;
  uint32_t clients = 0;
  uint32_t entities = 0;
  uint64_t snapshots = 0;
};

class NetSession {
 public:
  NetSession(World& world, const SceneSchema& schema, const SessionOptions& opt);
  ~NetSession();
  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }

  void update(double now);
  bool is_server() const { return server_ != nullptr; }
  uint32_t client_id() const { return client_ ? client_->client_id() : 0; }
  bool connected() const;
  Address local_address() const;
  std::string room_code() const { return nat_ && nat_->registered() ? std::to_string(nat_->id()) : std::string(); }   // with a relay: what clients connect to
  NatLink* nat() { return nat_.get(); }

  ReplicationServer* server() { return server_.get(); }
  ReplicationClient* client() { return client_.get(); }
  ServerRpc* server_rpc() { return srpc_.get(); }
  ClientRpc* client_rpc() { return crpc_.get(); }
  PredictionServer* prediction_server() { return pserver_.get(); }
  PredictionClient* prediction_client() { return pclient_.get(); }
  LagCompensator* lag() { return lag_.get(); }
  Host& host() { return *host_; }

  // Turns on prediction with `step` (the same function runs on the server and, predicted, on the clients). Needs a component declared with Rules::predict.
  void enable_prediction(StepFn step);
  // RPC on either side: a client calls the server (conn ignored); a server calls one client (conn) or every client (conn == 0).
  bool call(const std::string& name, const uint8_t* data, size_t size, uint32_t conn = 0, Channel ch = Channel::Reliable);
  void on_rpc(const std::string& name, std::function<void(uint32_t from, const uint8_t* data, size_t size)> fn);

  SessionStats stats() const;
  // Server: drops a client. Client: leaves the server.
  void kick(uint32_t conn) { if (host_) host_->disconnect(conn, last_ < 0 ? 0.0 : last_); }

 private:
  World& world_;
  std::string error_;
  std::unique_ptr<Link> own_link_;
  std::unique_ptr<NatLink> nat_;
  Link* link_ = nullptr;
  std::unique_ptr<Host> host_;
  std::unique_ptr<ReplicationServer> server_;
  std::unique_ptr<ReplicationClient> client_;
  std::unique_ptr<ServerRpc> srpc_;
  std::unique_ptr<ClientRpc> crpc_;
  std::unique_ptr<PredictionServer> pserver_;
  std::unique_ptr<PredictionClient> pclient_;
  std::unique_ptr<LagCompensator> lag_;
  Address target_;
  bool dialled_ = false;
  double last_ = -1;
  uint64_t bytes_out_ = 0, bytes_in_ = 0;
  double window_ = 0;
  SessionStats stats_;
};

}  // namespace ignis::net
