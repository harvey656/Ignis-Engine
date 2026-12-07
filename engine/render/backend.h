// Backend-neutral execution interface. Concrete backends (Vulkan 1.3, D3D12,
// ...) implement this; the render graph never touches a graphics API directly.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "render/types.h"

namespace ignis {

class RenderGraph;
struct CompiledGraph;

// Describes the pass about to be recorded. `wait_on` lists passes on the *other* queue whose results
// this pass consumes (or must be ordered after); `signals` is true if some other-queue pass waits on this one.
struct PassInfo {
  uint32_t index;
  const std::string& name;
  QueueType queue;
  const std::vector<uint32_t>& wait_on;
  bool signals;
};

struct BackendStats {
  uint32_t frames = 0;
  uint32_t passes = 0;
  uint32_t barriers = 0;   // resource state transitions issued
  uint32_t submissions = 0;       // queue submissions (batches)
  uint32_t cross_queue_waits = 0; // inter-queue semaphore waits
  uint64_t heap_bytes = 0;
};

class IRenderBackend {
public:
  virtual ~IRenderBackend() = default;
  virtual const char* name() const = 0;
  // Allocate/refresh GPU resources for the compiled plan (cached by plan signature).
  virtual void realize(const RenderGraph&, const CompiledGraph&) {}
  virtual void begin_frame(uint64_t transient_heap_bytes) = 0;
  virtual void transition(uint32_t resource, Usage from, Usage to) = 0;
  // Called after begin_pass: transitions for the pass arrive between begin_pass and the pass callback.
  virtual void begin_pass(const PassInfo& pass) = 0;
  virtual void end_pass() = 0;
  virtual void end_frame() = 0;
  virtual BackendStats stats() const = 0;
};

// Headless backend: records statistics, touches no GPU. Used by tests/CI/servers.
IRenderBackend* create_null_backend();  // caller deletes

}  // namespace ignis
