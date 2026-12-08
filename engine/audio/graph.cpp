#include "audio/graph.h"

#include <algorithm>
#include <map>
#include <set>

namespace ignis::audio {

struct Graph::Plan {
  struct InEdge {
    int slot;
    std::shared_ptr<std::atomic<float>> gain;
    float prev;
  };
  struct Step {
    std::shared_ptr<Node> node;
    int slot;
    std::vector<InEdge> in, side;
  };
  uint32_t gen = 0;
  std::vector<Step> steps;
  std::vector<Block> blocks;  // one output block per step (by slot)
  int master_slot = -1;
  std::vector<InputNode*> inputs;
  Block scratch_in, scratch_side;
};

struct Graph::Impl {
  struct NodeRec { int id; std::string name; std::shared_ptr<Node> node; };
  struct EdgeRec { int from, to; bool side; std::shared_ptr<std::atomic<float>> gain; };
  std::vector<NodeRec> nodes;
  std::vector<EdgeRec> edges;
  int next_id = 0;
  std::vector<std::unique_ptr<Plan>> plans;  // control thread owns every plan; the audio thread only reads `current`
  std::atomic<Plan*> pending{nullptr};
  std::atomic<uint32_t> applied_gen{0};
  Plan* current = nullptr;  // audio thread

  NodeRec* rec(int id) {
    for (NodeRec& n : nodes) if (n.id == id) return &n;
    return nullptr;
  }
};

Graph::Graph(float sample_rate) : sr_(sample_rate), impl_(std::make_unique<Impl>()) {}
Graph::~Graph() = default;

int Graph::add_node(const std::string& name, const std::string& type, uint32_t channels, std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return -1; };
  if (name.empty()) return fail("node needs a name");
  if (find(name) >= 0) return fail("a node named '" + name + "' exists");
  if (channels < 1 || channels > kMaxChannels) return fail("channel count must be 1.." + std::to_string(kMaxChannels));
  std::unique_ptr<Node> n = make_node(type, channels);
  if (!n) return fail("unknown node type '" + type + "'");
  n->prepare(sr_);
  const int id = impl_->next_id++;
  impl_->nodes.push_back({id, name, std::shared_ptr<Node>(std::move(n))});
  return id;
}

bool Graph::remove_node(int id) {
  auto& ns = impl_->nodes;
  auto it = std::find_if(ns.begin(), ns.end(), [&](const Impl::NodeRec& n) { return n.id == id; });
  if (it == ns.end()) return false;
  ns.erase(it);
  auto& es = impl_->edges;
  es.erase(std::remove_if(es.begin(), es.end(), [&](const Impl::EdgeRec& e) { return e.from == id || e.to == id; }), es.end());
  return true;
}

bool Graph::connect(int from, int to, float gain, bool sidechain) {
  Impl::NodeRec *a = impl_->rec(from), *b = impl_->rec(to);
  if (!a || !b || from == to || !std::isfinite(gain)) return false;
  if (sidechain && !b->node->uses_side()) return false;
  for (const Impl::EdgeRec& e : impl_->edges)
    if (e.from == from && e.to == to && e.side == sidechain) return false;
  impl_->edges.push_back({from, to, sidechain, std::make_shared<std::atomic<float>>(gain)});
  return true;
}

bool Graph::disconnect(int from, int to, bool sidechain) {
  auto& es = impl_->edges;
  auto it = std::find_if(es.begin(), es.end(), [&](const Impl::EdgeRec& e) { return e.from == from && e.to == to && e.side == sidechain; });
  if (it == es.end()) return false;
  es.erase(it);
  return true;
}

bool Graph::set_edge_gain(int from, int to, float gain, bool sidechain) {
  for (Impl::EdgeRec& e : impl_->edges)
    if (e.from == from && e.to == to && e.side == sidechain) {
      if (!std::isfinite(gain)) return false;
      e.gain->store(gain, std::memory_order_relaxed);
      return true;
    }
  return false;
}

int Graph::find(const std::string& name) const {
  for (const Impl::NodeRec& n : impl_->nodes) if (n.name == name) return n.id;
  return -1;
}
Node* Graph::node(int id) const {
  for (const Impl::NodeRec& n : impl_->nodes) if (n.id == id) return n.node.get();
  return nullptr;
}
std::shared_ptr<Node> Graph::node_shared(int id) const {
  for (const Impl::NodeRec& n : impl_->nodes) if (n.id == id) return n.node;
  return nullptr;
}
std::string Graph::name_of(int id) const {
  for (const Impl::NodeRec& n : impl_->nodes) if (n.id == id) return n.name;
  return {};
}
std::vector<int> Graph::ids() const {
  std::vector<int> v;
  for (const Impl::NodeRec& n : impl_->nodes) v.push_back(n.id);
  return v;
}
std::vector<Graph::EdgeInfo> Graph::edges() const {
  std::vector<EdgeInfo> v;
  for (const Impl::EdgeRec& e : impl_->edges) v.push_back({e.from, e.to, e.gain->load(std::memory_order_relaxed), e.side});
  return v;
}
InputNode* Graph::input(int id) const { return dynamic_cast<InputNode*>(node(id)); }

bool Graph::compile(std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
  const int master = find("master");
  if (master < 0) return fail("the graph has no node named 'master'");
  // what can reach master
  std::set<int> live{master};
  for (bool grew = true; grew;) {
    grew = false;
    for (const Impl::EdgeRec& e : impl_->edges)
      if (live.count(e.to) && !live.count(e.from)) { live.insert(e.from); grew = true; }
  }
  // Kahn's algorithm over the live nodes
  std::map<int, int> indeg;
  for (int id : live) indeg[id] = 0;
  for (const Impl::EdgeRec& e : impl_->edges)
    if (live.count(e.from) && live.count(e.to)) ++indeg[e.to];
  std::vector<int> order, ready;
  for (auto& [id, d] : indeg) if (d == 0) ready.push_back(id);
  while (!ready.empty()) {
    const int id = ready.back();
    ready.pop_back();
    order.push_back(id);
    for (const Impl::EdgeRec& e : impl_->edges)
      if (e.from == id && live.count(e.to) && --indeg[e.to] == 0) ready.push_back(e.to);
  }
  if (order.size() != live.size()) return fail("the graph has a cycle");

  auto plan = std::make_unique<Plan>();
  plan->gen = ++gen_;
  std::map<int, int> slot;
  for (int id : order) {
    Impl::NodeRec* r = impl_->rec(id);
    Plan::Step st;
    st.node = r->node;
    st.slot = int(plan->steps.size());
    slot[id] = st.slot;
    plan->steps.push_back(std::move(st));
  }
  for (const Impl::EdgeRec& e : impl_->edges) {
    if (!live.count(e.from) || !live.count(e.to)) continue;
    Plan::Step& dst = plan->steps[size_t(slot[e.to])];
    (e.side ? dst.side : dst.in).push_back({slot[e.from], e.gain, e.gain->load(std::memory_order_relaxed)});
  }
  plan->blocks.resize(plan->steps.size());
  for (Plan::Step& st : plan->steps) {
    plan->blocks[size_t(st.slot)].channels = st.node->out_channels();
    plan->blocks[size_t(st.slot)].clear();
    if (auto* in = dynamic_cast<InputNode*>(st.node.get())) plan->inputs.push_back(in);
  }
  plan->master_slot = slot[master];
  // publish; a plan the audio thread never took is ours again
  Plan* raw = plan.get();
  impl_->plans.push_back(std::move(plan));
  Plan* old = impl_->pending.exchange(raw);
  if (old) impl_->plans.erase(std::remove_if(impl_->plans.begin(), impl_->plans.end(), [&](const std::unique_ptr<Plan>& p) { return p.get() == old; }), impl_->plans.end());
  const uint32_t applied = impl_->applied_gen.load();
  impl_->plans.erase(std::remove_if(impl_->plans.begin(), impl_->plans.end(), [&](const std::unique_ptr<Plan>& p) { return p->gen < applied; }), impl_->plans.end());
  return true;
}

void Graph::begin_block() {
  if (Plan* p = impl_->pending.exchange(nullptr)) {
    impl_->current = p;
    impl_->applied_gen.store(p->gen);
  }
  if (!impl_->current) return;
  for (InputNode* in : impl_->current->inputs) in->ext.clear();
}

bool Graph::process_block(Block& out) {
  Plan* pl = impl_->current;
  if (!pl) { out.clear(); return false; }
  for (Plan::Step& st : pl->steps) {
    Node& n = *st.node;
    Block& in = pl->scratch_in;
    in.channels = n.channels();
    in.clear();
    for (Plan::InEdge& e : st.in) {
      const float g = e.gain->load(std::memory_order_relaxed);
      mix_add_ramp(in, pl->blocks[size_t(e.slot)], e.prev, g);
      e.prev = g;
    }
    const Block* side = nullptr;
    if (!st.side.empty()) {
      Block& sb = pl->scratch_side;
      sb.channels = n.channels();
      sb.clear();
      for (Plan::InEdge& e : st.side) {
        const float g = e.gain->load(std::memory_order_relaxed);
        mix_add_ramp(sb, pl->blocks[size_t(e.slot)], e.prev, g);
        e.prev = g;
      }
      side = &sb;
    }
    Block& o = pl->blocks[size_t(st.slot)];
    o.channels = n.out_channels();
    n.process(in, side, o);
  }
  out = pl->blocks[size_t(pl->master_slot)];
  return true;
}

}  // namespace ignis::audio
