// Threshold extraction for the bloom chain.
//
// Luminance above the threshold is kept, scaled by how far it exceeds the
// threshold. A small soft knee avoids a hard edge when the scene gradient
// crosses the threshold, which otherwise shows up as a visible contour in the
// final glow.

uniform sampler2D texture0; // scene
uniform float u_threshold;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;
	float luma = dot(color, LUMA);

	// Soft-knee threshold: a quadratic ramp of width `knee` below the cutoff.
	float knee = max(u_threshold * 0.5, 0.001);
	float soft = clamp(luma - u_threshold + knee, 0.0, 2.0 * knee);
	soft = soft * soft / (4.0 * knee + 1.0e-4);
	float contribution = max(soft, luma - u_threshold) / max(luma, 1.0e-4);

	gl_FragColor = vec4(color * contribution, 1.0);
}
