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

#include "core/config/project_settings.h"
#include "core/object/callable_mp.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/gaussian_splat_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

using namespace RendererRD;

void GaussianSplats::ViewBuffers::update(uint32_t p_splat_count, uint32_t p_chunk_count, const Size2i &p_size, LightingMode p_lighting_mode) {
	RD *rd = RD::get_singleton();

	if (view_uniform_buffer.is_null()) {
		view_uniform_buffer = rd->uniform_buffer_create(sizeof(ViewUBO));
		state_buffer = rd->storage_buffer_create(sizeof(State));
		dispatch_buffer = rd->storage_buffer_create(INDIRECT_DISPATCH_MAX * INDIRECT_DISPATCH_STRIDE, Vector<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}

	if (p_chunk_count > chunk_capacity) {
		if (chunk_buffer.is_valid()) {
			rd->free_rid(chunk_buffer);
		}
		chunk_capacity = p_chunk_count + p_chunk_count / 2;
		chunk_buffer = rd->storage_buffer_create(chunk_capacity * sizeof(VisibleChunk));
	}

	if (p_splat_count > splat_capacity) {
		if (projected_buffer.is_valid()) {
			rd->free_rid(projected_buffer);
			for (RID &sort_buffer : sort_buffers) {
				rd->free_rid(sort_buffer);
			}
		}

		// Leave some headroom, so that splats coming into view don't reallocate every time.
		splat_capacity = MIN(p_splat_count + p_splat_count / 4, MAX_SPLATS);
		projected_buffer = rd->storage_buffer_create(splat_capacity * PROJECTED_SPLAT_SIZE);
		for (RID &sort_buffer : sort_buffers) {
			sort_buffer = rd->storage_buffer_create(splat_capacity * sizeof(uint32_t) * 2);
		}
	}

	if (p_lighting_mode != LIGHTING_MODE_DISABLED && lighting_uniform_buffer.is_null()) {
		lighting_uniform_buffer = rd->uniform_buffer_create(sizeof(LightingUBO));
	}
	if (surface_buffer_size < splat_capacity * SURFACE_SIZES[p_lighting_mode]) {
		if (surface_buffer.is_valid()) {
			rd->free_rid(surface_buffer);
		}
		surface_buffer_size = splat_capacity * SURFACE_SIZES[p_lighting_mode];
		surface_buffer = rd->storage_buffer_create(surface_buffer_size);
	}

	// Bins consist of whole tiles, and are as small as the maximum number of bins allows.
	bin_size = TILE_SIZE;
	while (true) {
		bin_grid = Size2i(Math::division_round_up(p_size.width, int(bin_size)), Math::division_round_up(p_size.height, int(bin_size)));
		if (uint32_t(bin_grid.x * bin_grid.y) <= MAX_BINS) {
			break;
		}
		bin_size += TILE_SIZE;
	}

	// Each level of the prefix sum over the splat count of each chunk and bin, or of each block and digit when sorting.
	const uint32_t max_chunks = MIN(Math::division_round_up(splat_capacity, CHUNK_SIZE), MAX_CHUNKS);
	const uint32_t max_sort_blocks = Math::division_round_up(splat_capacity, SORT_BLOCK_SIZE);
	uint32_t level_size = MAX(max_chunks * bin_grid.x * bin_grid.y + 1, max_sort_blocks << SORT_DIGIT_BITS);
	uint32_t offset_count = 0;
	for (uint32_t i = 0; i < SCAN_LEVELS; i++) {
		level_offsets[i] = offset_count;
		offset_count += level_size;
		level_size = Math::division_round_up(level_size, SCAN_BLOCK_SIZE);
	}
	if (offset_count > offset_capacity) {
		if (offset_buffer.is_valid()) {
			rd->free_rid(offset_buffer);
		}
		offset_capacity = offset_count;
		offset_buffer = rd->storage_buffer_create(offset_capacity * sizeof(uint32_t));
	}

	// How many bins a splat overlaps depends on the view, so this follows what previous frames needed.
	const uint32_t required_entries = CLAMP(MAX(uint64_t(last_entry_count) * 4 / 3, uint64_t(p_splat_count) * 2), uint64_t(MIN_ENTRY_CAPACITY), uint64_t(MAX_ENTRY_CAPACITY));
	if (required_entries > entry_capacity) {
		if (entry_buffer.is_valid()) {
			rd->free_rid(entry_buffer);
		}
		entry_capacity = MIN(required_entries + required_entries / 2, MAX_ENTRY_CAPACITY);
		entry_buffer = rd->storage_buffer_create(entry_capacity * sizeof(uint32_t));
	}
}

void GaussianSplats::ViewBuffers::read_entry_count() {
	if (reading_entry_count) {
		return;
	}
	// The buffers can be freed before the result arrives, which isn't an error.
	const Callable callback = callable_mp_static(&ViewBuffers::_entry_count_read).bind(uint64_t(get_instance_id()));
	reading_entry_count = RD::get_singleton()->buffer_get_data_async(state_buffer, callback, offsetof(State, entry_count), sizeof(uint32_t)) == OK;
}

void GaussianSplats::ViewBuffers::_entry_count_read(const Vector<uint8_t> &p_data, uint64_t p_view_buffers) {
	ViewBuffers *view_buffers = ObjectDB::get_instance<ViewBuffers>(ObjectID(p_view_buffers));
	if (view_buffers == nullptr) {
		return;
	}
	view_buffers->reading_entry_count = false;
	ERR_FAIL_COND(p_data.size() != sizeof(uint32_t));
	memcpy(&view_buffers->last_entry_count, p_data.ptr(), sizeof(uint32_t));
}

void GaussianSplats::ViewBuffers::free_data() {
	for (RID *buffer : { &view_uniform_buffer, &state_buffer, &dispatch_buffer, &chunk_buffer, &projected_buffer, &sort_buffers[0], &sort_buffers[1], &offset_buffer, &entry_buffer, &lighting_uniform_buffer, &surface_buffer }) {
		if (buffer->is_valid()) {
			RD::get_singleton()->free_rid(*buffer);
			*buffer = RID();
		}
	}
	splat_capacity = 0;
	chunk_capacity = 0;
	surface_buffer_size = 0;
	offset_capacity = 0;
	entry_capacity = 0;
}

GaussianSplats::ViewBuffers::~ViewBuffers() {
	free_data();
}

void GaussianSplats::_find_chunks(const LocalVector<RendererGaussianSplatStorage::Chunk> &p_chunks, const Transform3D &p_model_view, const RenderSceneDataRD *p_scene_data, float p_lod_bias) {
	// The planes where clip-space coordinates are within the limits, in the space of the cloud.
	const Projection to_clip = p_scene_data->cam_projection * Projection(p_model_view);
	const auto get_row = [&](int p_row, float *r_row) {
		for (int i = 0; i < 4; i++) {
			r_row[i] = to_clip.columns[i][p_row];
		}
	};
	float row_x[4], row_y[4], row_w[4];
	get_row(0, row_x);
	get_row(1, row_y);
	get_row(3, row_w);
	// Splats next to the borders reach a bit farther than they should, see MAX_SHAPE_NDC in the shader.
	constexpr float MARGIN = 1.06f;
	float planes[6][4];
	for (int i = 0; i < 4; i++) {
		planes[0][i] = MARGIN * row_w[i] + row_x[i];
		planes[1][i] = MARGIN * row_w[i] - row_x[i];
		planes[2][i] = MARGIN * row_w[i] + row_y[i];
		planes[3][i] = MARGIN * row_w[i] - row_y[i];
		const float view_z = i < 3 ? p_model_view.basis.rows[2][i] : p_model_view.origin.z;
		planes[4][i] = -view_z;
		planes[5][i] = view_z;
	}
	planes[4][3] -= p_scene_data->z_near;
	planes[5][3] += p_scene_data->z_far;

	const Vector3 camera = p_model_view.affine_inverse().origin;
	const float camera_position[3] = { float(camera.x), float(camera.y), float(camera.z) };
	const Vector3 scale = p_model_view.basis.get_scale_abs();
	const float max_scale = scale[scale.max_axis_index()];
	const float min_scale = MAX(float(scale[scale.min_axis_index()]), 1e-20f);
	const float min_distance = p_scene_data->z_near / min_scale;
	const float error_scale = max_scale * p_lod_bias / (p_scene_data->cam_projection.get_lod_multiplier());

	// The allowed error can be raised later to draw fewer splats, but it's never lower than this.
	const float finest_error = p_scene_data->screen_mesh_lod_threshold * RendererGaussianSplatStorage::LOD_FADE_START;

	// Parents come after the chunks below them, and enclose them. Going backwards allows to skip those that aren't
	// visible, or that are too detailed. The error of parents on the screen is never lower either, see get_lod_weight().
	constexpr float NOT_VISIBLE = -1.0f;
	chunk_errors.resize(p_chunks.size());
	chunk_planes.resize(p_chunks.size());
	for (uint32_t i = p_chunks.size(); i > 0; i--) {
		const uint32_t index = i - 1;
		const RendererGaussianSplatStorage::Chunk &chunk = p_chunks[index];
		const float parent_error = chunk.parent == RendererGaussianSplatStorage::NO_PARENT ? float(Math::INF) : chunk_errors[chunk.parent];
		chunk_errors[index] = NOT_VISIBLE;
		if (parent_error <= finest_error) {
			continue;
		}
		// Only check the planes that cross the parent.
		const uint8_t parent_planes = chunk.parent == RendererGaussianSplatStorage::NO_PARENT ? 0b111111 : chunk_planes[chunk.parent];
		uint8_t crossed_planes = 0;
		bool visible = true;
		for (int j = 0; j < 6 && visible; j++) {
			if (parent_planes & (1 << j)) {
				const float *plane = planes[j];
				float nearest = plane[3];
				float farthest = plane[3];
				for (int k = 0; k < 3; k++) {
					const float start = plane[k] * chunk.position[k];
					const float end = start + plane[k] * chunk.size[k];
					nearest += MIN(start, end);
					farthest += MAX(start, end);
				}
				visible = farthest >= 0.0f;
				crossed_planes |= nearest < 0.0f ? (1 << j) : 0;
			}
		}
		if (!visible) {
			continue;
		}
		chunk_planes[index] = crossed_planes;

		float error = 0.0f;
		if (chunk.error > 0.0f) {
			error = chunk.error * error_scale;
			if (!p_scene_data->cam_orthogonal) {
				float distance_squared = 0.0f;
				for (int j = 0; j < 3; j++) {
					const float offset = MAX(MAX(chunk.position[j] - camera_position[j], camera_position[j] - chunk.position[j] - chunk.size[j]), 0.0f);
					distance_squared += offset * offset;
				}
				error /= MAX(Math::sqrt(distance_squared), min_distance) * min_scale;
			}
		}
		chunk_errors[index] = MIN(error, parent_error); // Rounding could make it larger otherwise.
		chunk_candidates.push_back({ index, chunk.splat_count, chunk_errors[index], parent_error });
	}
}

float GaussianSplats::_get_max_error(float p_max_error, uint32_t p_max_splats) const {
	const auto fits = [&](float p_error) {
		uint64_t splat_count = 0;
		uint32_t chunk_count = 0;
		for (const ChunkCandidate &candidate : chunk_candidates) {
			if (RendererGaussianSplatStorage::get_lod_weight(candidate.error, candidate.parent_error, p_error) > 0.0f) {
				splat_count += candidate.splat_count;
				chunk_count++;
			}
		}
		return splat_count <= p_max_splats && chunk_count <= MAX_VISIBLE_CHUNKS;
	};
	if (fits(p_max_error)) {
		return p_max_error;
	}
	float low = MAX(p_max_error, 1e-5f);
	float high = low;
	while (high < 1e5f && !fits(high)) {
		low = high;
		high *= 4.0f;
	}
	for (int i = 0; i < 8; i++) {
		const float middle = Math::sqrt(low * high);
		(fits(middle) ? high : low) = middle;
	}
	return high;
}

GaussianSplats::BinPushConstant GaussianSplats::_get_bin_push_constant(const Ref<ViewBuffers> &p_buffers) {
	BinPushConstant push_constant = {};
	push_constant.bin_grid[0] = p_buffers->bin_grid.x;
	push_constant.bin_grid[1] = p_buffers->bin_grid.y;
	push_constant.bin_size = p_buffers->bin_size;
	push_constant.entry_capacity = p_buffers->entry_capacity;
	return push_constant;
}

void GaussianSplats::_scan(RD::ComputeListID p_compute_list, const Ref<ViewBuffers> &p_buffers, bool p_sorting) {
	RD *rd = RD::get_singleton();
	RID shader = scan.shader.version_get_shader(scan.shader_version, SCAN_MODE_SCAN);
	ERR_FAIL_COND(shader.is_null());

	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_buffers->state_buffer);
	RD::Uniform u_offsets(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers->offset_buffer);
	RID uniform_set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_state, u_offsets);

	ScanPushConstant push_constant = {};
	for (uint32_t i = 0; i < SCAN_LEVELS; i++) {
		push_constant.level_offsets[i] = p_buffers->level_offsets[i];
	}
	push_constant.sorting = p_sorting;

	auto dispatch = [&](ScanMode p_mode, uint32_t p_level) {
		push_constant.level = p_level;
		rd->compute_list_bind_compute_pipeline(p_compute_list, scan.pipelines[p_mode]);
		rd->compute_list_bind_uniform_set(p_compute_list, uniform_set, 0);
		rd->compute_list_set_push_constant(p_compute_list, &push_constant, sizeof(ScanPushConstant));
		rd->compute_list_dispatch_indirect(p_compute_list, p_buffers->dispatch_buffer, ((p_sorting ? INDIRECT_DISPATCH_SORT_SCAN : INDIRECT_DISPATCH_SCAN) + p_level) * INDIRECT_DISPATCH_STRIDE);
		rd->compute_list_add_barrier(p_compute_list);
	};
	for (uint32_t level = 0; level < SCAN_LEVELS - 1; level++) {
		dispatch(SCAN_MODE_REDUCE, level);
	}
	for (uint32_t level = SCAN_LEVELS; level > 0; level--) {
		dispatch(SCAN_MODE_SCAN, level - 1);
	}
}

void GaussianSplats::_sort(const Ref<ViewBuffers> &p_buffers) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	RID count_shader = sort.shader.version_get_shader(sort.shader_version, SORT_MODE_COUNT);
	RID scatter_shader = sort.shader.version_get_shader(sort.shader_version, SORT_MODE_SCATTER);
	ERR_FAIL_COND(count_shader.is_null() || scatter_shader.is_null());

	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_buffers->state_buffer);
	RD::Uniform u_offsets(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_buffers->offset_buffer);

	RD::ComputeListID compute_list = rd->compute_list_begin();

	auto dispatch = [&](SortMode p_mode, RID p_uniform_set, uint32_t p_shift) {
		SortPushConstant push_constant = {};
		push_constant.shift = p_shift;
		rd->compute_list_bind_compute_pipeline(compute_list, sort.pipelines[p_mode]);
		rd->compute_list_bind_uniform_set(compute_list, p_uniform_set, 0);
		rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(SortPushConstant));
		rd->compute_list_dispatch_indirect(compute_list, p_buffers->dispatch_buffer, INDIRECT_DISPATCH_SORT_BLOCKS * INDIRECT_DISPATCH_STRIDE);
		rd->compute_list_add_barrier(compute_list);
	};

	static_assert(SORT_PASSES % 2 == 1, "The result has to end up in the last buffer.");
	for (uint32_t pass = 0; pass < SORT_PASSES; pass++) {
		RD::Uniform u_source(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers->sort_buffers[pass % 2]);
		RD::Uniform u_destination(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_buffers->sort_buffers[1 - pass % 2]);
		dispatch(SORT_MODE_COUNT, uniform_set_cache->get_cache(count_shader, 0, u_state, u_source, u_offsets), pass * SORT_DIGIT_BITS);
		_scan(compute_list, p_buffers, true);
		dispatch(SORT_MODE_SCATTER, uniform_set_cache->get_cache(scatter_shader, 0, u_state, u_source, u_offsets, u_destination), pass * SORT_DIGIT_BITS);
	}

	rd->compute_list_end();
}

void GaussianSplats::_bin(const Ref<ViewBuffers> &p_buffers) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();

	RID count_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_COUNT);
	RID scatter_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_SCATTER);
	ERR_FAIL_COND(count_shader.is_null() || scatter_shader.is_null());

	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_buffers->state_buffer);
	RD::Uniform u_offsets(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers->offset_buffer);
	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_buffers->projected_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_buffers->sort_buffers[1]);
	RD::Uniform u_entries(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, p_buffers->entry_buffer);

	RD::ComputeListID compute_list = rd->compute_list_begin();

	auto dispatch = [&](BinMode p_mode, RID p_uniform_set) {
		BinPushConstant push_constant = _get_bin_push_constant(p_buffers);
		rd->compute_list_bind_compute_pipeline(compute_list, bin.pipelines[p_mode]);
		rd->compute_list_bind_uniform_set(compute_list, p_uniform_set, 0);
		rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(BinPushConstant));
		rd->compute_list_dispatch_indirect(compute_list, p_buffers->dispatch_buffer, INDIRECT_DISPATCH_CHUNKS * INDIRECT_DISPATCH_STRIDE);
		rd->compute_list_add_barrier(compute_list);
	};

	dispatch(BIN_MODE_COUNT, uniform_set_cache->get_cache(count_shader, 0, u_state, u_offsets, u_projected, u_sort));
	_scan(compute_list, p_buffers, false);
	dispatch(BIN_MODE_SCATTER, uniform_set_cache->get_cache(scatter_shader, 0, u_state, u_offsets, u_projected, u_sort, u_entries));

	rd->compute_list_end();
}

void GaussianSplats::_raster(const Ref<ViewBuffers> &p_buffers, RID p_depth, RID p_dest_color, RID p_dest_surface, RID p_dest_normals, RID p_dest_original_color, const Size2i &p_size) {
	RD *rd = RD::get_singleton();
	const LightingMode lighting_mode = _get_lighting_mode(p_dest_surface.is_valid(), p_dest_normals.is_valid(), p_dest_original_color.is_valid());
	RID shader = raster.shader.version_get_shader(raster.shader_version, lighting_mode);
	ERR_FAIL_COND(shader.is_null());

	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_buffers->state_buffer);
	RD::Uniform u_offsets(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers->offset_buffer);
	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_buffers->projected_buffer);
	RD::Uniform u_entries(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_buffers->entry_buffer);
	RD::Uniform u_depth(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ sampler, p_depth }));
	RD::Uniform u_dest_color(RD::UNIFORM_TYPE_IMAGE, 5, p_dest_color);
	RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 6, p_buffers->view_uniform_buffer);

	RID uniform_set;
	if (lighting_mode != LIGHTING_MODE_DISABLED) {
		RD::Uniform u_surfaces(RD::UNIFORM_TYPE_STORAGE_BUFFER, 7, p_buffers->surface_buffer);
		RD::Uniform u_dest_surface(RD::UNIFORM_TYPE_IMAGE, 8, p_dest_surface);
		if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_PAINT) {
			RD::Uniform u_dest_normals(RD::UNIFORM_TYPE_IMAGE, 9, p_dest_normals);
			RD::Uniform u_dest_original_color(RD::UNIFORM_TYPE_IMAGE, 10, p_dest_original_color);
			uniform_set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_state, u_offsets, u_projected, u_entries, u_depth, u_dest_color, u_view, u_surfaces, u_dest_surface, u_dest_normals, u_dest_original_color);
		} else if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS) {
			RD::Uniform u_dest_normals(RD::UNIFORM_TYPE_IMAGE, 9, p_dest_normals);
			uniform_set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_state, u_offsets, u_projected, u_entries, u_depth, u_dest_color, u_view, u_surfaces, u_dest_surface, u_dest_normals);
		} else {
			uniform_set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_state, u_offsets, u_projected, u_entries, u_depth, u_dest_color, u_view, u_surfaces, u_dest_surface);
		}
	} else {
		uniform_set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_state, u_offsets, u_projected, u_entries, u_depth, u_dest_color, u_view);
	}

	RasterPushConstant push_constant = {};
	push_constant.bin_grid[0] = p_buffers->bin_grid.x;
	push_constant.bin_grid[1] = p_buffers->bin_grid.y;
	push_constant.bin_size = p_buffers->bin_size;
	push_constant.entry_capacity = p_buffers->entry_capacity;
	push_constant.screen_size[0] = p_size.width;
	push_constant.screen_size[1] = p_size.height;

	RD::ComputeListID compute_list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(compute_list, raster.pipelines[lighting_mode]);
	rd->compute_list_bind_uniform_set(compute_list, uniform_set, 0);
	rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(RasterPushConstant));
	rd->compute_list_dispatch_threads(compute_list, p_size.width, p_size.height, 1);
	rd->compute_list_end();
}

void GaussianSplats::_composite(const Ref<ViewBuffers> &p_buffers, const RenderDataRD *p_render_data, RID p_shadow_sampler, RID p_source_color, RID p_source_surface, RID p_source_normals, RID p_source_baked_normals, RID p_source_original_color, const Vector<RID> &p_baked_light_textures, RID p_dest_framebuffer) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	const LightingMode lighting_mode = _get_lighting_mode(p_source_surface.is_valid(), p_source_baked_normals.is_valid(), p_source_original_color.is_valid());
	const int mode = lighting_mode != LIGHTING_MODE_DISABLED && p_source_normals.is_null() ? COMPOSITE_MODE_NORMALS : int(lighting_mode);
	RID shader = composite.shader.version_get_shader(composite.shader_version, mode);
	ERR_FAIL_COND(shader.is_null());

	RID sampler = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RD::Uniform u_source_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_source_color }));

	RID source_uniform_set;
	RID light_uniform_set;
	CompositePushConstant push_constant = {};
	if (lighting_mode != LIGHTING_MODE_DISABLED) {
		RD::Uniform u_source_surface(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ sampler, p_source_surface }));
		RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, p_buffers->view_uniform_buffer);
		RD::Uniform u_lighting(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 3, p_buffers->lighting_uniform_buffer);
		RD::Uniform u_baked_light(RD::UNIFORM_TYPE_TEXTURE, 5, p_baked_light_textures);
		if (mode == COMPOSITE_MODE_NORMALS) {
			source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting, u_baked_light);
		} else {
			RD::Uniform u_source_normals(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, Vector<RID>({ sampler, p_source_normals }));
			if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_PAINT) {
				RD::Uniform u_source_baked_normals(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, Vector<RID>({ sampler, p_source_baked_normals }));
				RD::Uniform u_source_original_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 8, Vector<RID>({ sampler, p_source_original_color }));
				source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting, u_baked_light, u_source_normals, u_source_baked_normals, u_source_original_color);
			} else if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS) {
				RD::Uniform u_source_baked_normals(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, Vector<RID>({ sampler, p_source_baked_normals }));
				source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting, u_baked_light, u_source_normals, u_source_baked_normals);
			} else {
				source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting, u_baked_light, u_source_normals);
			}
		}

		LightStorage *light_storage = LightStorage::get_singleton();
		TextureStorage *texture_storage = TextureStorage::get_singleton();
		RID shadow_atlas;
		if (light_storage->owns_shadow_atlas(p_render_data->shadow_atlas)) {
			shadow_atlas = light_storage->shadow_atlas_get_texture(p_render_data->shadow_atlas);
		}
		if (shadow_atlas.is_null()) {
			shadow_atlas = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		}
		RID directional_shadow_atlas = light_storage->directional_shadow_get_texture();
		if (directional_shadow_atlas.is_null()) {
			directional_shadow_atlas = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_DEPTH);
		}

		RD::Uniform u_scene_data(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p_render_data->scene_data->get_uniform_buffer());
		RD::Uniform u_omni_lights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, light_storage->get_omni_light_buffer());
		RD::Uniform u_spot_lights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, light_storage->get_spot_light_buffer());
		RD::Uniform u_area_lights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, light_storage->get_area_light_buffer());
		RD::Uniform u_directional_lights(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, light_storage->get_directional_light_buffer());
		RD::Uniform u_cluster(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, p_render_data->cluster_buffer);
		RD::Uniform u_shadow_atlas(RD::UNIFORM_TYPE_TEXTURE, 6, shadow_atlas);
		RD::Uniform u_directional_shadow_atlas(RD::UNIFORM_TYPE_TEXTURE, 7, directional_shadow_atlas);
		RD::Uniform u_area_light_atlas(RD::UNIFORM_TYPE_TEXTURE, 8, texture_storage->area_light_atlas_get_texture());
		RD::Uniform u_shadow_sampler(RD::UNIFORM_TYPE_SAMPLER, 9, p_shadow_sampler);
		RD::Uniform u_linear_sampler(RD::UNIFORM_TYPE_SAMPLER, 10, material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED));
		light_uniform_set = uniform_set_cache->get_cache(shader, 1, u_scene_data, u_omni_lights, u_spot_lights, u_area_lights, u_directional_lights, u_cluster, u_shadow_atlas, u_directional_shadow_atlas, u_area_light_atlas, u_shadow_sampler, u_linear_sampler);

		const Size2i size = p_render_data->render_buffers->get_internal_size();
		const uint32_t cluster_size = p_render_data->cluster_size;
		push_constant.cluster_shift = Math::get_shift_from_power_of_2(cluster_size);
		push_constant.cluster_width = Math::division_round_up(uint32_t(size.width), cluster_size);
		push_constant.max_cluster_element_count_div_32 = p_render_data->cluster_max_elements / 32;
		push_constant.cluster_type_size = push_constant.cluster_width * Math::division_round_up(uint32_t(size.height), cluster_size) * (push_constant.max_cluster_element_count_div_32 + 32);
		push_constant.directional_light_count = p_render_data->directional_light_count;
		push_constant.soft_shadow_samples = RendererSceneRenderRD::get_singleton()->soft_shadow_samples_get();
		push_constant.directional_soft_shadow_samples = RendererSceneRenderRD::get_singleton()->directional_soft_shadow_samples_get();
	} else {
		source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color);
	}

	RD::DrawListID draw_list = rd->draw_list_begin(p_dest_framebuffer);
	rd->draw_list_bind_render_pipeline(draw_list, composite.pipelines[mode].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(p_dest_framebuffer)));
	rd->draw_list_bind_uniform_set(draw_list, source_uniform_set, 0);
	if (lighting_mode != LIGHTING_MODE_DISABLED) {
		rd->draw_list_bind_uniform_set(draw_list, light_uniform_set, 1);
		rd->draw_list_set_push_constant(draw_list, &push_constant, sizeof(CompositePushConstant));
	}
	rd->draw_list_draw(draw_list, false, 1u, 3u);
	rd->draw_list_end();
}

void GaussianSplats::render(const RenderDataRD *p_render_data, const PagedArray<RID> &p_instances, RID p_shadow_sampler, RID p_dest_framebuffer, RID p_resolved_framebuffer) {
	Ref<RenderSceneBuffersRD> render_buffers = p_render_data->render_buffers;
	const RenderSceneDataRD *scene_data = p_render_data->scene_data;
	if (render_buffers->get_view_count() > 1) {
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
		Color captured_light;
		uint32_t lighting_index = 0;
		RID extra_buffer;
		ExtraType extra_type = EXTRA_TYPE_NONE;
		const GaussianSplatStorage::Instance *instance = nullptr;
		uint32_t first_candidate = 0;
		uint32_t first_chunk = 0;
		uint32_t chunk_count = 0;
	};

	LightStorage *light_storage = LightStorage::get_singleton();
	struct Light {
		uint32_t cull_mask = 0;
		bool is_static = false;
		bool is_directional = false;
		AABB aabb;
	};
	LocalVector<Light> lights;
	for (uint64_t i = 0; i < p_render_data->lights->size(); i++) {
		const RID light_instance = (*p_render_data->lights)[i];
		const RID base = light_storage->light_instance_get_base_light(light_instance);
		Light light;
		light.is_directional = light_storage->light_get_type(base) == RSE::LIGHT_DIRECTIONAL;
		if (light.is_directional) {
			if (light_storage->light_directional_get_sky_mode(base) == RSE::LIGHT_DIRECTIONAL_SKY_MODE_SKY_ONLY) {
				continue;
			}
		} else {
			// The scale of lights doesn't change their range.
			light.aabb = light_storage->light_instance_get_base_transform(light_instance).orthonormalized().xform(light_storage->light_get_aabb(base));
		}
		light.cull_mask = light_storage->light_get_cull_mask(base);
		light.is_static = light_storage->light_get_bake_mode(base) == RSE::LIGHT_BAKE_STATIC;
		lights.push_back(light);
	}

	const Transform3D view_transform = scene_data->cam_transform.affine_inverse();

	LocalVector<Batch> batches;
	chunk_candidates.clear();
	visible_chunks.clear();
	for (uint64_t i = 0; i < p_instances.size(); i++) {
		const GaussianSplatStorage::Instance *instance = storage->get_instance(p_instances[i]);
		ERR_CONTINUE(!instance);
		const GaussianSplatStorage::GaussianSplat *gaussian_splat = storage->get_gaussian_splat(instance->gaussian_splat);
		if (!gaussian_splat || gaussian_splat->count == 0) {
			continue;
		}

		Batch batch;
		batch.instance = instance;
		batch.gaussian_splat = gaussian_splat;
		batch.model_view = view_transform * instance->transform;
		if (batch.model_view.basis.determinant() == 0.0) {
			continue; // Scaled down to nothing.
		}
		batch.first_candidate = chunk_candidates.size();
		_find_chunks(gaussian_splat->chunks, batch.model_view, scene_data, instance->lod_bias);
		if (chunk_candidates.size() > batch.first_candidate) {
			batches.push_back(batch);
		}
	}

	// With too many splats, reduce the level of detail of all clouds.
	const uint32_t splat_limit = GLOBAL_GET_CACHED(uint32_t, "rendering/gaussian_splatting/max_visible_splats");
	const float max_error = _get_max_error(scene_data->screen_mesh_lod_threshold, splat_limit > 0 ? MIN(splat_limit, MAX_SPLATS) : MAX_SPLATS);

	LocalVector<LightingSettings> lighting_settings;
	LocalVector<BakedLightGrid> baked_light_grids;
	Vector<RID> baked_light_textures;
	bool use_lighting = false;
	bool use_estimated_normals = false;
	bool use_baked_normals = false;
	bool use_paint = false;
	uint32_t total_count = 0;
	for (uint32_t i = 0; i < batches.size(); i++) {
		Batch &batch = batches[i];
		const GaussianSplatStorage::Instance *instance = batch.instance;
		const GaussianSplatStorage::GaussianSplat *gaussian_splat = batch.gaussian_splat;

		// Lights are in the space of the cloud here.
		const Transform3D to_local = instance->transform.affine_inverse();
		LocalVector<AABB> light_aabbs;
		for (const Light &light : lights) {
			light_aabbs.push_back(light.is_directional ? AABB() : to_local.xform(light.aabb));
		}
		LocalVector<bool> light_reaches;
		light_reaches.resize_initialized(lights.size());

		batch.first_chunk = visible_chunks.size();
		const uint32_t last_candidate = i + 1 < batches.size() ? batches[i + 1].first_candidate : chunk_candidates.size();
		for (uint32_t j = batch.first_candidate; j < last_candidate; j++) {
			const ChunkCandidate &candidate = chunk_candidates[j];
			const float weight = RendererGaussianSplatStorage::get_lod_weight(candidate.error, candidate.parent_error, max_error);
			if (weight <= 0.0f) {
				continue;
			}
			if (candidate.splat_count > MAX_SPLATS - total_count || visible_chunks.size() == MAX_VISIBLE_CHUNKS) {
				WARN_PRINT_ONCE(vformat("Too many Gaussian splats in view, only %d can be rendered at once. Some will be missing.", MAX_SPLATS));
				break;
			}
			const RendererGaussianSplatStorage::Chunk &chunk = gaussian_splat->chunks[candidate.index];
			visible_chunks.push_back({ chunk.first_splat, chunk.splat_count, weight });
			total_count += chunk.splat_count;
			for (uint32_t k = 0; k < lights.size(); k++) {
				light_reaches[k] = light_reaches[k] || lights[k].is_directional || light_aabbs[k].intersects(chunk.get_aabb());
			}
		}
		batch.chunk_count = visible_chunks.size() - batch.first_chunk;

		LightingSettings settings = {};
		const bool has_paint = gaussian_splat->paint_buffer.is_valid();
		if (has_paint) {
			// Baked in too.
			batch.captured_light = Color(1, 1, 1);
			batch.extra_buffer = gaussian_splat->paint_buffer;
			batch.extra_type = EXTRA_TYPE_PAINT;
			settings.baked_light = BAKED_LIGHT_IN_COLOR;
			settings.use_baked_normals = gaussian_splat->paint_has_normals;
		} else {
			batch.captured_light = instance->captured_light;
		}
		if (!has_paint && instance->baked_light_textures[0].is_valid() && instance->scene_light_energy > 0.0f) {
			const Transform3D grid_to_view = batch.model_view * instance->baked_light_transform;
			if (baked_light_grids.size() == MAX_BAKED_LIGHTS) {
				WARN_PRINT_ONCE(vformat("Too many Gaussian splats with baked light in view, only %d can be used at once. Others use real-time lights.", MAX_BAKED_LIGHTS));
			} else if (grid_to_view.basis.determinant() != 0.0) {
				const Vector3i size = instance->baked_light_size;
				const Vector3i indirect_size = RendererGaussianSplatStorage::get_indirect_light_size(size);
				BakedLightGrid grid = {};
				MaterialStorage::store_transform(grid_to_view.affine_inverse(), grid.view_to_grid);
				float cell_size = 0.0f;
				for (int j = 0; j < 3; j++) {
					grid.extents[j] = grid_to_view.basis.get_column(j).length();
					// Cells of indirect light are twice as large, so they cover more if the size is odd.
					grid.indirect_scale[j] = size[j] * 0.5f / indirect_size[j];
					cell_size = MAX(cell_size, grid.extents[j] / size[j]);
				}
				grid.normal_offset = cell_size * BAKED_LIGHT_NORMAL_OFFSET;
				baked_light_grids.push_back(grid);
				for (const RID &texture : instance->baked_light_textures) {
					baked_light_textures.push_back(texture);
				}

				// This already includes static lights.
				settings.baked_light = baked_light_grids.size();
				settings.scene_light_energy = instance->scene_light_energy;
				settings.surface_shading = instance->surface_shading;
			}
		}
		settings.layer_mask = instance->layer_mask;
		if (!has_paint && instance->normal_buffer.is_valid() && instance->normal_count == gaussian_splat->count) {
			batch.extra_buffer = instance->normal_buffer;
			batch.extra_type = EXTRA_TYPE_NORMALS;
			settings.use_baked_normals = 1;
		}
		settings.captured_light[0] = batch.captured_light.r;
		settings.captured_light[1] = batch.captured_light.g;
		settings.captured_light[2] = batch.captured_light.b;
		for (uint32_t j = 0; j < lights.size(); j++) {
			const Light &light = lights[j];
			if ((light.cull_mask & settings.layer_mask) && !(light.is_static && settings.baked_light) && light_reaches[j]) {
				settings.scene_light_energy = instance->scene_light_energy;
				settings.surface_shading = instance->surface_shading;
				break;
			}
		}
		use_lighting = use_lighting || settings.scene_light_energy > 0.0f;
		use_paint = use_paint || (has_paint && settings.scene_light_energy > 0.0f);
		if (settings.scene_light_energy > 0.0f && settings.surface_shading > 0.0f) {
			use_baked_normals = use_baked_normals || settings.use_baked_normals;
			use_estimated_normals = use_estimated_normals || !settings.use_baked_normals;
		}
		while (batch.lighting_index < lighting_settings.size() && memcmp(&lighting_settings[batch.lighting_index], &settings, sizeof(LightingSettings)) != 0) {
			batch.lighting_index++;
		}
		if (batch.lighting_index == MAX_LIGHTING_SETTINGS) {
			WARN_PRINT_ONCE(vformat("Too many different lighting settings for Gaussian splats in view, only %d can be used at once. Some will have the wrong lighting.", MAX_LIGHTING_SETTINGS));
			batch.lighting_index = 0;
		} else if (batch.lighting_index == lighting_settings.size()) {
			lighting_settings.push_back(settings);
		}
	}

	if (visible_chunks.is_empty()) {
		return;
	}
	use_baked_normals = use_baked_normals || use_paint; // There is no variant without them.

	RD::get_singleton()->draw_command_begin_label("Gaussian Splats");

	Ref<ViewBuffers> buffers;
	if (render_buffers->has_custom_data(RB_SCOPE_GAUSSIAN_SPLATS)) {
		buffers = render_buffers->get_custom_data(RB_SCOPE_GAUSSIAN_SPLATS);
	} else {
		buffers.instantiate();
		render_buffers->set_custom_data(RB_SCOPE_GAUSSIAN_SPLATS, buffers);
	}
	const Size2i size = render_buffers->get_internal_size();
	const LightingMode lighting_mode = _get_lighting_mode(use_lighting, use_baked_normals, use_paint);
	buffers->update(total_count, visible_chunks.size(), size, lighting_mode);

	ViewUBO view_ubo = {};
	const Projection projection = scene_data->get_cam_projection();
	MaterialStorage::store_camera(projection, view_ubo.projection);
	MaterialStorage::store_camera(projection.inverse(), view_ubo.inv_projection);
	view_ubo.half_size[0] = size.width * 0.5f;
	view_ubo.half_size[1] = size.height * 0.5f;
	view_ubo.near_distance = scene_data->z_near;
	RD::get_singleton()->buffer_update(buffers->view_uniform_buffer, 0, sizeof(ViewUBO), &view_ubo);

	if (use_lighting) {
		RD::get_singleton()->buffer_update(buffers->lighting_uniform_buffer, 0, lighting_settings.size() * sizeof(LightingSettings), lighting_settings.ptr());
		if (!baked_light_grids.is_empty()) {
			RD::get_singleton()->buffer_update(buffers->lighting_uniform_buffer, offsetof(LightingUBO, grids), baked_light_grids.size() * sizeof(BakedLightGrid), baked_light_grids.ptr());
		}
		while (baked_light_textures.size() < int(MAX_BAKED_LIGHTS) * RendererGaussianSplatStorage::BAKED_LIGHT_TEXTURE_MAX) {
			baked_light_textures.push_back(TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK));
		}
	}

	RD::get_singleton()->buffer_update(buffers->chunk_buffer, 0, visible_chunks.size() * sizeof(VisibleChunk), visible_chunks.ptr());

	const State state = {};
	RD::get_singleton()->buffer_update(buffers->state_buffer, 0, sizeof(State), &state);

	RID project_shader = project.shader.version_get_shader(project.shader_version, lighting_mode);
	RID setup_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_SETUP);
	ERR_FAIL_COND(project_shader.is_null() || setup_shader.is_null());

	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->projected_buffer);
	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->state_buffer);
	RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, buffers->view_uniform_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, buffers->sort_buffers[0]);
	RD::Uniform u_chunks(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, buffers->chunk_buffer);

	RID project_uniform_set;
	if (use_lighting) {
		RD::Uniform u_surfaces(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, buffers->surface_buffer);
		project_uniform_set = uniform_set_cache->get_cache(project_shader, 0, u_projected, u_state, u_view, u_sort, u_surfaces, u_chunks);
	} else {
		project_uniform_set = uniform_set_cache->get_cache(project_shader, 0, u_projected, u_state, u_view, u_sort, u_chunks);
	}

	RENDER_TIMESTAMP("> Gaussian Splats");
	RENDER_TIMESTAMP("Project Splats");

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, project.pipelines[lighting_mode]);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, project_uniform_set, 0);

	for (const Batch &batch : batches) {
		if (batch.chunk_count == 0) {
			continue;
		}
		RD::Uniform u_splats(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, batch.gaussian_splat->splat_buffer);
		RD::Uniform u_sh(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, batch.gaussian_splat->sh_buffer);

		const Vector3 camera_position = batch.model_view.affine_inverse().origin;

		ProjectPushConstant push_constant = {};
		MaterialStorage::store_transform_transposed_3x4(batch.model_view, push_constant.model_view);
		push_constant.camera_position[0] = camera_position.x;
		push_constant.camera_position[1] = camera_position.y;
		push_constant.camera_position[2] = camera_position.z;
		push_constant.first_chunk = batch.first_chunk;
		push_constant.sh_degree = batch.gaussian_splat->sh_degree;
		push_constant.sh_stride = RendererGaussianSplatStorage::get_sh_stride(batch.gaussian_splat->sh_degree) / sizeof(uint32_t);
		push_constant.lighting_index = batch.lighting_index;
		push_constant.extra_type = batch.extra_type;
		push_constant.captured_light[0] = use_lighting ? 1.0f : batch.captured_light.r;
		push_constant.captured_light[1] = use_lighting ? 1.0f : batch.captured_light.g;
		push_constant.captured_light[2] = use_lighting ? 1.0f : batch.captured_light.b;

		RID splat_uniform_set;
		if (use_baked_normals) {
			RD::Uniform u_extras(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, batch.extra_buffer.is_valid() ? batch.extra_buffer : MeshStorage::get_singleton()->get_default_rd_storage_buffer());
			splat_uniform_set = uniform_set_cache->get_cache(project_shader, 1, u_splats, u_sh, u_extras);
		} else {
			splat_uniform_set = uniform_set_cache->get_cache(project_shader, 1, u_splats, u_sh);
		}
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, splat_uniform_set, 1);
		RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ProjectPushConstant));
		RD::get_singleton()->compute_list_dispatch(compute_list, batch.chunk_count, 1, 1);
	}

	// Now that the number of visible splats is known, prepare the dispatches that depend on it.

	RD::get_singleton()->compute_list_add_barrier(compute_list);

	RD::Uniform u_setup_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->state_buffer);
	RD::Uniform u_setup_dispatch(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->dispatch_buffer);
	BinPushConstant setup_push_constant = _get_bin_push_constant(buffers);
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bin.pipelines[BIN_MODE_SETUP]);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(setup_shader, 0, u_setup_state, u_setup_dispatch), 0);
	RD::get_singleton()->compute_list_set_push_constant(compute_list, &setup_push_constant, sizeof(BinPushConstant));
	RD::get_singleton()->compute_list_dispatch(compute_list, 1, 1, 1);

	RD::get_singleton()->compute_list_end();

	RENDER_TIMESTAMP("Sort Splats");
	_sort(buffers);

	RENDER_TIMESTAMP("Bin Splats");
	_bin(buffers);
	buffers->read_entry_count();

	RENDER_TIMESTAMP("Draw Splats");
	if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_COLOR)) {
		render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_COLOR, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
	}
	RID color = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_COLOR);
	RID surface;
	if (use_lighting) {
		if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_SURFACE)) {
			render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_SURFACE, RD::DATA_FORMAT_R32_UINT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		}
		surface = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_SURFACE);
	}
	RID baked_normals;
	if (use_baked_normals) {
		if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS)) {
			render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS, RD::DATA_FORMAT_R32_UINT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		}
		baked_normals = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS);
	}
	RID original_color;
	if (use_paint) {
		if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_ORIGINAL_COLOR)) {
			render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_ORIGINAL_COLOR, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		}
		original_color = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_ORIGINAL_COLOR);
	}
	// Reflection probes have their own depth buffer.
	const RID depth = p_render_data->reflection_probe.is_valid() ? light_storage->reflection_probe_instance_get_depth_texture(p_render_data->reflection_probe) : render_buffers->get_depth_texture();
	_raster(buffers, depth, color, surface, baked_normals, original_color, size);

	RENDER_TIMESTAMP(use_lighting ? "Light and Composite Splats" : "Composite Splats");
	RID normals;
	if (use_lighting) {
		normals = TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		if (use_estimated_normals) {
			if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_NORMALS)) {
				render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_NORMALS, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, (size + Size2i(NORMAL_SCALE - 1, NORMAL_SCALE - 1)) / NORMAL_SCALE);
			}
			normals = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_NORMALS);
			_composite(buffers, p_render_data, p_shadow_sampler, color, surface, RID(), RID(), RID(), baked_light_textures, FramebufferCacheRD::get_singleton()->get_cache(normals));
		}
	}
	_composite(buffers, p_render_data, p_shadow_sampler, color, surface, normals, baked_normals, original_color, baked_light_textures, p_dest_framebuffer);
	if (p_resolved_framebuffer.is_valid()) {
		_composite(buffers, p_render_data, p_shadow_sampler, color, surface, normals, baked_normals, original_color, baked_light_textures, p_resolved_framebuffer);
	}

	RENDER_TIMESTAMP("< Gaussian Splats");
	RD::get_singleton()->draw_command_end_label();
}

GaussianSplats::GaussianSplats(uint32_t p_max_directional_lights) {
	Vector<String> lighting_modes;
	lighting_modes.push_back("");
	lighting_modes.push_back("\n#define USE_LIGHTING\n");
	lighting_modes.push_back("\n#define USE_LIGHTING\n#define USE_BAKED_NORMALS\n");
	lighting_modes.push_back("\n#define USE_LIGHTING\n#define USE_BAKED_NORMALS\n#define USE_PAINT\n");

	project.shader.initialize(lighting_modes);
	project.shader_version = project.shader.version_create();
	for (int i = 0; i < LIGHTING_MODE_MAX; i++) {
		project.pipelines[i] = RD::get_singleton()->compute_pipeline_create(project.shader.version_get_shader(project.shader_version, i));
	}

	Vector<String> sort_modes;
	sort_modes.push_back("\n#define MODE_COUNT\n");
	sort_modes.push_back("\n#define MODE_SCATTER\n");

	sort.shader.initialize(sort_modes);
	sort.shader_version = sort.shader.version_create();
	for (int i = 0; i < SORT_MODE_MAX; i++) {
		sort.pipelines[i] = RD::get_singleton()->compute_pipeline_create(sort.shader.version_get_shader(sort.shader_version, i));
	}

	Vector<String> scan_modes;
	scan_modes.push_back("\n#define MODE_REDUCE\n");
	scan_modes.push_back("\n#define MODE_SCAN\n");

	scan.shader.initialize(scan_modes);
	scan.shader_version = scan.shader.version_create();
	for (int i = 0; i < SCAN_MODE_MAX; i++) {
		scan.pipelines[i] = RD::get_singleton()->compute_pipeline_create(scan.shader.version_get_shader(scan.shader_version, i));
	}

	Vector<String> bin_modes;
	bin_modes.push_back("\n#define MODE_SETUP\n");
	bin_modes.push_back("\n#define MODE_COUNT\n");
	bin_modes.push_back("\n#define MODE_SCATTER\n");

	bin.shader.initialize(bin_modes);
	bin.shader_version = bin.shader.version_create();
	for (int i = 0; i < BIN_MODE_MAX; i++) {
		bin.pipelines[i] = RD::get_singleton()->compute_pipeline_create(bin.shader.version_get_shader(bin.shader_version, i));
	}

	raster.shader.initialize(lighting_modes);
	raster.shader_version = raster.shader.version_create();
	for (int i = 0; i < LIGHTING_MODE_MAX; i++) {
		raster.pipelines[i] = RD::get_singleton()->compute_pipeline_create(raster.shader.version_get_shader(raster.shader_version, i));
	}

	// Colors have premultiplied alpha.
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

	String composite_defines = "\n#define MAX_VIEWS " + itos(RendererSceneRender::MAX_RENDER_VIEWS) + "\n";
	composite_defines += "\n#define MAX_BAKED_LIGHTS " + itos(MAX_BAKED_LIGHTS) + "\n";
	composite_defines += "\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS " + itos(p_max_directional_lights) + "\n";
#ifdef REAL_T_IS_DOUBLE
	composite_defines += "\n#define USE_DOUBLE_PRECISION\n";
#endif
	Vector<String> composite_modes = lighting_modes;
	composite_modes.push_back("\n#define USE_LIGHTING\n#define MODE_NORMALS\n");
	composite.shader.initialize(composite_modes, composite_defines);
	composite.shader_version = composite.shader.version_create();
	for (int i = 0; i < LIGHTING_MODE_MAX; i++) {
		composite.pipelines[i].setup(composite.shader.version_get_shader(composite.shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), blend_state, 0);
	}
	composite.pipelines[COMPOSITE_MODE_NORMALS].setup(composite.shader.version_get_shader(composite.shader_version, COMPOSITE_MODE_NORMALS), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), RD::PipelineColorBlendState::create_disabled(), 0);
}

GaussianSplats::~GaussianSplats() {
	project.shader.version_free(project.shader_version);
	sort.shader.version_free(sort.shader_version);
	scan.shader.version_free(scan.shader_version);
	bin.shader.version_free(bin.shader_version);
	raster.shader.version_free(raster.shader_version);
	composite.shader.version_free(composite.shader_version);
}
