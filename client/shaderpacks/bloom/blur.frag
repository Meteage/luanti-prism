// Separable 9-tap Gaussian blur.
//
// `u_direction` is provided per pass: (1, 0) for the horizontal pass and
// (0, 1) for the vertical pass. `texelSize0` is the size of one texel of the
// first input at its own resolution, so the blur width scales with the
// downsample chain.
//
// Weights are unrolled instead of stored in an array because GLSL ES 1.0 does
// not allow array constructors or initializers.

uniform sampler2D texture0;
uniform vec2 texelSize0;
uniform vec2 u_direction;
uniform float u_radius;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec2 offsetStep = texelSize0 * u_direction * max(u_radius, 0.1);

	// Symmetric Gaussian weights for taps -4..4 (sum = 25).
	vec3 color = texture2D(texture0, uv).rgb * 5.0;
	float total = 5.0;

	color += texture2D(texture0, uv + offsetStep).rgb * 4.0;
	color += texture2D(texture0, uv - offsetStep).rgb * 4.0;
	total += 8.0;

	color += texture2D(texture0, uv + offsetStep * 2.0).rgb * 3.0;
	color += texture2D(texture0, uv - offsetStep * 2.0).rgb * 3.0;
	total += 6.0;

	color += texture2D(texture0, uv + offsetStep * 3.0).rgb * 2.0;
	color += texture2D(texture0, uv - offsetStep * 3.0).rgb * 2.0;
	total += 4.0;

	color += texture2D(texture0, uv + offsetStep * 4.0).rgb;
	color += texture2D(texture0, uv - offsetStep * 4.0).rgb;
	total += 2.0;

	gl_FragColor = vec4(color / total, 1.0);
}
