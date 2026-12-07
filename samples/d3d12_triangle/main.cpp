// d3d12_triangle: Direct3D 12 demo driven by the Ignis render graph (Windows).
//   d3d12_triangle                 windowed (SDL3), runs until closed / Esc
//   d3d12_triangle --frames N      windowed, exit after N frames
//   d3d12_triangle --headless OUT.ppm   offscreen render of one frame, written as PPM
//   --resize-test                  resize the window mid-run to exercise swapchain resizing
//   --particles / --sync-compute   GPU particle simulation on the compute queue (or graphics queue)
//   --validation                   enable the D3D12 debug layer (needs "Graphics Tools")
//   --pso-cache FILE               persist the pipeline-state library in FILE
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "demo_d3d12.h"
#include "platform/window.h"

using namespace ignis;

int main(int argc, char** argv) {
  bool validation = false, headless = false, resize_test = false, particles = false, async_compute = true;
  int max_frames = -1;
  std::string out_path, pso_cache;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--validation")) validation = true;
    else if (!std::strcmp(argv[i], "--resize-test")) resize_test = true;
    else if (!std::strcmp(argv[i], "--particles")) particles = true;
    else if (!std::strcmp(argv[i], "--sync-compute")) async_compute = false;
    else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) max_frames = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--pso-cache") && i + 1 < argc) pso_cache = argv[++i];
    else if (!std::strcmp(argv[i], "--headless") && i + 1 < argc) { headless = true; out_path = argv[++i]; }
  }

  std::string err;
  std::unique_ptr<Window> window;
  D3D12BackendDesc desc;
  desc.validation = validation;
  desc.pipeline_cache_path = pso_cache;
  desc.width = 640;
  desc.height = 360;
  if (!headless) {
    window = Window::create("Ignis - d3d12_triangle", 1280, 720, &err, WindowApi::None);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
    desc.hwnd = window->native_handle();
    if (!desc.hwnd) { std::fprintf(stderr, "window has no Win32 handle (is this a Windows build?)\n"); return 1; }
    Window* w = window.get();
    desc.drawable_size = [w](uint32_t& pw, uint32_t& ph) { w->pixel_size(pw, ph); };
  }

  auto be = D3D12Backend::create(desc, &err);
  if (!be) { std::fprintf(stderr, "d3d12: %s\n", err.c_str()); return 1; }
  std::printf("adapter: %s (%s), debug layer: %s, pipeline cache: %s\n", be->adapter_name(), headless ? "headless" : window->video_driver(),
              be->validation_active() ? "active" : "off", be->pipeline_cache_supported() ? "available" : "unavailable");

  D3D12Demo demo(*be, D3D12DemoOptions{particles, async_compute});
  std::printf("pipelines from cache: %u\n", be->pipeline_cache_hits());

  if (headless) {
    be->acquire();
    be->request_readback();
    demo.render(*be);
    std::vector<uint8_t> px;
    uint32_t w, h;
    if (!be->read_back(px, w, h)) { std::fprintf(stderr, "readback failed\n"); return 1; }
    FILE* f = std::fopen(out_path.c_str(), "wb");
    if (!f) { std::perror("fopen"); return 1; }
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (size_t i = 0; i < size_t(w) * h; ++i) std::fwrite(&px[i * 4], 1, 3, f);
    std::fclose(f);
    std::printf("wrote %s (%ux%u), validation messages: %u\n", out_path.c_str(), w, h, be->validation_messages());
    return be->validation_messages() == 0 ? 0 : 2;
  }

  int frame = 0;
  while (window->pump() && (max_frames < 0 || frame < max_frames)) {
    if (resize_test && frame == 20) window->resize(800, 450);
    if (resize_test && frame == 40) window->resize(1000, 300);
    if (!be->acquire()) continue;
    demo.render(*be, uint32_t(frame));
    ++frame;
  }
  const auto st = be->stats();
  std::printf("%d frames; %u submissions, %u cross-queue waits; validation messages: %u\n", frame, st.submissions,
              st.cross_queue_waits, be->validation_messages());
  return 0;
}
