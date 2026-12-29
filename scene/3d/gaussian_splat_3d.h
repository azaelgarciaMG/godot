/**************************************************************************/
/*  gaussian_splat_3d.h                                                   */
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

#include "scene/3d/visual_instance_3d.h"
#include "scene/resources/3d/gaussian_splat_baked_light.h"
#include "scene/resources/3d/gaussian_splat_data.h"

class GaussianSplat3D : public VisualInstance3D {
	GDCLASS(GaussianSplat3D, VisualInstance3D);

	Ref<GaussianSplatData> splats;
	Color captured_light_color = Color(1, 1, 1);
	float captured_light_energy = 1.0;
	float scene_light_energy = 1.0;
	float surface_shading = 0.0;
	float captured_reflections = 1.0;
	float lod_bias = 1.0;

	Ref<GaussianSplatBakedLight> baked_light;
	Ref<GaussianSplatBakedLight> second_baked_light;
	float baked_light_blend = 0.0;
	float highlight_energy = 1.0;
	float highlight_roughness = 0.3;
	float highlight_min_gloss = 0.2;

	float bake_cell_size = 0.04;
	bool bake_splat_shadows = false;
	int bake_bounces = 3;
	bool bake_highlights = false;
	float bake_probe_spacing = 0.5;

	void _splats_changed();
	void _update_lighting();
	void _update_baked_light();
	void _baked_light_changed();
	void _set_baked_light(Ref<GaussianSplatBakedLight> &r_light, const Ref<GaussianSplatBakedLight> &p_light);

protected:
	static void _bind_methods();

public:
	void set_splats(const Ref<GaussianSplatData> &p_splats);
	Ref<GaussianSplatData> get_splats() const;

	void set_captured_light_color(const Color &p_color);
	Color get_captured_light_color() const;

	void set_captured_light_energy(float p_energy);
	float get_captured_light_energy() const;

	void set_captured_reflections(float p_amount);
	float get_captured_reflections() const;

	void set_scene_light_energy(float p_energy);
	float get_scene_light_energy() const;

	void set_surface_shading(float p_amount);
	float get_surface_shading() const;

	void set_lod_bias(float p_bias);
	float get_lod_bias() const;

	void set_baked_light(const Ref<GaussianSplatBakedLight> &p_light);
	Ref<GaussianSplatBakedLight> get_baked_light() const;

	void set_second_baked_light(const Ref<GaussianSplatBakedLight> &p_light);
	Ref<GaussianSplatBakedLight> get_second_baked_light() const;

	void set_baked_light_blend(float p_blend);
	float get_baked_light_blend() const;

	void set_highlight_energy(float p_energy);
	float get_highlight_energy() const;

	void set_highlight_roughness(float p_roughness);
	float get_highlight_roughness() const;

	void set_highlight_min_gloss(float p_gloss);
	float get_highlight_min_gloss() const;

	void set_bake_cell_size(float p_size);
	float get_bake_cell_size() const;

	void set_bake_splat_shadows(bool p_enabled);
	bool is_baking_splat_shadows() const;

	void set_bake_bounces(int p_bounces);
	int get_bake_bounces() const;

	void set_bake_highlights(bool p_enabled);
	bool is_baking_highlights() const;

	void set_bake_probe_spacing(float p_spacing);
	float get_bake_probe_spacing() const;

	// What can't be changed after baking light.
	Dictionary get_light_settings() const;

	virtual AABB get_aabb() const override;
	virtual PackedStringArray get_configuration_warnings() const override;
};
