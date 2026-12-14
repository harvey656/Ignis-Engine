#include "net/replication.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace ignis::net {

namespace {

constexpr uint8_t kMsgWelcome = 0, kMsgSnapshot = 1, kMsgReady = 2, kFirstAppMessage = 16;
constexpr uint32_t kNoEntity = 0xFFFFFFFFu;
constexpr size_t kMaxSamples = 48;

struct ByteW {
  std::vector<uint8_t> b;
  void u8(uint32_t v) { b.push_back(uint8_t(v)); }
  void u16(uint32_t v) { u8(v); u8(v >> 8); }
  void u32(uint32_t v) { u16(v & 0xFFFF); u16(v >> 16); }
  void bytes(const void* p, size_t n) { const auto* c = static_cast<const uint8_t*>(p); b.insert(b.end(), c, c + n); }
  void varint(uint32_t v) { while (v >= 0x80) { u8(uint8_t(v) | 0x80); v >>= 7; } u8(v); }
  void zigzag(int32_t v) { varint((uint32_t(v) << 1) ^ uint32_t(v >> 31)); }
  void patch16(size_t at, uint32_t v) { b[at] = uint8_t(v); b[at + 1] = uint8_t(v >> 8); }
};

struct ByteR {
  const uint8_t* p;
  size_t n, i = 0;
  bool bad = false;
  ByteR(const uint8_t* d, size_t size) : p(d), n(size) {}
  size_t left() const { return n - i; }
  uint32_t u8() { if (i + 1 > n) { bad = true; return 0; } return p[i++]; }
  uint32_t u16() { uint32_t a = u8(); return a | (u8() << 8); }
  uint32_t u32() { uint32_t a = u16(); return a | (u16() << 16); }
  const uint8_t* take(size_t k) { if (i + k > n) { bad = true; return nullptr; } const uint8_t* r = p + i; i += k; return r; }
  uint32_t varint() {
    uint32_t v = 0;
    for (int s = 0; s < 35; s += 7) { const uint32_t c = u8(); if (bad) return 0; v |= (c & 0x7F) << s; if (!(c & 0x80)) return v; }
    bad = true;
    return 0;
  }
  int32_t zigzag() { const uint32_t v = varint(); return int32_t(v >> 1) ^ -int32_t(v & 1); }
};

uint32_t type_size(FieldType t) {
  switch (t) {
    case FieldType::Bool: case FieldType::I8: case FieldType::U8: return 1;
    case FieldType::I16: case FieldType::U16: return 2;
    case FieldType::I32: case FieldType::U32: case FieldType::F32: case FieldType::Entity: return 4;
    default: return 8;
  }
}

}  // namespace

namespace detail {

struct FieldL {
  std::string name;
  FieldType type;
  uint32_t offset, count;       // in the component
  float quant = 0.f;
  Interp interp = Interp::None;
  uint32_t canon_offset = 0, canon_size = 0;   // in the entity's canonical state
  bool quantized() const { return type == FieldType::F32 && quant > 0.f; }
  uint32_t mem_size() const { return type == FieldType::String ? count : type_size(type) * count; }
};

struct CompL {
  std::string name;
  ComponentId id = kInvalidComponent;
  uint32_t size = 0;
  std::vector<FieldL> fields;
  uint32_t canon_offset = 0;    // start of this component's fields in the canonical state
  uint32_t first_field = 0;     // index into the flat field list
  bool predicted = false;
  std::vector<std::byte> defaults;
};

struct Layout {
  std::vector<CompL> comps;
  uint32_t canon_size = 0, field_count = 0, hash = 0;
  uint32_t identity_comp = 0;   // index of NetIdentity in comps (always 0)
  // interpolated fields flattened: (comp, field) and the offset of its floats in a sample
  struct IF { uint32_t comp, field, start, count; Interp mode; };
  std::vector<IF> interp;
  uint32_t sample_floats = 0;
};

void LayoutDeleter::operator()(Layout* l) const { delete l; }

static std::unique_ptr<Layout, LayoutDeleter> make_layout(World& world, const SceneSchema& schema, const Rules& rules) {
  std::unique_ptr<Layout, LayoutDeleter> L(new Layout);
  Rules all = rules;
  all.components.insert(all.components.begin(), Rules::Comp{"NetIdentity", {}, true});
  if (all.components.size() > 32) throw std::runtime_error("replication: at most 31 replicated components");
  for (const auto& rc : all.components) {
    const ComponentId id = schema.find(rc.component);
    if (id == kInvalidComponent) throw std::runtime_error("replication: unknown component '" + rc.component + "'");
    const auto* fields = schema.fields(id);
    CompL c;
    c.name = rc.component;
    c.id = id;
    c.size = world.info(id).size;
    c.predicted = rc.predicted;
    if (const auto* d = schema.defaults(id)) c.defaults = *d;
    std::vector<bool> used(rc.fields.size(), false);
    for (const FieldDesc& fd : *fields) {
      const FieldRule* rule = nullptr;
      for (size_t i = 0; i < rc.fields.size(); ++i)
        if (rc.fields[i].field == fd.name) { rule = &rc.fields[i]; used[i] = true; }
      if (!rule && !rc.all_fields) continue;
      FieldL f;
      f.name = fd.name; f.type = fd.type; f.offset = fd.offset; f.count = fd.count ? fd.count : 1;
      if (rule) {
        f.quant = fd.type == FieldType::F32 ? rule->quant : 0.f;
        f.interp = rule->interp;
        if ((rule->interp != Interp::None) && fd.type != FieldType::F32) throw std::runtime_error("replication: only float fields interpolate ('" + fd.name + "')");
        if (rule->interp == Interp::Slerp && f.count != 4) throw std::runtime_error("replication: slerp needs 4 floats ('" + fd.name + "')");
      }
      c.fields.push_back(std::move(f));
    }
    for (size_t i = 0; i < used.size(); ++i)
      if (!used[i]) throw std::runtime_error("replication: component '" + rc.component + "' has no field '" + rc.fields[i].field + "'");
    if (c.fields.size() > 32) throw std::runtime_error("replication: at most 32 replicated fields per component ('" + rc.component + "')");
    c.canon_offset = L->canon_size;
    c.first_field = L->field_count;
    for (FieldL& f : c.fields) {
      f.canon_size = f.type == FieldType::String ? f.count : (f.quantized() ? 4u : type_size(f.type)) * f.count;
      f.canon_offset = L->canon_size;
      L->canon_size += f.canon_size;
      ++L->field_count;
    }
    L->comps.push_back(std::move(c));
  }
  for (uint32_t ci = 0; ci < L->comps.size(); ++ci)
    for (uint32_t fi = 0; fi < L->comps[ci].fields.size(); ++fi) {
      const FieldL& f = L->comps[ci].fields[fi];
      if (f.interp == Interp::None) continue;
      L->interp.push_back({ci, fi, L->sample_floats, f.count, f.interp});
      L->sample_floats += f.count;
    }
  uint32_t h = 2166136261u;
  auto mix = [&](const void* p, size_t n) { for (size_t i = 0; i < n; ++i) { h ^= static_cast<const uint8_t*>(p)[i]; h *= 16777619u; } };
  for (const CompL& c : L->comps) {
    mix(c.name.data(), c.name.size());
    for (const FieldL& f : c.fields) { mix(f.name.data(), f.name.size()); mix(&f.type, 1); mix(&f.count, 4); mix(&f.quant, 4); }
  }
  L->hash = h;
  return L;
}

}  // namespace detail

using detail::CompL;
using detail::FieldL;
using detail::Layout;

ComponentId register_net_components(World& world, SceneSchema& schema) {
  return schema.add<NetIdentity>(world, "NetIdentity",
                                 {{"net_id", FieldType::U32, offsetof(NetIdentity, net_id), 1},
                                  {"owner", FieldType::U32, offsetof(NetIdentity, owner), 1},
                                  {"group", FieldType::U32, offsetof(NetIdentity, group), 1},
                                  {"priority", FieldType::F32, offsetof(NetIdentity, priority), 1},
                                  {"radius", FieldType::F32, offsetof(NetIdentity, radius), 1}});
}

namespace {

uint64_t key_of(Entity e) { return (uint64_t(e.index) << 32) | e.generation; }

// ---- canonical state <-> component memory ----------------------------------------------------------------------------------------------------

// `net_of` maps a local entity to its net id (server side).
void load_canon(const FieldL& f, const uint8_t* mem, uint8_t* canon, const std::function<uint32_t(Entity)>& net_of) {
  if (f.type == FieldType::String) {
    const size_t n = strnlen(reinterpret_cast<const char*>(mem), f.count);
    std::memset(canon, 0, f.count);
    std::memcpy(canon, mem, n);
  } else if (f.type == FieldType::Entity) {
    for (uint32_t i = 0; i < f.count; ++i) {
      Entity e;
      std::memcpy(&e, mem + i * sizeof(Entity), sizeof(Entity));
      const uint32_t id = e.valid() ? net_of(e) : kNoEntity;
      std::memcpy(canon + i * 4, &id, 4);
    }
  } else if (f.quantized()) {
    for (uint32_t i = 0; i < f.count; ++i) {
      float v;
      std::memcpy(&v, mem + i * 4, 4);
      const double q = std::isfinite(v) ? std::nearbyint(double(v) / f.quant) : 0.0;
      const int32_t qi = int32_t(std::clamp(q, -2147483000.0, 2147483000.0));
      std::memcpy(canon + i * 4, &qi, 4);
    }
  } else {
    std::memcpy(canon, mem, f.mem_size());
  }
}

void write_field(ByteW& w, const FieldL& f, const uint8_t* canon) {
  if (f.type == FieldType::String) {
    const size_t n = strnlen(reinterpret_cast<const char*>(canon), f.count);
    w.u8(uint32_t(std::min<size_t>(n, 255)));
    w.bytes(canon, std::min<size_t>(n, 255));
  } else if (f.quantized()) {
    for (uint32_t i = 0; i < f.count; ++i) { int32_t q; std::memcpy(&q, canon + i * 4, 4); w.zigzag(q); }
  } else {
    w.bytes(canon, f.canon_size);
  }
}

// Reads a field into canonical form.
bool read_field(ByteR& r, const FieldL& f, uint8_t* canon) {
  if (f.type == FieldType::String) {
    const uint32_t n = r.u8();
    const uint8_t* p = r.take(n);
    if (r.bad || n >= f.count) return false;
    std::memset(canon, 0, f.count);
    std::memcpy(canon, p, n);
  } else if (f.quantized()) {
    for (uint32_t i = 0; i < f.count; ++i) { const int32_t q = r.zigzag(); std::memcpy(canon + i * 4, &q, 4); }
  } else {
    const uint8_t* p = r.take(f.canon_size);
    if (r.bad) return false;
    std::memcpy(canon, p, f.canon_size);
  }
  return !r.bad;
}

struct PendingRef { Entity holder; uint32_t comp, field, index, net_id; };

// Canonical -> component memory (client side). Unresolved entity references are queued.
void store_canon(const FieldL& f, const uint8_t* canon, uint8_t* mem, Entity holder, uint32_t comp, uint32_t field,
                 const std::function<Entity(uint32_t)>& entity_of, std::vector<PendingRef>* pending) {
  if (f.type == FieldType::Entity) {
    for (uint32_t i = 0; i < f.count; ++i) {
      uint32_t id;
      std::memcpy(&id, canon + i * 4, 4);
      Entity e;
      if (id != kNoEntity) {
        e = entity_of(id);
        if (!e.valid()) pending->push_back({holder, comp, field, i, id});
      }
      std::memcpy(mem + i * sizeof(Entity), &e, sizeof(Entity));
    }
  } else if (f.quantized()) {
    for (uint32_t i = 0; i < f.count; ++i) {
      int32_t q;
      std::memcpy(&q, canon + i * 4, 4);
      const float v = float(double(q) * f.quant);
      std::memcpy(mem + i * 4, &v, 4);
    }
  } else {
    std::memcpy(mem, canon, f.mem_size());
  }
}

}  // namespace

// =====================================================================================================================================
// Server
// =====================================================================================================================================

struct ReplicationServer::Impl {
  struct SEnt {
    Entity e;
    uint32_t net_id = 0;
    uint32_t present = 0, present_tick = 0, spawn_tick = 0;
    std::vector<uint8_t> canon;
    std::vector<uint32_t> field_tick;
    bool seen = false;
    float pos[3] = {0, 0, 0};
    bool has_pos = false;
    uint32_t owner = 0, group = 0;
    float priority = 1.f, radius = 0.f;
  };
  struct CEnt { uint32_t acked = 0; float accum = 0; };
  struct Inflight { uint32_t tick = 0; std::vector<uint32_t> ents; std::vector<std::pair<uint32_t, uint32_t>> despawns; };
  struct Client {
    uint32_t id = 0;
    std::unordered_map<uint32_t, CEnt> known;
    std::map<uint32_t, uint32_t> pending_despawn;   // net id -> tick it was decided
    std::unordered_map<uint32_t, Inflight> inflight;
    float view[3] = {0, 0, 0};
    bool explicit_view = false;
    uint32_t groups = ~0u, input_ack = 0;
    double credit = 0;
    bool ready = false;   // the client has the Welcome (snapshots sent earlier would be dropped yet acknowledged)
    ReplicationStats st;
    uint64_t bytes_window = 0;
    double window_start = 0;
  };

  ReplicationServer& S;
  std::unique_ptr<Layout, detail::LayoutDeleter> L;
  ComponentId transform_id = kInvalidComponent;
  uint32_t transform_pos_offset = 0;
  std::unordered_map<uint32_t, SEnt> ents;
  std::unordered_map<uint64_t, uint32_t> net_of_entity;
  std::unordered_map<uint8_t, TypeHandler> handlers;
  uint32_t next_net_id = 1;
  std::map<uint32_t, Client> clients;
  double now = 0, next_tick = 0, last_update = 0;
  bool started = false;

  explicit Impl(ReplicationServer& s) : S(s) {}

  Client* client(uint32_t id) { auto it = clients.find(id); return it == clients.end() ? nullptr : &it->second; }

  void on_event(Event& e) {
    switch (e.type) {
      case Event::Type::Connected: {
        Client c;
        c.id = e.conn;
        clients[e.conn] = std::move(c);
        ByteW w;
        w.u8(kMsgWelcome); w.u32(e.conn); w.u32(L->hash); w.u32(S.tick_);
        const float tr = float(S.rules_.tick_rate);
        w.bytes(&tr, 4);
        S.host_.send(e.conn, Channel::Reliable, w.b);
        if (S.on_connect) S.on_connect(e.conn);
        break;
      }
      case Event::Type::Disconnected:
        clients.erase(e.conn);
        if (S.on_disconnect) S.on_disconnect(e.conn);
        break;
      case Event::Type::Message:
        if (e.data.empty()) break;
        if (e.data[0] == kMsgReady) { if (Client* c = client(e.conn)) c->ready = true; break; }
        if (e.data[0] < kFirstAppMessage) break;
        if (auto h = handlers.find(e.data[0]); h != handlers.end()) { h->second(e.conn, e.channel, e.data.data(), e.data.size()); break; }
        if (S.on_message) S.on_message(e.conn, e.channel, e.data.data(), e.data.size());
        break;
      case Event::Type::Acked: on_ack(e.conn, e.tag, true); break;
      case Event::Type::Lost: on_ack(e.conn, e.tag, false); break;
    }
  }

  void on_ack(uint32_t conn, uint32_t tag, bool acked) {
    Client* c = client(conn);
    if (!c) return;
    auto it = c->inflight.find(tag);
    if (it == c->inflight.end()) return;
    if (acked) {
      for (uint32_t id : it->second.ents) {
        auto k = c->known.find(id);
        if (k != c->known.end()) k->second.acked = std::max(k->second.acked, it->second.tick);
      }
      for (auto& d : it->second.despawns) {
        auto p = c->pending_despawn.find(d.first);
        if (p != c->pending_despawn.end() && p->second == d.second) c->pending_despawn.erase(p);
      }
    }
    c->inflight.erase(it);
  }

  // ---- capture ---------------------------------------------------------------------------------------------------------------------------
  void capture(uint32_t tick) {
    for (auto& kv : ents) kv.second.seen = false;
    World& W = S.world_;
    const ComponentId idc = L->comps[0].id;
    std::vector<Entity> list;
    W.each<NetIdentity>([&](Entity e, NetIdentity& id) {
      if (!id.net_id) id.net_id = next_net_id++;
      list.push_back(e);
    });
    net_of_entity.clear();
    for (Entity e : list) net_of_entity[key_of(e)] = static_cast<NetIdentity*>(W.get_raw(e, idc))->net_id;
    auto net_of = [&](Entity e) -> uint32_t { auto it = net_of_entity.find(key_of(e)); return it == net_of_entity.end() ? kNoEntity : it->second; };
    std::vector<uint8_t> canon(L->canon_size);
    for (Entity e : list) {
      const NetIdentity* idn = static_cast<NetIdentity*>(W.get_raw(e, idc));
      const uint32_t nid = idn->net_id;
      auto [it, fresh] = ents.try_emplace(nid);
      SEnt& s = it->second;
      if (fresh || s.e != e) {
        s = SEnt();
        s.e = e; s.net_id = nid; s.spawn_tick = tick; s.present_tick = tick;
        s.canon.assign(L->canon_size, 0);
        s.field_tick.assign(L->field_count, tick);
      }
      s.seen = true;
      s.owner = idn->owner; s.group = idn->group; s.priority = idn->priority; s.radius = idn->radius;
      uint32_t present = 0;
      std::fill(canon.begin(), canon.end(), 0);
      for (uint32_t ci = 0; ci < L->comps.size(); ++ci) {
        const CompL& c = L->comps[ci];
        if (!W.has_raw(e, c.id)) continue;
        present |= 1u << ci;
        const auto* mem = static_cast<const uint8_t*>(W.get_raw(e, c.id));
        for (const FieldL& f : c.fields) load_canon(f, mem + f.offset, canon.data() + f.canon_offset, net_of);
      }
      if (present != s.present) { s.present = present; s.present_tick = tick; }
      for (uint32_t ci = 0; ci < L->comps.size(); ++ci) {
        const CompL& c = L->comps[ci];
        for (uint32_t fi = 0; fi < c.fields.size(); ++fi) {
          const FieldL& f = c.fields[fi];
          uint8_t* cur = s.canon.data() + f.canon_offset;
          if (!(present >> ci & 1)) { std::memset(cur, 0, f.canon_size); continue; }
          if (std::memcmp(cur, canon.data() + f.canon_offset, f.canon_size) != 0) {
            std::memcpy(cur, canon.data() + f.canon_offset, f.canon_size);
            s.field_tick[c.first_field + fi] = tick;
          }
        }
      }
      s.has_pos = false;
      if (transform_id != kInvalidComponent && W.has_raw(e, transform_id)) {
        std::memcpy(s.pos, static_cast<const uint8_t*>(W.get_raw(e, transform_id)) + transform_pos_offset, 12);
        s.has_pos = true;
      }
    }
    for (auto it = ents.begin(); it != ents.end();) {
      if (!it->second.seen) it = ents.erase(it);
      else ++it;
    }
  }

  // ---- relevancy -------------------------------------------------------------------------------------------------------------------------
  bool is_relevant(Client& c, const SEnt& s, bool already_known) {
    if (s.owner == c.id) return true;
    if (S.relevant) return S.relevant(c.id, s.e);
    if (s.group && !(c.groups >> (s.group & 31) & 1)) return false;
    if (s.radius <= 0.f || !s.has_pos) return true;
    float v[3] = {c.view[0], c.view[1], c.view[2]};
    const float r = s.radius * (already_known ? 1.1f : 1.f);
    const float dx = s.pos[0] - v[0], dy = s.pos[1] - v[1], dz = s.pos[2] - v[2];
    return dx * dx + dy * dy + dz * dz <= r * r;
  }

  void update_view(Client& c) {
    if (c.explicit_view) return;
    for (auto& kv : ents)
      if (kv.second.owner == c.id && kv.second.has_pos) { std::memcpy(c.view, kv.second.pos, 12); return; }
  }

  // ---- send ------------------------------------------------------------------------------------------------------------------------------
  void write_record(ByteW& w, const SEnt& s, uint32_t acked, bool spawn, uint32_t client_id) {
    w.u32(s.net_id);
    w.u8(spawn ? 1 : 0);
    w.u32(s.present);
    uint32_t changed = 0;
    std::vector<uint32_t> masks(L->comps.size(), 0);
    for (uint32_t ci = 0; ci < L->comps.size(); ++ci) {
      if (!(s.present >> ci & 1)) continue;
      const CompL& c = L->comps[ci];
      const bool comp_new = spawn || s.present_tick > acked || (c.predicted && s.owner == client_id);
      for (uint32_t fi = 0; fi < c.fields.size(); ++fi)
        if (comp_new || s.field_tick[c.first_field + fi] > acked) masks[ci] |= 1u << fi;
      if (masks[ci]) changed |= 1u << ci;
    }
    w.u32(changed);
    for (uint32_t ci = 0; ci < L->comps.size(); ++ci) {
      if (!(changed >> ci & 1)) continue;
      const CompL& c = L->comps[ci];
      w.u32(masks[ci]);
      for (uint32_t fi = 0; fi < c.fields.size(); ++fi)
        if (masks[ci] >> fi & 1) write_field(w, c.fields[fi], s.canon.data() + c.fields[fi].canon_offset);
    }
  }

  bool is_dirty(const SEnt& s, uint32_t acked, uint32_t client_id) const {
    if (acked == 0 || s.present_tick > acked) return true;
    if (s.owner == client_id)
      for (uint32_t ci = 0; ci < L->comps.size(); ++ci) if (L->comps[ci].predicted && (s.present >> ci & 1)) return true;
    for (uint32_t t : s.field_tick) if (t > acked) return true;
    return false;
  }

  void send_to(Client& c, uint32_t tick, double dt) {
    if (!c.ready) return;
    update_view(c);
    const size_t cap = std::min<size_t>(S.rules_.max_snapshot_bytes, S.host_.config().mtu > 64 ? S.host_.config().mtu - 64 : 256);
    if (S.rules_.max_bytes_per_second > 0) {
      c.credit = std::min(c.credit + S.rules_.max_bytes_per_second * dt, S.rules_.max_bytes_per_second * 0.25 + double(cap));
      if (c.credit <= 0) return;
    }
    const bool limited = S.rules_.max_bytes_per_second > 0;
    // relevancy transitions
    for (auto& kv : ents) {
      const SEnt& s = kv.second;
      auto k = c.known.find(s.net_id);
      const bool rel = is_relevant(c, s, k != c.known.end());
      if (rel && k == c.known.end()) { c.known[s.net_id]; c.pending_despawn.erase(s.net_id); }
      else if (!rel && k != c.known.end()) { c.known.erase(k); c.pending_despawn[s.net_id] = tick; }
    }
    for (auto it = c.known.begin(); it != c.known.end();) {
      if (!ents.count(it->first)) { c.pending_despawn[it->first] = tick; it = c.known.erase(it); }
      else ++it;
    }
    // candidates ordered by accumulated priority
    struct Cand { uint32_t id; float key; };
    std::vector<Cand> cands;
    for (auto& kv : c.known) {
      const SEnt& s = ents[kv.first];
      if (!is_dirty(s, kv.second.acked, c.id)) continue;
      kv.second.accum += std::max(s.priority, 0.001f);
      cands.push_back({kv.first, kv.second.accum + (kv.second.acked == 0 ? 1e6f : 0.f)});
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.key != b.key ? a.key > b.key : a.id < b.id; });
    size_t next = 0;
    bool despawns_left = !c.pending_despawn.empty();
    for (int msg = 0; msg < S.rules_.max_messages_per_tick && (next < cands.size() || despawns_left); ++msg) {
      if (limited && c.credit <= 0) break;
      // with a byte budget, messages are sized to the credit so the highest priorities go first every tick (the first record may overdraw it)
      const size_t limit = limited ? std::min(cap, size_t(c.credit)) : cap;
      ByteW w;
      w.u8(kMsgSnapshot); w.u32(tick); w.u32(c.input_ack);
      Inflight inf;
      inf.tick = tick;
      const size_t dpos = w.b.size();
      w.u16(0);
      uint32_t nd = 0;
      for (auto& d : c.pending_despawn) {
        if (nd >= 48) break;
        if (w.b.size() + 8 > cap) break;
        w.u32(d.first); w.u32(d.second);
        inf.despawns.push_back(d);
        ++nd;
      }
      despawns_left = c.pending_despawn.size() > nd;
      w.patch16(dpos, nd);
      const size_t epos = w.b.size();
      w.u16(0);
      uint32_t ne = 0;
      for (; next < cands.size(); ++next) {
        const SEnt& s = ents[cands[next].id];
        CEnt& ce = c.known[s.net_id];
        ByteW rec;
        write_record(rec, s, ce.acked, ce.acked == 0, c.id);
        if (w.b.size() + rec.b.size() > cap) {
          if (ne == 0 && nd == 0 && rec.b.size() + 16 > cap) { ce.accum = 0; continue; }   // never fits: skipped
          break;
        }
        if (w.b.size() + rec.b.size() > limit && (ne > 0 || nd > 0)) break;
        w.bytes(rec.b.data(), rec.b.size());
        inf.ents.push_back(s.net_id);
        ce.accum = 0;
        ++ne;
        if (ce.acked == 0) ++c.st.spawns_sent;
      }
      w.patch16(epos, ne);
      if (ne == 0 && nd == 0) break;
      const uint32_t tag = S.host_.send_tracked(c.id, Channel::Unreliable, w.b.data(), w.b.size());
      if (!tag) break;
      c.inflight[tag] = std::move(inf);
      c.st.snapshots_sent++; c.st.snapshot_bytes += w.b.size(); c.st.records_sent += ne; c.st.despawns_sent += nd;
      c.bytes_window += w.b.size();
      S.stats_.snapshots_sent++; S.stats_.snapshot_bytes += w.b.size(); S.stats_.records_sent += ne; S.stats_.despawns_sent += nd;
      if (S.rules_.max_bytes_per_second > 0) c.credit -= double(w.b.size());
    }
    // forget in-flight datagrams that were never reported (cannot be acked any more)
    if (c.inflight.size() > 256) c.inflight.clear();
    c.st.entities = uint32_t(c.known.size());
    c.st.known = c.st.entities;
    if (now - c.window_start >= 1.0) {
      c.st.bytes_per_second = c.bytes_window / (now - c.window_start);
      c.bytes_window = 0; c.window_start = now;
    }
  }
};

ReplicationServer::ReplicationServer(Host& host, World& world, const SceneSchema& schema, const Rules& rules)
    : host_(host), world_(world), rules_(rules), impl_(new Impl(*this)) {
  impl_->L = detail::make_layout(world, schema, rules);
  const ComponentId t = schema.find("Transform");
  if (t != kInvalidComponent) {
    if (const auto* fields = schema.fields(t))
      for (const FieldDesc& f : *fields)
        if (f.name == "position") { impl_->transform_id = t; impl_->transform_pos_offset = f.offset; }
  }
}
ReplicationServer::~ReplicationServer() = default;

void ReplicationServer::update(double now) {
  Impl& I = *impl_;
  host_.update(now);
  Event e;
  while (host_.poll(&e)) I.on_event(e);
  const double dt = 1.0 / rules_.tick_rate;
  if (!I.started) { I.started = true; I.next_tick = now; }
  int guard = 0;
  while (now >= I.next_tick && guard++ < 4) {
    I.next_tick += dt;
    I.now = now;
    ++tick_;
    I.capture(tick_);
    stats_.entities = uint32_t(I.ents.size());
    for (auto& kv : I.clients) I.send_to(kv.second, tick_, dt);
  }
  if (now >= I.next_tick) I.next_tick = now + dt;   // far behind: do not try to catch up
  host_.update(now);   // flush what we just queued
}

void ReplicationServer::set_view(uint32_t conn, const float p[3]) {
  if (auto* c = impl_->client(conn)) { std::memcpy(c->view, p, 12); c->explicit_view = true; }
}
void ReplicationServer::set_groups(uint32_t conn, uint32_t mask) { if (auto* c = impl_->client(conn)) c->groups = mask; }
void ReplicationServer::set_input_ack(uint32_t conn, uint32_t v) { if (auto* c = impl_->client(conn)) c->input_ack = v; }
void ReplicationServer::handle(uint8_t type, TypeHandler fn) { impl_->handlers[type] = std::move(fn); }
Entity ReplicationServer::owned_entity(uint32_t conn) const {
  for (auto& kv : impl_->ents) if (kv.second.owner == conn && conn != 0) return kv.second.e;
  return Entity{};
}
Entity ReplicationServer::entity_of(uint32_t id) const { auto it = impl_->ents.find(id); return it == impl_->ents.end() ? Entity{} : it->second.e; }
uint32_t ReplicationServer::net_id_of(Entity e) const { auto it = impl_->net_of_entity.find(key_of(e)); return it == impl_->net_of_entity.end() ? 0 : it->second; }
bool ReplicationServer::client_stats(uint32_t conn, ReplicationStats* out) const {
  auto it = impl_->clients.find(conn);
  if (it == impl_->clients.end()) return false;
  if (out) *out = it->second.st;
  return true;
}

// =====================================================================================================================================
// Client
// =====================================================================================================================================

struct ReplicationClient::Impl {
  struct Sample { double time; std::vector<float> v; };
  struct CEnt {
    Entity e;
    uint32_t tick = 0;
    bool predicted = false;
    std::vector<Sample> samples;
  };
  ReplicationClient& C;
  std::unique_ptr<Layout, detail::LayoutDeleter> L;
  std::unordered_map<uint32_t, CEnt> ents;
  std::unordered_map<uint64_t, uint32_t> net_of_entity;
  std::unordered_map<uint32_t, uint32_t> tombstones;   // net id -> despawn tick
  uint32_t last_prune = 0;
  std::unordered_map<uint8_t, TypeHandler> handlers;
  bool owned_applied = false;
  std::vector<PendingRef> pending;
  double last_update = 0, bytes_mark = 0;
  bool have_clock = false;
  uint64_t window_bytes = 0;
  double window_start = 0;
  uint32_t protocol_hash_seen = 0;

  explicit Impl(ReplicationClient& c) : C(c) {}

  Entity entity_of(uint32_t id) const { auto it = ents.find(id); return it == ents.end() ? Entity{} : it->second.e; }

  void on_event(Event& e) {
    switch (e.type) {
      case Event::Type::Connected: C.conn_ = e.conn; break;
      case Event::Type::Disconnected:
        C.welcomed_ = false;
        clear();
        if (C.on_disconnect) C.on_disconnect(e.reason);
        break;
      case Event::Type::Message: on_message(e); break;
      default: break;
    }
  }

  void clear() {
    if (C.on_despawn) for (auto& kv : ents) C.on_despawn(kv.second.e);
    for (auto& kv : ents) if (C.world_.alive(kv.second.e)) C.world_.destroy(kv.second.e);
    ents.clear(); net_of_entity.clear(); tombstones.clear(); pending.clear(); last_prune = 0;
    have_clock = false;
  }

  void on_message(Event& e) {
    if (e.data.empty()) return;
    const uint8_t type = e.data[0];
    ByteR r(e.data.data() + 1, e.data.size() - 1);
    if (type == kMsgWelcome) {
      const uint32_t id = r.u32(), hash = r.u32(), tick = r.u32();
      const uint8_t* tr = r.take(4);
      if (r.bad) return;
      float rate;
      std::memcpy(&rate, tr, 4);
      if (hash != L->hash || std::fabs(double(rate) - C.rules_.tick_rate) > 1e-3) {
        C.mismatch_ = true;
        C.host_.disconnect(C.conn_, last_update);
        return;
      }
      C.client_id_ = id;
      C.server_tick_ = tick;
      C.welcomed_ = true;
      const uint8_t ready = kMsgReady;
      C.host_.send(C.conn_, Channel::Reliable, &ready, 1);
      if (C.on_welcome) C.on_welcome();
    } else if (type == kMsgSnapshot) {
      if (!C.welcomed_) return;
      apply_snapshot(r, e.data.size());
    } else if (type >= kFirstAppMessage) {
      if (auto h = handlers.find(type); h != handlers.end()) { h->second(e.channel, e.data.data(), e.data.size()); return; }
      if (C.on_message) C.on_message(e.channel, e.data.data(), e.data.size());
    }
  }

  // A despawn is remembered this long so that records older than it (late or reordered snapshots) cannot bring the entity back; snapshots older than that are
  // dropped whole, which makes forgetting safe. Without the limit the client would keep every despawn of a session.
  static constexpr double kTombstoneSeconds = 10.0;
  uint32_t tombstone_ticks() const { return std::max<uint32_t>(2, uint32_t(kTombstoneSeconds * C.rules_.tick_rate)); }

  void prune_tombstones() {
    if (C.server_tick_ <= tombstone_ticks()) return;
    const uint32_t oldest = C.server_tick_ - tombstone_ticks();
    for (auto it = tombstones.begin(); it != tombstones.end();) {
      if (it->second < oldest) it = tombstones.erase(it);
      else ++it;
    }
  }

  void apply_snapshot(ByteR& r, size_t bytes) {
    const uint32_t tick = r.u32(), input_ack = r.u32();
    if (r.bad) return;
    if (uint64_t(tick) + tombstone_ticks() < C.server_tick_) { C.stats_.snapshots_too_old++; return; }
    const uint32_t nd = r.u16();
    C.stats_.snapshots_received++;
    C.stats_.bytes_received += bytes;
    window_bytes += bytes;
    for (uint32_t i = 0; i < nd && !r.bad; ++i) {
      const uint32_t id = r.u32(), dtick = r.u32();
      if (r.bad) return;
      auto it = ents.find(id);
      uint32_t& tomb = tombstones[id];
      tomb = std::max(tomb, dtick);
      if (it != ents.end() && it->second.tick <= dtick) destroy(it);
    }
    const uint32_t ne = r.u16();
    owned_applied = false;
    for (uint32_t i = 0; i < ne && !r.bad; ++i)
      if (!apply_record(r, tick)) return;
    if (r.bad) return;
    const bool newest = tick >= C.server_tick_;
    if (newest) { C.server_tick_ = tick; C.input_ack_ = input_ack; }
    if (newest && tick - last_prune >= 64) { prune_tombstones(); last_prune = tick; }   // every 64 ticks is plenty
    C.stats_.tombstones = uint32_t(tombstones.size());
    resolve_pending();
    // clock: follow the newest snapshot's time
    const double target = tick / C.rules_.tick_rate;
    if (!have_clock || std::fabs(target - C.clock_) > 0.25) { C.clock_ = target; have_clock = true; }
    else C.clock_ += (target - C.clock_) * 0.1;
    C.stats_.entities = uint32_t(ents.size());
    if (newest && C.on_snapshot) C.on_snapshot(tick, input_ack, owned_applied);
  }

  void destroy(std::unordered_map<uint32_t, CEnt>::iterator it) {
    if (C.on_despawn) C.on_despawn(it->second.e);
    net_of_entity.erase(key_of(it->second.e));
    if (C.world_.alive(it->second.e)) C.world_.destroy(it->second.e);
    ents.erase(it);
  }

  bool apply_record(ByteR& r, uint32_t tick) {
    const uint32_t nid = r.u32(), flags = r.u8(), present = r.u32(), changed = r.u32();
    if (r.bad) return false;
    World& W = C.world_;
    const bool spawn = flags & 1;
    // parse into a scratch first: a stale or unknown record must still be skipped correctly
    struct FieldVal { uint32_t comp, field; std::vector<uint8_t> canon; };
    std::vector<FieldVal> vals;
    for (uint32_t ci = 0; ci < L->comps.size(); ++ci) {
      if (!(changed >> ci & 1)) continue;
      const uint32_t mask = r.u32();
      const CompL& c = L->comps[ci];
      for (uint32_t fi = 0; fi < c.fields.size(); ++fi) {
        if (!(mask >> fi & 1)) continue;
        FieldVal v{ci, fi, std::vector<uint8_t>(c.fields[fi].canon_size)};
        if (!read_field(r, c.fields[fi], v.canon.data())) return false;
        vals.push_back(std::move(v));
      }
      if (r.bad) return false;
    }
    bool created = false;
    auto it = ents.find(nid);
    auto tomb = tombstones.find(nid);
    if (tomb != tombstones.end() && tomb->second > tick) { C.stats_.records_stale++; return true; }
    if (it == ents.end()) {
      if (!spawn) { C.stats_.records_stale++; return true; }   // an update for something we do not have (the spawn will be resent)
      CEnt ce;
      ce.e = W.create();
      auto [ins, ok] = ents.emplace(nid, std::move(ce));
      it = ins;
      net_of_entity[key_of(it->second.e)] = nid;
      it->second.tick = 0;
      add_components(it->second.e, present, nid);
      created = true;
    } else if (tick < it->second.tick) {
      C.stats_.records_stale++;
      return true;
    }
    CEnt& ce = it->second;
    ce.tick = tick;
    // components appearing / disappearing
    for (uint32_t ci = 1; ci < L->comps.size(); ++ci) {
      const bool want = present >> ci & 1, have = W.has_raw(ce.e, L->comps[ci].id);
      if (want && !have) add_default(ce.e, ci);
      else if (!want && have) W.remove_raw(ce.e, L->comps[ci].id);
    }
    auto entity_of_fn = [&](uint32_t id) { return entity_of(id); };
    for (const FieldVal& v : vals) {
      const CompL& c = L->comps[v.comp];
      if (!W.has_raw(ce.e, c.id)) continue;
      auto* mem = static_cast<uint8_t*>(W.get_raw(ce.e, c.id));
      const FieldL& f = c.fields[v.field];
      store_canon(f, v.canon.data(), mem + f.offset, ce.e, v.comp, v.field, entity_of_fn, &pending);
    }
    if (auto* idn = W.get<NetIdentity>(ce.e)) { idn->net_id = nid; if (idn->owner == C.client_id_ && C.client_id_) {
        owned_applied = true;
        if (std::any_of(L->comps.begin(), L->comps.end(), [](const CompL& c) { return c.predicted; })) ce.predicted = true;
      }
    }
    // interpolation sample of this entity's state at the snapshot time
    if (L->sample_floats) {
      Sample s{tick / C.rules_.tick_rate, std::vector<float>(L->sample_floats, 0.f)};
      for (const auto& f : L->interp) {
        const CompL& c = L->comps[f.comp];
        if (!W.has_raw(ce.e, c.id)) continue;
        std::memcpy(s.v.data() + f.start, static_cast<const uint8_t*>(W.get_raw(ce.e, c.id)) + c.fields[f.field].offset, f.count * 4);
      }
      if (ce.samples.empty() || ce.samples.back().time < s.time) ce.samples.push_back(std::move(s));
      else {
        auto pos = std::lower_bound(ce.samples.begin(), ce.samples.end(), s.time, [](const Sample& a, double t) { return a.time < t; });
        if (pos == ce.samples.end() || pos->time != s.time) ce.samples.insert(pos, std::move(s));
      }
      if (ce.samples.size() > kMaxSamples) ce.samples.erase(ce.samples.begin());
    }
    C.stats_.records_applied++;
    if (created && C.on_spawn) C.on_spawn(ce.e);
    return true;
  }

  void add_default(Entity e, uint32_t ci) {
    const CompL& c = L->comps[ci];
    C.world_.add_raw(e, c.id, c.defaults.empty() ? nullptr : c.defaults.data());
  }
  void add_components(Entity e, uint32_t present, uint32_t nid) {
    for (uint32_t ci = 0; ci < L->comps.size(); ++ci)
      if (present >> ci & 1) add_default(e, ci);
    if (!(present & 1)) add_default(e, 0);
    if (auto* idn = C.world_.get<NetIdentity>(e)) idn->net_id = nid;
  }

  void resolve_pending() {
    if (pending.empty()) return;
    World& W = C.world_;
    std::vector<PendingRef> keep;
    for (const PendingRef& p : pending) {
      Entity target = entity_of(p.net_id);
      const CompL& c = L->comps[p.comp];
      if (!W.alive(p.holder) || !W.has_raw(p.holder, c.id)) continue;
      if (!target.valid()) { keep.push_back(p); continue; }
      auto* mem = static_cast<uint8_t*>(W.get_raw(p.holder, c.id));
      std::memcpy(mem + c.fields[p.field].offset + p.index * sizeof(Entity), &target, sizeof(Entity));
    }
    pending.swap(keep);
    if (pending.size() > 4096) pending.clear();
  }

  void interpolate() {
    if (!L->sample_floats || !have_clock) return;
    World& W = C.world_;
    const double t = C.clock_ - C.rules_.interp_delay;
    std::vector<float> out(L->sample_floats);
    for (auto& kv : ents) {
      CEnt& ce = kv.second;
      if (ce.samples.empty()) continue;
      while (ce.samples.size() > 2 && ce.samples[1].time < t - 1.0) ce.samples.erase(ce.samples.begin());
      if (ce.predicted || !W.alive(ce.e)) continue;
      const Sample* a = &ce.samples.front();
      const Sample* b = a;
      float k = 0.f;
      if (t >= ce.samples.back().time) a = b = &ce.samples.back();
      else if (t > a->time) {
        for (size_t i = 1; i < ce.samples.size(); ++i)
          if (ce.samples[i].time >= t) { a = &ce.samples[i - 1]; b = &ce.samples[i]; break; }
        k = float((t - a->time) / (b->time - a->time));
      }
      for (const auto& f : L->interp) {
        const CompL& c = L->comps[f.comp];
        if (!W.has_raw(ce.e, c.id)) continue;
        auto* dst = reinterpret_cast<float*>(static_cast<uint8_t*>(W.get_raw(ce.e, c.id)) + c.fields[f.field].offset);
        const float* pa = a->v.data() + f.start;
        const float* pb = b->v.data() + f.start;
        if (f.mode == Interp::Slerp) {
          float d = pa[0] * pb[0] + pa[1] * pb[1] + pa[2] * pb[2] + pa[3] * pb[3];
          float q[4];
          const float sgn = d < 0 ? -1.f : 1.f;
          d = std::fabs(d);
          float wa = 1.f - k, wb = k;
          if (d < 0.9995f) {
            const float th = std::acos(std::min(d, 1.f)), sn = std::sin(th);
            wa = std::sin((1.f - k) * th) / sn;
            wb = std::sin(k * th) / sn;
          }
          float len = 0.f;
          for (int i = 0; i < 4; ++i) { q[i] = wa * pa[i] + wb * sgn * pb[i]; len += q[i] * q[i]; }
          len = std::sqrt(len);
          for (int i = 0; i < 4; ++i) dst[i] = len > 0 ? q[i] / len : pa[i];
        } else {
          for (uint32_t i = 0; i < f.count; ++i) dst[i] = pa[i] + (pb[i] - pa[i]) * k;
        }
      }
    }
  }
};

ReplicationClient::ReplicationClient(Host& host, World& world, const SceneSchema& schema, const Rules& rules)
    : host_(host), world_(world), rules_(rules), impl_(new Impl(*this)) {
  impl_->L = detail::make_layout(world, schema, rules);
}
ReplicationClient::~ReplicationClient() = default;

void ReplicationClient::update(double now) {
  Impl& I = *impl_;
  const double dt = I.have_clock ? std::max(0.0, now - I.last_update) : 0.0;
  I.last_update = now;
  clock_ += dt;
  host_.update(now);
  Event e;
  while (host_.poll(&e)) I.on_event(e);
  I.interpolate();
  stats_.entities = uint32_t(I.ents.size());
  if (now - I.window_start >= 1.0) {
    stats_.bytes_per_second = I.window_bytes / (now - I.window_start);
    I.window_bytes = 0; I.window_start = now;
  }
}

Entity ReplicationClient::entity_of(uint32_t id) const { return impl_->entity_of(id); }
uint32_t ReplicationClient::net_id_of(Entity e) const { auto it = impl_->net_of_entity.find(key_of(e)); return it == impl_->net_of_entity.end() ? 0 : it->second; }
void ReplicationClient::set_predicted(Entity e, bool on) {
  auto it = impl_->net_of_entity.find(key_of(e));
  if (it == impl_->net_of_entity.end()) return;
  impl_->ents[it->second].predicted = on;
}
void ReplicationClient::handle(uint8_t type, TypeHandler fn) { impl_->handlers[type] = std::move(fn); }
Entity ReplicationClient::owned_entity() const {
  for (auto& kv : impl_->ents) {
    const NetIdentity* idn = world_.get<NetIdentity>(kv.second.e);
    if (idn && idn->owner == client_id_ && client_id_) return kv.second.e;
  }
  return Entity{};
}
size_t ReplicationClient::entity_count() const { return impl_->ents.size(); }
bool ReplicationClient::send(Channel ch, const uint8_t* data, size_t size) {
  if (!size || data[0] < kFirstAppMessage || !welcomed_) return false;
  return host_.send(conn_, ch, data, size);
}

}  // namespace ignis::net
