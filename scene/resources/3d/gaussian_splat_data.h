/**************************************************************************/
/*  gaussian_splat_data.h                                                 */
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

#include "core/io/resource.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/math/aabb.h"
#include "servers/rendering/storage/gaussian_splat_file.h"

class GaussianSplatData : public Resource {
	GDCLASS(GaussianSplatData, Resource);

	RID gaussian_splat;

	int splat_count = 0;
	int sh_degree = 0;
	AABB aabb;
	bool has_paint = false;
	Dictionary bake_settings;
	Ref<GaussianSplatFile> file; // If there is one, nothing else is kept in memory.
	Vector<uint8_t> splats;
	Vector<uint8_t> sh;
	Vector<uint8_t> chunks;
	Vector<uint8_t> paint;

	void _set_file(const Ref<GaussianSplatFile> &p_file);
	void _set_data(const Dictionary &p_data);
	Dictionary _get_data() const;

protected:
	static void _bind_methods();

public:
	// All splats, with the lower levels of detail after the original ones.
	struct PackedData {
		Vector<uint8_t> splats;
		Vector<uint8_t> sh;
		Vector<uint8_t> chunks;
		Vector<uint8_t> paint;
	};

	// Files are streamed by the renderer, which only loads what is needed for the current view.
	Error load_file(const String &p_path);
	Error save_file(const String &p_path, ResourceUID::ID p_uid = ResourceUID::INVALID_ID) const;

	// Takes data packed as described in `RendererGaussianSplatStorage`. With chunks, there can be more splats after
	// the original ones, for lower levels of detail. With paint, the colors already include baked light.
	Error set_packed_data(int p_splat_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks = Vector<uint8_t>(), const Vector<uint8_t> &p_paint = Vector<uint8_t>());
	PackedData get_packed_data() const; // Slow if there is a file, as this reads all of it.
	uint64_t get_packed_size() const;

	int get_splat_count() const { return splat_count; }
	int get_sh_degree() const { return sh_degree; }
	AABB get_aabb() const { return aabb; }
	bool has_baked_light() const { return has_paint; }

	// How light was baked, to know when it's outdated and to bake it again. See `GaussianSplat3D`.
	void set_bake_settings(const Dictionary &p_settings);
	Dictionary get_bake_settings() const { return bake_settings; }

	virtual RID get_rid() const override { return gaussian_splat; }
	virtual Error copy_from(const Ref<Resource> &p_resource) override;

	GaussianSplatData();
	~GaussianSplatData();
};

class ResourceFormatLoaderGaussianSplatData : public ResourceFormatLoader {
	GDSOFTCLASS(ResourceFormatLoaderGaussianSplatData, ResourceFormatLoader);

public:
	virtual Ref<Resource> load(const String &p_path, const String &p_original_path = "", Error *r_error = nullptr, bool p_use_sub_threads = false, float *r_progress = nullptr, CacheMode p_cache_mode = CACHE_MODE_REUSE) override;
	virtual void get_recognized_extensions(List<String> *p_extensions) const override;
	virtual bool handles_type(const String &p_type) const override;
	virtual String get_resource_type(const String &p_path) const override;
	virtual ResourceUID::ID get_resource_uid(const String &p_path) const override;
	virtual bool has_custom_uid_support() const override;
};

class ResourceFormatSaverGaussianSplatData : public ResourceFormatSaver {
	GDSOFTCLASS(ResourceFormatSaverGaussianSplatData, ResourceFormatSaver);

public:
	virtual Error save(const Ref<Resource> &p_resource, const String &p_path, uint32_t p_flags = 0) override;
	virtual Error set_uid(const String &p_path, ResourceUID::ID p_uid) override;
	virtual bool recognize(const Ref<Resource> &p_resource) const override;
	virtual void get_recognized_extensions(const Ref<Resource> &p_resource, List<String> *p_extensions) const override;
};
