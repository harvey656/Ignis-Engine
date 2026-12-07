// Declarative frame graph. Passes declare what they read/write (and how);
// compile() culls dead passes, orders them, computes transient-memory aliasing,
// resource state transitions, and async-compute overlap candidates. A backend
// then executes the compiled plan (Vulkan / D3D12 backends consume the same plan).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "render/backend.h"
#include "render/types.h"

namespace ignis {

struct ResourceHandle {
  uint32_t id = ~0u;
  bool valid() const { return id != ~0u; }
};

struct Access {
  ResourceHandle h;
  Usage usage;
};

class RenderGraph;

class PassBuilder {
public:
  void read(ResourceHandle r, Usage u = Usage::ShaderRead) { reads_.push_back({r, u}); }
  void write(ResourceHandle r, Usage u = Usage::ColorTarget) { writes_.push_back({r, u}); }
  // Pass has effects beyond its resource outputs (e.g. readback): never culled.
  void side_effect() { side_effect_ = true; }

private:
  friend class RenderGraph;
  std::vector<Access> reads_, writes_;
  bool side_effect_ = false;
};

struct PassContext {
  const std::string& pass_name;
  IRenderBackend& backend;
};

// Dependency (hazard) between two passes; used for queue sync decisions.
struct Barrier {
  uint32_t resource;
  uint32_t from_pass;  // index into graph passes
  uint32_t to_pass;
  bool cross_queue;
};

// Resource state change required immediately before `pass` executes.
// pass == kFinalPass means "after the last pass" (imported resources' final state).
constexpr uint32_t kFinalPass = ~0u;
struct Transition {
  uint32_t pass;
  uint32_t resource;
  Usage from;
  Usage to;
  // Queue that performs the transition. Only differs from Graphics for kFinalPass transitions of imported
  // buffers whose last user is an async compute pass (so the barrier is ordered after that work).
  QueueType queue = QueueType::Graphics;
};

struct AliasSlot {
  uint64_t size = 0;
  std::vector<uint32_t> resources;  // transient resources sharing this block, in lifetime order
};

struct CompiledGraph {
  std::vector<uint32_t> order;       // executed pass indices
  std::vector<uint32_t> culled;      // removed pass indices
  std::vector<Barrier> barriers;
  std::vector<Transition> transitions;
  std::vector<AliasSlot> slots;
  std::vector<int32_t> resource_slot;      // per resource: slot index or -1 (imported / unused)
  std::vector<uint32_t> resource_usage;    // per resource: bitmask of usage_bit() over live passes
  std::vector<uint8_t> resource_queues;    // per resource: bit0 = graphics queue uses it, bit1 = async compute
  uint64_t naive_bytes = 0;            // sum of transient sizes
  uint64_t aliased_bytes = 0;          // sum of slot sizes
  uint64_t signature = 0;              // hash of everything a backend allocates from; equal => reusable
  std::vector<std::pair<uint32_t, uint32_t>> async_overlap;  // (compute pass, graph pass) that may overlap
};

struct ResourceInfo {
  std::string name;
  uint64_t size = 0;      // bytes (declared, or estimated from desc)
  bool imported = false;
  bool is_image = false;
  bool is_buffer = false;
  ImageDesc image;
  Usage initial = Usage::Undefined;  // imported: state on entry
  Usage final = Usage::Undefined;    // imported: required state on exit (Undefined = leave as is)
};

class RenderGraph {
public:
  using SetupFn = std::function<void(PassBuilder&)>;
  using ExecFn = std::function<void(PassContext&)>;
  // Lets a backend report real allocation sizes for images when planning aliasing.
  using SizeQuery = std::function<uint64_t(const ImageDesc&)>;

  // Imported = owned outside the graph (swapchain image, history buffers). Always live.
  ResourceHandle import_resource(const std::string& name, Usage initial = Usage::Undefined, Usage final = Usage::Undefined);
  // Imported buffer: persistent, owned outside the graph (bind it per frame with the backend's bind_buffer()).
  // `initial` is the state it is in on entry, `final` the state the graph leaves it in (Undefined = leave as is).
  // Passes on either queue may use it; cross-queue ordering and cross-frame visibility are handled like transients.
  ResourceHandle import_buffer(const std::string& name, uint64_t size_bytes, Usage initial, Usage final);
  // Transient = lives only inside the frame; memory is aliased by compile().
  ResourceHandle create_transient(const std::string& name, uint64_t size_bytes);
  ResourceHandle create_image(const std::string& name, const ImageDesc& desc);
  ResourceHandle create_buffer(const std::string& name, uint64_t size_bytes);

  void add_pass(const std::string& name, QueueType queue, SetupFn setup, ExecFn exec);

  // Throws std::runtime_error on invalid graphs (read of never-written transient, misused usage).
  CompiledGraph compile(const SizeQuery& size_of = {}) const;
  void execute(const CompiledGraph& plan, IRenderBackend& backend) const;

  const std::string& pass_name(uint32_t i) const { return passes_[i].name; }
  const std::string& resource_name(uint32_t i) const { return resources_[i].name; }
  const ResourceInfo& resource(uint32_t i) const { return resources_[i]; }
  size_t pass_count() const { return passes_.size(); }
  size_t resource_count() const { return resources_.size(); }

private:
  struct Pass {
    std::string name;
    QueueType queue;
    ExecFn exec;
    std::vector<Access> reads, writes;
    bool side_effect;
  };
  std::vector<ResourceInfo> resources_;
  std::vector<Pass> passes_;
};

}  // namespace ignis
