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
#include "servers/rendering/renderer_rd/environment/fog.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/storage/environment_storage.h"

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
		lighting_uniform_buffer = rd->uniform_buffer_create(MAX_LIGHTING_SETTINGS * sizeof(LightingSettings));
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

void GaussianSplats::ViewBuffers::read_state() {
	if (reading_state) {
		return;
	}
	// The buffers can be freed before the result arrives, which isn't an error.
	const Callable callback = callable_mp_static(&ViewBuffers::_state_read).bind(uint64_t(get_instance_id()));
	reading_state = RD::get_singleton()->buffer_get_data_async(state_buffer, callback, 0, sizeof(State)) == OK;
}

void GaussianSplats::ViewBuffers::_state_read(const Vector<uint8_t> &p_data, uint64_t p_view_buffers) {
	ViewBuffers *view_buffers = ObjectDB::get_instance<ViewBuffers>(ObjectID(p_view_buffers));
	if (view_buffers == nullptr) {
		return;
	}
	view_buffers->reading_state = false;
	ERR_FAIL_COND(p_data.size() != sizeof(State));
	State state;
	memcpy(&state, p_data.ptr(), sizeof(State));
	view_buffers->last_entry_count = state.entry_count;
	view_buffers->last_visible_count = state.visible_count;
}

void GaussianSplats::ViewBuffers::free_data() {
	for (RID *buffer : { &view_uniform_buffer, &state_buffer, &dispatch_buffer, &chunk_buffer, &projected_buffer, &sort_buffers[0], &sort_buffers[1], &offset_buffer, &entry_buffer, &lighting_uniform_buffer, &motion_uniform_buffer, &surface_buffer }) {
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

// The first one that belongs to a chunk of the cloud, or a later one.
static uint32_t _find_light_chunk(const LocalVector<RendererGaussianSplatStorage::BakedLightChunk> &p_chunks, uint32_t p_chunk) {
	uint32_t low = 0;
	uint32_t high = p_chunks.size();
	while (low < high) {
		const uint32_t middle = (low + high) / 2;
		if (p_chunks[middle].chunk < p_chunk) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	return low;
}

float GaussianSplats::Brightness::get(const RendererGaussianSplatStorage::Chunk &p_chunk, uint32_t p_index) const {
	const auto get_light = [&](int p_light) { return chunks[p_light] ? (*chunks[p_light])[p_index] : captured; };
	float result = get_light(0);
	if (baked_light_blend > 0.0f) {
		// Linear light is blended, so the brighter one counts more. This is close to it.
		const float other = get_light(1);
		result = Math::sqrt(Math::lerp(result * result, other * other, baked_light_blend));
	}
	result *= exposure;

	// Real-time lights make the captured colors visible. This fades out around them, so that detail doesn't appear suddenly
	// when they move.
	constexpr float FADE_SIZE = 0.1f;
	for (const AABB &light : lights) {
		if (result >= 1.0f) {
			break;
		}
		float distance_squared = 0.0f;
		for (int i = 0; i < 3; i++) {
			const float offset = MAX(MAX(p_chunk.position[i] - float(light.position[i] + light.size[i]), float(light.position[i]) - p_chunk.position[i] - p_chunk.size[i]), 0.0f);
			distance_squared += offset * offset;
		}
		const float fade_distance = MAX(float(light.get_longest_axis_size()) * FADE_SIZE, 1e-6f);
		if (distance_squared < fade_distance * fade_distance) {
			result = MAX(result, Math::lerp(1.0f, result, Math::sqrt(distance_squared) / fade_distance));
		}
	}
	return CLAMP(result, MIN_BRIGHTNESS, 1.0f);
}

void GaussianSplats::_find_chunks(const GaussianSplatStorage::GaussianSplat *p_gaussian_splat, const GaussianSplatView &p_view, float p_max_error) {
	const LocalVector<RendererGaussianSplatStorage::Chunk> &chunks = GaussianSplatStorage::get_singleton()->gaussian_splat_get_chunks(p_gaussian_splat);
	const GaussianSplatStream *stream = p_gaussian_splat->stream.ptr();

	// The allowed error can be raised later to draw fewer splats, but it's never lower than this.
	const float finest_error = p_max_error * RendererGaussianSplatStorage::LOD_FADE_START;

	// Parents come after the chunks below them, and enclose them. Going backwards allows to skip those that aren't
	// visible, or that are too detailed. The error of parents on the screen is never lower either, see get_lod_weight().
	constexpr float NOT_VISIBLE = -1.0f;
	chunk_errors.resize(chunks.size());
	chunk_min_fades.resize(chunks.size());
	chunk_planes.resize(chunks.size());
	for (uint32_t i = chunks.size(); i > 0; i--) {
		const uint32_t index = i - 1;
		const RendererGaussianSplatStorage::Chunk &chunk = chunks[index];
		const bool has_parent = chunk.parent != RendererGaussianSplatStorage::NO_PARENT;
		const float parent_error = has_parent ? chunk_errors[chunk.parent] : float(Math::INF);
		chunk_errors[index] = NOT_VISIBLE;
		if (parent_error <= finest_error) {
			continue;
		}
		const float parent_min_fade = has_parent ? chunk_min_fades[chunk.parent] : 0.0f;
		if (stream && (parent_min_fade >= 1.0f || stream->slots[index] == GaussianSplatStream::NONE)) {
			continue; // The parent replaces it.
		}
		// Only check the planes that cross the parent.
		if (!p_view.is_visible(chunk, has_parent ? chunk_planes[chunk.parent] : GaussianSplatView::ALL_PLANES, chunk_planes[index])) {
			continue;
		}
		const float error = p_view.get_error(chunk) * (brightness.is_full ? 1.0f : brightness.get(chunk, index));
		chunk_errors[index] = MIN(error, parent_error); // Rounding could make it larger otherwise.
		chunk_min_fades[index] = stream ? MAX(1.0f - stream->details[index], parent_min_fade) : 0.0f;
		chunk_candidates.push_back({ index, chunk.splat_count, 1, chunk_errors[index], parent_error, chunk_min_fades[index], parent_min_fade });
	}
}

float GaussianSplats::_get_max_error(float p_max_error, uint32_t p_max_splats) const {
	const auto fits = [&](float p_error) {
		uint64_t splat_count = 0;
		uint32_t chunk_count = 0;
		for (const ChunkCandidate &candidate : chunk_candidates) {
			if (candidate.get_weight(p_error) > 0.0f) {
				splat_count += candidate.splat_count;
				chunk_count += candidate.chunk_count;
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
	const LightingMode lighting_mode = _get_lighting_mode(p_dest_surface.is_valid(), p_dest_original_color.is_valid());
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

void GaussianSplats::_composite(const Ref<ViewBuffers> &p_buffers, const RenderDataRD *p_render_data, RID p_shadow_sampler, RID p_radiance_texture, RID p_source_color, RID p_source_surface, RID p_source_normals, RID p_source_baked_normals, RID p_source_original_color, RID p_dest_framebuffer) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	const LightingMode lighting_mode = _get_lighting_mode(p_source_surface.is_valid(), p_source_original_color.is_valid());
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
		if (mode == COMPOSITE_MODE_NORMALS) {
			source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting);
		} else {
			RD::Uniform u_source_normals(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ sampler, p_source_normals }));
			if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_PAINT) {
				RD::Uniform u_source_baked_normals(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5, Vector<RID>({ sampler, p_source_baked_normals }));
				RD::Uniform u_source_original_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, Vector<RID>({ sampler, p_source_original_color }));
				source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting, u_source_normals, u_source_baked_normals, u_source_original_color);
			} else {
				source_uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_lighting, u_source_normals);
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

		push_constant.fog_flags = _get_fog_flags(p_render_data);
		RID volumetric_fog_texture = texture_storage->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_3D_BLACK);
		if (push_constant.fog_flags & FOG_FLAG_VOLUMETRIC) {
			const Ref<Fog::VolumetricFog> fog = p_render_data->render_buffers->get_custom_data(RB_SCOPE_FOG);
			volumetric_fog_texture = fog->fog_map;
			push_constant.volumetric_fog_inv_length = fog->length > 0.0f ? 1.0f / fog->length : 1.0f;
			push_constant.volumetric_fog_detail_spread = fog->spread > 0.0f ? 1.0f / fog->spread : 1.0f;
		}
		RID radiance_texture = p_radiance_texture;
		if (radiance_texture.is_null()) {
			radiance_texture = texture_storage->texture_rd_get_default(RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array() ? TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		}
		RD::Uniform u_volumetric_fog(RD::UNIFORM_TYPE_TEXTURE, 11, volumetric_fog_texture);
		RD::Uniform u_radiance(RD::UNIFORM_TYPE_TEXTURE, 12, radiance_texture);
		light_uniform_set = uniform_set_cache->get_cache(shader, 1, u_scene_data, u_omni_lights, u_spot_lights, u_area_lights, u_directional_lights, u_cluster, u_shadow_atlas, u_directional_shadow_atlas, u_area_light_atlas, u_shadow_sampler, u_linear_sampler, u_volumetric_fog, u_radiance);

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

void GaussianSplats::_write_depth(const Ref<ViewBuffers> &p_buffers, RID p_source_color, RID p_source_surface, RID p_dest_framebuffer, bool p_motion_vectors) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	const CompositeMode mode = p_motion_vectors ? COMPOSITE_MODE_DEPTH_AND_MOTION_VECTORS : COMPOSITE_MODE_DEPTH;
	RID shader = composite.shader.version_get_shader(composite.shader_version, mode);
	ERR_FAIL_COND(shader.is_null());

	RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RD::Uniform u_source_color(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_source_color }));
	RD::Uniform u_source_surface(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ sampler, p_source_surface }));
	RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, p_buffers->view_uniform_buffer);
	RID uniform_set;
	if (p_motion_vectors) {
		RD::Uniform u_motion(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 3, p_buffers->motion_uniform_buffer);
		uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view, u_motion);
	} else {
		uniform_set = uniform_set_cache->get_cache(shader, 0, u_source_color, u_source_surface, u_view);
	}

	RD::DrawListID draw_list = rd->draw_list_begin(p_dest_framebuffer);
	rd->draw_list_bind_render_pipeline(draw_list, composite.pipelines[mode].get_render_pipeline(RD::INVALID_ID, rd->framebuffer_get_format(p_dest_framebuffer)));
	rd->draw_list_bind_uniform_set(draw_list, uniform_set, 0);
	rd->draw_list_draw(draw_list, false, 1u, 3u);
	rd->draw_list_end();
}

uint32_t GaussianSplats::_get_fog_flags(const RenderDataRD *p_render_data) {
	const RendererSceneRenderRD *scene_render = RendererSceneRenderRD::get_singleton();
	uint32_t flags = 0;
	if (p_render_data->environment.is_valid() && scene_render->environment_get_fog_enabled(p_render_data->environment)) {
		flags |= FOG_FLAG_ENABLED;
		if (scene_render->environment_get_fog_mode(p_render_data->environment) == RSE::ENV_FOG_MODE_DEPTH) {
			flags |= FOG_FLAG_DEPTH;
		}
	}
	if (p_render_data->reflection_probe.is_null() && p_render_data->render_buffers->has_custom_data(RB_SCOPE_FOG)) {
		flags |= FOG_FLAG_VOLUMETRIC;
	}
	if (flags != 0 && scene_render->fog_use_legacy_blending_get()) {
		flags |= FOG_FLAG_LEGACY_BLENDING;
	}
	return flags;
}

void GaussianSplats::render(const RenderDataRD *p_render_data, const PagedArray<RID> &p_instances, RID p_shadow_sampler, RID p_radiance_texture, RID p_dest_framebuffer, RID p_resolved_framebuffer, RID p_depth_framebuffer) {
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
		Color captured_light; // Of the splats, or white if it is applied together with the light of the scene.
		uint32_t lighting_index = 0;
		const GaussianSplatStorage::Instance *instance = nullptr;
		GaussianSplatView view;
		uint32_t first_candidate = 0;
		bool has_baked_light = false; // Also if none of it is left after blending.
		const GaussianSplatStorage::BakedLight *baked_lights[2] = {};
		float baked_light_blend = 0.0f; // Of the second one. Between 0 and 1 only if both are needed.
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

	// Exposure can make dark splats brighter after they are drawn, and fog shows the shape of black ones.
	const uint32_t fog_flags = _get_fog_flags(p_render_data);
	const bool uses_auto_exposure = RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes);
	brightness.exposure = p_render_data->environment.is_valid() ? Math::pow(MAX(RendererEnvironmentStorage::get_singleton()->environment_get_exposure(p_render_data->environment), 1.0f), 1.0f / 2.4f) : 1.0f;

	LocalVector<Batch> batches;
	chunk_candidates.clear();
	visible_chunks.clear();
	chunk_ranges.clear();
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
		for (int j = 0; j < 2; j++) {
			batch.baked_lights[j] = storage->get_baked_light(instance->baked_lights[j], gaussian_splat);
			batch.has_baked_light = batch.has_baked_light || batch.baked_lights[j];
		}
		if (batch.has_baked_light) {
			batch.baked_light_blend = instance->baked_light_blend;
			if (batch.baked_light_blend >= 1.0f) {
				batch.baked_lights[0] = batch.baked_lights[1];
				batch.baked_light_blend = 0.0f;
			}
			if (batch.baked_light_blend <= 0.0f) {
				batch.baked_lights[1] = nullptr;
			}
		}

		const Color &captured_light = instance->captured_light;
		brightness.captured = Math::pow(CLAMP(MAX(MAX(captured_light.r, captured_light.g), captured_light.b), 0.0f, 1.0f), 1.0f / 2.4f);
		brightness.baked_light_blend = batch.baked_light_blend;
		brightness.is_full = uses_auto_exposure || fog_flags != 0 || (!batch.baked_lights[0] && !batch.baked_lights[1] && brightness.captured * brightness.exposure >= 1.0f);
		for (int j = 0; j < 2; j++) {
			brightness.chunks[j] = batch.baked_lights[j] ? &batch.baked_lights[j]->chunk_brightness : nullptr;
			// Another cloud can have as many splats, but not the same chunks.
			brightness.is_full = brightness.is_full || (brightness.chunks[j] && brightness.chunks[j]->size() != storage->gaussian_splat_get_chunks(gaussian_splat).size());
		}
		brightness.lights.clear();
		if (!brightness.is_full && instance->scene_light_energy > 0.0f) {
			const Transform3D to_local = instance->transform.affine_inverse();
			for (const Light &light : lights) {
				if ((light.cull_mask & instance->layer_mask) && !(light.is_static && batch.has_baked_light)) {
					brightness.is_full = brightness.is_full || light.is_directional;
					brightness.lights.push_back(to_local.xform(light.aabb));
				}
			}
		}

		batch.first_candidate = chunk_candidates.size();
		batch.view.setup(scene_data->cam_projection, batch.model_view, scene_data->cam_orthogonal, scene_data->z_near, scene_data->z_far, instance->lod_bias);
		if (instance->relief_buffer.is_valid()) {
			batch.view.grow(instance->relief_depth);
		}
		_find_chunks(gaussian_splat, batch.view, scene_data->screen_mesh_lod_threshold);
		if (chunk_candidates.size() == batch.first_candidate) {
			continue;
		}

		for (const GaussianSplatStorage::BakedLight *baked_light : batch.baked_lights) {
			if (!baked_light || baked_light->chunks.is_empty()) {
				continue;
			}
			for (uint32_t j = batch.first_candidate; j < chunk_candidates.size(); j++) {
				ChunkCandidate &candidate = chunk_candidates[j];
				for (uint32_t k = _find_light_chunk(baked_light->chunks, candidate.index); k < baked_light->chunks.size() && baked_light->chunks[k].chunk == candidate.index; k++) {
					candidate.splat_count += baked_light->chunks[k].splat_count;
					candidate.chunk_count++;
				}
			}
		}
		batches.push_back(batch);
	}

	// With too many splats, reduce the level of detail of all clouds.
	const uint32_t splat_limit = GLOBAL_GET_CACHED(uint32_t, "rendering/gaussian_splatting/max_visible_splats");
	const float max_error = _get_max_error(scene_data->screen_mesh_lod_threshold, splat_limit > 0 ? MIN(splat_limit, MAX_SPLATS) : MAX_SPLATS);

	LocalVector<LightingSettings> lighting_settings;
	LocalVector<Motion> motions; // For each of the lighting settings.
	bool use_lighting = p_depth_framebuffer.is_valid() || fog_flags != 0;
	const bool use_motion_vectors = p_depth_framebuffer.is_valid() && scene_data->calculate_motion_vectors && p_render_data->reflection_probe.is_null();
	Projection previous_projection;
	previous_projection.set_depth_correction(scene_data->flip_y);
	previous_projection = previous_projection * scene_data->prev_cam_projection * Projection(scene_data->prev_cam_transform.affine_inverse());
	bool use_estimated_normals = false;
	bool use_paint = false;
	uint32_t total_count = 0;
	for (uint32_t i = 0; i < batches.size(); i++) {
		Batch &batch = batches[i];
		const GaussianSplatStorage::Instance *instance = batch.instance;
		const GaussianSplatStorage::GaussianSplat *gaussian_splat = batch.gaussian_splat;
		const LocalVector<RendererGaussianSplatStorage::Chunk> &chunks = storage->gaussian_splat_get_chunks(gaussian_splat);
		storage->add_stream_view(gaussian_splat, batch.view, max_error);

		// Lights are in the space of the cloud here.
		const Transform3D to_local = instance->transform.affine_inverse();
		LocalVector<AABB> light_aabbs;
		for (const Light &light : lights) {
			light_aabbs.push_back(light.is_directional ? AABB() : to_local.xform(light.aabb).grow(instance->relief_depth));
		}
		LocalVector<bool> light_reaches;
		light_reaches.resize_initialized(lights.size());

		const uint32_t first_chunk = visible_chunks.size();
		uint32_t light_chunk_count = 0;
		for (LocalVector<VisibleChunk> &light_chunks : visible_light_chunks) {
			light_chunks.clear();
		}
		const uint32_t last_candidate = i + 1 < batches.size() ? batches[i + 1].first_candidate : chunk_candidates.size();
		for (uint32_t j = batch.first_candidate; j < last_candidate; j++) {
			const ChunkCandidate &candidate = chunk_candidates[j];
			const float weight = candidate.get_weight(max_error);
			if (weight <= 0.0f) {
				continue;
			}
			if (candidate.splat_count > MAX_SPLATS - total_count || visible_chunks.size() + light_chunk_count + candidate.chunk_count > MAX_VISIBLE_CHUNKS) {
				WARN_PRINT_ONCE(vformat("Too many Gaussian splats in view, only %d can be rendered at once. Some will be missing.", MAX_SPLATS));
				break;
			}
			const RendererGaussianSplatStorage::Chunk &chunk = chunks[candidate.index];
			visible_chunks.push_back({ storage->gaussian_splat_get_first_splat(gaussian_splat, candidate.index), chunk.splat_count, weight, storage->gaussian_splat_get_first_sh(gaussian_splat, candidate.index), chunk.first_splat });
			total_count += candidate.splat_count;
			for (int k = 0; k < 2; k++) {
				const GaussianSplatStorage::BakedLight *baked_light = batch.baked_lights[k];
				if (!baked_light) {
					continue;
				}
				const float light_weight = weight * (k == 0 ? 1.0f - batch.baked_light_blend : batch.baked_light_blend);
				const uint32_t sh_words = RendererGaussianSplatStorage::get_sh_stride(baked_light->sh_degree) / sizeof(uint32_t);
				for (uint32_t l = _find_light_chunk(baked_light->chunks, candidate.index); l < baked_light->chunks.size() && baked_light->chunks[l].chunk == candidate.index; l++) {
					const RendererGaussianSplatStorage::BakedLightChunk &light_chunk = baked_light->chunks[l];
					visible_light_chunks[k].push_back({ light_chunk.first_splat, light_chunk.splat_count, light_weight, light_chunk.first_splat * sh_words, baked_light->splat_count + light_chunk.first_splat });
					light_chunk_count++;
				}
			}
			for (uint32_t k = 0; k < lights.size(); k++) {
				light_reaches[k] = light_reaches[k] || lights[k].is_directional || light_aabbs[k].intersects(chunk.get_aabb());
			}
		}
		if (visible_chunks.size() > first_chunk) {
			chunk_ranges.push_back({ i, first_chunk, visible_chunks.size() - first_chunk, nullptr });
		}
		for (int j = 0; j < 2; j++) {
			if (!visible_light_chunks[j].is_empty()) {
				chunk_ranges.push_back({ i, visible_chunks.size(), visible_light_chunks[j].size(), batch.baked_lights[j] });
				for (const VisibleChunk &chunk : visible_light_chunks[j]) {
					visible_chunks.push_back(chunk);
				}
			}
		}

		LightingSettings settings = {};
		if (batch.baked_lights[0] || batch.baked_lights[1]) {
			// Baked in too.
			batch.captured_light = Color(1, 1, 1);
		} else {
			batch.captured_light = instance->captured_light;
		}
		settings.has_baked_light = batch.has_baked_light;
		settings.use_baked_normals = (batch.baked_lights[0] && batch.baked_lights[0]->has_normals) || (batch.baked_lights[1] && batch.baked_lights[1]->has_normals);
		settings.layer_mask = instance->layer_mask;
		for (uint32_t j = 0; j < lights.size(); j++) {
			const Light &light = lights[j];
			if ((light.cull_mask & settings.layer_mask) && !(light.is_static && batch.has_baked_light) && light_reaches[j]) {
				settings.scene_light_energy = instance->scene_light_energy;
				settings.surface_shading = instance->surface_shading;
				break;
			}
		}
		// The light of the scene needs the color without it. Otherwise, it's already part of each splat, as clouds with
		// different ones can overlap.
		const bool is_lit = settings.scene_light_energy > 0.0f;
		for (int j = 0; j < 3; j++) {
			settings.captured_light[j] = is_lit ? batch.captured_light[j] : 1.0f;
		}
		if (is_lit) {
			batch.captured_light = Color(1, 1, 1);
		}
		use_lighting = use_lighting || settings.scene_light_energy > 0.0f;
		use_paint = use_paint || (batch.has_baked_light && settings.scene_light_energy > 0.0f);
		use_estimated_normals = use_estimated_normals || (settings.scene_light_energy > 0.0f && settings.surface_shading > 0.0f && !settings.use_baked_normals);
		Motion motion = {};
		if (use_motion_vectors) {
			// Clouds that don't move have exactly the same.
			const Transform3D &previous_transform = storage->gaussian_splat_instance_get_previous_transform(instance);
			const Transform3D to_previous = previous_transform == instance->transform ? Transform3D(scene_data->cam_transform) : previous_transform * instance->transform.affine_inverse() * scene_data->cam_transform;
			MaterialStorage::store_camera(previous_projection * Projection(to_previous), motion.matrix);
		}
		while (batch.lighting_index < lighting_settings.size() && (memcmp(&lighting_settings[batch.lighting_index], &settings, sizeof(LightingSettings)) != 0 || memcmp(&motions[batch.lighting_index], &motion, sizeof(Motion)) != 0)) {
			batch.lighting_index++;
		}
		if (batch.lighting_index == MAX_LIGHTING_SETTINGS) {
			WARN_PRINT_ONCE(vformat("Too many different lighting settings for Gaussian splats in view, only %d can be used at once. Some will have the wrong lighting.", MAX_LIGHTING_SETTINGS));
			batch.lighting_index = 0;
		} else if (batch.lighting_index == lighting_settings.size()) {
			lighting_settings.push_back(settings);
			motions.push_back(motion);
		}
	}

	if (visible_chunks.is_empty()) {
		return;
	}

	RD::get_singleton()->draw_command_begin_label("Gaussian Splats");

	Ref<ViewBuffers> buffers;
	if (render_buffers->has_custom_data(RB_SCOPE_GAUSSIAN_SPLATS)) {
		buffers = render_buffers->get_custom_data(RB_SCOPE_GAUSSIAN_SPLATS);
	} else {
		buffers.instantiate();
		render_buffers->set_custom_data(RB_SCOPE_GAUSSIAN_SPLATS, buffers);
	}
	const Size2i size = render_buffers->get_internal_size();
	const LightingMode lighting_mode = _get_lighting_mode(use_lighting, use_paint);
	buffers->update(total_count, visible_chunks.size(), size, lighting_mode);

	if (p_render_data->render_info) {
		int *render_info = p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE];
		render_info[RSE::VIEWPORT_RENDER_INFO_GAUSSIAN_SPLATS_IN_FRAME] += total_count;
		// Only known by the GPU, so it's from a few frames ago.
		render_info[RSE::VIEWPORT_RENDER_INFO_VISIBLE_GAUSSIAN_SPLATS_IN_FRAME] += MIN(buffers->last_visible_count, total_count);
	}

	ViewUBO view_ubo = {};
	const Projection projection = scene_data->get_cam_projection();
	MaterialStorage::store_camera(projection, view_ubo.projection);
	MaterialStorage::store_camera(projection.inverse(), view_ubo.inv_projection);
	view_ubo.half_size[0] = size.width * 0.5f;
	view_ubo.half_size[1] = size.height * 0.5f;
	view_ubo.near_distance = scene_data->z_near;
	view_ubo.jitter[0] = scene_data->taa_jitter.x;
	view_ubo.jitter[1] = scene_data->taa_jitter.y;
	RD::get_singleton()->buffer_update(buffers->view_uniform_buffer, 0, sizeof(ViewUBO), &view_ubo);

	if (use_lighting) {
		RD::get_singleton()->buffer_update(buffers->lighting_uniform_buffer, 0, lighting_settings.size() * sizeof(LightingSettings), lighting_settings.ptr());
	}
	if (use_motion_vectors) {
		if (buffers->motion_uniform_buffer.is_null()) {
			buffers->motion_uniform_buffer = RD::get_singleton()->uniform_buffer_create(MAX_LIGHTING_SETTINGS * sizeof(Motion));
		}
		RD::get_singleton()->buffer_update(buffers->motion_uniform_buffer, 0, motions.size() * sizeof(Motion), motions.ptr());
	}

	RD::get_singleton()->buffer_update(buffers->chunk_buffer, 0, visible_chunks.size() * sizeof(VisibleChunk), visible_chunks.ptr());

	const State state = {};
	RD::get_singleton()->buffer_update(buffers->state_buffer, 0, sizeof(State), &state);

	RID project_shader = project.shader.version_get_shader(project.shader_version, lighting_mode);
	RID project_relief_shader = project.shader.version_get_shader(project.shader_version, lighting_mode + LIGHTING_MODE_MAX);
	RID setup_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_SETUP);
	ERR_FAIL_COND(project_shader.is_null() || project_relief_shader.is_null() || setup_shader.is_null());

	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->projected_buffer);
	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->state_buffer);
	RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, buffers->view_uniform_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, buffers->sort_buffers[0]);
	RD::Uniform u_chunks(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, buffers->chunk_buffer);

	RD::Uniform u_surfaces(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, buffers->surface_buffer);

	RENDER_TIMESTAMP("> Gaussian Splats");
	RENDER_TIMESTAMP("Project Splats");

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	const auto bind_project_pipeline = [&](bool p_relief) {
		const RID shader = p_relief ? project_relief_shader : project_shader;
		RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, project.pipelines[lighting_mode + (p_relief ? LIGHTING_MODE_MAX : 0)]);
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, use_lighting ? uniform_set_cache->get_cache(shader, 0, u_projected, u_state, u_view, u_sort, u_surfaces, u_chunks) : uniform_set_cache->get_cache(shader, 0, u_projected, u_state, u_view, u_sort, u_chunks), 0);
	};
	bool is_relief_bound = false;
	bind_project_pipeline(false);

	TextureStorage *texture_storage = TextureStorage::get_singleton();
	const RID relief_sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_LINEAR, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	const auto get_relief_texture = [&](RID p_texture, TextureStorage::DefaultRDTexture p_default) {
		const RID texture = p_texture.is_valid() ? texture_storage->texture_get_rd_texture(p_texture) : RID();
		return texture.is_valid() ? texture : texture_storage->texture_rd_get_default(p_default);
	};
	const RID empty_buffer = MeshStorage::get_singleton()->get_default_rd_storage_buffer();
	for (const ChunkRange &range : chunk_ranges) {
		const Batch &batch = batches[range.batch];
		RID splat_buffer;
		RID sh_buffer;
		RID paint_buffers[2] = { empty_buffer, empty_buffer };
		uint32_t paint_flags = 0;
		if (range.baked_light) {
			splat_buffer = range.baked_light->splat_buffer;
			sh_buffer = range.baked_light->sh_buffer;
			paint_buffers[0] = range.baked_light->paint_buffer;
			paint_flags = PAINT_FLAG_BAKED_LIGHT;
		} else {
			splat_buffer = storage->gaussian_splat_get_splat_buffer(batch.gaussian_splat);
			sh_buffer = storage->gaussian_splat_get_sh_buffer(batch.gaussian_splat);
			if (batch.baked_lights[0]) {
				paint_buffers[0] = batch.baked_lights[0]->paint_buffer;
				paint_flags |= PAINT_FLAG_BAKED_LIGHT;
			}
			if (batch.baked_lights[1]) {
				paint_buffers[1] = batch.baked_lights[1]->paint_buffer;
				paint_flags |= PAINT_FLAG_SECOND_BAKED_LIGHT;
			}
			if (batch.baked_light_blend > 0.0f) {
				paint_flags |= PAINT_FLAG_BLEND;
			}
		}
		RID highlight_buffers[2] = { empty_buffer, empty_buffer };
		uint32_t highlight_light_counts = 0;
		const float highlight_energy = batch.instance->highlight_energy * batch.instance->scene_light_energy;
		if (highlight_energy > 0.0f) {
			for (int i = 0; i < 2; i++) {
				const GaussianSplatStorage::BakedLight *baked_light = range.baked_light ? (i == 0 ? range.baked_light : nullptr) : batch.baked_lights[i];
				if (baked_light && baked_light->highlight_light_count > 0) {
					highlight_buffers[i] = baked_light->highlight_buffer;
					highlight_light_counts |= baked_light->highlight_light_count << (i * 16);
				}
			}
		}
		RD::Uniform u_splats(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, splat_buffer);
		RD::Uniform u_sh(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, sh_buffer);
		RD::Uniform u_paint(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, paint_buffers[0]);
		RD::Uniform u_second_paint(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, paint_buffers[1]);
		RD::Uniform u_highlights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, highlight_buffers[0]);
		RD::Uniform u_second_highlights(RD::UNIFORM_TYPE_STORAGE_BUFFER, 5, highlight_buffers[1]);

		const Vector3 camera_position = batch.model_view.affine_inverse().origin;

		ProjectPushConstant push_constant = {};
		MaterialStorage::store_transform_transposed_3x4(batch.model_view, push_constant.model_view);
		push_constant.camera_position[0] = camera_position.x;
		push_constant.camera_position[1] = camera_position.y;
		push_constant.camera_position[2] = camera_position.z;
		push_constant.first_chunk = range.first_chunk;
		push_constant.sh_degree = batch.instance->captured_reflections > 0.0f ? batch.gaussian_splat->sh_degree : 0;
		push_constant.sh_stride = RendererGaussianSplatStorage::get_sh_stride(batch.gaussian_splat->sh_degree) / sizeof(uint32_t);
		push_constant.lighting_index = batch.lighting_index;
		push_constant.paint_flags = paint_flags;
		push_constant.baked_light_blend = batch.baked_light_blend;
		push_constant.captured_reflections = batch.instance->captured_reflections;
		push_constant.highlight_light_counts = highlight_light_counts;
		push_constant.highlight_energy = highlight_energy;
		push_constant.highlight_roughness = batch.instance->highlight_roughness;
		push_constant.highlight_min_gloss = batch.instance->highlight_min_gloss;
		for (int i = 0; i < 3; i++) {
			push_constant.captured_light[i] = batch.captured_light[i];
			push_constant.captured_tint[i] = Math::pow(MAX(batch.instance->captured_light[i], 0.0f), 1.0f / 2.4f);
		}

		const bool has_relief = batch.instance->relief_buffer.is_valid();
		if (has_relief != is_relief_bound) {
			bind_project_pipeline(has_relief);
			is_relief_bound = has_relief;
		}
		const RID shader = has_relief ? project_relief_shader : project_shader;
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 1, u_splats, u_sh, u_paint, u_second_paint, u_highlights, u_second_highlights), 1);
		if (has_relief) {
			RD::Uniform u_heights(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ relief_sampler, get_relief_texture(batch.instance->relief_heights, TextureStorage::DEFAULT_RD_TEXTURE_BLACK) }));
			RD::Uniform u_relief_paint(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ relief_sampler, get_relief_texture(batch.instance->relief_paint, TextureStorage::DEFAULT_RD_TEXTURE_WHITE) }));
			RD::Uniform u_relief(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, batch.instance->relief_buffer);
			RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(shader, 2, u_heights, u_relief_paint, u_relief), 2);
		}
		RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ProjectPushConstant));
		RD::get_singleton()->compute_list_dispatch(compute_list, range.chunk_count, 1, 1);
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
	buffers->read_state();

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
	RID original_color;
	if (use_paint) {
		if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS)) {
			render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS, RD::DATA_FORMAT_R32_UINT, RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT);
		}
		baked_normals = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_BAKED_NORMALS);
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
			_composite(buffers, p_render_data, p_shadow_sampler, p_radiance_texture, color, surface, RID(), RID(), RID(), FramebufferCacheRD::get_singleton()->get_cache(normals));
		}
	}
	_composite(buffers, p_render_data, p_shadow_sampler, p_radiance_texture, color, surface, normals, baked_normals, original_color, p_dest_framebuffer);
	if (p_resolved_framebuffer.is_valid()) {
		_composite(buffers, p_render_data, p_shadow_sampler, p_radiance_texture, color, surface, normals, baked_normals, original_color, p_resolved_framebuffer);
	}
	if (p_depth_framebuffer.is_valid()) {
		_write_depth(buffers, color, surface, p_depth_framebuffer, use_motion_vectors);
	}

	RENDER_TIMESTAMP("< Gaussian Splats");
	RD::get_singleton()->draw_command_end_label();
}

GaussianSplats::GaussianSplats(uint32_t p_max_directional_lights) {
	Vector<String> lighting_modes;
	lighting_modes.push_back("");
	lighting_modes.push_back("\n#define USE_LIGHTING\n");
	lighting_modes.push_back("\n#define USE_LIGHTING\n#define USE_PAINT\n");

	Vector<String> project_modes = lighting_modes;
	for (const String &mode : lighting_modes) {
		project_modes.push_back(mode + "\n#define USE_RELIEF\n");
	}
	project.shader.initialize(project_modes);
	project.shader_version = project.shader.version_create();
	for (int i = 0; i < LIGHTING_MODE_MAX * 2; i++) {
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
	composite_defines += "\n#define MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS " + itos(p_max_directional_lights) + "\n";
#ifdef REAL_T_IS_DOUBLE
	composite_defines += "\n#define USE_DOUBLE_PRECISION\n";
#endif
	composite_defines += "\n#define MAX_ROUGHNESS_LOD " + itos(RendererSceneRenderRD::get_singleton()->get_roughness_layers() - 1) + ".0\n";
	if (RendererSceneRenderRD::get_singleton()->is_using_radiance_octmap_array()) {
		composite_defines += "\n#define USE_RADIANCE_OCTMAP_ARRAY\n";
	}
	Vector<String> composite_modes = lighting_modes;
	composite_modes.push_back("\n#define USE_LIGHTING\n#define MODE_NORMALS\n");
	composite_modes.push_back("\n#define MODE_DEPTH\n");
	composite_modes.push_back("\n#define MODE_DEPTH\n#define USE_MOTION_VECTORS\n");
	composite.shader.initialize(composite_modes, composite_defines);
	composite.shader_version = composite.shader.version_create();
	for (int i = 0; i < LIGHTING_MODE_MAX; i++) {
		composite.pipelines[i].setup(composite.shader.version_get_shader(composite.shader_version, i), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), blend_state, 0);
	}
	composite.pipelines[COMPOSITE_MODE_NORMALS].setup(composite.shader.version_get_shader(composite.shader_version, COMPOSITE_MODE_NORMALS), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), RD::PipelineDepthStencilState(), RD::PipelineColorBlendState::create_disabled(), 0);
	RD::PipelineDepthStencilState depth_state;
	depth_state.enable_depth_test = true;
	depth_state.enable_depth_write = true;
	depth_state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
	composite.pipelines[COMPOSITE_MODE_DEPTH].setup(composite.shader.version_get_shader(composite.shader_version, COMPOSITE_MODE_DEPTH), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), depth_state, RD::PipelineColorBlendState(), 0);
	composite.pipelines[COMPOSITE_MODE_DEPTH_AND_MOTION_VECTORS].setup(composite.shader.version_get_shader(composite.shader_version, COMPOSITE_MODE_DEPTH_AND_MOTION_VECTORS), RD::RENDER_PRIMITIVE_TRIANGLES, RD::PipelineRasterizationState(), RD::PipelineMultisampleState(), depth_state, RD::PipelineColorBlendState::create_disabled(), 0);
}

GaussianSplats::~GaussianSplats() {
	project.shader.version_free(project.shader_version);
	sort.shader.version_free(sort.shader_version);
	scan.shader.version_free(scan.shader_version);
	bin.shader.version_free(bin.shader_version);
	raster.shader.version_free(raster.shader_version);
	composite.shader.version_free(composite.shader_version);
}
