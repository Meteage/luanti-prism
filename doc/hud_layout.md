# HUD layout (`hud_layout`)

`hud_layout` is a **client setting** (JSON string, default empty) that moves and
scales the HUD elements the engine draws itself:

- the hotbar,
- the health bar,
- the breath bar,
- the crosshair.

It is meant for skin/layout mods. When the setting is empty the engine behaves
exactly as before — the defaults below are only used to reproduce the vanilla
layout when an entry exists but omits a field.

## Format

```json
{
  "hotbar":    {"pos": [0.5, 1], "align": [0, -1], "offset": [0, -4],  "scale": 1.0},
  "healthbar": {"pos": [0.5, 1], "align": [1, 1],  "offset": [-265, -88], "scale": 1.0},
  "breathbar": {"pos": [0.5, 1], "align": [1, 1],  "offset": [25, -88],   "scale": 1.0},
  "crosshair": {"pos": [0.5, 0.5], "align": [0, 0], "offset": [0, 0],    "scale": 1.0}
}
```

Only the entries you include are overridden. Unknown keys are ignored.
Malformed JSON is reported as a warning and the whole setting is ignored.

### `pos`

Screen position as a ratio from `0` to `1`, the same convention as the
`position` field of `hud_add`: `[0, 0]` is the top-left, `[1, 1]` the
bottom-right corner.

### `align`

Alignment of the element relative to `pos`, using the same convention as the
`alignment` field of `hud_add`:

| value | meaning |
|-------|---------|
| `-1`  | the element **ends** at `pos` (it extends left / up) |
| `0`   | the element is **centered** on `pos` |
| `1`   | the element **starts** at `pos` (it extends right / down) |

For example a hotbar with `pos = [1, 1]` and `align = [-1, -1]` sits above and
to the left of the bottom-right corner.

### `offset`

Pixel offset added after the `hud_scaling × display density` multiplication.
It can be used for margins and fine tuning, and is independent of `scale`.
For example `offset = [-12, -12]` keeps a 12 px margin from the anchor corner.

### `scale`

Size multiplier of the element. `1.0` is the current default size. It scales
the hotbar slot size (including its padding), the statbar icon size, and the
crosshair drawing size. The offset itself is not scaled by it.

For the hotbar, the `hud_hotbar_scale` setting (Settings → HUD → Item hotbar
size) is applied on top of this value. `hud_layout` is meant for the layout,
`hud_hotbar_scale` is the user's size preference.

### `vertical`

Only meaningful for `hotbar`. When `true` the slots are laid out in a column
instead of a row (the default 9-slot bar becomes 1 slot wide and 9 slots tall).
Useful for placing the bar along the left or right screen edge. Alignment and
offset work the same way; `pos` then refers to the column, not the row.

```json
{"hotbar": {"pos": [1, 0.5], "align": [-1, 0], "vertical": true, "scale": 1.0}}
```

## Defaults

| key | `pos` | `align` | `offset` | `scale` |
|-----|-------|---------|----------|---------|
| `hotbar`    | `[0.5, 1]`   | `[0, -1]` | `[0, -4]`   | `1.0` |
| `healthbar` | `[0.5, 1]`   | `[1, 1]`  | `[-265, -88]` | `1.0` |
| `breathbar` | `[0.5, 1]`   | `[1, 1]`  | `[25, -88]` | `1.0` |
| `crosshair` | `[0.5, 0.5]` | `[0, 0]`  | `[0, 0]`    | `1.0` |

Fields omitted from a present entry keep these values. Removing the setting
entirely (or setting it to `""`) restores the vanilla behaviour.

## Notes

- The health and breath bars are the statbar elements created by
  `builtin/game/hud.lua`. A statbar is treated as the health bar when its fill
  texture name contains `heart`, and as the breath bar when it contains
  `bubble`. This covers the default names and skins that keep the word (for
  example `hudkit_heart.png`). Other statbars (stamina, custom bars) are not
  affected.
- The bar length used for alignment is based on the maximum value, so a bar
  does not shift sideways while the player loses health.
- This only affects elements drawn by the engine. Chat, the minimap, debug
  text, waypoints, and arbitrary `hud_add` elements are positioned by the game
  or server and are out of scope.
- The setting is read by the client. In singleplayer a mod can set it with
  `core.settings:set("hud_layout", ...)`; on a dedicated server it must be set
  in the client's `minetest.conf` instead.

## Example: modern layout

Bottom-right hotbar, health/breath stacked in the top-left, centered
crosshair (this is what the `hudkit` mod applies):

```json
{
  "hotbar":    {"pos": [1, 1], "align": [-1, -1], "offset": [-12, -12], "scale": 1.0},
  "healthbar": {"pos": [0, 0], "align": [1, 1],   "offset": [12, 12],   "scale": 1.0},
  "breathbar": {"pos": [0, 0], "align": [1, 1],   "offset": [12, 44],   "scale": 1.0},
  "crosshair": {"pos": [0.5, 0.5], "align": [0, 0], "offset": [0, 0],   "scale": 1.0}
}
```
