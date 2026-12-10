// Luanti
// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2010-2013 celeron55, Perttu Ahola <celeron55@gmail.com>
// Copyright (C) 2017 numzero, Lobachevskiy Vitaliy <numzer0@yandex.ru>

#pragma once
#include "pipeline.h"

/**
 *  Step to apply post-processing filter to the rendered image
 */
class PostProcessingStep : public RenderStep
{
public:
	/**
	 * Construct a new PostProcessingStep object
	 *
	 * @param shader_id ID of the shader in IShaderSource
	 * @param texture_map Map of textures to be chosen from the render source
	 */
	PostProcessingStep(u32 shader_id, const std::vector<u8> &texture_map);


	void setRenderSource(RenderSource *source) override;
	void setRenderTarget(RenderTarget *target) override;
	void reset(PipelineContext &context) override;
	void run(PipelineContext &context) override;

	/**
	 * Configure bilinear filtering for a specific texture layer
	 *
	 * @param index Index of the texture layer
	 * @param value true to enable the bilinear filter, false to disable
	 */
	void setBilinearFilter(u8 index, bool value);

	/**
	 * Configure the texture wrap mode for a specific texture layer.
	 *
	 * @param index Index of the texture layer
	 * @param repeat true for repeat, false for clamp-to-edge
	 */
	void setTextureWrap(u8 index, bool repeat);

	/**
	 * Bind an additional pack texture to one of the texture units after the
	 * regular inputs (unit = input count + index).
	 *
	 * The texture pointer is owned by the video driver. A null pointer leaves
	 * the unit unbound, which lets a failed texture load degrade to sampling
	 * an unbound texture instead of breaking the pass.
	 *
	 * @param index Index among the extra textures, starting at 0
	 * @param texture Texture loaded through IVideoDriver::getTexture()
	 * @param linear true for linear filtering, false for nearest
	 * @param repeat true for repeat wrapping, false for clamp-to-edge
	 */
	void setExtraTexture(u8 index, video::ITexture *texture, bool linear,
			bool repeat);

	/// Set the depth comparison function (ECFN_DISABLED turns the test off).
	void setZBuffer(video::E_COMPARISON_FUNC value);
	/// Set depth writing (EZW_OFF disables it).
	void setZWriteEnable(video::E_ZWRITE value);
	/// Set front/back face culling. Both false disables culling.
	void setCull(bool backface, bool frontface);
	/**
	 * Configure blending for the pass shader material.
	 *
	 * @param enabled false disables blending
	 * @param additive true for src*1 + dst*1, false for standard src-alpha
	 */
	void setBlendMode(bool enabled, bool additive);

private:
	u32 shader_id;
	std::vector<u8> texture_map;
	// Extra pack textures bound after the inputs. Index 0 maps to texture
	// unit texture_map.size().
	std::vector<video::ITexture *> extra_textures;
	// Per-layer filter/wrap settings. Indexed by the absolute texture unit, so
	// configureMaterial() can reapply them without losing input settings when
	// an extra layer is added.
	std::vector<bool> layer_linear;
	std::vector<bool> layer_repeat;
	RenderSource *source { nullptr };
	RenderTarget *target { nullptr };
	video::SMaterial material;

	void configureMaterial();
};


class ResolveMSAAStep : public TrivialRenderStep
{
public:
	ResolveMSAAStep(TextureBufferOutput *_msaa_fbo, TextureBufferOutput *_target_fbo) :
			msaa_fbo(_msaa_fbo), target_fbo(_target_fbo) {};
	void run(PipelineContext &context) override;

private:
	TextureBufferOutput *msaa_fbo;
	TextureBufferOutput *target_fbo;
};


/**
 * Build the built-in post-processing chain and append the pack passes.
 *
 * @param shared_buffer buffer created by the caller when the pack has pre-3D
 *        passes (they must write into the same slots the post passes read).
 *        When nullptr a new buffer is created by this function.
 */
RenderStep *addPostProcessing(RenderPipeline *pipeline, RenderStep *previousStep,
		v2f scale, Client *client, TextureBuffer *shared_buffer = nullptr);

/**
 * Minimal pipeline for a shader pack when built-in post-processing is disabled.
 * Renders the 3D scene into a texture and runs only the pack passes.
 *
 * A material-only pack (no passes) applies its nodes shader hook and returns
 * @p previousStep without creating any render target.
 *
 * @param shared_buffer buffer created by the caller for pre-3D passes; when
 *        nullptr a new buffer is created by this function.
 */
RenderStep *addShaderPackOnly(RenderPipeline *pipeline, RenderStep *previousStep,
		v2f scale, Client *client, TextureBuffer *shared_buffer = nullptr);
