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
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_scan.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/gaussian_splat_sort.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/render_data_rd.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

#define RB_SCOPE_GAUSSIAN_SPLATS SNAME("gaussian_splats")
#define RB_TEX_GAUSSIAN_SPLAT_SURFACE SNAME("surface")
#define RB_TEX_GAUSSIAN_SPLAT_NORMALS SNAME("normals")
#define RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS SNAME("baked_normals")
#define RB_TEX_GAUSSIAN_SPLAT_ORIGINAL_COLOR SNAME("original_color")

namespace RendererRD {

// Renders every visible splat cloud together, so that overlapping ones are sorted correctly.
//
// Splats are drawn in compute rather than as blended quads. Captures commonly have hundreds of them on
// top of each other, and going from front to back allows to skip everything behind an opaque surface:
// - Chunks of splats outside of the screen are skipped, and those far away are replaced by coarser ones.
// - The splats in the remaining chunks of all clouds are projected, keeping only visible ones.
// - Visible splats are sorted by their distance to the camera.
// - They are listed in each of the screen bins they overlap, in order.
// - Each tile goes through the list of its bin until all of its pixels are opaque.
// - The result is lit by the scene if needed, and blended over it.
//
// Baked light and lights in the scene work on the average distance of the splats covering each pixel, and are
// skipped entirely when none of them matters. The normals of splats are baked too if there is a mesh of the
// capture, and are estimated from the distance otherwise.
//
// Light can also be baked into the colors of the splats, which doesn't cost anything here. Only when another light
// reaches them, their color without the baked light is blended too.
class GaussianSplats {
	// Entries of bins have 24 bits for the index of the splat.
	static constexpr uint32_t MAX_SPLATS = 65535 * 256;

	static_assert(RendererGaussianSplatStorage::CHUNK_SPLATS == 256, "Must match the group size of gaussian_splat_project.glsl.");
	// The guaranteed limit of a dispatch.
	static constexpr uint32_t MAX_VISIBLE_CHUNKS = 65535;

	// These must match gaussian_splat_inc.glsl.
	static constexpr uint32_t TILE_SIZE = 16;
	static constexpr uint32_t CHUNK_SIZE = 256;
	static constexpr uint32_t MAX_BINS = 512;
	static constexpr uint32_t MAX_CHUNKS = 65535;
	static constexpr uint32_t MAX_LIGHTING_SETTINGS = 256;
	// Each of them uses several textures.
	static constexpr uint32_t MAX_BAKED_LIGHTS = 8;
	// Baked light is taken from this many cells in front of the surface, as the ones inside of it are dark.
	static constexpr float BAKED_LIGHT_NORMAL_OFFSET = 1.25f;
	// These must match gaussian_splat_bin.glsl, gaussian_splat_scan.glsl and gaussian_splat_sort.glsl.
	static constexpr uint32_t SCAN_BLOCK_SIZE = 1024;
	static constexpr uint32_t SCAN_LEVELS = 3;
	static constexpr uint32_t SORT_BLOCK_SIZE = 512;
	static constexpr uint32_t SORT_DIGIT_BITS = 8;
	static constexpr uint32_t SORT_PASSES = 3; // Must match the size of the key in gaussian_splat_project.glsl.

	static constexpr uint32_t PROJECTED_SPLAT_SIZE = 32;
	static constexpr uint32_t MIN_ENTRY_CAPACITY = 1 << 20;
	static constexpr uint32_t MAX_ENTRY_CAPACITY = 1 << 26;

	// Dispatches that depend on the number of visible splats.
	enum IndirectDispatch {
		INDIRECT_DISPATCH_CHUNKS,
		INDIRECT_DISPATCH_SCAN,
		INDIRECT_DISPATCH_SORT_BLOCKS = INDIRECT_DISPATCH_SCAN + SCAN_LEVELS,
		INDIRECT_DISPATCH_SORT_SCAN,
		INDIRECT_DISPATCH_MAX = INDIRECT_DISPATCH_SORT_SCAN + SCAN_LEVELS,
	};
	static constexpr uint32_t INDIRECT_DISPATCH_STRIDE = sizeof(uint32_t) * 3;

	enum SortMode {
		SORT_MODE_COUNT,
		SORT_MODE_SCATTER,
		SORT_MODE_MAX,
	};

	enum ScanMode {
		SCAN_MODE_REDUCE,
		SCAN_MODE_SCAN,
		SCAN_MODE_MAX,
	};

	enum BinMode {
		BIN_MODE_SETUP,
		BIN_MODE_COUNT,
		BIN_MODE_SCATTER,
		BIN_MODE_MAX,
	};

	// Variants of the shaders that take part in lighting by the scene.
	enum LightingMode {
		LIGHTING_MODE_DISABLED,
		LIGHTING_MODE_ENABLED,
		LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS,
		LIGHTING_MODE_ENABLED_WITH_PAINT, // Also has baked normals.
		LIGHTING_MODE_MAX,
	};

	// The composite shader has the lighting modes, and one that only estimates normals for them.
	static constexpr int COMPOSITE_MODE_NORMALS = LIGHTING_MODE_MAX;
	static constexpr int COMPOSITE_MODE_MAX = LIGHTING_MODE_MAX + 1;
	static constexpr int NORMAL_SCALE = 2; // Must match gaussian_splat_composite.glsl.

	// Counters written by the GPU.
	struct State {
		uint32_t visible_count;
		uint32_t chunk_count;
		uint32_t offset_count;
		uint32_t entry_count;
		uint32_t sort_offset_count;
		uint32_t pad[3];
	};

	struct ViewUBO {
		float projection[16];
		float inv_projection[16];
		float half_size[2];
		float near_distance;
		float pad;
	};

	static constexpr uint32_t BAKED_LIGHT_IN_COLOR = UINT32_MAX;

	struct LightingSettings {
		float scene_light_energy;
		uint32_t layer_mask;
		uint32_t baked_light; // Index of the grid plus 1, 0 if there is none, or BAKED_LIGHT_IN_COLOR.
		float surface_shading;
		float captured_light[3];
		uint32_t use_baked_normals;
	};

	struct BakedLightGrid {
		float view_to_grid[16]; // To the unit cube.
		float extents[3];
		float normal_offset;
		float indirect_scale[3];
		float pad;
	};

	struct LightingUBO {
		LightingSettings settings[MAX_LIGHTING_SETTINGS];
		BakedLightGrid grids[MAX_BAKED_LIGHTS];
	};

	// Size of SplatSurface in the shaders, which only has what is needed.
	static constexpr uint32_t SURFACE_SIZES[LIGHTING_MODE_MAX] = { 0, 4, 8, 16 };

	// Must match gaussian_splat_project.glsl.
	enum ExtraType {
		EXTRA_TYPE_NONE,
		EXTRA_TYPE_NORMALS,
		EXTRA_TYPE_PAINT,
	};

	struct ProjectPushConstant {
		float model_view[12];
		float camera_position[3];
		uint32_t first_chunk;
		uint32_t sh_degree;
		uint32_t sh_stride;
		uint32_t lighting_index;
		uint32_t extra_type;
		float captured_light[3];
		float pad2;
	};

	struct VisibleChunk {
		uint32_t first_splat;
		uint32_t splat_count;
		float weight;
	};

	// A chunk on the screen. Its error is relative to the size of the viewport.
	struct ChunkCandidate {
		uint32_t index;
		uint32_t splat_count;
		float error;
		float parent_error;
	};

	struct SortPushConstant {
		uint32_t shift;
		uint32_t pad[3];
	};

	struct ScanPushConstant {
		uint32_t level_offsets[SCAN_LEVELS];
		uint32_t level;
		uint32_t sorting;
		uint32_t pad[3];
	};

	struct BinPushConstant {
		uint32_t bin_grid[2];
		uint32_t bin_size;
		uint32_t entry_capacity;
	};

	struct RasterPushConstant {
		uint32_t bin_grid[2];
		uint32_t bin_size;
		uint32_t entry_capacity;
		int32_t screen_size[2];
		uint32_t pad[2];
	};

	struct CompositePushConstant {
		uint32_t cluster_shift;
		uint32_t cluster_width;
		uint32_t cluster_type_size;
		uint32_t max_cluster_element_count_div_32;
		uint32_t directional_light_count;
		uint32_t soft_shadow_samples;
		uint32_t directional_soft_shadow_samples;
		uint32_t pad;
	};

	// Per-viewport buffers, sized for the splats visible in it.
	class ViewBuffers : public RenderBufferCustomDataRD {
		GDCLASS(ViewBuffers, RenderBufferCustomDataRD);

		uint32_t splat_capacity = 0;
		uint32_t chunk_capacity = 0;
		uint32_t surface_buffer_size = 0;
		uint32_t offset_capacity = 0;
		bool reading_entry_count = false;

		static void _entry_count_read(const Vector<uint8_t> &p_data, uint64_t p_view_buffers);

	public:
		RID view_uniform_buffer;
		RID state_buffer;
		RID dispatch_buffer;
		RID chunk_buffer; // Visible ones.
		RID projected_buffer;
		RID sort_buffers[2]; // Sorting goes back and forth between them. The result is in the last one.
		RID offset_buffer;
		RID entry_buffer;
		// Only used for lighting by the scene.
		RID lighting_uniform_buffer;
		RID surface_buffer;

		Size2i bin_grid;
		uint32_t bin_size = 0;
		uint32_t level_offsets[SCAN_LEVELS] = {};
		uint32_t entry_capacity = 0;
		uint32_t last_entry_count = 0;

		void update(uint32_t p_splat_count, uint32_t p_chunk_count, const Size2i &p_size, LightingMode p_lighting_mode);
		// Requests the number of entries of this frame, to grow the buffer before it runs out of space.
		void read_entry_count();

		virtual void configure(RenderSceneBuffersRD *p_render_buffers) override {}
		virtual void free_data() override;

		~ViewBuffers();
	};

	struct {
		GaussianSplatProjectShaderRD shader;
		RID shader_version;
		RID pipelines[LIGHTING_MODE_MAX];
	} project;

	struct {
		GaussianSplatSortShaderRD shader;
		RID shader_version;
		RID pipelines[SORT_MODE_MAX];
	} sort;

	struct {
		GaussianSplatScanShaderRD shader;
		RID shader_version;
		RID pipelines[SCAN_MODE_MAX];
	} scan;

	struct {
		GaussianSplatBinShaderRD shader;
		RID shader_version;
		RID pipelines[BIN_MODE_MAX];
	} bin;

	struct {
		GaussianSplatRasterShaderRD shader;
		RID shader_version;
		RID pipelines[LIGHTING_MODE_MAX];
	} raster;

	struct {
		GaussianSplatCompositeShaderRD shader;
		RID shader_version;
		PipelineCacheRD pipelines[COMPOSITE_MODE_MAX];
	} composite;

	// Kept between frames to avoid allocations.
	LocalVector<ChunkCandidate> chunk_candidates;
	LocalVector<VisibleChunk> visible_chunks;
	LocalVector<float> chunk_errors;
	LocalVector<uint8_t> chunk_planes; // Bits of the sides of the frustum that cross each chunk.

	// Adds the chunks on the screen at all levels of detail.
	void _find_chunks(const LocalVector<RendererGaussianSplatStorage::Chunk> &p_chunks, const Transform3D &p_model_view, const RenderSceneDataRD *p_scene_data, float p_lod_bias);
	// Returns how much error is needed to stay within the limits.
	float _get_max_error(float p_max_error, uint32_t p_max_splats) const;

	static LightingMode _get_lighting_mode(bool p_use_lighting, bool p_use_baked_normals, bool p_use_paint) {
		if (!p_use_lighting) {
			return LIGHTING_MODE_DISABLED;
		}
		return p_use_paint ? LIGHTING_MODE_ENABLED_WITH_PAINT : (p_use_baked_normals ? LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS : LIGHTING_MODE_ENABLED);
	}
	static BinPushConstant _get_bin_push_constant(const Ref<ViewBuffers> &p_buffers);
	// Turns the counters in the offset buffer into offsets.
	void _scan(RD::ComputeListID p_compute_list, const Ref<ViewBuffers> &p_buffers, bool p_sorting);
	void _sort(const Ref<ViewBuffers> &p_buffers);
	void _bin(const Ref<ViewBuffers> &p_buffers);
	void _raster(const Ref<ViewBuffers> &p_buffers, RID p_depth, RID p_dest_color, RID p_dest_surface, RID p_dest_normals, RID p_dest_original_color, const Size2i &p_size);
	// Lights the splats if there is a surface. Without a texture of estimated normals, the
	// result are those normals.
	void _composite(const Ref<ViewBuffers> &p_buffers, const RenderDataRD *p_render_data, RID p_shadow_sampler, RID p_source_color, RID p_source_surface, RID p_source_normals, RID p_source_baked_normals, RID p_source_original_color, const Vector<RID> &p_baked_light_textures, RID p_dest_framebuffer);

public:
	// The resolved framebuffer is optional, and gets the same result as the destination.
	void render(const RenderDataRD *p_render_data, const PagedArray<RID> &p_instances, RID p_shadow_sampler, RID p_dest_framebuffer, RID p_resolved_framebuffer);

	GaussianSplats(uint32_t p_max_directional_lights);
	~GaussianSplats();
};

} // namespace RendererRD
