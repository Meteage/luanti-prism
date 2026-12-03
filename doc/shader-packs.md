# Shader packs

Shader packs add custom post-processing passes to the built-in
post-processing chain. They are written in GLSL and implemented in C++, so
there are no Lua callbacks in the render path.

A pack can run in two modes:

- with `enable_post_processing = true`, packs run after the built-in chain
  (tone mapping, bloom, auto exposure, FXAA, ...);
- with `enable_post_processing = false`, only the pack passes run. This is
  cheaper and lets you use a pack without the built-in effects.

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
Copy it to `<user>/shaderpacks/` to modify it.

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

- `passes`: comma-separated list of pass names, executed in order.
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

Packs only affect the 3D scene. The HUD, the wielded tool and the crosshair are
drawn after the post-processing chain and stay unchanged.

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
- Each pass is a single full-screen draw. There is no per-frame allocation
  and no Lua involvement.
- Prefer `scale` below `1.0` for expensive effects, and keep the number of
  passes small on mobile GPUs.
- Avoid branching and texture lookups that are not needed. The example
  vignette is a cheap model for a mobile-friendly effect.

## Troubleshooting

- Check that `shader_pack` is non-empty. `enable_post_processing` is optional:
  when it is `false`, only the pack passes run.
- Make sure `pack.conf` exists in one of the two lookup paths and that the
  pack name matches the directory name.
- Every pass needs `.vertex` and `.fragment` entries pointing at files that
  exist in the pack directory.
- Shader compile errors are reported in the log (`debug.txt`) as warnings; the
  pack is then ignored and the normal pipeline is used.
- Invalid values, unknown inputs, missing files and out-of-range scales also
  disable the pack with a warning instead of preventing startup.
