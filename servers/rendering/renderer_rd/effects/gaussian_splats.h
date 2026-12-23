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

#include "servers/rendering/renderer_rd/pipeline_cache_rd.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_bin.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_composite.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_project.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_raster.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_sort.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_buffers_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"

#define RB_SCOPE_GAUSSIAN_SPLATS SNAME("gaussian_splats")

namespace RendererRD {

// Renders every visible splat cloud together, so that overlapping ones are sorted correctly.
//
// Splats are drawn in compute rather than as blended quads. Captures commonly have hundreds of them on
// top of each other, and going from front to back allows to skip everything behind an opaque surface:
// - The splats of all clouds are projected, keeping only visible ones.
// - Visible splats are sorted by depth.
// - They are listed in each of the screen bins they overlap, in order.
// - Each tile goes through the list of its bin until all of its pixels are opaque.
// - The result is blended over the scene.
class GaussianSplats {
	// Projection dispatches one thread per splat in groups of 256, up to the guaranteed limit of
	// 65535 groups.
	static constexpr uint32_t MAX_SPLATS = 65535 * 256;

	// These must match gaussian_splat_inc.glsl.
	static constexpr uint32_t TILE_SIZE = 16;
	static constexpr uint32_t CHUNK_SIZE = 128;
	static constexpr uint32_t MAX_BINS = 512;
	static constexpr uint32_t MAX_CHUNKS = 65535;
	// These must match gaussian_splat_bin.glsl and gaussian_splat_sort.glsl.
	static constexpr uint32_t SCAN_BLOCK_SIZE = 1024;
	static constexpr uint32_t SCAN_LEVELS = 3;
	static constexpr uint32_t SORT_BLOCK_SIZE = 1024;
	static constexpr uint32_t MAX_SORT_MERGES = 16;

	static constexpr uint32_t PROJECTED_SPLAT_SIZE = 32;
	static constexpr uint32_t MIN_ENTRY_CAPACITY = 1 << 20;
	static constexpr uint32_t MAX_ENTRY_CAPACITY = 1 << 26;

	// Dispatches that depend on the number of visible splats.
	enum IndirectDispatch {
		INDIRECT_DISPATCH_CHUNKS,
		INDIRECT_DISPATCH_SCAN,
		INDIRECT_DISPATCH_SORT_BLOCKS = INDIRECT_DISPATCH_SCAN + SCAN_LEVELS,
		INDIRECT_DISPATCH_SORT_MERGES,
		INDIRECT_DISPATCH_MAX = INDIRECT_DISPATCH_SORT_MERGES + MAX_SORT_MERGES,
	};
	static constexpr uint32_t INDIRECT_DISPATCH_STRIDE = sizeof(uint32_t) * 3;

	enum SortMode {
		SORT_MODE_BLOCK,
		SORT_MODE_STEP,
		SORT_MODE_MERGE,
		SORT_MODE_MAX,
	};

	enum BinMode {
		BIN_MODE_SETUP,
		BIN_MODE_COUNT,
		BIN_MODE_REDUCE,
		BIN_MODE_SCAN,
		BIN_MODE_SCATTER,
		BIN_MODE_MAX,
	};

	// Counters written by the GPU.
	struct State {
		uint32_t visible_count;
		uint32_t chunk_count;
		uint32_t offset_count;
		uint32_t entry_count;
	};

	struct ViewUBO {
		float projection[16];
		float inv_projection[16];
		float half_size[2];
		float near_distance;
		float pad;
	};

	struct ProjectPushConstant {
		float model_view[12];
		float camera_position[3];
		uint32_t splat_count;
		uint32_t sh_degree;
		uint32_t sh_stride;
		uint32_t pad[2];
	};

	struct SortPushConstant {
		uint32_t stride;
		uint32_t mirror;
		uint32_t pad[2];
	};

	struct BinPushConstant {
		uint32_t bin_grid[2];
		uint32_t bin_size;
		uint32_t entry_capacity;
		uint32_t level_offsets[SCAN_LEVELS];
		uint32_t level;
	};

	struct RasterPushConstant {
		uint32_t bin_grid[2];
		uint32_t bin_size;
		uint32_t entry_capacity;
		int32_t screen_size[2];
		uint32_t pad[2];
	};

	// Per-viewport buffers, sized for the splats visible in it.
	class ViewBuffers : public RenderBufferCustomDataRD {
		GDCLASS(ViewBuffers, RenderBufferCustomDataRD);

		uint32_t splat_capacity = 0;
		uint32_t offset_capacity = 0;
		bool reading_entry_count = false;

		static void _entry_count_read(const Vector<uint8_t> &p_data, uint64_t p_view_buffers);

	public:
		RID view_uniform_buffer;
		RID state_buffer;
		RID dispatch_buffer;
		RID projected_buffer;
		RID sort_buffer;
		RID offset_buffer;
		RID entry_buffer;

		Size2i bin_grid;
		uint32_t bin_size = 0;
		uint32_t level_offsets[SCAN_LEVELS] = {};
		uint32_t entry_capacity = 0;
		uint32_t last_entry_count = 0;

		void update(uint32_t p_splat_count, const Size2i &p_size);
		// Requests the number of entries of this frame, to grow the buffer before it runs out of space.
		void read_entry_count();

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
		GaussianSplatSortShaderRD shader;
		RID shader_version;
		RID pipelines[SORT_MODE_MAX];
	} sort;

	struct {
		GaussianSplatBinShaderRD shader;
		RID shader_version;
		RID pipelines[BIN_MODE_MAX];
	} bin;

	struct {
		GaussianSplatRasterShaderRD shader;
		RID shader_version;
		RID pipeline;
	} raster;

	struct {
		GaussianSplatCompositeShaderRD shader;
		RID shader_version;
		PipelineCacheRD pipeline;
	} composite;

	static BinPushConstant _get_bin_push_constant(const Ref<ViewBuffers> &p_buffers, uint32_t p_level);
	void _sort(const Ref<ViewBuffers> &p_buffers, uint32_t p_max_count);
	void _bin(const Ref<ViewBuffers> &p_buffers);
	void _raster(const Ref<ViewBuffers> &p_buffers, RID p_depth, RID p_dest_color, const Size2i &p_size);
	void _composite(RID p_source_color, RID p_dest_framebuffer);

public:
	// The resolved framebuffer is optional, and gets the same result as the destination.
	void render(Ref<RenderSceneBuffersRD> p_render_buffers, const RenderSceneDataRD *p_scene_data, const PagedArray<RID> &p_instances, RID p_dest_framebuffer, RID p_resolved_framebuffer);

	GaussianSplats();
	~GaussianSplats();
};

} // namespace RendererRD
