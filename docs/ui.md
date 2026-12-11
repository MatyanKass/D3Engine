---
name: ui
description: Text and UI in Kinex — world-space Text, screen-space UI (UiRect, UiPanel, UiText, UiButton, UiLayout), anchors/pivots/stacks, button clicks for scripts, ui.* commands, fonts (SDF, Latin + Cyrillic) and the cost of text.
---

# Text and UI

Two kinds of text and one UI layer, all drawn by the Vulkan 2D renderer from a **signed-distance-field font
atlas** (sharp at any zoom, one texture per font):

- `Text` — text in the **world** (meters), placed by the entity's `Transform2D` (position, rotation, scale,
  `layer`). Signs, labels, damage numbers.
- **UI** — screen-space elements in **pixels** (origin top-left, Y down), drawn over the world in tree order:
  `UiRect` + `UiPanel` / `UiText` / `UiButton`, stacked with `UiLayout`.

Code: `engine/text` (fonts, atlas, layout), `engine/ui` (layout, buttons, `ui.*` commands, quads). Example
project: `templates/ui-demo` (`kinex run templates/ui-demo`).

## Fonts

The default font is **Inter 4.1 Regular** (SIL Open Font License 1.1, `assets/fonts/`), embedded in the
engine. Its atlas holds ASCII, Latin-1, Cyrillic (U+0400..U+045F) and common punctuation (— – « » „ “ ” ‘ ’ … №
€ • ← ↑ → ↓); other characters draw as `?`. A project font: set `font` to a project-relative `.ttf`/`.otf`
(it gets its own atlas, at most 8 fonts). `size` is the **em size**: meters for `Text`, pixels for UI.

## World text

```json
"Text": {"text": "Привет, Kinex!\nSecond line", "size": 0.5, "color": [1, 0.9, 0.6, 1],
         "align": "center", "valign": "middle", "wrap_width": 0}
```

`align` (left/center/right) and `valign` (top/middle/bottom) say where the text box sits around the entity
position; `wrap_width` (m) wraps lines at spaces (a longer word is broken).

## UI elements

Every UI element is an entity with `UiRect`; its rect is relative to the parent's `UiRect`, or to the screen
for a root:

```
pos  = parent.pos + anchor * parent.size + offset - pivot * size
size = UiRect.size, where 0 on an axis = the parent's size on that axis
```

| Component | Fields |
| --- | --- |
| `UiRect` | `anchor [x, y]` 0..1 (0,0 top-left, 1,1 bottom-right), `pivot [x, y]`, `offset [px]`, `size [px]`, `visible` |
| `UiPanel` | `color` RGBA |
| `UiText` | `text`, `font`, `size` (px), `color`, `align`, `valign`, `wrap` (wrap at the rect width) |
| `UiButton` | `text`, `font`, `size`, `text_color`, `color`, `hover_color`, `pressed_color`, `disabled_color`, `disabled` |
| `UiLayout` | `direction` vertical/horizontal, `spacing` (px), `padding [left, top, right, bottom]` |

Common placements: centred `anchor [0.5,0.5] pivot [0.5,0.5]`; top bar `anchor [0,0] size [0,48]`; bottom-right
corner `anchor [1,1] pivot [1,1] offset [-16,-16]`; a column at the right edge `anchor [1,0.5] pivot [1,0.5]
size [220,0]`.

`UiLayout` stacks the element's UI children inside its padding, `spacing` apart; their anchors and offsets are
ignored, their sizes kept, and a 0 size across the stack fills it. Hidden children (`visible: false`) take no
space. Draw order: UI roots in id order, each followed by its children — later is on top.

## Buttons

A button is hovered while the mouse is over it, pressed while the left button (or a finger) that went down on
it is held, and **clicked** when that press is released over the same button. Disabled buttons ignore input.
Scripts get the click:

```lua
kinex.UiClick:Connect(function(id, name)
  if name == "Play" then kinex.scene.set({ id = 12, components = { UiText = { text = "Go!" } } }) end
end)
```

Hover/pressed state is runtime only (not saved); `ui.layout` shows it.

## Commands

| Command | What |
| --- | --- |
| `ui.add {kind: panel/text/button, name, parent, anchor, pivot, offset, size, text, font_size, color, align, layout, spacing, padding}` | create an element (undoable) |
| `ui.layout {width?, height?}` | every visible element: id, name, kind, `rect [x, y, w, h]`, depth, button state |
| `ui.hit {x, y}` | topmost element and button at a point |
| `ui.click {id, at?}` | click an element's centre like a player (needs a running world; MCP: then `playtest_step`) |
| `ui.measure_text {text, size, font?, wrap_width?}` | width, height, lines |

UI is ordinary scene data: `scene_set` changes any field, `scene_get` reads it, undo works.

```json
{"kind": "button", "name": "Play", "text": "Play", "anchor": [0.5, 0.5], "pivot": [0.5, 0.5], "size": [200, 48]}
```

An agent checks UI like a player: `screenshot` to see it, `ui_layout` for exact rects, `ui_click` +
`playtest_step` (or `playtest_step` with an `input` click) to press it, then `screenshot` / `scene_get` for the
effect.

## Screenshots

MCP `screenshot` with `labels: true` writes each entity's id and name next to its marker as real text.

## Cost

Glyphs and panels are instanced quads; consecutive quads with one texture are one draw, and panels sample the
font atlas' white block, so a UI layer using one font is **one draw call**. Measured on a GTX 1660 at
1920x1080: 2,000 glyphs (Latin + Cyrillic) cost **+0.05 ms GPU** over an empty frame (test
`text_glyphs_batch_and_gpu_time_1080p`). The default atlas is 1024x512 RGBA (2 MB, 302 glyphs), baked once
per process on first use. Layout runs every frame on the CPU: about 0.26 µs per byte of text in release
(`text_layout_cpu_cost`).
