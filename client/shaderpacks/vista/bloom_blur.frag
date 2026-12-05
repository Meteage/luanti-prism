// Separable Gaussian bloom blur with a quality-scaled tap count.
//
// shaderPackQuality 0 keeps only the first ring, 1 adds two more rings and 2
// uses the full 9-tap kernel. The weighted sum is renormalized after the
// quality cut so the brightness stays stable between tiers.

uniform sampler2D texture0;
uniform vec2 texelSize0;
uniform vec2 u_direction;
uniform float u_bloom_radius;
uniform int shaderPackQuality;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec2 offset = texelSize0 * u_direction * max(u_bloom_radius, 0.1);

	vec3 color = texture2D(texture0, uv).rgb * 5.0;
	float total = 5.0;

	// Ring 1 (always).
	color += texture2D(texture0, uv + offset).rgb * 4.0;
	color += texture2D(texture0, uv - offset).rgb * 4.0;
	total += 8.0;

	if (shaderPackQuality >= 1) {
		color += texture2D(texture0, uv + offset * 2.0).rgb * 3.0;
		color += texture2D(texture0, uv - offset * 2.0).rgb * 3.0;
		total += 6.0;

		color += texture2D(texture0, uv + offset * 3.0).rgb * 2.0;
		color += texture2D(texture0, uv - offset * 3.0).rgb * 2.0;
		total += 4.0;
	}

	if (shaderPackQuality >= 2) {
		color += texture2D(texture0, uv + offset * 4.0).rgb;
		color += texture2D(texture0, uv - offset * 4.0).rgb;
		total += 2.0;
	}

	gl_FragColor = vec4(color / total, 1.0);
}
