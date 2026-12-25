/**************************************************************************/
/*  test_gaussian_splat_ply.h                                             */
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

#include "../gaussian_splat_ply.h"

#include "core/io/file_access.h"
#include "core/math/basis.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"
#include "tests/test_macros.h"
#include "tests/test_utils.h"

namespace TestGaussianSplatPLY {

using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

// Writes a file whose `f_rest_*` coefficients equal their own index.
static Ref<FileAccess> create_ply(const String &p_name, const Vector<Vector3> &p_positions, int p_rest_count) {
	const String path = TestUtils::get_temp_path(p_name);
	Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
	REQUIRE(file.is_valid());

	String header = "ply\nformat binary_little_endian 1.0\ncomment test\nelement vertex " + itos(p_positions.size()) + "\n";
	for (const char *name : { "x", "y", "z", "f_dc_0", "f_dc_1", "f_dc_2" }) {
		header += String("property float ") + name + "\n";
	}
	for (int i = 0; i < p_rest_count; i++) {
		header += "property float f_rest_" + itos(i) + "\n";
	}
	for (const char *name : { "opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3" }) {
		header += String("property float ") + name + "\n";
	}
	file->store_string(header + "end_header\n");

	for (const Vector3 &position : p_positions) {
		file->store_float(position.x);
		file->store_float(position.y);
		file->store_float(position.z);
		for (float value : { 0.25f, 0.5f, 0.75f }) {
			file->store_float(value);
		}
		for (int i = 0; i < p_rest_count; i++) {
			file->store_float(i);
		}
		// Opacity of 0.5, scale of (1, 2, 4), and a quarter turn around the Z axis that isn't normalized.
		for (float value : { 0.0f, 0.0f, float(Math::log(2.0)), float(Math::log(4.0)), 2.0f, 0.0f, 0.0f, 2.0f }) {
			file->store_float(value);
		}
	}
	file->close();

	return FileAccess::open(path, FileAccess::READ);
}

static PackedSplat get_splat(const Ref<GaussianSplatData> &p_data, int p_index) {
	PackedSplat splat;
	memcpy(&splat, p_data->get_packed_data().splats.ptr() + p_index * sizeof(PackedSplat), sizeof(PackedSplat));
	return splat;
}

static Quaternion get_rotation(const PackedSplat &p_splat) {
	const uint32_t largest = p_splat.rotation >> 30;
	Quaternion rotation;
	real_t remaining = 1.0;
	int shift = 0;
	for (uint32_t i = 0; i < 4; i++) {
		if (i != largest) {
			rotation[i] = (((p_splat.rotation >> shift) & 1023) / 1023.0 * 2.0 - 1.0) * Math::SQRT12;
			remaining -= rotation[i] * rotation[i];
			shift += 10;
		}
	}
	rotation[largest] = Math::sqrt(remaining);
	return rotation;
}

static Vector3 get_scale(const PackedSplat &p_splat) {
	Vector3 scale;
	for (int i = 0; i < 3; i++) {
		scale[i] = Math::pow(2.0, p_splat.scale[i] / 65535.0 * 64.0 - 32.0);
	}
	return scale;
}

// The constant term isn't included, so coefficients start at 1.
static float get_sh(const Ref<GaussianSplatData> &p_data, int p_coefficient, int p_channel) {
	const int index = (p_coefficient - 1) * 3 + p_channel;
	uint32_t word;
	memcpy(&word, p_data->get_packed_data().sh.ptr() + index / 8 * sizeof(uint32_t), sizeof(uint32_t));
	return (int((word >> (index % 8 * 4)) & 15) - 7) / 7.0f * Math::half_to_float(get_splat(p_data, 0).sh_scale);
}

TEST_CASE("[SceneTree][GaussianSplatting] Load PLY without changing the orientation") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	GaussianSplatPLY::Options options;
	options.flip_y_z = false;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats.ply", { Vector3(1, 2, 3), Vector3(-10, 0, 0) }, 45), options, data) == OK);

	CHECK(data->get_splat_count() == 2);
	CHECK(data->get_sh_degree() == 3);

	// They are sorted by their position.
	CHECK(get_splat(data, 0).position[0] == -10);
	const PackedSplat splat = get_splat(data, 1);
	CHECK(Vector3(splat.position[0], splat.position[1], splat.position[2]).is_equal_approx(Vector3(1, 2, 3)));
	CHECK(splat.opacity / 65535.0 == doctest::Approx(0.5).epsilon(0.0001));
	CHECK(get_scale(splat).distance_to(Vector3(1, 2, 4)) < 0.005);
	const Quaternion rotation = get_rotation(splat);
	CHECK(rotation.angle_to(Quaternion(Vector3(0, 0, 1), Math::PI / 2)) < 0.005);

	// Channels are interleaved, while the file has all of red first.
	CHECK(Math::half_to_float(splat.color[1]) == doctest::Approx(0.5));
	CHECK(Math::half_to_float(splat.sh_scale) == doctest::Approx(44));
	// Rounding is off by at most half a step.
	const float tolerance = 44.0 / 14.0 + 0.01;
	CHECK(Math::abs(get_sh(data, 1, 0) - 0) < tolerance);
	CHECK(Math::abs(get_sh(data, 1, 1) - 15) < tolerance);
	CHECK(Math::abs(get_sh(data, 1, 2) - 30) < tolerance);
	CHECK(Math::abs(get_sh(data, 8, 0) - 7) < tolerance);
	CHECK(get_sh(data, 15, 2) == doctest::Approx(44));

	// Splats reach 3 times their scale. The quarter turn swaps the first two axes.
	const AABB aabb = data->get_aabb();
	CHECK(aabb.position.distance_to(Vector3(-16, -3, -12)) < 0.05);
	CHECK(aabb.size.distance_to(Vector3(23, 8, 27)) < 0.05);
}

TEST_CASE("[SceneTree][GaussianSplatting] Flip PLY orientation") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_flipped.ply", { Vector3(1, 2, 3) }, 45), GaussianSplatPLY::Options(), data) == OK);

	const PackedSplat splat = get_splat(data, 0);
	CHECK(Vector3(splat.position[0], splat.position[1], splat.position[2]).is_equal_approx(Vector3(1, -2, -3)));

	const Quaternion rotation = get_rotation(splat);
	const Basis expected = Basis(Vector3(1, 0, 0), Math::PI) * Basis(Vector3(0, 0, 1), Math::PI / 2);
	CHECK(rotation.angle_to(expected.get_rotation_quaternion()) < 0.005);

	// The basis functions of degree 1 are Y, Z and X.
	const float tolerance = 44.0 / 14.0 + 0.01;
	CHECK(Math::abs(get_sh(data, 1, 1) + 15) < tolerance);
	CHECK(Math::abs(get_sh(data, 2, 1) + 16) < tolerance);
	CHECK(Math::abs(get_sh(data, 3, 1) - 17) < tolerance);
}

TEST_CASE("[SceneTree][GaussianSplatting] Drop transparent splats when loading a PLY") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	GaussianSplatPLY::Options options;
	options.min_opacity = 0.4f;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_opaque.ply", { Vector3() }, 0), options, data) == OK);
	CHECK(data->get_splat_count() == 1);

	options.min_opacity = 0.6f;
	ERR_PRINT_OFF;
	CHECK(GaussianSplatPLY::load(create_ply("splats_transparent.ply", { Vector3() }, 0), options, data) == ERR_FILE_CORRUPT);
	ERR_PRINT_ON;
}

TEST_CASE("[SceneTree][GaussianSplatting] Limit spherical harmonics degree") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	GaussianSplatPLY::Options options;
	options.flip_y_z = false;
	options.max_sh_degree = 1;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_limited.ply", { Vector3() }, 45), options, data) == OK);
	CHECK(data->get_sh_degree() == 1);
	CHECK(data->get_packed_data().sh.size() == 8);
	CHECK(get_sh(data, 3, 2) == doctest::Approx(32));

	// The file has less detail than requested.
	options.max_sh_degree = 3;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_degree_0.ply", { Vector3() }, 0), options, data) == OK);
	CHECK(data->get_sh_degree() == 0);
	CHECK(data->get_packed_data().sh.is_empty());
}

TEST_CASE("[SceneTree][GaussianSplatting] Reject invalid PLY files") {
	Ref<GaussianSplatData> data;
	data.instantiate();

	const String path = TestUtils::get_temp_path("mesh.ply");
	Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
	REQUIRE(file.is_valid());
	file->store_string("ply\nformat binary_little_endian 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\nend_header\n");
	file->store_float(0);
	file->store_float(0);
	file->store_float(0);
	file->close();

	ERR_PRINT_OFF;
	CHECK(GaussianSplatPLY::load(FileAccess::open(path, FileAccess::READ), GaussianSplatPLY::Options(), data) == ERR_FILE_UNRECOGNIZED);
	CHECK(GaussianSplatPLY::load(create_ply("splats_odd.ply", { Vector3() }, 7), GaussianSplatPLY::Options(), data) == ERR_FILE_UNRECOGNIZED);
	ERR_PRINT_ON;
	CHECK(data->get_splat_count() == 0);
}

} // namespace TestGaussianSplatPLY
