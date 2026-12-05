// Hide Luanti's box cloud mesh. Vista renders its own volumetric layer in
// clouds_layer.frag, so the engine cloud faces must not reach the scene.

void main(void)
{
	discard;
}
