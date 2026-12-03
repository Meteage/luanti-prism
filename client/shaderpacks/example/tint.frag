uniform sampler2D texture0;
uniform lowp float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;

	// Classic sepia conversion, mixed in with a warm highlight.
	vec3 sepia = vec3(
		dot(color, vec3(0.393, 0.769, 0.189)),
		dot(color, vec3(0.349, 0.686, 0.168)),
		dot(color, vec3(0.272, 0.534, 0.131)));

	color = mix(color, sepia, clamp(u_strength, 0.0, 1.0));
	color *= vec3(1.02, 1.0, 0.96);

	gl_FragColor = vec4(color, 1.0);
}
