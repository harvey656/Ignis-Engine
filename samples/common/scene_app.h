// Shared by the samples: a window-or-headless Vulkan / D3D12 backend plus its scene renderer behind one small interface.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "platform/window.h"
#include "render/scene_view.h"
#include "render/shader_reload.h"
#ifdef IGNIS_WITH_VULKAN_BACKEND
#include "render/vulkan/vk_scene_renderer.h"
#include "render/vulkan/vk_ui_renderer.h"
#endif
#ifdef IGNIS_WITH_D3D12_BACKEND
#include "render/d3d12/d3d12_scene_renderer.h"
#include "render/d3d12/d3d12_ui_renderer.h"
#endif

namespace ignis {

#ifdef IGNIS_WITH_VULKAN_BACKEND
struct VulkanApp {
  static constexpr WindowApi kWindowApi = WindowApi::Vulkan;
  std::unique_ptr<VulkanBackend> be;
  std::unique_ptr<VkSceneRenderer> renderer;
  std::unique_ptr<VkUiRenderer> ui;    // made on first use (ui_renderer())
  uint32_t width = 960, height = 540;  // headless target size (set before init)
  PresentMode present = PresentMode::VSync;   // windowed (set before init; be->set_present_mode later)
  const char* adapter() const { return be->device_name(); }
  VkUiRenderer& ui_renderer() { if (!ui) ui = std::make_unique<VkUiRenderer>(*be); return *ui; }
  bool init(Window* w, bool validation, const SceneAssets& assets, std::string* err) {
    VulkanBackendDesc d;
    d.validation = validation;
    d.width = width;
    d.height = height;
    d.present_mode = present;
    if (w) {
      d.instance_extensions = w->vulkan_instance_extensions();
      d.create_surface = [w](VkInstance i) { return reinterpret_cast<VkSurfaceKHR>(w->create_vulkan_surface(i)); };
      d.drawable_size = [w](uint32_t& pw, uint32_t& ph) { w->pixel_size(pw, ph); };
    }
    be = VulkanBackend::create(d, err);
    if (!be) return false;
    std::printf("vulkan: %s\n", be->device_name());
    try { renderer = std::make_unique<VkSceneRenderer>(*be, assets); } catch (const std::exception& e) { *err = e.what(); return false; }
    return true;
  }
  void sync() { renderer->sync(); }  // after appending meshes / textures / materials to the assets
  // Hot shader reload (render/shader_reload.h): recompiles changed sources and rebuilds the renderers' pipelines.
  ShaderLibrary::Refresh reload_shaders(bool force = false) { return refresh_and_reload(be->shaders(), force, renderer.get(), ui.get()); }
  uint32_t gpu_morph_targets() const { return renderer->gpu_morph_targets(); }
  bool acquire() { return be->acquire(); }
  SceneRenderStats render(World& w, Entity cam, const SceneRenderOptions& o) { return renderer->render(*be, w, cam, o); }
  // The scene, then the runtime UI (a UiFrame sized to the backbuffer) as the last pass, after tone mapping. A null / empty frame renders just the scene.
  SceneRenderStats render(World& w, Entity cam, const SceneRenderOptions& o, const ui::UiFrame* ui_frame, ui::GlyphAtlas* atlas) {
    if (!ui_frame || ui_frame->indices.empty() || !atlas) return renderer->render(*be, w, cam, o);
    ViewSpec view;
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    SceneRenderOptions opt = o;
    opt.draw_scene = view_from_camera(w, cam, float(be->width()) / float(std::max(be->height(), 1u)), &view);
    SceneRenderStats stats = renderer->add_passes(g, w, view, bb, be->width(), be->height(), opt);
    ui_renderer().add_pass(g, bb, *ui_frame, *atlas);
    be->bind_backbuffer(bb);
    CompiledGraph plan = g.compile();
    g.execute(plan, *be);
    return stats;
  }
  void request_readback() { be->request_readback(); }
  bool read_back(std::vector<uint8_t>& px, uint32_t& w, uint32_t& h) { return be->read_back(px, w, h); }
  uint32_t validation_messages() { return be->validation_messages(); }
};
#endif

#ifdef IGNIS_WITH_D3D12_BACKEND
struct D3D12App {
  static constexpr WindowApi kWindowApi = WindowApi::None;
  std::unique_ptr<D3D12Backend> be;
  std::unique_ptr<D3D12SceneRenderer> renderer;
  std::unique_ptr<D3D12UiRenderer> ui;  // made on first use (ui_renderer())
  uint32_t width = 960, height = 540;  // headless target size (set before init)
  PresentMode present = PresentMode::VSync;   // windowed (set before init; be->set_present_mode later)
  const char* adapter() const { return be->adapter_name(); }
  D3D12UiRenderer& ui_renderer() { if (!ui) ui = std::make_unique<D3D12UiRenderer>(*be); return *ui; }
  ~D3D12App() { ui.reset(); renderer.reset(); }  // before the backend
  bool init(Window* w, bool validation, const SceneAssets& assets, std::string* err) {
    D3D12BackendDesc d;
    d.validation = validation;
    d.width = width;
    d.height = height;
    d.present_mode = present;
    if (w) {
      d.hwnd = w->native_handle();
      if (!d.hwnd) { *err = "window has no Win32 handle"; return false; }
      d.drawable_size = [w](uint32_t& pw, uint32_t& ph) { w->pixel_size(pw, ph); };
    }
    be = D3D12Backend::create(d, err);
    if (!be) return false;
    std::printf("d3d12: %s\n", be->adapter_name());
    try { renderer = std::make_unique<D3D12SceneRenderer>(*be, assets); } catch (const std::exception& e) { *err = e.what(); return false; }
    return true;
  }
  void sync() { renderer->sync(); }  // after appending meshes / textures / materials to the assets
  // Hot shader reload (render/shader_reload.h): recompiles changed sources and rebuilds the renderers' pipelines.
  ShaderLibrary::Refresh reload_shaders(bool force = false) { return refresh_and_reload(be->shaders(), force, renderer.get(), ui.get()); }
  uint32_t gpu_morph_targets() const { return renderer->gpu_morph_targets(); }
  bool acquire() { return be->acquire(); }
  SceneRenderStats render(World& w, Entity cam, const SceneRenderOptions& o) { return renderer->render(*be, w, cam, o); }
  // The scene, then the runtime UI (a UiFrame sized to the backbuffer) as the last pass, after tone mapping. A null / empty frame renders just the scene.
  SceneRenderStats render(World& w, Entity cam, const SceneRenderOptions& o, const ui::UiFrame* ui_frame, ui::GlyphAtlas* atlas) {
    if (!ui_frame || ui_frame->indices.empty() || !atlas) return renderer->render(*be, w, cam, o);
    ViewSpec view;
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    SceneRenderOptions opt = o;
    opt.draw_scene = view_from_camera(w, cam, float(be->width()) / float(std::max(be->height(), 1u)), &view);
    SceneRenderStats stats = renderer->add_passes(g, w, view, bb, be->width(), be->height(), opt);
    ui_renderer().add_pass(g, bb, *ui_frame, *atlas);
    be->bind_backbuffer(bb);
    CompiledGraph plan = g.compile();
    g.execute(plan, *be);
    return stats;
  }
  void request_readback() { be->request_readback(); }
  bool read_back(std::vector<uint8_t>& px, uint32_t& w, uint32_t& h) { return be->read_back(px, w, h); }
  uint32_t validation_messages() { return be->validation_messages(); }
};
#endif

}  // namespace ignis
