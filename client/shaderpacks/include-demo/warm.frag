uniform sampler2D texture0;
uniform lowp float u_warmth;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

#include "lib/common.glsl"

void main(void)
{
	vec3 color = texture2D(texture0, varTexCoord.st).rgb;
	color = sp_soft_contrast(color, 0.18);
	color *= mix(vec3(1.0), vec3(1.08, 1.0, 0.90),
			clamp(u_warmth, 0.0, 1.0));
	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
