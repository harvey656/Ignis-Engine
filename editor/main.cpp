// ignis_editor: scene editor (Vulkan). Docking ImGui UI around a viewport that renders the live World through the
// forward renderer into a texture.
//   ignis_editor [--project FILE.ignis] [--validation]
//   --headless-ui OUT.png [--size WxH] [--frames N] [--import FILE.gltf] [--select NAME] [--click X,Y]...
//        render the editor offscreen (no window) and save the last frame; used to check the UI automatically.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include "editor_ui.h"
#include "platform/window.h"
#include "png_write.h"
#include "render/vulkan/vk_scene_renderer.h"

using namespace ignis;
using namespace ignis::editor;

namespace {
struct Options {
  std::string project, headless_png, import_gltf, select_name;
  uint32_t width = 1600, height = 900;
  int frames = 12;
  bool validation = false;
  std::vector<std::pair<float, float>> clicks;
  float drag[4] = {0, 0, 0, 0};
  bool has_drag = false;
};

bool parse_args(int argc, char** argv, Options* o) {
  for (int i = 1; i < argc; ++i) {
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
    if (!std::strcmp(argv[i], "--project")) { const char* v = next(); if (!v) return false; o->project = v; }
    else if (!std::strcmp(argv[i], "--headless-ui")) { const char* v = next(); if (!v) return false; o->headless_png = v; }
    else if (!std::strcmp(argv[i], "--import")) { const char* v = next(); if (!v) return false; o->import_gltf = v; }
    else if (!std::strcmp(argv[i], "--select")) { const char* v = next(); if (!v) return false; o->select_name = v; }
    else if (!std::strcmp(argv[i], "--frames")) { const char* v = next(); if (!v) return false; o->frames = std::atoi(v); }
    else if (!std::strcmp(argv[i], "--size")) {
      const char* v = next();
      unsigned w, h;
      if (!v || std::sscanf(v, "%ux%u", &w, &h) != 2) return false;
      o->width = w; o->height = h;
    } else if (!std::strcmp(argv[i], "--click")) {
      const char* v = next();
      float x, y;
      if (!v || std::sscanf(v, "%f,%f", &x, &y) != 2) return false;
      o->clicks.emplace_back(x, y);
    } else if (!std::strcmp(argv[i], "--drag")) {
      const char* v = next();
      if (!v || std::sscanf(v, "%f,%f,%f,%f", &o->drag[0], &o->drag[1], &o->drag[2], &o->drag[3]) != 4) return false;
      o->has_drag = true;
    } else if (!std::strcmp(argv[i], "--validation")) o->validation = true;
    else return false;
  }
  return true;
}

void check_vk(VkResult r) {
  if (r != VK_SUCCESS) std::fprintf(stderr, "imgui vulkan error %d\n", int(r));
}
}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!parse_args(argc, argv, &opt)) {
    std::fprintf(stderr, "usage: ignis_editor [--project FILE.ignis] [--validation]\n"
                         "       ignis_editor --headless-ui OUT.png [--size WxH] [--frames N] [--import F.gltf] [--select NAME] [--click X,Y] [--drag X0,Y0,X1,Y1]\n");
    return 1;
  }
  const bool headless = !opt.headless_png.empty();
  std::string err;
  std::unique_ptr<Window> window;
  if (!headless) {
    window = Window::create("Ignis Editor", 1600, 900, &err, WindowApi::Vulkan);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
    window->set_quit_on_escape(false);
    window->set_auto_look(false);
    window->set_intercept_close(true);
  }

  VulkanBackendDesc bd;
  bd.app_name = "Ignis Editor";
  bd.validation = opt.validation;
  bd.width = opt.width;
  bd.height = opt.height;
  if (window) {
    Window* w = window.get();
    bd.instance_extensions = w->vulkan_instance_extensions();
    bd.create_surface = [w](VkInstance i) { return reinterpret_cast<VkSurfaceKHR>(w->create_vulkan_surface(i)); };
    bd.drawable_size = [w](uint32_t& pw, uint32_t& ph) { w->pixel_size(pw, ph); };
  }
  std::unique_ptr<VulkanBackend> be = VulkanBackend::create(bd, &err);
  if (!be) {
    std::fprintf(stderr, "vulkan: %s\n", err.c_str());
    return headless ? 77 : 1;  // 77 = skipped by ctest (no usable Vulkan device)
  }
  std::printf("vulkan: %s\n", be->device_name());

  Document doc;
  std::unique_ptr<VkSceneRenderer> renderer;
  try {
    renderer = std::make_unique<VkSceneRenderer>(*be);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "renderer: %s\n", e.what());
    return 1;
  }
  uint64_t synced_revision = 0;
  auto sync_assets = [&] {
    if (synced_revision == doc.assets_revision()) return;
    be->wait_idle();
    renderer->set_assets(&doc.assets);
    renderer->sync();
    synced_revision = doc.assets_revision();
  };

  // viewport texture descriptor layout (one sampled image, compatible with ImGui's texture set)
  VkDescriptorSetLayout vp_layout = VK_NULL_HANDLE;
  {
    VkDescriptorSetLayoutBinding b{};
    b.binding = 0;
    b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    b.descriptorCount = 1;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    ci.bindingCount = 1;
    ci.pBindings = &b;
    vkCreateDescriptorSetLayout(be->device(), &ci, nullptr, &vp_layout);
    be->defer_destroy([vp_layout](VkDevice d) { vkDestroyDescriptorSetLayout(d, vp_layout, nullptr); });
  }

  // ---- ImGui ---------------------------------------------------------------------------------------------------------------
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = headless ? nullptr : "ignis_editor.ini";
  float dpi = 1.f;
  if (window) {
    dpi = SDL_GetWindowDisplayScale(static_cast<SDL_Window*>(window->sdl_window()));
    if (!(dpi > 0.f)) dpi = 1.f;
    window->set_event_hook([](const void* e) { ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(e)); });
    ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(window->sdl_window()));
  }
  const VkFormat bb_format = be->backbuffer_format_hint();
  {
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = be->context().instance;
    ii.PhysicalDevice = be->context().phys;
    ii.Device = be->device();
    ii.QueueFamily = be->context().family;
    ii.Queue = be->context().queue;
    ii.DescriptorPoolSize = 64;
    ii.MinImageCount = 2;
    ii.ImageCount = 3;
    ii.PipelineCache = be->pipeline_cache();
    ii.UseDynamicRendering = true;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &bb_format;
    ii.CheckVkResultFn = check_vk;
    if (!ImGui_ImplVulkan_Init(&ii)) { std::fprintf(stderr, "imgui vulkan init failed\n"); return 1; }
  }

  EditorUi ui(doc);
  const bool srgb = bb_format == VK_FORMAT_R8G8B8A8_SRGB || bb_format == VK_FORMAT_B8G8R8A8_SRGB;
  ui.setup_style(srgb, dpi);
  ui.set_backend_name(std::string("vulkan: ") + be->device_name());
  if (!opt.project.empty()) {
    if (!ui.open_project(opt.project)) { std::fprintf(stderr, "cannot open %s\n", opt.project.c_str()); }
  } else {
    ui.new_project();
  }
  if (!opt.import_gltf.empty()) ui.import_gltf(opt.import_gltf);
  if (!opt.select_name.empty())
    for (uint64_t u : doc.all_uids())
      if (doc.name_of(u) == opt.select_name) { doc.select(u); break; }

  int frame = 0;
  auto last = std::chrono::steady_clock::now();
  float fps = 60.f;
  std::string title;
  SceneRenderStats stats;
  bool running = true;
  while (running) {
    if (window) {
      if (!window->pump()) break;
      if (window->consume_close_request()) ui.request_quit();
    } else if (frame >= opt.frames) {
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - last).count();
    last = now;
    if (headless) dt = 1.f / 60.f;
    dt = std::min(dt, 0.1f);
    fps = fps * 0.9f + 0.1f / std::max(dt, 1e-4f);

    if (!be->acquire()) {
      if (window) SDL_Delay(10);
      continue;
    }
    sync_assets();

    FrameInput in;
    in.dt = dt;
    if (window) {
      window->consume_mouse_delta(in.look_dx, in.look_dy);
      in.key_w = window->key_down(Key::W); in.key_a = window->key_down(Key::A);
      in.key_s = window->key_down(Key::S); in.key_d = window->key_down(Key::D);
      in.key_q = window->key_down(Key::Q); in.key_e = window->key_down(Key::E);
      in.key_shift = window->key_down(Key::Shift); in.key_ctrl = window->key_down(Key::Ctrl);
    }

    ImGui_ImplVulkan_NewFrame();
    if (window) {
      ImGui_ImplSDL3_NewFrame();
    } else {
      io.DisplaySize = ImVec2(float(be->width()), float(be->height()));
      io.DisplayFramebufferScale = ImVec2(1, 1);
      io.DeltaTime = dt;
      // scripted clicks: move at frame 6+3k, press next frame, release the one after
      for (size_t k = 0; k < opt.clicks.size(); ++k) {
        const int f0 = 6 + 3 * int(k);
        if (frame == f0) io.AddMousePosEvent(opt.clicks[k].first, opt.clicks[k].second);
        if (frame == f0 + 1) io.AddMouseButtonEvent(0, true);
        if (frame == f0 + 2) io.AddMouseButtonEvent(0, false);
      }
      if (opt.has_drag) {  // left-drag from (x0,y0) to (x1,y1) over 6 frames, starting at frame 4
        const int f0 = 4;
        if (frame == f0) io.AddMousePosEvent(opt.drag[0], opt.drag[1]);
        if (frame == f0 + 1) io.AddMouseButtonEvent(0, true);
        if (frame > f0 + 1 && frame <= f0 + 6) {
          const float t = float(frame - f0 - 1) / 5.f;
          io.AddMousePosEvent(opt.drag[0] + (opt.drag[2] - opt.drag[0]) * t, opt.drag[1] + (opt.drag[3] - opt.drag[1]) * t);
        }
        if (frame == f0 + 8) io.AddMouseButtonEvent(0, false);
      }
    }
    ImGui::NewFrame();
    VkDescriptorSet vp_set = be->alloc_frame_set(vp_layout);
    ui.set_viewport_texture(reinterpret_cast<ImTextureID>(vp_set));
    ui.set_render_stats(stats, fps);
    ui.frame(in);
    ImGui::Render();
    if (window) window->set_looking(ui.wants_look());
    if (ui.wants_quit()) break;
    doc.update();
    if (window) {
      const std::string t = ui.window_title();
      if (t != title) { title = t; window->set_title(t); }
    }

    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    ResourceHandle vp;
    const bool draw_vp = ui.viewport_visible();
    if (draw_vp) {
      const uint32_t vw = ui.viewport_width(), vh = ui.viewport_height();
      vp = g.create_image("viewport", {vw, vh, Format::RGBA8_SRGB});
      SceneRenderOptions ro;
      ro.clear_color[0] = 0.045f; ro.clear_color[1] = 0.05f; ro.clear_color[2] = 0.06f;
      stats = renderer->add_passes(g, doc.world, ui.view(), vp, vw, vh, ro);
    }
    ImDrawData* dd = ImGui::GetDrawData();
    g.add_pass("imgui", QueueType::Graphics,
               [=](PassBuilder& b) {
                 if (draw_vp) b.read(vp, Usage::ShaderRead);
                 b.write(bb, Usage::ColorTarget);
               },
               [=, &be](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 if (draw_vp) {
                   VkDescriptorImageInfo ii{VK_NULL_HANDLE, vkb.image(vp).view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                   VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                   w.dstSet = vp_set;
                   w.descriptorCount = 1;
                   w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                   w.pImageInfo = &ii;
                   vkUpdateDescriptorSets(vkb.device(), 1, &w, 0, nullptr);
                 }
                 ImageRef tgt = vkb.image(bb);
                 VkCommandBuffer cb = vkb.cmd();
                 VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                 ca.imageView = tgt.view;
                 ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                 ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                 ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                 ca.clearValue.color = {{0.01f, 0.01f, 0.012f, 1.f}};
                 VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                 ri.renderArea = {{0, 0}, {tgt.width, tgt.height}};
                 ri.layerCount = 1;
                 ri.colorAttachmentCount = 1;
                 ri.pColorAttachments = &ca;
                 vkCmdBeginRendering(cb, &ri);
                 ImGui_ImplVulkan_RenderDrawData(dd, cb);
                 vkCmdEndRendering(cb);
                 (void)be;
               });
    be->bind_backbuffer(bb);
    if (headless && frame == opt.frames - 1) be->request_readback();
    CompiledGraph plan = g.compile();
    g.execute(plan, *be);
    ++frame;
  }

  int rc = 0;
  if (headless) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!be->read_back(px, w, h) || !write_png_rgba(opt.headless_png, px.data(), w, h)) {
      std::fprintf(stderr, "could not write %s\n", opt.headless_png.c_str());
      rc = 1;
    } else {
      std::printf("wrote %s (%ux%u), %zu entities, validation messages: %u\n", opt.headless_png.c_str(), w, h, doc.world.entity_count(), be->validation_messages());
      if (be->validation_messages() != 0) rc = 2;
    }
  }
  be->wait_idle();
  renderer.reset();
  ImGui_ImplVulkan_Shutdown();
  if (window) ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  return rc;
}
