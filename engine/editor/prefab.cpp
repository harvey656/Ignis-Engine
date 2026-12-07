// Prefabs for the editor document (see document.h and docs/EDITOR.md).
//
// A prefab file stores a subtree: for every entity a "pid" (its id inside the file), its parent pid and its components (hex of the portable
// bytes; Entity fields hold pids). An instance in the scene is a copy whose entities carry a PrefabLink {root, pid}; the instance root also
// carries PrefabInstance {path}. Nothing about *which* fields are overridden is stored: a field is overridden when the entity's value differs from
// the prefab's, so overrides follow edits and undo for free. (Project files do save the override list, to know on load which fields to keep
// when the prefab changed while the project was closed.)
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>

#include "editor/document.h"

namespace ignis::editor {
namespace fs = std::filesystem;

namespace {
uint32_t name_hash(const std::string& s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) { h ^= c; h *= 16777619u; }
  return h ? h : 1;
}
bool hash_has(const uint32_t* a, uint32_t h) {
  for (int i = 0; i < 4; ++i) if (a[i] == h) return true;
  return false;
}
void hash_add(uint32_t* a, uint32_t h) {
  if (hash_has(a, h)) return;
  for (int i = 0; i < 4; ++i) if (!a[i]) { a[i] = h; return; }  // full: the 5th change is not remembered (docs/LIMITATIONS.md)
}
void hash_del(uint32_t* a, uint32_t h) {
  for (int i = 0; i < 4; ++i) if (a[i] == h) a[i] = 0;
}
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
uint32_t field_bytes(const FieldDesc& f) {
  uint32_t n = 1;
  switch (f.type) {
    case FieldType::Bool: case FieldType::I8: case FieldType::U8: n = 1; break;
    case FieldType::I16: case FieldType::U16: n = 2; break;
    case FieldType::I32: case FieldType::U32: case FieldType::F32: n = 4; break;
    case FieldType::I64: case FieldType::U64: case FieldType::F64: case FieldType::Entity: n = 8; break;
    case FieldType::String: return f.count;
  }
  return n * f.count;
}
template <class T>
std::vector<std::byte> bytes_of(const T& v) {
  std::vector<std::byte> b(sizeof(T));
  std::memcpy(b.data(), &v, sizeof(T));
  return b;
}
void collect_subtree(uint64_t root, const Hierarchy& h, std::vector<uint64_t>& out) {
  out.push_back(root);
  for (uint64_t c : h.kids(root)) collect_subtree(c, h, out);
}
}  // namespace

struct Document::PrefabCtx {
  Document& d;
  using PidMap = std::map<uint64_t, uint64_t>;
  explicit PrefabCtx(Document& doc) : d(doc) {}

  // Opens an edit session unless one is open, so everything done in the scope is one undo step.
  struct Scope {
    Document& d;
    bool own;
    Scope(Document& doc, const std::string& label) : d(doc), own(!doc.session_active_) { if (own) d.begin_edit(label); }
    ~Scope() { if (own) d.end_edit(); }
  };

  PrefabLink* link(Entity e) const { return e.valid() ? static_cast<PrefabLink*>(d.world.get_raw(e, d.prefab_link_comp)) : nullptr; }
  PrefabLink* link(uint64_t uid) const { return link(d.find(uid)); }
  PrefabInstance* inst(uint64_t uid) const {
    Entity e = d.find(uid);
    return e.valid() ? static_cast<PrefabInstance*>(d.world.get_raw(e, d.prefab_instance_comp)) : nullptr;
  }
  uint64_t root_of(uint64_t uid) const {
    PrefabLink* l = link(uid);
    return l ? d.uid_of(l->root) : 0;
  }
  bool skip_comp(ComponentId c) const {
    return c == d.uid_comp || c == d.core.world_matrix || c == d.core.parent || c == d.prefab_link_comp || !d.schema.fields(c);
  }
  bool structural(ComponentId c) const {
    return !skip_comp(c) && c != d.prefab_instance_comp && c != d.core.name && c != d.core.transform;
  }
  std::string path_of(uint64_t root) const {
    PrefabInstance* p = inst(root);
    return p ? std::string(p->path, strnlen(p->path, sizeof p->path)) : std::string();
  }
  const PrefabTree* tree_of(uint64_t root) const { return d.prefab_tree(path_of(root), nullptr); }

  std::vector<std::byte> link_blob(uint64_t root, uint64_t pid, const uint32_t* rem = nullptr, const uint32_t* add = nullptr) const {
    PrefabLink l{};
    std::vector<std::byte> b = bytes_of(l);
    std::memcpy(b.data() + offsetof(PrefabLink, root), &root, 8);
    std::memcpy(b.data() + offsetof(PrefabLink, pid), &pid, 8);
    if (rem) std::memcpy(b.data() + offsetof(PrefabLink, removed), rem, 16);
    if (add) std::memcpy(b.data() + offsetof(PrefabLink, added), add, 16);
    return b;
  }
  std::vector<std::byte> instance_blob(const std::string& path) const {
    PrefabInstance pi{};
    std::memcpy(pi.path, path.data(), std::min(path.size(), sizeof(pi.path) - 1));
    return bytes_of(pi);
  }

  void map_entities(ComponentId c, std::vector<std::byte>& b, const std::function<uint64_t(uint64_t)>& f) const {
    const auto* fields = d.schema.fields(c);
    if (!fields) return;
    for (const FieldDesc& fd : *fields) {
      if (fd.type != FieldType::Entity) continue;
      for (uint32_t k = 0; k < fd.count; ++k) {
        uint64_t u;
        std::memcpy(&u, b.data() + fd.offset + size_t(k) * 8, 8);
        u = f(u);
        std::memcpy(b.data() + fd.offset + size_t(k) * 8, &u, 8);
      }
    }
  }
  std::vector<std::byte> mapped(ComponentId c, std::vector<std::byte> b, const PidMap& pm) const {
    map_entities(c, b, [&](uint64_t pid) {
      auto it = pm.find(pid);
      return it == pm.end() ? uint64_t(0) : it->second;
    });
    return b;
  }

  // pid (in the file) -> uid, for everything of `T` that exists in the scene as part of instance `R`.
  PidMap pid_map(uint64_t R, const PrefabTree& T) const {
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> by;
    d.world.for_each_entity([&](Entity e) {
      if (PrefabLink* l = link(e)) by[{d.uid_of(l->root), l->pid}] = d.uid_of(e);
    });
    PidMap pm;
    if (T.ents.empty()) return pm;
    pm[T.ents[0].pid] = R;
    for (const PrefabEntity& pe : T.ents) {
      if (pe.owner == 0) {
        auto it = by.find({R, pe.pid});
        if (it != by.end() && pe.pid != T.ents[0].pid) pm[pe.pid] = it->second;
      } else {
        auto o = pm.find(pe.owner);
        if (o == pm.end()) continue;
        auto it = by.find({o->second, pe.xpid});
        if (it != by.end()) pm[pe.pid] = it->second;
      }
    }
    return pm;
  }

  const PrefabEntity* ent(const PrefabTree& T, uint64_t pid) const {
    for (const PrefabEntity& pe : T.ents) if (pe.pid == pid && pe.owner == 0) return &pe;
    return nullptr;
  }
  const ComponentBlob* blob(const PrefabEntity& pe, ComponentId c) const {
    for (const ComponentBlob& b : pe.comps) if (b.id == c) return &b;
    return nullptr;
  }

  // Fields of one entity that differ from the prefab.
  void entity_diff(uint64_t R, const PrefabTree& T, const PidMap& pm, const PrefabEntity& pe, std::vector<PrefabFieldKey>& out) const {
    auto it = pm.find(pe.pid);
    if (it == pm.end()) return;
    Entity M = d.find(it->second);
    if (!M.valid()) return;
    const bool is_root = pe.pid == T.ents[0].pid;
    for (const ComponentBlob& b : pe.comps) {
      if (b.id == d.prefab_instance_comp || !d.world.has_raw(M, b.id)) continue;
      if (is_root && (b.id == d.core.transform || b.id == d.core.name)) continue;
      const std::vector<std::byte> cur = d.portable_bytes(M, b.id), want = mapped(b.id, b.bytes, pm);
      if (cur.size() != want.size()) continue;
      for (const FieldDesc& f : *d.schema.fields(b.id))
        if (std::memcmp(cur.data() + f.offset, want.data() + f.offset, field_bytes(f)) != 0) out.push_back({pe.pid, d.schema.name_of(b.id), f.name});
    }
    (void)R;
  }

  // ---- file format -------------------------------------------------------------------------------------------------
  std::string serialize(const PrefabTree& T) const {
    json::Value doc = json::Value::object();
    doc.set("format", "ignis-prefab");
    doc.set("version", 1);
    json::Value ents = json::Value::array();
    for (const PrefabEntity& pe : T.ents) {
      json::Value e = json::Value::object();
      e.set("pid", double(pe.pid));
      if (pe.parent) e.set("parent", double(pe.parent));
      if (pe.owner) { e.set("owner", double(pe.owner)); e.set("xpid", double(pe.xpid)); }
      json::Value comps = json::Value::object();
      for (const ComponentBlob& b : pe.comps) {
        comps.set(d.schema.name_of(b.id), to_hex(b.bytes));
        if (b.id == d.core.mesh_renderer && b.bytes.size() == sizeof(MeshRenderer)) {
          MeshRenderer mr;
          std::memcpy(&mr, b.bytes.data(), sizeof mr);
          if (mr.mesh >= kBuiltinMeshCount && mr.mesh < d.mesh_names.size()) e.set("mesh_name", d.mesh_names[mr.mesh]);
        }
      }
      e.set("components", std::move(comps));
      ents.push(std::move(e));
    }
    doc.set("entities", std::move(ents));
    json::Value ov = json::Value::array();
    for (const auto& [owner, keys] : T.inner_overrides)
      for (const PrefabFieldKey& k : keys) {
        json::Value o = json::Value::object();
        o.set("owner", double(owner));
        o.set("pid", double(k.pid));
        o.set("comp", k.comp);
        o.set("field", k.field);
        ov.push(std::move(o));
      }
    doc.set("inner_overrides", std::move(ov));
    return doc.dump(2) + "\n";
  }

  bool parse(const std::string& text, PrefabTree& out, std::string* err) const {
    auto fail = [&](const std::string& m) {
      if (err) *err = m;
      return false;
    };
    json::Value doc;
    try { doc = json::Value::parse(text); } catch (const std::exception& e) { return fail(std::string("bad prefab file: ") + e.what()); }
    const json::Value* fmt = doc.is_object() ? doc.find("format") : nullptr;
    const json::Value* ents = doc.is_object() ? doc.find("entities") : nullptr;
    if (!fmt || !fmt->is_string() || fmt->as_string() != "ignis-prefab" || !ents || !ents->is_array()) return fail("not an ignis prefab");
    out = PrefabTree{};
    out.text = text;
    std::set<uint64_t> seen;
    for (const json::Value& e : ents->as_array()) {
      const json::Value* pid = e.is_object() ? e.find("pid") : nullptr;
      if (!pid || !pid->is_number() || !seen.insert(uint64_t(pid->as_number())).second) return fail("bad prefab entity");
      PrefabEntity pe;
      pe.pid = uint64_t(pid->as_number());
      if (const json::Value* v = e.find("parent"); v && v->is_number()) pe.parent = uint64_t(v->as_number());
      if (const json::Value* v = e.find("owner"); v && v->is_number()) pe.owner = uint64_t(v->as_number());
      if (const json::Value* v = e.find("xpid"); v && v->is_number()) pe.xpid = uint64_t(v->as_number());
      if (pe.parent && !seen.count(pe.parent)) return fail("prefab entity listed before its parent");
      if (out.ents.empty() && (pe.parent || pe.owner)) return fail("first prefab entity must be the root");
      const json::Value* comps = e.find("components");
      if (comps && comps->is_object())
        for (const auto& [name, hex] : comps->as_object()) {
          const ComponentId c = d.schema.find(name);
          std::vector<std::byte> bytes;
          if (c == kInvalidComponent || skip_comp(c) || !hex.is_string() || !from_hex(hex.as_string(), &bytes) || bytes.size() != d.world.info(c).size) continue;
          if (c == d.core.mesh_renderer) {
            MeshRenderer mr;
            std::memcpy(&mr, bytes.data(), sizeof mr);
            if (mr.mesh >= kBuiltinMeshCount && mr.mesh != kNoAsset) {
              const json::Value* mn = e.find("mesh_name");
              const auto it = mn && mn->is_string() ? std::find(d.mesh_names.begin(), d.mesh_names.end(), mn->as_string()) : d.mesh_names.end();
              mr.mesh = it != d.mesh_names.end() ? uint32_t(it - d.mesh_names.begin()) : kNoAsset;
              std::memcpy(bytes.data(), &mr, sizeof mr);
            }
          }
          pe.comps.push_back({c, std::move(bytes)});
        }
      std::sort(pe.comps.begin(), pe.comps.end(), [](auto& a, auto& b) { return a.id < b.id; });
      out.ents.push_back(std::move(pe));
    }
    if (out.ents.empty()) return fail("prefab is empty");
    if (const json::Value* ov = doc.find("inner_overrides"); ov && ov->is_array())
      for (const json::Value& o : ov->as_array()) {
        const json::Value *ow = o.find("owner"), *pid = o.find("pid"), *c = o.find("comp"), *f = o.find("field");
        if (ow && pid && c && f && ow->is_number() && pid->is_number() && c->is_string() && f->is_string())
          out.inner_overrides[uint64_t(ow->as_number())].push_back({uint64_t(pid->as_number()), c->as_string(), f->as_string()});
      }
    return true;
  }

  // Builds the tree for the instance (or plain subtree) rooted at R. root_pid: the pid R gets (1 for a new prefab).
  PrefabTree build(uint64_t R, uint64_t root_pid, std::map<uint64_t, uint64_t>* pid_of_out = nullptr) const {
    PrefabTree T;
    const Hierarchy h = d.hierarchy();
    std::vector<uint64_t> order;
    collect_subtree(R, h, order);
    std::map<uint64_t, uint64_t> pid_of;
    uint64_t next = root_pid + 1;
    for (uint64_t u : order)
      if (u != R && root_of(u) == R) next = std::max(next, link(u)->pid + 1);
    for (uint64_t u : order) {
      if (u == R) { pid_of[u] = root_pid; continue; }
      if (root_of(u) == R) pid_of[u] = link(u)->pid;
      else pid_of[u] = next++;
    }
    for (uint64_t u : order) {
      PrefabEntity pe;
      pe.pid = pid_of[u];
      pe.parent = u == R ? 0 : pid_of[d.parent_of(u)];
      if (u != R) {
        PrefabLink* l = link(u);
        const uint64_t lr = l ? d.uid_of(l->root) : 0;
        if (l && lr != R && lr != u && pid_of.count(lr)) { pe.owner = pid_of[lr]; pe.xpid = l->pid; }
      }
      EntitySnapshot s = d.snapshot(d.find(u));
      for (ComponentBlob& b : s.comps) {
        if (skip_comp(b.id)) continue;
        if (u == R && b.id == d.prefab_instance_comp) continue;
        if (u == R && b.id == d.core.transform) b.bytes = bytes_of(Transform{});
        map_entities(b.id, b.bytes, [&](uint64_t uid) {
          auto it = pid_of.find(uid);
          return it == pid_of.end() ? uint64_t(0) : it->second;
        });
        pe.comps.push_back(std::move(b));
      }
      T.ents.push_back(std::move(pe));
    }
    // overrides of nested instances (relative to their own prefabs), so a later instantiate keeps them
    for (uint64_t u : order) {
      if (u == R || !inst(u)) continue;
      T.inner_overrides[pid_of[u]] = d.overrides(u);
    }
    if (pid_of_out) *pid_of_out = std::move(pid_of);
    return T;
  }

  // Links every entity of the subtree to R (new entities get a link; nested instance roots become members of R).
  void adopt(uint64_t R, const std::map<uint64_t, uint64_t>& pid_of, const std::string& rel_path, bool add_instance) {
    Transaction tx;
    tx.label = "Link Prefab";
    for (const auto& [u, pid] : pid_of) {
      Entity e = d.find(u);
      PrefabLink* l = link(e);
      const uint64_t lr = l ? d.uid_of(l->root) : 0;
      if (l && lr != u && lr != 0) continue;  // member of R, or of a nested instance: unchanged
      Op op;
      op.uid = u;
      op.comp = d.prefab_link_comp;
      if (!l) {
        op.kind = Op::Kind::Add;
        op.after = link_blob(R, pid);
      } else {
        op.kind = Op::Kind::Set;  // a nested top-level instance root: now a member of R
        op.before = d.portable_bytes(e, op.comp);
        op.after = link_blob(R, pid, l->removed, l->added);
      }
      tx.ops.push_back(std::move(op));
    }
    if (add_instance) {
      Op op;
      op.kind = Op::Kind::Add;
      op.uid = R;
      op.comp = d.prefab_instance_comp;
      op.after = instance_blob(rel_path);
      tx.ops.push_back(std::move(op));
    }
    if (!tx.ops.empty()) d.exec(std::move(tx));
  }

  std::vector<uint64_t> instance_roots() const {
    std::vector<uint64_t> top, nested;
    d.world.for_each_entity([&](Entity e) {
      if (!d.world.has_raw(e, d.prefab_instance_comp)) return;
      const uint64_t u = d.uid_of(e);
      PrefabLink* l = link(e);
      (l && d.uid_of(l->root) != u ? nested : top).push_back(u);
    });
    std::sort(top.begin(), top.end());
    std::sort(nested.begin(), nested.end());
    top.insert(top.end(), nested.begin(), nested.end());
    return top;
  }

  bool write_file(const std::string& abs, const std::string& text, std::string* err) const {
    std::error_code ec;
    if (fs::path(abs).has_parent_path()) fs::create_directories(fs::path(abs).parent_path(), ec);
    std::ofstream out(abs, std::ios::binary | std::ios::trunc);
    if (!out) { if (err) *err = "cannot write " + abs; return false; }
    out << text;
    out.flush();
    if (!out) { if (err) *err = "write failed: " + abs; return false; }
    return true;
  }
};

// ---- paths and cache -----------------------------------------------------------------------------------------------------
std::string Document::prefab_abs(const std::string& path) const {
  fs::path p(path);
  if (p.is_relative()) {
    const fs::path base = project_path_.empty() ? fs::current_path() : fs::absolute(fs::path(project_path_)).parent_path();
    p = base / p;
  }
  return p.lexically_normal().generic_string();
}

std::string Document::prefab_rel(const std::string& path) const {
  const fs::path abs = fs::absolute(fs::path(path)).lexically_normal();
  if (!project_path_.empty()) {
    try {
      const fs::path rel = fs::relative(abs, fs::absolute(fs::path(project_path_)).parent_path());
      if (!rel.empty()) return rel.generic_string();
    } catch (...) {
    }
  }
  return abs.generic_string();
}

const PrefabTree* Document::prefab_tree(const std::string& path, std::string* error) {
  if (path.empty()) { if (error) *error = "no prefab path"; return nullptr; }
  const std::string abs = prefab_abs(path);
  auto it = prefab_cache_.find(abs);
  if (it != prefab_cache_.end()) return &it->second;
  std::ifstream in(abs, std::ios::binary);
  if (!in) { if (error) *error = "cannot open " + abs; return nullptr; }
  std::stringstream ss;
  ss << in.rdbuf();
  PrefabTree t;
  if (!PrefabCtx(*this).parse(ss.str(), t, error)) return nullptr;
  return &(prefab_cache_[abs] = std::move(t));
}

// ---- queries ---------------------------------------------------------------------------------------------------------------
uint64_t Document::instance_of(uint64_t uid) const { return PrefabCtx(const_cast<Document&>(*this)).root_of(uid); }
bool Document::is_prefab_root(uint64_t uid) const { return PrefabCtx(const_cast<Document&>(*this)).inst(uid) != nullptr; }
std::string Document::prefab_path(uint64_t root) const { return PrefabCtx(const_cast<Document&>(*this)).path_of(root); }

bool Document::can_modify_structure(uint64_t uid, std::string* why) const {
  PrefabCtx x(const_cast<Document&>(*this));
  PrefabLink* l = x.link(uid);
  if (!l || uid_of(l->root) == uid) return true;
  if (why) *why = "belongs to a prefab instance; unpack it or edit the prefab";
  return false;
}

std::vector<PrefabFieldKey> Document::overrides(uint64_t root) const {
  PrefabCtx x(const_cast<Document&>(*this));
  std::vector<PrefabFieldKey> out;
  const PrefabTree* T = x.tree_of(root);
  if (!T || !x.inst(root)) return out;
  const auto pm = x.pid_map(root, *T);
  for (const PrefabEntity& pe : T->ents)
    if (pe.owner == 0) x.entity_diff(root, *T, pm, pe, out);
  return out;
}

std::vector<ComponentId> Document::removed_components(uint64_t uid) const {
  PrefabCtx x(const_cast<Document&>(*this));
  std::vector<ComponentId> out;
  PrefabLink* l = x.link(uid);
  const uint64_t R = l ? uid_of(l->root) : 0;
  const PrefabTree* T = R ? x.tree_of(R) : nullptr;
  const PrefabEntity* pe = T ? x.ent(*T, l->pid) : nullptr;
  if (!pe) return out;
  Entity e = find(uid);
  for (const ComponentBlob& b : pe->comps)
    if (x.structural(b.id) && !world.has_raw(e, b.id)) out.push_back(b.id);
  return out;
}

std::vector<PrefabFieldKey> Document::entity_overrides(uint64_t uid) const {
  PrefabCtx x(const_cast<Document&>(*this));
  std::vector<PrefabFieldKey> out;
  const uint64_t R = x.root_of(uid);
  PrefabLink* l = x.link(uid);
  const PrefabTree* T = R ? x.tree_of(R) : nullptr;
  const PrefabEntity* pe = T ? x.ent(*T, l->pid) : nullptr;
  if (pe) x.entity_diff(R, *T, x.pid_map(R, *T), *pe, out);
  return out;
}

bool Document::is_overridden(uint64_t uid, ComponentId comp, const std::string& field) const {
  const std::string cn = schema.name_of(comp);
  for (const auto& k : entity_overrides(uid)) if (k.comp == cn && (field.empty() || k.field == field)) return true;
  return false;
}

bool Document::component_overridden(uint64_t uid, ComponentId comp) const {
  if (is_overridden(uid, comp, "")) return true;
  PrefabCtx x(const_cast<Document&>(*this));
  PrefabLink* l = x.link(uid);
  if (!l) return false;
  const uint32_t h = name_hash(schema.name_of(comp));
  return hash_has(l->added, h) || hash_has(l->removed, h);
}

// ---- keeping the structural hashes right ---------------------------------------------------------------------------------------
void Document::sync_link_hashes(uint64_t uid) {
  PrefabCtx x(*this);
  Entity e = find(uid);
  PrefabLink* l = x.link(e);
  if (!l) return;
  const uint64_t R = uid_of(l->root);
  const PrefabTree* T = R ? x.tree_of(R) : nullptr;
  const PrefabEntity* pe = T ? x.ent(*T, l->pid) : nullptr;
  if (!pe) return;
  PrefabLink nl = *l;
  std::memset(nl.removed, 0, sizeof nl.removed);
  std::memset(nl.added, 0, sizeof nl.added);
  for (const ComponentBlob& b : pe->comps)
    if (x.structural(b.id) && !world.has_raw(e, b.id)) hash_add(nl.removed, name_hash(schema.name_of(b.id)));
  for (ComponentId c : world.components_of(e))
    if (x.structural(c) && !x.blob(*pe, c)) hash_add(nl.added, name_hash(schema.name_of(c)));
  if (std::memcmp(nl.removed, l->removed, 16) == 0 && std::memcmp(nl.added, l->added, 16) == 0) return;
  Op op;
  op.kind = Op::Kind::Set;
  op.uid = uid;
  op.comp = prefab_link_comp;
  op.before = portable_bytes(e, prefab_link_comp);
  op.after = x.link_blob(uid_of(l->root), l->pid, nl.removed, nl.added);
  Transaction tx;
  tx.label = "Prefab structure";
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
}

// ---- reconcile: bring an instance in line with a (possibly changed) prefab ------------------------------------------------------
void Document::reconcile_prefab(uint64_t R, const PrefabTree& T, const std::set<PrefabFieldKey>& keep) {
  PrefabCtx x(*this);
  if (T.ents.empty() || !exists(R)) return;
  auto pm = x.pid_map(R, T);
  Transaction tx;
  tx.label = "Update Prefab Instance";

  // 1. entities the prefab gained
  std::vector<const PrefabEntity*> fresh;
  for (const PrefabEntity& pe : T.ents)
    if (!pm.count(pe.pid)) { pm[pe.pid] = next_uid_++; fresh.push_back(&pe); }
  if (!fresh.empty()) {
    Op create;
    create.kind = Op::Kind::Create;
    for (const PrefabEntity* pe : fresh) {
      EntitySnapshot s;
      s.uid = pm[pe->pid];
      for (const ComponentBlob& b : pe->comps) s.comps.push_back({b.id, x.mapped(b.id, b.bytes, pm)});
      if (pe->parent && pm.count(pe->parent)) s.comps.push_back({core.parent, bytes_of(pm[pe->parent])});
      if (pe->owner && pm.count(pe->owner)) s.comps.push_back({prefab_link_comp, x.link_blob(pm[pe->owner], pe->xpid)});
      else s.comps.push_back({prefab_link_comp, x.link_blob(R, pe->pid)});
      std::sort(s.comps.begin(), s.comps.end(), [](auto& a, auto& b) { return a.id < b.id; });
      create.snaps.push_back(std::move(s));
    }
    tx.ops.push_back(std::move(create));
  }
  const std::set<const PrefabEntity*> fresh_set(fresh.begin(), fresh.end());

  // 2. entities that exist: fields, components
  for (const PrefabEntity& pe : T.ents) {
    if (pe.owner != 0 || fresh_set.count(&pe)) continue;
    Entity M = find(pm[pe.pid]);
    if (!M.valid()) continue;
    const uint64_t muid = pm[pe.pid];
    const bool is_root = pe.pid == T.ents[0].pid;
    PrefabLink* l = x.link(M);
    uint32_t rem[4] = {0, 0, 0, 0}, add[4] = {0, 0, 0, 0};
    if (l) { std::memcpy(rem, l->removed, 16); std::memcpy(add, l->added, 16); }
    std::set<uint32_t> tree_hashes;
    for (const ComponentBlob& b : pe.comps) {
      const uint32_t h = name_hash(schema.name_of(b.id));
      if (x.structural(b.id)) tree_hashes.insert(h);
      if (x.structural(b.id) && hash_has(rem, h)) continue;  // this instance removed it
      const std::vector<std::byte> want = x.mapped(b.id, b.bytes, pm);
      if (!world.has_raw(M, b.id)) {
        Op op;
        op.kind = Op::Kind::Add;
        op.uid = muid;
        op.comp = b.id;
        op.after = want;
        tx.ops.push_back(std::move(op));
        hash_del(add, h);
        continue;
      }
      if (b.id == prefab_instance_comp) continue;
      if (is_root && (b.id == core.transform || b.id == core.name)) continue;
      hash_del(add, h);
      std::vector<std::byte> cur = portable_bytes(M, b.id), next = cur;
      const std::string cn = schema.name_of(b.id);
      for (const FieldDesc& f : *schema.fields(b.id)) {
        if (keep.count({pe.pid, cn, f.name})) continue;
        std::memcpy(next.data() + f.offset, want.data() + f.offset, field_bytes(f));
      }
      if (next != cur) {
        Op op;
        op.kind = Op::Kind::Set;
        op.uid = muid;
        op.comp = b.id;
        op.before = std::move(cur);
        op.after = std::move(next);
        tx.ops.push_back(std::move(op));
      }
    }
    for (ComponentId c : world.components_of(M)) {  // components the prefab dropped
      if (!x.structural(c) || x.blob(pe, c)) continue;
      const uint32_t h = name_hash(schema.name_of(c));
      if (hash_has(add, h)) continue;  // added by the instance
      Op op;
      op.kind = Op::Kind::Remove;
      op.uid = muid;
      op.comp = c;
      op.before = portable_bytes(M, c);
      tx.ops.push_back(std::move(op));
    }
    for (int i = 0; i < 4; ++i)  // forget removals of components the prefab no longer has
      if (rem[i] && !tree_hashes.count(rem[i])) rem[i] = 0;
    if (l && (std::memcmp(rem, l->removed, 16) != 0 || std::memcmp(add, l->added, 16) != 0)) {
      Op op;
      op.kind = Op::Kind::Set;
      op.uid = muid;
      op.comp = prefab_link_comp;
      op.before = portable_bytes(M, prefab_link_comp);
      op.after = x.link_blob(uid_of(l->root), l->pid, rem, add);
      tx.ops.push_back(std::move(op));
    }
  }

  // 3. entities the prefab lost
  std::set<uint64_t> live_pids;
  for (const PrefabEntity& pe : T.ents) if (pe.owner == 0) live_pids.insert(pe.pid);
  std::vector<uint64_t> dead;
  {
    const Hierarchy h = hierarchy();
    std::set<uint64_t> seen;
    world.for_each_entity([&](Entity e) {
      PrefabLink* l = x.link(e);
      const uint64_t u = uid_of(e);
      if (!l || uid_of(l->root) != R || u == R || live_pids.count(l->pid) || seen.count(u)) return;
      std::vector<uint64_t> sub;
      collect_subtree(u, h, sub);
      for (uint64_t s : sub) if (seen.insert(s).second) dead.push_back(s);
    });
  }
  if (!dead.empty()) {
    null_references_to(dead, tx);
    Op op;
    op.kind = Op::Kind::Destroy;
    for (uint64_t u : dead) op.snaps.push_back(snapshot(find(u)));
    tx.ops.push_back(std::move(op));
  }
  if (!tx.ops.empty()) exec(std::move(tx));
}

// ---- making / instantiating -------------------------------------------------------------------------------------------------------
bool Document::make_prefab(uint64_t root, const std::string& path, std::string* error) {
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    return false;
  };
  PrefabCtx x(*this);
  if (!exists(root)) return fail("no such entity");
  if (path.empty()) return fail("no path given");
  if (x.inst(root)) return fail("already a prefab instance");
  if (x.link(root)) return fail("belongs to a prefab instance; unpack it first");
  std::map<uint64_t, uint64_t> pid_of;
  PrefabTree T = x.build(root, 1, &pid_of);
  const std::string abs = prefab_abs(path);
  if (!x.write_file(abs, x.serialize(T), error)) return false;
  PrefabTree parsed;
  if (!x.parse(x.serialize(T), parsed, error)) return false;
  prefab_cache_[abs] = std::move(parsed);
  PrefabCtx::Scope scope(*this, "Make Prefab");
  x.adopt(root, pid_of, prefab_rel(abs), true);
  return true;
}

uint64_t Document::instantiate_prefab(const std::string& path, uint64_t parent, const Transform* transform, std::string* error) {
  PrefabCtx x(*this);
  const PrefabTree* T = prefab_tree(path, error);
  if (!T) return 0;
  if (parent != 0 && !exists(parent)) parent = 0;
  PrefabCtx::PidMap pm;
  for (const PrefabEntity& pe : T->ents) pm[pe.pid] = next_uid_++;
  const uint64_t R = pm[T->ents[0].pid];
  Op create;
  create.kind = Op::Kind::Create;
  for (const PrefabEntity& pe : T->ents) {
    EntitySnapshot s;
    s.uid = pm[pe.pid];
    for (const ComponentBlob& b : pe.comps) {
      std::vector<std::byte> bytes = x.mapped(b.id, b.bytes, pm);
      if (pe.pid == T->ents[0].pid && b.id == core.transform && transform) bytes = bytes_of(*transform);
      s.comps.push_back({b.id, std::move(bytes)});
    }
    const uint64_t par = pe.parent ? pm[pe.parent] : parent;
    if (par) s.comps.push_back({core.parent, bytes_of(par)});
    if (pe.owner) s.comps.push_back({prefab_link_comp, x.link_blob(pm[pe.owner], pe.xpid)});
    else s.comps.push_back({prefab_link_comp, x.link_blob(R, pe.pid)});
    if (pe.pid == T->ents[0].pid) s.comps.push_back({prefab_instance_comp, x.instance_blob(prefab_rel(prefab_abs(path)))});
    std::sort(s.comps.begin(), s.comps.end(), [](auto& a, auto& b) { return a.id < b.id; });
    create.snaps.push_back(std::move(s));
  }
  PrefabCtx::Scope scope(*this, "Instantiate Prefab");
  Transaction tx;
  tx.label = "Instantiate Prefab";
  tx.ops.push_back(std::move(create));
  exec(std::move(tx));
  // nested instances: bring them up to date with their own prefabs (the file stores their state at save time)
  for (const PrefabEntity& pe : T->ents) {
    const uint64_t u = pm[pe.pid];
    if (u == R || !x.inst(u)) continue;
    const PrefabTree* TX = x.tree_of(u);
    if (!TX) continue;
    std::set<PrefabFieldKey> keep;
    if (auto it = T->inner_overrides.find(pe.pid); it != T->inner_overrides.end()) keep.insert(it->second.begin(), it->second.end());
    reconcile_prefab(u, *TX, keep);
  }
  return R;
}

// ---- apply / revert / unpack --------------------------------------------------------------------------------------------------------
bool Document::apply_instance(uint64_t R, std::string* error) {
  PrefabCtx x(*this);
  if (!x.inst(R)) { if (error) *error = "not a prefab instance"; return false; }
  const std::string path = x.path_of(R);
  const PrefabTree* old = prefab_tree(path, error);
  if (!old) return false;
  const std::string abs = prefab_abs(path);
  std::map<uint64_t, uint64_t> pid_of;
  PrefabTree T = x.build(R, old->ents[0].pid, &pid_of);
  const std::string text = x.serialize(T);
  PrefabTree parsed;
  if (!x.parse(text, parsed, error)) return false;
  if (!x.write_file(abs, text, error)) return false;
  // other instances keep what they override (judged against the old prefab)
  std::vector<std::pair<uint64_t, std::set<PrefabFieldKey>>> others;
  for (uint64_t r : x.instance_roots())
    if (r != R && prefab_abs(x.path_of(r)) == abs) {
      const auto ov = overrides(r);
      others.push_back({r, std::set<PrefabFieldKey>(ov.begin(), ov.end())});
    }
  prefab_cache_[abs] = std::move(parsed);
  const PrefabTree& NT = prefab_cache_[abs];
  PrefabCtx::Scope scope(*this, "Apply Prefab");
  x.adopt(R, pid_of, "", false);
  reconcile_prefab(R, NT, {});
  for (auto& [r, keep] : others) reconcile_prefab(r, NT, keep);
  return true;
}

size_t Document::reload_prefabs(std::string* report) {
  PrefabCtx x(*this);
  size_t updated = 0, changed = 0;
  std::string problems;
  std::vector<std::string> keys;
  for (auto& [abs, t] : prefab_cache_) keys.push_back(abs);
  PrefabCtx::Scope scope(*this, "Reload Prefabs");
  for (const std::string& abs : keys) {
    std::ifstream in(abs, std::ios::binary);
    if (!in) { problems += (problems.empty() ? "" : "; ") + std::string("cannot open ") + abs; continue; }
    std::stringstream ss;
    ss << in.rdbuf();
    if (ss.str() == prefab_cache_[abs].text) continue;
    PrefabTree nt;
    std::string err;
    if (!x.parse(ss.str(), nt, &err)) { problems += (problems.empty() ? "" : "; ") + abs + ": " + err; continue; }
    std::vector<std::pair<uint64_t, std::set<PrefabFieldKey>>> inst;
    for (uint64_t r : x.instance_roots())
      if (prefab_abs(x.path_of(r)) == abs) {
        const auto ov = overrides(r);
        inst.push_back({r, std::set<PrefabFieldKey>(ov.begin(), ov.end())});
      }
    prefab_cache_[abs] = std::move(nt);
    const PrefabTree& NT = prefab_cache_[abs];
    for (auto& [r, keep] : inst) { reconcile_prefab(r, NT, keep); ++updated; }
    ++changed;
  }
  if (report) {
    *report = std::to_string(changed) + " prefab file(s) changed, " + std::to_string(updated) + " instance(s) updated";
    if (!problems.empty()) *report += "; " + problems;
  }
  return updated;
}

bool Document::revert_instance(uint64_t R) {
  PrefabCtx x(*this);
  if (!x.inst(R)) return false;
  const PrefabTree* T = x.tree_of(R);
  if (!T) return false;
  PrefabCtx::Scope scope(*this, "Revert Prefab Instance");
  const Hierarchy h = hierarchy();
  std::vector<uint64_t> order;
  collect_subtree(R, h, order);
  // forget structural changes first, so the reconcile restores removed components and drops added ones
  Transaction clear;
  clear.label = "Revert";
  for (uint64_t u : order) {
    PrefabLink* l = x.link(u);
    if (!l || x.root_of(u) != R) continue;
    const uint32_t zero[4] = {0, 0, 0, 0};
    if (std::memcmp(l->removed, zero, 16) == 0 && std::memcmp(l->added, zero, 16) == 0) continue;
    Op op;
    op.kind = Op::Kind::Set;
    op.uid = u;
    op.comp = prefab_link_comp;
    op.before = portable_bytes(find(u), prefab_link_comp);
    op.after = x.link_blob(R, l->pid);
    clear.ops.push_back(std::move(op));
  }
  if (!clear.ops.empty()) exec(std::move(clear));
  reconcile_prefab(R, *T, {});
  // children the instance added
  const Hierarchy h2 = hierarchy();
  std::vector<uint64_t> order2, added, nested;
  collect_subtree(R, h2, order2);
  for (uint64_t u : order2) {
    if (u == R) continue;
    if (!x.link(u) && x.link(parent_of(u))) added.push_back(u);
    if (x.inst(u)) nested.push_back(u);
  }
  if (!added.empty()) destroy(added);
  for (uint64_t n : nested)
    if (exists(n) && x.root_of(n) == R) revert_instance(n);
  return true;
}

bool Document::revert_field(uint64_t uid, ComponentId comp, const std::string& field) {
  PrefabCtx x(*this);
  const uint64_t R = x.root_of(uid);
  PrefabLink* l = x.link(uid);
  const PrefabTree* T = R ? x.tree_of(R) : nullptr;
  const PrefabEntity* pe = T ? x.ent(*T, l->pid) : nullptr;
  const ComponentBlob* b = pe ? x.blob(*pe, comp) : nullptr;
  Entity e = find(uid);
  if (!b || !world.has_raw(e, comp) || comp == prefab_instance_comp) return false;
  if (pe->pid == T->ents[0].pid && (comp == core.transform || comp == core.name)) return false;
  const auto pm = x.pid_map(R, *T);
  const std::vector<std::byte> want = x.mapped(comp, b->bytes, pm);
  std::vector<std::byte> cur = portable_bytes(e, comp), next = cur;
  bool any = false;
  for (const FieldDesc& f : *schema.fields(comp))
    if (field.empty() || f.name == field) { std::memcpy(next.data() + f.offset, want.data() + f.offset, field_bytes(f)); any = true; }
  if (!any || next == cur) return false;
  Op op;
  op.kind = Op::Kind::Set;
  op.uid = uid;
  op.comp = comp;
  op.before = std::move(cur);
  op.after = std::move(next);
  Transaction tx;
  tx.label = "Revert " + schema.name_of(comp);
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
  return true;
}

bool Document::revert_component(uint64_t uid, ComponentId comp) {
  PrefabCtx x(*this);
  const uint64_t R = x.root_of(uid);
  PrefabLink* l = x.link(uid);
  const PrefabTree* T = R ? x.tree_of(R) : nullptr;
  const PrefabEntity* pe = T ? x.ent(*T, l->pid) : nullptr;
  if (!pe) return false;
  Entity e = find(uid);
  const ComponentBlob* b = x.blob(*pe, comp);
  PrefabCtx::Scope scope(*this, "Revert " + schema.name_of(comp));
  if (!b) {  // added by the instance
    if (!x.structural(comp) || !world.has_raw(e, comp)) return false;
    Op op;
    op.kind = Op::Kind::Remove;
    op.uid = uid;
    op.comp = comp;
    op.before = portable_bytes(e, comp);
    Transaction tx;
    tx.label = "Revert " + schema.name_of(comp);
    tx.ops.push_back(std::move(op));
    exec(std::move(tx));
    sync_link_hashes(uid);
    return true;
  }
  if (!world.has_raw(e, comp)) {  // removed by the instance
    Op op;
    op.kind = Op::Kind::Add;
    op.uid = uid;
    op.comp = comp;
    op.after = x.mapped(comp, b->bytes, x.pid_map(R, *T));
    Transaction tx;
    tx.label = "Revert " + schema.name_of(comp);
    tx.ops.push_back(std::move(op));
    exec(std::move(tx));
    sync_link_hashes(uid);
    return true;
  }
  return revert_field(uid, comp, "");
}

bool Document::unpack(uint64_t R) {
  PrefabCtx x(*this);
  if (!x.inst(R)) return false;
  Transaction tx;
  tx.label = "Unpack Prefab";
  world.for_each_entity([&](Entity e) {
    PrefabLink* l = x.link(e);
    if (!l || uid_of(l->root) != R) return;
    Op op;
    op.kind = Op::Kind::Remove;
    op.uid = uid_of(e);
    op.comp = prefab_link_comp;
    op.before = portable_bytes(e, prefab_link_comp);
    tx.ops.push_back(std::move(op));
  });
  Op op;
  op.kind = Op::Kind::Remove;
  op.uid = R;
  op.comp = prefab_instance_comp;
  op.before = portable_bytes(find(R), prefab_instance_comp);
  tx.ops.push_back(std::move(op));
  exec(std::move(tx));
  return true;
}

// ---- project persistence ------------------------------------------------------------------------------------------------------------
json::Value Document::prefab_overrides_json() const {
  json::Value arr = json::Value::array();
  PrefabCtx x(const_cast<Document&>(*this));
  for (uint64_t r : x.instance_roots())
    for (const PrefabFieldKey& k : overrides(r)) {
      json::Value o = json::Value::object();
      o.set("root", double(r));
      o.set("pid", double(k.pid));
      o.set("comp", k.comp);
      o.set("field", k.field);
      arr.push(std::move(o));
    }
  return arr;
}

// After a project load: instances take the prefab's current values for everything they do not override (the file may have changed).
void Document::resolve_loaded_prefabs() {
  PrefabCtx x(*this);
  size_t missing = 0;
  for (uint64_t r : x.instance_roots()) {
    std::string err;
    const PrefabTree* T = prefab_tree(x.path_of(r), &err);
    if (!T) { ++missing; continue; }
    std::set<PrefabFieldKey> keep;
    if (auto it = loaded_overrides_.find(r); it != loaded_overrides_.end()) keep.insert(it->second.begin(), it->second.end());
    reconcile_prefab(r, *T, keep);
  }
  if (missing) warnings_.push_back(std::to_string(missing) + " prefab instance(s) could not load their prefab file; they keep their saved state");
  loaded_overrides_.clear();
}

}  // namespace ignis::editor
