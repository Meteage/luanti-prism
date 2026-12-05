// Vista cloud fragment shader.
//
// Luanti's cloud mesh is a set of box faces. The built-in shader fills those
// faces with a flat color, which makes a nearby cloud look like a sharp grey
// slab. This shader keeps the same geometry but:
//   - fades the UV borders of every face, so the rectangular edges disappear;
//   - adds 3D value-noise density, so faces get irregular bright/dark patches;
//   - lifts the cloud toward white and adds a soft silver edge;
//   - keeps the engine's cloud fog so distance still works.
//
// shaderPackQuality selects 2/2/3 noise octaves; the difference is small but
// saves work on the low tier.

uniform lowp vec4 fogColor;
uniform float fogDistance;
uniform float fogShadingParameter;
uniform int shaderPackQuality;

VARYING_ lowp vec4 varColor;
VARYING_ lowp vec2 varUV;
VARYING_ highp vec3 varPos;
VARYING_ highp vec3 varNormal;
VARYING_ highp vec3 eyeVec;

float hash31(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.yzx + 33.33);
	return fract((p.x + p.y) * p.z);
}

float valueNoise3(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);

	float n000 = hash31(i + vec3(0.0, 0.0, 0.0));
	float n100 = hash31(i + vec3(1.0, 0.0, 0.0));
	float n010 = hash31(i + vec3(0.0, 1.0, 0.0));
	float n110 = hash31(i + vec3(1.0, 1.0, 0.0));
	float n001 = hash31(i + vec3(0.0, 0.0, 1.0));
	float n101 = hash31(i + vec3(1.0, 0.0, 1.0));
	float n011 = hash31(i + vec3(0.0, 1.0, 1.0));
	float n111 = hash31(i + vec3(1.0, 1.0, 1.0));

	float nx00 = mix(n000, n100, f.x);
	float nx10 = mix(n010, n110, f.x);
	float nx01 = mix(n001, n101, f.x);
	float nx11 = mix(n011, n111, f.x);

	float nxy0 = mix(nx00, nx10, f.y);
	float nxy1 = mix(nx01, nx11, f.y);
	return mix(nxy0, nxy1, f.z);
}

float cloudNoise(vec3 p)
{
	float n = valueNoise3(p);
	n += 0.5 * valueNoise3(p * 2.03 + vec3(17.1, 5.3, 11.7));
	float norm = 1.5;

	if (shaderPackQuality >= 1) {
		n += 0.25 * valueNoise3(p * 4.07 + vec3(31.7, 23.9, 7.3));
		norm += 0.25;
	}

	return n / norm;
}

void main(void)
{
	// Larger, slower noise gives billowy patches instead of high-frequency
	// static. The mesh already provides a reliable face normal, so horizontal
	// top/bottom faces are not UV-faded (that would create seams at every
	// cell boundary); only vertical faces fade their border.
	float n = cloudNoise(varPos * 0.0045);
	float density = smoothstep(0.32, 0.72, n);

	float distance = length(eyeVec);
	// Very close cloud faces are huge and would otherwise fill the screen as
	// an opaque slab. Ease them toward translucent haze instead.
	float near_fade = smoothstep(30.0, 140.0, distance);
	float alpha = varColor.a * mix(0.3, 1.0, near_fade) *
			mix(0.55, 1.0, density);

	float side_fade = 1.0;
	if (abs(varNormal.y) < 0.5) {
		vec2 edge = min(varUV, vec2(1.0) - varUV);
		side_fade = smoothstep(0.0, 0.12, min(edge.x, edge.y));
		alpha *= side_fade;
	}

	vec3 color = varColor.rgb;
	color = mix(color, vec3(1.0), 0.3 * density);
	// A faint bright rim on the eroded vertical faces, like a silver lining.
	color += vec3(0.05) * (1.0 - density) * (1.0 - abs(varNormal.y));

	// Keep the top brighter and the underside a little darker even when the
	// world lighting is flat.
	float up = clamp(varNormal.y * 0.5 + 0.5, 0.0, 1.0);
	color *= mix(0.88, 1.06, up);

	float clarity = clamp(fogShadingParameter -
			fogShadingParameter * distance / fogDistance, 0.0, 1.0);
	color = mix(fogColor.rgb, color, clarity);

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), alpha);
}

