uniform sampler2D texture0;
uniform sampler2D u_texture_checker;
uniform lowp float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec3 scene = texture2D(texture0, varTexCoord.st).rgb;
	// The checker is 4x4 with wrap = repeat, so multiplying the coordinates
	// by 2 tiles it into an 8x8 pattern on screen.
	vec3 checker = texture2D(u_texture_checker, varTexCoord.st * 2.0).rgb;
	gl_FragColor = vec4(mix(scene, checker, clamp(u_strength, 0.0, 1.0)),
			1.0);
}
