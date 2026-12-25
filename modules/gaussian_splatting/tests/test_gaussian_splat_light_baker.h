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
#include "../editor/gaussian_splat_painter.h"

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
using PackedPaint = RendererGaussianSplatStorage::PackedPaint;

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

static float get_opacity(const PackedSplat &p_splat, const Vector3 &p_position) {
	const Vector3 offset = Basis(RendererGaussianSplatStorage::unpack_rotation(p_splat.rotation)).xform_inv(p_position - Vector3(p_splat.position[0], p_splat.position[1], p_splat.position[2]));
	float distance_squared = 0.0f;
	for (int i = 0; i < 2; i++) { // As seen along the last axis.
		const float distance = offset[i] / RendererGaussianSplatStorage::unpack_scale(p_splat.scale[i]);
		distance_squared += distance * distance;
	}
	return p_splat.opacity / 65535.0f * Math::exp(-0.5f * distance_squared);
}

TEST_CASE("[SceneTree][GaussianSplatting] Split splats") {
	for (const float opacity : { 0.05f, 0.5f, 0.93f, 1.0f }) {
		PackedSplat splat = {};
		splat.position[0] = 3.0f;
		splat.rotation = RendererGaussianSplatStorage::pack_rotation(Quaternion(Vector3(1, 2, 3).normalized(), 1.0));
		splat.scale[0] = RendererGaussianSplatStorage::pack_scale(0.2f);
		splat.scale[1] = RendererGaussianSplatStorage::pack_scale(0.1f);
		splat.scale[2] = RendererGaussianSplatStorage::pack_scale(0.001f);
		splat.opacity = opacity * UINT16_MAX;

		const Basis rotation(RendererGaussianSplatStorage::unpack_rotation(splat.rotation));
		for (int axis = 0; axis < 2; axis++) {
			PackedSplat parts[GaussianSplatPainter::SPLIT_COUNT];
			GaussianSplatPainter::split(splat, axis, parts);
			CHECK(parts[0].position[0] == splat.position[0]);

			float largest_difference = 0.0f;
			for (int x = -15; x <= 15; x++) {
				for (int y = -15; y <= 15; y++) {
					const Vector3 position = Vector3(3, 0, 0) + rotation.xform(Vector3(x * 0.04, y * 0.02, 0.0));
					float transmittance = 1.0f;
					for (const PackedSplat &part : parts) {
						transmittance *= 1.0f - get_opacity(part, position);
					}
					largest_difference = MAX(largest_difference, Math::abs(1.0f - transmittance - get_opacity(splat, position)));
				}
			}
			CHECK(largest_difference < 0.07f);
		}
	}
}

TEST_CASE("[SceneTree][GaussianSplatting] Paint splats") {
	const float sh_constant = RendererGaussianSplatStorage::SH_CONSTANT;
	for (const Vector3 &light : { Vector3(1, 1, 1), Vector3(0.3, 0.1, 0.6), Vector3(0.9, 2.5, 0.05) }) {
		const Vector3 tint = GaussianSplatPainter::get_tint(light);
		for (const Color &color : { Color(0.5, 0.4, 0.6), Color(0.1, 0.8, 0.3), Color(0.25, 0.15, 0.95) }) {
			PackedSplat splat = {};
			for (int i = 0; i < 3; i++) {
				splat.color[i] = Math::make_half_float((color[i] - 0.5f) / sh_constant);
			}
			splat.sh_scale = Math::make_half_float(0.7f);
			// The largest one is red, and the one after it is green.
			uint32_t sh[2] = { 0x7777770E, 0x7 };
			sh[0] = (sh[0] & ~0xFFu) | 14u | (3u << 4);
			GaussianSplatPainter::paint(tint, 1, splat, sh);

			const Color exact = color.srgb_to_linear() * Color(light.x, light.y, light.z);
			for (int i = 0; i < 3; i++) {
				const float result = 0.5f + sh_constant * Math::half_to_float(splat.color[i]);
				CHECK(result == doctest::Approx(exact.linear_to_srgb()[i]).epsilon(0.015));
				const float original = RendererGaussianSplatStorage::remove_tint(Math::half_to_float(splat.color[i]), tint[i]);
				CHECK(0.5f + sh_constant * original == doctest::Approx(color[i]).epsilon(0.01));
			}
			const float scale = Math::half_to_float(splat.sh_scale) / RendererGaussianSplatStorage::SH_QUANTIZED_MAX;
			CHECK((int(sh[0] & 15) - 7) * scale == doctest::Approx(0.7 * tint.x).epsilon(0.1));
			CHECK((int((sh[0] >> 4) & 15) - 7) * scale == doctest::Approx(-0.4 * tint.y).epsilon(0.2));
			CHECK(((sh[0] >> 8) & 15) == 7);
		}
	}

	CHECK_MESSAGE(GaussianSplatPainter::get_tint(Vector3()).x > 0.0, "The original color has to be recoverable.");
}

// The light that was painted on the closest splat, including the captured one.
static Vector3 get_painted_light(const Ref<GaussianSplatData> &p_splats, const Vector3 &p_position, Vector3 *r_normal = nullptr) {
	const PackedSplat *splats = reinterpret_cast<const PackedSplat *>(p_splats->get_packed_splats().ptr());
	const PackedPaint *paint = reinterpret_cast<const PackedPaint *>(p_splats->get_packed_paint().ptr());
	int closest = 0;
	float closest_distance = Math::INF;
	for (int i = 0; i < p_splats->get_splat_count(); i++) {
		const float distance = p_position.distance_squared_to(Vector3(splats[i].position[0], splats[i].position[1], splats[i].position[2]));
		if (distance < closest_distance) {
			closest_distance = distance;
			closest = i;
		}
	}
	if (r_normal) {
		*r_normal = paint[closest].normal == 0 ? Vector3() : RendererGaussianSplatStorage::unpack_normal(paint[closest].normal);
	}
	const Vector3 tint = RendererGaussianSplatStorage::unpack_tint(paint[closest].tint);
	return Vector3(Math::pow(tint.x, real_t(2.4)), Math::pow(tint.y, real_t(2.4)), Math::pow(tint.z, real_t(2.4)));
}

TEST_CASE("[SceneTree][GaussianSplatting] Bake light into the colors") {
	Node3D *root = memnew(Node3D);
	SceneTree::get_singleton()->get_root()->add_child(root);
	const auto add_child = [&](Node3D *p_node, const Vector3 &p_position) {
		root->add_child(p_node);
		p_node->set_owner(root);
		p_node->set_position(p_position);
	};

	const Ref<GaussianSplatData> source = create_squares({ Plane(0, 0, 0, 1.5) });
	GaussianSplat3D *splats = memnew(GaussianSplat3D);
	splats->set_splats(source);
	splats->set_bake_bounces(0);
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
		CHECK(baker.paint(splats, source, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Without splats") {
		CHECK(baker.paint(splats, Ref<GaussianSplatData>(), root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Canceled") {
		const auto cancel = [](float p_progress, const String &p_description, void *p_userdata) { return true; };
		CHECK(baker.paint(splats, source, root, cancel, nullptr, error).is_null());
		CHECK(error.is_empty());
	}

	SUBCASE("Light decreases with the distance") {
		const Ref<GaussianSplatData> painted = baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(painted->has_baked_light());
		CHECK_FALSE(source->has_baked_light());
		CHECK(painted->get_splat_count() == source->get_splat_count() + baker.get_split_count());
		CHECK(get_painted_light(painted, Vector3()).x == doctest::Approx(1.0 + 3.0 / 2.0).epsilon(0.03));
		CHECK(get_painted_light(painted, Vector3()).y == doctest::Approx(1.0).epsilon(0.02));
		CHECK(get_painted_light(painted, Vector3(1, 0, 0)).x == doctest::Approx(1.0 + 3.0 / Vector3(1, 2, 0).length()).epsilon(0.03));
	}

	SUBCASE("Transformed splats") {
		splats->set_rotation(Vector3(0, 1, 0));
		splats->set_scale(Vector3(0.5, 0.5, 0.5));
		const Ref<GaussianSplatData> painted = baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(get_painted_light(painted, Vector3(1, 0, 0)).x == doctest::Approx(1.0 + 3.0 / Vector3(0.5, 2, 0).length()).epsilon(0.03));
	}

	SUBCASE("Settings of the node") {
		splats->set_captured_light_energy(0.25);
		splats->set_scene_light_energy(0.5);
		const Ref<GaussianSplatData> painted = baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(get_painted_light(painted, Vector3()).x == doctest::Approx(0.25 + 0.5 * 3.0 / 2.0).epsilon(0.03));
		CHECK(get_painted_light(painted, Vector3()).y == doctest::Approx(0.25).epsilon(0.02));

		// They are part of the colors now, so there is a warning after changing them.
		splats->set_splats(painted);
		const int warning_count = splats->get_configuration_warnings().size();
		splats->set_captured_light_energy(0.5);
		CHECK(splats->get_configuration_warnings().size() == warning_count + 1);
		splats->set_captured_light_energy(0.25);
		CHECK(splats->get_configuration_warnings().size() == warning_count);

		// All of it has to survive saving.
		const Ref<GaussianSplatData> copy = painted->duplicate();
		CHECK(copy->get_packed_paint() == painted->get_packed_paint());
		CHECK(copy->get_bake_settings() == painted->get_bake_settings());

		// Baking again needs the original splats.
		ERR_PRINT_OFF;
		GaussianSplatLightBaker other_baker;
		CHECK(other_baker.paint(splats, painted, root, nullptr, nullptr, error).is_null());
		ERR_PRINT_ON;
		GaussianSplatLightBaker another_baker;
		const Ref<GaussianSplatData> again = another_baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(again.is_valid());
		CHECK(again->get_splat_count() == painted->get_splat_count());
		CHECK(get_painted_light(again, Vector3()).is_equal_approx(get_painted_light(painted, Vector3())));
	}

	SUBCASE("Splats are only split where the light changes") {
		light->set_position(Vector3(5, 50, 0));
		Ref<GaussianSplatData> painted = baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(baker.get_split_count() == 0);

		light->set_position(Vector3(5, 0.2, 0));
		light->set_param(Light3D::PARAM_RANGE, 0.5);
		GaussianSplatLightBaker other_baker;
		painted = other_baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(other_baker.get_split_count() > 0);
		CHECK(other_baker.get_split_count() <= source->get_splat_count() / 8);
	}

	SUBCASE("Reflected light") {
		// Only the floor is lit, and lights the ceiling.
		const Ref<GaussianSplatData> room = create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1.8, 0, 1.5) });
		light->set_position(Vector3(5, 0.3, 0));
		light->set_param(Light3D::PARAM_RANGE, 0.8);
		light->set_param(Light3D::PARAM_ENERGY, 30.0);
		Ref<GaussianSplatData> painted = baker.paint(splats, room, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		const Vector3 ceiling(0, 1.8, 0);
		CHECK(get_painted_light(painted, ceiling).x == doctest::Approx(1.0).epsilon(0.02));

		splats->set_bake_bounces(1);
		GaussianSplatLightBaker bounce_baker;
		painted = bounce_baker.paint(splats, room, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(get_painted_light(painted, ceiling).x > 1.1);
		CHECK(get_painted_light(painted, ceiling).y == doctest::Approx(1.0).epsilon(0.02));
	}

	SUBCASE("With a mesh") {
		// Tilted, so that the transform of the node matters.
		splats->set_transform(Transform3D(Basis(Vector3(0, 0, 1), 0.5).scaled(Vector3(1.0, 2.0, 1.0)), Vector3(5, 0, 0)));
		splats->set_surface_shading(1.0);
		const Transform3D transform = splats->get_global_transform();
		const Vector3 normal = transform.basis.xform(Vector3(1, 0, 0)).cross(Vector3(0, 0, -1)).normalized();
		Array arrays;
		arrays.resize(Mesh::ARRAY_MAX);
		arrays[Mesh::ARRAY_VERTEX] = create_quad(Vector3(), normal, Vector3(0, 0, 5));
		Ref<ArrayMesh> mesh;
		mesh.instantiate();
		mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
		MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
		mesh_instance->set_mesh(mesh);
		add_child(mesh_instance, Vector3(5, 0, 0));

		light->set_position(Vector3(5, 0, 0) + normal * 2.0);
		Ref<GaussianSplatData> painted = baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		Vector3 painted_normal;
		CHECK(get_painted_light(painted, Vector3(), &painted_normal).x == doctest::Approx(1.0 + 3.0 / 2.0).epsilon(0.03));
		CHECK(transform.basis.xform(painted_normal).normalized().dot(normal) > 0.9999);
		// Points of the surface that are further away are also facing it less.
		const float distance = transform.basis.xform(Vector3(1, 0, 0)).length();
		const float light_distance = Math::sqrt(distance * distance + 4.0f);
		CHECK(get_painted_light(painted, Vector3(1, 0, 0)).x == doctest::Approx(1.0 + 3.0 / light_distance * 2.0 / light_distance).epsilon(0.03));

		light->set_position(Vector3(5, 0, 0) - normal * 2.0);
		GaussianSplatLightBaker back_baker;
		painted = back_baker.paint(splats, source, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(get_painted_light(painted, Vector3()).x == doctest::Approx(1.0).epsilon(0.02));
	}

	SUBCASE("Shadows") {
		light->set_shadow(true);
		splats->set_bake_splat_shadows(true);
		const Ref<GaussianSplatData> squares = create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1, 0, 0.2) });
		Ref<GaussianSplatData> painted = baker.paint(splats, squares, root, nullptr, nullptr, error);
		REQUIRE(painted.is_valid());
		CHECK(get_painted_light(painted, Vector3()).x < 1.05);
		CHECK(get_painted_light(painted, Vector3(1, 0, 0)).x > 2.0);

		if (StaticRaycaster::create().is_valid()) {
			splats->set_bake_splat_shadows(false);
			Ref<BoxMesh> mesh;
			mesh.instantiate();
			mesh->set_size(Vector3(0.2, 0.2, 0.2));
			MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
			mesh_instance->set_mesh(mesh);
			add_child(mesh_instance, Vector3(5, 1, 0)); // Between the light and the center.
			GaussianSplatLightBaker mesh_baker;
			painted = mesh_baker.paint(splats, source, root, nullptr, nullptr, error);
			REQUIRE(painted.is_valid());
			CHECK(get_painted_light(painted, Vector3()).x == doctest::Approx(1.0).epsilon(0.02));
			CHECK(get_painted_light(painted, Vector3(1, 0, 0)).x > 2.0);
		}
	}

	memdelete(root);
}

} // namespace TestGaussianSplatLightBaker

#endif // TOOLS_ENABLED
