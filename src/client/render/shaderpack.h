// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "pipeline.h"
#include "client/shader.h"

#include <map>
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

// Scene G-buffer attachment slots (Phase 2). They are allocated only when the
// pack requests one of the `normal`, `light` or `material` pass inputs. The 3D
// scene target renders into these attachments and pack passes sample them.
//
// Keeping them at 32..34 leaves the built-in post-processing range (0..23),
// the scene/ping-pong slots (29..31) and the named buffer range (40+) intact.
constexpr u8 TEXTURE_GBUFFER_NORMAL = 32;
constexpr u8 TEXTURE_GBUFFER_LIGHT = 33;
constexpr u8 TEXTURE_GBUFFER_MATERIAL = 34;

// External scene textures bound to pack passes (Phase 2 Wave 2B). Unlike the
// G-buffer slots these are not render targets owned by the TextureBuffer:
// they are pointers into the shadow renderer, refreshed every frame by a small
// pipeline step. Slot 35 is the merged shadow map, slot 36 the separate color
// shadow map used when colored shadows are enabled.
constexpr u8 TEXTURE_SHADOW = 35;
constexpr u8 TEXTURE_SHADOW_COLOR = 36;

// Depth texture of the scene, matches addPostProcessing() and the pack-only
// pipeline.
constexpr u8 TEXTURE_DEPTH = 1;

// Named buffer slots (Wave 2).
//
// Every `buffer.<name>` declaration gets a fixed slot derived from the sorted
// declaration order. History buffers get a second slot: the "current" slot is
// written by passes, the "previous" slot is read by inputs and then swapped at
// the end of the frame.
//
// Layout:
//   40 ..  71  current slot of the 32 named buffers
//   72 .. 103  previous (history) slot of the same 32 named buffers
//
// This range deliberately starts after the built-in post-processing slots
// (0..23) and after the scene/ping-pong slots (29..31). The static_asserts
// below keep future changes from silently overlapping them.
constexpr u8 TEXTURE_BUFFER_BASE = 40;
constexpr u8 MAX_NAMED_BUFFERS = 32;
constexpr u8 TEXTURE_HISTORY_BASE = TEXTURE_BUFFER_BASE + MAX_NAMED_BUFFERS;

// Maximum number of render targets a single pack pass may write. This is a
// conservative, portable limit: desktop GL supports more, but four covers the
// useful G-buffer-style cases and matches the number of attachment slots the
// shader macros expose.
constexpr size_t MAX_MRT_OUTPUTS = 4;

static_assert(TEXTURE_BUFFER_BASE > 23,
		"named buffer slots must not overlap the built-in post-processing slots");
static_assert(TEXTURE_BUFFER_BASE != TEXTURE_DEPTH &&
		TEXTURE_BUFFER_BASE != TEXTURE_SCENE &&
		TEXTURE_BUFFER_BASE != TEXTURE_PING_A &&
		TEXTURE_BUFFER_BASE != TEXTURE_PING_B,
		"named buffer slots must not overlap the scene/ping-pong/depth slots");
static_assert(TEXTURE_HISTORY_BASE > TEXTURE_BUFFER_BASE &&
		TEXTURE_HISTORY_BASE + MAX_NAMED_BUFFERS - 1 <= 255,
		"history buffer slots must fit in a texture index and follow the "
		"current slots");
static_assert(TEXTURE_GBUFFER_NORMAL > 23 &&
		TEXTURE_GBUFFER_NORMAL != TEXTURE_SCENE &&
		TEXTURE_GBUFFER_NORMAL != TEXTURE_PING_A &&
		TEXTURE_GBUFFER_NORMAL != TEXTURE_PING_B &&
		TEXTURE_GBUFFER_LIGHT == TEXTURE_GBUFFER_NORMAL + 1 &&
		TEXTURE_GBUFFER_MATERIAL == TEXTURE_GBUFFER_LIGHT + 1 &&
		TEXTURE_GBUFFER_MATERIAL < TEXTURE_BUFFER_BASE,
		"G-buffer slots must be contiguous and must not overlap the built-in, "
		"scene, ping-pong or named buffer slots");
static_assert(TEXTURE_SHADOW == TEXTURE_GBUFFER_MATERIAL + 1 &&
		TEXTURE_SHADOW_COLOR == TEXTURE_SHADOW + 1 &&
		TEXTURE_SHADOW_COLOR < TEXTURE_BUFFER_BASE,
		"shadow slots must follow the G-buffer slots and must not overlap the "
		"built-in, scene, ping-pong or named buffer slots");

// Slot of the current (write) texture of the buffer at the given index.
constexpr u8 getBufferSlot(size_t index)
{
	return (u8)(TEXTURE_BUFFER_BASE + index);
}

// Slot of the previous-frame (history read) texture of the buffer at the given
// index. Only valid for buffers with `history = true`.
constexpr u8 getHistoryBufferSlot(size_t index)
{
	return (u8)(TEXTURE_HISTORY_BASE + index);
}

// Internal representation of a manifest uniform. Shared between the
// post-processing pass setters and the material uniform factory.
struct ShaderPackUniform
{
	std::string name;
	enum class Type { FLOAT, INT, BOOL, VEC2, VEC3, VEC4 } type;
	float values[4] {};
	s32 integer = 0;
	// Cached uniform location, valid while the material renderer services are
	// unchanged.
	s32 id = -1;
	// Set after the first failed setPixelShaderConstant() call so a broken
	// uniform only produces one warning instead of one per frame.
	bool warned = false;
};

/// Uniform types declared by the GLSL sources of a pack, keyed by uniform name.
/// Used to coerce configured values to the type the shader actually expects.
using DeclaredUniformTypes = std::map<std::string, ShaderPackUniform::Type>;

/// Texture filter modes accepted by `buffer.<name>.filter` and
/// `texture.<name>.filter`.
enum class ShaderPackFilter { NEAREST, LINEAR };

/// Texture wrap modes accepted by `buffer.<name>.wrap` and
/// `texture.<name>.wrap`.
enum class ShaderPackWrap { CLAMP, REPEAT };

/// Color formats accepted by `buffer.<name>.format`. Mapped to an Irrlicht
/// ECOLOR_FORMAT and validated against the driver when the pack is appended to
/// the pipeline.
enum class ShaderPackBufferFormat {
	RGBA8,
	RGBA16F,
	R16F,
	R8,
	RG8,
	RGB8,
	RGBA16,
	RGBA32F,
	R32F,
};

/// A `buffer.<name>.*` declaration.
struct ShaderPackBuffer
{
	std::string name;
	float scale = 1.0f;
	ShaderPackBufferFormat format = ShaderPackBufferFormat::RGBA8;
	ShaderPackFilter filter = ShaderPackFilter::LINEAR;
	ShaderPackWrap wrap = ShaderPackWrap::CLAMP;
	/// Default clear state for passes writing to this buffer. A pass-level
	/// `pass.<name>.clear` overrides it.
	bool clear = true;
	/// Allocate a second texture slot for last-frame feedback. Inputs named
	/// `buffer.<name>` read the previous slot; outputs write the current slot,
	/// which is swapped to "previous" at the end of the frame.
	bool history = false;
	/// Expose this buffer to the nodes/object material shaders as
	/// `u_pack_texture` (texture unit 2). At most one buffer or texture may
	/// set this; a buffer wins over a texture with a warning.
	bool material = false;
};

/// A `texture.<name>.*` declaration. The image is loaded lazily when the
/// render pipeline is built and then bound to the extra texture units of the
/// passes that request it.
struct ShaderPackTexture
{
	std::string name;
	std::string file;
	ShaderPackFilter filter = ShaderPackFilter::LINEAR;
	ShaderPackWrap wrap = ShaderPackWrap::CLAMP;
	/// Expose this image to the nodes/object material shaders as
	/// `u_pack_texture` (texture unit 2).
	bool material = false;
};

/// UI-only metadata from `param.<scope>.<name>.*`.
struct ShaderPackParamMetadata
{
	bool has_type = false;
	ShaderPackUniform::Type type = ShaderPackUniform::Type::FLOAT;
	bool has_min = false;
	float min = 0.0f;
	bool has_max = false;
	float max = 0.0f;
	bool has_step = false;
	float step = 0.0f;
	std::string label;
	std::string description;
	std::vector<std::string> enum_values;
};

using ShaderPackParamMetadataMap =
		std::map<std::string, ShaderPackParamMetadata>;

/**
 * Structured result of a pack load attempt.
 *
 * The report is intentionally independent from logging and rendering so the
 * main menu, the future `--validate-shader-pack` CLI and unit tests can consume
 * it without parsing `debug.txt`.
 */
struct ShaderPackReport
{
	/// Pack directory name from the `shader_pack` setting.
	std::string name;
	/// Declared `format_version` (1 when the key is absent).
	int format_version = 1;
	/// Fatal problems that prevented the pack from loading.
	std::vector<std::string> errors;
	/// Non-fatal problems (a hook was disabled, a variant failed, ...).
	std::vector<std::string> warnings;
	/// Features that were parsed and stored but are not active yet.
	std::vector<std::string> unsupported;
	/// Names of the passes that were parsed.
	std::vector<std::string> passes;
	/// Names of the named buffers that were parsed.
	std::vector<std::string> buffers;
	/// Names of the pack textures that were parsed.
	std::vector<std::string> textures;
	/// Names of the pack-level uniforms that were parsed.
	std::vector<std::string> uniforms;
	/// Shader variants that compiled successfully.
	std::vector<std::string> compiled_variants;

	bool valid() const { return errors.empty(); }
};

/**
 * Process-global material uniforms configured by the active shader pack.
 *
 * `ShaderSource` clears the store when it is constructed and registers one
 * `MaterialUniformFactory` that reads it. Pack loading fills it before the
 * material shaders are rebuilt.
 *
 * Uniforms are stored per built-in material shader because a pack may expose
 * the same pack-level uniform to several categories while `nodes.uniform.*`
 * and `objects.uniform.*` only override the node/object shaders.
 */
struct MaterialUniformStore
{
	std::map<std::string, std::vector<ShaderPackUniform>> shaders;
};

/// Replace the material uniforms used by subsequently created material
/// shaders, keyed by shader name (`nodes_shader`, `cloud_shader`, ...).
void setMaterialUniforms(
		std::map<std::string, std::vector<ShaderPackUniform>> shaders);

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
 * Texture units used for the images exposed to the material shaders.
 *
 * Unit 0 holds the node/entity texture and unit 1 the crack overlay, so the
 * pack can use unit 2 and (when dynamic shadows are disabled) unit 3. The
 * shadow map occupies unit 3 whenever shadows are enabled, which is why a pack
 * may only expose one target in that case.
 */
constexpr u8 MATERIAL_TEXTURE_UNIT = 2;
constexpr size_t MAX_MATERIAL_TEXTURES = 2;

/**
 * Whether @p shader_name is a built-in material shader that declares the
 * pack texture samplers and receives the texture bindings.
 *
 * Covered: nodes, objects (entities, wielded items), clouds, stars/sky,
 * selection box, minimap and inventory previews. Every other shader (passes,
 * shadow passes, the post-processing chain) does not declare the samplers.
 */
bool hasMaterialSampler(const std::string &shader_name);

/**
 * Bind (or replace) the texture of one material slot.
 *
 * Slot 0 is texture unit 2 (`u_pack_texture`), slot 1 is unit 3
 * (`u_pack_texture2`). Called by the pack loader for images exposed with
 * `texture.<name>.material = true`, or once per frame by the pre-3D pass chain
 * for buffers exposed with `buffer.<name>.material = true`. The pointer is
 * owned by the driver or the render pipeline; this module never deletes it.
 */
void setMaterialTexture(u8 slot, video::ITexture *texture, v2u32 size);

/// Forget the texture bound to one slot.
void clearMaterialTexture(u8 slot);

/// Forget both material texture slots.
void clearMaterialTextures();

/// The currently bound texture of a slot, or nullptr.
video::ITexture *getMaterialTexture(u8 slot);

/// Size of the currently bound texture of a slot in pixels (0x0 if none).
v2u32 getMaterialTextureSize(u8 slot);

/**
 * Forget any material texture that belongs to @p buffer.
 *
 * Called from TextureBuffer's destructor so a destroyed render pipeline can
 * never leave the material shaders pointing at freed render targets.
 */
void forgetMaterialTextureBuffer(const TextureBuffer *buffer);

/**
 * Creates setters that expose the pack textures and their sizes to the
 * material shaders. Registered once per ShaderSource, like the material
 * uniform factory, so no per-shader allocation happens here.
 */
class MaterialTextureFactory : public IShaderUniformSetterFactory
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

	/// Structured load result. The report is also available for rejected packs
	/// through getLastReport().
	const ShaderPackReport &getReport() const { return m_report; }

	/// Parsed `buffer.<name>.*` declarations, keyed by name.
	const std::map<std::string, ShaderPackBuffer> &getBuffers() const
	{ return m_buffers; }

	/// Parsed `texture.<name>.*` declarations, keyed by name.
	const std::map<std::string, ShaderPackTexture> &getTextures() const
	{ return m_textures; }

	/// Parsed `param.*` metadata, keyed by the uniform scope (for example
	/// `uniform.wind_strength`, `pass.grade.strength` or `nodes.warmth`).
	const ShaderPackParamMetadataMap &getParamMetadata() const
	{ return m_param_metadata; }

	/// Parsed pack-level `uniform.<name>` constants (GLSL names are `u_*`).
	const std::vector<ShaderPackUniform> &getPackUniforms() const
	{ return m_pack_uniforms; }

	/// Declared `format_version` (1 if the key is absent).
	int getFormatVersion() const { return m_format_version; }

	/// Whether the pack samples the scene G-buffer through the `normal`,
	/// `light` or `material` pass inputs. Only then are the extra render
	/// targets allocated and `ENABLE_GBUFFER` defined for the material
	/// shaders.
	bool wantsGbuffer() const { return m_wants_gbuffer; }

	/// Whether the pack contains any post-processing passes. A material-only
	/// pack returns false even though it is valid and may have modified the
	/// nodes and/or object shader.
	bool hasPasses() const { return !m_passes.empty(); }

	/// Whether any pass runs after the 3D scene (everything except the
	/// `prepare`/`begin` stages). Only these passes can read the scene,
	/// `original`, depth, the G-buffer or the shadow map.
	bool hasPostPasses() const;

	/// Whether any pass runs before the 3D scene (`prepare`/`begin` stages).
	/// These passes can only read named buffers and pack textures, and must
	/// write a named buffer.
	bool hasPreparePasses() const;

	/// One image or buffer exposed to the material shaders.
	struct MaterialTarget
	{
		std::string name;
		/// True for `buffer.<name>.material`, false for
		/// `texture.<name>.material = true`.
		bool buffer = false;
		/// Texture unit the target is bound to.
		u8 unit = MATERIAL_TEXTURE_UNIT;
	};

	/// Targets exposed to the material shaders, in unit order (unit 2 first).
	/// Empty when the pack exposes nothing; never longer than
	/// MAX_MATERIAL_TEXTURES.
	const std::vector<MaterialTarget> &getMaterialTargets() const
	{ return m_material_targets; }

	/// Whether any material target is a named buffer (needs a pipeline step).
	bool hasMaterialBuffer() const;

	/// Load (or return the cached) image of an exposed texture target.
	video::ITexture *getMaterialImage(video::IVideoDriver *driver,
			const std::string &name);

	/// Whether material effects are still active. Cleared by
	/// disableMaterialEffects().
	bool isActive() const { return m_active; }

	const std::string &getName() const { return m_name; }

	/**
	 * Undo all material effects of this pack.
	 *
	 * Restores the built-in hook/override sources, clears the global material
	 * uniforms and drops the pass list. The caller is responsible for
	 * rebuilding the shader source afterwards; this is used by the
	 * content-rebuild error path in Client::afterContentReceived().
	 */
	void disableMaterialEffects(IWritableShaderSource *source);

	/// True if any material hook or full override is currently applied.
	bool hasActiveMaterialEffects() const;

	/// Restore the built-in sources of all active hooks.
	bool restoreMaterialHooks(IWritableShaderSource *source);
	/// Restore both built-in sources of all active full overrides.
	bool restoreMaterialOverrides(IWritableShaderSource *source);

	/**
	 * Append all passes to the pipeline.
	 *
	 * The built-in final image is written to @p input_texture and passed to
	 * every pass that requests the `original` input. Passes that request
	 * `scene` receive the previous pass' output (or @p input_texture for the
	 * first pass). Without an explicit `pass.output` outputs are ping-ponged
	 * between TEXTURE_PING_A and TEXTURE_PING_B.
	 *
	 * Named buffers use fixed slots (TEXTURE_BUFFER_BASE + index). Inputs
	 * named `buffer.<name>` read the current slot of a normal buffer and the
	 * previous slot of a `history = true` buffer. Outputs named
	 * `buffer.<name>` always write the current slot; history buffers are
	 * swapped at the end of the frame. A pass may list up to four declared
	 * buffers in `pass.<name>.output`; they are attached to one framebuffer
	 * and written through MRT. The first output becomes the `scene` input of
	 * the next pass, and every written history buffer is swapped at frame
	 * end.
	 *
	 * The last pass still needs a render target (usually the screen) set by
	 * the caller, unless it has an explicit named output.
	 *
	 * @param pipeline pipeline that takes ownership of the created steps
	 * @param buffer texture buffer shared with the built-in post-processing
	 * @param input_texture texture index holding the built-in final output
	 * @param scale base scale factor of the render targets
	 * @param client client used to access the video driver
	 * @param final_target if not nullptr, the last pass renders directly into
	 *        this target instead of allocating an unused ping-pong texture
	 * @return the last appended step, or nullptr if the pack has no passes
	 */
	RenderStep *appendPasses(RenderPipeline *pipeline, TextureBuffer *buffer,
			u8 input_texture, v2f scale, Client *client,
			RenderTarget *final_target = nullptr);

	/**
	 * Append the `prepare`/`begin` passes to the pipeline.
	 *
	 * Must be called before the 3D scene step is added, because these passes
	 * run before the scene exists. They can read named buffers and pack
	 * textures only; scene, original, depth, G-buffer and shadow inputs are
	 * not available yet. Every prepare pass must write a named buffer through
	 * `pass.<name>.output`.
	 *
	 * A pass that exposes its output buffer to the material shaders
	 * (`buffer.<name>.material = true`) also installs a step that binds that
	 * buffer to the material texture unit for the following 3D draws.
	 *
	 * @return the last appended step, or nullptr if the pack has no prepare
	 *         passes
	 */
	RenderStep *appendPreparePasses(RenderPipeline *pipeline,
			TextureBuffer *buffer, v2f scale, Client *client);

private:
	struct Pass
	{
		// SCENE is the previous pass output (or the built-in final image for
		// the first pass); ORIGINAL is always the built-in final image;
		// NORMAL/LIGHT/MATERIAL sample the scene G-buffer attachments; SHADOW
		// and SHADOW_COLOR sample the shadow renderer's external textures;
		// BUFFER refers to the name stored in input_buffers at the same index.
		enum class Input { SCENE, ORIGINAL, DEPTH, NORMAL, LIGHT, MATERIAL,
				SHADOW, SHADOW_COLOR, BUFFER };

		// Stage order is applied inside the pack chain. All stages still run
		// after the built-in second_stage; pre-3D prepare/begin semantics need
		// the Phase 2 stage graph.
		enum class Stage { PREPARE, BEGIN, DEFERRED, COMPOSITE, FINAL, END };
		enum class Blend { OFF, ALPHA, ADD };
		enum class DepthTest { OFF, LESS, LEQUAL };
		enum class Cull { OFF, BACK, FRONT };

		std::string name;
		std::vector<Input> inputs;
		// True if `pass.<name>.inputs` was configured explicitly. An omitted
		// list defaults to `scene`, except for pre-3D passes which have no
		// scene to read.
		bool inputs_configured = false;
		// Parallel to `inputs`: empty for SCENE/ORIGINAL/DEPTH, the buffer name
		// for BUFFER entries.
		std::vector<std::string> input_buffers;
		float scale = 1.0f;
		std::string vertex_source;
		std::string fragment_source;
		u32 shader_id = 0;

		Stage stage = Stage::COMPOSITE;
		bool clear = true;
		// True if `pass.<name>.clear` was explicitly configured. Otherwise the
		// output buffer's `buffer.<name>.clear` (or the old default true) wins.
		bool clear_configured = false;
		Blend blend = Blend::OFF;
		DepthTest depth_test = DepthTest::LEQUAL;
		bool depth_write = true;
		Cull cull = Cull::OFF;
		std::vector<std::string> output_buffers;
		std::vector<std::string> textures;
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

	// A full replacement of one of the built-in program shaders.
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

	ShaderPack();

	// Report/logging helpers. All warnings and errors of a load attempt end up
	// in m_report; errors additionally make the pack invalid.
	void addWarning(const std::string &message);
	void addError(const std::string &message);
	void addUnsupported(const std::string &message);
	void warnDeprecatedKeys();

	bool parseParamMetadata(const Settings &conf);
	bool parseParamField(const std::string &target, const std::string &field,
			const std::string &value);
	bool parseBuffers(const Settings &conf, const std::string &pack_dir);
	bool parseTextures(const Settings &conf, const std::string &pack_dir);
	bool parsePackUniforms(const Settings &conf);

	/// Read a shader source file and expand its `#include` directives.
	bool readShaderSource(const std::string &pack_dir,
			const std::string &filename, const std::string &source_name,
			std::string &out, std::string &error);

	/// Load a pack texture through the video driver, caching the result for
	/// the lifetime of the pack. Returns nullptr if the file is missing or
	/// cannot be loaded; the caller skips the corresponding texture unit.
	video::ITexture *getPackTexture(video::IVideoDriver *driver,
			const ShaderPackTexture &texture);

	bool loadFromSetting(Client *client);
	bool loadMaterialHook(Client *client, const std::string &pack_dir,
			const std::string &filename, MaterialHook &hook,
			DeclaredUniformTypes &declared_uniforms);
	bool loadMaterialOverride(Client *client, const std::string &pack_dir,
			bool has_vertex, const std::string &vertex_file,
			bool has_fragment, const std::string &fragment_file,
			MaterialOverride &mat_override,
			DeclaredUniformTypes &declared_uniforms);
	bool loadPass(const std::string &pack_dir, const std::string &pass_name,
			const Settings &conf, Pass &pass,
			std::vector<ShaderPackUniform> &uniforms,
			DeclaredUniformTypes &declared_uniforms);
	/**
	 * Compile a curated set of material variants of the applied hooks and
	 * overrides. A failing variant disables the material effects of the
	 * offending shader instead of leaving a source that the deferred content
	 * rebuild would reject.
	 *
	 * @return true if any material effects were disabled
	 */
	bool validateMaterialVariants(IWritableShaderSource *source);

	// Fixed slot of every named buffer, derived from the sorted declaration
	// order. Used by both the pre-3D and the post-3D pass builders.
	void buildBufferIndices(std::map<std::string, size_t> &indices) const;

	// Configure the texture of one named buffer slot (current or history).
	// Returns the slot; repeated calls for the same slot are no-ops so the
	// texture definition is not marked dirty on every pipeline build.
	u8 allocateBufferTexture(TextureBuffer *buffer,
			video::IVideoDriver *driver, const ShaderPackBuffer &definition,
			size_t index, bool history_slot, v2f scale,
			video::ECOLOR_FORMAT fallback_format,
			std::map<u8, bool> &allocated);

	std::string m_name;
	// Absolute pack directory, stored so pack textures can be resolved when
	// the render pipeline is built.
	std::string m_pack_dir;
	bool m_defer_rebuild = false;
	bool m_active = true;
	int m_format_version = 1;
	bool m_v1_keys_warned = false;
	// Set while parsing `pass.<name>.inputs` when any pass samples the scene
	// G-buffer (`normal`, `light` or `material`).
	bool m_wants_gbuffer = false;
	std::vector<Pass> m_passes;
	// `prepare`/`begin` passes, run before the 3D scene. They are kept apart
	// from m_passes so each list can be appended at the right place in the
	// rendering pipeline.
	std::vector<Pass> m_prepare_passes;
	// Images or buffers exposed to the material shaders, in unit order.
	std::vector<MaterialTarget> m_material_targets;
	// Parsed v2 declarations. Buffers are allocated by appendPasses(); pack
	// textures are loaded on first use while building the pipeline.
	std::map<std::string, ShaderPackBuffer> m_buffers;
	std::map<std::string, ShaderPackTexture> m_textures;
	// Textures loaded through the video driver. The driver caches and owns
	// these, so the raw pointers are only valid while the driver is alive and
	// are never deleted here.
	video::IVideoDriver *m_texture_driver = nullptr;
	std::map<std::string, video::ITexture *> m_loaded_textures;
	// Pack-level `uniform.<name>` constants exposed as `u_<name>` to passes.
	std::vector<ShaderPackUniform> m_pack_uniforms;
	// Raw configured values aligned with m_pack_uniforms.
	std::vector<std::string> m_pack_uniform_values;
	ShaderPackParamMetadataMap m_param_metadata;
	ShaderPackReport m_report;
	// Supported per-category hook targets. One entry per built-in shader.
	// Hooks and overrides share a single shader rebuild.
	std::vector<MaterialHook> m_material_hooks;
	// Supported full program replacements, aligned with m_material_hooks.
	std::vector<MaterialOverride> m_material_overrides;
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

/**
 * Whether the preloaded pack samples the scene G-buffer.
 *
 * Returns false when no pack is loaded or the pack only uses scene/original/
 * depth/buffer inputs, so the G-buffer targets stay unallocated and the
 * material shaders keep `ENABLE_GBUFFER` undefined.
 */
bool wantsGbuffer();

/**
 * Structured report of the most recent ShaderPack::load() call.
 *
 * Unlike ShaderPack::getReport(), this is also available when loading failed,
 * which is what the main-menu validation UI and the future CLI will consume.
 */
const ShaderPackReport &getLastReport();

/**
 * Disable the pack loaded by preload() after a failed shader rebuild.
 *
 * Undoes the pack's material effects and clears the preloaded pack. The caller
 * must rebuild the shader source afterwards. Post-processing passes are
 * dropped as well because the whole pack is disabled.
 *
 * @return true if a pack was preloaded (whether or not it had material
 *         effects), false if there was no pack to disable.
 */
bool disablePreloaded(Client *client);

} // namespace shaderpack
