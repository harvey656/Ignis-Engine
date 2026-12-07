// Windowed D3D12: SDL3 window -> HWND -> flip-model swapchain, with a live resize. Shader-free (clear passes), so it
// also runs where no HLSL compiler exists (Wine). Exit 77 = SKIP (no display / no device).
#include <cstdio>

#include "check.h"
#include "platform/window.h"
#include "render/d3d12/d3d12_backend.h"
#include "render/render_graph.h"
using namespace ignis;

int main() {
  std::string err;
  auto window = Window::create("ignis d3d12 window test", 320, 200, &err, WindowApi::None);
  if (!window) {
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  D3D12BackendDesc desc;
  desc.validation = true;
  desc.hwnd = window->native_handle();
  CHECK(desc.hwnd != nullptr);
  Window* w = window.get();
  desc.drawable_size = [w](uint32_t& pw, uint32_t& ph) { w->pixel_size(pw, ph); };
  auto be = D3D12Backend::create(desc, &err);
  if (!be) {
    std::printf("SKIP: %s\n", err.c_str());
    return 77;
  }
  std::printf("adapter: %s, driver: %s\n", be->adapter_name(), window->video_driver());
  CHECK(!be->headless());

  uint32_t frames = 0, first_w = 0, last_w = 0;
  for (int i = 0; i < 90; ++i) {
    window->pump();
    if (i == 30) window->resize(480, 300);
    if (i == 60) window->resize(260, 260);
    if (!be->acquire()) continue;
    if (!first_w) first_w = be->width();
    last_w = be->width();
    // The graph is rebuilt every frame, so the hdr image tracks the swapchain size after a resize.
    RenderGraph fg;
    auto fbb = fg.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    auto fhdr = fg.create_image("hdr", {be->width(), be->height(), Format::RGBA16_FLOAT});
    fg.add_pass("scene", QueueType::Graphics, [&](PassBuilder& b) { b.write(fhdr, Usage::ColorTarget); },
                [&](PassContext& c) {
                  auto& d = static_cast<D3D12Backend&>(c.backend);
                  const float col[4] = {0.1f, 0.2f, 0.3f, 1};
                  d.cmd()->ClearRenderTargetView(d.image(fhdr).rtv, col, 0, nullptr);
                });
    fg.add_pass("present", QueueType::Graphics, [&](PassBuilder& b) { b.read(fhdr, Usage::ShaderRead); b.write(fbb, Usage::ColorTarget); },
                [&](PassContext& c) {
                  auto& d = static_cast<D3D12Backend&>(c.backend);
                  const float col[4] = {0.8f, 0.4f, 0.1f, 1};
                  d.cmd()->ClearRenderTargetView(d.image(fbb).rtv, col, 0, nullptr);
                });
    auto plan = fg.compile();
    be->bind_backbuffer(fbb);
    fg.execute(plan, *be);
    ++frames;
  }
  be->wait_idle();
  std::printf("%u frames presented, width %u -> %u, validation messages: %u\n", frames, first_w, last_w, be->validation_messages());
  CHECK(frames >= 60);
  CHECK(first_w != last_w || be->height() != 200);  // the swapchain followed at least one resize
  CHECK(be->validation_messages() == 0);
  std::puts("d3d12 window OK");
}
