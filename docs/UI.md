# Runtime UI

In-game UI: text, layout, widgets and a draw list that both renderers consume. This document covers what exists so far (stage 1: the CPU core, stage 2: rendering on both backends, stage 3: widgets, input and styling). `.ui` `.ui` assets, ECS components, the script ABI and the editor designer follow in later stages.

## Units

Everything is laid out in **logical pixels**; the draw list is in **device pixels** (`logical × scale`). Text is rasterised at the device size, so it stays
sharp at any scale.

## Fonts and text (`ui/font.h`, `ui/text.h`)

* `Font::from_file / from_memory` load TrueType / OpenType via stb_truetype. DejaVu Sans (+ Bold) ship in `samples/assets/fonts` (see `LICENSE-DejaVu.txt`).
* `GlyphAtlas` is an R8 shelf-packed coverage atlas keyed by (font, size in ¼ px, codepoint). It grows to 4096² and then resets (`generation()` changes).
  `revision()` / `take_dirty()` drive uploads.
* `layout_text` takes UTF-8 and yields positioned glyph quads, per-character pen positions (carets / picking), lines and the measured extent.
  Wrapping at spaces (and inside over-long words), `\n`, tab = 4 spaces, alignment, vertical alignment, line spacing, letter spacing, pair kerning, `max_lines`.
* **Limits:** left-to-right only, one codepoint per glyph, no complex shaping (Arabic, Indic), no bidi, no colour glyphs, no ligatures. Glyphs are rasterised at most 512 px tall (bigger text keeps its layout but draws 512 px glyphs). A codepoint the font
  lacks draws as U+FFFD or `?`.

## Tree and layout (`ui/ui.h`)

A `Tree` of `Node`s. `Tree::layout(w, h)` fills `Node::rect` (absolute, logical px).

| Parent `layout` | Behaviour |
|---|---|
| `Free` | children sit between `anchor_min` / `anchor_max` of the parent's content box. `Fill` size uses `margin` as insets; other sizes use `offset` and `pivot`. |
| `Row` / `Column` | main-axis flow with `spacing`; `Fill` children share leftover space by `grow`; `justify` (start / center / end / space-between / space-around) when nothing grows; `align` / child `self_align` across; `wrap` (rows); `reverse`. |
| `Grid` | `columns` equal columns; row height = tallest cell, or `cell_height`. |

Each axis is `Fill`, `Fixed`, `Percent` or `Auto` (fit text / image / children, wrapping text to the available width), clamped by `min_size` / `max_size`.
`scroll` shifts children and `content_extent` reports the children's bounding size, which scroll views use.

`hit_test(x, y)` returns the topmost node under a point, honouring `visible`, `clip` and `pointer` (`Auto` blocks when the node draws, `Block` always,
`Pass` never).

## Draw list (`ui/draw.h`)

`build_draw(tree, atlas, scale, &frame)` emits quads in paint order (background, image, border, text, then children): 80-byte `UiVertex`es (the last 16 bytes carry the projected position of world-space panels, see below), `uint32` indices
and `UiBatch`es split by texture and scissor. Modes: `Solid` and `Ring` (rounded box / border drawn with a signed-distance field, anti-aliased, 1 px margin),
`Image` (stretch, fit, cover, 9-slice), `Glyph` (atlas coverage × colour). Colours are straight alpha; node `opacity` multiplies down the tree. If the atlas
grows mid-build the frame is rebuilt so UVs are consistent.

## Rendering (`VkUiRenderer`, `D3D12UiRenderer`)

Both renderers have the same interface (`engine/render/vulkan/vk_ui_renderer.h`, `engine/render/d3d12/d3d12_ui_renderer.h`) and draw the `UiFrame` as the
last pass of a frame, after tone mapping, into any colour target of the render graph:

* `add_pass(graph, target, frame, atlas, clear = nullptr)` appends a `"ui"` pass (the target keeps its contents unless a clear colour is given);
  `render(backend, frame, atlas, clear)` does a whole frame into the backbuffer. The frame and atlas must outlive the graph's execution.
* `add_texture(rgba, w, h)` uploads an image and returns the id for `Node::texture`; `remove_texture(id)` frees it.
* One pipeline: straight-alpha blending, no depth, a dynamic scissor per batch. Vertices / indices go through a ring of host-visible buffers.
  Shaders: `shaders/ui.vert.hlsl` + `ui.frag.hlsl` and `kUiHlsl` in the D3D12 file (HLSL twin, same maths).
* Colours are authored in sRGB. When the target is an sRGB format (the backbuffer, headless readback) the shader converts colours and image texels to linear
  and the hardware encodes on write, so blending happens in linear light; on a UNORM target colours are written as authored.
* Glyphs are fetched texel-for-texel (quads are pixel-aligned and 1:1 with the atlas), so no rasteriser can bleed a neighbouring texel in; WARP did by ~1/256 of a
  full-coverage texel with bilinear sampling. World-space text will need a filtered path.
* The atlas is re-uploaded whole when its revision changes. This waits for the GPU (it happens when new glyphs first appear, then the atlas settles); a
  partial / double-buffered upload is future work. UI images are RGBA8 without mips.

## Widgets and input (`ui/widgets.h`, `ui/theme.h`)

A `ui::Context` owns a `Tree` (`ctx.tree`) and a `Theme` and turns input into widget state, events, focus movement and animation. Widgets are plain tree nodes
plus a few child nodes (parts) that the context keeps in sync, so the layout and styling of the tree stay yours to adjust. Frame order:
input calls -> `ctx.update(dt)` -> `ctx.tree.layout(w, h)` -> `build_draw`. Input is resolved against the rectangles of the previous layout.

| Builder | Behaviour |
|---|---|
| `button` | click = press and release inside; Enter / Space / Accept when focused (the pressed look flashes) |
| `toggle` | box + label, whole row is the hit area; `Toggled` event with 0 / 1 |
| `slider` | `min..max`, optional `step`; drag (keeps working off the track), click on the track, Left / Right when focused |
| `text_field` | single line: caret, mouse and Shift+arrow selection, Ctrl+A / C / X / V (UTF-8 aware, optional `clipboard_get` / `clipboard_set` hooks), `max_chars`, placeholder, horizontal scrolling, Enter submits, Escape blurs |
| `scroll_view` / `content_of` | clipping view over a Column; wheel with smooth scrolling, scroll bar thumb drag, `scroll_to`, `scroll_into_view` (focusing a widget inside scrolls it into view) |
| `list` / `list_add` | scroll view of selectable items; click selects, Up / Down when focused, Accept activates, selection scrolls into view |
| `panel`, `label` | plain containers / text that do not take the pointer |

Input functions return whether the UI consumed the event: `on_pointer_move / on_pointer_button / on_scroll / on_key / on_text / on_nav`. `pointer_over_ui()` tells
the game to ignore a click; `wants_text_input()` tells the host to route characters (and open an on-screen keyboard). `Key` and `Nav` are the engine's own enums
so the platform layer maps SDL keys, text input and gamepad buttons / sticks onto them (stage 4).

**Focus.** Tab / Shift+Tab cycle in tree order (wrapping); arrows and the gamepad d-pad move spatially: among widgets lying beyond the current one in that
direction, the ones overlapping its extent across the direction win (nearest edge first), then the rest. Disabled, hidden and `focusable = false` widgets are
skipped; with nothing focused a direction key focuses the first (or last) widget. Escape / Cancel emits `Cancel`.

**Events.** `take_events()` returns `Click`, `Toggled`, `SliderChanged`, `TextChanged`, `TextSubmitted`, `ListSelected`, `ListActivated`, `FocusGained`, `FocusLost`,
`Cancel`, `Hover`, `Unhover` and `AnimationDone` since the last call; `set_callback(node, fn)` and `on_event` are called synchronously as well. Setters (`set_value`,
`set_checked`, `set_text`, `select`) are silent unless asked to emit.

**Themes.** `Theme::dark / light_theme` build per-widget `WidgetStyle`s (looks for normal / hover / pressed / checked / disabled, focus outline, radius, blend
duration and easing) from a palette; edit the palette, call `rebuild()` then `ctx.set_theme(theme)` to restyle live widgets. A widget's own `style` can be edited
per instance. State changes blend over `style.duration` with the style's easing.

**Tweens.** `ctx.animate(node, Prop::Opacity | OffsetX | OffsetY | Width | Height, target, seconds, Ease)`; eight easings in `ease()`. Restarting the same
property replaces the running tween; `AnimationDone` follows the last frame.

**Limits.** Use `ctx.remove(node)` (not `tree.remove`) so widget state goes with the node (stale entries are pruned on `update` as a safety net). Text fields are
single-line (no multi-line editing, IME composition, password masking or undo). Scroll views scroll vertically only and have no touch / drag-to-scroll or
inertia; no double-click word selection; no tab index, only tree order.

## `.ui` assets (`ui/ui_asset.h`)

A `.ui` file is JSON that builds a widget tree into a `Context`: `{ "theme": {...}, "root": {...} }` (see `samples/assets/ui/menu.ui`). Every node has an optional
`"type"` (`panel` (default), `label`, `button`, `toggle`, `slider`, `text_field`, `scroll_view`, `list`, `image`), a `"name"` (looked up with
`UiDocument::find`, reported in events) and `"children"` (those of a `scroll_view` go into its content column). Omitted keys keep the C++ builder's defaults.

| keys | meaning |
|---|---|
| `width`, `height` | pixels, `"fill"`, `"fit"` or `"50%"` |
| `anchor_min`, `anchor_max`, `pivot`, `offset`, `margin`, `padding`, `min_size`, `max_size`, `grow`, `align_self` | placement (`margin` / `padding` / `slice`: a number, `[x, y]` or `[l, t, r, b]`) |
| `layout` (`free`/`row`/`column`/`grid`), `spacing`, `justify`, `align`, `wrap`, `reverse`, `columns`, `cell_height` | how children are arranged |
| `color`, `border_color`, `border`, `radius`, `opacity`, `clip`, `pointer` (`auto`/`block`/`pass`), `visible` | look; colours are `"#rgb[a]"`, `"#rrggbb[aa]"` or `[r, g, b, a]` (0..1, sRGB) |
| `image`, `tint`, `image_mode` (`stretch`/`slice`/`fit`/`cover`), `slice`, `uv_rect` | images (the host loads the file; see `UiAssetEnv::load_image`) |
| `text`, `text_size`, `text_color`, `text_align`, `text_valign`, `bold`, `font`, `line_spacing`, `letter_spacing`, `text_wrap`, `max_lines` | text (on a button / toggle / list item they style its label) |
| `checked`, `value`, `min`, `max`, `step`, `placeholder`, `max_chars`, `items`, `selected`, `enabled`, `focusable` | widget state |

The `"theme"` block picks a `preset` (`dark` / `light`), palette colours (`window`, `panel`, `control`, `border`, `accent`, `accent_text`, `text`, `text_dim`,
`focus`), `font_size`, `control_height`, `spacing`, `radius` and `fonts` (`regular` / `bold` paths, resolved by the host). Unknown keys do not fail the load:
they come back as `UiDocument::warnings` ("root/3/play: unknown key ..."). Malformed values (bad colour, unknown type or enum, wrong JSON type) fail it with a
message naming the node and nothing is left in the tree. `build_ui` / `load_ui_text` / `load_ui_file` build under any parent of any `Context`.

## UI in the ECS (`ui/ui_scene.h`)

`UiCanvas` is a component (`register_ui_components`; scene files load omitted fields as the defaults): `asset` (`.ui` path), `enabled`, `order`,
`interactive`, and either a **screen canvas** (`scale`, `ref_height`: the effective scale is `scale * target_height / ref_height` when `ref_height > 0`, so
layouts are resolution independent) or a **world canvas** (`world_space: 1`, `width` x `height` logical pixels, `pixels_per_meter`, `quality`: text density).
A world canvas is a rectangle centred on its entity in the local XY plane, facing +Z (x right, y up).

`UiSystem` owns one `Context` per canvas entity:

```cpp
ui::UiSystem sys(world);  sys.theme = ui::Theme::dark(font, bold);  sys.atlas = &atlas;
sys.update(dt);                                   // loads / hot-reloads assets, advances widgets (after the script, before build)
sys.build(target_w, target_h, &view, &proj);      // fills sys.frame: world panels first, then screen canvases by `order`
ui_renderer.add_pass(graph, backbuffer, sys.frame, atlas);   // after tone mapping (App::render(..., &sys.frame, &atlas) does it)
```

* **Hot reload.** `update` polls the file times (`reload_interval`, default 0.25 s). A changed file is rebuilt and swapped in; values of named sliders, toggles,
  text fields, lists and scroll positions survive. A file that fails to load keeps the last good UI and sets `last_error()`; fixing it loads it.
* **Events.** `take_events()` / `on_event` deliver `UiSystemEvent { entity, UiEvent, node name }`. (Callbacks set directly on a `Context` do not survive a reload:
  use these.)
* **Input.** `pointer_move/button`, `scroll`, `key`, `text`, `nav` take device pixels. Screen canvases (topmost first) get the pointer first; where none has a
  node under it, the ray through the pixel is intersected with the world panels (nearest first) and the hit is converted to panel coordinates. A held button
  keeps its canvas (drags work even when the pointer leaves it). Keys / text / nav go to the canvas with a focused widget, else the topmost screen canvas.
  `pointer_over_ui()` says whether the game should ignore the click.
* **World panels.** The draw list is perspective-projected on the CPU: each `UiVertex` keeps its panel-space position (so the rounded-box SDF and the glyph
  atlas lookups stay exact) and gets a projected position and clip-space `w`; the vertex shader emits `(xy * w, 0, w)` so the rasteriser interpolates every
  varying perspective-correctly (the same trick in both backends' HLSL). World glyphs use `DrawMode::GlyphFiltered` (bilinear) instead of the texel fetch.
  *Limits:* panels are drawn after tone mapping without a depth test, so geometry never hides them; a panel with any corner behind the camera is skipped (no
  near-plane clipping); scroll-view clip rectangles become the bounding box of their projection (exact only for panels facing the camera); text is not
  tone-mapped or lit; no panel-to-panel sorting beyond canvas order.

`ignis_run` wires all of it: `host_enable_ui` registers the component and creates `hs.ui` (needs a font: `--ui-font`, `--ui-font-bold`, default DejaVu Sans from
the sample assets), `platform/ui_input.h` maps SDL events (mouse, wheel, keys with modifiers, text input, gamepad d-pad / A / B / shoulders) to the system,
text input starts and stops with the focused widget, Escape goes to the UI first and quits only when unused, and game key input is suppressed while a text field
is focused. Images referenced by assets are decoded and uploaded on first use. Try it:

```bash
ignis_run --gltf samples/assets/checker_cubes.gltf --scene samples/assets/ui_scene.json   # edit samples/assets/ui/*.ui while it runs
```

## From scripts (C ABI)

`IgnisHost` has `ui_events`, `ui_set_text`, `ui_get_text`, `ui_set_value`, `ui_get_value`, `ui_set_visible`, `ui_set_enabled` and `ui_pointer_over` (append-only; they exist when
`host->size` covers `ui_pointer_over`). A canvas is named by the entity that has the `UiCanvas` component (an entity with index `0xFFFFFFFF` = the first canvas), a node by its
`"name"` in the asset. `ui_events` fills `IgnisUiEvent { canvas, type (IGNIS_UI_*), value, index, node, text }` for the events raised since the previous script update (pointer, keys, widget
changes; hover and focus included): the host calls `UiHost::begin_frame()` before the script runs. Setters per widget kind: `ui_set_text` = label / button / toggle / list item text or text
field contents; `ui_set_value` = slider value, toggle checked (0 / 1), list selection (none of them raises an event); `ui_set_visible` hides a node and its subtree; `ui_set_enabled` is for
widgets. Every call returns `IGNIS_ERR_INVALID_ARG` when the UI is not enabled, the canvas or node does not exist, or the widget kind does not fit. Texts set by a script are not part of the
state a hot reload carries over (values are). Rust: `ctx.ui_events() -> Vec<UiEvent>` (`UiEventKind`, `node`, `value`, `index`, `text`, `canvas`), `set_ui_text(canvas: Option<Entity>, node, text)`,
`ui_text`, `set_ui_value`, `ui_value`, `set_ui_visible`, `set_ui_enabled`, `ui_pointer_over` (`None` = the first canvas); see `bindings/rust/examples/menu`.

## Designer (editor)

`ignis_editor --ui samples/assets/ui/menu.ui` (or **UI Designer > Open...**) opens a `.ui` file in the **UI Designer** panel and shows it in the viewport, drawn by the real UI renderer
(Vulkan or D3D12). Click a node in the viewport or the outline to select it (hovering outlines it); the outline's context menu adds children (every node type), duplicates, wraps in a panel,
moves and deletes, and nodes can be dragged onto another node to reparent them. The property inspector edits every key of the selected node, grouped (Node, Layout, Children, Look, Text,
Image, Widget), with the right editor per key (size mode + value, colour picker, enum combo, insets, ...); keys that are not in the file are greyed with the engine default, and `x` removes
a key. A "Document theme" section edits the theme block. Undo / redo (Ctrl+Z / Ctrl+Y in the outline) cover every edit; dragging a value is one step. The file is JSON all the way, so Save
is lossless; a game running with that asset hot reloads it. A bad value (a colour that does not parse) shows the error and keeps the last good preview. The model is
`engine/editor/ui_designer.*` (testable without a window); the preview does not load images (image nodes draw as their `color` / `tint` boxes) and does not run widget input.

## Tests

`tests/test_ui_widgets.cpp` drives every widget with scripted input (hover blends, click semantics, drag, keyboard / gamepad focus, UTF-8 editing, clipboard,
scrolling, list selection, tweens, theme swap, removal) and also runs clean under ASan / UBSan. `ignis_hwcheck` renders a widget showcase
(`samples/common/ui_widgets_demo.h`) against `tests/golden/ui-widgets.png` on both backends.

`tests/test_ui_scene.cpp` covers the `.ui` format (every node type, value syntax, defaults, warnings, errors that leave nothing behind), the `UiCanvas` component
in scenes, screen canvases (scale from `ref_height`, input, events), world canvases (projected extents against a pinhole camera, ray-cast hover and click,
behind-camera culling, filtered glyphs, draw order) and hot reload (state survives, bad edits keep the last good UI). `tests/test_ui_input.cpp` feeds synthesised
SDL events (pixel density, wheel, modifiers, text, gamepad) to the system. `ignis_hwcheck` renders a screen canvas plus a yawed world panel against
`tests/golden/ui-world.png` on both backends, and `run_ui_vulkan` runs the whole thing in `ignis_run` headless with validation on.

`tests/test_ui_host.cpp` drives every `ui_*` ABI call per widget kind (truncation, errors, event timing). `tests/test_ui_designer.cpp` covers the designer model: structure edits, reparenting
index shifts, coalesced undo / redo, bad values keeping the preview, picking, save / load round trips. `editor_uidesigner_*` renders the editor with the designer open on `menu.ui` (validation on)
on both backends; the Rust `menu` example runs in CI against `samples/assets/ui_scene.json`.

Earlier stages:

`tests/test_vulkan_ui.cpp` and `tests/test_d3d12_ui.cpp` run the same pixel checks (`tests/ui_checks.h`): colour pipeline (opaque, translucent, group opacity,
overlap), rounded corners and anti-aliasing, border width, glyph pixels against the atlas bytes (worst deviation 1/255 on lavapipe), stretched and 9-slice
images, scissor clipping and device scale 2. `ignis_hwcheck` also renders a menu screen (`samples/common/ui_demo.h`, scale 1.5) and compares it with
`tests/golden/ui.png` like the scene goldens (update only on the reference rasteriser, Mesa lavapipe).

CPU tests:

`tests/test_ui.cpp` checks fonts, the atlas, text metrics / wrapping / carets, every layout kind against hand-computed rectangles, hit-testing and clipping,
and the draw list (batches, scale, opacity, scissor, image modes). It also runs clean under ASan / UBSan.
