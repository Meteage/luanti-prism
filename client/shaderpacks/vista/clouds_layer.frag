// Vista volumetric cloud layer.
//
// This is a compact screen-space raymarch, inspired by the cloud layers in
// modern Minecraft shader packs: a single cloud slab is intersected with the
// camera ray, march through a 3D density field, and light it with a few steps
// toward the sun. The engine's box cloud mesh is hidden by `hide_clouds.frag`.
//
// The pass renders at half resolution (`buffer.cloud.scale = 0.5`), so the
// raymarch stays affordable; clouds_composite.frag upsamples it over the graded
// scene. Quality tiers select 8/12/18 primary steps and 2/3/4 light steps.

uniform sampler2D texture0; // depth
uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform vec3 cameraPosition;
uniform vec3 cameraOffset;
uniform vec3 sunPosition;
uniform vec3 sunColor;
uniform vec3 moonColor;
uniform vec3 skyColor;
uniform vec3 dayLight;
uniform float worldTime;
uniform int shaderPackQuality;

uniform float u_cloud_altitude;
uniform float u_cloud_thickness;
uniform float u_cloud_coverage;
uniform float u_cloud_density;
uniform float u_cloud_extinction;
uniform float u_cloud_brightness;
uniform float u_cloud_light_absorption;
uniform float u_cloud_noise_scale;
uniform float u_cloud_speed;
uniform float u_cloud_max_distance;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

const int MAX_STEPS = 18;
const int MAX_LIGHT_STEPS = 4;
const float NODE_SCALE = 10.0;

float hash12(vec2 p)
{
	return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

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
	n += 0.5 * valueNoise3(p * 2.02 + vec3(13.1, 7.7, 19.3));
	float norm = 1.5;

	if (shaderPackQuality >= 1) {
		n += 0.25 * valueNoise3(p * 4.03 + vec3(31.7, 11.3, 5.9));
		norm += 0.25;
	}
	if (shaderPackQuality >= 2) {
		n += 0.125 * valueNoise3(p * 8.07 + vec3(3.1, 41.7, 27.9));
		norm += 0.125;
	}

	return n / norm;
}

vec3 worldRelFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	view.xyz /= max(view.w, 1.0e-6);
	vec4 world = modelViewInverse * vec4(view.xyz, 1.0);
	return world.xyz;
}

float densityAt(vec3 relPos, float bottom, float top)
{
	float height = (relPos.y - bottom) / max(top - bottom, 1.0);
	float shape = smoothstep(0.0, 0.25, height) *
			(1.0 - smoothstep(0.68, 1.0, height));
	if (shape <= 0.0)
		return 0.0;

	vec3 wind = vec3(worldTime * u_cloud_speed * NODE_SCALE, 0.0, 0.0);
	float n = cloudNoise((relPos + wind) * u_cloud_noise_scale);
	float coverage = smoothstep(1.0 - clamp(u_cloud_coverage, 0.0, 1.0), 1.0, n);
	return coverage * shape * max(u_cloud_density, 0.0);
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	float depth = texture2D(texture0, uv).r;

	vec3 camRel = (modelViewInverse * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
	vec3 farRel = worldRelFromDepth(uv, 1.0);
	vec3 rayDir = normalize(farRel - camRel);

	float scene_dist = 1.0e7;
	if (depth < 0.99999) {
		vec3 sceneRel = worldRelFromDepth(uv, depth);
		scene_dist = length(sceneRel - camRel);
	}

	float bottom = u_cloud_altitude * NODE_SCALE - cameraOffset.y;
	float top = bottom + max(u_cloud_thickness * NODE_SCALE, 1.0);

	// Intersect the camera ray with the cloud slab. If the ray is parallel to
	// the slab or the scene is closer, there is nothing to draw.
	if (abs(rayDir.y) < 1.0e-4) {
		gl_FragColor = vec4(0.0);
		return;
	}
	float ta = (bottom - camRel.y) / rayDir.y;
	float tb = (top - camRel.y) / rayDir.y;
	float t0 = max(min(ta, tb), 0.0);
	float t1 = max(ta, tb);
	float max_dist = max(u_cloud_max_distance * NODE_SCALE, 100.0);
	// Fade the layer out before the raymarch cutoff. Without this, grazing
	// rays near the horizon produce sparse, sparkling samples.
	t1 = min(min(t1, scene_dist), max_dist);
	if (t1 <= t0) {
		gl_FragColor = vec4(0.0);
		return;
	}

	int steps = shaderPackQuality == 2 ? 18 :
			(shaderPackQuality == 1 ? 12 : 8);
	int light_steps = shaderPackQuality == 2 ? 4 :
			(shaderPackQuality == 1 ? 3 : 2);
	float step_len = (t1 - t0) / float(steps);
	float dither = hash12(gl_FragCoord.xy) * step_len;

	vec3 rayPos = camRel + rayDir * (t0 + dither);
	float t = t0 + dither;
	vec3 lightDir = normalize(sunPosition);
	float sun_up = max(lightDir.y, 0.0);
	float moon_up = max(-lightDir.y, 0.0);
	vec3 lightColor = sunColor * sun_up + moonColor * moon_up * 0.25;
	float phase = 0.35 + 0.65 * pow(max(dot(rayDir, lightDir), 0.0), 8.0);
	vec3 ambient = skyColor * 0.35 + dayLight * 0.22;

	float transmittance = 1.0;
	vec3 scattering = vec3(0.0);

	for (int i = 0; i < MAX_STEPS; i++) {
		if (i >= steps)
			break;

		float density = densityAt(rayPos, bottom, top);
		density *= 1.0 - smoothstep(max_dist * 0.7, max_dist, t);
		if (density > 0.001) {
			float extinction = density * max(u_cloud_extinction, 0.0) * step_len;
			float step_transmittance = exp(-extinction);

			// Cheap secondary march toward the sun. It gives the cloud a
			// bright rim and darker cores without a shadow map.
			float light_density = 0.0;
			for (int j = 0; j < MAX_LIGHT_STEPS; j++) {
				if (j >= light_steps)
					break;
				vec3 lightPos = rayPos + lightDir * (float(j + 1) *
						step_len * 1.5);
				light_density += densityAt(lightPos, bottom, top) *
						step_len * 1.5;
			}
			float sun_term = exp(-light_density *
					max(u_cloud_light_absorption, 0.0)) * phase;

			vec3 light = ambient + lightColor * sun_term;
			scattering += transmittance * (1.0 - step_transmittance) *
					light * max(u_cloud_brightness, 0.0);
			transmittance *= step_transmittance;

			if (transmittance < 0.035)
				break;
		}

		rayPos += rayDir * step_len;
		t += step_len;
	}

	float alpha = clamp(1.0 - transmittance, 0.0, 1.0);
	// Drop sub-percent haze so isolated samples cannot become white specks
	// after the half-resolution buffer is upscaled.
	if (alpha < 0.02) {
		gl_FragColor = vec4(0.0);
		return;
	}
	gl_FragColor = vec4(max(scattering, vec3(0.0)), alpha);
}
