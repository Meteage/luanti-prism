# terrainfull

`nodes.vert` and `nodes.frag` are a copy of the built-in nodes shader:

- `client/shaders/nodes_shader/opengl_vertex.glsl`
- `client/shaders/nodes_shader/opengl_fragment.glsl`

`nodes.frag` adds a small warm tint to the terrain color before fog. When the
built-in nodes shader changes, re-copy these two files from the paths above and
re-apply the tint; otherwise this pack will drift from the engine.

Keep all files UTF-8 without a BOM.
