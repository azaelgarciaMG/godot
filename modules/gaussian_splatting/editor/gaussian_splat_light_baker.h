/**************************************************************************/
/*  gaussian_splat_light_baker.h                                          */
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

#include "core/math/color.h"
#include "core/math/transform_3d.h"
#include "core/templates/local_vector.h"
#include "scene/3d/gaussian_splat_3d.h"

class Image;
class Light3D;
class Node;
class StaticRaycaster;

// Calculates the light that static lights add to each splat, including the shadows of static geometry.
//
// Lights work like in gaussian_splat_composite.glsl, so splats look the same after baking. The difference
// is that light is averaged over the extents of each splat, and that shadows are traced. This makes them
// as soft as the size of the light says.
class GaussianSplatLightBaker {
public:
	// Returns whether to cancel.
	typedef bool (*StepFunction)(float p_progress, const String &p_description, void *p_userdata);

private:
	struct Light {
		enum Type {
			TYPE_DIRECTIONAL,
			TYPE_OMNI,
			TYPE_SPOT,
			TYPE_AREA,
		};

		Type type = TYPE_DIRECTIONAL;
		String name;
		Vector3 color; // Linear, multiplied by the energy.
		Vector3 position;
		Vector3 direction;
		float size = 0.0f; // Radius, or its tangent for directional lights.
		float range = 0.0f;
		float attenuation = 0.0f;
		float cos_spot_angle = 0.0f;
		float inv_spot_attenuation = 0.0f;
		Vector3 area_width;
		Vector3 area_height;
		Ref<Image> area_image;

		bool shadow = false;
		float shadow_opacity = 0.0f;
		float shadow_bias = 0.0f;
		uint32_t shadow_caster_mask = 0;
	};

	// One way to pick a point of a splat and a point of a light.
	struct Sample {
		Vector3 deviation; // Follows a normal distribution.
		Vector2 light; // Between 0 and 1.
	};

	static constexpr uint32_t MIN_SAMPLES = 16; // Enough where nothing changes.
	static constexpr uint32_t MAX_SAMPLES = 64;
	static constexpr uint32_t SAMPLE_SETS = 64;
	static constexpr uint32_t BLOCK_SIZE = 1024; // In splats.
	static constexpr uint32_t BLOCKS_PER_STEP = 64;

	GaussianSplat3D *node = nullptr;
	Transform3D transform;
	const Vector<uint8_t> *packed_splats = nullptr;
	uint32_t splat_count = 0;

	LocalVector<Light> lights;
	Ref<StaticRaycaster> raycaster;
	LocalVector<uint32_t> caster_layers;
	LocalVector<Sample> samples;
	LocalVector<Vector3> result;

	const Light *current_light = nullptr;
	uint32_t first_block = 0;

	void _add_light(Light3D *p_light);
	void _add_caster(const Vector<Vector3> &p_vertices, uint32_t p_layers);
	void _add_casters(Node *p_node);
	void _find_nodes(Node *p_node, bool p_casters);
	void _create_samples();

	static float _get_form_factor(const Vector3 (&p_corners)[4], const Vector3 &p_normal);
	// Light reaching a point if there is nothing in between, and the ray to test for that.
	Vector3 _get_light(const Light &p_light, const Vector3 &p_position, const Vector2 &p_sample, Vector3 &r_ray, float &r_ray_length) const;
	void _bake_block(uint32_t p_index, void *p_userdata);

public:
	// Returns null in case of an error, or without one if it was canceled.
	Ref<GaussianSplatBakedLight> bake(GaussianSplat3D *p_node, Node *p_root, StepFunction p_step, void *p_userdata, String &r_error);

	int get_light_count() const { return lights.size(); }
};
