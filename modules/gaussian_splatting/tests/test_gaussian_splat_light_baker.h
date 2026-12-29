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
static Ref<GaussianSplatData> create_squares(const Vector<Plane> &p_squares, float p_view_variation = 0.0f) {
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
				splat.sh_scale = Math::make_half_float(p_view_variation);
				splats.push_back(splat);
			}
		}
	}

	Vector<uint8_t> packed;
	packed.resize(splats.size() * sizeof(PackedSplat));
	memcpy(packed.ptrw(), splats.ptr(), packed.size());
	Ref<GaussianSplatData> data;
	data.instantiate();
	Vector<uint8_t> sh;
	if (p_view_variation > 0.0f) {
		sh.resize(splats.size() * RendererGaussianSplatStorage::get_sh_stride(1));
		sh.fill(0xEE); // All coefficients are as high as possible.
	}
	data->set_packed_data(splats.size(), p_view_variation > 0.0f ? 1 : 0, packed, sh, AABB(Vector3(-10, -10, -10), Vector3(20, 20, 20)));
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
	surfaces.optimize();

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

TEST_CASE("[SceneTree][GaussianSplatting] Tint splats") {
	for (const Vector3 &light : { Vector3(1, 1, 1), Vector3(0.3, 0.1, 0.6), Vector3(0.9, 2.5, 0.05) }) {
		const Vector3 tint = GaussianSplatPainter::get_tint(light);
		for (const Color &color : { Color(0.5, 0.4, 0.6), Color(0.1, 0.8, 0.3), Color(0.25, 0.15, 0.95) }) {
			const Color exact = color.srgb_to_linear() * Color(light.x, light.y, light.z);
			for (int i = 0; i < 3; i++) {
				// Colors are sRGB-encoded. This is what the renderer does.
				const float tinted = (color[i] + 0.055f) * tint[i] - 0.055f;
				CHECK(tinted == doctest::Approx(exact.linear_to_srgb()[i]).epsilon(0.015));
			}
		}
	}
}

// The light on the closest splat that is drawn, including the captured one.
static Vector3 get_light(const Ref<GaussianSplatBakedLight> &p_light, const Ref<GaussianSplatData> &p_source, const Vector3 &p_position, Vector3 *r_normal = nullptr) {
	const GaussianSplatBakedLight::PackedData light = p_light->get_packed_data();
	const GaussianSplatData::PackedData source = p_source->get_packed_data();
	const PackedPaint *paint = reinterpret_cast<const PackedPaint *>(light.paint.ptr());
	const int source_count = p_source->get_packed_splat_count();
	const int count = light.paint.size() / sizeof(PackedPaint);
	int closest = -1;
	float closest_distance = Math::INF;
	for (int i = 0; i < count; i++) {
		if (paint[i].tint & RendererGaussianSplatStorage::PAINT_REPLACED_BIT) {
			continue;
		}
		const PackedSplat &splat = i < source_count ? reinterpret_cast<const PackedSplat *>(source.splats.ptr())[i] : reinterpret_cast<const PackedSplat *>(light.splats.ptr())[i - source_count];
		const float distance = p_position.distance_squared_to(Vector3(splat.position[0], splat.position[1], splat.position[2]));
		if (distance < closest_distance) {
			closest_distance = distance;
			closest = i;
		}
	}
	REQUIRE(closest >= 0);
	if (r_normal) {
		*r_normal = RendererGaussianSplatStorage::unpack_normal(paint[closest].normal);
	}
	const Vector3 tint = RendererGaussianSplatStorage::unpack_tint(paint[closest].tint);
	return Vector3(Math::pow(tint.x, real_t(2.4)), Math::pow(tint.y, real_t(2.4)), Math::pow(tint.z, real_t(2.4)));
}

// The light of a probe on white paint that faces a direction, in the space of the splats.
static Vector3 get_probe_light(const Vector<uint8_t> &p_probes, const Vector3i &p_size, const Vector3i &p_probe, const Vector3 &p_normal) {
	const RendererGaussianSplatStorage::LightProbe &probe = reinterpret_cast<const RendererGaussianSplatStorage::LightProbe *>(p_probes.ptr())[(p_probe.z * p_size.y + p_probe.y) * p_size.x + p_probe.x];
	const Vector3 &n = p_normal;
	const real_t factors[RendererGaussianSplatStorage::PROBE_TERMS] = { 1, n.y, n.z, n.x, n.x * n.y, n.y * n.z, 3 * n.z * n.z - 1, n.x * n.z, n.x * n.x - n.y * n.y };
	Vector3 light;
	for (int i = 0; i < RendererGaussianSplatStorage::PROBE_TERMS; i++) {
		light += Vector3(Math::half_to_float(probe.light[i][0]), Math::half_to_float(probe.light[i][1]), Math::half_to_float(probe.light[i][2])) * factors[i];
	}
	return light;
}

TEST_CASE("[SceneTree][GaussianSplatting] Bake light") {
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
		splats->set_bake_probe_spacing(0.0);
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("With lights on other layers") {
		light->set_cull_mask(2);
		splats->set_captured_light_energy(0.0); // There is no light at all then, also not for models.
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Out of range") {
		light->set_param(Light3D::PARAM_RANGE, 1.0);
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Without splats") {
		splats->set_splats(Ref<GaussianSplatData>());
		CHECK(baker.bake(splats, root, nullptr, nullptr, error).is_null());
		CHECK_FALSE(error.is_empty());
	}

	SUBCASE("Canceled") {
		const auto cancel = [](float p_progress, const String &p_description, void *p_userdata) { return true; };
		CHECK(baker.bake(splats, root, cancel, nullptr, error).is_null());
		CHECK(error.is_empty());
	}

	SUBCASE("Light decreases with the distance") {
		const Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(baked->is_made_for(source));
		CHECK(get_light(baked, source, Vector3()).x == doctest::Approx(1.0 + 3.0 / 2.0).epsilon(0.03));
		CHECK(get_light(baked, source, Vector3()).y == doctest::Approx(1.0).epsilon(0.02));
		CHECK(get_light(baked, source, Vector3(1, 0, 0)).x == doctest::Approx(1.0 + 3.0 / Vector3(1, 2, 0).length()).epsilon(0.03));
	}

	SUBCASE("Transformed splats") {
		splats->set_rotation(Vector3(0, 1, 0));
		splats->set_scale(Vector3(0.5, 0.5, 0.5));
		const Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, source, Vector3(1, 0, 0)).x == doctest::Approx(1.0 + 3.0 / Vector3(0.5, 2, 0).length()).epsilon(0.03));
	}

	SUBCASE("Settings of the node") {
		splats->set_captured_light_energy(0.25);
		splats->set_scene_light_energy(0.5);
		const Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, source, Vector3()).x == doctest::Approx(0.25 + 0.5 * 3.0 / 2.0).epsilon(0.03));
		CHECK(get_light(baked, source, Vector3()).y == doctest::Approx(0.25).epsilon(0.02));

		// They are part of the colors now, so there is a warning after changing them.
		splats->set_baked_light(baked);
		const int warning_count = splats->get_configuration_warnings().size();
		splats->set_captured_light_energy(0.5);
		CHECK(splats->get_configuration_warnings().size() == warning_count + 1);
		splats->set_captured_light_energy(0.25);
		CHECK(splats->get_configuration_warnings().size() == warning_count);

		// The light only fits the splats that it was baked for.
		const Ref<GaussianSplatData> other = create_squares({ Plane(0, 0.1, 0, 1.5) });
		CHECK(other->get_splat_count() == source->get_splat_count());
		CHECK_FALSE(baked->is_made_for(other));
		splats->set_splats(other);
		CHECK(splats->get_configuration_warnings().size() == warning_count + 1);

		// The same is true for the second one. The node has to know when either of them changes, also if they are the same.
		splats->set_second_baked_light(baked);
		splats->set_baked_light(Ref<GaussianSplatBakedLight>());
		CHECK(splats->get_configuration_warnings().size() == warning_count + 1);
		CHECK(baked->has_connections(CoreStringName(changed)));
		splats->set_second_baked_light(Ref<GaussianSplatBakedLight>());
		CHECK(splats->get_configuration_warnings().size() == warning_count);
		CHECK_FALSE(baked->has_connections(CoreStringName(changed)));

		// All of it has to survive saving.
		const Ref<GaussianSplatBakedLight> copy = baked->duplicate();
		CHECK(copy->is_made_for(source));
		CHECK(copy->get_packed_data().paint == baked->get_packed_data().paint);
		CHECK(copy->get_bake_settings() == baked->get_bake_settings());
	}

	SUBCASE("Splats are only split where the light changes") {
		light->set_position(Vector3(5, 50, 0));
		Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(baker.get_light_count() == 1);
		CHECK(baker.get_split_count() == 0);

		const GaussianSplatData::PackedData source_data = source->get_packed_data();
		light->set_position(Vector3(5, 0.2, 0));
		light->set_param(Light3D::PARAM_RANGE, 0.5);
		GaussianSplatLightBaker other_baker;
		baked = other_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(other_baker.get_split_count() > 0);
		CHECK(other_baker.get_split_count() <= source->get_splat_count() / 8);

		// The pieces are in the chunk of the splat that they replace, and there are at least three for each.
		const GaussianSplatBakedLight::PackedData data = baked->get_packed_data();
		const PackedPaint *paint = reinterpret_cast<const PackedPaint *>(data.paint.ptr());
		const PackedSplat *pieces = reinterpret_cast<const PackedSplat *>(data.splats.ptr());
		const PackedSplat *source_splats = reinterpret_cast<const PackedSplat *>(source_data.splats.ptr());
		const uint32_t piece_count = data.splats.size() / sizeof(PackedSplat);
		uint32_t replaced_count = 0;
		for (int i = 0; i < source->get_splat_count(); i++) {
			replaced_count += (paint[i].tint & RendererGaussianSplatStorage::PAINT_REPLACED_BIT) != 0;
		}
		CHECK(replaced_count > 0);
		CHECK(piece_count == replaced_count + other_baker.get_split_count());
		const RendererGaussianSplatStorage::BakedLightChunk *chunks = reinterpret_cast<const RendererGaussianSplatStorage::BakedLightChunk *>(data.chunks.ptr());
		uint32_t next_piece = 0;
		bool all_found = true;
		for (uint32_t i = 0; i < data.chunks.size() / sizeof(RendererGaussianSplatStorage::BakedLightChunk); i++) {
			CHECK(chunks[i].first_splat == next_piece);
			for (uint32_t j = 0; j < chunks[i].splat_count; j++, next_piece++) {
				bool found = false;
				const uint32_t first = chunks[i].chunk * RendererGaussianSplatStorage::CHUNK_SPLATS; // There are no levels of detail.
				for (uint32_t k = first; k < MIN(first + RendererGaussianSplatStorage::CHUNK_SPLATS, uint32_t(source->get_splat_count())); k++) {
					const float distance = Vector2(pieces[next_piece].position[0] - source_splats[k].position[0], pieces[next_piece].position[2] - source_splats[k].position[2]).length();
					found = found || ((paint[k].tint & RendererGaussianSplatStorage::PAINT_REPLACED_BIT) && distance < 0.15f);
				}
				all_found = all_found && found;
			}
		}
		CHECK(next_piece == piece_count);
		CHECK(all_found);

		// The size of the cells is only for reflected light.
		splats->set_bake_cell_size(0.2);
		GaussianSplatLightBaker large_cell_baker;
		const Ref<GaussianSplatBakedLight> large_cell_baked = large_cell_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(large_cell_baked.is_valid());
		CHECK(large_cell_baked->get_packed_data().paint == data.paint);
		CHECK(large_cell_baked->get_packed_data().splats == data.splats);

		const Ref<GaussianSplatBakedLight> copy = baked->duplicate();
		CHECK(copy->get_packed_data().splats == data.splats);
		CHECK(copy->get_packed_data().chunks == data.chunks);
	}

	SUBCASE("Reflected light") {
		// Only the floor is lit, and lights the ceiling.
		const Ref<GaussianSplatData> room = create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1.8, 0, 1.5) });
		splats->set_splats(room);
		light->set_position(Vector3(5, 0.3, 0));
		light->set_param(Light3D::PARAM_RANGE, 0.8);
		light->set_param(Light3D::PARAM_ENERGY, 30.0);
		Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		const Vector3 ceiling(0, 1.8, 0);
		CHECK(get_light(baked, room, ceiling).x == doctest::Approx(1.0).epsilon(0.02));

		splats->set_bake_bounces(1);
		GaussianSplatLightBaker bounce_baker;
		baked = bounce_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, room, ceiling).x > 1.1);
		CHECK(get_light(baked, room, ceiling).y == doctest::Approx(1.0).epsilon(0.02));

		// Without the captured light, only what was reflected is left.
		splats->set_captured_light_energy(0.0);
		float previous = 0.0f;
		for (int bounces = 1; bounces < 4; bounces++) {
			splats->set_bake_bounces(bounces);
			GaussianSplatLightBaker other_baker;
			baked = other_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked.is_valid());
			const float result = get_light(baked, room, ceiling).x;
			CHECK(result > previous);
			previous = result;

			// Only a small part of the floor is lit, but the light on the ceiling is still smooth.
			float largest_difference = 0.0f;
			for (int i = -5; i <= 5; i++) {
				const float light_before = get_light(baked, room, Vector3((i - 1) * 0.1, 1.8, 0)).x;
				const float light_here = get_light(baked, room, Vector3(i * 0.1, 1.8, 0)).x;
				const float light_after = get_light(baked, room, Vector3((i + 1) * 0.1, 1.8, 0)).x;
				largest_difference = MAX(largest_difference, Math::abs(light_here * 2.0f / (light_before + light_after) - 1.0f));
			}
			CHECK(largest_difference < 0.1);
		}

		// The indirect energy only affects what is reflected.
		splats->set_bake_bounces(3);
		light->set_param(Light3D::PARAM_INDIRECT_ENERGY, 2.0);
		GaussianSplatLightBaker bright_baker;
		baked = bright_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, room, ceiling).x == doctest::Approx(previous * 2.0).epsilon(0.03));
		light->set_param(Light3D::PARAM_INDIRECT_ENERGY, 0.0);
		GaussianSplatLightBaker dark_baker;
		baked = dark_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		splats->set_bake_bounces(0);
		GaussianSplatLightBaker direct_baker;
		const Ref<GaussianSplatBakedLight> direct = direct_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(direct.is_valid());
		CHECK(baked->get_packed_data().paint == direct->get_packed_data().paint);
	}

	SUBCASE("The mesh says where light is reflected to") {
		splats->set_captured_light_energy(0.0);
		splats->set_bake_bounces(1);
		Ref<ArrayMesh> mesh;
		mesh.instantiate();
		MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
		mesh_instance->set_mesh(mesh);
		add_child(mesh_instance, Vector3(5, 0, 0));

		// The second mesh has steep slopes that are too small for the grid. They get half of the light from above.
		float results[2] = {};
		for (int i = 0; i < 2; i++) {
			Vector<Vector3> vertices;
			if (i == 0) {
				vertices = create_quad(Vector3(), Vector3(0, 1, 0), Vector3(1.6, 0, 0));
			} else {
				for (int j = -80; j < 80; j++) {
					const float side = j % 2 == 0 ? 1.0f : -1.0f;
					const Vector3 normal(side * Math::sqrt(0.75f), 0.5f, 0.0f);
					for (int k = -40; k < 40; k++) {
						const Vector3 half_width = Vector3(0.5f, -side * Math::sqrt(0.75f), 0.0f) * 0.02f;
						vertices.append_array(create_quad(Vector3(j * 0.02f, 0.0f, k * 0.04f), normal, half_width));
					}
				}
			}
			Array arrays;
			arrays.resize(Mesh::ARRAY_MAX);
			arrays[Mesh::ARRAY_VERTEX] = vertices;
			mesh->clear_surfaces();
			mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);

			GaussianSplatLightBaker mesh_baker;
			const Ref<GaussianSplatBakedLight> baked = mesh_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked.is_valid());
			const GaussianSplatBakedLight::PackedData data = baked->get_packed_data();
			REQUIRE(data.probe_size == Vector3i(7, 2, 7));
			results[i] = get_probe_light(data.lit_probes, data.probe_size, Vector3i(3, 1, 3), Vector3(0, -1, 0)).x;
			CHECK(results[i] > 0.0f);
		}
		CHECK(results[1] / results[0] > 0.4f);
		CHECK(results[1] / results[0] < 0.7f);
	}

	SUBCASE("Probes") {
		using LightProbe = RendererGaussianSplatStorage::LightProbe;
		const Vector3 up(0, 1, 0);
		const Vector3 right(1, 0, 0);
		const Vector3i center(2, 1, 2);
		const Ref<GaussianSplatData> room = create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1.8, 0, 1.5) });
		splats->set_splats(room);
		splats->set_bake_probe_spacing(0.45);
		splats->set_scale(Vector3(0.5, 0.5, 0.5));
		splats->set_rotation(Vector3(0, 0, 1.0)); // The light turns together with the splats.
		light->set_bake_mode(Light3D::BAKE_DYNAMIC);
		Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(baker.get_light_count() == 0);
		const GaussianSplatBakedLight::PackedData captured = baked->get_packed_data();
		REQUIRE(captured.probe_size == Vector3i(5, 3, 5));
		CHECK(captured.probe_bounds.is_equal_approx(AABB(Vector3(-1.5, 0, -1.5), Vector3(3, 1.8, 3))));
		REQUIRE(captured.captured_probes.size() == int64_t(5 * 3 * 5 * sizeof(LightProbe)));

		// How much of the light comes from a square at that distance, and the captured color.
		const float form_factor = 0.774f;
		const Color color = Color(0.5f + 0.28209479f, 0.5f, 0.5f).srgb_to_linear();
		for (const Vector3 &normal : { up, -up }) {
			const Vector3 probe_light = get_probe_light(captured.captured_probes, captured.probe_size, center, normal);
			CHECK(probe_light.x == doctest::Approx(color.r * form_factor).epsilon(0.06));
			CHECK(probe_light.y == doctest::Approx(color.g * form_factor).epsilon(0.06));
		}
		CHECK(get_probe_light(captured.captured_probes, captured.probe_size, center, right).x < color.r * 0.5f);
		const LightProbe *probes = reinterpret_cast<const LightProbe *>(captured.captured_probes.ptr());
		CHECK(Math::half_to_float(probes[2 * 15 + 5 + 2].coverage) == doctest::Approx(0.526).epsilon(0.03));
		// Those in the floor and in the ceiling take the light from the others.
		CHECK(get_probe_light(captured.captured_probes, captured.probe_size, Vector3i(2, 0, 2), up).x > color.r * 0.4f);

		// Without static lights, there is nothing else.
		CHECK(captured.paint.is_empty());
		CHECK(captured.lit_probes.is_empty());
		CHECK(baked->is_made_for(room));
		CHECK(baked->get_video_memory_size() == uint64_t(captured.captured_probes.size()));
		const int warning_count = splats->get_configuration_warnings().size();
		splats->set_baked_light(baked);
		splats->set_captured_light_energy(0.25); // Still possible to change.
		CHECK(splats->get_configuration_warnings().size() == warning_count);
		const Ref<GaussianSplatBakedLight> copy = baked->duplicate();
		CHECK(copy->is_made_for(room));
		CHECK(copy->get_packed_data().paint.is_empty());
		CHECK(copy->get_packed_data().captured_probes == captured.captured_probes);
		CHECK(copy->get_packed_data().probe_bounds == captured.probe_bounds);

		// With them, there is also the light of the splats as they look after baking.
		light->set_bake_mode(Light3D::BAKE_STATIC);
		splats->set_scene_light_energy(0.5);
		splats->set_bake_bounces(3);
		GaussianSplatLightBaker lit_baker;
		baked = lit_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		const GaussianSplatBakedLight::PackedData lit = baked->get_packed_data();
		CHECK(lit.captured_probes == captured.captured_probes);
		const Vector3 captured_light = get_probe_light(captured.captured_probes, captured.probe_size, center, up);
		const Vector3 lit_light = get_probe_light(lit.lit_probes, lit.probe_size, center, up);
		CHECK(lit_light.y == doctest::Approx(captured_light.y * 0.25).epsilon(0.01));
		CHECK(lit_light.x > captured_light.x * 0.3);
		CHECK(baked->duplicate()->call("is_made_for", room));

		// Files from before there were probes don't have them.
		Dictionary old_data = baked->get("_data");
		for (const char *key : { "probe_size", "probe_bounds", "captured_probes", "lit_probes" }) {
			CHECK(old_data.erase(key));
		}
		Ref<GaussianSplatBakedLight> old;
		old.instantiate();
		old->set("_data", old_data);
		CHECK(old->is_made_for(room));
		CHECK(old->get_packed_data().paint == lit.paint);
		CHECK(old->get_packed_data().captured_probes.is_empty());

		// They are optional.
		splats->set_bake_probe_spacing(0.0);
		GaussianSplatLightBaker paint_baker;
		baked = paint_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(baked->get_packed_data().paint == lit.paint);
		CHECK(baked->get_packed_data().captured_probes.is_empty());
	}

	SUBCASE("Probes behind a mesh") {
		const Ref<GaussianSplatData> room = create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1.8, 0, 1.5) });
		splats->set_splats(room);
		splats->set_bake_probe_spacing(0.45);
		light->set_bake_mode(Light3D::BAKE_DYNAMIC);
		Ref<ArrayMesh> mesh;
		mesh.instantiate();
		Array arrays;
		arrays.resize(Mesh::ARRAY_MAX);
		arrays[Mesh::ARRAY_VERTEX] = create_quad(Vector3(), Vector3(0, -1, 0), Vector3(3, 0, 0));
		mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
		MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
		mesh_instance->set_mesh(mesh);
		add_child(mesh_instance, Vector3(5, 1.1, 0));
		const Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());

		// Those above it only see its back, so they get their light from below it.
		const GaussianSplatBakedLight::PackedData data = baked->get_packed_data();
		REQUIRE(data.probe_size == Vector3i(8, 5, 8));
		const Vector3 up(0, 1, 0);
		Vector3 average;
		for (int i = 0; i < 9; i++) {
			average += get_probe_light(data.captured_probes, data.probe_size, Vector3i(2 + i % 3, 2, 2 + i / 3), up) / 9.0;
		}
		CHECK(get_probe_light(data.captured_probes, data.probe_size, Vector3i(3, 3, 3), up).x == doctest::Approx(average.x).epsilon(0.01));
		CHECK(get_probe_light(data.captured_probes, data.probe_size, Vector3i(3, 3, 3), -up).x > 0.3);
	}

	SUBCASE("With a mesh") {
		// Tilted, so that the transform of the node matters.
		splats->set_transform(Transform3D(Basis(Vector3(0, 0, 1), 0.5).scaled(Vector3(1.0, 2.0, 1.0)), Vector3(5, 0, 0)));
		splats->set_surface_shading(1.0);
		const Transform3D transform = splats->get_global_transform();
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
		set_quad(Vector3(0, 0, 0.5)); // Doesn't reach all of the splats.
		MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
		mesh_instance->set_mesh(mesh);
		add_child(mesh_instance, Vector3(5, 0, 0));

		light->set_position(Vector3(5, 0, 0) + normal * 2.0);
		GaussianSplatLightBaker small_baker;
		Ref<GaussianSplatBakedLight> baked = small_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		// The mesh is too small, so the direction of the light doesn't matter.
		Vector3 baked_normal;
		CHECK(get_light(baked, source, Vector3(1, 0, 0), &baked_normal).x > 1.0 + 3.0 / 2.5);
		CHECK(baked_normal == Vector3());

		set_quad(Vector3(0, 0, 5));
		baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, source, Vector3(), &baked_normal).x == doctest::Approx(1.0 + 3.0 / 2.0).epsilon(0.03));
		CHECK(transform.basis.xform(baked_normal).normalized().dot(normal) > 0.9999);
		// Points of the surface that are further away are also facing it less.
		const float distance = transform.basis.xform(Vector3(1, 0, 0)).length();
		const float light_distance = Math::sqrt(distance * distance + 4.0f);
		CHECK(get_light(baked, source, Vector3(1, 0, 0)).x == doctest::Approx(1.0 + 3.0 / light_distance * 2.0 / light_distance).epsilon(0.03));

		light->set_position(Vector3(5, 0, 0) - normal * 2.0);
		GaussianSplatLightBaker back_baker;
		baked = back_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, source, Vector3()).x == doctest::Approx(1.0).epsilon(0.02));
	}

	SUBCASE("Highlights") {
		const Ref<GaussianSplatData> glossy = create_squares({ Plane(0, 0, 0, 1.5) }, 0.125f);
		splats->set_splats(glossy);
		splats->set_rotation(Vector3(0, 1, 0));
		splats->set_scale(Vector3(0.5, 0.5, 0.5));
		Ref<PlaneMesh> mesh;
		mesh.instantiate();
		mesh->set_size(Vector2(10, 10));
		MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
		mesh_instance->set_mesh(mesh);
		add_child(mesh_instance, Vector3(5, 0, 0));
		OmniLight3D *weak_light = Object::cast_to<OmniLight3D>(light->duplicate());
		weak_light->set_param(Light3D::PARAM_ENERGY, 0.5);
		add_child(weak_light, Vector3(5, 2, 0));
		OmniLight3D *weakest_light = Object::cast_to<OmniLight3D>(light->duplicate());
		weakest_light->set_param(Light3D::PARAM_ENERGY, 0.1);
		add_child(weakest_light, Vector3(5, 2, 0));

		Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(baked->get_packed_data().highlights.is_empty());

		splats->set_bake_highlights(true);
		GaussianSplatLightBaker highlight_baker;
		baked = highlight_baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		const Vector<uint8_t> highlights = baked->get_packed_data().highlights;
		const uint32_t count = baked->get_packed_data().paint.size() / sizeof(PackedPaint);
		using HighlightLight = RendererGaussianSplatStorage::HighlightLight;
		REQUIRE(highlights.size() == 3 * sizeof(HighlightLight) + count * sizeof(uint32_t));

		// Lights are in the space of the splats, where distances are twice as long.
		const HighlightLight &strong = *reinterpret_cast<const HighlightLight *>(highlights.ptr());
		CHECK(Vector3(strong.position[0], strong.position[1], strong.position[2]).is_equal_approx(Vector3(0, 4, 0)));
		CHECK(strong.color[0] * Math::pow(4.0f, -strong.attenuation) == doctest::Approx(3.0 / 2.0));
		CHECK(strong.inv_range == doctest::Approx(1.0 / 2000.0));

		// The two strongest ones, which are visible from everywhere.
		const uint32_t *values = reinterpret_cast<const uint32_t *>(highlights.ptr() + 3 * sizeof(HighlightLight));
		bool all_right = true;
		for (uint32_t i = 0; i < count; i++) {
			// 9 coefficients, with 3 for each color.
			const float gloss = Math::sqrt(3.0f / (4.0f * float(Math::PI)));
			all_right = all_right && (values[i] & 0x3FFFFFF) == (1 | (2 << 8) | (31 << 16) | (31 << 21)) && Math::abs(int(values[i] >> 26) - int(Math::round(gloss * 63.0f))) <= 1;
		}
		CHECK(all_right);

		const Ref<GaussianSplatBakedLight> copy = baked->duplicate();
		CHECK(copy->get_packed_data().highlights == highlights);
		CHECK(copy->get_video_memory_size() == baked->get_video_memory_size());

		if (StaticRaycaster::create().is_valid()) {
			light->set_shadow(true);
			Ref<BoxMesh> box;
			box.instantiate();
			box->set_size(Vector3(1.0, 0.1, 1.0));
			mesh_instance = memnew(MeshInstance3D);
			mesh_instance->set_mesh(box);
			add_child(mesh_instance, Vector3(5, 1, 0));
			GaussianSplatLightBaker shadow_baker;
			baked = shadow_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked.is_valid());
			const Vector<uint8_t> shadowed = baked->get_packed_data().highlights;
			values = reinterpret_cast<const uint32_t *>(shadowed.ptr() + 3 * sizeof(HighlightLight));
			// The others don't have shadows.
			CHECK((values[glossy->get_splat_count() / 2] & 0xFFFF) == (2 | (3 << 8)));
		}
	}

	SUBCASE("Shadows") {
		light->set_shadow(true);
		splats->set_bake_splat_shadows(true);
		const Ref<GaussianSplatData> squares = create_squares({ Plane(0, 0, 0, 1.5), Plane(0, 1, 0, 0.2) });
		splats->set_splats(squares);
		Ref<GaussianSplatBakedLight> baked = baker.bake(splats, root, nullptr, nullptr, error);
		REQUIRE(baked.is_valid());
		CHECK(get_light(baked, squares, Vector3()).x < 1.05);
		CHECK(get_light(baked, squares, Vector3(1, 0, 0)).x > 2.0);

		if (StaticRaycaster::create().is_valid()) {
			splats->set_splats(source);
			splats->set_bake_splat_shadows(false);
			Ref<BoxMesh> mesh;
			mesh.instantiate();
			mesh->set_size(Vector3(0.2, 0.2, 0.2));
			MeshInstance3D *mesh_instance = memnew(MeshInstance3D);
			mesh_instance->set_mesh(mesh);
			add_child(mesh_instance, Vector3(5, 1, 0)); // Between the light and the center.
			GaussianSplatLightBaker mesh_baker;
			baked = mesh_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked.is_valid());
			CHECK(get_light(baked, source, Vector3()).x == doctest::Approx(1.0).epsilon(0.02));
			CHECK(get_light(baked, source, Vector3(1, 0, 0)).x > 2.0);

			// Moving objects don't leave shadows behind.
			mesh_instance->set_gi_mode(GeometryInstance3D::GI_MODE_DYNAMIC);
			GaussianSplatLightBaker dynamic_baker;
			baked = dynamic_baker.bake(splats, root, nullptr, nullptr, error);
			REQUIRE(baked.is_valid());
			CHECK(get_light(baked, source, Vector3()).x > 2.0);
		}
	}

	memdelete(root);
}

} // namespace TestGaussianSplatLightBaker

#endif // TOOLS_ENABLED
