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

#include "core/config/project_settings.h"
#include "core/object/class_db.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

static constexpr const char *FILE_EXTENSION = "gsplat";

void GaussianSplatData::_set_file(const Ref<GaussianSplatFile> &p_file) {
	file = p_file;
	const GaussianSplatFile::Info &info = file->get_info();
	splat_count = info.splat_count;
	sh_degree = info.sh_degree;
	aabb = info.aabb;
	has_paint = info.has_paint;
	bake_settings = info.bake_settings;
	splats.clear();
	sh.clear();
	chunks.clear();
	paint.clear();

	RS::get_singleton()->gaussian_splat_set_file(gaussian_splat, file);
	emit_changed();
}

Error GaussianSplatData::load_file(const String &p_path) {
	Error err = OK;
	const Ref<GaussianSplatFile> new_file = GaussianSplatFile::open(p_path, &err);
	if (new_file.is_null()) {
		return err;
	}
	// Read what the renderer starts with here, as this can be another thread. Nothing is needed without a renderer
	// that supports splats.
	if (RenderingDevice::get_singleton()) {
		err = new_file->preload(GLOBAL_GET_CACHED(uint64_t, "rendering/gaussian_splatting/streaming/memory_budget_mb") * 1024 * 1024);
		ERR_FAIL_COND_V_MSG(err != OK, err, vformat("Can't read Gaussian splats from \"%s\".", p_path));
	}
	_set_file(new_file);
	return OK;
}

Error GaussianSplatData::save_file(const String &p_path, ResourceUID::ID p_uid) const {
	const PackedData data = get_packed_data();
	ERR_FAIL_COND_V_MSG(splat_count > 0 && data.splats.is_empty(), ERR_FILE_CANT_READ, "Can't read the Gaussian splats to save.");
	GaussianSplatFile::Info info;
	info.splat_count = splat_count;
	info.sh_degree = sh_degree;
	info.aabb = aabb;
	info.bake_settings = bake_settings;
	return GaussianSplatFile::save(p_path, info, data.splats, data.sh, data.chunks, data.paint, p_uid);
}

GaussianSplatData::PackedData GaussianSplatData::get_packed_data() const {
	if (file.is_null()) {
		return { splats, sh, chunks, paint };
	}
	PackedData data;
	const Error err = file->read_all(data.splats, data.sh, data.chunks, data.paint);
	ERR_FAIL_COND_V_MSG(err != OK, PackedData(), vformat("Can't read Gaussian splats from \"%s\".", file->get_path()));
	return data;
}

uint64_t GaussianSplatData::get_packed_size() const {
	if (file.is_valid()) {
		return file->get_chunks_size(0, file->get_chunks().size());
	}
	return splats.size() + sh.size() + paint.size();
}

Error GaussianSplatData::copy_from(const Ref<Resource> &p_resource) {
	const Ref<GaussianSplatData> other = p_resource;
	if (other.is_null() || other->file.is_null()) {
		return Resource::copy_from(p_resource);
	}
	// Share the file, instead of reading everything.
	set_local_to_scene(other->is_local_to_scene());
	set_name(other->get_name());
	_set_file(other->file);
	return OK;
}

Error GaussianSplatData::set_packed_data(int p_splat_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_paint) {
	ERR_FAIL_COND_V(p_splat_count < 0, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_sh_degree < 0 || p_sh_degree > RendererGaussianSplatStorage::MAX_SH_DEGREE, ERR_INVALID_PARAMETER);
	const uint64_t packed_count = p_splats.size() / sizeof(RendererGaussianSplatStorage::PackedSplat);
	ERR_FAIL_COND_V(p_splats.size() % sizeof(RendererGaussianSplatStorage::PackedSplat) != 0, ERR_INVALID_DATA);
	ERR_FAIL_COND_V(p_chunks.is_empty() ? packed_count != uint64_t(p_splat_count) : packed_count < uint64_t(p_splat_count), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(uint64_t(p_sh.size()) != packed_count * RendererGaussianSplatStorage::get_sh_stride(p_sh_degree), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(!p_paint.is_empty() && uint64_t(p_paint.size()) != packed_count * sizeof(RendererGaussianSplatStorage::PackedPaint), ERR_INVALID_DATA);

	file.unref();
	splat_count = p_splat_count;
	sh_degree = p_sh_degree;
	splats = p_splats;
	sh = p_sh;
	aabb = p_aabb;
	chunks = p_chunks;
	paint = p_paint;
	has_paint = !paint.is_empty();
	bake_settings = Dictionary();

	RS::get_singleton()->gaussian_splat_set_data(gaussian_splat, packed_count, sh_degree, splats, sh, aabb, chunks, paint);
	emit_changed();
	return OK;
}

void GaussianSplatData::set_bake_settings(const Dictionary &p_settings) {
	bake_settings = p_settings;
	emit_changed();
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
		data["aabb"] = aabb;
		const PackedData packed_data = get_packed_data();
		data["splats"] = packed_data.splats;
		data["sh"] = packed_data.sh;
		if (!packed_data.chunks.is_empty()) {
			data["chunks"] = packed_data.chunks;
		}
		if (has_paint) {
			data["paint"] = packed_data.paint;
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

Ref<Resource> ResourceFormatLoaderGaussianSplatData::load(const String &p_path, const String &p_original_path, Error *r_error, bool p_use_sub_threads, float *r_progress, CacheMode p_cache_mode) {
	Ref<GaussianSplatData> data;
	data.instantiate();
	const Error err = data->load_file(p_path);
	if (r_error) {
		*r_error = err;
	}
	return err == OK ? data : Ref<GaussianSplatData>();
}

void ResourceFormatLoaderGaussianSplatData::get_recognized_extensions(List<String> *p_extensions) const {
	p_extensions->push_back(FILE_EXTENSION);
}

bool ResourceFormatLoaderGaussianSplatData::handles_type(const String &p_type) const {
	return p_type == GaussianSplatData::get_class_static();
}

String ResourceFormatLoaderGaussianSplatData::get_resource_type(const String &p_path) const {
	return p_path.has_extension(FILE_EXTENSION) ? String(GaussianSplatData::get_class_static()) : String();
}

ResourceUID::ID ResourceFormatLoaderGaussianSplatData::get_resource_uid(const String &p_path) const {
	return p_path.has_extension(FILE_EXTENSION) ? GaussianSplatFile::get_uid(p_path) : ResourceUID::INVALID_ID;
}

bool ResourceFormatLoaderGaussianSplatData::has_custom_uid_support() const {
	return true;
}

Error ResourceFormatSaverGaussianSplatData::save(const Ref<Resource> &p_resource, const String &p_path, uint32_t p_flags) {
	const Ref<GaussianSplatData> data = p_resource;
	ERR_FAIL_COND_V(data.is_null(), ERR_INVALID_PARAMETER);
	return data->save_file(p_path, ResourceSaver::get_resource_id_for_path(p_path, true));
}

Error ResourceFormatSaverGaussianSplatData::set_uid(const String &p_path, ResourceUID::ID p_uid) {
	if (!p_path.has_extension(FILE_EXTENSION)) {
		return ERR_FILE_UNRECOGNIZED;
	}
	return GaussianSplatFile::set_uid(p_path, p_uid);
}

bool ResourceFormatSaverGaussianSplatData::recognize(const Ref<Resource> &p_resource) const {
	return Object::cast_to<GaussianSplatData>(p_resource.ptr()) != nullptr;
}

void ResourceFormatSaverGaussianSplatData::get_recognized_extensions(const Ref<Resource> &p_resource, List<String> *p_extensions) const {
	if (recognize(p_resource)) {
		p_extensions->push_back(FILE_EXTENSION);
	}
}
