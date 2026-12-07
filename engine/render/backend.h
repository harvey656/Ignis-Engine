// Backend-neutral execution interface. Concrete backends (Vulkan 1.3, D3D12,
// ...) implement this; the render graph never touches a graphics API directly.
#pragma once
#include <cstdint>
#include <string>

namespace ignis {

struct BackendStats {
  uint32_t frames = 0;
  uint32_t passes = 0;
  uint32_t barriers = 0;
  uint64_t heap_bytes = 0;
};

class IRenderBackend {
public:
  virtual ~IRenderBackend() = default;
  virtual const char* name() const = 0;
  virtual void begin_frame(uint64_t transient_heap_bytes) = 0;
  virtual void barrier(const std::string& resource, bool cross_queue) = 0;
  virtual void begin_pass(const std::string& name, bool async_compute) = 0;
  virtual void end_pass() = 0;
  virtual void end_frame() = 0;
  virtual BackendStats stats() const = 0;
};

// Headless backend: records statistics, touches no GPU. Used by tests/CI/servers.
IRenderBackend* create_null_backend();  // caller deletes

}  // namespace ignis
