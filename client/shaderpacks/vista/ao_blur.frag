// Depth-aware blur for the half-resolution AO buffer.
//
// A plain box blur would bleed occlusion across silhouettes and make distant
// objects look dirty. Taps that cross a large view-depth discontinuity are
// weighted down instead.

uniform sampler2D texture0; // buffer.ao
uniform sampler2D texture1; // depth
uniform vec2 texelSize0;
uniform float near;
uniform float far;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

float linearDepth(float depth)
{
	float z = depth * 2.0 - 1.0;
	return (2.0 * near * far) / (far + near - z * (far - near));
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	float raw_center = texture2D(texture1, uv).r;
	if (raw_center >= 0.99999) {
		gl_FragColor = vec4(1.0);
		return;
	}

	float center = linearDepth(raw_center);
	float sum = 0.0;
	float weight_sum = 0.0;

	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			vec2 tap = uv + vec2(float(x), float(y)) * texelSize0;
			float tap_depth = linearDepth(texture2D(texture1, tap).r);
			float weight = 1.0 - smoothstep(0.4, 5.0,
					abs(tap_depth - center));
			// The center tap gets extra weight to keep contact detail.
			if (x == 0 && y == 0)
				weight *= 2.0;
			sum += texture2D(texture0, tap).r * weight;
			weight_sum += weight;
		}
	}

	gl_FragColor = vec4(vec3(sum / max(weight_sum, 1.0e-4)), 1.0);
}
