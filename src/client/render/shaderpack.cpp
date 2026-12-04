// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "shaderpack.h"

#include "secondstage.h"
#include "plain.h"

#include "client/client.h"
#include "client/shader.h"
#include "client/tile.h"
#include "filesys.h"
#include "irr_ptr.h"
#include "log.h"
#include "porting.h"
#include "settings.h"
#include "util/string.h"

#include <ISceneManager.h>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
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

// Defined below; used by the uniform setters above their definitions.
const char *uniform_type_name(ShaderPackUniform::Type type);
bool set_uniform_value(const ShaderPackUniform &uniform,
		video::IMaterialRendererServices *services);

/**
 * Sets the constants declared in pack.conf as `u_<name>` uniforms.
 *
 * Only cached id lookups and glUniform calls happen per frame; there is no
 * string formatting or heap allocation here.
 */
class ShaderPackUniformSetter : public IShaderUniformSetterRC
{
public:
	explicit ShaderPackUniformSetter(std::vector<ShaderPackUniform> uniforms) :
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
	return filename.find('/') == std::string::npos &&
			filename.find('\\') == std::string::npos &&
			filename.find(':') == std::string::npos;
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

/// Apply the types collected from the GLSL sources to configured uniforms.
void apply_declared_uniform_types(const DeclaredUniformTypes &declared,
		std::vector<ShaderPackUniform> &uniforms,
		const std::vector<std::string> &raw_values)
{
	for (size_t i = 0; i < uniforms.size() && i < raw_values.size(); ++i) {
		auto it = declared.find(uniforms[i].name);
		if (it != declared.end())
			coerce_uniform(uniforms[i], raw_values[i], it->second);
	}
}

bool read_file(const std::string &path, std::string &out)
{
	out.clear();
	if (!fs::ReadFile(path, out, true) || out.empty())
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

} // namespace

void setMaterialUniforms(std::vector<ShaderPackUniform> nodes,
		std::vector<ShaderPackUniform> objects)
{
	MaterialUniformStore &store = materialUniformStore();
	store.nodes = std::move(nodes);
	store.objects = std::move(objects);
}

void clearMaterialUniforms()
{
	MaterialUniformStore &store = materialUniformStore();
	store.nodes.clear();
	store.objects.clear();
}

IShaderUniformSetter *MaterialUniformFactory::create(const std::string &name)
{
	const MaterialUniformStore &store = materialUniformStore();
	// Copy the parsed uniforms so a setter remains valid even if the global
	// store is cleared before its shader is rebuilt or destroyed.
	if (name == "nodes_shader" && !store.nodes.empty())
		return new MaterialUniformSetter(store.nodes);
	if (name == "object_shader" && !store.objects.empty())
		return new MaterialUniformSetter(store.objects);
	return nullptr;
}

std::unique_ptr<ShaderPack> ShaderPack::load(Client *client,
		bool defer_rebuild)
{
	if (!client)
		return nullptr;
	std::unique_ptr<ShaderPack> pack(new ShaderPack());
	pack->m_defer_rebuild = defer_rebuild;
	if (!pack->loadFromSetting(client))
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

bool disablePreloaded(Client *client)
{
	if (!g_preloaded_pack)
		return false;

	IWritableShaderSource *source = client ? client->getShaderSource() : nullptr;
	g_preloaded_pack->disableMaterialEffects(source);
	// The pack is unusable now: drop it so addPostProcessing() and
	// addShaderPackOnly() do not append its passes to the next pipeline.
	g_preloaded_pack.reset();
	return true;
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

bool ShaderPack::loadFromSetting(Client *client)
{
	std::string pack_name;
	if (!g_settings->getNoEx("shader_pack", pack_name))
		return false;
	pack_name = trim_str(pack_name);
	if (pack_name.empty())
		return false; // disabled, do not log anything

	if (pack_name == "." || pack_name == ".." ||
			pack_name.find('/') != std::string::npos ||
			pack_name.find('\\') != std::string::npos ||
			pack_name.find(':') != std::string::npos) {
		warningstream << "Shader pack: invalid name \"" << pack_name << "\""
			<< std::endl;
		return false;
	}

	m_name = pack_name;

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
		warningstream << "Shader pack \"" << pack_name << "\": pack.conf not "
			"found in " << user_conf << " or " << share_conf << std::endl;
		return false;
	}

	Settings conf;
	if (!conf.readConfigFile((pack_dir + DIR_DELIM + "pack.conf").c_str())) {
		warningstream << "Shader pack \"" << pack_name
			<< "\": failed to read pack.conf" << std::endl;
		return false;
	}

	// `passes` is optional: a pack may consist of full material overrides,
	// material hooks and/or material uniforms only.
	std::vector<std::string> pass_names;
	std::string passes_value;
	if (conf.getNoEx("passes", passes_value))
		pass_names = split_list(passes_value);

	std::string nodes_hook_file;
	const bool nodes_hook_configured =
			conf.getNoEx("nodes.fragment_hook", nodes_hook_file);
	if (nodes_hook_configured)
		nodes_hook_file = trim_str(nodes_hook_file);

	std::string objects_hook_file;
	const bool objects_hook_configured =
			conf.getNoEx("objects.fragment_hook", objects_hook_file);
	if (objects_hook_configured)
		objects_hook_file = trim_str(objects_hook_file);

	std::string nodes_vertex_file;
	const bool nodes_vertex_configured =
			conf.getNoEx("nodes.vertex", nodes_vertex_file);
	if (nodes_vertex_configured)
		nodes_vertex_file = trim_str(nodes_vertex_file);

	std::string nodes_fragment_file;
	const bool nodes_fragment_configured =
			conf.getNoEx("nodes.fragment", nodes_fragment_file);
	if (nodes_fragment_configured)
		nodes_fragment_file = trim_str(nodes_fragment_file);

	std::string objects_vertex_file;
	const bool objects_vertex_configured =
			conf.getNoEx("objects.vertex", objects_vertex_file);
	if (objects_vertex_configured)
		objects_vertex_file = trim_str(objects_vertex_file);

	std::string objects_fragment_file;
	const bool objects_fragment_configured =
			conf.getNoEx("objects.fragment", objects_fragment_file);
	if (objects_fragment_configured)
		objects_fragment_file = trim_str(objects_fragment_file);

	const bool has_material_overrides_configured =
			nodes_vertex_configured || nodes_fragment_configured ||
			objects_vertex_configured || objects_fragment_configured;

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
				warningstream << "Shader pack \"" << pack_name
					<< "\": has an unnamed material uniform \"" << key
					<< "\"" << std::endl;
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
				warningstream << "Shader pack \"" << pack_name
					<< "\": has an invalid value for uniform \""
					<< uniform_name << "\" (" << uniform_value << ")"
					<< std::endl;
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

	if (pass_names.empty() && !nodes_hook_configured &&
			!objects_hook_configured && !has_material_overrides_configured &&
			!has_material_uniforms) {
		warningstream << "Shader pack \"" << pack_name << "\": needs "
			"\"passes\", a material hook, a full material override or "
			"material uniforms" << std::endl;
		return false;
	}

	IWritableShaderSource *source = client->getShaderSource();
	if (!source) {
		warningstream << "Shader pack \"" << pack_name
			<< "\": shader source is not available" << std::endl;
		m_passes.clear();
		return false;
	}

	// Declared uniforms collected from the applied GLSL sources. Used below to
	// coerce the configured values to the type the shader expects.
	DeclaredUniformTypes nodes_declared_uniforms;
	DeclaredUniformTypes objects_declared_uniforms;

	// Apply and validate full material replacements before the hooks. A
	// configured override that cannot be read or compiled is rolled back and
	// only disables itself; other material effects can still work.
	auto load_override = [&](bool has_vertex, const std::string &vertex_file,
			const char *vertex_key, bool has_fragment,
			const std::string &fragment_file, const char *fragment_key,
			MaterialOverride &mat_override,
			DeclaredUniformTypes &declared_uniforms) {
		if (has_vertex && !is_safe_filename(vertex_file)) {
			warningstream << "Shader pack \"" << pack_name << "\": invalid \""
				<< vertex_key << "\" file name \"" << vertex_file
				<< "\"; full material override disabled" << std::endl;
			return;
		}
		if (has_fragment && !is_safe_filename(fragment_file)) {
			warningstream << "Shader pack \"" << pack_name << "\": invalid \""
				<< fragment_key << "\" file name \"" << fragment_file
				<< "\"; full material override disabled" << std::endl;
			return;
		}
		if (!has_vertex && !has_fragment)
			return;
		if (!loadMaterialOverride(client, pack_dir, has_vertex, vertex_file,
				has_fragment, fragment_file, mat_override,
				declared_uniforms)) {
			// loadMaterialOverride() already logged the reason.
		}
	};
	if (nodes_vertex_configured || nodes_fragment_configured)
		load_override(nodes_vertex_configured, nodes_vertex_file,
				"nodes.vertex", nodes_fragment_configured,
				nodes_fragment_file, "nodes.fragment", m_material_overrides[0],
				nodes_declared_uniforms);
	if (objects_vertex_configured || objects_fragment_configured)
		load_override(objects_vertex_configured, objects_vertex_file,
				"objects.vertex", objects_fragment_configured,
				objects_fragment_file, "objects.fragment",
				m_material_overrides[1], objects_declared_uniforms);

	// Apply and validate the material hooks before compiling the pack passes.
	// A failed hook is rolled back and only disables that hook; existing or
	// later post-processing passes still work.
	auto load_hook = [&](const char *key, const std::string &filename,
			MaterialHook &hook, DeclaredUniformTypes &declared_uniforms) {
		if (!is_safe_filename(filename)) {
			warningstream << "Shader pack \"" << pack_name << "\": invalid \""
				<< key << "\" file name \"" << filename << "\"" << std::endl;
			return;
		}
		if (!loadMaterialHook(client, pack_dir, filename, hook,
				declared_uniforms)) {
			// loadMaterialHook() already logged the reason.
		}
	};
	// A full replacement always wins over a fragment hook for the same
	// shader. Applying both would inject the hook on top of a foreign shader.
	if (nodes_hook_configured) {
		if (m_material_overrides[0].active) {
			warningstream << "Shader pack \"" << pack_name << "\": "
				"\"nodes.fragment_hook\" ignored because a full nodes shader "
				"override is active" << std::endl;
		} else {
			load_hook("nodes.fragment_hook", nodes_hook_file,
					m_material_hooks[0], nodes_declared_uniforms);
		}
	}
	if (objects_hook_configured) {
		if (m_material_overrides[1].active) {
			warningstream << "Shader pack \"" << pack_name << "\": "
				"\"objects.fragment_hook\" ignored because a full object "
				"shader override is active" << std::endl;
		} else {
			load_hook("objects.fragment_hook", objects_hook_file,
					m_material_hooks[1], objects_declared_uniforms);
		}
	}

	// Coerce the configured values to the types declared by the applied GLSL
	// sources. Without this an integer literal such as `= 1` would use the int
	// setter for a `uniform float` and silently stay 0, and a vec3/vec4
	// mismatch would fail silently as well.
	apply_declared_uniform_types(nodes_declared_uniforms, nodes_uniforms,
			nodes_uniform_values);
	apply_declared_uniform_types(objects_declared_uniforms, objects_uniforms,
			objects_uniform_values);

	// Install the material uniforms before the final rebuild so the material
	// setters use the coerced types.
	bool material_uniforms_active = false;
	if (has_material_uniforms) {
		setMaterialUniforms(std::move(nodes_uniforms),
				std::move(objects_uniforms));
		material_uniforms_active = true;
	}

	// Validate a curated matrix of common material variants now. This catches
	// hooks and overrides that only break for e.g. leaves, water or alpha
	// materials. Runtime-only variants (array textures, skinning, unusual
	// drawtypes) may still fail; the content rebuild in
	// Client::afterContentReceived() is the final safety net.
	const bool variants_disabled = validateMaterialVariants(source);
	if (has_material_uniforms) {
		const MaterialUniformStore &store = materialUniformStore();
		material_uniforms_active =
				!store.nodes.empty() || !store.objects.empty();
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
			warningstream << "Shader pack \"" << pack_name << "\": failed to "
				"rebuild shaders for the material overrides, hooks or "
				"uniforms: " << e.what() << "; using the built-in shaders"
				<< std::endl;
			restoreMaterialOverrides(source);
			restoreMaterialHooks(source);
			if (material_uniforms_active) {
				clearMaterialUniforms();
				material_uniforms_active = false;
			}
			try {
				source->rebuildShaders();
			} catch (const std::exception &e2) {
				warningstream << "Shader pack \"" << pack_name << "\": failed "
					"to restore the built-in shaders: " << e2.what()
					<< std::endl;
			}
		}
	}

	if (pass_names.empty() && !hasActiveMaterialEffects() &&
			!material_uniforms_active) {
		warningstream << "Shader pack \"" << pack_name << "\": has no usable "
			"passes, material override, material hook or material uniform"
			<< std::endl;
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
				warningstream << "Shader pack \"" << m_name << "\": failed to "
					"disable the material overrides, hooks or uniforms: "
					<< e.what() << std::endl;
			}
		}
	};

	std::vector<std::vector<ShaderPackUniform>> pass_uniforms;
	for (const std::string &pass_name : pass_names) {
		// These names collide with the material configuration keys, so they
		// cannot be used for post-processing passes.
		if (pass_name == "nodes" || pass_name == "objects" ||
				pass_name == "passes") {
			warningstream << "Shader pack \"" << pack_name << "\": pass name \""
				<< pass_name << "\" is reserved for material settings"
				<< std::endl;
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}
		if (!is_safe_filename(pass_name)) {
			warningstream << "Shader pack \"" << pack_name
				<< "\": invalid pass name \"" << pass_name << "\""
				<< std::endl;
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}

		Pass pass;
		std::vector<ShaderPackUniform> uniforms;
		if (!loadPass(pack_dir, pass_name, conf, pass, uniforms)) {
			rollback_material_shaders();
			m_passes.clear();
			return false;
		}
		m_passes.push_back(std::move(pass));
		pass_uniforms.push_back(std::move(uniforms));
	}

	for (size_t i = 0; i < m_passes.size(); ++i) {
		Pass &pass = m_passes[i];
		const std::string shader_name = "shaderpack_" + m_name + "_" + pass.name;

		source->insertSourceShader(shader_name, "opengl_vertex.glsl",
				pass.vertex_source);
		source->insertSourceShader(shader_name, "opengl_fragment.glsl",
				pass.fragment_source);

		irr_ptr<IShaderUniformSetterRC> setter(
				new ShaderPackUniformSetter(std::move(pass_uniforms[i])));

		try {
			pass.shader_id = source->getShader(shader_name, ShaderConstants{},
					video::EMT_TRANSPARENT_ALPHA_CHANNEL_REF, setter.get());
		} catch (const std::exception &e) {
			warningstream << "Shader pack \"" << m_name << "\": failed to "
				"compile pass \"" << pass.name << "\": " << e.what()
				<< std::endl;
			rollback_material_shaders();
			m_passes.clear();
			return false;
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
	infostream << std::endl;
	return true;
}

bool ShaderPack::loadMaterialHook(Client *client, const std::string &pack_dir,
		const std::string &filename, MaterialHook &hook,
		DeclaredUniformTypes &declared_uniforms)
{
	IWritableShaderSource *source = client->getShaderSource();
	if (!source)
		return false;

	const std::string snippet_path = pack_dir + DIR_DELIM + filename;
	std::string snippet;
	if (!fs::PathExists(snippet_path) || !read_file(snippet_path, snippet)) {
		warningstream << "Shader pack \"" << m_name << "\": cannot read \""
			<< snippet_path << "\"; material hook disabled" << std::endl;
		return false;
	}

	// Remember the declared types of `u_*` uniforms in this snippet so the
	// configured values can be coerced to the right setter.
	DeclaredUniformTypes hook_declared;
	collect_uniform_declarations(snippet, hook_declared);

	const std::string shader_path = getShaderPath(hook.shader_name,
			"opengl_fragment.glsl");
	if (shader_path.empty()) {
		warningstream << "Shader pack \"" << m_name << "\": built-in "
			<< hook.shader_name << " fragment shader not found; material hook "
			"disabled" << std::endl;
		return false;
	}

	std::string original;
	if (!read_file(shader_path, original)) {
		warningstream << "Shader pack \"" << m_name << "\": cannot read \""
			<< shader_path << "\"; material hook disabled" << std::endl;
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
		warningstream << "Shader pack \"" << m_name << "\": marker \""
			<< hook.marker << "\" not found in \"" << hook.shader_name
			<< "\"; material hook disabled" << std::endl;
		return false;
	}

	std::string modified = original;
	if (!global_uniforms.empty()) {
		const size_t main_pos = modified.find("void main(void)");
		if (main_pos == std::string::npos) {
			warningstream << "Shader pack \"" << m_name << "\": cannot place "
				"material uniforms in \"" << hook.shader_name
				<< "\"; material hook disabled" << std::endl;
			return false;
		}
		modified.insert(main_pos, global_uniforms + "\n");
	}

	const size_t hook_pos = modified.find(hook.marker);
	if (hook_pos == std::string::npos) {
		warningstream << "Shader pack \"" << m_name << "\": marker \""
			<< hook.marker << "\" not found in \"" << hook.shader_name
			<< "\"; material hook disabled" << std::endl;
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
			source->insertSourceShader(hook.shader_name,
					"opengl_fragment.glsl", original);
			warningstream << "Shader pack \"" << m_name << "\": unsupported "
				"material hook shader \"" << hook.shader_name << "\""
				<< std::endl;
			return false;
		}
	} catch (const std::exception &e) {
		source->insertSourceShader(hook.shader_name, "opengl_fragment.glsl",
				original);
		warningstream << "Shader pack \"" << m_name << "\": material hook \""
			<< filename << "\" failed to compile for \"" << hook.shader_name
			<< "\": " << e.what() << "; using the built-in shader" << std::endl;
		return false;
	}

	hook.original = std::move(original);
	hook.active = true;
	for (const auto &entry : hook_declared)
		declared_uniforms[entry.first] = entry.second;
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
		warningstream << "Shader pack \"" << m_name << "\": built-in "
			<< mat_override.shader_name << " vertex or fragment shader not "
			"found; full material override disabled" << std::endl;
		return false;
	}

	std::string original_vertex, original_fragment;
	if (!read_file(vertex_path, original_vertex) ||
			!read_file(fragment_path, original_fragment)) {
		warningstream << "Shader pack \"" << m_name
			<< "\": cannot read the built-in " << mat_override.shader_name
			<< " shader; full material override disabled" << std::endl;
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
		const std::string path = pack_dir + DIR_DELIM + vertex_file;
		if (!fs::PathExists(path) || !read_file(path, vertex_source)) {
			warningstream << "Shader pack \"" << m_name << "\": cannot read \""
				<< path << "\"; full material override disabled" << std::endl;
			return false;
		}
	}
	if (has_fragment) {
		const std::string path = pack_dir + DIR_DELIM + fragment_file;
		if (!fs::PathExists(path) || !read_file(path, fragment_source)) {
			warningstream << "Shader pack \"" << m_name << "\": cannot read \""
				<< path << "\"; full material override disabled" << std::endl;
			return false;
		}
	}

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
			restore_original();
			warningstream << "Shader pack \"" << m_name << "\": unsupported "
				"full material override shader \"" << mat_override.shader_name
				<< "\"" << std::endl;
			return false;
		}
	} catch (const std::exception &e) {
		restore_original();
		warningstream << "Shader pack \"" << m_name << "\": full material "
			"override \"" << files << "\" failed to compile for \""
			<< mat_override.shader_name << "\": " << e.what()
			<< "; using the built-in shader" << std::endl;
		return false;
	}

	// The fragment source defines the uniforms the pack may set.
	collect_uniform_declarations(fragment_source, declared_uniforms);

	mat_override.original_vertex = std::move(original_vertex);
	mat_override.original_fragment = std::move(original_fragment);
	mat_override.has_vertex = has_vertex;
	mat_override.has_fragment = has_fragment;
	mat_override.active = true;
	infostream << "Shader pack \"" << m_name << "\": full material override \""
		<< files << "\" applied to " << mat_override.shader_name << std::endl;
	return true;
}

bool ShaderPack::loadPass(const std::string &pack_dir,
		const std::string &pass_name, const Settings &conf, Pass &pass,
		std::vector<ShaderPackUniform> &uniforms)
{
	pass.name = pass_name;

	const std::string vertex_key = pass_name + ".vertex";
	const std::string fragment_key = pass_name + ".fragment";
	const std::string scale_key = pass_name + ".scale";
	const std::string inputs_key = pass_name + ".inputs";

	std::string vertex_file, fragment_file;
	if (!conf.getNoEx(vertex_key, vertex_file) || vertex_file.empty()) {
		warningstream << "Shader pack \"" << m_name << "\": pass \"" << pass_name
			<< "\" is missing \"" << vertex_key << "\"" << std::endl;
		return false;
	}
	if (!conf.getNoEx(fragment_key, fragment_file) || fragment_file.empty()) {
		warningstream << "Shader pack \"" << m_name << "\": pass \"" << pass_name
			<< "\" is missing \"" << fragment_key << "\"" << std::endl;
		return false;
	}

	vertex_file = trim_str(vertex_file);
	fragment_file = trim_str(fragment_file);

	if (!is_safe_filename(vertex_file) || !is_safe_filename(fragment_file)) {
		warningstream << "Shader pack \"" << m_name << "\": pass \"" << pass_name
			<< "\" has an invalid shader file name" << std::endl;
		return false;
	}

	const std::string vertex_path = pack_dir + DIR_DELIM + vertex_file;
	const std::string fragment_path = pack_dir + DIR_DELIM + fragment_file;

	if (!fs::PathExists(vertex_path) ||
			!read_file(vertex_path, pass.vertex_source)) {
		warningstream << "Shader pack \"" << m_name << "\": cannot read \""
			<< vertex_path << "\"" << std::endl;
		return false;
	}
	if (!fs::PathExists(fragment_path) ||
			!read_file(fragment_path, pass.fragment_source)) {
		warningstream << "Shader pack \"" << m_name << "\": cannot read \""
			<< fragment_path << "\"" << std::endl;
		return false;
	}

	// Uniforms used by the pass are declared in its fragment shader.
	DeclaredUniformTypes pass_declared;
	collect_uniform_declarations(pass.fragment_source, pass_declared);

	if (conf.existsLocal(scale_key)) {
		std::string scale_value;
		conf.getNoEx(scale_key, scale_value);
		float parsed;
		if (!parse_float(scale_value, parsed) || parsed < 0.25f ||
				parsed > 1.0f) {
			warningstream << "Shader pack \"" << m_name << "\": pass \""
				<< pass_name << "\" has an invalid scale (expected 0.25..1.0)"
				<< std::endl;
			return false;
		}
		pass.scale = parsed;
	}

	if (conf.existsLocal(inputs_key)) {
		std::string inputs_value;
		conf.getNoEx(inputs_key, inputs_value);
		std::vector<std::string> inputs = split_list(inputs_value);
		if (inputs.empty()) {
			warningstream << "Shader pack \"" << m_name << "\": pass \""
				<< pass_name << "\" has an empty inputs list" << std::endl;
			return false;
		}
		for (const std::string &input : inputs) {
			if (input == "scene") {
				pass.inputs.push_back(Pass::Input::SCENE);
			} else if (input == "original") {
				pass.inputs.push_back(Pass::Input::ORIGINAL);
			} else if (input == "depth") {
				pass.inputs.push_back(Pass::Input::DEPTH);
			} else {
				warningstream << "Shader pack \"" << m_name << "\": pass \""
					<< pass_name << "\" has unknown input \"" << input << "\""
					<< std::endl;
				return false;
			}
		}
	} else {
		pass.inputs.push_back(Pass::Input::SCENE);
	}

	if (pass.inputs.size() > video::MATERIAL_MAX_TEXTURES) {
		warningstream << "Shader pack \"" << m_name << "\": pass \"" << pass_name
			<< "\" has too many inputs (maximum "
			<< video::MATERIAL_MAX_TEXTURES << ")" << std::endl;
		return false;
	}

	const std::string uniform_prefix = pass_name + ".uniform.";
	for (const std::string &key : conf.getNames()) {
		if (!str_starts_with(key, uniform_prefix))
			continue;

		std::string uniform_name = key.substr(uniform_prefix.size());
		if (uniform_name.empty()) {
			warningstream << "Shader pack \"" << m_name << "\": pass \""
				<< pass_name << "\" has an unnamed uniform" << std::endl;
			return false;
		}

		std::string uniform_value;
		conf.getNoEx(key, uniform_value);

		std::string override_value;
		if (g_settings->getNoEx("shader_pack_override." + m_name +
				".pass." + pass_name + "." + uniform_name, override_value))
			uniform_value = override_value;

		ShaderPackUniform uniform;
		if (!parse_uniform("u_" + uniform_name, uniform_value, uniform)) {
			warningstream << "Shader pack \"" << m_name << "\": pass \""
				<< pass_name << "\" has an invalid value for uniform \""
				<< uniform_name << "\" (" << uniform_value << ")" << std::endl;
			return false;
		}
		// Match the type declared in the pass fragment shader instead of the
		// literal, so e.g. `= 1` works for a `uniform float`.
		auto declared = pass_declared.find("u_" + uniform_name);
		if (declared != pass_declared.end())
			coerce_uniform(uniform, uniform_value, declared->second);
		uniforms.push_back(std::move(uniform));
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

	auto shader_has_effects = [&](const char *shader_name) {
		for (const MaterialHook &hook : m_material_hooks) {
			if (hook.active && hook.shader_name == shader_name)
				return true;
		}
		for (const MaterialOverride &mat_override : m_material_overrides) {
			if (mat_override.active &&
					mat_override.shader_name == shader_name)
				return true;
		}
		return false;
	};

	auto disable_shader_effects = [&](const char *shader_name) {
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
		if (strcmp(shader_name, "nodes_shader") == 0)
			store.nodes.clear();
		else if (strcmp(shader_name, "object_shader") == 0)
			store.objects.clear();
	};

	auto validate_matrix = [&](const char *shader_name,
			const std::pair<MaterialType, NodeDrawType> *variants,
			size_t count) {
		if (!shader_has_effects(shader_name))
			return true;
		for (size_t i = 0; i < count; ++i) {
			try {
				(void)source->getShader(shader_name, variants[i].first,
						variants[i].second);
			} catch (const std::exception &e) {
				warningstream << "Shader pack \"" << m_name << "\": material "
					"shader \"" << shader_name << "\" failed to compile for "
					"MATERIAL_TYPE=" << (int)variants[i].first << ", NDT="
					<< (int)variants[i].second << ": " << e.what()
					<< "; disabling its material effects and uniforms"
					<< std::endl;
				return false;
			}
		}
		return true;
	};

	bool disabled_effects = false;
	if (!validate_matrix("nodes_shader", nodes_variants,
			sizeof(nodes_variants) / sizeof(nodes_variants[0]))) {
		disable_shader_effects("nodes_shader");
		disabled_effects = true;
	}
	if (!validate_matrix("object_shader", objects_variants,
			sizeof(objects_variants) / sizeof(objects_variants[0]))) {
		disable_shader_effects("object_shader");
		disabled_effects = true;
	}
	return disabled_effects;
}

RenderStep *ShaderPack::appendPasses(RenderPipeline *pipeline,
		TextureBuffer *buffer, u8 input_texture, v2f scale, Client *client,
		RenderTarget *final_target)
{
	if (!hasPasses() || !pipeline || !buffer || !client)
		return nullptr;

	video::IVideoDriver *driver = client->getSceneManager()->getVideoDriver();
	if (!driver)
		return nullptr;

	const video::ECOLOR_FORMAT color_format = selectColorFormat(driver);

	// The input texture is written by the built-in second_stage step.
	buffer->setTexture(input_texture, scale, "shaderpack_input", color_format);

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

	for (size_t i = 0; i < m_passes.size(); ++i) {
		const Pass &pass = m_passes[i];
		const bool is_last_pass = i + 1 == m_passes.size();

		std::vector<u8> texture_map;
		texture_map.reserve(pass.inputs.size());
		for (Pass::Input input : pass.inputs) {
			switch (input) {
			case Pass::Input::SCENE:
				texture_map.push_back(current);
				break;
			case Pass::Input::ORIGINAL:
				texture_map.push_back(input_texture);
				break;
			case Pass::Input::DEPTH:
				texture_map.push_back(TEXTURE_DEPTH);
				break;
			}
		}

		// Never write to the texture we are currently reading.
		const u8 output = current == TEXTURE_PING_A ? TEXTURE_PING_B :
				TEXTURE_PING_A;
		const int slot = output == TEXTURE_PING_A ? 0 : 1;
		const v2f output_scale = scale * pass.scale;

		PostProcessingStep *step =
				pipeline->addStep<PostProcessingStep>(pass.shader_id, texture_map);
		// Scene inputs may be scaled (SSAA, undersampling, pass.scale), so use
		// bilinear filtering; at 1:1 it is identical to nearest. Depth must stay
		// unfiltered because shaders compare it against exact values.
		for (size_t k = 0; k < pass.inputs.size(); ++k) {
			if (pass.inputs[k] != Pass::Input::DEPTH)
				step->setBilinearFilter(k, true);
		}
		step->setRenderSource(buffer);

		if (is_last_pass && final_target) {
			// The final pass writes straight to the caller's target (usually
			// the screen), so allocating a ping-pong texture for it would only
			// waste memory and bandwidth.
			step->setRenderTarget(final_target);
		} else {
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
			step->setRenderTarget(
					pipeline->createOwned<TextureBufferOutput>(buffer, output));
		}

		current = output;
		last_step = step;
	}

	return last_step;
}

} // namespace shaderpack
