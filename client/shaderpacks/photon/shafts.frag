// Volumetric light shafts (god rays).
//
// The engine sky is bright and geometry occludes it, so a radial accumulation
// of the "is this sample sky?" mask toward the sun produces the classic
// crepuscular rays through trees and cloud gaps. Runs at half resolution
// because the result is low frequency by nature.

uniform sampler2D texture0; // depth
uniform sampler2D texture1; // buffer.cloud (raw, half resolution)

uniform mat4 viewMatrix;
uniform mat4 projectionMatrix;
uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;

uniform vec3 sunPosition;
uniform float u_shaft_length;
uniform float u_shaft_decay;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

const int STEPS = 24;

// World-space camera ray for a screen position.
vec3 screenRay(vec2 uv)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	view /= view.w;
	return normalize((modelViewInverse * vec4(view.xyz, 0.0)).xyz);
}

// 1.0 where the sample is open sky, shaped by the angle to the sun. Clouds
// occlude the sky too, which is what turns the accumulation into beams: light
// streams through the gaps instead of flooding the whole frame.
float skyMask(vec2 uv, vec3 sunDir)
{
	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
		return 0.0;
	if (texture2D(texture0, uv).r < 0.99999)
		return 0.0;
	float clouds = clamp(texture2D(texture1, uv).a, 0.0, 1.0);
	float influence = max(dot(screenRay(uv), sunDir), 0.0);
	return influence * influence * (1.0 - clouds * 0.9);
}

void main(void)
{
	vec3 sunDir = normalize(sunPosition);
	vec2 uv = varTexCoord.st;

	// Project the sun direction into screen space. w <= 0 means it is behind
	// the camera, so no rays are produced.
	vec4 sun_clip = projectionMatrix * (viewMatrix * vec4(sunDir, 0.0));
	float in_front = step(1.0e-4, sun_clip.w);
	vec2 sun_uv = sun_clip.xy / max(sun_clip.w, 1.0e-4) * 0.5 + 0.5;

	// Fade the effect out when the sun is below the horizon or very high.
	float sun_up = smoothstep(-0.02, 0.06, sunDir.y) *
			(1.0 - smoothstep(0.35, 0.75, sunDir.y));

	vec2 delta = (sun_uv - uv) * (u_shaft_length / float(STEPS));
	vec2 coord = uv;
	float sum = 0.0;
	float weight = 0.0;
	float decay = 1.0;

	for (int i = 0; i < STEPS; ++i) {
		coord += delta;
		sum += skyMask(coord, sunDir) * decay;
		weight += decay;
		decay *= u_shaft_decay;
	}

	// Normalise by the accumulated weight so longer rays stay stable, then
	// keep only the part that is not already covered by the local mask. The
	// subtraction removes the smooth part of the sky glow, leaving the shafts
	// that the occluders carve out.
	float local = skyMask(uv, sunDir);
	float rays = max(sum / max(weight, 1.0e-4) - local * 0.85, 0.0);
	rays = min(rays, 0.8);
	rays *= local * 0.25 + 0.75;
	rays *= in_front * sun_up;

	gl_FragColor = vec4(vec3(rays), 1.0);
}
