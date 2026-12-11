#include "net/prediction.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "scene/transform.h"

namespace ignis::net {

namespace {
void put_u32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
uint32_t get_u32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
}  // namespace

PredictionClient::PredictionClient(ReplicationClient& client, StepFn step) : client_(client), step_(std::move(step)) {
  client_.on_snapshot = [this](uint32_t tick, uint32_t ack, bool owned) { on_snapshot(tick, ack, owned); };
}

uint32_t PredictionClient::submit(const uint8_t* input, size_t size, float dt) {
  const Entity e = client_.owned_entity();
  if (!e.valid() || size > 255) return 0;
  client_.set_predicted(e, true);
  step_(client_.world(), e, input, size, dt);
  Cmd c{next_seq_++, dt, std::vector<uint8_t>(input, input + size)};
  history_.push_back(std::move(c));
  while (history_.size() > max_history) history_.pop_front();
  if (const Transform* t = client_.world().get<Transform>(e)) { std::memcpy(predicted_, t->position, 12); have_predicted_ = true; }
  ++stats_.submitted;
  stats_.pending = history_.size();
  send();
  return history_.back().seq;
}

void PredictionClient::send() {
  const size_t n = std::min(history_.size(), redundancy);
  if (!n) return;
  std::vector<uint8_t> b;
  b.push_back(kInputMessage);
  b.push_back(uint8_t(n));
  for (size_t i = history_.size() - n; i < history_.size(); ++i) {
    const Cmd& c = history_[i];
    put_u32(b, c.seq);
    uint32_t bits;
    std::memcpy(&bits, &c.dt, 4);
    put_u32(b, bits);
    b.push_back(uint8_t(c.data.size()));
    b.insert(b.end(), c.data.begin(), c.data.end());
  }
  if (b.size() <= 1000) client_.send(Channel::Unreliable, b.data(), b.size());
}

void PredictionClient::on_snapshot(uint32_t, uint32_t ack, bool owned_updated) {
  if (!owned_updated) return;
  while (!history_.empty() && history_.front().seq <= ack) history_.pop_front();
  const Entity e = client_.owned_entity();
  if (!e.valid()) return;
  for (const Cmd& c : history_) step_(client_.world(), e, c.data.data(), c.data.size(), c.dt);
  stats_.replayed += history_.size();
  ++stats_.reconciled;
  stats_.pending = history_.size();
  const Transform* t = client_.world().get<Transform>(e);
  if (!t) return;
  if (have_predicted_) {
    float err[3];
    for (int i = 0; i < 3; ++i) err[i] = predicted_[i] - t->position[i];
    const float len = std::sqrt(err[0] * err[0] + err[1] * err[1] + err[2] * err[2]);
    stats_.last_error = len;
    if (len > 0.02f) ++stats_.corrections;
    if (len > snap_distance) offset_[0] = offset_[1] = offset_[2] = 0.f;
    else for (int i = 0; i < 3; ++i) offset_[i] += err[i];
  }
  std::memcpy(predicted_, t->position, 12);
  have_predicted_ = true;
}

void PredictionClient::update(double dt) {
  const float k = smooth_time > 0 ? std::max(0.f, 1.f - float(dt) / smooth_time) : 0.f;
  for (float& o : offset_) o *= k;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------

PredictionServer::PredictionServer(ReplicationServer& server, StepFn step) : server_(server), step_(std::move(step)) {
  server_.handle(kInputMessage, [this](uint32_t conn, Channel, const uint8_t* d, size_t n) {
    if (n < 2) return;
    State& st = clients_[conn];
    size_t i = 1;
    const uint32_t count = d[i++];
    for (uint32_t k = 0; k < count; ++k) {
      if (i + 9 > n) return;
      Cmd c;
      c.seq = get_u32(d + i);
      const uint32_t bits = get_u32(d + i + 4);
      std::memcpy(&c.dt, &bits, 4);
      const size_t len = d[i + 8];
      i += 9;
      if (i + len > n) return;
      c.data.assign(d + i, d + i + len);
      i += len;
      if (!std::isfinite(c.dt) || c.dt < 0) c.dt = 0;
      if (c.seq <= st.processed) { ++dropped_old; continue; }
      auto pos = std::lower_bound(st.queue.begin(), st.queue.end(), c.seq, [](const Cmd& a, uint32_t s) { return a.seq < s; });
      if (pos != st.queue.end() && pos->seq == c.seq) { ++dropped_old; continue; }
      if (st.queue.size() >= max_queue) continue;
      st.received = std::max(st.received, c.seq);
      st.queue.insert(pos, std::move(c));
    }
  });
}

uint32_t PredictionServer::last_processed(uint32_t conn) const {
  auto it = clients_.find(conn);
  return it == clients_.end() ? 0 : it->second.processed;
}

void PredictionServer::update(double now) {
  for (auto it = clients_.begin(); it != clients_.end();) {
    if (!server_.host().connected(it->first)) { it = clients_.erase(it); continue; }
    ++it;
  }
  for (auto& kv : clients_) {
    State& st = kv.second;
    if (st.last < 0) { st.last = now; st.allowance = max_lead; }
    st.allowance = std::min(max_lead, st.allowance + (now - st.last) * speed_limit);
    st.last = now;
    const Entity e = server_.owned_entity(kv.first);
    while (!st.queue.empty()) {
      Cmd& c = st.queue.front();
      if (c.dt > max_dt) { c.dt = max_dt; ++clamped; }
      if (c.dt > st.allowance) break;
      if (c.seq > st.processed + 1) skipped += c.seq - st.processed - 1;
      if (e.valid()) step_(server_.world(), e, c.data.data(), c.data.size(), c.dt);
      st.allowance -= c.dt;
      st.processed = c.seq;
      st.queue.pop_front();
    }
    server_.set_input_ack(kv.first, st.processed);
  }
}

}  // namespace ignis::net
