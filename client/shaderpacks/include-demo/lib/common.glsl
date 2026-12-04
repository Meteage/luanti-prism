// Shared library example: both passes include this file.
// The path is relative to the pack directory, so pass shaders use
//   #include "lib/common.glsl"
// and the loader rejects paths outside the pack.

#ifndef SHADERPACK_INCLUDE_COMMON
#define SHADERPACK_INCLUDE_COMMON

float sp_luma(vec3 color)
{
	return dot(color, vec3(0.299, 0.587, 0.114));
}

vec3 sp_soft_contrast(vec3 color, float amount)
{
	vec3 curved = color * color * (3.0 - 2.0 * color);
	return mix(color, curved, clamp(amount, 0.0, 1.0));
}

vec3 sp_vignette(vec3 color, vec2 uv, float strength)
{
	vec2 centered = (uv - 0.5) * 2.0;
	float falloff = smoothstep(0.4, 1.1, length(centered));
	return color * (1.0 - clamp(strength, 0.0, 1.0) * falloff);
}

#endif
