// Same bridge as the nodes hook, with a weaker strength so entities pick up
// the halo without turning into light sources.
uniform float u_glow;

	vec2 pack_uv = gl_FragCoord.xy / max(u_pack_texture_size, vec2(1.0));
	vec3 pack_glow = texture2D(u_pack_texture, pack_uv.st).rgb;
	col.rgb += pack_glow * clamp(u_glow, 0.0, 2.0) * 0.7;
