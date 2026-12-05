// Conservative screen-space reflection raymarch.
//
// Inputs:
//   texture0 = scene color (the final image before this pack pass)
//   texture1 = raw OpenGL depth (1.0 = far plane)
//   texture2 = world-space normal G-buffer, encoded as n * 0.5 + 0.5
//
// The view-space position is reconstructed with `projectionInverse`. Luanti's
// camera matrices are left-handed: view space looks along +Z, so a smaller Z
// is closer to the camera. The reflected ray is marched in view space and each
// step is projected back to screen space to sample the depth buffer. A hit is
// accepted only when:
//   - the sampled surface is within `u_thickness` of the ray,
//   - it lies between the ray origin and the current ray point, and
//   - its normal faces the ray (dot(normal, ray) < 0), which rejects the
//     reflective surface itself and other back-faces.
//
// When anything is uncertain (invalid normal, ray leaves the screen, no hit,
// sky depth) the pixel is left untouched. This keeps the effect stable at the
// cost of missing reflections; it does not draw guessed geometry.
//
// The engine quality tier (`shaderPackQuality`) caps the march at 8/16/24 steps
// for low/medium/high and widens the stride for the cheaper tiers, so the
// effect degrades to coarser reflections instead of disappearing.

uniform sampler2D texture0; // scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // world-space normal

uniform mat4 projectionMatrix;
uniform mat4 projectionInverse;
uniform mat4 viewMatrix;
uniform vec2 texelSize0;
uniform float u_strength;
uniform int u_steps;
uniform float u_thickness;
uniform float u_max_distance;
// Engine quality tier from shader_pack_quality: 0 = low, 1 = medium,
// 2 = high. It caps the ray-march steps; `u_steps` still applies as a lower
// user-selected maximum.
uniform int shaderPackQuality;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

// Fixed upper bound; the quality cap and `u_steps` select how many of these are
// used. GLSL ES 1.0 requires a constant loop bound, hence the break on the
// runtime value instead of a dynamic condition in the `for`.
const int MAX_STEPS = 24;

vec3 viewPosFromDepth(vec2 uv, float depth)
{
	vec4 clip = vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
	vec4 view = projectionInverse * clip;
	return view.xyz / view.w;
}

// Fade reflections out as the hit approaches the screen border.
float edgeFade(vec2 uv)
{
	vec2 border = min(uv, vec2(1.0) - uv);
	return smoothstep(0.0, 0.06, min(border.x, border.y));
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 base = texture2D(texture0, uv).rgb;
	float depth = texture2D(texture1, uv).r;

	// Sky (and other far pixels) has no surface to reflect.
	if (depth >= 0.99999) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}

	// The G-buffer normal is world space; rotate it into view space. A zero
	// normal means there is no usable G-buffer data for this pixel.
	vec3 worldNormal = texture2D(texture2, uv).rgb * 2.0 - 1.0;
	if (dot(worldNormal, worldNormal) < 0.01) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}
	vec3 normal = normalize((viewMatrix * vec4(worldNormal, 0.0)).xyz);

	vec3 position = viewPosFromDepth(uv, depth);

	// Validate the G-buffer normal against the geometry implied by the depth
	// buffer. Transparent objects and other passes that do not write the
	// G-buffer leave stale data in the normal attachment; the depth-derived
	// normal usually disagrees with it, so those pixels are skipped instead of
	// producing a reflection from a bogus direction.
	vec2 texel = texelSize0;
	float d1 = texture2D(texture1, uv + vec2(texel.x, 0.0)).r;
	float d2 = texture2D(texture1, uv + vec2(0.0, texel.y)).r;
	if (d1 < 0.99999 && d2 < 0.99999) {
		vec3 p1 = viewPosFromDepth(uv + vec2(texel.x, 0.0), d1);
		vec3 p2 = viewPosFromDepth(uv + vec2(0.0, texel.y), d2);
		vec3 geom = cross(p1 - position, p2 - position);
		if (dot(geom, geom) > 1.0e-8) {
			vec3 geomNormal = normalize(geom);
			if (abs(dot(geomNormal, normal)) < 0.5) {
				gl_FragColor = vec4(base, 1.0);
				return;
			}
		}
	}

	float viewDistance = length(position);
	vec3 viewDir = position / max(viewDistance, 1.0e-4);

	// Reflect the camera-to-surface ray around the surface normal. The result
	// points away from the surface.
	vec3 rayDir = reflect(viewDir, normal);

	// Rays that point back toward the camera cannot hit anything the depth
	// buffer can see.
	if (rayDir.z <= 0.0) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}

	// Schlick-style Fresnel: weak at normal incidence, strong at grazing
	// angles. This is what makes a wet floor or a polished surface reflect
	// mostly near the horizon and keeps the effect subtle elsewhere.
	float facing = clamp(dot(normal, -viewDir), 0.0, 1.0);
	float fresnel = 0.04 + 0.96 * pow(1.0 - facing, 5.0);

	float thickness = max(u_thickness * 10.0, 0.05);
	float maxDistance = max(u_max_distance * 10.0, 1.0);

	// Low/medium/high cap the march at 8/16/24 steps. Lower tiers use a wider
	// stride so they still cover a similar ray distance with fewer depth taps;
	// the user's `u_steps` can lower the cap further.
	int steps = shaderPackQuality == 0 ? 8 :
			(shaderPackQuality == 2 ? 24 : 16);
	if (u_steps < steps)
		steps = u_steps;
	if (steps < 1)
		steps = 1;
	float strideScale = shaderPackQuality == 0 ? 3.0 :
			(shaderPackQuality == 2 ? 1.0 : 1.5);

	// Start slightly above the surface to avoid an immediate self-hit.
	vec3 origin = position + normal * (thickness * 1.5);
	float stride = max(0.4, viewDistance * 0.015) * strideScale;
	vec2 hitUV = vec2(-1.0);
	float hitDistance = 0.0;

	for (int i = 0; i < MAX_STEPS; i++) {
		if (i >= steps)
			break;

		float t = stride * float(i + 1);
		if (t > maxDistance)
			break;

		vec3 samplePos = origin + rayDir * t;

		// Project the view-space ray point back to screen space.
		vec4 clip = projectionMatrix * vec4(samplePos, 1.0);
		if (clip.w <= 0.0)
			break;
		vec2 sampleUV = clip.xy / clip.w * 0.5 + 0.5;
		if (sampleUV.x < 0.0 || sampleUV.x > 1.0 ||
				sampleUV.y < 0.0 || sampleUV.y > 1.0)
			break;

		float sampleDepth = texture2D(texture1, sampleUV).r;
		if (sampleDepth >= 0.99999)
			continue; // Ray passed through sky; keep looking for geometry.

		vec3 surfacePos = viewPosFromDepth(sampleUV, sampleDepth);
		vec3 delta = surfacePos - origin;
		float along = dot(delta, rayDir);
		// Ignore surfaces behind the ray origin or clearly farther than the
		// current ray point. The thickness allowance avoids missing a surface
		// that the discrete step just passed.
		if (along < 0.0 || along > t + thickness)
			continue;

		float perpendicular = length(delta - rayDir * along);
		if (perpendicular > thickness)
			continue;

		// Reject back-faces and the reflective surface itself.
		vec3 hitEncoded = texture2D(texture2, sampleUV).rgb * 2.0 - 1.0;
		if (dot(hitEncoded, hitEncoded) < 0.01)
			continue;
		vec3 hitNormal = normalize(
				(viewMatrix * vec4(hitEncoded, 0.0)).xyz);
		if (dot(hitNormal, rayDir) >= 0.0)
			continue;

		hitUV = sampleUV;
		hitDistance = along;
		break;
	}

	if (hitUV.x < 0.0) {
		gl_FragColor = vec4(base, 1.0);
		return;
	}

	// Fade near the border and with distance to hide screen-space stretching.
	float fade = edgeFade(hitUV);
	fade *= 1.0 - smoothstep(maxDistance * 0.6, maxDistance, hitDistance);

	vec3 reflected = texture2D(texture0, hitUV).rgb;
	float amount = clamp(u_strength, 0.0, 1.0) * fresnel * fade;
	vec3 color = min(base + reflected * amount, vec3(1.0));

	gl_FragColor = vec4(color, 1.0);
}
