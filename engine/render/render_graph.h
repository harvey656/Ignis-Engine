// Declarative frame graph. Passes declare what they read/write; compile()
// culls dead passes, orders them, computes transient-memory aliasing,
// barriers, and async-compute overlap candidates. A backend then executes the
// compiled plan (Vulkan / D3D12 backends consume the same plan).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "render/backend.h"

namespace ignis {

enum class QueueType : uint8_t { Graphics, AsyncCompute };

struct ResourceHandle {
  uint32_t id = ~0u;
  bool valid() const { return id != ~0u; }
};

class RenderGraph;

class PassBuilder {
public:
  void read(ResourceHandle r) { reads_.push_back(r); }
  void write(ResourceHandle r) { writes_.push_back(r); }
  // Pass has effects beyond its resource outputs (e.g. readback): never culled.
  void side_effect() { side_effect_ = true; }

private:
  friend class RenderGraph;
  std::vector<ResourceHandle> reads_, writes_;
  bool side_effect_ = false;
};

struct PassContext {
  const std::string& pass_name;
  IRenderBackend& backend;
};

struct Barrier {
  uint32_t resource;
  uint32_t from_pass;  // index into graph passes
  uint32_t to_pass;
  bool cross_queue;
};

struct AliasSlot {
  uint64_t size = 0;
  std::vector<uint32_t> resources;  // transient resources sharing this block, in lifetime order
};

struct CompiledGraph {
  std::vector<uint32_t> order;       // executed pass indices
  std::vector<uint32_t> culled;      // removed pass indices
  std::vector<Barrier> barriers;
  std::vector<AliasSlot> slots;
  std::vector<int32_t> resource_slot;  // per resource: slot index or -1 (imported / unused)
  uint64_t naive_bytes = 0;            // sum of transient sizes
  uint64_t aliased_bytes = 0;          // sum of slot sizes
  std::vector<std::pair<uint32_t, uint32_t>> async_overlap;  // (compute pass, graphics pass) that may overlap
};

class RenderGraph {
public:
  using SetupFn = std::function<void(PassBuilder&)>;
  using ExecFn = std::function<void(PassContext&)>;

  // Imported = owned outside the graph (swapchain image, history buffers). Always live.
  ResourceHandle import_resource(const std::string& name);
  // Transient = lives only inside the frame; memory is aliased by compile().
  ResourceHandle create_transient(const std::string& name, uint64_t size_bytes);

  void add_pass(const std::string& name, QueueType queue, SetupFn setup, ExecFn exec);

  // Throws std::runtime_error on invalid graphs (read of never-written transient).
  CompiledGraph compile() const;
  void execute(const CompiledGraph& plan, IRenderBackend& backend) const;

  const std::string& pass_name(uint32_t i) const { return passes_[i].name; }
  const std::string& resource_name(uint32_t i) const { return resources_[i].name; }
  size_t pass_count() const { return passes_.size(); }

private:
  struct Resource {
    std::string name;
    uint64_t size;
    bool imported;
  };
  struct Pass {
    std::string name;
    QueueType queue;
    ExecFn exec;
    std::vector<ResourceHandle> reads, writes;
    bool side_effect;
  };
  std::vector<Resource> resources_;
  std::vector<Pass> passes_;
};

}  // namespace ignis
