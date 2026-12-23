/**************************************************************************/
/*  test_gaussian_splat_light_baker.h                                     */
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

#ifdef TOOLS_ENABLED

#include "../editor/gaussian_splat_light_baker.h"

#include "core/math/static_raycaster.h"
#include "scene/3d/light_3d.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "scene/resources/3d/primitive_meshes.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"
#include "tests/test_macros.h"

namespace TestGaussianSplatLightBaker {

using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

static Ref<GaussianSplatData> create_splats(const Vector<Vector3> &p_positions) {
	Vector<uint8_t> packed;
	packed.resize_initialized(p_positions.size() * sizeof(PackedSplat));
	PackedSplat *splats = reinterpret_cast<PackedSplat *>(packed.ptrw());
	for (int i = 0; i < p_positions.size(); i++) {
		for (int j = 0; j < 3; j++) {
			splats[i].position[j] = p_positions[i][j];
			splats[i].scale[j] = RendererGaussianSplatStorage::pack_scale(0.001f);
		}
		splats[i].rotation = RendererGaussianSplatStorage::pack_rotation(Quaternion());
	}
	Ref<GaussianSplatData> data;
	data.instantiate();
	data->set_packed_data(p_positions.size(), 0, packed, Vector<uint8_t>(), AABB(Vector3(-10, -10, -10), Vector3(20, 20, 20)));
	return data;
}

TEST_CASE("[SceneTree][GaussianSplatting] Unpack rotation and scale") {
	for (const Quaternion &rotation : { Quaternion(), Quaternion(Vector3(1, 0, 0), 3.0), Quaternion(Vector3(1, -2, 3).normalized(), 2.0), Quaternion(Vector3(0, 0, 1), -1.0) }) {
		CHECK(RendererGaussianSplatStorage::unpack_rotation(RendererGaussianSplatStorage::pack_rotation(rotation)).angle_to(rotation) < 0.005);
	}
	for (float scale : { 0.0001f, 0.02f, 1.0f, 50.0f }) {
		CHECK(RendererGaussianSplatStorage::unpack_scale(RendererGaussianSplatStorage::pack_scale(scale)) == doctest::Approx(scale).epsilon(0.001));
	}
}

TEST_CASE("[SceneTree][GaussianSplatting] Bake light") {
	Node3D *root = memnew(Node3D);
	SceneTree::get_singleton()->get_root()->add_child(root);
	const auto add_child = [&](Node3D *p_node, const Vector3 &p_position) {
		root->add_child(p_node);
		p_node->set_owner(root);
		p_node->set_position(p_position);
	};

	GaussianSplat3D *splats = memnew(GaussianSplat3D);
	splats->set_splats(create_splats({ Vector3(0, 0, 0), Vector3(1, 0, 0), Vector3(100, 0, 0) }));
	add_child(splats, Vector3(5, 0, 0));

	OmniLight3D *light = memnew(OmniLight3D);
	light->set_bake_mode(Light3D::BAKE_STATIC);
	light->set_param(Light3D::PARAM_RANGE, 1000.0); // Large enough to not matter.
	light->set_param(Light3D::PARAM_ENERGY, 3.0);
	light->set_color(Color(1, 0, 0));
	add_child(light, Vector3(5, 2, 0));

	GaussianSplatLightBaker baker;
	String error;

	SUBCASE("Without static lights") {
		light->set_bake_mode(Light3D::BAKE_DYNAMIC);
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("With lights on other layers") {
		light->set_cull_mask(2);
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Canceled") {
		const auto cancel = [](float p_progress, const String &p_description, void *p_userdata) { return true; };
		CHECK(baker.bake(splats, root, cancel, nullptr, error).is_null());
		CHECK(error.is_empty());
	}

	SUBCASE("Light decreases with the distance") {
		const Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK(baker.get_light_count() == 1);
		REQUIRE(baked_light->get_splat_count() == 3);
		CHECK(baked_light->get_splat_light(0).r == doctest::Approx(3.0 / 2.0).epsilon(0.01));
		CHECK(baked_light->get_splat_light(0).g == doctest::Approx(0.0));
		CHECK(baked_light->get_splat_light(1).r == doctest::Approx(3.0 / Math::sqrt(5.0)).epsilon(0.01));
	}

	SUBCASE("Only used for the same splats") {
		const Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		splats->set_baked_light(baked_light);
		const int warning_count = splats->get_configuration_warnings().size();

		CHECK(baked_light->is_made_for(create_splats({ Vector3(0, 0, 0), Vector3(1, 0, 0), Vector3(100, 0, 0) })));
		CHECK_FALSE(baked_light->is_made_for(create_splats({ Vector3(0, 0, 0), Vector3(1, 0, 0) })));
		CHECK_FALSE(baked_light->is_made_for(Ref<GaussianSplatData>()));

		// The same number of splats, but others.
		const Ref<GaussianSplatData> other = create_splats({ Vector3(0, 0, 0), Vector3(1, 0, 0), Vector3(50, 0, 0) });
		CHECK_FALSE(baked_light->is_made_for(other));
		splats->set_splats(other);
		CHECK(splats->get_configuration_warnings().size() == warning_count + 1);

		// The hash has to survive saving, and files without one still work.
		Ref<GaussianSplatBakedLight> copy = baked_light->duplicate();
		CHECK(copy->get_splats_hash() == baked_light->get_splats_hash());
		CHECK_FALSE(copy->is_made_for(other));
		copy->set_data(baked_light->get_data(), 0);
		CHECK(copy->is_made_for(other));
	}

	SUBCASE("Shadows") {
		if (StaticRaycaster::create().is_valid()) {
			light->set_shadow(true);
			Ref<BoxMesh> mesh;
			mesh.instantiate();
			mesh->set_size(Vector3(0.2, 0.2, 0.2));
			MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
			mesh_instance->set_mesh(mesh);
			add_child(mesh_instance, Vector3(5, 1, 0)); // Between the light and the first splat.

			Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked_light.is_valid());
			CHECK(baked_light->get_splat_light(0).r == doctest::Approx(0.0));
			CHECK(baked_light->get_splat_light(1).r > 1.0);

			// Moving objects don't leave shadows behind.
			mesh_instance->set_gi_mode(GeometryInstance3D::GI_MODE_DYNAMIC);
			GaussianSplatLightBaker other_baker;
			baked_light = other_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked_light.is_valid());
			CHECK(baked_light->get_splat_light(0).r > 1.0);
		}
	}

	memdelete(root);
}

} // namespace TestGaussianSplatLightBaker

#endif // TOOLS_ENABLED
