// Water-only Fresnel rim light and sparkle.
// This snippet is injected into nodes_shader/opengl_fragment.glsl just before
// the fog calculation. It must be valid GLSL 1.2 and GLSL ES 1.0.
//
// TILE_MATERIAL_* macros are provided by the node shader constant setter.
// `u_water_glow` comes from `nodes.uniform.water_glow` in pack.conf.

uniform float u_water_glow;

#if MATERIAL_TYPE == TILE_MATERIAL_WAVING_LIQUID_BASIC || \
		MATERIAL_TYPE == TILE_MATERIAL_WAVING_LIQUID_TRANSPARENT || \
		MATERIAL_TYPE == TILE_MATERIAL_LIQUID_TRANSPARENT
	// World-space view vector, matching vNormal and the built-in water code.
	vec3 hook_view_dir = normalize(cameraPosition - (worldPosition + cameraOffset));
	float hook_facing = clamp(abs(dot(normalize(vNormal), hook_view_dir)), 0.0, 1.0);
	float hook_fresnel = pow(1.0 - hook_facing, 3.0);
	float hook_sparkle = pow(max(sin(animationTimer * 2.0 +
			worldPosition.x * 3.0 + worldPosition.z * 2.0), 0.0), 24.0);
	col.rgb += dayLight * varColor.rgb * u_water_glow *
			(0.25 * hook_fresnel + 0.15 * hook_sparkle);
#endif
