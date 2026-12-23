/**************************************************************************/
/*  gaussian_splat_3d.cpp                                                 */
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

#include "gaussian_splat_3d.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "servers/rendering/rendering_server.h"

void GaussianSplat3D::_splats_changed() {
	update_gizmos();
}

void GaussianSplat3D::set_splats(const Ref<GaussianSplatData> &p_splats) {
	if (splats == p_splats) {
		return;
	}

	const Callable changed_callback = callable_mp(this, &GaussianSplat3D::_splats_changed);
	if (splats.is_valid()) {
		splats->disconnect_changed(changed_callback);
	}

	splats = p_splats;

	if (splats.is_valid()) {
		splats->connect_changed(changed_callback);
		set_base(splats->get_rid());
	} else {
		set_base(RID());
	}

	update_gizmos();
	update_configuration_warnings();
}

Ref<GaussianSplatData> GaussianSplat3D::get_splats() const {
	return splats;
}

void GaussianSplat3D::_update_light_energy() {
	RS::get_singleton()->instance_set_gaussian_splat_light_energy(get_instance(), captured_light_energy, scene_light_energy);
}

void GaussianSplat3D::set_captured_light_energy(float p_energy) {
	captured_light_energy = MAX(p_energy, 0.0f);
	_update_light_energy();
}

float GaussianSplat3D::get_captured_light_energy() const {
	return captured_light_energy;
}

void GaussianSplat3D::set_scene_light_energy(float p_energy) {
	scene_light_energy = MAX(p_energy, 0.0f);
	_update_light_energy();
}

float GaussianSplat3D::get_scene_light_energy() const {
	return scene_light_energy;
}

AABB GaussianSplat3D::get_aabb() const {
	return splats.is_valid() ? splats->get_aabb() : AABB();
}

PackedStringArray GaussianSplat3D::get_configuration_warnings() const {
	PackedStringArray warnings = VisualInstance3D::get_configuration_warnings();

	if (OS::get_singleton()->get_current_rendering_method() != "forward_plus") {
		warnings.push_back(RTR("Gaussian splats are only visible when using the Forward+ renderer."));
	}
	if (splats.is_null()) {
		warnings.push_back(RTR("Nothing is visible because no splats have been assigned. Import a Gaussian splat PLY file and assign it to the \"splats\" property."));
	}

	return warnings;
}

void GaussianSplat3D::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_splats", "splats"), &GaussianSplat3D::set_splats);
	ClassDB::bind_method(D_METHOD("get_splats"), &GaussianSplat3D::get_splats);

	ClassDB::bind_method(D_METHOD("set_captured_light_energy", "energy"), &GaussianSplat3D::set_captured_light_energy);
	ClassDB::bind_method(D_METHOD("get_captured_light_energy"), &GaussianSplat3D::get_captured_light_energy);

	ClassDB::bind_method(D_METHOD("set_scene_light_energy", "energy"), &GaussianSplat3D::set_scene_light_energy);
	ClassDB::bind_method(D_METHOD("get_scene_light_energy"), &GaussianSplat3D::get_scene_light_energy);

	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "splats", PROPERTY_HINT_RESOURCE_TYPE, GaussianSplatData::get_class_static()), "set_splats", "get_splats");

	ADD_GROUP("Lighting", "");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "captured_light_energy", PROPERTY_HINT_RANGE, "0,2,0.01,or_greater"), "set_captured_light_energy", "get_captured_light_energy");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "scene_light_energy", PROPERTY_HINT_RANGE, "0,2,0.01,or_greater"), "set_scene_light_energy", "get_scene_light_energy");
}
