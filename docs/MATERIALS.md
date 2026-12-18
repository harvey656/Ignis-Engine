# Materials

Ignis materials are either **plain materials** (`MaterialData`: a base colour, metallic / roughness factors and the usual glTF maps,
edited in the editor's Material panel) or **material graphs**: node graphs, like Unreal's material editor, that compute a material's
pixels. A graph is compiled to HLSL and plugged into the mesh pixel shader, so it lights, shadows and fogs exactly like any other
material.

| Stage | What | State |
|---|---|---|
| 1 | Graph core: data model, node library, `.igmat` files, type checking, HLSL code generation, the mesh-shader hook | done |
| 2 | Renderer: graph materials on both backends (pipelines per graph, parameter blocks, cut-out graphs in the depth passes) | done |
| 3 | Editor: node graph editor with live preview and error display, hot recompile | planned |
| 4 | Material instances (parameter overrides), scripts setting parameters, packaging, sample, docs | planned |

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
