// Small 3x3 blur for the half-resolution cloud layer.
//
// The raymarch uses a per-pixel dither and a distance fade. At grazing angles
// that can leave isolated bright samples, which upscale into sparkling white
// specks near the horizon. A tiny blur on the cloud color/alpha removes them
// before the full-resolution composite.

uniform sampler2D texture0; // buffer.cloud
uniform vec2 texelSize0;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec4 sum = vec4(0.0);

	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			sum += texture2D(texture0,
					uv + vec2(float(x), float(y)) * texelSize0);
		}
	}

	gl_FragColor = sum / 9.0;
}
