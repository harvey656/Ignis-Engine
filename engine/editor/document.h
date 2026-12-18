// Editor document: a World plus everything the editor edits (assets, selection, undo history), with no UI and no GPU.
//
// Every entity in a document has a Uid (stable across undo, save and load) and a Name and Transform. All mutations go
// through transactions, which are recorded for undo/redo. Transactions refer to entities by uid, never by handle, and
// store component bytes in a "portable" form (Entity-typed fields hold uids), so undoing a delete restores references
// even though the recreated entities get new handles.
//
// Only components that have a scene schema take part in undo, duplication and saving (WorldMatrix is derived and is
// recomputed by update()).
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "render/scene_assets.h"
#include "scene/json.h"
#include "render/scene_view.h"
#include "audio/audio_scene.h"
#include "vfx/vfx_scene.h"
#include "terrain/terrain_scene.h"
#include "terrain/voxel.h"
#include "terrain/water.h"
#include "asset/import_settings.h"
#include "brush/brush_scene.h"
#include "terrain/scatter.h"
#include "sky/sky.h"
#include "terrain/wind.h"
#include "ai/ai_scene.h"
#include "net/replication.h"
#include "nav/nav_scene.h"
#include "scene/scene.h"
#include "scene/transform.h"

namespace ignis::editor {

struct Uid {
  uint64_t value = 0;
};

struct ComponentBlob {
  ComponentId id = kInvalidComponent;
  std::vector<std::byte> bytes;  // portable form
};
// Prefab bookkeeping components (registered by the Document; see docs/EDITOR.md). PrefabInstance marks the root of an instance; PrefabLink marks
// every entity that belongs to an instance: `root` is the instance it is a member of (an instance root nested in a prefab is a member of the
// outer one), `pid` its id inside the prefab file, `removed` / `added` hold name hashes of components this instance removed from / added to it.
struct PrefabInstance { char path[200] = {}; };
struct PrefabLink {
  Entity root;
  uint64_t pid = 0;
  uint32_t removed[4] = {0, 0, 0, 0};
  uint32_t added[4] = {0, 0, 0, 0};
};
// Marks an entity that came from node `node` of the imported glTF number `asset` (index into Document::imported()); lets the animation preview find
// the targets of a clip. Hidden in the inspector.
struct GltfNode { uint32_t asset = 0; int32_t node = -1; };
struct PrefabFieldKey {
  uint64_t pid = 0;
  std::string comp, field;
  bool operator<(const PrefabFieldKey& o) const { return std::tie(pid, comp, field) < std::tie(o.pid, o.comp, o.field); }
  bool operator==(const PrefabFieldKey& o) const { return pid == o.pid && comp == o.comp && field == o.field; }
};
struct PrefabEntity {
  uint64_t pid = 0, parent = 0;  // parent pid, 0 = none
  uint64_t owner = 0, xpid = 0;  // members of a nested instance: pid of that instance's root in this file, and their own pid in its prefab
  std::vector<ComponentBlob> comps;  // portable bytes; Entity fields hold pids
};
struct PrefabTree {
  std::vector<PrefabEntity> ents;  // parents before children; ents[0] is the root
  std::map<uint64_t, std::vector<PrefabFieldKey>> inner_overrides;  // nested instance root pid -> its overrides
  std::string text;                // the file's content (change detection)
};

struct EntitySnapshot {
  uint64_t uid = 0;
  std::vector<ComponentBlob> comps;
};

// A saved editor camera view (View > Bookmarks); stored in the project, not undoable.
struct CameraBookmark {
  std::string name;
  float position[3] = {0, 0, 0};
  float yaw = 0, pitch = 0;
};

// The editable look of a material (the factors and flags; textures are not edited). Plain bytes, so an undo step stores it as before / after.
struct MaterialLook {
  float base_color[4] = {1, 1, 1, 1};
  float emissive[3] = {0, 0, 0};
  float metallic = 0.f, roughness = 0.8f, normal_scale = 1.f, occlusion_strength = 1.f, alpha_cutoff = 0.5f;
  uint32_t alpha = 0;   // MaterialAlpha: 0 opaque, 1 mask, 2 blend
  uint32_t unlit = 0, double_sided = 0;
  int32_t graph = -1;   // material graph (Document::material_graph_files() / SceneAssets::material_graphs), -1: none
  bool operator==(const MaterialLook& o) const;
};
static_assert(sizeof(MaterialLook) == 16 * 4, "MaterialLook must stay free of padding: operator== compares its bytes");
MaterialLook look_of(const MaterialData& m);
void apply_look(const MaterialLook& l, MaterialData* m);

struct Op {
  enum class Kind { Create, Destroy, Set, Add, Remove, Material } kind = Kind::Set;   // Material: `uid` is the material index, before / after its state (encode_material())
  std::vector<EntitySnapshot> snaps;  // Create / Destroy
  uint64_t uid = 0;                   // Set / Add / Remove
  ComponentId comp = kInvalidComponent;
  std::vector<std::byte> before, after;  // Set: both; Add: after; Remove: before
};

struct Transaction {
  std::string label;
  std::vector<Op> ops;
  uint64_t id = 0;
};

struct Hierarchy {
  std::vector<uint64_t> roots;                                 // uids, ordered by uid
  std::unordered_map<uint64_t, std::vector<uint64_t>> children;  // uid -> child uids, ordered by uid
  const std::vector<uint64_t>& kids(uint64_t uid) const {
    static const std::vector<uint64_t> none;
    auto it = children.find(uid);
    return it == children.end() ? none : it->second;
  }
};

class Document {
public:
  Document();
  Document(const Document&) = delete;
  Document& operator=(const Document&) = delete;

  World world;
  SceneSchema schema;
  CoreComponents core{};
  ComponentId uid_comp = kInvalidComponent;
  audio::AudioComponents audio{};  // AudioSource / AudioListener / ReverbZone / ImpactSound
  vfx::VfxComponents vfx{};        // ParticleEmitter
  terrain::TerrainComponents terrain{};
  nav::NavComponents nav{};
  ai::AIComponents ai{};                 // AIAgent / AIPerception / AITarget
  ComponentId net_identity = kInvalidComponent;   // NetIdentity: what the server replicates (docs/NETWORKING.md)
  sky::SkyComponents sky{};              // Sky (time of day, sun / moon / stars, the atmosphere: Lumina)
  terrain::WindComponents wind{};        // Wind (global wind field) and WindDrag (bodies pushed by it)
  terrain::ScatterComponents scatter{};  // Scatter (foliage / rocks placed by rules) and ScatterCell (generated, never saved)
  terrain::WaterComponents water{};      // Water (a wave-animated surface with a baked shoreline) and WaterSurface (generated, never saved)
  ::ignis::brush::BrushComponents brush{};  // Brush (a convex CSG solid for level blockout) and BrushSurface (generated, never saved)
  terrain::VoxelComponents voxel{};      // VoxelTerrain (a block volume) and VoxelChunk (generated, never saved)  // Terrain (a heightfield the editor sculpts) and TerrainChunk (its generated entities, never saved)
  ComponentId gltf_node_comp = kInvalidComponent;
  ComponentId prefab_link_comp = kInvalidComponent, prefab_instance_comp = kInvalidComponent;

  // ---- assets ------------------------------------------------------------------------------------------------------------
  // Meshes/materials/textures every entity can reference by index: the built-ins first (see kBuiltin*), then glTF files
  // in import order. Append-only while a document is open; new_project()/load_project() rebuild them.
  SceneAssets assets;
  // Rendering environment (procedural sky + ambient). Saved with the project; edits are not undoable but mark it dirty.
  Environment environment;
  void environment_changed() { env_dirty_ = true; }
  void mark_modified() { env_dirty_ = true; }  // something outside the undo history changed (terrain sculpting): the project counts as unsaved
  // Bumps whenever the world was emptied and rebuilt (new / open / stop simulation): generated entities from before are gone.
  uint64_t world_epoch() const { return world_epoch_; }
  // HDR environment (image-based lighting): loads a Radiance .hdr and points environment.map at it; the file path is saved
  // with the project. Returns false (and sets *error) if the file cannot be read; the previous map stays.
  bool set_environment_map(const std::string& path, std::string* error = nullptr);
  void clear_environment_map();
  const std::string& environment_map_path() const { return env_map_path_; }
  std::vector<std::string> mesh_names;  // parallel to assets.meshes
  // One imported model file. It holds a fixed run of slots in each asset list (meshes, materials, textures); scenes refer to assets by their index, so
  // the runs never move. A reimport that brings fewer items pads the run (empty mesh, default material, white texture); one that brings more fills
  // the run and leaves the rest out, unless the file is the last import (then its run grows). The counts are saved with the project.
  struct ImportedAsset {
    std::string path;
    uint32_t mesh_base = 0, material_base = 0, texture_base = 0;
    uint32_t meshes = 0, materials = 0, textures = 0;
    ImportSettings settings;       // what it was imported with (asset/import_settings.h: the file's .import.json sidecar)
  };
  const std::vector<ImportedAsset>& imported() const { return imported_; }
  uint64_t assets_revision() const { return assets_revision_; }  // bumps when assets changed (renderers must sync/reset)
  static constexpr uint32_t kBuiltinCube = 0, kBuiltinSphere = 1, kBuiltinPlane = 2, kBuiltinMeshCount = 3;

  // ---- lookup ------------------------------------------------------------------------------------------------------------
  Entity find(uint64_t uid) const;
  uint64_t uid_of(Entity e) const;
  bool exists(uint64_t uid) const { return find(uid).valid(); }
  std::string name_of(uint64_t uid) const;
  uint64_t parent_of(uint64_t uid) const;  // 0 = root
  bool is_descendant(uint64_t uid, uint64_t ancestor) const;
  std::vector<uint64_t> all_uids() const;  // ordered by uid
  Hierarchy hierarchy() const;
  // Schema-registered components on the entity, excluding bookkeeping (Uid, WorldMatrix).
  std::vector<ComponentId> components_of(uint64_t uid) const;
  // Schema-registered components the entity does not have yet, excluding bookkeeping and Parent.
  std::vector<ComponentId> addable_components(uint64_t uid) const;

  // ---- selection (not part of undo) ------------------------------------------------------------------------------------
  const std::vector<uint64_t>& selection() const { return selection_; }
  uint64_t primary() const { return selection_.empty() ? 0 : selection_.back(); }
  bool is_selected(uint64_t uid) const;
  void select(uint64_t uid, bool additive = false);  // additive toggles; 0 clears (when not additive)
  void select_only(const std::vector<uint64_t>& uids);
  void clear_selection() { selection_.clear(); }

  // ---- edits (each is one undo step, or part of the open edit session) -------------------------------------------------------
  uint64_t create_entity(const std::string& name, uint64_t parent = 0, const Transform* transform = nullptr);
  uint64_t create_mesh_entity(const std::string& name, uint32_t mesh, uint64_t parent = 0, const Transform* transform = nullptr);
  uint64_t create_light_entity(const std::string& name, LightType type, uint64_t parent = 0, const Transform* transform = nullptr);
  uint64_t create_camera_entity(const std::string& name, uint64_t parent = 0, const Transform* transform = nullptr);
  void destroy(const std::vector<uint64_t>& uids);                // with all descendants; references to them are cleared
  std::vector<uint64_t> duplicate(const std::vector<uint64_t>&);  // copies subtrees next to their originals; returns the new roots
  // Clipboard: the subtrees of `uids` as text (JSON, components by name). paste() creates them under `parent` as one undo step and returns the
  // new roots; it works across documents: meshes are matched by name, references to entities outside the copied set survive only when
  // pasting back into the document they came from (and the target still exists), and unknown components are skipped. On a bad text it
  // returns {} and sets *error.
  std::string copy_text(const std::vector<uint64_t>& uids) const;
  std::vector<uint64_t> paste_text(const std::string& text, uint64_t parent = 0, std::string* error = nullptr);
  // ---- prefabs ----------------------------------------------------------------------------------------------------------------------
  // A prefab is a subtree saved to a file (JSON). An instance is a copy of it in the scene that stays linked: edits to the prefab file
  // (apply_instance / reload_prefabs) reach every instance except where the instance overrides a field (per field), added or removed a
  // component, or added child entities. Prefabs may contain instances of other prefabs. Entities that belong to an instance cannot be deleted
  // or reparented on their own (unpack first, or edit the prefab). Every function here is one undo step.
  // Saves the subtree under `root` as a prefab file and turns it into an instance of it. Returns false (and sets *error) when `root`
  // is already an instance root or the file cannot be written.
  bool make_prefab(uint64_t root, const std::string& path, std::string* error = nullptr);
  uint64_t instantiate_prefab(const std::string& path, uint64_t parent = 0, const Transform* transform = nullptr, std::string* error = nullptr);
  uint64_t instance_of(uint64_t uid) const;  // the instance root the entity is a member of (0: none); an instance root nested in another is a member of the outer one
  bool is_prefab_root(uint64_t uid) const;   // carries PrefabInstance
  std::string prefab_path(uint64_t root) const;
  bool is_overridden(uint64_t uid, ComponentId comp, const std::string& field) const;
  bool component_overridden(uint64_t uid, ComponentId comp) const;  // any field overridden, or added / removed relative to the prefab
  std::vector<PrefabFieldKey> overrides(uint64_t root) const;  // of one instance: fields (of its direct members) that differ from the prefab
  std::vector<PrefabFieldKey> entity_overrides(uint64_t uid) const;  // the same for one member entity
  std::vector<ComponentId> removed_components(uint64_t uid) const;  // components of the prefab this member lacks (removed by the instance)
  bool revert_field(uint64_t uid, ComponentId comp, const std::string& field);
  bool revert_component(uint64_t uid, ComponentId comp);
  bool revert_instance(uint64_t root);  // all overrides, added/removed components and added children
  bool apply_instance(uint64_t root, std::string* error = nullptr);  // writes the instance into its prefab file; other instances update
  bool unpack(uint64_t root);          // cuts the links of one instance (nested instances stay instances)
  // Re-reads prefab files that changed on disk and updates their instances. *report gets a one-line summary (and problems).
  size_t reload_prefabs(std::string* report = nullptr);
  bool can_modify_structure(uint64_t uid, std::string* why = nullptr) const;  // false for entities that belong to a prefab instance (and are not its root)

  bool reparent(uint64_t uid, uint64_t new_parent, bool keep_world = true, std::string* why = nullptr);
  void set_name(uint64_t uid, const std::string& name);
  // Whole-component write from live bytes (Entity fields hold live handles). No-op (false) if nothing changed.
  bool set_component(uint64_t uid, ComponentId comp, const void* live_bytes);
  // Material editing (undoable, saved in the project as overrides of what the imported files / built-ins say). The renderers read the factors every frame, so no sync is needed.
  bool set_material_look(uint32_t index, const MaterialLook& look);   // false for a bad index or no change
  // Material instances (docs/MATERIALS.md#instances): one parameter of the graph a material uses, for that material only (undoable, a drag
  // in an edit session is one step; saved in the project by parameter name). False for a bad material / name, a material without a graph,
  // or no change. A texture parameter takes an image path ("" = the graph's default); the editor's GraphTextures loads it.
  bool set_material_param(uint32_t index, const std::string& name, const float v[4]);
  bool set_material_texture(uint32_t index, const std::string& name, const std::string& path);
  bool reset_material_params(uint32_t index);   // every parameter back to the graph's defaults
  std::vector<CameraBookmark> bookmarks;   // saved with the project ("bookmarks"); edit through add_bookmark / remove_bookmark so the project counts as modified
  void add_bookmark(const CameraBookmark& b) { bookmarks.push_back(b); env_dirty_ = true; }
  void remove_bookmark(size_t i) { if (i < bookmarks.size()) { bookmarks.erase(bookmarks.begin() + std::ptrdiff_t(i)); env_dirty_ = true; } }
  size_t material_overrides() const;                                   // materials that differ from what loading produced
  // ---- material graphs (docs/MATERIALS.md) ----------------------------------------------------------------------------------------
  // Node graphs kept in .igmat files; assets.material_graphs holds their compiled forms in the same order, and materials point at them by
  // index (MaterialLook::graph, undoable like every material edit). Graph edits themselves are not undoable here (the graph editor keeps
  // its own history) but mark the project modified; save_project() also writes every graph changed since it was last saved. The project
  // file lists the graphs ("material_graphs", paths relative to it); a graph that fails to load stays in the list (empty) with a warning.
  struct GraphFile { std::string path; matgraph::Graph graph; bool modified = false; };
  const std::vector<GraphFile>& material_graph_files() const { return graphs_; }
  uint32_t add_material_graph(const std::string& path, const matgraph::Graph& g);   // a new (unsaved) graph; returns its index
  // Loads a .igmat file; a file already open returns its index. False (and *error) when it cannot be read.
  bool open_material_graph(const std::string& path, uint32_t* index, std::string* error = nullptr);
  bool set_material_graph(uint32_t index, const matgraph::Graph& g);   // recompiles it; false for a bad index or while simulating
  bool save_material_graph(uint32_t index, const std::string& path = "", std::string* error = nullptr);   // path "": its own
  bool add_component(uint64_t uid, ComponentId comp);  // zeroed, except Entity fields which become invalid
  bool remove_component(uint64_t uid, ComponentId comp);
  // Group the edits made between begin_edit and end_edit into one undo step (e.g. while dragging a slider).
  // Repeated writes to the same component of the same entity collapse into one.
  void begin_edit(const std::string& label);
  void end_edit();
  bool in_edit() const { return session_active_; }

  bool can_undo() const { return !undo_.empty() && !session_active_ && !sim_active_; }
  bool can_redo() const { return !redo_.empty() && !session_active_ && !sim_active_; }
  std::string undo_label() const { return undo_.empty() ? "" : undo_.back().label; }
  std::string redo_label() const { return redo_.empty() ? "" : redo_.back().label; }
  void undo();
  void redo();
  bool dirty() const;
  size_t undo_depth() const { return undo_.size(); }
  // Forgets all undo/redo steps and marks the current state as saved.
  void clear_history();

  // Recomputes world matrices (call once per frame before rendering / picking / gizmos).
  void update(JobSystem* jobs = nullptr);

  // ---- simulation ------------------------------------------------------------------------------------------------------------------------
  // Play-in-editor support: begin_simulation() remembers every entity (uids included) and locks the document, so the caller can let a physics
  // world (or anything else) modify the live World directly; end_simulation() puts the scene back exactly as it was (same uids, same bytes,
  // same selection). While simulating every edit, undo and redo is ignored. The undo history is untouched.
  bool simulating() const { return sim_active_ && !sim_preview_; }
  // True while the document is locked for a simulation or an animation preview (begin_simulation(true)); edits, undo and saving are refused.
  bool locked() const { return sim_active_; }
  void begin_simulation(bool preview = false);  // preview: an animation preview session (simulating() stays false)
  void end_simulation();
  void assets_changed() { ++assets_revision_; }  // after code outside the document appended meshes / materials
  void drop_dead_entities();                     // forgets entities somebody destroyed behind the document's back (a script)

  // ---- projects ------------------------------------------------------------------------------------------------------------
  // JSON file: {"format":"ignis-project","version":1,"assets":[{"type":"gltf","path":...}],"scene":{...}}. Asset paths are
  // stored relative to the project file when possible.
  void new_project();
  bool load_project(const std::string& path, std::string* error = nullptr);  // on failure the document is unchanged
  bool save_project(const std::string& path, std::string* error = nullptr);
  const std::string& project_path() const { return project_path_; }
  // Script plugin (.so / .dll) that Simulate runs; saved with the project (relative to it when possible). Not undoable; marks the project changed.
  const std::string& script_path() const { return script_path_; }
  void set_script_path(const std::string& p);
  const std::vector<std::string>& warnings() const { return warnings_; }
  // Loads a .gltf/.glb into the asset table (once per path) and instantiates it under a new root entity named after the
  // file (placed by `transform` when given). One undo step (the assets stay loaded). Returns the root's uid, 0 on failure.
  uint64_t import_gltf(const std::string& path, uint64_t parent = 0, std::string* error = nullptr, const Transform* transform = nullptr);
  // Reads imported file `index` again with its current import settings and replaces its meshes, materials and textures in place (see ImportedAsset);
  // entities keep pointing at the same slots, and material edits made in the editor are kept on the properties they changed. Not undoable (like a load);
  // the generated assets at the end of the lists must be taken away first (as for an import). `report` gets a one-line summary.
  bool reimport(size_t index, std::string* error = nullptr, std::string* report = nullptr);
  // The import of a file (absolute or relative path), or -1.
  int find_import(const std::string& path) const;

private:
  void reset_world();
  void rebuild_uid_map();
  EntitySnapshot snapshot(Entity e) const;
  void to_portable(ComponentId comp, std::byte* bytes) const;   // live -> portable, in place
  void from_portable(ComponentId comp, std::byte* bytes) const; // portable -> live, in place
  std::vector<std::byte> portable_bytes(Entity e, ComponentId comp) const;
  std::vector<std::byte> default_component(ComponentId comp) const;  // portable bytes of a fresh component
  uint64_t create_impl(const std::string& name, uint64_t parent, const Transform* t, std::vector<ComponentBlob> extra);
  void apply(const Op& op);
  void revert(const Op& op);
  void apply_create(const std::vector<EntitySnapshot>& snaps);
  void apply_destroy(const std::vector<EntitySnapshot>& snaps);
  void exec(Transaction tx);         // apply every op, then record
  void record_done(Transaction tx);  // already applied: record only (merged into the open session if any)
  void push_undo(Transaction tx);
  void prune_selection();
  void null_references_to(const std::vector<uint64_t>& dead, Transaction& tx) const;
  void finish_loaded(const std::vector<Entity>& fresh);

  struct SimState { std::vector<EntitySnapshot> snaps; std::vector<uint64_t> selection; uint64_t next_uid = 1; };
  SimState sim_;
  bool sim_active_ = false, sim_preview_ = false;
  uint64_t token_ = 0;  // identifies this document in clipboard text
  // prefab internals (prefab.cpp)
  struct PrefabCtx;
  std::map<std::string, PrefabTree> prefab_cache_;
  bool in_prefab_op_ = false;  // suppresses added/removed-component bookkeeping while the prefab code edits components itself
  std::map<uint64_t, std::vector<PrefabFieldKey>> loaded_overrides_;  // from the project file, consumed after loading
  std::string prefab_abs(const std::string& path) const;
  std::string prefab_rel(const std::string& path) const;
  const PrefabTree* prefab_tree(const std::string& path, std::string* error);
  void sync_link_hashes(uint64_t uid);
  void reconcile_prefab(uint64_t root, const PrefabTree& tree, const std::set<PrefabFieldKey>& keep);
  void resolve_loaded_prefabs();
  json::Value prefab_overrides_json() const;
  std::unordered_map<uint64_t, Entity> by_uid_;
  uint64_t next_uid_ = 1;
  std::vector<uint64_t> selection_;
  std::vector<Transaction> undo_, redo_;
  Transaction session_;
  bool session_active_ = false;
  uint64_t next_tx_id_ = 1, saved_tx_id_ = 0;
  bool env_dirty_ = false;
  std::vector<GraphFile> graphs_;   // parallel to assets.material_graphs
  void material_op(uint32_t index, std::vector<std::byte> before, std::vector<std::byte> after);
  std::map<uint32_t, MaterialLook> material_baseline_;   // material index -> its look before the first edit (what the files say)
  uint64_t world_epoch_ = 0;
  std::shared_ptr<EnvironmentMap> env_map_;
  std::string env_map_path_;
  uint64_t assets_revision_ = 1;
  std::vector<ImportedAsset> imported_;
  std::string project_path_;
  std::string script_path_;
  std::vector<std::string> warnings_;
};

}  // namespace ignis::editor
