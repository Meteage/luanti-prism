// Vista volumetric cloud layer.
//
// Inspired by the cloud systems in modern Minecraft shader packs: intersect the
// camera ray with a cloud slab, march a 3D density field, and light each sample
// with a short march toward the sun. Vista renders two layers:
//   - a low cumulus/stratocumulus layer
//   - a thin high altocumulus/cirrus layer
//
// The low-frequency coverage mask in cloud_common.glsl creates open gaps between
// cloud clusters instead of a uniform field. The engine's box cloud mesh is
// hidden by hide_clouds.frag.

uniform sampler2D texture0; // depth
uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform vec3 cameraOffset;
uniform vec3 sunPosition;
uniform vec3 sunColor;
uniform vec3 moonColor;
uniform vec3 skyColor;
uniform vec3 dayLight;
uniform float worldTime;
uniform int shaderPackQuality;

// Low layer.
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
uniform float u_cloud_clustering;

// High thin layer.
uniform float u_cloud_high_altitude;
uniform float u_cloud_high_thickness;
uniform float u_cloud_high_coverage;
uniform float u_cloud_high_density;
uniform float u_cloud_high_noise_scale;
uniform float u_cloud_high_speed;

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

	vec3 camRel = (modelViewInverse * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
	vec3 farRel = worldRelFromDepth(uv, 1.0);
	vec3 rayDir = normalize(farRel - camRel);

	float sceneDist = 1.0e7;
	if (depth < 0.99999) {
		vec3 sceneRel = worldRelFromDepth(uv, depth);
		sceneDist = length(sceneRel - camRel);
	}

	float maxDist = max(u_cloud_max_distance * VISTA_CLOUD_NODE_SCALE,
			100.0);
	vec3 lightDir = normalize(sunPosition);
	float sunUp = max(lightDir.y, 0.0);
	float moonUp = max(-lightDir.y, 0.0);
	vec3 lightColor = sunColor * sunUp + moonColor * moonUp * 0.25;
	float phase = 0.35 + 0.65 * pow(max(dot(rayDir, lightDir), 0.0), 8.0);
	vec3 ambient = skyColor * 0.35 + dayLight * 0.22;

	int lowSteps = shaderPackQuality == 2 ? 18 :
			(shaderPackQuality == 1 ? 12 : 8);
	int lowLightSteps = shaderPackQuality == 2 ? 4 :
			(shaderPackQuality == 1 ? 3 : 2);
	int highSteps = shaderPackQuality == 2 ? 8 :
			(shaderPackQuality == 1 ? 6 : 4);

	float lowBottom = u_cloud_altitude * VISTA_CLOUD_NODE_SCALE -
			cameraOffset.y;
	float lowTop = lowBottom + max(u_cloud_thickness *
			VISTA_CLOUD_NODE_SCALE, 1.0);
	float highBottom = u_cloud_high_altitude * VISTA_CLOUD_NODE_SCALE -
			cameraOffset.y;
	float highTop = highBottom + max(u_cloud_high_thickness *
			VISTA_CLOUD_NODE_SCALE, 1.0);

	// The high layer is normally behind the low layer. It is intentionally
	// cheap: fewer steps, no separate light march, low density.
	vec4 high = vistaCloudLayer(camRel, rayDir, sceneDist, maxDist,
			highBottom, highTop, u_cloud_high_coverage,
			u_cloud_high_density, u_cloud_high_noise_scale,
			u_cloud_high_speed, worldTime, u_cloud_clustering,
			highSteps, 2, lightDir, lightColor, ambient, phase,
			u_cloud_extinction, u_cloud_brightness,
			u_cloud_light_absorption);

	vec4 low = vistaCloudLayer(camRel, rayDir, sceneDist, maxDist,
			lowBottom, lowTop, u_cloud_coverage, u_cloud_density,
			u_cloud_noise_scale, u_cloud_speed, worldTime,
			u_cloud_clustering, lowSteps, lowLightSteps, lightDir,
			lightColor, ambient, phase, u_cloud_extinction,
			u_cloud_brightness, u_cloud_light_absorption);

	vec3 color = low.rgb + (1.0 - low.a) * high.rgb;
	float alpha = low.a + (1.0 - low.a) * high.a;
	if (alpha < 0.02) {
		gl_FragColor = vec4(0.0);
		return;
	}

	gl_FragColor = vec4(max(color, vec3(0.0)), alpha);
}
