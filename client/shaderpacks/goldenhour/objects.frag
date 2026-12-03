// Golden-hour showcase: matching warm grade and rim on entities and items.
// Injected before the fog calculation in object_shader.

uniform float u_warmth;
uniform float u_rim;

col.rgb = mix(col.rgb, col.rgb * vec3(1.10, 1.0, 0.86),
		clamp(u_warmth, 0.0, 1.0));

vec3 hook_view_dir = normalize(cameraPosition - (worldPosition + cameraOffset));
float hook_facing = clamp(abs(dot(normalize(vNormal), hook_view_dir)), 0.0, 1.0);
float hook_rim = pow(1.0 - hook_facing, 2.2);
col.rgb += dayLight * vec3(1.0, 0.64, 0.30) * u_rim * hook_rim;
