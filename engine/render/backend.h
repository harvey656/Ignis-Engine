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

// How finished frames reach the window (ignored headless).
//   VSync: wait for the display's refresh: no tearing, the frame rate is capped at the refresh rate, a frame late by a little waits a whole refresh.
//   Fast:  no tearing and no cap: a newer frame replaces one not shown yet (Vulkan mailbox; D3D12 sync interval 0). Where the driver has no
//          mailbox mode it falls back to VSync.
//   Off:   every frame is shown at once: the lowest latency, may tear (Vulkan immediate, D3D12 tearing where the system allows it; else Fast).
enum class PresentMode : uint32_t { VSync = 0, Fast = 1, Off = 2 };
inline const char* present_mode_name(PresentMode m) { return m == PresentMode::Fast ? "fast" : m == PresentMode::Off ? "off" : "vsync"; }
// "vsync" / "on", "fast" / "mailbox", "off" / "immediate"; false for anything else.
inline bool parse_present_mode(const char* s, PresentMode* out) {
  if (!s) return false;
  auto eq = [s](const char* t) { const char* a = s; for (; *a && *t; ++a, ++t) if ((*a | 0x20) != *t) return false; return !*a && !*t; };
  if (eq("vsync") || eq("on")) { *out = PresentMode::VSync; return true; }
  if (eq("fast") || eq("mailbox")) { *out = PresentMode::Fast; return true; }
  if (eq("off") || eq("immediate")) { *out = PresentMode::Off; return true; }
  return false;
}

struct BackendStats {
  uint32_t frames = 0;
  uint32_t passes = 0;
  uint32_t barriers = 0;   // resource state transitions issued
  uint32_t submissions = 0;       // queue submissions (batches)
  uint32_t cross_queue_waits = 0; // inter-queue semaphore waits
  uint64_t heap_bytes = 0;
  uint64_t gpu_waits = 0;         // whole-GPU waits (wait_idle) so far: each one stalls the CPU until the GPU is idle, a hitch if it happens while rendering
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
