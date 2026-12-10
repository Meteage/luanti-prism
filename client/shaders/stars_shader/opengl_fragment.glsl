uniform lowp vec4 materialColor;

void main(void)
{
	// The hook can recolor the sky backdrop through this copy; the uniform
	// itself is read-only.
	vec4 sky_color = materialColor;

	// SHADERPACK_STARS_HOOK

	gl_FragColor = sky_color;
}
