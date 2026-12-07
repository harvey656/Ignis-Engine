// fly_camera: explore a scene with the forward renderer on Vulkan or D3D12.
//   fly_camera                         procedural demo scene, window (SDL3), runs until closed / Esc
//   fly_camera --gltf FILE             load a .gltf/.glb instead and frame it
//   --api vulkan|d3d12                 backend (default: vulkan, or d3d12 in a build without Vulkan)
//   --frames N                         exit after N frames
//   --headless OUT.png                 offscreen: render (N, default 1) frames and write the last as a PNG
//   --hdr FILE.hdr                     light the scene with a Radiance HDR environment (image-based lighting)
//   --background                       draw the sky / environment behind the scene
//   --no-shadows                       disable shadow maps
//   --soft S                           soft shadows (PCSS), light size scale S (try 1)
//   --ssao                             screen-space ambient occlusion
//   --taa                              temporal anti-aliasing (jittered, history resolve)
//   --bloom                            bloom on bright pixels
//   --lights                           add the PBR / lights showcase to the demo scene
//   --validation                       enable the API's validation / debug layer
// Controls: hold the right mouse button and move the mouse to look; W/A/S/D move, Q/E (or Ctrl/Space) down/up,
// Shift = fast. Esc quits.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "demo_scene.h"
#include "platform/window.h"
#include "png_write.h"
#include "scene/fly_camera.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/gltf.h"
#include "asset/image.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#endif
#ifdef IGNIS_WITH_VULKAN_BACKEND
#include "render/vulkan/vk_scene_renderer.h"
#endif
#ifdef IGNIS_WITH_D3D12_BACKEND
#include "render/d3d12/d3d12_scene_renderer.h"
#endif

using namespace ignis;

#ifdef IGNIS_WITH_VULKAN_BACKEND
struct VulkanApp {
  static constexpr WindowApi kWindowApi = WindowApi::Vulkan;
  std::unique_ptr<VulkanBackend> be;
  std::unique_ptr<VkSceneRenderer> renderer;
  bool init(Window* w, bool validation, const SceneAssets& assets, std::string* err) {
    VulkanBackendDesc d;
    d.validation = validation;
    d.width = 960;
    d.height = 540;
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
  bool acquire() { return be->acquire(); }
  SceneRenderStats render(World& w, Entity cam, const SceneRenderOptions& o) { return renderer->render(*be, w, cam, o); }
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
  ~D3D12App() { renderer.reset(); }  // before the backend
  bool init(Window* w, bool validation, const SceneAssets& assets, std::string* err) {
    D3D12BackendDesc d;
    d.validation = validation;
    d.width = 960;
    d.height = 540;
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
  bool acquire() { return be->acquire(); }
  SceneRenderStats render(World& w, Entity cam, const SceneRenderOptions& o) { return renderer->render(*be, w, cam, o); }
  void request_readback() { be->request_readback(); }
  bool read_back(std::vector<uint8_t>& px, uint32_t& w, uint32_t& h) { return be->read_back(px, w, h); }
  uint32_t validation_messages() { return be->validation_messages(); }
};
#endif

struct Options {
  std::string api, gltf, headless_png;
  int frames = -1;
  bool validation = false;
  bool lights = false, no_shadows = false, background = false, ssao = false, bloom = false, taa = false;
  float soft = 0.f;
  std::string hdr;
};

// World-space bounds of everything drawable, used to frame loaded models.
static bool scene_bounds(World& world, const SceneAssets& a, float lo[3], float hi[3]) {
  bool any = false;
  for (int i = 0; i < 3; ++i) { lo[i] = 1e30f; hi[i] = -1e30f; }
  world.each<MeshRenderer, WorldMatrix>([&](Entity, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= a.meshes.size()) return;
    for (const SubMesh& sm : a.meshes[mr.mesh].submeshes)
      for (int k = 0; k < 8; ++k) {
        const float p[3] = {(k & 1) ? sm.bmax[0] : sm.bmin[0], (k & 2) ? sm.bmax[1] : sm.bmin[1], (k & 4) ? sm.bmax[2] : sm.bmin[2]};
        for (int ax = 0; ax < 3; ++ax) {
          const float v = wm.m.at(ax, 0) * p[0] + wm.m.at(ax, 1) * p[1] + wm.m.at(ax, 2) * p[2] + wm.m.at(ax, 3);
          lo[ax] = std::min(lo[ax], v);
          hi[ax] = std::max(hi[ax], v);
        }
        any = true;
      }
  });
  return any;
}

template <class App>
static int run(const Options& opt) {
  std::string err;
  const bool headless = !opt.headless_png.empty();
  std::unique_ptr<Window> window;
  if (!headless) {
    window = Window::create("Ignis - fly_camera", 1280, 720, &err, App::kWindowApi);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
  }

  World world;
  DemoScene scene;
  FlyCamera fly;
  if (opt.gltf.empty()) {
    scene = make_demo_scene(world);
    if (opt.lights) add_pbr_showcase(world, scene.assets);
    fly.position[0] = 0; fly.position[1] = 3; fly.position[2] = 8;
    const float target[3] = {0, 0.5f, 0};
    fly.look_at(target);
  } else {
#ifdef IGNIS_WITH_ASSETS
    try {
      gltf::Asset asset = gltf::load_file(opt.gltf);
      for (const auto& w : asset.warnings) std::fprintf(stderr, "gltf: %s\n", w.c_str());
      std::vector<std::string> warnings;
      GltfAppend base = append_gltf(scene.assets, asset, &warnings);
      for (const auto& w : warnings) std::fprintf(stderr, "assets: %s\n", w.c_str());
      InstantiateOptions io;
      io.mesh_base = base.mesh_base;
      instantiate(world, asset, -1, io);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "cannot load %s: %s\n", opt.gltf.c_str(), e.what());
      return 1;
    }
    propagate_transforms(world);
    float lo[3], hi[3];
    if (scene_bounds(world, scene.assets, lo, hi)) {
      const float c[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
      const float r = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 0.01f});
      fly.position[0] = c[0]; fly.position[1] = c[1] + r * 0.3f; fly.position[2] = c[2] + r * 1.3f;
      fly.speed = r;
      fly.look_at(c);
    }
    Camera cam;
    cam.far_plane = 1000.f * std::max(1.f, fly.speed);
    cam.near_plane = std::max(fly.speed * 0.01f, 0.001f);
    scene.camera = world.create(fly.transform(), cam);
#else
    std::fprintf(stderr, "built without IGNIS_ASSETS: --gltf is unavailable\n");
    return 1;
#endif
  }

  SceneRenderOptions ropt;
  ropt.shadows = !opt.no_shadows;
  ropt.shadow_softness = opt.soft;
  ropt.ssao = opt.ssao;
  ropt.bloom = opt.bloom;
  ropt.taa = opt.taa;
  ropt.env.draw_background = opt.background;
  std::shared_ptr<EnvironmentMap> envmap;
  if (!opt.hdr.empty()) {
#ifdef IGNIS_WITH_ASSETS
    try {
      envmap = load_environment_file(opt.hdr);
      ropt.env.map = envmap.get();
    } catch (const std::exception& e) {
      std::fprintf(stderr, "cannot load %s: %s\n", opt.hdr.c_str(), e.what());
      return 1;
    }
#else
    std::fprintf(stderr, "built without IGNIS_ASSETS: --hdr is unavailable\n");
    return 1;
#endif
  }

  App app;
  if (!app.init(window.get(), opt.validation, scene.assets, &err)) { std::fprintf(stderr, "init: %s\n", err.c_str()); return 1; }

  auto last = std::chrono::steady_clock::now();
  auto report = last;
  int frame = 0, since_report = 0;
  const int total = headless ? std::max(opt.frames, 1) : opt.frames;
  SceneRenderStats stats;
  while ((headless || window->pump()) && (total < 0 || frame < total)) {
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::chrono::duration<float>(now - last).count();
    last = now;
    if (window) {
      FlyCameraInput in;
      in.forward = float(window->key_down(Key::W)) - float(window->key_down(Key::S));
      in.right = float(window->key_down(Key::D)) - float(window->key_down(Key::A));
      in.up = float(window->key_down(Key::E) || window->key_down(Key::Space)) - float(window->key_down(Key::Q) || window->key_down(Key::Ctrl));
      in.fast = window->key_down(Key::Shift);
      window->consume_mouse_delta(in.look_dx, in.look_dy);
      fly.apply(dt, in);
    }
    *world.get<Transform>(scene.camera) = fly.transform();
    propagate_transforms(world);
    if (!app.acquire()) continue;
    if (headless && frame == total - 1) app.request_readback();
    stats = app.render(world, scene.camera, ropt);
    ++frame;
    ++since_report;
    if (std::chrono::duration<float>(now - report).count() >= 2.f) {
      std::printf("%.0f fps, %u draws (%u opaque, %u blend), %u culled\n", float(since_report) / std::chrono::duration<float>(now - report).count(),
                  stats.draws, stats.opaque, stats.blend, stats.culled);
      report = now;
      since_report = 0;
    }
  }
  if (headless) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h) || !write_png_rgba(opt.headless_png, px.data(), w, h)) { std::fprintf(stderr, "could not write %s\n", opt.headless_png.c_str()); return 1; }
    std::printf("wrote %s (%ux%u): %u draws, %u culled, %u lights, %u shadow tiles (%u caster draws), ibl %d, ssao %d, bloom %d, validation messages: %u\n", opt.headless_png.c_str(), w, h,
                stats.draws, stats.culled, stats.lights, stats.shadow_tiles, stats.shadow_draws, int(stats.ibl), int(stats.ssao), int(stats.bloom), app.validation_messages());
    return app.validation_messages() == 0 ? 0 : 2;
  }
  std::printf("%d frames, validation messages: %u\n", frame, app.validation_messages());
  return 0;
}

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--api") && i + 1 < argc) opt.api = argv[++i];
    else if (!std::strcmp(argv[i], "--gltf") && i + 1 < argc) opt.gltf = argv[++i];
    else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) opt.frames = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--headless") && i + 1 < argc) opt.headless_png = argv[++i];
    else if (!std::strcmp(argv[i], "--validation")) opt.validation = true;
    else if (!std::strcmp(argv[i], "--lights")) opt.lights = true;
    else if (!std::strcmp(argv[i], "--hdr") && i + 1 < argc) opt.hdr = argv[++i];
    else if (!std::strcmp(argv[i], "--background")) opt.background = true;
    else if (!std::strcmp(argv[i], "--no-shadows")) opt.no_shadows = true;
    else if (!std::strcmp(argv[i], "--soft") && i + 1 < argc) opt.soft = float(std::atof(argv[++i]));
    else if (!std::strcmp(argv[i], "--ssao")) opt.ssao = true;
    else if (!std::strcmp(argv[i], "--bloom")) opt.bloom = true;
    else if (!std::strcmp(argv[i], "--taa")) opt.taa = true;
    else { std::fprintf(stderr, "unknown argument: %s\n(see the header of samples/fly_camera/main.cpp)\n", argv[i]); return 1; }
  }
#if defined(IGNIS_WITH_VULKAN_BACKEND)
  if (opt.api.empty() || opt.api == "vulkan") return run<VulkanApp>(opt);
#endif
#if defined(IGNIS_WITH_D3D12_BACKEND)
  if (opt.api.empty() || opt.api == "d3d12") return run<D3D12App>(opt);
#endif
  std::fprintf(stderr, "backend '%s' is not available in this build\n", opt.api.c_str());
  return 1;
}
