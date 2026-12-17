// FBX and OBJ/MTL to gltf::Asset through ufbx; see fbx_obj.h.
#include "asset/fbx_obj.h"
#include "asset/image_formats.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <unordered_map>

#include <ufbx.h>

namespace ignis {

namespace fs = std::filesystem;

namespace {

std::string lower_ext(const std::string& path) {
  std::string e = fs::path(path).extension().string();
  for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
  return e;
}

std::string str(const ufbx_string& s) { return std::string(s.data, s.length); }

struct SceneDeleter {
  void operator()(ufbx_scene* s) const { ufbx_free_scene(s); }
};
struct BakeDeleter {
  void operator()(ufbx_baked_anim* b) const { ufbx_free_baked_anim(b); }
};

ufbx_load_opts load_options(const std::string& base_dir) {
  ufbx_load_opts o{};
  o.load_external_files = true;              // the OBJ's .mtl
  o.ignore_missing_external_files = true;
  o.generate_missing_normals = true;
  o.target_axes = ufbx_axes_right_handed_y_up;
  o.target_unit_meters = 1.0f;
  o.target_camera_axes = ufbx_axes_right_handed_y_up;   // glTF cameras and lights look down -Z with +Y up
  o.target_light_axes = ufbx_axes_right_handed_y_up;
  o.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;   // units baked into vertices, so nodes keep unit scale
  o.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_HELPER_NODES;
  o.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_COMPENSATE;
  o.pivot_handling = UFBX_PIVOT_HANDLING_ADJUST_TO_PIVOT;
  o.obj_search_mtl_by_filename = true;
  o.clean_skin_weights = true;
  if (!base_dir.empty()) {
    o.filename.data = base_dir.c_str();
    o.filename.length = base_dir.size();
  }
  return o;
}

std::string error_text(const ufbx_error& e) {
  char buf[1024];
  ufbx_format_error(buf, sizeof buf, &e);
  std::string s = buf;
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
  return s;
}

void matrix_to_cols(const ufbx_matrix& m, float out[16]) {
  for (int c = 0; c < 4; ++c) {
    out[c * 4 + 0] = float(m.cols[c].x);
    out[c * 4 + 1] = float(m.cols[c].y);
    out[c * 4 + 2] = float(m.cols[c].z);
    out[c * 4 + 3] = c == 3 ? 1.f : 0.f;
  }
}

void trs_to_local(const float t[3], const float q[4], const float s[3], float out[16]) {
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  const float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w),     2 * (x * z - y * w),
                      2 * (x * y - z * w),     1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                      2 * (x * z + y * w),     2 * (y * z - x * w),     1 - 2 * (x * x + y * y)};
  for (int c = 0; c < 3; ++c)
    for (int k = 0; k < 3; ++k) out[c * 4 + k] = r[c * 3 + k] * s[c];
  out[3] = out[7] = out[11] = 0.f;
  out[12] = t[0];
  out[13] = t[1];
  out[14] = t[2];
  out[15] = 1.f;
}

bool read_file(const fs::path& p, std::vector<uint8_t>* out) {
  std::error_code ec;
  if (!fs::is_regular_file(p, ec)) return false;
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out->empty();
}

std::string mime_of(const std::vector<uint8_t>& d) {
  return image_mime(sniff_image(d.data(), d.size()));   // "" for TGA: decode_image() still tries
}

class Converter {
 public:
  Converter(const ufbx_scene* s, std::string base_dir, std::string file) : sc_(s), base_dir_(std::move(base_dir)), file_(std::move(file)) {}

  gltf::Asset run() {
    nodes();
    for (size_t i = 0; i < sc_->meshes.count; ++i) mesh(sc_->meshes.data[i]);
    attach();
    animations();
    gltf::Scene scene;
    scene.name = file_;
    for (size_t i = 0; i < a_.nodes.size(); ++i)
      if (a_.nodes[i].parent < 0) scene.roots.push_back(int(i));
    a_.scenes.push_back(std::move(scene));
    a_.default_scene = 0;
    return std::move(a_);
  }

 private:
  const ufbx_scene* sc_;
  std::string base_dir_, file_;
  gltf::Asset a_;
  std::unordered_map<uint32_t, int> node_of_;       // ufbx node typed_id -> node index
  std::unordered_map<uint32_t, int> mesh_of_;       // ufbx mesh typed_id -> mesh index
  std::unordered_map<uint32_t, int> skin_of_;       // ufbx mesh typed_id -> skin index
  std::unordered_map<uint32_t, int> material_of_;   // ufbx material typed_id -> material index
  std::unordered_map<uint32_t, int> texture_of_;    // ufbx texture typed_id -> texture index (-1: could not be loaded)
  bool warned_morph_anim_ = false;

  void warn(const std::string& w) {
    if (std::find(a_.warnings.begin(), a_.warnings.end(), w) == a_.warnings.end()) a_.warnings.push_back(w);
  }

  // ---- hierarchy ----
  void nodes() {
    for (size_t i = 0; i < sc_->nodes.count; ++i) {
      const ufbx_node* n = sc_->nodes.data[i];
      if (n->is_root) continue;   // its children are the roots (space conversion is on them)
      gltf::Node g;
      g.name = str(n->name);
      const ufbx_transform& t = n->local_transform;
      g.translation[0] = float(t.translation.x);
      g.translation[1] = float(t.translation.y);
      g.translation[2] = float(t.translation.z);
      g.rotation[0] = float(t.rotation.x);
      g.rotation[1] = float(t.rotation.y);
      g.rotation[2] = float(t.rotation.z);
      g.rotation[3] = float(t.rotation.w);
      g.scale[0] = float(t.scale.x);
      g.scale[1] = float(t.scale.y);
      g.scale[2] = float(t.scale.z);
      trs_to_local(g.translation, g.rotation, g.scale, g.local);
      node_of_[n->typed_id] = int(a_.nodes.size());
      a_.nodes.push_back(std::move(g));
    }
    for (size_t i = 0; i < sc_->nodes.count; ++i) {
      const ufbx_node* n = sc_->nodes.data[i];
      if (n->is_root || !n->parent || n->parent->is_root) continue;
      const int me = node_of_[n->typed_id], parent = node_of_[n->parent->typed_id];
      a_.nodes[size_t(me)].parent = parent;
      a_.nodes[size_t(parent)].children.push_back(me);
    }
  }

  // meshes, cameras and lights on the nodes
  void attach() {
    for (size_t i = 0; i < sc_->nodes.count; ++i) {
      const ufbx_node* n = sc_->nodes.data[i];
      if (n->is_root) continue;
      gltf::Node& g = a_.nodes[size_t(node_of_[n->typed_id])];
      if (n->mesh) {
        if (auto it = mesh_of_.find(n->mesh->typed_id); it != mesh_of_.end()) {
          g.mesh = it->second;
          if (auto s = skin_of_.find(n->mesh->typed_id); s != skin_of_.end()) g.skin = s->second;
        }
      }
      if (n->camera) {
        const ufbx_camera* c = n->camera;
        gltf::Camera cam;
        cam.name = str(c->name);
        cam.perspective = c->projection_mode != UFBX_PROJECTION_MODE_ORTHOGRAPHIC;
        cam.yfov = float(c->field_of_view_deg.y * 3.14159265358979 / 180.0);
        if (!(cam.yfov > 0.f) && c->field_of_view_deg.x > 0 && c->aspect_ratio > 0)   // only a horizontal field of view
          cam.yfov = float(2.0 * std::atan(std::tan(c->field_of_view_deg.x * 3.14159265358979 / 360.0) / c->aspect_ratio));
        if (!(cam.yfov > 0.01f && cam.yfov < 3.1f)) cam.yfov = 0.8f;
        cam.aspect = float(c->aspect_ratio);
        cam.znear = std::max(float(c->near_plane), 1e-4f);
        cam.zfar = c->far_plane > c->near_plane ? float(c->far_plane) : 0.f;
        cam.xmag = std::max(float(c->orthographic_size.x) * 0.5f, 1e-4f);
        cam.ymag = std::max(float(c->orthographic_size.y) * 0.5f, 1e-4f);
        g.camera = int(a_.cameras.size());
        a_.cameras.push_back(cam);
      }
      if (n->light) {
        const ufbx_light* l = n->light;
        gltf::Light li;
        li.name = str(l->name);
        switch (l->type) {
          case UFBX_LIGHT_DIRECTIONAL: li.type = 0; break;
          case UFBX_LIGHT_SPOT: li.type = 2; break;
          case UFBX_LIGHT_POINT: li.type = 1; break;
          default: li.type = 1; warn("light " + li.name + ": area and volume lights come in as point lights"); break;
        }
        li.color[0] = float(l->color.x);
        li.color[1] = float(l->color.y);
        li.color[2] = float(l->color.z);
        li.intensity = float(l->intensity);   // ufbx gives FBX "Intensity" / 100 (100 = 1)
        // FBX angles are the whole cone in degrees; glTF wants half angles in radians
        li.outer_cone = std::clamp(float(l->outer_angle) * 0.5f * 0.0174532925f, 0.01f, 1.5707f);
        li.inner_cone = std::clamp(float(l->inner_angle) * 0.5f * 0.0174532925f, 0.f, li.outer_cone);
        g.light = int(a_.lights.size());
        a_.lights.push_back(li);
      }
    }
  }

  // ---- textures and materials ----
  int texture(const ufbx_texture* t) {
    if (!t) return -1;
    if (t->type != UFBX_TEXTURE_FILE && t->file_textures.count > 0) {
      warn("texture " + str(t->name) + ": only the first file of a layered or procedural texture is used");
      t = t->file_textures.data[0];
    }
    if (auto it = texture_of_.find(t->typed_id); it != texture_of_.end()) return it->second;
    gltf::Image img;
    img.name = str(t->name);
    bool ok = false;
    if (t->content.size > 0) {
      const uint8_t* p = static_cast<const uint8_t*>(t->content.data);
      img.data.assign(p, p + t->content.size);
      ok = true;
    } else {
      // the path as written, then relative to the model, then just its file name next to the model
      const std::string names[3] = {str(t->absolute_filename), str(t->relative_filename), str(t->filename)};
      for (const std::string& nm : names) {
        if (nm.empty()) continue;
        fs::path p(nm);
        if (ok = read_file(p, &img.data); ok) { a_.files_read.push_back(p.string()); break; }
        if (!base_dir_.empty()) {
          if (ok = read_file(fs::path(base_dir_) / p, &img.data); ok) { a_.files_read.push_back((fs::path(base_dir_) / p).string()); break; }
          if (ok = read_file(fs::path(base_dir_) / p.filename(), &img.data); ok) { a_.files_read.push_back((fs::path(base_dir_) / p.filename()).string()); break; }
        }
      }
    }
    if (!ok) {
      warn("texture " + (str(t->relative_filename).empty() ? str(t->filename) : str(t->relative_filename)) + " not found");
      texture_of_[t->typed_id] = -1;
      return -1;
    }
    img.mime = mime_of(img.data);
    gltf::Sampler smp;
    smp.wrap_s = t->wrap_u == UFBX_WRAP_CLAMP ? 33071 : 10497;
    smp.wrap_t = t->wrap_v == UFBX_WRAP_CLAMP ? 33071 : 10497;
    gltf::Texture tex;
    tex.image = int(a_.images.size());
    tex.sampler = int(a_.samplers.size());
    a_.images.push_back(std::move(img));
    a_.samplers.push_back(smp);
    const int idx = int(a_.textures.size());
    a_.textures.push_back(tex);
    texture_of_[t->typed_id] = idx;
    if (t->has_uv_transform) warn("texture " + str(t->name) + ": its UV transform is not applied");
    return idx;
  }

  int material(const ufbx_material* m) {
    if (!m) return -1;
    if (auto it = material_of_.find(m->typed_id); it != material_of_.end()) return it->second;
    gltf::Material g;
    g.name = str(m->name);
    const ufbx_material_pbr_maps& p = m->pbr;
    const float factor = p.base_factor.has_value ? float(p.base_factor.value_real) : 1.f;
    if (p.base_color.has_value)
      for (int i = 0; i < 3; ++i) g.base_color[i] = float(p.base_color.value_vec4.v[i]) * factor;
    if (const ufbx_texture* t = p.base_color.texture; t && p.base_color.texture_enabled) {
      g.base_color_tex.texture = texture(t);
      if (g.base_color_tex.valid())   // exporters keep a grey "diffuse colour" next to the texture; the texture is the colour
        for (int i = 0; i < 3; ++i) g.base_color[i] = factor;
    }
    g.roughness = p.roughness.has_value ? std::clamp(float(p.roughness.value_real), 0.f, 1.f) : 0.5f;
    g.metallic = p.metalness.has_value ? std::clamp(float(p.metalness.value_real), 0.f, 1.f) : 0.f;
    if (p.roughness.texture || p.metalness.texture) warn("material " + g.name + ": separate roughness / metalness maps are not used (only their values)");
    const float ef = p.emission_factor.has_value ? float(p.emission_factor.value_real) : 1.f;
    if (p.emission_color.has_value)
      for (int i = 0; i < 3; ++i) g.emissive[i] = std::max(0.f, float(p.emission_color.value_vec3.v[i]) * ef);
    if (p.emission_color.texture) {
      g.emissive_tex.texture = texture(p.emission_color.texture);
      if (g.emissive_tex.valid() && g.emissive[0] + g.emissive[1] + g.emissive[2] <= 0.f) g.emissive[0] = g.emissive[1] = g.emissive[2] = ef;
    }
    if (p.normal_map.texture) g.normal_tex.texture = texture(p.normal_map.texture);
    if (p.ambient_occlusion.texture) g.occlusion_tex.texture = texture(p.ambient_occlusion.texture);
    float opacity = p.opacity.has_value ? std::clamp(float(p.opacity.value_real), 0.f, 1.f) : 1.f;
    g.base_color[3] = opacity;
    if (opacity < 0.999f) g.alpha_mode = gltf::AlphaMode::Blend;
    if (p.opacity.texture) {
      if (p.opacity.texture == p.base_color.texture) g.alpha_mode = gltf::AlphaMode::Blend;   // alpha in the colour map
      else warn("material " + g.name + ": a separate opacity map is not used");
    }
    if (m->features.unlit.enabled) g.unlit = true;
    if (m->features.double_sided.enabled) g.double_sided = true;
    const int idx = int(a_.materials.size());
    a_.materials.push_back(std::move(g));
    material_of_[m->typed_id] = idx;
    return idx;
  }

  // ---- meshes ----
  struct Corner {   // one triangle corner; zero-initialised so ufbx_generate_indices' memcmp sees no padding garbage
    float pos[3], nrm[3], uv0[2], uv1[2], col[4], w[4];
    uint16_t j[4];
  };

  void mesh(const ufbx_mesh* m) {
    if (m->num_triangles == 0) {
      if (m->num_line_faces || m->num_point_faces) warn("mesh " + str(m->name) + ": line and point geometry is not imported");
      return;
    }
    // skin: the four strongest influences of each control point
    const ufbx_skin_deformer* skin = m->skin_deformers.count ? m->skin_deformers.data[0] : nullptr;
    if (m->skin_deformers.count > 1) warn("mesh " + str(m->name) + ": only its first skin is used");
    std::vector<std::array<std::pair<float, uint16_t>, 4>> influence;
    if (skin) {
      if (skin->clusters.count > 65535) { warn("mesh " + str(m->name) + ": too many bones, imported without its skin"); skin = nullptr; }
    }
    if (skin) {
      influence.resize(m->num_vertices);
      for (size_t v = 0; v < m->num_vertices && v < skin->vertices.count; ++v) {
        const ufbx_skin_vertex& sv = skin->vertices.data[v];
        std::array<std::pair<float, uint16_t>, 4> best{};
        for (uint32_t k = 0; k < sv.num_weights; ++k) {
          const ufbx_skin_weight& sw = skin->weights.data[sv.weight_begin + k];
          std::pair<float, uint16_t> cand{float(sw.weight), uint16_t(sw.cluster_index)};
          for (auto& b : best)
            if (cand.first > b.first) std::swap(cand, b);
        }
        float sum = 0.f;
        for (auto& b : best) sum += b.first;
        if (sum > 0.f) for (auto& b : best) b.first /= sum;
        else best[0] = {1.f, 0};
        influence[v] = best;
      }
    }
    // blend shapes: every channel's target shape is a morph target
    std::vector<const ufbx_blend_shape*> shapes;
    std::vector<float> shape_weights;
    for (size_t d = 0; d < m->blend_deformers.count; ++d) {
      const ufbx_blend_deformer* bd = m->blend_deformers.data[d];
      for (size_t c = 0; c < bd->channels.count; ++c) {
        const ufbx_blend_channel* ch = bd->channels.data[c];
        const ufbx_blend_shape* s = ch->target_shape ? ch->target_shape : (ch->keyframes.count ? ch->keyframes.data[ch->keyframes.count - 1].shape : nullptr);
        if (!s) continue;
        if (ch->keyframes.count > 1) warn("mesh " + str(m->name) + ": in-between blend shapes use their last shape only");
        shapes.push_back(s);
        shape_weights.push_back(float(ch->weight));
      }
    }
    const bool has_uv0 = m->uv_sets.count > 0 && m->uv_sets.data[0].vertex_uv.exists;
    const bool has_uv1 = m->uv_sets.count > 1 && m->uv_sets.data[1].vertex_uv.exists;
    if (m->uv_sets.count > 2) warn("mesh " + str(m->name) + ": UV sets after the second are not imported");
    const bool has_col = m->vertex_color.exists;

    gltf::Mesh gm;
    gm.name = str(m->name);
    gm.weights = shape_weights;
    std::vector<uint32_t> tri(m->max_face_triangles * 3);
    const size_t parts = std::max<size_t>(m->material_parts.count, 1);
    for (size_t pi = 0; pi < parts; ++pi) {
      std::vector<uint32_t> faces;
      uint32_t mat_slot = 0;
      if (m->material_parts.count) {
        const ufbx_mesh_part& part = m->material_parts.data[pi];
        if (part.num_triangles == 0) continue;
        faces.assign(part.face_indices.data, part.face_indices.data + part.face_indices.count);
        mat_slot = part.index;
      } else {
        faces.resize(m->num_faces);
        for (size_t f = 0; f < m->num_faces; ++f) faces[f] = uint32_t(f);
      }
      std::vector<Corner> corners;
      std::vector<std::vector<float>> deltas(shapes.size());
      for (uint32_t f : faces) {
        const ufbx_face face = m->faces.data[f];
        if (m->face_hole.count && m->face_hole.data[f]) continue;
        const uint32_t n = ufbx_triangulate_face(tri.data(), tri.size(), m, face);
        for (uint32_t k = 0; k < n * 3; ++k) {
          const uint32_t ix = tri[k];
          Corner c{};
          const ufbx_vec3 p = ufbx_get_vertex_vec3(&m->vertex_position, ix);
          c.pos[0] = float(p.x); c.pos[1] = float(p.y); c.pos[2] = float(p.z);
          if (m->vertex_normal.exists) {
            ufbx_vec3 nn = ufbx_get_vertex_vec3(&m->vertex_normal, ix);
            const double l = std::sqrt(nn.x * nn.x + nn.y * nn.y + nn.z * nn.z);
            if (l > 0) { nn.x /= l; nn.y /= l; nn.z /= l; } else { nn.x = 0; nn.y = 1; nn.z = 0; }
            c.nrm[0] = float(nn.x); c.nrm[1] = float(nn.y); c.nrm[2] = float(nn.z);
          }
          if (has_uv0) {   // FBX / OBJ: v up from the bottom; glTF: down from the top
            const ufbx_vec2 uv = ufbx_get_vertex_vec2(&m->uv_sets.data[0].vertex_uv, ix);
            c.uv0[0] = float(uv.x); c.uv0[1] = 1.f - float(uv.y);
          }
          if (has_uv1) {
            const ufbx_vec2 uv = ufbx_get_vertex_vec2(&m->uv_sets.data[1].vertex_uv, ix);
            c.uv1[0] = float(uv.x); c.uv1[1] = 1.f - float(uv.y);
          }
          if (has_col) {
            const ufbx_vec4 cc = ufbx_get_vertex_vec4(&m->vertex_color, ix);
            c.col[0] = float(cc.x); c.col[1] = float(cc.y); c.col[2] = float(cc.z); c.col[3] = float(cc.w);
          }
          const uint32_t cp = m->vertex_indices.data[ix];   // the control point (skin and blend shapes are per control point)
          if (skin && cp < influence.size())
            for (int b = 0; b < 4; ++b) { c.w[b] = influence[cp][size_t(b)].first; c.j[b] = influence[cp][size_t(b)].second; }
          corners.push_back(c);
          for (size_t s = 0; s < shapes.size(); ++s) {
            const ufbx_vec3 d = ufbx_get_blend_shape_vertex_offset(shapes[s], cp);
            deltas[s].insert(deltas[s].end(), {float(d.x), float(d.y), float(d.z)});
          }
        }
      }
      if (corners.empty()) continue;
      // weld identical corners
      std::vector<ufbx_vertex_stream> streams;
      streams.push_back({corners.data(), corners.size(), sizeof(Corner)});
      for (auto& d : deltas) streams.push_back({d.data(), d.size() / 3, sizeof(float) * 3});
      std::vector<uint32_t> indices(corners.size());
      ufbx_error err{};
      const size_t nv = ufbx_generate_indices(streams.data(), streams.size(), indices.data(), indices.size(), nullptr, &err);
      if (err.type != UFBX_ERROR_NONE) throw gltf::GltfError(file_ + ": " + error_text(err));
      gltf::Primitive prim;
      prim.indices = std::move(indices);
      prim.positions.resize(nv * 3);
      prim.normals.resize(nv * 3);
      if (has_uv0) prim.uv0.resize(nv * 2);
      if (has_uv1) prim.uv1.resize(nv * 2);
      if (has_col) prim.colors.resize(nv * 4);
      if (skin) { prim.joints.resize(nv * 4); prim.weights.resize(nv * 4); }
      for (size_t v = 0; v < nv; ++v) {
        const Corner& c = corners[v];
        std::copy(c.pos, c.pos + 3, &prim.positions[v * 3]);
        std::copy(c.nrm, c.nrm + 3, &prim.normals[v * 3]);
        if (has_uv0) std::copy(c.uv0, c.uv0 + 2, &prim.uv0[v * 2]);
        if (has_uv1) std::copy(c.uv1, c.uv1 + 2, &prim.uv1[v * 2]);
        if (has_col) std::copy(c.col, c.col + 4, &prim.colors[v * 4]);
        if (skin) { std::copy(c.j, c.j + 4, &prim.joints[v * 4]); std::copy(c.w, c.w + 4, &prim.weights[v * 4]); }
      }
      for (auto& d : deltas) {
        d.resize(nv * 3);
        gltf::MorphTarget t;
        t.positions = std::move(d);
        prim.targets.push_back(std::move(t));
      }
      prim.normals_generated = m->generated_normals;
      prim.material = mat_slot < m->materials.count ? material(m->materials.data[mat_slot]) : -1;
      gm.primitives.push_back(std::move(prim));
    }
    if (gm.primitives.empty()) return;
    mesh_of_[m->typed_id] = int(a_.meshes.size());
    a_.meshes.push_back(std::move(gm));
    if (skin) {
      gltf::Skin s;
      s.name = str(skin->name);
      for (size_t c = 0; c < skin->clusters.count; ++c) {
        const ufbx_skin_cluster* cl = skin->clusters.data[c];
        int joint = 0;
        if (cl->bone_node && !cl->bone_node->is_root) {
          if (auto it = node_of_.find(cl->bone_node->typed_id); it != node_of_.end()) joint = it->second;
        } else {
          warn("skin " + s.name + ": a cluster has no bone");
        }
        s.joints.push_back(joint);
        float ibm[16];
        matrix_to_cols(cl->geometry_to_bone, ibm);
        s.inverse_bind.insert(s.inverse_bind.end(), ibm, ibm + 16);
      }
      skin_of_[m->typed_id] = int(a_.skins.size());
      a_.skins.push_back(std::move(s));
    }
  }

  // ---- animation: every stack, baked to linear keys ----
  void animations() {
    for (size_t i = 0; i < sc_->anim_stacks.count; ++i) {
      const ufbx_anim_stack* st = sc_->anim_stacks.data[i];
      ufbx_bake_opts bo{};
      ufbx_error err{};
      std::unique_ptr<ufbx_baked_anim, BakeDeleter> bake(ufbx_bake_anim(sc_, st->anim, &bo, &err));
      if (!bake) {
        warn("animation " + str(st->name) + ": " + error_text(err));
        continue;
      }
      gltf::Animation an;
      an.name = str(st->name);
      for (size_t k = 0; k < bake->nodes.count; ++k) {
        const ufbx_baked_node& bn = bake->nodes.data[k];
        auto it = node_of_.find(bn.typed_id);
        if (it == node_of_.end()) continue;
        auto vec3 = [&](const ufbx_baked_vec3_list& keys, gltf::AnimPath path) {
          if (keys.count == 0) return;
          gltf::AnimSampler s;
          s.comps = 3;
          for (size_t q = 0; q < keys.count; ++q) {
            s.times.push_back(float(keys.data[q].time));
            s.values.insert(s.values.end(), {float(keys.data[q].value.x), float(keys.data[q].value.y), float(keys.data[q].value.z)});
          }
          add(an, std::move(s), it->second, path);
        };
        vec3(bn.translation_keys, gltf::AnimPath::Translation);
        vec3(bn.scale_keys, gltf::AnimPath::Scale);
        if (bn.rotation_keys.count) {
          gltf::AnimSampler s;
          s.comps = 4;
          for (size_t q = 0; q < bn.rotation_keys.count; ++q) {
            const ufbx_quat& r = bn.rotation_keys.data[q].value;
            s.times.push_back(float(bn.rotation_keys.data[q].time));
            s.values.insert(s.values.end(), {float(r.x), float(r.y), float(r.z), float(r.w)});
          }
          add(an, std::move(s), it->second, gltf::AnimPath::Rotation);
        }
      }
      for (size_t k = 0; k < bake->elements.count && !warned_morph_anim_; ++k) {
        const uint32_t id = bake->elements.data[k].element_id;
        if (id < sc_->elements.count && sc_->elements.data[id]->type == UFBX_ELEMENT_BLEND_CHANNEL) {
          warn("blend shape animation is not imported (the shapes are, with their default weights)");
          warned_morph_anim_ = true;
        }
      }
      if (!an.channels.empty()) a_.animations.push_back(std::move(an));
    }
  }

  static void add(gltf::Animation& an, gltf::AnimSampler s, int node, gltf::AnimPath path) {
    // strictly increasing times (bakes can repeat a time at a step)
    std::vector<float> t;
    std::vector<float> v;
    for (size_t q = 0; q < s.times.size(); ++q) {
      if (!t.empty() && !(s.times[q] > t.back())) {
        std::copy(s.values.begin() + long(q * size_t(s.comps)), s.values.begin() + long((q + 1) * size_t(s.comps)), v.end() - s.comps);
        continue;
      }
      t.push_back(s.times[q]);
      v.insert(v.end(), s.values.begin() + long(q * size_t(s.comps)), s.values.begin() + long((q + 1) * size_t(s.comps)));
    }
    s.times = std::move(t);
    s.values = std::move(v);
    an.duration = std::max(an.duration, s.times.empty() ? 0.f : s.times.back());
    gltf::AnimChannel ch;
    ch.node = node;
    ch.path = path;
    ch.sampler = int(an.samplers.size());
    an.samplers.push_back(std::move(s));
    an.channels.push_back(ch);
  }
};

gltf::Asset convert(ufbx_scene* raw, const ufbx_error& err, const std::string& name, const std::string& base_dir) {
  std::unique_ptr<ufbx_scene, SceneDeleter> scene(raw);
  if (!scene) throw gltf::GltfError(name + ": " + error_text(err));
  Converter c(scene.get(), base_dir, fs::path(name).filename().string());
  gltf::Asset a = c.run();
  for (size_t i = 0; i < scene->metadata.warnings.count; ++i) a.warnings.push_back(str(scene->metadata.warnings.data[i].description));
  return a;
}

}  // namespace

bool is_ufbx_model(const std::string& path) {
  const std::string e = lower_ext(path);
  return e == ".fbx" || e == ".obj";
}

bool is_model_file(const std::string& path) {
  const std::string e = lower_ext(path);
  return e == ".gltf" || e == ".glb" || e == ".fbx" || e == ".obj";
}

gltf::Asset load_fbx_obj_file(const std::string& path) {
  const std::string dir = fs::path(path).parent_path().string();
  ufbx_load_opts o = load_options("");
  ufbx_error err{};
  ufbx_scene* s = ufbx_load_file_len(path.c_str(), path.size(), &o, &err);
  gltf::Asset a = convert(s, err, path, dir);
  a.files_read.insert(a.files_read.begin(), path);
  if (lower_ext(path) == ".obj") {  // the material libraries ufbx read (mtllib lines, else <name>.mtl next to the file)
    std::vector<std::string> libs;
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);) {
      size_t i = line.find_first_not_of(" \t");
      if (i == std::string::npos || line.compare(i, 7, "mtllib ") != 0) continue;
      std::string name = line.substr(i + 7);
      while (!name.empty() && (name.back() == '\r' || name.back() == ' ' || name.back() == '\t')) name.pop_back();
      name.erase(0, std::min(name.size(), name.find_first_not_of(" \t")));
      if (!name.empty()) libs.push_back((fs::path(dir) / name).string());
    }
    libs.push_back((fs::path(path).parent_path() / fs::path(path).stem()).string() + ".mtl");
    for (const std::string& l : libs) {
      std::error_code ec;
      if (fs::is_regular_file(l, ec) && std::find(a.files_read.begin(), a.files_read.end(), l) == a.files_read.end()) a.files_read.push_back(l);
    }
  }
  return a;
}

gltf::Asset load_fbx_obj_memory(const void* data, size_t size, const std::string& name, const std::string& base_dir) {
  // ufbx resolves the OBJ's .mtl and textures against `filename`; pick the format by the name's extension
  const std::string fake = base_dir.empty() ? fs::path(name).filename().string() : (fs::path(base_dir) / fs::path(name).filename()).string();
  ufbx_load_opts o = load_options(fake);
  if (base_dir.empty()) o.load_external_files = false;
  ufbx_error err{};
  ufbx_scene* s = ufbx_load_memory(data, size, &o, &err);
  return convert(s, err, name, base_dir);
}

}  // namespace ignis
