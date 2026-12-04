uniform sampler2D texture0;
uniform lowp float u_strength;
uniform lowp float u_saturation;
uniform mediump int u_levels;
uniform bool u_monochrome;
uniform mediump vec2 u_center;
uniform mediump int u_mode;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;

	// u_center moves the vignette center; the default is the screen center.
	vec2 centered = (varTexCoord.st - u_center) * 2.0;
	float falloff = smoothstep(0.45, 1.15, length(centered));
	color *= 1.0 - clamp(u_strength, 0.0, 1.0) * 0.6 * falloff;

	// u_mode selects a simple warm or cool tint.
	if (u_mode == 1) {
		color *= vec3(1.06, 1.0, 0.94);
	} else if (u_mode == 2) {
		color *= vec3(0.94, 1.0, 1.06);
	}

	// Saturation is a pass-scoped uniform.
	float luma = dot(color, vec3(0.299, 0.587, 0.114));
	color = mix(vec3(luma), color, clamp(u_saturation, 0.0, 2.0));

	// Posterize with the integer level count.
	float levels = max(float(u_levels), 2.0);
	color = floor(color * levels + 0.5) / levels;

	if (u_monochrome) {
		color = vec3(dot(color, vec3(0.299, 0.587, 0.114)));
	}

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
