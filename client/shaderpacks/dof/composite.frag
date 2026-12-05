// Blend the sharp scene with the half-resolution blur based on view depth.

uniform sampler2D texture0; // original scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // buffer.dof
uniform float near;
uniform float far;
uniform float u_strength;
uniform float u_focus;
uniform float u_focus_range;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

float linearDepth(float depth)
{
	// Raw OpenGL depth is non-linear; see blur.frag.
	float z = depth * 2.0 - 1.0;
	return (2.0 * near * far) / (far + near - z * (far - near));
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 sharp = texture2D(texture0, uv).rgb;
	float depth = texture2D(texture1, uv).r;

	// The sky is left sharp; it has no meaningful depth to focus on.
	if (depth >= 0.99999) {
		gl_FragColor = vec4(sharp, 1.0);
		return;
	}

	vec3 blurred = texture2D(texture2, uv).rgb;
	float distance = linearDepth(depth);
	// Parameters are in nodes; shader distances are engine units.
	float focus = max(u_focus * 10.0, 0.01);
	float range = max(u_focus_range * 10.0, 0.01);

	float coc = smoothstep(0.0, 1.0, abs(distance - focus) / range);
	float amount = clamp(coc * u_strength, 0.0, 1.0);
	gl_FragColor = vec4(mix(sharp, blurred, amount), 1.0);
}
