// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "shaderpack.h"

#include "secondstage.h"
#include "plain.h"

#include "client/client.h"
#include "client/shader.h"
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
#include <exception>
#include <limits>
#include <string_view>
#include <utility>

namespace shaderpack
{

struct ShaderPackUniform
{
	std::string name;
	enum class Type { FLOAT, INT, BOOL, VEC3, VEC4 } type;
	float values[4] {};
	s32 integer = 0;
	// Cached uniform location, valid while m_services is unchanged.
	s32 id = -1;
};

namespace
{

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
		// refresh the cached locations in that case.
		if (m_services != services) {
			m_services = services;
			for (ShaderPackUniform &uniform : m_uniforms)
				uniform.id = services->getPixelShaderConstantID(uniform.name.c_str());
		}

		for (const ShaderPackUniform &uniform : m_uniforms) {
			if (uniform.id < 0)
				continue;

			switch (uniform.type) {
			case ShaderPackUniform::Type::FLOAT:
				services->setPixelShaderConstant(uniform.id, uniform.values, 1);
				break;
			case ShaderPackUniform::Type::VEC3:
				services->setPixelShaderConstant(uniform.id, uniform.values, 3);
				break;
			case ShaderPackUniform::Type::VEC4:
				services->setPixelShaderConstant(uniform.id, uniform.values, 4);
				break;
			case ShaderPackUniform::Type::INT:
			case ShaderPackUniform::Type::BOOL:
				services->setPixelShaderConstant(uniform.id, &uniform.integer, 1);
				break;
			}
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

bool read_file(const std::string &path, std::string &out)
{
	out.clear();
	return fs::ReadFile(path, out, true) && !out.empty();
}

} // namespace

std::unique_ptr<ShaderPack> ShaderPack::load(Client *client)
{
	if (!client)
		return nullptr;
	std::unique_ptr<ShaderPack> pack(new ShaderPack());
	if (!pack->loadFromSetting(client))
		return nullptr;
	return pack;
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

	std::string passes_value;
	if (!conf.getNoEx("passes", passes_value)) {
		warningstream << "Shader pack \"" << pack_name
			<< "\": missing \"passes\"" << std::endl;
		return false;
	}

	std::vector<std::string> pass_names = split_list(passes_value);
	if (pass_names.empty()) {
		warningstream << "Shader pack \"" << pack_name
			<< "\": \"passes\" is empty" << std::endl;
		return false;
	}

	std::vector<std::vector<ShaderPackUniform>> pass_uniforms;
	for (const std::string &pass_name : pass_names) {
		if (!is_safe_filename(pass_name)) {
			warningstream << "Shader pack \"" << pack_name
				<< "\": invalid pass name \"" << pass_name << "\""
				<< std::endl;
			m_passes.clear();
			return false;
		}

		Pass pass;
		std::vector<ShaderPackUniform> uniforms;
		if (!loadPass(pack_dir, pass_name, conf, pass, uniforms)) {
			m_passes.clear();
			return false;
		}
		m_passes.push_back(std::move(pass));
		pass_uniforms.push_back(std::move(uniforms));
	}

	IWritableShaderSource *source = client->getShaderSource();
	if (!source) {
		warningstream << "Shader pack \"" << pack_name
			<< "\": shader source is not available" << std::endl;
		m_passes.clear();
		return false;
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
			m_passes.clear();
			return false;
		}
	}

	infostream << "Shader pack \"" << m_name << "\": loaded "
		<< m_passes.size() << " pass(es) from " << pack_dir << std::endl;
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

		ShaderPackUniform uniform;
		if (!parse_uniform("u_" + uniform_name, uniform_value, uniform)) {
			warningstream << "Shader pack \"" << m_name << "\": pass \""
				<< pass_name << "\" has an invalid value for uniform \""
				<< uniform_name << "\" (" << uniform_value << ")" << std::endl;
			return false;
		}
		uniforms.push_back(std::move(uniform));
	}

	return true;
}

RenderStep *ShaderPack::appendPasses(RenderPipeline *pipeline,
		TextureBuffer *buffer, u8 input_texture, v2f scale, Client *client)
{
	if (m_passes.empty() || !pipeline || !buffer || !client)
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
		step->setRenderTarget(
				pipeline->createOwned<TextureBufferOutput>(buffer, output));

		current = output;
		last_step = step;
	}

	return last_step;
}

} // namespace shaderpack
