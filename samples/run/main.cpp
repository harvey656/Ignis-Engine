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
//   --api vulkan|d3d12                      backend (default: d3d12 on Windows, vulkan elsewhere)
//   --headless OUT.png --frames N           offscreen: run N frames at a fixed 1/60 s step and write the last as a PNG
//   --hdr FILE.hdr                          image-based lighting from a Radiance HDR map
//   --audio-out OUT.wav                     render the game's audio offline (no device, exactly in step with the frames) and write it as a 32-bit float WAV;
//                                           with --headless this is how to hear a scripted scene without a window (docs/AUDIO.md)
//   --serve [:PORT]                         run a multiplayer server (default port 7777): entities with a NetIdentity are replicated to the clients (docs/NETWORKING.md)
//   --connect HOST[:PORT]                   join a server as a client (the scene's own NetIdentity entities are replaced by the server's)
//   --p2p-host [:PORT]                      host a peer-to-peer lockstep match (default port 7777); starts when --p2p-players (default 2) players have joined
//   --p2p-join HOST[:PORT]                  join a lockstep match; the script's ignis_script_p2p_step then runs every frame with all players' inputs (docs/NETWORKING.md)
//   --p2p-late-join [--p2p-min N]           host: let players join while the match runs (every script then needs ignis_script_p2p_save / load); with --p2p-min N the match starts
//                                           as soon as N players are in
//   --p2p-rollback / --p2p-delay N          host only: rollback netcode (the script must save / load its state) / input delay in frames (default 3)
//   --relay HOST[:PORT]                     NAT traversal through an ignis_relay server (default port 47778) for --serve/--connect/--p2p-*: a host prints its room code, and the
//                                           joiners pass it where the address goes (--connect CODE, --p2p-join CODE)
//   --net-secure [--net-password PW]        encrypt and authenticate the multiplayer transport (every peer of a session must agree); a server prints its public key
//   --net-identity HEX / --net-pin HEX      server: use this long-term secret key (64 hex digits) so the public key stays the same; client: only talk to a server with this public key
//   --net-rules FILE.json                   replication rules (default: net.json in the project folder if present, else Transform only)
//   --mixer FILE.json                       use a project mixer file instead of the default mixer
//   --binaural                              headphone spatialisation (parametric head model) instead of speaker panning
//   --audio-channels N                      output layout: 1, 2 (default), 4, 6 (5.1) or 8 (7.1)
//   --no-audio                              no audio device (sources still load, nothing plays)
//   --ui-font FILE [--ui-font-bold FILE]    fonts of the runtime UI (default: DejaVu Sans from the sample assets); UiCanvas components in the scene show their
//                                           .ui assets over / in the world (docs/UI.md); .ui files are hot reloaded
//   --cam X,Y,Z [--look X,Y,Z]              place the camera (and aim it at --look, default the origin) before the script runs; also in headless mode
//   --clusters[=PX]                         GPU-driven cluster rendering (docs/CLUSTERS.md): meshes of 2048+ triangles are split into clusters with a simplification
//                                           hierarchy and the GPU picks the level of detail per cluster, within PX pixels of error (default 1)
//   --gpu-hiz                               GPU-built Hi-Z from the previous frame's depth for the cluster cull pass (needs --clusters; docs/OCCLUSION.md)
//   --hiz-two-phase                         --gpu-hiz plus the second look within the frame (no one-frame lag; adds a depth pre-pass)
//   --lod-scale=X                           multiply every mesh's screen size before the level-of-detail pick (> 1 keeps detail longer)
//   --force-lod=N                           draw every mesh with levels of detail at level N (0 = full; clamped to what each has)
//   --occlusion-stats                       print what the GPU cull jobs of the last frame dropped (main-view clusters / plain items, shadow casters; needs --clusters, reads back, slow)
//   --plugin-dir DIR                        the engine's plugin folder (default: plugins/ next to ignis_run); a project's own plugins/ is looked in too
//   --enable-plugin ID / --disable-plugin ID  turn a native plugin on / off for this run (docs/PLUGINS.md; the project's choice is not changed)
//   --present vsync|fast|off                how frames reach the window: wait for the refresh (default), newest frame without tearing, or at once (may tear)
//   --max-fps N                             cap the frame rate at N frames per second (0: no cap); windowed only
//   --settings FILE                         project settings to use (default: the project's config/settings.json; docs/PROJECTS.md); options given here override it
//   --frame-stats                           time every frame and print the median, 99th percentile, worst frame and hitch count at exit (headless: also builds the sky on a worker, as a window does)
//   --no-gi                                 no Lumina GI (GiVolume components are ignored: ambient light from the sky only)
//   --gi-quality=low|medium|high|epic       Lumina GI scalability (default: the project's, else high)
//   --no-pvs                                no BSP visibility culling (on by default when the scene has brushes: docs/BRUSHES.md#visibility-bsp-portals-pvs)
//   --occlusion                             CPU occlusion culling of opaque draws (render/occlusion.h, docs/OCCLUSION.md); the headless summary reports how many were hidden
//   --stream-radius=M                       with --stream: voxel chunks and scatter cells farther than M metres from the camera are not meshed (default 400); terrain chunk meshes are
//                                           limited to a quarter of the --stream budget
//   --stream[=MB]                           resource streaming (docs/STREAMING.md): textures larger than 256 px start at a 64 px baseline and meshes of 4096+ triangles at their coarsest
//                                           LOD, finer levels are loaded from a pack as the camera needs them (budget MB of streamed texture data, default 256); assets
//                                           added while running are adopted too (terrain, voxel and scatter meshes are kept to the camera's surroundings instead, see --stream-radius); sounds of AudioSources within hearing range are decoded ahead of time. Closing lines report what is
//                                           resident. With --clusters the cluster hierarchy of big meshes streams too (far detail stays out of memory).
//   --no-hot-reload                         do not watch the plugin file
//   --shaders DIR                           HLSL shader overrides: a file named like an engine shader (mesh.frag.hlsl, ...) replaces it (docs/SHADERS.md); a project's
//                                           shaders/ folder works the same way. With a window, shader sources are watched and recompiled when saved
//   --no-hot-shaders                        do not watch shader sources (overrides are still compiled at start)
//   --asset-cache DIR                       cache cooked models in DIR (asset/asset_cache.h); with --project they go to <project>/.cache/cooked unless
//                                           --no-asset-cache is given, and a project with cooked/manifest.json (a packaged game) loads them from there
//   (no arguments)                          next to game/.ignisproject (a packaged game, editor/package.h): runs that project
//   --validation                            enable the API's validation / debug layer
#include <algorithm>
#include <set>
#include <array>
#include <filesystem>
#include <map>
#include <iterator>
#include <chrono>
#include <thread>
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
#include "cluster/cluster.h"
#include "render/occlusion.h"
#include "platform/audio_device.h"
#include "scene/input_map.h"
#include "plugin/plugin_manager.h"
#include "scene/project_settings.h"
#include "core/jobs.h"
#include "platform/ui_input.h"
#include "ui/font.h"
#include "png_write.h"
#include "scene/fly_camera.h"
#include "terrain/terrain_scene.h"
#include "terrain/voxel.h"
#include "terrain/water.h"
#include "brush/brush_scene.h"
#include "brush/bsp.h"
#include "terrain/scatter.h"
#include "sky/sky.h"
#include "gi/gi_system.h"
#include "terrain/wind.h"
#include "nav/nav_scene.h"
#include "ai/ai_scene.h"
#include "net/p2p.h"
#include "net/session.h"
#include "physics/character.h"
#include "physics/hull.h"
#include "stream/asset_stream.h"
#include "stream/audio_stream.h"
#include "physics/physics.h"
#include "scene/transform.h"
#include "scene/project_manifest.h"
#include "scene_app.h"
#include "script/script_host.h"
#include "script/script_runtime.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/asset_cache.h"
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
  std::string api, script, scene, gltf, hdr, headless_png, audio_out, mixer, ui_font, ui_font_bold, project, exe_dir;
  std::string plugin_dir;                                    // --plugin-dir
  std::string shader_dir;                                    // --shaders DIR (absolute)
  bool hot_shaders = true;                                   // --no-hot-shaders turns the watch off
  std::vector<std::pair<std::string, bool>> plugin_switch;   // --enable-plugin / --disable-plugin
  bool no_audio = false, binaural = false;
  uint32_t audio_channels = 2;
  int frames = -1;
  std::string graph, serve, connect, net_rules, p2p_host, p2p_join, relay, net_password, net_identity, net_pin;
  bool net_secure = false;
  uint32_t p2p_players = 2, p2p_delay = 3;
  bool p2p_rollback = false, p2p_late_join = false;
  uint32_t p2p_min = 0;
  std::vector<std::pair<std::string, float>> params;
  bool validation = false, fly = false, hot_reload = true, play = false, collide = false;
  std::string asset_cache;             // --asset-cache DIR: cache cooked models there (asset/asset_cache.h)
  bool no_asset_cache = false;         // --no-asset-cache: a project loads its models from source every time
  bool has_cam = false, has_look = false;
  bool frame_stats = false;
  PresentMode present = PresentMode::VSync;
  float max_fps = 0.f;            // --max-fps
  std::string settings_path, project_name;   // --settings; the project's name (the window title)
  ProjectSettings settings;       // the project's config/settings.json (defaults without one); explicit options override it
  std::set<std::string> given;    // the options on the command line ("--present", ...)
  bool pvs = true;
  bool gi = true;   // Lumina GI for GiVolume components (--no-gi)
  GiQuality gi_quality = GiQuality::High;   // --gi-quality=
  bool clusters = false, occlusion_stats = false, occlusion = false, gpu_hiz = false, hiz_two_phase = false, stream = false;
  uint32_t stream_mb = 256;
  float stream_radius = 400.f;   // --stream-radius=M: voxel chunks / scatter cells farther than this are not meshed
  float cluster_pixels = 1.f;
  float lod_scale = 1.f;
  int force_lod = -1;
  float cam[3] = {0, 0, 0}, look[3] = {0, 0, 0};
};

bool parse_vec3(const char* s, float out[3]) {
  return std::sscanf(s, "%f,%f,%f", &out[0], &out[1], &out[2]) == 3;
}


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

SceneRenderOptions to_options(const IgnisRenderSettings& r, const IgnisPostSettings& p) {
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
  o.exposure = p.exposure; o.contrast = p.contrast; o.saturation = p.saturation; o.vignette = p.vignette;
  o.dof = p.dof != 0; o.dof_focus = p.dof_focus; o.dof_range = p.dof_range; o.dof_blur = p.dof_blur;
  return o;
}

// Transport security from the command line (--net-secure, --net-password, --net-identity, --net-pin).
static void apply_security(net::Security* sec, const Options& opt, bool client) {
  if (!opt.net_secure) return;
  sec->enabled = true;
  sec->auth_secret = opt.net_password;
  if (!opt.net_identity.empty() && !net::key_from_hex(opt.net_identity, &sec->identity_secret)) std::fprintf(stderr, "net: --net-identity must be 64 hex digits\n");
  if (client && !opt.net_pin.empty() && !net::key_from_hex(opt.net_pin, &sec->server_public)) std::fprintf(stderr, "net: --net-pin must be 64 hex digits\n");
}

// Gives the relay a moment to answer so a host can print its room code.
static void wait_registered(net::NatLink& nat) {
  const auto t0 = std::chrono::steady_clock::now();
  while (!nat.registered() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) {
    nat.update(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

template <class App>
int run(const Options& opt) {
  std::string err;
  const bool headless = !opt.headless_png.empty();
  std::unique_ptr<Window> window;
  if (!headless) {
    const ProjectSettings::Window& ws = opt.settings.window;   // project settings (the defaults without a settings file)
    const std::string title = !ws.title.empty() ? ws.title : !opt.project_name.empty() ? opt.project_name : "Ignis - ignis_run";
    window = Window::create(title, ws.width, ws.height, &err, App::kWindowApi);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
    if (!ws.resizable) window->set_resizable(false);
    if (ws.mode != uint32_t(WindowMode::Windowed)) {
      if (!window->set_mode(ws.mode == uint32_t(WindowMode::Fullscreen) ? Window::Mode::Fullscreen : Window::Mode::Borderless))
        std::fprintf(stderr, "window: the display mode was refused; staying windowed\n");
    } else if (ws.maximized) {
      window->maximize();
    }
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
    {   // project settings: bus volumes (the default mixer's gain nodes)
      const ProjectSettings::Audio& as = opt.settings.audio;
      const std::pair<const char*, float> vols[] = {{"master", as.master_db}, {"sfx_bus", as.sfx_db}, {"music_bus", as.music_db}, {"voice_bus", as.voice_db}, {"ambient_bus", as.ambient_db}};
      for (const auto& [node, db] : vols)
        if (db != 0.f) audio.engine.set_bus_volume_db(node, db);
    }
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
  terrain::register_terrain_components(world, cpp_schema(cworld));  // Terrain components for scenes; the system below builds them
  terrain::register_voxel_components(world, cpp_schema(cworld));
  terrain::TerrainSystem terrain_sys;
#ifdef IGNIS_WITH_ASSETS
  terrain_sys.set_image_loader(load_image_rgba);   // TerrainLayers images
#endif
  terrain::register_water_components(world, cpp_schema(cworld));
  terrain::VoxelSystem voxel_sys;
  terrain::WaterSystem water_sys;
  brush::register_brush_components(world, cpp_schema(cworld));  // Brush solids for scenes; the system below runs the CSG and builds their meshes / colliders
  brush::BrushSystem brush_sys;
  terrain::register_scatter_components(world, cpp_schema(cworld));
  terrain::ScatterSystem scatter_sys;
  terrain::register_wind_components(world, cpp_schema(cworld));
  sky::register_sky_components(world, cpp_schema(cworld));
  sky::SkySystem sky_sys;   // time of day: moves the sun / moon light (Lumina)
  GiSystem gi_sys;          // Lumina GI: bounced light from GiVolume probes
  gi_sys.set_quality(opt.gi_quality);
  gi_sys.set_ground([&](float x, float z, float* y, float rgb[3]) { return terrain_sys.surface_at(world, x, z, y, rgb); },   // terrains as a coarse grid
                    [&](Entity e) { return world.has<terrain::TerrainChunk>(e) || world.has<terrain::ScatterCell>(e); });   // (grass and the like: too many triangles)
  sky_sys.set_async(!headless || opt.frame_stats);   // interactive: rebuild the sky images on a worker; headless captures stay exact
  terrain::WindSystem wind_sys;
  hs.vfx->system.wind = [&wind_sys](const float p[3], float out[3]) { wind_sys.sample(p[0], p[1], p[2], out); };
  hs.terrain = &terrain_sys;  // script ground queries
  hs.sky = &sky_sys;          // script sky / weather functions
  hs.gi = &gi_sys;            // script gi_* functions
  InputActionMap input_map;   // project settings > input actions: the script's input_action / input_key
  input_map.set_actions(opt.settings.input.actions);
  hs.input = &input_map;
  if (!opt.settings.input.actions.empty()) std::printf("input: %zu action%s\n", opt.settings.input.actions.size(), opt.settings.input.actions.size() == 1 ? "" : "s");
  // native plugins (docs/PLUGINS.md): the engine's folder and the project's own plugins/; the project's config/plugins.json says which are on
  PluginManager plugins(IGNIS_PLUGIN_RUNTIME, [](uint32_t level, const std::string& msg) {
    if (level == IGNIS_LOG_INFO) std::printf("%s\n", msg.c_str());
    else std::fprintf(stderr, "%s: %s\n", level == IGNIS_LOG_ERROR ? "error" : "warning", msg.c_str());
  });
  plugins.scan(!opt.plugin_dir.empty() ? opt.plugin_dir : opt.exe_dir.empty() ? std::string() : opt.exe_dir + "/plugins", opt.project.empty() ? std::string() : std::string("."));
  for (const auto& [id, on] : opt.plugin_switch)
    if (!plugins.find(id)) std::fprintf(stderr, "plugins: no plugin %s\n", id.c_str());
    else plugins.set_enabled(id, on, false);
  if (!plugins.plugins().empty()) std::printf("plugins: %zu loaded of %zu found\n", plugins.loaded_count(), plugins.plugins().size());
  nav::NavSystem nav_sys(nav::register_nav_components(world, cpp_schema(cworld)));   // NavMesh / NavAgent / NavObstacle / NavArea / NavLink components
  hs.nav = &nav_sys;
  ai::AISystem ai_sys(ai::register_ai_components(world, cpp_schema(cworld)));   // AIAgent / AIPerception / AITarget components
  if (!opt.scene.empty()) { const size_t cut = opt.scene.find_last_of("/\\"); if (cut != std::string::npos) ai_sys.set_base_dir(opt.scene.substr(0, cut)); }   // AIAgent.file is relative to the scene
  {
    // runtime UI: UiCanvas components for scenes + the system that shows their .ui assets (needs a font)
    std::string ui_font = opt.ui_font, ui_bold = opt.ui_font_bold;
    // the default font: an installed engine keeps its assets next to the executable (assets/fonts), a build tree uses the source tree's samples
    std::string font_dir;
    if (!opt.exe_dir.empty() && std::filesystem::exists(opt.exe_dir + "/assets/fonts/DejaVuSans.ttf")) font_dir = opt.exe_dir + "/assets/fonts";
#ifdef IGNIS_SAMPLE_ASSETS
    if (font_dir.empty()) font_dir = std::string(IGNIS_SAMPLE_ASSETS) + "/fonts";
#endif
    if (!font_dir.empty()) {
      if (ui_font.empty()) ui_font = font_dir + "/DejaVuSans.ttf";
      if (ui_bold.empty() && opt.ui_font.empty()) ui_bold = font_dir + "/DejaVuSans-Bold.ttf";
    }
    std::shared_ptr<ui::Font> regular = ui_font.empty() ? nullptr : ui::Font::from_file(ui_font, &err);
    std::shared_ptr<ui::Font> bold = ui_bold.empty() ? nullptr : ui::Font::from_file(ui_bold, &err);
    if (regular) host_enable_ui(hs, regular, bold ? bold : regular);
    else {
      ui::register_ui_components(world, cpp_schema(cworld));   // scenes still load; nothing is drawn
      std::fprintf(stderr, "ui: no font (%s); UiCanvas components are ignored\n", ui_font.empty() ? "pass --ui-font" : err.c_str());
    }
  }
  ScriptRuntime rt(cworld, host);
  host_bridge_ai(hs, ai_sys, rt);   // blackboard / perception for scripts, and script-made `action` nodes
  net::register_net_components(world, cpp_schema(cworld));   // NetIdentity, so scenes can mark what replicates
  rt.set_hot_reload(opt.hot_reload);
  // ScriptGraph.file: relative to the project folder (the working directory) or, for a loose scene, to the scene's folder
  if (opt.project.empty() && !opt.scene.empty()) { const size_t cut = opt.scene.find_last_of("/\\"); if (cut != std::string::npos) rt.graphs().set_base_dir(opt.scene.substr(0, cut)); }
  {   // project settings: the render defaults a scene's "render" block overrides; the physics rate
    const RenderSettings& d = opt.settings.rendering.scene_defaults;
    std::memcpy(&rt.context().render, &d, sizeof rt.context().render);
    std::memcpy(static_cast<void*>(&rt.context().post), &d.post, sizeof rt.context().post);
    hs.physics.settings.fixed_dt = 1.f / opt.settings.engine.physics_hz;
    hs.physics.settings.max_steps = opt.settings.engine.max_physics_steps;
  }
  JobSystem jobs(opt.settings.engine.job_threads);   // transform propagation (and later systems)

  if (!opt.scene.empty()) {
    try {
      RenderSettings rs;
      std::memcpy(static_cast<void*>(&rs), &rt.context().render, sizeof rt.context().render);
      std::memcpy(static_cast<void*>(&rs.post), &rt.context().post, sizeof rs.post);
      load_scene_file(world, cpp_schema(cworld), opt.scene, &rs);
      std::memcpy(&rt.context().render, &rs, sizeof rt.context().render);
      std::memcpy(static_cast<void*>(&rt.context().post), &rs.post, sizeof rs.post);  // a scene's "render" block overrides the defaults; scripts may still change them
    } catch (const std::exception& e) {
      std::fprintf(stderr, "cannot load %s: %s\n", opt.scene.c_str(), e.what());
      return 1;
    }
  }
  // multiplayer: a server replicates the scene's NetIdentity entities; a client starts with none of them and mirrors the server's
  std::unique_ptr<net::NetSession> session;
  if (!opt.serve.empty() || !opt.connect.empty()) {
    try {
      net::SessionOptions so;
      so.mode = opt.serve.empty() ? net::SessionOptions::Mode::Client : net::SessionOptions::Mode::Server;
      so.address = opt.serve.empty() ? opt.connect : opt.serve;
      so.relay = opt.relay;
      apply_security(&so.host.security, opt, opt.serve.empty());
      if (!opt.net_rules.empty()) so.rules = net::rules_from_file(opt.net_rules);
      else if (std::filesystem::exists("net.json")) so.rules = net::rules_from_file("net.json");
      session = std::make_unique<net::NetSession>(world, cpp_schema(cworld), so);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "net: %s\n", e.what());
      return 1;
    }
    if (!session->ok()) { std::fprintf(stderr, "net: %s\n", session->error().c_str()); return 1; }
    if (!session->is_server()) {
      std::vector<Entity> own;
      world.each<net::NetIdentity>([&](Entity e, net::NetIdentity&) { own.push_back(e); });
      for (Entity e : own) world.destroy(e);
    }
    host_bridge_net(hs, *session, rt);
    if (!opt.relay.empty() && session->nat()) wait_registered(*session->nat());
    if (session->is_server()) {
      std::printf("net: serving on port %u\n", unsigned(session->local_address().port));
      if (!opt.relay.empty()) std::printf("net: room code %s\n", session->room_code().c_str());
      if (opt.net_secure) std::printf("net: server public key %s\n", net::key_to_hex(session->host().public_key()).c_str());
    }
    else std::printf("net: connecting to %s\n", opt.connect.c_str());
  }
  // peer-to-peer lockstep: the script simulates, the match feeds it every player's input once per frame
  std::unique_ptr<net::P2PSession> p2p;
  if (!opt.p2p_host.empty() || !opt.p2p_join.empty()) {
    net::P2POptions po;
    po.listen = opt.p2p_host.empty() ? ":0" : opt.p2p_host;
    po.join = opt.p2p_join;
    po.players = opt.p2p_players;
    po.lockstep.rollback = opt.p2p_rollback;
    po.lockstep.input_delay = opt.p2p_delay;
    po.relay = opt.relay;
    po.late_join = opt.p2p_late_join;
    po.min_players = opt.p2p_min;
    apply_security(&po.transport.security, opt, false);
    p2p = std::make_unique<net::P2PSession>(po);
    if (!p2p->ok()) { std::fprintf(stderr, "p2p: %s\n", p2p->error().c_str()); return 1; }
    host_bridge_p2p(hs, *p2p, rt);
    if (!opt.relay.empty() && p2p->nat()) wait_registered(*p2p->nat());
    if (opt.p2p_join.empty() && !opt.relay.empty()) std::printf("p2p: hosting through the relay, room code %s, waiting for %u players\n", p2p->room_code().c_str(), opt.p2p_players);
    else if (opt.p2p_join.empty()) std::printf("p2p: hosting on port %u, waiting for %u players\n", unsigned(p2p->local_address().port), opt.p2p_players);
    else std::printf("p2p: joining %s\n", opt.p2p_join.c_str());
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
  CharacterSystem char_sys;
  const bool use_fly = opt.fly || opt.script.empty();
  {
    const auto* t = world.get<Transform>(Entity{rt.context().camera.index, rt.context().camera.generation});
    std::memcpy(fly.position, t->position, sizeof fly.position);
    if (opt.has_cam) std::memcpy(fly.position, opt.cam, sizeof fly.position);
    const float def_target[3] = {0, 0.5f, 0};
    fly.look_at(opt.has_look ? opt.look : def_target);
    if (opt.has_cam) *world.get<Transform>(Entity{rt.context().camera.index, rt.context().camera.generation}) = fly.transform();
  }
  sky_sys.update(world, 0.f, false);   // the sky's state exists before the script starts (sky_info in start)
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

  if (opt.clusters) std::printf("clusters: %zu meshes converted\n", cluster::clusterize_assets(&assets));
  SoftwareOcclusion occlusion;
  // BSP visibility (brush/bsp.h): rebuilt whenever the brushes change; runs before the CPU occlusion when both are on
  brush::PvsCulling pvs;
  uint64_t pvs_signature = 0;
  bool pvs_built = false;
  double pvs_build_ms = 0;
  OcclusionPipeline pvs_and_occlusion;
  pvs_and_occlusion.add(std::shared_ptr<OcclusionCuller>(&pvs, [](OcclusionCuller*) {}));
  pvs_and_occlusion.add(std::shared_ptr<OcclusionCuller>(&occlusion, [](OcclusionCuller*) {}));
  // streaming: big textures keep a small baseline in `assets`, big meshes their coarsest LOD; the rest comes from packs / memory as the camera needs it. New assets (a script loading a
  // model, generated content) are adopted as they appear; what the terrain / voxel / scatter / water systems generate stays out.
  std::unique_ptr<stream::AssetStreamer> streamer;
  if (opt.stream) {
    stream::AssetStreamOptions so;
    so.workers = headless ? 0 : 2;   // headless: loads happen inside update(), so a run is repeatable
    so.texture_budget = uint64_t(opt.stream_mb) << 20;
    streamer = std::make_unique<stream::AssetStreamer>(so);
    // generated content: chunk meshes beyond the budget are given back (the data they are made from stays), voxel chunks / scatter cells far from the camera are not meshed at all
    terrain_sys.set_mesh_residency(uint64_t(std::max(opt.stream_mb / 4u, 16u)) << 20, 0);
    terrain_sys.set_tile_residency(opt.stream_radius, 64);
    voxel_sys.set_residency(opt.stream_radius);
    scatter_sys.set_residency(opt.stream_radius);
    streamer->exclude = [&world](const SceneAssets& as, std::vector<char>* skip_mesh, std::vector<char>* skip_tex) {
      auto mark = [&](const MeshRenderer* mr) {
        if (!mr) return;
        if (mr->mesh < skip_mesh->size()) (*skip_mesh)[mr->mesh] = 1;
        if (mr->material >= as.materials.size()) return;
        const MaterialData& m = as.materials[mr->material];
        for (int t : {m.texture, m.mr_texture, m.normal_texture, m.occlusion_texture, m.emissive_texture, m.detail_texture, m.splat_texture})
          if (t >= 0 && size_t(t) < skip_tex->size()) (*skip_tex)[size_t(t)] = 1;
      };
      world.each<terrain::TerrainChunk>([&](Entity e, terrain::TerrainChunk&) { mark(world.get<MeshRenderer>(e)); });
      world.each<terrain::VoxelChunk>([&](Entity e, terrain::VoxelChunk&) { mark(world.get<MeshRenderer>(e)); });
      world.each<terrain::ScatterCell>([&](Entity e, terrain::ScatterCell&) { mark(world.get<MeshRenderer>(e)); });
      world.each<terrain::WaterSurface>([&](Entity e, terrain::WaterSurface&) { mark(world.get<MeshRenderer>(e)); });
      world.each<brush::BrushSurface>([&](Entity e, brush::BrushSurface&) { mark(world.get<MeshRenderer>(e)); });
    };
    streamer->adopt(assets);
    const auto st = streamer->stats();
    std::printf("stream: %zu textures, %zu meshes under streaming\n", st.textures, st.meshes);
  }
  // audio: sounds within hearing range are decoded ahead of time, the rest plays from disk (stream/audio_stream.h)
  std::unique_ptr<stream::AudioFileSource> audio_src;
  std::unique_ptr<stream::Manager> audio_mgr;
  std::unique_ptr<stream::AudioStreamer> audio_stream;
  if (opt.stream && hs.audio) {
    stream::ManagerOptions amo;
    amo.workers = headless ? 0 : 1;
    amo.budget_bytes = 64ull << 20;
    audio_src = std::make_unique<stream::AudioFileSource>();
    audio_mgr = std::make_unique<stream::Manager>(audio_src.get(), amo);
    audio_stream = std::make_unique<stream::AudioStreamer>(audio_mgr.get(), &hs.audio->engine, audio_src.get());
    audio_stream->bind(&hs.audio->bank, &hs.audio->system);
  }
  App app;
  app.present = opt.present;
  if (!app.init(window.get(), opt.validation, assets, &err)) { std::fprintf(stderr, "init: %s\n", err.c_str()); return 1; }
  if (window && app.be->present_mode() != opt.present) std::printf("present: %s is not available here, using %s\n", present_mode_name(opt.present), present_mode_name(app.be->present_mode()));
  if (opt.occlusion_stats) app.renderer->set_cluster_readback(true);
  // shaders (docs/SHADERS.md): --shaders DIR and the project's shaders/ folder override engine shaders by file name; with a window, sources
  // (the engine's too, when they are found) are watched and recompiled when saved
  const bool shader_sources = setup_shader_sources(app.be->shaders(), opt.project.empty() ? std::filesystem::path() : std::filesystem::path("."), opt.shader_dir);
  const bool watch_shaders = shader_sources && window && opt.hot_shaders;
  auto shader_refresh = [&] {
    const ShaderLibrary::Refresh r = app.reload_shaders();
    if (!r.log.empty()) std::fprintf(stderr, "%s", r.log.c_str());
    if (const std::string line = refresh_summary(r); !line.empty()) std::printf("%s\n", line.c_str());
  };
  if (shader_sources) shader_refresh();
  auto last_shader_poll = std::chrono::steady_clock::now();
#ifdef IGNIS_WITH_ASSETS
  if (hs.ui) {
    // UI images: decoded and uploaded on first use, shared by path
    auto cache = std::make_shared<std::map<std::string, std::array<float, 3>>>();
    hs.ui->system.env.load_image = [&app, cache](const std::string& path, uint32_t* tex, float* w, float* h) {
      auto it = cache->find(path);
      if (it == cache->end()) {
        std::array<float, 3> v{-1.f, 0.f, 0.f};
        std::ifstream f(path, std::ios::binary);
        if (f) {
          std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
          try {
            DecodedImage img = decode_image(bytes.data(), bytes.size());
            v = {float(app.ui_renderer().add_texture(img.rgba.data(), img.width, img.height)), float(img.width), float(img.height)};
          } catch (const std::exception& e) { std::fprintf(stderr, "ui image %s: %s\n", path.c_str(), e.what()); }
        }
        it = cache->emplace(path, v).first;
      }
      if (it->second[0] < 0.f) return false;
      *tex = uint32_t(it->second[0]);
      *w = it->second[1];
      *h = it->second[2];
      return true;
    };
  }
#endif
  if (window && hs.ui) {
    window->set_quit_on_escape(false);   // Escape belongs to the UI first (cancel / close menus); unused, it still quits
    window->set_event_hook([&](const void* ev) {
      const bool used = ui_handle_sdl_event(hs.ui->system, ev, ui_pixel_scale(*window));
      if (!used && ui_is_escape_press(ev)) hs.quit = true;
    });
  }
  size_t synced_meshes = assets.meshes.size(), synced_materials = assets.materials.size(), synced_textures = assets.textures.size();

  auto last = std::chrono::steady_clock::now();
  std::vector<double> frame_ms;   // --frame-stats
  uint64_t gpu_waits0 = 0;
  IgnisInput prev{};
  int frame = 0;
  const int total = headless ? std::max(opt.frames, 1) : opt.frames;
  SceneRenderStats stats;
  uint64_t mesh_uploads = 0, mesh_upload_bytes = 0;  // GPU mesh (re)uploads over the run (streaming)
  double sync_ms_total = 0.0, sync_ms_max = 0.0;      // CPU time in renderer sync() per frame
  const Entity cam{rt.context().camera.index, rt.context().camera.generation};
  double net_now = 0;
  net::P2PSession::Phase p2p_phase = net::P2PSession::Phase::Connecting;
  const auto net_start = std::chrono::steady_clock::now();
  double game_time = 0.0;   // seconds of game time (material graphs' Time node)
  while ((headless || window->pump()) && (total < 0 || frame < total) && !hs.quit) {
    const auto now = std::chrono::steady_clock::now();
    // real time (clamped to the longest frame of the project settings) and game time (scaled)
    const float real_dt = std::min(headless ? 1.f / 60.f : std::chrono::duration<float>(now - last).count(), opt.settings.engine.max_frame_time);
    float dt = real_dt * opt.settings.engine.time_scale;
    game_time += dt;
    last = now;
    if (watch_shaders && now - last_shader_poll > std::chrono::milliseconds(500)) { last_shader_poll = now; shader_refresh(); }
    if (window && !(hs.ui && hs.ui->system.wants_text_input())) input_map.update([&](InputKey k) { return window->input_down(k); });
    else input_map.update(nullptr);   // headless, or typing into a text field: every key up
    plugins.frame(real_dt, true);
    IgnisInput in{};
    Entity player{};   // the character the keyboard and mouse drive, if the scene has one
    world.each<CharacterController>([&](Entity e, CharacterController& c) { if (c.player && !player.valid()) player = e; });
    if (player.valid() && window && frame == 0) window->set_auto_look(false);
    if (window) {
      float dx = 0, dy = 0;
      window->consume_mouse_delta(dx, dy);
      dx *= opt.settings.input.mouse_sensitivity;
      dy *= opt.settings.input.mouse_sensitivity * (opt.settings.input.invert_y ? -1.f : 1.f);
      in = read_input(*window, prev, dx, dy);
      if (hs.ui && hs.ui->system.wants_text_input()) in = IgnisInput{};   // typing into a text field is not game input
      prev = in;
      if (hs.ui) ui_sync_text_input(hs.ui->system, *window);
      if (player.valid()) {   // a CharacterController with `player` set: WASD walks, Shift runs, Space jumps, the mouse looks (captured; Esc quits)
        if (!window->looking() && (window->input_down(InputKey::MouseLeft) || frame == 0)) window->set_looking(true);
        CharacterInput ci;
        ci.forward = float(in.key_down[IGNIS_KEY_W]) - float(in.key_down[IGNIS_KEY_S]);
        ci.right = float(in.key_down[IGNIS_KEY_D]) - float(in.key_down[IGNIS_KEY_A]);
        ci.run = in.key_down[IGNIS_KEY_SHIFT] != 0;
        ci.jump = in.key_pressed[IGNIS_KEY_SPACE] != 0;
        ci.look_dx = dx;
        ci.look_dy = dy;
        if (auto* pc = world.get<CharacterController>(player)) apply_character_input(*pc, ci);
      } else if (use_fly) {
        FlyCameraInput fi;
        fi.forward = float(in.key_down[IGNIS_KEY_W]) - float(in.key_down[IGNIS_KEY_S]);
        fi.right = float(in.key_down[IGNIS_KEY_D]) - float(in.key_down[IGNIS_KEY_A]);
        fi.up = float(in.key_down[IGNIS_KEY_E] || in.key_down[IGNIS_KEY_SPACE]) - float(in.key_down[IGNIS_KEY_Q] || in.key_down[IGNIS_KEY_CTRL]);
        fi.fast = in.key_down[IGNIS_KEY_SHIFT] != 0;
        fi.look_dx = dx;
        fi.look_dy = dy;
        fly.apply(real_dt, fi);
        *world.get<Transform>(cam) = fly.transform();
      }
    }
    if (hs.ui) hs.ui->begin_frame();
    IgnisPointer ptr{};
    ptr.viewport_w = app.be->width(); ptr.viewport_h = app.be->height();
    if (window) {
      const Window::PointerState ps = window->consume_pointer();
      ptr.x = ps.x; ptr.y = ps.y; ptr.wheel = ps.wheel; ptr.buttons = ps.buttons;
      ptr.inside = ps.inside && !(hs.ui && hs.ui->system.pointer_over_ui()) ? 1u : 0u;
      if (hs.ui && hs.ui->system.wants_text_input()) ptr.buttons = 0;
    }
    if (p2p) {
      if (!session) net_now += real_dt;
      p2p->update(net_now);
      if (p2p->phase() != p2p_phase) {
        p2p_phase = p2p->phase();
        if (p2p_phase == net::P2PSession::Phase::Running) std::printf("p2p: match started: slot %u of %u, seed %llu\n", p2p->slot(), p2p->players(), (unsigned long long)p2p->seed());
        else if (p2p_phase == net::P2PSession::Phase::Ended || p2p_phase == net::P2PSession::Phase::Failed) std::printf("p2p: %s (%s)\n", p2p_phase == net::P2PSession::Phase::Ended ? "match ended" : "failed", p2p->error().c_str());
      }
      if (headless && !session) std::this_thread::sleep_until(net_start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(net_now)));
    }
    if (session) {
      net_now += real_dt;
      session->update(net_now);   // before the script: its RPCs, events and the server's input processing happen first
      if (headless) std::this_thread::sleep_until(net_start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(net_now)));   // a session runs in real time
    }
    rt.update(dt, in, &ptr);
#ifdef IGNIS_WITH_ASSETS
    hs.anims.update(world, dt);
    for (HostState::Model& m : hs.models) if (m.graph) m.graph->update(world, dt);
#endif
    hs.ik.apply(world);   // constraints from scripts win over the animated pose
    ai_sys.update(world, dt, ai::AIInputs{&nav_sys, &hs.physics});   // decisions first: they set the agents' destinations for the nav update below
    nav_sys.update(world, dt, nav::NavInputs{&terrain_sys, &hs.physics});   // agents walk before the physics step sees them
    wind_sys.update(world, &terrain_sys, dt);  // bodies with WindDrag feel the wind before the step
    { float w[2]; terrain::mean_wind(world, w); sky_sys.set_wind(w[0], w[1]); }   // the clouds drift with the wind
    sky_sys.update(world, dt, true);
    if (sky_sys.state().weather_drives_wind)   // the weather sets the wind's strength (felt from the next frame)
      terrain::set_wind_strength(world, sky_sys.state().weather_values.wind, sky_sys.state().weather_values.gust);
    hs.mesh_colliders.update(world, assets, hs.physics);
    hs.physics.update(world, dt);
    char_sys.update(world, hs.physics, dt);   // characters move against the bodies where the step left them
    if (player.valid() && !opt.fly) {
      const auto* pc = world.get<CharacterController>(player);
      Transform view;
      if (pc && pc->camera != 0 && character_camera(world, hs.physics, player, CharacterCamera(pc->camera), &view)) *world.get<Transform>(cam) = view;
    }
    if (rt.context().render.draw_background == 0 && envmap) rt.context().render.draw_background = 0;
    bool water_moved = false;
    {
      terrain::TerrainView tv;
      if (const auto* cw = world.get<WorldMatrix>(cam)) std::memcpy(tv.position, &cw->m.m[12], sizeof tv.position);
      if (const auto* cc = world.get<Camera>(cam)) tv.fov_y = cc->fov_y;
      tv.viewport_height = float(app.be->height());
      voxel_sys.set_camera(tv.position);
      scatter_sys.set_camera(tv.position);
      if (const auto* cw = world.get<WorldMatrix>(cam)) {   // content behind the camera is given back at half the radius
        const float fwd[3] = {-cw->m.m[8], -cw->m.m[9], -cw->m.m[10]};
        voxel_sys.set_view_direction(fwd);
        scatter_sys.set_view_direction(fwd);
      }
      voxel_sys.update(world, assets, &hs.physics);
      terrain_sys.update(world, assets, tv, &hs.physics);
      water_moved = water_sys.update(world, assets, &terrain_sys, dt);
      water_moved |= scatter_sys.update(world, assets, &terrain_sys, dt);  // before propagate: new chunk entities get their matrices this frame; meshes are synced below
      water_moved |= brush_sys.update(world, assets, &hs.physics);        // brush meshes are rewritten in place when a brush (or one it touches) changes
      if (opt.pvs && (!pvs_built || brush_sys.stats().rebuilt > 0)) {
        const uint64_t sig = brush::brushes_signature(world);
        if (!pvs_built || sig != pvs_signature) {
          // the script host's tree (the one bsp_* script calls ask), so a brush change builds it once
          std::shared_ptr<const brush::BspTree> tree = host_bsp_tree(hs);
          pvs.set_tree(tree);
          pvs_build_ms = tree ? tree->stats().tree_ms + tree->stats().vis_ms : 0.0;
          pvs_signature = sig;
          pvs_built = true;
        }
      }
    }
    propagate_transforms(world, &jobs);
    hs.audio->update(dt);
    if (audio_stream) audio_stream->update(uint64_t(frame) + 1);
    hs.vfx->update(dt);
    if (const auto* cw = world.get<WorldMatrix>(cam)) hs.vfx->build(view_matrix(*cw), &assets, dt);
    bool streamed = false;
    if (streamer) {
      streamer->adopt(assets);   // assets the systems / scripts appended this frame
      const auto* cw = world.get<WorldMatrix>(cam);
      const auto* cc = world.get<Camera>(cam);
      if (cw && cc) {
        const float aspect = float(app.be->width()) / float(std::max(app.be->height(), 1u));
        const DrawList dl = build_draw_list(world, assets, cam, aspect);
        const float proj_scale = float(app.be->height()) / (2.f * std::tan(0.5f * cc->fov_y));
        streamed = streamer->update(assets, dl, proj_scale, uint64_t(frame) + 1);
      }
    }
    const uint32_t morphed = update_morphs(world, assets, std::getenv("IGNIS_CPU_MORPH") ? 0u : app.gpu_morph_targets());
    if (morphed || water_moved || streamed || assets.meshes.size() != synced_meshes || assets.materials.size() != synced_materials ||
        assets.textures.size() != synced_textures) {   // (material graphs' textures arrive on their own)
      app.sync();
      synced_meshes = assets.meshes.size();
      synced_materials = assets.materials.size();
      synced_textures = assets.textures.size();
    }
    if (!app.acquire()) continue;
    if (hs.ui) {
      hs.ui->system.update(dt);
      Mat4 view, proj;
      bool have_cam = false;
      if (const auto* cw = world.get<WorldMatrix>(cam))
        if (const auto* cc = world.get<Camera>(cam)) {
          view = view_matrix(*cw);
          proj = projection_matrix(*cc, float(app.be->width()) / float(std::max(app.be->height(), 1u)));
          have_cam = true;
        }
      hs.ui->system.build(app.be->width(), app.be->height(), have_cam ? &view : nullptr, have_cam ? &proj : nullptr);
    }
    if (headless && frame == total - 1) app.request_readback();
    SceneRenderOptions ro = to_options(rt.context().render, rt.context().post);
    ro.clear_color[0] = 0.045f; ro.clear_color[1] = 0.05f; ro.clear_color[2] = 0.06f;
    if (envmap) ro.env.map = envmap.get();
    ro.particles = &hs.vfx->frame;
    ro.wind = wind_sys.frame();
    ro.time = float(game_time);
    sky_sys.apply(&ro);   // a Sky entity: the physical sky replaces the background and the ambient light
    if (opt.gi) {   // after the sky: the probes see its light
      const auto* cw = world.get<WorldMatrix>(cam);
      gi_sys.update(world, assets, ro, &jobs, cw ? &cw->m.m[12] : nullptr);
      gi_sys.apply(&ro);
    }
    {   // project settings: effects switched off for the whole project
      const ProjectSettings::Rendering& rs = opt.settings.rendering;
      ro.shadows &= rs.shadows; ro.ssao &= rs.ssao; ro.bloom &= rs.bloom; ro.taa &= rs.taa; ro.dof &= rs.dof; ro.auto_exposure &= rs.auto_exposure;
    }
    if (opt.clusters) ro.cluster_pixels = opt.cluster_pixels;
    ro.lod_scale = opt.lod_scale;
    ro.force_lod = opt.force_lod;
    const bool use_pvs = opt.pvs && pvs.tree() && !pvs.tree()->empty();
    if (use_pvs && opt.occlusion) ro.occlusion = &pvs_and_occlusion;
    else if (use_pvs) ro.occlusion = &pvs;
    else if (opt.occlusion) ro.occlusion = &occlusion;
    ro.gpu_hiz = opt.gpu_hiz;
    ro.hiz_two_phase = opt.hiz_two_phase;
    stats = app.render(world, cam, ro, hs.ui ? &hs.ui->system.frame : nullptr, hs.ui ? &hs.ui->atlas : nullptr);
    mesh_uploads += stats.mesh_uploads;
    mesh_upload_bytes += stats.mesh_upload_bytes;
    sync_ms_total += stats.sync_ms;
    sync_ms_max = std::max<double>(sync_ms_max, stats.sync_ms);
    ++frame;
    if (window && opt.max_fps > 0.f)   // frame-rate cap (on top of the present mode)
      std::this_thread::sleep_until(now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / opt.max_fps)));
    if (frame == 1) gpu_waits0 = app.be->stats().gpu_waits;
    if (opt.frame_stats) frame_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count());
  }
  if (opt.frame_stats && frame_ms.size() > 1) {
    std::vector<double> v(frame_ms.begin() + 1, frame_ms.end());   // the first frame loads
    std::sort(v.begin(), v.end());
    const double med = v[v.size() / 2], p99 = v[std::min(v.size() - 1, v.size() * 99 / 100)];
    size_t hitches = 0;
    for (size_t i = 1; i < frame_ms.size(); ++i) hitches += frame_ms[i] > 2.0 * med + 4.0;
    std::printf("frames: %zu timed, median %.2f ms, 99th percentile %.2f ms, worst %.2f ms, %zu hitches (over twice the median + 4 ms), %llu GPU waits\n", v.size(), med, p99, v.back(), hitches,
                (unsigned long long)(app.be->stats().gpu_waits - gpu_waits0));
  }
  if (sky_sys.active()) {
    const sky::SkyState& ss = sky_sys.state();
    const int mins = int(ss.now.hours * 60.0 + 0.5);
    std::printf("sky: %04d-%02u-%02u %02d:%02d, sun elevation %.1f, moon %.0f%% lit at %.1f, light %s %.3f\n", int(ss.now.year), ss.now.month, ss.now.day,
                (mins / 60) % 24, mins % 60, double(ss.celestial.sun_elevation), double(ss.celestial.moon_illuminated) * 100.0, double(ss.celestial.moon_elevation),
                !ss.light.valid() ? "none" : ss.moon_drives_light ? "moon" : "sun",
                ss.light.valid() && world.get<Light>(ss.light) ? double(world.get<Light>(ss.light)->intensity) : 0.0);
    if (ss.clouds.mode != sky::CloudMode::Off)
      std::printf("clouds: %s, coverage %.2f, %.0f%% of the light through above the origin\n", ss.clouds.mode == sky::CloudMode::Layer ? "layer" : "volume",
                  double(ss.clouds.coverage), double(ss.cloud_transmittance) * 100.0);
    if (ss.weather_active)
      std::printf("weather: %s%s%s, %.0f%% of the way, wind %.1f m/s\n", ss.weather[0] ? ss.weather : "(unknown preset)", ss.weather_from[0] ? " from " : "",
                  ss.weather_from, double(ss.weather_progress) * 100.0, double(ss.weather_values.wind));
  }
  if (gi_sys.frame()) {
    const GiSystem::Stats& gs = gi_sys.stats();
    std::printf("gi: %u probes (%u in use), %u levels, %llu probe updates (%u in the last), %u scrolled in, %u relocated, %zu triangles, %u scene builds, last update %.1f ms\n",
                gs.probes, gs.active_probes, gs.levels, (unsigned long long)gs.probe_updates, gs.last_probes, gs.scrolled, gs.relocated, gs.triangles, gs.scene_builds,
                double(gs.last_ms));
  }
  if (nav_sys.ready()) {
    const nav::Stats ns = nav_sys.mesh.stats();
    unsigned moving = 0, arrived = 0, other = 0;
    for (uint32_t id : nav_sys.crowd.ids()) {
      const nav::AgentState st = nav_sys.crowd.info(id)->state;
      (st == nav::AgentState::Arrived ? arrived : st == nav::AgentState::Moving || st == nav::AgentState::OffMesh ? moving : other)++;
    }
    std::printf("nav: %u polygons in %u tiles (%.1f KB), %zu agents: %u arrived, %u moving, %u idle\n", ns.polygons, ns.tiles, double(ns.bytes) / 1024.0, nav_sys.crowd.size(), arrived, moving, other);
  }
  if (ai_sys.agent_count()) {
    unsigned running = 0, ok = 0, bad = 0;
    world.each<ai::AIAgent>([&](Entity, ai::AIAgent& a) { (a.status == 2 ? running : a.status == 1 ? ok : bad)++; });
    std::printf("ai: %u agents: %u running, %u succeeded, %u failed\n", ai_sys.agent_count(), running, ok, bad);
    for (const std::string& m : ai_sys.log) std::printf("ai log: %s\n", m.c_str());
  }
  if (p2p) {
    const char* ph[] = {"connecting", "lobby", "running", "ended", "failed"};
    std::printf("p2p: %s, slot %u of %u", ph[unsigned(p2p->phase())], p2p->slot(), p2p->players());
    if (const net::LockstepSession* ls = p2p->lockstep()) {
      const net::LockstepStats st = ls->stats();
      std::printf(", frame %u, %llu checks, %s, %llu rollbacks, %u stalls", st.frame, (unsigned long long)st.checks, st.desynced ? "DESYNC" : "in sync", (unsigned long long)st.rollbacks, st.frames_stalled);
    }
    if (!p2p->error().empty()) std::printf(" (%s)", p2p->error().c_str());
    std::printf("\n");
    p2p->leave();   // tell the other peers now instead of letting them time out
  }
  if (session) {
    const net::SessionStats ns = session->stats();
    if (session->is_server()) std::printf("net: server: %u clients, %u entities, %llu snapshots sent, %.0f B/s out\n", ns.clients, ns.entities, (unsigned long long)ns.snapshots, ns.bytes_out_per_second);
    else std::printf("net: client %u: %s, %u entities, %llu snapshots, rtt %.0f ms, loss %.1f%%\n", session->client_id(), ns.connected ? "connected" : "not connected", ns.entities, (unsigned long long)ns.snapshots, ns.rtt * 1000.0, ns.loss * 100.0);
  }
  if (streamer) {
    const auto st = streamer->stats();
    std::printf("stream: %zu textures (%.1f MB resident of %u MB, %llu loads, %llu evictions), %zu meshes (%.1f MB resident, %llu loads, %llu evictions)\n", st.textures, double(st.texture_io.resident_bytes) / 1048576.0,
                opt.stream_mb, (unsigned long long)st.texture_io.loads_done, (unsigned long long)st.texture_io.evictions, st.meshes, double(st.mesh_io.resident_bytes) / 1048576.0,
                (unsigned long long)st.mesh_io.loads_done, (unsigned long long)st.mesh_io.evictions);
    std::printf("stream: %llu mesh uploads to the GPU (%.1f MB); sync() %.1f ms total, %.2f ms worst frame; source load() %.1f ms total, %.2f ms slowest (%llu + %llu loads)\n", (unsigned long long)mesh_uploads,
                double(mesh_upload_bytes) / 1048576.0, sync_ms_total, sync_ms_max, st.texture_io.load_ms + st.mesh_io.load_ms, std::max(st.texture_io.max_load_ms, st.mesh_io.max_load_ms),
                (unsigned long long)st.texture_io.loads_done, (unsigned long long)st.mesh_io.loads_done);
    streamer.reset();
    std::printf("stream: terrain %u chunk meshes (%.1f MB, %u given back), tiles %u of %u resident, voxel %u chunk meshes, scatter %u cell meshes\n", unsigned(terrain_sys.stats().chunks), double(terrain_sys.stats().mesh_bytes) / 1048576.0,
                unsigned(terrain_sys.stats().meshes_evicted), unsigned(terrain_sys.stats().tiles_resident), unsigned(terrain_sys.stats().tiles_total), unsigned(voxel_sys.resident_chunks()), unsigned(scatter_sys.resident_cells()));
  }
  if (audio_stream) {
    const stream::StreamStats as = audio_mgr->stats();
    std::printf("stream: audio %u clips (%.1f MB decoded of 64 MB, %llu loads, %llu evictions)\n", as.resources, double(as.resident_bytes) / 1048576.0, (unsigned long long)as.loads_done, (unsigned long long)as.evictions);
    audio_stream->unbind();
    audio_stream.reset(); audio_mgr.reset(); audio_src.reset();
  }
  if (rt.graphs().instance_count()) std::printf("graphs: %u running, %u reloads\n", unsigned(rt.graphs().instance_count()), rt.graphs().reload_count());
  plugins.unload_all();   // their unload hooks, before the engine goes away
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
  if (opt.occlusion_stats) {
    const GpuCullReport r = app.renderer->cull_report();
    static const char* kinds[4] = {"main-view clustered draws", "main-view plain items", "shadow-caster clustered draws", "shadow-caster plain items"};
    for (int k = 0; k < 4; ++k) std::printf("cull: %-30s %u jobs, %u culled completely\n", kinds[k], r.jobs[k], r.empty[k]);
  }
  if (headless) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h) || !write_png_rgba(opt.headless_png, px.data(), w, h)) { std::fprintf(stderr, "could not write %s\n", opt.headless_png.c_str()); return 1; }
    std::printf("wrote %s (%ux%u): %d frames, %u draws, %u lights, %zu entities, script reloads %u, validation messages: %u, occluded %u (%u occluders, %u tris, %u tested), lod draws %u, mesh colliders %u, bc textures %u\n", opt.headless_png.c_str(), w, h, frame,
                stats.draws, stats.lights, world.entity_count(), rt.reload_count(), app.validation_messages(), stats.occluded, occlusion.stats().occluders, occlusion.stats().occluder_tris, occlusion.stats().tested, stats.lod_draws, hs.mesh_colliders.stats().colliders,
                uint32_t(std::count_if(assets.textures.begin(), assets.textures.end(), [](const TextureData& t) { return is_block_compressed(t.format); })));
    if (const AssetCacheStats cs = asset_cache_stats(); cs.hits + cs.cooked + cs.manifest_hits + cs.failures > 0)
      std::printf("asset cache: %u hits, %u cooked (%u stale), %u from the cooked manifest, %u failures\n", cs.hits, cs.cooked, cs.stale, cs.manifest_hits, cs.failures);
    if (pvs.tree() && !pvs.tree()->empty()) {
      const brush::BspStats& bs = pvs.tree()->stats();
      const int32_t cl = pvs.camera_leaf();
      std::printf("pvs: leaves=%u (%u empty) portals=%u areas=%u leaked=%u build=%.1fms camera_leaf=%d sees=%u culled=%u of %u\n", bs.leaves, bs.empty_leaves, bs.portals,
                  bs.areas, bs.leaked_areas, pvs_build_ms, cl, cl >= 0 ? pvs.tree()->visible_count(uint32_t(cl)) : 0u, pvs.stats().culled, pvs.stats().tested);
    }
    return app.validation_messages() == 0 ? 0 : 2;
  }
  std::printf("%d frames, validation messages: %u\n", frame, app.validation_messages());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  {
    std::error_code ec;
    const auto exe = std::filesystem::absolute(argv[0], ec);
    if (!ec) opt.exe_dir = exe.parent_path().string();
  }
  for (int i = 1; i < argc; ++i)
    if (!std::strcmp(argv[i], "--version")) { std::printf("ignis_run %s\n", IGNIS_VERSION); return 0; }
  for (int i = 1; i < argc; ++i) {
    if (argv[i][0] == '-' && argv[i][1] == '-') opt.given.insert(std::string(argv[i], std::strcspn(argv[i], "=")));
    if (!std::strcmp(argv[i], "--api") && i + 1 < argc) opt.api = argv[++i];
    else if (!std::strcmp(argv[i], "--project") && i + 1 < argc) opt.project = argv[++i];
    else if (!std::strncmp(argv[i], "--serve", 7) && (argv[i][7] == 0 || argv[i][7] == '=')) opt.serve = argv[i][7] == '=' ? argv[i] + 8 : (i + 1 < argc && argv[i + 1][0] != '-' ? argv[++i] : ":7777");
    else if (!std::strcmp(argv[i], "--connect") && i + 1 < argc) opt.connect = argv[++i];
    else if (!std::strncmp(argv[i], "--p2p-host", 10) && (argv[i][10] == 0 || argv[i][10] == '=')) opt.p2p_host = argv[i][10] == '=' ? argv[i] + 11 : (i + 1 < argc && argv[i + 1][0] != '-' ? argv[++i] : ":7777");
    else if (!std::strcmp(argv[i], "--p2p-join") && i + 1 < argc) opt.p2p_join = argv[++i];
    else if (!std::strcmp(argv[i], "--relay") && i + 1 < argc) opt.relay = argv[++i];
    else if (!std::strcmp(argv[i], "--net-secure")) opt.net_secure = true;
    else if (!std::strcmp(argv[i], "--net-password") && i + 1 < argc) { opt.net_password = argv[++i]; opt.net_secure = true; }
    else if (!std::strcmp(argv[i], "--net-identity") && i + 1 < argc) { opt.net_identity = argv[++i]; opt.net_secure = true; }
    else if (!std::strcmp(argv[i], "--net-pin") && i + 1 < argc) { opt.net_pin = argv[++i]; opt.net_secure = true; }
    else if (!std::strcmp(argv[i], "--p2p-players") && i + 1 < argc) opt.p2p_players = uint32_t(std::atoi(argv[++i]));
    else if (!std::strcmp(argv[i], "--p2p-delay") && i + 1 < argc) opt.p2p_delay = uint32_t(std::atoi(argv[++i]));
    else if (!std::strcmp(argv[i], "--p2p-rollback")) opt.p2p_rollback = true;
    else if (!std::strcmp(argv[i], "--p2p-late-join")) opt.p2p_late_join = true;
    else if (!std::strcmp(argv[i], "--p2p-min") && i + 1 < argc) opt.p2p_min = uint32_t(std::atoi(argv[++i]));
    else if (!std::strcmp(argv[i], "--net-rules") && i + 1 < argc) opt.net_rules = argv[++i];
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
    else if (!std::strcmp(argv[i], "--ui-font") && i + 1 < argc) opt.ui_font = argv[++i];
    else if (!std::strcmp(argv[i], "--ui-font-bold") && i + 1 < argc) opt.ui_font_bold = argv[++i];
    else if (!std::strcmp(argv[i], "--cam") && i + 1 < argc) {
      if (!parse_vec3(argv[++i], opt.cam)) { std::fprintf(stderr, "--cam needs X,Y,Z\n"); return 1; }
      opt.has_cam = true;
    }
    else if (!std::strcmp(argv[i], "--look") && i + 1 < argc) {
      if (!parse_vec3(argv[++i], opt.look)) { std::fprintf(stderr, "--look needs X,Y,Z\n"); return 1; }
      opt.has_look = true;
    }
    else if (!std::strncmp(argv[i], "--clusters", 10) && (argv[i][10] == 0 || argv[i][10] == '=')) {
      opt.clusters = true;
      if (argv[i][10] == '=') opt.cluster_pixels = float(std::atof(argv[i] + 11));
    }
    else if (!std::strcmp(argv[i], "--occlusion")) opt.occlusion = true;
    else if (!std::strncmp(argv[i], "--lod-scale=", 12)) opt.lod_scale = std::max(float(std::atof(argv[i] + 12)), 0.01f);
    else if (!std::strncmp(argv[i], "--force-lod=", 12)) opt.force_lod = std::clamp(std::atoi(argv[i] + 12), 0, 8);
    else if (!std::strcmp(argv[i], "--no-pvs")) opt.pvs = false;
    else if (!std::strcmp(argv[i], "--no-gi")) opt.gi = false;
    else if (!std::strncmp(argv[i], "--gi-quality=", 13)) {
      if (!parse_gi_quality(argv[i] + 13, &opt.gi_quality)) { std::fprintf(stderr, "--gi-quality: low, medium, high or epic\n"); return 1; }
    }
    else if (!std::strcmp(argv[i], "--occlusion-stats")) opt.occlusion_stats = true;
    else if (!std::strcmp(argv[i], "--frame-stats")) opt.frame_stats = true;
    else if (!std::strcmp(argv[i], "--max-fps") && i + 1 < argc) opt.max_fps = std::max(float(std::atof(argv[++i])), 0.f);
    else if (!std::strcmp(argv[i], "--settings") && i + 1 < argc) opt.settings_path = argv[++i];
    else if (!std::strcmp(argv[i], "--present") && i + 1 < argc) {
      if (!parse_present_mode(argv[++i], &opt.present)) { std::fprintf(stderr, "--present: vsync, fast or off\n"); return 1; }
    }
    else if (!std::strcmp(argv[i], "--gpu-hiz")) opt.gpu_hiz = true;
    else if (!std::strcmp(argv[i], "--hiz-two-phase")) opt.gpu_hiz = opt.hiz_two_phase = true;
    else if (!std::strncmp(argv[i], "--stream", 8) && (argv[i][8] == 0 || argv[i][8] == '=')) {
      opt.stream = true;
      if (argv[i][8] == '=') opt.stream_mb = uint32_t(std::max(std::atoi(argv[i] + 9), 1));
    }
    else if (!std::strncmp(argv[i], "--stream-radius=", 16)) opt.stream_radius = std::max(float(std::atof(argv[i] + 16)), 1.f);
    else if (!std::strcmp(argv[i], "--no-hot-reload")) opt.hot_reload = false;
    else if (!std::strcmp(argv[i], "--shaders") && i + 1 < argc) { std::error_code ec; opt.shader_dir = std::filesystem::absolute(argv[++i], ec).string(); }
    else if (!std::strcmp(argv[i], "--no-hot-shaders")) opt.hot_shaders = false;
    else if (!std::strcmp(argv[i], "--asset-cache") && i + 1 < argc) opt.asset_cache = argv[++i];
    else if (!std::strcmp(argv[i], "--no-asset-cache")) opt.no_asset_cache = true;
    else if (!std::strcmp(argv[i], "--plugin-dir") && i + 1 < argc) opt.plugin_dir = argv[++i];
    else if (!std::strcmp(argv[i], "--enable-plugin") && i + 1 < argc) opt.plugin_switch.emplace_back(argv[++i], true);
    else if (!std::strcmp(argv[i], "--disable-plugin") && i + 1 < argc) opt.plugin_switch.emplace_back(argv[++i], false);
    else { std::fprintf(stderr, "unknown argument: %s\n(see the header of samples/run/main.cpp)\n", argv[i]); return 1; }
  }
  // a packaged game: the executable sits next to game/.ignisproject and runs it when given nothing to run (editor/package.h)
  if (opt.project.empty() && opt.scene.empty() && opt.gltf.empty() && opt.script.empty() && !opt.exe_dir.empty() &&
      std::filesystem::exists(opt.exe_dir + "/game/.ignisproject"))
    opt.project = opt.exe_dir + "/game/.ignisproject";
  if (!opt.asset_cache.empty() && !opt.no_asset_cache) set_asset_cache_dir(std::filesystem::absolute(opt.asset_cache).string());
  if (!opt.project.empty()) {   // a project: its folder becomes the working directory (every path in it is relative), its manifest supplies the scene and the script
    ProjectManifest pm;
    std::string perr;
    std::error_code ec;
    const auto manifest = std::filesystem::absolute(opt.project, ec);
    if (ec || !load_project_manifest(manifest.string(), &pm, &perr)) { std::fprintf(stderr, "cannot open project %s: %s\n", opt.project.c_str(), perr.c_str()); return 1; }
    int pv[3], ev[3];
    if (parse_version(pm.engine, pv) && parse_version(IGNIS_VERSION, ev) && (pv[0] != ev[0] || pv[1] != ev[1]))
      std::fprintf(stderr, "warning: project %s was made for Ignis %s, this is %s\n", pm.name.c_str(), pm.engine.c_str(), IGNIS_VERSION);
    std::filesystem::current_path(manifest.parent_path(), ec);
    if (ec) { std::fprintf(stderr, "cannot enter the project folder: %s\n", ec.message().c_str()); return 1; }
    if (opt.scene.empty()) opt.scene = pm.main_scene;
    // models: a packaged game loads them cooked through its manifest; a project in development caches what it cooks (asset/asset_cache.h)
    if (std::filesystem::exists("cooked/manifest.json", ec)) {
      std::string merr;
      if (!set_cooked_manifest("cooked/manifest.json", "", &merr)) std::fprintf(stderr, "cooked models: %s\n", merr.c_str());
    } else if (opt.asset_cache.empty() && !opt.no_asset_cache) {
      set_asset_cache_dir((std::filesystem::current_path() / ".cache" / "cooked").string());
    }
    if (opt.script.empty() && !pm.script.empty()) {
      const std::string plugin = expand_script_path(pm.script);
      if (std::filesystem::exists(plugin)) opt.script = plugin;
      else std::fprintf(stderr, "note: the project's script %s is not built yet (cargo build --release in its folder); running without it\n", plugin.c_str());
    }
    std::printf("project: %s (Ignis %s)\n", pm.name.c_str(), pm.engine.c_str());
    opt.project_name = pm.name;
    if (opt.settings_path.empty() && std::filesystem::exists(project_settings_path("."), ec)) opt.settings_path = project_settings_path(".");
  }
  if (!opt.settings_path.empty()) {   // project settings: defaults for everything the command line does not give
    std::vector<std::string> warnings;
    if (!std::filesystem::exists(opt.settings_path)) { std::fprintf(stderr, "settings: %s does not exist\n", opt.settings_path.c_str()); return 1; }
    load_project_settings(opt.settings_path, &opt.settings, &warnings);
    for (const std::string& w : warnings) std::fprintf(stderr, "%s\n", w.c_str());
    const ProjectSettings& ps = opt.settings;
    auto unset = [&](const char* flag) { return !opt.given.count(flag); };
    if (unset("--present")) opt.present = PresentMode(ps.rendering.present);
    if (unset("--max-fps")) opt.max_fps = ps.rendering.max_fps;
    if (unset("--clusters")) { opt.clusters = ps.rendering.clusters; opt.cluster_pixels = ps.rendering.cluster_pixels; }
    if (unset("--occlusion")) opt.occlusion = ps.rendering.occlusion;
    if (unset("--no-pvs")) opt.pvs = ps.rendering.pvs;
    if (unset("--no-gi")) opt.gi = ps.rendering.gi;
    if (unset("--gi-quality")) opt.gi_quality = GiQuality(std::min(ps.rendering.gi_quality, 3u));
    if (unset("--gpu-hiz") && unset("--hiz-two-phase")) { opt.gpu_hiz = ps.rendering.gpu_hiz || ps.rendering.hiz_two_phase; opt.hiz_two_phase = ps.rendering.hiz_two_phase; }
    if (unset("--stream")) { opt.stream = ps.engine.streaming; opt.stream_mb = ps.engine.stream_budget_mb; }
    if (unset("--stream-radius")) opt.stream_radius = ps.engine.stream_radius;
    if (unset("--audio-channels")) opt.audio_channels = ps.audio.channels;
    if (unset("--binaural")) opt.binaural = ps.audio.binaural;
    if (unset("--no-audio")) opt.no_audio = !ps.audio.enabled;
    std::printf("settings: %s\n", opt.settings_path.c_str());
  }
#if defined(_WIN32) && defined(IGNIS_WITH_D3D12_BACKEND)
  if (opt.api.empty()) opt.api = "d3d12";   // Windows: D3D12 unless asked (the Vulkan backend is built too, but has not drawn on Windows hardware yet)
#endif
#if defined(IGNIS_WITH_VULKAN_BACKEND)
  if (opt.api.empty() || opt.api == "vulkan") return run<VulkanApp>(opt);
#endif
#if defined(IGNIS_WITH_D3D12_BACKEND)
  if (opt.api.empty() || opt.api == "d3d12") return run<D3D12App>(opt);
#endif
  std::fprintf(stderr, "backend '%s' is not available in this build\n", opt.api.c_str());
  return 1;
}
