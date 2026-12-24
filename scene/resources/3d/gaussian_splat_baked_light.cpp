/**************************************************************************/
/*  gaussian_splat_baked_light.cpp                                        */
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

#include "gaussian_splat_baked_light.h"

#include "core/object/class_db.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

Error GaussianSplatBakedLight::set_grid(const Transform3D &p_transform, const Vector3i &p_size, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_normals, uint32_t p_splats_hash) {
	ERR_FAIL_COND_V(p_size.x < 0 || p_size.y < 0 || p_size.z < 0, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(uint64_t(p_data.size()) != RendererGaussianSplatStorage::get_baked_light_size(p_size), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(p_normals.size() % sizeof(uint32_t) != 0, ERR_INVALID_DATA);

	transform = p_transform;
	size = p_size;
	data = p_data;
	normals = p_normals;
	splats_hash = p_splats_hash;
	emit_changed();
	return OK;
}

void GaussianSplatBakedLight::_set_grid(const Dictionary &p_grid) {
	if (p_grid.is_empty()) {
		set_grid(Transform3D(), Vector3i(), Vector<uint8_t>(), Vector<uint8_t>(), 0);
		return;
	}

	ERR_FAIL_COND(!p_grid.has("transform") || !p_grid.has("size") || !p_grid.has("data") || !p_grid.has("splats_hash"));
	set_grid(p_grid["transform"], p_grid["size"], p_grid["data"], p_grid.get("normals", Vector<uint8_t>()), p_grid["splats_hash"]);
}

Dictionary GaussianSplatBakedLight::_get_grid() const {
	Dictionary grid;
	if (!data.is_empty()) {
		grid["transform"] = transform;
		grid["size"] = size;
		grid["data"] = data;
		if (!normals.is_empty()) {
			grid["normals"] = normals;
		}
		grid["splats_hash"] = splats_hash;
	}
	return grid;
}

bool GaussianSplatBakedLight::is_made_for(const Ref<GaussianSplatData> &p_splats) const {
	return p_splats.is_valid() && !data.is_empty() && splats_hash == p_splats->get_splats_hash();
}

Color GaussianSplatBakedLight::get_light(const Vector3 &p_position) const {
	if (data.is_empty()) {
		return Color(0, 0, 0);
	}

	const Vector3 position = transform.affine_inverse().xform(p_position).clampf(0.0, 1.0);
	const auto get_cell = [&](const Vector3i &p_size) {
		const Vector3i cell = Vector3i(position * Vector3(p_size)).min(p_size - Vector3i(1, 1, 1));
		return (int64_t(cell.z) * p_size.y + cell.y) * p_size.x + cell.x;
	};
	const Vector3i indirect_size = RendererGaussianSplatStorage::get_indirect_light_size(size);
	const int64_t cell_count = int64_t(size.x) * size.y * size.z;
	const uint32_t *values = reinterpret_cast<const uint32_t *>(data.ptr());
	const Color light = Color::from_rgbe9995(values[get_cell(size)]) + Color::from_rgbe9995(values[cell_count * RendererGaussianSplatStorage::BAKED_LIGHT_TEXTURE_INDIRECT + get_cell(indirect_size)]);
	return Color(light.r, light.g, light.b);
}

void GaussianSplatBakedLight::_bind_methods() {
	ClassDB::bind_method(D_METHOD("get_grid_size"), &GaussianSplatBakedLight::get_grid_size);
	ClassDB::bind_method(D_METHOD("get_light", "position"), &GaussianSplatBakedLight::get_light);

	ClassDB::bind_method(D_METHOD("_set_grid", "grid"), &GaussianSplatBakedLight::_set_grid);
	ClassDB::bind_method(D_METHOD("_get_grid"), &GaussianSplatBakedLight::_get_grid);

	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "_grid", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NO_EDITOR | PROPERTY_USAGE_INTERNAL), "_set_grid", "_get_grid");
}
