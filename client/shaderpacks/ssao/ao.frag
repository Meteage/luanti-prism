// Half-resolution depth/normal AO.
//
// The depth input is the raw OpenGL depth buffer (1.0 = far plane). It is
// converted back to view space with `projectionInverse`, so the sampling
// radius is in engine units and does not depend on the depth distribution.
// The normal input is the world-space normal encoded as n * 0.5 + 0.5; it is
// rotated into view space with `viewMatrix`.
//
// Samples are placed in a hemisphere around the view-space position, projected
// back to the screen, and compared against the depth of whatever geometry is
// actually visible there (the classic SSAO depth comparison). The engine
// quality tier (`shaderPackQuality`) selects 4/8/12 samples for low/medium/high.

uniform sampler2D texture0; // depth
uniform sampler2D texture1; // normal G-buffer (world space)
uniform mat4 projectionMatrix;
uniform mat4 projectionInverse;
uniform mat4 viewMatrix;
uniform float u_strength;
uniform float u_radius;
uniform float u_bias;
// Engine quality tier from shader_pack_quality: 0 = low, 1 = medium,
// 2 = high. It only lowers the sample count; the effect stays correct.
uniform int shaderPackQuality;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

// Fixed upper bound for GLSL ES 1.0, which requires a constant loop bound.
// The runtime count is selected from shaderPackQuality below.
const int MAX_SAMPLES = 12;
const float TWO_PI = 6.28318530718;

float hash12(vec2 p)
{
	// Cheap deterministic per-pixel hash for the sample rotation.
	return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

vec3 viewPosFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	return view.xyz / view.w;
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	float depth = texture2D(texture0, uv).r;

	// The depth buffer is 1.0 for the sky; there is no geometry to occlude.
	if (depth >= 0.99999) {
		gl_FragColor = vec4(1.0);
		return;
	}

	// The G-buffer stores world-space normals. Transform them into view
	// space so the hemisphere matches the reconstructed view positions.
	vec3 worldNormal = texture2D(texture1, uv).rgb * 2.0 - 1.0;
	// A zero or invalid normal means no usable G-buffer data (for example a
	// driver fallback); leave the scene unoccluded instead of producing noise.
	if (dot(worldNormal, worldNormal) < 0.01) {
		gl_FragColor = vec4(1.0);
		return;
	}
	vec3 normal = normalize((viewMatrix * vec4(worldNormal, 0.0)).xyz);

	vec3 position = viewPosFromDepth(uv, depth);
	// The stored radius is in nodes; one node is 10 engine units.
	float radius = max(u_radius * 10.0, 0.01);
	float rotation = hash12(gl_FragCoord.xy) * TWO_PI;

	// Build a tangent basis around the normal so samples fill a hemisphere.
	vec3 helper = abs(normal.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
	vec3 tangent = normalize(cross(helper, normal));
	vec3 bitangent = cross(normal, tangent);

	// Low/medium/high use 4/8/12 samples. The quality cap is an upper bound,
	// so a lower engine tier always stays cheap on mobile GPUs.
	int samples = shaderPackQuality == 2 ? 12 :
			(shaderPackQuality == 0 ? 4 : 8);

	float occlusion = 0.0;
	for (int i = 0; i < MAX_SAMPLES; i++) {
		if (i >= samples)
			break;

		float angle = rotation + float(i) * 2.39996323;
		float ring = 0.25 + 0.75 * hash12(gl_FragCoord.yx + float(i) * 7.0);
		vec3 direction = normalize(tangent * cos(angle) +
				bitangent * sin(angle) + normal * (0.25 + 0.75 * ring));
		vec3 sample_pos = position + direction * radius * ring;

		// Project the view-space sample back to screen space. This keeps the
		// sampling footprint round regardless of the aspect ratio.
		vec4 clip = projectionMatrix * vec4(sample_pos, 1.0);
		if (clip.w <= 0.0)
			continue;
		vec2 sample_uv = clip.xy / clip.w * 0.5 + 0.5;
		if (sample_uv.x < 0.0 || sample_uv.x > 1.0 ||
				sample_uv.y < 0.0 || sample_uv.y > 1.0)
			continue;

		float sample_depth = texture2D(texture0, sample_uv).r;
		if (sample_depth >= 0.99999)
			continue;

		vec3 other = viewPosFromDepth(sample_uv, sample_depth);
		float dist = length(other - position);
		if (dist > radius * 1.5)
			continue;

		// Luanti uses left-handed camera matrices, so view space looks along
		// +Z and a smaller Z is closer to the camera. Geometry closer than the
		// sample point blocks it.
		if (other.z < sample_pos.z - u_bias)
			occlusion += 1.0;
	}

	occlusion /= float(samples);
	float ao = clamp(1.0 - occlusion * u_strength * 2.0, 0.0, 1.0);
	gl_FragColor = vec4(vec3(ao), 1.0);
}
