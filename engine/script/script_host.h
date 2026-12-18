// The host services a script plugin sees (include/ignis/script.h): meshes, materials, glTF loading, animation, physics. Shared by ignis_run and the editor.
#pragma once
#include <memory>
#include <vector>

#include "physics/mesh_collider.h"
#include "abi/abi_internal.h"
#include <map>

#include "audio/audio_host.h"
#include "scene/input_map.h"
#include "sky/sky.h"
#include "gi/gi_system.h"
#include "brush/bsp.h"
#include "terrain/terrain_scene.h"
#include "vfx/vfx_render.h"
#include "ui/ui_scene.h"
#include "vfx/vfx_scene.h"
#include "ignis/script.h"
#include "physics/physics.h"
#include "scene/ik.h"
#include "render/scene_assets.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/animation.h"
#include "asset/animation_graph.h"
#include "asset/gltf.h"
#endif

namespace ignis {
namespace net { class NetSession; class P2PSession; }

// What the script's IgnisHost callbacks act on (hs.assets and hs.cworld are not owned).
// Particle effects of a host: library, system and the per-frame render data.
struct VfxHost {
  vfx::VfxLibrary library;
  vfx::VfxSystem system;
  ParticleFrame frame;
  std::map<std::string, uint32_t> sprites;  // texture path -> material (kNoAsset: failed, not retried)
  std::map<std::string, uint32_t> meshes;   // glTF path -> first mesh of the file in the assets (kNoAsset: failed, not retried)
  vfx::TrailStore trails;                   // history of ribbon particles
  std::string error;                        // last sprite load failure
  vfx::SoundHooks sounds;                   // plays the emitters' `sounds` hooks (bound to the audio engine by the host when both are enabled)
  VfxHost(World& w, PhysicsWorld* p) : system(w, library, p) {
    system.on_event = [this](const vfx::VfxSystem::Item& i, const vfx::Event& e) { sounds.handle(i, e); };
  }
  // Once per frame after physics + transform propagation (replaces calling system.update directly): ticks the sound hooks' clock, then simulates.
  void update(float dt) { sounds.tick(dt); system.update(dt); }
  // Fills `frame` for a camera (its view matrix); `dt` is the time since the previous build (ribbon trails age by it). Sprite textures and particle
  // meshes are loaded into `assets` on first use (sync the renderer when assets grew).
  void build(const Mat4& view, SceneAssets* assets, float dt);
};

// Runtime UI of a host: the UiSystem (UiCanvas components -> .ui assets -> widgets) and the glyph atlas it draws with.
struct UiHost {
  ui::GlyphAtlas atlas;
  ui::UiSystem system;
  std::vector<ui::UiSystemEvent> latest;   // what ui_events hands to the script this frame
  explicit UiHost(World& w) : system(w) { system.atlas = &atlas; }
  // Once per frame before the script runs: the events raised since the previous call (input, widgets) become what scripts see.
  void begin_frame() { latest = system.take_events(); }
};

namespace nav { class NavSystem; }
namespace ai { class AISystem; }
class ScriptRuntime;

struct HostState {
  SceneAssets* assets = nullptr;
#ifdef IGNIS_WITH_ASSETS
  AnimationSet anims;
  struct Model {
    uint32_t first = 0, count = 0;  // this model's range in `anims`
    Rig rig;
    std::vector<std::shared_ptr<const gltf::Animation>> clips;
    std::unique_ptr<AnimationController> graph;
  };
  std::vector<Model> models;
  bool autoplay = false;
#endif
  IgnisWorld* cworld = nullptr;
  PhysicsWorld physics;
  MeshColliderSystem mesh_colliders;   // MeshCollider components -> physics shapes (run before every physics update)
  IkSystem ik;   // constraints added through the script ABI, solved after animation
  bool quit = false;
  uint32_t primitive[5] = {kNoAsset, kNoAsset, kNoAsset, kNoAsset, kNoAsset};
  bool collide_gltf = false;
  std::unique_ptr<audio::AudioHost> audio;  // null until host_enable_audio
  std::unique_ptr<VfxHost> vfx;             // null until host_enable_vfx
  std::unique_ptr<UiHost> ui;               // null until host_enable_ui
  nav::NavSystem* nav = nullptr;              // not owned: the runtime's NavSystem, for the nav_* queries and NavAgent control of the script ABI (null = none)
  net::NetSession* net = nullptr;             // not owned: the process's multiplayer session, for the net_* functions of the script ABI (null = offline)
  ScriptRuntime* net_rt = nullptr;            // not owned: receives the RPC / event callbacks of that session
  net::P2PSession* p2p = nullptr;             // not owned: the process's lockstep match, for the p2p_* functions of the script ABI (null = none)
  ai::AISystem* ai = nullptr;                 // not owned: the runtime's AISystem, for the ai_* blackboard / perception functions of the script ABI (null = none)
  GiSystem* gi = nullptr;                     // not owned: the runtime's GiSystem, for the gi_* functions of the script ABI (null = none)
  sky::SkySystem* sky = nullptr;              // not owned: the runtime's SkySystem, for the sky_* / weather_* functions of the script ABI (null = none)
  terrain::TerrainSystem* terrain = nullptr;  // not owned: the runtime's TerrainSystem, for the terrain_* queries of the script ABI (null = none)
  GraphTextures graph_textures;                // material graphs' texture parameters (loaded into `assets`)
  std::map<std::string, uint32_t> graph_files; // .igmat path -> graph index (material_graph_load)
  InputActionMap* input = nullptr;            // not owned: the project's input actions and key states, for input_action / input_key (null = every key up)
  // The BSP tree of the world's brushes for the bsp_* queries: built on first use, again when brushes_signature() changes.
  struct Bsp {
    std::shared_ptr<brush::BspTree> tree;      // null: no brush shows a face
    uint64_t signature = 0;
    bool built = false;
  } bsp;
};

// The BSP tree of hs.cworld's brushes, rebuilt if they changed since the last call (null when no brush shows a face). ignis_run culls with
// this same tree, so a brush change builds it once for both.
std::shared_ptr<const brush::BspTree> host_bsp_tree(HostState& hs);


// Instantiates a glTF into hs.cworld (with colliders when hs.collide_gltf is set), and animation-graph control (the --graph option).
IgnisResult host_load_gltf(HostState& hs, const char* path);
#ifdef IGNIS_WITH_ASSETS
IgnisResult host_load_graph(HostState& hs, uint32_t model, const char* path);
IgnisResult host_set_graph_float(HostState& hs, uint32_t model, const char* name, float v);
#endif

// Creates hs.audio (engine, sound bank, AudioSystem) and registers the audio components in the world's scene schema (so call it before loading scenes
// that use them). The caller drives hs.audio->update(dt) each frame and either opens an audio device or starts the offline capture.
audio::AudioHost& host_enable_audio(HostState& hs, const audio::EngineConfig& cfg = {});

// Creates hs.vfx and registers the ParticleEmitter component in the world's scene schema (call it before loading scenes that use it). The caller runs
// hs.vfx->system.update(dt) after physics + transform propagation, then hs.vfx->build(view, assets) and hands hs.vfx->frame to the renderer.
VfxHost& host_enable_vfx(HostState& hs);
// The same without registering the component (the editor's Document already did): hs.vfx simulates the emitters of `world` and is bound to hs.audio if there is one.
VfxHost& host_attach_vfx(HostState& hs, World& world);

// Creates hs.ui (the UI system with `regular` / `bold` as its theme fonts) and registers the UiCanvas component (call it before loading scenes that use it).
// The caller runs hs.ui->system.update(dt) after the script, then system.build(...) and hands system.frame + atlas to the renderer (docs/UI.md).
UiHost& host_enable_ui(HostState& hs, std::shared_ptr<ui::Font> regular, std::shared_ptr<ui::Font> bold);

// Connects the AI system to the script: the ai_* functions work on `sys`, and `action` nodes the engine does not implement go to the plugin's ignis_script_ai_action.
// `rt` and `sys` must outlive each other's use (call before the first AI update).
void host_bridge_ai(HostState& hs, ai::AISystem& sys, ScriptRuntime& rt);

// Connects a multiplayer session to the script: the net_* functions work on `session`, and its events / RPCs / prediction steps go to the plugin's ignis_script_net_*.
// Call it right after creating the session; both must outlive each other's use.
void host_bridge_net(HostState& hs, net::NetSession& session, ScriptRuntime& rt);

// Connects a peer-to-peer lockstep match to the script: the p2p_* functions work on `session`, and the match drives the plugin's ignis_script_p2p_* (step, checksum,
// save / load for rollback, events). Call it before the session's first update (the plugin's callbacks are installed when the match starts); both must outlive each
// other's use.
void host_bridge_p2p(HostState& hs, net::P2PSession& session, ScriptRuntime& rt);

// Fills `host` with the callbacks; host.user must be set to &hs by the caller (fill_host does it).
void fill_host(IgnisHost& host, HostState& hs);

}  // namespace ignis
