// Temporal smoothing (TAA-style) with history reprojection.
//
// Inputs:
//   texture0 = current scene color
//   texture1 = raw OpenGL depth (1.0 = far plane)
//   texture2 = history.frame (last frame's resolved result)
//
// Pipeline:
//   1. raw depth -> view-space position with `projectionInverse`
//   2. view position -> world-relative position with `modelViewInverse`
//   3. world position -> previous screen UV with `previousViewProjection`
//   4. sample the history buffer and clamp it to the current 3x3 neighborhood
//   5. blend current and clamped history
//
// The engine has no camera jitter for shader packs and no per-object motion
// vectors. This pass therefore smooths/denoises the image over time; it does
// not add the sub-pixel sampling that makes real TAA resolve aliasing. A static
// scene converges to a stable result, which is useful for noisy screen-space
// effects. Moving cameras and edges can ghost, especially with a high `blend`.
//
// The neighborhood clamp uses the current scene, so a stale history color can
// only pull a pixel toward colors that already exist nearby. Low/medium use a
// 3x3 clamp; high adds a 5x5 clamp. Low/medium also scale the blend down a
// little (0.75x and 0.9x) to limit ghosting. Sky pixels are passed through so
// the horizon does not smear. Out-of-screen and behind-camera reprojections
// fall back to the current scene.

uniform sampler2D texture0; // current scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // history.frame

uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform mat4 previousViewProjection;
uniform vec2 texelSize0;
uniform float u_blend;
// Engine quality tier from shader_pack_quality: 0 = low, 1 = medium,
// 2 = high. Lower tiers blend a little less history and use a 3x3 clamp;
// high uses a 5x5 clamp for stronger ghost rejection.
uniform int shaderPackQuality;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

vec3 viewPosFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	return view.xyz / view.w;
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 current = texture2D(texture0, uv).rgb;
	float depth = texture2D(texture1, uv).r;

	float blend = clamp(u_blend, 0.0, 0.95);
	// Keep lower tiers a little more conservative to limit ghosting when the
	// frame budget cannot afford the wider clamp below.
	if (shaderPackQuality == 0)
		blend *= 0.75;
	else if (shaderPackQuality == 1)
		blend *= 0.9;

	// Sky has no stable surface to reproject.
	if (depth >= 0.99999 || blend <= 0.0) {
		gl_FragColor = vec4(current, 1.0);
		return;
	}

	vec3 viewPos = viewPosFromDepth(uv, depth);
	vec4 world = modelViewInverse * vec4(viewPos, 1.0);
	vec3 worldPos = world.xyz / world.w;

	vec4 prevClip = previousViewProjection * vec4(worldPos, 1.0);
	if (prevClip.w <= 1.0e-5) {
		gl_FragColor = vec4(current, 1.0);
		return;
	}
	vec2 prevUV = prevClip.xy / prevClip.w * 0.5 + 0.5;
	if (prevUV.x < 0.0 || prevUV.x > 1.0 ||
			prevUV.y < 0.0 || prevUV.y > 1.0) {
		// Disoccluded by the screen border.
		gl_FragColor = vec4(current, 1.0);
		return;
	}

	vec2 texel = max(texelSize0, vec2(1.0e-6));

	// A static camera leaves a tiny floating-point reprojection error. Sampling
	// the history at a slightly different sub-texel position with bilinear
	// filtering would blur the image a little every frame and accumulate. Snap
	// sub-half-texel reprojections to the current pixel to avoid that extra
	// feedback blur. (The neighborhood clamp still has a mild softening effect
	// on high-frequency detail; see doc/shader-packs.md.)
	vec2 reprojectPixels = (prevUV - uv) / texel;
	if (dot(reprojectPixels, reprojectPixels) < 0.25)
		prevUV = uv;

	// 3x3 neighborhood of the current frame (5x5 on the high tier). Clamping
	// the history color to it rejects most stale or disoccluded history
	// without a velocity buffer.
	int clampRadius = shaderPackQuality == 2 ? 2 : 1;
	vec3 neighborhoodMin = current;
	vec3 neighborhoodMax = current;
	for (int y = -2; y <= 2; y++) {
		if (y < -clampRadius || y > clampRadius)
			continue;
		for (int x = -2; x <= 2; x++) {
			if (x < -clampRadius || x > clampRadius)
				continue;
			if (x == 0 && y == 0)
				continue;
			vec3 sampleColor = texture2D(texture0,
					uv + vec2(float(x), float(y)) * texel).rgb;
			neighborhoodMin = min(neighborhoodMin, sampleColor);
			neighborhoodMax = max(neighborhoodMax, sampleColor);
		}
	}

	vec3 history = texture2D(texture2, prevUV).rgb;
	history = clamp(history, neighborhoodMin, neighborhoodMax);

	gl_FragColor = vec4(mix(current, history, blend), 1.0);
}
