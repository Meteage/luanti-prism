// Small separable-free box blur for the half-resolution shaft buffer. The
// radial accumulation is already smooth along the ray; this only removes the
// per-sample stepping perpendicular to it.

uniform sampler2D texture0; // buffer.shafts
uniform vec2 texelSize0;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	float sum = 0.0;
	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x)
			sum += texture2D(texture0, uv + vec2(x, y) * texelSize0).r;
	}
	gl_FragColor = vec4(vec3(sum / 9.0), 1.0);
}
