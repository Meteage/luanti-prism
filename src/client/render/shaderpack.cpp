// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "shaderpack.h"

#include "secondstage.h"
#include "plain.h"

#include "client/client.h"
#include "client/shader.h"
#include "client/shadows/dynamicshadowsrender.h"
#include "client/tile.h"
#include "filesys.h"
#include "irr_ptr.h"
#include "log.h"
#include "porting.h"
#include "settings.h"
#include "util/string.h"

#include <ISceneManager.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <limits>
#include <string_view>
#include <utility>

namespace shaderpack
{

namespace
{

MaterialUniformStore &materialUniformStore()
{
	static MaterialUniformStore store;
	return store;
}

std::unique_ptr<ShaderPack> g_preloaded_pack;
ShaderPackReport g_last_report;

/// Concrete no-op step used to absorb a caller's final-target assignment when
/// the last pack pass writes to an explicit named buffer instead of the screen.
class NoOpStep final : public TrivialRenderStep
{
public:
	void run(PipelineContext &) override {}
};

/**
 * Bind the shadow renderer's textures to the external slots of a texture
 * buffer once per frame.
 *
 * The shadow renderer is owned by the RenderingCore and is only reachable
 * through PipelineContext while the pipeline runs; the RenderingCore is
 * installed after the pipeline is built, so caching the pointers in
 * appendPasses() would either see the previous core or miss the renderer
 * entirely. Everything is refreshed here, without allocating.
 *
 * When shadows are disabled or unavailable the regular shadow slot points at
 * the scene color, so a pass never samples an unallocated texture and a pack
 * keeps working with a one-time warning instead of a black screen.
 */
class BindShadowTexturesStep final : public TrivialRenderStep
{
public:
	BindShadowTexturesStep(TextureBuffer *buffer, u8 fallback_slot,
			bool need_shadow, bool need_color, std::string pack_name,
			std::string pass_name) :
			m_buffer(buffer),
			m_fallback_slot(fallback_slot),
			m_need_shadow(need_shadow),
			m_need_color(need_color),
			m_pack_name(std::move(pack_name)),
			m_pass_name(std::move(pass_name))
	{}

	void run(PipelineContext &context) override
	{
		ShadowRenderer *renderer = context.shadow_renderer;
		const bool active = renderer && renderer->is_active();
		video::ITexture *scene = m_buffer->getTexture(m_fallback_slot);
		video::ITexture *shadow = active ? renderer->get_texture() : scene;

		if (m_need_shadow)
			m_buffer->setExternalTexture(TEXTURE_SHADOW, shadow);
		if (m_need_color) {
			video::ITexture *color = active ?
					renderer->getColorTexture() : nullptr;
			// Colored shadows are opt-in; without them the color slot falls
			// back to the depth-like regular shadow map.
			m_buffer->setExternalTexture(TEXTURE_SHADOW_COLOR,
					color ? color : shadow);
		}

		if (!active) {
			// The first frames can run before the shadow renderer has updated
			// its map (or before the server sent a non-zero intensity). Only
			// warn after the slot has stayed unavailable for a while, and only
			// once per pack. A missing renderer (shadows disabled by setting)
			// warns immediately.
			if (m_inactive_frames < 1000)
				++m_inactive_frames;
			if (!m_warned && (!renderer || m_inactive_frames >= 60)) {
				m_warned = true;
				warningstream << "Shader pack \"" << m_pack_name
					<< "\": shadows are disabled/unavailable; pass \""
					<< m_pass_name << "\" reads the scene color instead"
					<< std::endl;
			}
		} else {
			m_inactive_frames = 0;
		}
	}

private:
	TextureBuffer *m_buffer;
	u8 m_fallback_slot;
	bool m_need_shadow;
	bool m_need_color;
	std::string m_pack_name;
	std::string m_pass_name;
	bool m_warned = false;
	u32 m_inactive_frames = 0;
};

// Defined below; used by the uniform setters above their definitions.
const char *uniform_type_name(ShaderPackUniform::Type type);
bool set_uniform_value(const ShaderPackUniform &uniform,
		video::IMaterialRendererServices *services);

/// A sampler uniform of a pack pass and the texture unit it should read.
/// Both `u_texture_<name>` and `texture_<name>` are accepted; the setter only
/// writes the ones the linked shader actually declares.
struct ShaderPackSamplerBinding
{
	std::string u_name;
	std::string alias_name;
	s32 unit = 0;
	s32 u_id = -1;
	s32 alias_id = -1;
};

/**
 * Sets the constants declared in pack.conf as `u_<name>` uniforms and binds
 * the sampler uniforms of `pass.<name>.textures` to their texture units.
 *
 * Only cached id lookups and glUniform calls happen per frame; there is no
 * string formatting or heap allocation here.
 */
class ShaderPackUniformSetter : public IShaderUniformSetterRC
{
public:
	ShaderPackUniformSetter(std::vector<ShaderPackUniform> uniforms,
			std::vector<ShaderPackSamplerBinding> samplers) :
			m_uniforms(std::move(uniforms)),
			m_samplers(std::move(samplers))
	{}

	void onSetUniforms(video::IMaterialRendererServices *services) override
	{
		// The material renderer object changes when shaders are rebuilt, so
		// refresh the cached locations in that case. Give previously rejected
		// uniforms another chance on the new shader.
		if (m_services != services) {
			m_services = services;
			for (ShaderPackUniform &uniform : m_uniforms) {
				uniform.id = services->getPixelShaderConstantID(uniform.name.c_str());
				uniform.warned = false;
			}
			for (ShaderPackSamplerBinding &sampler : m_samplers) {
				sampler.u_id = services->getPixelShaderConstantID(
						sampler.u_name.c_str());
				sampler.alias_id = services->getPixelShaderConstantID(
						sampler.alias_name.c_str());
			}
		}

		for (ShaderPackUniform &uniform : m_uniforms) {
			if (uniform.id < 0 || uniform.warned)
				continue;

			if (set_uniform_value(uniform, services))
				continue;

			uniform.warned = true;
			warningstream << "Shader pack: cannot set uniform \""
				<< uniform.name << "\" as "
				<< uniform_type_name(uniform.type)
				<< "; check the type declared in the GLSL source"
				<< std::endl;
		}

		// A sampler uniform holds the unit index, not a color. The ids were
		// resolved once above, so this loop only issues two integer uniforms
		// per binding at most.
		for (ShaderPackSamplerBinding &sampler : m_samplers) {
			if (sampler.u_id >= 0)
				services->setPixelShaderConstant(sampler.u_id,
						&sampler.unit, 1);
			if (sampler.alias_id >= 0)
				services->setPixelShaderConstant(sampler.alias_id,
						&sampler.unit, 1);
		}
	}

private:
	std::vector<ShaderPackUniform> m_uniforms;
	std::vector<ShaderPackSamplerBinding> m_samplers;
	video::IMaterialRendererServices *m_services = nullptr;
};

/**
 * Non-refcounted variant used for the built-in nodes and object shaders.
 *
 * `ShaderCallback` owns it through a `unique_ptr` and asserts that factory
 * setters are not refcounted. Like the pass setter, it only caches uniform ids
 * once and then issues glUniform calls without per-frame allocations.
 */
class MaterialUniformSetter : public IShaderUniformSetter
{
public:
	explicit MaterialUniformSetter(std::vector<ShaderPackUniform> uniforms) :
			m_uniforms(std::move(uniforms))
	{}

	void onSetUniforms(video::IMaterialRendererServices *services) override
	{
		// The material renderer object changes when shaders are rebuilt, so
		// refresh the cached locations in that case. Give previously rejected
		// uniforms another chance on the new shader.
		if (m_services != services) {
			m_services = services;
			for (ShaderPackUniform &uniform : m_uniforms) {
				uniform.id = services->getPixelShaderConstantID(uniform.name.c_str());
				uniform.warned = false;
			}
		}

		for (ShaderPackUniform &uniform : m_uniforms) {
			if (uniform.id < 0 || uniform.warned)
				continue;

			if (set_uniform_value(uniform, services))
				continue;

			uniform.warned = true;
			warningstream << "Shader pack: cannot set uniform \""
				<< uniform.name << "\" as "
				<< uniform_type_name(uniform.type)
				<< "; check the type declared in the GLSL source"
				<< std::endl;
		}
	}

private:
	std::vector<ShaderPackUniform> m_uniforms;
	video::IMaterialRendererServices *m_services = nullptr;
};

std::string trim_str(std::string_view value)
{
	return std::string(trim(value));
}

std::vector<std::string> split_list(const std::string &value)
{
	std::vector<std::string> result;
	for (std::string &part : str_split(value, ',')) {
		std::string trimmed = trim_str(part);
		if (!trimmed.empty())
			result.push_back(std::move(trimmed));
	}
	return result;
}

bool parse_float(const std::string &text, float &out)
{
	std::string value = trim_str(text);
	if (value.empty())
		return false;

	char *end = nullptr;
	float parsed = std::strtof(value.c_str(), &end);
	if (end != value.c_str() + value.size() || !std::isfinite(parsed))
		return false;
	out = parsed;
	return true;
}

bool is_integer_literal(std::string_view value)
{
	if (value.empty())
		return false;

	size_t i = 0;
	if (value[0] == '+' || value[0] == '-') {
		i = 1;
		if (value.size() == 1)
			return false;
	}
	for (; i < value.size(); ++i) {
		if (!std::isdigit(static_cast<unsigned char>(value[i])))
			return false;
	}
	return true;
}

bool parse_integer(const std::string &text, s32 &out)
{
	std::string value = trim_str(text);
	if (!is_integer_literal(value))
		return false;

	char *end = nullptr;
	long parsed = std::strtol(value.c_str(), &end, 10);
	if (end != value.c_str() + value.size() ||
			parsed < std::numeric_limits<s32>::min() ||
			parsed > std::numeric_limits<s32>::max())
		return false;
	out = (s32)parsed;
	return true;
}

/// Strict boolean parser for v2 keys. Accepts the same spellings as Irrlicht
/// and the engine's config files, but rejects anything else instead of
/// silently treating it as false.
bool parse_bool(const std::string &text, bool &out)
{
	const std::string value = lowercase(trim_str(text));
	if (value == "true" || value == "yes" || value == "on" || value == "1") {
		out = true;
		return true;
	}
	if (value == "false" || value == "no" || value == "off" || value == "0") {
		out = false;
		return true;
	}
	return false;
}

std::vector<std::string> split_components(std::string_view value)
{
	std::vector<std::string> parts;
	std::string current;
	for (char c : value) {
		if (c == ',' || std::isspace(static_cast<unsigned char>(c))) {
			if (!current.empty()) {
				parts.push_back(std::move(current));
				current.clear();
			}
		} else {
			current += c;
		}
	}
	if (!current.empty())
		parts.push_back(std::move(current));
	return parts;
}

bool parse_uniform(const std::string &name, const std::string &text,
		ShaderPackUniform &out)
{
	std::string value = trim_str(text);
	if (value.empty())
		return false;

	out.name = name;
	out.type = ShaderPackUniform::Type::FLOAT;

	std::string lower = lowercase(value);
	if (lower == "true" || lower == "false") {
		out.type = ShaderPackUniform::Type::BOOL;
		out.integer = lower == "true" ? 1 : 0;
		return true;
	}

	if (is_integer_literal(value)) {
		out.type = ShaderPackUniform::Type::INT;
		return parse_integer(value, out.integer);
	}

	// Allow parentheses around vectors: `(1, 0.5, 0.2)`.
	if (value.size() >= 2 && value.front() == '(' && value.back() == ')')
		value = trim_str(std::string_view(value).substr(1, value.size() - 2));

	std::vector<std::string> parts = split_components(value);
	if (parts.size() == 1) {
		out.type = ShaderPackUniform::Type::FLOAT;
		return parse_float(parts[0], out.values[0]);
	}

	if (parts.size() == 2) {
		out.type = ShaderPackUniform::Type::VEC2;
		for (size_t i = 0; i < parts.size(); ++i) {
			if (!parse_float(parts[i], out.values[i]))
				return false;
		}
		return true;
	}

	if (parts.size() == 3 || parts.size() == 4) {
		out.type = parts.size() == 3 ? ShaderPackUniform::Type::VEC3 :
				ShaderPackUniform::Type::VEC4;
		for (size_t i = 0; i < parts.size(); ++i) {
			if (!parse_float(parts[i], out.values[i]))
				return false;
		}
		return true;
	}

	return false;
}

bool is_safe_filename(const std::string &filename)
{
	if (filename.empty() || filename == "." || filename == "..")
		return false;
	for (unsigned char c : filename) {
		if (c < 0x20 || c == 0x7f)
			return false;
	}
	return filename.find('/') == std::string::npos &&
			filename.find('\\') == std::string::npos &&
			filename.find(':') == std::string::npos;
}

/// A pack-relative path (may contain subdirectories) that cannot escape the
/// pack directory. Backslashes, drive letters, absolute paths, empty
/// components and `..` traversal are rejected.
bool is_safe_relative_path(const std::string &path)
{
	if (path.empty() || path == "." || path == "..")
		return false;
	if (path.front() == '/' || path.front() == '\\')
		return false;
	if (path.find('\\') != std::string::npos ||
			path.find(':') != std::string::npos)
		return false;
	for (unsigned char c : path) {
		if (c < 0x20 || c == 0x7f)
			return false;
	}

	size_t start = 0;
	while (start <= path.size()) {
		const size_t end = path.find('/', start);
		const std::string component = path.substr(start,
				end == std::string::npos ? std::string::npos : end - start);
		if (component.empty() || component == "." || component == "..")
			return false;
		if (end == std::string::npos)
			break;
		start = end + 1;
	}
	return true;
}

#ifdef _WIN32
bool path_component_equal(const std::filesystem::path &a,
		const std::filesystem::path &b)
{
	const std::wstring &left = a.native();
	const std::wstring &right = b.native();
	if (left.size() != right.size())
		return false;
	for (size_t i = 0; i < left.size(); ++i) {
		if (std::towlower(left[i]) != std::towlower(right[i]))
			return false;
	}
	return true;
}
#else
bool path_component_equal(const std::filesystem::path &a,
		const std::filesystem::path &b)
{
	return a == b;
}
#endif

/// Check that @p candidate is equal to or below @p base.
bool path_is_within(const std::filesystem::path &base,
		const std::filesystem::path &candidate)
{
	auto base_it = base.begin();
	auto cand_it = candidate.begin();
	for (; base_it != base.end(); ++base_it, ++cand_it) {
		if (cand_it == candidate.end() ||
				!path_component_equal(*base_it, *cand_it))
			return false;
	}
	return true;
}

/**
 * Resolve a pack-relative path to a canonical absolute path.
 *
 * Existing symlinks are resolved before the containment check, so a symlink
 * inside the pack cannot be used to read files outside of it.
 */
bool resolve_pack_path(const std::string &pack_dir,
		const std::string &relative, std::string &out, std::string &error)
{
	if (!is_safe_relative_path(relative)) {
		error = "invalid relative path \"" + relative + "\"";
		return false;
	}

	const std::string candidate = pack_dir + DIR_DELIM + relative;
	if (!fs::PathExists(candidate)) {
		error = "file not found: \"" + relative + "\"";
		return false;
	}

	std::error_code ec;
	try {
		const auto base = std::filesystem::weakly_canonical(
				std::filesystem::u8path(pack_dir), ec);
		if (ec) {
			error = "cannot resolve the pack directory";
			return false;
		}
		const auto path = std::filesystem::weakly_canonical(
				std::filesystem::u8path(candidate), ec);
		if (ec) {
			error = "cannot resolve \"" + relative + "\"";
			return false;
		}
		if (!path_is_within(base, path)) {
			error = "path escapes the pack directory: \"" + relative + "\"";
			return false;
		}

		out = path.u8string();
	} catch (const std::exception &e) {
		error = "cannot resolve \"" + relative + "\": " + e.what();
		return false;
	}
	return true;
}

/// Normalize a canonical path for cycle detection. Windows paths are compared
/// case-insensitively; other platforms keep exact byte comparison.
std::string make_cycle_key(const std::string &absolute)
{
#ifdef _WIN32
	std::string key = absolute;
	for (char &c : key) {
		const unsigned char uc = static_cast<unsigned char>(c);
		if (uc < 0x80)
			c = static_cast<char>(std::tolower(uc));
	}
	return key;
#else
	return absolute;
#endif
}

bool parse_filter(const std::string &text, ShaderPackFilter &out)
{
	const std::string value = lowercase(trim_str(text));
	if (value == "nearest") {
		out = ShaderPackFilter::NEAREST;
		return true;
	}
	if (value == "linear") {
		out = ShaderPackFilter::LINEAR;
		return true;
	}
	return false;
}

bool parse_wrap(const std::string &text, ShaderPackWrap &out)
{
	const std::string value = lowercase(trim_str(text));
	if (value == "clamp" || value == "clamp_to_edge") {
		out = ShaderPackWrap::CLAMP;
		return true;
	}
	if (value == "repeat") {
		out = ShaderPackWrap::REPEAT;
		return true;
	}
	return false;
}

bool parse_buffer_format(const std::string &text, ShaderPackBufferFormat &out)
{
	const std::string value = lowercase(trim_str(text));
	if (value == "rgba8") out = ShaderPackBufferFormat::RGBA8;
	else if (value == "rgba16f") out = ShaderPackBufferFormat::RGBA16F;
	else if (value == "r16f") out = ShaderPackBufferFormat::R16F;
	else if (value == "r8") out = ShaderPackBufferFormat::R8;
	else if (value == "rg8") out = ShaderPackBufferFormat::RG8;
	else if (value == "rgb8") out = ShaderPackBufferFormat::RGB8;
	else if (value == "rgba16") out = ShaderPackBufferFormat::RGBA16;
	else if (value == "rgba32f") out = ShaderPackBufferFormat::RGBA32F;
	else if (value == "r32f") out = ShaderPackBufferFormat::R32F;
	else return false;
	return true;
}

/// Map a parsed `buffer.<name>.format` to the closest Irrlicht color format.
/// Some names have no exact equivalent; those are documented here and checked
/// against the driver before the texture is created.
video::ECOLOR_FORMAT buffer_format_to_irr(ShaderPackBufferFormat format)
{
	switch (format) {
	case ShaderPackBufferFormat::RGBA8: return video::ECF_A8R8G8B8;
	case ShaderPackBufferFormat::RGBA16F: return video::ECF_A16B16G16R16F;
	case ShaderPackBufferFormat::R16F: return video::ECF_R16F;
	case ShaderPackBufferFormat::R8: return video::ECF_R8;
	case ShaderPackBufferFormat::RG8: return video::ECF_R8G8;
	case ShaderPackBufferFormat::RGB8: return video::ECF_R8G8B8;
	// There is no normalized RGBA16 render-target format; use the float
	// variant and let the driver check decide.
	case ShaderPackBufferFormat::RGBA16: return video::ECF_A16B16G16R16F;
	case ShaderPackBufferFormat::RGBA32F: return video::ECF_A32B32G32R32F;
	case ShaderPackBufferFormat::R32F: return video::ECF_R32F;
	}
	return video::ECF_A8R8G8B8;
}

bool buffer_format_is_float(ShaderPackBufferFormat format)
{
	switch (format) {
	case ShaderPackBufferFormat::RGBA16F:
	case ShaderPackBufferFormat::R16F:
	case ShaderPackBufferFormat::RGBA16:
	case ShaderPackBufferFormat::RGBA32F:
	case ShaderPackBufferFormat::R32F:
		return true;
	default:
		return false;
	}
}

const char *uniform_type_name(ShaderPackUniform::Type type)
{
	switch (type) {
	case ShaderPackUniform::Type::FLOAT: return "float";
	case ShaderPackUniform::Type::INT: return "int";
	case ShaderPackUniform::Type::BOOL: return "bool";
	case ShaderPackUniform::Type::VEC2: return "vec2";
	case ShaderPackUniform::Type::VEC3: return "vec3";
	case ShaderPackUniform::Type::VEC4: return "vec4";
	}
	return "unknown";
}

/// Set a uniform using the type the pack configured or the GLSL declared.
/// @return false if the material renderer rejected the value.
bool set_uniform_value(const ShaderPackUniform &uniform,
		video::IMaterialRendererServices *services)
{
	switch (uniform.type) {
	case ShaderPackUniform::Type::FLOAT:
		return services->setPixelShaderConstant(uniform.id, uniform.values, 1);
	case ShaderPackUniform::Type::VEC2:
		return services->setPixelShaderConstant(uniform.id, uniform.values, 2);
	case ShaderPackUniform::Type::VEC3:
		return services->setPixelShaderConstant(uniform.id, uniform.values, 3);
	case ShaderPackUniform::Type::VEC4:
		return services->setPixelShaderConstant(uniform.id, uniform.values, 4);
	case ShaderPackUniform::Type::INT:
	case ShaderPackUniform::Type::BOOL:
		return services->setPixelShaderConstant(uniform.id, &uniform.integer, 1);
	}
	return false;
}

bool is_identifier_char(char c)
{
	return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool is_valid_identifier(const std::string &value)
{
	if (value.empty() || std::isdigit(static_cast<unsigned char>(value[0])))
		return false;
	for (char c : value) {
		if (!is_identifier_char(c))
			return false;
	}
	return true;
}

bool uniform_type_from_token(const std::string &token,
		ShaderPackUniform::Type &type)
{
	if (token == "float")
		type = ShaderPackUniform::Type::FLOAT;
	else if (token == "int")
		type = ShaderPackUniform::Type::INT;
	else if (token == "bool")
		type = ShaderPackUniform::Type::BOOL;
	else if (token == "vec2")
		type = ShaderPackUniform::Type::VEC2;
	else if (token == "vec3")
		type = ShaderPackUniform::Type::VEC3;
	else if (token == "vec4")
		type = ShaderPackUniform::Type::VEC4;
	else
		return false;
	return true;
}

/// Remove GLSL line and block comments so declarations inside them are ignored.
std::string strip_glsl_comments(std::string_view source)
{
	std::string result;
	result.reserve(source.size());
	for (size_t i = 0; i < source.size();) {
		if (source[i] == '/' && i + 1 < source.size() && source[i + 1] == '/') {
			i += 2;
			while (i < source.size() && source[i] != '\n')
				++i;
		} else if (source[i] == '/' && i + 1 < source.size() &&
				source[i + 1] == '*') {
			i += 2;
			while (i + 1 < source.size() &&
					!(source[i] == '*' && source[i + 1] == '/')) {
				if (source[i] == '\n')
					result += '\n';
				++i;
			}
			if (i + 1 < source.size())
				i += 2;
		} else {
			result += source[i++];
		}
	}
	return result;
}

/**
 * Record the declared type of every `uniform u_<name>` in @p source.
 *
 * Only uniforms starting with `u_` are considered; those are the names the
 * pack configuration exposes. Precision and layout qualifiers are ignored.
 */
void collect_uniform_declarations(const std::string &source,
		DeclaredUniformTypes &out)
{
	const std::string code = strip_glsl_comments(source);
	size_t pos = 0;
	while ((pos = code.find("uniform", pos)) != std::string::npos) {
		const size_t name_start = pos + 7;
		const bool left_boundary = pos == 0 || !is_identifier_char(code[pos - 1]);
		const bool right_boundary = name_start >= code.size() ||
				!is_identifier_char(code[name_start]);
		if (!left_boundary || !right_boundary) {
			pos = name_start;
			continue;
		}

		const size_t end = code.find(';', name_start);
		if (end == std::string::npos)
			break;

		std::vector<std::string> tokens;
		std::string current;
		for (size_t i = name_start; i < end; ++i) {
			const char c = code[i];
			if (std::isspace(static_cast<unsigned char>(c)) || c == ',' ||
					c == '=' || c == '(' || c == ')' || c == '[' ||
					c == ']') {
				if (!current.empty()) {
					tokens.push_back(std::move(current));
					current.clear();
				}
			} else {
				current += c;
			}
		}
		if (!current.empty())
			tokens.push_back(std::move(current));

		bool found_type = false;
		ShaderPackUniform::Type type = ShaderPackUniform::Type::FLOAT;
		for (const std::string &token : tokens) {
			if (!found_type) {
				if (uniform_type_from_token(token, type))
					found_type = true;
				continue;
			}
			if (str_starts_with(token, "u_") && is_valid_identifier(token))
				out[token] = type;
		}

		pos = end + 1;
	}
}

/// Coerce a configured value to the type declared in the GLSL source.
void coerce_uniform(ShaderPackUniform &uniform, const std::string &text,
		ShaderPackUniform::Type declared)
{
	std::string value = trim_str(text);
	if (value.size() >= 2 && value.front() == '(' && value.back() == ')')
		value = trim_str(std::string_view(value).substr(1, value.size() - 2));

	const std::vector<std::string> parts = split_components(value);

	// The literal may be a bool even when the shader wants a number.
	auto parse_scalar = [](const std::string &part, float &out) {
		const std::string trimmed = trim_str(part);
		const std::string lower = lowercase(trimmed);
		if (lower == "true") {
			out = 1.0f;
			return true;
		}
		if (lower == "false") {
			out = 0.0f;
			return true;
		}
		return parse_float(trimmed, out);
	};

	uniform.type = declared;
	uniform.integer = 0;
	for (float &component : uniform.values)
		component = 0.0f;

	switch (declared) {
	case ShaderPackUniform::Type::FLOAT: {
		float parsed;
		if (!parts.empty() && parse_scalar(parts[0], parsed))
			uniform.values[0] = parsed;
		break;
	}
	case ShaderPackUniform::Type::INT:
	case ShaderPackUniform::Type::BOOL: {
		const std::string scalar = parts.empty() ? value : parts[0];
		s32 parsed;
		if (!parse_integer(scalar, parsed)) {
			float as_float;
			if (parse_scalar(scalar, as_float))
				parsed = static_cast<s32>(as_float);
			else
				parsed = 0;
		}
		uniform.integer = parsed;
		break;
	}
	case ShaderPackUniform::Type::VEC2:
	case ShaderPackUniform::Type::VEC3:
	case ShaderPackUniform::Type::VEC4: {
		size_t count = 4;
		if (declared == ShaderPackUniform::Type::VEC2)
			count = 2;
		else if (declared == ShaderPackUniform::Type::VEC3)
			count = 3;
		for (size_t i = 0; i < parts.size() && i < count; ++i) {
			float parsed;
			if (parse_scalar(parts[i], parsed))
				uniform.values[i] = parsed;
		}
		break;
	}
	}
}

/**
 * Apply the types configured through `param.*` or declared in the GLSL sources
 * to configured uniforms. Explicit metadata wins over the GLSL declaration,
 * which in turn wins over the literal inference done by parse_uniform().
 */
void apply_uniform_types(const DeclaredUniformTypes &declared,
		const ShaderPackParamMetadataMap &metadata,
		const std::string &scope_prefix,
		std::vector<ShaderPackUniform> &uniforms,
		const std::vector<std::string> &raw_values)
{
	for (size_t i = 0; i < uniforms.size() && i < raw_values.size(); ++i) {
		const std::string &uniform_name = uniforms[i].name;
		const std::string metadata_key = scope_prefix +
				(uniform_name.size() > 2 && uniform_name[0] == 'u' &&
				uniform_name[1] == '_' ? uniform_name.substr(2) : uniform_name);
		auto meta = metadata.find(metadata_key);
		if (meta != metadata.end() && meta->second.has_type) {
			coerce_uniform(uniforms[i], raw_values[i], meta->second.type);
			continue;
		}
		auto it = declared.find(uniform_name);
		if (it != declared.end())
			coerce_uniform(uniforms[i], raw_values[i], it->second);
	}
}

/// Read a file and strip a UTF-8 BOM. Empty files are accepted; callers that
/// need content check the result themselves.
bool read_file_allow_empty(const std::string &path, std::string &out)
{
	out.clear();
	if (!fs::ReadFile(path, out, true))
		return false;

	// Strip a UTF-8 BOM. Editors like Notepad may add one, but it is invalid
	// at the start of GLSL source and would confuse the shader compiler.
	if (out.size() >= 3 &&
			static_cast<unsigned char>(out[0]) == 0xEF &&
			static_cast<unsigned char>(out[1]) == 0xBB &&
			static_cast<unsigned char>(out[2]) == 0xBF)
		out.erase(0, 3);
	return true;
}

bool read_file(const std::string &path, std::string &out)
{
	return read_file_allow_empty(path, out) && !out.empty();
}

/// Strip `//` and `/* ... */` comments from one line. @p in_block_comment is
/// carried across lines so an `#include` inside a block comment is ignored.
std::string strip_line_comments(std::string_view line, bool &in_block_comment)
{
	std::string result;
	result.reserve(line.size());
	for (size_t i = 0; i < line.size();) {
		if (in_block_comment) {
			if (line[i] == '*' && i + 1 < line.size() && line[i + 1] == '/') {
				in_block_comment = false;
				i += 2;
			} else {
				++i;
			}
		} else if (line[i] == '/' && i + 1 < line.size() &&
				line[i + 1] == '/') {
			break;
		} else if (line[i] == '/' && i + 1 < line.size() &&
				line[i + 1] == '*') {
			in_block_comment = true;
			i += 2;
		} else {
			result += line[i++];
		}
	}
	return result;
}

struct IncludeContext
{
	static constexpr size_t MAX_DEPTH = 16;
	static constexpr size_t MAX_FILES = 64;
	static constexpr size_t MAX_BYTES = 1024 * 1024;

	std::string pack_dir;
	// Canonical paths of the files currently being expanded, used for cycle
	// detection.
	std::vector<std::string> stack;
	// Total number of source files in this include tree (including the root)
	// and their combined size.
	size_t files = 0;
	size_t bytes = 0;
};

bool expand_includes_recursive(IncludeContext &ctx, const std::string &source,
		const std::string &source_name, size_t depth, std::string &out,
		std::string &error);

/**
 * Expand one `#include "path"` directive.
 *
 * The output keeps logical line numbers valid with numeric `#line` directives
 * and a comment naming the included file. A quoted filename in `#line` is not
 * standard GLSL (and is unsupported by GLSL ES), so it is deliberately not
 * emitted.
 */
bool expand_include(IncludeContext &ctx, const std::string &relative,
		const std::string &location, size_t line_no, size_t parent_depth,
		std::string &out, std::string &error)
{
	std::string absolute;
	std::string resolve_error;
	if (!resolve_pack_path(ctx.pack_dir, relative, absolute, resolve_error)) {
		error = location + ": #include \"" + relative + "\": " +
				resolve_error;
		return false;
	}
	const std::string cycle_key = make_cycle_key(absolute);

	for (const std::string &active : ctx.stack) {
		if (active == cycle_key) {
			error = location + ": circular #include of \"" + relative + "\"";
			return false;
		}
	}

	if (ctx.files >= IncludeContext::MAX_FILES) {
		error = location + ": too many source files in the include tree "
				"(maximum " + std::to_string(IncludeContext::MAX_FILES) + ")";
		return false;
	}

	// Check the size before reading so a huge included file cannot exhaust
	// memory before the total limit is enforced.
	try {
		std::error_code ec;
		const uintmax_t file_size = std::filesystem::file_size(
				std::filesystem::u8path(absolute), ec);
		const size_t remaining = ctx.bytes >= IncludeContext::MAX_BYTES ?
				0 : IncludeContext::MAX_BYTES - ctx.bytes;
		if (!ec && file_size > remaining) {
			error = location + ": expanded source exceeds " +
					std::to_string(IncludeContext::MAX_BYTES / 1024) +
					" KiB";
			return false;
		}
	} catch (const std::exception &) {
		// Fall back to the post-read check below.
	}

	std::string included_source;
	if (!read_file_allow_empty(absolute, included_source)) {
		error = location + ": cannot read included file \"" + relative + "\"";
		return false;
	}

	++ctx.files;
	ctx.bytes += included_source.size();
	if (ctx.bytes > IncludeContext::MAX_BYTES) {
		error = location + ": expanded source exceeds " +
				std::to_string(IncludeContext::MAX_BYTES / 1024) + " KiB";
		return false;
	}

	out += "// shaderpack include: ";
	out += relative;
	out += "\n#line 1\n";

	ctx.stack.push_back(cycle_key);
	if (!expand_includes_recursive(ctx, included_source, relative,
			parent_depth + 1, out, error)) {
		ctx.stack.pop_back();
		return false;
	}
	ctx.stack.pop_back();

	// Continue at the line after the directive in the parent file.
	out += "#line ";
	out += std::to_string(line_no + 1);
	out += "\n";
	return true;
}

/**
 * Expand all `#include "..."` directives in @p source.
 *
 * Includes are resolved relative to the pack directory, never relative to the
 * including file. Depth, file count, total size and cycles are bounded.
 */
bool expand_includes_recursive(IncludeContext &ctx, const std::string &source,
		const std::string &source_name, size_t depth, std::string &out,
		std::string &error)
{
	if (depth > IncludeContext::MAX_DEPTH) {
		error = source_name + ": include nesting is too deep (maximum " +
				std::to_string(IncludeContext::MAX_DEPTH) + ")";
		return false;
	}

	bool in_block_comment = false;
	size_t pos = 0;
	size_t line_no = 1;
	while (pos < source.size()) {
		const size_t end = source.find('\n', pos);
		std::string_view raw = std::string_view(source).substr(pos,
				end == std::string::npos ? std::string::npos : end - pos);
		if (!raw.empty() && raw.back() == '\r')
			raw.remove_suffix(1);

		const bool was_in_block_comment = in_block_comment;
		const std::string code = strip_line_comments(raw, in_block_comment);
		const std::string trimmed = trim_str(code);

		bool is_include = false;
		if (str_starts_with(trimmed, "#include")) {
			const size_t after = std::string("#include").size();
			is_include = trimmed.size() == after ||
					std::isspace(static_cast<unsigned char>(trimmed[after]));
		}

		if (!is_include) {
			out.append(raw);
			out.push_back('\n');
		} else {
			const std::string location = source_name + ":" +
					std::to_string(line_no);
			// A block comment that starts or ends on the include line would
			// be partially dropped together with the directive, corrupting
			// the remaining source. Reject this rare case explicitly.
			if (was_in_block_comment || in_block_comment) {
				error = location + ": #include inside a multi-line block "
						"comment is not supported";
				return false;
			}
			const std::string argument = trim_str(trimmed.substr(8));
			if (argument.empty()) {
				error = location + ": missing include path";
				return false;
			}
			if (argument.front() != '"') {
				error = location + ": only #include \"path\" is supported";
				return false;
			}
			const size_t quote = argument.find('"', 1);
			if (quote == std::string::npos) {
				error = location + ": unterminated include path";
				return false;
			}
			const std::string relative = argument.substr(1, quote - 1);
			const std::string trailing = trim_str(argument.substr(quote + 1));
			if (!trailing.empty()) {
				error = location + ": unexpected text after include path";
				return false;
			}
			if (!expand_include(ctx, relative, location, line_no, depth, out,
					error))
				return false;
		}

		if (end == std::string::npos)
			break;
		pos = end + 1;
		++line_no;
	}
	return true;
}

} // namespace

void setMaterialUniforms(
		std::map<std::string, std::vector<ShaderPackUniform>> shaders)
{
	MaterialUniformStore &store = materialUniformStore();
	store.shaders = std::move(shaders);
}

void clearMaterialUniforms()
{
	MaterialUniformStore &store = materialUniformStore();
	store.shaders.clear();
}

IShaderUniformSetter *MaterialUniformFactory::create(const std::string &name)
{
	const MaterialUniformStore &store = materialUniformStore();
	// Copy the parsed uniforms so a setter remains valid even if the global
	// store is cleared before its shader is rebuilt or destroyed.
	auto it = store.shaders.find(name);
	if (it != store.shaders.end() && !it->second.empty())
		return new MaterialUniformSetter(it->second);
	return nullptr;
}

std::unique_ptr<ShaderPack> ShaderPack::load(Client *client,
		bool defer_rebuild)
{
	g_last_report = ShaderPackReport();
	// A previous pack may have exposed an image or buffer to the material
	// shaders; drop that binding before the new pack sets its own.
	clearMaterialTextures();
	if (!client)
		return nullptr;
	std::unique_ptr<ShaderPack> pack(new ShaderPack());
	pack->m_defer_rebuild = defer_rebuild;
	const bool loaded = pack->loadFromSetting(client);
	// Keep the report of rejected packs as well; the main-menu validation UI
	// and the future CLI need the error list.
	g_last_report = pack->m_report;
	if (!loaded)
		return nullptr;
	return pack;
}

void preload(Client *client)
{
	// The content load rebuilds all shaders immediately after this, so defer
	// the rebuild to avoid rebuilding twice while material users appear.
	g_preloaded_pack = ShaderPack::load(client, true);
}

ShaderPack *getPreloaded()
{
	return g_preloaded_pack.get();
}

namespace {

/**
 * Whether the `shader_pack_gbuffer` setting allows the scene G-buffer.
 *
 * `auto` and `on` both require the active pack to request the G-buffer, so a
 * pack that only uses scene/depth is never forced onto the MRT path. Only
 * `off` disables the G-buffer globally.
 */
bool gbufferAllowedBySetting()
{
	return lowercase(trim_str(g_settings->get("shader_pack_gbuffer"))) != "off";
}

} // namespace

bool wantsGbuffer()
{
	return g_preloaded_pack && g_preloaded_pack->wantsGbuffer() &&
			gbufferAllowedBySetting();
}

const ShaderPackReport &getLastReport()
{
	return g_last_report;
}

bool disablePreloaded(Client *client)
{
	if (!g_preloaded_pack)
		return false;

	IWritableShaderSource *source = client ? client->getShaderSource() : nullptr;
	g_preloaded_pack->disableMaterialEffects(source);
	// The pack is unusable now: drop it so addPostProcessing() and
	// addShaderPackOnly() do not append its passes to the next pipeline.
	g_preloaded_pack.reset();
	clearMaterialTextures();
	return true;
}

namespace
{

struct ProgramCategory
{
	const char *category;
	const char *shader_name;
};

// Every category name accepted under `program.<category>.*`, mapped to the
// built-in shader it controls. Several categories alias the same shader so a
// pack can use the semantically closest name without changing behaviour.
const ProgramCategory k_program_categories[] = {
	{"terrain", "nodes_shader"},
	{"water", "nodes_shader"},
	{"nodes", "nodes_shader"},
	{"entities", "object_shader"},
	{"wield", "object_shader"},
	{"objects", "object_shader"},
	{"clouds", "cloud_shader"},
	{"stars", "stars_shader"},
	{"sky", "stars_shader"},
	{"selection", "selection_shader"},
	{"minimap", "minimap_shader"},
	{"inventory", "inventory_shader"},
};

const char *shader_name_for_program_category(const std::string &category)
{
	for (const ProgramCategory &entry : k_program_categories) {
		if (category == entry.category)
			return entry.shader_name;
	}
	return nullptr;
}

struct ProgramShaderTarget
{
	const char *shader_name;
	const char *hook_marker;
};

// One entry per unique built-in shader that a pack can replace or hook.
const ProgramShaderTarget k_program_shader_targets[] = {
	{"nodes_shader", "// SHADERPACK_NODES_HOOK"},
	{"object_shader", "// SHADERPACK_OBJECTS_HOOK"},
	{"cloud_shader", "// SHADERPACK_CLOUDS_HOOK"},
	{"stars_shader", "// SHADERPACK_STARS_HOOK"},
	{"selection_shader", "// SHADERPACK_SELECTION_HOOK"},
	{"minimap_shader", "// SHADERPACK_MINIMAP_HOOK"},
	{"inventory_shader", "// SHADERPACK_INVENTORY_HOOK"},
};

} // namespace

ShaderPack::ShaderPack()
{
	for (const ProgramShaderTarget &target : k_program_shader_targets) {
		MaterialHook hook;
		hook.shader_name = target.shader_name;
		hook.marker = target.hook_marker;
		m_material_hooks.push_back(std::move(hook));
		MaterialOverride mat_override;
		mat_override.shader_name = target.shader_name;
		m_material_overrides.push_back(std::move(mat_override));
	}
}

bool ShaderPack::hasActiveMaterialEffects() const
{
	for (const MaterialHook &hook : m_material_hooks) {
		if (hook.active)
			return true;
	}
	for (const MaterialOverride &mat_override : m_material_overrides) {
		if (mat_override.active)
			return true;
	}
	return false;
}

bool ShaderPack::restoreMaterialHooks(IWritableShaderSource *source)
{
	bool restored = false;
	for (MaterialHook &hook : m_material_hooks) {
		if (!hook.active)
			continue;
		if (source) {
			source->insertSourceShader(hook.shader_name,
					"opengl_fragment.glsl", hook.original);
		}
		hook.original.clear();
		hook.active = false;
		restored = true;
	}
	return restored;
}

bool ShaderPack::restoreMaterialOverrides(IWritableShaderSource *source)
{
	bool restored = false;
	for (MaterialOverride &mat_override : m_material_overrides) {
		if (!mat_override.active)
			continue;
		// Restoring both sides is harmless and makes sure a partially applied
		// override can never leak into the next pack load.
		if (source) {
			source->insertSourceShader(mat_override.shader_name,
					"opengl_vertex.glsl", mat_override.original_vertex);
			source->insertSourceShader(mat_override.shader_name,
					"opengl_fragment.glsl", mat_override.original_fragment);
		}
		mat_override.original_vertex.clear();
		mat_override.original_fragment.clear();
		mat_override.has_vertex = false;
		mat_override.has_fragment = false;
		mat_override.active = false;
		restored = true;
	}
	return restored;
}

void ShaderPack::disableMaterialEffects(IWritableShaderSource *source)
{
	restoreMaterialOverrides(source);
	restoreMaterialHooks(source);
	clearMaterialUniforms();
	m_passes.clear();
	m_active = false;
}

namespace
{

bool is_known_param_field(const std::string &field)
{
	return field == "type" || field == "min" || field == "max" ||
			field == "step" || field == "label" ||
			field == "description" || field == "enum";
}

/// Match `prefix<name>.<field>` for one of the known @p fields.
bool match_key_suffix(const std::string &key, const std::string &prefix,
		const char *const *fields, size_t field_count, std::string &name,
		size_t &field_index)
{
	for (size_t i = 0; i < field_count; ++i) {
		const std::string suffix = std::string(".") + fields[i];
		if (key.size() > prefix.size() + suffix.size() &&
				key.compare(key.size() - suffix.size(), suffix.size(),
						suffix) == 0) {
			name = key.substr(prefix.size(),
					key.size() - prefix.size() - suffix.size());
			field_index = i;
			return true;
		}
	}
	return false;
}

} // namespace

void ShaderPack::addWarning(const std::string &message)
{
	if (m_name.empty())
		warningstream << "Shader pack: " << message << std::endl;
	else
		warningstream << "Shader pack \"" << m_name << "\": " << message
				<< std::endl;
	m_report.warnings.push_back(message);
}

void ShaderPack::addError(const std::string &message)
{
	if (m_name.empty())
		warningstream << "Shader pack: " << message << std::endl;
	else
		warningstream << "Shader pack \"" << m_name << "\": " << message
				<< std::endl;
	m_report.errors.push_back(message);
}

void ShaderPack::addUnsupported(const std::string &message)
{
	m_report.unsupported.push_back(message);
	verbosestream << "Shader pack \"" << m_name
			<< "\": not implemented yet: " << message << std::endl;
}

void ShaderPack::warnDeprecatedKeys()
{
	if (m_v1_keys_warned)
		return;
	m_v1_keys_warned = true;
	addWarning("uses deprecated v1 pass keys; prefer format_version = 2 and "
			"pass.<name>.* keys");
}

bool ShaderPack::parseParamField(const std::string &target,
		const std::string &field, const std::string &value)
{
	ShaderPackParamMetadata &meta = m_param_metadata[target];
	const std::string trimmed = trim_str(value);

	if (field == "type") {
		ShaderPackUniform::Type type;
		if (!uniform_type_from_token(lowercase(trimmed), type)) {
			addError("parameter \"" + target + "\": invalid type \"" +
					trimmed + "\" (expected float, int, bool, vec2, vec3 "
					"or vec4)");
			return false;
		}
		if (!meta.has_type) {
			meta.type = type;
			meta.has_type = true;
		}
		return true;
	}

	if (field == "min" || field == "max" || field == "step") {
		float parsed;
		if (!parse_float(trimmed, parsed)) {
			addError("parameter \"" + target + "\": invalid " + field +
					" \"" + trimmed + "\"");
			return false;
		}
		if (field == "step" && parsed <= 0.0f) {
			addError("parameter \"" + target +
					"\": step must be greater than zero");
			return false;
		}
		if (field == "min" && !meta.has_min) {
			meta.min = parsed;
			meta.has_min = true;
		} else if (field == "max" && !meta.has_max) {
			meta.max = parsed;
			meta.has_max = true;
		} else if (field == "step" && !meta.has_step) {
			meta.step = parsed;
			meta.has_step = true;
		}
		return true;
	}

	if (field == "label") {
		if (meta.label.empty())
			meta.label = trimmed;
		return true;
	}
	if (field == "description") {
		if (meta.description.empty())
			meta.description = trimmed;
		return true;
	}
	if (field == "enum") {
		if (meta.enum_values.empty()) {
			std::vector<std::string> values = split_list(trimmed);
			if (values.empty()) {
				addWarning("parameter \"" + target + "\": enum is empty");
				return true;
			}
			meta.enum_values = std::move(values);
		}
		return true;
	}

	addWarning("parameter \"" + target + "\": unknown metadata key \"" +
			field + "\"");
	return true;
}

bool ShaderPack::parseParamMetadata(const Settings &conf)
{
	bool ok = true;
	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, "param."))
			continue;

		const std::string path = key.substr(6);
		const size_t dot = path.rfind('.');
		if (dot == std::string::npos || dot == 0 ||
				dot + 1 >= path.size()) {
			addWarning("unknown parameter metadata key \"" + key + "\"");
			continue;
		}
		const std::string target = path.substr(0, dot);
		const std::string field = path.substr(dot + 1);
		if (!is_known_param_field(field)) {
			addWarning("unknown parameter metadata key \"" + key + "\"");
			continue;
		}

		std::string value;
		conf.getNoEx(key, value);
		if (!parseParamField(target, field, value))
			ok = false;
	}

	for (const auto &entry : m_param_metadata) {
		const ShaderPackParamMetadata &meta = entry.second;
		if (meta.has_min && meta.has_max && meta.min > meta.max) {
			addError("parameter \"" + entry.first +
					"\": min is greater than max");
			ok = false;
		}
	}
	return ok;
}

bool ShaderPack::parseBuffers(const Settings &conf,
		const std::string &pack_dir)
{
	(void)pack_dir;
	static const char *const fields[] = {
		"scale", "format", "filter", "wrap", "clear", "history", "material"
	};
	bool ok = true;

	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, "buffer."))
			continue;

		std::string name;
		size_t field_index = 0;
		if (!match_key_suffix(key, "buffer.", fields,
				sizeof(fields) / sizeof(fields[0]), name, field_index)) {
			addWarning("unknown buffer setting \"" + key + "\"");
			continue;
		}
		if (!is_safe_filename(name)) {
			addError("invalid buffer name \"" + name + "\"");
			ok = false;
			continue;
		}

		std::string value;
		conf.getNoEx(key, value);
		ShaderPackBuffer &buffer = m_buffers[name];
		buffer.name = name;
		const std::string field = fields[field_index];

		if (field == "scale") {
			float parsed;
			if (!parse_float(value, parsed) || parsed <= 0.0f ||
					parsed > 16.0f) {
				addError("buffer \"" + name + "\": invalid scale \"" +
						trim_str(value) + "\" (expected 0 < scale <= 16)");
				ok = false;
			} else {
				buffer.scale = parsed;
			}
		} else if (field == "format") {
			if (!parse_buffer_format(value, buffer.format)) {
				addError("buffer \"" + name + "\": invalid format \"" +
						trim_str(value) + "\" (expected rgba8, rgba16f "
						"or r16f)");
				ok = false;
			}
		} else if (field == "filter") {
			if (!parse_filter(value, buffer.filter)) {
				addError("buffer \"" + name + "\": invalid filter \"" +
						trim_str(value) + "\" (expected nearest or linear)");
				ok = false;
			}
		} else if (field == "wrap") {
			if (!parse_wrap(value, buffer.wrap)) {
				addError("buffer \"" + name + "\": invalid wrap \"" +
						trim_str(value) + "\" (expected clamp or repeat)");
				ok = false;
			}
		} else if (field == "clear") {
			if (!parse_bool(value, buffer.clear)) {
				addError("buffer \"" + name + "\": invalid clear value \"" +
						trim_str(value) + "\" (expected true or false)");
				ok = false;
			}
		} else if (field == "history") {
			if (!parse_bool(value, buffer.history)) {
				addError("buffer \"" + name +
						"\": invalid history value \"" + trim_str(value) +
						"\" (expected true or false)");
				ok = false;
			}
		} else if (field == "material") {
			if (!parse_bool(value, buffer.material)) {
				addError("buffer \"" + name +
						"\": invalid material value \"" + trim_str(value) +
						"\" (expected true or false)");
				ok = false;
			}
		}
	}

	if (m_buffers.size() > MAX_NAMED_BUFFERS) {
		addError("declares " + std::to_string(m_buffers.size()) +
				" buffers, but at most " +
				std::to_string(MAX_NAMED_BUFFERS) + " are supported");
		ok = false;
	}

	for (const auto &entry : m_buffers)
		m_report.buffers.push_back(entry.first);
	return ok;
}

bool ShaderPack::parseTextures(const Settings &conf,
		const std::string &pack_dir)
{
	static const char *const fields[] = { "file", "filter", "wrap", "material" };
	bool ok = true;

	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, "texture."))
			continue;

		std::string name;
		size_t field_index = 0;
		if (!match_key_suffix(key, "texture.", fields,
				sizeof(fields) / sizeof(fields[0]), name, field_index)) {
			addWarning("unknown texture setting \"" + key + "\"");
			continue;
		}
		if (!is_safe_filename(name)) {
			addError("invalid texture name \"" + name + "\"");
			ok = false;
			continue;
		}

		std::string value;
		conf.getNoEx(key, value);
		ShaderPackTexture &texture = m_textures[name];
		texture.name = name;
		const std::string field = fields[field_index];

		if (field == "file") {
			const std::string file = trim_str(value);
			if (!is_safe_relative_path(file)) {
				addError("texture \"" + name + "\": invalid file path \"" +
						file + "\"");
				ok = false;
			} else {
				texture.file = file;
				const std::string path = pack_dir + DIR_DELIM + file;
				if (!fs::PathExists(path)) {
					addWarning("texture \"" + name +
							"\": file \"" + file + "\" not found");
				} else if (fs::IsDir(path)) {
					addError("texture \"" + name + "\": file \"" + file +
							"\" is a directory");
					ok = false;
				} else {
					std::string absolute;
					std::string error;
					if (!resolve_pack_path(pack_dir, file, absolute,
							error)) {
						addError("texture \"" + name + "\": " + error);
						ok = false;
					}
				}
			}
		} else if (field == "filter") {
			if (!parse_filter(value, texture.filter)) {
				addError("texture \"" + name + "\": invalid filter \"" +
						trim_str(value) + "\" (expected nearest or linear)");
				ok = false;
			}
		} else if (field == "wrap") {
			if (!parse_wrap(value, texture.wrap)) {
				addError("texture \"" + name + "\": invalid wrap \"" +
						trim_str(value) + "\" (expected clamp or repeat)");
				ok = false;
			}
		} else if (field == "material") {
			if (!parse_bool(value, texture.material)) {
				addError("texture \"" + name +
						"\": invalid material value \"" + trim_str(value) +
						"\" (expected true or false)");
				ok = false;
			}
		}
	}

	for (const auto &entry : m_textures) {
		if (entry.second.file.empty()) {
			addError("texture \"" + entry.first +
					"\" is missing \"file\"");
			ok = false;
		}
		m_report.textures.push_back(entry.first);
	}
	return ok;
}

bool ShaderPack::parsePackUniforms(const Settings &conf)
{
	bool ok = true;

	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, "uniform."))
			continue;

		const std::string path = key.substr(8);
		const size_t dot = path.rfind('.');
		if (dot != std::string::npos && dot > 0 && dot + 1 < path.size()) {
			const std::string field = path.substr(dot + 1);
			if (is_known_param_field(field)) {
				const std::string target = "uniform." +
						path.substr(0, dot);
				std::string value;
				conf.getNoEx(key, value);
				if (!parseParamField(target, field, value))
					ok = false;
				continue;
			}
		}

		const std::string name = path;
		if (!is_valid_identifier("u_" + name)) {
			addError("invalid pack uniform name \"" + name + "\"");
			ok = false;
			continue;
		}

		std::string value;
		conf.getNoEx(key, value);
		std::string override_value;
		if (g_settings->getNoEx("shader_pack_override." + m_name +
				".uniform." + name, override_value))
			value = override_value;

		ShaderPackUniform uniform;
		if (!parse_uniform("u_" + name, value, uniform)) {
			addError("pack uniform \"" + name + "\": invalid value \"" +
					value + "\"");
			ok = false;
			continue;
		}

		auto meta = m_param_metadata.find("uniform." + name);
		if (meta != m_param_metadata.end() && meta->second.has_type)
			coerce_uniform(uniform, value, meta->second.type);

		m_pack_uniforms.push_back(std::move(uniform));
		m_pack_uniform_values.push_back(value);
		m_report.uniforms.push_back(name);
	}
	return ok;
}

bool ShaderPack::readShaderSource(const std::string &pack_dir,
		const std::string &filename, const std::string &source_name,
		std::string &out, std::string &error)
{
	const std::string path = pack_dir + DIR_DELIM + filename;
	if (!fs::PathExists(path)) {
		error = "\"" + path + "\": file not found";
		return false;
	}

	// Resolve and validate the path before reading it, so a symlink escaping
	// the pack directory is rejected without reading the target.
	std::string root;
	std::string resolve_error;
	if (!resolve_pack_path(pack_dir, filename, root, resolve_error)) {
		error = "cannot use \"" + path + "\": " + resolve_error;
		return false;
	}

	// Reject oversized source files before reading them.
	try {
		std::error_code ec;
		const uintmax_t file_size = std::filesystem::file_size(
				std::filesystem::u8path(root), ec);
		if (!ec && file_size > IncludeContext::MAX_BYTES) {
			error = "\"" + path + "\": source exceeds " +
					std::to_string(IncludeContext::MAX_BYTES / 1024) +
					" KiB";
			return false;
		}
	} catch (const std::exception &) {
		// Fall back to the post-read check below.
	}

	std::string source;
	if (!read_file(root, source)) {
		error = "cannot read \"" + path + "\"";
		return false;
	}

	IncludeContext ctx;
	ctx.pack_dir = pack_dir;
	ctx.stack.push_back(make_cycle_key(root));
	ctx.files = 1;
	ctx.bytes = source.size();
	if (ctx.bytes > IncludeContext::MAX_BYTES) {
		error = "\"" + path + "\": source exceeds " +
				std::to_string(IncludeContext::MAX_BYTES / 1024) + " KiB";
		return false;
	}
	out.clear();
	return expand_includes_recursive(ctx, source, source_name, 0, out,
			error);
}

bool ShaderPack::loadFromSetting(Client *client)
{
	std::string pack_name;
	if (!g_settings->getNoEx("shader_pack", pack_name))
		return false;
	pack_name = trim_str(pack_name);
	if (pack_name.empty())
		return false; // disabled, do not log anything

	m_name = pack_name;
	m_report.name = pack_name;

	if (pack_name == "." || pack_name == ".." ||
			pack_name.find('/') != std::string::npos ||
			pack_name.find('\\') != std::string::npos ||
			pack_name.find(':') != std::string::npos) {
		addError("invalid name \"" + pack_name + "\"");
		return false;
	}

	const std::string user_conf = porting::path_user + DIR_DELIM + "shaderpacks"
			+ DIR_DELIM + pack_name + DIR_DELIM + "pack.conf";
	const std::string share_conf = porting::path_share + DIR_DELIM + "client"
			+ DIR_DELIM + "shaderpacks" + DIR_DELIM + pack_name + DIR_DELIM
			+ "pack.conf";

	std::string pack_dir;
	if (fs::PathExists(user_conf))
		pack_dir = porting::path_user + DIR_DELIM + "shaderpacks" + DIR_DELIM
				+ pack_name;
	else if (fs::PathExists(share_conf))
		pack_dir = porting::path_share + DIR_DELIM + "client" + DIR_DELIM
				+ "shaderpacks" + DIR_DELIM + pack_name;
	else {
		addError("pack.conf not found in " + user_conf + " or " + share_conf);
		return false;
	}
	m_pack_dir = pack_dir;

	Settings conf;
	if (!conf.readConfigFile((pack_dir + DIR_DELIM + "pack.conf").c_str())) {
		addError("failed to read pack.conf");
		return false;
	}

	// `format_version` is optional and defaults to v1. v2 keys are still
	// accepted without it (with a warning) so a forgotten version does not
	// silently disable all new declarations.
	int declared_version = 1;
	std::string version_value;
	if (conf.getNoEx("format_version", version_value)) {
		s32 parsed = 0;
		if (!parse_integer(version_value, parsed) || parsed < 1 ||
				parsed > 2) {
			addError("unsupported format_version \"" +
					trim_str(version_value) + "\" (expected 1 or 2)");
			return false;
		}
		declared_version = parsed;
	}

	bool has_v2_keys = false;
	for (const std::string &key : conf.getNames()) {
		if (str_starts_with(key, "pass.") ||
				str_starts_with(key, "buffer.") ||
				str_starts_with(key, "texture.") ||
				str_starts_with(key, "param.") ||
				str_starts_with(key, "program.") ||
				str_starts_with(key, "uniform.")) {
			has_v2_keys = true;
			break;
		}
	}
	if (has_v2_keys && declared_version < 2) {
		addWarning("uses v2 keys without format_version = 2; treating the "
				"pack as v2");
		declared_version = 2;
	}
	m_format_version = declared_version;
	m_report.format_version = declared_version;

	// Parse metadata and v2 declarations before any value that may use them.
	if (!parseParamMetadata(conf))
		return false;
	if (!parseBuffers(conf, pack_dir))
		return false;
	if (!parseTextures(conf, pack_dir))
		return false;
	if (!parsePackUniforms(conf))
		return false;

	// Resolve `buffer.<name>.material` / `texture.<name>.material`. The
	// material shaders have two usable texture units (2 and 3); unit 3 holds
	// the shadow map when dynamic shadows are enabled, so in that case only one
	// target can be exposed. Buffers are listed first so a pack that exposes
	// both a generated buffer and an image keeps the buffer on unit 2.
	{
		std::vector<MaterialTarget> buffer_targets;
		std::vector<MaterialTarget> texture_targets;
		for (const auto &entry : m_buffers) {
			if (entry.second.material)
				buffer_targets.push_back({entry.first, true,
						MATERIAL_TEXTURE_UNIT});
		}
		for (const auto &entry : m_textures) {
			if (entry.second.material)
				texture_targets.push_back({entry.first, false,
						MATERIAL_TEXTURE_UNIT});
		}

		const bool shadows_enabled =
				g_settings->getBool("enable_dynamic_shadows");
		const size_t allowed = shadows_enabled ? 1 : MAX_MATERIAL_TEXTURES;
		std::vector<MaterialTarget> targets = std::move(buffer_targets);
		for (MaterialTarget &target : texture_targets)
			targets.push_back(std::move(target));
		if (targets.size() > allowed) {
			addWarning("a pack may expose at most " +
					std::to_string(allowed) + " material texture(s)" +
					(shadows_enabled ? " while dynamic shadows are enabled "
							"(unit 3 holds the shadow map)" : "") +
					"; ignoring " + std::to_string(targets.size() - allowed) +
					" of " + std::to_string(targets.size()));
			targets.resize(allowed);
		}
		for (size_t i = 0; i < targets.size(); ++i) {
			targets[i].unit = (u8)(MATERIAL_TEXTURE_UNIT + i);
			m_material_targets.push_back(std::move(targets[i]));
		}
		if (m_material_targets.size() > 1 && shadows_enabled)
			addWarning("unit 3 is used by the shadow map; disable "
					"enable_dynamic_shadows to expose a second material texture");
	}

	// `passes` lists the pass names in rendering order. A v2 pack may omit it
	// and declare `pass.<name>.vertex/fragment` directly; alphabetical order
	// is used in that case because the config has no order information.
	std::vector<std::string> pass_names;
	std::string passes_value;
	if (conf.getNoEx("passes", passes_value))
		pass_names = split_list(passes_value);
	if (pass_names.empty()) {
		for (const std::string &key : conf.getNames()) {
			if (!str_starts_with(key, "pass."))
				continue;
			for (const char *field : { "vertex", "fragment" }) {
				const std::string suffix = std::string(".") + field;
				if (key.size() <= 5 + suffix.size() ||
						key.compare(key.size() - suffix.size(),
								suffix.size(), suffix) != 0)
					continue;
				std::string name = key.substr(5,
						key.size() - 5 - suffix.size());
				if (!name.empty() && std::find(pass_names.begin(),
						pass_names.end(), name) == pass_names.end())
					pass_names.push_back(std::move(name));
			}
		}
		std::sort(pass_names.begin(), pass_names.end());
	}

	// A configured program vertex/fragment/hook file for one built-in shader.
	// The legacy `nodes.*` / `objects.*` keys and the v2 `program.<category>.*`
	// keys both feed this table; several categories may map to one shader.
	struct ProgramBinding
	{
		std::string shader_name;
		std::string vertex_key, fragment_key, hook_key;
		std::string vertex_file, fragment_file, hook_file;
	};
	std::vector<ProgramBinding> program_bindings;

	auto program_binding = [&](const std::string &shader_name) -> ProgramBinding & {
		for (ProgramBinding &binding : program_bindings) {
			if (binding.shader_name == shader_name)
				return binding;
		}
		program_bindings.push_back({});
		program_bindings.back().shader_name = shader_name;
		return program_bindings.back();
	};

	auto configure_program = [&](const std::string &category,
			const std::string &field, const std::string &value,
			const std::string &key) {
		const char *shader_name = shader_name_for_program_category(category);
		if (!shader_name) {
			addError("unknown program category \"" + category + "\" in \"" +
					key + "\"");
			return;
		}
		ProgramBinding &binding = program_binding(shader_name);
		std::string *key_slot = nullptr;
		std::string *file_slot = nullptr;
		if (field == "vertex") {
			key_slot = &binding.vertex_key;
			file_slot = &binding.vertex_file;
		} else if (field == "fragment") {
			key_slot = &binding.fragment_key;
			file_slot = &binding.fragment_file;
		} else if (field == "hook") {
			key_slot = &binding.hook_key;
			file_slot = &binding.hook_file;
		} else {
			addError("unknown program setting \"" + key + "\" (expected "
					"vertex, fragment or hook)");
			return;
		}
		if (!key_slot->empty()) {
			addWarning("\"" + key + "\" ignored: \"" + *key_slot +
					"\" already configures the " + shader_name + " shader");
			return;
		}
		*key_slot = key;
		*file_slot = trim_str(value);
	};

	auto configure_legacy_program = [&](const std::string &category,
			const std::string &field, const std::string &suffix) {
		std::string value;
		const std::string key = category + "." + suffix;
		if (conf.getNoEx(key, value))
			configure_program(category, field, value, key);
	};
	configure_legacy_program("nodes", "hook", "fragment_hook");
	configure_legacy_program("nodes", "vertex", "vertex");
	configure_legacy_program("nodes", "fragment", "fragment");
	configure_legacy_program("objects", "hook", "fragment_hook");
	configure_legacy_program("objects", "vertex", "vertex");
	configure_legacy_program("objects", "fragment", "fragment");

	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, "program."))
			continue;
		const size_t dot = key.find('.', 8);
		if (dot == std::string::npos || dot == 8 || dot + 1 >= key.size()) {
			addError("invalid program key \"" + key + "\"");
			continue;
		}
		const std::string category = key.substr(8, dot - 8);
		const std::string field = key.substr(dot + 1);
		std::string value;
		conf.getNoEx(key, value);
		configure_program(category, field, value, key);
	}

	std::vector<ShaderPackUniform> nodes_uniforms;
	std::vector<ShaderPackUniform> objects_uniforms;
	// Raw configured values, aligned with the uniforms above. Needed later to
	// re-parse the value once the GLSL declared type is known.
	std::vector<std::string> nodes_uniform_values;
	std::vector<std::string> objects_uniform_values;

	// Parse material uniforms before any shader source is touched, so that an
	// invalid value rejects the pack without applying partial changes.
	auto load_material_uniforms = [&](const std::string &prefix,
			const std::string &scope,
			std::vector<ShaderPackUniform> &uniforms,
			std::vector<std::string> &raw_values) {
		for (const std::string &key : conf.getNames()) {
			if (!str_starts_with(key, prefix))
				continue;

			const std::string uniform_name = key.substr(prefix.size());
			if (uniform_name.empty()) {
				addError("has an unnamed " + scope + " uniform \"" + key +
						"\"");
				return false;
			}
			if (!is_valid_identifier("u_" + uniform_name)) {
				addError(scope + " uniform \"" + uniform_name +
						"\": invalid name");
				return false;
			}

			std::string uniform_value;
			conf.getNoEx(key, uniform_value);

			// Main-menu parameter overrides are stored in minetest.conf so
			// built-in packs (which may be read-only) can be tuned too.
			std::string override_value;
			if (g_settings->getNoEx("shader_pack_override." + pack_name +
					"." + scope + "." + uniform_name, override_value))
				uniform_value = override_value;

			ShaderPackUniform uniform;
			if (!parse_uniform("u_" + uniform_name, uniform_value, uniform)) {
				addError(scope + " uniform \"" + uniform_name +
						"\": invalid value \"" + uniform_value + "\"");
				return false;
			}
			uniforms.push_back(std::move(uniform));
			raw_values.push_back(std::move(uniform_value));
		}
		return true;
	};
	if (!load_material_uniforms("nodes.uniform.", "nodes", nodes_uniforms,
			nodes_uniform_values) ||
			!load_material_uniforms("objects.uniform.", "objects",
					objects_uniforms, objects_uniform_values))
		return false;

	const bool has_material_uniforms = !nodes_uniforms.empty() ||
			!objects_uniforms.empty();

	if (pass_names.empty() && program_bindings.empty() &&
			!has_material_uniforms) {
		addError("needs \"passes\", a program/material hook, a full material "
				"override or material uniforms");
		return false;
	}

	IWritableShaderSource *source = client->getShaderSource();
	if (!source) {
		addError("shader source is not available");
		m_passes.clear();
		return false;
	}

	// Declared uniforms collected from the applied GLSL sources, keyed by the
	// built-in shader they belong to. Used below to coerce the configured
	// values to the type each shader expects.
	std::map<std::string, DeclaredUniformTypes> declared_by_shader;
	DeclaredUniformTypes pass_declared_uniforms;

	auto find_override = [&](const std::string &shader_name) -> MaterialOverride * {
		for (MaterialOverride &mat_override : m_material_overrides) {
			if (mat_override.shader_name == shader_name)
				return &mat_override;
		}
		return nullptr;
	};
	auto find_hook = [&](const std::string &shader_name) -> MaterialHook * {
		for (MaterialHook &hook : m_material_hooks) {
			if (hook.shader_name == shader_name)
				return &hook;
		}
		return nullptr;
	};
	// Material uniforms are available to every built-in material shader, so
	// keep the declared types per shader instead of only for nodes/objects.
	auto merge_declared_uniforms = [&](const std::string &shader_name,
			const DeclaredUniformTypes &declared) {
		DeclaredUniformTypes &target = declared_by_shader[shader_name];
		for (const auto &entry : declared)
			target[entry.first] = entry.second;
	};

	// Apply and validate full program replacements before the hooks. A
	// configured override that cannot be read or compiled is rolled back and
	// only disables itself; other material effects can still work.
	for (const ProgramBinding &binding : program_bindings) {
		if (binding.vertex_key.empty() && binding.fragment_key.empty())
			continue;
		const bool has_vertex = !binding.vertex_key.empty();
		const bool has_fragment = !binding.fragment_key.empty();
		if (has_vertex && !is_safe_filename(binding.vertex_file)) {
			addWarning("invalid \"" + binding.vertex_key + "\" file name \"" +
					binding.vertex_file + "\"; full program override disabled");
			continue;
		}
		if (has_fragment && !is_safe_filename(binding.fragment_file)) {
			addWarning("invalid \"" + binding.fragment_key + "\" file name \"" +
					binding.fragment_file + "\"; full program override disabled");
			continue;
		}
		MaterialOverride *mat_override = find_override(binding.shader_name);
		if (!mat_override) {
			addError("no override slot for program shader \"" +
					binding.shader_name + "\"");
			continue;
		}
		DeclaredUniformTypes declared;
		if (loadMaterialOverride(client, pack_dir, has_vertex,
				binding.vertex_file, has_fragment, binding.fragment_file,
				*mat_override, declared))
			merge_declared_uniforms(binding.shader_name, declared);
	}

	// Apply and validate program hooks before compiling the pack passes. A
	// failed hook is rolled back and only disables that hook; existing or later
	// post-processing passes still work.
	for (const ProgramBinding &binding : program_bindings) {
		if (binding.hook_key.empty())
			continue;
		// A full replacement always wins over a fragment hook for the same
		// shader. Applying both would inject the hook on top of a foreign
		// shader.
		MaterialOverride *mat_override = find_override(binding.shader_name);
		if (mat_override && mat_override->active) {
			addWarning("\"" + binding.hook_key + "\" ignored because a full " +
					binding.shader_name + " override is active");
			continue;
		}
		if (!is_safe_filename(binding.hook_file)) {
			addWarning("invalid \"" + binding.hook_key + "\" file name \"" +
					binding.hook_file + "\"");
			continue;
		}
		MaterialHook *hook = find_hook(binding.shader_name);
		if (!hook) {
			addError("no hook slot for program shader \"" +
					binding.shader_name + "\"");
			continue;
		}
		DeclaredUniformTypes declared;
		if (loadMaterialHook(client, pack_dir, binding.hook_file, *hook,
				declared))
			merge_declared_uniforms(binding.shader_name, declared);
	}

	// Coerce the configured values to the types configured by `param.*` or
	// declared by the applied GLSL sources. Without this an integer literal
	// such as `= 1` would use the int setter for a `uniform float` and
	// silently stay 0, and a vec3/vec4 mismatch would fail silently as well.
	apply_uniform_types(declared_by_shader["nodes_shader"], m_param_metadata,
			"nodes.", nodes_uniforms, nodes_uniform_values);
	apply_uniform_types(declared_by_shader["object_shader"], m_param_metadata,
			"objects.", objects_uniforms, objects_uniform_values);

	// Build the per-shader material uniform sets. Pack-level `uniform.*`
	// constants are exposed to every material shader that declares them in its
	// hook or replacement, so one setting can drive all categories. The legacy
	// `nodes.uniform.*` / `objects.uniform.*` values override pack-level ones
	// with the same name for those two shaders.
	std::map<std::string, std::vector<ShaderPackUniform>> material_shader_uniforms;
	for (const std::string &shader_name : {
			"nodes_shader", "object_shader", "cloud_shader", "stars_shader",
			"selection_shader", "minimap_shader", "inventory_shader"}) {
		auto declared_it = declared_by_shader.find(shader_name);
		const DeclaredUniformTypes *declared =
				declared_it == declared_by_shader.end() ? nullptr :
				&declared_it->second;

		std::vector<ShaderPackUniform> uniforms;
		if (declared) {
			for (size_t i = 0; i < m_pack_uniforms.size(); ++i) {
				if (!declared->count(m_pack_uniforms[i].name))
					continue;
				std::vector<ShaderPackUniform> coerced {m_pack_uniforms[i]};
				std::vector<std::string> raw {i < m_pack_uniform_values.size() ?
						m_pack_uniform_values[i] : std::string()};
				apply_uniform_types(*declared, ShaderPackParamMetadataMap(),
						"", coerced, raw);
				uniforms.push_back(std::move(coerced.front()));
			}
		}

		const std::vector<ShaderPackUniform> *override_uniforms = nullptr;
		if (shader_name == "nodes_shader")
			override_uniforms = &nodes_uniforms;
		else if (shader_name == "object_shader")
			override_uniforms = &objects_uniforms;
		if (override_uniforms) {
			for (const ShaderPackUniform &uniform : *override_uniforms) {
				auto existing = std::find_if(uniforms.begin(), uniforms.end(),
						[&](const ShaderPackUniform &entry) {
							return entry.name == uniform.name;
						});
				if (existing != uniforms.end())
					*existing = uniform;
				else
					uniforms.push_back(uniform);
			}
		}

		if (!uniforms.empty())
			material_shader_uniforms[shader_name] = std::move(uniforms);
	}

	// Install the material uniforms before the final rebuild so the material
	// setters use the coerced types.
	bool material_uniforms_active = false;
	if (!material_shader_uniforms.empty()) {
		setMaterialUniforms(std::move(material_shader_uniforms));
		material_uniforms_active = true;
	}

	// Validate a curated matrix of common material variants now. This catches
	// hooks and overrides that only break for e.g. leaves, water or alpha
	// materials. Runtime-only variants (array textures, skinning, unusual
	// drawtypes) may still fail; the content rebuild in
	// Client::afterContentReceived() is the final safety net.
	const bool variants_disabled = validateMaterialVariants(source);
	if (material_uniforms_active) {
		const MaterialUniformStore &store = materialUniformStore();
		material_uniforms_active = !store.shaders.empty();
	}

	// Rebuild once for all overrides, hooks and uniforms. The validation
	// compiles above may return cached variants, so this is also what
	// validates every cached variant and attaches the material setters to the
	// node and object shaders.
	if (!m_defer_rebuild &&
			(hasActiveMaterialEffects() || material_uniforms_active ||
			variants_disabled)) {
		try {
			source->rebuildShaders();
		} catch (const std::exception &e) {
			addWarning("failed to rebuild shaders for the material overrides, "
					"hooks or uniforms: " + std::string(e.what()) +
					"; using the built-in shaders");
			restoreMaterialOverrides(source);
			restoreMaterialHooks(source);
			if (material_uniforms_active) {
				clearMaterialUniforms();
				material_uniforms_active = false;
			}
			try {
				source->rebuildShaders();
			} catch (const std::exception &e2) {
				addWarning("failed to restore the built-in shaders: " +
						std::string(e2.what()));
			}
		}
	}

	if (pass_names.empty() && !hasActiveMaterialEffects() &&
			!material_uniforms_active) {
		addError("has no usable passes, material override, material hook or "
				"material uniform");
		m_passes.clear();
		return false;
	}

	auto rollback_material_shaders = [&]() {
		const bool restored_overrides = restoreMaterialOverrides(source);
		const bool restored_hooks = restoreMaterialHooks(source);
		const bool had_uniforms = material_uniforms_active;
		if (had_uniforms) {
			clearMaterialUniforms();
			material_uniforms_active = false;
		}
		if (!restored_overrides && !restored_hooks && !had_uniforms)
			return;
		// Delete the materials compiled during validation, otherwise they
		// would keep the injected override, hook or uniforms alive even though
		// the pack was rejected. A deferred preload is followed by the normal
		// content rebuild, which covers this case.
		if (!m_defer_rebuild) {
			try {
				source->rebuildShaders();
			} catch (const std::exception &e) {
				addWarning("failed to disable the material overrides, hooks or "
						"uniforms: " + std::string(e.what()));
			}
		}
	};

	std::vector<std::vector<ShaderPackUniform>> pass_uniforms;
	for (const std::string &pass_name : pass_names) {
		// These names collide with the v2 namespaces and the material
		// configuration keys, so they cannot be used for post-processing
		// passes.
		bool reserved = false;
		for (const char *name : { "nodes", "objects", "passes", "buffer",
				"texture", "uniform", "program" }) {
			if (pass_name == name) {
				reserved = true;
				break;
			}
		}
		if (reserved) {
			addError("pass name \"" + pass_name + "\" is reserved for "
					"material or format settings");
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}
		if (!is_safe_filename(pass_name)) {
			addError("invalid pass name \"" + pass_name + "\"");
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}

		Pass pass;
		std::vector<ShaderPackUniform> uniforms;
		if (!loadPass(pack_dir, pass_name, conf, pass, uniforms,
				pass_declared_uniforms)) {
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}
		m_passes.push_back(std::move(pass));
		m_report.passes.push_back(pass_name);
		pass_uniforms.push_back(std::move(uniforms));
	}

	// Resolve the types of pack-level uniforms from `param.*` or from any pass
	// fragment that declares them. The union is used because the same
	// constant should have the same type in every pass.
	apply_uniform_types(pass_declared_uniforms, m_param_metadata, "uniform.",
			m_pack_uniforms, m_pack_uniform_values);

	// Expose pack-level constants to every pass. A pass-level uniform with the
	// same name is more specific and wins.
	for (std::vector<ShaderPackUniform> &uniforms : pass_uniforms) {
		for (const ShaderPackUniform &pack_uniform : m_pack_uniforms) {
			bool exists = false;
			for (const ShaderPackUniform &uniform : uniforms) {
				if (uniform.name == pack_uniform.name) {
					exists = true;
					break;
				}
			}
			if (!exists)
				uniforms.push_back(pack_uniform);
		}
	}

	for (size_t i = 0; i < m_passes.size(); ++i) {
		Pass &pass = m_passes[i];
		const std::string shader_name = "shaderpack_" + m_name + "_" + pass.name;

		source->insertSourceShader(shader_name, "opengl_vertex.glsl",
				pass.vertex_source);
		source->insertSourceShader(shader_name, "opengl_fragment.glsl",
				pass.fragment_source);

		// Sampler uniforms for `pass.<name>.textures`. Extra textures are
		// bound after the regular inputs, so the first extra texture is unit
		// inputs.size().
		std::vector<ShaderPackSamplerBinding> samplers;
		samplers.reserve(pass.textures.size());
		for (size_t t = 0; t < pass.textures.size(); ++t) {
			ShaderPackSamplerBinding binding;
			binding.u_name = "u_texture_" + pass.textures[t];
			binding.alias_name = "texture_" + pass.textures[t];
			binding.unit = (s32)(pass.inputs.size() + t);
			samplers.push_back(std::move(binding));
		}

		irr_ptr<IShaderUniformSetterRC> setter(
				new ShaderPackUniformSetter(std::move(pass_uniforms[i]),
						std::move(samplers)));

		// A pass with N >= 2 named outputs writes them through MRT. The
		// constant tells the shader header to declare the extra fragment
		// outputs and to define the portable SHADERPACK_OUT* macros.
		ShaderConstants pass_constants;
		if (pass.output_buffers.size() >= 2) {
			pass_constants["SHADERPACK_MRT_OUTPUTS"] =
					(int)pass.output_buffers.size();
		}

		try {
			pass.shader_id = source->getShader(shader_name, pass_constants,
					video::EMT_TRANSPARENT_ALPHA_CHANNEL_REF, setter.get());
		} catch (const std::exception &e) {
			addError("failed to compile pass \"" + pass.name + "\": " +
					std::string(e.what()));
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}
		m_report.compiled_variants.push_back("pass." + pass.name);
	}

	// Order the pack chain by stage, preserving the configured order within a
	// stage. `prepare`/`begin` passes are appended before the 3D scene step,
	// every other stage after the built-in second_stage.
	std::stable_sort(m_passes.begin(), m_passes.end(),
			[](const Pass &a, const Pass &b) {
				return static_cast<int>(a.stage) <
						static_cast<int>(b.stage);
			});

	// A pre-3D pass has no scene, depth, G-buffer or shadow map to read and no
	// screen target to write (the scene would overwrite it), so it must write
	// a named buffer. Reject packs that would otherwise render into nothing.
	for (const Pass &pass : m_passes) {
		if (pass.stage != Pass::Stage::PREPARE &&
				pass.stage != Pass::Stage::BEGIN)
			continue;
		if (pass.output_buffers.empty()) {
			addError("pass \"" + pass.name + "\" runs before the 3D scene but "
					"does not write a named buffer; add pass." + pass.name +
					".output = buffer.<name>");
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}
		for (Pass::Input input : pass.inputs) {
			if (input == Pass::Input::BUFFER)
				continue;
			addWarning("pass \"" + pass.name + "\" runs before the 3D scene; "
					"scene, original, depth, G-buffer and shadow inputs are "
					"not available yet and are ignored");
			break;
		}
	}

	// A material buffer that no pass writes would make its sampler read an
	// empty (black) render target. Warn instead of silently rendering black.
	for (const MaterialTarget &target : m_material_targets) {
		if (!target.buffer)
			continue;
		bool written = false;
		for (const Pass &pass : m_passes) {
			for (const std::string &name : pass.output_buffers) {
				if (name == target.name) {
					written = true;
					break;
				}
			}
			if (written)
				break;
		}
		if (!written) {
			addWarning("buffer \"" + target.name + "\" is exposed to "
					"the material shaders but no pass writes it; its sampler "
					"will read an empty buffer");
		}
	}

	infostream << "Shader pack \"" << m_name << "\": loaded "
		<< m_passes.size() << " pass(es) from " << pack_dir;
	bool logged_override = false;
	for (const MaterialOverride &mat_override : m_material_overrides) {
		if (mat_override.active) {
			logged_override = true;
			break;
		}
	}
	bool logged_hook = false;
	for (const MaterialHook &hook : m_material_hooks) {
		if (hook.active) {
			logged_hook = true;
			break;
		}
	}
	if (logged_override)
		infostream << " with a full material override";
	if (logged_hook)
		infostream << " with a material hook";
	if (material_uniforms_active)
		infostream << " with material uniforms";
	if (!m_pack_uniforms.empty())
		infostream << " with " << m_pack_uniforms.size()
				<< " pack uniform(s)";
	infostream << std::endl;

	if (!m_report.warnings.empty() ||
			!m_report.unsupported.empty()) {
		infostream << "Shader pack \"" << m_name << "\": "
				<< m_report.warnings.size() << " warning(s), "
				<< m_report.unsupported.size() << " unsupported feature(s)"
				<< std::endl;
	}

	// Images exposed to the material shaders are loaded once here. Buffers
	// exposed the same way are bound every frame by the prepare-pass chain.
	video::IVideoDriver *material_driver =
			client->getSceneManager()->getVideoDriver();
	for (const MaterialTarget &target : m_material_targets) {
		if (target.buffer)
			continue;
		video::ITexture *texture = getMaterialImage(material_driver,
				target.name);
		if (!texture) {
			addWarning("material texture \"" + target.name +
					"\" could not be loaded; its sampler stays empty");
			continue;
		}
		const core::dimension2du size = texture->getSize();
		const u8 slot = (u8)(target.unit - MATERIAL_TEXTURE_UNIT);
		setMaterialTexture(slot, texture, v2u32(size.Width, size.Height));
	}

	return true;
}

bool ShaderPack::loadMaterialHook(Client *client, const std::string &pack_dir,
		const std::string &filename, MaterialHook &hook,
		DeclaredUniformTypes &declared_uniforms)
{
	IWritableShaderSource *source = client->getShaderSource();
	if (!source)
		return false;

	std::string snippet;
	std::string read_error;
	if (!readShaderSource(pack_dir, filename, filename, snippet,
			read_error)) {
		addWarning(read_error + "; material hook disabled");
		return false;
	}

	// Remember the declared types of `u_*` uniforms in this snippet so the
	// configured values can be coerced to the right setter.
	DeclaredUniformTypes hook_declared;
	collect_uniform_declarations(snippet, hook_declared);

	const std::string shader_path = getShaderPath(hook.shader_name,
			"opengl_fragment.glsl");
	if (shader_path.empty()) {
		addWarning("built-in " + hook.shader_name + " fragment shader not "
				"found; material hook disabled");
		return false;
	}

	std::string original;
	if (!read_file(shader_path, original)) {
		addWarning("cannot read \"" + shader_path +
				"\"; material hook disabled");
		return false;
	}

	// The snippet is inserted inside main(), where GLSL does not allow a
	// `uniform` declaration. Move simple top-level uniform lines to global
	// scope right before main(), so a hook can declare the uniforms it uses.
	std::string global_uniforms;
	{
		std::string snippet_body;
		for (const std::string &line : str_split(snippet, '\n')) {
			const std::string trimmed = trim_str(line);
			const bool is_uniform = str_starts_with(trimmed, "uniform") &&
					trimmed.size() > 7 &&
					std::isspace(static_cast<unsigned char>(trimmed[7]));
			if (is_uniform) {
				global_uniforms += trimmed;
				global_uniforms += '\n';
			} else {
				snippet_body += line;
				snippet_body += '\n';
			}
		}
		snippet = std::move(snippet_body);
	}

	const size_t pos = original.find(hook.marker);
	if (pos == std::string::npos) {
		addWarning("marker \"" + hook.marker + "\" not found in \"" +
				hook.shader_name + "\"; material hook disabled");
		return false;
	}

	std::string modified = original;
	if (!global_uniforms.empty()) {
		// Built-in shaders spell the entry point as `void main(void)` or
		// `void main (void)`, so match the prefix rather than one exact form.
		const size_t main_pos = modified.find("void main");
		if (main_pos == std::string::npos) {
			addWarning("cannot place material uniforms in \"" +
					hook.shader_name + "\"; material hook disabled");
			return false;
		}
		modified.insert(main_pos, global_uniforms + "\n");
	}

	const size_t hook_pos = modified.find(hook.marker);
	if (hook_pos == std::string::npos) {
		addWarning("marker \"" + hook.marker + "\" not found in \"" +
				hook.shader_name + "\"; material hook disabled");
		return false;
	}
	modified.replace(hook_pos, hook.marker.size(), snippet);

	source->insertSourceShader(hook.shader_name, "opengl_fragment.glsl",
			modified);

	try {
		// Compile a representative variant to reject broken snippets. The
		// cached shader variants are rebuilt once for all hooks afterwards.
		if (hook.shader_name == "nodes_shader") {
			(void)source->getShader("nodes_shader",
					TILE_MATERIAL_WAVING_LIQUID_BASIC);
		} else if (hook.shader_name == "object_shader") {
			(void)source->getShader("object_shader", TILE_MATERIAL_BASIC,
					NDT_NORMAL);
		} else {
			(void)source->getShaderRaw(hook.shader_name, true);
		}
	} catch (const std::exception &e) {
		source->insertSourceShader(hook.shader_name, "opengl_fragment.glsl",
				original);
		addWarning("material hook \"" + filename + "\" failed to compile for "
				"\"" + hook.shader_name + "\": " + std::string(e.what()) +
				"; using the built-in shader");
		return false;
	}

	hook.original = std::move(original);
	hook.active = true;
	for (const auto &entry : hook_declared)
		declared_uniforms[entry.first] = entry.second;
	m_report.compiled_variants.push_back(std::string(hook.shader_name) +
			" hook");
	infostream << "Shader pack \"" << m_name << "\": material hook \""
		<< filename << "\" applied to " << hook.shader_name << std::endl;
	return true;
}

bool ShaderPack::loadMaterialOverride(Client *client,
		const std::string &pack_dir, bool has_vertex,
		const std::string &vertex_file, bool has_fragment,
		const std::string &fragment_file, MaterialOverride &mat_override,
		DeclaredUniformTypes &declared_uniforms)
{
	IWritableShaderSource *source = client->getShaderSource();
	if (!source)
		return false;

	// Keep both built-in sources so either side can be restored, even if the
	// pack only replaces one of them.
	const std::string vertex_path = getShaderPath(mat_override.shader_name,
			"opengl_vertex.glsl");
	const std::string fragment_path = getShaderPath(mat_override.shader_name,
			"opengl_fragment.glsl");
	if (vertex_path.empty() || fragment_path.empty()) {
		addWarning("built-in " + mat_override.shader_name + " vertex or "
				"fragment shader not found; full material override disabled");
		return false;
	}

	std::string original_vertex, original_fragment;
	if (!read_file(vertex_path, original_vertex) ||
			!read_file(fragment_path, original_fragment)) {
		addWarning("cannot read the built-in " + mat_override.shader_name +
				" shader; full material override disabled");
		return false;
	}

	std::string files;
	if (has_vertex)
		files = vertex_file;
	if (has_vertex && has_fragment)
		files += ", ";
	if (has_fragment)
		files += fragment_file;

	std::string vertex_source, fragment_source;
	if (has_vertex) {
		std::string read_error;
		if (!readShaderSource(pack_dir, vertex_file, vertex_file,
				vertex_source, read_error)) {
			addWarning(read_error + "; full material override disabled");
			return false;
		}
	}
	if (has_fragment) {
		std::string read_error;
		if (!readShaderSource(pack_dir, fragment_file, fragment_file,
				fragment_source, read_error)) {
			addWarning(read_error + "; full material override disabled");
			return false;
		}
	}

	// The fragment source defines the uniforms the pack may set. Collect the
	// declarations before inserting, but only apply them if the shader
	// compiles.
	DeclaredUniformTypes override_declared;
	if (has_fragment)
		collect_uniform_declarations(fragment_source, override_declared);

	// Nothing is inserted before all files were read successfully, so an
	// invalid pack cannot leave a half-applied override behind.
	if (has_vertex) {
		source->insertSourceShader(mat_override.shader_name,
				"opengl_vertex.glsl", vertex_source);
	}
	if (has_fragment) {
		source->insertSourceShader(mat_override.shader_name,
				"opengl_fragment.glsl", fragment_source);
	}

	auto restore_original = [&]() {
		source->insertSourceShader(mat_override.shader_name,
				"opengl_vertex.glsl", original_vertex);
		source->insertSourceShader(mat_override.shader_name,
				"opengl_fragment.glsl", original_fragment);
	};

	try {
		// Compile a representative variant to reject broken shaders. Cached
		// variants are rebuilt once for all material effects afterwards.
		if (mat_override.shader_name == "nodes_shader") {
			(void)source->getShader("nodes_shader",
					TILE_MATERIAL_WAVING_LIQUID_BASIC);
		} else if (mat_override.shader_name == "object_shader") {
			(void)source->getShader("object_shader", TILE_MATERIAL_BASIC,
					NDT_NORMAL);
		} else {
			(void)source->getShaderRaw(mat_override.shader_name, true);
		}
	} catch (const std::exception &e) {
		restore_original();
		addWarning("full material override \"" + files + "\" failed to "
				"compile for \"" + mat_override.shader_name + "\": " +
				std::string(e.what()) + "; using the built-in shader");
		return false;
	}

	for (const auto &entry : override_declared)
		declared_uniforms[entry.first] = entry.second;

	mat_override.original_vertex = std::move(original_vertex);
	mat_override.original_fragment = std::move(original_fragment);
	mat_override.has_vertex = has_vertex;
	mat_override.has_fragment = has_fragment;
	mat_override.active = true;
	m_report.compiled_variants.push_back(std::string(mat_override.shader_name) +
			" override");
	infostream << "Shader pack \"" << m_name << "\": full material override \""
		<< files << "\" applied to " << mat_override.shader_name << std::endl;
	return true;
}


bool ShaderPack::loadPass(const std::string &pack_dir,
		const std::string &pass_name, const Settings &conf, Pass &pass,
		std::vector<ShaderPackUniform> &uniforms,
		DeclaredUniformTypes &declared_uniforms)
{
	pass.name = pass_name;

	// Detect the v1 `<name>.*` style even when the v2 key also exists, so the
	// deprecation warning is emitted exactly once per pack (not once per key).
	const std::string v1_prefix = pass_name + ".";
	const std::string v2_prefix = "pass." + pass_name + ".";
	for (const std::string &key : conf.getNames()) {
		if (str_starts_with(key, v1_prefix) &&
				!str_starts_with(key, v2_prefix)) {
			warnDeprecatedKeys();
			break;
		}
	}

	// v2 keys (`pass.<name>.*`) take priority over the deprecated v1 style
	// (`<name>.*`). both read the same values, so rendering behaviour is
	// unchanged for existing packs.
	auto read_field = [&](const std::string &field, std::string &value) {
		const std::string v2_key = "pass." + pass_name + "." + field;
		if (conf.getNoEx(v2_key, value))
			return true;
		const std::string v1_key = pass_name + "." + field;
		if (conf.getNoEx(v1_key, value)) {
			warnDeprecatedKeys();
			return true;
		}
		return false;
	};
	auto field_exists = [&](const std::string &field) {
		return conf.existsLocal("pass." + pass_name + "." + field) ||
				conf.existsLocal(pass_name + "." + field);
	};

	std::string vertex_file, fragment_file;
	if (!read_field("vertex", vertex_file) ||
			trim_str(vertex_file).empty()) {
		addError("pass \"" + pass_name + "\" is missing \"pass." + pass_name +
				".vertex\"");
		return false;
	}
	if (!read_field("fragment", fragment_file) ||
			trim_str(fragment_file).empty()) {
		addError("pass \"" + pass_name + "\" is missing \"pass." + pass_name +
				".fragment\"");
		return false;
	}
	vertex_file = trim_str(vertex_file);
	fragment_file = trim_str(fragment_file);

	if (!is_safe_filename(vertex_file) || !is_safe_filename(fragment_file)) {
		addError("pass \"" + pass_name + "\" has an invalid shader file name");
		return false;
	}

	std::string read_error;
	if (!readShaderSource(pack_dir, vertex_file, vertex_file,
			pass.vertex_source, read_error)) {
		addError("pass \"" + pass_name + "\": " + read_error);
		return false;
	}
	if (!readShaderSource(pack_dir, fragment_file, fragment_file,
			pass.fragment_source, read_error)) {
		addError("pass \"" + pass_name + "\": " + read_error);
		return false;
	}

	// Uniforms used by the pass are declared in its fragment shader, after
	// includes have been expanded.
	DeclaredUniformTypes pass_declared;
	collect_uniform_declarations(pass.fragment_source, pass_declared);
	for (const auto &entry : pass_declared) {
		auto it = declared_uniforms.find(entry.first);
		if (it == declared_uniforms.end()) {
			declared_uniforms[entry.first] = entry.second;
		} else if (it->second != entry.second) {
			// Conflicting pass-local uniforms are harmless, but a pack-level
			// uniform must have one type in every pass.
			bool is_pack_uniform = false;
			for (const ShaderPackUniform &uniform : m_pack_uniforms) {
				if (uniform.name == entry.first) {
					is_pack_uniform = true;
					break;
				}
			}
			if (is_pack_uniform) {
				addWarning("pack uniform \"" + entry.first + "\" is declared "
						"with conflicting types in different pass shaders; "
						"using the first type");
			}
		}
	}

	if (field_exists("scale")) {
		std::string scale_value;
		read_field("scale", scale_value);
		float parsed;
		if (!parse_float(scale_value, parsed) || parsed < 0.25f ||
				parsed > 1.0f) {
			addError("pass \"" + pass_name + "\" has an invalid scale \"" +
					trim_str(scale_value) + "\" (expected 0.25..1.0)");
			return false;
		}
		pass.scale = parsed;
	}

	if (field_exists("inputs")) {
		std::string inputs_value;
		read_field("inputs", inputs_value);
		pass.inputs_configured = true;
		std::vector<std::string> inputs = split_list(inputs_value);
		if (inputs.empty()) {
			addError("pass \"" + pass_name + "\" has an empty inputs list");
			return false;
		}
		for (const std::string &input : inputs) {
			if (input == "scene") {
				pass.inputs.push_back(Pass::Input::SCENE);
				pass.input_buffers.emplace_back();
			} else if (input == "original") {
				pass.inputs.push_back(Pass::Input::ORIGINAL);
				pass.input_buffers.emplace_back();
			} else if (input == "depth") {
				pass.inputs.push_back(Pass::Input::DEPTH);
				pass.input_buffers.emplace_back();
			} else if (input == "shadow") {
				// Shadow map owned by the shadow renderer. It is bound to a
				// dedicated external slot when the pipeline runs; requesting
				// it does not allocate any render target or G-buffer data.
				pass.inputs.push_back(Pass::Input::SHADOW);
				pass.input_buffers.emplace_back();
			} else if (input == "shadowColor" || input == "shadow_color") {
				// Separate color shadow map (only populated when colored
				// shadows are enabled). Falls back to the regular shadow map
				// when it is unavailable.
				pass.inputs.push_back(Pass::Input::SHADOW_COLOR);
				pass.input_buffers.emplace_back();
			} else if (input == "normal" || input == "light" ||
					input == "material") {
				// Scene G-buffer inputs. Requesting any of them turns on the
				// MRT scene target and `ENABLE_GBUFFER` for the material
				// shaders; the buffers are not allocated otherwise.
				if (input == "normal") {
					pass.inputs.push_back(Pass::Input::NORMAL);
				} else if (input == "light") {
					pass.inputs.push_back(Pass::Input::LIGHT);
				} else {
					pass.inputs.push_back(Pass::Input::MATERIAL);
				}
				pass.input_buffers.emplace_back();
				m_wants_gbuffer = true;
			} else if (str_starts_with(input, "buffer.") ||
					str_starts_with(input, "history.")) {
				// `buffer.<name>` reads the current slot of a normal buffer
				// and the previous slot of a history buffer.
				// `history.<name>` is an explicit alias for the latter.
				const size_t prefix = str_starts_with(input, "buffer.") ? 7 : 8;
				const std::string buffer_name = input.substr(prefix);
				if (!is_safe_filename(buffer_name)) {
					addError("pass \"" + pass_name +
							"\" has an invalid input buffer name \"" +
							buffer_name + "\"");
					return false;
				}
				if (m_buffers.find(buffer_name) == m_buffers.end()) {
					addWarning("pass \"" + pass_name +
							"\" input references undeclared buffer \"" +
							buffer_name + "\"");
				}
				pass.inputs.push_back(Pass::Input::BUFFER);
				pass.input_buffers.push_back(buffer_name);
			} else {
				addError("pass \"" + pass_name + "\" has unknown input \"" +
						input + "\" (expected scene, original, depth, shadow, "
						"shadowColor, normal, light, material or buffer.<name>)");
				return false;
			}
		}
	} else {
		pass.inputs.push_back(Pass::Input::SCENE);
		pass.input_buffers.emplace_back();
	}

	// Render-control fields are parsed here and applied to the
	// PostProcessingStep material in appendPasses().
	if (field_exists("stage")) {
		std::string value;
		read_field("stage", value);
		const std::string stage = lowercase(trim_str(value));
		if (stage == "prepare") {
			pass.stage = Pass::Stage::PREPARE;
		} else if (stage == "begin") {
			pass.stage = Pass::Stage::BEGIN;
		} else if (stage == "deferred") {
			pass.stage = Pass::Stage::DEFERRED;
		} else if (stage == "composite") {
			pass.stage = Pass::Stage::COMPOSITE;
		} else if (stage == "final") {
			pass.stage = Pass::Stage::FINAL;
		} else if (stage == "end") {
			pass.stage = Pass::Stage::END;
		} else {
			addError("pass \"" + pass_name + "\" has invalid stage \"" +
					trim_str(value) + "\" (expected prepare, begin, "
					"deferred, composite, final or end)");
			return false;
		}

		// Nothing has been drawn yet before the scene, so the implicit
		// `scene` default would bind an unallocated texture. Pre-3D passes
		// only read what they name explicitly.
		if (!pass.inputs_configured &&
				(pass.stage == Pass::Stage::PREPARE ||
						pass.stage == Pass::Stage::BEGIN)) {
			pass.inputs.clear();
			pass.input_buffers.clear();
		}
	}

	if (field_exists("clear")) {
		std::string value;
		read_field("clear", value);
		if (!parse_bool(value, pass.clear)) {
			addError("pass \"" + pass_name + "\" has invalid clear value \"" +
					trim_str(value) + "\" (expected true or false)");
			return false;
		}
		pass.clear_configured = true;
	}

	if (field_exists("blend")) {
		std::string value;
		read_field("blend", value);
		const std::string blend = lowercase(trim_str(value));
		if (blend == "off") {
			pass.blend = Pass::Blend::OFF;
		} else if (blend == "alpha") {
			pass.blend = Pass::Blend::ALPHA;
		} else if (blend == "add") {
			pass.blend = Pass::Blend::ADD;
		} else {
			addError("pass \"" + pass_name + "\" has invalid blend \"" +
					trim_str(value) + "\" (expected off, alpha or add)");
			return false;
		}
	}

	if (field_exists("depth_test")) {
		std::string value;
		read_field("depth_test", value);
		const std::string depth_test = lowercase(trim_str(value));
		if (depth_test == "off") {
			pass.depth_test = Pass::DepthTest::OFF;
		} else if (depth_test == "less") {
			pass.depth_test = Pass::DepthTest::LESS;
		} else if (depth_test == "lequal") {
			pass.depth_test = Pass::DepthTest::LEQUAL;
		} else {
			addError("pass \"" + pass_name + "\" has invalid depth_test \"" +
					trim_str(value) + "\" (expected off, less or lequal)");
			return false;
		}
	}

	if (field_exists("depth_write")) {
		std::string value;
		read_field("depth_write", value);
		if (!parse_bool(value, pass.depth_write)) {
			addError("pass \"" + pass_name + "\" has invalid depth_write "
					"value \"" + trim_str(value) +
					"\" (expected true or false)");
			return false;
		}
	}

	if (field_exists("cull")) {
		std::string value;
		read_field("cull", value);
		const std::string cull = lowercase(trim_str(value));
		if (cull == "off") {
			pass.cull = Pass::Cull::OFF;
		} else if (cull == "back") {
			pass.cull = Pass::Cull::BACK;
		} else if (cull == "front") {
			pass.cull = Pass::Cull::FRONT;
		} else {
			addError("pass \"" + pass_name + "\" has invalid cull \"" +
					trim_str(value) + "\" (expected off, back or front)");
			return false;
		}
	}

	if (field_exists("output")) {
		std::string value;
		read_field("output", value);
		std::vector<std::string> outputs = split_list(value);
		if (outputs.empty()) {
			addError("pass \"" + pass_name + "\" has an empty output list");
			return false;
		}
		if (outputs.size() > MAX_MRT_OUTPUTS) {
			addError("pass \"" + pass_name + "\" configures " +
					std::to_string(outputs.size()) + " outputs, but at most " +
					std::to_string(MAX_MRT_OUTPUTS) + " render targets are "
					"supported per pass");
			return false;
		}
		for (std::string output : outputs) {
			if (str_starts_with(output, "buffer."))
				output = output.substr(7);
			if (!is_safe_filename(output)) {
				addError("pass \"" + pass_name +
						"\" has an invalid output buffer name \"" + output +
						"\"");
				return false;
			}
			// Only declared buffers can be pack outputs. The implicit scene
			// G-buffer names (color/normal/light/material/...) are written by
			// the built-in material shaders, not by full-screen pack passes.
			if (m_buffers.find(output) == m_buffers.end()) {
				const bool implicit = output == "color" ||
						output == "normal" || output == "light" ||
						output == "material" || output == "depth" ||
						output == "shadow" || output == "history";
				if (implicit) {
					addError("pass \"" + pass_name + "\" output \"" + output +
							"\" is an implicit G-buffer target; only "
							"declared buffer.<name> outputs are valid");
				} else {
					addError("pass \"" + pass_name + "\" output references "
							"undeclared buffer \"" + output + "\"");
				}
				return false;
			}
			if (std::find(pass.output_buffers.begin(),
					pass.output_buffers.end(), output) !=
					pass.output_buffers.end()) {
				addError("pass \"" + pass_name +
						"\" lists output buffer \"" + output +
						"\" more than once");
				return false;
			}
			pass.output_buffers.push_back(std::move(output));
		}

		// All attachments of one framebuffer must have the same size. The
		// buffers' scales are relative to the screen, so requiring the same
		// scale is equivalent to requiring the same dimensions.
		if (pass.output_buffers.size() > 1) {
			const std::string &first_name = pass.output_buffers.front();
			const float first_scale = m_buffers[first_name].scale;
			for (const std::string &name : pass.output_buffers) {
				const float scale = m_buffers[name].scale;
				if (scale != first_scale) {
					addError("pass \"" + pass_name + "\" outputs \"" +
							first_name + "\" with scale " +
							std::to_string(first_scale) + " and \"" + name +
							"\" with scale " + std::to_string(scale) +
							"; all outputs of a pass must have the same "
							"scale");
					return false;
				}
			}
		}
	}

	if (field_exists("textures")) {
		std::string value;
		read_field("textures", value);
		std::vector<std::string> textures = split_list(value);
		if (textures.empty()) {
			addError("pass \"" + pass_name + "\" has an empty textures list");
			return false;
		}
		for (const std::string &texture : textures) {
			if (!is_safe_filename(texture)) {
				addError("pass \"" + pass_name +
						"\" has an invalid texture name \"" + texture +
						"\"");
				return false;
			}
			if (m_textures.find(texture) == m_textures.end()) {
				addWarning("pass \"" + pass_name + "\" references undeclared "
						"texture \"" + texture + "\"");
			}
			pass.textures.push_back(texture);
		}
	}

	if (pass.inputs.size() + pass.textures.size() >
			video::MATERIAL_MAX_TEXTURES) {
		addError("pass \"" + pass_name + "\" uses too many texture units "
				"(maximum " + std::to_string(video::MATERIAL_MAX_TEXTURES) +
				")");
		return false;
	}

	// Collect pass uniforms. v2 keys win over v1 keys with the same name.
	std::vector<std::string> uniform_names;
	const std::string v2_uniform_prefix = "pass." + pass_name + ".uniform.";
	const std::string v1_uniform_prefix = pass_name + ".uniform.";
	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, v2_uniform_prefix))
			continue;
		const std::string uniform_name = key.substr(v2_uniform_prefix.size());
		if (uniform_name.empty()) {
			addError("pass \"" + pass_name + "\" has an unnamed uniform");
			return false;
		}
		if (std::find(uniform_names.begin(), uniform_names.end(),
				uniform_name) == uniform_names.end())
			uniform_names.push_back(uniform_name);
	}
	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, v1_uniform_prefix))
			continue;
		const std::string uniform_name = key.substr(v1_uniform_prefix.size());
		if (uniform_name.empty()) {
			addError("pass \"" + pass_name + "\" has an unnamed uniform");
			return false;
		}
		warnDeprecatedKeys();
		if (std::find(uniform_names.begin(), uniform_names.end(),
				uniform_name) == uniform_names.end())
			uniform_names.push_back(uniform_name);
	}

	std::vector<std::string> raw_values;
	for (const std::string &uniform_name : uniform_names) {
		if (!is_valid_identifier("u_" + uniform_name)) {
			addError("pass \"" + pass_name + "\" has invalid uniform name \"" +
					uniform_name + "\"");
			return false;
		}

		std::string uniform_value;
		const std::string v2_key = v2_uniform_prefix + uniform_name;
		const std::string v1_key = v1_uniform_prefix + uniform_name;
		if (!conf.getNoEx(v2_key, uniform_value) &&
				!conf.getNoEx(v1_key, uniform_value)) {
			// The name was discovered from one of the prefixes above, so this
			// should not happen; treat it as a malformed config.
			addError("pass \"" + pass_name + "\" cannot read uniform \"" +
					uniform_name + "\"");
			return false;
		}

		std::string override_value;
		if (g_settings->getNoEx("shader_pack_override." + m_name +
				".pass." + pass_name + "." + uniform_name, override_value))
			uniform_value = override_value;

		ShaderPackUniform uniform;
		if (!parse_uniform("u_" + uniform_name, uniform_value, uniform)) {
			addError("pass \"" + pass_name + "\" has invalid value \"" +
					uniform_value + "\" for uniform \"" + uniform_name +
					"\"");
			return false;
		}
		uniforms.push_back(std::move(uniform));
		raw_values.push_back(std::move(uniform_value));
	}

	// `param.*` overrides the GLSL declared type, which overrides the literal
	// inference. This keeps `= 1` working for `uniform float`.
	apply_uniform_types(pass_declared, m_param_metadata,
			"pass." + pass_name + ".", uniforms, raw_values);

	// Warn about unknown `pass.<name>.*` keys (typos in v2 packs). Unknown
	// keys are ignored, not fatal.
	static const char *const known_fields[] = {
		"vertex", "fragment", "scale", "inputs", "stage", "clear", "blend",
		"depth_test", "depth_write", "cull", "output", "textures"
	};
	const std::string key_prefix = "pass." + pass_name + ".";
	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, key_prefix))
			continue;
		const std::string field = key.substr(key_prefix.size());
		if (str_starts_with(field, "uniform."))
			continue;
		bool known = false;
		for (const char *name : known_fields) {
			if (field == name) {
				known = true;
				break;
			}
		}
		if (!known)
			addWarning("pass \"" + pass_name + "\": unknown setting \"" +
					key + "\"");
	}

	return true;
}

bool ShaderPack::validateMaterialVariants(IWritableShaderSource *source)
{
	if (!source)
		return false;

	// Curated list of common variants. This is intentionally small so world
	// entry stays fast; runtime-only variants (array textures, skinning,
	// unusual drawtypes) are still covered by the content-rebuild fallback in
	// Client::afterContentReceived().
	static const std::pair<MaterialType, NodeDrawType> nodes_variants[] = {
		{TILE_MATERIAL_OPAQUE, NDT_NORMAL},
		{TILE_MATERIAL_BASIC, NDT_NORMAL},
		{TILE_MATERIAL_ALPHA, NDT_NORMAL},
		{TILE_MATERIAL_WAVING_LEAVES, NDT_PLANTLIKE},
		{TILE_MATERIAL_WAVING_PLANTS, NDT_PLANTLIKE},
		{TILE_MATERIAL_WAVING_LIQUID_BASIC, NDT_LIQUID},
		{TILE_MATERIAL_WAVING_LIQUID_TRANSPARENT, NDT_FLOWINGLIQUID},
		{TILE_MATERIAL_LIQUID_TRANSPARENT, NDT_LIQUID},
		{TILE_MATERIAL_PLAIN, NDT_NORMAL},
		{TILE_MATERIAL_PLAIN_ALPHA, NDT_NORMAL},
	};
	static const std::pair<MaterialType, NodeDrawType> objects_variants[] = {
		{TILE_MATERIAL_BASIC, NDT_NORMAL},
		{TILE_MATERIAL_ALPHA, NDT_NORMAL},
		{TILE_MATERIAL_PLAIN, NDT_NORMAL},
		{TILE_MATERIAL_PLAIN_ALPHA, NDT_NORMAL},
	};

	auto disable_shader_effects = [&](const std::string &shader_name) {
		for (MaterialHook &hook : m_material_hooks) {
			if (!hook.active || hook.shader_name != shader_name)
				continue;
			source->insertSourceShader(hook.shader_name,
					"opengl_fragment.glsl", hook.original);
			hook.original.clear();
			hook.active = false;
		}
		for (MaterialOverride &mat_override : m_material_overrides) {
			if (!mat_override.active ||
					mat_override.shader_name != shader_name)
				continue;
			source->insertSourceShader(mat_override.shader_name,
					"opengl_vertex.glsl", mat_override.original_vertex);
			source->insertSourceShader(mat_override.shader_name,
					"opengl_fragment.glsl", mat_override.original_fragment);
			mat_override.original_vertex.clear();
			mat_override.original_fragment.clear();
			mat_override.has_vertex = false;
			mat_override.has_fragment = false;
			mat_override.active = false;
		}
		MaterialUniformStore &store = materialUniformStore();
		// A shader whose hook/override was disabled no longer consumes its
		// material uniforms; drop them so a rebuild cannot set stale values.
		store.shaders.erase(shader_name);
	};

	auto validate_matrix = [&](const std::string &shader_name,
			const std::pair<MaterialType, NodeDrawType> *variants,
			size_t count) {
		for (size_t i = 0; i < count; ++i) {
			try {
				(void)source->getShader(shader_name, variants[i].first,
						variants[i].second);
				m_report.compiled_variants.push_back(shader_name +
						" MATERIAL_TYPE=" +
						std::to_string((int)variants[i].first) + " NDT=" +
						std::to_string((int)variants[i].second));
			} catch (const std::exception &e) {
				addWarning("material shader \"" + shader_name +
						"\" failed to compile for MATERIAL_TYPE=" +
						std::to_string((int)variants[i].first) + ", NDT=" +
						std::to_string((int)variants[i].second) + ": " +
						std::string(e.what()) + "; disabling its material "
						"effects and uniforms");
				return false;
			}
		}
		return true;
	};

	// Collect the shaders that actually have an active hook or replacement.
	std::vector<std::string> affected_shaders;
	auto note_shader = [&](const std::string &shader_name) {
		if (std::find(affected_shaders.begin(), affected_shaders.end(),
				shader_name) == affected_shaders.end())
			affected_shaders.push_back(shader_name);
	};
	for (const MaterialHook &hook : m_material_hooks) {
		if (hook.active)
			note_shader(hook.shader_name);
	}
	for (const MaterialOverride &mat_override : m_material_overrides) {
		if (mat_override.active)
			note_shader(mat_override.shader_name);
	}

	bool disabled_effects = false;
	for (const std::string &shader_name : affected_shaders) {
		if (shader_name == "nodes_shader") {
			if (!validate_matrix(shader_name, nodes_variants,
					sizeof(nodes_variants) / sizeof(nodes_variants[0]))) {
				disable_shader_effects(shader_name);
				disabled_effects = true;
			}
		} else if (shader_name == "object_shader") {
			if (!validate_matrix(shader_name, objects_variants,
					sizeof(objects_variants) / sizeof(objects_variants[0]))) {
				disable_shader_effects(shader_name);
				disabled_effects = true;
			}
		} else {
			// Per-category shaders have a single representative variant.
			try {
				(void)source->getShaderRaw(shader_name, true);
				m_report.compiled_variants.push_back(shader_name);
			} catch (const std::exception &e) {
				addWarning("program shader \"" + shader_name +
						"\" failed to compile: " + std::string(e.what()) +
						"; disabling its program effects");
				disable_shader_effects(shader_name);
				disabled_effects = true;
			}
		}
	}
	return disabled_effects;
}

video::ITexture *ShaderPack::getPackTexture(video::IVideoDriver *driver,
		const ShaderPackTexture &texture)
{
	if (!driver)
		return nullptr;

	// A changed driver invalidates the cached pointers. The driver owns the
	// textures, so this only forgets them; it never deletes them.
	if (m_texture_driver != driver) {
		m_loaded_textures.clear();
		m_texture_driver = driver;
	}

	auto it = m_loaded_textures.find(texture.name);
	if (it != m_loaded_textures.end())
		return it->second;

	std::string absolute;
	std::string error;
	if (!resolve_pack_path(m_pack_dir, texture.file, absolute, error)) {
		warningstream << "Shader pack \"" << m_name << "\": texture \""
				<< texture.name << "\": " << error << "; skipping" << std::endl;
		return nullptr;
	}

	// IVideoDriver::getTexture() returns a cached texture owned by the driver.
	// It is deprecated in favour of the texture source API, but is the
	// documented way to load a standalone image and keeps the pointer valid
	// for the lifetime of the driver.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
	video::ITexture *loaded = driver->getTexture(io::path(absolute.c_str()));
#pragma GCC diagnostic pop
	if (!loaded) {
		warningstream << "Shader pack \"" << m_name << "\": texture \""
				<< texture.name << "\": failed to load \"" << texture.file
				<< "\"; skipping" << std::endl;
		return nullptr;
	}

	m_loaded_textures[texture.name] = loaded;
	return loaded;
}

bool ShaderPack::hasPostPasses() const
{
	return std::any_of(m_passes.begin(), m_passes.end(),
			[](const Pass &pass) {
				return pass.stage != Pass::Stage::PREPARE &&
						pass.stage != Pass::Stage::BEGIN;
			});
}

bool ShaderPack::hasPreparePasses() const
{
	return std::any_of(m_passes.begin(), m_passes.end(),
			[](const Pass &pass) {
				return pass.stage == Pass::Stage::PREPARE ||
						pass.stage == Pass::Stage::BEGIN;
			});
}

bool ShaderPack::hasMaterialBuffer() const
{
	return std::any_of(m_material_targets.begin(), m_material_targets.end(),
			[](const MaterialTarget &target) { return target.buffer; });
}

video::ITexture *ShaderPack::getMaterialImage(video::IVideoDriver *driver,
		const std::string &name)
{
	if (!driver)
		return nullptr;
	auto it = m_textures.find(name);
	if (it == m_textures.end())
		return nullptr;
	return getPackTexture(driver, it->second);
}

void ShaderPack::buildBufferIndices(std::map<std::string, size_t> &indices) const
{
	indices.clear();
	size_t next_index = 0;
	// std::map iterates in sorted key order, so the slot of a buffer is stable
	// across runs and between the pre-3D and the post-3D pass builders.
	for (const auto &entry : m_buffers)
		indices[entry.first] = next_index++;
}

u8 ShaderPack::allocateBufferTexture(TextureBuffer *buffer,
		video::IVideoDriver *driver, const ShaderPackBuffer &definition,
		size_t index, bool history_slot, v2f scale,
		video::ECOLOR_FORMAT fallback_format,
		std::map<u8, bool> &allocated)
{
	const u8 slot = history_slot ? getHistoryBufferSlot(index) :
			getBufferSlot(index);
	if (allocated[slot])
		return slot;
	allocated[slot] = true;

	video::ECOLOR_FORMAT format = buffer_format_to_irr(definition.format);
	bool supported = driver->queryTextureFormat(format);
	if (supported && buffer_format_is_float(definition.format))
		supported = driver->queryFeature(video::EVDF_RENDER_TO_FLOAT_TEXTURE);
	if (!supported) {
		warningstream << "Shader pack \"" << m_name << "\": buffer \""
				<< definition.name << "\" format "
				<< video::ColorFormatName(format) << " is not supported; "
				<< "falling back to "
				<< video::ColorFormatName(fallback_format) << std::endl;
		format = fallback_format;
	}

	buffer->setTexture(slot, scale * definition.scale,
			"shaderpack_buffer_" + definition.name +
					(history_slot ? "_history" : ""),
			format);
	return slot;
}

RenderStep *ShaderPack::appendPasses(RenderPipeline *pipeline,
		TextureBuffer *buffer, u8 input_texture, v2f scale, Client *client,
		RenderTarget *final_target)
{
	if (!hasPostPasses() || !pipeline || !buffer || !client)
		return nullptr;

	// Pre-3D passes are appended by appendPreparePasses() before the scene
	// step, so this builder only sees the passes that run after it.
	std::vector<const Pass *> passes;
	passes.reserve(m_passes.size());
	for (const Pass &pass : m_passes) {
		if (pass.stage != Pass::Stage::PREPARE &&
				pass.stage != Pass::Stage::BEGIN)
			passes.push_back(&pass);
	}
	if (passes.empty())
		return nullptr;

	video::IVideoDriver *driver = client->getSceneManager()->getVideoDriver();
	if (!driver)
		return nullptr;

	const video::ECOLOR_FORMAT color_format = selectColorFormat(driver);

	// G-buffer inputs are only meaningful when the caller allocated the MRT
	// scene target. Recompute the same pack/setting/driver conditions as
	// addPostProcessing()/addShaderPackOnly() so the two can never disagree.
	// `shader_pack_gbuffer = off` disables it globally, while `auto` and `on`
	// still require the pack to request the inputs.
	const bool gbuffer_enabled = m_wants_gbuffer &&
			gbufferAllowedBySetting() &&
			driver->queryFeature(video::EVDF_MULTIPLE_RENDER_TARGETS);

	// Shadow inputs use external textures owned by the shadow renderer. They
	// are refreshed by a step before the first pack pass because the renderer
	// is only reachable through PipelineContext at run time.
	bool wants_shadow = false;
	bool wants_shadow_color = false;
	const Pass *first_shadow_pass = nullptr;
	for (const Pass *pass_ptr : passes) {
		const Pass &pass = *pass_ptr;
		for (Pass::Input input : pass.inputs) {
			if (input == Pass::Input::SHADOW ||
					input == Pass::Input::SHADOW_COLOR) {
				wants_shadow = wants_shadow ||
						input == Pass::Input::SHADOW;
				wants_shadow_color = wants_shadow_color ||
						input == Pass::Input::SHADOW_COLOR;
				if (!first_shadow_pass)
					first_shadow_pass = &pass;
			}
		}
	}
	if (first_shadow_pass) {
		pipeline->addStep<BindShadowTexturesStep>(buffer, input_texture,
				wants_shadow, wants_shadow_color, m_name,
				first_shadow_pass->name);
	}

	// The input texture is written by the built-in second_stage step.
	buffer->setTexture(input_texture, scale, "shaderpack_input", color_format);

	// Fixed slots, derived from the sorted declaration order. std::map keeps
	// this deterministic across runs.
	std::map<std::string, size_t> buffer_indices;
	buildBufferIndices(buffer_indices);

	std::map<u8, bool> allocated_slots;
	auto allocate_slot = [&](const ShaderPackBuffer &definition, size_t index,
			bool history_slot) -> u8 {
		return allocateBufferTexture(buffer, driver, definition, index,
				history_slot, scale, color_format, allocated_slots);
	};

	// A history buffer always owns both slots: inputs sample the previous one,
	// outputs write the current one, and both must exist for SwapTexturesStep.
	auto ensure_buffer = [&](const ShaderPackBuffer &definition, size_t index) {
		allocate_slot(definition, index, false);
		if (definition.history)
			allocate_slot(definition, index, true);
	};

	// Track the size of each ping-pong slot. A slot can only have one size, so
	// the first pass to use a slot decides it. The input slot keeps the base
	// size because second_stage writes to it.
	v2f slot_scale[2] = {scale, scale};
	bool slot_defined[2] = {false, false};
	if (input_texture == TEXTURE_PING_A) {
		slot_defined[0] = true;
	} else if (input_texture == TEXTURE_PING_B) {
		slot_defined[1] = true;
	}

	u8 current = input_texture;
	RenderStep *last_step = nullptr;
	std::map<std::string, bool> history_written;
	bool last_pass_named_output = false;
	bool warned_gbuffer_fallback = false;

	for (size_t i = 0; i < passes.size(); ++i) {
		const Pass &pass = *passes[i];
		const bool is_last_pass = i + 1 == passes.size();

		std::vector<u8> texture_map;
		std::vector<const ShaderPackBuffer *> input_buffers;
		texture_map.reserve(pass.inputs.size());
		input_buffers.reserve(pass.inputs.size());

		for (size_t k = 0; k < pass.inputs.size(); ++k) {
			switch (pass.inputs[k]) {
			case Pass::Input::SCENE:
				texture_map.push_back(current);
				input_buffers.push_back(nullptr);
				break;
			case Pass::Input::ORIGINAL:
				texture_map.push_back(input_texture);
				input_buffers.push_back(nullptr);
				break;
			case Pass::Input::DEPTH:
				texture_map.push_back(TEXTURE_DEPTH);
				input_buffers.push_back(nullptr);
				break;
			case Pass::Input::SHADOW:
				// Bound to the shadow renderer's texture by
				// BindShadowTexturesStep; falls back to the scene color there
				// when shadows are unavailable.
				texture_map.push_back(TEXTURE_SHADOW);
				input_buffers.push_back(nullptr);
				break;
			case Pass::Input::SHADOW_COLOR:
				texture_map.push_back(TEXTURE_SHADOW_COLOR);
				input_buffers.push_back(nullptr);
				break;
			case Pass::Input::NORMAL:
			case Pass::Input::LIGHT:
			case Pass::Input::MATERIAL: {
				if (gbuffer_enabled) {
					u8 slot = TEXTURE_GBUFFER_NORMAL;
					if (pass.inputs[k] == Pass::Input::LIGHT)
						slot = TEXTURE_GBUFFER_LIGHT;
					else if (pass.inputs[k] == Pass::Input::MATERIAL)
						slot = TEXTURE_GBUFFER_MATERIAL;
					texture_map.push_back(slot);
				} else {
					// The pack asked for the G-buffer but it is unavailable
					// (no MRT, OpenGL3/GLSL 1.5, or no 3D target was built).
					// Degrade to the current scene color instead of sampling
					// an unallocated texture slot.
					if (!warned_gbuffer_fallback) {
						warned_gbuffer_fallback = true;
						warningstream << "Shader pack \"" << m_name
							<< "\": G-buffer inputs are disabled or "
							<< "unavailable on this driver or rendering path; "
							<< "pass \"" << pass.name
							<< "\" reads the scene color instead"
							<< std::endl;
					}
					texture_map.push_back(current);
				}
				input_buffers.push_back(nullptr);
				break;
			}
			case Pass::Input::BUFFER: {
				const std::string &name = pass.input_buffers[k];
				auto buffer_it = m_buffers.find(name);
				if (buffer_it == m_buffers.end()) {
					warningstream << "Shader pack \"" << m_name
						<< "\": pass \"" << pass.name << "\" reads undeclared "
						<< "buffer \"" << name << "\"; using the scene"
						<< std::endl;
					texture_map.push_back(current);
					input_buffers.push_back(nullptr);
					break;
				}
				const ShaderPackBuffer &definition = buffer_it->second;
				const size_t index = buffer_indices[name];
				ensure_buffer(definition, index);
				// History buffers expose last frame's result to inputs; normal
				// buffers expose the current frame's slot.
				texture_map.push_back(definition.history ?
						getHistoryBufferSlot(index) : getBufferSlot(index));
				input_buffers.push_back(&definition);
				break;
			}
			}
		}

		// Explicit `pass.output = buffer.<name>[, buffer.<name>...]` writes
		// the named buffers through one MRT framebuffer. The parser already
		// rejected undeclared names, duplicates, more than four outputs and
		// mismatched scales; the runtime code still degrades gracefully if
		// the buffer map changed.
		std::vector<const ShaderPackBuffer *> named_outputs;
		std::vector<size_t> named_output_indices;
		for (const std::string &name : pass.output_buffers) {
			auto buffer_it = m_buffers.find(name);
			if (buffer_it != m_buffers.end()) {
				named_outputs.push_back(&buffer_it->second);
				named_output_indices.push_back(buffer_indices[name]);
			} else {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
					<< pass.name << "\" writes unsupported output \"" << name
					<< "\"; ignoring it" << std::endl;
			}
		}
		const ShaderPackBuffer *named_output =
				named_outputs.empty() ? nullptr : named_outputs.front();

		// Pass-level clear wins over the buffer default. Without either, the
		// pre-v2 behaviour (clear) is kept. For MRT the first output's default
		// is used; `pass.clear` clears every attachment of the framebuffer.
		const bool clear = pass.clear_configured ? pass.clear :
				(named_output ? named_output->clear : true);

		PostProcessingStep *step =
				pipeline->addStep<PostProcessingStep>(pass.shader_id, texture_map);

		// Scene inputs may be scaled (SSAA, undersampling, pass.scale) and are
		// bilinear by default; depth stays unfiltered because shaders compare
		// it against exact values. Named buffers use their configured filter
		// and wrap modes.
		for (size_t k = 0; k < pass.inputs.size(); ++k) {
			if (pass.inputs[k] == Pass::Input::DEPTH ||
					pass.inputs[k] == Pass::Input::SHADOW ||
					pass.inputs[k] == Pass::Input::SHADOW_COLOR) {
				// Depth and shadow data are exact values; bilinear filtering
				// would interpolate them across discontinuities.
				step->setBilinearFilter(k, false);
				step->setTextureWrap(k, false);
			} else if (pass.inputs[k] == Pass::Input::NORMAL ||
					pass.inputs[k] == Pass::Input::LIGHT ||
					pass.inputs[k] == Pass::Input::MATERIAL) {
				// G-buffer values are exact data (normal direction, light
				// level, material id); interpolating them would corrupt the
				// encoded values. Always sample them with nearest filtering.
				step->setBilinearFilter(k, false);
				step->setTextureWrap(k, false);
			} else if (input_buffers[k]) {
				step->setBilinearFilter(k,
						input_buffers[k]->filter == ShaderPackFilter::LINEAR);
				step->setTextureWrap(k,
						input_buffers[k]->wrap == ShaderPackWrap::REPEAT);
			} else {
				step->setBilinearFilter(k, true);
				step->setTextureWrap(k, false);
			}
		}

		// Extra pack textures follow the regular inputs. A missing or broken
		// file is skipped with a warning; the sampler then points at an
		// unbound unit instead of aborting the pass.
		for (size_t t = 0; t < pass.textures.size(); ++t) {
			const size_t unit = pass.inputs.size() + t;
			if (unit >= video::MATERIAL_MAX_TEXTURES) {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
						<< pass.name << "\" uses more than "
						<< video::MATERIAL_MAX_TEXTURES
						<< " texture units; skipping the remaining textures"
						<< std::endl;
				break;
			}
			auto texture_it = m_textures.find(pass.textures[t]);
			if (texture_it == m_textures.end()) {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
						<< pass.name << "\" references undeclared texture \""
						<< pass.textures[t] << "\"; skipping" << std::endl;
				continue;
			}
			video::ITexture *pack_texture = getPackTexture(driver,
					texture_it->second);
			if (!pack_texture)
				continue;
			step->setExtraTexture((u8)t, pack_texture,
					texture_it->second.filter == ShaderPackFilter::LINEAR,
					texture_it->second.wrap == ShaderPackWrap::REPEAT);
		}
		step->setRenderSource(buffer);

		// Pass render state.
		switch (pass.depth_test) {
		case Pass::DepthTest::OFF:
			step->setZBuffer(video::ECFN_DISABLED);
			break;
		case Pass::DepthTest::LESS:
			step->setZBuffer(video::ECFN_LESS);
			break;
		case Pass::DepthTest::LEQUAL:
			step->setZBuffer(video::ECFN_LESSEQUAL);
			break;
		}
		step->setZWriteEnable(pass.depth_write ? video::EZW_ON : video::EZW_OFF);
		step->setCull(pass.cull == Pass::Cull::BACK,
				pass.cull == Pass::Cull::FRONT);
		// EMT_TRANSPARENT_ADD_COLOR is not available in this Irrlicht fork;
		// SMaterial::BlendOperation/BlendFactor is explicitly supported for
		// shader materials, so both alpha and additive blending work without
		// recompiling the pass shader.
		step->setBlendMode(pass.blend != Pass::Blend::OFF,
				pass.blend == Pass::Blend::ADD);

		if (named_output) {
			if (is_last_pass)
				last_pass_named_output = true;
			if (is_last_pass && final_target) {
				warningstream << "Shader pack \"" << m_name << "\": last pass "
					<< "\"" << pass.name << "\" writes to buffer."
					<< named_output->name << "; the final target will not be "
					<< "updated" << std::endl;
			}
			if (pass.scale != 1.0f && pass.scale != named_output->scale) {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
					<< pass.name << "\" scale is ignored because output buffer "
					<< "\"" << named_output->name << "\" defines scale "
					<< named_output->scale << std::endl;
			}
			// Attach every named output to one framebuffer. `scene` and
			// `current` refer to the first attachment after the pass; the
			// other attachments are read through buffer.<name> inputs.
			std::vector<u8> output_slots;
			output_slots.reserve(named_outputs.size());
			for (size_t o = 0; o < named_outputs.size(); ++o) {
				ensure_buffer(*named_outputs[o], named_output_indices[o]);
				output_slots.push_back(
						getBufferSlot(named_output_indices[o]));
				if (named_outputs[o]->history)
					history_written[named_outputs[o]->name] = true;
			}
			TextureBufferOutput *out = pipeline->createOwned<
					TextureBufferOutput>(buffer, output_slots);
			out->setClear(clear);
			step->setRenderTarget(out);
			current = output_slots.front();
		} else if (is_last_pass && final_target) {
			// The final pass writes straight to the caller's target (usually
			// the screen), so allocating a ping-pong texture for it would only
			// waste memory and bandwidth.
			step->setRenderTarget(final_target);
			current = input_texture;
		} else {
			// Never write to the texture we are currently reading.
			const u8 output = current == TEXTURE_PING_A ? TEXTURE_PING_B :
					TEXTURE_PING_A;
			const int slot = output == TEXTURE_PING_A ? 0 : 1;
			const v2f output_scale = scale * pass.scale;

			if (!slot_defined[slot]) {
				buffer->setTexture(output, output_scale,
						"shaderpack_pass_" + std::to_string(i), color_format);
				slot_defined[slot] = true;
				slot_scale[slot] = output_scale;
			} else if (slot_scale[slot] != output_scale) {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
					<< pass.name << "\" requests a different scale than another "
					"pass sharing its output texture; using the existing size"
					<< std::endl;
			}
			TextureBufferOutput *out = pipeline->createOwned<
					TextureBufferOutput>(buffer, output);
			out->setClear(clear);
			step->setRenderTarget(out);
			current = output;
		}

		last_step = step;
	}

	// Frame-end history swap. Both slots were allocated by ensure_buffer(), so
	// the swap is safe after a resize (TextureBuffer recreates both with the
	// same size). Reading a history buffer before its first write is undefined;
	// packs should fade in rather than rely on initial contents.
	for (const auto &entry : history_written) {
		const size_t index = buffer_indices[entry.first];
		last_step = pipeline->addStep<SwapTexturesStep>(buffer,
				getBufferSlot(index), getHistoryBufferSlot(index));
	}

	// addPostProcessing()/addShaderPackOnly() assign the pipeline output to the
	// step returned here. When the last pass writes to a named buffer, return a
	// no-op after it instead so that assignment cannot overwrite the named
	// target. A trailing history swap already serves as that guard.
	if (last_pass_named_output && history_written.empty())
		last_step = pipeline->addStep<NoOpStep>();

	return last_step;
}

/*
	Material texture bridge
*/

namespace
{

struct MaterialTextureSlot
{
	video::ITexture *texture = nullptr;
	v2u32 size;
	// Set when the texture is a named buffer: the owning pipeline clears the
	// binding in TextureBuffer's destructor.
	const TextureBuffer *owner = nullptr;
};

struct MaterialTextureState
{
	MaterialTextureSlot slots[MAX_MATERIAL_TEXTURES];
};

MaterialTextureState &materialTextureState()
{
	static MaterialTextureState state;
	return state;
}

// Binds the textures of the named buffers exposed to the material shaders for
// the following 3D draws. Runs once per frame before the scene, so material
// shaders always sample the buffers generated by the prepare passes of the
// same frame.
class MaterialBufferTextureStep : public TrivialRenderStep
{
public:
	struct Binding
	{
		TextureBuffer *buffer;
		u8 slot;
		u8 unit;
	};

	MaterialBufferTextureStep(std::vector<Binding> bindings) :
			m_bindings(std::move(bindings))
	{}

	void run(PipelineContext &) override
	{
		MaterialTextureState &state = materialTextureState();
		for (const Binding &binding : m_bindings) {
			video::ITexture *texture = binding.buffer ?
					binding.buffer->getTexture(binding.slot) : nullptr;
			const u8 index = binding.unit - MATERIAL_TEXTURE_UNIT;
			if (index >= MAX_MATERIAL_TEXTURES)
				continue;
			MaterialTextureSlot &slot = state.slots[index];
			if (!texture) {
				slot.texture = nullptr;
				slot.size = v2u32();
				slot.owner = nullptr;
				continue;
			}
			const core::dimension2du size = texture->getSize();
			slot.texture = texture;
			slot.size = v2u32(size.Width, size.Height);
			slot.owner = binding.buffer;
		}
	}

private:
	std::vector<Binding> m_bindings;
};

class MaterialTextureSetter : public IShaderUniformSetter
{
	CachedPixelShaderSetting<s32> m_sampler{"u_pack_texture"};
	CachedPixelShaderSetting<f32, 2> m_size{"u_pack_texture_size"};
	CachedPixelShaderSetting<s32> m_sampler2{"u_pack_texture2"};
	CachedPixelShaderSetting<f32, 2> m_size2{"u_pack_texture2_size"};

public:
	void onSetUniforms(video::IMaterialRendererServices *services) override
	{
		// The driver binds the material's texture layers before the shader
		// callback runs, so bind the pack textures afterwards. Unit 2 is free
		// for every material shader; unit 3 only when shadows are off, which
		// the pack loader already checks.
		for (size_t i = 0; i < MAX_MATERIAL_TEXTURES; ++i) {
			video::ITexture *texture = getMaterialTexture((u8)i);
			if (!texture)
				continue;
			const u8 unit = (u8)(MATERIAL_TEXTURE_UNIT + i);
			if (!services->getVideoDriver()->setTexture(unit, texture)) {
				// The driver has no free unit for the pack texture (unlikely
				// on desktop, possible on very limited GLES drivers). Warn
				// once so a pack that samples it does not silently read black.
				static bool warned = false;
				if (!warned) {
					warned = true;
					warningstream << "Shader pack: the video driver cannot "
							"bind the material texture to unit " << (int)unit
							<< "; material shaders will sample an empty "
							"texture" << std::endl;
				}
				continue;
			}
			const core::dimension2du size = texture->getSize();
			s32 sampler_unit = unit;
			if (i == 0) {
				m_sampler.set(&sampler_unit, services);
				m_size.set(v2f((f32)size.Width, (f32)size.Height), services);
			} else {
				m_sampler2.set(&sampler_unit, services);
				m_size2.set(v2f((f32)size.Width, (f32)size.Height),
						services);
			}
		}
	}
};

} // namespace

void setMaterialTexture(u8 slot, video::ITexture *texture, v2u32 size)
{
	if (slot >= MAX_MATERIAL_TEXTURES)
		return;
	MaterialTextureSlot &entry = materialTextureState().slots[slot];
	entry.texture = texture;
	entry.size = size;
	entry.owner = nullptr;
}

void clearMaterialTexture(u8 slot)
{
	if (slot >= MAX_MATERIAL_TEXTURES)
		return;
	MaterialTextureSlot &entry = materialTextureState().slots[slot];
	entry.texture = nullptr;
	entry.size = v2u32();
	entry.owner = nullptr;
}

void clearMaterialTextures()
{
	for (size_t i = 0; i < MAX_MATERIAL_TEXTURES; ++i)
		clearMaterialTexture((u8)i);
}

video::ITexture *getMaterialTexture(u8 slot)
{
	if (slot >= MAX_MATERIAL_TEXTURES)
		return nullptr;
	return materialTextureState().slots[slot].texture;
}

v2u32 getMaterialTextureSize(u8 slot)
{
	if (slot >= MAX_MATERIAL_TEXTURES)
		return v2u32();
	return materialTextureState().slots[slot].size;
}

void forgetMaterialTextureBuffer(const TextureBuffer *buffer)
{
	for (size_t i = 0; i < MAX_MATERIAL_TEXTURES; ++i) {
		MaterialTextureSlot &slot = materialTextureState().slots[i];
		if (slot.owner && slot.owner == buffer) {
			slot.texture = nullptr;
			slot.size = v2u32();
			slot.owner = nullptr;
		}
	}
}

bool hasMaterialSampler(const std::string &shader_name)
{
	// Built-in material shaders only. They all leave texture unit 2 unused:
	// nodes use 0/1/3, objects 0/3, minimap 0/1, the rest only unit 0.
	static const char *const names[] = {
		"nodes_shader", "object_shader", "cloud_shader", "stars_shader",
		"selection_shader", "minimap_shader", "inventory_shader",
	};
	for (const char *name : names) {
		if (shader_name == name)
			return true;
	}
	return false;
}

IShaderUniformSetter *MaterialTextureFactory::create(const std::string &name)
{
	// Every material shader gets the setter; the sampler uniform is only
	// declared for those names (see ShaderSource::generateShader), so the
	// cached location is -1 for any shader that does not use it and the set
	// call is a no-op.
	if (hasMaterialSampler(name))
		return new MaterialTextureSetter();
	return nullptr;
}

RenderStep *ShaderPack::appendPreparePasses(RenderPipeline *pipeline,
		TextureBuffer *buffer, v2f scale, Client *client)
{
	if (!pipeline || !buffer || !client)
		return nullptr;

	video::IVideoDriver *driver = client->getSceneManager()->getVideoDriver();
	if (!driver)
		return nullptr;

	RenderStep *last_step = nullptr;

	// Bind the material buffers even when the pack has no pre-3D passes: a
	// post-3D pass may write one, and the material shaders should still see the
	// buffer from the previous frame rather than a stale binding.
	std::vector<MaterialBufferTextureStep::Binding> material_bindings;
	{
		std::map<std::string, size_t> indices;
		buildBufferIndices(indices);
		for (const MaterialTarget &target : m_material_targets) {
			if (!target.buffer)
				continue;
			auto it = indices.find(target.name);
			if (it == indices.end())
				continue;
			material_bindings.push_back({buffer, getBufferSlot(it->second),
					target.unit});
		}
	}
	if (!material_bindings.empty())
		last_step = pipeline->addStep<MaterialBufferTextureStep>(
				std::move(material_bindings));

	if (!hasPreparePasses())
		return last_step;

	const video::ECOLOR_FORMAT color_format = selectColorFormat(driver);

	std::map<std::string, size_t> buffer_indices;
	buildBufferIndices(buffer_indices);

	std::map<u8, bool> allocated_slots;

	// No scene texture exists yet. SCENE means "the previous prepare pass"
	// here; every other input is not available and falls back to the same
	// texture with a warning logged at load time.
	const u8 no_texture = 0xFF;
	u8 current = no_texture;
	RenderStep *result = last_step;

	std::map<std::string, bool> history_written;

	for (const Pass &pass : m_passes) {
		if (pass.stage != Pass::Stage::PREPARE &&
				pass.stage != Pass::Stage::BEGIN)
			continue;
		if (pass.output_buffers.empty())
			continue; // rejected at load time, skip defensively

		std::vector<u8> texture_map;
		std::vector<const ShaderPackBuffer *> input_buffers;
		texture_map.reserve(pass.inputs.size());
		input_buffers.reserve(pass.inputs.size());

		for (size_t k = 0; k < pass.inputs.size(); ++k) {
			if (pass.inputs[k] != Pass::Input::BUFFER) {
				texture_map.push_back(current);
				input_buffers.push_back(nullptr);
				continue;
			}
			const std::string &name = pass.input_buffers[k];
			auto buffer_it = m_buffers.find(name);
			if (buffer_it == m_buffers.end()) {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
						<< pass.name << "\" reads undeclared buffer \""
						<< name << "\" before the scene; skipping" << std::endl;
				texture_map.push_back(current);
				input_buffers.push_back(nullptr);
				continue;
			}
			const ShaderPackBuffer &definition = buffer_it->second;
			const size_t index = buffer_indices[name];
			allocateBufferTexture(buffer, driver, definition, index, false,
					scale, color_format, allocated_slots);
			if (definition.history)
				allocateBufferTexture(buffer, driver, definition, index, true,
						scale, color_format, allocated_slots);
			texture_map.push_back(definition.history ?
					getHistoryBufferSlot(index) : getBufferSlot(index));
			input_buffers.push_back(&definition);
		}

		std::vector<const ShaderPackBuffer *> named_outputs;
		std::vector<size_t> named_output_indices;
		for (const std::string &name : pass.output_buffers) {
			auto buffer_it = m_buffers.find(name);
			if (buffer_it == m_buffers.end())
				continue;
			named_outputs.push_back(&buffer_it->second);
			named_output_indices.push_back(buffer_indices[name]);
		}
		if (named_outputs.empty())
			continue;

		const ShaderPackBuffer *named_output = named_outputs.front();
		const bool clear = pass.clear_configured ? pass.clear :
				named_output->clear;

		// A pre-3D pass renders into its output buffer, so the buffer's scale
		// decides the resolution; a different pass scale cannot be honored.
		if (pass.scale != 1.0f && pass.scale != named_output->scale) {
			warningstream << "Shader pack \"" << m_name << "\": pass \""
				<< pass.name << "\" scale is ignored because output buffer "
				<< "\"" << named_output->name << "\" defines scale "
				<< named_output->scale << std::endl;
		}

		PostProcessingStep *step =
				pipeline->addStep<PostProcessingStep>(pass.shader_id,
						texture_map);

		for (size_t k = 0; k < pass.inputs.size(); ++k) {
			if (input_buffers[k]) {
				step->setBilinearFilter(k,
						input_buffers[k]->filter == ShaderPackFilter::LINEAR);
				step->setTextureWrap(k,
						input_buffers[k]->wrap == ShaderPackWrap::REPEAT);
			} else {
				step->setBilinearFilter(k, false);
				step->setTextureWrap(k, false);
			}
		}

		for (size_t t = 0; t < pass.textures.size(); ++t) {
			const size_t unit = pass.inputs.size() + t;
			if (unit >= video::MATERIAL_MAX_TEXTURES) {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
						<< pass.name << "\" uses more than "
						<< video::MATERIAL_MAX_TEXTURES
						<< " texture units; skipping the remaining textures"
						<< std::endl;
				break;
			}
			auto texture_it = m_textures.find(pass.textures[t]);
			if (texture_it == m_textures.end())
				continue;
			video::ITexture *pack_texture = getPackTexture(driver,
					texture_it->second);
			if (!pack_texture)
				continue;
			step->setExtraTexture((u8)t, pack_texture,
					texture_it->second.filter == ShaderPackFilter::LINEAR,
					texture_it->second.wrap == ShaderPackWrap::REPEAT);
		}
		step->setRenderSource(buffer);

		switch (pass.depth_test) {
		case Pass::DepthTest::OFF:
			step->setZBuffer(video::ECFN_DISABLED);
			break;
		case Pass::DepthTest::LESS:
			step->setZBuffer(video::ECFN_LESS);
			break;
		case Pass::DepthTest::LEQUAL:
			step->setZBuffer(video::ECFN_LESSEQUAL);
			break;
		}
		step->setZWriteEnable(pass.depth_write ? video::EZW_ON :
				video::EZW_OFF);
		step->setCull(pass.cull == Pass::Cull::BACK,
				pass.cull == Pass::Cull::FRONT);
		step->setBlendMode(pass.blend != Pass::Blend::OFF,
				pass.blend == Pass::Blend::ADD);

		std::vector<u8> output_slots;
		output_slots.reserve(named_outputs.size());
		for (size_t o = 0; o < named_outputs.size(); ++o) {
			const size_t index = named_output_indices[o];
			allocateBufferTexture(buffer, driver, *named_outputs[o], index,
					false, scale, color_format, allocated_slots);
			if (named_outputs[o]->history) {
				allocateBufferTexture(buffer, driver, *named_outputs[o],
						index, true, scale, color_format, allocated_slots);
				history_written[named_outputs[o]->name] = true;
			}
			output_slots.push_back(getBufferSlot(index));
		}
		TextureBufferOutput *out = pipeline->createOwned<
				TextureBufferOutput>(buffer, output_slots);
		out->setClear(clear);
		step->setRenderTarget(out);
		current = output_slots.front();

		result = step;
	}

	// Frame-end swap for history buffers written before the scene. A buffer
	// written by both a prepare and a post pass is swapped twice (a no-op);
	// packs should keep each buffer in one stage.
	for (const auto &entry : history_written) {
		const size_t index = buffer_indices[entry.first];
		result = pipeline->addStep<SwapTexturesStep>(buffer,
				getBufferSlot(index), getHistoryBufferSlot(index));
	}

	return result ? result : last_step;
}

} // namespace shaderpack
