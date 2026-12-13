#include "net/session.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace ignis::net {

Rules default_rules() {
  Rules r;
  r.replicate("Transform", {{"position", 0.01f, Interp::Linear}, {"rotation", 0.f, Interp::Slerp}});
  return r;
}

static double num(const json::Value& o, const char* key, double def) {
  const json::Value* v = o.find(key);
  if (!v) return def;
  if (!v->is_number()) throw std::runtime_error(std::string("net rules: '") + key + "' must be a number");
  return v->as_number();
}

Rules rules_from_json(const json::Value& doc) {
  if (!doc.is_object()) throw std::runtime_error("net rules: the document must be an object");
  if (const json::Value* f = doc.find("format"); f && (!f->is_string() || f->as_string() != "ignis-net")) throw std::runtime_error("net rules: format must be \"ignis-net\"");
  Rules r;
  r.tick_rate = num(doc, "tick_rate", r.tick_rate);
  r.interp_delay = num(doc, "interp_delay", r.interp_delay);
  r.max_bytes_per_second = num(doc, "max_bytes_per_second", r.max_bytes_per_second);
  r.max_snapshot_bytes = size_t(num(doc, "max_snapshot_bytes", double(r.max_snapshot_bytes)));
  r.max_messages_per_tick = int(num(doc, "max_messages_per_tick", r.max_messages_per_tick));
  if (r.tick_rate < 1 || r.tick_rate > 240) throw std::runtime_error("net rules: tick_rate must be 1..240");
  if (r.max_snapshot_bytes < 128 || r.max_snapshot_bytes > 1400) throw std::runtime_error("net rules: max_snapshot_bytes must be 128..1400");
  const json::Value* comps = doc.find("components");
  if (!comps || !comps->is_array()) throw std::runtime_error("net rules: 'components' must be an array");
  for (const json::Value& c : comps->as_array()) {
    if (!c.is_object()) throw std::runtime_error("net rules: a component must be an object");
    const json::Value* name = c.find("name");
    if (!name || !name->is_string()) throw std::runtime_error("net rules: a component needs a 'name'");
    std::vector<FieldRule> fields;
    if (const json::Value* f = c.find("fields")) {
      if (!f->is_object()) throw std::runtime_error("net rules: 'fields' must be an object");
      for (const auto& kv : f->as_object()) {
        FieldRule fr;
        fr.field = kv.first;
        if (!kv.second.is_object()) throw std::runtime_error("net rules: field '" + kv.first + "' must be an object");
        fr.quant = float(num(kv.second, "quant", 0));
        if (fr.quant < 0) throw std::runtime_error("net rules: quant must be >= 0");
        if (const json::Value* i = kv.second.find("interp")) {
          const std::string& s = i->as_string();
          if (s == "linear") fr.interp = Interp::Linear;
          else if (s == "slerp") fr.interp = Interp::Slerp;
          else if (s != "none") throw std::runtime_error("net rules: interp must be none, linear or slerp");
        }
        fields.push_back(std::move(fr));
      }
    }
    bool all = true;
    if (const json::Value* a = c.find("all_fields")) all = a->as_bool();
    r.replicate(name->as_string(), std::move(fields), all);
    if (const json::Value* p = c.find("predicted"); p && p->as_bool()) r.predict(name->as_string());
  }
  return r;
}

Rules rules_from_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("net rules: cannot read " + path);
  std::stringstream ss;
  ss << f.rdbuf();
  return rules_from_json(json::Value::parse(ss.str()));
}

NetSession::NetSession(World& world, const SceneSchema& schema, const SessionOptions& opt) : world_(world) {
  try {
    Address addr;
    uint16_t port = 0;
    if (opt.mode == SessionOptions::Mode::Server) {
      std::string text = opt.address.empty() ? ":7777" : opt.address;
      const size_t colon = text.rfind(':');
      port = uint16_t(std::atoi(colon == std::string::npos ? text.c_str() : text.c_str() + colon + 1));
    } else {
      if (!(opt.relay.empty() ? Address::parse(opt.address, 7777, &addr) : parse_peer(opt.address, &addr))) throw std::runtime_error("bad server address '" + opt.address + "'");
      target_ = addr;
    }
    if (opt.link) link_ = opt.link;
    else {
      own_link_ = std::make_unique<UdpLink>(port, false);
      if (!static_cast<UdpLink*>(own_link_.get())->valid()) throw std::runtime_error("cannot open a UDP socket" + (port ? " on port " + std::to_string(port) : std::string()));
      link_ = own_link_.get();
    }
    if (!opt.relay.empty()) {
      NatConfig nc;
      if (!Address::parse(opt.relay, 47778, &nc.server)) throw std::runtime_error("bad relay address '" + opt.relay + "'");
      nat_ = std::make_unique<NatLink>(link_, nc);
      link_ = nat_.get();
    }
    host_ = std::make_unique<Host>(link_, opt.host);
    if (opt.mode == SessionOptions::Mode::Server) {
      host_->listen();
      server_ = std::make_unique<ReplicationServer>(*host_, world, schema, opt.rules);
      srpc_ = std::make_unique<ServerRpc>(*server_);
      if (opt.lag_history > 0) lag_ = std::make_unique<LagCompensator>(*server_, opt.lag_history);
    } else {
      client_ = std::make_unique<ReplicationClient>(*host_, world, schema, opt.rules);
      crpc_ = std::make_unique<ClientRpc>(*client_);
    }
  } catch (const std::exception& e) {
    error_ = e.what();
    server_.reset(); client_.reset(); srpc_.reset(); crpc_.reset(); lag_.reset(); host_.reset(); nat_.reset();
  }
}

NetSession::~NetSession() {
  // the replication objects hold references to the host: they go first
  lag_.reset(); pclient_.reset(); pserver_.reset(); srpc_.reset(); crpc_.reset(); server_.reset(); client_.reset(); host_.reset(); nat_.reset();
}

bool NetSession::connected() const { return server_ ? true : client_ && client_->welcomed(); }

Address NetSession::local_address() const { return link_ ? link_->local() : Address{}; }

void NetSession::enable_prediction(StepFn step) {
  if (server_ && !pserver_) pserver_ = std::make_unique<PredictionServer>(*server_, step);
  if (client_ && !pclient_) pclient_ = std::make_unique<PredictionClient>(*client_, step);
}

void NetSession::update(double now) {
  if (!ok()) return;
  const double dt = last_ < 0 ? 0.0 : now - last_;
  last_ = now;
  if (nat_) nat_->update(now);
  if (server_) {
    if (pserver_) pserver_->update(now);
    server_->update(now);
    if (lag_) lag_->update();
  } else {
    if (!dialled_) { dialled_ = true; host_->connect(target_, now); }
    client_->update(now);
    if (pclient_) pclient_->update(dt);
  }
  window_ += dt;
  if (window_ >= 1.0) {
    uint64_t out = 0, in = 0;
    for (uint32_t c : host_->connections()) { Stats st; if (host_->stats(c, &st)) { out += st.bytes_sent; in += st.bytes_received; } }
    stats_.bytes_out_per_second = double(out - std::min(out, bytes_out_)) / window_;
    stats_.bytes_in_per_second = double(in - std::min(in, bytes_in_)) / window_;
    bytes_out_ = out; bytes_in_ = in; window_ = 0;
  }
}

bool NetSession::call(const std::string& name, const uint8_t* data, size_t size, uint32_t conn, Channel ch) {
  if (crpc_) return crpc_->call(name, data, size, ch);
  if (!srpc_) return false;
  if (conn) return srpc_->call(conn, name, data, size, ch);
  srpc_->call_all(name, data, size, ch);
  return true;
}

void NetSession::on_rpc(const std::string& name, std::function<void(uint32_t, const uint8_t*, size_t)> fn) {
  if (srpc_) srpc_->on(name, std::move(fn));
  else if (crpc_) crpc_->on(name, [f = std::move(fn)](const uint8_t* d, size_t n) { f(0, d, n); });
}

SessionStats NetSession::stats() const {
  SessionStats s = stats_;
  s.connected = connected();
  if (server_) {
    s.clients = uint32_t(host_->client_count());
    s.entities = server_->stats().entities;
    s.snapshots = server_->stats().snapshots_sent;
    double rtt = 0, loss = 0;
    uint32_t n = 0;
    for (uint32_t c : host_->connections()) { Stats st; if (host_->stats(c, &st)) { rtt += st.rtt; loss += st.loss; ++n; } }
    if (n) { s.rtt = rtt / n; s.loss = loss / n; }
  } else if (client_) {
    s.entities = client_->stats().entities;
    s.snapshots = client_->stats().snapshots_received;
    Stats st;
    if (host_->stats(client_->server_conn(), &st)) { s.rtt = st.rtt; s.loss = st.loss; }
  }
  return s;
}

}  // namespace ignis::net
