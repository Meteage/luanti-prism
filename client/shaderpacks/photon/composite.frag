// Photon for Luanti - final composite.
//
// The engine draws its sky as a flat vertex-coloured dome and its sun/moon as
// small textured quads. This pass replaces every pixel without geometry with a
// procedural atmosphere instead: a horizon-to-zenith gradient, a warm twilight
// band around the sun, a sun and moon disc with glow, and a star field at
// night. Because the sky is rebuilt from the camera ray, it stays sharp at any
// resolution and does not depend on the engine sky mesh.
//
// Everything else keeps the Vista-style pipeline: depth-only AO, distance haze
// (only when the engine fog is off), soft bloom, a filmic shoulder and a
// restrained grade.

uniform sampler2D texture0; // original scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // buffer.ao_blur
uniform sampler2D texture3; // buffer.bloom2

uniform float near;
uniform float far;
uniform float fogDistance;
uniform float rainStrength;

uniform vec3 skyColor;
uniform vec3 dayLight;
uniform vec3 sunColor;
uniform vec3 moonColor;
uniform vec3 sunPosition;
uniform vec3 moonPosition;
uniform float worldTime;

uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;

uniform float u_ao_strength;
uniform float u_bloom_strength;
uniform float u_exposure;
uniform float u_contrast;
uniform float u_saturation;
uniform float u_warmth;
uniform float u_tonemap;
uniform float u_vignette;
uniform float u_haze_strength;
uniform float u_haze_density;

uniform float u_sky_sun_size;
uniform float u_sky_sun_glow;
uniform float u_sky_stars;
uniform float u_sky_horizon;
uniform float u_night_lift;
uniform float u_grain;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

float linearDepth(float depth)
{
	float z = depth * 2.0 - 1.0;
	return (2.0 * near * far) / (far + near - z * (far - near));
}

// Camera ray for a screen position, in world space.
vec3 screenRay(vec2 uv)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	view /= view.w;
	return normalize((modelViewInverse * vec4(view.xyz, 0.0)).xyz);
}

// Cheap 3D hash used for the star field and film grain.
float hash13(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.yzx + 33.33);
	return fract((p.x + p.y) * p.z);
}

// Procedural sky for a world-space view direction.
vec3 atmosphere(vec3 dir)
{
	float up = clamp(dir.y, -1.0, 1.0);
	float horizon = pow(clamp(1.0 - max(up, 0.0), 0.0, 1.0), 3.0);

	// 0 at night, 1 in full daylight, with a soft twilight ramp. The windows
	// are deliberately wide so dusk and dawn last a few in-game minutes
	// instead of a single frame.
	float day = smoothstep(-0.22, 0.10, sunPosition.y);
	float twilight = smoothstep(-0.30, 0.02, sunPosition.y) *
			(1.0 - smoothstep(0.10, 0.45, sunPosition.y));

	// Saturated zenith, pale horizon: the engine sky colour only tints the
	// result so the pack keeps its own look on any subgame palette.
	vec3 zenith_day = mix(vec3(0.10, 0.28, 0.62), skyColor * 0.72, 0.22);
	vec3 horizon_day = mix(vec3(0.52, 0.68, 0.92), skyColor, 0.30);
	// Rain greys the sky out instead of tinting it blue.
	zenith_day = mix(zenith_day, vec3(0.42, 0.46, 0.52), rainStrength * 0.55);
	horizon_day = mix(horizon_day, vec3(0.56, 0.58, 0.62), rainStrength * 0.55);
	vec3 day_sky = mix(zenith_day, horizon_day, clamp(horizon * u_sky_horizon, 0.0, 1.0));

	vec3 night_sky = vec3(0.006, 0.010, 0.026);
	vec3 sky = mix(night_sky, day_sky, day);

	// Warm band hugging the horizon around sunrise/sunset.
	vec3 twilight_col = mix(sunColor * 1.6, vec3(1.0, 0.38, 0.14), 0.55);
	sky = mix(sky, twilight_col, twilight * pow(horizon, 0.85) * 1.35);

	// Sun glow: a wide halo plus a tighter core.
	float sun_dot = max(dot(dir, normalize(sunPosition)), 0.0);
	sky += sunColor * pow(sun_dot, 6.0) * 0.20 * u_sky_sun_glow * day;
	sky += sunColor * pow(sun_dot, 90.0) * 0.65 * u_sky_sun_glow * day;

	// Sun disc, sized in cosine space so it stays round at any aspect ratio.
	float sun_cos = 1.0 - clamp(u_sky_sun_size, 0.00002, 0.004);
	float sun_mask = smoothstep(sun_cos, sun_cos + 0.00012, sun_dot);
	sky += mix(sunColor, vec3(1.0), 0.55) * sun_mask * 2.2 * day;

	// Moon disc and its cool halo at night.
	float moon_dot = max(dot(dir, normalize(moonPosition)), 0.0);
	float night = 1.0 - day;
	sky += moonColor * pow(moon_dot, 60.0) * 0.25 * night;
	float moon_mask = smoothstep(0.99985, 0.99995, moon_dot);
	sky += mix(moonColor, vec3(0.95, 0.97, 1.0), 0.6) * moon_mask * 0.9 * night;

	// Stars: sparse hashed points, faded out by daylight and near the horizon.
	if (u_sky_stars > 0.0 && night > 0.01 && up > 0.0) {
		vec3 cell = floor(dir * 420.0);
		float rnd = hash13(cell);
		float star = step(0.9975, rnd) * (1.0 - smoothstep(0.0, 0.25, horizon));
		sky += vec3(0.85, 0.9, 1.0) * star * night * u_sky_stars;
	}

	return sky;
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	float raw_depth = texture2D(texture1, uv).r;
	vec3 color;

	if (raw_depth >= 0.99999) {
		// No geometry: replace the engine sky and sun/moon quads.
		vec3 dir = screenRay(uv);
		color = atmosphere(dir);
	} else {
		color = texture2D(texture0, uv).rgb;

		float distance = linearDepth(raw_depth);

		// Ambient occlusion from the depth-reconstructed SSAO chain. The AO
		// buffer is half resolution, so fade it out before distant thin
		// geometry (leaves, grass) turns into speckles.
		float ao = texture2D(texture2, uv).r;
		float ao_fade = 1.0 - smoothstep(48.0, 160.0, distance);
		color *= mix(1.0, ao, clamp(u_ao_strength, 0.0, 1.0) * ao_fade);

		// The built-in material shaders already apply engine fog. Only add the
		// pack's own aerial perspective when fog is disabled.
		if (fogDistance <= 0.0) {
			float haze = (1.0 - exp(-max(distance, 0.0) *
					max(u_haze_density, 0.0))) * u_haze_strength;
			color = mix(color, skyColor, clamp(haze, 0.0, 0.75));
		}
	}

	color += texture2D(texture3, uv).rgb * clamp(u_bloom_strength, 0.0, 1.5);

	// Night lift: pure black nights hide the world on small screens. Raise the
	// shadows with a gamma-style curve (keeps highlights intact) plus a faint
	// cool ambient so silhouettes stay readable. Fades out as the sun rises.
	float night = 1.0 - smoothstep(0.04, 0.30, dot(max(dayLight, 0.0), LUMA));
	float lift = clamp(u_night_lift, 0.0, 1.0) * night;
	if (lift > 0.001) {
		vec3 lifted = pow(max(color, 0.0), vec3(1.0 / (1.0 + lift * 1.6)));
		color = mix(color, lifted, lift);
		color += vec3(0.012, 0.016, 0.028) * lift;
	}

	float rain = clamp(rainStrength, 0.0, 1.0);
	if (rain > 0.001) {
		float rain_luma = dot(color, LUMA);
		color = mix(color, vec3(rain_luma) * vec3(0.92, 0.97, 1.05),
				rain * 0.22);
	}

	color *= u_exposure;

	// ACES-style filmic curve. Mixed in because a shader pack may run on top
	// of the built-in tone mapping; the default keeps a soft shoulder that
	// still protects highlights without flattening the image.
	vec3 x = max(color, 0.0);
	vec3 filmic = clamp((x * (2.51 * x + 0.03)) /
			(x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
	color = mix(color, filmic, clamp(u_tonemap, 0.0, 1.0));

	color = (color - 0.5) * u_contrast + 0.5;

	float luma = dot(color, LUMA);
	color = mix(vec3(luma), color, u_saturation);

	// Split tone: cool shadows, warm highlights.
	float tone = smoothstep(0.2, 0.8, luma);
	vec3 cool = vec3(1.0 - u_warmth * 0.5, 1.0, 1.0 + u_warmth * 0.5);
	vec3 warm = vec3(1.0 + u_warmth, 1.0, 1.0 - u_warmth);
	color *= mix(cool, warm, tone);

	vec2 q = uv - 0.5;
	color *= clamp(1.0 - dot(q, q) * u_vignette * 2.0, 0.0, 1.0);

	color = clamp(color, 0.0, 1.0);

	// Optional fine grain, off by default: it hides 8-bit banding in the sky.
	float grain = (hash13(vec3(uv * 1733.0, floor(worldTime * 24.0) + 1.0)) -
			0.5) * u_grain;
	color += grain;

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
