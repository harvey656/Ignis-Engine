#include "editor/lockstep_play.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace ignis::editor {

namespace {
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

LockstepPlay::Hidden::~Hidden() {
  session.reset();       // its callbacks point into rt
  if (rt) rt->shutdown();
  rt.reset();
  if (cworld) ignis_world_destroy(cworld);
}

LockstepPlay::LockstepPlay(Document& doc, const LockstepPlayConfig& cfg, const std::string& script_path) : doc_(doc), cfg_(cfg), script_(script_path) {
  cfg_.peers = std::clamp(cfg_.peers, 2, 8);
  cfg_.input_delay = std::clamp(cfg_.input_delay, 0, 30);
  cfg_.checksum_interval = std::clamp(cfg_.checksum_interval, 0, 600);
  if (script_.empty()) throw std::runtime_error("lockstep play needs a script (Project > Script): the simulation runs in the script");
  net_ = std::make_unique<net::SimNetwork>(11);
  set_conditions(cfg_.latency_ms, cfg_.jitter_ms, cfg_.loss_percent);
  net::P2POptions po;
  po.listen = ":8000";
  po.players = uint32_t(std::min(8, cfg_.peers + (cfg_.late_join ? 2 : 0)));
  po.min_players = uint32_t(cfg_.peers);
  po.late_join = cfg_.late_join;
  po.link = net_->create(8000);
  po.lockstep.rollback = cfg_.rollback;
  po.lockstep.input_delay = uint32_t(cfg_.input_delay);
  po.lockstep.checksum_interval = uint32_t(cfg_.checksum_interval);
  po.transport.timeout = 2.0;
  local_ = std::make_unique<net::P2PSession>(po);
  if (!local_->ok()) throw std::runtime_error(local_->error());
  build_hidden();   // copies the scene as it is now, before the simulation's script has started and added to it
}

LockstepPlay::~LockstepPlay() = default;

void LockstepPlay::set_conditions(double latency_ms, double jitter_ms, double loss_percent) {
  cfg_.latency_ms = latency_ms; cfg_.jitter_ms = jitter_ms; cfg_.loss_percent = loss_percent;
  if (!net_) return;
  net_->conditions().latency = latency_ms / 1000.0;
  net_->conditions().jitter = jitter_ms / 1000.0;
  net_->conditions().loss = loss_percent / 100.0;
}

void LockstepPlay::build_hidden() {
  SaveOptions so;
  so.allow_unschematized = true;
  so.skip_entities_with.push_back(doc_.terrain.chunk);
  try { scene_ = scene_to_string(doc_.world, doc_.schema, 0, so); } catch (const std::exception&) { scene_.clear(); }
  for (int i = 1; i < cfg_.peers; ++i) make_hidden(i);
  next_index_ = cfg_.peers;
}

void LockstepPlay::make_hidden(int i) {
  const std::string& scene = scene_;
  {
    auto h = std::make_unique<Hidden>();
    h->rng = uint32_t(i) * 2654435761u + 1;
    h->cworld = ignis_world_create();
    IgnisCore core{};
    ignis_world_register_core(h->cworld, &core);
    register_scene_components(cpp_world(h->cworld), cpp_schema(h->cworld));
    if (!scene.empty()) {
      try { scene_from_string(cpp_world(h->cworld), cpp_schema(h->cworld), scene); } catch (const std::exception&) {}
    }
    h->hs.assets = &h->assets;
    h->hs.cworld = h->cworld;
    fill_host(h->host, h->hs);
    h->rt = std::make_unique<ScriptRuntime>(h->cworld, h->host);
    h->rt->set_hot_reload(false);
    net::P2POptions jo;
    jo.join = "10.0.0.1:8000";
    jo.link = h->link = net_->create(uint16_t(8000 + i));
    jo.transport.timeout = 2.0;
    h->session = std::make_unique<net::P2PSession>(jo);
    host_bridge_p2p(h->hs, *h->session, *h->rt);
    std::string err;
    if (!h->rt->load(script_, &err)) throw std::runtime_error("peer " + std::to_string(i) + ": " + err);
    hidden_.push_back(std::move(h));
  }
}

bool LockstepPlay::add_late_joiner() {
  if (!cfg_.late_join || !local_ || local_->phase() != net::P2PSession::Phase::Running || next_index_ >= 8 || hidden_.size() + 1 >= local_->players()) return false;
  make_hidden(next_index_++);
  return true;
}

void LockstepPlay::update(double dt) {
  now_ += dt;
  net_->advance(now_);
  local_->update(now_);
  for (size_t i = 0; i < hidden_.size(); ++i) {
    Hidden& h = *hidden_[i];
    h.session->update(now_);
    IgnisInput in{};
    if (cfg_.bots) {
      if (now_ >= h.key_until) {   // a new random direction every 0.4 .. 1.2 s (or standing still)
        h.rng = h.rng * 1664525u + 1013904223u;
        h.key = (h.rng >> 24) % 5;
        h.rng = h.rng * 1664525u + 1013904223u;
        h.key_until = now_ + 0.4 + double((h.rng >> 16) & 0xFF) / 255.0 * 0.8;
      }
      if (h.key < 4) in.key_down[h.key] = 1;   // W A S D
    }
    h.rt->update(float(dt), in, nullptr);
  }
  net_->advance(now_);
}

std::vector<LockstepPlay::PeerInfo> LockstepPlay::peers() const {
  std::vector<PeerInfo> out;
  auto fill = [&](const net::P2PSession& s, bool local, bool cut) {
    PeerInfo p;
    p.slot = s.slot();
    p.local = local;
    p.cut = cut;
    p.phase = s.phase();
    if (const net::LockstepSession* ls = const_cast<net::P2PSession&>(s).lockstep()) {
      const net::LockstepStats st = ls->stats();
      p.frame = st.frame; p.confirmed = st.confirmed; p.stalls = st.frames_stalled; p.rollbacks = st.rollbacks; p.resimulated = st.resimulated;
      p.checks = st.checks; p.desynced = st.desynced; p.desync_frame = st.desync_frame;
    }
    double rtt = 0, loss = 0, sum = 0, ls = 0;
    int n = 0;
    for (uint32_t k = 0; k < s.players(); ++k)
      if (k != s.slot() && s.rtt_of(k, &rtt, &loss)) { sum += rtt; ls += loss; ++n; }
    p.rtt = n ? sum / n : 0; p.loss = n ? ls / n : 0;
    out.push_back(p);
  };
  if (local_) fill(*local_, true, false);
  for (auto& h : hidden_) if (h->session->phase() != net::P2PSession::Phase::Connecting) fill(*h->session, false, h->cut);
  std::sort(out.begin() + (out.empty() ? 0 : 1), out.end(), [](const PeerInfo& a, const PeerInfo& b) { return a.slot < b.slot; });
  for (PeerInfo& p : out) p.alive = local_ ? local_->alive(p.slot) || p.local : true;
  return out;
}

// Hidden peers join in the order their handshakes arrive, so the slot a peer ended up with is looked up, not assumed.
LockstepPlay::Hidden* LockstepPlay::hidden_at(uint32_t slot) const {
  for (auto& h : hidden_) if (h->session->phase() != net::P2PSession::Phase::Connecting && h->session->slot() == slot) return h.get();
  return nullptr;
}

void LockstepPlay::corrupt_checksum(uint32_t slot) {
  net::P2PSession* s = slot == 0 ? local_.get() : hidden_at(slot) ? hidden_at(slot)->session.get() : nullptr;
  if (s && s->lockstep()) s->lockstep()->corrupt_next_checksum();
}

void LockstepPlay::drop(uint32_t slot) {
  Hidden* hp = slot == 0 ? nullptr : hidden_at(slot);
  if (!hp) return;
  Hidden& h = *hp;
  h.cut = true;
  net::Address a = h.link->local();
  for (auto& o : hidden_) {
    net_->conditions(a, o->link->local()).loss = 1.0;
    net_->conditions(o->link->local(), a).loss = 1.0;
  }
  net::Address lo = local_->local_address();
  net_->conditions(a, lo).loss = 1.0;
  net_->conditions(lo, a).loss = 1.0;
}

}  // namespace ignis::editor
