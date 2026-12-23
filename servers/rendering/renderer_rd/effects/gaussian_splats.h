/**************************************************************************/
/*  gaussian_splats.h                                                     */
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

#pragma once

#include "servers/rendering/renderer_rd/effects/sort_effects.h"
#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_composite.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_project.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_raster.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"

#define RB_SCOPE_GAUSSIAN_SPLATS SNAME("gaussian_splats")

namespace RendererRD {

// Renders every visible splat cloud together, so that overlapping ones are sorted correctly:
// projection and sorting run in compute, then the splats are drawn as quads to an offscreen buffer
// tested against scene depth, which is finally blended over the scene.
class GaussianSplats {
	// Projection dispatches one thread per splat in groups of 256, up to the guaranteed limit of
	// 65535 groups. This also keeps indices exact in the sort buffer, which stores them as floats.
	static constexpr uint32_t MAX_SPLATS = 65535 * 256;

	enum RasterMode {
		RASTER_MODE_DEPTH_ATTACHMENT,
		RASTER_MODE_DEPTH_TEXTURE, // With MSAA, the resolved depth can't be used as an attachment.
		RASTER_MODE_MAX
	};

	struct ProjectPushConstant {
		float model_view[12];
		float camera_position[3];
		uint32_t splat_count;
		uint32_t output_offset;
		uint32_t sh_degree;
		uint32_t sh_stride;
		uint32_t pad;
	};

	struct ViewUBO {
		float projection[16];
		float half_size[2];
		float pad[2];
	};

	// Per-viewport buffers, sized for the splats visible in it.
	class ViewBuffers : public RenderBufferCustomDataRD {
		GDCLASS(ViewBuffers, RenderBufferCustomDataRD);

	public:
		uint32_t capacity = 0;
		RID projected_buffer;
		RID sort_buffer;
		RID draw_arguments_buffer;
		RID view_uniform_buffer;

		void ensure_capacity(uint32_t p_splat_count);

		virtual void configure(RenderSceneBuffersRD *p_render_buffers) override {}
		virtual void free_data() override;

		~ViewBuffers();
	};

	struct {
		GaussianSplatProjectShaderRD shader;
		RID shader_version;
		RID pipeline;
	} project;

	struct {
		GaussianSplatRasterShaderRD shader;
		RID shader_version;
		PipelineCacheRD pipelines[RASTER_MODE_MAX];
	} raster;

	struct {
		GaussianSplatCompositeShaderRD shader;
		RID shader_version;
		PipelineCacheRD pipeline;
	} composite;

	SortEffects sort_effects;

	void _composite(RID p_source_color, RID p_dest_framebuffer);

public:
	// The resolved framebuffer is optional, and gets the same result as the destination.
	void render(Ref<RenderSceneBuffersRD> p_render_buffers, const RenderSceneDataRD *p_scene_data, const PagedArray<RID> &p_instances, RID p_dest_framebuffer, RID p_resolved_framebuffer);

	GaussianSplats();
	~GaussianSplats();
};

} // namespace RendererRD
