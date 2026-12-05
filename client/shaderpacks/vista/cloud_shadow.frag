// Soft terrain cloud shadows.
//
// For each terrain pixel, march a short ray toward the sun through the lower
// cloud layer and turn the accumulated density into a visibility factor. The
// result is stored at half resolution and multiplied into the graded scene by
// clouds_composite.frag. Sky pixels stay at 1.0.

uniform sampler2D texture0; // depth
uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform vec3 cameraOffset;
uniform vec3 sunPosition;
uniform float worldTime;
uniform int shaderPackQuality;

uniform float u_cloud_altitude;
uniform float u_cloud_thickness;
uniform float u_cloud_coverage;
uniform float u_cloud_density;
uniform float u_cloud_noise_scale;
uniform float u_cloud_speed;
uniform float u_cloud_clustering;
uniform float u_cloud_shadow_strength;

#include "cloud_common.glsl"

CENTROID_ VARYING_ mediump vec2 varTexCoord;

vec3 worldRelFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	view.xyz /= max(view.w, 1.0e-6);
	vec4 world = modelViewInverse * vec4(view.xyz, 1.0);
	return world.xyz;
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	float depth = texture2D(texture0, uv).r;
	if (depth >= 0.99999) {
		gl_FragColor = vec4(1.0);
		return;
	}

	vec3 sunDir = normalize(sunPosition);
	if (sunDir.y <= 0.01) {
		gl_FragColor = vec4(1.0);
		return;
	}

	vec3 sceneRel = worldRelFromDepth(uv, depth);
	float bottom = u_cloud_altitude * VISTA_CLOUD_NODE_SCALE -
			cameraOffset.y;
	float top = bottom + max(u_cloud_thickness *
			VISTA_CLOUD_NODE_SCALE, 1.0);

	float ta = (bottom - sceneRel.y) / sunDir.y;
	float tb = (top - sceneRel.y) / sunDir.y;
	float t0 = max(min(ta, tb), 0.0);
	float t1 = max(ta, tb);
	if (t1 <= t0) {
		gl_FragColor = vec4(1.0);
		return;
	}

	int steps = shaderPackQuality == 2 ? 8 :
			(shaderPackQuality == 1 ? 6 : 4);
	float stepLen = (t1 - t0) / float(steps);
	// A fixed mid-step offset keeps the half-resolution shadow smooth; a
	// per-pixel hash here turns into visible grain on close terrain.
	float dither = 0.5 * stepLen;
	vec3 rayPos = sceneRel + sunDir * (t0 + dither);
	float opticalDepth = 0.0;

	for (int i = 0; i < VISTA_CLOUD_MAX_STEPS; i++) {
		if (i >= steps || i >= 8)
			break;
		opticalDepth += vistaCloudDensity(rayPos, bottom, top,
				u_cloud_coverage, u_cloud_density,
				u_cloud_noise_scale, u_cloud_speed, worldTime,
				u_cloud_clustering) * stepLen;
		rayPos += sunDir * stepLen;
	}

	float shadow = exp(-opticalDepth *
			max(u_cloud_shadow_strength, 0.0));
	gl_FragColor = vec4(clamp(shadow, 0.5, 1.0), 0.0, 0.0, 1.0);
}
