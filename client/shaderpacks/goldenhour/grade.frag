uniform sampler2D texture0;
uniform lowp float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;
	vec3 original = color;

	// Cool shadows against warm highlights.
	float luma = dot(color, vec3(0.299, 0.587, 0.114));
	vec3 shadowTint = vec3(0.92, 0.98, 1.08);
	vec3 highlightTint = vec3(1.10, 1.0, 0.84);
	color *= mix(shadowTint, highlightTint, smoothstep(0.12, 0.78, luma));

	// Gentle filmic S-curve.
	vec3 curved = color * color * (3.0 - 2.0 * color);
	color = mix(color, curved, 0.16);

	// A little extra saturation.
	luma = dot(color, vec3(0.299, 0.587, 0.114));
	color = mix(vec3(luma), color, 1.10);

	// Soft cinematic vignette.
	vec2 centered = (varTexCoord.st - 0.5) * 2.0;
	float falloff = smoothstep(0.45, 1.25, length(centered));
	color *= 1.0 - 0.30 * falloff;

	color = mix(original, color, clamp(u_strength, 0.0, 1.0));
	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
