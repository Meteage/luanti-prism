# Shader packs

Shader packs add custom post-processing passes to the built-in
post-processing chain and/or material effects to the nodes or object fragment
shader. They are written in GLSL and implemented in C++, so there are no Lua
callbacks in the render path. Material effects can be a GLSL hook, constants
from `pack.conf` (`nodes.uniform.*` / `objects.uniform.*`), or both.

Post-processing passes can run in two modes:

- with `enable_post_processing = true`, packs run after the built-in chain
  (tone mapping, bloom, auto exposure, FXAA, ...);
- with `enable_post_processing = false`, only the pack passes run. This is
  cheaper and lets you use a pack without the built-in effects.

Material hooks and material uniforms are independent of these modes and work
with `enable_post_processing` both on and off. A pack may have passes, one or
both material hooks, material uniforms, or any combination of these.

```ini
enable_post_processing = true
shader_pack = example
```

An empty `shader_pack` (the default) disables packs and leaves rendering
exactly as before. In the advanced settings menu the option is under
**Post Processing → Shader Pack**.

## Selecting packs in the main menu

The main menu has a **Shader Packs** tab in the **Game** section. It lists
every pack found in the user and built-in directories, shows the active pack,
and lets you enable a pack with one click or disable shaders entirely with
**Disable shaders**. **Refresh** rescans both directories, and **Open folder**
opens (and creates, if needed) `<user>/shaderpacks/`.

The tab only scans when it is opened or refreshed. Pack changes are applied
when you enter a world, because the post-processing pipeline is created at
that point; you do not need to restart the engine.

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

The built-in example is installed in `<share>/client/shaderpacks/example`.
Material-only examples are installed in
`<share>/client/shaderpacks/waterglow` (water-only),
`<share>/client/shaderpacks/rimlight` (all nodes; useful for testing on land)
and `<share>/client/shaderpacks/entityrim` (entities, players and wielded
items; useful for testing the object hook). Copy one to `<user>/shaderpacks/`
to modify it.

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
  A pack must have passes, a material hook (`nodes.fragment_hook` and/or
  `objects.fragment_hook`), or a material uniform
  (`nodes.uniform.*` and/or `objects.uniform.*`).
- `nodes.fragment_hook`: optional GLSL file name inside the pack directory.
  See [Material hooks](#material-hooks) below.
- `objects.fragment_hook`: optional GLSL file name inside the pack directory
  for the object shader. See [Material hooks](#material-hooks) below.
- `nodes.uniform.<name>`, `objects.uniform.<name>`: optional material
  constants. The value is exposed to the nodes or object shader as
  `u_<name>`. Supported types are detected from the value text: float (`0.7`),
  int (`4`), bool (`true`), vec3 (`1.0, 0.8, 0.6`) and vec4 (`1, 0.8, 0.6, 1`).
  Parentheses around vectors are allowed. See
  [Material uniforms](#material-uniforms) below.
- `<pass>.vertex`, `<pass>.fragment`: shader file names inside the pack
  directory. Both are required.
- `<pass>.scale`: output size relative to the screen, from `0.25` to `1.0`.
  Defaults to `1.0`.
- `<pass>.inputs`: comma-separated list of inputs. `scene` is the previous
  pass output (or the built-in final image for the first pass); `original` is
  always the built-in final image from before any pack pass; `depth` is the
  scene depth texture. Defaults to `scene`.

Use `original` when a later pass needs the unmodified image, for example to mix
a blurred copy back over the sharp scene.
- `<pass>.uniform.<name>`: a constant uniform. The value is exposed to GLSL as
  `u_<name>`. Supported types are detected from the value text: float (`0.7`),
  int (`4`), bool (`true`), vec3 (`1.0, 0.8, 0.6`) and vec4 (`1, 0.8, 0.6, 1`).
  Parentheses around vectors are allowed.

Passes ping-pong between two internal textures. If passes sharing the same
output texture request different scales, the first one wins and a warning is
logged.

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
  both hooks, no hook, or passes only.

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
water node variant for the nodes hook and a basic object variant for the
object hook. The cached shader variants are then rebuilt once for all hooks and
material uniforms, even when both hooks are configured. If a snippet is
missing, its marker cannot be found, or compilation fails, that hook logs a
warning and its built-in shader is restored. If the combined rebuild fails, all
hooks are restored, material uniforms are cleared, and the built-in shaders are
rebuilt again. Only the material effects are disabled: post-processing passes
from the same pack still work. A pack with no usable passes, material hook or
material uniform is rejected.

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
- Supported types are float (`0.7`), int (`4`), bool (`true`), vec3
  (`1.0, 0.8, 0.6`) and vec4 (`1, 0.8, 0.6, 1`). Parentheses around vectors are
  allowed, exactly as for pass uniforms.
- A material uniform may be used with a material hook, without one, or
  together with passes. A pack may consist only of material uniforms.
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

- `texelSize0` (`vec2`): size of one texel of the first input texture.
- `cameraPosition` (`vec3`): camera position in the world.
- `dayLight` (`vec3`): current daylight color.

The scene input texture is bound to `texture0`, the second input to
`texture1`, and so on.

The `depth` input is the raw non-linear OpenGL depth buffer, where 1.0 is the
far plane. To get a roughly linear value, use the same mapping as the built-in
volumetric light shader:

```glsl
float depth = texture2D(texture1, varTexCoord.st).r;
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

- Packs are parsed and compiled once when the render pipeline is created.
  Material hooks and material uniforms regenerate the cached shader variants
  once at that point (a single rebuild even when both hooks are configured), so
  they can add a short delay when entering a world.
- Each pass is a single full-screen draw. Material uniforms only cache uniform
  locations and issue uniform calls. There is no per-frame allocation and no
  Lua involvement.
- Prefer `scale` below `1.0` for expensive effects, and keep the number of
  passes small on mobile GPUs.
- Avoid branching and texture lookups that are not needed. The example
  vignette is a cheap model for a mobile-friendly effect.

## Troubleshooting

- Check that `shader_pack` is non-empty. `enable_post_processing` is optional:
  when it is `false`, only the pack passes run. Material hooks run either way.
- Make sure `pack.conf` exists in one of the two lookup paths and that the
  pack name matches the directory name.
- Every pass needs `.vertex` and `.fragment` entries pointing at files that
  exist in the pack directory.
- A pack without `passes` needs a working `nodes.fragment_hook`,
  `objects.fragment_hook`, or at least one material uniform; otherwise it is
  rejected.
- A failed material hook falls back to the built-in nodes or object shader
  with a warning. A broken hook does not crash the game, black-screen the
  scene, or disable post-processing passes from the same pack.
- `nodes.fragment_hook` and `nodes.uniform.*` affect blocks, plants, leaves and
  water; `objects.fragment_hook` and `objects.uniform.*` affect entities,
  players and wielded items.
- A material uniform that does not change anything is usually not declared in
  the shader (or is optimized out). Check the `u_<name>` spelling and that the
  value changed before the last world entry. Invalid or empty material uniform
  values reject the pack with a warning.
- Shader compile errors are reported in the log (`debug.txt`) as warnings; an
  invalid pass makes the pack ignored and the normal pipeline is used.
- Invalid values, unknown inputs, missing files and out-of-range scales also
  disable the pack with a warning instead of preventing startup.
