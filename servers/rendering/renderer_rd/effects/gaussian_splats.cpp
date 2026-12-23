/**************************************************************************/
/*  gaussian_splats.cpp                                                   */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "gaussian_splats.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/gaussian_splat_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

void GaussianSplats::ViewBuffers::ensure_capacity(uint32_t p_splat_count) {
	if (view_uniform_buffer.is_null()) {
		view_uniform_buffer = RD::get_singleton()->uniform_buffer_create(sizeof(ViewUBO));
		draw_arguments_buffer = RD::get_singleton()->storage_buffer_create(sizeof(uint32_t) * 4, Vector<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}

	if (p_splat_count <= capacity) {
		return;
	}

	if (projected_buffer.is_valid()) {
		RD::get_singleton()->free_rid(projected_buffer);
	}
	if (sort_buffer.is_valid()) {
		RD::get_singleton()->free_rid(sort_buffer);
	}

	// Leave some headroom, so that clouds coming into view one by one don't reallocate every time.
	capacity = MIN(p_splat_count + p_splat_count / 4, MAX_SPLATS);
	projected_buffer = RD::get_singleton()->storage_buffer_create(capacity * sizeof(float) * 12);
	sort_buffer = RD::get_singleton()->storage_buffer_create(capacity * sizeof(float) * 2);
}

void GaussianSplats::ViewBuffers::free_data() {
	for (RID *buffer : { &projected_buffer, &sort_buffer, &draw_arguments_buffer, &view_uniform_buffer }) {
		if (buffer->is_valid()) {
			RD::get_singleton()->free_rid(*buffer);
			*buffer = RID();
		}
	}
	capacity = 0;
}

GaussianSplats::ViewBuffers::~ViewBuffers() {
	free_data();
}

void GaussianSplats::_composite(RID p_source_color, RID p_dest_framebuffer) {
	RID shader = composite.shader.version_get_shader(composite.shader_version, 0);
	ERR_FAIL_COND(shader.is_null());

	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RD::Uniform u_source_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_source_color }));

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(p_dest_framebuffer);
	RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, composite.pipeline.get_render_pipeline(RD::INVALID_ID, RD::get_singleton()->framebuffer_get_format(p_dest_framebuffer)));
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_source_color), 0);
	RD::get_singleton()->draw_list_draw(draw_list, false, 1u, 3u);
	RD::get_singleton()->draw_list_end();
}

void GaussianSplats::render(Ref<RenderSceneBuffersRD> p_render_buffers, const RenderSceneDataRD *p_scene_data, const PagedArray<RID> &p_instances, RID p_dest_framebuffer, RID p_resolved_framebuffer) {
	if (p_render_buffers->get_view_count() > 1) {
		WARN_PRINT_ONCE("Gaussian splats are not supported in viewports with multiple views yet.");
		return;
	}

	GaussianSplatStorage *storage = GaussianSplatStorage::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(storage);
	ERR_FAIL_NULL(uniform_set_cache);

	struct Batch {
		const GaussianSplatStorage::GaussianSplat *gaussian_splat = nullptr;
		Transform3D model_view;
		uint32_t offset = 0;
	};

	const Transform3D view_transform = p_scene_data->cam_transform.affine_inverse();

	LocalVector<Batch> batches;
	uint32_t total_count = 0;
	for (uint64_t i = 0; i < p_instances.size(); i++) {
		const GaussianSplatStorage::Instance *instance = storage->get_instance(p_instances[i]);
		ERR_CONTINUE(!instance);
		const GaussianSplatStorage::GaussianSplat *gaussian_splat = storage->get_gaussian_splat(instance->gaussian_splat);
		if (!gaussian_splat || gaussian_splat->count == 0) {
			continue;
		}

		Batch batch;
		batch.gaussian_splat = gaussian_splat;
		batch.model_view = view_transform * instance->transform;
		batch.offset = total_count;
		if (batch.model_view.basis.determinant() == 0.0) {
			continue; // Scaled down to nothing.
		}

		if (gaussian_splat->count > MAX_SPLATS - total_count) {
			WARN_PRINT_ONCE(vformat("Too many Gaussian splats in view, only %d can be rendered at once. Some will be missing.", MAX_SPLATS));
			continue;
		}

		total_count += gaussian_splat->count;
		batches.push_back(batch);
	}

	if (batches.is_empty()) {
		return;
	}

	RD::get_singleton()->draw_command_begin_label("Gaussian Splats");

	Ref<ViewBuffers> buffers;
	if (p_render_buffers->has_custom_data(RB_SCOPE_GAUSSIAN_SPLATS)) {
		buffers = p_render_buffers->get_custom_data(RB_SCOPE_GAUSSIAN_SPLATS);
	} else {
		buffers.instantiate();
		p_render_buffers->set_custom_data(RB_SCOPE_GAUSSIAN_SPLATS, buffers);
	}
	buffers->ensure_capacity(total_count);

	const Size2i size = p_render_buffers->get_internal_size();

	ViewUBO view_ubo = {};
	MaterialStorage::store_camera(p_scene_data->get_cam_projection(), view_ubo.projection);
	view_ubo.half_size[0] = size.width * 0.5f;
	view_ubo.half_size[1] = size.height * 0.5f;
	RD::get_singleton()->buffer_update(buffers->view_uniform_buffer, 0, sizeof(ViewUBO), &view_ubo);

	// The projection shader increases the vertex count for each visible splat.
	const uint32_t draw_arguments[4] = { 0, 1, 0, 0 };
	RD::get_singleton()->buffer_update(buffers->draw_arguments_buffer, 0, sizeof(draw_arguments), draw_arguments);

	RID project_shader = project.shader.version_get_shader(project.shader_version, 0);
	ERR_FAIL_COND(project_shader.is_null());

	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->projected_buffer);
	RD::Uniform u_draw_arguments(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->draw_arguments_buffer);
	RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, buffers->view_uniform_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->sort_buffer);
	RID sort_uniform_set = uniform_set_cache->get_cache(project_shader, 1, u_sort);

	// Project.

	RENDER_TIMESTAMP("> Gaussian Splats");
	RENDER_TIMESTAMP("Project Splats");

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, project.pipeline);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(project_shader, 0, u_projected, u_draw_arguments, u_view), 0);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, sort_uniform_set, 1);

	for (const Batch &batch : batches) {
		RD::Uniform u_splats(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, batch.gaussian_splat->splat_buffer);
		RD::Uniform u_sh(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, batch.gaussian_splat->sh_buffer);

		const Vector3 camera_position = batch.model_view.affine_inverse().origin;

		ProjectPushConstant push_constant = {};
		MaterialStorage::store_transform_transposed_3x4(batch.model_view, push_constant.model_view);
		push_constant.camera_position[0] = camera_position.x;
		push_constant.camera_position[1] = camera_position.y;
		push_constant.camera_position[2] = camera_position.z;
		push_constant.splat_count = batch.gaussian_splat->count;
		push_constant.output_offset = batch.offset;
		push_constant.sh_degree = batch.gaussian_splat->sh_degree;
		push_constant.sh_stride = RendererGaussianSplatStorage::get_sh_stride(batch.gaussian_splat->sh_degree) / sizeof(uint32_t);

		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(project_shader, 2, u_splats, u_sh), 2);
		RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ProjectPushConstant));
		RD::get_singleton()->compute_list_dispatch_threads(compute_list, batch.gaussian_splat->count, 1, 1);
	}

	RD::get_singleton()->compute_list_end();

	// Sort.

	RENDER_TIMESTAMP("Sort Splats");
	sort_effects.sort_buffer(sort_uniform_set, total_count);

	// Draw.

	RENDER_TIMESTAMP("Draw Splats");

	if (!p_render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_COLOR)) {
		p_render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_COLOR, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	}
	RID color = p_render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_COLOR);
	RID depth = p_render_buffers->get_depth_texture();

	const bool use_depth_texture = p_render_buffers->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED;
	const RasterMode raster_mode = use_depth_texture ? RASTER_MODE_DEPTH_TEXTURE : RASTER_MODE_DEPTH_ATTACHMENT;
	RID raster_shader = raster.shader.version_get_shader(raster.shader_version, raster_mode);
	ERR_FAIL_COND(raster_shader.is_null());

	RID framebuffer = use_depth_texture ? FramebufferCacheRD::get_singleton()->get_cache(color) : FramebufferCacheRD::get_singleton()->get_cache(color, depth);
	RD::Uniform u_raster_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->sort_buffer);

	RD::DrawListID draw_list = RD::get_singleton()->draw_list_begin(framebuffer, RD::DRAW_CLEAR_COLOR_0, Vector<Color>({ Color(0, 0, 0, 0) }));
	RD::get_singleton()->draw_list_bind_render_pipeline(draw_list, raster.pipelines[raster_mode].get_render_pipeline(RD::INVALID_ID, RD::get_singleton()->framebuffer_get_format(framebuffer)));
	RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(raster_shader, 0, u_projected, u_raster_sort), 0);
	if (use_depth_texture) {
		RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
		RD::Uniform u_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, depth }));
		RD::get_singleton()->draw_list_bind_uniform_set(draw_list, uniform_set_cache->get_cache(raster_shader, 1, u_depth), 1);
	}
	RD::get_singleton()->draw_list_draw_indirect(draw_list, false, buffers->draw_arguments_buffer);
	RD::get_singleton()->draw_list_end();

	// Composite.

	RENDER_TIMESTAMP("Composite Splats");
	_composite(color, p_dest_framebuffer);
	if (p_resolved_framebuffer.is_valid()) {
		_composite(color, p_resolved_framebuffer);
	}

	RENDER_TIMESTAMP("< Gaussian Splats");
	RD::get_singleton()->draw_command_end_label();
}

GaussianSplats::GaussianSplats() {
	Vector<String> default_mode;
	default_mode.push_back("");

	project.shader.initialize(default_mode);
	project.shader_version = project.shader.version_create();
	project.pipeline = RD::get_singleton()->compute_pipeline_create(project.shader.version_get_shader(project.shader_version, 0));

	// Colors have premultiplied alpha, both for the splats and for the final result.
	RD::PipelineColorBlendState::Attachment blend_attachment;
	blend_attachment.enable_blend = true;
	blend_attachment.src_color_blend_factor = RD::BLEND_FACTOR_ONE;
	blend_attachment.dst_color_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend_attachment.color_blend_op = RD::BLEND_OP_ADD;
	blend_attachment.src_alpha_blend_factor = RD::BLEND_FACTOR_ONE;
	blend_attachment.dst_alpha_blend_factor = RD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend_attachment.alpha_blend_op = RD::BLEND_OP_ADD;
	RD::PipelineColorBlendState blend_state;
	blend_state.attachments.push_back(blend_attachment);

	Vector<String> raster_modes;
	raster_modes.push_back("");
	raster_modes.push_back("\n#define USE_DEPTH_TEXTURE\n");

	raster.shader.initialize(raster_modes);
	raster.shader_version = raster.shader.version_create();
	for (int i = 0; i < RASTER_MODE_MAX; i++) {
		RD::PipelineDepthStencilState depth_stencil_state;
		if (i == RASTER_MODE_DEPTH_ATTACHMENT) {
			depth_stencil_state.enable_depth_test = true;
			depth_stencil_state.enable_depth_write = false;
			depth_stencil_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
		}
		raster.pipelines[i].setup(raster.shader.version_get_shader(raster.shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), depth_stencil_state, blend_state, 0);
	}

	composite.shader.initialize(default_mode);
	composite.shader_version = composite.shader.version_create();
	composite.pipeline.setup(composite.shader.version_get_shader(composite.shader_version, 0), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), blend_state, 0);
}

GaussianSplats::~GaussianSplats() {
	project.shader.version_free(project.shader_version);
	raster.shader.version_free(raster.shader_version);
	composite.shader.version_free(composite.shader_version);
}
