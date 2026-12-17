# Importing

Models (glTF `.gltf` / `.glb`, FBX `.fbx` and Wavefront `.obj` with its `.mtl`) come into a project through the editor: **File > Import
Model**, a double-click or a drag from the Assets panel, or a file dragged onto the editor window from the desktop. This page covers the
**FBX and OBJ** support, the **image** and **audio** formats, how a model is turned into engine assets (its **import settings**), what
happens when the file changes (**reimport**), the **asset cache** that keeps cooked models between runs, and **drag and drop**.

## FBX and OBJ

FBX (binary and ASCII, 6.x and 7.x) and OBJ/MTL files are read with [ufbx](https://github.com/ufbx/ufbx) (v0.25.0, MIT; fetched at configure
time) and converted into the same in-memory model as a glTF file (`load_fbx_obj_file` in `asset/fbx_obj.h`), so everything downstream
(import settings, reimport, thumbnails, animation preview, scripts, projects) works the same. `load_model` picks the reader by extension.

What comes in:

| | FBX | OBJ |
|---|---|---|
| Units and axes | converted to metres, Y up, right-handed: the units are baked into the vertices, node positions and animation; the axis change stays on the top-level nodes as a rotation (so a Z-up file's root entities show a -90° X rotation, as in other engines) | taken as metres, Y up (OBJ has no units); use the import settings' scale and up axis if the file was made otherwise |
| Meshes | polygons triangulated, one primitive per material, positions, normals (generated smooth when missing), two UV sets, vertex colours; identical corners welded | the same; one mesh per object |
| Materials | Phong / Lambert and the PBR models (Maya Standard Surface, 3ds Max Physical, Blender's Principled export): base colour and its map, metallic, roughness, emission and its map, normal map, occlusion map, opacity (below 1 blends) | `Kd`, `map_Kd`, `Ke`, `map_Ke`, `d`, `map_Bump` (read as a normal map), and the PBR extension `Pm`, `Pr` |
| Textures | embedded ones, else the file path as written, else that path next to the model, else just the file name next to the model; a missing texture is a warning | `map_*` paths, found the same way |
| Skins | the first skin of each mesh; the four strongest bones per vertex, renormalised; bind matrices from the clusters | - |
| Blend shapes | each channel becomes a morph target with its default weight | - |
| Animation | every animation stack becomes a clip, sampled by ufbx into linear translation / rotation / scale keys (so FBX's own interpolation, pivots and Euler orders are honoured) | - |
| Cameras, lights | perspective and orthographic cameras; point, spot and directional lights (FBX intensity 100 = 1) | - |

Not imported (a warning says so where the file has it): blend shape animation, in-between shapes (only the last shape is used), a second skin
on one mesh, UV sets past the second, separate roughness / metalness / opacity maps (their values are used), texture UV transforms, layered
and procedural textures (only their first file), NURBS, lines and points, area lights (they come in as point lights). An unreadable file
fails the import with ufbx's message, which includes the file name.

The samples in `samples/assets/import` (written by `tools/make_import_samples.py`) are a Z-up, centimetre `tentacle.fbx` (a skinned tube with
three bones, a blend shape, a texture found by its relative name, a light, a camera and a "Bend" animation) and `crate.obj` / `crate.mtl` with
two materials. FBX and OBJ files are already converted to Y up, so leave the import settings' *Up axis* at Y for them
(unless an OBJ was exported Z-up).

## Images

Textures (inside a model, next to it, or picked in the editor) and environment maps are decoded by `decode_image` / `decode_hdr`
(`asset/image.h`); the containers beyond what stb_image reads are in `asset/image_formats.h`. The file's content decides, not its extension.

| Format | Read | Notes |
|---|---|---|
| PNG, JPEG, BMP, GIF, TGA | stb_image | GIF: the first frame |
| PSD | stb_image | the flattened composite only: save with *Maximize compatibility* |
| Radiance `.hdr` | stb_image | float: environment maps |
| DDS | `image_formats.cpp` | BC1-BC7 (blocks through [bcdec](https://github.com/iOrange/bcdec), MIT), the DX10 header and the legacy FourCCs (DXT1-5, ATI1/2, BC4U/S, BC5U/S), RGBA8 / BGRA8 / BGRX8, R8, RG8, A8, 5:6:5, 5:5:5:1, 4:4:4:4, 10:10:10:2, 11:11:10 float, 16-bit, half and float formats; the first image (mip 0, first slice or face) |
| KTX2 | `image_formats.cpp` | the same pixel formats by VkFormat, uncompressed or zlib-supercompressed; level 0, first layer and face |
| OpenEXR | [tinyexr](https://github.com/syoyo/tinyexr) v1.0.13 (BSD-3) with miniz (MIT) | scanline and tiled, all of OpenEXR's compressions; one part, no deep data |

DDS, KTX2 and EXR files can also be referenced from a glTF file (by `uri` or in a buffer view) and from FBX / OBJ materials; the glTF
`MSFT_texture_dds` extension is read (a DDS copy of a texture is used in place of its PNG / JPEG `source`), and `KHR_texture_basisu`
textures fall back to their `source`.

Float data (EXR, half / float DDS and KTX2, BC6H) makes an environment map: **File > Load HDR environment** and dropping the file on the
editor take `.hdr`, `.exr` and float `.dds` / `.ktx2`. Used as a texture, float data is clamped to 0..1 and sRGB-encoded, and two-channel
data (BC5, RG8) becomes a normal map with z rebuilt. Refused with a reason: Basis Universal (ETC1S or UASTC) and Zstandard-supercompressed
KTX2 files (re-save them as BC7 / RGBA8, or with zlib), multi-part and deep EXR, ASTC / ETC2 and anything over 16384 pixels per side. Mip
levels in the file are not used: the renderer builds its own.

The samples in `samples/assets/import/formats` (written by `tools/make_image_samples.py`, byte by byte, so the tests know every pixel) are a
checker in TGA, PSD, BC1 and BC7 DDS, and raw, BC7 and zlib KTX2; a BC6H `glow_bc6h.dds`; `sky.exr`, a small sky with a bright sun to use as an
environment; and `wall.obj`, a quad textured with the BC7 DDS.

## Audio

Sounds are WAV (PCM, float, ADPCM), OGG Vorbis, FLAC and MP3 (see [AUDIO.md](AUDIO.md#formats)); the format is detected from the content.
The editor's Assets panel lists them with the sounds; a double-click auditions one, and a clip dropped on the editor window becomes an entity
with an `AudioSource` that plays it on start, placed where it was dropped (the path is stored relative to the working folder when it is
inside it; at most 127 characters).

## Import settings

Every model can have a small JSON file next to it, `<file>.import.json` (a *sidecar*), that says how it is imported. A model without one
imports with the defaults, exactly as the file says. Edit it in the editor: right-click the model in the Assets panel, **Import settings...**

| Setting | Key | Default | What it does |
|---|---|---|---|
| Scale | `scale` | `1` | Uniform scale baked into the vertices, node translations, animation, skins, cameras and light ranges. The buttons set centimetres (`0.01`), inches (`0.0254`) and 1. The entities get no scale of their own. |
| Up axis | `up_axis` | `"y"` | `"z"` for files exported Z-up (Blender or 3ds Max without the glTF conversion): the root nodes (and their animation) are turned so +Z becomes +Y. |
| Normals | `normals` | `"import"` | `"smooth"` recomputes normals weighted by corner angle and welded by position (smooth across UV seams); `"flat"` gives every triangle its own corners. Either drops the tangents (the renderer derives them). |
| Flip V | `flip_v` | `false` | `v` becomes `1 - v` on both UV sets, for textures authored upside down. |
| Materials and textures | `materials` | `true` | Off: every primitive uses the default material and no images are loaded. |
| Animations | `animations` | `true` | Off: the clips are dropped. |
| Cameras and lights | `cameras_lights` | `true` | Off: the file's cameras and `KHR_lights_punctual` lights are dropped. |
| Collider | `collision` | `"none"` | `"box"`, `"hull"`, `"decomposed"` or `"mesh"`: every unskinned mesh node gets a `MeshCollider` ([Collision](#collision)). |
| Max convex parts | `collision_hulls` | `8` | `"decomposed"`: at most this many convex parts (1..32). |
| Lightmap UVs | `lightmap_uvs` | `false` | Generate a second UV set (`TEXCOORD_1`) for baked lighting ([Lightmap UVs](#lightmap-uvs)). |
| Lightmap size | `lightmap_resolution` | `256` | The lightmap size the padding is planned for (32..4096). |
| LODs | `lods` | `0` | Levels of detail to generate per primitive (0..8; [Levels of detail](#levels-of-detail)). |
| Triangles kept per level | `lod_reduction` | `0.5` | 0.05..0.95. |
| LOD 1 below screen size | `lod_screen_size` | `0.4` | Bounding-sphere diameter over the view height below which LOD 1 is drawn; each further level halves it. |
| Texture compression | `texture_compression` | `"none"` | `"fast"` (BC1 / BC3) or `"high"` (BC7) ([Textures](#textures)). |
| Max texture size | `max_texture_size` | `0` | 0: no limit; else 32..8192, larger textures drop whole mip levels until they fit. |
| Renormalise normal maps | `normal_renormalize` | `false` | Normal-map mips are scaled back to unit length. |

```json
{ "format": "ignis-import", "version": 1, "scale": 0.01, "up_axis": "z", "flip_v": false, "normals": "smooth",
  "materials": true, "animations": true, "cameras_lights": true }
```

Missing keys keep their defaults. A malformed sidecar is reported (Console, or the `warning` of `load_model`) and the model imports with the
defaults. **Apply** writes the sidecar and reimports the model when it is in the scene; choosing the defaults removes the sidecar. Because the
settings live next to the file, everything that loads the model gets the same result: the editor, reimports, thumbnails, the animation
preview and scripts loading models at run time (the script host's `load_gltf`, prefab spawning). In C++, `load_model(path)` (`asset/import_settings.h`)
is `gltf::load_file` with the sidecar applied; `apply_import_settings` applies settings to an asset already loaded.

## Levels of detail

With `lods` above 0 every primitive gets that many simplified versions, made after the other settings (so over the final normals and
seams). The simplifier (`asset/mesh_lod.h`) collapses edges by quadric error over positions welded across seams: UV and normal seams stay
where they are, border edges only slide along the border, non-manifold corners stay put and a collapse that would flip a triangle is
refused. Each level keeps about `lod_reduction` of the previous one's triangles; a level that saves less than 15% ends the chain. The
levels are index ranges after the mesh's own indices (`MeshData::lods`, `SubMesh::lod_first / lod_count`), so they share the vertices.

The renderers (Vulkan and D3D12) pick a level per draw from the bounding sphere's size on screen; shadows use the camera's choice.
`SceneRenderOptions::lod_scale` (above 1 keeps detail longer) and `force_lod` override it, and `ignis_run --lod-scale=X --force-lod=N`
expose them. A mesh written by streaming or clustering drops its levels. Flat-shaded meshes (every triangle its own corners) have no
shared edges to collapse and get no levels. Sample: `samples/assets/import/lod_sphere.obj` (its sidecar asks for three levels).

## Collision

`collision` gives every unskinned mesh node a `MeshCollider` component (`physics/physics.h`), and the physics shape is built from the mesh
when the simulation starts (`MeshColliderSystem`, `physics/mesh_collider.h`):

| Kind | Shape |
|---|---|
| Box | the mesh bounds |
| Convex hull | the hull of the vertices |
| Convex decomposition | up to `collision_hulls` convex parts (voxel based, so a little coarse); one hull if it fails |
| Triangle mesh | the triangles themselves; static bodies only (a dynamic body gets the decomposition) |

Shapes are shared by every entity that uses the same mesh and kind. An entity with a `RigidBody` (or a top-level one) gets the collider
itself; a static child node gets a hidden top-level proxy that follows its world transform, because physics bodies live in world space.
The component is saved in scenes and prefabs and can be added by hand in the inspector (`mesh` names another mesh than the renderer's).

## Lightmap UVs

`lightmap_uvs` replaces the second UV set with one where no two triangles overlap (`asset/lightmap_uv.h`): triangles are grouped into
charts by facing (six directions) and connectivity, each chart is laid flat along its axis, turned to its smallest box and packed on
shelves with 2 texels between charts at `lightmap_resolution`, at the same texel density everywhere. Corners on chart borders are split
(with all their attributes, morph targets included). The result is `MeshData::uv1` and is written as `TEXCOORD_1` by the glTF export.
There is no lightmap baker yet: the UVs are for baking in other tools and for a future baker.

## Textures

Imported textures always get a full mip chain (box filtered, in linear light for colour). `max_texture_size` drops whole top levels so the
largest side fits, and `normal_renormalize` makes the smaller levels of normal maps unit length again. `texture_compression` encodes the
levels into GPU block formats at import (`asset/texture_process.h`, [bc7enc / rgbcx](https://github.com/richgel999/bc7enc), MIT / public
domain), choosing by how materials use each image:

| Use | Fast | High |
|---|---|---|
| Base colour, emissive (sRGB) | BC1, BC3 with alpha | BC7 |
| Metal-roughness (linear) | BC1, BC3 with alpha | BC7 |
| Normal map | BC5 (x and y; z is rebuilt in the shader) | BC5 |
| Occlusion | BC4 (red) | BC4 |

An image used two ways becomes two textures. A texture whose (limited) size is not a multiple of 4 stays RGBA8, as D3D12 needs whole
blocks at the top level. BC7 takes about a second per megapixel; Fast is several times quicker. Both renderers upload the blocks as they are
(Vulkan decodes them on devices without `textureCompressionBC`), texture streaming moves them level by level, and the glTF export and
thumbnails decode them back. The editor's import window shows the textures' memory. Sample: `samples/assets/import/crate_bc.obj` (BC7 and BC5).

## Asset cache

Importing a model with processing (LODs, collision, lightmap UVs, texture compression) can take seconds, so the result is **cooked** once
and kept: `load_model` (the editor, scripts' `load_gltf`, prefabs and mesh particles all go through it) writes the processed model to a
binary file in the project's `.cache/cooked/` folder and reads that file the next time instead of the source. The file holds the meshes,
materials, nodes, skins, animations and the finished textures (resized, mipmapped, compressed), deflated, with a checksum.

* **Keyed by** the model's absolute path, its import settings, the engine version and the cooked format version: changing a setting cooks a
  second file, and a new engine version cooks afresh.
* **Checked against** every file the import read (the model, `.bin` buffers, `.mtl` libraries, textures): their sizes and modification
  times, then a content hash when only the time moved. A change cooks the model again (counted as *stale*). So does a damaged or truncated
  cache file: every count and index is checked before use.
* **Kept under a limit**: 4 GiB by default (Preferences > Appearance > Asset cache, where *Clear* empties it); the least recently used files
  go first. The folder is safe to delete at any time; keep `.cache/` out of version control.
* **Where**: the editor uses the open project's folder; `ignis_run --project` too (`--asset-cache DIR` elsewhere, `--no-asset-cache` off).
  Without a project folder nothing is cached and models import every time, as before.

A **packaged game** carries its models cooked in `game/cooked/` with a `manifest.json` naming each one by its project path, and no sources;
`load_model` reads them through the manifest without any checks ([docs/PACKAGING.md](PACKAGING.md)). The API is
`engine/asset/asset_cache.h`; `ignis_run --headless` prints `asset cache: H hits, C cooked (S stale), M from the cooked manifest, F
failures` when it used the cache. `test_asset_cache` covers the format (round trips of the OBJ, FBX and glTF samples equal to a fresh
import, truncated and randomly damaged files refused), the cache (hits, touched but unchanged files, changed dependencies and settings, a
corrupted cache file, pruning and clearing) and the manifest.

## Reimport

A model already in the project is **reimported** when it changes: the editor looks at each imported file, and its sidecar, about once a
second and reimports what changed (Preferences > Appearance > *Reimport models when they change on disk*; on by default). Right-click a model
in the Assets panel for **Reimport** by hand. The Console says what came in (`reimported cubes.gltf: 2 meshes, 3 materials, 1 textures`).

A reimport replaces the model's meshes, materials and textures **in place**: the entities made from it keep pointing at the same slots, so
their transforms, components and parents are untouched (the node hierarchy is not rebuilt; a node added to the file appears the next time
the model is imported, not on the existing instance). Material edits made in the Materials panel are kept field by field: what you changed
wins, what you did not follows the file.

Each import owns a run of slots, as many of each kind as the file had when it was first imported (projects store them as `mesh_slots`,
`material_slots` and `texture_slots`).

* **Fewer** meshes, materials or textures than slots: the spare slots get placeholders (an empty mesh, the default material, a white texel),
  so nothing that points at them breaks.
* **More**: the run grows when the model is the last import and nothing follows it in the tables; otherwise the extra ones are left out, with
  a warning (import the file again to get a fresh, larger run). References past the run fall back to the default material and no texture.

Opening a project reads each model with its sidecar and keeps its saved slot counts the same way.

## Drag and drop

Files dragged onto the editor window from the desktop (or Explorer, Finder) are handled at the next frame, by type:

| File | What happens |
|---|---|
| `.gltf`, `.glb`, `.fbx`, `.obj` | Imported, its root placed on the surface under the pointer (or in front of the camera when dropped off the viewport). |
| `.prefab` | An instance placed the same way. |
| `.hdr`, `.exr`, float `.dds` / `.ktx2` | Becomes the environment map (an 8-bit DDS / KTX2 is refused with a message). |
| `.wav`, `.ogg`, `.flac`, `.mp3` | An entity with an `AudioSource` playing the clip on start, placed like a model. |
| `.ignis` | Opens the project (asking to save first). |
| anything else | What double-clicking it in the Assets panel does (sounds play, effects and UI files open). |

Dragging a model from the Assets panel into the viewport also places it where it is let go.

## Testing hooks

`ignis_editor --headless-ui OUT.png` takes `--drop FILE[@X,Y]` (repeatable; handled at frame 3 as if dropped at window pixel X,Y),
`--reimport-demo SCALE` (the first import's settings get that scale through the Import settings window's Apply at frame 5) and `--watch-demo
SCALE` (the sidecar is written behind the editor's back at frame 5, and the watcher must notice; give it `--frames 90`). Each prints an
`import:` line with the imports, drops, reimports and the first model's slots, scale and height. The `editor_drop_*`, `editor_reimport_*` and
`editor_watch_*` CTests use them, and `editor_import_fbx_obj_*` drops the FBX and OBJ samples; `test_import_settings` covers the settings,
the JSON and the document's reimport, and `test_fbx_obj` the FBX / OBJ conversion (units, axes, skin bind pose, blend shape, animation,
materials, texture search) plus corrupted copies of both samples. `test_image_formats` decodes every image sample pixel by pixel, checks the
refusals and `MSFT_texture_dds`, and feeds mutated copies of every image and audio sample to the decoders.
