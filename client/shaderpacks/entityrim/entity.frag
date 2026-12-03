// Warm rim light on entities, players and wielded items.
// This snippet is injected into object_shader/opengl_fragment.glsl just before
// the fog calculation. It must be valid GLSL 1.2 and GLSL ES 1.0.

vec3 hook_view_dir = normalize(cameraPosition - (worldPosition + cameraOffset));
float hook_facing = clamp(abs(dot(normalize(vNormal), hook_view_dir)), 0.0, 1.0);
float hook_rim = pow(1.0 - hook_facing, 1.5);
col.rgb += dayLight * vec3(1.0, 0.45, 0.15) * 0.8 * hook_rim;
