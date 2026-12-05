// Copy the current TAA slot to the screen.
//
// The previous pass wrote `buffer.frame` (a history buffer), so the `scene`
// input is its current slot. The next frame reads the same buffer through
// `history.frame`.

uniform sampler2D texture0; // scene = current buffer.frame slot

CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	gl_FragColor = vec4(texture2D(texture0, varTexCoord.st).rgb, 1.0);
}
