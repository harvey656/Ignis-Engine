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
  for (const Pass& p : passes_) {
    for (auto& a : p.reads) {
      if (a.h.id >= nr) throw std::runtime_error("pass '" + p.name + "' reads an invalid resource");
      if (is_write_usage(a.usage)) throw std::runtime_error("pass '" + p.name + "' reads with a write usage");
    }
    for (auto& a : p.writes) {
      if (a.h.id >= nr) throw std::runtime_error("pass '" + p.name + "' writes an invalid resource");
      if (!is_write_usage(a.usage)) throw std::runtime_error("pass '" + p.name + "' writes with a read usage");
    }
  }

  // --- dependency edges: reader depends on the most recent earlier writer (declaration order) ---
  std::vector<std::vector<uint32_t>> deps(np);  // deps[p] = passes p must run after
  std::vector<int64_t> last_writer(nr, -1);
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
    }
    for (auto a : passes_[p].writes) {
      const uint32_t r = a.h.id;
      if (last_writer[r] >= 0 && static_cast<uint32_t>(last_writer[r]) != p)
        deps[p].push_back(static_cast<uint32_t>(last_writer[r]));  // write-after-write keeps order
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

  // --- per-resource usage masks over live passes ---
  for (uint32_t p : out.order) {
    for (auto a : passes_[p].reads) out.resource_usage[a.h.id] |= usage_bit(a.usage);
    for (auto a : passes_[p].writes) out.resource_usage[a.h.id] |= usage_bit(a.usage);
  }

  // --- dependency barriers (RAW / WAW between live passes) ---
  std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seen;
  last_writer.assign(nr, -1);
  for (uint32_t p : out.order) {
    auto add_barrier = [&](uint32_t res, uint32_t from) {
      if (from == p || !seen.insert({res, from, p}).second) return;
      out.barriers.push_back({res, from, p, passes_[from].queue != passes_[p].queue});
    };
    for (auto a : passes_[p].reads)
      if (last_writer[a.h.id] >= 0) add_barrier(a.h.id, static_cast<uint32_t>(last_writer[a.h.id]));
    for (auto a : passes_[p].writes) {
      if (last_writer[a.h.id] >= 0) add_barrier(a.h.id, static_cast<uint32_t>(last_writer[a.h.id]));
      last_writer[a.h.id] = p;
    }
  }

  // --- state transitions: emitted when usage changes or the previous access was a write ---
  {
    std::vector<Usage> state(nr, Usage::Undefined);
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
      };
      for (auto& a : passes_[p].reads) visit(a);
      for (auto& a : passes_[p].writes) visit(a);
    }
    for (uint32_t r = 0; r < nr; ++r)
      if (resources_[r].imported && resources_[r].final != Usage::Undefined && state[r] != resources_[r].final)
        out.transitions.push_back({kFinalPass, r, state[r], resources_[r].final});
  }

  // --- transient lifetimes [first,last] in execution order, then greedy interval aliasing ---
  struct Life { uint32_t res; int32_t first, last; };
  std::vector<Life> lives;
  for (uint32_t r = 0; r < nr; ++r) {
    if (resources_[r].imported) continue;
    int32_t first = INT32_MAX, last = -1;
    for (uint32_t p : out.order) {
      auto touches = [&](const std::vector<Access>& v) {
        return std::any_of(v.begin(), v.end(), [&](const Access& a) { return a.h.id == r; });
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
    const uint64_t sz = size[l.res];
    out.naive_bytes += sz;
    int best = -1;
    for (size_t s = 0; s < out.slots.size(); ++s) {
      if (slot_free_after[s] >= l.first) continue;
      auto cost = [&](size_t i) { return out.slots[i].size >= sz ? out.slots[i].size - sz : sz - out.slots[i].size; };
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

  // --- signature: everything a backend allocates from ---
  uint64_t h = 1469598103934665603ull;
  for (uint32_t r = 0; r < nr; ++r) {
    const auto& ri = resources_[r];
    h = hash_combine(h, ri.imported);
    h = hash_combine(h, ri.is_image);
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
  be.realize(*this, plan);
  be.begin_frame(plan.aliased_bytes);
  for (uint32_t p : plan.order) {
    for (const Transition& t : plan.transitions)
      if (t.pass == p) be.transition(t.resource, t.from, t.to);
    const Pass& pass = passes_[p];
    be.begin_pass(pass.name, pass.queue == QueueType::AsyncCompute);
    if (pass.exec) {
      PassContext ctx{pass.name, be};
      pass.exec(ctx);
    }
    be.end_pass();
  }
  for (const Transition& t : plan.transitions)
    if (t.pass == kFinalPass) be.transition(t.resource, t.from, t.to);
  be.end_frame();
}

}  // namespace ignis
