// Composite the half-resolution volumetric cloud layer over the graded scene.
//
// clouds_layer.frag writes straight (non-premultiplied) cloud scattering and
// alpha, so the usual source-over formula reconstructs both the covered and
// uncovered parts. A one-step dither avoids banding in soft cloud gradients.

uniform sampler2D texture0; // graded scene
uniform sampler2D texture1; // buffer.cloud
uniform sampler2D texture2; // depth
uniform sampler2D texture3; // buffer.cloud_shadow

uniform mat4 projectionInverse;
uniform mat4 modelViewInverse;
uniform vec3 sunPosition;
uniform vec3 sunColor;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

float hash12(vec2 p)
{
	return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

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
	vec3 scene = texture2D(texture0, uv).rgb;
	vec4 cloud = texture2D(texture1, uv);

	// Soft shadows cast by the lower cloud deck. Sky pixels are 1.0.
	float cloudShadow = texture2D(texture3, uv).r;
	scene *= cloudShadow;

	// Sun disc and glow, only on sky pixels. Clouds are composited afterwards,
	// so they correctly occlude the sun. The engine's own sun sprite remains
	// underneath; the extra disc matches the strong sun of MC-style shaders.
	float depth = texture2D(texture2, uv).r;
	if (depth >= 0.99999) {
		vec3 camRel = (modelViewInverse * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
		vec3 rayDir = normalize(worldRelFromDepth(uv, 1.0) - camRel);
		vec3 sunDir = normalize(sunPosition);
		float cosSun = clamp(dot(rayDir, sunDir), 0.0, 1.0);
		float above = smoothstep(-0.02, 0.05, sunDir.y);
		float disc = smoothstep(0.99985, 0.99998, cosSun);
		float glow = pow(cosSun, 180.0) * 0.45 +
				pow(cosSun, 16.0) * 0.08;
		scene += sunColor * (disc * 4.0 + glow) * above;
	}

	vec3 color = scene * (1.0 - cloud.a) + cloud.rgb;
	float dither = (hash12(gl_FragCoord.xy) - 0.5) / 255.0;
	gl_FragColor = vec4(clamp(color + dither, 0.0, 1.0), 1.0);
}
