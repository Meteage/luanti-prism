// Full-resolution composite: multiply the scene by the blurred AO term.

uniform sampler2D texture0; // original scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // buffer.ao_blur
uniform float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 color = texture2D(texture0, uv).rgb;
	float depth = texture2D(texture1, uv).r;
	float ao = texture2D(texture2, uv).r;

	// Keep the sky and other far pixels untouched.
	if (depth >= 0.99999)
		ao = 1.0;

	color *= mix(1.0, ao, clamp(u_strength, 0.0, 1.0));
	gl_FragColor = vec4(color, 1.0);
}
