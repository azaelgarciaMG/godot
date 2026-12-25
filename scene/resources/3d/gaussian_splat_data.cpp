/**************************************************************************/
/*  gaussian_splat_data.cpp                                               */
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

#include "gaussian_splat_data.h"

#include "core/object/class_db.h"
#include "core/templates/hashfuncs.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

Error GaussianSplatData::set_packed_data(int p_splat_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_paint) {
	ERR_FAIL_COND_V(p_splat_count < 0, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_sh_degree < 0 || p_sh_degree > RendererGaussianSplatStorage::MAX_SH_DEGREE, ERR_INVALID_PARAMETER);
	const uint64_t packed_count = p_splats.size() / sizeof(RendererGaussianSplatStorage::PackedSplat);
	ERR_FAIL_COND_V(p_splats.size() % sizeof(RendererGaussianSplatStorage::PackedSplat) != 0, ERR_INVALID_DATA);
	ERR_FAIL_COND_V(p_chunks.is_empty() ? packed_count != uint64_t(p_splat_count) : packed_count < uint64_t(p_splat_count), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(uint64_t(p_sh.size()) != packed_count * RendererGaussianSplatStorage::get_sh_stride(p_sh_degree), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(!p_paint.is_empty() && uint64_t(p_paint.size()) != packed_count * sizeof(RendererGaussianSplatStorage::PackedPaint), ERR_INVALID_DATA);

	splat_count = p_splat_count;
	sh_degree = p_sh_degree;
	splats = p_splats;
	sh = p_sh;
	aabb = p_aabb;
	chunks = p_chunks;
	paint = p_paint;
	bake_settings = Dictionary();
	splats_hash = 0;

	RS::get_singleton()->gaussian_splat_set_data(gaussian_splat, packed_count, sh_degree, splats, sh, aabb, chunks, paint);
	emit_changed();
	return OK;
}

void GaussianSplatData::set_bake_settings(const Dictionary &p_settings) {
	bake_settings = p_settings;
	emit_changed();
}

int GaussianSplatData::get_packed_splat_count() const {
	return splats.size() / sizeof(RendererGaussianSplatStorage::PackedSplat);
}

uint32_t GaussianSplatData::get_splats_hash() const {
	if (splats_hash == 0) {
		splats_hash = MAX(hash_murmur3_buffer(splats.ptr(), splats.size()), 1u);
	}
	return splats_hash;
}

void GaussianSplatData::_set_data(const Dictionary &p_data) {
	if (p_data.is_empty()) {
		set_packed_data(0, 0, Vector<uint8_t>(), Vector<uint8_t>(), AABB());
		return;
	}

	ERR_FAIL_COND(!p_data.has("splat_count") || !p_data.has("sh_degree") || !p_data.has("splats") || !p_data.has("sh") || !p_data.has("aabb"));
	set_packed_data(p_data["splat_count"], p_data["sh_degree"], p_data["splats"], p_data["sh"], p_data["aabb"], p_data.get("chunks", Vector<uint8_t>()), p_data.get("paint", Vector<uint8_t>()));
	set_bake_settings(p_data.get("bake_settings", Dictionary()));
}

Dictionary GaussianSplatData::_get_data() const {
	Dictionary data;
	if (splat_count > 0) {
		data["splat_count"] = splat_count;
		data["sh_degree"] = sh_degree;
		data["splats"] = splats;
		data["sh"] = sh;
		data["aabb"] = aabb;
		if (!chunks.is_empty()) {
			data["chunks"] = chunks;
		}
		if (!paint.is_empty()) {
			data["paint"] = paint;
			data["bake_settings"] = bake_settings;
		}
	}
	return data;
}

void GaussianSplatData::_bind_methods() {
	ClassDB::bind_method(D_METHOD("get_splat_count"), &GaussianSplatData::get_splat_count);
	ClassDB::bind_method(D_METHOD("get_sh_degree"), &GaussianSplatData::get_sh_degree);
	ClassDB::bind_method(D_METHOD("get_aabb"), &GaussianSplatData::get_aabb);
	ClassDB::bind_method(D_METHOD("has_baked_light"), &GaussianSplatData::has_baked_light);

	ClassDB::bind_method(D_METHOD("_set_data", "data"), &GaussianSplatData::_set_data);
	ClassDB::bind_method(D_METHOD("_get_data"), &GaussianSplatData::_get_data);

	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "_data", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NO_EDITOR | PROPERTY_USAGE_INTERNAL), "_set_data", "_get_data");
}

GaussianSplatData::GaussianSplatData() {
	gaussian_splat = RS::get_singleton()->gaussian_splat_create();
}

GaussianSplatData::~GaussianSplatData() {
	ERR_FAIL_NULL(RenderingServer::get_singleton());
	RS::get_singleton()->free_rid(gaussian_splat);
}
