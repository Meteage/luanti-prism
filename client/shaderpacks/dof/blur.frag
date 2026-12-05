// Half-resolution 3x3 depth-aware blur (9 taps).
//
// The depth input keeps the sky from blurring into nearby geometry: taps that
// land on a very different linear depth are weighted down. The tap spacing is
// doubled because this pass renders at half resolution, so a step of one
// half-resolution texel is two full-resolution texels.

uniform sampler2D texture0; // scene
uniform sampler2D texture1; // depth
uniform vec2 texelSize0;
uniform float near;
uniform float far;
uniform float u_blur_radius;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

float linearDepth(float depth)
{
	// Raw OpenGL depth is non-linear. Convert it to a view-space distance so
	// the depth rejection behaves the same near and far from the camera.
	float z = depth * 2.0 - 1.0;
	return (2.0 * near * far) / (far + near - z * (far - near));
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	float center_depth = linearDepth(texture2D(texture1, uv).r);
	vec2 step = texelSize0 * 2.0 * max(u_blur_radius, 0.25);

	vec3 color = texture2D(texture0, uv).rgb * 4.0;
	float weight = 4.0;

	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			if (x == 0 && y == 0)
				continue;

			// Gaussian-ish weights: 2 on the axes, 1 on the diagonals.
			float tap_weight = (x == 0 || y == 0) ? 2.0 : 1.0;
			vec2 tap_uv = uv + vec2(float(x), float(y)) * step;
			float tap_depth = linearDepth(texture2D(texture1, tap_uv).r);
			// Softly reject taps that cross a large depth discontinuity.
			float similar = 1.0 - smoothstep(0.5, 6.0,
					abs(tap_depth - center_depth));
			color += texture2D(texture0, tap_uv).rgb * tap_weight * similar;
			weight += tap_weight * similar;
		}
	}

	gl_FragColor = vec4(color / weight, 1.0);
}
