// Final pass: add the light shafts on top of the graded scene + clouds and
// write the screen. Keeping this separate lets the composite pass stay at four
// inputs while the shafts and cloud buffers are combined here.

uniform sampler2D texture0; // buffer.clouded
uniform sampler2D texture1; // buffer.shafts_blur

uniform vec3 sunColor;
uniform float u_shaft_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;
	float shafts = texture2D(texture1, varTexCoord.st).r;

	// Additive scattering tinted by the sun. Clamped so a very low sun cannot
	// blow out the corners of the frame.
	color += sunColor * shafts * clamp(u_shaft_strength, 0.0, 2.0) * 0.6;

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
