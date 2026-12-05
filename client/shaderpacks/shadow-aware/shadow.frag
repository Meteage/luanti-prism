// Screen-space shadow-map darkening.
//
// Pipeline:
//   1. raw depth (texture1) -> view position with projectionInverse
//   2. view position -> world-relative position with modelViewInverse
//   3. world-relative position -> shadow map coordinates with shadowViewProj
//   4. shadow depth from texture2 -> visibility, PCF-filtered
//
// The engine's shadow map is not a plain projection: the shadow pass applies
// a perspective distortion to XY and scales Z. The Z scale is available as
// `shadowBias`; the XY bias constant (0.8) is not exposed as a pack uniform,
// so this example hardcodes the engine default and documents the assumption.
// See `doc/shader-packs.md` for the limitations.

uniform sampler2D texture0; // scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // shadow map
uniform sampler2D texture3; // world-space normal G-buffer

uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform mat4 shadowViewProj;
uniform vec3 shadowLightPosition;
uniform float shadowMapResolution;
uniform float shadowDistance;
uniform float shadowBias;
uniform vec3 cameraPosition;
uniform vec3 cameraOffset;
uniform float near;
uniform float u_strength;
uniform float u_softness;
uniform float u_bias;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

vec3 viewPosFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	return view.xyz / view.w;
}

// --- Engine shadow-map coordinate distortion (mirrors opengl_vertex.glsl) ---

vec4 getRelativePosition(vec4 position, vec4 cameraPosLS)
{
	vec2 l = position.xy - cameraPosLS.xy;
	// The built-in shader divides by sign(l); keep a tiny guard against 0.
	vec2 s = l / max(abs(l), vec2(1.0e-6));
	s = 1.0 - s * cameraPosLS.xy;
	l /= s;
	return vec4(l, s);
}

float getPerspectiveFactor(vec4 relativePosition)
{
	const float bias0 = 0.8;
	const float bias1 = 1.0 - bias0 + 1.0e-5;
	return length(relativePosition.xy) * bias0 + bias1;
}

vec4 applyPerspectiveDistortion(vec4 position, vec4 cameraPosLS)
{
	vec4 l = getRelativePosition(position, cameraPosLS);
	l.xy /= getPerspectiveFactor(l);
	position.xy = l.xy * l.zw + cameraPosLS.xy;
	// `shadowBias` is the engine's Z perspective bias (0.5 by default).
	position.z *= (shadowBias > 0.0 ? shadowBias : 0.5);
	return position;
}

float shadowVisibility(vec3 worldPos, vec4 cameraPosLS)
{
	vec2 texel = vec2(1.0 / max(shadowMapResolution, 1.0));
	vec4 corner = shadowViewProj * vec4(worldPos, 1.0);
	vec4 distorted = applyPerspectiveDistortion(corner, cameraPosLS);

	// The shadow pass writes 0.5 + z * 0.5 into the red channel; the material
	// shaders compare the same value, so the lookup stays consistent.
	vec2 uv = distorted.xy * 0.5 + 0.5;
	float reference = 0.5 + distorted.z * 0.5;
	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
		return 1.0;

	float lit = 0.0;
	float radius = max(u_softness, 0.0);
	for (int y = -1; y <= 1; y++) {
		for (int x = -1; x <= 1; x++) {
			vec2 offset = vec2(float(x), float(y)) * texel * radius;
			float stored = texture2D(texture2, uv + offset).r;
			// Standard shadow-map test: the stored depth is the closest
			// surface seen by the light, so the fragment is lit when it is
			// not clearly farther away than that surface.
			lit += step(reference - u_bias, stored);
		}
	}
	return lit / 9.0;
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 color = texture2D(texture0, uv).rgb;
	float depth = texture2D(texture1, uv).r;

	// No geometry, no shadows. Also covers the fallback when shadows are off.
	if (depth >= 0.99999 || shadowMapResolution <= 0.0) {
		gl_FragColor = vec4(color, 1.0);
		return;
	}

	vec3 viewPos = viewPosFromDepth(uv, depth);
	vec4 world = modelViewInverse * vec4(viewPos, 1.0);
	vec3 worldPos = world.xyz / world.w;

	// Skip fragments beyond the shadow map distance. Luanti's camera
	// matrices are left-handed, so view-space +Z points away from the camera.
	float viewDistance = viewPos.z;
	if (viewDistance > shadowDistance && shadowDistance > 0.0) {
		gl_FragColor = vec4(color, 1.0);
		return;
	}

	// The G-buffer stores world-space normals, so no extra transform is
	// needed here.
	vec3 worldNormal = texture2D(texture3, uv).rgb * 2.0 - 1.0;
	vec3 lightDir = normalize(shadowLightPosition);
	float ndl = clamp(dot(worldNormal, -lightDir), 0.0, 1.0);
	if (dot(worldNormal, worldNormal) < 0.01)
		ndl = 1.0; // No usable G-buffer normal: apply the shadow term anyway.

	// CameraPos in the engine shadow shader is the transformed near-camera
	// position: camera position minus the visible-world offset, shifted a
	// near-plane distance along the view direction. Rebuild it from the same
	// uniforms so the perspective-distorted lookup lines up with the map.
	// Luanti's left-handed camera looks along view-space +Z.
	vec3 cameraLook = normalize(
			(modelViewInverse * vec4(0.0, 0.0, 1.0, 0.0)).xyz);
	vec3 playerScene = cameraPosition - cameraOffset + cameraLook * near;
	vec4 cameraPosLS = shadowViewProj * vec4(playerScene, 1.0);

	float visibility = shadowVisibility(worldPos, cameraPosLS);
	float amount = clamp(u_strength * ndl, 0.0, 1.0);
	color *= mix(1.0, visibility, amount);

	gl_FragColor = vec4(color, 1.0);
}
