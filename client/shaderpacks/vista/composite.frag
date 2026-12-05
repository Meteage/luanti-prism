// Final Vista composite.
//
// Reads the untouched scene, depth, blurred AO and blurred bloom, then applies
// AO, atmospheric distance haze, bloom, rain desaturation and a restrained
// grade: exposure, filmic shoulder, contrast, saturation, warmth, vignette and
// a small ordered dither to hide 8-bit banding.
//
// Keeping the whole grade in one pass means the pack stays cheap and has a
// single, coherent color pipeline regardless of how many optional effects are
// dialled up in the settings.

uniform sampler2D texture0; // original scene
uniform sampler2D texture1; // depth
uniform sampler2D texture2; // buffer.ao_blur
uniform sampler2D texture3; // buffer.bloom2

uniform float near;
uniform float far;
uniform vec3 skyColor;
uniform float fogDistance;
uniform float rainStrength;

uniform float u_ao_strength;
uniform float u_bloom_strength;
uniform float u_exposure;
uniform float u_contrast;
uniform float u_saturation;
uniform float u_warmth;
uniform float u_filmic;
uniform float u_vignette;
uniform float u_haze_strength;
uniform float u_haze_density;

CENTROID_ VARYING_ mediump vec2 varTexCoord;

const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

float linearDepth(float depth)
{
	float z = depth * 2.0 - 1.0;
	return (2.0 * near * far) / (far + near - z * (far - near));
}

void main(void)
{
	vec2 uv = varTexCoord.st;
	vec3 color = texture2D(texture0, uv).rgb;
	float raw_depth = texture2D(texture1, uv).r;
	vec3 bloom = texture2D(texture3, uv).rgb;

	// Sky and other far pixels have no geometry to occlude or haze.
	if (raw_depth < 0.99999) {
		float ao = texture2D(texture2, uv).r;
		color *= mix(1.0, ao, clamp(u_ao_strength, 0.0, 1.0));

		// The built-in material shaders already apply the engine fog to the
		// scene. Adding our own distance haze on top was double-fogging the
		// terrain (and tinting it cyan). Only add the optional haze when fog
		// is actually disabled (`fogDistance` is zero).
		if (fogDistance <= 0.0) {
			float distance = linearDepth(raw_depth);
			float haze = (1.0 - exp(-max(distance, 0.0) *
					max(u_haze_density, 0.0))) * u_haze_strength;
			color = mix(color, skyColor, clamp(haze, 0.0, 0.75));
		}
	}

	color += bloom * clamp(u_bloom_strength, 0.0, 1.5);

	// Rain softly cools and desaturates the image without touching the
	// geometry or the sky tint above.
	float rain = clamp(rainStrength, 0.0, 1.0);
	if (rain > 0.001) {
		float rain_luma = dot(color, LUMA);
		color = mix(color, vec3(rain_luma) * vec3(0.92, 0.97, 1.05),
				rain * 0.22);
	}

	color *= u_exposure;

	// Soft highlight shoulder. It starts at 0.7 and never touches the
	// midtones, so it works both with and without the built-in tone mapping.
	vec3 shoulder = color / (1.0 + max(color - 0.7, 0.0) * 1.6);
	color = mix(color, shoulder, clamp(u_filmic, 0.0, 1.0));

	color = (color - 0.5) * u_contrast + 0.5;

	float luma = dot(color, LUMA);
	color = mix(vec3(luma), color, u_saturation);

	// Split tone: cool the shadows and warm the highlights instead of
	// shifting every pixel in the same direction.
	float tone = smoothstep(0.2, 0.8, luma);
	vec3 cool = vec3(1.0 - u_warmth * 0.5, 1.0, 1.0 + u_warmth * 0.5);
	vec3 warm = vec3(1.0 + u_warmth, 1.0, 1.0 - u_warmth);
	color *= mix(cool, warm, tone);

	// Subtle radial vignette.
	vec2 q = uv - 0.5;
	float vignette = 1.0 - dot(q, q) * u_vignette * 2.0;
	color *= clamp(vignette, 0.0, 1.0);

	color = clamp(color, 0.0, 1.0);
	// Do not add per-pixel hash dither here: on close or dark surfaces it is
	// visible as grain. The engine's `debanding` setting can handle banding,
	// and the cloud layer has its own half-resolution dither/blur.
	gl_FragColor = vec4(color, 1.0);
}
