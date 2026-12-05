// Depth-only screen-space ambient occlusion.
//
// This pack deliberately does not sample the scene G-buffer, so MSAA/SSAA stay
// enabled and the effect works on drivers without multiple render targets.
// View-space normals are reconstructed from neighboring depth samples; the
// pair with the smaller depth difference is used to avoid silhouettes.
//
// Samples are placed in a hemisphere around the reconstructed position,
// projected back to the screen and compared against the depth of whatever
// geometry is visible there. shaderPackQuality selects 4/8/12 samples for
// low/medium/high.

uniform sampler2D texture0; // depth
uniform vec2 texelSize0;
uniform mat4 projectionMatrix;
uniform mat4 projectionInverse;
uniform float u_ao_radius;
uniform float u_ao_bias;
uniform int shaderPackQuality;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

const int MAX_SAMPLES = 12;
const float TWO_PI = 6.28318530718;

float hash12(vec2 p)
{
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

	// Sky has no geometry to occlude.
	if (depth >= 0.99999) {
		gl_FragColor = vec4(1.0);
		return;
	}

	vec3 position = viewPosFromDepth(uv, depth);
	if (position.z <= 0.0) {
		gl_FragColor = vec4(1.0);
		return;
	}

	// The AO target is half resolution, so one output texel covers two depth
	// texels. Neighboring depth samples therefore use a doubled step.
	vec2 texel = texelSize0 * 2.0;
	float depth_r = texture2D(texture0, uv + vec2(texel.x, 0.0)).r;
	float depth_l = texture2D(texture0, uv - vec2(texel.x, 0.0)).r;
	float depth_u = texture2D(texture0, uv + vec2(0.0, texel.y)).r;
	float depth_d = texture2D(texture0, uv - vec2(0.0, texel.y)).r;

	vec3 pos_r = viewPosFromDepth(uv + vec2(texel.x, 0.0), depth_r);
	vec3 pos_l = viewPosFromDepth(uv - vec2(texel.x, 0.0), depth_l);
	vec3 pos_u = viewPosFromDepth(uv + vec2(0.0, texel.y), depth_u);
	vec3 pos_d = viewPosFromDepth(uv - vec2(0.0, texel.y), depth_d);

	// Prefer the neighbor on the same surface. If both sides of an axis are
	// sky, the normal would be meaningless; leave the pixel unoccluded.
	vec3 dx;
	float dx_depth;
	if (abs(pos_r.z - position.z) < abs(position.z - pos_l.z)) {
		dx = pos_r - position;
		dx_depth = depth_r;
	} else {
		dx = position - pos_l;
		dx_depth = depth_l;
	}

	vec3 dy;
	float dy_depth;
	if (abs(pos_u.z - position.z) < abs(position.z - pos_d.z)) {
		dy = pos_u - position;
		dy_depth = depth_u;
	} else {
		dy = position - pos_d;
		dy_depth = depth_d;
	}

	if (dx_depth >= 0.99999 || dy_depth >= 0.99999) {
		gl_FragColor = vec4(1.0);
		return;
	}

	vec3 normal = cross(dx, dy);
	if (dot(normal, normal) < 1.0e-8) {
		gl_FragColor = vec4(1.0);
		return;
	}
	normal = normalize(normal);
	// Luanti view space looks along +Z; surface normals must face the camera.
	if (dot(normal, -normalize(position)) < 0.0)
		normal = -normal;

	float radius = max(u_ao_radius * 10.0, 0.01);
	float rotation = hash12(gl_FragCoord.xy) * TWO_PI;

	vec3 helper = abs(normal.y) < 0.9 ? vec3(0.0, 1.0, 0.0)
			: vec3(1.0, 0.0, 0.0);
	vec3 tangent = normalize(cross(helper, normal));
	vec3 bitangent = cross(normal, tangent);

	int samples = shaderPackQuality == 2 ? 12 :
			(shaderPackQuality == 0 ? 4 : 8);

	float occlusion = 0.0;
	for (int i = 0; i < MAX_SAMPLES; i++) {
		if (i >= samples)
			break;

		float angle = rotation + float(i) * 2.39996323;
		float ring = 0.25 + 0.75 * hash12(gl_FragCoord.yx +
				float(i) * 7.0);
		vec3 direction = normalize(tangent * cos(angle) +
				bitangent * sin(angle) +
				normal * (0.25 + 0.75 * ring));
		vec3 sample_pos = position + direction * radius * ring;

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

		// Smaller view-space Z is closer to the camera in Luanti.
		if (other.z < sample_pos.z - u_ao_bias)
			occlusion += 1.0;
	}

	occlusion /= float(samples);
	// Leave the strength to the composite so a strength of 0 costs no extra
	// full-resolution work while the AO buffer stays neutral.
	float ao = clamp(1.0 - occlusion * 2.0, 0.0, 1.0);
	gl_FragColor = vec4(vec3(ao), 1.0);
}
