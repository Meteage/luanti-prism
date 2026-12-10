// Second pre-3D pass: a tileable stripe/checker pattern for the second
// material texture slot (u_pack_texture2).
CENTROID_ VARYING_ mediump vec2 varTexCoord;

void main(void)
{
	vec2 uv = varTexCoord.st * 16.0;
	float stripes = 0.5 + 0.5 * sin((uv.x + uv.y) * 3.14159);
	float checker = step(0.5, fract(uv.x)) * step(0.5, fract(uv.y));
	float value = mix(stripes, checker, 0.35);
	gl_FragColor = vec4(vec3(0.15 + 0.45 * value), 1.0);
}
