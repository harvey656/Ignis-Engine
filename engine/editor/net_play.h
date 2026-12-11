// Multiplayer testing inside the editor (docs/NETWORKING.md): while the scene plays, the document's world becomes the server (a listen server: scripts see
// net_mode() == Server) and a few headless "virtual clients" join it over a simulated network with adjustable latency, jitter and packet loss. They have worlds
// of their own, so what they mirror is exactly what a real player would see: the panel lists their traffic and how far their copy is from the server's, and the viewport
// can draw one client's view as ghosts. With `host_udp` the server listens on a real UDP port instead, for external `ignis_run --connect` clients.
#pragma once
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "editor/document.h"
#include "editor/physics_gizmos.h"
#include "net/session.h"

namespace ignis::editor {

struct NetPlayConfig {
  int clients = 2;                // virtual clients (0..8); ignored with host_udp
  double latency_ms = 40, jitter_ms = 5, loss_percent = 1;   // one way; applied to every path
  std::string rules_file;         // empty: net.json in the project folder if there is one, else Transform only
  bool host_udp = false;          // listen on a real UDP port instead of the virtual clients
  uint16_t port = 7777;
};

class NetPlay {
 public:
  // Throws std::runtime_error (bad rules, socket) with a message fit for the console.
  NetPlay(Document& doc, const NetPlayConfig& cfg);
  ~NetPlay();
  NetPlay(const NetPlay&) = delete;
  NetPlay& operator=(const NetPlay&) = delete;

  net::NetSession& server() { return *server_; }
  // Advances the simulated network and every session by `dt` seconds. Call before the simulation's tick.
  void update(double dt);
  // Live changes of the simulated network (virtual clients only).
  void set_conditions(double latency_ms, double jitter_ms, double loss_percent);
  const NetPlayConfig& config() const { return cfg_; }

  struct ClientInfo {
    uint32_t id = 0;
    bool connected = false;
    uint32_t entities = 0;          // entities mirrored in the client's world
    double rtt = 0, loss = 0;       // seconds, 0..1
    double bytes_in = 0;            // bytes per second
    double error = 0;               // mean distance between the client's copy of a replicated entity and the server's (metres)
    double max_error = 0;
    uint64_t snapshots = 0;
  };
  std::vector<ClientInfo> clients() const;
  struct Ghost { uint32_t net_id; float position[3]; };
  // The Transform positions of what virtual client `index` has mirrored.
  std::vector<Ghost> ghosts(size_t index) const;
  size_t client_count() const { return clients_.size(); }
  // Server traffic in bytes per second, one sample per half second, oldest first.
  const std::deque<float>& bandwidth_history() const { return history_; }
  const net::SessionStats server_stats() const { return server_->stats(); }
  double time() const { return now_; }

 private:
  struct VClient {
    World world;
    SceneSchema schema;
    std::unique_ptr<net::NetSession> session;
  };
  Document& doc_;
  NetPlayConfig cfg_;
  net::Rules rules_;
  std::unique_ptr<net::SimNetwork> net_;
  std::unique_ptr<net::NetSession> server_;
  std::vector<std::unique_ptr<VClient>> clients_;
  double now_ = 0, sample_at_ = 0;
  uint64_t last_bytes_ = 0;
  std::deque<float> history_;
};

// Draws a small box at each ghost (a client's view of the world).
void draw_net_ghosts(const std::vector<NetPlay::Ghost>& ghosts, LineSink& out, const float color[4]);

}  // namespace ignis::editor
