// Composite the half-resolution volumetric cloud layer over the graded scene.
//
// clouds_layer.frag writes straight (non-premultiplied) cloud scattering and
// alpha, so the usual source-over formula reconstructs both the covered and
// uncovered parts. A one-step dither avoids banding in soft cloud gradients.

uniform sampler2D texture0; // graded scene
uniform sampler2D texture1; // buffer.cloud

CENTROID_ VARYING_ mediump vec2 varTexCoord;

float hash12(vec2 p)
{
	return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 scene = texture2D(texture0, uv).rgb;
	vec4 cloud = texture2D(texture1, uv);

	vec3 color = scene * (1.0 - cloud.a) + cloud.rgb;
	float dither = (hash12(gl_FragCoord.xy) - 0.5) / 255.0;
	gl_FragColor = vec4(clamp(color + dither, 0.0, 1.0), 1.0);
}
