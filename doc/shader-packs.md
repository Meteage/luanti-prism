# Shader packs

Shader packs add custom post-processing passes to the built-in
post-processing chain and/or material effects to the nodes or object shader.
They are written in GLSL and implemented in C++, so there are no Lua callbacks
in the render path. Material effects can be a full shader replacement, a GLSL
hook, constants from `pack.conf` (`nodes.uniform.*` /
`objects.uniform.*`), or a combination of these. A full replacement takes
precedence over a hook for the same shader.

The pack format has a version 2 with namespaced `pass.*` keys, pack-level
`uniform.*` constants, `param.*` editor metadata, `#include` support and
pack-local textures/LUTs. Existing version 1 packs keep working; version 1
keys emit one deprecation warning per pack and are mapped to the version 2
model. See [v2 format](#v2-format). Version 2 is still the Luanti-native
`pack.conf` format: Iris/OptiFine files are not loaded or emulated.

Post-processing passes can run in two modes:

- with `enable_post_processing = true`, packs run after the built-in chain
  (tone mapping, bloom, auto exposure, FXAA, ...);
- with `enable_post_processing = false`, only the pack passes run. This is
  cheaper and lets you use a pack without the built-in effects.

**Pack-only mode and antialiasing:** with `enable_post_processing = false`,
the pack-only path renders the 3D scene into an offscreen color and depth
target before running the pack passes. MSAA, SSAA and FXAA are handled by the
built-in post-processing chain and are therefore not applied in this mode; the
engine logs a warning. Enable post-processing if you need those antialiasing
modes together with a pack.

Material effects are independent of these modes and work with
`enable_post_processing` both on and off. A pack may have passes, one or both
full material replacements, one or both material hooks, material uniforms, or
any combination of these.

```ini
enable_post_processing = true
shader_pack = example
```

An empty `shader_pack` (the default) disables packs and leaves rendering
exactly as before. In the advanced settings menu the option is under
**Post Processing → Shader Pack**.

## Capability matrix

The matrix summarizes what a pack can use today. It describes the Luanti-native
format only; Iris/OptiFine files are never loaded or emulated.

| Capability | Status | Details |
|---|---|---|
| Post-processing passes | Implemented | Full-screen passes with version 2 `pass.<name>.*` keys (or version 1 `<name>.*`), per-pass `scale`, `stage`, clear/blend/depth/cull state and pack-level or pass-level uniforms. See `example`, `bloom` and `ssr`. |
| Named buffers | Implemented | `buffer.<name>` render targets with `scale`, `format`, `filter`, `wrap`, `clear` and `history`; passes read `buffer.<name>` and write one named target. See `bloom`, `ssao` and `taa`. |
| Scene G-buffer | Implemented (MRT) | `pass.<name>.inputs` accepts `normal`, `light` and `material`. The attachments are allocated only when a pass requests them and the driver exposes multiple render targets; otherwise the inputs fall back to the scene color. See `ssao`, `ssr` and `shadow-aware`. |
| Shadow map inputs | Implemented | `pass.<name>.inputs` accepts `shadow` and `shadowColor`; matching `shadowViewProj`, `shadowLightPosition`, `shadowMapResolution`, `shadowDistance` and `shadowBias` uniforms are provided. See `shadow-aware`. |
| Pack textures and LUTs | Implemented | `texture.<name>.file` loads an image inside the pack; `pass.<name>.textures` binds it after the regular inputs. A pass can use at most four texture units including its inputs. See `texture-demo`. |
| `#include` | Implemented | Pack-relative includes with recursion/size limits, cycle detection and `#line` mapping. See `include-demo`. |
| Parameters and metadata | Implemented | `uniform.*`, `pass.<name>.uniform.*`, material uniforms and `param.*` metadata for sliders, checkboxes, dropdowns and vector fields, with validation before Apply. See `typed-params`. |
| History and temporal data | Implemented | `buffer.<name>.history = true` allocates a previous-frame slot that is swapped at the end of the frame. `previousViewMatrix`, `previousProjectionMatrix`, `previousViewProjection` and `previousCameraPosition` provide reprojection state. See `taa` and `motion-blur`. |
| Pack-pass MRT outputs | Implemented | `pass.<name>.output` accepts up to four declared `buffer.<name>` targets with the same `scale`. The pass shader writes them with the `SHADERPACK_OUT0..3` macros; `scene` reads the first target. See [Pack-pass MRT outputs](#pack-pass-mrt-outputs). |
| Per-category programs | Implemented | `program.<category>.vertex`, `.fragment` and `.hook` replace or extend the built-in terrain, water, entity, wield, cloud, star/sky, selection, minimap and inventory shaders. `program.terrain`/`water` alias `nodes_shader`; `program.entities`/`wield` alias `object_shader`. See [Per-category programs](#per-category-programs). |
| Pre-3D `prepare` / `begin` stages | Implemented | Passes with `pass.<name>.stage = prepare` (or `begin`) run before the 3D scene, can read named buffers and pack textures, and must write a named buffer. See [Pre-3D stages](#pre-3d-stages). |
| Material textures | Implemented | `buffer.<name>.material = true` or `texture.<name>.material = true` exposes up to two images/generated buffers to all material shaders as `u_pack_texture` (unit 2) and `u_pack_texture2` (unit 3). See [Material textures](#material-textures). |
| Custom shadow programs | Not implemented | A pack can sample the engine shadow map but cannot replace the shadow rendering programs. |
| Iris/OptiFine format | Not supported | No `shaders.properties`, zip loading, Minecraft block/entity IDs, biomes or dimensions. |

## Selecting packs in the main menu

The main menu has a **Shader Packs** tab in the **Game** section. It lists
every pack found in the user and built-in directories, shows the active pack,
and lets you enable a pack with one click or disable shaders entirely with
**Disable shaders**. **Refresh** rescans both directories, and **Open folder**
opens (and creates, if needed) `<user>/shaderpacks/`.

Each card has an info button, and the active pack also has a **Details**
action. The details panel shows the format version, pass/buffer/texture/parameter
counts, the material texture targets with their texture units, and a pre-flight
check of `pack.conf`: missing shader or texture files,
undeclared buffer or texture references, invalid `format_version`, unknown
program categories and similar configuration mistakes. This check reads files
only; GLSL compilation still happens when the world is entered, so a pack can
pass the pre-flight view and still fail to compile.

The tab only scans when it is opened or refreshed. Pack changes are applied
when you enter a world, because the post-processing pipeline is created at
that point; you do not need to restart the engine.

## Adjusting pack parameters

If the active pack declares adjustable constants, the shader pack page shows a
**Parameters** action. Version 2 packs can describe each control with
`param.*` metadata; the editor then uses:

- sliders for `float` and `int` values (with `min`, `max` and `step` when
  provided),
- checkboxes for `bool` values,
- dropdowns for `enum` values,
- text fields for `vec2`, `vec3`, `vec4` and unclassified values.

The editor shows `label` when present and falls back to the uniform name. A
`description` is shown under the label when space allows and as a tooltip.
Without metadata, the control and range are inferred from the value as before.

The values in `pack.conf` are defaults. The editor stores user overrides in
`minetest.conf`, so built-in packs can be tuned without editing read-only
files:

```ini
shader_pack_override.<pack>.uniform.<name> = <value>
shader_pack_override.<pack>.nodes.<name> = <value>
shader_pack_override.<pack>.objects.<name> = <value>
shader_pack_override.<pack>.pass.<pass>.<name> = <value>
```

For example:

```ini
shader_pack_override.goldenhour.nodes.warmth = 0.6
shader_pack_override.goldenhour.pass.grade.strength = 0.7
shader_pack_override.typed-params.uniform.strength = 0.5
```

**Apply** validates the values before saving them. A bool must be `true` or
`false`, an int must be a 32-bit signed integer, a float must be finite, and
`vec2`/`vec3`/`vec4` must contain exactly 2, 3 or 4 numeric components. An
empty value removes the override and restores the `pack.conf` default. Invalid
values are not saved and the editor shows which parameters were rejected.
Changes take effect when you enter a world. **Reset** removes all overrides for
the active pack and restores its `pack.conf` defaults.

## Quality tiers

`shader_pack_quality` selects a global performance/quality hint. The setting is
`low`, `medium` (default) or `high`; the engine exposes it to every pack shader
as the integer uniform `shaderPackQuality`:

| `shader_pack_quality` | `shaderPackQuality` | Intended target |
|---|---|---|
| `low` | `0` | mobile/GLES and weak integrated GPUs; 1–2 cheap passes |
| `medium` | `1` | default; desktop integrated GPUs; 2–4 passes |
| `high` | `2` | discrete GPUs; full-resolution effects |

The engine only provides the tier; each pack decides what to do with it. The
bundled examples treat it as an upper bound, so user parameters can always
request less work, while the tier prevents the most expensive path on weaker
hardware:

| Example | Low (`0`) | Medium (`1`) | High (`2`) |
|---|---|---|---|
| `ssao` | 4 samples | 8 samples | 12 samples |
| `ssr` | 8 steps, 3x stride | 16 steps, 1.5x stride | 24 steps, 1x stride |
| `motion-blur` | 4 taps | 8 taps | 16 taps |
| `taa` | 3x3 clamp, 0.75x blend | 3x3 clamp, 0.9x blend | 5x5 clamp, full blend |
| `vista` | 4 AO samples, 1 bloom ring, 8 cloud steps | 8 AO samples, 3 bloom rings, 12 cloud steps | 12 AO samples, 5 bloom taps, 18 cloud steps |

`ssao` and `vista` have no AO sample-count parameter; their counts are selected
only by the tier. `vista` runs its AO and clouds at half resolution and bloom
at quarter resolution, so even the high tier stays an eleven-pass chain rather
than a full-resolution multi-effect stack.
For `ssr` and `motion-blur`, `steps` / `samples` remain lower user-selected
maxima, so a pack override such as
`shader_pack_override.ssr.uniform.steps = 12` still works. Lower tiers trade
detail for cost; they never disable correctness.

`shader_pack_gbuffer = auto|off|on` (default `auto`) controls the scene G-buffer
independently of the quality tier. `auto` allocates `normal`/`light`/`material`
when the active pack requests them and the driver exposes multiple render
targets. `on` still requires the pack to request them, and `off` forces the
color-only path even when a pack asks for them. See
[Android and OpenGL ES](#android-and-opengl-es).

Quality changes are applied when you enter a world; changing the setting does
not rebuild or hot-swap the active pack while you are playing. The G-buffer
setting is read when the pipeline is created.

## Directory layout

Packs are looked up by name, with user packs taking priority:

1. `<user>/shaderpacks/<name>/pack.conf`
2. `<share>/client/shaderpacks/<name>/pack.conf`

A pack directory contains `pack.conf` and its shader files, for example:

```
shaderpacks/example/
├── pack.conf
├── screen.vert
├── tint.frag
└── vignette.frag
```

The built-in examples are installed in
`<share>/client/shaderpacks/`:

- `example`: post-processing tint and vignette.
- `waterglow`: water-only Fresnel rim light and sparkle.
- `rimlight`: all nodes; useful for testing the node hook on land.
- `entityrim`: entities, players and wielded items; useful for testing the
  object hook.
- `terrainfull`: a full copy of the nodes shader with a warm tint.
- `goldenhour`: a showcase pack combining a cinematic post grade, matching
  node/object rim light, and adjustable uniforms.
- `typed-params`: a version 2 pack with typed pack-level and pass-level
  uniforms plus `param.*` metadata for sliders, a checkbox, a dropdown and a
  vector field.
- `include-demo`: a version 2 pack whose two passes share
  `lib/common.glsl` through `#include`.
- `texture-demo`: a version 2 pack that samples a pack-local checker texture
  in a pass.
- `ssao`: half-resolution screen-space ambient occlusion from `depth` and the
  `normal` G-buffer, with a blur buffer and a full-resolution composite.
- `dof`: half-resolution depth-of-field blur with focus distance, range and
  strength parameters.
- `shadow-aware`: reads the scene `shadow` map plus `depth`/`normal` and
  applies an additional shadow-map-guided darkening. See
  [Screen-space effect examples](#screen-space-effect-examples) for the
  approximation and limitations.
- `bloom`: a custom threshold → downsample → separable blur → composite bloom
  chain built from named buffers at half and quarter resolution.
- `ssr`: a conservative screen-space reflection raymarch from `scene`, `depth`
  and `normal`, with depth/normal validation and edge fade. See
  [Screen-space effect examples](#screen-space-effect-examples) for the
  limitations.
- `motion-blur`: a screen-space camera motion blur that reconstructs world
  position from `depth` and reprojects it with `previousViewProjection`. It has
  no per-object motion vectors; see
  [Screen-space effect examples](#screen-space-effect-examples).
- `taa`: temporal smoothing with a `history.frame` buffer, previous-frame
  reprojection and a neighborhood clamp. It is not jittered TAA; see
  [Screen-space effect examples](#screen-space-effect-examples).
- `vista`: a complete high-quality look that combines depth-only SSAO, soft
  bloom, filmic grading, split-toned warmth, atmospheric haze and a vignette.
  It deliberately avoids the scene G-buffer, so MSAA/SSAA stay enabled and the
  pack also works on drivers without MRT. It also hides the engine's box cloud
  mesh and renders a half-resolution volumetric cloud layer from the depth
  buffer instead.
- `photon`: a Photon-inspired look. Sky pixels (depth at the far plane) are
  replaced by a procedural atmosphere rebuilt from the camera ray: horizon to
  zenith gradient, twilight band, sun and moon discs with glow, and stars at
  night. The pack also chains depth-only SSAO, soft bloom, volumetric clouds
  sun shafts accumulated toward the sun through cloud gaps, and a filmic
  split-tone grade, so it stays MSAA-friendly and works on drivers without
  MRT. The engine sky dome and its sun/moon quads are intentionally
  overdrawn.
- `preglow`: a pre-3D example. Two `prepare` passes generate a procedural
  light halo (`buffer.glow`, unit 2) and a tileable pattern
  (`buffer.pattern`, unit 3) before the scene; the node/object/cloud hooks
  sample them through `u_pack_texture` / `u_pack_texture2`. It has no post-3D
  passes, so the visible effect is entirely produced by the material shaders.

The advanced examples, their cost and limitations at a glance:

| Pack | G-buffer | Passes / buffers | Quality behavior | Main limitation |
|---|---|---|---|---|
| `ssao` | `normal` | 3 passes, 1/2-res AO and blur | 4/8/12 samples | Half-resolution approximation; needs MRT; no sky/transparent normals |
| `ssr` | `normal` | 1 full-res pass | 8/16/24 steps with wider low-tier stride | Screen-space only; off-screen/occluded geometry cannot reflect |
| `motion-blur` | none | 1 full-res pass | 4/8/16 taps | Camera motion only; no per-object motion vectors |
| `photon` | none | 14 passes, AO + bloom + cloud + shaft buffers | Fixed sample counts | Sky/moon are procedural; no SSR or PBR water |
| `taa` | none | 2 full-res passes, full-res history | 3x3/3x3/5x5 clamp and blend scaling | Temporal smoothing, not jittered TAA antialiasing; can ghost |
| `bloom` | none | 4 passes, 1/2 and 1/4-res buffers | fixed pass count | LDR threshold/blur, not physical glare |
| `dof` | none | 2 passes, 1/2-res blur | fixed tap count | Single focus distance, no autofocus or true bokeh |
| `vista` | none | 11 passes, 1/2-res AO/clouds/shadows, 1/4-res bloom | 4/8/12 AO samples, 1/3/5 bloom rings, 8/12/18 low + 4/6/8 high cloud steps | Depth-only AO and two volumetric cloud layers with soft screen-space cloud shadows |

Copy one to `<user>/shaderpacks/` to modify it.

`waterglow` has no passes:

```
shaderpacks/waterglow/
├── pack.conf
└── water.frag
```

`entityrim` also has no passes and only an object hook:

```
shaderpacks/entityrim/
├── pack.conf
└── entity.frag
```

`terrainfull` has no passes and replaces the complete nodes shader:

```
shaderpacks/terrainfull/
├── pack.conf
├── nodes.vert
└── nodes.frag
```

`typed-params` uses version 2 pass keys and metadata-driven parameters:

```
shaderpacks/typed-params/
├── pack.conf
├── screen.vert
└── grade.frag
```

`include-demo` keeps shared GLSL in a subdirectory:

```
shaderpacks/include-demo/
├── pack.conf
├── screen.vert
├── warm.frag
├── vignette.frag
└── lib/
    └── common.glsl
```

`texture-demo` keeps its image in a subdirectory and binds it in a pass:

```
shaderpacks/texture-demo/
├── pack.conf
├── screen.vert
├── preview.frag
└── textures/
    └── checker.png
```

The screen-space examples use named half-resolution buffers and a small
`screen.vert` shared by every pass:

```
shaderpacks/ssao/
├── pack.conf
├── screen.vert
├── ao.frag          # depth + normal -> buffer.ao (1/2)
├── blur.frag        # buffer.ao -> buffer.ao_blur (1/2)
└── composite.frag   # original + depth + buffer.ao_blur -> screen

shaderpacks/dof/
├── pack.conf
├── screen.vert
├── blur.frag        # scene + depth -> buffer.dof (1/2)
└── composite.frag   # original + depth + buffer.dof -> screen

shaderpacks/shadow-aware/
├── pack.conf
├── screen.vert
└── shadow.frag      # scene + depth + shadow + normal -> screen

shaderpacks/bloom/
├── pack.conf
├── screen.vert
├── extract.frag     # scene -> buffer.bright (1/2)
├── blur.frag        # bright/blur1 -> buffer.blur1/blur2 (1/4, used twice)
└── composite.frag   # original + buffer.blur2 -> screen

shaderpacks/ssr/
├── pack.conf
├── screen.vert
└── ssr.frag         # scene + depth + normal -> screen

shaderpacks/motion-blur/
├── pack.conf
├── screen.vert
└── blur.frag        # scene + depth + previousViewProjection -> screen

shaderpacks/taa/
├── pack.conf
├── screen.vert
├── taa.frag         # scene + depth + history.frame -> buffer.frame
└── present.frag     # current buffer.frame slot -> screen
```

## File encoding

`pack.conf` and all GLSL files should be saved as UTF-8 without a byte order
mark (BOM). The loader strips a leading UTF-8 BOM, so a BOM no longer breaks
the first key or shader compilation, but avoiding it keeps the files portable
to other tools. LF line endings are recommended.

## pack.conf

The file uses flat `key = value` lines. Comments start with `#`.

```ini
passes = tint, vignette

tint.vertex = screen.vert
tint.fragment = tint.frag
tint.scale = 1.0
tint.inputs = scene

vignette.vertex = screen.vert
vignette.fragment = vignette.frag
vignette.scale = 1.0
vignette.inputs = scene
vignette.uniform.strength = 0.7
```

- `passes`: optional comma-separated list of pass names, executed in order.
  A pack must have passes, a full material replacement
  (`nodes.vertex`/`nodes.fragment`, `objects.vertex`/`objects.fragment` or
  `program.<category>.*`), a material hook (`nodes.fragment_hook`,
  `objects.fragment_hook` or `program.<category>.hook`), or a material
  uniform (`nodes.uniform.*` and/or `objects.uniform.*`).
- `nodes.vertex`, `nodes.fragment`: optional GLSL file names inside the pack
  directory that replace the built-in nodes shader. See
  [Full material replacement](#full-material-replacement) below.
- `objects.vertex`, `objects.fragment`: optional GLSL file names inside the
  pack directory that replace the built-in object shader. See
  [Full material replacement](#full-material-replacement) below.
- `nodes.fragment_hook`: optional GLSL file name inside the pack directory.
  Ignored with a warning when a full nodes replacement is active. See
  [Material hooks](#material-hooks) below.
- `objects.fragment_hook`: optional GLSL file name inside the pack directory
  for the object shader. Ignored with a warning when a full object replacement
  is active. See [Material hooks](#material-hooks) below.
- `program.<category>.vertex`, `.fragment`, `.hook`: optional GLSL file names
  that replace or extend a built-in shader by category. The legacy
  `nodes.*` / `objects.*` keys are aliases for `program.terrain` (or
  `program.nodes`) and `program.entities` (or `program.objects`). See
  [Per-category programs](#per-category-programs) below.
- `nodes.uniform.<name>`, `objects.uniform.<name>`: optional material
  constants. The value is exposed to the nodes or object shader as
  `u_<name>`. Supported types are float (`0.7`), int (`4`), bool (`true`),
  vec2 (`0.5, 0.5`), vec3 (`1.0, 0.8, 0.6`) and vec4 (`1, 0.8, 0.6, 1`).
  Parentheses around vectors are allowed. If the GLSL source declares the
  uniform, its declared type takes precedence over the literal text. See
  [Material uniforms](#material-uniforms) below.
- `<pass>.vertex`, `<pass>.fragment`: shader file names inside the pack
  directory. Both are required.
- `<pass>.scale`: output size relative to the screen, from `0.25` to `1.0`.
  Defaults to `1.0`.
- `<pass>.inputs`: comma-separated list of inputs. `scene` is the previous
  pass output (or the built-in final image for the first pass); `original` is
  always the built-in final image from before any pack pass; `depth` is the
  scene depth texture; `shadow` is the shadow map (`shadowColor` the colored
  shadow map when colored shadows are enabled). Defaults to `scene`.

Use `original` when a later pass needs the unmodified image, for example to mix
a blurred copy back over the sharp scene.
- `<pass>.uniform.<name>`: a constant uniform. The value is exposed to GLSL as
  `u_<name>`. Supported types are float (`0.7`), int (`4`), bool (`true`),
  vec2 (`0.5, 0.5`), vec3 (`1.0, 0.8, 0.6`) and vec4 (`1, 0.8, 0.6, 1`).
  Parentheses around vectors are allowed. If the pass fragment shader declares
  the uniform, its declared type takes precedence over the literal text (so
  `= 1` works for a `uniform float`).

Passes ping-pong between two internal textures. If passes sharing the same
output texture request different scales, the first one wins and a warning is
logged.

## v2 format

`format_version = 2` marks a pack as version 2. The key is optional. Without
it a pack is treated as version 1, unless it uses a version 2 key; in that case
the loader treats it as version 2 and logs a warning, so setting the key
explicitly is recommended. When both a version 2 key and a version 1 key
describe the same setting, the version 2 key wins. Version 1 keys keep working
and only log a deprecation warning once per pack; they are not rejected.

Version 2 builds on the same pipeline: a full-screen pass list in `passes`, the
existing ping-pong textures, and the existing material hooks and replacements.
It adds named buffers, pass render controls, stage ordering inside the pack
chain, pack-local textures, a scene G-buffer (`normal` / `light` /
`material`) and multi-target pack outputs. A pass may write one target or, with
`pass.<name>.output = buffer.a, buffer.b`, up to four targets through MRT. The
tables below mark what is usable today.

### Version key

| Key | Value | Status |
|---|---|---|
| `format_version` | `2` | Optional; missing means version 1, or version 2 with a warning when v2 keys are used. |

### Pass keys

| Key | Value | Status |
|---|---|---|
| `passes` | `name, name, ...` | Implemented. Shared with v1. |
| `pass.<name>.vertex` | GLSL file | Implemented. |
| `pass.<name>.fragment` | GLSL file | Implemented. |
| `pass.<name>.scale` | number, `0.25` to `1.0` | Implemented. |
| `pass.<name>.inputs` | comma-separated inputs | Implemented for `scene`, `original`, `depth`, `normal`, `light`, `material`, `shadow`, `shadowColor`, `buffer.<name>` and `history.<name>`. |
| `pass.<name>.stage` | `prepare`, `begin`, `deferred`, `composite`, `final`, `end` | Implemented. `prepare`/`begin` run before the 3D scene (see [Pre-3D stages](#pre-3d-stages)); the other stages run after `second_stage` in the listed order. |
| `pass.<name>.clear` | `true` / `false` | Implemented. |
| `pass.<name>.blend` | `off`, `alpha`, `add` | Implemented. |
| `pass.<name>.depth_test` | `off`, `less`, `lequal` | Implemented. |
| `pass.<name>.depth_write` | `true` / `false` | Implemented. |
| `pass.<name>.cull` | `off`, `back`, `front` | Implemented. |
| `pass.<name>.output` | `buffer.<name>` or a comma-separated list | Implemented. One or up to four declared buffers; every output of a pass must have the same `scale`. See [Pack-pass MRT outputs](#pack-pass-mrt-outputs). |
| `pass.<name>.textures` | comma-separated texture names | Implemented. Textures are bound to the units after `pass.<name>.inputs`. |
| `pass.<name>.uniform.<name>` | constant value | Implemented. |

If `passes` is omitted, pass names are collected from the
`pass.<name>.vertex` / `pass.<name>.fragment` keys and run in alphabetical
order, because the config file has no ordering information.

Besides the built-in inputs, `buffer.<name>` reads a named buffer and
`history.<name>` explicitly reads its previous-frame slot. Passes without a
`pass.<name>.output` use the existing ping-pong textures.

### Scene G-buffer inputs

`pass.<name>.inputs = normal` (or `light` / `material`) makes the engine render
the 3D scene into extra MRT attachments. They are allocated only when at least
one pass requests them; packs that do not use them pay no extra cost.

- `normal`: **world-space** interpolated normal encoded as
  `normal * 0.5 + 0.5` in RGB, A = 1. Sampled with nearest filtering. The
  built-in shaders pass the vertex normal through without a view transform, so
  rotate it with `viewMatrix` before using it with view-space positions, or
  leave it in world space for light-direction dot products.
- `light`: `dayLight` clamped to `[0, 1]` in RGB, A = 1.
- `material`: `MATERIAL_TYPE / 255.0` in R, other channels 0, A = 1.

The depth input is the raw non-linear OpenGL depth buffer (1.0 is the far
plane). Perspective shaders can convert it to a view-space distance with the
`near` and `far` uniforms:

```glsl
float z = depth * 2.0 - 1.0;
float view_distance = (2.0 * near * far) /
		(far + near - z * (far - near));
```

The G-buffer requires the driver to advertise multiple render targets and a
compatibility-profile GLSL path (`gl_FragData`). On unsupported drivers the
engine logs a warning and the pass reads the scene color instead. MSAA/SSAA are
disabled for a pack that uses the G-buffer in this phase; FXAA and the other
post-processing steps still work. The G-buffer carries no shadow term and no
G-buffer output for sky/cloud/particle shaders, so composite effects should use
depth to reject the sky and sample the `shadow` input when they need shadows.

### Pack-pass MRT outputs

A post-processing pass can write several declared buffers at once:

```ini
buffer.a.scale = 1.0
buffer.b.scale = 1.0
pass.gen.output = buffer.a, buffer.b
pass.gen.fragment = gen.frag
```

Rules:

- `pass.<name>.output` accepts one to four buffers. Every name must be a
  declared `buffer.<name>`; the implicit scene G-buffer names (`color`,
  `normal`, `light`, `material`, `depth`, `shadow`, `history`) are not valid
  pack outputs. Undeclared names, duplicates and more than four entries reject
  the pack with a clear error.
- All outputs of one pass must have the same `buffer.<name>.scale`; the
  framebuffer attachments must have identical dimensions. Different `format`,
  `filter` and `wrap` values are allowed. A mismatch rejects the pass.
- `pass.<name>.clear` clears **all** attachments of the framebuffer. Without
  an explicit pass-level value, the first output's `buffer.<name>.clear`
  default is used.
- After the pass, `scene` (and the internal "current" texture) refers to the
  **first** output. Later passes read the other attachments through
  `buffer.<name>` inputs:

```ini
pass.composite.inputs = buffer.a, buffer.b
pass.composite.fragment = composite.frag
```

- A `history = true` buffer that is written as any of the outputs is swapped
  at the end of the frame, exactly like a single-output pass.
- A multi-output pass is a named-output pass. If it is the last pass, the
  engine does not replace the caller's final target with it and logs the same
  "last pass writes to a named buffer" warning as for single named outputs.
- Single-output passes are unchanged and keep using `gl_FragColor` /
  `outFragColor` without MRT macros.

#### MRT shader convention

A pass with two or more outputs receives the shader constant
`SHADERPACK_MRT_OUTPUTS = N`. Use the portable macros instead of writing
`gl_FragColor` or `gl_FragData` directly:

```glsl
CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	SHADERPACK_OUT0 = vec4(1.0, 0.0, 0.0, 1.0);
	SHADERPACK_OUT1 = vec4(0.0, 1.0, 0.0, 1.0);
}
```

| Macro | GLSL 3 (`#version 300 es`) | GLSL 1.5 compatibility / legacy |
|---|---|---|
| `SHADERPACK_OUT0` | `outFragColor` | `gl_FragData[0]` |
| `SHADERPACK_OUT1` | `outFragData1` | `gl_FragData[1]` |
| `SHADERPACK_OUT2` | `outFragData2` | `gl_FragData[2]` |
| `SHADERPACK_OUT3` | `outFragData3` | `gl_FragData[3]` |

The macros are only defined when `SHADERPACK_MRT_OUTPUTS >= 2`. Do not mix
`gl_FragColor` and `gl_FragData` in the same shader: some drivers reject it.
Single-output shaders keep using `gl_FragColor` (which is aliased to
`outFragColor` on GLSL 3) and should not use the macros.

This pack-output MRT path is separate from the **scene G-buffer** described
above. The G-buffer attachments are written by the built-in node/object
material shaders (`ENABLE_GBUFFER`) and are read through `normal`, `light` and
`material` inputs; pack passes cannot write them. Conversely, pack-output MRT
never enables `ENABLE_GBUFFER` and never changes the 3D scene target.

### Pre-3D stages

`pass.<name>.stage = prepare` (or `begin`) makes a pass run **before** the 3D
scene is drawn. This is the only way a pack can produce data that the scene
itself uses: the pass writes a named buffer, and the material shaders sample
it while the terrain and entities are drawn (see [Material
texture](#material-texture)). Typical uses are procedural sky/light LUTs,
noise or dither maps, a wind field, or a coarse depth/height buffer.

```ini
passes = glow

pass.glow.vertex = screen.vert
pass.glow.fragment = glow.frag
pass.glow.stage = prepare
pass.glow.output = buffer.glow

buffer.glow.scale = 0.5
buffer.glow.format = rgba8
buffer.glow.material = true
```

Rules for pre-3D passes:

- They must write a named buffer with `pass.<name>.output`. Without an output
  the pass would draw into no target (the scene would immediately overwrite
  the screen), so the pack is rejected with an error. Ping-pong outputs are
  not used for this stage.
- Only `buffer.<name>` / `history.<name>` inputs and `pass.<name>.textures`
  are available. `scene`, `original`, `depth`, `normal`, `light`, `material`,
  `shadow` and `shadowColor` do not exist yet; they bind the previous prepare
  pass's output instead and the pack logs one warning per pass.
- `scene` in a pre-3D pass means "the output of the previous prepare pass".
  The first such pass has no `scene` texture; use its own uniforms instead.
- Ordering: `prepare` passes run first (in the configured order), then
  `begin` passes, then the scene. The usual `passes` list order is preserved
  within a stage.
- `clear`, `blend`, `depth_test`, `depth_write`, `cull`, `scale`, pack-level
  uniforms and `pass.<name>.uniform.*` work exactly as for post-3D passes.
- The buffers written here live in the same `TextureBuffer` as the post-3D
  passes, so a `final`/`composite` pass can read them directly, and a
  `history = true` buffer is swapped once at the end of the frame.
- A pack may consist only of pre-3D passes. In that case the scene is still
  drawn as usual (no post-processing chain is added), and the only visible
  effect comes from material shaders sampling the generated buffer.

The pre-3D stage also runs when `enable_post_processing = false`; the pack's
buffers are created and filled before the scene in both modes.

### Material textures

The material shaders can sample up to **two** pack textures or generated
buffers through uniforms that are always declared for those shaders:

| Uniform | Type | Meaning |
|---|---|---|
| `u_pack_texture` | `sampler2D` | First target, bound to texture unit 2. |
| `u_pack_texture_size` | `vec2` | Pixel size of the first target. |
| `u_pack_texture2` | `sampler2D` | Second target, bound to texture unit 3. |
| `u_pack_texture2_size` | `vec2` | Pixel size of the second target. |

Expose a texture or a buffer with one key:

```ini
# an image shipped with the pack
texture.lightlut.file = lightlut.png
texture.lightlut.material = true

# or a buffer generated by a pass
buffer.glow.scale = 0.5
buffer.glow.material = true
```

- Buffers are assigned first, in sorted name order, then textures: the first
  target goes to unit 2, the second to unit 3. A pack may expose at most two
  targets; extra declarations are ignored with a warning.
- **Unit 3 holds the shadow map when `enable_dynamic_shadows` is on.** In that
  case only one target is exposed and the pack logs a warning, because binding
  a pack texture there would break shadow sampling. Turn shadows off (or use a
  single target) to use both slots.
- For a buffer, the binding is refreshed once per frame before the scene, so
  material shaders always see the buffer generated in the same frame. A buffer
  written by a post-3D pass is one frame behind, because it is filled after
  the scene.
- Unit 0 holds the node/entity texture and unit 1 the crack overlay. If the
  driver has fewer than three texture units the binding is skipped and the
  engine logs one warning; the shaders then sample an empty texture.
- Sampling is available to material hooks and full material replacements of
  every built-in material shader: `nodes_shader` (terrain, water, nodes),
  `object_shader` (entities, wield), `cloud_shader`, `stars_shader`
  (stars/sky), `selection_shader`, `minimap_shader` and `inventory_shader`.
  Pass and post-processing shaders never declare the uniforms.
- The sky dome itself is drawn with a fixed-function coloured quad, so
  `program.stars`/`program.sky` hooks only affect the star layer (see
  [Per-category programs](#per-category-programs)).
- The sampler is screen-agnostic: use `u_pack_texture_size` to convert
  `gl_FragCoord.xy` into UVs for a full-resolution prepare buffer, or use
  world/node UVs for a tileable LUT.
- The texture is a plain 2D texture; no filtering or wrap mode is applied by
  the engine, so `buffer.<name>.filter`/`wrap` and `texture.<name>*` have no
  effect on the material binding. Add an explicit LUT sampler in the hook if
  you need different filtering.

Example hook for a node shader (the `preglow` pack ships a complete version):

```glsl
uniform float u_glow;

vec2 pack_uv = gl_FragCoord.xy / max(u_pack_texture_size, vec2(1.0));
vec3 glow = texture2D(u_pack_texture, pack_uv).rgb;
col.rgb += glow * clamp(u_glow, 0.0, 2.0);
```

### Shadow map inputs

`pass.<name>.inputs = scene, shadow` binds the shadow renderer's merged shadow
map to the second input, so a pass samples it with the usual texture unit
(`texture1` here) like any other input. `shadow` is sampled with nearest
filtering; no bilinear filtering is applied. The texture is the same data the
built-in material shaders sample (`ShadowMapSampler`): a 2D shadow map where
the red channel is the stored depth. The shadow map is owned by the shadow
renderer, not by the pack pipeline, so it is not allocated for packs that do
not request it.

The engine provides the matching per-frame uniforms to pass shaders:
`shadowViewProj` (`mat4`), `shadowLightPosition` (`vec3`),
`shadowMapResolution` (`float`), `shadowDistance` (`float`) and `shadowBias`
(`float`). When shadows are disabled or unsupported, including at night when
the shadow renderer temporarily deactivates, the slot points at the scene
color and the engine logs a warning once per pack; passes keep running instead
of sampling an unallocated texture.

`shadowColor` is available when `shadow_map_color = true` and exposes the
separate colored shadow map; with colored shadows off it falls back to the
regular `shadow` map. Requests for `shadow` or `shadowColor` do not allocate a
render target and do not change the scene G-buffer requirements.

### Screen-space effect examples

The `ssao`, `dof`, `shadow-aware`, `bloom`, `ssr`, `motion-blur`, `taa` and
`vista` packs demonstrate the depth, normal, shadow and previous-frame inputs
plus multi-resolution named buffers and history. All use
`format_version = 2`, a shared `screen.vert`, and named buffers where that
keeps the cost down. They work with `enable_post_processing` on and off.
`bloom`, `dof`, `motion-blur`, `taa` and `vista` do not read the scene
G-buffer; `ssao`, `ssr` and `shadow-aware` do.

#### `ssao`

Passes and buffers:

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `ao` | `depth, normal` | `buffer.ao` (scale 0.5) | Reconstructs view-space positions with `projectionInverse`, rotates the world-space normal with `viewMatrix`, and tests a small hemisphere of samples. |
| `blur` | `buffer.ao` | `buffer.ao_blur` (scale 0.5) | 3x3 box blur. |
| `composite` | `original, depth, buffer.ao_blur` | screen | Multiplies the untouched scene by the blurred AO term. `original` is used because the previous pass wrote a named buffer, not the ping-pong chain. |

Parameters: `strength` (0..1), `radius` (sampling radius in nodes; 1 node =
10 engine units) and `bias` (view-space depth bias in engine units). The depth
is reconstructed with `projectionInverse`; `projectionMatrix` projects the
samples back to the screen. `depth >= 0.99999` is treated as sky and left
unoccluded. The sample count is selected by `shader_pack_quality`: 4 (low),
8 (medium) or 12 (high).

Limitations: this is a half-resolution, 4/8/12-sample (by quality tier)
depth/normal SSAO approximation. It is not a full hemisphere ray tracer; thin
geometry and very grazing surfaces can produce halos or speckle, and the blur is
deliberately small for mobile GPUs. The pack uses the `normal` G-buffer, so
MSAA/SSAA are disabled for it. The G-buffer has no sky/cloud/particle normals;
those pixels are rejected by depth.

#### `dof`

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `blur` | `scene, depth` | `buffer.dof` (scale 0.5) | 3x3, 9-tap depth-aware blur at half resolution. Taps across large linear-depth discontinuities are weighted down. |
| `composite` | `original, depth, buffer.dof` | screen | Blends the sharp scene and the half-resolution blur with a circle-of-confusion term. |

Parameters: `strength` (0..1), `focus` (focus distance in nodes), `focus_range`
(distance in nodes over which the blur ramps up) and `blur_radius` (tap spacing
in scene pixels). `near`/`far` are used to linearize depth before the depth
comparison.

Limitations: the focus distance is a single value, there is no autofocus, and
the blur is a cheap 9-tap approximation rather than a physically correct
bokeh. The sky is left sharp. The buffer is half resolution, so very bright
thin features can bleed slightly. Sharp/depth-discontinuous edges can show a
small halo.

#### `shadow-aware`

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `shadow` | `scene, depth, shadow, normal` | screen | Reconstructs a world-relative position, projects it with `shadowViewProj`, and samples the engine shadow map. |

Parameters: `strength` (0..1), `softness` (PCF radius in shadow-map texels) and
`bias` (shadow depth bias). The shader uses `shadowLightPosition` together with
the G-buffer normal to limit the extra darkening to light-facing surfaces,
uses `shadowDistance` to skip fragments outside the shadow map range, and uses
`shadowBias` as the engine Z perspective scale in the shadow lookup.

**Approximation and limitations.** The engine's shadow pass applies a
perspective distortion to the light-space coordinates and scales Z. The Z
scale is available as `shadowBias`; the XY bias constant (`0.8`) is not exposed
as a pack uniform, so this example hardcodes the engine default. It also
reconstructs the shadow camera's `CameraPos` from `cameraPosition`,
`cameraOffset`, `near` and the view direction. It is therefore a best-effort
lookup, not a guarantee of being pixel-identical to the built-in material
shadows. Foliage and thin geometry
can show shadow acne; raise `bias` or lower `strength` to reduce it. The
built-in materials already apply their own shadows, so this pass reinforces and
extends shadows rather than replacing the shadow renderer. With shadows off,
the engine binds the scene color to the `shadow` input and logs one warning;
the shader detects `shadowMapResolution <= 0` and leaves the image unchanged.

The `ssr`, `ssao` and `shadow-aware` packs request the `normal` G-buffer, so
MSAA/SSAA are disabled while one of them is active. All depth-based examples
reject sky pixels with the depth test; the G-buffer does not provide normals
for sky, clouds or particles. `bloom`, `dof`, `motion-blur` and `taa` do not
use the G-buffer and do not disable antialiasing.

#### `bloom`

A four-pass custom bloom chain built entirely from named buffers. It does not
read the scene G-buffer, so it also works on drivers without MRT as long as
render-to-texture is available.

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `extract` | `scene` | `buffer.bright` (scale 0.5) | Soft-knee luminance threshold. Keeps only pixels above `threshold`. |
| `blur_h` | `buffer.bright` | `buffer.blur1` (scale 0.25) | 9-tap separable horizontal blur; also downsamples the chain to one quarter resolution. |
| `blur_v` | `buffer.blur1` | `buffer.blur2` (scale 0.25) | 9-tap vertical blur. |
| `composite` | `original, buffer.blur2` | screen | Adds the blurred bright buffer to the untouched scene. `original` is used because the previous passes wrote named buffers. |

Parameters: `threshold` (luminance cutoff), `strength` (amount added back) and
`radius` (tap-spacing multiplier). The same `blur.frag` is used by both blur
passes; a pass-scoped `direction` uniform selects the axis, and `texelSize0`
follows the input buffer resolution. The buffers are RGBA8 to stay cheap on
mobile GPUs.

Limitations: this is a threshold-and-blur (LDR) bloom approximation, not a
physically based glare model. Bright and blur buffers are RGBA8, so values above
1.0 clamp, and only brightness that is already present in the input image can
bloom. There are no lens dirt, anamorphic streaks or depth-aware rejection, so
very bright thin geometry can bleed across a depth edge. With
`enable_post_processing = true` the built-in bloom and this custom bloom stack;
disable one of them if the result is too strong. The quarter-resolution blur is
deliberately cheap and can look soft or blocky on very large displays.

#### `vista`

A complete, coherent look rather than a single-effect demo. It uses only the
depth buffer, the untouched scene and the per-frame sun/sky uniforms, so it
keeps MSAA/SSAA enabled and does not request the scene G-buffer.

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `ao` | `depth` | `buffer.ao` (scale 0.5) | Reconstructs view-space normals from neighboring depth taps, then tests a 4/8/12-sample hemisphere (low/medium/high). |
| `ao_blur` | `buffer.ao, depth` | `buffer.ao_blur` (scale 0.5) | 3x3 blur weighted by linear-depth similarity, so occlusion does not bleed across silhouettes. |
| `extract` | `original` | `buffer.bright` (scale 0.5) | Soft-knee luminance threshold for bloom. `original` is used because the AO passes wrote named buffers. |
| `blur_h` | `buffer.bright` | `buffer.bloom1` (scale 0.25) | Separable Gaussian; the quality tier selects the tap count (1/3/5 rings). |
| `blur_v` | `buffer.bloom1` | `buffer.bloom2` (scale 0.25) | Vertical pass with the same quality-scaled kernel. |
| `composite` | `original, depth, buffer.ao_blur, buffer.bloom2` | `buffer.graded` (scale 1.0) | AO, optional haze (only when engine fog is off), bloom, rain desaturation, exposure, filmic shoulder, contrast, saturation, split-tone warmth, vignette and one-step dither. |
| `cloud_layer` | `depth` | `buffer.cloud` (scale 0.5) | Raymarches two cloud slabs: a low cumulus deck and a thin upper layer, each with a 3D value-noise density field and a slow 2D coverage mask. Renders at half resolution and fades out at `cloud_max_distance`. |
| `cloud_blur` | `buffer.cloud` | `buffer.cloud_blur` (scale 0.5) | 3x3 blur of cloud color/alpha; removes isolated grazing-angle samples before upscaling. |
| `cloud_shadow` | `depth` | `buffer.cloud_shadow` (scale 0.5) | Marches a short sun-ward ray from each terrain pixel through the lower cloud layer; stores a soft visibility factor. |
| `cloud_shadow_blur` | `buffer.cloud_shadow` | `buffer.cloud_shadow_blur` (scale 0.5) | 5x5 box blur that removes the residual march/dither pattern from the half-resolution shadow buffer. |
| `cloud_composite` | `buffer.graded, buffer.cloud_blur, buffer.cloud_shadow_blur, depth` | screen | Applies cloud shadows, adds a sun disc/glow on sky pixels, then upsamples and composites the cloud layer over the graded scene. |

Parameters are grouped in the main-menu editor: `ao_strength`, `ao_radius`,
`ao_bias`, `bloom_threshold`, `bloom_strength`, `bloom_radius`, `exposure`,
`contrast`, `saturation`, `warmth`, `filmic`, `vignette`, `haze_strength`,
`haze_density` and the cloud parameters (`cloud_altitude`, `cloud_thickness`,
`cloud_coverage`, `cloud_density`, `cloud_extinction`, `cloud_brightness`,
`cloud_light_absorption`, `cloud_noise_scale`, `cloud_speed`,
`cloud_max_distance`, `cloud_clustering`, `cloud_shadow_strength`,
`cloud_high_altitude`, `cloud_high_thickness`, `cloud_high_coverage`,
`cloud_high_density`, `cloud_high_noise_scale`, `cloud_high_speed`).

Quality tiers:

- low: 4 AO samples, one bloom ring, 8 low + 4 high cloud steps, 4 cloud shadow steps, 2 light steps, 2 noise octaves.
- medium: 8 AO samples, three bloom rings, 12 low + 6 high cloud steps, 6 shadow steps, 3 light steps, 3 octaves.
- high: 12 AO samples, five bloom taps, 18 low + 8 high cloud steps, 8 shadow steps, 4 light steps, 4 octaves.

Limitations: the ambient occlusion is depth-only, so it is an approximation of
the `ssao` pack: normal reconstruction rejects sky-adjacent axes, but thin
geometry and very grazing surfaces can still show halos; the depth-aware blur
keeps this small. Bloom is LDR threshold-and-blur, not physical glare, and the
1/4-resolution buffers can look soft on very large displays. The engine's
material fog is already present in `original`, so the optional distance haze is
skipped whenever `fogDistance > 0`; it only runs when the game has fog disabled.
The filmic shoulder is a soft highlight curve, not a full HDR tone mapper; it
works with the built-in tone mapping both on and off, but avoid stacking it with
a second strong filmic grade.

Vista replaces Luanti's box cloud mesh with a volumetric raymarched layer.
`program.clouds.fragment` is a fragment-only override that discards the engine
cloud mesh, so the old box faces never reach the scene. `cloud_layer` intersects
the camera ray with a slab at `cloud_altitude` + `cloud_thickness`, marches 3D
value noise at 8/12/18 steps depending on the quality tier, and lights each
sample with 2/3/4 steps toward the sun. The result is stored at half resolution,
blurred once to remove grazing-angle samples, and composited by
`cloud_composite`. Each layer fades out at `cloud_max_distance` (default 800
nodes) so the raymarch cutoff does not leave a sparkling horizon edge. There are
two layers: a main cumulus deck and a thin high layer. The lower layer also
casts a soft screen-space cloud shadow onto terrain (`cloud_shadow`). This is
not a full weather system: the shadow is a short sun-ray approximation without a
dedicated cloud shadow map, and there is no lightning. The engine's
`cloud_height` setting only affects the now-hidden box mesh; set the pack's
`cloud_altitude` and `cloud_high_altitude` to match the altitudes you want. Very
low quality tiers use fewer steps and may show some temporal shimmer in thin
cloud edges.

#### `ssr`

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `ssr` | `scene, depth, normal` | screen | Reconstructs the view-space position, reflects the view ray around the normal, and marches it through the depth buffer with 8/16/24 steps depending on the quality tier. |

Parameters: `strength` (0..1 maximum reflection contribution), `steps` (4..24
depth-buffer samples), `thickness` (how close the ray must pass to a surface to
count as a hit, in nodes) and `max_distance` (ray length in nodes). The engine
quality tier caps `steps` at 8 (low), 16 (medium) or 24 (high) and widens the
step stride for the lower tiers so all tiers cover a similar ray distance. A
user override below the cap still applies. The shader
uses `projectionInverse` to reconstruct positions and `projectionMatrix` to
project each ray step back to the screen. A hit is accepted only when the
sampled surface is within `thickness` of the ray, lies between the ray origin
and the current step, and has a G-buffer normal that faces the ray. This rejects
self-hits, back-faces and invalid normals. The primary pixel's normal is also
compared with a normal derived from neighboring depth taps, so stale normals
from transparent or non-G-buffer passes are skipped instead of producing a
reflection from a bogus direction. Hits fade out near the screen border and
with ray distance; Schlick-style Fresnel makes the effect strongest at grazing
angles.

Limitations: this is a single-pass **screen-space** raymarch, not a ray-traced
or planar reflection renderer. Geometry that is off-screen, behind the camera
or hidden by the depth buffer cannot be reflected, so reflections stop at the
screen edge and can stretch when the ray leaves the visible scene. Rays that
pass through the sky are skipped rather than sampled, so the sky itself is not
reflected; only geometry with a valid depth and normal is used. There is no
roughness or blur term, so thin geometry and sharp depth edges can produce
brief aliasing or a reflection that appears/disappears per pixel. The default
step count and thickness are conservative: when no stable hit is found the
pixel is left unchanged, which can make reflections look sparse rather than
show garbage. Transparent surfaces and particles do not write the G-buffer and
are not treated as reflective. The pack requests the `normal` G-buffer, so
MSAA/SSAA are disabled while it is active. Raise `steps`/`max_distance` to catch
more reflections, raise `thickness` if reflections look broken, and lower it if
surfaces seem to reflect themselves.

#### `motion-blur`

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `blur` | `scene, depth` | screen | Reconstructs the view/world position from depth, projects it with `previousViewProjection`, and samples the current scene along currentUV → previousUV. |

Parameters: `strength` (0..1, how far along the motion vector to sample),
`samples` (2..16 taps; 4-8 is the mobile-friendly range) and `max_length`
(upper bound on the blur vector in full-screen UV units). The engine quality
tier caps the taps at 4 (low), 8 (medium) or 16 (high); a user override below
the cap still applies. The shader uses
`projectionInverse` + `modelViewInverse` for the position reconstruction and
`previousViewProjection` for the reprojection. Sky (`depth >= 0.99999`) and
sub-pixel deltas are left untouched, so a static camera leaves the image
unchanged. Taps are weighted toward the current pixel (triangular taper) and
the blur length is clamped to `max_length` to keep fast turns or teleports from
smearing across the whole screen.

**Approximation and limitations.** This is a **camera-motion** blur, not a
per-object motion-vector blur. In a forward renderer there are no velocity
buffers, so moving entities, particles, water and other animated geometry are
not tracked by their own motion; only the camera displacement for their depth
is used. Because the vector points from the current position to the previous
one, the streak trails toward where the pixel was last frame rather than being
a symmetric exposure. Sampling the *current* scene along that vector can pull
foreground and background colors across a depth edge; the sky is skipped but
thin geometry can still show a halo or double edge. Blur vectors that leave the
screen are clamped to the border, so edge pixels can smear along the screen
border. The reprojection also
assumes the engine's visible-world offset did not jump; a single frame around a
camera-offset step can contain a wrong vector, which is why `max_length` exists.
Works with `enable_post_processing` on and off and does not request the
G-buffer, so it does not disable MSAA/SSAA.

#### `taa`

| Pass | Inputs | Output | Notes |
|---|---|---|---|
| `taa` | `scene, depth, history.frame` | `buffer.frame` (history) | Reprojects last frame's result with `previousViewProjection`, clamps it to the current neighborhood (3x3 on low/medium, 5x5 on high), and blends it with the current scene. |
| `present` | `scene` | screen | Copies the freshly written `buffer.frame` slot to the screen. |

`buffer.frame` is a full-resolution RGBA8 history buffer. Inputs named
`buffer.frame` / `history.frame` read the previous slot, the pass writes the
current slot, and the two slots are swapped at the end of the frame. The
`present` pass reads `scene`, which resolves to the current slot written by the
previous named-output pass; reading `buffer.frame` there would resolve to the
previous-frame slot instead. The blend parameter is `blend` (0..0.95, history
weight). At `0` the pass is a copy of the current scene. The quality tier scales
the effective blend: low uses `0.75 * blend`, medium `0.9 * blend` and high the
full value. Low and medium clamp to a 3x3 neighborhood; high clamps to 5x5.

**It is temporal smoothing/denoising, not full TAA antialiasing.** The engine
does not jitter the camera projection for shader packs (the `taaJitter` uniform
is fixed at `(0, 0)`), so this pass cannot add the sub-pixel samples that make
real TAA resolve aliasing. It can smooth flicker from noisy screen-space
effects and converges to a stable image on a static scene, but it does not
remove aliasing that is already present. There are also no per-object motion
vectors: reprojection handles camera motion, and the min/max clamp limits
ghosting from stale or disoccluded history, but moving edges can still ghost
when `blend` is high. The clamp also acts as a mild edge-preserving filter on a
static image: the result is perfectly stable frame to frame, but fine
high-frequency texture detail can soften slightly, especially at high `blend`.
Sky pixels are passed through, out-of-screen and behind-camera reprojections
fall back to the current scene, and a history buffer that was never written is
clamped to the neighborhood on the first frame.
After a teleport, world change or render-target resize the history may briefly
contain stale content; lower `blend` if that is visible. The pack does not
request the G-buffer, so it does not disable MSAA/SSAA.

### Buffer and texture keys

Named buffers are real render targets: `buffer.<name>.scale/format/filter/wrap/clear`
control their target and sampling. A pass writes one or several with
`pass.<name>.output = buffer.<name>` (see
[Pack-pass MRT outputs](#pack-pass-mrt-outputs)). `history = true` allocates a
second slot: inputs read the previous slot, outputs write the current slot, and
both are swapped at the end of the frame. Reading a history buffer that was
never written is undefined; fade it in or clamp it instead of relying on
initial contents. The scene G-buffer and pack-output MRT are separate paths: the
former is written by the material shaders, the latter by full-screen passes.

**History semantics.** For a buffer with `history = true`:

- every input reference to `buffer.<name>` or `history.<name>` samples the
  **previous-frame** slot;
- `pass.<name>.output = buffer.<name>` writes the **current** slot, which is
  readable by later passes through `scene` (the previous pass output) but not
  through `buffer.<name>` until the swap;
- a `SwapTexturesStep` swaps the two slots after the last pack pass;
- both slots are recreated when the render targets are resized, so their
  contents are undefined after a resize;
- a teleport or world change does not necessarily recreate the pipeline, so the
  slots can hold stale frames. Treat history as invalid for the first frames
  after a resize, teleport or world change and clamp or fade it in.

The `taa` example uses exactly this: `taa` writes `buffer.frame`, `present`
reads it through `scene`, and the next frame reads it through `history.frame`.

| Key | Value |
|---|---|
| `buffer.<name>.scale` | number, `> 0` |
| `buffer.<name>.format` | `rgba8`, `rgba16f`, `r16f`, ... |
| `buffer.<name>.filter` | `nearest`, `linear` |
| `buffer.<name>.wrap` | `clamp`, `repeat` |
| `buffer.<name>.clear` | `true` / `false` |
| `buffer.<name>.history` | `true` / `false` |
| `buffer.<name>.material` | `true` / `false` — expose it to the material shaders (first target: `u_pack_texture`, second: `u_pack_texture2`) |
| `texture.<name>.file` | image file inside the pack |
| `texture.<name>.filter` | `nearest`, `linear` |
| `texture.<name>.wrap` | `clamp`, `repeat` |
| `texture.<name>.material` | `true` / `false` — expose it to the material shaders (first target: `u_pack_texture`, second: `u_pack_texture2`) |

`texture.<name>.file` is a pack-relative path. It is resolved with the same
path safety rules as `#include`, loaded through the video driver when the
pipeline is built, and kept for the lifetime of the pack. A missing or
unreadable image logs a warning and that texture is skipped; the rest of the
pack keeps working. Named buffers, the scene G-buffer and pack-pass MRT outputs
are supported now.

### Pack textures and LUTs

A pass requests pack textures with an ordered list:

```ini
pass.preview.textures = checker
pass.preview.inputs = scene
```

Textures are bound to texture units **after** the pass inputs. With one
`scene` input, `checker` uses unit 1; with `scene, depth` it uses unit 2, and
so on. `video::MATERIAL_MAX_TEXTURES` is 4, so a pass can use at most four
units in total (inputs plus extra textures). A pass that exceeds the limit is
rejected at load time; the runtime also skips any extra binding it cannot
perform.

Declare the sampler in GLSL as either of these (both names are accepted; the
engine sets whichever one the shader declares, or both if present):

```glsl
uniform sampler2D u_texture_checker;
// alias:
// uniform sampler2D texture_checker;
```

`texture.<name>.filter` and `texture.<name>.wrap` apply to the corresponding
`SMaterial::TextureLayers` entry. `nearest` is useful for pixel-art and LUTs
with hard edges; `linear` smooths gradients. `repeat` is required when a
shader samples outside the `[0, 1]` range (for example a tiled checkerboard).

Pack textures are plain images; they are not render targets and cannot be
written by a pass. For a color-grading LUT, store a 1D gradient as a small 2D
image (for example 256x1) and sample it with the luminance or another scalar
as the x coordinate. The `texture-demo` example renders a small checker
texture as a full-screen preview; lower its `strength` parameter to blend it
over the scene.

### Uniforms and parameter metadata

| Key | Value | Status |
|---|---|---|
| `uniform.<name>` | constant value | Implemented; exposed as `u_<name>` to pass shaders and to every material shader that declares it. |
| `nodes.uniform.<name>` | constant value | Implemented; same as v1. Overrides a pack-level uniform of the same name for the nodes shader. |
| `objects.uniform.<name>` | constant value | Implemented; same as v1. Overrides a pack-level uniform of the same name for the object shader. |
| `pass.<name>.uniform.<name>` | constant value | Implemented. |
| `param.uniform.<name>.*` | metadata | Implemented by the main-menu editor. |
| `param.pass.<pass>.<name>.*` | metadata | Implemented by the main-menu editor. |
| `param.nodes.<name>.*` | metadata | Implemented by the main-menu editor. |
| `param.objects.<name>.*` | metadata | Implemented by the main-menu editor. |

Pack-level `uniform.<name>` constants are available to pass shaders as
`u_<name>`, and to any built-in material shader whose hook or replacement
declares `uniform <type> u_<name>;`. That means one setting can drive terrain,
entities, clouds, stars, the selection box, the minimap and inventory previews
at once, and the value is coerced to the type each shader declares.
`nodes.uniform.*` / `objects.uniform.*` override the pack-level value for those
two shaders only. User overrides use the global uniform scope:

```ini
uniform.wind_strength = 0.5

param.uniform.wind_strength.type = float
param.uniform.wind_strength.min = 0
param.uniform.wind_strength.max = 2
param.uniform.wind_strength.step = 0.05
param.uniform.wind_strength.label = Wind strength
param.uniform.wind_strength.description = Strength of the wind effect.
```

The metadata suffix is the same for every scope:

| Suffix | Value |
|---|---|
| `.type` | `float`, `int`, `bool`, `vec2`, `vec3` or `vec4` |
| `.min` | minimum slider value |
| `.max` | maximum slider value |
| `.step` | slider step |
| `.label` | label shown in the editor; falls back to the uniform name |
| `.description` | optional help text, shown under the label and as a tooltip |
| `.enum` | comma-separated options for a dropdown |

`enum` is a UI hint only. The value is still parsed according to `type` (or the
GLSL declaration / literal when `type` is absent). If `min`, `max` or `step`
are absent, the editor keeps its previous heuristic ranges. Unknown metadata
keys log a warning and do not reject the pack. The Apply button validates
values before saving them: bool must be `true` or `false`, int must be a 32-bit
signed integer, float must be finite, and vectors must contain exactly 2, 3 or
4 numeric components. An empty value removes the override.

For pack-level uniforms, the shorthand `uniform.<name>.<field>` is also
accepted (for example `uniform.wind_strength.type = float`). The `param.*` form
is preferred for new packs; it cannot be mistaken for a uniform value.

### Reserved pass names

`nodes`, `objects`, `passes`, `buffer`, `texture`, `uniform` and `program` are
reserved and cannot be used as pass names. `program.<category>.*` is the
general per-category program syntax; see
[Per-category programs](#per-category-programs).

### #include

Pass shaders, material hook snippets and full replacement vertex/fragment files
may include files from the pack:

```glsl
#include "lib/common.glsl"
```

- The path is relative to the pack directory, so `lib/common.glsl` is written
  exactly that way.
- Only relative paths inside the pack are allowed. `..`, absolute paths, drive
  letters, backslashes and symlink escapes are rejected.
- Recursion depth is limited to 16, the number of included files to 64 and the
  total included size to 1 MB. Cyclic includes are an error.
- Includes are expanded before uniform declarations are scanned and before the
  source is inserted, so a uniform declared in an included file behaves like
  one declared in the shader.
- The loader inserts `#line` markers where possible so compile errors point at
  the original file and line.
- A path outside the pack, a missing file, a cycle or a limit violation is
  reported as an error.

The `include-demo` example uses one shared `lib/common.glsl` from both of its
passes.

### Migrating from v1

Version 1 packs do not need to change. To migrate a pack, add
`format_version = 2` and rename pass keys:

```ini
# version 1
passes = grade
grade.vertex = screen.vert
grade.fragment = grade.frag
grade.scale = 1.0
grade.inputs = scene
grade.uniform.strength = 0.85
```

```ini
# version 2
format_version = 2
passes = grade
pass.grade.vertex = screen.vert
pass.grade.fragment = grade.frag
pass.grade.scale = 1.0
pass.grade.inputs = scene
pass.grade.uniform.strength = 0.85
```

- `nodes.*`, `objects.*`, `nodes.uniform.*` and `objects.uniform.*` keep their
  names. Material hooks and full replacements do not need to be renamed.
- Version 1 pass keys still work when the version 2 key is absent. Reading a
  version 1 key logs one deprecation warning per pack; it never rejects the
  pack.
- The version 1 `<pass>.uniform.<name>` override key
  `shader_pack_override.<pack>.pass.<pass>.<name>` is unchanged.
- New pack-level constants use `uniform.<name>` and the
  `shader_pack_override.<pack>.uniform.<name>` override key.

## Full material replacement

Instead of injecting a snippet, a pack can replace the complete nodes or
object shader. This is meant for packs that need their own lighting model or a
modified copy of the built-in shader.

```ini
nodes.vertex = nodes.vert
nodes.fragment = nodes.frag

objects.vertex = objects.vert
objects.fragment = objects.frag
```

- Each value is a plain file name inside the pack directory. Path separators,
  `:` and absolute paths are rejected; the override is disabled with a warning.
- Only the configured sides are replaced. A pack may provide only
  `nodes.fragment`, only `objects.vertex`, or any other subset; the remaining
  stages keep using the built-in shaders.
- `nodes.*` replaces the nodes shader (terrain, plants, leaves and water).
  `objects.*` replaces the object shader (entities, players and wielded items).
- A full replacement may be used together with `nodes.uniform.*` /
  `objects.uniform.*`. The uniforms are declared by the replacement shader as
  `u_<name>` and set exactly as for hooks.
- A pack may consist only of a full replacement. Passes, hooks and uniforms
  are optional.
- A full replacement replaces the whole shader, not just a fragment. It must
  declare all inputs and uniforms it uses and handle every engine variant
  (material types, shadows, fog, waving, and so on). The recommended starting
  point is to copy the current built-in
  `client/shaders/nodes_shader/opengl_vertex.glsl` and
  `opengl_fragment.glsl` (or the object equivalents) and edit the copy. The
  `terrainfull` example does exactly this.
- A full replacement takes precedence over a fragment hook for the same
  shader. If the full nodes replacement is active, `nodes.fragment_hook` is
  skipped with a warning. Likewise for objects. A hook for the other shader,
  material uniforms and post-processing passes still apply. If the full
  replacement fails validation, it becomes inactive and a same-shader hook can
  still be used.

At pack load, the built-in vertex and fragment sources are saved, the pack
sources are inserted, and one representative variant is compiled (a water node
variant for nodes, a basic object variant for objects). If reading or compiling
that variant fails, that shader's built-in sources are restored, a warning is
logged and the override is inactive. This load-time check only proves that the
representative variant compiles; it does not prove that the shader works for
every material or feature combination.

After all overrides, hooks and material uniforms are applied, the shader cache
is rebuilt once. If that rebuild fails, all overrides and hooks are restored,
material uniforms are cleared and the built-in shaders are rebuilt again.
Post-processing passes from the same pack still work. If a later pass fails to
compile, the same rollback happens and the pack is rejected.

Variants that are first compiled at runtime, after the content rebuild (for
example a material, shadow or waving combination that did not occur during
loading), are compiled on demand. If such a variant fails, a compile error can
still be reported at that point. The rollback described above recovers failures
during the content rebuild, but the engine cannot guarantee a fallback for a
variant that is first compiled even later, while the world is running. A full
replacement must therefore handle all variants itself; starting from a copy of
the built-in sources and keeping it in sync is the safest approach.

The `terrainfull` example copies the built-in nodes shader and adds a warm
tint before fog:

```ini
title = 完整地形替换示例
description = 示例完整替换光影包：复制内置节点 shader 并加暖色地形色调。
author = Luanti Prism

nodes.vertex = nodes.vert
nodes.fragment = nodes.frag
```

```glsl
// Full-replacement example: warm terrain grade.
col.rgb = mix(col.rgb, col.rgb * vec3(1.22, 1.0, 0.68), 0.5);
```

It has no passes, so it works with `enable_post_processing` both on and off.

### Showcase pack: goldenhour

`goldenhour` combines all three material features with a post pass:

```ini
passes = grade
grade.vertex = screen.vert
grade.fragment = grade.frag
grade.uniform.strength = 0.85

nodes.fragment_hook = nodes.frag
nodes.uniform.warmth = 0.35
nodes.uniform.rim = 0.22

objects.fragment_hook = objects.frag
objects.uniform.warmth = 0.40
objects.uniform.rim = 0.28
```

The grade pass adds a cool-shadow/warm-highlight split, gentle contrast,
saturation and a vignette. The node and object hooks add a matching warm rim
based on the view angle, and their strength is controlled from `pack.conf`
without editing GLSL. It works with `enable_post_processing` both on and off;
the screenshot comparison is `ui/goldenhour-showcase.png`.

## Per-category programs

`program.<category>.vertex`, `program.<category>.fragment` and
`program.<category>.hook` replace or extend one of the built-in shaders. This
is the general form of the `nodes.*` / `objects.*` keys, which remain supported
and are aliases for the same targets.

| Category | Built-in shader | Hook | Typical use |
|---|---|---|---|
| `terrain`, `water`, `nodes` | `nodes_shader` | Yes | Blocks, plants, leaves and water. |
| `entities`, `wield`, `objects` | `object_shader` | Yes | Entities, players and wielded items. |
| `clouds` | `cloud_shader` | Yes | Cloud color and transparency. |
| `stars`, `sky` | `stars_shader` | Yes | Stars and the star/sky background. |
| `selection` | `selection_shader` | Yes | Block selection box. |
| `minimap` | `minimap_shader` | Yes | Minimap terrain shading. |
| `inventory` | `inventory_shader` | Yes | Inventory and item preview rendering. |

Keys:

- `program.<category>.fragment`: file name inside the pack directory. Replaces
  the built-in fragment shader for that category.
- `program.<category>.vertex`: optional replacement vertex shader. It may be
  used alone or together with `.fragment`.
- `program.<category>.hook`: fragment snippet inserted at the category's
  `// SHADERPACK_<CATEGORY>_HOOK` marker. A full replacement for the same
  shader wins; the hook is then ignored with a warning.
- A full replacement and a hook for the same built-in shader may not be
  combined. Categories that alias the same shader (for example
  `program.terrain` and `program.water`) also share one target; configuring
  the same field twice is rejected with a warning and the first key wins.
- An unknown category or field is an error and rejects the pack.
- `program.terrain` and `program.entities` share `nodes.uniform.*` and
  `objects.uniform.*` respectively, which override pack-level `uniform.*`
  values for those shaders. Every category can use pack-level `uniform.*`
  constants: declare `uniform <type> u_<name>;` in the hook or replacement and
  the value is bound. There are no per-category uniform keys yet.
- Particles are not exposed as a program category yet: their materials do not
  go through a replaceable shader source.

Hook snippets run inside `main()`, so they may write `gl_FragColor` directly or
modify the category's local variables:

- `clouds`: `col` (`vec4`), `varColor`, `eyeVec`, `fogColor`, `fogDistance`,
  `fogShadingParameter`.
- `stars`: `sky_color` (`vec4`), a writable copy of `materialColor`; the
  uniform itself is read-only. Only the star layer uses this shader, not the
  sky dome.
- `selection`: `color` (`vec4`), `baseTexture`, `varColor`, `varTexCoord`.
- `minimap`: `col` (`vec4`), `base` (`vec4`), `baseTexture`,
  `normalTexture`, `yawVec`, `varColor`, `varTexCoord`.
- `inventory`: `col` (`vec4`), `base` (`vec4`), `baseTexture`, `varColor`,
  `varTexCoord`, plus the `USE_ARRAY_TEXTURE`, `USE_DISCARD` and
  `USE_DISCARD_REF` macros when active.
- `terrain`/`entities`: see [Material hooks](#material-hooks).

Example — tint clouds without replacing the whole cloud shader:

```ini
format_version = 2
program.clouds.hook = clouds.frag
```

```glsl
// clouds.frag, inserted before gl_FragColor = col;
col.rgb = mix(col.rgb, vec3(1.0, 0.65, 0.45), 0.35);
```

Example — replace only the minimap fragment shader:

```ini
format_version = 2
program.minimap.fragment = minimap.frag
```

The replacement is a complete fragment shader, not a snippet. It must declare
the varyings and uniforms it uses and write `gl_FragColor`. Missing engine
uniforms simply read as zero, so keep the built-in declarations you rely on.

## Material hooks

A pack can inject a small GLSL snippet into the built-in nodes fragment
shader (blocks, plants, leaves and water) and/or the built-in object fragment
shader (entities, players and wielded items). This affects the material itself
instead of the whole screen, so it works with `enable_post_processing` both on
and off.

```ini
nodes.fragment_hook = water.frag
objects.fragment_hook = entity.frag
```

These are equivalent to `program.terrain.hook = water.frag` and
`program.entities.hook = entity.frag`. The [Per-category programs](#per-category-programs)
section lists the additional cloud, star, selection, minimap and inventory
hooks.

- Each value is a plain file name inside the pack directory. Path separators
  and absolute paths are rejected.
- The nodes snippet is inserted once at pack load at the marker
  `// SHADERPACK_NODES_HOOK` in
  `client/shaders/nodes_shader/opengl_fragment.glsl`, immediately before fog
  is applied.
- The object snippet is inserted at the marker
  `// SHADERPACK_OBJECTS_HOOK` in
  `client/shaders/object_shader/opengl_fragment.glsl`, also immediately before
  fog is applied.
- Both snippets run after lighting and shadows, with the final material color
  in `col`.
- Both keys are optional and independent. A pack may configure either hook,
  both hooks, no hook, or passes and/or full replacements only.
- A hook is skipped with a warning when a full replacement for the same shader
  is active. See [Full material replacement](#full-material-replacement).

The node hook provides:

- `col` (`vec4`, writable): current color. `col.rgb` is the material color;
  `col.a` is set to the texture alpha after the hook.
- `base` (`vec4`): texture color.
- `varColor` (`vec4`): vertex color.
- `vNormal` (`vec3`): interpolated normal.
- `worldPosition` (`vec3`): position relative to `cameraOffset`.
- `cameraPosition` (`vec3`) and `cameraOffset` (`vec3`): camera position and
  the visible world center, as used by the built-in water code.
- `eyeVec` (`vec3`): view-space vector from the camera to the fragment.
- `dayLight` (`vec3`), `fogColor` (`vec4`), `fogDistance` (`float`) and
  `fogShadingParameter` (`float`).
- `animationTimer` (`float`).
- `MATERIAL_TYPE` and the `TILE_MATERIAL_*` macros. Other macros such as
  `ENABLE_DYNAMIC_SHADOWS`, `ENABLE_WAVING_WATER` and
  `MATERIAL_WATER_REFLECTIONS` are available conditionally.

The object hook provides the same `col`, `base`, `varColor`, `vNormal`,
`worldPosition`, `cameraPosition`, `cameraOffset`, `eyeVec`, `dayLight`,
`fogColor`, `fogDistance`, `fogShadingParameter`, `animationTimer` and
`MATERIAL_TYPE` values. In both shaders `worldPosition` is relative to
`cameraOffset`, so the world-space view direction is
`normalize(cameraPosition - (worldPosition + cameraOffset))`.

The snippet must be valid GLSL 1.2 (desktop OpenGL) and GLSL ES 1.0 (OpenGL
ES 2.0). It is pasted into `main()`, so keep variable names unique. The
waterglow example only touches water:

```glsl
#if MATERIAL_TYPE == TILE_MATERIAL_WAVING_LIQUID_BASIC || \
		MATERIAL_TYPE == TILE_MATERIAL_WAVING_LIQUID_TRANSPARENT || \
		MATERIAL_TYPE == TILE_MATERIAL_LIQUID_TRANSPARENT
	// World-space view vector, matching vNormal and the built-in water code.
	vec3 hook_view_dir = normalize(cameraPosition - (worldPosition + cameraOffset));
	float hook_facing = clamp(abs(dot(normalize(vNormal), hook_view_dir)), 0.0, 1.0);
	float hook_fresnel = pow(1.0 - hook_facing, 3.0);
	float hook_sparkle = pow(max(sin(animationTimer * 2.0 +
			worldPosition.x * 3.0 + worldPosition.z * 2.0), 0.0), 24.0);
	col.rgb += dayLight * varColor.rgb * (0.25 * hook_fresnel + 0.15 * hook_sparkle);
#endif
```

The `entityrim` example uses only the object hook to add a warm rim light:

```glsl
uniform float u_strength;

vec3 hook_view_dir = normalize(cameraPosition - (worldPosition + cameraOffset));
float hook_facing = clamp(abs(dot(normalize(vNormal), hook_view_dir)), 0.0, 1.0);
float hook_rim = pow(1.0 - hook_facing, 1.5);
col.rgb += dayLight * vec3(1.0, 0.45, 0.15) * u_strength * hook_rim;
```

A hook may declare the uniforms it uses with simple top-level lines such as
`uniform float u_strength;`. Because the snippet is inserted inside `main()`,
where GLSL does not allow uniform declarations, the loader moves these lines to
global scope immediately before `main()`. Place them outside preprocessor
conditionals.

Each hook is validated at pack load by compiling a representative variant: a
water node variant for the nodes hook, a basic object variant for the object
hook, and a raw representative compile for cloud, star, selection, minimap and
inventory hooks. The cached shader variants are then rebuilt once for all full
replacements, hooks and material uniforms, even when several are configured.
If a snippet is missing, its marker cannot be found, or compilation fails, that
hook logs a warning and its built-in shader is restored. If the combined
rebuild fails, all full replacements and hooks are restored, material uniforms
are cleared, and the built-in shaders are rebuilt again. Only the material
effects are disabled: post-processing passes from the same pack still work. A
pack with no usable passes, full material replacement, material hook or
material uniform is rejected.

As with full replacements, this validates one representative variant per hook.
A variant that is first compiled at runtime may still fail, so a hook must
handle every material and feature combination it can encounter.

## Material uniforms

Material uniforms pass constants from `pack.conf` into the nodes and/or object
shader. The shader declares the constant as `u_<name>` and reads it like any
other uniform; the value can then be changed without editing the GLSL source.

```ini
nodes.uniform.strength = 0.45
objects.uniform.strength = 0.8
```

The names are exposed as `u_strength` in the corresponding fragment shader:

```glsl
uniform float u_strength;
```

- `nodes.uniform.<name>` applies to the nodes shader (blocks, plants, leaves
  and water). `objects.uniform.<name>` applies to the object shader (entities,
  players and wielded items).
- `<name>` must be non-empty. The GLSL uniform name is `u_<name>`.
- Supported types are float (`0.7`), int (`4`), bool (`true`), vec2
  (`0.5, 0.5`), vec3 (`1.0, 0.8, 0.6`) and vec4 (`1, 0.8, 0.6, 1`).
  Parentheses around vectors are allowed, exactly as for pass uniforms.
- If the nodes/object GLSL source declares the uniform, its declared type takes
  precedence over the literal text. This means `nodes.uniform.strength = 1`
  works for a `uniform float u_strength;` declaration instead of silently
  using the integer setter.
- A material uniform may be used with a full replacement or a material hook,
  without either, or together with passes. A pack may consist only of material
  uniforms.
- Values take effect when the pack is loaded: after entering a world, or when
  the material shaders are rebuilt. Editing `pack.conf` does not affect a
  running world; re-enter the world to apply the new values.
- Setters cache each uniform location once and only issue the uniform calls per
  frame, so there is no per-frame string construction or allocation. A
  uniform that the shader does not declare is ignored.
- An empty or invalid value logs a warning and rejects the pack. The built-in
  shaders remain active and the normal pipeline is used.

## Available uniforms

The engine sets these uniforms for every pass:

| Uniform | Type | Meaning |
|---|---|---|
| `texelSize0` | `vec2` | Size of one texel of the first input texture. |
| `cameraPosition` | `vec3` | Camera position in world units. |
| `cameraOffset` | `vec3` | Visible world center / camera offset in world units. |
| `previousCameraPosition` | `vec3` | Camera position of the previous frame. |
| `previousViewMatrix` | `mat4` | View matrix of the previous frame. |
| `previousProjectionMatrix` | `mat4` | Projection matrix of the previous frame. |
| `previousViewProjection` | `mat4` | `previousProjectionMatrix * previousViewMatrix`; reprojects a current world position into the previous screen. On the first frame it equals the current matrix. |
| `taaJitter` | `vec2` | Always `(0, 0)`. Camera jitter for real TAA is not implemented; packs must treat this as temporal-smoothing only. |
| `shaderPackQuality` | `int` | Quality tier from `shader_pack_quality`: `0` = low, `1` = medium, `2` = high. Unknown setting values map to `1`. |
| `dayLight` | `vec3` | Current daylight color. |
| `viewMatrix` | `mat4` | World-to-view matrix. |
| `projectionMatrix` | `mat4` | View-to-clip matrix. |
| `projectionInverse` | `mat4` | Clip-to-view matrix. |
| `modelViewInverse` | `mat4` | Inverse of the view matrix (view-to-world). The name is historical. |
| `near`, `far` | `float` | Camera near and far planes. |
| `aspectRatio` | `float` | Viewport aspect ratio. |
| `viewWidth`, `viewHeight` | `float` | Viewport size in pixels. |
| `frameTime` | `float` | Last frame delta. |
| `frameCounter` | `int` | Monotonic frame counter. |
| `worldTime` | `float` | Time of day (`0..1`). |
| `worldDay` | `int` | World day count. |
| `moonPhase` | `int` | Always `0` in Luanti; no moon phases are simulated. |
| `rainStrength`, `wetness` | `float` | Neutral (`0`) in Luanti. |
| `isEyeInWater` | `int` | `1` when the local player is in a liquid. |
| `eyeAltitude` | `float` | Camera altitude in nodes. |
| `blindness`, `nightVision`, `screenBrightness` | mixed | Neutral defaults (`0`, `0`, `1`). |
| `hideGUI` | `int` | `1` when the HUD is hidden. |
| `sunPosition`, `moonPosition` | `vec3` | Normalized sun/moon directions. |
| `shadowLightPosition` | `vec3` | Normalized direction of the shadow-casting light. |
| `upPosition` | `vec3` | World up vector. |
| `sunColor`, `moonColor`, `skyColor`, `blockLightColor` | `vec3` | Lighting colors. |
| `shadowViewProj` | `mat4` | Light view-projection matrix used to render the shadow map. |
| `shadowMapResolution` | `float` | Shadow map size in texels (`0` when shadows are unavailable). |
| `shadowDistance` | `float` | Maximum shadow map distance. |
| `shadowBias` | `float` | Engine Z perspective bias (`0.5` by default), not a shadow depth bias. |

Some Luanti concepts do not exist, so `rainStrength`, `wetness`,
`moonPhase`, `blindness`, `nightVision` and similar uniforms are neutral
placeholders rather than simulated values. The shadow uniforms are safe
defaults (zero/identity) when shadows are disabled.

The previous-frame matrices are shared by all shaders and refreshed once per
animation time, so every pass in a frame sees the same previous state. On the
first frame `previousViewMatrix`, `previousProjectionMatrix` and
`previousViewProjection` equal the current ones, which means no motion. The
matrices are reconstructed from the camera node, so the camera's visible-world
offset is part of the transform; a discrete offset step while walking can
produce a one-frame reprojection error. Clamp motion vectors or history
contributions if that matters. Multi-pass temporal packs should also treat
history as invalid for the first frames after a resize, teleport or world
change, because the slots can be cleared or contain stale content.

Version 2 pack-level `uniform.<name>` constants are also available to pass
shaders as `u_<name>`. Pass-scoped `pass.<name>.uniform.<name>` constants work
the same way as version 1 `<pass>.uniform.<name>` constants.

The scene input texture is bound to `texture0`, the second input to
`texture1`, and so on. Pack textures from `pass.<name>.textures` continue the
numbering after the inputs and are read through `u_texture_<name>` (or the
`texture_<name>` alias), not through `textureN`.

The `depth` input is the raw non-linear OpenGL depth buffer, where 1.0 is the
far plane. A physically based conversion uses the camera planes (see
[Scene G-buffer inputs](#scene-g-buffer-inputs)):

```glsl
float depth = texture2D(texture1, varTexCoord.st).r;
float z = depth * 2.0 - 1.0;
float view_distance = (2.0 * near * far) /
		(far + near - z * (far - near));
```

The built-in volumetric light shader also has a cheap hyperbolic approximation
that is useful when only a rough `0..1` value is needed:

```glsl
float linear = min(1.0, 1.0 / (1.00001 - depth) / 1000.0);
```

Post-processing passes only affect the 3D scene. The HUD, the wielded tool and
the crosshair are drawn after the post-processing chain, so passes do not
change them. An object material hook is different: it changes the object
shader itself, so it can also affect wielded items.

## GLSL conventions

Shaders must compile as GLSL 1.2 (desktop OpenGL) and GLSL ES 1.0
(OpenGL ES 2.0). Use the same macros as the built-in shaders:

- Vertex inputs: `inVertexPosition`, `inTexCoord0`.
- Pass data to the fragment shader with `CENTROID_ VARYING_ mediump ...`.
- Fragments sample with `texture2D(texture0, uv)` and write `gl_FragColor`.
- Set `gl_Position = inVertexPosition;` in the vertex shader.

A minimal vertex shader:

```glsl
uniform vec2 texelSize0;
CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	varTexCoord.st = inTexCoord0.st;
	gl_Position = inVertexPosition;
}
```

## Performance

Packs are parsed and compiled once when the render pipeline is created. Full
material replacements, material hooks, per-category program effects and
material uniforms regenerate the cached shader variants once at that point (a
single rebuild even when several effects are configured), so they can add a
short delay when entering a world.

Each pass is a single full-screen draw. Material uniforms only cache uniform
locations and issue uniform calls. There is no per-frame allocation and no Lua
involvement. Prefer `scale` below `1.0` for expensive effects, avoid branches
and texture lookups that are not needed, and keep the number of passes small on
mobile GPUs. The `example` vignette is a cheap model for a mobile-friendly
effect.

### Recommended quality settings

`shader_pack_quality` sets the global tier (see
[Quality tiers](#quality-tiers)); `shaderPackQuality` is the integer uniform a
pack reads. A safe starting point:

| Tier | Passes | Buffer scale | SSAO | SSR | Motion blur | TAA |
|---|---|---|---|---|---|---|
| `low` (`0`) | 1–2 | 0.25–0.5 | 4 samples | 8 steps | 4 taps | skip, or 3x3 + 0.75x blend |
| `medium` (`1`) | 2–4 | 0.5 auxiliary, 1.0 final | 8 samples | 16 steps | 8 taps | 3x3 + 0.9x blend |
| `high` (`2`) | 4–8 | 1.0 final chain, 0.5 auxiliary | 12 samples | 24 steps | 16 taps | 5x5 + full blend |

- Run one expensive effect at a time on weak GPUs. `ssao` + `taa` is usually
  cheaper and more useful than `ssr` + `motion-blur` at full resolution.
- `enable_post_processing = false` avoids paying for the built-in chain, but
  also loses its FXAA, tone mapping and bloom. With post-processing on, the
  built-in bloom and a `bloom` pack stack; disable one of them.
- A G-buffer pack disables MSAA/SSAA, so those modes bring no benefit. Prefer
  FXAA from the built-in chain while `ssao`, `ssr` or `shadow-aware` is active.
- Named buffers cost bandwidth even when they are cheap to shade. Keep `rgba8`
  unless an effect needs HDR; `rgba16f` doubles the traffic and is a poor
  choice for Android.
- `shader_pack_gbuffer = off` skips the extra scene attachments entirely, at
  the cost of the effects that need `normal`/`light`/`material`.

Per-example cost:

- `bloom` uses four full-screen draws: threshold extraction at half resolution,
  two 9-tap blurs at quarter resolution and a full-resolution composite. The
  pass count is fixed, but the buffers are small, so it stays reasonable on
  mobile GPUs compared with full-resolution blur chains.
- `ssao` uses three passes: 4/8/12 hemisphere samples at half resolution, a
  3x3 blur at half resolution and a full-resolution composite. The two
  auxiliary buffers are RGBA8 at `scale = 0.5`.
- `ssr` is one full-resolution pass with 8/16/24 depth-buffer samples depending
  on the tier (plus two depth taps for normal validation). Lower `steps`,
  `max_distance` or `strength` on slower GPUs; the effect is conservative and
  leaves pixels unchanged when no stable hit is found.
- `dof` uses a half-resolution 9-tap blur plus a full-resolution composite. The
  tap count is fixed, so lower `blur_radius` if fill rate is the bottleneck.
- `motion-blur` is one full-resolution pass with one depth tap plus `samples`
  scene taps and `samples - 1` depth taps. The tier caps it at 4/8/16 taps; a
  static camera still costs the reprojection and returns early, so the effect
  is mostly paid only while the camera moves.
- `taa` is two full-resolution draws: 8 neighbor taps (3x3) or 24 neighbor taps
  (5x5 on high) plus one history tap, then a copy. It also allocates one extra
  full-resolution RGBA8 history slot. It is cheap per pixel but adds bandwidth;
  it is intended as a denoiser companion to SSAO/SSR rather than an
  antialiasing replacement.

## Android and OpenGL ES

The engine checks driver capabilities before allocating pack resources:

- The scene G-buffer needs `EVDF_MULTIPLE_RENDER_TARGETS` and a GLSL path that
  can write several attachments. If either is missing, `normal`, `light` and
  `material` inputs are replaced with the scene color, and the engine logs one
  warning per pack. `ssao`, `ssr` and `shadow-aware` then leave the image
  unchanged instead of drawing from invalid data.
- Named buffers need render-to-texture support. Formats such as `rgba16f` and
  `r16f` need float render-target support; use `rgba8` when in doubt.
- `shadow` and `shadowColor` reuse the engine shadow renderer's texture and do
  not allocate an extra render target. They are only useful when dynamic
  shadows are enabled.
- A G-buffer pack disables MSAA/SSAA for the scene. FXAA in the built-in chain
  still works.

Recommended settings for Android:

- `shader_pack_quality = low` and `shader_pack_gbuffer = off` unless the device
  is known to support MRT and you specifically want SSAO/SSR.
- Keep one or two passes. `bloom` (small buffers, no G-buffer) and `motion-blur`
  are better first choices than full-resolution `ssr` or `taa`.
- Use `buffer.<name>.scale` of `0.25`–`0.5` for auxiliary buffers and never
  allocate a full-resolution `rgba16f` chain.
- Avoid `taa` on bandwidth-limited devices: the extra full-resolution history
  slot and the 5x5 high-tier clamp are the most expensive parts.
- Expect GLES2-class devices to stay on the color-only path: no MRT G-buffer,
  no float render targets and only simple GLSL ES 1.0 passes.

With `shader_pack_gbuffer = off`, the G-buffer attachments are not created at
all. With `auto`, they are created only when the active pack requests them and
the driver supports MRT. `on` still requires the pack request, so it does not
force a G-buffer onto packs that only use `scene` and `depth`.

## Troubleshooting

- Check that `shader_pack` is non-empty. `enable_post_processing` is optional:
  when it is `false`, only the pack passes run. Material effects run either way.
- Make sure `pack.conf` exists in one of the two lookup paths and that the
  pack name matches the directory name.
- Every pass needs `.vertex` and `.fragment` entries pointing at files that
  exist in the pack directory. Version 2 uses `pass.<name>.vertex` /
  `pass.<name>.fragment`; version 1 uses `<pass>.vertex` / `<pass>.fragment`.
  Full replacements use `nodes.vertex` / `nodes.fragment`, `objects.vertex` /
  `objects.fragment` or `program.<category>.vertex` / `.fragment` instead.
- A pack without `passes` needs a working full material replacement, a
  material hook, or at least one material uniform; otherwise it is rejected.
- If a full material replacement or material hook fails at load time or during
  the content rebuild, that shader falls back to the built-in nodes or object
  shader with a warning, and post-processing passes from the same pack keep
  working. A variant that is first compiled later, at runtime, may still
  produce a compile error; the engine cannot guarantee a fallback for every
  runtime variant. Starting from a copy of the built-in shader avoids most of
  these failures.
- A full replacement for a shader skips its fragment hook with a warning. Do
  not configure both unless the fallback to the hook after a failed
  replacement is intended.
- `nodes.vertex`, `nodes.fragment`, `nodes.fragment_hook` and
  `nodes.uniform.*` affect blocks, plants, leaves and water; `objects.vertex`,
  `objects.fragment`, `objects.fragment_hook` and `objects.uniform.*` affect
  entities, players and wielded items. The `program.<category>.*` keys target
  the same two shaders through the `terrain`/`water` and `entities`/`wield`
  aliases, plus clouds, stars/sky, selection, minimap and inventory.
- A failing program replacement or hook disables only that category's effects
  and keeps the other categories and the pack passes working.
- A material uniform that does not change anything is usually not declared in
  the shader (or is optimized out). Check the `u_<name>` spelling and that the
  value changed before the last world entry. Invalid or empty material uniform
  values reject the pack with a warning.
- A version 2 pack with both `pass.grade.fragment` and `grade.fragment` uses the
  version 2 key. A version 1 key that is still read only logs a deprecation
  warning once; it is not an error.
- `stage`, `clear`, `blend`, `depth_test`, `depth_write`, `cull`, `output`,
  named `buffer.*` targets, pack-pass MRT outputs, `pass.textures` /
  `texture.*`, the scene G-buffer (`normal` / `light` / `material`) and the
  pre-3D `prepare`/`begin` stages are implemented. `prepare`/`begin` run before
  the scene and must write a named buffer; a pre-3D pass without `output` is
  rejected with an error, and its scene/depth/G-buffer inputs are ignored with
  a warning. A G-buffer pack disables MSAA/SSAA for
  that pack and needs a driver with MRT plus a compatibility profile (otherwise
  the inputs fall back to the scene color with a warning). Pack-output MRT
  needs a driver with multiple render targets as well; use one to four declared
  buffers with the same `scale` and write them with `SHADERPACK_OUT0..3`.
- A material shader that samples `u_pack_texture` and gets black usually has
  no exposed texture: set `buffer.<name>.material = true` or
  `texture.<name>.material = true`, and make sure some pass actually writes the
  buffer. All material shaders declare the samplers, but a pack exposes at most
  two targets, and a second target (unit 3) is dropped while dynamic shadows
  are enabled. If the log warns that the driver cannot bind the material
  texture, the driver exposes fewer than three texture units.
- `ssao`, `ssr` and `shadow-aware` read the `normal` G-buffer. If normals or
  the effect look wrong, check that the driver supports MRT and the
  compatibility GLSL path, and remember that a G-buffer pack disables
  MSAA/SSAA. `dof` only needs depth. `shadow-aware` additionally needs
  `enable_dynamic_shadows`; with shadows off the engine logs one warning and
  the pack leaves the image unchanged. `ssr` leaves pixels without a valid hit
  unchanged; raise `steps`/`max_distance` or `thickness` if it looks too
  sparse.
- `bloom` does not need the G-buffer. If the effect is invisible, lower
  `threshold` or raise `strength`; if it is too strong, remember that the
  built-in bloom may also be active when `enable_post_processing = true`.
- `motion-blur` is invisible for a static camera by design (the reprojection
  vector is zero). It only blurs camera motion, not moving entities; there are
  no per-object motion vectors. If a fast turn smears too far, lower
  `max_length` or `strength`. A one-frame streak across the whole screen right
  after a teleport or camera-offset step is the expected reprojection
  approximation.
- `taa` is temporal smoothing, not jittered TAA antialiasing: do not expect it
  to remove aliasing. If moving edges ghost, lower `blend`; if the image
  flickers, raise it. The first frame after entering a world, a teleport or a
  resize can read stale history; the 3x3/5x5 clamp limits it but does not
  eliminate it. Lower `blend` if that is visible. Lowering
  `shader_pack_quality` also reduces the effective blend and clamp size.
- A pack texture that does not appear is usually missing from the pack, has an
  invalid relative path, or is not declared. Check the warning in the log and
  the sampler name (`u_texture_<name>` or `texture_<name>`). A pass can use at
  most four texture units including its inputs.
- An `#include` path must be relative to the pack directory. A leading `/`, a
  drive letter, a backslash, `..`, a missing file or a cycle is an error. Large
  include trees are rejected after 16 levels, 64 files or 1 MB.
- Parameter metadata only affects the editor. If a value looks wrong in the
  shader, check the declared uniform type and the `u_<name>` name; an invalid
  value or a metadata type mismatch can also make Apply report the parameter.
- Shader compile errors are reported in the log (`debug.txt`) as warnings; an
  invalid pass makes the pack ignored and the normal pipeline is used.
- Invalid values, unknown inputs, missing files and out-of-range scales also
  disable the pack with a warning instead of preventing startup.
