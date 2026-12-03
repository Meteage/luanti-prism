// Golden-hour showcase: warm grade and a soft sun-side rim on nodes.
// Injected before the fog calculation in nodes_shader.

uniform float u_warmth;
uniform float u_rim;

col.rgb = mix(col.rgb, col.rgb * vec3(1.12, 1.0, 0.84),
		clamp(u_warmth, 0.0, 1.0));

vec3 hook_view_dir = normalize(cameraPosition - (worldPosition + cameraOffset));
float hook_facing = clamp(abs(dot(normalize(vNormal), hook_view_dir)), 0.0, 1.0);
float hook_rim = pow(1.0 - hook_facing, 2.0);
col.rgb += dayLight * vec3(1.0, 0.68, 0.32) * u_rim * hook_rim;
