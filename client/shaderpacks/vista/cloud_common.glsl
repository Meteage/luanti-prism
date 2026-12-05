// Shared Vista cloud helpers.
//
// Included by clouds_layer.frag. Keep this file GLSL ES 1.0 compatible:
// constant loop bounds only, no dynamic arrays, no textureLod.
//
// The density model is a 3D value-noise field multiplied by a slow 2D coverage
// mask. The mask creates large open gaps between cloud clusters instead of the
// uniform "field of puffs" you get from 3D noise alone.

#ifndef VISTA_CLOUD_COMMON
#define VISTA_CLOUD_COMMON

const float VISTA_CLOUD_NODE_SCALE = 10.0;
const int VISTA_CLOUD_MAX_STEPS = 18;
const int VISTA_CLOUD_MAX_LIGHT_STEPS = 4;

float vistaCloudHash12(vec2 p)
{
	return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

float vistaCloudHash31(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.yzx + 33.33);
	return fract((p.x + p.y) * p.z);
}

float vistaCloudNoise3(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);

	float n000 = vistaCloudHash31(i + vec3(0.0, 0.0, 0.0));
	float n100 = vistaCloudHash31(i + vec3(1.0, 0.0, 0.0));
	float n010 = vistaCloudHash31(i + vec3(0.0, 1.0, 0.0));
	float n110 = vistaCloudHash31(i + vec3(1.0, 1.0, 0.0));
	float n001 = vistaCloudHash31(i + vec3(0.0, 0.0, 1.0));
	float n101 = vistaCloudHash31(i + vec3(1.0, 0.0, 1.0));
	float n011 = vistaCloudHash31(i + vec3(0.0, 1.0, 1.0));
	float n111 = vistaCloudHash31(i + vec3(1.0, 1.0, 1.0));

	float nx00 = mix(n000, n100, f.x);
	float nx10 = mix(n010, n110, f.x);
	float nx01 = mix(n001, n101, f.x);
	float nx11 = mix(n011, n111, f.x);
	float nxy0 = mix(nx00, nx10, f.y);
	float nxy1 = mix(nx01, nx11, f.y);
	return mix(nxy0, nxy1, f.z);
}

float vistaCloudNoise2(vec2 p)
{
	vec2 i = floor(p);
	vec2 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);

	float n00 = vistaCloudHash12(i);
	float n10 = vistaCloudHash12(i + vec2(1.0, 0.0));
	float n01 = vistaCloudHash12(i + vec2(0.0, 1.0));
	float n11 = vistaCloudHash12(i + vec2(1.0, 1.0));

	return mix(mix(n00, n10, f.x), mix(n01, n11, f.x), f.y);
}

float vistaCloudNoise3Detail(vec3 p)
{
	float n = vistaCloudNoise3(p);
	n += 0.5 * vistaCloudNoise3(p * 2.02 + vec3(13.1, 7.7, 19.3));
	float norm = 1.5;

	if (shaderPackQuality >= 1) {
		n += 0.25 * vistaCloudNoise3(p * 4.03 + vec3(31.7, 11.3, 5.9));
		norm += 0.25;
	}
	if (shaderPackQuality >= 2) {
		n += 0.125 * vistaCloudNoise3(p * 8.07 + vec3(3.1, 41.7, 27.9));
		norm += 0.125;
	}

	return n / norm;
}

float vistaCloudMask(vec2 p)
{
	float n = vistaCloudNoise2(p);
	n += 0.5 * vistaCloudNoise2(p * 2.1 + vec2(17.3, 5.9));
	return smoothstep(0.35, 0.68, n / 1.5);
}

float vistaCloudDensity(vec3 relPos, float bottom, float top,
		float coverage, float density, float noiseScale, float speed,
		float time, float clustering)
{
	float height = (relPos.y - bottom) / max(top - bottom, 1.0);
	float shape = smoothstep(0.0, 0.25, height) *
			(1.0 - smoothstep(0.68, 1.0, height));
	if (shape <= 0.0)
		return 0.0;

	vec3 wind = vec3(time * speed * VISTA_CLOUD_NODE_SCALE, 0.0, 0.0);
	vec3 p = relPos + wind;

	float n = vistaCloudNoise3Detail(p * noiseScale);
	float base = smoothstep(1.0 - clamp(coverage, 0.0, 1.0), 1.0, n);
	float mask = vistaCloudMask(p.xz * noiseScale * 0.35);
	return base * shape * density * mix(1.0, mask, clamp(clustering, 0.0, 1.0));
}

vec4 vistaCloudLayer(vec3 camRel, vec3 rayDir, float sceneDist, float maxDist,
		float bottom, float top, float coverage, float density,
		float noiseScale, float speed, float time, float clustering,
		int steps, int lightSteps, vec3 sunDir, vec3 lightColor,
		vec3 ambient, float phase, float extinction, float brightness,
		float lightAbsorption)
{
	if (abs(rayDir.y) < 1.0e-4)
		return vec4(0.0);

	float ta = (bottom - camRel.y) / rayDir.y;
	float tb = (top - camRel.y) / rayDir.y;
	float t0 = max(min(ta, tb), 0.0);
	float t1 = min(min(max(ta, tb), sceneDist), maxDist);
	if (t1 <= t0)
		return vec4(0.0);

	float stepLen = (t1 - t0) / float(steps);
	float dither = vistaCloudHash12(gl_FragCoord.xy) * stepLen;
	vec3 rayPos = camRel + rayDir * (t0 + dither);
	float t = t0 + dither;
	float transmittance = 1.0;
	vec3 scattering = vec3(0.0);

	for (int i = 0; i < VISTA_CLOUD_MAX_STEPS; i++) {
		if (i >= steps)
			break;

		float densityAtPos = vistaCloudDensity(rayPos, bottom, top,
				coverage, density, noiseScale, speed, time, clustering);
		densityAtPos *= 1.0 - smoothstep(maxDist * 0.7, maxDist, t);
		if (densityAtPos > 0.001) {
			float ext = densityAtPos * max(extinction, 0.0) * stepLen;
			float stepTransmittance = exp(-ext);

			float lightDensity = 0.0;
			for (int j = 0; j < VISTA_CLOUD_MAX_LIGHT_STEPS; j++) {
				if (j >= lightSteps)
					break;
				vec3 lightPos = rayPos + sunDir * (float(j + 1) *
						stepLen * 1.5);
				lightDensity += vistaCloudDensity(lightPos, bottom, top,
						coverage, density, noiseScale, speed, time,
						clustering) * stepLen * 1.5;
			}

			float sunTerm = exp(-lightDensity * max(lightAbsorption, 0.0)) *
					phase;
			vec3 light = ambient + lightColor * sunTerm;
			scattering += transmittance * (1.0 - stepTransmittance) *
					light * max(brightness, 0.0);
			transmittance *= stepTransmittance;

			if (transmittance < 0.035)
				break;
		}

		rayPos += rayDir * stepLen;
		t += stepLen;
	}

	return vec4(max(scattering, vec3(0.0)),
			clamp(1.0 - transmittance, 0.0, 1.0));
}

#endif
