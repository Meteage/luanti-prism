// Add the blurred bright buffer to the untouched scene.
//
// `original` is used instead of `scene` because the blur passes wrote named
// buffers; the previous pass output is not the sharp scene.

uniform sampler2D texture0; // original scene
uniform sampler2D texture1; // buffer.blur2
uniform float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 scene = texture2D(texture0, varTexCoord.st).rgb;
	vec3 bloom = texture2D(texture1, varTexCoord.st).rgb;

	// Adding bloom can push bright pixels above 1.0; the output target
	// (screen or an LDR buffer) clamps them. Do not clamp here so an HDR
	// input is preserved when the pipeline uses a float target.
	vec3 result = scene + bloom * clamp(u_strength, 0.0, 2.0);
	gl_FragColor = vec4(result, 1.0);
}
