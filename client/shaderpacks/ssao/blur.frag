// Small 3x3 box blur over the half-resolution AO buffer.

uniform sampler2D texture0; // buffer.ao
uniform vec2 texelSize0;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec2 texel = texelSize0 * 1.0;
	float sum = 0.0;

	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			sum += texture2D(texture0,
					uv + vec2(float(x), float(y)) * texel).r;
		}
	}

	gl_FragColor = vec4(vec3(sum / 9.0), 1.0);
}
