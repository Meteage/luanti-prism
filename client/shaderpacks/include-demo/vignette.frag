uniform sampler2D texture0;
uniform lowp float u_strength;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

#include "lib/common.glsl"

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;
	float luma = sp_luma(color);
	color = mix(vec3(luma), color, 0.92);
	color = sp_vignette(color, varTexCoord.st, u_strength);
	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
