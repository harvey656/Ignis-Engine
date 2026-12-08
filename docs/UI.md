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
* **Limits:** left-to-right only, one codepoint per glyph, no complex shaping (Arabic, Indic), no bidi, no colour glyphs, no ligatures. A codepoint the font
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

`build_draw(tree, atlas, scale, &frame)` emits quads in paint order (background, image, border, text, then children): 64-byte `UiVertex`es, `uint32` indices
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
  Shaders: `shaders/ui.vert` + `ui.frag` (GLSL) and `kUiHlsl` in the D3D12 file (HLSL twin, same maths).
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

## Tests

`tests/test_ui_widgets.cpp` drives every widget with scripted input (hover blends, click semantics, drag, keyboard / gamepad focus, UTF-8 editing, clipboard,
scrolling, list selection, tweens, theme swap, removal) and also runs clean under ASan / UBSan. `ignis_hwcheck` renders a widget showcase
(`samples/common/ui_widgets_demo.h`) against `tests/golden/ui-widgets.png` on both backends.

Earlier stages:

`tests/test_vulkan_ui.cpp` and `tests/test_d3d12_ui.cpp` run the same pixel checks (`tests/ui_checks.h`): colour pipeline (opaque, translucent, group opacity,
overlap), rounded corners and anti-aliasing, border width, glyph pixels against the atlas bytes (worst deviation 1/255 on lavapipe), stretched and 9-slice
images, scissor clipping and device scale 2. `ignis_hwcheck` also renders a menu screen (`samples/common/ui_demo.h`, scale 1.5) and compares it with
`tests/golden/ui.png` like the scene goldens (update only on the reference rasteriser, Mesa lavapipe).

CPU tests:

`tests/test_ui.cpp` checks fonts, the atlas, text metrics / wrapping / carets, every layout kind against hand-computed rectangles, hit-testing and clipping,
and the draw list (batches, scale, opacity, scissor, image modes). It also runs clean under ASan / UBSan.
