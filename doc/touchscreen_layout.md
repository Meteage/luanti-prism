# Touchscreen layout (`touch_layout`)

The on-screen touch controls are laid out from a JSON document stored in the
`touch_layout` setting. It is normally written by the in-game
*Touchscreen layout* editor (Main menu → Settings → Touchscreen → *Edit layout*),
but it can also be edited by hand.

## Format

```json
{
    "version": 1,
    "layout": {
        "jump":      { "position_x": 0.85, "position_y": 0.75,
                       "offset_x": 0, "offset_y": 0 },
        "inventory": { "position_x": 1, "position_y": 0,
                       "offset_x": -0.5, "offset_y": 0.5,
                       "texture": "my_inventory_icon.png" }
    }
}
```

| Key | Meaning |
|---|---|
| `version` | Layout format version. Currently `1`. |
| `layout.<button>` | Per-button entry. Unknown button names are rejected. |
| `position_x` / `position_y` | Center of the button as a fraction of the screen size, `0`–`1`. |
| `offset_x` / `offset_y` | Additional offset, multiplied by the global button size. |
| `texture` | **Optional.** Texture to use for this button instead of the default. |
| `scale` | **Optional.** Size multiplier, `0.5`–`2.0` (default `1.0`). The editor's `-`/`+` buttons write this. |
| `hitbox` | **Optional.** Extra hit margin as a fraction of the button size, `0`–`0.5` (default `0`). Added on top of the built-in touch slop. |

Buttons that are not listed are placed automatically in a grid. Required buttons
(currently only `overflow`) are always added; if they are missing from the JSON
they fall back to their default position.

## Custom icons

The `texture` value is a normal texture name and is resolved like any other
texture, so:

* a texture pack can override it (`textures/<pack>/<name>`), and
* it falls back to `textures/base/pack/<name>`.

If the texture cannot be found, a warning is logged and the built-in default
icon for that button is used instead. Because the file is only a name, a texture
pack that wants to ship its own icon set has to provide the files too.

`touch_layout` is a **global client setting**, not a per-world one. A name that
only resolves inside one world (for example media shipped by a mod that is only
enabled there) breaks every other world: the button falls back to the default
icon and the log fills up with dummy-image warnings. Put custom icons in a
texture pack or in `textures/base/pack` instead of referring to mod media.

A texture pack can also simply replace the default file names
(`jump_btn.png`, `zoom.png`, `inventory_btn.png`, …) — that works without
touching `touch_layout` at all, and it is how this build ships its own skin.
Use the `texture` key when you want several icon sets, or want to change an
individual button only.

## Button names

`dig`, `place`, `jump`, `sneak`, `zoom`, `aux1`, `overflow`, `chat`,
`inventory`, `drop`, `exit`, `fly`, `fast`, `noclip`, `debug`, `camera`,
`range`, `minimap`, `toggle_chat`, `joystick_off`, `joystick_bg`,
`joystick_center`.

The toggle-chat button uses `texture` for its "chat hidden" state; the
"chat shown" state keeps the default `chat_show_btn.png`.

## Related settings

| Setting | Meaning |
|---|---|
| `touch_controls` | `auto` / `true` / `false` — whether the touch controls are shown. |
| `touch_interaction_style` | `tap` / `tap_crosshair` / `buttons_crosshair`. |
| `touchscreen_sensitivity`, `touchscreen_threshold` | Joystick feel. |
