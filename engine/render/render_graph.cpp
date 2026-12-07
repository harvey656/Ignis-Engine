#include "render/render_graph.h"

#include <algorithm>
#include <climits>
#include <set>
#include <stdexcept>
#include <tuple>

namespace ignis {

namespace {
uint64_t hash_combine(uint64_t h, uint64_t v) {
  // FNV-1a style mixing over 64-bit words
  h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  return h * 0x100000001b3ull;
}
}  // namespace

ResourceHandle RenderGraph::import_resource(const std::string& name, Usage initial, Usage final) {
  ResourceInfo r;
  r.name = name;
  r.imported = true;
  r.initial = initial;
  r.final = final;
  resources_.push_back(std::move(r));
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

ResourceHandle RenderGraph::import_buffer(const std::string& name, uint64_t size, Usage initial, Usage final) {
  ResourceInfo r;
  r.name = name;
  r.imported = true;
  r.is_buffer = true;
  r.size = size;
  r.initial = initial;
  r.final = final;
  resources_.push_back(std::move(r));
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

ResourceHandle RenderGraph::create_transient(const std::string& name, uint64_t size) {
  ResourceInfo r;
  r.name = name;
  r.size = size;
  resources_.push_back(std::move(r));
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

ResourceHandle RenderGraph::create_image(const std::string& name, const ImageDesc& desc) {
  ResourceInfo r;
  r.name = name;
  r.is_image = true;
  r.image = desc;
  r.size = uint64_t(desc.width) * desc.height * bytes_per_pixel(desc.format);  // estimate; compile() may refine
  resources_.push_back(std::move(r));
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

ResourceHandle RenderGraph::create_buffer(const std::string& name, uint64_t size) {
  ResourceInfo r;
  r.name = name;
  r.is_buffer = true;
  r.size = size;
  resources_.push_back(std::move(r));
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

void RenderGraph::add_pass(const std::string& name, QueueType queue, SetupFn setup, ExecFn exec) {
  PassBuilder b;
  if (setup) setup(b);
  passes_.push_back({name, queue, std::move(exec), std::move(b.reads_), std::move(b.writes_), b.side_effect_});
}

CompiledGraph RenderGraph::compile(const SizeQuery& size_of) const {
  const uint32_t np = static_cast<uint32_t>(passes_.size());
  const uint32_t nr = static_cast<uint32_t>(resources_.size());
  CompiledGraph out;
  out.resource_slot.assign(nr, -1);
  out.resource_usage.assign(nr, 0);

  // Effective sizes (backend may know better than the width*height*bpp estimate).
  std::vector<uint64_t> size(nr);
  for (uint32_t r = 0; r < nr; ++r)
    size[r] = (resources_[r].is_image && size_of) ? size_of(resources_[r].image) : resources_[r].size;

  // --- validate usages ---
  auto allowed_on_compute = [](Usage u) {
    switch (u) {
      case Usage::ShaderRead: case Usage::StorageRead: case Usage::StorageWrite: case Usage::UniformRead:
      case Usage::IndirectRead: case Usage::TransferSrc: case Usage::TransferDst: return true;
      default: return false;
    }
  };
  auto allowed_on_buffer = [](Usage u) {
    switch (u) {
      case Usage::StorageRead: case Usage::StorageWrite: case Usage::UniformRead: case Usage::VertexRead:
      case Usage::IndirectRead: case Usage::TransferSrc: case Usage::TransferDst: return true;
      default: return false;
    }
  };
  auto allowed_on_image = [](Usage u) {
    switch (u) {
      case Usage::ShaderRead: case Usage::ColorTarget: case Usage::DepthTarget: case Usage::StorageRead:
      case Usage::StorageWrite: case Usage::TransferSrc: case Usage::TransferDst: case Usage::Present: return true;
      default: return false;
    }
  };
  for (const Pass& p : passes_) {
    auto check_access = [&](const Access& a, bool is_write) {
      if (a.h.id >= nr) throw std::runtime_error("pass '" + p.name + "' uses an invalid resource");
      if (is_write_usage(a.usage) != is_write)
        throw std::runtime_error("pass '" + p.name + "' " + (is_write ? "writes with a read usage" : "reads with a write usage"));
      const ResourceInfo& ri = resources_[a.h.id];
      if (ri.is_buffer && !allowed_on_buffer(a.usage))
        throw std::runtime_error("pass '" + p.name + "': usage not valid for buffer '" + ri.name + "'");
      if (!ri.is_buffer && !allowed_on_image(a.usage) && (ri.is_image || ri.imported))
        throw std::runtime_error("pass '" + p.name + "': usage not valid for image '" + ri.name + "'");
      if (p.queue == QueueType::AsyncCompute) {
        if (!allowed_on_compute(a.usage))
          throw std::runtime_error("async compute pass '" + p.name + "' uses a graphics-only usage on '" + ri.name + "'");
        if (ri.imported && !ri.is_buffer)
          throw std::runtime_error("async compute pass '" + p.name + "' may not touch imported resource '" + ri.name + "'");
      }
    };
    for (auto& a : p.reads) check_access(a, false);
    for (auto& a : p.writes) check_access(a, true);
  }

  // --- dependency edges (declaration order): RAW, WAW and WAR against earlier passes ---
  std::vector<std::vector<uint32_t>> deps(np);  // deps[p] = passes p must run after
  std::vector<int64_t> last_writer(nr, -1);
  std::vector<std::vector<uint32_t>> readers(nr);  // readers since the last write
  for (uint32_t p = 0; p < np; ++p) {
    for (auto a : passes_[p].reads) {
      const uint32_t r = a.h.id;
      if (last_writer[r] < 0) {
        if (!resources_[r].imported)
          throw std::runtime_error("pass '" + passes_[p].name + "' reads transient '" + resources_[r].name +
                                   "' before any pass writes it");
      } else if (static_cast<uint32_t>(last_writer[r]) != p) {
        deps[p].push_back(static_cast<uint32_t>(last_writer[r]));
      }
      readers[r].push_back(p);
    }
    for (auto a : passes_[p].writes) {
      const uint32_t r = a.h.id;
      if (last_writer[r] >= 0 && static_cast<uint32_t>(last_writer[r]) != p)
        deps[p].push_back(static_cast<uint32_t>(last_writer[r]));
      for (uint32_t rd : readers[r])
        if (rd != p) deps[p].push_back(rd);  // write-after-read
      readers[r].clear();
      last_writer[r] = p;
    }
  }

  // --- cull: keep passes reachable (backwards) from imported writes / side effects ---
  std::vector<bool> live(np, false);
  std::vector<uint32_t> stack;
  for (uint32_t p = 0; p < np; ++p) {
    bool root = passes_[p].side_effect;
    for (auto a : passes_[p].writes) root = root || resources_[a.h.id].imported;
    if (root) {
      live[p] = true;
      stack.push_back(p);
    }
  }
  while (!stack.empty()) {
    uint32_t p = stack.back();
    stack.pop_back();
    for (uint32_t d : deps[p])
      if (!live[d]) {
        live[d] = true;
        stack.push_back(d);
      }
  }

  // --- order: declaration order is already topological (deps always point backwards) ---
  std::vector<int32_t> pos(np, -1);
  for (uint32_t p = 0; p < np; ++p) {
    if (live[p]) {
      pos[p] = static_cast<int32_t>(out.order.size());
      out.order.push_back(p);
    } else {
      out.culled.push_back(p);
    }
  }

  // --- per-resource usage / queue masks over live passes ---
  out.resource_queues.assign(nr, 0);
  std::vector<std::vector<uint32_t>> uses(nr);  // live passes touching each resource, in order
  for (uint32_t p : out.order) {
    const uint8_t qbit = passes_[p].queue == QueueType::Graphics ? 1 : 2;
    auto note = [&](const Access& a) {
      out.resource_usage[a.h.id] |= usage_bit(a.usage);
      out.resource_queues[a.h.id] |= qbit;
      if (uses[a.h.id].empty() || uses[a.h.id].back() != p) uses[a.h.id].push_back(p);
    };
    for (auto& a : passes_[p].reads) note(a);
    for (auto& a : passes_[p].writes) note(a);
  }

  // --- reachability over live passes: reach[p][d] = p transitively depends on d ---
  std::vector<std::vector<bool>> reach(np, std::vector<bool>(np, false));
  for (uint32_t p : out.order) {
    for (uint32_t d : deps[p]) {
      if (!live[d]) continue;
      reach[p][d] = true;
      for (uint32_t x = 0; x < np; ++x)
        if (reach[d][x]) reach[p][x] = true;
    }
  }

  // --- dependency barriers (RAW / WAW / WAR between live passes); cross-queue ones become semaphores ---
  std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seen;
  last_writer.assign(nr, -1);
  for (auto& v : readers) v.clear();
  for (uint32_t p : out.order) {
    auto add_barrier = [&](uint32_t res, uint32_t from) {
      if (from == p || !seen.insert({res, from, p}).second) return;
      out.barriers.push_back({res, from, p, passes_[from].queue != passes_[p].queue});
    };
    for (auto a : passes_[p].reads) {
      if (last_writer[a.h.id] >= 0) add_barrier(a.h.id, static_cast<uint32_t>(last_writer[a.h.id]));
      readers[a.h.id].push_back(p);
    }
    for (auto a : passes_[p].writes) {
      if (last_writer[a.h.id] >= 0) add_barrier(a.h.id, static_cast<uint32_t>(last_writer[a.h.id]));
      for (uint32_t rd : readers[a.h.id]) add_barrier(a.h.id, rd);
      readers[a.h.id].clear();
      last_writer[a.h.id] = p;
    }
  }

  // --- state transitions: emitted when usage changes or the previous access was a write ---
  {
    std::vector<Usage> state(nr, Usage::Undefined);
    std::vector<QueueType> last_q(nr, QueueType::Graphics);
    for (uint32_t r = 0; r < nr; ++r)
      if (resources_[r].imported) state[r] = resources_[r].initial;
    for (uint32_t p : out.order) {
      std::set<uint32_t> handled;
      auto visit = [&](const Access& a) {
        const uint32_t r = a.h.id;
        if (!handled.insert(r).second) return;  // one transition per resource per pass
        const Usage prev = state[r];
        if (prev != a.usage || is_write_usage(prev)) out.transitions.push_back({p, r, prev, a.usage});
        state[r] = a.usage;
        last_q[r] = passes_[p].queue;
      };
      for (auto& a : passes_[p].reads) visit(a);
      for (auto& a : passes_[p].writes) visit(a);
    }
    for (uint32_t r = 0; r < nr; ++r)
      if (resources_[r].imported && resources_[r].final != Usage::Undefined && state[r] != resources_[r].final)
        out.transitions.push_back({kFinalPass, r, state[r], resources_[r].final, last_q[r]});
  }

  // --- transient aliasing. Resource B may reuse A's memory only if every use of A happens-before every
  //     use of B: same queue + earlier in order, or a dependency path (=> semaphore chain) across queues. ---
  auto happens_before = [&](uint32_t u, uint32_t v) {
    if (pos[u] >= pos[v]) return false;
    return passes_[u].queue == passes_[v].queue || reach[v][u];
  };
  auto all_before = [&](uint32_t a, uint32_t b) {
    for (uint32_t u : uses[a])
      for (uint32_t v : uses[b])
        if (!happens_before(u, v)) return false;
    return true;
  };
  std::vector<uint32_t> trans;  // used transient resources, ordered by first use
  for (uint32_t r = 0; r < nr; ++r)
    if (!resources_[r].imported && !uses[r].empty()) trans.push_back(r);
  std::sort(trans.begin(), trans.end(), [&](uint32_t a, uint32_t b) { return pos[uses[a].front()] < pos[uses[b].front()]; });
  for (uint32_t r : trans) {
    const uint64_t sz = size[r];
    out.naive_bytes += sz;
    int best = -1;
    for (size_t s = 0; s < out.slots.size(); ++s) {
      bool ok = true;
      for (uint32_t m : out.slots[s].resources) ok = ok && all_before(m, r);
      if (!ok) continue;
      auto cost = [&](size_t i) { return out.slots[i].size >= sz ? out.slots[i].size - sz : sz - out.slots[i].size; };
      if (best < 0 || cost(s) < cost(static_cast<size_t>(best))) best = static_cast<int>(s);
    }
    if (best < 0) {
      out.slots.push_back({});
      best = static_cast<int>(out.slots.size() - 1);
    }
    out.slots[best].size = std::max(out.slots[best].size, sz);
    out.slots[best].resources.push_back(r);
    out.resource_slot[r] = best;
  }
  for (auto& s : out.slots) out.aliased_bytes += s.size;

  // --- async-compute overlap: compute pass and graphics pass with no dependency path either way ---
  for (uint32_t c : out.order) {
    if (passes_[c].queue != QueueType::AsyncCompute) continue;
    for (uint32_t g : out.order)
      if (passes_[g].queue == QueueType::Graphics && !reach[c][g] && !reach[g][c]) out.async_overlap.push_back({c, g});
  }

  // --- signature: everything a backend allocates from ---
  uint64_t h = 1469598103934665603ull;
  for (uint32_t r = 0; r < nr; ++r) {
    const auto& ri = resources_[r];
    h = hash_combine(h, ri.imported);
    h = hash_combine(h, ri.is_image);
    h = hash_combine(h, ri.is_buffer);
    h = hash_combine(h, out.resource_queues[r]);
    h = hash_combine(h, (uint64_t(ri.image.width) << 32) | ri.image.height);
    h = hash_combine(h, static_cast<uint64_t>(ri.image.format));
    h = hash_combine(h, size[r]);
    h = hash_combine(h, static_cast<uint64_t>(out.resource_slot[r] + 1));
    h = hash_combine(h, out.resource_usage[r]);
  }
  out.signature = h;
  return out;
}

void RenderGraph::execute(const CompiledGraph& plan, IRenderBackend& be) const {
  // Cross-queue synchronisation derived from the dependency barriers.
  std::vector<std::vector<uint32_t>> wait_on(passes_.size());
  std::vector<bool> signals(passes_.size(), false);
  for (const Barrier& b : plan.barriers)
    if (b.cross_queue) {
      auto& w = wait_on[b.to_pass];
      if (std::find(w.begin(), w.end(), b.from_pass) == w.end()) w.push_back(b.from_pass);
      signals[b.from_pass] = true;
    }

  be.realize(*this, plan);
  be.begin_frame(plan.aliased_bytes);
  for (uint32_t p : plan.order) {
    const Pass& pass = passes_[p];
    be.begin_pass(PassInfo{p, pass.name, pass.queue, wait_on[p], signals[p]});
    for (const Transition& t : plan.transitions)
      if (t.pass == p) be.transition(t.resource, t.from, t.to);
    if (pass.exec) {
      PassContext ctx{pass.name, be};
      pass.exec(ctx);
    }
    be.end_pass();
  }
  // Final transitions of imported buffers last used by async compute run on the compute queue, after that work.
  static const std::string kFinalName = "final_transitions";
  static const std::vector<uint32_t> kNoWaits;
  bool any_compute_final = false;
  for (const Transition& t : plan.transitions)
    if (t.pass == kFinalPass && t.queue == QueueType::AsyncCompute) any_compute_final = true;
  if (any_compute_final) {
    be.begin_pass(PassInfo{kFinalPass, kFinalName, QueueType::AsyncCompute, kNoWaits, false});
    for (const Transition& t : plan.transitions)
      if (t.pass == kFinalPass && t.queue == QueueType::AsyncCompute) be.transition(t.resource, t.from, t.to);
    be.end_pass();
  }
  for (const Transition& t : plan.transitions)
    if (t.pass == kFinalPass && t.queue != QueueType::AsyncCompute) be.transition(t.resource, t.from, t.to);
  be.end_frame();
}

}  // namespace ignis
