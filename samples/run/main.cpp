// ignis_run: the scripting runtime. Loads a script plugin (include/ignis/script.h; Rust, C, C++, ...), a scene and/or glTF
// models, and runs the script every frame in a window (or headless) with hot reload.
//   ignis_run --script PLUGIN               run PLUGIN (.dll / .so / .dylib) in a window; edit + rebuild it while running
//   --scene FILE.json                       load a JSON scene first (core components; mesh/material indices refer to the
//                                           runtime's tables: primitives get created on demand by scripts)
//   --gltf FILE                             instantiate a .gltf/.glb into the world before the script starts
//   --graph FILE.json [--param name=value]  drive model 0 of --gltf with an animation graph (blending + state machine)
//   --collide                               also give every --gltf model a static triangle-mesh collider (physics)
//   --play                                  start every animation clip of the --gltf model (looping) without a script
//   --fly                                   free-fly camera (WASD, Q/E, mouse with the right button) before the script runs
//   --api vulkan|d3d12                      backend (default: vulkan, or d3d12 in a build without Vulkan)
//   --headless OUT.png --frames N           offscreen: run N frames at a fixed 1/60 s step and write the last as a PNG
//   --hdr FILE.hdr                          image-based lighting from a Radiance HDR map
//   --audio-out OUT.wav                     render the game's audio offline (no device, exactly in step with the frames) and write it as a 32-bit float WAV;
//                                           with --headless this is how to hear a scripted scene without a window (docs/AUDIO.md)
//   --mixer FILE.json                       use a project mixer file instead of the default mixer
//   --binaural                              headphone spatialisation (parametric head model) instead of speaker panning
//   --audio-channels N                      output layout: 1, 2 (default), 4, 6 (5.1) or 8 (7.1)
//   --no-audio                              no audio device (sources still load, nothing plays)
//   --no-hot-reload                         do not watch the plugin file
//   --validation                            enable the API's validation / debug layer
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <memory>
#include <string>
#include <vector>

#include "abi/abi_internal.h"
#include "platform/audio_device.h"
#include "png_write.h"
#include "scene/fly_camera.h"
#include "physics/hull.h"
#include "physics/physics.h"
#include "scene/transform.h"
#include "scene_app.h"
#include "script/script_host.h"
#include "script/script_runtime.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/gltf.h"
#include "asset/image.h"
#include "asset/animation.h"
#include "asset/animation_graph.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#endif

using namespace ignis;

namespace {

struct Options {
  std::string api, script, scene, gltf, hdr, headless_png, audio_out, mixer;
  bool no_audio = false, binaural = false;
  uint32_t audio_channels = 2;
  int frames = -1;
  std::string graph;
  std::vector<std::pair<std::string, float>> params;
  bool validation = false, fly = false, hot_reload = true, play = false, collide = false;
};


IgnisInput read_input(const Window& w, const IgnisInput& prev, float dx, float dy) {
  static const Key keys[IGNIS_KEY_COUNT] = {Key::W, Key::A, Key::S, Key::D, Key::Q, Key::E, Key::Space, Key::Shift, Key::Ctrl,
                                            Key::Up, Key::Down, Key::Left, Key::Right, Key::R, Key::F, Key::Num1, Key::Num2, Key::Num3, Key::Num4};
  IgnisInput in{};
  for (int i = 0; i < IGNIS_KEY_COUNT; ++i) {
    in.key_down[i] = w.key_down(keys[i]) ? 1 : 0;
    in.key_pressed[i] = (in.key_down[i] && !prev.key_down[i]) ? 1 : 0;
  }
  in.mouse_dx = dx;
  in.mouse_dy = dy;
  return in;
}

SceneRenderOptions to_options(const IgnisRenderSettings& r) {
  SceneRenderOptions o;
  o.shadows = r.shadows != 0;
  o.shadow_softness = r.shadow_softness;
  o.ssao = r.ssao != 0;
  o.ssao_radius = r.ssao_radius;
  o.ssao_strength = r.ssao_strength;
  o.bloom = r.bloom != 0;
  o.bloom_threshold = r.bloom_threshold;
  o.bloom_intensity = r.bloom_intensity;
  o.taa = r.taa != 0;
  o.taa_blend = r.taa_blend;
  for (int i = 0; i < 3; ++i) {
    o.env.sky_top[i] = r.sky_top[i];
    o.env.sky_horizon[i] = r.sky_horizon[i];
    o.env.ground[i] = r.ground[i];
  }
  o.env.intensity = r.env_intensity;
  o.env.implicit_sun = r.implicit_sun != 0;
  o.env.draw_background = r.draw_background != 0;
  return o;
}

template <class App>
int run(const Options& opt) {
  std::string err;
  const bool headless = !opt.headless_png.empty();
  std::unique_ptr<Window> window;
  if (!headless) {
    window = Window::create("Ignis - ignis_run", 1280, 720, &err, App::kWindowApi);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
  }

  SceneAssets assets;
  assets.materials.push_back(MaterialData{});  // index 0: plain white, the material of the built-in primitives
  IgnisWorld* cworld = ignis_world_create();
  struct WorldGuard { IgnisWorld* w; ~WorldGuard() { ignis_world_destroy(w); } } guard{cworld};
  World& world = cpp_world(cworld);
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  host.size = sizeof(IgnisHost);
  host.user = &hs;
  fill_host(host, hs);
#ifdef IGNIS_WITH_ASSETS
  hs.autoplay = opt.play;
#endif
  // audio: created before the scene so AudioSource / ReverbZone / ... components are known to the loader
  std::unique_ptr<AudioDevice> audio_device;  // (declared after hs: closed first)
  {
    audio::EngineConfig ac;
    ac.channels = opt.audio_channels;
    audio::AudioHost& audio = host_enable_audio(hs, ac);
    if (opt.binaural) audio.engine.set_spatial_mode(audio::SpatialMode::Binaural);
    if (!opt.mixer.empty()) {
      if (!audio::load_mixer_file(audio.engine, opt.mixer, &err)) { std::fprintf(stderr, "mixer: %s\n", err.c_str()); return 1; }
    }
    if (headless || !opt.audio_out.empty()) {
      audio.start_capture();  // offline: no device, the audio advances with the (fixed-step) frames
    } else if (!opt.no_audio) {
      audio_device = AudioDevice::open(audio.engine, &err);
      if (audio_device) {
        const auto& di = audio_device->info();
        std::printf("audio: %s / %s, %u Hz x %u (engine %u Hz x %u), buffer %u frames\n", di.driver.c_str(), di.device.c_str(), di.device_rate, di.device_channels,
                    di.engine_rate, di.engine_channels, di.buffer_frames);
      } else {
        std::fprintf(stderr, "audio: no output device (%s); continuing without sound\n", err.c_str());
      }
    }
  }
  host_enable_vfx(hs);  // ParticleEmitter components for scenes (and the particle renderer's data)
  ScriptRuntime rt(cworld, host);
  rt.set_hot_reload(opt.hot_reload);

  if (!opt.scene.empty()) {
    try {
      RenderSettings rs;
      std::memcpy(static_cast<void*>(&rs), &rt.context().render, sizeof rs);
      load_scene_file(world, cpp_schema(cworld), opt.scene, &rs);
      std::memcpy(&rt.context().render, &rs, sizeof rs);  // a scene's "render" block overrides the defaults; scripts may still change them
    } catch (const std::exception& e) {
      std::fprintf(stderr, "cannot load %s: %s\n", opt.scene.c_str(), e.what());
      return 1;
    }
  }
  hs.collide_gltf = opt.collide;
  if (!opt.gltf.empty() && host_load_gltf(hs, opt.gltf.c_str()) != IGNIS_OK) return 1;
  hs.collide_gltf = false;
#ifdef IGNIS_WITH_ASSETS
  if (!opt.graph.empty()) {
    if (host_load_graph(hs, 0, opt.graph.c_str()) != IGNIS_OK) return 1;
    for (const auto& [name, v] : opt.params) host_set_graph_float(hs, 0, name.c_str(), v);
  }
#endif

  FlyCamera fly;
  const bool use_fly = opt.fly || opt.script.empty();
  {
    const auto* t = world.get<Transform>(Entity{rt.context().camera.index, rt.context().camera.generation});
    std::memcpy(fly.position, t->position, sizeof fly.position);
    const float target[3] = {0, 0.5f, 0};
    fly.look_at(target);
  }
  if (!opt.script.empty() && !rt.load(opt.script, &err)) { std::fprintf(stderr, "script: %s\n", err.c_str()); return 1; }

  std::shared_ptr<EnvironmentMap> envmap;
  if (!opt.hdr.empty()) {
#ifdef IGNIS_WITH_ASSETS
    try { envmap = load_environment_file(opt.hdr); }
    catch (const std::exception& e) { std::fprintf(stderr, "cannot load %s: %s\n", opt.hdr.c_str(), e.what()); return 1; }
#else
    std::fprintf(stderr, "built without IGNIS_ASSETS: --hdr is unavailable\n");
    return 1;
#endif
  }

  App app;
  if (!app.init(window.get(), opt.validation, assets, &err)) { std::fprintf(stderr, "init: %s\n", err.c_str()); return 1; }
  size_t synced_meshes = assets.meshes.size(), synced_materials = assets.materials.size();

  auto last = std::chrono::steady_clock::now();
  IgnisInput prev{};
  int frame = 0;
  const int total = headless ? std::max(opt.frames, 1) : opt.frames;
  SceneRenderStats stats;
  const Entity cam{rt.context().camera.index, rt.context().camera.generation};
  while ((headless || window->pump()) && (total < 0 || frame < total) && !hs.quit) {
    const auto now = std::chrono::steady_clock::now();
    float dt = headless ? 1.f / 60.f : std::chrono::duration<float>(now - last).count();
    last = now;
    IgnisInput in{};
    if (window) {
      float dx = 0, dy = 0;
      window->consume_mouse_delta(dx, dy);
      in = read_input(*window, prev, dx, dy);
      prev = in;
      if (use_fly) {
        FlyCameraInput fi;
        fi.forward = float(in.key_down[IGNIS_KEY_W]) - float(in.key_down[IGNIS_KEY_S]);
        fi.right = float(in.key_down[IGNIS_KEY_D]) - float(in.key_down[IGNIS_KEY_A]);
        fi.up = float(in.key_down[IGNIS_KEY_E] || in.key_down[IGNIS_KEY_SPACE]) - float(in.key_down[IGNIS_KEY_Q] || in.key_down[IGNIS_KEY_CTRL]);
        fi.fast = in.key_down[IGNIS_KEY_SHIFT] != 0;
        fi.look_dx = dx;
        fi.look_dy = dy;
        fly.apply(dt, fi);
        *world.get<Transform>(cam) = fly.transform();
      }
    }
    rt.update(dt, in);
#ifdef IGNIS_WITH_ASSETS
    hs.anims.update(world, dt);
    for (HostState::Model& m : hs.models) if (m.graph) m.graph->update(world, dt);
#endif
    hs.physics.update(world, dt);
    if (rt.context().render.draw_background == 0 && envmap) rt.context().render.draw_background = 0;
    ignis_propagate_transforms(cworld);
    hs.audio->update(dt);
    hs.vfx->system.update(dt);
    if (const auto* cw = world.get<WorldMatrix>(cam)) hs.vfx->build(view_matrix(*cw), &assets, dt);
    const uint32_t morphed = update_morphs(world, assets, std::getenv("IGNIS_CPU_MORPH") ? 0u : app.gpu_morph_targets());
    if (morphed || assets.meshes.size() != synced_meshes || assets.materials.size() != synced_materials) {
      app.sync();
      synced_meshes = assets.meshes.size();
      synced_materials = assets.materials.size();
    }
    if (!app.acquire()) continue;
    if (headless && frame == total - 1) app.request_readback();
    SceneRenderOptions ro = to_options(rt.context().render);
    ro.clear_color[0] = 0.045f; ro.clear_color[1] = 0.05f; ro.clear_color[2] = 0.06f;
    if (envmap) ro.env.map = envmap.get();
    ro.particles = &hs.vfx->frame;
    stats = app.render(world, cam, ro);
    ++frame;
  }
  rt.shutdown();
  audio_device.reset();
  if (!opt.audio_out.empty()) {
    const auto& pcm = hs.audio->captured();
    float peak = 0.f;
    for (float v : pcm) peak = std::max(peak, std::fabs(v));
    if (!hs.audio->write_capture(opt.audio_out, &err)) { std::fprintf(stderr, "audio-out: %s\n", err.c_str()); return 1; }
    if (!hs.audio->system.last_error().empty()) std::fprintf(stderr, "audio: %s\n", hs.audio->system.last_error().c_str());
    std::printf("wrote %s: %.2f s, %u channels, peak %.1f dBFS\n", opt.audio_out.c_str(), double(pcm.size() / hs.audio->engine.channels()) / double(hs.audio->engine.sample_rate()),
                hs.audio->engine.channels(), peak > 1e-9f ? double(20.f * std::log10(peak)) : -200.0);
  }
  if (headless) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h) || !write_png_rgba(opt.headless_png, px.data(), w, h)) { std::fprintf(stderr, "could not write %s\n", opt.headless_png.c_str()); return 1; }
    std::printf("wrote %s (%ux%u): %d frames, %u draws, %u lights, %zu entities, script reloads %u, validation messages: %u\n", opt.headless_png.c_str(), w, h, frame,
                stats.draws, stats.lights, world.entity_count(), rt.reload_count(), app.validation_messages());
    return app.validation_messages() == 0 ? 0 : 2;
  }
  std::printf("%d frames, validation messages: %u\n", frame, app.validation_messages());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--api") && i + 1 < argc) opt.api = argv[++i];
    else if (!std::strcmp(argv[i], "--script") && i + 1 < argc) opt.script = argv[++i];
    else if (!std::strcmp(argv[i], "--scene") && i + 1 < argc) opt.scene = argv[++i];
    else if (!std::strcmp(argv[i], "--gltf") && i + 1 < argc) opt.gltf = argv[++i];
    else if (!std::strcmp(argv[i], "--hdr") && i + 1 < argc) opt.hdr = argv[++i];
    else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) opt.frames = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--headless") && i + 1 < argc) opt.headless_png = argv[++i];
    else if (!std::strcmp(argv[i], "--audio-out") && i + 1 < argc) opt.audio_out = argv[++i];
    else if (!std::strcmp(argv[i], "--mixer") && i + 1 < argc) opt.mixer = argv[++i];
    else if (!std::strcmp(argv[i], "--audio-channels") && i + 1 < argc) opt.audio_channels = uint32_t(std::atoi(argv[++i]));
    else if (!std::strcmp(argv[i], "--binaural")) opt.binaural = true;
    else if (!std::strcmp(argv[i], "--no-audio")) opt.no_audio = true;
    else if (!std::strcmp(argv[i], "--validation")) opt.validation = true;
    else if (!std::strcmp(argv[i], "--fly")) opt.fly = true;
    else if (!std::strcmp(argv[i], "--play")) opt.play = true;
    else if (!std::strcmp(argv[i], "--collide")) opt.collide = true;
    else if (!std::strcmp(argv[i], "--graph") && i + 1 < argc) opt.graph = argv[++i];
    else if (!std::strcmp(argv[i], "--param") && i + 1 < argc) {
      const std::string kv = argv[++i];
      const size_t eq = kv.find('=');
      if (eq == std::string::npos || eq == 0) { std::fprintf(stderr, "--param needs name=value\n"); return 1; }
      opt.params.emplace_back(kv.substr(0, eq), std::strtof(kv.c_str() + eq + 1, nullptr));
    }
    else if (!std::strcmp(argv[i], "--no-hot-reload")) opt.hot_reload = false;
    else { std::fprintf(stderr, "unknown argument: %s\n(see the header of samples/run/main.cpp)\n", argv[i]); return 1; }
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
