// Screen-space camera motion blur.
//
// Inputs:
//   texture0 = scene color
//   texture1 = raw OpenGL depth (1.0 = far plane)
//
// Pipeline:
//   1. raw depth -> view-space position with `projectionInverse`
//   2. view position -> world-relative position with `modelViewInverse`
//   3. world position -> previous screen UV with `previousViewProjection`
//   4. sample the current scene along currentUV -> previousUV
//
// Luanti's camera matrices are left-handed: view space looks along +Z. Only
// the camera's motion is available; there are no per-object motion vectors, so
// the displacement of a pixel is the displacement the camera would produce for
// that depth. Static geometry therefore gets the correct camera-motion streak,
// while moving entities are not tracked. Very small deltas and the sky are
// skipped so a static camera leaves the image unchanged.
//
// `previousViewProjection` is built from the previous frame's view and
// projection. It is a reprojection approximation: the visible-world offset can
// change in discrete steps while walking, so a single frame around such a step
// can contain an incorrect blur vector. `u_max_length` clamps that case. The
// engine quality tier (`shaderPackQuality`) caps the taps at 4/8/16 for
// low/medium/high; a lower tier shortens the trail instead of breaking it.

uniform sampler2D texture0; // scene
uniform sampler2D texture1; // depth

uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform mat4 previousViewProjection;
uniform vec2 texelSize0;
uniform float u_strength;
uniform int u_samples;
uniform float u_max_length;
// Engine quality tier from shader_pack_quality: 0 = low, 1 = medium,
// 2 = high. It caps the tap count; `u_samples` still applies as a lower
// user-selected maximum.
uniform int shaderPackQuality;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

// Fixed upper bound for GLSL ES 1.0, which requires a constant loop bound.
// The quality cap and `u_samples` select how many of these taps are used.
const int MAX_SAMPLES = 16;

vec3 viewPosFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	return view.xyz / view.w;
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 base = texture2D(texture0, uv).rgb;
	float depth = texture2D(texture1, uv).r;

	// Sky and other far pixels have no surface position to reproject.
	if (depth >= 0.99999) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}

	// Reconstruct the world-relative position of this pixel and project it
	// with the previous frame's view-projection matrix.
	vec3 viewPos = viewPosFromDepth(uv, depth);
	vec4 world = modelViewInverse * vec4(viewPos, 1.0);
	vec3 worldPos = world.xyz / world.w;

	vec4 prevClip = previousViewProjection * vec4(worldPos, 1.0);
	if (prevClip.w <= 1.0e-5) {
		// The point was behind the previous camera plane.
		gl_FragColor = vec4(base, 1.0);
		return;
	}
	vec2 prevUV = prevClip.xy / prevClip.w * 0.5 + 0.5;
	vec2 delta = prevUV - uv;

	// Ignore sub-pixel motion and the tiny numerical difference between the
	// current and previous matrices for a static camera.
	vec2 deltaPixels = delta / max(texelSize0, vec2(1.0e-6));
	if (dot(deltaPixels, deltaPixels) < 1.0) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}

	float strength = clamp(u_strength, 0.0, 1.0);
	if (strength <= 0.0) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}

	// Clamp extreme vectors (fast turns, teleports, offset changes).
	float maxLength = max(u_max_length, 0.0);
	float motionLength = length(delta);
	if (motionLength > maxLength && motionLength > 0.0)
		delta *= maxLength / motionLength;

	// Low/medium/high cap the tap count at 4/8/16.
	int qualitySamples = shaderPackQuality == 0 ? 4 :
			(shaderPackQuality == 2 ? 16 : 8);

	int samples = u_samples;
	if (samples < 2)
		samples = 2;
	if (samples > qualitySamples)
		samples = qualitySamples;
	if (samples > MAX_SAMPLES)
		samples = MAX_SAMPLES;

	// Trailing taper: the current pixel carries the most weight, older tap
	// positions fade out. `t = 0` is the pixel itself, `t = 1` is the previous
	// screen position.
	vec3 accum = base;
	float weight = 1.0;
	for (int i = 1; i < MAX_SAMPLES; i++) {
		if (i >= samples)
			break;

		float t = float(i) / float(samples - 1);
		float tapWeight = 1.0 - t;
		vec2 tapUV = uv + delta * (strength * t);
		tapUV = clamp(tapUV, vec2(0.0), vec2(1.0));

		// Do not drag sky color into geometry when the blur crosses the
		// horizon or the edge of the visible world.
		if (texture2D(texture1, tapUV).r >= 0.99999)
			continue;

		accum += texture2D(texture0, tapUV).rgb * tapWeight;
		weight += tapWeight;
	}

	gl_FragColor = vec4(accum / weight, 1.0);
}
