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

#include "core/config/project_settings.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"
#include "servers/rendering/rendering_server_globals.h"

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
	if (p_gaussian_splat->stream.is_valid()) {
		_remove_stream(p_gaussian_splat->stream);
		p_gaussian_splat->stream.unref();
	}
	p_gaussian_splat->count = 0;
	p_gaussian_splat->sh_degree = 0;
	p_gaussian_splat->aabb = AABB();
	p_gaussian_splat->chunks.clear();
}

void GaussianSplatStorage::gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks) {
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
	LocalVector<Chunk> chunks;
	if (p_chunks.is_empty()) {
		chunks = create_chunks(reinterpret_cast<const PackedSplat *>(p_splats.ptr()), p_count);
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
		if (gaussian_splat->splat_buffer.is_null() || gaussian_splat->sh_buffer.is_null()) {
			_clear_data(gaussian_splat);
			ERR_FAIL_MSG("Unable to allocate video memory for Gaussian splats.");
		}
		gaussian_splat->count = p_count;
		gaussian_splat->sh_degree = p_sh_degree;
		gaussian_splat->aabb = p_aabb;
		gaussian_splat->chunks = std::move(chunks);
	}

	gaussian_splat->dependency.changed_notify(Dependency::DEPENDENCY_CHANGED_AABB);
}

void GaussianSplatStorage::gaussian_splat_set_file(RID p_gaussian_splat, const Ref<GaussianSplatFile> &p_file) {
	GaussianSplat *gaussian_splat = gaussian_splat_owner.get_or_null(p_gaussian_splat);
	ERR_FAIL_NULL(gaussian_splat);
	ERR_FAIL_COND(p_file.is_null());

	_clear_data(gaussian_splat);
	const GaussianSplatFile::Info &info = p_file->get_info();
	if (info.packed_splat_count > 0) {
		gaussian_splat->count = info.packed_splat_count;
		gaussian_splat->sh_degree = info.sh_degree;
		gaussian_splat->aabb = info.aabb;
		gaussian_splat->stream.instantiate();
		gaussian_splat->stream->setup(p_file);
		gaussian_splat->stream->is_registered = true;
		streams.push_back(gaussian_splat->stream);
		new_streams.push_back(gaussian_splat->stream);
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

RID GaussianSplatStorage::gaussian_splat_baked_light_allocate() {
	return baked_light_owner.allocate_rid();
}

void GaussianSplatStorage::gaussian_splat_baked_light_initialize(RID p_rid) {
	baked_light_owner.initialize_rid(p_rid, BakedLight());
}

void GaussianSplatStorage::gaussian_splat_baked_light_free(RID p_rid) {
	BakedLight *baked_light = baked_light_owner.get_or_null(p_rid);
	ERR_FAIL_NULL(baked_light);
	_clear_baked_light(baked_light);
	_clear_probes(baked_light->probes);
	baked_light_owner.free(p_rid);
}

void GaussianSplatStorage::_clear_baked_light(BakedLight *p_baked_light) {
	for (const RID &buffer : { p_baked_light->paint_buffer, p_baked_light->highlight_buffer, p_baked_light->splat_buffer, p_baked_light->sh_buffer }) {
		if (buffer.is_valid()) {
			RD::get_singleton()->free_rid(buffer);
		}
	}
	const BakedProbes probes = p_baked_light->probes;
	*p_baked_light = BakedLight();
	p_baked_light->probes = probes;
}

void GaussianSplatStorage::gaussian_splat_baked_light_set_data(RID p_baked_light, int p_count, int p_sh_degree, const Vector<uint8_t> &p_paint, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_highlights) {
	BakedLight *baked_light = baked_light_owner.get_or_null(p_baked_light);
	ERR_FAIL_NULL(baked_light);
	ERR_FAIL_COND(p_count < 0);
	ERR_FAIL_COND(p_sh_degree < 0 || p_sh_degree > MAX_SH_DEGREE);
	const uint64_t piece_count = p_splats.size() / sizeof(PackedSplat);
	ERR_FAIL_COND(p_splats.size() % sizeof(PackedSplat) != 0);
	ERR_FAIL_COND(uint64_t(p_sh.size()) != piece_count * get_sh_stride(p_sh_degree));
	const uint64_t paint_size = (uint64_t(p_count) + piece_count) * sizeof(PackedPaint);
	ERR_FAIL_COND_MSG(uint64_t(p_paint.size()) != paint_size, vformat("Expected %d bytes of paint for baked light, got %d.", paint_size, p_paint.size()));
	ERR_FAIL_COND(paint_size > UINT32_MAX);
	uint32_t highlight_light_count = 0;
	if (!p_highlights.is_empty()) {
		const uint64_t values_size = (uint64_t(p_count) + piece_count) * sizeof(uint32_t);
		const uint64_t lights_size = uint64_t(p_highlights.size()) - MIN(values_size, uint64_t(p_highlights.size()));
		highlight_light_count = lights_size / sizeof(HighlightLight);
		ERR_FAIL_COND(highlight_light_count == 0 || highlight_light_count > MAX_HIGHLIGHT_LIGHTS || lights_size % sizeof(HighlightLight) != 0);
	}
	ERR_FAIL_COND(p_chunks.size() % sizeof(BakedLightChunk) != 0);
	LocalVector<BakedLightChunk> chunks;
	if (!p_chunks.is_empty()) {
		chunks.resize(p_chunks.size() / sizeof(BakedLightChunk));
		memcpy(chunks.ptr(), p_chunks.ptr(), p_chunks.size());
	}
	for (uint32_t i = 0; i < chunks.size(); i++) {
		ERR_FAIL_COND(i > 0 && chunks[i].chunk < chunks[i - 1].chunk);
		ERR_FAIL_COND(chunks[i].splat_count > CHUNK_SPLATS || chunks[i].first_splat > piece_count || chunks[i].splat_count > piece_count - chunks[i].first_splat);
	}

	_clear_baked_light(baked_light);
	if (p_count == 0) {
		return;
	}

	baked_light->paint_buffer = RD::get_singleton()->storage_buffer_create(p_paint.size(), p_paint);
	if (highlight_light_count > 0) {
		baked_light->highlight_buffer = RD::get_singleton()->storage_buffer_create(p_highlights.size(), p_highlights);
		baked_light->highlight_light_count = highlight_light_count;
	}
	if (piece_count > 0) {
		baked_light->splat_buffer = RD::get_singleton()->storage_buffer_create(p_splats.size(), p_splats);
		// Without view-dependent colors there is no data, but the shader still needs a buffer.
		baked_light->sh_buffer = RD::get_singleton()->storage_buffer_create(MAX(uint32_t(p_sh.size()), uint32_t(sizeof(uint32_t))), p_sh);
	}
	if (baked_light->paint_buffer.is_null() || (highlight_light_count > 0 && baked_light->highlight_buffer.is_null()) || (piece_count > 0 && (baked_light->splat_buffer.is_null() || baked_light->sh_buffer.is_null()))) {
		_clear_baked_light(baked_light);
		ERR_FAIL_MSG("Unable to allocate video memory for the baked light of Gaussian splats.");
	}
	baked_light->splat_count = p_count;
	baked_light->sh_degree = p_sh_degree;
	baked_light->chunks = std::move(chunks);
	const PackedPaint *paint = reinterpret_cast<const PackedPaint *>(p_paint.ptr());
	for (uint32_t i = 0; i < p_paint.size() / sizeof(PackedPaint) && !baked_light->has_normals; i++) {
		baked_light->has_normals = paint[i].normal != 0;
	}
	baked_light->tint_levels.resize(p_count);
	for (int i = 0; i < p_count; i++) {
		baked_light->tint_levels[i] = get_tint_level(paint[i].tint);
	}
}

void GaussianSplatStorage::gaussian_splat_baked_light_set_probes(RID p_baked_light, const AABB &p_bounds, const Vector3i &p_size, const Vector<uint8_t> &p_captured, const Vector<uint8_t> &p_lit) {
	BakedLight *baked_light = baked_light_owner.get_or_null(p_baked_light);
	ERR_FAIL_NULL(baked_light);
	if (p_size == Vector3i()) {
		_clear_probes(baked_light->probes);
		return;
	}

	uint64_t probe_count = 1;
	for (int i = 0; i < 3; i++) {
		ERR_FAIL_COND_MSG(p_size[i] < 2 || p_size[i] > MAX_AXIS_PROBES, vformat("There have to be between 2 and %d probes along each axis.", MAX_AXIS_PROBES));
		probe_count *= p_size[i];
	}
	ERR_FAIL_COND(!p_bounds.has_volume() || !p_bounds.is_finite());
	ERR_FAIL_COND_MSG(uint64_t(p_captured.size()) != probe_count * sizeof(LightProbe), vformat("Expected %d bytes of probes for baked light, got %d.", probe_count * sizeof(LightProbe), p_captured.size()));
	ERR_FAIL_COND(!p_lit.is_empty() && p_lit.size() != p_captured.size());

	BakedProbes &probes = baked_light->probes;
	_clear_probes(probes);
	probes.bounds = p_bounds;
	probes.size = p_size;
	probes.captured_texture = _create_probe_texture(p_captured, p_size);
	if (!p_lit.is_empty()) {
		probes.lit_texture = _create_probe_texture(p_lit, p_size);
	}
	if (probes.captured_texture.is_null() || (!p_lit.is_empty() && probes.lit_texture.is_null())) {
		_clear_probes(probes);
		ERR_FAIL_MSG("Unable to allocate video memory for the light that Gaussian splats shine on models.");
	}
}

void GaussianSplatStorage::_clear_probes(BakedProbes &p_probes) {
	for (const RID &texture : { p_probes.captured_texture, p_probes.lit_texture }) {
		if (texture.is_valid()) {
			RD::get_singleton()->free_rid(texture);
		}
	}
	p_probes = BakedProbes();
}

RID GaussianSplatStorage::_create_probe_texture(const Vector<uint8_t> &p_probes, const Vector3i &p_size) {
	struct Texel {
		uint16_t values[4];
	};
	const uint32_t probe_count = p_size.x * p_size.y * p_size.z;
	const Texel *probes = reinterpret_cast<const Texel *>(p_probes.ptr());
	Vector<uint8_t> data;
	data.resize(p_probes.size());
	Texel *write = reinterpret_cast<Texel *>(data.ptrw());
	for (int i = 0; i < PROBE_TEXELS; i++) {
		for (uint32_t j = 0; j < probe_count; j++) {
			*write++ = probes[uint64_t(j) * PROBE_TEXELS + i];
		}
	}

	RD::TextureFormat format;
	format.texture_type = RD::TEXTURE_TYPE_3D;
	format.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
	format.width = p_size.x;
	format.height = p_size.y;
	format.depth = p_size.z * PROBE_TEXELS;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
	return RD::get_singleton()->texture_create(format, RD::TextureView(), { data });
}

const GaussianSplatStorage::BakedLight *GaussianSplatStorage::get_baked_light(RID p_rid, const GaussianSplat *p_gaussian_splat) {
	BakedLight *baked_light = baked_light_owner.get_or_null(p_rid);
	if (!baked_light || baked_light->splat_count != p_gaussian_splat->count || baked_light->sh_degree != p_gaussian_splat->sh_degree) {
		return nullptr;
	}
	if (!baked_light->tint_levels.is_empty()) {
		// The chunks aren't known any sooner.
		baked_light->chunk_brightness = get_chunk_brightness(gaussian_splat_get_chunks(p_gaussian_splat), baked_light->tint_levels);
		baked_light->tint_levels.reset();
	}
	return baked_light;
}

RID GaussianSplatStorage::gaussian_splat_instance_create(RID p_gaussian_splat) {
	Instance instance;
	instance.gaussian_splat = p_gaussian_splat;
	return instance_owner.make_rid(instance);
}

void GaussianSplatStorage::gaussian_splat_instance_free(RID p_instance) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	if (instance->relief_buffer.is_valid()) {
		RD::get_singleton()->free_rid(instance->relief_buffer);
	}
	instance_owner.free(p_instance);
}

void GaussianSplatStorage::gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform, bool p_teleported) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	if (p_teleported || instance->transform_frame == UINT64_MAX) {
		instance->previous_transform = p_transform;
	} else if (instance->transform_frame != frame) {
		instance->previous_transform = instance->transform;
	}
	instance->transform_frame = frame;
	instance->transform = p_transform;
}

const Transform3D &GaussianSplatStorage::gaussian_splat_instance_get_previous_transform(const Instance *p_instance) const {
	return p_instance->transform_frame == RSG::rasterizer->get_frame_number() ? p_instance->previous_transform : p_instance->transform;
}

int GaussianSplatStorage::gaussian_splat_instance_get_probe_volumes(const Instance *p_instance, ProbeVolume (&r_volumes)[2]) {
	const GaussianSplat *gaussian_splat = gaussian_splat_owner.get_or_null(p_instance->gaussian_splat);
	if (!gaussian_splat) {
		return 0;
	}

	const BakedProbes *probes[2] = {};
	for (int i = 0; i < 2; i++) {
		const BakedLight *baked_light = baked_light_owner.get_or_null(p_instance->baked_lights[i]);
		if (baked_light && baked_light->probes.captured_texture.is_valid()) {
			probes[i] = &baked_light->probes;
		}
	}

	int count = 0;
	const float weights[2] = { 1.0f - p_instance->baked_light_blend, p_instance->baked_light_blend };
	for (int i = 0; i < 2; i++) {
		ProbeVolume volume;
		volume.weight = weights[i];
		if (get_baked_light(p_instance->baked_lights[i], gaussian_splat)) {
			volume.probes = probes[i];
			volume.texture = probes[i] ? probes[i]->lit_texture : RID(); // Older light doesn't have it.
			volume.light = Color(1, 1, 1);
		} else {
			// Splats without baked light have their captured light, which is the same in the other one.
			volume.probes = probes[i] ? probes[i] : probes[1 - i];
			volume.texture = volume.probes ? volume.probes->captured_texture : RID();
			volume.light = p_instance->captured_light;
		}
		if (volume.weight <= 0.0f || volume.texture.is_null()) {
			continue;
		}
		if (count > 0 && r_volumes[0].texture == volume.texture) {
			r_volumes[0].weight += volume.weight;
			continue;
		}
		r_volumes[count++] = volume;
	}
	return count;
}

void GaussianSplatStorage::gaussian_splat_instance_set_layer_mask(RID p_instance, uint32_t p_mask) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->layer_mask = p_mask;
}

void GaussianSplatStorage::gaussian_splat_instance_set_lighting(RID p_instance, const Color &p_captured_light, float p_scene_light_energy, float p_surface_shading, float p_captured_reflections) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->captured_light = p_captured_light;
	instance->scene_light_energy = p_scene_light_energy;
	instance->surface_shading = p_surface_shading;
	instance->captured_reflections = p_captured_reflections;
}

void GaussianSplatStorage::gaussian_splat_instance_set_lod_bias(RID p_instance, float p_lod_bias) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->lod_bias = p_lod_bias;
}

void GaussianSplatStorage::gaussian_splat_instance_set_baked_light(RID p_instance, RID p_baked_light, RID p_second_baked_light, float p_blend, float p_highlight_energy, float p_highlight_roughness, float p_highlight_min_gloss) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->baked_lights[0] = p_baked_light;
	instance->baked_lights[1] = p_second_baked_light;
	instance->baked_light_blend = p_blend;
	instance->highlight_energy = p_highlight_energy;
	instance->highlight_roughness = p_highlight_roughness;
	instance->highlight_min_gloss = p_highlight_min_gloss;
}

void GaussianSplatStorage::gaussian_splat_instance_set_relief(RID p_instance, RID p_height_texture, RID p_paint_texture, const Transform3D &p_area, float p_depth) {
	Instance *instance = instance_owner.get_or_null(p_instance);
	ERR_FAIL_NULL(instance);
	instance->relief_heights = p_height_texture;
	instance->relief_paint = p_paint_texture;
	if ((p_height_texture.is_null() && p_paint_texture.is_null()) || p_area.basis.determinant() == 0.0) {
		instance->relief_depth = 0.0f;
		if (instance->relief_buffer.is_valid()) {
			RD::get_singleton()->free_rid(instance->relief_buffer);
			instance->relief_buffer = RID();
		}
		return;
	}
	instance->relief_depth = Math::abs(p_depth);

	ReliefUBO relief = {};
	MaterialStorage::store_transform_transposed_3x4(p_area.affine_inverse(), relief.to_area);
	const Vector3 offset = p_area.basis.get_column(2).normalized() * p_depth;
	for (int i = 0; i < 3; i++) {
		relief.offset[i] = offset[i];
	}
	if (instance->relief_buffer.is_null()) {
		instance->relief_buffer = RD::get_singleton()->uniform_buffer_create(sizeof(ReliefUBO));
	}
	RD::get_singleton()->buffer_update(instance->relief_buffer, 0, sizeof(ReliefUBO), &relief);
}

void GaussianSplatStorage::_run_stream_job(void *p_job) {
	GaussianSplatStreamingJob *job = static_cast<GaussianSplatStreamingJob *>(p_job);
	job->plan();
	job->read();
}

void GaussianSplatStorage::_remove_stream(const Ref<GaussianSplatStream> &p_stream) {
	// A job can still be reading for it, so nothing else about it can change.
	p_stream->is_registered = false;
	for (uint32_t slot : p_stream->slots) {
		if (slot != GaussianSplatStream::NONE) {
			stream_pool.free_slots.push_back(slot);
		}
	}
	streams.erase(p_stream);
	new_streams.erase(p_stream);
	for (uint32_t i = 0; i < stream_views.size();) {
		if (stream_views[i].stream == p_stream.ptr()) {
			stream_views.remove_at_unordered(i);
		} else {
			i++;
		}
	}
	last_stream_views.clear();
}

void GaussianSplatStorage::_load_stream_chunk(const Ref<GaussianSplatStream> &p_stream, uint32_t p_chunk, const uint8_t *p_data, LocalVector<StreamUpload> &r_uploads) {
	const uint32_t last = stream_pool.free_slots.size() - 1;
	const uint32_t slot = stream_pool.free_slots[last];
	stream_pool.free_slots.resize(last);
	p_stream->slots[p_chunk] = slot;
	p_stream->loaded_count++;
	r_uploads.push_back({ slot, p_stream->get_chunks()[p_chunk].splat_count, p_data });
}

void GaussianSplatStorage::_unload_stream_group(const Ref<GaussianSplatStream> &p_stream, uint32_t p_parent) {
	for (uint32_t i = p_stream->first_children[p_parent]; i != GaussianSplatStream::NONE; i = p_stream->next_siblings[i]) {
		stream_pool.free_slots.push_back(p_stream->slots[i]);
		p_stream->slots[i] = GaussianSplatStream::NONE;
		p_stream->loaded_count--;
	}
	p_stream->details[p_parent] = 0.0f;
}

void GaussianSplatStorage::_unload_stream_groups(uint32_t p_chunk_count) {
	const uint32_t previous_count = stream_pool.free_slots.size();
	for (const Ref<GaussianSplatStream> &stream : streams) {
		// Chunks come before their parents, so this starts with the highest level of detail.
		for (uint32_t i = 0; i < stream->slots.size(); i++) {
			if (stream_pool.free_slots.size() - previous_count >= p_chunk_count) {
				return;
			}
			if (stream->are_children_loaded(i)) {
				_unload_stream_group(stream, i);
			}
		}
	}
}

void GaussianSplatStorage::_upload_stream_chunks(LocalVector<StreamUpload> &p_uploads, uint32_t p_sh_stride) {
	constexpr uint32_t MAX_CHUNKS_AT_ONCE = 1024;
	p_uploads.sort();
	LocalVector<uint8_t> splats;
	LocalVector<uint8_t> sh;
	const uint32_t sh_slot_size = stream_pool.sh_stride * CHUNK_SPLATS;
	for (uint32_t first = 0; first < p_uploads.size();) {
		uint32_t end = first + 1;
		while (end < p_uploads.size() && p_uploads[end].slot == p_uploads[end - 1].slot + 1 && end - first < MAX_CHUNKS_AT_ONCE) {
			end++;
		}
		const uint32_t count = end - first;
		splats.resize(count * CHUNK_SPLATS * sizeof(PackedSplat));
		sh.resize(p_sh_stride > 0 ? count * sh_slot_size : 0);
		for (uint32_t i = 0; i < count; i++) {
			const StreamUpload &upload = p_uploads[first + i];
			memcpy(splats.ptr() + i * CHUNK_SPLATS * sizeof(PackedSplat), upload.data, upload.splat_count * sizeof(PackedSplat));
			if (p_sh_stride > 0) {
				memcpy(sh.ptr() + i * sh_slot_size, upload.data + upload.splat_count * sizeof(PackedSplat), upload.splat_count * p_sh_stride);
			}
		}
		const uint32_t slot = p_uploads[first].slot;
		RD::get_singleton()->buffer_update(stream_pool.splat_buffer, slot * CHUNK_SPLATS * sizeof(PackedSplat), splats.size(), splats.ptr());
		if (!sh.is_empty()) {
			RD::get_singleton()->buffer_update(stream_pool.sh_buffer, slot * sh_slot_size, sh.size(), sh.ptr());
		}
		first = end;
	}
}

void GaussianSplatStorage::_free_stream_pool() {
	for (RID *buffer : { &stream_pool.splat_buffer, &stream_pool.sh_buffer }) {
		if (buffer->is_valid()) {
			RD::get_singleton()->free_rid(*buffer);
		}
	}
	stream_pool = StreamPool();
}

bool GaussianSplatStorage::_resize_stream_pool(uint32_t p_capacity, uint32_t p_sh_stride) {
	RD *rd = RD::get_singleton();
	StreamPool pool;
	pool.capacity = p_capacity;
	pool.sh_stride = p_sh_stride;
	pool.splat_buffer = rd->storage_buffer_create(p_capacity * CHUNK_SPLATS * sizeof(PackedSplat));
	// Without view-dependent colors there is no data, but the shader still needs a buffer.
	pool.sh_buffer = rd->storage_buffer_create(MAX(p_capacity * CHUNK_SPLATS * p_sh_stride, uint32_t(sizeof(uint32_t))));
	if (pool.splat_buffer.is_null() || pool.sh_buffer.is_null()) {
		SWAP(pool, stream_pool);
		_free_stream_pool();
		SWAP(pool, stream_pool);
		ERR_FAIL_V_MSG(false, "Unable to allocate video memory for Gaussian splats.");
	}

	const uint32_t previous_capacity = stream_pool.capacity;
	const uint32_t used_count = previous_capacity - stream_pool.free_slots.size();
	if (used_count == 0) {
		for (uint32_t i = p_capacity; i > 0; i--) {
			pool.free_slots.push_back(i - 1);
		}
	} else if (stream_pool.sh_stride == p_sh_stride && p_capacity >= previous_capacity) {
		rd->buffer_copy(stream_pool.splat_buffer, pool.splat_buffer, 0, 0, previous_capacity * CHUNK_SPLATS * sizeof(PackedSplat));
		if (p_sh_stride > 0) {
			rd->buffer_copy(stream_pool.sh_buffer, pool.sh_buffer, 0, 0, previous_capacity * CHUNK_SPLATS * p_sh_stride);
		}
		for (uint32_t i = p_capacity; i > previous_capacity; i--) {
			pool.free_slots.push_back(i - 1);
		}
		for (uint32_t slot : stream_pool.free_slots) {
			pool.free_slots.push_back(slot);
		}
	} else {
		DEV_ASSERT(used_count <= p_capacity);
		// Neighbors in the old buffers stay together where possible, to copy them at once.
		struct Copy {
			uint32_t from = 0;
			uint32_t to = 0;
			uint32_t count = 0;
		};
		LocalVector<Copy> copies;
		uint32_t next_slot = 0;
		for (const Ref<GaussianSplatStream> &stream : streams) {
			for (uint32_t &slot : stream->slots) {
				if (slot == GaussianSplatStream::NONE) {
					continue;
				}
				if (!copies.is_empty() && copies[copies.size() - 1].from + copies[copies.size() - 1].count == slot) {
					copies[copies.size() - 1].count++;
				} else {
					copies.push_back({ slot, next_slot, 1 });
				}
				slot = next_slot++;
			}
		}
		const auto copy_slots = [&](RID p_from, RID p_to, uint32_t p_from_stride, uint32_t p_to_stride) {
			for (const Copy &copy : copies) {
				if (p_from_stride == p_to_stride) {
					rd->buffer_copy(p_from, p_to, copy.from * p_from_stride, copy.to * p_to_stride, copy.count * p_from_stride);
				} else {
					for (uint32_t i = 0; i < copy.count; i++) {
						rd->buffer_copy(p_from, p_to, (copy.from + i) * p_from_stride, (copy.to + i) * p_to_stride, MIN(p_from_stride, p_to_stride));
					}
				}
			}
		};
		copy_slots(stream_pool.splat_buffer, pool.splat_buffer, CHUNK_SPLATS * sizeof(PackedSplat), CHUNK_SPLATS * sizeof(PackedSplat));
		if (stream_pool.sh_stride > 0 && p_sh_stride > 0) {
			copy_slots(stream_pool.sh_buffer, pool.sh_buffer, CHUNK_SPLATS * stream_pool.sh_stride, CHUNK_SPLATS * p_sh_stride);
		}
		for (uint32_t i = p_capacity; i > next_slot; i--) {
			pool.free_slots.push_back(i - 1);
		}
	}

	SWAP(pool, stream_pool);
	for (RID buffer : { pool.splat_buffer, pool.sh_buffer }) {
		if (buffer.is_valid()) {
			rd->free_rid(buffer);
		}
	}
	return true;
}

void GaussianSplatStorage::_update_stream_pool() {
	uint32_t sh_stride = stream_pool.sh_stride;
	uint64_t total_count = 0;
	uint64_t required_count = 0;
	for (const Ref<GaussianSplatStream> &stream : streams) {
		if (stream->has_failed && stream->loaded_count == 0) {
			continue; // Don't try again.
		}
		sh_stride = MAX(sh_stride, stream->file->get_sh_stride());
		total_count += stream->slots.size();
		required_count += stream->root_count;
	}

	const uint64_t slot_size = CHUNK_SPLATS * (sizeof(PackedSplat) + sh_stride);
	const uint64_t budget = GLOBAL_GET_CACHED(uint64_t, "rendering/gaussian_splatting/streaming/memory_budget_mb") * 1024 * 1024 / slot_size;
	constexpr uint64_t MAX_CAPACITY = UINT32_MAX / (CHUNK_SPLATS * sizeof(PackedSplat));
	const uint32_t max_capacity = MIN(MAX(budget, required_count), MIN(MAX_CAPACITY, uint64_t(max_stream_capacity)));
	const uint32_t capacity = MIN(total_count, uint64_t(max_capacity));
	if (sh_stride == stream_pool.sh_stride && stream_pool.capacity >= capacity && stream_pool.capacity <= max_capacity) {
		return;
	}

	const uint32_t used_count = stream_pool.capacity - stream_pool.free_slots.size();
	if (used_count > capacity) {
		_unload_stream_groups(used_count - capacity);
	}
	if (!_resize_stream_pool(capacity, sh_stride)) {
		max_stream_capacity = stream_pool.capacity;
	}
	last_stream_views.clear();
}

void GaussianSplatStorage::_load_new_streams() {
	if (new_streams.is_empty()) {
		return;
	}
	for (uint32_t i = 0; i < new_streams.size(); i++) {
		const Ref<GaussianSplatStream> &stream = new_streams[i];
		GaussianSplatFile *file = stream->file.ptr();
		const LocalVector<Chunk> &chunks = file->get_chunks();
		if (file->get_preloaded_data().is_empty() && file->preload(0) != OK) {
			stream->has_failed = true;
			ERR_PRINT(vformat("Can't read Gaussian splats from \"%s\".", file->get_path()));
			continue;
		}
		if (file->get_sh_stride() > stream_pool.sh_stride) {
			stream->has_failed = true; // The buffers couldn't be created, which already was an error.
			continue;
		}
		if (stream_pool.free_slots.size() < stream->root_count) {
			_unload_stream_groups(stream->root_count - stream_pool.free_slots.size());
			if (stream_pool.free_slots.size() < stream->root_count) {
				stream->has_failed = true;
				continue;
			}
		}

		LocalVector<StreamUpload> uploads;
		const uint32_t first_chunk = file->get_first_preloaded_chunk();
		const auto load_chunk = [&](uint32_t p_chunk) {
			_load_stream_chunk(stream, p_chunk, file->get_preloaded_data().ptr() + file->get_chunks_size(first_chunk, p_chunk - first_chunk), uploads);
		};
		for (uint32_t j = chunks.size(); j > first_chunk; j--) {
			if (chunks[j - 1].parent == NO_PARENT) {
				load_chunk(j - 1);
			}
		}
		// Use the free space for the lowest levels of detail, which often is enough for everything. What the others need is
		// only known once they are visible.
		uint32_t available = stream_pool.free_slots.size() / (new_streams.size() - i);
		for (uint32_t j = chunks.size(); j > first_chunk && available > 0; j--) {
			const uint32_t parent = j - 1;
			if (!stream->has_children(parent) || stream->slots[parent] == GaussianSplatStream::NONE) {
				continue;
			}
			uint32_t first_child = parent;
			for (uint32_t k = stream->first_children[parent]; k != GaussianSplatStream::NONE; k = stream->next_siblings[k]) {
				first_child = MIN(first_child, k);
			}
			const uint32_t child_count = stream->get_child_count(parent);
			if (first_child < first_chunk || child_count > available) {
				continue;
			}
			for (uint32_t k = stream->first_children[parent]; k != GaussianSplatStream::NONE; k = stream->next_siblings[k]) {
				load_chunk(k);
			}
			stream->details[parent] = 1.0f;
			available -= child_count;
		}
		_upload_stream_chunks(uploads, file->get_sh_stride());
	}
	// Also if something failed. Copies share the file, so only do this at the end.
	for (const Ref<GaussianSplatStream> &stream : new_streams) {
		stream->file->clear_preloaded_data();
	}
	new_streams.clear();
	last_stream_views.clear();
}

void GaussianSplatStorage::_start_stream_job() {
	bool is_needed = false;
	for (const GaussianSplatStreamingJob::View &view : stream_views) {
		is_needed = is_needed || !(view.stream->is_loaded() || view.stream->has_failed);
	}
	bool has_changed = stream_views.size() != last_stream_views.size();
	for (uint32_t i = 0; i < stream_views.size() && !has_changed; i++) {
		has_changed = !(stream_views[i] == last_stream_views[i]);
	}
	if (!is_needed || !has_changed) {
		return;
	}

	stream_job.clear();
	stream_job.streams = streams;
	stream_job.views = stream_views;
	stream_job.free_slots = stream_pool.free_slots.size();
	stream_job.max_loaded_chunks = MAX_STREAMED_CHUNKS;
	last_stream_views = stream_views;
	stream_task = WorkerThreadPool::get_singleton()->add_native_task(&GaussianSplatStorage::_run_stream_job, &stream_job, false, "Stream Gaussian splats");
}

void GaussianSplatStorage::_finish_stream_job() {
	WorkerThreadPool::get_singleton()->wait_for_task_completion(stream_task);
	stream_task = WorkerThreadPool::INVALID_TASK_ID;

	// Some of them can be gone by now.
	for (uint32_t i : stream_job.failed_streams) {
		stream_job.streams[i]->has_failed = true;
	}
	for (const GaussianSplatStreamingJob::Group &group : stream_job.unloaded_groups) {
		const Ref<GaussianSplatStream> &stream = stream_job.streams[group.stream];
		if (stream->is_registered) {
			_unload_stream_group(stream, group.parent);
		}
	}
	for (uint32_t i = 0; i < stream_job.streams.size(); i++) {
		const Ref<GaussianSplatStream> &stream = stream_job.streams[i];
		if (!stream->is_registered || stream->has_failed) {
			continue;
		}
		LocalVector<StreamUpload> uploads;
		for (const GaussianSplatStreamingJob::Group &group : stream_job.loaded_groups) {
			if (group.stream != i || stream->slots[group.parent] == GaussianSplatStream::NONE || stream_pool.free_slots.size() < group.child_count) {
				continue;
			}
			for (uint32_t j = stream->first_children[group.parent]; j != GaussianSplatStream::NONE; j = stream->next_siblings[j]) {
				_load_stream_chunk(stream, j, stream_job.get_chunk_data(i, j), uploads);
			}
			fading_groups.push_back({ stream, group.parent });
		}
		_upload_stream_chunks(uploads, stream->file->get_sh_stride());
	}
	if (!stream_job.loaded_groups.is_empty()) {
		last_stream_views.clear(); // There can be more to load for the same views.
	}
	stream_job.clear();
}

void GaussianSplatStorage::add_stream_view(const GaussianSplat *p_gaussian_splat, const GaussianSplatView &p_view, float p_max_error) {
	const GaussianSplatStream *stream = p_gaussian_splat->stream.ptr();
	if (!stream) {
		return;
	}
	const GaussianSplatStreamingJob::View view = { stream, p_view, p_max_error };
	stream_views.push_back(view);
	// Loading starts in the next frame, so there has to be one.
	if (!stream->is_loaded() && !stream->has_failed && !last_stream_views.has(view)) {
		RenderingServerDefault::redraw_request();
	}
}

void GaussianSplatStorage::update_streams() {
	// Instances can also be updated in between, to use them for something else than rendering.
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	const bool is_new_frame = frame != last_stream_frame;
	if (!is_new_frame && new_streams.is_empty()) {
		return;
	}
	last_stream_frame = frame;

	if (stream_task != WorkerThreadPool::INVALID_TASK_ID && (!new_streams.is_empty() || WorkerThreadPool::get_singleton()->is_task_completed(stream_task))) {
		_finish_stream_job();
	}
	const bool is_idle = stream_task == WorkerThreadPool::INVALID_TASK_ID;
	if (is_idle && !streams.is_empty()) {
		_update_stream_pool();
		_load_new_streams();
		_start_stream_job();
	} else if (is_idle && stream_pool.capacity > 0) {
		_free_stream_pool();
		max_stream_capacity = UINT32_MAX;
	}
	stream_views.clear();

	if (is_new_frame) {
		// Frames that are drawn in between, or to a movie, don't have the time that passed.
		const uint64_t ticks = OS::get_singleton()->get_ticks_usec();
		const float step = (ticks - last_stream_ticks) / (STREAM_FADE_TIME * 1000000.0f);
		last_stream_ticks = ticks;
		for (uint32_t i = 0; i < fading_groups.size();) {
			const Ref<GaussianSplatStream> &stream = fading_groups[i].stream;
			float &detail = stream->details[fading_groups[i].parent];
			const bool is_loaded = stream->is_registered && stream->are_children_loaded(fading_groups[i].parent);
			if (is_loaded) {
				detail = MIN(detail + step, 1.0f);
			}
			if (!is_loaded || detail == 1.0f) {
				fading_groups.remove_at_unordered(i);
			} else {
				i++;
			}
		}
	}

	// The editor only draws again if something changes.
	if (stream_task != WorkerThreadPool::INVALID_TASK_ID || !fading_groups.is_empty()) {
		RenderingServerDefault::redraw_request();
	}
}

GaussianSplatStorage::GaussianSplatStorage() {
	singleton = this;
}

GaussianSplatStorage::~GaussianSplatStorage() {
	if (stream_task != WorkerThreadPool::INVALID_TASK_ID) {
		WorkerThreadPool::get_singleton()->wait_for_task_completion(stream_task);
	}
	_free_stream_pool();
	singleton = nullptr;
}
