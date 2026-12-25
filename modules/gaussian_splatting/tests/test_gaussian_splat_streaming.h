/**************************************************************************/
/*  test_gaussian_splat_streaming.h                                       */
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

#include "core/io/marshalls.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/math/random_number_generator.h"
#include "scene/resources/3d/gaussian_splat_data.h"
#include "servers/rendering/storage/gaussian_splat_streaming.h"
#include "tests/test_macros.h"
#include "tests/test_utils.h"

namespace TestGaussianSplatStreaming {

using Storage = RendererGaussianSplatStorage;
using PackedSplat = Storage::PackedSplat;
using PackedPaint = Storage::PackedPaint;
using Chunk = Storage::Chunk;

static constexpr int SH_DEGREE = 1;

// A flat square of 10 m, with levels of detail.
static GaussianSplatData::PackedData create_splats(uint32_t p_count, bool p_paint, AABB &r_aabb) {
	Ref<RandomNumberGenerator> random;
	random.instantiate();
	random->set_seed(1);
	const uint32_t sh_stride = Storage::get_sh_stride(SH_DEGREE);
	Vector<uint8_t> splats;
	Vector<uint8_t> sh;
	Vector<uint8_t> paint;
	splats.resize(p_count * sizeof(PackedSplat));
	sh.resize(p_count * sh_stride);
	paint.resize(p_paint ? p_count * sizeof(PackedPaint) : 0);
	PackedSplat *splats_write = reinterpret_cast<PackedSplat *>(splats.ptrw());
	PackedPaint *paint_write = reinterpret_cast<PackedPaint *>(paint.ptrw());
	for (uint32_t i = 0; i < p_count; i++) {
		PackedSplat splat = {};
		splat.position[0] = random->randf_range(-5.0, 5.0);
		splat.position[2] = random->randf_range(-5.0, 5.0);
		splat.rotation = Storage::pack_rotation(Quaternion());
		for (int j = 0; j < 3; j++) {
			splat.scale[j] = Storage::pack_scale(j == 1 ? 0.001 : 0.03);
			splat.color[j] = Math::make_half_float(random->randf());
		}
		splat.opacity = UINT16_MAX;
		splat.sh_scale = Math::make_half_float(1.0f);
		splats_write[i] = splat;
		memset(sh.ptrw() + i * sh_stride, i % 200, sh_stride);
		if (p_paint) {
			paint_write[i] = { Storage::pack_tint(Vector3(1, 1, 1) * random->randf()), Storage::pack_normal(Vector3(0, 1, 0)) };
		}
	}

	GaussianSplatLOD lod;
	REQUIRE(lod.build(splats, sh, SH_DEGREE, paint) == OK);
	r_aabb = lod.get_aabb();
	return { lod.get_splats(), lod.get_sh(), lod.get_chunks(), lod.get_paint() };
}

static Ref<GaussianSplatFile> create_file(const String &p_path, uint32_t p_count, const GaussianSplatData::PackedData &p_data, const AABB &p_aabb) {
	GaussianSplatFile::Info info;
	info.splat_count = p_count;
	info.sh_degree = SH_DEGREE;
	info.aabb = p_aabb;
	REQUIRE(GaussianSplatFile::save(p_path, info, p_data.splats, p_data.sh, p_data.chunks, p_data.paint) == OK);
	const Ref<GaussianSplatFile> file = GaussianSplatFile::open(p_path);
	REQUIRE(file.is_valid());
	return file;
}

TEST_CASE("[GaussianSplatting] Read splats from a file in parts") {
	const String path = TestUtils::get_temp_path("parts.gsplat");
	constexpr uint32_t COUNT = 256 * 11 + 7;
	for (const bool use_paint : { false, true }) {
		AABB aabb;
		const GaussianSplatData::PackedData data = create_splats(COUNT, use_paint, aabb);
		const Ref<GaussianSplatFile> file = create_file(path, COUNT, data, aabb);
		CHECK(file->get_info().splat_count == COUNT);
		CHECK(file->get_info().packed_splat_count == data.splats.size() / sizeof(PackedSplat));
		CHECK(file->get_info().has_paint == use_paint);
		CHECK(file->get_info().paint_has_normals == use_paint);
		CHECK(file->get_info().aabb.is_equal_approx(aabb));

		GaussianSplatData::PackedData all;
		REQUIRE(file->read_all(all.splats, all.sh, all.chunks, all.paint) == OK);
		CHECK(all.splats == data.splats);
		CHECK(all.sh == data.sh);
		CHECK(all.chunks == data.chunks);
		CHECK(all.paint == data.paint);

		// Everything of each chunk is together.
		const LocalVector<Chunk> &chunks = file->get_chunks();
		const uint32_t sh_stride = file->get_sh_stride();
		LocalVector<uint8_t> read;
		read.resize(file->get_chunks_size(3, 2));
		REQUIRE(file->read_chunks(3, 2, read.ptr()) == OK);
		const uint8_t *second = read.ptr() + file->get_chunks_size(3, 1);
		CHECK(memcmp(second, data.splats.ptr() + chunks[4].first_splat * sizeof(PackedSplat), chunks[4].splat_count * sizeof(PackedSplat)) == 0);
		second += chunks[4].splat_count * sizeof(PackedSplat);
		CHECK(memcmp(second, data.sh.ptr() + chunks[4].first_splat * sh_stride, chunks[4].splat_count * sh_stride) == 0);
		second += chunks[4].splat_count * sh_stride;
		if (use_paint) {
			CHECK(memcmp(second, data.paint.ptr() + chunks[4].first_splat * sizeof(PackedPaint), chunks[4].splat_count * sizeof(PackedPaint)) == 0);
		}

		// Only the root is always there.
		REQUIRE(file->preload(0) == OK);
		CHECK(file->get_first_preloaded_chunk() == chunks.size() - 1);
		CHECK(file->get_preloaded_data().size() == file->get_chunks_size(chunks.size() - 1, 1));
		REQUIRE(file->preload(UINT32_MAX) == OK);
		CHECK(file->get_first_preloaded_chunk() == 0);

		// The splats don't depend on the UID, but on which file it was opened from.
		REQUIRE(GaussianSplatFile::set_uid(path, 1234) == OK);
		CHECK(GaussianSplatFile::get_uid(path) == 1234);
		CHECK_FALSE(file->is_replaced());
		CHECK(file->read_chunks(0, 1, read.ptr()) == OK);
		AABB other_aabb;
		create_file(path, 300, create_splats(300, use_paint, other_aabb), other_aabb);
		CHECK(file->is_replaced());
		CHECK(file->read_chunks(0, 1, read.ptr()) != OK);
	}
}

TEST_CASE("[SceneTree][GaussianSplatting] Save and load splats as a resource") {
	const String path = TestUtils::get_temp_path("resource.gsplat");
	constexpr uint32_t COUNT = 1500;
	AABB aabb;
	const GaussianSplatData::PackedData data = create_splats(COUNT, true, aabb);
	Ref<GaussianSplatData> splats;
	splats.instantiate();
	Dictionary settings;
	settings["source_path"] = "res://source.ply";
	settings["bounces"] = 3;

	SUBCASE("With levels of detail and baked light") {
		REQUIRE(splats->set_packed_data(COUNT, SH_DEGREE, data.splats, data.sh, aabb, data.chunks, data.paint) == OK);
		splats->set_bake_settings(settings);
	}
	SUBCASE("With only the splats") {
		REQUIRE(splats->set_packed_data(COUNT, SH_DEGREE, data.splats.slice(0, COUNT * sizeof(PackedSplat)), data.sh.slice(0, COUNT * Storage::get_sh_stride(SH_DEGREE)), aabb) == OK);
	}
	SUBCASE("Empty") {
	}

	REQUIRE(ResourceSaver::save(splats, path) == OK);
	const Ref<GaussianSplatData> loaded = ResourceLoader::load(path, "", ResourceFormatLoader::CACHE_MODE_IGNORE);
	REQUIRE(loaded.is_valid());
	CHECK(loaded->get_splat_count() == splats->get_splat_count());
	CHECK(loaded->get_sh_degree() == splats->get_sh_degree());
	CHECK(loaded->get_aabb().is_equal_approx(splats->get_aabb()));
	CHECK(loaded->has_baked_light() == splats->has_baked_light());
	CHECK(loaded->get_bake_settings() == splats->get_bake_settings());
	CHECK(loaded->get_packed_size() == splats->get_packed_size());
	const GaussianSplatData::PackedData loaded_data = loaded->get_packed_data();
	CHECK(loaded_data.splats == splats->get_packed_data().splats);
	CHECK(loaded_data.sh == splats->get_packed_data().sh);
	CHECK(loaded_data.paint == splats->get_packed_data().paint);

	// Replace the file while it's used.
	REQUIRE(ResourceSaver::save(loaded, path) == OK);
	const Ref<GaussianSplatData> again = ResourceLoader::load(path, "", ResourceFormatLoader::CACHE_MODE_IGNORE);
	REQUIRE(again.is_valid());
	CHECK(again->get_packed_data().splats == loaded_data.splats);

	// It can also be part of another file.
	const Ref<GaussianSplatData> copy = loaded->duplicate();
	CHECK(copy->get_packed_data().splats == loaded_data.splats);
	CHECK(copy->get_bake_settings() == splats->get_bake_settings());
}

TEST_CASE("[SceneTree][GaussianSplatting] Reject invalid splat files") {
	const String path = TestUtils::get_temp_path("invalid.gsplat");
	AABB aabb;
	const GaussianSplatData::PackedData data = create_splats(1000, false, aabb);
	create_file(path, 1000, data, aabb);
	const Vector<uint8_t> bytes = FileAccess::get_file_as_bytes(path);
	const auto store = [&](const Vector<uint8_t> &p_bytes) {
		Ref<FileAccess> file = FileAccess::open(path, FileAccess::WRITE);
		REQUIRE(file.is_valid());
		file->store_buffer(p_bytes);
	};
	ERR_PRINT_OFF;
	store(bytes.slice(0, bytes.size() - 1));
	CHECK(GaussianSplatFile::open(path).is_null());
	store(bytes.slice(0, 10));
	CHECK(GaussianSplatFile::open(path).is_null());
	Vector<uint8_t> changed = bytes;
	changed.write[0]++;
	store(changed);
	CHECK(GaussianSplatFile::open(path).is_null());
	CHECK(GaussianSplatFile::get_uid(path) == ResourceUID::INVALID_ID);
	// The parent of the first chunk, behind the header and the empty settings.
	changed = bytes;
	const uint32_t settings_size = decode_uint32(bytes.ptr() + 40);
	encode_uint32(0, changed.ptrw() + 72 + settings_size + offsetof(Chunk, parent));
	store(changed);
	CHECK(GaussianSplatFile::open(path).is_null());
	ERR_PRINT_ON;
	store(bytes);
	CHECK(GaussianSplatFile::open(path).is_valid());
}

// Stands in for the renderer, without any video memory.
struct Pool {
	Ref<GaussianSplatStream> stream;
	uint32_t free_slots = 0;
	uint32_t loaded_groups = 0;

	void set_loaded(uint32_t p_parent, bool p_loaded) {
		for (uint32_t i = stream->first_children[p_parent]; i != GaussianSplatStream::NONE; i = stream->next_siblings[i]) {
			REQUIRE((stream->slots[i] == GaussianSplatStream::NONE) == p_loaded);
			stream->slots[i] = p_loaded ? 0 : GaussianSplatStream::NONE;
			stream->loaded_count += p_loaded ? 1 : -1;
			REQUIRE((!p_loaded || free_slots > 0));
			free_slots += p_loaded ? -1 : 1;
			// Nothing below can be left behind.
			REQUIRE((p_loaded || !stream->are_children_loaded(i)));
		}
		stream->details[p_parent] = p_loaded ? 1.0f : 0.0f;
	}

	bool update(const GaussianSplatView &p_view, float p_max_error, bool p_read = false) {
		GaussianSplatStreamingJob job;
		job.streams.push_back(stream);
		job.views.push_back({ stream.ptr(), p_view, p_max_error });
		job.free_slots = free_slots;
		job.max_loaded_chunks = 16;
		job.plan();
		if (p_read) {
			job.read();
			CHECK(job.failed_streams.is_empty());
			bool is_valid = true;
			LocalVector<uint8_t> expected;
			for (const GaussianSplatStreamingJob::LoadedChunk &chunk : job.loaded_chunks) {
				expected.resize(stream->file->get_chunks_size(chunk.chunk, 1));
				REQUIRE(stream->file->read_chunks(chunk.chunk, 1, expected.ptr()) == OK);
				is_valid = is_valid && memcmp(job.get_chunk_data(0, chunk.chunk), expected.ptr(), expected.size()) == 0;
			}
			CHECK(is_valid);
			CHECK(job.get_chunk_data(1, 0) == nullptr);
		}
		uint32_t loaded_chunks = 0;
		for (const GaussianSplatStreamingJob::Group &group : job.unloaded_groups) {
			set_loaded(group.parent, false);
		}
		for (const GaussianSplatStreamingJob::Group &group : job.loaded_groups) {
			REQUIRE(stream->slots[group.parent] != GaussianSplatStream::NONE);
			set_loaded(group.parent, true);
			loaded_chunks += group.child_count;
		}
		CHECK(loaded_chunks <= 16);
		loaded_groups += job.loaded_groups.size();
		return !job.loaded_groups.is_empty();
	}

	// Returns how many steps it took.
	int update_all(const GaussianSplatView &p_view, float p_max_error) {
		int steps = 0;
		while (update(p_view, p_max_error)) {
			steps++;
			REQUIRE_MESSAGE(steps < 1000, "It must not go back and forth.");
		}
		return steps;
	}
};

static GaussianSplatView create_view(const Vector3 &p_position, const Vector3 &p_target) {
	Projection projection;
	projection.set_perspective(75.0, 16.0 / 9.0, 0.05, 100.0);
	GaussianSplatView view;
	view.setup(projection, Transform3D().translated_local(p_position).looking_at(p_target, Vector3(0, 0, 1)).affine_inverse(), false, 0.05, 100.0, 1.0);
	return view;
}

TEST_CASE("[GaussianSplatting] Stream splats") {
	const String path = TestUtils::get_temp_path("stream.gsplat");
	constexpr uint32_t COUNT = 256 * 90 + 7;
	constexpr float MAX_ERROR = 1.0f / 1080.0f;
	AABB aabb;
	const GaussianSplatData::PackedData data = create_splats(COUNT, false, aabb);
	Pool pool;
	pool.stream.instantiate();
	pool.stream->setup(create_file(path, COUNT, data, aabb));
	const LocalVector<Chunk> &chunks = pool.stream->get_chunks();
	REQUIRE(pool.stream->root_count == 1);
	const uint32_t root = chunks.size() - 1;
	REQUIRE(pool.stream->has_children(root));
	pool.stream->slots[root] = 0;
	pool.stream->loaded_count = 1;

	const GaussianSplatView left = create_view(Vector3(-4, 1, 0), Vector3(-4, 0, 0));
	const GaussianSplatView right = create_view(Vector3(4, 1, 0), Vector3(4, 0, 0));
	const auto count_missing = [&](const GaussianSplatView &p_view) {
		uint32_t missing = 0;
		for (const Chunk &chunk : chunks) {
			uint8_t planes;
			if (chunk.parent != Storage::NO_PARENT && p_view.is_visible(chunk, GaussianSplatView::ALL_PLANES, planes) && p_view.get_error(chunks[chunk.parent]) > MAX_ERROR * Storage::LOD_FADE_START) {
				missing += pool.stream->slots[&chunk - chunks.ptr()] == GaussianSplatStream::NONE;
			}
		}
		return missing;
	};
	REQUIRE(count_missing(left) > 0);

	SUBCASE("With enough memory") {
		pool.free_slots = chunks.size();
		CHECK(pool.update(left, MAX_ERROR, true));
		pool.update_all(left, MAX_ERROR);
		CHECK(count_missing(left) == 0);
		// Nothing is unloaded without a reason.
		const uint32_t loaded_count = pool.stream->loaded_count;
		pool.update_all(right, MAX_ERROR);
		CHECK(count_missing(right) == 0);
		CHECK(count_missing(left) == 0);
		CHECK(pool.stream->loaded_count >= loaded_count);
		CHECK_FALSE(pool.update(left, MAX_ERROR));
	}

	SUBCASE("Without enough memory for everything") {
		pool.free_slots = chunks.size();
		pool.update_all(left, MAX_ERROR);
		uint32_t needed = 1;
		for (uint32_t i = 0; i < chunks.size(); i++) {
			uint8_t planes;
			if (pool.stream->are_children_loaded(i) && left.is_visible(chunks[i], GaussianSplatView::ALL_PLANES, planes)) {
				needed += pool.stream->get_child_count(i);
			}
		}
		for (uint32_t i = 0; i < chunks.size(); i++) {
			if (pool.stream->are_children_loaded(i)) {
				pool.set_loaded(i, false);
			}
		}
		REQUIRE(pool.stream->loaded_count == 1);
		// Some of it is used for what is right outside of the view.
		pool.free_slots = needed * 3 / 2;
		REQUIRE(pool.free_slots < chunks.size() * 3 / 4);
		pool.update_all(left, MAX_ERROR);
		CHECK(count_missing(left) == 0);
		pool.update_all(right, MAX_ERROR);
		CHECK(count_missing(right) == 0);
		CHECK(count_missing(left) > 0);
		pool.update_all(left, MAX_ERROR);
		CHECK(count_missing(left) == 0);

		// If it isn't even enough for what is visible, the lower levels of detail matter more.
		const float tiny_error = MAX_ERROR / 100.0f;
		pool.update_all(left, tiny_error);
		CHECK(pool.free_slots <= 1);
		float lowest_loaded = Math::INF;
		float highest_missing = 0.0f;
		for (uint32_t i = 0; i < chunks.size(); i++) {
			uint8_t planes;
			if (pool.stream->has_children(i) && left.is_visible(chunks[i], GaussianSplatView::ALL_PLANES, planes)) {
				const float error = left.get_error(chunks[i]);
				if (pool.stream->are_children_loaded(i)) {
					lowest_loaded = MIN(lowest_loaded, error);
				} else {
					highest_missing = MAX(highest_missing, error);
				}
			}
		}
		CHECK(highest_missing < lowest_loaded * 1.3f);
	}

	SUBCASE("Draw everything once, no matter what is loaded") {
		Ref<RandomNumberGenerator> random;
		random.instantiate();
		random->set_seed(1);
		for (int repeat = 0; repeat < 5; repeat++) {
			pool.free_slots = chunks.size();
			for (uint32_t i = 0; i < chunks.size(); i++) {
				if (pool.stream->are_children_loaded(i)) {
					pool.set_loaded(i, false);
				}
			}
			for (uint32_t i = chunks.size(); i > 0; i--) {
				if (pool.stream->slots[i - 1] != GaussianSplatStream::NONE && pool.stream->has_children(i - 1) && random->randf() < 0.9) {
					pool.set_loaded(i - 1, true);
					pool.stream->details[i - 1] = random->randf_range(0.01, 1.5);
					pool.stream->details[i - 1] = MIN(pool.stream->details[i - 1], 1.0f);
				}
			}
			// See GaussianSplats::_find_chunks().
			LocalVector<float> min_fades;
			min_fades.resize(chunks.size());
			for (uint32_t i = chunks.size(); i > 0; i--) {
				const uint32_t parent = chunks[i - 1].parent;
				min_fades[i - 1] = MAX(1.0f - pool.stream->details[i - 1], parent == Storage::NO_PARENT ? 0.0f : min_fades[parent]);
			}
			bool is_positive = true;
			bool is_loaded = true;
			bool is_complete = true;
			for (uint32_t i = 0; i < chunks.size() && chunks[i].first_splat < COUNT; i++) {
				float weight = 0.0f;
				for (uint32_t j = i; j != Storage::NO_PARENT; j = chunks[j].parent) {
					const uint32_t parent = chunks[j].parent;
					const float parent_error = parent == Storage::NO_PARENT ? float(Math::INF) : left.get_error(chunks[parent]);
					const float chunk_weight = Storage::get_lod_weight(MIN(left.get_error(chunks[j]), parent_error), parent_error, MAX_ERROR, min_fades[j], parent == Storage::NO_PARENT ? 0.0f : min_fades[parent]);
					is_positive = is_positive && chunk_weight >= 0.0f;
					is_loaded = is_loaded && (chunk_weight == 0.0f || pool.stream->slots[j] != GaussianSplatStream::NONE);
					weight += chunk_weight;
				}
				is_complete = is_complete && Math::is_equal_approx(weight, 1.0f);
			}
			CHECK(is_positive);
			CHECK(is_loaded);
			CHECK(is_complete);
		}
	}
}

} // namespace TestGaussianSplatStreaming
