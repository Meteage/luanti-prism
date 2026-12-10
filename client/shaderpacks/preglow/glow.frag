// Pre-3D pass: build a procedural light halo. No scene input exists yet, so
// this shader only uses its own coordinates and uniforms.
uniform lowp float u_intensity;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	// Offset so the halo sits in the upper right and is clearly not centered.
	vec2 p = varTexCoord.st - vec2(0.62, 0.40);
	p.x *= 1.5;

	float d = length(p);
	float core = exp(-d * d * 20.0);
	float wide = exp(-d * 4.0) * 0.40;
	float angle = atan(p.y, p.x);
	float rays = 0.5 + 0.5 * sin(angle * 12.0 + 1.7);

	vec3 color = vec3(1.0, 0.80, 0.50) * (core + wide + 0.10 * rays * wide);

	gl_FragColor = vec4(color * clamp(u_intensity, 0.0, 1.0), 1.0);
}
