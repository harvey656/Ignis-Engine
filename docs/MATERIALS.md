# Materials

Ignis materials are either **plain materials** (`MaterialData`: a base colour, metallic / roughness factors and the usual glTF maps,
edited in the editor's Material panel) or **material graphs**: node graphs, like Unreal's material editor, that compute a material's
pixels. A graph is compiled to HLSL and plugged into the mesh pixel shader, so it lights, shadows and fogs exactly like any other
material.

| Stage | What | State |
|---|---|---|
| 1 | Graph core: data model, node library, `.igmat` files, type checking, HLSL code generation, the mesh-shader hook | done |
| 2 | Renderer: graph materials on both backends (pipelines per graph, parameter blocks, cut-out graphs in the depth passes) | done |
| 3 | Editor: node graph editor with live preview and error display, hot recompile | done |
| 4 | Material instances (parameter overrides), texture parameters, scripts setting parameters, packaging, sample, docs | done |

## Graphs (`render/material_graph.h`)

A `matgraph::Graph` is a list of nodes; each node has a type (from `node_library()`), inputs that are either linked to another node's
output or hold a value, and properties (a parameter's name, a constant's value, ...). Exactly one `Output` node (the first one) says
what the material is:

| Output pin | Type | Unconnected |
|---|---|---|
| BaseColor | float3 | the material's base colour times its texture |
| Opacity | float | its alpha (used by masked and blended materials) |
| Metallic, Roughness | float | factor times the metallic-roughness map |
| Normal | float3, tangent space | its normal map, or the surface normal |
| AO | float | its occlusion map |
| Emissive | float3 | its emissive colour times map |

Unconnected pins keep the plain material's value, so a graph can change one thing (say, add a fresnel rim to Emissive) on top of an
ordinary material.

**Types.** Pins are `float` to `float4`. Math nodes are generic: they take whatever is connected, a scalar combines with any vector,
and two vectors of different sizes are an error (use `Mask` or `Append`). Connecting a wider vector to a narrower pin keeps the first
components; a scalar fills every component; a narrower vector into a wider pin is an error.

**Parameters.** `ScalarParameter`, `VectorParameter` and `TextureSample` nodes are parameters: they live in a per-material block of
float4s (one each, in order of first use; texture parameters hold the texture's bindless slot), so a material instance or a script can
change them without recompiling. Two nodes with the same name share one parameter.

```cpp
using namespace ignis::matgraph;
Graph g = default_graph();                  // just an Output node
uint32_t tex = g.add("TextureSample"), tint = g.add("VectorParameter"), mul = g.add("Multiply");
g.prop(tex, "Name")->s = "Albedo";
g.prop(tint, "Name")->s = "Tint";
g.connect(tex, 0, mul, 0);                  // RGB -> A
g.connect(tint, 0, mul, 1);                 // RGB -> B
g.connect(mul, 0, g.output_node(), 0);      // -> BaseColor
Compiled c = compile(g);                    // c.ok, c.errors (each names its node), c.params, c.function
std::string hlsl = mesh_shader_source(c);   // a complete pixel shader: compile it with the engine's shaders/ on the include path
```

`compile` checks the whole graph and reports every problem with the node it is on (unknown pins, cycles, type mismatches, parameters
used as two kinds, empty names). `Graph::connect` refuses links that would make a cycle.

## Files (`.igmat`)

JSON, written by `matgraph::save` and read by `matgraph::load`:

```json
{"version": 1, "nodes": [
  {"id": 1, "type": "Output", "x": 400, "y": 0, "inputs": {"BaseColor": {"node": 3, "pin": 0}}},
  {"id": 2, "type": "VectorParameter", "x": 0, "y": 0, "props": {"Name": "Tint", "Value": [1, 0.5, 0.2, 1]}},
  {"id": 3, "type": "Multiply", "x": 200, "y": 0, "inputs": {"A": {"node": 2, "pin": 0}, "B": {"value": [2, 0, 0, 0]}}}
]}
```

Inputs are keyed by pin name; a link names the source node and its output index. Unknown node types, pins and properties are dropped
with a warning, so files from newer engines still open.

## Graph materials in the renderers

A scene's graphs live in `SceneAssets::material_graphs` (`MaterialGraphAsset`: a name and its `matgraph::Compiled`); a material uses
one by index:

```cpp
assets.material_graphs.push_back({"materials/rock.igmat", matgraph::compile(graph)});
MaterialData& m = assets.materials[k];
m.graph = int(assets.material_graphs.size()) - 1;
m.graph_params = {...};   // optional: one float4 per parameter in slot order (texture parameters: x = texture index, -1 = white)
```

- Both scene renderers build pipelines for a graph the first time it is drawn and again whenever its code (`Compiled::hash`) or the
  engine's shaders (hot reload) change; that compiles the graph inside `mesh.frag` (and, for graphs that write Opacity, inside
  `shadow.frag` and `prepass.frag`) with DXC, through the shader cache. Parameters are not code: changing `graph_params`, the
  graph's parameter defaults, or which material uses which graph costs nothing.
- Every material that uses the same graph shares its pipelines; each material has its own parameter block in the scene block (material
  record word 6: the block's offset and the graph's index).
- A graph that does not compile, or a machine without DXC or the engine's `shaders/` folder, draws the material as a plain one; the
  reason is in `renderer.material_graph_log()`.
- Cut-out graphs: a material with `alpha = MaterialAlpha::Mask` discards where Opacity is below its cutoff, in the colour pass and in the
  shadow and depth passes. The depth passes only know the uv, so an Opacity that depends on the world position, normal or view direction
  is evaluated with those at zero there (its shadow may not match).
- Time: `SceneRenderOptions::time` (seconds) drives the Time and Panner nodes (a wind frame's own time wins when there is one).

## The editor

The editor's **Material Graph** workspace (menu row: *Material Graph*) edits graphs on a node canvas, with the Materials panel on the
left, the viewport as the live preview on the right and the Console below.

- **Graphs.** The combo at the top picks one of the project's graphs; the buttons make a new one (`materials/materialN.igmat` next to
  the project), open a `.igmat` file, save it, or save it under another name. *Save Project* writes every changed graph too and lists
  them in the project file (`"material_graphs"`, paths relative to it). A graph that fails to load keeps its slot (empty) with a warning.
- **Assigning.** Pick a material in the second combo (*Pick* takes the selected entity's) and press *Assign*: the material draws with
  the graph (an undoable material edit, saved with the material's other overrides as `"graph"`). *Unassign* takes it off.
- **Canvas.** Right-click the empty canvas for the add-node menu (by category, or type to search); drag from a pin to a pin to link
  (either direction); drag a linked input away to unlink or move the link; drag nodes to move them (Ctrl+click adds to the selection);
  middle- or right-drag pans, the wheel zooms, F frames the graph, Delete removes the selection (the Output node stays), Ctrl+D
  duplicates. Right-click a node for Duplicate / Disconnect inputs / Delete. Links that would make a loop are refused. Pins are
  coloured by type (float grey, float2 green, float3 yellow, float4 pink, any blue).
- **Details.** The panel on the right edits the selected node: its properties (parameter names, constant values, colours, the mask's
  channels, texture paths) and the values of unconnected inputs. Below it are the graph's errors and warnings (click one to jump to its
  node) and the parameters the graph exposes.
- **Errors per node.** Every edit recompiles the graph at once on the CPU: a node with an error gets a red outline and a warning icon,
  and hovering it shows the message. A graph with errors draws as the plain material.
- **Hot recompile.** Once an edit settles (no slider held, a fifth of a second passed) the graph goes to the document; the renderers
  see the new hash and rebuild that graph's pipelines, so the viewport shows the change. Parameter value changes only refill the
  parameter block. The editor's clock drives the Time node.
- **Undo.** While the canvas (or the details) has focus, Undo / Redo step through the graph's own history (200 steps); elsewhere they
  undo document edits as usual, assignments included.

`ignis_editor --headless-ui out.png --select Sphere --material-graph-demo good|broken` builds a graph through the editor's edit paths
(noise blending a vector parameter and a colour into Base Color), assigns it to the selection's material and reports what compiled and
how many graph pipelines the renderer built (`editor_material_graph_*` ctests); `broken` also wires a type error.

## Instances

Every material that uses a graph is an **instance** of it: the graph decides the shader, the material keeps its own parameter values.
`MaterialData::graph_params` holds the material's parameter block (one float4 per parameter in slot order; empty: every value is the
graph's default) and `MaterialData::graph_textures` its texture overrides (parameter name to image file). Set them with
`set_graph_param()` / `set_graph_texture()` (`render/scene_assets.h`), which fill in the defaults for everything else, and read them
with `get_graph_param()`. Changing a value only refills the parameter block: nothing is recompiled, so a thousand instances of one graph
share one set of pipelines.

**Texture parameters.** A TextureSample node's *Texture* property is the parameter's default image (a path relative to the project
folder); an instance can name another. `GraphTextures` (same header) loads each image once per colour space (normal maps and non-colour
textures load linear), appends it to `SceneAssets::textures` and writes the indices: `MaterialGraphAsset::textures` for the defaults and
the texture slots of instances' blocks. A parameter with no image samples white. `resolve()` is cheap when nothing changed, so hosts call
it every frame; its textures sit at the end of the list like other generated assets, and `detach()` takes them away before an import.

**In the editor.** The Materials panel shows, for a material that uses a graph, the graph's parameters with this material's values:
colours, numbers and texture files (type a path, or *...* to browse; *x* goes back to the default). Edits are undoable (a drag is one
step), and *Reset to graph* drops them all. They are saved in the project with the material's other overrides, by parameter name:

```json
{"index": 4, "graph": 0, "params": {"Tint": [0.2, 0.6, 1, 1], "Rough": [0.3, 0, 0, 0]}, "textures": {"Albedo": "textures/moss.png"}}
```

A saved value whose parameter the graph no longer has is dropped with a warning; parameters added to the graph later start at their
defaults.

## Scripts

The script ABI (`include/ignis/script.h`, docs/SCRIPTING.md) loads graphs and drives instances at run time:

| C (`IgnisHost`) | Rust (`Context`) | |
|---|---|---|
| `material_graph_load(path)` | `material_graph_load(path) -> Option<u32>` | compiles a `.igmat` once (same file: same index) |
| `material_set_graph(material, graph)` | `material_set_graph(m, Some(g))` | makes a `create_material` material an instance (`IGNIS_NO_ASSET` / `None`: no graph) |
| `material_set_param(material, name, value[4])` | `material_set_param(m, name, [f32; 4])` | one scalar (`value[0]`) or vector parameter |
| `material_get_param(material, name, out[4])` | `material_param(m, name) -> Option<[f32; 4]>` | what the material draws with |
| `material_set_texture(material, name, path)` | `material_set_texture(m, name, Option<&str>)` | an image for a texture parameter (`NULL` / `None`: the default) |

Relative paths start at the working directory, which `ignis_run --project` sets to the project folder. `bindings/rust/examples/glow`
loads `samples/assets/materials/glow.igmat` (noise-tinted colour with a fresnel rim that glows; parameters Tint, Glow and Rough), makes
five instances with their own tint and roughness and pulses each one's Glow every frame:

![Five instances of one material graph](images/material-glow.png)

## Packaging

`ignis_package` copies the project folder, so `.igmat` files and the images they name travel with the game; keep them inside the
project (graphs in `materials/`, which is where the editor puts new ones). Graphs compile at run time on the player's machine (the
packaged game ships DXC next to the executable, like every shader).

## The shader side

The generated function is `void ig_material(IgMatIn i, inout IgMatOut o)` (`shaders/material_graph.hlsli`). `mesh.frag.hlsl` compiled
with `IG_MATERIAL_GRAPH` fills `IgMatIn` (world position, normal, uv, view direction, time, the parameter block's offset, the wrap
mode), starts `IgMatOut` from the plain material, calls it, and shades with the result; with `IG_MAT_NORMAL` (the graph writes Normal)
the tangent-space normal replaces the normal map. The engine's built-in shaders are compiled without it and are unchanged.

## Node reference

**Output**

| Node | What it does |
|---|---|
| `Output` | The material: unconnected pins keep the material's own values (colour, maps, factors). |

**Inputs**

| Node | What it does |
|---|---|
| `TexCoord` | The mesh's texture coordinates, times Tiling. |
| `WorldPosition` | The pixel's position in the world (metres). |
| `WorldNormal` | The surface normal in the world (before normal maps). |
| `ViewDirection` | Unit vector from the pixel towards the camera. |
| `Time` | Seconds since the game started, times Speed. |

**Constants**

| Node | What it does |
|---|---|
| `Constant` | A number. |
| `Constant2` | Two numbers. |
| `Constant3` | Three numbers. |
| `Color` | A colour (linear). |

**Parameters**

| Node | What it does |
|---|---|
| `ScalarParameter` | A number that material instances and scripts can change without recompiling. |
| `VectorParameter` | A colour or vector that material instances and scripts can change. |
| `TextureSample` | Samples a texture parameter (UV: the mesh's when unconnected). Normal map: unpacks a tangent-space normal. |

**Math**

| Node | What it does |
|---|---|
| `Power` | Base raised to Exponent |
| `Lerp` | Blend from A to B by Alpha |
| `Clamp` | X kept between Min and Max |
| `Step` | 1 where X >= Edge, else 0 |
| `SmoothStep` | Smooth 0..1 as X goes from Edge0 to Edge1 |
| `Remap` | X mapped from [InMin, InMax] to [OutMin, OutMax] |
| `Add` | A + B |
| `Subtract` | A - B |
| `Multiply` | A * B |
| `Divide` | A / B |
| `Min` | The smaller of A and B |
| `Max` | The larger of A and B |
| `OneMinus` | 1 - X |
| `Saturate` | X clamped to 0..1 |
| `Abs` | |X| |
| `Negate` | -X |
| `Sin` | sin(X), radians |
| `Cos` | cos(X), radians |
| `Frac` | The fractional part of X |
| `Floor` | X rounded down |
| `Sqrt` | Square root of X |

**Vector**

| Node | What it does |
|---|---|
| `Normalize` | X scaled to length 1 |
| `Length` | The length of X |
| `Distance` | The distance between A and B |
| `Dot` | Dot product of A and B |
| `Cross` | Cross product of A and B |
| `Append` | A followed by B (at most 4 components) |
| `Mask` | Picks components of X: Channels is a swizzle such as "xy" or "rgb" |
| `Split` | The components of X |
| `Combine` | Builds a vector from four numbers |

**Utility**

| Node | What it does |
|---|---|
| `Panner` | UV moving at Speed per second (UV: the mesh's when unconnected) |
| `TilingOffset` | UV * Tiling + Offset (UV: the mesh's when unconnected) |
| `Fresnel` | Rim term: (1 - N.V)^Exponent (Normal: the surface's when unconnected) |
| `Noise` | Smooth value noise in 0..1 (Position: world position when unconnected), summed over Octaves |
| `Desaturate` | Colour towards grey by Amount |
| `NormalStrength` | Scales a tangent-space normal's slope |
| `BlendNormals` | Combines two tangent-space normals (detail normal B over A) |
