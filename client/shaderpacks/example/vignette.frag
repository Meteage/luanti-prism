uniform sampler2D texture0;
uniform lowp float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;

	// Distance from the screen center, normalised so the edges reach 1.0.
	vec2 centered = (varTexCoord.st - 0.5) * 2.0;
	float falloff = smoothstep(0.35, 1.0, length(centered));

	color *= 1.0 - clamp(u_strength, 0.0, 1.0) * falloff;

	gl_FragColor = vec4(color, 1.0);
}
