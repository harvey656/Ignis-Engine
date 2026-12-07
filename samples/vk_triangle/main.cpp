// vk_triangle: Vulkan 1.3 demo driven by the Ignis render graph.
//   vk_triangle                    windowed (SDL3), runs until closed / Esc
//   vk_triangle --frames N         windowed, exit after N frames
//   vk_triangle --headless OUT.ppm offscreen render of one frame, written as PPM (no display needed)
//   --resize-test                  windowed: resize the window mid-run to exercise swapchain recreation
//   --particles                    add a GPU particle simulation (compute) drawn as additive points
//   --sync-compute                 with --particles: run the simulation on the graphics queue instead of async compute
//   --validation                   enable Vulkan validation layers
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "demo_renderer.h"
#include "platform/window.h"

using namespace ignis;

int main(int argc, char** argv) {
  bool validation = false, headless = false, resize_test = false, particles = false, async_compute = true;
  int max_frames = -1;
  std::string out_path;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--validation")) validation = true;
    else if (!std::strcmp(argv[i], "--resize-test")) resize_test = true;
    else if (!std::strcmp(argv[i], "--particles")) particles = true;
    else if (!std::strcmp(argv[i], "--sync-compute")) async_compute = false;
    else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) max_frames = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--headless") && i + 1 < argc) { headless = true; out_path = argv[++i]; }
  }

  std::string err;
  std::unique_ptr<Window> window;
  VulkanBackendDesc desc;
  desc.validation = validation;
  desc.width = 640;
  desc.height = 360;
  if (!headless) {
    window = Window::create("Ignis - vk_triangle", 1280, 720, &err);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
    Window* w = window.get();
    desc.instance_extensions = w->vulkan_instance_extensions();
    desc.create_surface = [w](VkInstance i) { return reinterpret_cast<VkSurfaceKHR>(w->create_vulkan_surface(i)); };
    desc.drawable_size = [w](uint32_t& pw, uint32_t& ph) { w->pixel_size(pw, ph); };
  }

  auto be = VulkanBackend::create(desc, &err);
  if (!be) { std::fprintf(stderr, "vulkan: %s\n", err.c_str()); return 1; }
  static const char* kModes[] = {"dedicated queue family", "separate queue", "shared queue"};
  std::printf("device: %s (%s), async compute: %s\n", be->device_name(), headless ? "headless" : window->video_driver(),
              kModes[int(be->compute_mode())]);

  DemoRenderer renderer(*be, DemoOptions{particles, async_compute});

  if (headless) {
    be->acquire();
    be->request_readback();
    renderer.render(*be);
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
    renderer.render(*be, uint32_t(frame));
    ++frame;
  }
  const auto& plan = renderer.last_plan();
  const auto st = be->stats();
  std::printf("%d frames; last graph: %zu passes, %zu transitions, %zu async-overlap pairs, aliased %llu / naive %llu bytes; "
              "%u submissions, %u cross-queue waits; validation messages: %u\n",
              frame, plan.order.size(), plan.transitions.size(), plan.async_overlap.size(), (unsigned long long)plan.aliased_bytes,
              (unsigned long long)plan.naive_bytes, st.submissions, st.cross_queue_waits, be->validation_messages());
  return 0;
}
