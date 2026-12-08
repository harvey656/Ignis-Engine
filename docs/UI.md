# Runtime UI

In-game UI: text, layout, widgets and a draw list that both renderers consume. This document covers what exists so far (stage 1: the CPU core). Rendering,
widgets, `.ui` assets, ECS components, the script ABI and the editor designer follow in later stages.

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

## Tests

`tests/test_ui.cpp` checks fonts, the atlas, text metrics / wrapping / carets, every layout kind against hand-computed rectangles, hit-testing and clipping,
and the draw list (batches, scale, opacity, scissor, image modes). It also runs clean under ASan / UBSan.
