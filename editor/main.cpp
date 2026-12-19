// ignis_editor: scene editor. Docking ImGui UI around a viewport that renders the live World through the forward
// renderer into a texture. Runs on Vulkan or D3D12 (`--api`).
//   ignis_editor [--api vulkan|d3d12] [--project FILE.ignis] [--validation]
//   --headless-ui OUT.png [--size WxH] [--frames N] [--import FILE.gltf] [--select NAME[,NAME...]] [--filter TEXT] [--view top|front|right] [--copy-paste] [--prefab-demo] [--physics-demo] [--nav-demo] [--sky-demo] [--ai-demo] [--net-demo] [--lockstep-demo] [--simulate STEPS] [--script PLUGIN] [--animate CLIP,TIME[,TARGET:W]] [--click X,Y] [--drag X0,Y0,X1,Y1] [--focus PANEL] [--audio-demo] [--vfx-demo] [--material-edit INDEX,R,G,B,ROUGHNESS] [--script-graph-demo good|broken] [--gi-demo FILE.gltf] [--terrain-demo [--terrain-save OUT.ignis]] [--brush-demo [--brush-save OUT.ignis]] [--brush-scene] [--brush-mode faces|vertices|edges|clip] [--pvs] [--show-portals] [--drop FILE[@X,Y]]... [--reimport-demo SCALE] [--watch-demo SCALE] [--package-demo OUT_DIR] [--ui FILE.ui [--ui-select NAME] [--ui-zoom Z]] [--settings FILE] [--preferences] [--workspace ID] [--cam X,Y,Z] [--look X,Y,Z] [--workspace-tour] [--hide NAME] [--lock NAME] [--assets-dir DIR] [--tool ID [--place-kind K]] [--thumb-dir DIR|none]
//        render the editor offscreen (no window) and save the last frame; used to check the UI automatically.
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include "render/shader_compiler.h"
#include "render/shader_reload.h"
#ifdef IGNIS_WITH_VULKAN_BACKEND
#include <imgui_impl_vulkan.h>
#include "asset/import_settings.h"
#include "render/vulkan/vk_scene_renderer.h"
#include "render/vulkan/vk_ui_renderer.h"
#endif
#ifdef IGNIS_WITH_D3D12_BACKEND
#include <imgui_impl_dx12.h>
#include "render/d3d12/d3d12_scene_renderer.h"
#include "render/d3d12/d3d12_ui_renderer.h"
#endif

#include "editor_ui.h"
#include "physics/physics.h"
#include "platform/audio_device.h"
#include "platform/window.h"
#include "png_write.h"
#include "scene/project_manifest.h"
#include <filesystem>
#include <system_error>

using namespace ignis;
using namespace ignis::editor;

namespace {
// Seconds the editor has run (fixed steps in headless runs): what material graphs' Time node reads.
float g_graph_time = 0.f;

struct Options {
  std::string api, project, headless_png, import_gltf, select_name, filter, view, focus;
  bool audio_demo = false, vfx_demo = false, no_audio = false, terrain_demo = false, voxel_demo = false, scatter_demo = false;
  std::string scatter_save;  // --scatter-save PATH.ignis: save the project (writes the density mask), open it again and check the instance count survived
  std::string voxel_save;  // --voxel-save PATH.ignis: save the project (writes the .vox), open it again and check the cells survived
  bool brush_demo = false;   // --brush-demo [--brush-save PATH.ignis]: a room cut from a block; a face move with undo / redo, a face material and fit, a body
  bool brush_scene = false;  // --brush-scene: only the brush demo's scene (the block, the room and the door; the Brush tool on), for scripted --drag / --click runs
  std::string brush_mode;    // --brush-mode faces|vertices|edges|clip: the Brush tool's mode at start
  std::vector<std::pair<std::string, std::array<float, 3>>> drops;   // --drop FILE[@X,Y]: handed to the UI at frame 3 as if dropped on the window ([2] = 1 when a point was given)
  std::string package_demo;   // --package-demo OUT_DIR: File > Package Project into OUT_DIR at frame 3 (in the background); the result is printed at the end
  float reimport_demo = 0.f;   // --reimport-demo SCALE: the first import's settings get this scale through the Import settings window (Apply) at frame 5
  float watch_demo = 0.f;      // --watch-demo SCALE: the sidecar is written behind the editor's back at frame 5; the watcher must notice (needs --frames 90 or so)
  bool pvs = false, show_portals = false;   // View > BSP visibility: cull the viewport with the PVS / draw the portals; the summary prints a pvs: line
  std::string brush_save;    // landing on the room's floor while simulating, and (with --brush-save) the brushes surviving a save and reopen
  std::string terrain_save;  // --terrain-save PATH.ignis: after the strokes, save the project, open it again and check the heights survived
  std::string ui_file, ui_select;
  std::string settings;   // --settings FILE: editor preferences file (default: the per-user one; headless runs use none unless given)
  bool preferences = false;  // --preferences: open the Preferences window
  std::string project_name;  // the .ignisproject's name (title bar)
  std::string project_root;  // the .ignisproject's folder (Project Settings live in its config/settings.json); --project-root DIR for scripted runs
  std::string project_settings;   // --project-settings CATEGORY: open the Project Settings window on that page; prints a report at the end
  std::string ps_search;          // --settings-search TEXT: what the window's search box holds
  std::vector<std::string> ps_set;
  std::string exe_dir;            // the editor's folder: the engine's plugins are in <it>/plugins
  std::string plugin_dir;         // --plugin-dir DIR: the engine's plugin folder instead
  std::vector<std::pair<std::string, bool>> plugin_switch;   // --enable-plugin ID / --disable-plugin ID (repeatable): as if ticked in Edit > Plugins
  bool plugins = false;           // --plugins: open the Plugins window; prints a report at the end
  struct Hold { std::string key; int from = 0, to = 0; };
  std::vector<Hold> holds;        // --hold KEY@F0-F1 (repeatable): headless key state for the input actions; prints the actions that went down / up   // --set-project-setting SECTION.KEY=VALUE (repeatable): edits before the first frame, as the window would
  std::string workspace;     // --workspace ID: start in that workspace
  bool has_cam = false, has_look = false;   // --cam X,Y,Z / --look X,Y,Z: the viewport camera (after the scene is loaded)
  float cam[3] = {}, look[3] = {};
  bool workspace_tour = false;  // --workspace-tour: visit every workspace (3 frames each) and check its panels are docked
  std::string hide, lock;    // --hide NAME / --lock NAME: outliner eye / lock on that entity at frame 3 (prints the draw counts before and after)
  std::string assets_dir;    // --assets-dir DIR: the folder the Assets panel opens on
  std::string thumb_dir;     // --thumb-dir DIR: the thumbnail cache folder ("none": memory only); prints what the content browser made
  bool thumb_report = false;
  std::string tool;          // --tool ID: the viewport tool to start with (select, move, ..., eyedropper); prints the tool's last result
  int place_kind = 1;        // --place-kind K: what the Place tool puts down (0 empty .. 7 spot light, -1 the selected prefab)
  bool view_tools = false;     // --view-tools: store / recall a camera bookmark and align the selection to the view and back, then print what happened
  int script_graph_demo = -1;     // --script-graph-demo good|broken: builds a visual script in the Script Graph editor, saves it and gives the selection a ScriptGraph (1 = broken)
  int material_graph_demo = -1;   // --material-graph-demo good|broken: builds a graph through the Material Graph editor and assigns it to the selection's material (1 = broken)
  std::string material_edit;  // --material-edit INDEX,R,G,B,ROUGHNESS (INDEX -1 = the last material): edit it through the document before the first frame
  float ui_zoom = 1.f;
  float vfx_scroll = -1.f;
  int vfx_emitter = 0;
  bool vfx_open_all = false;
  bool copy_paste = false;
  std::string gi_demo;     // --gi-demo FILE.gltf: the model, a lamp and a GI volume around it, the Lighting workspace with the probe view on
  bool sky_demo = false;   // --sky-demo: a Sky in the Lighting workspace, the weather changed to a storm while the time-lapse runs
  bool prefab_demo = false, physics_demo = false, nav_demo = false, ai_demo = false, net_demo = false, lockstep_demo = false;
  std::string animate;  // CLIP,TIME[,SEL:TARGET:W]: previews a clip at TIME (and sets a morph weight) before the shot
  int simulate = 0;
  std::string script;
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
    if (!std::strcmp(argv[i], "--api")) { const char* v = next(); if (!v) return false; o->api = v; }
    else if (!std::strcmp(argv[i], "--project")) { const char* v = next(); if (!v) return false; o->project = v; }
    else if (!std::strcmp(argv[i], "--headless-ui")) { const char* v = next(); if (!v) return false; o->headless_png = v; }
    else if (!std::strcmp(argv[i], "--import")) { const char* v = next(); if (!v) return false; o->import_gltf = v; }
    else if (!std::strcmp(argv[i], "--select")) { const char* v = next(); if (!v) return false; o->select_name = v; }
    else if (!std::strcmp(argv[i], "--filter")) { const char* v = next(); if (!v) return false; o->filter = v; }
    else if (!std::strcmp(argv[i], "--view")) { const char* v = next(); if (!v) return false; o->view = v; }
    else if (!std::strcmp(argv[i], "--copy-paste")) o->copy_paste = true;
    else if (!std::strcmp(argv[i], "--view-tools")) o->view_tools = true;
    else if (!std::strcmp(argv[i], "--script-graph-demo")) { const char* v = next(); if (!v) return false; o->script_graph_demo = !std::strcmp(v, "broken") ? 1 : 0; }
    else if (!std::strcmp(argv[i], "--material-graph-demo")) { const char* v = next(); if (!v) return false; o->material_graph_demo = !std::strcmp(v, "broken") ? 1 : 0; }
    else if (!std::strcmp(argv[i], "--material-edit")) { const char* v = next(); if (!v) return false; o->material_edit = v; }
    else if (!std::strcmp(argv[i], "--focus")) { const char* v = next(); if (!v) return false; o->focus = v; }
    else if (!std::strcmp(argv[i], "--audio-demo")) o->audio_demo = true;
    else if (!std::strcmp(argv[i], "--vfx-demo")) o->vfx_demo = true;
    else if (!std::strcmp(argv[i], "--terrain-demo")) o->terrain_demo = true;
    else if (!std::strcmp(argv[i], "--brush-demo")) o->brush_demo = true;
    else if (!std::strcmp(argv[i], "--brush-scene")) o->brush_scene = true;
    else if (!std::strcmp(argv[i], "--brush-mode") && i + 1 < argc) o->brush_mode = argv[++i];
    else if (!std::strcmp(argv[i], "--pvs")) o->pvs = true;
    else if (!std::strcmp(argv[i], "--drop")) {
      const char* v = next();
      if (!v) return false;
      std::string s = v;
      std::array<float, 3> at{0.f, 0.f, 0.f};
      if (const size_t k = s.rfind('@'); k != std::string::npos && std::sscanf(s.c_str() + k + 1, "%f,%f", &at[0], &at[1]) == 2) {
        at[2] = 1.f;
        s.resize(k);
      }
      o->drops.push_back({s, at});
    }
    else if (!std::strcmp(argv[i], "--package-demo")) { const char* v = next(); if (!v) return false; o->package_demo = v; }
    else if (!std::strcmp(argv[i], "--reimport-demo")) { const char* v = next(); if (!v) return false; o->reimport_demo = float(std::atof(v)); }
    else if (!std::strcmp(argv[i], "--watch-demo")) { const char* v = next(); if (!v) return false; o->watch_demo = float(std::atof(v)); }
    else if (!std::strcmp(argv[i], "--show-portals")) o->show_portals = true;
    else if (!std::strcmp(argv[i], "--brush-save") && i + 1 < argc) o->brush_save = argv[++i];
    else if (!std::strcmp(argv[i], "--voxel-demo")) o->voxel_demo = true;
    else if (!std::strcmp(argv[i], "--scatter-demo")) o->scatter_demo = true;
    else if (!std::strcmp(argv[i], "--scatter-save") && i + 1 < argc) o->scatter_save = argv[++i];
    else if (!std::strcmp(argv[i], "--voxel-save") && i + 1 < argc) o->voxel_save = argv[++i];
    else if (!std::strcmp(argv[i], "--terrain-save") && i + 1 < argc) o->terrain_save = argv[++i];
    else if (!std::strcmp(argv[i], "--ui")) { const char* v = next(); if (!v) return false; o->ui_file = v; }
    else if (!std::strcmp(argv[i], "--ui-select")) { const char* v = next(); if (!v) return false; o->ui_select = v; }
    else if (!std::strcmp(argv[i], "--ui-zoom")) { const char* v = next(); if (!v) return false; o->ui_zoom = float(std::atof(v)); }
    else if (!std::strcmp(argv[i], "--vfx-open-all")) o->vfx_open_all = true;
    else if (!std::strcmp(argv[i], "--vfx-emitter") && i + 1 < argc) o->vfx_emitter = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--vfx-scroll") && i + 1 < argc) o->vfx_scroll = float(std::atof(argv[++i]));
    else if (!std::strcmp(argv[i], "--no-audio")) o->no_audio = true;
    else if (!std::strcmp(argv[i], "--prefab-demo")) o->prefab_demo = true;
    else if (!std::strcmp(argv[i], "--physics-demo")) o->physics_demo = true;
    else if (!std::strcmp(argv[i], "--nav-demo")) o->nav_demo = true;
    else if (!std::strcmp(argv[i], "--sky-demo")) o->sky_demo = true;
    else if (!std::strcmp(argv[i], "--gi-demo") && i + 1 < argc) o->gi_demo = argv[++i];
    else if (!std::strcmp(argv[i], "--ai-demo")) o->ai_demo = true;
    else if (!std::strcmp(argv[i], "--net-demo")) o->net_demo = true;
    else if (!std::strcmp(argv[i], "--lockstep-demo")) o->lockstep_demo = true;
    else if (!std::strcmp(argv[i], "--animate") && i + 1 < argc) o->animate = argv[++i];
    else if (!std::strcmp(argv[i], "--script")) { const char* v = next(); if (!v) return false; o->script = v; }
    else if (!std::strcmp(argv[i], "--simulate")) { const char* v = next(); if (!v) return false; o->simulate = std::atoi(v); }
    else if (!std::strcmp(argv[i], "--settings")) { const char* v = next(); if (!v) return false; o->settings = v; }
    else if (!std::strcmp(argv[i], "--preferences")) o->preferences = true;
    else if (!std::strcmp(argv[i], "--project-root")) { const char* v = next(); if (!v) return false; o->project_root = v; }
    else if (!std::strcmp(argv[i], "--project-settings")) { const char* v = next(); if (!v) return false; o->project_settings = v; }
    else if (!std::strcmp(argv[i], "--settings-search")) { const char* v = next(); if (!v) return false; o->ps_search = v; }
    else if (!std::strcmp(argv[i], "--hold")) {
      const char* v = next();
      if (!v) return false;
      const char* at = std::strchr(v, '@');
      Options::Hold h;
      if (!at || std::sscanf(at + 1, "%d-%d", &h.from, &h.to) != 2) return false;
      h.key.assign(v, at);
      o->holds.push_back(h);
    }
    else if (!std::strcmp(argv[i], "--set-project-setting")) { const char* v = next(); if (!v) return false; o->ps_set.push_back(v); }
    else if (!std::strcmp(argv[i], "--plugin-dir")) { const char* v = next(); if (!v) return false; o->plugin_dir = v; }
    else if (!std::strcmp(argv[i], "--enable-plugin")) { const char* v = next(); if (!v) return false; o->plugin_switch.emplace_back(v, true); }
    else if (!std::strcmp(argv[i], "--disable-plugin")) { const char* v = next(); if (!v) return false; o->plugin_switch.emplace_back(v, false); }
    else if (!std::strcmp(argv[i], "--plugins")) o->plugins = true;
    else if (!std::strcmp(argv[i], "--cam") || !std::strcmp(argv[i], "--look")) {
      const bool c = argv[i][2] == 'c';
      const char* v = next();
      float* d = c ? o->cam : o->look;
      if (!v || std::sscanf(v, "%f,%f,%f", &d[0], &d[1], &d[2]) != 3) return false;
      (c ? o->has_cam : o->has_look) = true;
    }
    else if (!std::strcmp(argv[i], "--workspace")) { const char* v = next(); if (!v) return false; o->workspace = v; }
    else if (!std::strcmp(argv[i], "--workspace-tour")) o->workspace_tour = true;
    else if (!std::strcmp(argv[i], "--assets-dir")) { const char* v = next(); if (!v) return false; o->assets_dir = v; }
    else if (!std::strcmp(argv[i], "--hide")) { const char* v = next(); if (!v) return false; o->hide = v; }
    else if (!std::strcmp(argv[i], "--lock")) { const char* v = next(); if (!v) return false; o->lock = v; }
    else if (!std::strcmp(argv[i], "--thumb-dir")) { const char* v = next(); if (!v) return false; o->thumb_dir = v; o->thumb_report = true; }
    else if (!std::strcmp(argv[i], "--tool")) { const char* v = next(); if (!v) return false; o->tool = v; }
    else if (!std::strcmp(argv[i], "--place-kind")) { const char* v = next(); if (!v) return false; o->place_kind = std::atoi(v); }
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

// A host owns the graphics backend, the scene renderer and the ImGui renderer backend. EditorUi and the frame loop are
// shared; hosts differ only in how they create devices, draw ImGui and show the viewport texture.
//   init(window, opt, err)     backend + scene renderer
//   init_imgui()               after the ImGui context exists
//   begin_frame()              acquire the backbuffer (false: skip this frame)
//   viewport_texture()         ImTextureID the UI shows the rendered scene with (valid for this frame)
//   render(ui, doc, readback)  build + execute the frame graph (scene into a texture, then ImGui into the backbuffer)

#ifdef IGNIS_WITH_VULKAN_BACKEND
void check_vk(VkResult r) {
  if (r != VK_SUCCESS) std::fprintf(stderr, "imgui vulkan error %d\n", int(r));
}

struct VulkanHost {
  static constexpr WindowApi kApi = WindowApi::Vulkan;
  std::unique_ptr<VulkanBackend> be;
  std::unique_ptr<VkSceneRenderer> renderer;
  std::unique_ptr<VkUiRenderer> uir;   // UI designer preview (made on first use)
  std::unique_ptr<VkSceneRenderer> thumb_r;   // content browser thumbnails (made on first use)
  HostBuffer thumb_buf{};
  uint64_t thumb_id = 0;
  VkDescriptorSetLayout vp_layout = VK_NULL_HANDLE;
  VkDescriptorSet vp_set = VK_NULL_HANDLE;
  bool imgui_ready = false;

  ShaderLibrary::Refresh reload_shaders() { return refresh_and_reload(be->shaders(), false, renderer.get(), uir.get(), thumb_r.get()); }
  bool init(Window* window, const Options& opt, std::string* err) {
    VulkanBackendDesc bd;
    bd.app_name = "Ignis Editor";
    bd.validation = opt.validation;
    bd.width = opt.width;
    bd.height = opt.height;
    if (window) {
      bd.instance_extensions = window->vulkan_instance_extensions();
      bd.create_surface = [window](VkInstance i) { return reinterpret_cast<VkSurfaceKHR>(window->create_vulkan_surface(i)); };
      bd.drawable_size = [window](uint32_t& pw, uint32_t& ph) { window->pixel_size(pw, ph); };
    }
    be = VulkanBackend::create(bd, err);
    if (!be) return false;
    try {
      renderer = std::make_unique<VkSceneRenderer>(*be);
    } catch (const std::exception& e) {
      *err = e.what();
      return false;
    }
    // viewport texture descriptor layout (one sampled image, compatible with ImGui's texture set)
    VkDescriptorSetLayoutBinding b{};
    b.binding = 0;
    b.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    b.descriptorCount = 1;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    ci.bindingCount = 1;
    ci.pBindings = &b;
    vkCreateDescriptorSetLayout(be->device(), &ci, nullptr, &vp_layout);
    VkDescriptorSetLayout l = vp_layout;
    be->defer_destroy([l](VkDevice d) { vkDestroyDescriptorSetLayout(d, l, nullptr); });
    return true;
  }
  const char* name() const { return "vulkan"; }
  std::string device_name() const { return be->device_name(); }
  uint32_t width() const { return be->width(); }
  uint32_t height() const { return be->height(); }
  bool srgb_backbuffer() const {
    const VkFormat f = be->backbuffer_format_hint();
    return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB;
  }
  bool init_imgui(Window* window) {
    if (window) ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(window->sdl_window()));
    const VkFormat bb_format = be->backbuffer_format_hint();
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = be->context().instance;
    ii.PhysicalDevice = be->context().phys;
    ii.Device = be->device();
    ii.QueueFamily = be->context().family;
    ii.Queue = be->context().queue;
    ii.DescriptorPoolSize = 512;   // one set per texture: the font atlas and the content browser thumbnails
    ii.MinImageCount = 2;
    ii.ImageCount = 3;
    ii.PipelineCache = be->pipeline_cache();
    ii.UseDynamicRendering = true;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    ii.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &bb_format_store;
    bb_format_store = bb_format;
    ii.CheckVkResultFn = check_vk;
    imgui_ready = ImGui_ImplVulkan_Init(&ii);
    return imgui_ready;
  }
  VkFormat bb_format_store = VK_FORMAT_UNDEFINED;
  void sync_assets(const SceneAssets* a) {
    be->wait_idle();
    renderer->set_assets(a);
    renderer->sync();
  }
  void sync_light() { renderer->sync(); }  // assets were appended / re-uploaded in place (terrain): no full reset
  uint32_t gpu_morph_targets() const { return renderer->gpu_morph_targets(); }
  bool begin_frame() { return be->acquire(); }
  void imgui_new_frame() { ImGui_ImplVulkan_NewFrame(); }
  ImTextureID viewport_texture() {
    vp_set = be->alloc_frame_set(vp_layout);
    return reinterpret_cast<ImTextureID>(vp_set);
  }
  SceneRenderStats render(EditorUi& ui, Document& doc, bool readback) {
    SceneRenderStats stats;
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    ResourceHandle vp;
    const bool draw_vp = ui.viewport_visible();
    if (draw_vp) {
      const uint32_t vw = ui.viewport_width(), vh = ui.viewport_height();
      vp = g.create_image("viewport", {vw, vh, Format::RGBA8_SRGB});
      if (const ui::UiFrame* uf = ui.designer_frame()) {   // UI designer: the preview replaces the scene
        if (!uir) uir = std::make_unique<VkUiRenderer>(*be);
        const float clear[4] = {0.07f, 0.08f, 0.11f, 1.f};
        uir->add_pass(g, vp, *uf, *ui.designer_atlas(), clear);
      } else {
      SceneRenderOptions ro;
      ro.clear_color[0] = 0.045f; ro.clear_color[1] = 0.05f; ro.clear_color[2] = 0.06f;
      ro.env = doc.environment;
      ro.shadows = ui.shadows_enabled();
      ro.wind = ui.wind_frame();
      ui.sky().apply(&ro);
      if (ui.project_settings().rendering.gi) {   // after the sky: the probes see its light
        ui.gi().set_quality(GiQuality(std::min(ui.project_settings().rendering.gi_quality, 3u)));
        const ViewSpec gv = ui.view();
        ui.gi().update(doc.world, doc.assets, ro, nullptr, gv.position);
        ui.gi().apply(&ro);
      }
      {
        const auto& rs = ui.render_settings();
        ro.shadow_softness = rs.shadow_softness;
        ro.ssao = rs.ssao;
        ro.ssao_radius = rs.ssao_radius;
        ro.ssao_strength = rs.ssao_strength;
        ro.bloom = rs.bloom;
        ro.bloom_threshold = rs.bloom_threshold;
        ro.bloom_intensity = rs.bloom_intensity;
        ro.taa = rs.taa;
        ro.taa_blend = rs.taa_blend;
        ro.exposure = rs.exposure; ro.contrast = rs.contrast; ro.saturation = rs.saturation; ro.vignette = rs.vignette;
        ro.dof = rs.dof; ro.dof_focus = rs.dof_focus; ro.dof_range = rs.dof_range; ro.dof_blur = rs.dof_blur;
      }
      {  // Project Settings > Effects: switches over whatever the scene and the viewport ask for
        const ProjectSettings::Rendering& ps = ui.project_settings().rendering;
        ro.shadows &= ps.shadows; ro.ssao &= ps.ssao; ro.bloom &= ps.bloom; ro.taa &= ps.taa; ro.dof &= ps.dof; ro.auto_exposure &= ps.auto_exposure;
      }
      ro.particles = ui.particle_frame();
      ro.time = g_graph_time;   // material graphs' Time node
      ro.occlusion = ui.occlusion_culler();
      stats = renderer->add_passes(g, doc.world, ui.view(), vp, vw, vh, ro);
      }
    }
    // one content browser thumbnail per frame, with its own renderer and assets; copied into a host buffer
    EditorUi::ThumbJob* tj = ui.thumbnail_job();
    if (tj) {
      constexpr uint32_t S = EditorUi::kThumbSize;
      if (!thumb_r) {
        thumb_r = std::make_unique<VkSceneRenderer>(*be);
        thumb_buf = be->create_host_buffer(VkDeviceSize(S) * S * 4);
      }
      if (tj->id != thumb_id) {
        be->wait_idle();
        thumb_r->set_assets(&tj->doc->assets);
        thumb_r->sync();
        thumb_id = tj->id;
      }
      ResourceHandle ti = g.create_image("thumbnail", {S, S, Format::RGBA8_SRGB});
      SceneRenderOptions ro;
      ro.clear_color[0] = 0.018f; ro.clear_color[1] = 0.02f; ro.clear_color[2] = 0.026f;
      ro.env = tj->env;
      thumb_r->add_passes(g, tj->doc->world, tj->view, ti, S, S, ro);
      const VkBuffer dst = thumb_buf.buffer;
      g.add_pass("thumbnail_copy", QueueType::Graphics,
                 [=](PassBuilder& b) {
                   b.read(ti, Usage::TransferSrc);
                   b.side_effect();
                 },
                 [=](PassContext& c) {
                   auto& vkb = static_cast<VulkanBackend&>(c.backend);
                   VkBufferImageCopy r{};
                   r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                   r.imageExtent = {S, S, 1};
                   vkCmdCopyImageToBuffer(vkb.cmd(), vkb.image(ti).image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, 1, &r);
                 });
    }
    ImDrawData* dd = ImGui::GetDrawData();
    VkDescriptorSet set = vp_set;
    g.add_pass("imgui", QueueType::Graphics,
               [=](PassBuilder& b) {
                 if (draw_vp) b.read(vp, Usage::ShaderRead);
                 b.write(bb, Usage::ColorTarget);
               },
               [=](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 if (draw_vp) {
                   VkDescriptorImageInfo ii{VK_NULL_HANDLE, vkb.image(vp).view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                   VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                   w.dstSet = set;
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
               });
    be->bind_backbuffer(bb);
    if (readback) be->request_readback();
    CompiledGraph plan = g.compile();
    g.execute(plan, *be);
    if (tj) {   // rare (once per asset, then cached): wait for it
      be->wait_idle();
      ui.thumbnail_rendered(static_cast<const uint8_t*>(thumb_buf.ptr), EditorUi::kThumbSize, EditorUi::kThumbSize, size_t(EditorUi::kThumbSize) * 4);
    }
    return stats;
  }
  bool read_back(std::vector<uint8_t>& px, uint32_t& w, uint32_t& h) { return be->read_back(px, w, h); }
  uint32_t validation_messages() { return be->validation_messages(); }
  void shutdown(Window* window) {
    be->wait_idle();
    uir.reset();
    thumb_r.reset();
    renderer.reset();
    if (imgui_ready) ImGui_ImplVulkan_Shutdown();
    if (window) ImGui_ImplSDL3_Shutdown();
  }
};
#endif

#ifdef IGNIS_WITH_D3D12_BACKEND
struct D3D12Host {
  static constexpr WindowApi kApi = WindowApi::None;
  static constexpr uint32_t kHeapSize = 512, kViewportSlots = 4;  // ImGui's slots also hold the content browser thumbnails  // slots [0, 4) rotate for the viewport texture, the rest are ImGui's
  std::unique_ptr<D3D12Backend> be;
  std::unique_ptr<D3D12SceneRenderer> renderer;
  std::unique_ptr<D3D12UiRenderer> uir;   // UI designer preview (made on first use)
  std::unique_ptr<D3D12SceneRenderer> thumb_r;   // content browser thumbnails (made on first use)
  D3D12HostBuffer thumb_buf{};
  uint64_t thumb_id = 0;
  ComPtr<ID3D12DescriptorHeap> heap;
  uint32_t inc = 0, frame_counter = 0, cur_slot = 0;
  std::vector<uint32_t> free_slots;
  bool imgui_ready = false;

  ~D3D12Host() { uir.reset(); thumb_r.reset(); renderer.reset(); }  // before the backend
  ShaderLibrary::Refresh reload_shaders() { return refresh_and_reload(be->shaders(), false, renderer.get(), uir.get(), thumb_r.get()); }
  bool init(Window* window, const Options& opt, std::string* err) {
    D3D12BackendDesc bd;
    bd.app_name = "Ignis Editor";
    bd.validation = opt.validation;
    bd.width = opt.width;
    bd.height = opt.height;
    if (window) {
      bd.hwnd = window->native_handle();
      if (!bd.hwnd) { *err = "window has no Win32 handle"; return false; }
      bd.drawable_size = [window](uint32_t& pw, uint32_t& ph) { window->pixel_size(pw, ph); };
    }
    be = D3D12Backend::create(bd, err);
    if (!be) return false;
    try {
      renderer = std::make_unique<D3D12SceneRenderer>(*be);
    } catch (const std::exception& e) {
      *err = e.what();
      return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kHeapSize;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(be->device()->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) { *err = "CreateDescriptorHeap failed"; return false; }
    inc = be->device()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (uint32_t i = kHeapSize; i-- > kViewportSlots;) free_slots.push_back(i);
    return true;
  }
  const char* name() const { return "d3d12"; }
  std::string device_name() const { return be->adapter_name(); }
  uint32_t width() const { return be->width(); }
  uint32_t height() const { return be->height(); }
  bool srgb_backbuffer() const { return true; }
  D3D12_CPU_DESCRIPTOR_HANDLE cpu_at(uint32_t i) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(i) * inc;
    return h;
  }
  D3D12_GPU_DESCRIPTOR_HANDLE gpu_at(uint32_t i) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64(i) * inc;
    return h;
  }
  bool init_imgui(Window* window) {
    if (window) ImGui_ImplSDL3_InitForD3D(static_cast<SDL_Window*>(window->sdl_window()));
    ImGui_ImplDX12_InitInfo ii;
    ii.Device = be->device();
    ii.CommandQueue = be->graphics_queue();
    ii.NumFramesInFlight = int(D3D12Backend::kFramesInFlight);
    ii.RTVFormat = D3D12Backend::kBackbufferFormat;
    ii.DSVFormat = DXGI_FORMAT_UNKNOWN;
    ii.UserData = this;
    ii.SrvDescriptorHeap = heap.Get();
    ii.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
      auto* h = static_cast<D3D12Host*>(info->UserData);
      if (h->free_slots.empty()) { std::fprintf(stderr, "imgui: out of descriptors\n"); *cpu = {}; *gpu = {}; return; }
      const uint32_t i = h->free_slots.back();
      h->free_slots.pop_back();
      *cpu = h->cpu_at(i);
      *gpu = h->gpu_at(i);
    };
    ii.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
      auto* h = static_cast<D3D12Host*>(info->UserData);
      h->free_slots.push_back(uint32_t((cpu.ptr - h->cpu_at(0).ptr) / h->inc));
    };
    imgui_ready = ImGui_ImplDX12_Init(&ii);
    return imgui_ready;
  }
  void sync_assets(const SceneAssets* a) {
    be->wait_idle();
    renderer->set_assets(a);
    renderer->sync();
  }
  void sync_light() { renderer->sync(); }  // assets were appended / re-uploaded in place (terrain): no full reset
  uint32_t gpu_morph_targets() const { return renderer->gpu_morph_targets(); }
  bool begin_frame() { return be->acquire(); }
  void imgui_new_frame() { ImGui_ImplDX12_NewFrame(); }
  ImTextureID viewport_texture() {
    cur_slot = frame_counter++ % kViewportSlots;
    return ImTextureID(gpu_at(cur_slot).ptr);
  }
  SceneRenderStats render(EditorUi& ui, Document& doc, bool readback) {
    SceneRenderStats stats;
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    ResourceHandle vp;
    const bool draw_vp = ui.viewport_visible();
    if (draw_vp) {
      const uint32_t vw = ui.viewport_width(), vh = ui.viewport_height();
      vp = g.create_image("viewport", {vw, vh, Format::RGBA8_SRGB});
      if (const ui::UiFrame* uf = ui.designer_frame()) {   // UI designer: the preview replaces the scene
        if (!uir) uir = std::make_unique<D3D12UiRenderer>(*be);
        const float clear[4] = {0.07f, 0.08f, 0.11f, 1.f};
        uir->add_pass(g, vp, *uf, *ui.designer_atlas(), clear);
      } else {
      SceneRenderOptions ro;
      ro.clear_color[0] = 0.045f; ro.clear_color[1] = 0.05f; ro.clear_color[2] = 0.06f;
      ro.env = doc.environment;
      ro.shadows = ui.shadows_enabled();
      ro.wind = ui.wind_frame();
      ui.sky().apply(&ro);
      if (ui.project_settings().rendering.gi) {   // after the sky: the probes see its light
        ui.gi().set_quality(GiQuality(std::min(ui.project_settings().rendering.gi_quality, 3u)));
        const ViewSpec gv = ui.view();
        ui.gi().update(doc.world, doc.assets, ro, nullptr, gv.position);
        ui.gi().apply(&ro);
      }
      {
        const auto& rs = ui.render_settings();
        ro.shadow_softness = rs.shadow_softness;
        ro.ssao = rs.ssao;
        ro.ssao_radius = rs.ssao_radius;
        ro.ssao_strength = rs.ssao_strength;
        ro.bloom = rs.bloom;
        ro.bloom_threshold = rs.bloom_threshold;
        ro.bloom_intensity = rs.bloom_intensity;
        ro.taa = rs.taa;
        ro.taa_blend = rs.taa_blend;
        ro.exposure = rs.exposure; ro.contrast = rs.contrast; ro.saturation = rs.saturation; ro.vignette = rs.vignette;
        ro.dof = rs.dof; ro.dof_focus = rs.dof_focus; ro.dof_range = rs.dof_range; ro.dof_blur = rs.dof_blur;
      }
      {  // Project Settings > Effects: switches over whatever the scene and the viewport ask for
        const ProjectSettings::Rendering& ps = ui.project_settings().rendering;
        ro.shadows &= ps.shadows; ro.ssao &= ps.ssao; ro.bloom &= ps.bloom; ro.taa &= ps.taa; ro.dof &= ps.dof; ro.auto_exposure &= ps.auto_exposure;
      }
      ro.particles = ui.particle_frame();
      ro.time = g_graph_time;   // material graphs' Time node
      ro.occlusion = ui.occlusion_culler();
      stats = renderer->add_passes(g, doc.world, ui.view(), vp, vw, vh, ro);
      }
    }
    // one content browser thumbnail per frame, with its own renderer and assets; copied into a readback buffer (rows 256-byte aligned)
    EditorUi::ThumbJob* tj = ui.thumbnail_job();
    constexpr uint32_t kThumbPitch = (EditorUi::kThumbSize * 4 + 255u) & ~255u;
    if (tj) {
      constexpr uint32_t S = EditorUi::kThumbSize;
      if (!thumb_r) {
        thumb_r = std::make_unique<D3D12SceneRenderer>(*be);
        thumb_buf = be->create_host_buffer(uint64_t(kThumbPitch) * S);
      }
      if (tj->id != thumb_id) {
        be->wait_idle();
        thumb_r->set_assets(&tj->doc->assets);
        thumb_r->sync();
        thumb_id = tj->id;
      }
      ResourceHandle ti = g.create_image("thumbnail", {S, S, Format::RGBA8_SRGB});
      SceneRenderOptions ro;
      ro.clear_color[0] = 0.018f; ro.clear_color[1] = 0.02f; ro.clear_color[2] = 0.026f;
      ro.env = tj->env;
      thumb_r->add_passes(g, tj->doc->world, tj->view, ti, S, S, ro);
      ID3D12Resource* dst = thumb_buf.resource;
      g.add_pass("thumbnail_copy", QueueType::Graphics,
                 [=](PassBuilder& b) {
                   b.read(ti, Usage::TransferSrc);
                   b.side_effect();
                 },
                 [=](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   D3D12_TEXTURE_COPY_LOCATION src{};
                   src.pResource = d.image(ti).resource;
                   src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                   src.SubresourceIndex = 0;
                   D3D12_TEXTURE_COPY_LOCATION dl{};
                   dl.pResource = dst;
                   dl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                   dl.PlacedFootprint.Offset = 0;
                   dl.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, S, S, 1, kThumbPitch};
                   d.cmd()->CopyTextureRegion(&dl, 0, 0, 0, &src, nullptr);
                 });
    }
    ImDrawData* dd = ImGui::GetDrawData();
    const D3D12_CPU_DESCRIPTOR_HANDLE slot_cpu = cpu_at(cur_slot);
    ID3D12DescriptorHeap* heap_ptr = heap.Get();
    g.add_pass("imgui", QueueType::Graphics,
               [=](PassBuilder& b) {
                 if (draw_vp) b.read(vp, Usage::ShaderRead);
                 b.write(bb, Usage::ColorTarget);
               },
               [=](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 if (draw_vp) {
                   D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
                   sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
                   sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                   sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                   sv.Texture2D.MipLevels = 1;
                   d.device()->CreateShaderResourceView(d.image(vp).resource, &sv, slot_cpu);
                 }
                 D3D12ImageRef tgt = d.image(bb);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 cl->OMSetRenderTargets(1, &tgt.rtv, FALSE, nullptr);
                 const float clear[4] = {0.01f, 0.01f, 0.012f, 1.f};
                 cl->ClearRenderTargetView(tgt.rtv, clear, 0, nullptr);
                 D3D12_VIEWPORT v{0, 0, float(tgt.width), float(tgt.height), 0, 1};
                 D3D12_RECT sc{0, 0, LONG(tgt.width), LONG(tgt.height)};
                 cl->RSSetViewports(1, &v);
                 cl->RSSetScissorRects(1, &sc);
                 cl->SetDescriptorHeaps(1, &heap_ptr);
                 ImGui_ImplDX12_RenderDrawData(dd, cl);
               });
    be->bind_backbuffer(bb);
    if (readback) be->request_readback();
    CompiledGraph plan = g.compile();
    g.execute(plan, *be);
    if (tj) {   // rare (once per asset, then cached): wait for it
      be->wait_idle();
      ui.thumbnail_rendered(static_cast<const uint8_t*>(thumb_buf.ptr), EditorUi::kThumbSize, EditorUi::kThumbSize, kThumbPitch);
    }
    return stats;
  }
  bool read_back(std::vector<uint8_t>& px, uint32_t& w, uint32_t& h) { return be->read_back(px, w, h); }
  uint32_t validation_messages() { return be->validation_messages(); }
  void shutdown(Window* window) {
    be->wait_idle();
    uir.reset();
    thumb_r.reset();
    renderer.reset();
    if (imgui_ready) ImGui_ImplDX12_Shutdown();
    if (window) ImGui_ImplSDL3_Shutdown();
  }
};
#endif

template <class Host>
int run(const Options& opt) {
  const bool headless = !opt.headless_png.empty();
  std::string err;
  std::unique_ptr<Window> window;
  if (!headless) {
    window = Window::create("Ignis Editor", 1600, 900, &err, Host::kApi);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
    window->set_quit_on_escape(false);
    window->set_auto_look(false);
    window->set_intercept_close(true);
  }

  Host host;
  if (!host.init(window.get(), opt, &err)) {
    std::fprintf(stderr, "%s: %s\n", host.name(), err.c_str());
    return headless ? 77 : 1;  // 77 = skipped by ctest (no usable device)
  }
  std::printf("%s: %s\n", host.name(), host.device_name().c_str());

  Document doc;
  uint64_t synced_revision = 0;

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  float dpi = 1.f;
  std::vector<std::pair<std::string, std::array<float, 2>>> os_drops;   // files dropped on the window, for the UI
  if (window) {
    dpi = SDL_GetWindowDisplayScale(static_cast<SDL_Window*>(window->sdl_window()));
    if (!(dpi > 0.f)) dpi = 1.f;
    // While the camera is flown (right button held) the mouse belongs to the viewport: SDL keeps moving its pointer position in
    // relative mode, so ImGui would see it slide over other panels and highlight or click them. It gets no motion or other
    // buttons until looking ends (the pointer is put back where it started).
    window->set_event_hook([w = window.get(), &os_drops](const void* p) {
      const auto* e = static_cast<const SDL_Event*>(p);
      if (e->type == SDL_EVENT_DROP_FILE && e->drop.data) {   // a file from the desktop: handled by the UI next frame, where it landed (window coordinates, as ImGui's)
        os_drops.push_back({e->drop.data, {e->drop.x, e->drop.y}});
        return;
      }
      if (w->looking()) {
        if (e->type == SDL_EVENT_MOUSE_MOTION) return;
        if ((e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP) && e->button.button != SDL_BUTTON_RIGHT) return;
      }
      ImGui_ImplSDL3_ProcessEvent(e);
    });
  }
  if (!host.init_imgui(window.get())) { std::fprintf(stderr, "imgui backend init failed\n"); return 1; }

  EditorUi ui(doc);
  ui.sky().set_async(!headless);   // the window: sky images on a worker thread; headless runs stay deterministic
  ui.setup_style(host.srgb_backbuffer(), dpi);
  {
    const std::string sp = !opt.settings.empty() ? opt.settings : (headless ? std::string() : default_settings_path());
    if (!sp.empty()) ui.load_settings(sp);
  }
  if (opt.preferences) ui.open_preferences();
  if (!opt.assets_dir.empty()) ui.set_assets_dir(opt.assets_dir);
  ui.set_place_kind(opt.place_kind);
  if (opt.thumb_report) ui.set_thumbnail_dir(opt.thumb_dir == "none" ? std::string() : opt.thumb_dir);
  if (!opt.tool.empty() && !ui.set_tool(opt.tool)) { std::fprintf(stderr, "unknown --tool %s\n", opt.tool.c_str()); return 1; }
  if (!opt.workspace.empty()) {
    if (!find_workspace(opt.workspace)) { std::fprintf(stderr, "unknown workspace %s\n", opt.workspace.c_str()); return 1; }
    ui.set_workspace(opt.workspace);
  }
  int tour_ok = 0;
  uint32_t draws_before_hide = 0;
  auto uid_named = [&doc](const std::string& n) -> uint64_t {
    for (uint64_t u : doc.all_uids()) if (doc.name_of(u) == n) return u;
    return 0;
  };
  std::string tour_bad;
  ui.set_backend_name(std::string(host.name()) + ": " + host.device_name());
  std::unique_ptr<AudioDevice> audio_device;  // pulls from the editor's audio engine on its own thread (declared after `ui`'s engine's owner: closed first)
  if (!headless && !opt.no_audio) {
    std::string aerr;
    audio_device = AudioDevice::open(ui.audio().engine(), &aerr);
    if (audio_device) {
      const auto& di = audio_device->info();
      ui.log("audio: " + di.driver + " / " + di.device + ", " + std::to_string(di.device_rate) + " Hz x " + std::to_string(di.device_channels) + ", buffer " + std::to_string(di.buffer_frames) + " frames");
    } else {
      ui.log("audio: no output device (" + aerr + "); sounds will not be heard");
    }
  }
  if (!opt.project_root.empty()) ui.set_project_root(opt.project_root);
  if (!opt.project_name.empty()) ui.set_project_name(opt.project_name);
  if (!opt.project.empty()) {
    if (!ui.open_project(opt.project)) std::fprintf(stderr, "cannot open %s\n", opt.project.c_str());
  } else {
    ui.new_project();
  }
  if (!opt.import_gltf.empty()) ui.import_gltf(opt.import_gltf);
  if (!opt.select_name.empty()) {  // NAME or NAME1,NAME2,... (the last one is the primary)
    std::vector<uint64_t> picked;
    size_t pos = 0;
    while (pos <= opt.select_name.size()) {
      size_t end = opt.select_name.find(',', pos);
      if (end == std::string::npos) end = opt.select_name.size();
      const std::string want = opt.select_name.substr(pos, end - pos);
      for (uint64_t u : doc.all_uids())
        if (doc.name_of(u) == want) { picked.push_back(u); break; }
      pos = end + 1;
    }
    doc.select_only(picked);
  }
  if (!opt.material_edit.empty()) {
    int mi = 0; float r = 1, g = 1, b = 1, rough = 0.5f;
    if (std::sscanf(opt.material_edit.c_str(), "%d,%f,%f,%f,%f", &mi, &r, &g, &b, &rough) != 5) { std::fprintf(stderr, "--material-edit INDEX,R,G,B,ROUGHNESS\n"); return 1; }
    const uint32_t idx = mi < 0 ? uint32_t(doc.assets.materials.size() - 1) : uint32_t(mi);
    if (idx >= doc.assets.materials.size()) { std::fprintf(stderr, "--material-edit: no material %u\n", idx); return 1; }
    MaterialLook look = look_of(doc.assets.materials[idx]);
    look.base_color[0] = r; look.base_color[1] = g; look.base_color[2] = b; look.roughness = rough;
    doc.set_material_look(idx, look);
    std::printf("material-edit: material %u base=(%.2f,%.2f,%.2f) roughness=%.2f overrides=%zu dirty=%d\n", idx, r, g, b, rough, doc.material_overrides(), doc.dirty() ? 1 : 0);
    ui.focus_panel("Materials");
  }
  if (opt.script_graph_demo >= 0) {
    std::printf("%s\n", ui.script_graph_demo(opt.script_graph_demo == 1).c_str());
    ui.set_workspace("scripting");
  }
  if (opt.material_graph_demo >= 0) {
    std::printf("%s\n", ui.material_graph_demo(~0u, opt.material_graph_demo == 1).c_str());
    ui.set_workspace("material_graph");
  }
  if (opt.view_tools) {
    FlyCamera& cam = ui.camera();
    cam.position[0] = 3.f; cam.position[1] = 4.f; cam.position[2] = 5.f; cam.yaw = 0.7f; cam.pitch = -0.2f;
    ui.save_bookmark();
    cam.position[0] = cam.position[1] = cam.position[2] = 0.f; cam.yaw = cam.pitch = 0.f;
    const bool recalled = ui.recall_bookmark(0) && std::fabs(cam.position[1] - 4.f) < 1e-5f && std::fabs(cam.yaw - 0.7f) < 1e-5f && std::fabs(cam.pitch + 0.2f) < 1e-5f;
    uint64_t cube = doc.create_mesh_entity("Probe", Document::kBuiltinCube, 0, nullptr);
    doc.update();
    doc.select_only({cube});
    const bool aligned = ui.align_selection_to_view();
    doc.update();
    cam.position[0] = cam.position[1] = cam.position[2] = 9.f; cam.yaw = cam.pitch = 0.f;
    const bool back = ui.align_view_to_selection() && std::fabs(cam.position[0] - 3.f) < 1e-4f && std::fabs(cam.position[2] - 5.f) < 1e-4f && std::fabs(cam.yaw - 0.7f) < 1e-4f && std::fabs(cam.pitch + 0.2f) < 1e-4f;
    std::printf("view-tools: bookmarks=%zu recalled=%d aligned=%d back=%d dirty=%d\n", doc.bookmarks.size(), recalled ? 1 : 0, aligned ? 1 : 0, back ? 1 : 0, doc.dirty() ? 1 : 0);
  }
  if (opt.prefab_demo) {  // a lamp prefab with three instances, one of them with overrides; the overridden light is selected
    Document& d = doc;
    const uint64_t lamp = d.create_entity("Lamp");
    Transform shade_t; shade_t.position[1] = 1.f; shade_t.scale[0] = shade_t.scale[1] = shade_t.scale[2] = 0.4f;
    d.create_mesh_entity("Shade", Document::kBuiltinSphere, lamp, &shade_t);
    Transform bulb_t; bulb_t.position[1] = 1.f;
    d.create_light_entity("Bulb", LightType::Point, lamp, &bulb_t);
    std::string err;
    const std::string path = (std::filesystem::temp_directory_path() / "ignis_prefab_demo.prefab").string();
    if (!d.make_prefab(lamp, path, &err)) std::fprintf(stderr, "prefab demo: %s\n", err.c_str());
    uint64_t made[3] = {lamp, 0, 0};
    for (int i = 1; i < 3; ++i) {
      Transform t; t.position[0] = 2.5f * float(i);
      made[i] = d.instantiate_prefab(path, 0, &t, &err);
    }
    uint64_t bulb = 0, shade = 0;
    const Hierarchy h = d.hierarchy();
    for (uint64_t k : h.kids(made[1])) {
      if (d.name_of(k) == "Bulb") bulb = k;
      if (d.name_of(k) == "Shade") shade = k;
    }
    if (bulb && shade) {
      Light l = *d.world.get<Light>(d.find(bulb));
      l.intensity = 120.f;
      d.set_component(bulb, d.core.light, &l);
      Transform t = *d.world.get<Transform>(d.find(shade));
      t.scale[0] = t.scale[1] = t.scale[2] = 0.8f;
      d.set_component(shade, d.core.transform, &t);
      d.select_only({bulb});
    }
    d.update();
  }
  if (opt.physics_demo) {  // a hinged door, a slider, a trigger and a pulley; the hinge joint is selected with its handles showing
    Document& d = doc;
    Transform t;
    t.position[0] = -4; t.position[1] = 2;
    const uint64_t post = d.create_mesh_entity("Post", Document::kBuiltinCube, 0, &t);
    t.position[0] = -3; t.scale[0] = 1.5f; t.scale[1] = 1.2f;
    const uint64_t door = d.create_mesh_entity("Door", Document::kBuiltinCube, 0, &t);
    add_body_preset(d, post, PhysicsPreset::StaticBox);
    add_body_preset(d, door, PhysicsPreset::DynamicBox);
    const uint64_t hinge = create_joint_preset(d, PhysicsPreset::HingeJoint, post, door);
    {
      Joint j = *d.world.get<Joint>(d.find(hinge));
      j.limit_min = -0.8f; j.limit_max = 1.2f;
      d.set_component(hinge, d.world.component<Joint>(), &j);
    }
    Transform t2; t2.position[0] = 1; t2.position[1] = 1;
    const uint64_t ball = d.create_mesh_entity("Ball", Document::kBuiltinSphere, 0, &t2);
    add_body_preset(d, ball, PhysicsPreset::DynamicSphere);
    Transform t3; t3.position[0] = 3.5f; t3.position[1] = 1;
    const uint64_t crate = d.create_mesh_entity("Crate", Document::kBuiltinCube, 0, &t3);
    add_body_preset(d, crate, PhysicsPreset::DynamicBox);
    create_joint_preset(d, PhysicsPreset::SliderJoint, 0, crate);
    create_joint_preset(d, PhysicsPreset::PulleyJoint, ball, crate);
    Transform t4; t4.position[2] = 3; t4.position[1] = 0.5f; t4.scale[0] = 3; t4.scale[2] = 1.5f;
    const uint64_t zone = d.create_entity("Zone", 0, &t4);
    add_body_preset(d, zone, PhysicsPreset::TriggerBox);
    d.update();
    d.select_only({post, door, ball, crate, zone});
    ui.frame_selection();
    d.select_only({hinge});
    ui.show_physics(true, true);
  }
  if (opt.nav_demo) {  // ground, two walls, a mud patch, an obstacle and a jump link; the mesh is baked and shown with a test path between two markers
    Document& d = doc;
    auto block = [&](const char* name, float x, float y, float z, float sx, float sy, float sz) {
      Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z; t.scale[0] = sx; t.scale[1] = sy; t.scale[2] = sz;
      const uint64_t u = d.create_mesh_entity(name, Document::kBuiltinCube, 0, &t);
      add_body_preset(d, u, PhysicsPreset::StaticBox);
      return u;
    };
    block("Ground", 0, -0.5f, 0, 40, 1, 40);
    block("Wall A", -4, 1.5f, -4, 1, 3, 24);
    block("Wall B", 6, 1.5f, 4, 1, 3, 24);
    Transform vt; vt.position[1] = 8;
    const uint64_t vol = d.create_entity("NavMesh", 0, &vt);
    nav::NavMeshVolume nv; nv.size[0] = 44; nv.size[1] = 20; nv.size[2] = 44;
    d.add_component(vol, d.nav.mesh);
    d.set_component(vol, d.nav.mesh, &nv);
    Transform ot; ot.position[0] = 14; ot.position[1] = 1; ot.position[2] = 6;
    const uint64_t ob = d.create_entity("Barrel", 0, &ot);
    nav::NavObstacle no; no.shape = 1; no.size[0] = 1.5f; no.size[1] = 1;
    d.add_component(ob, d.nav.obstacle);
    d.set_component(ob, d.nav.obstacle, &no);
    Transform mt; mt.position[0] = -13; mt.position[1] = 0.5f; mt.position[2] = 10;
    const uint64_t mud = d.create_entity("Mud", 0, &mt);
    nav::NavArea na; na.size[0] = 4; na.size[1] = 1; na.size[2] = 4; na.area = 3;
    d.add_component(mud, d.nav.area);
    d.set_component(mud, d.nav.area, &na);
    Transform lt; lt.position[0] = -2; lt.position[2] = -14;
    const uint64_t link = d.create_entity("Jump", 0, &lt);
    nav::NavLink nl; nl.end[0] = 2; nl.end[2] = -14;
    d.add_component(link, d.nav.link);
    d.set_component(link, d.nav.link, &nl);
    Transform st; st.position[0] = -14; st.position[1] = 0.5f; st.position[2] = -12;
    const uint64_t start = d.create_mesh_entity("Start", Document::kBuiltinSphere, 0, &st);
    Transform gt; gt.position[0] = 14; gt.position[1] = 0.5f; gt.position[2] = 12;
    const uint64_t goal = d.create_mesh_entity("Goal", Document::kBuiltinSphere, 0, &gt);
    d.update();
    ui.bake_navmesh();
    ui.show_navmesh(true);
    ui.set_nav_test(start, goal);
    d.select_only({vol});
    ui.camera().position[0] = 0; ui.camera().position[1] = 38; ui.camera().position[2] = 30;
    const float look[3] = {0, 0, 0};
    ui.camera().look_at(look);
    ui.focus_panel("Navigation");
  }
  if (opt.net_demo) {  // a crate that falls onto the ground, replicated to two virtual clients over a lossy simulated network (add --simulate N to run it; the Network panel is open)
    Document& d = doc;
    Transform gt; gt.position[1] = -0.5f; gt.scale[0] = 20; gt.scale[1] = 1; gt.scale[2] = 20;
    const uint64_t ground = d.create_mesh_entity("Ground", Document::kBuiltinCube, 0, &gt);
    add_body_preset(d, ground, PhysicsPreset::StaticBox);
    Transform bt; bt.position[0] = 1; bt.position[1] = 4;
    const uint64_t crate = d.create_mesh_entity("Crate", Document::kBuiltinCube, 0, &bt);
    add_body_preset(d, crate, PhysicsPreset::DynamicBox);
    d.add_component(crate, d.net_identity);
    Transform bt2; bt2.position[0] = -2; bt2.position[1] = 7;
    const uint64_t crate2 = d.create_mesh_entity("Crate 2", Document::kBuiltinCube, 0, &bt2);
    add_body_preset(d, crate2, PhysicsPreset::DynamicBox);
    d.add_component(crate2, d.net_identity);
    d.update();
    d.select_only({crate});
    ui.set_multiplayer(true, 2);
    ui.camera().position[0] = 0; ui.camera().position[1] = 6; ui.camera().position[2] = 14;
    const float look[3] = {0, 1, 0};
    ui.camera().look_at(look);
    ui.focus_panel("Network");
  }
  if (opt.lockstep_demo) {  // three peers (this editor and two hidden ones) of a lockstep match over a lossy simulated network; give a script plugin with --script (add --simulate N to run it; the Lockstep panel is open)
    Document& d = doc;
    Transform gt; gt.position[1] = -0.5f; gt.scale[0] = 20; gt.scale[1] = 1; gt.scale[2] = 20;
    d.create_mesh_entity("Ground", Document::kBuiltinCube, 0, &gt);
    d.update();
    ui.set_lockstep(true, 3);
    ui.camera().position[0] = 0; ui.camera().position[1] = 8; ui.camera().position[2] = 14;
    const float look[3] = {0, 0, 0};
    ui.camera().look_at(look);
    ui.focus_panel("Lockstep");
  }
  if (opt.ai_demo) {  // a guard that patrols between two markers and chases the hero it sees; the guard is selected, the AI panel open (add --simulate N to watch it run)
    Document& d = doc;
    auto block = [&](const char* name, float x, float y, float z, float sx, float sy, float sz) {
      Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z; t.scale[0] = sx; t.scale[1] = sy; t.scale[2] = sz;
      const uint64_t u = d.create_mesh_entity(name, Document::kBuiltinCube, 0, &t);
      add_body_preset(d, u, PhysicsPreset::StaticBox);
      return u;
    };
    block("Ground", 0, -0.5f, 0, 40, 1, 40);
    block("Crate", 2, 0.75f, 5, 2, 1.5f, 2);
    Transform vt; vt.position[1] = 8;
    const uint64_t vol = d.create_entity("NavMesh", 0, &vt);
    nav::NavMeshVolume nv; nv.size[0] = 44; nv.size[1] = 20; nv.size[2] = 44;
    d.add_component(vol, d.nav.mesh);
    d.set_component(vol, d.nav.mesh, &nv);
    Transform w0; w0.position[0] = -12; w0.position[2] = -6;
    d.create_entity("wp_0", 0, &w0);
    Transform w1; w1.position[0] = 12; w1.position[2] = -6;
    d.create_entity("wp_1", 0, &w1);
    Transform gt; gt.position[0] = -12; gt.position[1] = 0.5f; gt.position[2] = -6; gt.scale[0] = gt.scale[1] = gt.scale[2] = 0.9f;
    gt.rotation[1] = -0.70710678f; gt.rotation[3] = 0.70710678f;   // faces +X
    const uint64_t guard = d.create_mesh_entity("Guard", Document::kBuiltinSphere, 0, &gt);
    d.add_component(guard, d.nav.agent);
    nav::NavAgent na; na.speed = 4.f;
    d.set_component(guard, d.nav.agent, &na);
    d.add_component(guard, d.ai.agent);
    ai::AIAgent aa; std::strcpy(aa.file, "ai/demo.ignisai"); std::strcpy(aa.tree, "guard");
    d.set_component(guard, d.ai.agent, &aa);
    d.add_component(guard, d.ai.perception);
    ai::AIPerception ap; ap.sight_range = 14; ap.sight_angle = 100; ap.memory = 3; ap.interval = 0.05f;
    d.set_component(guard, d.ai.perception, &ap);
    Transform ht; ht.position[0] = 6; ht.position[1] = 0.5f; ht.position[2] = -6; ht.scale[0] = ht.scale[1] = ht.scale[2] = 0.9f;
    const uint64_t hero = d.create_mesh_entity("Hero", Document::kBuiltinSphere, 0, &ht);
    d.add_component(hero, d.ai.target);
    d.select_only({guard});
    ai::Document ad;
    std::string aerr;
    ad.load_text(R"({"format":"ignis-ai","version":1,"trees":{"guard":{"root":{"type":"state_machine","state_key":"state","initial":"patrol","states":[
      {"name":"patrol","node":{"type":"sequence","children":[
         {"type":"action","name":"patrol_next","prefix":"wp_","key":"patrol_point"},
         {"type":"action","name":"move_to","key":"patrol_point","range":1},
         {"type":"wait","seconds":0.3}]},"transitions":[{"to":"chase","checks":["visible"]}]},
      {"name":"chase","node":{"type":"action","name":"move_to","key":"target","range":2.5},"transitions":[{"to":"search","checks":["!has_target"]}]},
      {"name":"search","node":{"type":"sequence","children":[{"type":"action","name":"move_to","key":"target_pos"},{"type":"wait","seconds":1}]},
       "transitions":[{"to":"chase","checks":["visible"]},{"to":"patrol","after":4}]}]}}}})", &aerr);
    ui.ai().set_document("ai/demo.ignisai", std::move(ad));
    d.update();
    ui.bake_navmesh();
    ui.camera().position[0] = 0; ui.camera().position[1] = 30; ui.camera().position[2] = 18;
    const float look[3] = {0, 0, -2};
    ui.camera().look_at(look);
    ui.focus_panel("AI");
  }
  if (!opt.animate.empty()) {  // CLIP,TIME[,TARGET:W]
    int clip = 0, target = -1;
    float tm = 0.f, wv = 0.f;
    std::sscanf(opt.animate.c_str(), "%d,%f,%d:%f", &clip, &tm, &target, &wv);
    AnimationPreview& a = ui.animation();
    if (clip >= 0 && !a.select(clip)) std::fprintf(stderr, "--animate: no clip %d\n", clip);
    else if (clip >= 0) a.seek(tm);
    if (target >= 0 && !a.set_morph(doc.primary(), size_t(target), wv)) std::fprintf(stderr, "--animate: no morph target %d on the selection\n", target);
  }
  for (const std::string& kv : opt.ps_set) {   // --set-project-setting: before Simulate starts, as if typed into the window
    const size_t eq = kv.find('=');
    const SettingField* f = eq == std::string::npos ? nullptr : find_setting_field(kv.substr(0, eq));
    if (!f || !set_setting_value_text(*f, ui.project_settings(), kv.substr(eq + 1))) { std::fprintf(stderr, "--set-project-setting %s: unknown setting or bad value\n", kv.c_str()); return 1; }
    ui.project_settings_changed();
  }
  if (!opt.project_settings.empty()) ui.open_project_settings(opt.project_settings);
  ui.set_engine_plugin_dir(!opt.plugin_dir.empty() ? opt.plugin_dir : opt.exe_dir.empty() ? std::string() : (std::filesystem::path(opt.exe_dir) / "plugins").string());
  if (!opt.plugin_switch.empty() || opt.plugins) {
    ui.scan_plugins();
    for (const auto& [id, on] : opt.plugin_switch)
      if (!ui.set_plugin_enabled(id, on) && on) std::fprintf(stderr, "--enable-plugin %s: did not load\n", id.c_str());
    if (opt.plugins) ui.open_plugins();
  }
  int frame_for_keys = 0;
  if (!opt.holds.empty()) {
    for (const Options::Hold& h : opt.holds)
      if (parse_input_key(h.key) == InputKey::None) { std::fprintf(stderr, "--hold: unknown key %s\n", h.key.c_str()); return 1; }
    ui.set_scripted_keys([&opt, &frame_for_keys](InputKey k) {
      for (const Options::Hold& h : opt.holds)
        if (parse_input_key(h.key) == k && frame_for_keys >= h.from && frame_for_keys <= h.to) return true;
      return false;
    });
  }
  if (!opt.ps_search.empty()) ui.set_project_settings_search(opt.ps_search);
  if (opt.copy_paste) ui.copy_paste();
  if (!opt.script.empty()) ui.choose_script(opt.script);
  if (opt.simulate > 0) ui.simulate_steps(opt.simulate);
  if (opt.script_graph_demo >= 0 && opt.simulate > 0) std::printf("%s\n", ui.script_graph_report().c_str());
  if (opt.ai_demo) {
    const Entity g = doc.find(doc.primary());
    const ai::Blackboard* bb = ui.ai().blackboard(g);
    const ai::AIAgent* a = g.valid() ? doc.world.get<ai::AIAgent>(g) : nullptr;
    std::printf("ai: guard state=%s ticks=%u\n", bb ? bb->text("state", "?").c_str() : "(not simulated)", a ? a->ticks : 0u);
  }
  if (opt.lockstep_demo) {
    if (LockstepPlay* lp = ui.lockstep()) {
      const auto ps = lp->peers();
      bool sync = true;
      std::string frames;
      for (const auto& p : ps) { sync = sync && !p.desynced; frames += (frames.empty() ? "" : " / ") + std::to_string(p.frame); }
      std::printf("lockstep: %zu peers, %s, frames %s\n", ps.size(), sync ? "in sync" : "DESYNC", frames.c_str());
    } else {
      std::printf("lockstep: not simulated\n");
    }
  }
  if (opt.net_demo) {
    if (NetPlay* np = ui.netplay()) {
      const auto cl = np->clients();
      double err = 0;
      uint32_t ents = 0;
      for (const auto& c : cl) { err = std::max(err, c.max_error); ents = std::max(ents, c.entities); }
      std::printf("net: %zu clients, %u entities mirrored, error %.3f m, server sent %llu snapshots\n", cl.size(), ents, err, (unsigned long long)np->server_stats().snapshots);
    } else {
      std::printf("net: not simulated\n");
    }
  }
  if (!opt.filter.empty()) ui.set_filter(opt.filter);
  if (opt.audio_demo) {  // a looping source with a reverb zone around it; the source is selected and its ranges are drawn
    Document& d = doc;
    Transform st; st.position[0] = 2; st.position[1] = 1; st.position[2] = -2;
    const uint64_t src = d.create_entity("Drone", 0, &st);
    d.add_component(src, d.audio.source);
    audio::AudioSource as = *d.world.get<audio::AudioSource>(d.find(src));
    std::snprintf(as.sound, sizeof as.sound, "samples/assets/audio/drone.sound");
    as.min_distance = 3; as.max_distance = 12;
    d.set_component(src, d.audio.source, &as);
    Transform zt; zt.position[1] = 1.5f;
    const uint64_t zone = d.create_entity("Cave", 0, &zt);
    d.add_component(zone, d.audio.zone);
    audio::ReverbZone z = *d.world.get<audio::ReverbZone>(d.find(zone));
    z.shape = uint32_t(audio::ZoneShape::Box); z.size[0] = 6; z.size[1] = 3; z.size[2] = 5; z.decay_s = 3.f;
    d.set_component(zone, d.audio.zone, &z);
    d.update();
    d.select_only({src});
    ui.show_audio_ranges(true);
    std::string aerr;
    if (!ui.audio().play_source(d, src, &aerr)) std::fprintf(stderr, "--audio-demo: %s\n", aerr.c_str());
  }
  if (opt.vfx_demo) {  // a campfire with a sound-less emitter selected, the preview running and the effect editor open on its file
    Document& d = doc;
    Transform ft; ft.position[0] = 0; ft.position[1] = 0.05f; ft.position[2] = 0;
    const uint64_t fire = d.create_entity("Campfire", 0, &ft);
    d.add_component(fire, d.vfx.emitter);
    vfx::ParticleEmitter pe;
    std::snprintf(pe.effect, sizeof pe.effect, "samples/assets/fx/campfire.vfx");
    d.set_component(fire, d.vfx.emitter, &pe);
    d.update();
    d.select_only({fire});
    if (!ui.start_vfx_preview()) std::fprintf(stderr, "--vfx-demo: the preview could not start\n");
    ui.load_effect_file(pe.effect);
    ui.scroll_effect_editor(opt.vfx_scroll);
    ui.select_effect_emitter(opt.vfx_emitter);
    ui.open_all_effect_sections(opt.vfx_open_all);
    ui.camera().position[0] = 2.5f; ui.camera().position[1] = 1.6f; ui.camera().position[2] = 3.5f;
    const float look[3] = {0, 0.8f, 0};
    ui.camera().look_at(look);
  }
  if (!opt.gi_demo.empty()) {  // a model with a lamp inside and a GiVolume around it (Add > GI volume), probes shown
    Document& d = doc;
    d.new_project();
    std::string err;
    if (!d.import_gltf(opt.gi_demo, 0, &err)) std::fprintf(stderr, "gi-demo: %s\n", err.c_str());
    Transform lt;
    lt.position[1] = 3.5f;
    lt.position[2] = 0.3f;
    const uint64_t lu = d.create_light_entity("Lamp", LightType::Point, 0, &lt);
    Light l = *d.world.get<Light>(d.find(lu));
    l.intensity = 14.f;
    l.range = 0.f;
    d.set_component(lu, d.core.light, &l);
    d.update();
    ui.add_gi_volume();
    d.update();
    ui.set_workspace("lighting");
    ui.show_gi_probes(true, 0);
    ui.camera().position[0] = 0.f; ui.camera().position[1] = 2.f; ui.camera().position[2] = 7.5f;
    const float look[3] = {0.f, 1.9f, 0.f};
    ui.camera().look_at(look);
  }
  if (opt.sky_demo) {  // a Sky in late afternoon with cumulus, the Lighting workspace, the time-lapse on; the frame loop turns the weather to a storm
    Document& d = doc;
    d.new_project();
    const uint64_t su = ui.add_sky();
    sky::Sky s = *d.world.get<sky::Sky>(d.find(su));
    s.time = 16.5f;
    d.set_component(su, d.sky.sky, &s);
    sky::Weather w;
    std::snprintf(w.preset, sizeof w.preset, "cloudy");
    w.transition = 0.25f;
    d.set_component(su, d.sky.weather, &w);
    d.update();
    ui.set_workspace("lighting");
    ui.set_sky_preview(true, 0.5f);
    ui.camera().position[0] = 0.f; ui.camera().position[1] = 2.f; ui.camera().position[2] = 0.f;
    const float look[3] = {-10.f, 4.f, -20.f};
    ui.camera().look_at(look);
  }
  if (opt.terrain_demo) {  // a small terrain, selected, with the sculpt tool on; strokes are applied in the frame loop once it is built
    Document& d = doc;
    if (!opt.terrain_save.empty()) std::filesystem::create_directories(std::filesystem::absolute(opt.terrain_save).parent_path());
    d.new_project();
    const uint64_t tu = ui.create_terrain(129);
    d.update();
    d.select_only({tu});
    ui.brush().radius = 28.f;
    ui.brush().strength = 6.f;
    ui.camera().position[0] = 40.f; ui.camera().position[1] = 70.f; ui.camera().position[2] = 150.f;
    const float look[3] = {128.f, 10.f, 128.f};
    ui.camera().look_at(look);
    ui.focus_panel("Terrain");
  }
  uint64_t bd_block = 0, bd_room = 0;
  if (opt.brush_demo || opt.brush_scene) {  // a block with a room and a door cut out of it, the Brush tool on, the block selected
    Document& d = doc;
    if (!opt.brush_save.empty()) std::filesystem::create_directories(std::filesystem::absolute(opt.brush_save).parent_path());
    d.new_project();
    const float b0[3] = {-4, 0, -4}, b1[3] = {4, 4, 4}, r0[3] = {-3, 1, -3}, r1[3] = {3, 3.5f, 3}, d0[3] = {3, 1, -1}, d1[3] = {4.5f, 3, 1};
    bd_block = ui.create_brush(0, false, b0, b1);
    bd_room = ui.create_brush(0, true, r0, r1);
    ui.create_brush(0, true, d0, d1);
    d.update();
    d.select(bd_block);
    ui.set_tool("brush");
    ui.camera().position[0] = 15.f; ui.camera().position[1] = 10.f; ui.camera().position[2] = 13.f;
    const float look[3] = {0.f, 1.5f, 0.f};
    ui.camera().look_at(look);
    ui.focus_panel("Inspector");
  }
  if (opt.pvs || opt.show_portals) ui.set_pvs(opt.pvs, opt.show_portals);
  if (!opt.brush_mode.empty()) {
    static const char* kModes[] = {"faces", "vertices", "edges", "clip"};
    for (int i = 0; i < 4; ++i)
      if (opt.brush_mode == kModes[i]) ui.set_brush_mode(EditorUi::BrushMode(i));
  }
  if (opt.scatter_demo) {  // a terrain with a conifer scatter, selected, with the paint tool on; dabs are applied in the frame loop once the instances are placed
    Document& d = doc;
    if (!opt.scatter_save.empty()) std::filesystem::create_directories(std::filesystem::absolute(opt.scatter_save).parent_path());
    d.new_project();
    ui.create_terrain(129);
    d.update();
    const uint64_t su = d.create_entity("Forest");
    d.add_component(su, d.scatter.scatter);
    terrain::Scatter sc;
    sc.count = 4000; sc.layer = -1; sc.max_slope = 90.f; sc.size = 6.f; sc.cell = 64.f;
    d.set_component(su, d.scatter.scatter, &sc);
    d.update();
    d.select_only({su});
    ui.set_sculpt(true);
    ui.brush().radius = 40.f;
    ui.brush().strength = 20.f;   // dabs of 0.1 s paint the density to full
    ui.camera().position[0] = 40.f; ui.camera().position[1] = 90.f; ui.camera().position[2] = 190.f;
    const float look[3] = {128.f, 10.f, 128.f};
    ui.camera().look_at(look);
    ui.focus_panel("Terrain");
  }
  if (opt.voxel_demo) {  // a voxel volume, selected, with the edit tool on; dabs are applied in the frame loop once it is built
    Document& d = doc;
    if (!opt.voxel_save.empty()) std::filesystem::create_directories(std::filesystem::absolute(opt.voxel_save).parent_path());
    d.new_project();
    const uint64_t vu = d.create_entity("Voxels");
    d.add_component(vu, d.voxel.volume);
    terrain::VoxelTerrain vt;
    vt.size_x = vt.size_z = 64; vt.size_y = 32; vt.amplitude = 8.f; vt.offset = 14.f;
    d.set_component(vu, d.voxel.volume, &vt);
    d.update();
    d.select_only({vu});
    ui.set_sculpt(true);
    ui.voxel_radius() = 4.f;
    ui.camera().position[0] = 20.f; ui.camera().position[1] = 40.f; ui.camera().position[2] = 90.f;
    const float look[3] = {32.f, 12.f, 32.f};
    ui.camera().look_at(look);
    ui.focus_panel("Terrain");
  }
  if (!opt.ui_file.empty()) {  // the UI designer on a .ui file (the viewport previews it)
    if (!ui.open_ui_file(opt.ui_file)) return 1;
    ui.set_designer_zoom(opt.ui_zoom);
    if (!opt.ui_select.empty()) ui.select_ui_node(opt.ui_select);
  }
  if (!opt.focus.empty()) ui.focus_panel(opt.focus);
  if (opt.has_cam) std::memcpy(ui.camera().position, opt.cam, sizeof opt.cam);
  if (opt.has_look) ui.camera().look_at(opt.look);
  if (opt.view == "top") ui.view_preset(0);
  else if (opt.view == "front") ui.view_preset(1);
  else if (opt.view == "right") ui.view_preset(2);

  float hmax_before = -1e9f;
  float bd_moved = 0.f, bd_undo = 0.f, bd_redo = 0.f, bd_fit[2] = {0, 0}, bd_rest = -1.f;
  uint32_t bd_mat = ~0u;
  bool bd_roundtrip = false;
  int bd_brushes = 0;
  auto bd_plane = [&](uint64_t u, uint32_t f) -> float {
    const Entity e = doc.find(u);
    const brush::Brush* b = e.valid() ? doc.world.get<brush::Brush>(e) : nullptr;
    return b && f < b->face_count ? b->planes[f * 4 + 3] : NAN;
  };
  auto bd_named = [&](const char* name) -> uint64_t {
    for (uint64_t u : doc.all_uids()) if (doc.name_of(u) == name && doc.world.has<brush::Brush>(doc.find(u))) return u;
    return 0;
  };
  uint64_t bd_body = 0;
  // stage 2 (vertex / edge editing, extrude, clip, convert): only with --brush-save (converting needs a saved project)
  uint64_t bd_pillar = 0, bd_ext = 0, bd_mesh = 0;
  float bd_vtx = -1.f, bd_extw = -1.f;
  int bd_clip = -1, bd_after_clip = -1, bd_after_undo = -1, bd_after_convert = -1, bd_after_unconvert = -1;
  uint32_t bd_tris = 0;
  bool bd_mesh_file = false;
  auto bd_count = [&] { int n = 0; doc.world.each<brush::Brush>([&](Entity, brush::Brush&) { ++n; }); return n; };
  auto bd_world_box = [&](uint64_t u, float mn[3], float mx[3]) {
    const Entity e = doc.find(u);
    const brush::Brush* b = e.valid() ? doc.world.get<brush::Brush>(e) : nullptr;
    const WorldMatrix* wm = e.valid() ? doc.world.get<WorldMatrix>(e) : nullptr;
    float lo[3], hi[3];
    if (!b || !wm || !brush::brush_bounds(*b, lo, hi)) return false;
    for (int a = 0; a < 3; ++a) { mn[a] = lo[a] + wm->m.m[12 + a]; mx[a] = hi[a] + wm->m.m[12 + a]; }   // unrotated brushes
    return true;
  };
  size_t vox_before = 0;
  uint32_t scatter_before = 0;
  auto scatter_entity = [&] { Entity se; doc.world.each<terrain::Scatter>([&](Entity e, terrain::Scatter&) { se = e; }); return se; };
  auto terrain_hmax = [&] {
    float hmax = -1e9f;
    for (uint64_t u : doc.all_uids()) {
      const Entity te = doc.find(u);
      if (!doc.world.has<terrain::Terrain>(te)) continue;
      if (const terrain::TerrainData* td = ui.terrain().data(te)) for (float v : td->hf.heights) hmax = std::max(hmax, v);
    }
    return hmax;
  };
  int frame = 0;
  auto last = std::chrono::steady_clock::now();
  float fps = 60.f;
  std::string title;
  SceneRenderStats stats;
  // shaders (docs/SHADERS.md): the project's shaders/ folder overrides engine shaders; with a window, sources are watched (Edit > Reload Shaders
  // forces a look)
  const bool shader_sources = setup_shader_sources(host.be->shaders(), opt.project_root.empty() ? std::filesystem::path() : std::filesystem::path(opt.project_root));
  auto last_shader_poll = std::chrono::steady_clock::now();
  auto shader_refresh = [&](bool manual) {
    const ShaderLibrary::Refresh r = host.reload_shaders();
    ui.shader_report(refresh_summary(r), r.log, manual);
  };
  if (shader_sources) shader_refresh(false);
  while (true) {
    if (ui.take_shader_reload()) shader_refresh(true);
    if (shader_sources && window && std::chrono::steady_clock::now() - last_shader_poll > std::chrono::milliseconds(500)) {
      last_shader_poll = std::chrono::steady_clock::now();
      shader_refresh(false);
    }
    if (window) {
      if (!window->pump()) break;
      if (window->consume_close_request()) ui.request_quit();
      host.be->set_present_mode(PresentMode(ui.settings().present_mode));   // Preferences > Frame presentation (a change rebuilds the swapchain)
      if (window->custom_frame() != ui.settings().custom_title_bar)
        window->set_custom_frame(ui.settings().custom_title_bar, [&ui](float x, float y) { return ui.title_bar_drag_at(x, y) ? Window::HitArea::Drag : Window::HitArea::Normal; });
      ui.set_window_state({true, window->custom_frame(), window->maximized()});
    } else if (frame >= opt.frames) {
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - last).count();
    last = now;
    if (headless) dt = 1.f / 60.f;
    dt = std::min(dt, 0.1f);
    g_graph_time += dt;
    fps = fps * 0.9f + 0.1f / std::max(dt, 1e-4f);

    if (!host.begin_frame()) {
      if (window) SDL_Delay(10);
      continue;
    }
    if (synced_revision != doc.assets_revision()) {
      host.sync_assets(&doc.assets);
      synced_revision = doc.assets_revision();
    }

    if (headless) ui.audio().engine().render_offline(800);  // no device: advance the audio with the frames so meters move
    FrameInput in;
    in.dt = dt;
    if (window) {
      window->consume_mouse_delta(in.look_dx, in.look_dy);
      in.key_w = window->key_down(Key::W); in.key_a = window->key_down(Key::A);
      in.key_s = window->key_down(Key::S); in.key_d = window->key_down(Key::D);
      in.key_q = window->key_down(Key::Q); in.key_e = window->key_down(Key::E);
      in.key_shift = window->key_down(Key::Shift); in.key_ctrl = window->key_down(Key::Ctrl);
    }

    host.imgui_new_frame();
    if (window) {
      ImGui_ImplSDL3_NewFrame();
    } else {
      io.DisplaySize = ImVec2(float(host.width()), float(host.height()));
      io.DisplayFramebufferScale = ImVec2(1, 1);
      io.DeltaTime = dt;
      // scripted input: clicks move at frame 6+3k, press next frame, release the one after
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
    ui.before_frame();
    ImGui::NewFrame();
    ui.set_viewport_texture(host.viewport_texture());
    ui.set_render_stats(stats, fps);
    frame_for_keys = frame;
    for (const auto& d : os_drops) ui.drop_file(d.first, d.second[0], d.second[1]);
    os_drops.clear();
    if (frame == 3)
      for (const auto& d : opt.drops) ui.drop_file(d.first, d.second[0], d.second[1], d.second[2] != 0.f);
    if (!opt.package_demo.empty() && frame == 2) ui.open_package_window();
    if (!opt.package_demo.empty() && frame == 3) {
      PackageOptions po;
      po.project = (std::filesystem::path(ui.project_root()) / ".ignisproject").string();
      po.out_dir = opt.package_demo;
      po.zip = true;
      if (!opt.exe_dir.empty()) po.runtime_dir = opt.exe_dir;
      ui.start_package(po);
    }
    if (frame == 5 && (opt.reimport_demo > 0.f || opt.watch_demo > 0.f) && !doc.imported().empty()) {
      const std::string model = doc.imported().front().path;
      if (opt.reimport_demo > 0.f) {
        ui.open_import_settings(model);
        ui.import_settings_edit().scale = opt.reimport_demo;
        ui.apply_import_settings_edit();
      } else {
        ImportSettings s;
        s.scale = opt.watch_demo;
        std::string err;
        if (!save_import_settings(model, s, &err)) std::fprintf(stderr, "watch-demo: %s\n", err.c_str());
      }
    }
    ui.frame(in);
    if (!opt.holds.empty())   // what the input actions saw this frame (the script's input_action)
      for (const InputAction& a : ui.input_actions().actions()) {
        uint32_t f = 0;
        ui.input_actions().action(a.name, &f);
        if (f & kInputPressed) std::printf("input: %s pressed at frame %d\n", a.name.c_str(), frame);
        if (f & kInputReleased) std::printf("input: %s released at frame %d\n", a.name.c_str(), frame);
      }
    ImGui::Render();
    if (headless && frame == 3 && (!opt.hide.empty() || !opt.lock.empty())) {
      draws_before_hide = stats.draws;
      if (!opt.hide.empty()) ui.set_hidden(uid_named(opt.hide), true);
      if (!opt.lock.empty()) ui.set_locked(uid_named(opt.lock), true);
    }
    if (opt.workspace_tour && headless) {   // frame 3k: switch to workspace k; frame 3k+2: its layout is built and drawn
      const size_t k = size_t(frame / 3);
      if (k < kWorkspaceCount) {
        if (frame % 3 == 0) ui.set_workspace(workspaces()[k].id);
        if (frame % 3 == 2) {
          const std::string bad = ui.check_workspace();
          if (bad.empty()) ++tour_ok; else tour_bad += std::string(workspaces()[k].id) + ": " + bad + "; ";
        }
      }
    }
    if (window) {
      window->set_looking(ui.wants_look());
      switch (ui.take_window_command()) {
        case EditorUi::WindowCommand::Minimize: window->minimize(); break;
        case EditorUi::WindowCommand::ToggleMaximize: if (window->maximized()) window->restore(); else window->maximize(); break;
        case EditorUi::WindowCommand::None: break;
      }
    }
    if (ui.wants_quit()) break;
    if (opt.sky_demo && headless && frame == 4) {   // an undoable weather change, blended by the time-lapse
      const Entity se = ui.scene_sky();
      if (se.valid()) {
        sky::Weather w = *doc.world.get<sky::Weather>(se);
        std::snprintf(w.preset, sizeof w.preset, "storm");
        doc.set_component(doc.uid_of(se), doc.sky.weather, &w);
      }
    }
    if (opt.terrain_demo && headless) {
      if (frame == 4) ui.sculpt_stroke({{60.f, 0.f, 128.f}, {128.f, 0.f, 128.f}, {196.f, 0.f, 128.f}}, 1.5f);  // raise a ridge
      if (frame == 7) { ui.brush().mode = terrain::BrushMode::Paint; ui.brush().layer = 3; ui.brush().radius = 18.f; ui.sculpt_stroke({{128.f, 0.f, 90.f}, {128.f, 0.f, 170.f}}, 1.5f); }
    }
    if (opt.brush_demo && headless) {
      if (frame == 4) {   // the block's +x face (face 0) out by 2 m, as a handle drag does
        const Entity e = doc.find(bd_block);
        brush::Brush b = *doc.world.get<brush::Brush>(e);
        if (brush::move_face(b, 0, 2.f)) { doc.begin_edit("Move brush face"); doc.set_component(bd_block, doc.brush.brush, &b); doc.end_edit(); }
        bd_moved = bd_plane(bd_block, 0);
      }
      if (frame == 5) { doc.undo(); bd_undo = bd_plane(bd_block, 0); }
      if (frame == 6) { doc.redo(); bd_redo = bd_plane(bd_block, 0); }
      if (frame == 7) {   // the top face: the first material, fitted once across
        ui.select_brush_face(bd_block, 2);
        brush::Brush b = *doc.world.get<brush::Brush>(doc.find(bd_block));
        if (!doc.assets.materials.empty() && doc.assets.materials.size() > 0) b.materials[2] = 0;
        brush::set_face_uv(b, 2, brush::fit_face_uv(b, 2));
        doc.begin_edit("Edit Brush");
        doc.set_component(bd_block, doc.brush.brush, &b);
        doc.end_edit();
      }
      if (!opt.brush_save.empty()) {
        if (frame == 9 && !ui.save_project(opt.brush_save)) std::fprintf(stderr, "brush demo: save failed\n");
        if (frame == 10 && !ui.open_project(opt.brush_save)) std::fprintf(stderr, "brush demo: reopen failed\n");
        if (frame == 11) {
          bd_block = bd_named("Box");
          bd_room = bd_named("Box cut");
          bd_roundtrip = bd_block && bd_room && std::fabs(bd_plane(bd_block, 0) - 6.f) < 1e-4f;
        }
      }
      if (frame == 12) {
        const Entity e = doc.find(bd_block);
        if (const brush::Brush* b = e.valid() ? doc.world.get<brush::Brush>(e) : nullptr) {
          const brush::FaceUV fu = brush::face_uv(*b, 2);
          bd_fit[0] = fu.scale[0]; bd_fit[1] = fu.scale[1];
          bd_mat = b->materials[2];
        }
        bd_brushes = 0;
        doc.world.each<brush::Brush>([&](Entity, brush::Brush&) { ++bd_brushes; });
        // a small dynamic box above the room's floor (y 1)
        Transform t;
        t.position[1] = 2.5f;
        bd_body = doc.create_entity("Crate", 0, &t);
        Collider c;
        c.shape = uint32_t(ColliderShape::Box);
        c.size[0] = c.size[1] = c.size[2] = 0.25f;
        doc.add_component(bd_body, doc.world.component<Collider>());
        doc.set_component(bd_body, doc.world.component<Collider>(), &c);
        RigidBody rb;
        doc.add_component(bd_body, doc.world.component<RigidBody>());
        doc.set_component(bd_body, doc.world.component<RigidBody>(), &rb);
      }
      if (frame == 13) ui.simulate_steps(240);
      if (frame == 14) {
        const Entity e = doc.find(bd_body);
        if (const Transform* t = e.valid() ? doc.world.get<Transform>(e) : nullptr) bd_rest = t->position[1];
        ui.stop_simulation();
      }
      if (!opt.brush_save.empty()) {
        if (frame == 15) {   // a 2 m pillar beside the block; its top edge on the +x side up by 1 m (a ramp-topped block)
          const float p0[3] = {-8.f, 0.f, -1.f}, p1[3] = {-6.f, 2.f, 1.f};
          bd_pillar = ui.create_brush(0, false, p0, p1);
          doc.update();
          const Entity e = doc.find(bd_pillar);
          std::vector<uint32_t> edge;
          if (const brush::Brush* b = e.valid() ? doc.world.get<brush::Brush>(e) : nullptr) {
            const std::vector<brush::Vec3d> v = brush::brush_vertices(*b);
            for (uint32_t i = 0; i < v.size(); ++i) if (v[i].x > 0.5 && v[i].y > 0.5) edge.push_back(i);
          }
          const float up[3] = {0.f, 1.f, 0.f};
          float mn[3], mx[3];
          if (ui.brush_move_vertices(bd_pillar, edge, up) && (doc.update(), bd_world_box(bd_pillar, mn, mx))) bd_vtx = mx[1];
        }
        if (frame == 16) {   // its -x face (face 1) pulled out 1 m into a new brush
          bd_ext = ui.brush_extrude(bd_pillar, 1, 1.f);
          doc.update();
          float mn[3], mx[3];
          if (bd_ext && bd_world_box(bd_ext, mn, mx)) bd_extw = mx[0] - mn[0];
        }
        if (frame == 17) {   // the block cut in two at x = 1
          const float n[3] = {1.f, 0.f, 0.f};
          bd_clip = ui.brush_clip(bd_block, n, 1.f, 0);
          bd_after_clip = bd_count();
        }
        if (frame == 18) { doc.undo(); bd_after_undo = bd_count(); }
        if (frame == 19) {   // the pillar and its extrusion baked into one static mesh
          std::string err;
          bd_mesh = ui.convert_brushes_to_mesh({bd_pillar, bd_ext}, &err);
          if (!bd_mesh) std::fprintf(stderr, "brush demo: convert failed: %s\n", err.c_str());
          doc.update();
          bd_after_convert = bd_count();
          doc.world.each<MeshRenderer>([&](Entity me, MeshRenderer& mr) {
            uint64_t u = doc.uid_of(me);
            while (u && u != bd_mesh) u = doc.parent_of(u);
            if (u == bd_mesh && mr.mesh < doc.assets.meshes.size()) bd_tris += uint32_t(doc.assets.meshes[mr.mesh].indices.size() / 3);
          });
          bd_mesh_file = std::filesystem::exists(std::filesystem::absolute(opt.brush_save).parent_path() / "meshes" / "Brushes.gltf");
        }
        if (frame == 21) { doc.undo(); bd_after_unconvert = bd_count(); }
      }
    }
    if (opt.scatter_demo && headless) {
      const Entity se = scatter_entity();
      float y = 0.f, n[3];
      ui.terrain().height_at(doc.world, 100.f, 100.f, &y, n);
      const float p1[3] = {100.f, y, 100.f}, p2[3] = {150.f, y, 150.f};
      if (frame == 6 && se.valid()) ui.scatter_dab(se, p1, false, 0.1f);   // the first dab starts from an empty mask: only the painted disc grows trees
      if (frame == 7 && se.valid()) ui.scatter_dab(se, p2, false, 0.1f);
      if (frame == 28 && se.valid()) scatter_before = ui.scatters().instance_count(se);
      if (!opt.scatter_save.empty()) {
        if (frame == 30 && !ui.save_project(opt.scatter_save)) std::fprintf(stderr, "scatter demo: save failed\n");
        if (frame == 31 && !ui.open_project(opt.scatter_save)) std::fprintf(stderr, "scatter demo: reopen failed\n");
      }
    }
    if (opt.voxel_demo && headless) {
      const Entity ve = ui.selected_voxel();
      const float dig[3] = {32.f, 14.f, 32.f}, put[3] = {16.f, 22.f, 16.f};
      if (frame == 4 && ve.valid()) ui.voxel_dab(ve, dig, false);
      if (frame == 5 && ve.valid()) { ui.voxel_material() = 3; ui.voxel_dab(ve, put, true); }
      if (frame == 6) ui.voxel_undo();
      if (frame == 7) ui.voxel_redo();
      if (frame == 8 && ve.valid()) vox_before = ui.voxels().data(ve)->solid_count();
      if (!opt.voxel_save.empty()) {
        if (frame == 10 && !ui.save_project(opt.voxel_save)) std::fprintf(stderr, "voxel demo: save failed\n");
        if (frame == 11 && !ui.open_project(opt.voxel_save)) std::fprintf(stderr, "voxel demo: reopen failed\n");
      }
    }
    if (opt.terrain_demo && headless && !opt.terrain_save.empty()) {
      if (frame == 10) { hmax_before = terrain_hmax(); if (!ui.save_project(opt.terrain_save)) std::fprintf(stderr, "terrain demo: save failed\n"); }
      if (frame == 11 && !ui.open_project(opt.terrain_save)) std::fprintf(stderr, "terrain demo: reopen failed\n");
    }
    if (ui.update_terrain(synced_revision, dt)) host.sync_light();   // chunk meshes / baked albedo changed (editing, LOD): cheap renderer sync
    doc.update();
    if (update_morphs(doc.world, doc.assets, std::getenv("IGNIS_CPU_MORPH") ? 0u : host.gpu_morph_targets())) host.sync_assets(&doc.assets);  // morph weights changed (preview, simulate, import)
    if (window) {
      const std::string t = ui.window_title();
      if (t != title) { title = t; window->set_title(t); }
    }
    if (synced_revision != doc.assets_revision()) {   // assets replaced during this frame (an import, brushes converted to a mesh): upload before drawing them
      host.sync_assets(&doc.assets);
      synced_revision = doc.assets_revision();
    }
    stats = host.render(ui, doc, headless && frame == opt.frames - 1);
    ++frame;
  }

  int rc = 0;
  if (headless) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!host.read_back(px, w, h) || !write_png_rgba(opt.headless_png, px.data(), w, h)) {
      std::fprintf(stderr, "could not write %s\n", opt.headless_png.c_str());
      rc = 1;
    } else {
      // sanity: a rendered editor is not a flat image
      size_t differing = 0;
      for (size_t i = 4; i + 3 < px.size(); i += 4)
        if (std::memcmp(&px[i], &px[0], 3) != 0) ++differing;
      std::printf("wrote %s (%ux%u), %zu entities, %zu pixels differ from the corner colour, validation messages: %u\n", opt.headless_png.c_str(), w, h,
                  doc.world.entity_count(), differing, host.validation_messages());
      if (opt.scatter_demo) {
        const Entity se = scatter_entity();
        const uint32_t after = se.valid() ? ui.scatters().instance_count(se) : 0;
        const bool edited = se.valid() && ui.scatters().mask_edited(se);
        std::printf("scatter-demo: strokes=%zu instances=%u edited=%d\n", ui.scatter_undo_depth(), after, edited ? 1 : 0);
        if (opt.scatter_save.empty()) { if (!se.valid() || ui.scatter_undo_depth() != 2 || !edited || after == 0 || after >= 4000) { std::fprintf(stderr, "scatter demo: the dabs did not land\n"); rc = 4; } }
        else {
          std::printf("scatter-roundtrip: before=%u after=%u %s\n", scatter_before, after, after == scatter_before && after > 0 && !edited ? "ok" : "MISMATCH");
          if (after != scatter_before || after == 0 || edited) rc = 4;
        }
      }
      if (opt.voxel_demo) {
        Entity ve;
        doc.world.each<terrain::VoxelTerrain>([&](Entity e, terrain::VoxelTerrain&) { ve = e; });  // the selection is gone after a reopen
        const terrain::VoxelVolume* vol = ve.valid() ? ui.voxels().data(ve) : nullptr;
        const size_t after = vol ? vol->solid_count() : 0;
        const bool edited = ve.valid() && ui.voxels().edited(ve);
        std::printf("voxel-demo: strokes=%zu solid=%zu edited=%d\n", ui.voxel_undo_depth(), after, edited ? 1 : 0);
        if (opt.voxel_save.empty()) { if (!vol || ui.voxel_undo_depth() != 2 || !edited) { std::fprintf(stderr, "voxel demo: the dabs did not land\n"); rc = 4; } }
        else {
          std::printf("voxel-roundtrip: before=%zu after=%zu %s\n", vox_before, after, after == vox_before && !edited ? "ok" : "MISMATCH");
          if (after != vox_before || edited) rc = 4;
        }
      }
      if (!opt.gi_demo.empty()) {
        const GiSystem::Stats& gs = ui.gi().stats();
        std::printf("gi-demo: volume=%d probes=%u in_use=%u levels=%u updates=%llu drawn=%zu triangles=%zu\n", ui.scene_gi_volume().valid() ? 1 : 0, gs.probes,
                    gs.active_probes, gs.levels, (unsigned long long)gs.probe_updates, ui.gi_probes_drawn(), gs.triangles);
        if (!ui.scene_gi_volume().valid() || gs.probes == 0 || ui.gi_probes_drawn() == 0) rc = 4;
      }
      if (opt.sky_demo) {
        const sky::SkyState& ss = ui.sky().state();
        const int mins = int(ss.now.hours * 60.0 + 0.5);
        const Entity se = ui.scene_sky();
        std::printf("sky-demo: weather=%s from=%s progress=%.2f clouds=%s coverage=%.2f clock=%02d:%02d lit_by=%s undo=%d\n", ss.weather, ss.weather_from,
                    double(ss.weather_progress), ss.clouds.mode == sky::CloudMode::Volume ? "volume" : ss.clouds.mode == sky::CloudMode::Layer ? "layer" : "off",
                    double(ss.clouds.coverage), (mins / 60) % 24, mins % 60, !ss.light.valid() ? "none" : ss.moon_drives_light ? "moon" : "sun",
                    doc.can_undo() ? 1 : 0);
        const sky::Sky* sk = se.valid() ? doc.world.get<sky::Sky>(se) : nullptr;
        if (!sk || sk->time != 16.5f || std::strcmp(ss.weather, "storm") != 0 || ss.weather_progress < 1.f) rc = 4;   // the preview never touches the scene's clock
      }
      if (!opt.package_demo.empty()) {
        ui.wait_package();
        std::printf("package-demo: %s\n", ui.package_result().c_str());
        if (ui.package_result().rfind("packaged ", 0) != 0) rc = 4;
      }
      if (!opt.drops.empty() || opt.reimport_demo > 0.f || opt.watch_demo > 0.f) {
        // the first import: its slots and how tall its first mesh is now (a scale shows up here), and where its root entity sits
        std::string first = "none";
        if (!doc.imported().empty()) {
          const auto& r = doc.imported().front();
          float lo = 1e30f, hi = -1e30f;
          if (r.mesh_base < doc.assets.meshes.size())
            for (const Vertex& v : doc.assets.meshes[r.mesh_base].vertices) { lo = std::min(lo, v.pos[1]); hi = std::max(hi, v.pos[1]); }
          char b[256];
          std::snprintf(b, sizeof b, "%s meshes=%u materials=%u textures=%u scale=%g height=%.3f", std::filesystem::path(r.path).filename().string().c_str(), r.meshes,
                        r.materials, r.textures, double(r.settings.scale), hi >= lo ? double(hi - lo) : 0.0);
          first = b;
        }
        float root_pos[3] = {0, 0, 0};
        const uint64_t prim = doc.primary();
        if (prim) if (const Transform* t = doc.world.get<Transform>(doc.find(prim))) std::copy(t->position, t->position + 3, root_pos);
        const audio::AudioSource* snd = prim ? doc.world.get<audio::AudioSource>(doc.find(prim)) : nullptr;
        const std::string env = doc.environment_map_path().empty() ? "none" : std::filesystem::path(doc.environment_map_path()).filename().string();
        std::printf("import: imports=%zu drops=%u reimports=%u first=%s selected=%s at %.2f %.2f %.2f env=%s sound=%s%s\n", doc.imported().size(), ui.drops_done(), ui.reimports(),
                    first.c_str(), prim ? doc.name_of(prim).c_str() : "none", double(root_pos[0]), double(root_pos[1]), double(root_pos[2]), env.c_str(),
                    snd && snd->sound[0] ? snd->sound : "none", snd && snd->play_on_start ? " (plays on start)" : "");
      }
      if (opt.pvs || opt.show_portals) {
        const auto& t = ui.pvs().tree();
        if (t && !t->empty()) {
          const brush::BspStats& bs = t->stats();
          const int32_t cl = ui.pvs().camera_leaf();
          std::printf("pvs: leaves=%u (%u empty) portals=%u areas=%u leaked=%u builds=%u camera_leaf=%d sees=%u culled=%u of %u\n", bs.leaves, bs.empty_leaves, bs.portals, bs.areas,
                      bs.leaked_areas, ui.pvs_builds(), cl, cl >= 0 ? t->visible_count(uint32_t(cl)) : 0u, ui.pvs().stats().culled, ui.pvs().stats().tested);
        } else {
          std::printf("pvs: no tree\n");
        }
      }
      if (opt.brush_demo) {
        const auto& st = ui.brush_system().stats();
        std::printf("brush-demo: brushes=%d surfaces=%u moved=%.2f undo=%.2f redo=%.2f material=%d fit=%.2fx%.2f rest=%.2f roundtrip=%s\n", bd_brushes, st.surfaces, bd_moved, bd_undo, bd_redo,
                    bd_mat == ~0u ? -1 : int(bd_mat), bd_fit[0], bd_fit[1], bd_rest, opt.brush_save.empty() ? "skipped" : bd_roundtrip ? "ok" : "FAILED");
        if (!opt.brush_save.empty()) {
          std::printf("brush-edit: vertex=%.2f extrude=%.2f clip=%d after_clip=%d after_undo=%d mesh=%s tris=%u file=%s after_convert=%d after_undo_convert=%d\n", bd_vtx, bd_extw,
                      bd_clip, bd_after_clip, bd_after_undo, bd_mesh ? "ok" : "FAILED", bd_tris, bd_mesh_file ? "ok" : "missing", bd_after_convert, bd_after_unconvert);
          if (std::fabs(bd_vtx - 3.f) > 1e-3f || std::fabs(bd_extw - 1.f) > 1e-3f || bd_clip != 2 || bd_after_clip != 6 || bd_after_undo != 5 || !bd_mesh || !bd_mesh_file ||
              bd_after_convert != 3 || bd_after_unconvert != 5) rc = 4;
        }
        if (bd_brushes != 3 || std::fabs(bd_moved - 6.f) > 1e-4f || std::fabs(bd_undo - 4.f) > 1e-4f || std::fabs(bd_redo - 6.f) > 1e-4f || std::fabs(bd_rest - 1.25f) > 0.05f ||
            (!opt.brush_save.empty() && !bd_roundtrip)) rc = 4;
      }
      if (opt.terrain_demo) {
        const auto st = ui.terrain().stats();
        const float hmax = terrain_hmax();
        uint64_t tuid = 0;
        for (uint64_t u : doc.all_uids()) if (doc.world.has<terrain::Terrain>(doc.find(u))) tuid = u;
        const bool edited = tuid && ui.terrain().edited(doc.find(tuid));
        std::printf("terrain-demo: edited=%d strokes=%zu chunks=%u meshes=%u max_height=%.2f\n", edited ? 1 : 0, ui.terrain_undo_depth(), st.chunks, st.meshes_built, hmax);
        if (opt.terrain_save.empty()) {
          if (!edited || ui.terrain_undo_depth() != 2) { std::fprintf(stderr, "terrain demo: the strokes did not land\n"); rc = 4; }
        } else {  // saved and reopened: the edits now come from the files, nothing is unsaved, and the heights are the saved ones (16-bit quantised)
          const bool same = std::fabs(hmax - hmax_before) < 0.01f * std::max(1.f, hmax_before);
          std::printf("terrain-roundtrip: before=%.3f after=%.3f %s\n", hmax_before, hmax, same && !edited ? "ok" : "MISMATCH");
          if (!same || edited) rc = 4;
        }
      }
      if (!opt.hide.empty() || !opt.lock.empty()) {
        const uint64_t h = uid_named(opt.hide), l = uid_named(opt.lock);
        std::printf("outliner: draws before %u after %u, hidden %d, locked %d\n", draws_before_hide, stats.draws, h ? int(ui.hidden(h)) : -1, l ? int(ui.locked(l)) : -1);
        if (!opt.hide.empty() && (!h || stats.draws >= draws_before_hide)) rc = 7;
      }
      if (opt.thumb_report) std::printf("%s\n", ui.thumbnail_report().c_str());
      if (opt.material_graph_demo >= 0) {
        std::printf("material-graph: pipelines=%u graphs=%zu%s%s\n", host.renderer->material_graph_pipelines(), doc.assets.material_graphs.size(),
                    host.renderer->material_graph_log().empty() ? "" : " log: ", host.renderer->material_graph_log().c_str());
        const uint32_t want = opt.material_graph_demo == 1 ? 0u : 1u;   // a broken graph draws as the plain material
        if (host.renderer->material_graph_pipelines() != want && ShaderCompiler::get().available()) rc = 8;
      }
      if (!opt.tool.empty()) std::printf("tool: %s, %s\n", EditorUi::tool_id(ui.tool()), ui.tool_report().empty() ? "no result" : ui.tool_report().c_str());
      if (opt.workspace_tour) {
        std::printf("workspaces: %d / %zu ok%s%s\n", tour_ok, kWorkspaceCount, tour_bad.empty() ? "" : " - ", tour_bad.c_str());
        if (tour_ok != int(kWorkspaceCount)) rc = 6;
      }
      {  // the drawn title bar: draggable in its empty middle, not over the window buttons (headless: window coordinates are pixels)
        const float W = float(host.width());
        const bool mid = ui.title_bar_drag_at(W * 0.25f, 8.f), close = ui.title_bar_drag_at(W - 6.f, 8.f), below = ui.title_bar_drag_at(W * 0.25f, 200.f);
        std::printf("title-bar: drag middle=%d close=%d below=%d\n", mid, close, below);
        if (!mid || close || below) { std::fprintf(stderr, "title bar drag regions are wrong\n"); rc = 5; }
      }
      if (differing < size_t(w) * h / 4) { std::fprintf(stderr, "output looks empty\n"); rc = 3; }
      if (host.validation_messages() != 0) rc = 2;
    }
  }
  if (!opt.project_settings.empty()) {   // the window drew; the values were saved and read back the same
    const bool saved = !ui.project_settings_unsaved() || ui.save_project_settings();   // written only when something changed
    const std::string file = ui.project_settings_file();
    ProjectSettings back;
    const bool same = !file.empty() && load_project_settings(file, &back) && project_settings_to_json(back) == project_settings_to_json(ui.project_settings());
    Simulation* sim = ui.simulation();
    std::printf("project-settings: rows=%zu saved=%d reload=%s physics=%.0f Hz time_scale=%g bloom=%d simulated=%s\n", ui.project_settings_rows(), saved ? 1 : 0,
                same ? "same" : "different", double(ui.project_settings().engine.physics_hz), double(ui.project_settings().engine.time_scale),
                ui.project_settings().rendering.bloom ? 1 : 0,
                sim ? (std::to_string(int(std::lround(1.0 / double(sim->physics().settings.fixed_dt)))) + " Hz").c_str() : "no");
  }
  if (opt.plugins) {   // what was found and loaded, and how many frames / panels the loaded ones got
    PluginManager* pm = ui.plugins();
    size_t found = pm ? pm->plugins().size() : 0, loaded = pm ? pm->loaded_count() : 0;
    std::string names;
    if (pm)
      for (const PluginManager::Plugin& p : pm->plugins())
        names += " " + p.manifest.id + "=" + (p.lib ? "loaded(" + std::to_string(p.frames) + " frames)" : p.state == PluginManager::State::Failed ? std::string("failed") : std::string("off"));
    std::printf("plugins: found=%zu loaded=%zu panels=%zu%s\n", found, loaded, ui.plugin_panels_drawn(), names.c_str());
  }
  if (!headless) { ui.save_settings(); if (ui.project_settings_unsaved()) ui.save_project_settings(); }
  ui.shutdown_plugins();   // their unload hooks run while the editor still logs
  host.shutdown(window.get());
  ui.release_thumbnails();   // the renderer backend freed their GPU textures
  ImGui::DestroyContext();
  return rc;
}
}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i)
    if (!std::strcmp(argv[i], "--version")) { std::printf("ignis_editor %s\n", IGNIS_VERSION); return 0; }
  {
    std::error_code ec;
    const auto exe = std::filesystem::absolute(argv[0], ec);   // before --project changes the working folder
    if (!ec) opt.exe_dir = exe.parent_path().string();
  }
  if (!parse_args(argc, argv, &opt)) {
    std::fprintf(stderr, "usage: ignis_editor [--api vulkan|d3d12] [--project FILE.ignis|FILE.ignisproject] [--version] [--validation]\n"
                         "       ignis_editor --headless-ui OUT.png [--size WxH] [--frames N] [--import F.gltf] [--select NAME[,NAME...]] [--filter TEXT] [--view top|front|right] [--copy-paste] [--prefab-demo] [--physics-demo] [--nav-demo] [--simulate STEPS] [--script PLUGIN] [--animate CLIP,TIME[,TARGET:W]] [--click X,Y] [--drag X0,Y0,X1,Y1]\n");
    return 1;
  }
  // --project FOLDER/NAME.ignisproject: work inside the project folder (all its paths are relative); the manifest names the editor project and the script plugin
  if (opt.project.size() > 13 && opt.project.compare(opt.project.size() - 13, 13, ".ignisproject") == 0) {
    ProjectManifest pm;
    std::string perr;
    std::error_code ec;
    const auto manifest = std::filesystem::absolute(opt.project, ec);
    if (ec || !load_project_manifest(manifest.string(), &pm, &perr)) { std::fprintf(stderr, "cannot open project %s: %s\n", opt.project.c_str(), perr.c_str()); return 1; }
    int pv[3], ev[3];
    if (parse_version(pm.engine, pv) && parse_version(IGNIS_VERSION, ev) && (pv[0] != ev[0] || pv[1] != ev[1]))
      std::fprintf(stderr, "warning: project %s was made for Ignis %s, this is %s\n", pm.name.c_str(), pm.engine.c_str(), IGNIS_VERSION);
    std::filesystem::current_path(manifest.parent_path(), ec);
    opt.project_root = manifest.parent_path().string();
    opt.project_name = pm.name;
    if (ec) { std::fprintf(stderr, "cannot enter the project folder: %s\n", ec.message().c_str()); return 1; }
    const std::string ep = pm.editor_project.empty() ? "project.ignis" : pm.editor_project;
    // no editor project yet: open the manifest's main scene (as an unsaved project), else start empty
    opt.project = std::filesystem::exists(ep) ? ep : (!pm.main_scene.empty() && std::filesystem::exists(pm.main_scene) ? pm.main_scene : std::string());
    if (opt.script.empty() && !pm.script.empty() && std::filesystem::exists(expand_script_path(pm.script))) opt.script = expand_script_path(pm.script);
  }
#if defined(_WIN32) && defined(IGNIS_WITH_D3D12_BACKEND)
  if (opt.api.empty()) opt.api = "d3d12";   // Windows: D3D12 unless asked (the Vulkan backend is built too, but has not drawn on Windows hardware yet)
#endif
#ifdef IGNIS_WITH_VULKAN_BACKEND
  if (opt.api.empty() || opt.api == "vulkan") return run<VulkanHost>(opt);
#endif
#ifdef IGNIS_WITH_D3D12_BACKEND
  if (opt.api.empty() || opt.api == "d3d12") return run<D3D12Host>(opt);
#endif
  std::fprintf(stderr, "backend '%s' is not available in this build\n", opt.api.c_str());
  return 1;
}
