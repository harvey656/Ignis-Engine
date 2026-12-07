#include "render/render_graph.h"

#include <algorithm>
#include <queue>
#include <climits>
#include <set>
#include <tuple>
#include <stdexcept>

namespace ignis {

ResourceHandle RenderGraph::import_resource(const std::string& name) {
  resources_.push_back({name, 0, true});
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

ResourceHandle RenderGraph::create_transient(const std::string& name, uint64_t size) {
  resources_.push_back({name, size, false});
  return {static_cast<uint32_t>(resources_.size() - 1)};
}

void RenderGraph::add_pass(const std::string& name, QueueType queue, SetupFn setup, ExecFn exec) {
  PassBuilder b;
  if (setup) setup(b);
  passes_.push_back({name, queue, std::move(exec), std::move(b.reads_), std::move(b.writes_), b.side_effect_});
}

CompiledGraph RenderGraph::compile() const {
  const uint32_t np = static_cast<uint32_t>(passes_.size());
  const uint32_t nr = static_cast<uint32_t>(resources_.size());
  CompiledGraph out;
  out.resource_slot.assign(nr, -1);

  // --- dependency edges: reader depends on the most recent earlier writer (declaration order) ---
  std::vector<std::vector<uint32_t>> deps(np);  // deps[p] = passes p must run after
  std::vector<int64_t> last_writer(nr, -1);
  for (uint32_t p = 0; p < np; ++p) {
    for (auto r : passes_[p].reads) {
      if (r.id >= nr) throw std::runtime_error("pass '" + passes_[p].name + "' reads an invalid resource");
      if (last_writer[r.id] < 0) {
        if (!resources_[r.id].imported)
          throw std::runtime_error("pass '" + passes_[p].name + "' reads transient '" + resources_[r.id].name +
                                   "' before any pass writes it");
      } else if (static_cast<uint32_t>(last_writer[r.id]) != p) {
        deps[p].push_back(static_cast<uint32_t>(last_writer[r.id]));
      }
    }
    for (auto w : passes_[p].writes) {
      if (w.id >= nr) throw std::runtime_error("pass '" + passes_[p].name + "' writes an invalid resource");
      // write-after-write keeps order too
      if (last_writer[w.id] >= 0 && static_cast<uint32_t>(last_writer[w.id]) != p)
        deps[p].push_back(static_cast<uint32_t>(last_writer[w.id]));
      last_writer[w.id] = p;
    }
  }

  // --- cull: keep passes reachable (backwards) from imported writes / side effects ---
  std::vector<bool> live(np, false);
  std::vector<uint32_t> stack;
  for (uint32_t p = 0; p < np; ++p) {
    bool root = passes_[p].side_effect;
    for (auto w : passes_[p].writes) root = root || resources_[w.id].imported;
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

  // --- barriers (RAW / WAW between live passes) ---
  std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seen;
  last_writer.assign(nr, -1);
  for (uint32_t p : out.order) {
    auto add_barrier = [&](uint32_t res, uint32_t from) {
      if (from == p || !seen.insert({res, from, p}).second) return;
      out.barriers.push_back({res, from, p, passes_[from].queue != passes_[p].queue});
    };
    for (auto r : passes_[p].reads)
      if (last_writer[r.id] >= 0) add_barrier(r.id, static_cast<uint32_t>(last_writer[r.id]));
    for (auto w : passes_[p].writes) {
      if (last_writer[w.id] >= 0) add_barrier(w.id, static_cast<uint32_t>(last_writer[w.id]));
      last_writer[w.id] = p;
    }
  }

  // --- transient lifetimes [first,last] in execution order, then greedy interval aliasing ---
  struct Life { uint32_t res; int32_t first, last; };
  std::vector<Life> lives;
  for (uint32_t r = 0; r < nr; ++r) {
    if (resources_[r].imported) continue;
    int32_t first = INT32_MAX, last = -1;
    for (uint32_t p : out.order) {
      auto touches = [&](const std::vector<ResourceHandle>& v) {
        return std::any_of(v.begin(), v.end(), [&](ResourceHandle h) { return h.id == r; });
      };
      if (touches(passes_[p].reads) || touches(passes_[p].writes)) {
        first = std::min(first, pos[p]);
        last = std::max(last, pos[p]);
      }
    }
    if (last >= 0) lives.push_back({r, first, last});
  }
  std::sort(lives.begin(), lives.end(), [](const Life& a, const Life& b) { return a.first < b.first; });
  std::vector<int32_t> slot_free_after;  // slot is reusable by a resource with first > this
  for (const Life& l : lives) {
    const uint64_t sz = resources_[l.res].size;
    out.naive_bytes += sz;
    int best = -1;
    for (size_t s = 0; s < out.slots.size(); ++s) {
      if (slot_free_after[s] >= l.first) continue;
      // prefer the slot that wastes the least (or grows least)
      auto cost = [&](size_t i) {
        return out.slots[i].size >= sz ? out.slots[i].size - sz : sz - out.slots[i].size;
      };
      if (best < 0 || cost(s) < cost(static_cast<size_t>(best))) best = static_cast<int>(s);
    }
    if (best < 0) {
      out.slots.push_back({});
      slot_free_after.push_back(-1);
      best = static_cast<int>(out.slots.size() - 1);
    }
    out.slots[best].size = std::max(out.slots[best].size, sz);
    out.slots[best].resources.push_back(l.res);
    slot_free_after[best] = l.last;
    out.resource_slot[l.res] = best;
  }
  for (auto& s : out.slots) out.aliased_bytes += s.size;

  // --- async-compute overlap: compute pass and graphics pass with no dependency path either way ---
  // Reachability over live passes (<= a few hundred passes; O(n^2) is fine).
  std::vector<std::vector<bool>> reach(np, std::vector<bool>(np, false));
  for (uint32_t p : out.order) {
    for (uint32_t d : deps[p]) {
      if (!live[d]) continue;
      reach[p][d] = true;
      for (uint32_t x = 0; x < np; ++x)
        if (reach[d][x]) reach[p][x] = true;
    }
  }
  for (uint32_t c : out.order) {
    if (passes_[c].queue != QueueType::AsyncCompute) continue;
    for (uint32_t g : out.order)
      if (passes_[g].queue == QueueType::Graphics && !reach[c][g] && !reach[g][c]) out.async_overlap.push_back({c, g});
  }
  return out;
}

void RenderGraph::execute(const CompiledGraph& plan, IRenderBackend& be) const {
  be.begin_frame(plan.aliased_bytes);
  for (uint32_t p : plan.order) {
    for (const Barrier& b : plan.barriers)
      if (b.to_pass == p) be.barrier(resources_[b.resource].name, b.cross_queue);
    const Pass& pass = passes_[p];
    be.begin_pass(pass.name, pass.queue == QueueType::AsyncCompute);
    if (pass.exec) {
      PassContext ctx{pass.name, be};
      pass.exec(ctx);
    }
    be.end_pass();
  }
  be.end_frame();
}

}  // namespace ignis
