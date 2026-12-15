#include "editor/net_play.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>

#include "editor/physics_gizmos.h"

namespace ignis::editor {

namespace {
// The component set of a Document (without the editor-only ones), so a client world understands whatever the rules replicate.
void register_scene_components(World& w, SceneSchema& s) {
  register_core_components(w, s);
  audio::register_audio_components(w, s);
  vfx::register_vfx_components(w, s);
  terrain::register_terrain_components(w, s);
  terrain::register_voxel_components(w, s);
  terrain::register_water_components(w, s);
  terrain::register_scatter_components(w, s);
  terrain::register_wind_components(w, s);
  sky::register_sky_components(w, s);
  nav::register_nav_components(w, s);
  ai::register_ai_components(w, s);
  net::register_net_components(w, s);
}
}  // namespace

NetPlay::NetPlay(Document& doc, const NetPlayConfig& cfg) : doc_(doc), cfg_(cfg) {
  cfg_.clients = std::clamp(cfg_.clients, 0, 8);
  namespace fs = std::filesystem;
  if (!cfg_.rules_file.empty()) rules_ = net::rules_from_file(cfg_.rules_file);
  else {
    const fs::path pp = doc.project_path();
    const fs::path candidate = pp.empty() ? fs::path("net.json") : pp.parent_path() / "net.json";
    std::error_code ec;
    rules_ = fs::exists(candidate, ec) ? net::rules_from_file(candidate.string()) : net::default_rules();
  }
  net::SessionOptions so;
  so.mode = net::SessionOptions::Mode::Server;
  so.rules = rules_;
  if (cfg_.host_udp) {
    so.address = ":" + std::to_string(cfg_.port);
  } else {
    net_ = std::make_unique<net::SimNetwork>(7);
    so.address = ":7000";
    so.link = net_->create(7000);
    set_conditions(cfg_.latency_ms, cfg_.jitter_ms, cfg_.loss_percent);
  }
  server_ = std::make_unique<net::NetSession>(doc.world, doc.schema, so);
  if (!server_->ok()) throw std::runtime_error(server_->error());
  if (!cfg_.host_udp) {
    for (int i = 0; i < cfg_.clients; ++i) {
      auto c = std::make_unique<VClient>();
      register_scene_components(c->world, c->schema);
      net::SessionOptions co;
      co.mode = net::SessionOptions::Mode::Client;
      co.address = "10.0.0.1:7000";
      co.link = net_->create(uint16_t(7001 + i));
      co.rules = rules_;
      c->session = std::make_unique<net::NetSession>(c->world, c->schema, co);
      if (!c->session->ok()) throw std::runtime_error(c->session->error());
      clients_.push_back(std::move(c));
    }
  }
}

NetPlay::~NetPlay() {
  // sessions before the worlds they point into
  for (auto& c : clients_) c->session.reset();
  server_.reset();
}

void NetPlay::set_conditions(double latency_ms, double jitter_ms, double loss_percent) {
  cfg_.latency_ms = latency_ms; cfg_.jitter_ms = jitter_ms; cfg_.loss_percent = loss_percent;
  if (!net_) return;
  net::SimConditions& c = net_->conditions();
  c.latency = std::max(0.0, latency_ms) / 1000.0;
  c.jitter = std::max(0.0, jitter_ms) / 1000.0;
  c.loss = std::clamp(loss_percent, 0.0, 90.0) / 100.0;
}

void NetPlay::update(double dt) {
  now_ += std::clamp(dt, 0.0, 0.1);
  if (net_) net_->advance(now_);
  server_->update(now_);
  for (auto& c : clients_) c->session->update(now_);
  if (net_) net_->advance(now_);
  if (now_ - sample_at_ >= 0.5) {
    const double span = now_ - sample_at_;
    sample_at_ = now_;
    const uint64_t bytes = server_->host().connections().empty() ? 0 : [&] {
      uint64_t total = 0;
      for (uint32_t id : server_->host().connections()) { net::Stats st; if (server_->host().stats(id, &st)) total += st.bytes_sent; }
      return total;
    }();
    history_.push_back(float(double(bytes - std::min(bytes, last_bytes_)) / std::max(span, 1e-3)));
    last_bytes_ = bytes;
    while (history_.size() > 120) history_.pop_front();
  }
}

std::vector<NetPlay::ClientInfo> NetPlay::clients() const {
  std::vector<ClientInfo> out;
  net::ReplicationServer* srv = server_->server();
  for (const auto& c : clients_) {
    ClientInfo i;
    i.id = c->session->client_id();
    i.connected = c->session->connected();
    const net::SessionStats s = c->session->stats();
    i.entities = s.entities;
    i.rtt = s.rtt; i.loss = s.loss;
    i.bytes_in = s.bytes_in_per_second;
    i.snapshots = s.snapshots;
    if (i.connected && srv) {
      double sum = 0;
      uint32_t n = 0;
      doc_.world.each<net::NetIdentity, Transform>([&](Entity, net::NetIdentity& id, Transform& t) {
        if (!id.net_id) return;
        const Entity m = c->session->client()->entity_of(id.net_id);
        if (!m.valid()) return;
        const Transform* mt = const_cast<World&>(c->world).get<Transform>(m);
        if (!mt) return;
        const double d = std::sqrt(double((t.position[0] - mt->position[0]) * (t.position[0] - mt->position[0]) + (t.position[1] - mt->position[1]) * (t.position[1] - mt->position[1]) +
                                          (t.position[2] - mt->position[2]) * (t.position[2] - mt->position[2])));
        sum += d; ++n;
        i.max_error = std::max(i.max_error, d);
      });
      i.error = n ? sum / n : 0;
    }
    out.push_back(i);
  }
  return out;
}

std::vector<NetPlay::Ghost> NetPlay::ghosts(size_t index) const {
  std::vector<Ghost> out;
  if (index >= clients_.size()) return out;
  VClient& c = *clients_[index];
  c.world.each<net::NetIdentity, Transform>([&](Entity, net::NetIdentity& id, Transform& t) {
    Ghost g{id.net_id, {t.position[0], t.position[1], t.position[2]}};
    out.push_back(g);
  });
  return out;
}

void draw_net_ghosts(const std::vector<NetPlay::Ghost>& ghosts, LineSink& out, const float color[4]) {
  const float h = 0.35f;
  for (const auto& g : ghosts) {
    const float* p = g.position;
    float c[8][3];
    for (int i = 0; i < 8; ++i) { c[i][0] = p[0] + ((i & 1) ? h : -h); c[i][1] = p[1] + ((i & 2) ? h : -h); c[i][2] = p[2] + ((i & 4) ? h : -h); }
    static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& k : e) out.line(c[k[0]], c[k[1]], color, 1.5f);
  }
}

}  // namespace ignis::editor
