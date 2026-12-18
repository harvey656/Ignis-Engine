#include "../ui/ui_scene.h"
#include "editor/document.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include "asset/gltf.h"
#include "scene/json.h"
#include "asset/image.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#include "asset/import_settings.h"

namespace ignis::editor {

namespace {
// A material's undoable state: its look, then its graph instance values (parameter block, texture overrides).
std::vector<std::byte> encode_material(const MaterialLook& l, const MaterialData& m) {
  std::vector<std::byte> b(sizeof l);
  std::memcpy(b.data(), &l, sizeof l);
  auto put = [&](const void* p, size_t n) { const size_t o = b.size(); b.resize(o + n); std::memcpy(b.data() + o, p, n); };
  const uint32_t np = uint32_t(m.graph_params.size()), nt = uint32_t(m.graph_textures.size());
  put(&np, 4);
  if (np) put(m.graph_params.data(), np * 4);
  put(&nt, 4);
  for (const auto& [k, v] : m.graph_textures) { const uint32_t a = uint32_t(k.size()), c = uint32_t(v.size()); put(&a, 4); put(k.data(), a); put(&c, 4); put(v.data(), c); }
  return b;
}
bool decode_material(const std::vector<std::byte>& b, MaterialLook* l, std::vector<float>* params, std::map<std::string, std::string>* tex) {
  if (b.size() < sizeof *l) return false;
  std::memcpy(l, b.data(), sizeof *l);
  size_t o = sizeof *l;
  auto u32 = [&](uint32_t* v) { if (o + 4 > b.size()) return false; std::memcpy(v, b.data() + o, 4); o += 4; return true; };
  params->clear(); tex->clear();
  uint32_t np = 0, nt = 0;
  if (o == b.size()) return true;   // a look alone
  if (!u32(&np) || o + size_t(np) * 4 > b.size()) return false;
  params->resize(np);
  if (np) std::memcpy(params->data(), b.data() + o, size_t(np) * 4);
  o += size_t(np) * 4;
  if (!u32(&nt)) return false;
  for (uint32_t i = 0; i < nt; ++i) {
    uint32_t a = 0, c = 0;
    if (!u32(&a) || o + a > b.size()) return false;
    std::string k(reinterpret_cast<const char*>(b.data() + o), a); o += a;
    if (!u32(&c) || o + c > b.size()) return false;
    (*tex)[k] = std::string(reinterpret_cast<const char*>(b.data() + o), c); o += c;
  }
  return true;
}
}  // namespace

namespace fs = std::filesystem;

static_assert(sizeof(Entity) == 8, "portable snapshots store a uid in the bytes of an Entity");

namespace {
constexpr size_t kMaxUndo = 256;

void fit_name(const std::string& in, Name& out) {
  std::memset(out.text, 0, sizeof out.text);
  size_t n = std::min(in.size(), sizeof(out.text) - 1);
  while (n > 0 && n < in.size() && (uint8_t(in[n]) & 0xC0) == 0x80) --n;  // don't cut a UTF-8 sequence
  std::memcpy(out.text, in.data(), n);
}

template <class T>
std::vector<std::byte> bytes_of(const T& v) {
  std::vector<std::byte> b(sizeof(T));
  std::memcpy(b.data(), &v, sizeof(T));
  return b;
}

void make_builtin(SceneAssets& a, std::vector<std::string>& names) {
  a = SceneAssets{};
  names.clear();
  MaterialData def;
  def.base_color[0] = def.base_color[1] = def.base_color[2] = 0.8f;
  a.materials.push_back(def);
  const uint8_t c0[4] = {200, 200, 200, 255}, c1[4] = {120, 120, 130, 255};
  a.textures.push_back(make_checker_texture(64, 8, c0, c1));
  MaterialData checker;
  checker.texture = 0;
  a.materials.push_back(checker);
  a.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 0));
  a.meshes.push_back(make_sphere_mesh(0.5f, 32, 0));
  a.meshes.push_back(make_plane_mesh(10.f, 10.f, 10.f, 1));
  names = {"Cube", "Sphere", "Plane"};
}

std::string mesh_label(const gltf::Mesh& m, const std::string& stem, size_t i) {
  return m.name.empty() ? stem + " mesh " + std::to_string(i) : m.name;
}

// What fills an import's slot when the file no longer has that item: a mesh with no submeshes (draws nothing), the default material, a white texel.
MeshData placeholder_mesh() {
  MeshData m;
  m.vertices.resize(3);
  m.indices = {0, 0, 0};
  return m;
}
TextureData placeholder_texture() {
  const uint8_t px[4] = {255, 255, 255, 255};
  return make_texture(px, 1, 1, true);
}

// After an import's runs were cut short: references past them fall back (submesh materials to the default material, material textures to none).
void clamp_import_refs(SceneAssets& a, const Document::ImportedAsset& r) {
  for (uint32_t i = 0; i < r.meshes && r.mesh_base + i < a.meshes.size(); ++i)
    for (SubMesh& sm : a.meshes[r.mesh_base + i].submeshes)
      if (sm.material != kNoAsset && sm.material >= r.material_base + r.materials) sm.material = 0;
  for (uint32_t i = 0; i < r.materials && r.material_base + i < a.materials.size(); ++i) {
    MaterialData& m = a.materials[r.material_base + i];
    for (int* t : {&m.texture, &m.mr_texture, &m.normal_texture, &m.occlusion_texture, &m.emissive_texture, &m.detail_texture, &m.splat_texture})
      if (*t >= 0 && uint32_t(*t) >= r.texture_base + r.textures) *t = -1;
    for (int* t : {&m.splat_texture2, &m.layers[0].albedo, &m.layers[0].normal, &m.layers[1].albedo, &m.layers[1].normal, &m.layers[2].albedo, &m.layers[2].normal,
                   &m.layers[3].albedo, &m.layers[3].normal, &m.layers[4].albedo, &m.layers[4].normal, &m.layers[5].albedo, &m.layers[5].normal,
                   &m.layers[6].albedo, &m.layers[6].normal, &m.layers[7].albedo, &m.layers[7].normal})
      if (*t >= 0 && uint32_t(*t) >= r.texture_base + r.textures) *t = -1;
  }
}

// The import just appended at the end of `a` (its bases set in `r`) takes `reserve` slots of each kind (0: what the file has): fewer items are padded,
// more are cut unless `may_grow`. Sets r's counts; returns true when something was cut.
bool fit_appended_import(SceneAssets& a, Document::ImportedAsset& r, const uint32_t reserve[3], bool may_grow) {
  const uint32_t have[3] = {uint32_t(a.meshes.size()) - r.mesh_base, uint32_t(a.materials.size()) - r.material_base, uint32_t(a.textures.size()) - r.texture_base};
  uint32_t fin[3];
  bool cut = false;
  for (int k = 0; k < 3; ++k) {
    const uint32_t want = reserve[k] ? reserve[k] : have[k];
    fin[k] = have[k] > want && may_grow ? have[k] : want;
    cut |= have[k] > fin[k];
  }
  a.meshes.resize(r.mesh_base + std::min(have[0], fin[0]));
  a.materials.resize(r.material_base + std::min(have[1], fin[1]));
  a.textures.resize(r.texture_base + std::min(have[2], fin[2]));
  while (a.meshes.size() < r.mesh_base + fin[0]) a.meshes.push_back(placeholder_mesh());
  while (a.materials.size() < r.material_base + fin[1]) a.materials.push_back(MaterialData{});
  while (a.textures.size() < r.texture_base + fin[2]) a.textures.push_back(placeholder_texture());
  r.meshes = fin[0];
  r.materials = fin[1];
  r.textures = fin[2];
  if (cut) clamp_import_refs(a, r);
  return cut;
}

// A material edit kept across a reimport: every property the user changed (cur differs from what the file said, old) wins over the file's new value.
MaterialLook merge_look(const MaterialLook& old_base, const MaterialLook& cur, const MaterialLook& new_base) {
  MaterialLook out = new_base;
  for (int i = 0; i < 4; ++i) if (cur.base_color[i] != old_base.base_color[i]) out.base_color[i] = cur.base_color[i];
  for (int i = 0; i < 3; ++i) if (cur.emissive[i] != old_base.emissive[i]) out.emissive[i] = cur.emissive[i];
  if (cur.metallic != old_base.metallic) out.metallic = cur.metallic;
  if (cur.roughness != old_base.roughness) out.roughness = cur.roughness;
  if (cur.normal_scale != old_base.normal_scale) out.normal_scale = cur.normal_scale;
  if (cur.occlusion_strength != old_base.occlusion_strength) out.occlusion_strength = cur.occlusion_strength;
  if (cur.alpha_cutoff != old_base.alpha_cutoff) out.alpha_cutoff = cur.alpha_cutoff;
  if (cur.alpha != old_base.alpha) out.alpha = cur.alpha;
  if (cur.unlit != old_base.unlit) out.unlit = cur.unlit;
  if (cur.double_sided != old_base.double_sided) out.double_sided = cur.double_sided;
  return out;
}
}  // namespace

namespace {
uint64_t next_doc_token() { static uint64_t t = 0; return ++t; }
}  // namespace

Document::Document() {
  token_ = next_doc_token();
  core = register_core_components(world, schema);
  audio = audio::register_audio_components(world, schema);
  vfx = vfx::register_vfx_components(world, schema);
  terrain = terrain::register_terrain_components(world, schema);
  voxel = terrain::register_voxel_components(world, schema);
  water = terrain::register_water_components(world, schema);
  brush = ::ignis::brush::register_brush_components(world, schema);
  scatter = terrain::register_scatter_components(world, schema);
  wind = terrain::register_wind_components(world, schema);
  sky = sky::register_sky_components(world, schema);
  nav = nav::register_nav_components(world, schema);
  ai = ai::register_ai_components(world, schema);
  net_identity = net::register_net_components(world, schema);
  ui::register_ui_components(world, schema);  // scenes with UiCanvas load (the canvas is a data component here; the designer edits its asset)
  uid_comp = schema.add<Uid>(world, "Uid", {{"value", FieldType::U64, 0}});
  prefab_instance_comp = schema.add<PrefabInstance>(world, "PrefabInstance", {{"path", FieldType::String, offsetof(PrefabInstance, path), uint32_t(sizeof(PrefabInstance::path))}});
  prefab_link_comp = schema.add<PrefabLink>(world, "PrefabLink",
      {{"root", FieldType::Entity, offsetof(PrefabLink, root)}, {"pid", FieldType::U64, offsetof(PrefabLink, pid)},
       {"removed", FieldType::U32, offsetof(PrefabLink, removed), 4}, {"added", FieldType::U32, offsetof(PrefabLink, added), 4}});
  gltf_node_comp = schema.add<GltfNode>(world, "GltfNode", {{"asset", FieldType::U32, offsetof(GltfNode, asset)}, {"node", FieldType::I32, offsetof(GltfNode, node)}});
  make_builtin(assets, mesh_names);
}

// ---- lookup ----------------------------------------------------------------------------------------------------------------
Entity Document::find(uint64_t uid) const {
  auto it = by_uid_.find(uid);
  return it == by_uid_.end() ? Entity{} : it->second;
}

uint64_t Document::uid_of(Entity e) const {
  if (!e.valid() || !world.alive(e)) return 0;
  auto* w = const_cast<World*>(&world);
  auto* u = static_cast<Uid*>(w->get_raw(e, uid_comp));
  return u ? u->value : 0;
}

std::string Document::name_of(uint64_t uid) const {
  Entity e = find(uid);
  if (!e.valid()) return {};
  auto* n = static_cast<Name*>(const_cast<World&>(world).get_raw(e, core.name));
  if (!n) return {};
  return std::string(n->text, strnlen(n->text, sizeof n->text));
}

uint64_t Document::parent_of(uint64_t uid) const {
  Entity e = find(uid);
  if (!e.valid()) return 0;
  auto* p = static_cast<Parent*>(const_cast<World&>(world).get_raw(e, core.parent));
  if (!p) return 0;
  uint64_t pu = uid_of(p->entity);
  return exists(pu) ? pu : 0;
}

bool Document::is_descendant(uint64_t uid, uint64_t ancestor) const {
  if (ancestor == 0) return false;
  uint64_t cur = parent_of(uid);
  for (size_t guard = 0; cur != 0 && guard < 100000; ++guard) {
    if (cur == ancestor) return true;
    cur = parent_of(cur);
  }
  return false;
}

std::vector<uint64_t> Document::all_uids() const {
  std::vector<uint64_t> v;
  v.reserve(by_uid_.size());
  for (auto& kv : by_uid_) v.push_back(kv.first);
  std::sort(v.begin(), v.end());
  return v;
}

Hierarchy Document::hierarchy() const {
  Hierarchy h;
  for (uint64_t u : all_uids()) {
    uint64_t p = parent_of(u);
    if (p == 0) h.roots.push_back(u);
    else h.children[p].push_back(u);
  }
  return h;
}

std::vector<ComponentId> Document::components_of(uint64_t uid) const {
  std::vector<ComponentId> out;
  Entity e = find(uid);
  if (!e.valid()) return out;
  for (ComponentId c : world.components_of(e))
    if (c != uid_comp && c != gltf_node_comp && c != prefab_link_comp && c != prefab_instance_comp && c != core.world_matrix && schema.fields(c)) out.push_back(c);
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<ComponentId> Document::addable_components(uint64_t uid) const {
  std::vector<ComponentId> out;
  Entity e = find(uid);
  if (!e.valid()) return out;
  for (ComponentId c = 0; c < world.component_count(); ++c)
    if (c != uid_comp && c != gltf_node_comp && c != prefab_link_comp && c != prefab_instance_comp && c != core.parent && c != core.world_matrix && schema.fields(c) && !world.has_raw(e, c)) out.push_back(c);
  return out;
}

// ---- selection ---------------------------------------------------------------------------------------------------------------
bool Document::is_selected(uint64_t uid) const { return std::find(selection_.begin(), selection_.end(), uid) != selection_.end(); }

void Document::select(uint64_t uid, bool additive) {
  if (uid == 0 || !exists(uid)) {
    if (!additive) selection_.clear();
    return;
  }
  auto it = std::find(selection_.begin(), selection_.end(), uid);
  if (additive) {
    if (it != selection_.end()) selection_.erase(it);
    else selection_.push_back(uid);
  } else {
    selection_.assign(1, uid);
  }
}

void Document::select_only(const std::vector<uint64_t>& uids) {
  selection_.clear();
  for (uint64_t u : uids)
    if (exists(u) && !is_selected(u)) selection_.push_back(u);
}

void Document::prune_selection() {
  selection_.erase(std::remove_if(selection_.begin(), selection_.end(), [&](uint64_t u) { return !exists(u); }), selection_.end());
}

// ---- portable conversion -----------------------------------------------------------------------------------------------
void Document::to_portable(ComponentId comp, std::byte* bytes) const {
  const auto* fields = schema.fields(comp);
  if (!fields) return;
  for (const FieldDesc& f : *fields) {
    if (f.type != FieldType::Entity) continue;
    for (uint32_t k = 0; k < f.count; ++k) {
      Entity e;
      std::memcpy(&e, bytes + f.offset + size_t(k) * 8, 8);
      uint64_t u = uid_of(e);
      std::memcpy(bytes + f.offset + size_t(k) * 8, &u, 8);
    }
  }
}

void Document::from_portable(ComponentId comp, std::byte* bytes) const {
  const auto* fields = schema.fields(comp);
  if (!fields) return;
  for (const FieldDesc& f : *fields) {
    if (f.type != FieldType::Entity) continue;
    for (uint32_t k = 0; k < f.count; ++k) {
      uint64_t u;
      std::memcpy(&u, bytes + f.offset + size_t(k) * 8, 8);
      Entity e = find(u);
      std::memcpy(bytes + f.offset + size_t(k) * 8, &e, 8);
    }
  }
}

std::vector<std::byte> Document::portable_bytes(Entity e, ComponentId comp) const {
  const uint32_t size = world.info(comp).size;
  std::vector<std::byte> b(size);
  const void* src = const_cast<World&>(world).get_raw(e, comp);
  if (src && size) std::memcpy(b.data(), src, size);
  to_portable(comp, b.data());
  return b;
}

std::vector<std::byte> Document::default_component(ComponentId comp) const {
  if (comp == core.transform) return bytes_of(Transform{});
  if (comp == core.camera) return bytes_of(Camera{});
  if (comp == core.mesh_renderer) return bytes_of(MeshRenderer{});
  if (comp == core.light) return bytes_of(Light{});
  if (comp == core.name) { Name n; fit_name("Entity", n); return bytes_of(n); }
  if (const auto* def = schema.defaults(comp); def && def->size() == world.info(comp).size) {  // the component's C++ defaults (Collider layer / mask, RigidBody mass, ...)
    bool has_entity = false;  // entity fields travel as uids in a snapshot: leave those components zeroed (uid 0 = null)
    if (const auto* fs = schema.fields(comp)) for (const auto& f : *fs) has_entity |= f.type == FieldType::Entity;
    if (!has_entity) return *def;
  }
  return std::vector<std::byte>(world.info(comp).size);  // zero; Entity fields = uid 0 = null
}

EntitySnapshot Document::snapshot(Entity e) const {
  EntitySnapshot s;
  s.uid = uid_of(e);
  for (ComponentId c : world.components_of(e)) {
    if (c == uid_comp || !schema.fields(c)) continue;
    s.comps.push_back({c, portable_bytes(e, c)});
  }
  std::sort(s.comps.begin(), s.comps.end(), [](auto& a, auto& b) { return a.id < b.id; });
  return s;
}

// ---- applying ops --------------------------------------------------------------------------------------------------------------
void Document::apply_create(const std::vector<EntitySnapshot>& snaps) {
  std::vector<Entity> made;
  for (const auto& s : snaps) {
    Entity e = world.create();
    Uid u{s.uid};
    world.add_raw(e, uid_comp, &u);
    by_uid_[s.uid] = e;
    next_uid_ = std::max(next_uid_, s.uid + 1);
    made.push_back(e);
  }
  for (size_t i = 0; i < snaps.size(); ++i) {
    for (const auto& b : snaps[i].comps) {
      if (b.bytes.size() != world.info(b.id).size) continue;
      std::vector<std::byte> bytes = b.bytes;
      from_portable(b.id, bytes.data());
      world.add_raw(made[i], b.id, bytes.data());
    }
  }
}

void Document::apply_destroy(const std::vector<EntitySnapshot>& snaps) {
  for (const auto& s : snaps) {
    Entity e = find(s.uid);
    if (!e.valid()) continue;
    world.destroy(e);
    by_uid_.erase(s.uid);
  }
  prune_selection();
}

void Document::apply(const Op& op) {
  switch (op.kind) {
    case Op::Kind::Create: apply_create(op.snaps); break;
    case Op::Kind::Destroy: apply_destroy(op.snaps); break;
    case Op::Kind::Set: {
      Entity e = find(op.uid);
      if (!e.valid() || op.after.size() != world.info(op.comp).size) break;
      std::vector<std::byte> b = op.after;
      from_portable(op.comp, b.data());
      if (world.has_raw(e, op.comp)) std::memcpy(world.get_raw(e, op.comp), b.data(), b.size());
      else world.add_raw(e, op.comp, b.data());
      break;
    }
    case Op::Kind::Add: {
      Entity e = find(op.uid);
      if (!e.valid() || op.after.size() != world.info(op.comp).size) break;
      std::vector<std::byte> b = op.after;
      from_portable(op.comp, b.data());
      if (world.has_raw(e, op.comp)) std::memcpy(world.get_raw(e, op.comp), b.data(), b.size());
      else world.add_raw(e, op.comp, b.data());
      break;
    }
    case Op::Kind::Remove: {
      Entity e = find(op.uid);
      if (e.valid() && world.has_raw(e, op.comp)) world.remove_raw(e, op.comp);
      break;
    }
    case Op::Kind::Material: {
      MaterialLook l;
      std::vector<float> params;
      std::map<std::string, std::string> tex;
      if (op.uid >= assets.materials.size() || !decode_material(op.after, &l, &params, &tex)) break;
      MaterialData& m = assets.materials[size_t(op.uid)];
      apply_look(l, &m);
      m.graph_params = std::move(params);
      m.graph_textures = std::move(tex);
      break;
    }
  }
}

void Document::revert(const Op& op) {
  Op inv = op;
  switch (op.kind) {
    case Op::Kind::Create: inv.kind = Op::Kind::Destroy; break;
    case Op::Kind::Destroy: inv.kind = Op::Kind::Create; break;
    case Op::Kind::Set: inv.after = op.before; break;
    case Op::Kind::Add: inv.kind = Op::Kind::Remove; break;
    case Op::Kind::Remove: inv.kind = Op::Kind::Add; inv.after = op.before; break;
    case Op::Kind::Material: inv.after = op.before; break;
  }
  apply(inv);
}

// ---- history ---------------------------------------------------------------------------------------------------------------------
void Document::push_undo(Transaction tx) {
  if (tx.ops.empty()) return;
  tx.id = next_tx_id_++;
  undo_.push_back(std::move(tx));
  redo_.clear();
  if (undo_.size() > kMaxUndo) {
    if (saved_tx_id_ == 0) saved_tx_id_ = ~uint64_t(0);  // the saved (empty) state can no longer be reached
    undo_.erase(undo_.begin());
  }
}

void Document::record_done(Transaction tx) {
  if (!session_active_) {
    push_undo(std::move(tx));
    return;
  }
  for (Op& op : tx.ops) {
    if (op.kind == Op::Kind::Material) {   // repeated edits of one material in a session (a slider drag) collapse into one
      bool merged = false;
      for (Op& prev : session_.ops)
        if (prev.kind == Op::Kind::Material && prev.uid == op.uid) { prev.after = op.after; merged = true; break; }
      if (merged) continue;
    }
    if (op.kind == Op::Kind::Set) {
      bool merged = false;
      for (size_t i = session_.ops.size(); i-- > 0;) {
        Op& prev = session_.ops[i];
        if (prev.kind == Op::Kind::Set && prev.uid == op.uid && prev.comp == op.comp) {
          prev.after = op.after;
          merged = true;
          break;
        }
        if (prev.uid == op.uid && prev.kind != Op::Kind::Set) break;  // structural change in between: keep ordering
      }
      if (merged) continue;
    }
    session_.ops.push_back(std::move(op));
  }
  redo_.clear();
}

void Document::exec(Transaction tx) {
  if (sim_active_) return;  // the document is locked while the scene simulates
  for (const Op& op : tx.ops) apply(op);
  record_done(std::move(tx));
}

void Document::begin_edit(const std::string& label) {
  if (session_active_) end_edit();
  session_active_ = true;
  session_ = Transaction{};
  session_.label = label;
}

void Document::end_edit() {
  if (!session_active_) return;
  session_active_ = false;
  Transaction tx = std::move(session_);
  session_ = Transaction{};
  tx.ops.erase(std::remove_if(tx.ops.begin(), tx.ops.end(),
                              [](const Op& o) { return o.kind == Op::Kind::Set && o.before == o.after; }),
               tx.ops.end());
  push_undo(std::move(tx));
}

void Document::undo() {
  if (!can_undo()) return;
  Transaction tx = std::move(undo_.back());
  undo_.pop_back();
  for (size_t i = tx.ops.size(); i-- > 0;) revert(tx.ops[i]);
  redo_.push_back(std::move(tx));
  prune_selection();
}

void Document::redo() {
  if (!can_redo()) return;
  Transaction tx = std::move(redo_.back());
  redo_.pop_back();
  for (const Op& op : tx.ops) apply(op);
  undo_.push_back(std::move(tx));
  prune_selection();
}

bool Document::dirty() const {
  if (session_active_ && !session_.ops.empty()) return true;
  const uint64_t top = undo_.empty() ? 0 : undo_.back().id;
  return env_dirty_ || top != saved_tx_id_;
}

void Document::clear_history() {
  undo_.clear();
  redo_.clear();
  session_ = Transaction{};
  session_active_ = false;
  saved_tx_id_ = 0;
}

void Document::update(JobSystem* jobs) { propagate_transforms(world, jobs); }

// ---- creating --------------------------------------------------------------------------------------------------------------------
uint64_t Document::create_impl(const std::string& name, uint64_t parent, const Transform* t, std::vector<ComponentBlob> extra) {
  EntitySnapshot s;
  s.uid = next_uid_++;
  Name n;
  fit_name(name, n);
  s.comps.push_back({core.name, bytes_of(n)});
  s.comps.push_back({core.transform, bytes_of(t ? *t : Transform{})});
  if (parent != 0 && exists(parent)) s.comps.push_back({core.parent, bytes_of(parent)});
  for (auto& b : extra) s.comps.push_back(std::move(b));
  std::sort(s.comps.begin(), s.comps.end(), [](auto& a, auto& b) { return a.id < b.id; });
  Transaction tx;
  tx.label = "Create " + name;
  Op op;
  op.kind = Op::Kind::Create;
  const uint64_t uid = s.uid;
  op.snaps.push_back(std::move(s));
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
  return uid;
}

uint64_t Document::create_entity(const std::string& name, uint64_t parent, const Transform* t) {
  return create_impl(name, parent, t, {});
}

uint64_t Document::create_mesh_entity(const std::string& name, uint32_t mesh, uint64_t parent, const Transform* t) {
  MeshRenderer mr;
  mr.mesh = mesh;
  return create_impl(name, parent, t, {{core.mesh_renderer, bytes_of(mr)}});
}

uint64_t Document::create_camera_entity(const std::string& name, uint64_t parent, const Transform* t) {
  return create_impl(name, parent, t, {{core.camera, bytes_of(Camera{})}});
}

uint64_t Document::create_light_entity(const std::string& name, LightType type, uint64_t parent, const Transform* t) {
  Light l;
  l.type = uint32_t(type);
  if (type == LightType::Directional) l.intensity = 3.f;
  else l.intensity = 40.f;  // point/spot: radiant intensity, roughly a bright room lamp at a few metres
  if (type != LightType::Directional) l.range = 0.f;
  Transform tr;
  if (t) tr = *t;
  if (type == LightType::Directional) {
    // aim down and slightly forward (lights travel along -Z): pitch -50 degrees about X
    const float a = -50.f * 0.5f * 3.14159265f / 180.f;
    tr.rotation[0] = std::sin(a); tr.rotation[1] = 0; tr.rotation[2] = 0; tr.rotation[3] = std::cos(a);
  } else if (type == LightType::Spot) {
    const float a = -90.f * 0.5f * 3.14159265f / 180.f;  // straight down
    tr.rotation[0] = std::sin(a); tr.rotation[1] = 0; tr.rotation[2] = 0; tr.rotation[3] = std::cos(a);
  }
  return create_impl(name, parent, &tr, {{core.light, bytes_of(l)}});
}

// ---- destroy / duplicate / reparent ----------------------------------------------------------------------------------------------
static void collect(uint64_t root, const Hierarchy& h, std::vector<uint64_t>& out) {
  out.push_back(root);
  for (uint64_t c : h.kids(root)) collect(c, h, out);
}

void Document::null_references_to(const std::vector<uint64_t>& dead, Transaction& tx) const {
  const std::set<uint64_t> dset(dead.begin(), dead.end());
  const_cast<World&>(world).for_each_entity([&](Entity e) {
    const uint64_t u = uid_of(e);
    if (u == 0 || dset.count(u)) return;
    for (ComponentId c : world.components_of(e)) {
      const auto* fields = schema.fields(c);
      if (!fields || c == uid_comp) continue;
      std::vector<std::byte> before = portable_bytes(e, c), after = before;
      bool changed = false;
      for (const FieldDesc& f : *fields) {
        if (f.type != FieldType::Entity) continue;
        for (uint32_t k = 0; k < f.count; ++k) {
          uint64_t r;
          std::memcpy(&r, after.data() + f.offset + size_t(k) * 8, 8);
          if (r != 0 && dset.count(r)) {
            r = 0;
            std::memcpy(after.data() + f.offset + size_t(k) * 8, &r, 8);
            changed = true;
          }
        }
      }
      if (!changed) continue;
      Op op;
      op.kind = Op::Kind::Set;
      op.uid = u;
      op.comp = c;
      op.before = std::move(before);
      op.after = std::move(after);
      tx.ops.push_back(std::move(op));
    }
  });
}

void Document::destroy(const std::vector<uint64_t>& uids) {
  const Hierarchy h = hierarchy();
  std::vector<uint64_t> dead;
  std::set<uint64_t> seen;
  for (uint64_t u : uids) {
    if (!exists(u) || seen.count(u) || !can_modify_structure(u)) continue;
    std::vector<uint64_t> sub;
    collect(u, h, sub);
    for (uint64_t d : sub)
      if (seen.insert(d).second) dead.push_back(d);
  }
  if (dead.empty()) return;
  Transaction tx;
  tx.label = "Delete";
  null_references_to(dead, tx);
  Op op;
  op.kind = Op::Kind::Destroy;
  for (uint64_t d : dead) op.snaps.push_back(snapshot(find(d)));
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
}

std::vector<uint64_t> Document::duplicate(const std::vector<uint64_t>& uids) {
  const Hierarchy h = hierarchy();
  std::set<uint64_t> want;
  for (uint64_t u : uids)
    if (exists(u)) want.insert(u);
  std::vector<uint64_t> roots;
  for (uint64_t u : uids) {
    if (!want.count(u) || std::find(roots.begin(), roots.end(), u) != roots.end()) continue;
    bool covered = false;
    for (uint64_t a = parent_of(u); a != 0 && !covered; a = parent_of(a)) covered = want.count(a) != 0;
    if (!covered) roots.push_back(u);
  }
  if (roots.empty()) return {};
  std::vector<uint64_t> order;
  for (uint64_t r : roots) collect(r, h, order);
  std::unordered_map<uint64_t, uint64_t> remap;
  for (uint64_t u : order) remap[u] = next_uid_++;

  Op op;
  op.kind = Op::Kind::Create;
  for (uint64_t u : order) {
    EntitySnapshot s = snapshot(find(u));
    s.uid = remap[u];
    for (auto& b : s.comps) {
      if (b.id == prefab_link_comp) {  // a link survives only when its instance root is copied along
        uint64_t r;
        std::memcpy(&r, b.bytes.data() + offsetof(PrefabLink, root), 8);
        if (!remap.count(r)) b.id = kInvalidComponent;
      }
      if (b.id == kInvalidComponent) continue;
      const auto* fields = schema.fields(b.id);
      if (fields)
        for (const FieldDesc& f : *fields) {
          if (f.type != FieldType::Entity) continue;
          for (uint32_t k = 0; k < f.count; ++k) {
            uint64_t r;
            std::memcpy(&r, b.bytes.data() + f.offset + size_t(k) * 8, 8);
            auto it = remap.find(r);
            if (it != remap.end()) std::memcpy(b.bytes.data() + f.offset + size_t(k) * 8, &it->second, 8);
          }
        }
      if (b.id == core.name && std::find(roots.begin(), roots.end(), u) != roots.end()) {
        Name n;
        std::memcpy(&n, b.bytes.data(), sizeof n);
        fit_name(std::string(n.text, strnlen(n.text, sizeof n.text)) + " Copy", n);
        std::memcpy(b.bytes.data(), &n, sizeof n);
      }
    }
    s.comps.erase(std::remove_if(s.comps.begin(), s.comps.end(), [](const ComponentBlob& b) { return b.id == kInvalidComponent; }), s.comps.end());
    op.snaps.push_back(std::move(s));
  }
  Transaction tx;
  tx.label = "Duplicate";
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
  std::vector<uint64_t> out;
  for (uint64_t r : roots) out.push_back(remap[r]);
  return out;
}


// ---- clipboard ---------------------------------------------------------------------------------------------------------------
namespace {
std::string to_hex(const std::vector<std::byte>& b) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(b.size() * 2);
  for (std::byte x : b) { s += d[unsigned(x) >> 4]; s += d[unsigned(x) & 15]; }
  return s;
}
bool from_hex(const std::string& s, std::vector<std::byte>* out) {
  if (s.size() % 2) return false;
  auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  out->clear();
  for (size_t i = 0; i < s.size(); i += 2) {
    const int a = v(s[i]), b = v(s[i + 1]);
    if (a < 0 || b < 0) return false;
    out->push_back(std::byte(a * 16 + b));
  }
  return true;
}
}  // namespace

std::string Document::copy_text(const std::vector<uint64_t>& uids) const {
  const Hierarchy h = hierarchy();
  std::set<uint64_t> want;
  for (uint64_t u : uids)
    if (exists(u)) want.insert(u);
  std::vector<uint64_t> roots, order;
  for (uint64_t u : uids) {
    if (!want.count(u) || std::find(roots.begin(), roots.end(), u) != roots.end()) continue;
    bool covered = false;
    for (uint64_t a = parent_of(u); a != 0 && !covered; a = parent_of(a)) covered = want.count(a) != 0;
    if (!covered) roots.push_back(u);
  }
  for (uint64_t r : roots) collect(r, h, order);
  json::Value doc = json::Value::object();
  doc.set("format", "ignis-clipboard");
  doc.set("version", 1);
  doc.set("document", double(token_));
  json::Value ents = json::Value::array();
  for (uint64_t u : order) {
    const EntitySnapshot snap = snapshot(find(u));
    json::Value e = json::Value::object();
    e.set("uid", double(u));
    e.set("root", std::find(roots.begin(), roots.end(), u) != roots.end());
    json::Value comps = json::Value::object();
    for (const ComponentBlob& b : snap.comps) {
      if (b.id == core.parent) continue;  // rebuilt from the uids on paste
      comps.set(schema.name_of(b.id), to_hex(b.bytes));
      if (b.id == core.mesh_renderer && b.bytes.size() == sizeof(MeshRenderer)) {
        MeshRenderer mr;
        std::memcpy(&mr, b.bytes.data(), sizeof mr);
        if (mr.mesh >= kBuiltinMeshCount && mr.mesh < mesh_names.size()) e.set("mesh_name", mesh_names[mr.mesh]);
      }
    }
    e.set("components", std::move(comps));
    if (uint64_t par = parent_of(u); par && want.count(par)) e.set("parent", double(par));
    ents.push(std::move(e));
  }
  doc.set("entities", std::move(ents));
  return doc.dump(0);
}

std::vector<uint64_t> Document::paste_text(const std::string& text, uint64_t parent, std::string* error) {
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    return std::vector<uint64_t>{};
  };
  if (parent != 0 && !exists(parent)) parent = 0;
  json::Value doc;
  try { doc = json::Value::parse(text); } catch (const std::exception&) { return fail("clipboard does not hold Ignis entities"); }
  if (!doc.is_object()) return fail("clipboard does not hold Ignis entities");
  const json::Value* fmt = doc.find("format");
  const json::Value* ents = doc.find("entities");
  if (!fmt || !fmt->is_string() || fmt->as_string() != "ignis-clipboard" || !ents || !ents->is_array()) return fail("clipboard does not hold Ignis entities");
  const json::Value* tok = doc.find("document");
  const bool same_doc = tok && tok->is_number() && uint64_t(tok->as_number()) == token_;
  std::unordered_map<uint64_t, uint64_t> remap;
  for (const json::Value& e : ents->as_array()) {
    const json::Value* u = e.is_object() ? e.find("uid") : nullptr;
    if (!u || !u->is_number()) return fail("bad clipboard entity");
    remap[uint64_t(u->as_number())] = next_uid_ + remap.size();
  }
  if (remap.empty()) return fail("clipboard is empty");
  Op op;
  op.kind = Op::Kind::Create;
  std::vector<uint64_t> roots;
  size_t skipped = 0;
  for (const json::Value& e : ents->as_array()) {
    const uint64_t old = uint64_t(e.find("uid")->as_number());
    EntitySnapshot s;
    s.uid = remap[old];
    const json::Value* comps = e.find("components");
    if (comps && comps->is_object())
      for (const auto& [name, hex] : comps->as_object()) {
        const ComponentId c = schema.find(name);
        std::vector<std::byte> bytes;
        if (c == kInvalidComponent || !hex.is_string() || !from_hex(hex.as_string(), &bytes) || bytes.size() != world.info(c).size) { ++skipped; continue; }
        if (c == prefab_link_comp) {  // only meaningful when the instance root is pasted along
          uint64_t r;
          std::memcpy(&r, bytes.data() + offsetof(PrefabLink, root), 8);
          if (!remap.count(r)) continue;
        }
        if (const auto* fields = schema.fields(c))
          for (const FieldDesc& f : *fields) {
            if (f.type != FieldType::Entity) continue;
            for (uint32_t k = 0; k < f.count; ++k) {
              uint64_t r;
              std::memcpy(&r, bytes.data() + f.offset + size_t(k) * 8, 8);
              auto it = remap.find(r);
              if (it != remap.end()) r = it->second;
              else if (!(same_doc && exists(r))) r = 0;
              std::memcpy(bytes.data() + f.offset + size_t(k) * 8, &r, 8);
            }
          }
        if (c == core.mesh_renderer && bytes.size() == sizeof(MeshRenderer)) {
          MeshRenderer mr;
          std::memcpy(&mr, bytes.data(), sizeof mr);
          if (mr.mesh >= kBuiltinMeshCount && mr.mesh != kNoAsset) {
            const json::Value* mn = e.find("mesh_name");
            const auto it = mn && mn->is_string() ? std::find(mesh_names.begin(), mesh_names.end(), mn->as_string()) : mesh_names.end();
            if (it != mesh_names.end()) mr.mesh = uint32_t(it - mesh_names.begin());
            else { mr.mesh = kNoAsset; ++skipped; }
            std::memcpy(bytes.data(), &mr, sizeof mr);
          }
        }
        s.comps.push_back({c, std::move(bytes)});
      }
    uint64_t par = parent;
    if (const json::Value* pj = e.find("parent"); pj && pj->is_number()) {
      auto it = remap.find(uint64_t(pj->as_number()));
      par = it != remap.end() ? it->second : parent;
    } else {
      roots.push_back(s.uid);
    }
    if (par != 0) {
      std::vector<std::byte> pb(sizeof(uint64_t));
      std::memcpy(pb.data(), &par, 8);
      s.comps.push_back({core.parent, std::move(pb)});
    }
    std::sort(s.comps.begin(), s.comps.end(), [](auto& a, auto& b) { return a.id < b.id; });
    op.snaps.push_back(std::move(s));
  }
  next_uid_ += remap.size();
  Transaction tx;
  tx.label = "Paste";
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
  if (skipped && error) *error = std::to_string(skipped) + " clipboard item(s) could not be restored";
  return roots;
}

bool Document::reparent(uint64_t uid, uint64_t new_parent, bool keep_world, std::string* why) {
  auto fail = [&](const char* m) {
    if (why) *why = m;
    return false;
  };
  Entity e = find(uid);
  if (!e.valid()) return fail("no such entity");
  if (new_parent != 0 && !exists(new_parent)) return fail("no such parent");
  if (new_parent == uid || is_descendant(new_parent, uid)) return fail("cannot parent an entity under itself or its descendants");
  if (parent_of(uid) == new_parent) return true;
  if (!can_modify_structure(uid, why)) return false;

  Transaction tx;
  tx.label = "Reparent";
  if (keep_world) {
    propagate_transforms(world);
    auto* wm = world.get<WorldMatrix>(e);
    Entity pe = find(new_parent);
    Mat4 pw;
    if (pe.valid())
      if (auto* pwm = world.get<WorldMatrix>(pe)) pw = pwm->m;
    Mat4 inv;
    auto* t = world.get<Transform>(e);
    if (wm && t && invert(pw, &inv)) {
      Transform nt = decompose(inv * wm->m);
      if (std::memcmp(&nt, t, sizeof nt) != 0) {
        Op op;
        op.kind = Op::Kind::Set;
        op.uid = uid;
        op.comp = core.transform;
        op.before = bytes_of(*t);
        op.after = bytes_of(nt);
        tx.ops.push_back(std::move(op));
      }
    }
  }
  Op pop;
  pop.uid = uid;
  pop.comp = core.parent;
  const bool has = world.has_raw(e, core.parent);
  if (new_parent == 0) {
    pop.kind = Op::Kind::Remove;
    pop.before = portable_bytes(e, core.parent);
  } else if (has) {
    pop.kind = Op::Kind::Set;
    pop.before = portable_bytes(e, core.parent);
    pop.after = bytes_of(new_parent);
  } else {
    pop.kind = Op::Kind::Add;
    pop.after = bytes_of(new_parent);
  }
  tx.ops.push_back(std::move(pop));
  exec(std::move(tx));
  return true;
}

// ---- component edits ---------------------------------------------------------------------------------------------------------------
void Document::set_name(uint64_t uid, const std::string& name) {
  Name n;
  fit_name(name, n);
  set_component(uid, core.name, &n);
}

bool Document::set_component(uint64_t uid, ComponentId comp, const void* live_bytes) {
  Entity e = find(uid);
  if (!e.valid() || comp == uid_comp || comp == core.world_matrix || !schema.fields(comp) || !world.has_raw(e, comp)) return false;
  std::vector<std::byte> after(world.info(comp).size);
  std::memcpy(after.data(), live_bytes, after.size());
  to_portable(comp, after.data());
  std::vector<std::byte> before = portable_bytes(e, comp);
  if (before == after) return false;
  Transaction tx;
  tx.label = "Edit " + schema.name_of(comp);
  Op op;
  op.kind = Op::Kind::Set;
  op.uid = uid;
  op.comp = comp;
  op.before = std::move(before);
  op.after = std::move(after);
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
  return true;
}

bool Document::add_component(uint64_t uid, ComponentId comp) {
  Entity e = find(uid);
  if (!e.valid() || comp == uid_comp || comp == core.world_matrix || !schema.fields(comp) || world.has_raw(e, comp)) return false;
  Transaction tx;
  tx.label = "Add " + schema.name_of(comp);
  Op op;
  op.kind = Op::Kind::Add;
  op.uid = uid;
  op.comp = comp;
  op.after = default_component(comp);
  tx.ops.push_back(std::move(op));
  const bool own = !session_active_;
  if (own) begin_edit(tx.label);
  exec(std::move(tx));
  sync_link_hashes(uid);
  if (own) end_edit();
  return true;
}

bool Document::remove_component(uint64_t uid, ComponentId comp) {
  Entity e = find(uid);
  if (!e.valid() || comp == uid_comp || comp == core.name || comp == core.transform || comp == core.world_matrix ||
      !world.has_raw(e, comp))
    return false;
  Transaction tx;
  tx.label = "Remove " + schema.name_of(comp);
  Op op;
  op.kind = Op::Kind::Remove;
  op.uid = uid;
  op.comp = comp;
  op.before = portable_bytes(e, comp);
  tx.ops.push_back(std::move(op));
  const bool own = !session_active_;
  if (own) begin_edit(tx.label);
  exec(std::move(tx));
  sync_link_hashes(uid);
  if (own) end_edit();
  return true;
}

// ---- simulation ----------------------------------------------------------------------------------------------------------------------------
void Document::begin_simulation(bool preview) {
  if (sim_active_) return;
  sim_preview_ = preview;
  if (session_active_) end_edit();
  sim_ = SimState{};
  for (uint64_t u : all_uids()) sim_.snaps.push_back(snapshot(find(u)));
  sim_.selection = selection_;
  sim_.next_uid = next_uid_;
  sim_active_ = true;
}

void Document::end_simulation() {
  if (!sim_active_) return;
  sim_active_ = false;
  sim_preview_ = false;
  reset_world();
  apply_create(sim_.snaps);
  next_uid_ = sim_.next_uid;
  selection_ = sim_.selection;
  prune_selection();
  sim_ = SimState{};
  update();
}

void Document::set_script_path(const std::string& p) {
  const std::string n = p.empty() ? p : fs::path(p).lexically_normal().generic_string();
  if (n != script_path_) {
    script_path_ = n;
    env_dirty_ = true;
  }
}

void Document::drop_dead_entities() {
  for (auto it = by_uid_.begin(); it != by_uid_.end();) {
    if (!world.alive(it->second)) it = by_uid_.erase(it);
    else ++it;
  }
  prune_selection();
}

// ---- projects ------------------------------------------------------------------------------------------------------------------------
void Document::rebuild_uid_map() {
  by_uid_.clear();
  world.for_each_entity([&](Entity e) {
    const uint64_t u = uid_of(e);
    if (u) by_uid_[u] = e;
  });
}

void Document::reset_world() {
  std::vector<Entity> all;
  world.for_each_entity([&](Entity e) { all.push_back(e); });
  for (Entity e : all) world.destroy(e);
  by_uid_.clear();
  selection_.clear();
  ++world_epoch_;
}

bool Document::set_environment_map(const std::string& path, std::string* error) {
  try {
    std::shared_ptr<EnvironmentMap> m = load_environment_file(path);
    env_map_ = std::move(m);
    env_map_path_ = fs::absolute(fs::path(path)).generic_string();
    environment.map = env_map_.get();
    environment.draw_background = true;
    env_dirty_ = true;
    return true;
  } catch (const std::exception& e) {
    if (error) *error = std::string("environment map: ") + e.what();
    return false;
  }
}

void Document::clear_environment_map() {
  if (!env_map_) return;
  env_map_.reset();
  env_map_path_.clear();
  environment.map = nullptr;
  env_dirty_ = true;
}

bool MaterialLook::operator==(const MaterialLook& o) const { return std::memcmp(this, &o, sizeof *this) == 0; }
MaterialLook look_of(const MaterialData& m) {
  MaterialLook l;   // no padding (all 4-byte fields), so operator== may compare bytes
  for (int i = 0; i < 4; ++i) l.base_color[i] = m.base_color[i];
  for (int i = 0; i < 3; ++i) l.emissive[i] = m.emissive[i];
  l.metallic = m.metallic; l.roughness = m.roughness; l.normal_scale = m.normal_scale; l.occlusion_strength = m.occlusion_strength; l.alpha_cutoff = m.alpha_cutoff;
  l.alpha = uint32_t(m.alpha); l.unlit = m.unlit ? 1u : 0u; l.double_sided = m.double_sided ? 1u : 0u;
  l.graph = m.graph < 0 ? -1 : int32_t(m.graph);
  return l;
}
void apply_look(const MaterialLook& l, MaterialData* m) {
  for (int i = 0; i < 4; ++i) m->base_color[i] = l.base_color[i];
  for (int i = 0; i < 3; ++i) m->emissive[i] = l.emissive[i];
  m->metallic = l.metallic; m->roughness = l.roughness; m->normal_scale = l.normal_scale; m->occlusion_strength = l.occlusion_strength; m->alpha_cutoff = l.alpha_cutoff;
  m->alpha = l.alpha > 2 ? MaterialAlpha::Opaque : MaterialAlpha(l.alpha);
  m->unlit = l.unlit != 0; m->double_sided = l.double_sided != 0;
  if (m->graph != int(l.graph)) m->graph_params.clear();   // another graph: its own defaults
  m->graph = l.graph < 0 ? -1 : int(l.graph);
}

bool Document::set_material_look(uint32_t index, const MaterialLook& look) {
  if (sim_active_ || index >= assets.materials.size()) return false;
  const MaterialLook before = look_of(assets.materials[index]);
  MaterialLook after = look;
  after.alpha = std::min(after.alpha, 2u);
  after.unlit = after.unlit ? 1u : 0u; after.double_sided = after.double_sided ? 1u : 0u;
  for (float& c : after.base_color) c = std::clamp(c, 0.f, 1.f);
  after.metallic = std::clamp(after.metallic, 0.f, 1.f); after.roughness = std::clamp(after.roughness, 0.f, 1.f);
  for (float& c : after.emissive) c = std::max(c, 0.f);
  if (after.graph < 0 || size_t(after.graph) >= graphs_.size()) after.graph = -1;
  if (before == after) return false;
  material_baseline_.emplace(index, before);   // the first edit remembers what the files said
  const MaterialData& m = assets.materials[index];
  MaterialData next = m;
  if (after.graph != before.graph) { next.graph_params.clear(); next.graph_textures.clear(); }   // another graph: its own defaults
  material_op(index, encode_material(before, m), encode_material(after, next));
  return true;
}

void Document::material_op(uint32_t index, std::vector<std::byte> before, std::vector<std::byte> after) {
  Transaction tx;
  tx.label = "Edit material " + std::to_string(index);
  Op op;
  op.kind = Op::Kind::Material;
  op.uid = index;
  op.before = std::move(before);
  op.after = std::move(after);
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
}

bool Document::set_material_param(uint32_t index, const std::string& name, const float v[4]) {
  if (sim_active_ || index >= assets.materials.size()) return false;
  float cur[4];
  if (!get_graph_param(assets, index, name, cur) || std::memcmp(cur, v, 16) == 0) return false;
  const MaterialData was = assets.materials[index];
  if (!set_graph_param(assets, index, name, v)) return false;
  const MaterialData next = assets.materials[index];
  assets.materials[index] = was;   // exec() applies it
  const MaterialLook l = look_of(was);
  material_baseline_.emplace(index, l);
  material_op(index, encode_material(l, was), encode_material(l, next));
  return true;
}

bool Document::set_material_texture(uint32_t index, const std::string& name, const std::string& path) {
  if (sim_active_ || index >= assets.materials.size()) return false;
  const matgraph::Param* p = find_graph_param(assets, index, name);
  if (!p || p->kind != matgraph::ParamKind::Texture) return false;
  MaterialData next = assets.materials[index];
  auto it = next.graph_textures.find(name);
  if ((it == next.graph_textures.end() && path.empty()) || (it != next.graph_textures.end() && it->second == path)) return false;
  if (path.empty()) next.graph_textures.erase(name);
  else next.graph_textures[name] = path;
  const MaterialLook l = look_of(assets.materials[index]);
  material_baseline_.emplace(index, l);
  material_op(index, encode_material(l, assets.materials[index]), encode_material(l, next));
  return true;
}

bool Document::reset_material_params(uint32_t index) {
  if (sim_active_ || index >= assets.materials.size()) return false;
  const MaterialData& m = assets.materials[index];
  if (m.graph_params.empty() && m.graph_textures.empty()) return false;
  MaterialData next = m;
  next.graph_params.clear();
  next.graph_textures.clear();
  const MaterialLook l = look_of(m);
  material_op(index, encode_material(l, m), encode_material(l, next));
  return true;
}

size_t Document::material_overrides() const {
  size_t n = 0;
  for (const auto& [index, base] : material_baseline_)
    if (index < assets.materials.size() && (!(look_of(assets.materials[index]) == base) || !assets.materials[index].graph_params.empty() ||
                                            !assets.materials[index].graph_textures.empty())) ++n;
  return n;
}

uint32_t Document::add_material_graph(const std::string& path, const matgraph::Graph& g) {
  GraphFile f;
  f.path = path;
  f.graph = g;
  f.modified = true;
  MaterialGraphAsset a;
  a.name = path;
  a.compiled = matgraph::compile(g);
  graphs_.push_back(std::move(f));
  assets.material_graphs.push_back(std::move(a));
  env_dirty_ = true;
  return uint32_t(graphs_.size() - 1);
}

bool Document::open_material_graph(const std::string& path, uint32_t* index, std::string* error) {
  std::error_code ec;
  const fs::path want = fs::weakly_canonical(fs::path(path), ec);
  for (size_t i = 0; i < graphs_.size(); ++i) {
    std::error_code e2;
    if (fs::weakly_canonical(fs::path(graphs_[i].path), e2) == want) { if (index) *index = uint32_t(i); return true; }
  }
  matgraph::Graph g;
  if (!matgraph::load(path, &g, error)) return false;
  const uint32_t i = add_material_graph(fs::absolute(fs::path(path)).generic_string(), g);
  graphs_[i].modified = false;
  if (index) *index = i;
  return true;
}

bool Document::set_material_graph(uint32_t index, const matgraph::Graph& g) {
  if (sim_active_ || index >= graphs_.size() || index >= assets.material_graphs.size()) return false;
  graphs_[index].graph = g;
  graphs_[index].modified = true;
  matgraph::Compiled c = matgraph::compile(g);
  if (c.param_vec4s != assets.material_graphs[index].compiled.param_vec4s)   // the block changed shape: the materials fall back to the defaults
    for (MaterialData& m : assets.materials) if (m.graph == int(index)) m.graph_params.clear();
  assets.material_graphs[index].compiled = std::move(c);
  env_dirty_ = true;
  return true;
}

bool Document::save_material_graph(uint32_t index, const std::string& path, std::string* error) {
  if (index >= graphs_.size()) { if (error) *error = "no such material graph"; return false; }
  GraphFile& f = graphs_[index];
  const std::string target = path.empty() ? f.path : fs::absolute(fs::path(path)).generic_string();
  std::error_code ec;
  if (const fs::path dir = fs::path(target).parent_path(); !dir.empty()) fs::create_directories(dir, ec);
  if (!matgraph::save(target, f.graph, error)) return false;
  f.path = target;
  f.modified = false;
  assets.material_graphs[index].name = target;
  return true;
}

void Document::new_project() {
  graphs_.clear();
  material_baseline_.clear();
  bookmarks.clear();
  sim_active_ = false;
  sim_preview_ = false;
  sim_ = SimState{};
  reset_world();
  make_builtin(assets, mesh_names);
  imported_.clear();
  script_path_.clear();
  clear_history();
  prefab_cache_.clear();
  project_path_.clear();
  warnings_.clear();
  environment = Environment{};
  env_map_.reset();
  env_map_path_.clear();
  env_dirty_ = false;
  next_uid_ = 1;
  ++assets_revision_;
}

// Fixes up freshly loaded entities: unique non-zero uids, Name/Transform present, asset indices in range.
void Document::finish_loaded(const std::vector<Entity>& fresh) {
  std::set<uint64_t> used;
  uint64_t max_uid = 0;
  std::vector<Entity> need;
  size_t duplicates = 0;   // a scene written by hand has no ids at all, which is fine; the same id twice means something was copied wrongly
  for (Entity e : fresh) {
    auto* u = static_cast<Uid*>(world.get_raw(e, uid_comp));
    if (u && u->value != 0 && used.insert(u->value).second) max_uid = std::max(max_uid, u->value);
    else { need.push_back(e); duplicates += u && u->value != 0; }
  }
  next_uid_ = max_uid + 1;
  if (duplicates) warnings_.push_back(std::to_string(duplicates) + " entities had duplicate ids; given new ones");
  for (Entity e : need) {
    Uid u{next_uid_++};
    if (world.has_raw(e, uid_comp)) *static_cast<Uid*>(world.get_raw(e, uid_comp)) = u;
    else world.add_raw(e, uid_comp, &u);
  }
  rebuild_uid_map();
  size_t bad_assets = 0;
  for (Entity e : fresh) {
    if (!world.has_raw(e, core.name)) {
      Name n;
      fit_name("Entity", n);
      world.add_raw(e, core.name, &n);
    }
    if (!world.has_raw(e, core.transform)) world.add(e, Transform{});
    if (auto* mr = world.get<MeshRenderer>(e)) {
      if (mr->mesh != kNoAsset && mr->mesh >= assets.meshes.size()) { mr->mesh = kNoAsset; ++bad_assets; }
      if (mr->material != kNoAsset && mr->material >= assets.materials.size()) { mr->material = kNoAsset; ++bad_assets; }
    }
  }
  if (bad_assets) warnings_.push_back(std::to_string(bad_assets) + " mesh/material references were out of range and cleared");
}

bool Document::load_project(const std::string& path, std::string* error) {
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    return false;
  };
  SceneAssets staged_assets;
  std::map<uint32_t, MaterialLook> staged_material_baseline;
  std::vector<GraphFile> staged_graphs;
  std::vector<CameraBookmark> staged_bookmarks;
  std::vector<std::string> staged_names, staged_warnings;
  Environment staged_env;
  std::shared_ptr<EnvironmentMap> staged_map;
  std::string staged_map_path;
  std::vector<ImportedAsset> staged_imported;
  std::map<uint64_t, std::vector<PrefabFieldKey>> staged_over;
  std::string staged_script;
  std::vector<Entity> fresh;
  bool scene_file = false;
  try {
    std::ifstream in(path, std::ios::binary);
    if (!in) return fail("cannot open " + path);
    std::stringstream ss;
    ss << in.rdbuf();
    const json::Value doc = json::Value::parse(ss.str());
    if (!doc.is_object()) return fail("not an ignis project");
    const json::Value* fmt = doc.find("format");
    // A plain scene file (what a .ignisproject's main_scene names) opens as an unsaved project: Save asks for a project path.
    scene_file = fmt && fmt->is_string() && fmt->as_string() == "ignis-scene";
    if (!fmt || !fmt->is_string() || (fmt->as_string() != "ignis-project" && !scene_file)) return fail("not an ignis project (format field)");
    const json::Value* ver = doc.find("version");
    if (!ver || !ver->is_number() || ver->as_number() != 1) return fail("unsupported project version");

    const fs::path dir = fs::absolute(fs::path(path)).parent_path();
    make_builtin(staged_assets, staged_names);
    if (const json::Value* arr = doc.find("assets")) {
      if (!arr->is_array()) return fail("'assets' must be an array");
      for (const json::Value& a : arr->as_array()) {
        const json::Value* type = a.is_object() ? a.find("type") : nullptr;
        const json::Value* p = a.is_object() ? a.find("path") : nullptr;
        if (!type || !type->is_string() || type->as_string() != "gltf" || !p || !p->is_string()) return fail("bad asset entry");
        fs::path ap = fs::path(p->as_string());
        if (ap.is_relative()) ap = dir / ap;
        ap = ap.lexically_normal();
        gltf::Asset ga;
        ImportedAsset rec;
        std::string sidecar_warning;
        try {
          ga = load_model(ap.string(), &rec.settings, &sidecar_warning);
        } catch (const std::exception& e) {
          return fail("asset " + p->as_string() + ": " + e.what());
        }
        if (!sidecar_warning.empty()) staged_warnings.push_back(sidecar_warning);
        rec.path = ap.string();
        rec.mesh_base = uint32_t(staged_assets.meshes.size());
        rec.material_base = uint32_t(staged_assets.materials.size());
        rec.texture_base = uint32_t(staged_assets.textures.size());
        append_gltf(staged_assets, ga, &staged_warnings);
        uint32_t reserve[3] = {0, 0, 0};   // the slots the project was saved with (older projects: what the file has)
        const char* keys[3] = {"mesh_slots", "material_slots", "texture_slots"};
        for (int k = 0; k < 3; ++k)
          if (const json::Value* v = a.find(keys[k]); v && v->is_number() && v->as_number() >= 0) reserve[k] = uint32_t(v->as_number());
        const bool last = &a == &arr->as_array().back();
        if (fit_appended_import(staged_assets, rec, reserve, last))
          staged_warnings.push_back(ap.filename().string() + " now has more meshes, materials or textures than the project keeps for it; the extra ones were left out");
        for (uint32_t i = 0; i < rec.meshes; ++i)
          staged_names.push_back(i < ga.meshes.size() ? mesh_label(ga.meshes[i], ap.stem().string(), i) : ap.stem().string() + " (empty slot)");
        staged_imported.push_back(std::move(rec));
      }
    }
    if (const json::Value* gv = doc.find("material_graphs"); gv && gv->is_array()) {
      const fs::path pdir = fs::absolute(fs::path(path)).parent_path();
      for (const json::Value& o : gv->as_array()) {
        if (!o.is_string()) continue;
        fs::path gp(o.as_string());
        if (gp.is_relative()) gp = pdir / gp;
        GraphFile f;
        f.path = gp.lexically_normal().generic_string();
        std::string gerr;
        if (!matgraph::load(f.path, &f.graph, &gerr)) staged_warnings.push_back("material graph " + o.as_string() + ": " + gerr);
        MaterialGraphAsset a;
        a.name = f.path;
        a.compiled = matgraph::compile(f.graph);
        staged_graphs.push_back(std::move(f));
        staged_assets.material_graphs.push_back(std::move(a));
      }
    }
    if (const json::Value* mv = doc.find("materials"); mv && mv->is_array()) {
      for (const json::Value& o : mv->as_array()) {
        const json::Value* iv = o.is_object() ? o.find("index") : nullptr;
        if (!iv || !iv->is_number() || iv->as_number() < 0 || size_t(iv->as_number()) >= staged_assets.materials.size()) { staged_warnings.push_back("a material override refers to a material that does not exist and was ignored"); continue; }
        const uint32_t idx = uint32_t(iv->as_number());
        MaterialLook l = look_of(staged_assets.materials[idx]);
        staged_material_baseline.emplace(idx, l);
        auto num = [&](const char* k, float* out) { if (const json::Value* v = o.find(k); v && v->is_number()) *out = float(v->as_number()); };
        auto arr = [&](const char* k, float* out, size_t n) {
          const json::Value* v = o.find(k);
          if (!v || !v->is_array() || v->as_array().size() != n) return;
          for (size_t i = 0; i < n; ++i) if (v->as_array()[i].is_number()) out[i] = float(v->as_array()[i].as_number());
        };
        arr("base_color", l.base_color, 4); arr("emissive", l.emissive, 3);
        num("metallic", &l.metallic); num("roughness", &l.roughness); num("normal_scale", &l.normal_scale); num("occlusion_strength", &l.occlusion_strength); num("alpha_cutoff", &l.alpha_cutoff);
        if (const json::Value* v = o.find("alpha"); v && v->is_number()) l.alpha = uint32_t(std::clamp(v->as_number(), 0.0, 2.0));
        if (const json::Value* v = o.find("unlit"); v && v->is_bool()) l.unlit = v->as_bool() ? 1u : 0u;
        if (const json::Value* v = o.find("double_sided"); v && v->is_bool()) l.double_sided = v->as_bool() ? 1u : 0u;
        if (const json::Value* v = o.find("graph"); v && v->is_number()) {
          const double gi = v->as_number();
          if (gi >= 0 && size_t(gi) < staged_graphs.size()) l.graph = int32_t(gi);
          else staged_warnings.push_back("a material refers to a material graph that does not exist; it draws without one");
        }
        apply_look(l, &staged_assets.materials[idx]);
        if (const json::Value* pv = o.find("params"); pv && pv->is_object())
          for (const auto& [name, val] : pv->as_object()) {
            float v[4] = {0, 0, 0, 0};
            if (!val.is_array()) continue;
            for (size_t k = 0; k < 4 && k < val.as_array().size(); ++k) if (val.as_array()[k].is_number()) v[k] = float(val.as_array()[k].as_number());
            if (!set_graph_param(staged_assets, idx, name, v)) staged_warnings.push_back("material " + std::to_string(idx) + ": its graph has no parameter \"" + name + "\"");
          }
        if (const json::Value* tv = o.find("textures"); tv && tv->is_object())
          for (const auto& [name, val] : tv->as_object()) {
            if (!val.is_string()) continue;
            fs::path tp(val.as_string());
            if (tp.is_relative()) tp = fs::absolute(fs::path(path)).parent_path() / tp;
            if (!set_graph_texture(staged_assets, idx, name, tp.lexically_normal().generic_string()))
              staged_warnings.push_back("material " + std::to_string(idx) + ": its graph has no texture parameter \"" + name + "\"");
          }
      }
    }
    if (const json::Value* bv = doc.find("bookmarks"); bv && bv->is_array()) {
      for (const json::Value& o : bv->as_array()) {
        const json::Value *nv = o.is_object() ? o.find("name") : nullptr, *pv = o.is_object() ? o.find("position") : nullptr;
        if (!nv || !nv->is_string() || !pv || !pv->is_array() || pv->as_array().size() != 3) continue;
        CameraBookmark b;
        b.name = nv->as_string();
        for (size_t i = 0; i < 3; ++i) if (pv->as_array()[i].is_number()) b.position[i] = float(pv->as_array()[i].as_number());
        if (const json::Value* v = o.find("yaw"); v && v->is_number()) b.yaw = float(v->as_number());
        if (const json::Value* v = o.find("pitch"); v && v->is_number()) b.pitch = float(v->as_number());
        staged_bookmarks.push_back(std::move(b));
      }
    }
    if (const json::Value* sv = doc.find("script"); sv && sv->is_string() && !sv->as_string().empty()) {
      fs::path sp = fs::path(sv->as_string());
      if (sp.is_relative()) sp = dir / sp;
      staged_script = sp.lexically_normal().generic_string();
    }
    if (const json::Value* ev = doc.find("environment")) {
      auto vec3 = [](const json::Value* v, float* out) {
        if (!v || !v->is_array() || v->as_array().size() != 3) return;
        for (int i = 0; i < 3; ++i) if (v->as_array()[size_t(i)].is_number()) out[i] = float(v->as_array()[size_t(i)].as_number());
      };
      vec3(ev->find("sky_top"), staged_env.sky_top);
      vec3(ev->find("sky_horizon"), staged_env.sky_horizon);
      vec3(ev->find("ground"), staged_env.ground);
      if (const json::Value* v = ev->find("intensity")) if (v->is_number()) staged_env.intensity = float(v->as_number());
      if (const json::Value* v = ev->find("implicit_sun")) if (v->is_bool()) staged_env.implicit_sun = v->as_bool();
      if (const json::Value* v = ev->find("rotation")) if (v->is_number()) staged_env.rotation = float(v->as_number());
      if (const json::Value* v = ev->find("background")) if (v->is_bool()) staged_env.draw_background = v->as_bool();
      if (const json::Value* v = ev->find("map")) {
        if (v->is_string() && !v->as_string().empty()) {
          fs::path mp = fs::path(v->as_string());
          if (mp.is_relative()) mp = dir / mp;
          mp = mp.lexically_normal();
          try {
            staged_map = load_environment_file(mp.string());
            staged_map_path = mp.generic_string();
          } catch (const std::exception& e) {
            staged_warnings.push_back("environment map " + mp.string() + ": " + e.what());  // not fatal: the gradient is used
          }
        }
      }
    }
    json::Value scene = json::Value::object();
    if (scene_file) scene = doc;
    else if (const json::Value* s = doc.find("scene")) scene = *s;
    if (const json::Value* po = doc.find("prefab_overrides"); po && po->is_array())
      for (const json::Value& o : po->as_array()) {
        const json::Value *r = o.is_object() ? o.find("root") : nullptr, *pid = o.find("pid"), *c = o.find("comp"), *f = o.find("field");
        if (r && pid && c && f && r->is_number() && pid->is_number() && c->is_string() && f->is_string())
          staged_over[uint64_t(r->as_number())].push_back({uint64_t(pid->as_number()), c->as_string(), f->as_string()});
      }
    fresh = scene_from_json(world, schema, scene);  // additive; leaves nothing behind on error
  } catch (const std::exception& e) {
    return fail(std::string("load failed: ") + e.what());
  }

  // Commit: everything that could fail has already succeeded.
  sim_active_ = false;
  sim_preview_ = false;
  sim_ = SimState{};
  std::vector<Entity> olds;
  {
    std::set<uint32_t> fresh_idx;
    for (Entity e : fresh) fresh_idx.insert(e.index);
    world.for_each_entity([&](Entity e) {
      if (!fresh_idx.count(e.index)) olds.push_back(e);
    });
  }
  for (Entity e : olds) world.destroy(e);
  assets = std::move(staged_assets);
  material_baseline_ = std::move(staged_material_baseline);
  graphs_ = std::move(staged_graphs);
  bookmarks = std::move(staged_bookmarks);
  mesh_names = std::move(staged_names);
  imported_ = std::move(staged_imported);
  warnings_ = std::move(staged_warnings);
  selection_.clear();
  clear_history();
  prefab_cache_.clear();
  finish_loaded(fresh);
  environment = staged_env;
  env_map_ = std::move(staged_map);
  env_map_path_ = staged_map_path;
  environment.map = env_map_.get();
  env_dirty_ = false;
  project_path_ = scene_file ? std::string() : path;
  ++assets_revision_;
  script_path_ = staged_script;
  loaded_overrides_ = std::move(staged_over);
  resolve_loaded_prefabs();
  clear_history();
  return true;
}

bool Document::save_project(const std::string& path, std::string* error) {
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    return false;
  };
  if (sim_active_) return fail("stop the simulation before saving");
  try {
    const fs::path dir = fs::absolute(fs::path(path)).parent_path();
    json::Value doc = json::Value::object();
    doc.set("format", "ignis-project");
    doc.set("version", 1);
    json::Value arr = json::Value::array();
    for (const ImportedAsset& a : imported_) {
      json::Value o = json::Value::object();
      o.set("type", "gltf");
      std::string p = fs::path(a.path).generic_string();
      try {
        const fs::path rel = fs::relative(fs::path(a.path), dir);  // empty when there is no relative path (other drive)
        if (!rel.empty()) p = rel.generic_string();
      } catch (...) {
      }
      o.set("path", p);
      o.set("mesh_slots", double(a.meshes));   // how many of each the file had when saved: a later load keeps the runs that long
      o.set("material_slots", double(a.materials));
      o.set("texture_slots", double(a.textures));
      arr.push(std::move(o));
    }
    doc.set("assets", std::move(arr));
    if (!graphs_.empty()) {
      json::Value ga = json::Value::array();
      for (uint32_t i = 0; i < graphs_.size(); ++i) {
        if (graphs_[i].modified) {
          std::string gerr;
          if (!save_material_graph(i, "", &gerr)) return fail("material graph " + graphs_[i].path + ": " + gerr);
        }
        std::string p = graphs_[i].path;
        try {
          const fs::path rel = fs::relative(fs::path(p), dir);
          if (!rel.empty()) p = rel.generic_string();
        } catch (...) {
        }
        ga.push(p);
      }
      doc.set("material_graphs", std::move(ga));
    }
    if (!bookmarks.empty()) {
      json::Value bm = json::Value::array();
      for (const CameraBookmark& b : bookmarks) {
        json::Value o = json::Value::object();
        o.set("name", b.name);
        json::Value pos = json::Value::array();
        for (int i = 0; i < 3; ++i) pos.push(double(b.position[i]));
        o.set("position", std::move(pos));
        o.set("yaw", double(b.yaw));
        o.set("pitch", double(b.pitch));
        bm.push(std::move(o));
      }
      doc.set("bookmarks", std::move(bm));
    }
    {
      json::Value mats = json::Value::array();
      std::set<uint32_t> listed;
      for (const auto& [index, base] : material_baseline_) listed.insert(index);
      for (uint32_t index = 0; index < assets.materials.size(); ++index)
        if (!assets.materials[index].graph_params.empty() || !assets.materials[index].graph_textures.empty()) listed.insert(index);
      for (uint32_t index : listed) {
        if (index >= assets.materials.size()) continue;
        const MaterialData& md = assets.materials[index];
        const MaterialLook cur = look_of(md);
        auto bit = material_baseline_.find(index);
        const bool look_changed = bit != material_baseline_.end() && !(cur == bit->second);
        json::Value params = json::Value::object(), texs = json::Value::object();
        if (cur.graph >= 0 && size_t(cur.graph) < assets.material_graphs.size()) {
          if (!md.graph_params.empty())
            for (const matgraph::Param& gp : assets.material_graphs[size_t(cur.graph)].compiled.params) {
              float v[4];
              if (gp.kind == matgraph::ParamKind::Texture || !get_graph_param(assets, index, gp.name, v)) continue;
              json::Value a = json::Value::array();
              for (float f : v) a.push(double(f));
              params.set(gp.name, std::move(a));
            }
          for (const auto& [name, tp] : md.graph_textures) {
            std::string pth = fs::path(tp).generic_string();
            try {
              if (fs::path(tp).is_absolute()) { const fs::path rel = fs::relative(fs::path(tp), dir); if (!rel.empty()) pth = rel.generic_string(); }
            } catch (...) {
            }
            texs.set(name, pth);
          }
        }
        const bool has_params = !params.as_object().empty() || !texs.as_object().empty();
        if (!look_changed && !has_params) continue;
        json::Value o = json::Value::object();
        o.set("index", double(index));
        if (look_changed) {
          json::Value bc = json::Value::array(), em = json::Value::array();
          for (int i = 0; i < 4; ++i) bc.push(double(cur.base_color[i]));
          for (int i = 0; i < 3; ++i) em.push(double(cur.emissive[i]));
          o.set("base_color", std::move(bc));
          o.set("emissive", std::move(em));
          o.set("metallic", double(cur.metallic)); o.set("roughness", double(cur.roughness));
          o.set("normal_scale", double(cur.normal_scale)); o.set("occlusion_strength", double(cur.occlusion_strength)); o.set("alpha_cutoff", double(cur.alpha_cutoff));
          o.set("alpha", double(cur.alpha)); o.set("unlit", cur.unlit != 0); o.set("double_sided", cur.double_sided != 0);
          if (cur.graph >= 0) o.set("graph", double(cur.graph));
        }
        if (!params.as_object().empty()) o.set("params", std::move(params));
        if (!texs.as_object().empty()) o.set("textures", std::move(texs));
        mats.push(std::move(o));
      }
      if (!mats.as_array().empty()) doc.set("materials", std::move(mats));
    }
    {
      auto vec3 = [](const float* v) {
        json::Value a = json::Value::array();
        for (int i = 0; i < 3; ++i) a.push(double(v[i]));
        return a;
      };
      json::Value ev = json::Value::object();
      ev.set("sky_top", vec3(environment.sky_top));
      ev.set("sky_horizon", vec3(environment.sky_horizon));
      ev.set("ground", vec3(environment.ground));
      ev.set("intensity", double(environment.intensity));
      ev.set("implicit_sun", environment.implicit_sun);
      ev.set("rotation", double(environment.rotation));
      ev.set("background", environment.draw_background);
      if (!env_map_path_.empty()) {
        std::string mp = env_map_path_;
        try {
          const fs::path rel = fs::relative(fs::path(env_map_path_), dir);
          if (!rel.empty()) mp = rel.generic_string();
        } catch (...) {
        }
        ev.set("map", mp);
      }
      doc.set("environment", std::move(ev));
    }
    if (!script_path_.empty()) {
      std::string sp = script_path_;
      try {
        const fs::path rel = fs::relative(fs::path(script_path_), dir);
        if (!rel.empty()) sp = rel.generic_string();
      } catch (...) {
      }
      doc.set("script", sp);
    }
    SaveOptions so;
    so.allow_unschematized = true;
    so.skip_entities_with.push_back(terrain.chunk);
    so.skip_entities_with.push_back(voxel.chunk);
    so.skip_entities_with.push_back(water.surface);
    so.skip_entities_with.push_back(brush.surface);
    so.skip_entities_with.push_back(scatter.cell);
    doc.set("scene", scene_to_json(world, schema, so));
    if (json::Value ov = prefab_overrides_json(); !ov.as_array().empty()) doc.set("prefab_overrides", std::move(ov));
    const std::string text = doc.dump(2);
    const std::string tmp = path + ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      if (!out) return fail("cannot write " + tmp);
      out << text << '\n';
      out.flush();
      if (!out) return fail("write failed: " + tmp);
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
      fs::remove(path, ec);
      std::error_code ec2;
      fs::rename(tmp, path, ec2);
      if (ec2) return fail("cannot replace " + path + ": " + ec2.message());
    }
  } catch (const std::exception& e) {
    return fail(std::string("save failed: ") + e.what());
  }
  project_path_ = path;
  env_dirty_ = false;
  saved_tx_id_ = undo_.empty() ? 0 : undo_.back().id;
  return true;
}

uint64_t Document::import_gltf(const std::string& path, uint64_t parent, std::string* error, const Transform* transform) {
  auto fail = [&](const std::string& m) -> uint64_t {
    if (error) *error = m;
    return 0;
  };
  const fs::path ap = fs::absolute(fs::path(path)).lexically_normal();
  gltf::Asset ga;
  ImportSettings used;
  std::string sidecar_warning;
  try {
    ga = load_model(ap.string(), &used, &sidecar_warning);
  } catch (const std::exception& e) {
    return fail(std::string("import failed: ") + e.what());
  }
  if (!sidecar_warning.empty()) warnings_.push_back(sidecar_warning);
  uint32_t base = 0;
  bool known = false;
  size_t known_index = 0;
  for (size_t ai = 0; ai < imported_.size(); ++ai)
    if (imported_[ai].path == ap.string()) { base = imported_[ai].mesh_base; known = true; known_index = ai; }
  if (!known) base = uint32_t(assets.meshes.size());

  InstantiateOptions io;
  io.mesh_base = base;
  io.mesh_collider = mesh_collider_kind(used);
  io.collider_hulls = used.collision_hulls;
  std::vector<Entity> ents;
  try {
    ents = instantiate(world, ga, -1, io);
  } catch (const std::exception& e) {
    std::vector<Entity> stray;
    world.for_each_entity([&](Entity x) {
      if (!world.has_raw(x, uid_comp)) stray.push_back(x);
    });
    for (Entity x : stray) world.destroy(x);
    return fail(std::string("import failed: ") + e.what());
  }
  if (!known) {
    std::vector<std::string> w;
    ImportedAsset rec;
    rec.path = ap.string();
    rec.settings = used;
    rec.mesh_base = base;
    rec.material_base = uint32_t(assets.materials.size());
    rec.texture_base = uint32_t(assets.textures.size());
    append_gltf(assets, ga, &w);
    const uint32_t none[3] = {0, 0, 0};
    fit_appended_import(assets, rec, none, true);
    for (size_t i = 0; i < ga.meshes.size(); ++i) mesh_names.push_back(mesh_label(ga.meshes[i], ap.stem().string(), i));
    imported_.push_back(std::move(rec));
    known_index = imported_.size() - 1;
    for (auto& s : w) warnings_.push_back(s);
    ++assets_revision_;
  }
  for (const auto& s : ga.warnings) warnings_.push_back(ap.filename().string() + ": " + s);

  Entity root = world.create();
  std::vector<Entity> made;
  made.push_back(root);
  for (Entity e : ents)
    if (e.valid()) made.push_back(e);
  for (size_t i = 0; i < ents.size(); ++i) {
    if (!ents[i].valid()) continue;
    if (!world.has_raw(ents[i], core.name)) {
      Name n;
      fit_name(ga.nodes[i].name.empty() ? "Node " + std::to_string(i) : ga.nodes[i].name, n);
      world.add_raw(ents[i], core.name, &n);
    }
    if (!world.has_raw(ents[i], core.parent)) world.add(ents[i], Parent{root});
    world.add(ents[i], GltfNode{uint32_t(known_index), int32_t(i)});
    const int mi = ga.nodes[i].mesh;
    if (mi >= 0 && ga.meshes[size_t(mi)].target_count() > 0 && !world.get<MorphWeights>(ents[i])) {  // morph targets: poseable weights (entities sharing a mesh share its vertices)
      const gltf::Mesh& gm = ga.meshes[size_t(mi)];
      MorphWeights mw;
      const std::vector<float>& w = ga.nodes[i].weights.empty() ? gm.weights : ga.nodes[i].weights;
      mw.count = uint32_t(std::min<size_t>(gm.target_count(), kMaxMorphTargets));
      for (size_t k = 0; k < mw.count && k < w.size(); ++k) mw.w[k] = w[k];
      world.add(ents[i], mw);
    }
  }
  Name rn;
  fit_name(ap.stem().string(), rn);
  world.add_raw(root, core.name, &rn);
  world.add(root, transform ? *transform : Transform{});
  if (parent != 0 && exists(parent)) world.add(root, Parent{find(parent)});
  for (Entity e : made) {
    Uid u{next_uid_++};
    world.add_raw(e, uid_comp, &u);
    by_uid_[u.value] = e;
  }
  Op op;
  op.kind = Op::Kind::Create;
  for (Entity e : made) op.snaps.push_back(snapshot(e));
  Transaction tx;
  tx.label = "Import " + ap.filename().string();
  tx.ops.push_back(std::move(op));
  record_done(std::move(tx));
  return uid_of(root);
}

int Document::find_import(const std::string& path) const {
  const std::string ap = fs::absolute(fs::path(path)).lexically_normal().string();
  for (size_t i = 0; i < imported_.size(); ++i)
    if (imported_[i].path == ap) return int(i);
  return -1;
}

bool Document::reimport(size_t index, std::string* error, std::string* report) {
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    return false;
  };
  if (index >= imported_.size()) return fail("no such import");
  if (sim_active_) return fail("stop the simulation before reimporting");
  ImportedAsset& rec = imported_[index];
  const fs::path ap(rec.path);
  gltf::Asset ga;
  ImportSettings used;
  std::string sidecar_warning;
  try {
    ga = load_model(rec.path, &used, &sidecar_warning);
  } catch (const std::exception& e) {
    return fail("reimport of " + ap.filename().string() + " failed: " + e.what());
  }
  if (!sidecar_warning.empty()) warnings_.push_back(sidecar_warning);
  // the new content, built where it will go (the lists before it hold placeholders so the indices inside come out right)
  SceneAssets tmp;
  tmp.meshes.resize(rec.mesh_base);
  tmp.materials.resize(rec.material_base);
  tmp.textures.resize(rec.texture_base);
  std::vector<std::string> w;
  append_gltf(tmp, ga, &w);
  const uint32_t have[3] = {uint32_t(tmp.meshes.size()) - rec.mesh_base, uint32_t(tmp.materials.size()) - rec.material_base, uint32_t(tmp.textures.size()) - rec.texture_base};
  const uint32_t old[3] = {rec.meshes, rec.materials, rec.textures};
  const bool last = index + 1 == imported_.size() && assets.meshes.size() == size_t(rec.mesh_base) + rec.meshes &&
                    assets.materials.size() == size_t(rec.material_base) + rec.materials && assets.textures.size() == size_t(rec.texture_base) + rec.textures;
  uint32_t fin[3];
  bool cut = false;
  for (int k = 0; k < 3; ++k) {
    fin[k] = last ? std::max(have[k], old[k]) : old[k];
    cut |= have[k] > fin[k];
  }
  // material edits made in the editor: remember them against what the file said
  std::map<uint32_t, std::pair<MaterialLook, MaterialLook>> edits;   // index -> (file's look before, current look)
  for (const auto& [idx, base_look] : material_baseline_)
    if (idx >= rec.material_base && idx < rec.material_base + rec.materials) edits[idx] = {base_look, look_of(assets.materials[idx])};
  if (last) {
    assets.meshes.resize(size_t(rec.mesh_base) + fin[0]);
    assets.materials.resize(size_t(rec.material_base) + fin[1]);
    assets.textures.resize(size_t(rec.texture_base) + fin[2]);
  }
  for (uint32_t i = 0; i < fin[0]; ++i) {
    MeshData& dst = assets.meshes[rec.mesh_base + i];
    const uint32_t rev = dst.revision, layout = dst.layout_revision;
    dst = i < have[0] ? std::move(tmp.meshes[rec.mesh_base + i]) : placeholder_mesh();
    dst.revision = rev + 1;
    dst.layout_revision = layout + 1;
  }
  for (uint32_t i = 0; i < fin[1]; ++i) assets.materials[rec.material_base + i] = i < have[1] ? tmp.materials[rec.material_base + i] : MaterialData{};
  for (uint32_t i = 0; i < fin[2]; ++i) {
    TextureData& dst = assets.textures[rec.texture_base + i];
    const uint32_t rev = dst.revision;
    dst = i < have[2] ? std::move(tmp.textures[rec.texture_base + i]) : placeholder_texture();
    dst.revision = rev + 1;
  }
  rec.meshes = fin[0];
  rec.materials = fin[1];
  rec.textures = fin[2];
  rec.settings = used;
  if (cut) clamp_import_refs(assets, rec);
  for (const auto& [idx, e] : edits) {
    if (idx >= rec.material_base + have[1]) { material_baseline_.erase(idx); continue; }   // the material is gone from the file
    const MaterialLook fresh = look_of(assets.materials[idx]);
    apply_look(merge_look(e.first, e.second, fresh), &assets.materials[idx]);
    material_baseline_[idx] = fresh;
  }
  if (mesh_names.size() < assets.meshes.size()) mesh_names.resize(assets.meshes.size());
  for (uint32_t i = 0; i < fin[0]; ++i)
    mesh_names[rec.mesh_base + i] = i < ga.meshes.size() ? mesh_label(ga.meshes[i], ap.stem().string(), i) : ap.stem().string() + " (empty slot)";
  for (auto& s : w) warnings_.push_back(s);
  for (const auto& s : ga.warnings) warnings_.push_back(ap.filename().string() + ": " + s);
  if (cut)
    warnings_.push_back(ap.filename().string() + " now has more meshes, materials or textures than the project keeps for it; the extra ones were left out "
                        "(import it as a new file to use them)");
  if (fin[0] != old[0] || fin[1] != old[1] || fin[2] != old[2]) env_dirty_ = true;   // the saved slot counts change
  ++assets_revision_;
  if (report) {
    char buf[256];
    std::snprintf(buf, sizeof buf, "reimported %s: %u meshes, %u materials, %u textures%s", ap.filename().string().c_str(), have[0], have[1], have[2],
                  cut ? " (some left out)" : "");
    *report = buf;
  }
  return true;
}

}  // namespace ignis::editor

