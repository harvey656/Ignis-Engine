#include "render/backend.h"

namespace ignis {
namespace {
class NullBackend final : public IRenderBackend {
public:
  const char* name() const override { return "null"; }
  void begin_frame(uint64_t heap) override { s_.heap_bytes = heap; }
  void transition(uint32_t, Usage, Usage) override { ++s_.barriers; }
  void begin_pass(const PassInfo& p) override {
    ++s_.passes;
    s_.cross_queue_waits += static_cast<uint32_t>(p.wait_on.size());
  }
  void end_pass() override {}
  void end_frame() override { ++s_.frames; }
  BackendStats stats() const override { return s_; }

private:
  BackendStats s_;
};
}  // namespace
IRenderBackend* create_null_backend() { return new NullBackend(); }
}  // namespace ignis
