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

void GaussianSplatBakedLight::set_data(const Vector<uint8_t> &p_data) {
	ERR_FAIL_COND(p_data.size() % sizeof(uint32_t) != 0);
	data = p_data;
	emit_changed();
}

int GaussianSplatBakedLight::get_splat_count() const {
	return data.size() / sizeof(uint32_t);
}

Color GaussianSplatBakedLight::get_splat_light(int p_index) const {
	ERR_FAIL_INDEX_V(p_index, get_splat_count(), Color());
	return Color::from_rgbe9995(reinterpret_cast<const uint32_t *>(data.ptr())[p_index]);
}

void GaussianSplatBakedLight::_bind_methods() {
	ClassDB::bind_method(D_METHOD("get_splat_count"), &GaussianSplatBakedLight::get_splat_count);
	ClassDB::bind_method(D_METHOD("get_splat_light", "index"), &GaussianSplatBakedLight::get_splat_light);

	ClassDB::bind_method(D_METHOD("_set_data", "data"), &GaussianSplatBakedLight::set_data);
	ClassDB::bind_method(D_METHOD("_get_data"), &GaussianSplatBakedLight::get_data);

	ADD_PROPERTY(PropertyInfo(Variant::PACKED_BYTE_ARRAY, "_data", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NO_EDITOR | PROPERTY_USAGE_INTERNAL), "_set_data", "_get_data");
}
