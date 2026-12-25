/**************************************************************************/
/*  gaussian_splat_storage.cpp                                            */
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

#include "gaussian_splat_storage.h"

#include "servers/rendering/rendering_device.h"

using namespace RendererRD;

RID GaussianSplatStorage::gaussian_splat_allocate() {
	return gaussian_splat_owner.allocate_rid();
}

void GaussianSplatStorage::gaussian_splat_initialize(RID p_rid) {
	gaussian_splat_owner.initialize_rid(p_rid, GaussianSplat());
}

void GaussianSplatStorage::gaussian_splat_free(RID p_rid) {
	GaussianSplat *gaussian_splat = gaussian_splat_owner.get_or_null(p_rid);
	ERR_FAIL_NULL(gaussian_splat);

	_clear_data(gaussian_splat);
	gaussian_splat->dependency.deleted_notify(p_rid);
	gaussian_splat_owner.free(p_rid);
}

void GaussianSplatStorage::_clear_data(GaussianSplat *p_gaussian_splat) {
	if (p_gaussian_splat->splat_buffer.is_valid()) {
		RD::get_singleton()->free_rid(p_gaussian_splat->splat_buffer);
		p_gaussian_splat->splat_buffer = RID();
	}
	if (p_gaussian_splat->sh_buffer.is_valid()) {
		RD::get_singleton()->free_rid(p_gaussian_splat->sh_buffer);
		p_gaussian_splat->sh_buffer = RID();
	}
	if (p_gaussian_splat->paint_buffer.is_valid()) {
		RD::get_singleton()->free_rid(p_gaussian_splat->paint_buffer);
		p_gaussian_splat->paint_buffer = RID();
	}
	p_gaussian_splat->count = 0;
	p_gaussian_splat->sh_degree = 0;
	p_gaussian_splat->aabb = AABB();
	p_gaussian_splat->chunks.clear();
}

void GaussianSplatStorage::gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_paint) {
	GaussianSplat *gaussian_splat = gaussian_splat_owner.get_or_null(p_gaussian_splat);
	ERR_FAIL_NULL(gaussian_splat);
	ERR_FAIL_COND(p_count < 0);
	ERR_FAIL_COND(p_sh_degree < 0 || p_sh_degree > MAX_SH_DEGREE);

	const uint64_t splats_size = uint64_t(p_count) * sizeof(PackedSplat);
	const uint64_t sh_size = uint64_t(p_count) * get_sh_stride(p_sh_degree);
	ERR_FAIL_COND_MSG(uint64_t(p_splats.size()) != splats_size, vformat("Expected %d bytes of splat data, got %d.", splats_size, p_splats.size()));
	ERR_FAIL_COND_MSG(uint64_t(p_sh.size()) != sh_size, vformat("Expected %d bytes of spherical harmonics data, got %d.", sh_size, p_sh.size()));
	ERR_FAIL_COND_MSG(splats_size > UINT32_MAX || sh_size > UINT32_MAX, "Too many Gaussian splats for a single resource.");
	ERR_FAIL_COND(p_chunks.size() % sizeof(Chunk) != 0);
	ERR_FAIL_COND(!p_paint.is_empty() && uint64_t(p_paint.size()) != uint64_t(p_count) * sizeof(PackedPaint));
	LocalVector<Chunk> chunks;
	if (p_chunks.is_empty()) {
		// Without an order that keeps them small, this is mostly useful for the limited number of splats.
		const PackedSplat *splats = reinterpret_cast<const PackedSplat *>(p_splats.ptr());
		for (uint32_t first = 0; first < uint32_t(p_count); first += CHUNK_SPLATS) {
			Chunk chunk = {};
			chunk.first_splat = first;
			chunk.splat_count = MIN(CHUNK_SPLATS, p_count - first);
			chunk.parent = NO_PARENT;
			AABB aabb = get_splat_aabb(splats[first]);
			for (uint32_t i = 1; i < chunk.splat_count; i++) {
				aabb.merge_with(get_splat_aabb(splats[first + i]));
			}
			chunk.set_aabb(aabb);
			chunks.push_back(chunk);
		}
	} else {
		chunks.resize(p_chunks.size() / sizeof(Chunk));
		memcpy(chunks.ptr(), p_chunks.ptr(), p_chunks.size());
		for (uint32_t i = 0; i < chunks.size(); i++) {
			const Chunk &chunk = chunks[i];
			ERR_FAIL_COND(chunk.splat_count > CHUNK_SPLATS || chunk.first_splat > uint32_t(p_count) || chunk.splat_count > p_count - chunk.first_splat);
			ERR_FAIL_COND(chunk.parent != NO_PARENT && (chunk.parent <= i || chunk.parent >= chunks.size()));
		}
	}

	_clear_data(gaussian_splat);

	if (p_count > 0) {
		gaussian_splat->splat_buffer = RD::get_singleton()->storage_buffer_create(splats_size, p_splats);
		// Without view-dependent colors there is no data, but the shader still needs a buffer.
		gaussian_splat->sh_buffer = RD::get_singleton()->storage_buffer_create(MAX(sh_size, uint64_t(sizeof(uint32_t))), p_sh);
		if (!p_paint.is_empty()) {
			gaussian_splat->paint_buffer = RD::get_singleton()->storage_buffer_create(p_paint.size(), p_paint);
		}
		if (gaussian_splat->splat_buffer.is_null() || gaussian_splat->sh_buffer.is_null() || (!p_paint.is_empty() && gaussian_splat->paint_buffer.is_null())) {
			_clear_data(gaussian_splat);
			ERR_FAIL_MSG("Unable to allocate video memory for Gaussian splats.");
		}
		gaussian_splat->paint_has_normals = false;
		const PackedPaint *paint = reinterpret_cast<const PackedPaint *>(p_paint.ptr());
		for (uint32_t i = 0; i < p_paint.size() / sizeof(PackedPaint) && !gaussian_splat->paint_has_normals; i++) {
			gaussian_splat->paint_has_normals = paint[i].normal != 0;
		}
		gaussian_splat->count = p_count;
		gaussian_splat->sh_degree = p_sh_degree;
		gaussian_splat->aabb = p_aabb;
		gaussian_splat->chunks = std::move(chunks);
	}

	gaussian_splat->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_AABB);
}

AABB GaussianSplatStorage::gaussian_splat_get_aabb(RID p_gaussian_splat) const {
	const GaussianSplat *gaussian_splat = gaussian_splat_owner.get_or_null(p_gaussian_splat);
	ERR_FAIL_NULL_V(gaussian_splat, AABB());
	return gaussian_splat->aabb;
}

Dependency *GaussianSplatStorage::gaussian_splat_get_dependency(RID p_gaussian_splat) const {
	GaussianSplat *gaussian_splat = gaussian_splat_owner.get_or_null(p_gaussian_splat);
	ERR_FAIL_NULL_V(gaussian_splat, nullptr);
	return &gaussian_splat->dependency;
}

RID GaussianSplatStorage::gaussian_splat_instance_create(RID p_gaussian_splat) {
	Instance instance;
	instance.gaussian_splat = p_gaussian_splat;
	return instance_owner.make_rid(instance);
}

void GaussianSplatStorage::gaussian_splat_instance_free(RID p_instance) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	_clear_baked_light(instance);
	instance_owner.free(p_instance);
}

void GaussianSplatStorage::gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->transform = p_transform;
}

void GaussianSplatStorage::gaussian_splat_instance_set_layer_mask(RID p_instance, uint32_t p_mask) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->layer_mask = p_mask;
}

void GaussianSplatStorage::gaussian_splat_instance_set_lighting(RID p_instance, const Color &p_captured_light, float p_scene_light_energy, float p_surface_shading) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->captured_light = p_captured_light;
	instance->scene_light_energy = p_scene_light_energy;
	instance->surface_shading = p_surface_shading;
}

void GaussianSplatStorage::gaussian_splat_instance_set_lod_bias(RID p_instance, float p_lod_bias) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->lod_bias = p_lod_bias;
}

void GaussianSplatStorage::_clear_baked_light(Instance *p_instance) {
	for (RID &texture : p_instance->baked_light_textures) {
		if (texture.is_valid()) {
			RD::get_singleton()->free_rid(texture);
			texture = RID();
		}
	}
	if (p_instance->normal_buffer.is_valid()) {
		RD::get_singleton()->free_rid(p_instance->normal_buffer);
		p_instance->normal_buffer = RID();
	}
	p_instance->normal_count = 0;
}

void GaussianSplatStorage::gaussian_splat_instance_set_baked_light(RID p_instance, const Transform3D &p_transform, const Vector3i &p_size, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_normals) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);

	_clear_baked_light(instance);
	if (p_data.is_empty()) {
		return;
	}

	ERR_FAIL_COND(p_size.x <= 0 || p_size.y <= 0 || p_size.z <= 0);
	ERR_FAIL_COND(p_normals.size() % sizeof(uint32_t) != 0);
	ERR_FAIL_COND_MSG(uint64_t(p_data.size()) != get_baked_light_size(p_size), vformat("Expected %d bytes of baked light, got %d.", get_baked_light_size(p_size), p_data.size()));
	const uint64_t max_size = RD::get_singleton()->limit_get(RD::LIMIT_MAX_TEXTURE_SIZE_3D);
	ERR_FAIL_COND_MSG(uint64_t(p_size[p_size.max_axis_index()]) > max_size, vformat("The baked light of Gaussian splats is too large for this GPU, which only supports 3D textures of up to %d pixels. Bake it again with larger cells.", max_size));

	instance->baked_light_transform = p_transform;
	instance->baked_light_size = p_size;

	int64_t offset = 0;
	for (int i = 0; i < BAKED_LIGHT_TEXTURE_MAX; i++) {
		const Vector3i size = i < BAKED_LIGHT_TEXTURE_INDIRECT ? p_size : get_indirect_light_size(p_size);
		const bool is_direction = i != BAKED_LIGHT_TEXTURE_DIRECT && i != BAKED_LIGHT_TEXTURE_INDIRECT;
		RD::TextureFormat format;
		format.format = is_direction ? RD::DATA_FORMAT_R8G8B8A8_SNORM : RD::DATA_FORMAT_E5B9G9R9_UFLOAT_PACK32;
		format.texture_type = RD::TEXTURE_TYPE_3D;
		format.width = size.x;
		format.height = size.y;
		format.depth = size.z;
		format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
		const int64_t byte_count = int64_t(size.x) * size.y * size.z * sizeof(uint32_t);
		instance->baked_light_textures[i] = RD::get_singleton()->texture_create(format, RD::TextureView(), { p_data.slice(offset, offset + byte_count) });
		if (instance->baked_light_textures[i].is_null()) {
			_clear_baked_light(instance);
			ERR_FAIL_MSG("Unable to allocate video memory for the baked light of Gaussian splats.");
		}
		offset += byte_count;
	}

	if (!p_normals.is_empty()) {
		instance->normal_buffer = RD::get_singleton()->storage_buffer_create(p_normals.size(), p_normals);
		if (instance->normal_buffer.is_null()) {
			_clear_baked_light(instance);
			ERR_FAIL_MSG("Unable to allocate video memory for the baked light of Gaussian splats.");
		}
		instance->normal_count = p_normals.size() / sizeof(uint32_t);
	}
}

GaussianSplatStorage::GaussianSplatStorage() {
	singleton = this;
}

GaussianSplatStorage::~GaussianSplatStorage() {
	singleton = nullptr;
}
