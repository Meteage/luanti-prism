// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "pipeline.h"
#include "client/shader.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

class Client;
class Settings;

namespace shaderpack
{

// Texture buffer slots reserved for shader packs. The built-in post-processing
// chain uses indices up to 23 (TEXTURE_SCALE_UP + mipmap levels), so these are
// free.
constexpr u8 TEXTURE_SCENE = 29;
constexpr u8 TEXTURE_PING_A = 30;
constexpr u8 TEXTURE_PING_B = 31;

// Depth texture of the scene, matches addPostProcessing() and the pack-only
// pipeline.
constexpr u8 TEXTURE_DEPTH = 1;

// Internal representation of a manifest uniform. Shared between the
// post-processing pass setters and the material uniform factory.
struct ShaderPackUniform
{
	std::string name;
	enum class Type { FLOAT, INT, BOOL, VEC3, VEC4 } type;
	float values[4] {};
	s32 integer = 0;
	// Cached uniform location, valid while the material renderer services are
	// unchanged.
	s32 id = -1;
};

/**
 * Process-global material uniforms configured by the active shader pack.
 *
 * `ShaderSource` clears the store when it is constructed and registers one
 * `MaterialUniformFactory` that reads it. Pack loading fills it before the
 * material shaders are rebuilt.
 */
struct MaterialUniformStore
{
	std::vector<ShaderPackUniform> nodes;
	std::vector<ShaderPackUniform> objects;
};

/// Replace the material uniforms used by subsequently created node and object
/// shaders.
void setMaterialUniforms(std::vector<ShaderPackUniform> nodes,
		std::vector<ShaderPackUniform> objects);

/// Clear the material uniforms, so new shaders get no material setters.
void clearMaterialUniforms();

/**
 * Creates non-refcounted setters for the material uniforms in the global
 * `MaterialUniformStore`.
 */
class MaterialUniformFactory : public IShaderUniformSetterFactory
{
public:
	IShaderUniformSetter *create(const std::string &name) override;
};

/**
 * A post-processing shader pack loaded from a `shaderpacks/<name>/pack.conf`.
 *
 * Packs are parsed and compiled once when the render pipeline is built. They
 * only ever append PostProcessingStep instances to an existing pipeline; the
 * built-in chain is left untouched.
 */
class ShaderPack
{
public:
	/**
	 * Load and compile the pack configured by the `shader_pack` setting.
	 *
	 * @param client client used to access the shader source
	 * @param defer_rebuild if true, material hooks/uniforms/overrides are
	 *        applied but the shader source is not rebuilt. The caller must
	 *        perform the rebuild afterwards (used during content load, before
	 *        scene objects cache material IDs).
	 * @return a loaded pack, or nullptr if the setting is empty or the pack is
	 *         invalid. Errors are logged as warnings and never throw.
	 */
	static std::unique_ptr<ShaderPack> load(Client *client,
			bool defer_rebuild = false);

	~ShaderPack() = default;

	ShaderPack(const ShaderPack &) = delete;
	ShaderPack &operator=(const ShaderPack &) = delete;

	/// Whether the pack contains any post-processing passes. A material-only
	/// pack returns false even though it is valid and may have modified the
	/// nodes and/or object shader.
	bool hasPasses() const { return !m_passes.empty(); }

	/**
	 * Append all passes to the pipeline.
	 *
	 * The built-in final image is written to @p input_texture and passed to
	 * every pass that requests the `original` input. Passes that request
	 * `scene` receive the previous pass' output (or @p input_texture for the
	 * first pass). Outputs are ping-ponged between TEXTURE_PING_A and
	 * TEXTURE_PING_B. The last pass still needs a render target (usually the
	 * screen) set by the caller.
	 *
	 * @param pipeline pipeline that takes ownership of the created steps
	 * @param buffer texture buffer shared with the built-in post-processing
	 * @param input_texture texture index holding the built-in final output
	 * @param scale base scale factor of the render targets
	 * @param client client used to access the video driver
	 * @return the last appended step, or nullptr if the pack has no passes
	 */
	RenderStep *appendPasses(RenderPipeline *pipeline, TextureBuffer *buffer,
			u8 input_texture, v2f scale, Client *client);

private:
	struct Pass
	{
		enum class Input { SCENE, ORIGINAL, DEPTH };

		std::string name;
		// SCENE is the previous pass output (or the built-in final image for
		// the first pass); ORIGINAL is always the built-in final image.
		std::vector<Input> inputs;
		float scale = 1.0f;
		std::string vertex_source;
		std::string fragment_source;
		u32 shader_id = 0;
	};

	// A fragment hook injected into one of the built-in material shaders.
	struct MaterialHook
	{
		std::string shader_name;
		std::string marker;
		// Built-in fragment source, kept so the hook can be rolled back if the
		// pack turns out to be invalid later (e.g. a pass fails to compile).
		std::string original;
		bool active = false;
	};

	// A full replacement of one of the built-in material shaders.
	struct MaterialOverride
	{
		std::string shader_name;
		// Built-in sources, kept so the override can be rolled back if it is
		// invalid or the pack turns out to be invalid later.
		std::string original_vertex;
		std::string original_fragment;
		bool has_vertex = false;
		bool has_fragment = false;
		bool active = false;
	};

	ShaderPack() = default;

	bool loadFromSetting(Client *client);
	bool loadMaterialHook(Client *client, const std::string &pack_dir,
			const std::string &filename, MaterialHook &hook);
	bool loadMaterialOverride(Client *client, const std::string &pack_dir,
			bool has_vertex, const std::string &vertex_file,
			bool has_fragment, const std::string &fragment_file,
			MaterialOverride &mat_override);
	bool loadPass(const std::string &pack_dir, const std::string &pass_name,
			const Settings &conf, Pass &pass,
			std::vector<ShaderPackUniform> &uniforms);

	std::string m_name;
	bool m_defer_rebuild = false;
	std::vector<Pass> m_passes;
	// Supported material hooks. Both snippets share a single shader rebuild.
	std::array<MaterialHook, 2> m_material_hooks = {{
		{"nodes_shader", "// SHADERPACK_NODES_HOOK"},
		{"object_shader", "// SHADERPACK_OBJECTS_HOOK"},
	}};
	// Supported full material replacements. They share the same rebuild.
	std::array<MaterialOverride, 2> m_material_overrides = {{
		{"nodes_shader"},
		{"object_shader"},
	}};
};

/**
 * Load the configured pack for the upcoming render pipeline.
 *
 * Must be called after the client content and shaders are available, but
 * before scene objects (clouds, sky, HUD, ...) cache shader material IDs.
 * The returned object is owned by the shaderpack module and is reused by
 * addPostProcessing()/addShaderPackOnly().
 */
void preload(Client *client);

/// The pack loaded by preload(), or nullptr if none is active.
ShaderPack *getPreloaded();

} // namespace shaderpack
