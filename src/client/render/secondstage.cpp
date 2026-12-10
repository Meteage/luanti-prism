// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2010-2013 celeron55, Perttu Ahola <celeron55@gmail.com>
// Copyright (C) 2017 numzero, Lobachevskiy Vitaliy <numzer0@yandex.ru>
// Copyright (C) 2020 appgurueu, Lars Mueller <appgurulars@gmx.de>

#include "secondstage.h"
#include "client/client.h"
#include "client/shader.h"
#include "settings.h"
#include "plain.h"
#include "shaderpack.h"
#include <ISceneManager.h>

#include <algorithm>

namespace
{

// The `normal` attachment stores the encoded view-space normal. Prefer a
// float render target when the driver can render to one so the encoding is
// not limited to a normalized 8-bit format; fall back to RGBA8 otherwise.
video::ECOLOR_FORMAT selectGbufferNormalFormat(video::IVideoDriver *driver)
{
	if (driver->queryTextureFormat(video::ECF_A16B16G16R16F) &&
			driver->queryFeature(video::EVDF_RENDER_TO_FLOAT_TEXTURE))
		return video::ECF_A16B16G16R16F;
	return video::ECF_A8R8G8B8;
}

// `light` and `material` hold low precision data (a light level and a
// material id), so RGBA8 is enough and much cheaper than a float target.
video::ECOLOR_FORMAT selectGbufferAuxFormat(video::IVideoDriver *driver,
		video::ECOLOR_FORMAT fallback)
{
	if (driver->queryTextureFormat(video::ECF_A8R8G8B8))
		return video::ECF_A8R8G8B8;
	return fallback;
}

// Returns a human readable reason when the active pack wants the scene
// G-buffer but the current driver/rendering path cannot provide it, or nullptr
// when the G-buffer can be used (or is not requested at all).
const char *gbufferUnsupportedReason(video::IVideoDriver *driver)
{
	if (!shaderpack::wantsGbuffer())
		return nullptr;
	// GLSL 1.5 has no fragment output locations, but the compatibility
	// profile still exposes gl_FragData for the material shaders. Only
	// require MRT here; the shader header uses gl_FragData on this path.
	if (!driver->queryFeature(video::EVDF_MULTIPLE_RENDER_TARGETS))
		return "the video driver does not support multiple render targets";
	return nullptr;
}

} // namespace

PostProcessingStep::PostProcessingStep(u32 _shader_id, const std::vector<u8> &_texture_map) :
	shader_id(_shader_id), texture_map(_texture_map)
{
	assert(texture_map.size() <= video::MATERIAL_MAX_TEXTURES);
	layer_linear.assign(texture_map.size(), false);
	layer_repeat.assign(texture_map.size(), false);
	configureMaterial();
}

void PostProcessingStep::configureMaterial()
{
	material.UseMipMaps = false;
	material.ZBuffer = video::ECFN_LESSEQUAL;
	material.ZWriteEnable = video::EZW_ON;

	// Filter and wrap are stored per texture unit so that adding an extra pack
	// texture later does not reset the settings of the input layers.
	const size_t layers = std::max<size_t>(texture_map.size(),
			layer_linear.size());
	assert(layers <= video::MATERIAL_MAX_TEXTURES);
	for (size_t k = 0; k < layers; ++k) {
		const bool linear = k < layer_linear.size() && layer_linear[k];
		const bool repeat = k < layer_repeat.size() && layer_repeat[k];
		const auto wrap = repeat ? video::ETC_REPEAT :
				video::ETC_CLAMP_TO_EDGE;
		material.TextureLayers[k].AnisotropicFilter = 0;
		material.TextureLayers[k].MinFilter = linear ?
				video::ETMINF_LINEAR_MIPMAP_NEAREST :
				video::ETMINF_NEAREST_MIPMAP_NEAREST;
		material.TextureLayers[k].MagFilter = linear ?
				video::ETMAGF_LINEAR : video::ETMAGF_NEAREST;
		material.TextureLayers[k].TextureWrapU = wrap;
		material.TextureLayers[k].TextureWrapV = wrap;
	}
}

void PostProcessingStep::setRenderSource(RenderSource *_source)
{
	source = _source;
}

void PostProcessingStep::setRenderTarget(RenderTarget *_target)
{
	target = _target;
}

void PostProcessingStep::reset(PipelineContext &context)
{
}

void PostProcessingStep::run(PipelineContext &context)
{
	if (target)
		target->activate(context);

	// attach the shader
	material.MaterialType = context.client->getShaderSource()->getShaderInfo(shader_id).material;

	auto driver = context.device->getVideoDriver();

	for (u32 i = 0; i < texture_map.size(); i++)
		material.TextureLayers[i].Texture = source->getTexture(texture_map[i]);

	// Extra pack textures are bound after the inputs. The layer was configured
	// by setExtraTexture(); refresh the pointer here so a driver texture reload
	// is picked up automatically.
	const size_t extra_base = texture_map.size();
	for (size_t i = 0; i < extra_textures.size() &&
			extra_base + i < video::MATERIAL_MAX_TEXTURES; ++i) {
		material.TextureLayers[extra_base + i].Texture = extra_textures[i];
	}

	static const video::SColor color = video::SColor(0, 0, 0, 255);
	static const video::S3DVertex vertices[4] = {
			video::S3DVertex(1.0, -1.0, 0.0, 0.0, 0.0, -1.0,
					color, 1.0, 0.0),
			video::S3DVertex(-1.0, -1.0, 0.0, 0.0, 0.0, -1.0,
					color, 0.0, 0.0),
			video::S3DVertex(-1.0, 1.0, 0.0, 0.0, 0.0, -1.0,
					color, 0.0, 1.0),
			video::S3DVertex(1.0, 1.0, 0.0, 0.0, 0.0, -1.0,
					color, 1.0, 1.0),
	};
	static const u16 indices[6] = {0, 1, 2, 2, 3, 0};
	driver->setMaterial(material);
	driver->drawVertexPrimitiveList(&vertices, 4, &indices, 2);
}

void PostProcessingStep::setBilinearFilter(u8 index, bool value)
{
	assert(index < video::MATERIAL_MAX_TEXTURES);
	if (index >= layer_linear.size()) {
		layer_linear.resize(index + 1, false);
		layer_repeat.resize(index + 1, false);
	}
	layer_linear[index] = value;
	material.TextureLayers[index].MinFilter = value ? video::ETMINF_LINEAR_MIPMAP_NEAREST : video::ETMINF_NEAREST_MIPMAP_NEAREST;
	material.TextureLayers[index].MagFilter = value ? video::ETMAGF_LINEAR : video::ETMAGF_NEAREST;
}

void PostProcessingStep::setTextureWrap(u8 index, bool repeat)
{
	assert(index < video::MATERIAL_MAX_TEXTURES);
	if (index >= layer_repeat.size()) {
		layer_linear.resize(index + 1, false);
		layer_repeat.resize(index + 1, false);
	}
	layer_repeat[index] = repeat;
	const auto wrap = repeat ? video::ETC_REPEAT : video::ETC_CLAMP_TO_EDGE;
	material.TextureLayers[index].TextureWrapU = wrap;
	material.TextureLayers[index].TextureWrapV = wrap;
}

void PostProcessingStep::setExtraTexture(u8 index, video::ITexture *texture,
		bool linear, bool repeat)
{
	const size_t unit = texture_map.size() + index;
	if (unit >= video::MATERIAL_MAX_TEXTURES) {
		warningstream << "Shader pack pass uses " << unit + 1
				<< " texture units, but only "
				<< video::MATERIAL_MAX_TEXTURES
				<< " are supported; ignoring extra texture " << index
				<< std::endl;
		return;
	}

	if (index >= extra_textures.size())
		extra_textures.resize(index + 1, nullptr);
	extra_textures[index] = texture;

	if (unit >= layer_linear.size()) {
		layer_linear.resize(unit + 1, false);
		layer_repeat.resize(unit + 1, false);
	}
	layer_linear[unit] = linear;
	layer_repeat[unit] = repeat;

	// Reapply the per-layer settings; configureMaterial() intentionally does
	// not touch the texture pointers, so the input layers keep their textures.
	configureMaterial();
	material.TextureLayers[unit].Texture = texture;
}

void PostProcessingStep::setZBuffer(video::E_COMPARISON_FUNC value)
{
	material.ZBuffer = value;
}

void PostProcessingStep::setZWriteEnable(video::E_ZWRITE value)
{
	material.ZWriteEnable = value;
}

void PostProcessingStep::setCull(bool backface, bool frontface)
{
	material.BackfaceCulling = backface;
	material.FrontfaceCulling = frontface;
}

void PostProcessingStep::setBlendMode(bool enabled, bool additive)
{
	if (!enabled) {
		material.BlendOperation = video::EBO_NONE;
		material.BlendFactor = 0.0f;
		return;
	}

	material.BlendOperation = video::EBO_ADD;
	// BlendFactor is honored by the driver for shader materials whose base
	// material is not EMT_ONETEXTURE_BLEND (see setBasicRenderStates()).
	material.BlendFactor = additive ?
			video::pack_textureBlendFunc(video::EBF_ONE, video::EBF_ONE) :
			video::pack_textureBlendFunc(video::EBF_SRC_ALPHA,
					video::EBF_ONE_MINUS_SRC_ALPHA);
}

RenderStep *addPostProcessing(RenderPipeline *pipeline, RenderStep *previousStep,
		v2f scale, Client *client, TextureBuffer *shared_buffer)
{
	// Pre-3D prepare passes run before the scene and write into named buffers.
	// They must share this buffer with the post-3D passes, otherwise the
	// buffers would be generated in one TextureBuffer and sampled from another.
	auto buffer = shared_buffer ? shared_buffer :
			pipeline->createOwned<TextureBuffer>();
	auto driver = client->getSceneManager()->getVideoDriver();

	// configure texture formats
	video::ECOLOR_FORMAT color_format = selectColorFormat(driver);
	video::ECOLOR_FORMAT depth_format = selectDepthFormat(driver);

	// The pack was preloaded by Game before scene objects were created, so no
	// shader rebuild happens after they cache material IDs.
	auto *shader_pack = shaderpack::getPreloaded();

	// G-buffer is opt-in: allocate the extra targets only when a pass samples
	// normal/light/material and the driver can provide MRT with a GLSL
	// version that has fragment output declarations.
	const char *gbuffer_reason = gbufferUnsupportedReason(driver);
	if (gbuffer_reason) {
		warningstream << "Shader pack \"" << shader_pack->getName() << "\": "
				<< gbuffer_reason << "; using the scene color instead"
				<< std::endl;
	}
	const bool gbuffer_enabled = shader_pack && shaderpack::wantsGbuffer() &&
			!gbuffer_reason;

	verbosestream << "addPostProcessing(): color = "
		<< video::ColorFormatName(color_format) << ", depth = "
		<< video::ColorFormatName(depth_format) << std::endl;

	// init post-processing buffer
	static const u8 TEXTURE_COLOR = 0;
	static const u8 TEXTURE_DEPTH = 1;
	static const u8 TEXTURE_BLOOM = 2;
	static const u8 TEXTURE_EXPOSURE_1 = 3;
	static const u8 TEXTURE_EXPOSURE_2 = 4;
	static const u8 TEXTURE_FXAA = 5;
	static const u8 TEXTURE_VOLUME = 6;

	static const u8 TEXTURE_MSAA_COLOR = 7;
	static const u8 TEXTURE_MSAA_DEPTH = 8;

	static const u8 TEXTURE_SCALE_DOWN = 10;
	static const u8 TEXTURE_SCALE_UP = 20;

	// The built-in chain uses slots 0 .. TEXTURE_SCALE_UP + MIPMAP_LEVELS - 1.
	// Shader pack slots (shaderpack.h) must remain above that range; checked
	// by the static_assert below MIPMAP_LEVELS.

	// because bloom_format is floating point
	const bool bloom_available = driver->queryFeature(video::EVDF_RENDER_TO_FLOAT_TEXTURE);
	const bool enable_bloom = g_settings->getBool("enable_bloom") && bloom_available;
	const bool enable_volumetric_light = g_settings->getBool("enable_volumetric_lighting") && enable_bloom;
	const bool enable_auto_exposure = g_settings->getBool("enable_auto_exposure") && bloom_available;
	if (g_settings->getBool("enable_bloom") && !bloom_available) {
		warningstream << "Ignoring configured bloom since it's not supported by "
			"the current video driver." << std::endl;
	}
	if (g_settings->getBool("enable_auto_exposure") && !bloom_available) {
		warningstream << "Ignoring configured auto exposure since it's not supported by "
			"the current video driver." << std::endl;
	}

	verbosestream << "addPostProcessing(): bloom = "
		<< enable_bloom << (enable_volumetric_light ? " + volumetric" : "")
		<< ", exposure = " << enable_auto_exposure << std::endl;

	const std::string antialiasing = g_settings->get("antialiasing");
	const u16 antialiasing_scale = MYMAX(2, g_settings->getU16("fsaa"));

	// This code only deals with MSAA in combination with post-processing. MSAA without
	// post-processing works via a flag at OpenGL context creation instead.
	// To make MSAA work with post-processing, we need multisample texture support,
	// which has higher OpenGL (ES) version requirements.
	// Note: This is not about renderbuffer objects, but about textures,
	// since that's what we use and what Irrlicht allows us to use.

	const bool msaa_available = driver->queryFeature(video::EVDF_TEXTURE_MULTISAMPLE);
	bool enable_msaa = antialiasing == "fsaa" && msaa_available;
	if (antialiasing == "fsaa" && !msaa_available) {
		warningstream << "Ignoring configured FSAA since it's not supported in "
			"combination with post-processing by the current video driver." << std::endl;
	}

	bool enable_ssaa = antialiasing == "ssaa";
	const bool enable_fxaa = g_settings->getBool("fxaa");

	// The MSAA resolve step only covers the color+depth attachments. Combining
	// it with the G-buffer would leave the normal/light/material attachments
	// unresolved (or force an expensive multi-attachment resolve), so for
	// Phase 2A the G-buffer path takes precedence and MSAA/SSAA are disabled
	// for this pack. A clear warning is better than silently corrupting the
	// G-buffer data.
	if (gbuffer_enabled && (enable_msaa || enable_ssaa)) {
		warningstream << "Shader pack \"" << shader_pack->getName()
			<< "\": the G-buffer requires the full-resolution MRT target; "
			<< "disabling MSAA/SSAA for this pack" << std::endl;
		enable_msaa = false;
		enable_ssaa = false;
	}

	verbosestream << "addPostProcessing(): AA = "
		<< (enable_msaa ? "msaa" : enable_ssaa ? "ssaa" : "none")
		<< " " << antialiasing_scale << "x" << (enable_fxaa ? " + fxaa" : "") << std::endl;

	// Super-sampling is simply rendering into a larger texture.
	// Downscaling is done by the final step when rendering to the screen.
	if (enable_ssaa) {
		scale *= antialiasing_scale;
	}

	if (enable_msaa) {
		buffer->setTexture(TEXTURE_MSAA_COLOR, scale, "3d_render_msaa", color_format, false, antialiasing_scale);
		buffer->setTexture(TEXTURE_MSAA_DEPTH, scale, "3d_depthmap_msaa", depth_format, false, antialiasing_scale);
	}

	buffer->setTexture(TEXTURE_COLOR, scale, "3d_render", color_format);
	buffer->setTexture(TEXTURE_EXPOSURE_1, core::dimension2du(1,1), "exposure_1", color_format, /*clear:*/ true);
	buffer->setTexture(TEXTURE_EXPOSURE_2, core::dimension2du(1,1), "exposure_2", color_format, /*clear:*/ true);
	buffer->setTexture(TEXTURE_DEPTH, scale, "3d_depthmap", depth_format);

	// Scene G-buffer attachments, allocated only when the pack samples them.
	if (gbuffer_enabled) {
		buffer->setTexture(shaderpack::TEXTURE_GBUFFER_NORMAL, scale,
				"shaderpack_gbuffer_normal", selectGbufferNormalFormat(driver));
		buffer->setTexture(shaderpack::TEXTURE_GBUFFER_LIGHT, scale,
				"shaderpack_gbuffer_light",
				selectGbufferAuxFormat(driver, color_format));
		buffer->setTexture(shaderpack::TEXTURE_GBUFFER_MATERIAL, scale,
				"shaderpack_gbuffer_material",
				selectGbufferAuxFormat(driver, color_format));
	}

	// attach buffer to the previous step
	if (enable_msaa) {
		TextureBufferOutput *msaa = pipeline->createOwned<TextureBufferOutput>(buffer, std::vector<u8> { TEXTURE_MSAA_COLOR }, TEXTURE_MSAA_DEPTH);
		previousStep->setRenderTarget(msaa);
		TextureBufferOutput *normal = pipeline->createOwned<TextureBufferOutput>(buffer, std::vector<u8> { TEXTURE_COLOR }, TEXTURE_DEPTH);
		pipeline->addStep<ResolveMSAAStep>(msaa, normal);
	} else if (gbuffer_enabled) {
		previousStep->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(
				buffer, std::vector<u8> { TEXTURE_COLOR,
					shaderpack::TEXTURE_GBUFFER_NORMAL,
					shaderpack::TEXTURE_GBUFFER_LIGHT,
					shaderpack::TEXTURE_GBUFFER_MATERIAL },
				TEXTURE_DEPTH));
	} else {
		previousStep->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, std::vector<u8> { TEXTURE_COLOR }, TEXTURE_DEPTH));
	}

	// shared variables
	u32 shader_id;

	// Number of mipmap levels of the bloom downsampling texture
	// (this affects the bloom strength, so don't blindly change it)
	const u8 MIPMAP_LEVELS = 4;

	// The shader pack slots are chosen outside the built-in range. Keep this in
	// sync with the constants in shaderpack.h.
	static_assert(TEXTURE_SCALE_UP + MIPMAP_LEVELS - 1 <
			shaderpack::TEXTURE_SCENE,
			"built-in post-processing texture slots collide with shader pack "
			"slots");
	static_assert(shaderpack::TEXTURE_DEPTH == TEXTURE_DEPTH,
			"shader pack depth slot must match the built-in depth slot");
	static_assert(shaderpack::TEXTURE_SCENE != shaderpack::TEXTURE_PING_A &&
			shaderpack::TEXTURE_SCENE != shaderpack::TEXTURE_PING_B &&
			shaderpack::TEXTURE_PING_A != shaderpack::TEXTURE_PING_B,
			"shader pack texture slots must be distinct");
	static_assert(TEXTURE_SCALE_UP + MIPMAP_LEVELS - 1 <
			shaderpack::TEXTURE_BUFFER_BASE,
			"built-in post-processing slots collide with named buffer slots");
	static_assert(shaderpack::TEXTURE_BUFFER_BASE + shaderpack::MAX_NAMED_BUFFERS - 1
			< shaderpack::TEXTURE_HISTORY_BASE,
			"named buffer current slots overlap the history slots");

	// color_format can be a normalized integer format, but bloom requires
	// values outside of [0,1] so this needs to be a different one.
	const auto bloom_format = video::ECF_A16B16G16R16F;

	// post-processing stage

	u8 source = TEXTURE_COLOR;

	// common downsampling step for bloom or autoexposure
	if (enable_bloom || enable_auto_exposure) {

		v2f downscale = scale * 0.5f;
		for (u8 i = 0; i < MIPMAP_LEVELS; i++) {
			buffer->setTexture(TEXTURE_SCALE_DOWN + i, downscale, std::string("downsample") + std::to_string(i), bloom_format);
			if (enable_bloom)
				buffer->setTexture(TEXTURE_SCALE_UP + i, downscale, std::string("upsample") + std::to_string(i), bloom_format);
			downscale *= 0.5f;
		}

		if (enable_bloom) {
			buffer->setTexture(TEXTURE_BLOOM, scale, "bloom", bloom_format);

			// get bright spots
			u32 shader_id = client->getShaderSource()->getShaderRaw("extract_bloom");
			RenderStep *extract_bloom = pipeline->addStep<PostProcessingStep>(shader_id, std::vector<u8> { source, TEXTURE_EXPOSURE_1 });
			extract_bloom->setRenderSource(buffer);
			extract_bloom->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, TEXTURE_BLOOM));
			source = TEXTURE_BLOOM;
		}

		u8 downsample_start = 0;
		if (enable_volumetric_light) {
			// The volumetric pass is expensive (a raymarch per target pixel)
			// and its output only reaches the screen through the blur of the
			// bloom chain, whose first target is half resolution anyway. So
			// with performance_tradeoffs enabled, render it directly into the
			// first downsample target and skip the then-redundant first
			// bloom_downsample step.
			const bool half_res = g_settings->getFlag("performance_tradeoffs");

			shader_id = client->getShaderSource()->getShaderRaw("volumetric_light");
			auto volume = pipeline->addStep<PostProcessingStep>(shader_id, std::vector<u8> { source, TEXTURE_DEPTH });
			volume->setRenderSource(buffer);
			if (half_res) {
				// Only the color input is minified; depth stays unfiltered
				// because the shader does exact comparisons against 1.0.
				volume->setBilinearFilter(0, true);
				volume->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, TEXTURE_SCALE_DOWN));
				source = TEXTURE_SCALE_DOWN;
				downsample_start = 1;
			} else {
				buffer->setTexture(TEXTURE_VOLUME, scale, "volume", bloom_format);
				volume->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, TEXTURE_VOLUME));
				source = TEXTURE_VOLUME;
			}
		}

		// downsample
		shader_id = client->getShaderSource()->getShaderRaw("bloom_downsample");
		for (u8 i = downsample_start; i < MIPMAP_LEVELS; i++) {
			auto step = pipeline->addStep<PostProcessingStep>(shader_id, std::vector<u8> { source });
			step->setRenderSource(buffer);
			step->setBilinearFilter(0, true);
			step->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, TEXTURE_SCALE_DOWN + i));
			source = TEXTURE_SCALE_DOWN + i;
		}
	}

	// Bloom pt 2
	if (enable_bloom) {
		// upsample
		shader_id = client->getShaderSource()->getShaderRaw("bloom_upsample");
		for (u8 i = MIPMAP_LEVELS - 1; i > 0; i--) {
			auto step = pipeline->addStep<PostProcessingStep>(shader_id, std::vector<u8> { u8(TEXTURE_SCALE_DOWN + i - 1), source });
			step->setRenderSource(buffer);
			step->setBilinearFilter(0, true);
			step->setBilinearFilter(1, true);
			step->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, u8(TEXTURE_SCALE_UP + i - 1)));
			source = TEXTURE_SCALE_UP + i - 1;
		}
	}

	// Dynamic Exposure pt2
	if (enable_auto_exposure) {
		shader_id = client->getShaderSource()->getShaderRaw("update_exposure");
		auto update_exposure = pipeline->addStep<PostProcessingStep>(shader_id, std::vector<u8> { TEXTURE_EXPOSURE_1, u8(TEXTURE_SCALE_DOWN + MIPMAP_LEVELS - 1) });
		update_exposure->setBilinearFilter(1, true);
		update_exposure->setRenderSource(buffer);
		update_exposure->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, TEXTURE_EXPOSURE_2));
	}

	// FXAA
	u8 final_stage_source = TEXTURE_COLOR;

	if (enable_fxaa) {
		final_stage_source = TEXTURE_FXAA;

		buffer->setTexture(TEXTURE_FXAA, scale, "fxaa", color_format);
		shader_id = client->getShaderSource()->getShaderRaw("fxaa");
		PostProcessingStep *effect = pipeline->createOwned<PostProcessingStep>(shader_id, std::vector<u8> { TEXTURE_COLOR });
		pipeline->addStep(effect);
		effect->setBilinearFilter(0, true);
		effect->setRenderSource(buffer);
		effect->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(buffer, TEXTURE_FXAA));
	}

	// final merge
	shader_id = client->getShaderSource()->getShaderRaw("second_stage");
	PostProcessingStep *effect = pipeline->createOwned<PostProcessingStep>(shader_id, std::vector<u8> { final_stage_source, TEXTURE_SCALE_UP, TEXTURE_EXPOSURE_2 });
	pipeline->addStep(effect);
	if (enable_ssaa)
		effect->setBilinearFilter(0, true);
	effect->setBilinearFilter(1, true);
	effect->setRenderSource(buffer);

	if (enable_auto_exposure) {
		pipeline->addStep<SwapTexturesStep>(buffer, TEXTURE_EXPOSURE_1, TEXTURE_EXPOSURE_2);
	}

	RenderStep *last_step = effect;

	if (shader_pack && shader_pack->hasPostPasses()) {
		// Render the built-in final output into a dedicated texture so pack
		// passes can use it as the immutable `original` input, then chain the
		// pack passes after it. Material-only packs leave the final step
		// untouched so the built-in image still goes to the screen.
		effect->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(
				buffer, shaderpack::TEXTURE_SCENE));
		// The last pack pass can render straight into the pipeline output
		// (usually the screen) instead of an unused ping-pong texture.
		RenderStep *pack_last = shader_pack->appendPasses(pipeline, buffer,
				shaderpack::TEXTURE_SCENE, scale, client,
				pipeline->getOutput());
		if (pack_last)
			last_step = pack_last;
	}

	return last_step;
}

RenderStep *addShaderPackOnly(RenderPipeline *pipeline, RenderStep *previousStep,
		v2f scale, Client *client, TextureBuffer *shared_buffer)
{
	// The pack was preloaded by Game before scene objects were created. A
	// material-only pack needs no render target here: the built-in step keeps
	// drawing to the screen.
	auto *shader_pack = shaderpack::getPreloaded();
	if (!shader_pack || !shader_pack->hasPostPasses())
		return previousStep;

	// AA settings are handled by addPostProcessing() only. In pack-only mode the
	// 3D scene is rendered into a plain offscreen texture, so MSAA/SSAA and
	// FXAA are silently skipped; tell the user instead.
	const std::string antialiasing = g_settings->get("antialiasing");
	const bool fxaa = g_settings->getBool("fxaa");
	if (antialiasing == "fsaa" || antialiasing == "ssaa" || fxaa) {
		warningstream << "Shader pack \"" << shader_pack->getName()
			<< "\": shader-pack-only rendering does not apply ";
		bool need_comma = false;
		if (antialiasing == "fsaa") {
			warningstream << "FSAA";
			need_comma = true;
		} else if (antialiasing == "ssaa") {
			warningstream << "SSAA";
			need_comma = true;
		}
		if (fxaa) {
			if (need_comma)
				warningstream << " or ";
			warningstream << "FXAA";
		}
		warningstream << " because enable_post_processing is disabled"
			<< std::endl;
	}

	video::IVideoDriver *driver = client->getSceneManager()->getVideoDriver();
	if (!driver)
		return previousStep;

	// G-buffer is opt-in and needs MRT; fall back to the plain color target
	// with a warning when the driver cannot provide it.
	const char *gbuffer_reason = gbufferUnsupportedReason(driver);
	if (gbuffer_reason) {
		warningstream << "Shader pack \"" << shader_pack->getName() << "\": "
				<< gbuffer_reason << "; using the scene color instead"
				<< std::endl;
	}
	const bool gbuffer_enabled = shaderpack::wantsGbuffer() && !gbuffer_reason;

	const video::ECOLOR_FORMAT color_format = selectColorFormat(driver);
	const video::ECOLOR_FORMAT depth_format = selectDepthFormat(driver);

	TextureBuffer *buffer = shared_buffer ? shared_buffer :
			pipeline->createOwned<TextureBuffer>();
	buffer->setTexture(shaderpack::TEXTURE_SCENE, scale, "shaderpack_scene", color_format);
	buffer->setTexture(shaderpack::TEXTURE_DEPTH, scale, "shaderpack_depth", depth_format);

	if (gbuffer_enabled) {
		buffer->setTexture(shaderpack::TEXTURE_GBUFFER_NORMAL, scale,
				"shaderpack_gbuffer_normal", selectGbufferNormalFormat(driver));
		buffer->setTexture(shaderpack::TEXTURE_GBUFFER_LIGHT, scale,
				"shaderpack_gbuffer_light",
				selectGbufferAuxFormat(driver, color_format));
		buffer->setTexture(shaderpack::TEXTURE_GBUFFER_MATERIAL, scale,
				"shaderpack_gbuffer_material",
				selectGbufferAuxFormat(driver, color_format));
		previousStep->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(
				buffer, std::vector<u8> { shaderpack::TEXTURE_SCENE,
					shaderpack::TEXTURE_GBUFFER_NORMAL,
					shaderpack::TEXTURE_GBUFFER_LIGHT,
					shaderpack::TEXTURE_GBUFFER_MATERIAL },
				shaderpack::TEXTURE_DEPTH));
	} else {
		previousStep->setRenderTarget(pipeline->createOwned<TextureBufferOutput>(
				buffer, std::vector<u8> { shaderpack::TEXTURE_SCENE },
				shaderpack::TEXTURE_DEPTH));
	}

	RenderStep *last_step = shader_pack->appendPasses(pipeline, buffer,
			shaderpack::TEXTURE_SCENE, scale, client, pipeline->getOutput());
	return last_step ? last_step : previousStep;
}

void ResolveMSAAStep::run(PipelineContext &context)
{
	context.device->getVideoDriver()->blitRenderTarget(msaa_fbo->getIrrRenderTarget(context),
			target_fbo->getIrrRenderTarget(context));
}
