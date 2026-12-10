// Soften the half-resolution cloud-shadow buffer.
//
// The sun-ray march is intentionally cheap at half resolution; a 5x5 box
// removes the residual salt-and-pepper pattern without noticeably smearing the
// large cloud shadows.

uniform sampler2D texture0; // buffer.cloud_shadow
uniform vec2 texelSize0;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	float sum = 0.0;

	for (int y = -2; y <= 2; y++) {
		for (int x = -2; x <= 2; x++) {
			sum += texture2D(texture0,
					uv + vec2(float(x), float(y)) * texelSize0).r;
		}
	}

	gl_FragColor = vec4(sum / 25.0, 0.0, 0.0, 1.0);
}
