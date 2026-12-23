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
	memcpy(&splat, p_data->get_packed_splats().ptr() + p_index * sizeof(PackedSplat), sizeof(PackedSplat));
	return splat;
}

static float get_sh(const Ref<GaussianSplatData> &p_data, int p_coefficient, int p_channel) {
	uint16_t half;
	memcpy(&half, p_data->get_packed_sh().ptr() + (p_coefficient * 3 + p_channel) * sizeof(uint16_t), sizeof(uint16_t));
	return Math::half_to_float(half);
}

TEST_CASE("[SceneTree][GaussianSplatting] Load PLY without changing the orientation") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	GaussianSplatPLY::Options options;
	options.flip_y_z = false;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats.ply", { Vector3(1, 2, 3), Vector3(-10, 0, 0) }, 45), options, data) == OK);

	CHECK(data->get_splat_count() == 2);
	CHECK(data->get_sh_degree() == 3);

	const PackedSplat splat = get_splat(data, 0);
	CHECK(Vector3(splat.position[0], splat.position[1], splat.position[2]).is_equal_approx(Vector3(1, 2, 3)));
	CHECK(splat.opacity == doctest::Approx(0.5));
	CHECK(Vector3(splat.scale[0], splat.scale[1], splat.scale[2]).is_equal_approx(Vector3(1, 2, 4)));
	const Quaternion rotation(splat.rotation[0], splat.rotation[1], splat.rotation[2], splat.rotation[3]);
	CHECK(rotation.is_equal_approx(Quaternion(Vector3(0, 0, 1), Math::PI / 2)));

	// Channels are interleaved, while the file has all of red first.
	CHECK(get_sh(data, 0, 1) == doctest::Approx(0.5));
	CHECK(get_sh(data, 1, 0) == doctest::Approx(0));
	CHECK(get_sh(data, 1, 1) == doctest::Approx(15));
	CHECK(get_sh(data, 1, 2) == doctest::Approx(30));
	CHECK(get_sh(data, 15, 2) == doctest::Approx(44));

	CHECK(data->get_aabb().is_equal_approx(AABB(Vector3(-22, -12, -12), Vector3(35, 26, 27))));
}

TEST_CASE("[SceneTree][GaussianSplatting] Flip PLY orientation") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_flipped.ply", { Vector3(1, 2, 3) }, 45), GaussianSplatPLY::Options(), data) == OK);

	const PackedSplat splat = get_splat(data, 0);
	CHECK(Vector3(splat.position[0], splat.position[1], splat.position[2]).is_equal_approx(Vector3(1, -2, -3)));

	const Quaternion rotation(splat.rotation[0], splat.rotation[1], splat.rotation[2], splat.rotation[3]);
	const Basis expected = Basis(Vector3(1, 0, 0), Math::PI) * Basis(Vector3(0, 0, 1), Math::PI / 2);
	CHECK(Basis(rotation).is_equal_approx(expected));

	// The basis functions of degree 1 are Y, Z and X.
	CHECK(get_sh(data, 1, 1) == doctest::Approx(-15));
	CHECK(get_sh(data, 2, 1) == doctest::Approx(-16));
	CHECK(get_sh(data, 3, 1) == doctest::Approx(17));
}

TEST_CASE("[SceneTree][GaussianSplatting] Limit spherical harmonics degree") {
	Ref<GaussianSplatData> data;
	data.instantiate();
	GaussianSplatPLY::Options options;
	options.flip_y_z = false;
	options.max_sh_degree = 1;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_limited.ply", { Vector3() }, 45), options, data) == OK);
	CHECK(data->get_sh_degree() == 1);
	CHECK(data->get_packed_sh().size() == 24);
	CHECK(get_sh(data, 3, 2) == doctest::Approx(32));

	// The file has less detail than requested.
	options.max_sh_degree = 3;
	REQUIRE(GaussianSplatPLY::load(create_ply("splats_degree_0.ply", { Vector3() }, 0), options, data) == OK);
	CHECK(data->get_sh_degree() == 0);
	CHECK(data->get_packed_sh().size() == 8);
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
