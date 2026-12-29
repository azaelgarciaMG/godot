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
	_update_baked_light();
	update_gizmos();
	update_configuration_warnings();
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

	_splats_changed();
}

Ref<GaussianSplatData> GaussianSplat3D::get_splats() const {
	return splats;
}

void GaussianSplat3D::_update_lighting() {
	RS::get_singleton()->instance_set_gaussian_splat_lighting(get_instance(), captured_light_color, captured_light_energy, scene_light_energy, surface_shading, captured_reflections);
	update_configuration_warnings();
}

void GaussianSplat3D::set_captured_light_color(const Color &p_color) {
	captured_light_color = p_color;
	_update_lighting();
}

Color GaussianSplat3D::get_captured_light_color() const {
	return captured_light_color;
}

void GaussianSplat3D::set_captured_light_energy(float p_energy) {
	captured_light_energy = MAX(p_energy, 0.0f);
	_update_lighting();
}

float GaussianSplat3D::get_captured_light_energy() const {
	return captured_light_energy;
}

void GaussianSplat3D::set_captured_reflections(float p_amount) {
	captured_reflections = CLAMP(p_amount, 0.0f, 1.0f);
	_update_lighting();
}

float GaussianSplat3D::get_captured_reflections() const {
	return captured_reflections;
}

void GaussianSplat3D::set_scene_light_energy(float p_energy) {
	scene_light_energy = MAX(p_energy, 0.0f);
	_update_lighting();
}

float GaussianSplat3D::get_scene_light_energy() const {
	return scene_light_energy;
}

void GaussianSplat3D::set_surface_shading(float p_amount) {
	surface_shading = CLAMP(p_amount, 0.0f, 1.0f);
	_update_lighting();
}

float GaussianSplat3D::get_surface_shading() const {
	return surface_shading;
}

void GaussianSplat3D::set_lod_bias(float p_bias) {
	ERR_FAIL_COND_MSG(p_bias <= 0.0f, "The LOD bias must be greater than 0.");
	lod_bias = p_bias;
	RS::get_singleton()->instance_geometry_set_lod_bias(get_instance(), lod_bias);
}

float GaussianSplat3D::get_lod_bias() const {
	return lod_bias;
}

void GaussianSplat3D::_update_baked_light() {
	// Light that was made for other splats is wrong for these, even if there are as many of them.
	const RID light = baked_light.is_valid() && baked_light->is_made_for(splats) ? baked_light->get_rid() : RID();
	const RID second_light = second_baked_light.is_valid() && second_baked_light->is_made_for(splats) ? second_baked_light->get_rid() : RID();
	RS::get_singleton()->instance_set_gaussian_splat_baked_light(get_instance(), light, second_light, baked_light_blend, highlight_energy, highlight_roughness, highlight_min_gloss);
}

void GaussianSplat3D::_baked_light_changed() {
	_update_baked_light();
	update_configuration_warnings();
}

void GaussianSplat3D::_set_baked_light(Ref<GaussianSplatBakedLight> &r_light, const Ref<GaussianSplatBakedLight> &p_light) {
	if (r_light == p_light) {
		return;
	}
	const Callable changed_callback = callable_mp(this, &GaussianSplat3D::_baked_light_changed);
	if (r_light.is_valid()) {
		r_light->disconnect_changed(changed_callback);
	}
	r_light = p_light;
	if (r_light.is_valid()) {
		// Both lights can be the same.
		r_light->connect_changed(changed_callback, CONNECT_REFERENCE_COUNTED);
	}
	_baked_light_changed();
}

void GaussianSplat3D::set_baked_light(const Ref<GaussianSplatBakedLight> &p_light) {
	_set_baked_light(baked_light, p_light);
}

Ref<GaussianSplatBakedLight> GaussianSplat3D::get_baked_light() const {
	return baked_light;
}

void GaussianSplat3D::set_second_baked_light(const Ref<GaussianSplatBakedLight> &p_light) {
	_set_baked_light(second_baked_light, p_light);
}

Ref<GaussianSplatBakedLight> GaussianSplat3D::get_second_baked_light() const {
	return second_baked_light;
}

void GaussianSplat3D::set_baked_light_blend(float p_blend) {
	baked_light_blend = CLAMP(p_blend, 0.0f, 1.0f);
	_update_baked_light();
}

float GaussianSplat3D::get_baked_light_blend() const {
	return baked_light_blend;
}

void GaussianSplat3D::set_highlight_energy(float p_energy) {
	highlight_energy = MAX(p_energy, 0.0f);
	_update_baked_light();
}

float GaussianSplat3D::get_highlight_energy() const {
	return highlight_energy;
}

void GaussianSplat3D::set_highlight_roughness(float p_roughness) {
	highlight_roughness = CLAMP(p_roughness, 0.05f, 1.0f);
	_update_baked_light();
}

float GaussianSplat3D::get_highlight_roughness() const {
	return highlight_roughness;
}

void GaussianSplat3D::set_highlight_min_gloss(float p_gloss) {
	highlight_min_gloss = CLAMP(p_gloss, 0.0f, 1.0f);
	_update_baked_light();
}

float GaussianSplat3D::get_highlight_min_gloss() const {
	return highlight_min_gloss;
}

void GaussianSplat3D::set_bake_cell_size(float p_size) {
	bake_cell_size = MAX(p_size, 0.001f);
}

float GaussianSplat3D::get_bake_cell_size() const {
	return bake_cell_size;
}

void GaussianSplat3D::set_bake_splat_shadows(bool p_enabled) {
	bake_splat_shadows = p_enabled;
}

bool GaussianSplat3D::is_baking_splat_shadows() const {
	return bake_splat_shadows;
}

void GaussianSplat3D::set_bake_bounces(int p_bounces) {
	bake_bounces = CLAMP(p_bounces, 0, 16);
}

int GaussianSplat3D::get_bake_bounces() const {
	return bake_bounces;
}

void GaussianSplat3D::set_bake_highlights(bool p_enabled) {
	bake_highlights = p_enabled;
}

bool GaussianSplat3D::is_baking_highlights() const {
	return bake_highlights;
}

void GaussianSplat3D::set_bake_probe_spacing(float p_spacing) {
	bake_probe_spacing = MAX(p_spacing, 0.0f);
}

float GaussianSplat3D::get_bake_probe_spacing() const {
	return bake_probe_spacing;
}

Dictionary GaussianSplat3D::get_light_settings() const {
	Dictionary settings;
	settings["captured_light"] = captured_light_color.srgb_to_linear() * captured_light_energy;
	settings["scene_light_energy"] = scene_light_energy;
	settings["surface_shading"] = surface_shading;
	return settings;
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
	} else if (baked_light.is_valid()) {
		const Dictionary bake_settings = baked_light->get_bake_settings();
		// If there are none, only models get light from it, and everything can still be changed.
		const Dictionary settings = bake_settings.is_empty() ? Dictionary() : get_light_settings();
		for (const KeyValue<Variant, Variant> &kv : settings) {
			if (bake_settings.get(kv.key, Variant()) != kv.value) {
				warnings.push_back(RTR("The captured light, scene light energy or surface shading changed since the light was baked. Bake the lights again to update it."));
				break;
			}
		}
	}
	if (splats.is_valid()) {
		for (const Ref<GaussianSplatBakedLight> &light : { baked_light, second_baked_light }) {
			if (light.is_valid() && !light->is_made_for(splats)) {
				warnings.push_back(RTR("The baked light was made for other splats. Bake the lights again to update it."));
				break;
			}
		}
	}

	return warnings;
}

void GaussianSplat3D::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_splats", "splats"), &GaussianSplat3D::set_splats);
	ClassDB::bind_method(D_METHOD("get_splats"), &GaussianSplat3D::get_splats);

	ClassDB::bind_method(D_METHOD("set_captured_light_color", "color"), &GaussianSplat3D::set_captured_light_color);
	ClassDB::bind_method(D_METHOD("get_captured_light_color"), &GaussianSplat3D::get_captured_light_color);

	ClassDB::bind_method(D_METHOD("set_captured_light_energy", "energy"), &GaussianSplat3D::set_captured_light_energy);
	ClassDB::bind_method(D_METHOD("get_captured_light_energy"), &GaussianSplat3D::get_captured_light_energy);

	ClassDB::bind_method(D_METHOD("set_captured_reflections", "amount"), &GaussianSplat3D::set_captured_reflections);
	ClassDB::bind_method(D_METHOD("get_captured_reflections"), &GaussianSplat3D::get_captured_reflections);

	ClassDB::bind_method(D_METHOD("set_scene_light_energy", "energy"), &GaussianSplat3D::set_scene_light_energy);
	ClassDB::bind_method(D_METHOD("get_scene_light_energy"), &GaussianSplat3D::get_scene_light_energy);

	ClassDB::bind_method(D_METHOD("set_surface_shading", "amount"), &GaussianSplat3D::set_surface_shading);
	ClassDB::bind_method(D_METHOD("get_surface_shading"), &GaussianSplat3D::get_surface_shading);
	ClassDB::bind_method(D_METHOD("set_lod_bias", "bias"), &GaussianSplat3D::set_lod_bias);
	ClassDB::bind_method(D_METHOD("get_lod_bias"), &GaussianSplat3D::get_lod_bias);

	ClassDB::bind_method(D_METHOD("set_baked_light", "light"), &GaussianSplat3D::set_baked_light);
	ClassDB::bind_method(D_METHOD("get_baked_light"), &GaussianSplat3D::get_baked_light);

	ClassDB::bind_method(D_METHOD("set_second_baked_light", "light"), &GaussianSplat3D::set_second_baked_light);
	ClassDB::bind_method(D_METHOD("get_second_baked_light"), &GaussianSplat3D::get_second_baked_light);

	ClassDB::bind_method(D_METHOD("set_baked_light_blend", "blend"), &GaussianSplat3D::set_baked_light_blend);
	ClassDB::bind_method(D_METHOD("get_baked_light_blend"), &GaussianSplat3D::get_baked_light_blend);

	ClassDB::bind_method(D_METHOD("set_highlight_energy", "energy"), &GaussianSplat3D::set_highlight_energy);
	ClassDB::bind_method(D_METHOD("get_highlight_energy"), &GaussianSplat3D::get_highlight_energy);

	ClassDB::bind_method(D_METHOD("set_highlight_roughness", "roughness"), &GaussianSplat3D::set_highlight_roughness);
	ClassDB::bind_method(D_METHOD("get_highlight_roughness"), &GaussianSplat3D::get_highlight_roughness);

	ClassDB::bind_method(D_METHOD("set_highlight_min_gloss", "gloss"), &GaussianSplat3D::set_highlight_min_gloss);
	ClassDB::bind_method(D_METHOD("get_highlight_min_gloss"), &GaussianSplat3D::get_highlight_min_gloss);

	ClassDB::bind_method(D_METHOD("set_bake_cell_size", "size"), &GaussianSplat3D::set_bake_cell_size);
	ClassDB::bind_method(D_METHOD("get_bake_cell_size"), &GaussianSplat3D::get_bake_cell_size);

	ClassDB::bind_method(D_METHOD("set_bake_splat_shadows", "enabled"), &GaussianSplat3D::set_bake_splat_shadows);
	ClassDB::bind_method(D_METHOD("is_baking_splat_shadows"), &GaussianSplat3D::is_baking_splat_shadows);

	ClassDB::bind_method(D_METHOD("set_bake_bounces", "bounces"), &GaussianSplat3D::set_bake_bounces);
	ClassDB::bind_method(D_METHOD("get_bake_bounces"), &GaussianSplat3D::get_bake_bounces);

	ClassDB::bind_method(D_METHOD("set_bake_highlights", "enabled"), &GaussianSplat3D::set_bake_highlights);
	ClassDB::bind_method(D_METHOD("is_baking_highlights"), &GaussianSplat3D::is_baking_highlights);

	ClassDB::bind_method(D_METHOD("set_bake_probe_spacing", "spacing"), &GaussianSplat3D::set_bake_probe_spacing);
	ClassDB::bind_method(D_METHOD("get_bake_probe_spacing"), &GaussianSplat3D::get_bake_probe_spacing);

	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "splats", PROPERTY_HINT_RESOURCE_TYPE, GaussianSplatData::get_class_static()), "set_splats", "get_splats");

	ADD_GROUP("Lighting", "");
	ADD_PROPERTY(PropertyInfo(Variant::COLOR, "captured_light_color", PROPERTY_HINT_COLOR_NO_ALPHA), "set_captured_light_color", "get_captured_light_color");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "captured_light_energy", PROPERTY_HINT_RANGE, "0,2,0.01,or_greater"), "set_captured_light_energy", "get_captured_light_energy");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "captured_reflections", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_captured_reflections", "get_captured_reflections");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "scene_light_energy", PROPERTY_HINT_RANGE, "0,2,0.01,or_greater"), "set_scene_light_energy", "get_scene_light_energy");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "surface_shading", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_surface_shading", "get_surface_shading");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lod_bias", PROPERTY_HINT_RANGE, "0.02,4,0.01,or_greater,exp"), "set_lod_bias", "get_lod_bias");

	ADD_GROUP("Baked Light", "");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "baked_light", PROPERTY_HINT_RESOURCE_TYPE, GaussianSplatBakedLight::get_class_static()), "set_baked_light", "get_baked_light");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "second_baked_light", PROPERTY_HINT_RESOURCE_TYPE, GaussianSplatBakedLight::get_class_static()), "set_second_baked_light", "get_second_baked_light");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "baked_light_blend", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_baked_light_blend", "get_baked_light_blend");

	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "highlight_energy", PROPERTY_HINT_RANGE, "0,4,0.01,or_greater"), "set_highlight_energy", "get_highlight_energy");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "highlight_roughness", PROPERTY_HINT_RANGE, "0.05,1,0.01"), "set_highlight_roughness", "get_highlight_roughness");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "highlight_min_gloss", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_highlight_min_gloss", "get_highlight_min_gloss");

	ADD_GROUP("Bake", "bake_");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "bake_cell_size", PROPERTY_HINT_RANGE, "0.01,0.5,0.001,or_greater,suffix:m"), "set_bake_cell_size", "get_bake_cell_size");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "bake_splat_shadows"), "set_bake_splat_shadows", "is_baking_splat_shadows");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "bake_bounces", PROPERTY_HINT_RANGE, "0,16,1"), "set_bake_bounces", "get_bake_bounces");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "bake_highlights"), "set_bake_highlights", "is_baking_highlights");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "bake_probe_spacing", PROPERTY_HINT_RANGE, "0,2,0.05,or_greater,suffix:m"), "set_bake_probe_spacing", "get_bake_probe_spacing");
}
