/**************************************************************************/
/*  test_gaussian_splat_lod.h                                             */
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

#include "../gaussian_splat_lod.h"

#include "core/math/random_number_generator.h"
#include "core/templates/hash_set.h"
#include "tests/test_macros.h"

namespace TestGaussianSplatLOD {

using Storage = RendererGaussianSplatStorage;
using PackedSplat = Storage::PackedSplat;
using Chunk = Storage::Chunk;
using Cluster = GaussianSplatLOD::Cluster;

static PackedSplat create_splat(const Vector3 &p_position, const Quaternion &p_rotation, const Vector3 &p_scale, float p_opacity) {
	PackedSplat splat = {};
	for (int i = 0; i < 3; i++) {
		splat.position[i] = p_position[i];
		splat.scale[i] = Storage::pack_scale(p_scale[i]);
		splat.color[i] = Math::make_half_float(p_position[i]);
	}
	splat.rotation = Storage::pack_rotation(p_rotation);
	splat.opacity = uint16_t(p_opacity * 65535.0f);
	return splat;
}

TEST_CASE("[GaussianSplatting] Merge splats") {
	SUBCASE("A single splat stays the same") {
		const PackedSplat splat = create_splat(Vector3(1, 2, 3), Quaternion(Vector3(1, -2, 3).normalized(), 2.0), Vector3(0.1, 0.5, 0.01), 0.5);
		const PackedSplat copy = Cluster::from_splat(splat).to_splat();
		CHECK(copy.position[1] == splat.position[1]);
		CHECK(Math::abs(int(copy.opacity) - int(splat.opacity)) < 50);
		// The order of the axes can change, but not the shape.
		const Cluster a = Cluster::from_splat(splat);
		const Cluster b = Cluster::from_splat(copy);
		for (int i = 0; i < 6; i++) {
			CHECK(Math::abs(a.covariance[i] - b.covariance[i]) < 0.002);
		}
	}

	SUBCASE("Mean and covariance are kept") {
		// The same as a mixture of both, with weights of 1 and 3.
		Cluster cluster = Cluster::from_splat(create_splat(Vector3(-3, 0, 0), Quaternion(), Vector3(1, 1, 0.001), 0.2));
		const Cluster other = Cluster::from_splat(create_splat(Vector3(1, 0, 0), Quaternion(), Vector3(1, 1, 0.001), 0.6));
		CHECK(cluster.get_cost(other) == doctest::Approx(other.get_cost(cluster)));
		cluster.merge(other);
		CHECK(cluster.position[0] == doctest::Approx(0.0).epsilon(0.001));
		CHECK(cluster.covariance[0] == doctest::Approx(1.0 + 0.25 * 9.0 + 0.75 * 1.0).epsilon(0.01));
		CHECK(cluster.covariance[1] == doctest::Approx(1.0).epsilon(0.01));
		CHECK(cluster.variance == doctest::Approx(3.0).epsilon(0.01));
		CHECK(cluster.color[0] == doctest::Approx(0.0).epsilon(0.001));
	}
}

TEST_CASE("[GaussianSplatting] Build levels of detail") {
	Ref<RandomNumberGenerator> random;
	random.instantiate();
	random->set_seed(1);

	// The number of chunks isn't a power of 2, and the last one isn't full.
	for (const uint32_t count : { 1u, 256u, 257u, 256u * 11u + 7u }) {
		Vector<uint8_t> splats;
		Vector<uint8_t> sh;
		const uint32_t sh_stride = Storage::get_sh_stride(1);
		splats.resize(count * sizeof(PackedSplat));
		sh.resize(count * sh_stride);
		PackedSplat *splats_write = reinterpret_cast<PackedSplat *>(splats.ptrw());
		for (uint32_t i = 0; i < count; i++) {
			const Vector3 position(random->randf(), random->randf(), random->randf());
			const Vector3 scale(random->randf_range(0.01, 0.05), random->randf_range(0.01, 0.05), i % 100 == 0 ? 1.0 : 0.001);
			splats_write[i] = create_splat(position, Quaternion(Vector3(0, 1, 0), random->randf()), scale, random->randf());
			splats_write[i].sh_scale = Math::make_half_float(1.0f);
			memset(sh.ptrw() + i * sh_stride, i % 200, sh_stride); // Identifies the splat.
		}

		GaussianSplatLOD lod;
		REQUIRE(lod.build(splats, sh, 1) == OK);
		const PackedSplat *result = reinterpret_cast<const PackedSplat *>(lod.get_splats().ptr());
		const uint32_t total = lod.get_splats().size() / sizeof(PackedSplat);
		REQUIRE(uint32_t(lod.get_sh().size()) == total * sh_stride);
		const Vector<uint8_t> packed_chunks = lod.get_chunks();
		const Chunk *chunks = reinterpret_cast<const Chunk *>(packed_chunks.ptr());
		const uint32_t chunk_count = packed_chunks.size() / sizeof(Chunk);

		// The original splats come first, in any order.
		HashMap<Vector3, uint32_t> indices;
		for (uint32_t i = 0; i < count; i++) {
			indices[Vector3(splats_write[i].position[0], splats_write[i].position[1], splats_write[i].position[2])] = i;
		}
		uint32_t found = 0;
		for (uint32_t i = 0; i < count; i++) {
			const HashMap<Vector3, uint32_t>::Iterator index = indices.find(Vector3(result[i].position[0], result[i].position[1], result[i].position[2]));
			if (index && memcmp(&result[i], &splats_write[index->value], sizeof(PackedSplat)) == 0 && lod.get_sh()[i * sh_stride] == index->value % 200) {
				found++;
				indices.remove(index);
			}
		}
		CHECK(found == count);

		uint32_t next_splat = 0;
		uint32_t roots = 0;
		bool valid = true;
		for (uint32_t i = 0; i < chunk_count; i++) {
			const Chunk &chunk = chunks[i];
			valid = valid && chunk.first_splat == next_splat && chunk.splat_count > 0 && chunk.splat_count <= Storage::CHUNK_SPLATS;
			next_splat += chunk.splat_count;
			const bool original = chunk.first_splat < count;
			valid = valid && (chunk.error > 0.0f) != original;
			const AABB aabb = chunk.get_aabb().grow(0.0001);
			for (uint32_t j = 0; j < chunk.splat_count; j++) {
				valid = valid && aabb.encloses(Storage::get_splat_aabb(result[chunk.first_splat + j]));
			}
			if (chunk.parent == Storage::NO_PARENT) {
				roots++;
			} else {
				REQUIRE(chunk.parent > i);
				REQUIRE(chunk.parent < chunk_count);
				valid = valid && chunks[chunk.parent].error >= chunk.error && chunks[chunk.parent].get_aabb().grow(0.0001).encloses(chunk.get_aabb());
			}
		}
		CHECK(valid);
		CHECK(next_splat == total);
		CHECK(roots == 1);
		CHECK(lod.get_aabb() == chunks[chunk_count - 1].get_aabb());

		// Every original splat has to be drawn once, by any combination of levels.
		for (const float max_error : { 0.0f, 0.001f, 0.01f, 0.02f, 0.05f, 100.0f }) {
			for (uint32_t i = 0; i < chunk_count && chunks[i].first_splat < count; i++) {
				float weight = 0.0f;
				for (uint32_t j = i; j != Storage::NO_PARENT; j = chunks[j].parent) {
					const float parent_error = chunks[j].parent == Storage::NO_PARENT ? float(Math::INF) : chunks[chunks[j].parent].error;
					const float chunk_weight = Storage::get_lod_weight(chunks[j].error, parent_error, max_error);
					CHECK(chunk_weight >= 0.0f);
					weight += chunk_weight;
				}
				CHECK(weight == doctest::Approx(1.0));
			}
		}
	}
}

TEST_CASE("[GaussianSplatting] Brightness of chunks with baked light") {
	CHECK(Storage::get_tint_level(Storage::pack_tint(Vector3(0.1, 0.5, 0.2))) == Storage::get_tint_level(Storage::pack_tint(Vector3(0.5, 0.1, 0.1))));
	CHECK(Storage::get_tint_level(Storage::pack_tint(Vector3(0.1, 0.5, 0.2)) | Storage::PAINT_REPLACED_BIT) == Storage::get_tint_level(Storage::pack_tint(Vector3(0.5, 0.5, 0.5))));

	// Four chunks with two above them, and one at the top.
	const float tints[] = { 0.1, 0.4, 0.05, 3.0, 0.2, 0.2, 0.05 };
	const uint32_t parents[] = { 4, 4, 5, 5, 6, 6, Storage::NO_PARENT };
	LocalVector<Chunk> chunks;
	LocalVector<uint8_t> levels;
	for (int i = 0; i < 7; i++) {
		Chunk chunk = {};
		chunk.first_splat = levels.size();
		chunk.splat_count = 10 + i;
		chunk.parent = parents[i];
		chunks.push_back(chunk);
		for (uint32_t j = 0; j < chunk.splat_count; j++) {
			levels.push_back(Storage::get_tint_level(Storage::pack_tint(Vector3(tints[i], 0.0, tints[i] * 0.5))));
		}
	}
	const LocalVector<float> brightness = Storage::get_chunk_brightness(chunks, levels);
	const float expected[] = { 0.1, 0.4, 0.05, 1.0, 0.4, 1.0, 1.0 };
	REQUIRE(brightness.size() == 7);
	for (int i = 0; i < 7; i++) {
		CHECK(brightness[i] == doctest::Approx(expected[i]).epsilon(0.02));
	}
}

} // namespace TestGaussianSplatLOD
