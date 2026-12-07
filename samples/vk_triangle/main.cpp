// vk_triangle: Vulkan 1.3 demo driven by the Ignis render graph.
//   vk_triangle                    windowed (SDL3), runs until closed / Esc
//   vk_triangle --frames N         windowed, exit after N frames
//   vk_triangle --headless OUT.ppm offscreen render of one frame, written as PPM (no display needed)
//   --resize-test                  windowed: resize the window mid-run to exercise swapchain recreation
//   --validation                   enable Vulkan validation layers
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "demo_renderer.h"
#include "platform/window.h"

using namespace ignis;

int main(int argc, char** argv) {
  bool validation = false, headless = false, resize_test = false;
  int max_frames = -1;
  std::string out_path;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--validation")) validation = true;
    else if (!std::strcmp(argv[i], "--resize-test")) resize_test = true;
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
  std::printf("device: %s (%s)\n", be->device_name(), headless ? "headless" : window->video_driver());

  DemoRenderer renderer(*be);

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
  std::printf("%d frames; last graph: %zu passes, %zu transitions, aliased %llu / naive %llu bytes; validation messages: %u\n",
              frame, plan.order.size(), plan.transitions.size(), (unsigned long long)plan.aliased_bytes,
              (unsigned long long)plan.naive_bytes, be->validation_messages());
  return 0;
}
