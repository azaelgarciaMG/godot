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

// Horizontal squares made of flat, opaque splats. Each one has a center and half of the side.
static Ref<GaussianSplatData> create_squares(const Vector<Plane> &p_squares) {
	constexpr float SPACING = 0.05f;
	Vector<PackedSplat> splats;
	for (const Plane &square : p_squares) {
		const int count = Math::round(square.d / SPACING);
		for (int x = -count; x <= count; x++) {
			for (int z = -count; z <= count; z++) {
				PackedSplat splat = {};
				splat.position[0] = square.normal.x + x * SPACING;
				splat.position[1] = square.normal.y;
				splat.position[2] = square.normal.z + z * SPACING;
				splat.scale[0] = RendererGaussianSplatStorage::pack_scale(SPACING);
				splat.scale[1] = RendererGaussianSplatStorage::pack_scale(0.002f);
				splat.scale[2] = RendererGaussianSplatStorage::pack_scale(SPACING);
				splat.rotation = RendererGaussianSplatStorage::pack_rotation(Quaternion());
				splat.opacity = UINT16_MAX;
				splat.color[0] = Math::make_half_float(1.0f);
				splats.push_back(splat);
			}
		}
	}

	Vector<uint8_t> packed;
	packed.resize(splats.size() * sizeof(PackedSplat));
	memcpy(packed.ptrw(), splats.ptr(), packed.size());
	Ref<GaussianSplatData> data;
	data.instantiate();
	data->set_packed_data(splats.size(), 0, packed, Vector<uint8_t>(), AABB(Vector3(-10, -10, -10), Vector3(20, 20, 20)));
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

TEST_CASE("[SceneTree][GaussianSplatting] Trace rays through splats") {
	GaussianSplatTracer tracer;
	tracer.add_splat(Vector3(1, 0, 0), Basis::from_scale(Vector3(0.1, 0.1, 0.1)), 0.5);
	tracer.add_splat(Vector3(2, 0, 0), Basis::from_scale(Vector3(0.001, 1.5, 1.5)), 0.8); // In another grid.
	tracer.add_splat(Vector3(20, 0, 0), Basis::from_scale(Vector3(0.1, 0.1, 0.1)), 1.0); // Out of bounds.
	tracer.build(AABB(Vector3(-1, -1, -1), Vector3(5, 2, 2)), 0.1);

	const Vector3 right(1, 0, 0);
	CHECK(tracer.get_transmittance(Vector3(), right, 0.0, 0.5) == doctest::Approx(1.0));
	CHECK(tracer.get_transmittance(Vector3(), right, 0.0, 1.5) == doctest::Approx(0.5));
	CHECK(tracer.get_transmittance(Vector3(), right, 0.0, 100.0) == doctest::Approx(0.5 * 0.2));
	CHECK(tracer.get_transmittance(Vector3(), right, 1.5, 100.0) == doctest::Approx(0.2));
	CHECK(tracer.get_transmittance(Vector3(-10, 0, 0), right, 0.0, 11.5) == doctest::Approx(0.5));
	CHECK(tracer.get_transmittance(Vector3(0, 0.1, 0), right, 0.0, 1.5) == doctest::Approx(1.0 - 0.5 * Math::exp(-0.5)));
	CHECK(tracer.get_transmittance(Vector3(1.5, 0, 0), -right, 0.0, 100.0) == doctest::Approx(0.5));
	CHECK(tracer.get_transmittance(Vector3(0, 5, 0), right, 0.0, 100.0) == doctest::Approx(1.0));
}

// Two triangles, facing where the normal says.
static Vector<Vector3> create_quad(const Vector3 &p_center, const Vector3 &p_normal, const Vector3 &p_half_width) {
	const Vector3 half_height = p_normal.cross(p_half_width);
	const Vector3 corners[4] = { p_center - p_half_width - half_height, p_center + p_half_width - half_height, p_center + p_half_width + half_height, p_center - p_half_width + half_height };
	return { corners[0], corners[2], corners[1], corners[0], corners[3], corners[2] };
}

static Vector3 get_normal(const Ref<GaussianSplatBakedLight> &p_baked_light, int p_splat) {
	const uint32_t packed = reinterpret_cast<const uint32_t *>(p_baked_light->get_normals().ptr())[p_splat];
	return packed == 0 ? Vector3() : Vector3::octahedron_decode(Vector2(packed & 0xFFFF, packed >> 16) / 65535.0);
}

TEST_CASE("[SceneTree][GaussianSplatting] Find the surface of splats") {
	// The top and the side of an edge at the origin.
	const Vector3 up(0, 1, 0);
	const Vector3 right(1, 0, 0);
	const AABB bounds(Vector3(-2, -2, -2), Vector3(4, 4, 4));
	GaussianSplatSurfaces surfaces;
	surfaces.add_triangles(create_quad(Vector3(-1, 0, 0), up, Vector3(1, 0, 0)), bounds);
	surfaces.add_triangles(create_quad(Vector3(0, -1, 0), right, Vector3(0, 1, 0)), bounds);
	surfaces.add_triangles(create_quad(Vector3(50, 0, 0), up, Vector3(1, 0, 0)), bounds);
	CHECK(surfaces.get_triangle_count() == 4);

	const Basis horizontal = Basis::from_scale(Vector3(0.05, 0.002, 0.05));
	const Basis vertical = Basis::from_scale(Vector3(0.002, 0.05, 0.05));
	const Basis round = Basis::from_scale(Vector3(0.02, 0.02, 0.02));
	CHECK(surfaces.find_normal(Vector3(-0.5, 0.01, 0), horizontal).is_equal_approx(up));
	CHECK(surfaces.find_normal(Vector3(0.01, -0.5, 0), vertical).is_equal_approx(right));
	// Too far away.
	CHECK(surfaces.find_normal(Vector3(-0.5, 0.14, 0), round).is_equal_approx(up));
	CHECK(surfaces.find_normal(Vector3(-0.5, 0.16, 0), round) == Vector3());
	// Next to the edge, the closest side isn't always the right one.
	CHECK(surfaces.find_normal(Vector3(-0.01, -0.005, 0), horizontal).is_equal_approx(up));
	CHECK(surfaces.find_normal(Vector3(-0.005, -0.01, 0), horizontal).is_equal_approx(up));
	CHECK(surfaces.find_normal(Vector3(-0.01, -0.005, 0), vertical).is_equal_approx(right));
	CHECK(surfaces.find_normal(Vector3(-0.005, -0.01, 0), round).is_equal_approx(right));

	// Smoothing keeps edges.
	for (uint32_t i = 0; i < surfaces.get_triangle_count(); i++) {
		CHECK(surfaces.get_smooth_normal(i).is_equal_approx(i < 2 ? up : right));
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
	splats->set_splats(create_squares({ Plane(0, 0, 0, 1.5) }));
	splats->set_bake_bounces(0);
	add_child(splats, Vector3(5, 0, 0));
	// Right above the floor, where the renderer takes the light from.
	const Vector3 center(0, 0.05, 0);
	const Vector3 side(1, 0.05, 0);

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

	SUBCASE("Out of range") {
		light->set_param(Light3D::PARAM_RANGE, 1.0);
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Light decreases with the distance") {
		const Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK(baker.get_light_count() == 1);
		CHECK(baker.get_cell_size() == doctest::Approx(0.04));
		CHECK(baked_light->get_light(center).r == doctest::Approx(3.0 / 1.95).epsilon(0.02));
		CHECK(baked_light->get_light(center).g == doctest::Approx(0.0));
		CHECK(baked_light->get_light(side).r == doctest::Approx(3.0 / Vector3(1, 1.95, 0).length()).epsilon(0.02));
	}

	SUBCASE("Transformed splats") {
		// This is relative to the node, so it only has to stay above the floor in the scene.
		splats->set_rotation(Vector3(0, 1, 0));
		splats->set_scale(Vector3(0.5, 0.5, 0.5));
		const Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK(baked_light->get_light(center * 2.0).r == doctest::Approx(3.0 / 1.95).epsilon(0.02));
		CHECK(baked_light->get_light(Vector3(1, 0.1, 0)).r == doctest::Approx(3.0 / Vector3(0.5, 1.95, 0).length()).epsilon(0.02));
	}

	SUBCASE("Only used for the same splats") {
		const Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		splats->set_baked_light(baked_light);
		const int warning_count = splats->get_configuration_warnings().size();

		CHECK(baked_light->is_made_for(create_squares({ Plane(0, 0, 0, 1.5) })));
		CHECK_FALSE(baked_light->is_made_for(Ref<GaussianSplatData>()));
		Ref<GaussianSplatBakedLight> empty;
		empty.instantiate();
		CHECK_FALSE(empty->is_made_for(splats->get_splats()));

		// The same number of splats, but others.
		const Ref<GaussianSplatData> other = create_squares({ Plane(0, 1, 0, 1.5) });
		REQUIRE(other->get_splat_count() == splats->get_splats()->get_splat_count());
		CHECK_FALSE(baked_light->is_made_for(other));
		splats->set_splats(other);
		CHECK(splats->get_configuration_warnings().size() == warning_count + 1);

		// All of it has to survive saving.
		const Ref<GaussianSplatBakedLight> copy = baked_light->duplicate();
		CHECK(copy->get_splats_hash() == baked_light->get_splats_hash());
		CHECK(copy->get_grid_size() == baked_light->get_grid_size());
		CHECK(copy->get_light(center) == baked_light->get_light(center));
	}

	SUBCASE("Reflected light") {
		// The ceiling is behind the light, but it still gets some from the floor.
		splats->set_splats(create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 3, 0, 1.5) }));
		light->set_shadow(true);
		splats->set_bake_splat_shadows(true);
		light->set_position(Vector3(5, 3.5, 0));
		Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK(baked_light->get_light(center).r < 0.1);

		light->set_position(Vector3(5, 2, 0));
		light->set_shadow(false);
		GaussianSplatLightBaker direct_baker;
		baked_light = direct_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		const float direct = baked_light->get_light(Vector3(0, 2.95, 0)).r;

		float previous = direct;
		for (int bounces = 1; bounces < 4; bounces++) {
			splats->set_bake_bounces(bounces);
			GaussianSplatLightBaker bounce_baker;
			baked_light = bounce_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked_light.is_valid());
			const Color result = baked_light->get_light(Vector3(0, 2.95, 0));
			CHECK(result.r > previous);
			CHECK(result.r < direct * 2.0);
			CHECK(result.g == doctest::Approx(0.0));
			previous = result.r;
		}
	}

	SUBCASE("Reflected light is smooth") {
		// Only a small part of the floor is lit, and only that part lights the ceiling.
		splats->set_splats(create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1.8, 0, 1.5) }));
		light->set_shadow(false);
		light->set_position(Vector3(5, 0.3, 0));
		light->set_param(Light3D::PARAM_RANGE, 0.8);
		splats->set_bake_bounces(1);
		splats->set_bake_cell_size(0.04);
		Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());

		float largest_difference = 0.0f;
		for (int i = -6; i <= 6; i++) {
			const float light_before = baked_light->get_light(Vector3((i - 1) * 0.08, 1.7, 0)).r;
			const float light_here = baked_light->get_light(Vector3(i * 0.08, 1.7, 0)).r;
			const float light_after = baked_light->get_light(Vector3((i + 1) * 0.08, 1.7, 0)).r;
			REQUIRE(light_here > 0.0);
			largest_difference = MAX(largest_difference, Math::abs(light_here * 2.0f / (light_before + light_after) - 1.0f));
		}
		CHECK(largest_difference < 0.1);
	}

	SUBCASE("Normals") {
		// Tilted, so that the transform of the node matters.
		splats->set_transform(Transform3D(Basis(Vector3(0, 0, 1), 0.5).scaled(Vector3(1.0, 2.0, 1.0)), Vector3(5, 0, 0)));
		light->set_position(Vector3(5, 4, 0));
		const Transform3D transform = splats->get_global_transform();
		Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK_MESSAGE(baked_light->get_normals().is_empty(), "There is no mesh.");

		// Doesn't reach all of the splats.
		const Vector3 normal = transform.basis.xform(Vector3(1, 0, 0)).cross(Vector3(0, 0, -1)).normalized();
		Ref<ArrayMesh> mesh;
		mesh.instantiate();
		const auto set_quad = [&](const Vector3 &p_half_width) {
			Array arrays;
			arrays.resize(Mesh::ARRAY_MAX);
			arrays[Mesh::ARRAY_VERTEX] = create_quad(Vector3(), normal, p_half_width);
			mesh->clear_surfaces();
			mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
		};
		set_quad(Vector3(0, 0, 0.5));
		MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
		mesh_instance->set_mesh(mesh);
		add_child(mesh_instance, Vector3(5, 0, 0));
		GaussianSplatLightBaker small_baker;
		baked_light = small_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK_MESSAGE(baked_light->get_normals().is_empty(), "The mesh is too small.");

		set_quad(Vector3(0, 0, 5));
		GaussianSplatLightBaker large_baker;
		baked_light = large_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		const int splat_count = splats->get_splats()->get_splat_count();
		REQUIRE(baked_light->get_normals().size() == splat_count * int(sizeof(uint32_t)));
		for (int i = 0; i < splat_count; i += splat_count / 5) {
			CHECK(transform.basis.xform(get_normal(baked_light, i)).normalized().dot(normal) > 0.9999);
		}

		const Ref<GaussianSplatBakedLight> copy = baked_light->duplicate();
		CHECK(copy->get_normals() == baked_light->get_normals());
	}

	SUBCASE("Shadows of splats") {
		light->set_shadow(true);
		splats->set_splats(create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1, 0, 0.2) }));
		Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK(baked_light->get_light(center).r > 1.0);

		splats->set_bake_splat_shadows(true);
		GaussianSplatLightBaker other_baker;
		baked_light = other_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked_light.is_valid());
		CHECK(baked_light->get_light(center).r < 0.05);
		CHECK(baked_light->get_light(side).r > 1.0);
	}

	SUBCASE("Shadows of meshes") {
		if (StaticRaycaster::create().is_valid()) {
			light->set_shadow(true);
			Ref<BoxMesh> mesh;
			mesh.instantiate();
			mesh->set_size(Vector3(0.2, 0.2, 0.2));
			MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
			mesh_instance->set_mesh(mesh);
			add_child(mesh_instance, Vector3(5, 1, 0)); // Between the light and the center.

			Ref<GaussianSplatBakedLight> baked_light = baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked_light.is_valid());
			CHECK(baked_light->get_light(center).r == doctest::Approx(0.0));
			CHECK(baked_light->get_light(side).r > 1.0);

			// Moving objects don't leave shadows behind.
			mesh_instance->set_gi_mode(GeometryInstance3D::GI_MODE_DYNAMIC);
			GaussianSplatLightBaker other_baker;
			baked_light = other_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked_light.is_valid());
			CHECK(baked_light->get_light(center).r > 1.0);
		}
	}

	memdelete(root);
}

} // namespace TestGaussianSplatLightBaker

#endif // TOOLS_ENABLED
