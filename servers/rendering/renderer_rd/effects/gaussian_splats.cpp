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

void GaussianSplats::ViewBuffers::update(uint32_t p_splat_count, const Size2i &p_size, bool p_use_lighting) {
	RD *rd = RD::get_singleton();

	if (view_uniform_buffer.is_null()) {
		view_uniform_buffer = rd->uniform_buffer_create(sizeof(ViewUBO));
		state_buffer = rd->storage_buffer_create(sizeof(State));
		dispatch_buffer = rd->storage_buffer_create(INDIRECT_DISPATCH_MAX * INDIRECT_DISPATCH_STRIDE, Vector<uint8_t>(), RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}

	if (p_splat_count > splat_capacity) {
		if (projected_buffer.is_valid()) {
			rd->free_rid(projected_buffer);
			rd->free_rid(sort_buffer);
		}

		// Leave some headroom, so that clouds coming into view one by one don't reallocate every time.
		splat_capacity = MIN(p_splat_count + p_splat_count / 4, MAX_SPLATS);
		projected_buffer = rd->storage_buffer_create(splat_capacity * PROJECTED_SPLAT_SIZE);
		sort_buffer = rd->storage_buffer_create(splat_capacity * sizeof(uint32_t) * 2);
	}

	if (p_use_lighting && lighting_uniform_buffer.is_null()) {
		lighting_uniform_buffer = rd->uniform_buffer_create(sizeof(LightingUBO));
	}
	if (p_use_lighting && surface_capacity < splat_capacity) {
		if (surface_buffer.is_valid()) {
			rd->free_rid(surface_buffer);
		}
		surface_capacity = splat_capacity;
		surface_buffer = rd->storage_buffer_create(surface_capacity * sizeof(SplatSurface));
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

	// Each level of the prefix sum over the splat count of each chunk and bin.
	const uint32_t max_chunks = MIN(Math::division_round_up(splat_capacity, CHUNK_SIZE), MAX_CHUNKS);
	uint32_t level_size = max_chunks * bin_grid.x * bin_grid.y + 1;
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
	for (RID *buffer : { &view_uniform_buffer, &state_buffer, &dispatch_buffer, &projected_buffer, &sort_buffer, &offset_buffer, &entry_buffer, &lighting_uniform_buffer, &surface_buffer }) {
		if (buffer->is_valid()) {
			RD::get_singleton()->free_rid(*buffer);
			*buffer = RID();
		}
	}
	splat_capacity = 0;
	surface_capacity = 0;
	offset_capacity = 0;
	entry_capacity = 0;
}

GaussianSplats::ViewBuffers::~ViewBuffers() {
	free_data();
}

GaussianSplats::BinPushConstant GaussianSplats::_get_bin_push_constant(const Ref<ViewBuffers> &p_buffers, uint32_t p_level) {
	BinPushConstant push_constant = {};
	push_constant.bin_grid[0] = p_buffers->bin_grid.x;
	push_constant.bin_grid[1] = p_buffers->bin_grid.y;
	push_constant.bin_size = p_buffers->bin_size;
	push_constant.entry_capacity = p_buffers->entry_capacity;
	for (uint32_t i = 0; i < SCAN_LEVELS; i++) {
		push_constant.level_offsets[i] = p_buffers->level_offsets[i];
	}
	push_constant.level = p_level;
	return push_constant;
}

void GaussianSplats::_sort(const Ref<ViewBuffers> &p_buffers, uint32_t p_max_count) {
	RD *rd = RD::get_singleton();
	RID shader = sort.shader.version_get_shader(sort.shader_version, SORT_MODE_BLOCK);
	ERR_FAIL_COND(shader.is_null());

	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_buffers->state_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers->sort_buffer);
	RID uniform_set = UniformSetCacheRD::get_singleton()->get_cache(shader, 0, u_state, u_sort);

	RD::ComputeListID compute_list = rd->compute_list_begin();

	auto dispatch = [&](SortMode p_mode, uint32_t p_stride, bool p_mirror, uint32_t p_indirect_dispatch) {
		SortPushConstant push_constant = {};
		push_constant.stride = p_stride;
		push_constant.mirror = p_mirror;
		rd->compute_list_bind_compute_pipeline(compute_list, sort.pipelines[p_mode]);
		rd->compute_list_bind_uniform_set(compute_list, uniform_set, 0);
		rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(SortPushConstant));
		rd->compute_list_dispatch_indirect(compute_list, p_buffers->dispatch_buffer, p_indirect_dispatch * INDIRECT_DISPATCH_STRIDE);
		rd->compute_list_add_barrier(compute_list);
	};

	dispatch(SORT_MODE_BLOCK, 0, false, INDIRECT_DISPATCH_SORT_BLOCKS);

	// This goes up to what would be needed if all splats are visible, any excess dispatches are empty.
	uint32_t merge = 0;
	for (uint32_t size = SORT_BLOCK_SIZE; size < p_max_count; size *= 2) {
		for (uint32_t stride = size; stride >= SORT_BLOCK_SIZE; stride /= 2) {
			dispatch(SORT_MODE_STEP, stride, stride == size, INDIRECT_DISPATCH_SORT_MERGES + merge);
		}
		dispatch(SORT_MODE_MERGE, 0, false, INDIRECT_DISPATCH_SORT_MERGES + merge);
		merge++;
	}

	rd->compute_list_end();
}

void GaussianSplats::_bin(const Ref<ViewBuffers> &p_buffers) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();

	RID count_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_COUNT);
	RID scan_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_SCAN);
	RID scatter_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_SCATTER);
	ERR_FAIL_COND(count_shader.is_null() || scan_shader.is_null() || scatter_shader.is_null());

	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_buffers->state_buffer);
	RD::Uniform u_offsets(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, p_buffers->offset_buffer);
	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, p_buffers->projected_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_buffers->sort_buffer);
	RD::Uniform u_entries(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, p_buffers->entry_buffer);
	RID count_uniform_set = uniform_set_cache->get_cache(count_shader, 0, u_state, u_offsets, u_projected, u_sort);
	RID scan_uniform_set = uniform_set_cache->get_cache(scan_shader, 0, u_state, u_offsets);
	RID scatter_uniform_set = uniform_set_cache->get_cache(scatter_shader, 0, u_state, u_offsets, u_projected, u_sort, u_entries);

	RD::ComputeListID compute_list = rd->compute_list_begin();

	auto dispatch = [&](BinMode p_mode, RID p_uniform_set, uint32_t p_level, uint32_t p_indirect_dispatch) {
		BinPushConstant push_constant = _get_bin_push_constant(p_buffers, p_level);
		rd->compute_list_bind_compute_pipeline(compute_list, bin.pipelines[p_mode]);
		rd->compute_list_bind_uniform_set(compute_list, p_uniform_set, 0);
		rd->compute_list_set_push_constant(compute_list, &push_constant, sizeof(BinPushConstant));
		rd->compute_list_dispatch_indirect(compute_list, p_buffers->dispatch_buffer, p_indirect_dispatch * INDIRECT_DISPATCH_STRIDE);
		rd->compute_list_add_barrier(compute_list);
	};

	dispatch(BIN_MODE_COUNT, count_uniform_set, 0, INDIRECT_DISPATCH_CHUNKS);
	for (uint32_t level = 0; level < SCAN_LEVELS - 1; level++) {
		dispatch(BIN_MODE_REDUCE, scan_uniform_set, level, INDIRECT_DISPATCH_SCAN + level);
	}
	for (uint32_t level = SCAN_LEVELS; level > 0; level--) {
		dispatch(BIN_MODE_SCAN, scan_uniform_set, level - 1, INDIRECT_DISPATCH_SCAN + level - 1);
	}
	dispatch(BIN_MODE_SCATTER, scatter_uniform_set, 0, INDIRECT_DISPATCH_CHUNKS);

	rd->compute_list_end();
}

void GaussianSplats::_raster(const Ref<ViewBuffers> &p_buffers, RID p_depth, RID p_dest_color, RID p_dest_surface, RID p_dest_normals, const Size2i &p_size) {
	RD *rd = RD::get_singleton();
	const LightingMode lighting_mode = p_dest_normals.is_valid() ? LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS : (p_dest_surface.is_valid() ? LIGHTING_MODE_ENABLED : LIGHTING_MODE_DISABLED);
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
		if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS) {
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

void GaussianSplats::_composite(const Ref<ViewBuffers> &p_buffers, const RenderDataRD *p_render_data, RID p_shadow_sampler, RID p_source_color, RID p_source_surface, RID p_source_normals, RID p_source_baked_normals, const Vector<RID> &p_baked_light_textures, RID p_dest_framebuffer) {
	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	const LightingMode lighting_mode = p_source_surface.is_null() ? LIGHTING_MODE_DISABLED : (p_source_baked_normals.is_valid() ? LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS : LIGHTING_MODE_ENABLED);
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
			if (lighting_mode == LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS) {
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
		RID normal_buffer; // Null if there are no baked normals.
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
	LocalVector<LightingSettings> lighting_settings;
	LocalVector<BakedLightGrid> baked_light_grids;
	Vector<RID> baked_light_textures;
	bool use_lighting = false;
	bool use_estimated_normals = false;
	bool use_baked_normals = false;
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
		if (batch.model_view.basis.determinant() == 0.0) {
			continue; // Scaled down to nothing.
		}

		if (gaussian_splat->count > MAX_SPLATS - total_count) {
			WARN_PRINT_ONCE(vformat("Too many Gaussian splats in view, only %d can be rendered at once. Some will be missing.", MAX_SPLATS));
			continue;
		}

		LightingSettings settings = {};
		batch.captured_light = instance->captured_light;
		if (instance->baked_light_textures[0].is_valid() && instance->scene_light_energy > 0.0f) {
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
		if (instance->normal_buffer.is_valid() && instance->normal_count == gaussian_splat->count) {
			batch.normal_buffer = instance->normal_buffer;
			settings.use_baked_normals = 1;
		}
		settings.captured_light[0] = batch.captured_light.r;
		settings.captured_light[1] = batch.captured_light.g;
		settings.captured_light[2] = batch.captured_light.b;
		const AABB aabb = instance->transform.xform(gaussian_splat->aabb);
		for (const Light &light : lights) {
			if ((light.cull_mask & settings.layer_mask) && !(light.is_static && settings.baked_light) && (light.is_directional || light.aabb.intersects(aabb))) {
				settings.scene_light_energy = instance->scene_light_energy;
				settings.surface_shading = instance->surface_shading;
				break;
			}
		}
		use_lighting = use_lighting || settings.scene_light_energy > 0.0f;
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

		total_count += gaussian_splat->count;
		batches.push_back(batch);
	}

	if (batches.is_empty()) {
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
	buffers->update(total_count, size, use_lighting);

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

	const State state = {};
	RD::get_singleton()->buffer_update(buffers->state_buffer, 0, sizeof(State), &state);

	const LightingMode lighting_mode = use_baked_normals ? LIGHTING_MODE_ENABLED_WITH_BAKED_NORMALS : (use_lighting ? LIGHTING_MODE_ENABLED : LIGHTING_MODE_DISABLED);
	RID project_shader = project.shader.version_get_shader(project.shader_version, lighting_mode);
	RID setup_shader = bin.shader.version_get_shader(bin.shader_version, BIN_MODE_SETUP);
	ERR_FAIL_COND(project_shader.is_null() || setup_shader.is_null());

	RD::Uniform u_projected(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->projected_buffer);
	RD::Uniform u_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->state_buffer);
	RD::Uniform u_view(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 2, buffers->view_uniform_buffer);
	RD::Uniform u_sort(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, buffers->sort_buffer);

	RID project_uniform_set;
	if (use_lighting) {
		RD::Uniform u_surfaces(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, buffers->surface_buffer);
		project_uniform_set = uniform_set_cache->get_cache(project_shader, 0, u_projected, u_state, u_view, u_sort, u_surfaces);
	} else {
		project_uniform_set = uniform_set_cache->get_cache(project_shader, 0, u_projected, u_state, u_view, u_sort);
	}

	RENDER_TIMESTAMP("> Gaussian Splats");
	RENDER_TIMESTAMP("Project Splats");

	RD::ComputeListID compute_list = RD::get_singleton()->compute_list_begin();
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, project.pipelines[lighting_mode]);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, project_uniform_set, 0);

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
		push_constant.sh_degree = batch.gaussian_splat->sh_degree;
		push_constant.sh_stride = RendererGaussianSplatStorage::get_sh_stride(batch.gaussian_splat->sh_degree) / sizeof(uint32_t);
		push_constant.lighting_index = batch.lighting_index;
		push_constant.use_baked_normals = batch.normal_buffer.is_valid();
		push_constant.captured_light[0] = use_lighting ? 1.0f : batch.captured_light.r;
		push_constant.captured_light[1] = use_lighting ? 1.0f : batch.captured_light.g;
		push_constant.captured_light[2] = use_lighting ? 1.0f : batch.captured_light.b;

		RID splat_uniform_set;
		if (use_baked_normals) {
			RD::Uniform u_normals(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, batch.normal_buffer.is_valid() ? batch.normal_buffer : MeshStorage::get_singleton()->get_default_rd_storage_buffer());
			splat_uniform_set = uniform_set_cache->get_cache(project_shader, 1, u_splats, u_sh, u_normals);
		} else {
			splat_uniform_set = uniform_set_cache->get_cache(project_shader, 1, u_splats, u_sh);
		}
		RD::get_singleton()->compute_list_bind_uniform_set(compute_list, splat_uniform_set, 1);
		RD::get_singleton()->compute_list_set_push_constant(compute_list, &push_constant, sizeof(ProjectPushConstant));
		RD::get_singleton()->compute_list_dispatch_threads(compute_list, batch.gaussian_splat->count, 1, 1);
	}

	// Now that the number of visible splats is known, prepare the dispatches that depend on it.

	RD::get_singleton()->compute_list_add_barrier(compute_list);

	RD::Uniform u_setup_state(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, buffers->state_buffer);
	RD::Uniform u_setup_offsets(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, buffers->offset_buffer);
	RD::Uniform u_setup_dispatch(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, buffers->dispatch_buffer);
	BinPushConstant setup_push_constant = _get_bin_push_constant(buffers, 0);
	RD::get_singleton()->compute_list_bind_compute_pipeline(compute_list, bin.pipelines[BIN_MODE_SETUP]);
	RD::get_singleton()->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(setup_shader, 0, u_setup_state, u_setup_offsets, u_setup_dispatch), 0);
	RD::get_singleton()->compute_list_set_push_constant(compute_list, &setup_push_constant, sizeof(BinPushConstant));
	RD::get_singleton()->compute_list_dispatch(compute_list, 1, 1, 1);

	RD::get_singleton()->compute_list_end();

	RENDER_TIMESTAMP("Sort Splats");
	_sort(buffers, total_count);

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
	// Reflection probes have their own depth buffer.
	const RID depth = p_render_data->reflection_probe.is_valid() ? light_storage->reflection_probe_instance_get_depth_texture(p_render_data->reflection_probe) : render_buffers->get_depth_texture();
	_raster(buffers, depth, color, surface, baked_normals, size);

	RENDER_TIMESTAMP(use_lighting ? "Light and Composite Splats" : "Composite Splats");
	RID normals;
	if (use_lighting) {
		normals = TextureStorage::get_singleton()->texture_rd_get_default(TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		if (use_estimated_normals) {
			if (!render_buffers->has_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_NORMALS)) {
				render_buffers->create_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_NORMALS, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT, RD::TEXTURE_SAMPLES_1, (size + Size2i(NORMAL_SCALE - 1, NORMAL_SCALE - 1)) / NORMAL_SCALE);
			}
			normals = render_buffers->get_texture(RB_SCOPE_GAUSSIAN_SPLATS, RB_TEX_GAUSSIAN_SPLAT_NORMALS);
			_composite(buffers, p_render_data, p_shadow_sampler, color, surface, RID(), RID(), baked_light_textures, FramebufferCacheRD::get_singleton()->get_cache(normals));
		}
	}
	_composite(buffers, p_render_data, p_shadow_sampler, color, surface, normals, baked_normals, baked_light_textures, p_dest_framebuffer);
	if (p_resolved_framebuffer.is_valid()) {
		_composite(buffers, p_render_data, p_shadow_sampler, color, surface, normals, baked_normals, baked_light_textures, p_resolved_framebuffer);
	}

	RENDER_TIMESTAMP("< Gaussian Splats");
	RD::get_singleton()->draw_command_end_label();
}

GaussianSplats::GaussianSplats(uint32_t p_max_directional_lights) {
	Vector<String> lighting_modes;
	lighting_modes.push_back("");
	lighting_modes.push_back("\n#define USE_LIGHTING\n");
	lighting_modes.push_back("\n#define USE_LIGHTING\n#define USE_BAKED_NORMALS\n");

	project.shader.initialize(lighting_modes);
	project.shader_version = project.shader.version_create();
	for (int i = 0; i < LIGHTING_MODE_MAX; i++) {
		project.pipelines[i] = RD::get_singleton()->compute_pipeline_create(project.shader.version_get_shader(project.shader_version, i));
	}

	Vector<String> sort_modes;
	sort_modes.push_back("\n#define MODE_BLOCK\n");
	sort_modes.push_back("\n#define MODE_STEP\n");
	sort_modes.push_back("\n#define MODE_MERGE\n");

	sort.shader.initialize(sort_modes);
	sort.shader_version = sort.shader.version_create();
	for (int i = 0; i < SORT_MODE_MAX; i++) {
		sort.pipelines[i] = RD::get_singleton()->compute_pipeline_create(sort.shader.version_get_shader(sort.shader_version, i));
	}

	Vector<String> bin_modes;
	bin_modes.push_back("\n#define MODE_SETUP\n");
	bin_modes.push_back("\n#define MODE_COUNT\n");
	bin_modes.push_back("\n#define MODE_REDUCE\n");
	bin_modes.push_back("\n#define MODE_SCAN\n");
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
	bin.shader.version_free(bin.shader_version);
	raster.shader.version_free(raster.shader_version);
	composite.shader.version_free(composite.shader_version);
}
