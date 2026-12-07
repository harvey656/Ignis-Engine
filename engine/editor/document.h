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
#include <string>
#include <unordered_map>
#include <vector>

#include "render/scene_assets.h"
#include "render/scene_view.h"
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
struct EntitySnapshot {
  uint64_t uid = 0;
  std::vector<ComponentBlob> comps;
};

struct Op {
  enum class Kind { Create, Destroy, Set, Add, Remove } kind = Kind::Set;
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

  // ---- assets ------------------------------------------------------------------------------------------------------------
  // Meshes/materials/textures every entity can reference by index: the built-ins first (see kBuiltin*), then glTF files
  // in import order. Append-only while a document is open; new_project()/load_project() rebuild them.
  SceneAssets assets;
  // Rendering environment (procedural sky + ambient). Saved with the project; edits are not undoable but mark it dirty.
  Environment environment;
  void environment_changed() { env_dirty_ = true; }
  // HDR environment (image-based lighting): loads a Radiance .hdr and points environment.map at it; the file path is saved
  // with the project. Returns false (and sets *error) if the file cannot be read; the previous map stays.
  bool set_environment_map(const std::string& path, std::string* error = nullptr);
  void clear_environment_map();
  const std::string& environment_map_path() const { return env_map_path_; }
  std::vector<std::string> mesh_names;  // parallel to assets.meshes
  struct ImportedAsset { std::string path; uint32_t mesh_base = 0; };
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
  bool reparent(uint64_t uid, uint64_t new_parent, bool keep_world = true, std::string* why = nullptr);
  void set_name(uint64_t uid, const std::string& name);
  // Whole-component write from live bytes (Entity fields hold live handles). No-op (false) if nothing changed.
  bool set_component(uint64_t uid, ComponentId comp, const void* live_bytes);
  bool add_component(uint64_t uid, ComponentId comp);  // zeroed, except Entity fields which become invalid
  bool remove_component(uint64_t uid, ComponentId comp);
  // Group the edits made between begin_edit and end_edit into one undo step (e.g. while dragging a slider).
  // Repeated writes to the same component of the same entity collapse into one.
  void begin_edit(const std::string& label);
  void end_edit();
  bool in_edit() const { return session_active_; }

  bool can_undo() const { return !undo_.empty() && !session_active_; }
  bool can_redo() const { return !redo_.empty() && !session_active_; }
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

  // ---- projects ------------------------------------------------------------------------------------------------------------
  // JSON file: {"format":"ignis-project","version":1,"assets":[{"type":"gltf","path":...}],"scene":{...}}. Asset paths are
  // stored relative to the project file when possible.
  void new_project();
  bool load_project(const std::string& path, std::string* error = nullptr);  // on failure the document is unchanged
  bool save_project(const std::string& path, std::string* error = nullptr);
  const std::string& project_path() const { return project_path_; }
  const std::vector<std::string>& warnings() const { return warnings_; }
  // Loads a .gltf/.glb into the asset table (once per path) and instantiates it under a new root entity named after the
  // file. One undo step (the assets stay loaded). Returns the root's uid, 0 on failure.
  uint64_t import_gltf(const std::string& path, uint64_t parent = 0, std::string* error = nullptr);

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

  uint64_t token_ = 0;  // identifies this document in clipboard text
  std::unordered_map<uint64_t, Entity> by_uid_;
  uint64_t next_uid_ = 1;
  std::vector<uint64_t> selection_;
  std::vector<Transaction> undo_, redo_;
  Transaction session_;
  bool session_active_ = false;
  uint64_t next_tx_id_ = 1, saved_tx_id_ = 0;
  bool env_dirty_ = false;
  std::shared_ptr<EnvironmentMap> env_map_;
  std::string env_map_path_;
  uint64_t assets_revision_ = 1;
  std::vector<ImportedAsset> imported_;
  std::string project_path_;
  std::vector<std::string> warnings_;
};

}  // namespace ignis::editor
