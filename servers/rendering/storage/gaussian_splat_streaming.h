/**************************************************************************/
/*  gaussian_splat_streaming.h                                            */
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

#include "core/math/projection.h"
#include "core/math/transform_3d.h"
#include "core/object/ref_counted.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/storage/gaussian_splat_file.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

// What a camera sees of a splat cloud, in the space of the cloud.
struct GaussianSplatView {
	static constexpr int PLANE_COUNT = 6;
	static constexpr uint8_t ALL_PLANES = (1 << PLANE_COUNT) - 1;

	float planes[PLANE_COUNT][4] = {};
	float camera_position[3] = {};
	float error_scale = 0.0f;
	float min_distance = 0.0f;
	bool orthogonal = false;

	bool operator==(const GaussianSplatView &p_other) const {
		return memcmp(planes, p_other.planes, sizeof(planes)) == 0 && memcmp(camera_position, p_other.camera_position, sizeof(camera_position)) == 0 && error_scale == p_other.error_scale && min_distance == p_other.min_distance && orthogonal == p_other.orthogonal;
	}

	void setup(const Projection &p_projection, const Transform3D &p_model_view, bool p_orthogonal, float p_z_near, float p_z_far, float p_lod_bias);
	// Also sees chunks that are this far outside.
	void grow(float p_distance);

	// Takes the planes that cross a chunk around this one, and returns those that cross this one.
	_FORCE_INLINE_ bool is_visible(const RendererGaussianSplatStorage::Chunk &p_chunk, uint8_t p_planes, uint8_t &r_crossed_planes) const {
		r_crossed_planes = 0;
		for (int i = 0; i < PLANE_COUNT; i++) {
			if (p_planes & (1 << i)) {
				const float *plane = planes[i];
				float nearest = plane[3];
				float farthest = plane[3];
				for (int j = 0; j < 3; j++) {
					const float start = plane[j] * p_chunk.position[j];
					const float end = start + plane[j] * p_chunk.size[j];
					nearest += MIN(start, end);
					farthest += MAX(start, end);
				}
				if (farthest < 0.0f) {
					return false;
				}
				r_crossed_planes |= nearest < 0.0f ? (1 << i) : 0;
			}
		}
		return true;
	}

	// Relative to the size of the viewport.
	_FORCE_INLINE_ float get_error(const RendererGaussianSplatStorage::Chunk &p_chunk) const {
		if (p_chunk.error <= 0.0f) {
			return 0.0f;
		}
		const float error = p_chunk.error * error_scale;
		if (orthogonal) {
			return error;
		}
		float distance_squared = 0.0f;
		for (int i = 0; i < 3; i++) {
			const float offset = MAX(MAX(p_chunk.position[i] - camera_position[i], camera_position[i] - p_chunk.position[i] - p_chunk.size[i]), 0.0f);
			distance_squared += offset * offset;
		}
		return error / MAX(Math::sqrt(distance_squared), min_distance);
	}
};

// A splat cloud that is only partially loaded. The chunks without a parent always are. All chunks below another one are
// loaded and unloaded together, so there is always something to draw instead.
class GaussianSplatStream : public RefCounted {
	GDSOFTCLASS(GaussianSplatStream, RefCounted);

public:
	using Chunk = RendererGaussianSplatStorage::Chunk;

	static constexpr uint32_t NONE = UINT32_MAX;

	Ref<GaussianSplatFile> file;
	LocalVector<uint32_t> first_children; // Per chunk, the last one below it.
	LocalVector<uint32_t> next_siblings; // Per chunk.
	LocalVector<uint32_t> slots; // Where each chunk is in video memory, or NONE.
	// How much each chunk is replaced by those below it. Rises from 0 to 1 when they are loaded, to hide the change.
	LocalVector<float> details;
	uint32_t loaded_count = 0;
	uint32_t root_count = 0; // Chunks without a parent.
	bool is_registered = false; // The renderer still uses it.
	bool has_failed = false;

	const LocalVector<Chunk> &get_chunks() const { return file->get_chunks(); }
	bool has_children(uint32_t p_chunk) const { return first_children[p_chunk] != NONE; }
	bool are_children_loaded(uint32_t p_chunk) const { return has_children(p_chunk) && slots[first_children[p_chunk]] != NONE; }
	uint32_t get_child_count(uint32_t p_chunk) const;
	bool is_loaded() const { return loaded_count == slots.size(); }

	void setup(const Ref<GaussianSplatFile> &p_file);
};

// Decides what to load for the views of a frame, and reads it. This runs in another thread, while nothing else changes
// what is loaded.
class GaussianSplatStreamingJob {
	// Errors matter from RendererGaussianSplatStorage::LOD_FADE_START on, so this starts a bit earlier.
	static constexpr float LOAD_START = 0.7f;
	// How much the detail outside of the view matters. The camera can turn faster than it can be loaded.
	static constexpr float OUTSIDE_WEIGHT = 0.35f;
	// Only replace what matters much less, to not go back and forth.
	static constexpr float REPLACE_RATIO = 1.25f;

public:
	struct View {
		const GaussianSplatStream *stream = nullptr;
		GaussianSplatView view;
		float max_error = 0.0f;

		bool operator==(const View &p_other) const { return stream == p_other.stream && view == p_other.view && max_error == p_other.max_error; }
	};

	// The chunks below another one.
	struct Group {
		uint32_t stream = 0;
		uint32_t parent = 0;
		uint32_t child_count = 0;
		float rank = 0.0f; // How much they matter.
	};

	// Input.
	LocalVector<Ref<GaussianSplatStream>> streams;
	LocalVector<View> views;
	uint32_t free_slots = 0;
	uint32_t max_loaded_chunks = 0;

	// Result. Unloading comes first.
	LocalVector<Group> unloaded_groups;
	LocalVector<Group> loaded_groups;
	struct LoadedChunk {
		uint32_t stream = 0;
		uint32_t chunk = 0;
		uint32_t data_offset = 0;
	};
	LocalVector<LoadedChunk> loaded_chunks; // Sorted.
	LocalVector<uint8_t> data;
	LocalVector<uint32_t> failed_streams;

private:
	// Kept to avoid allocations.
	LocalVector<Group> replaceable_groups;
	LocalVector<Group> wanted_groups;
	LocalVector<float> ranks;
	LocalVector<bool> wanted;
	LocalVector<float> errors;
	LocalVector<uint8_t> planes;

	void _find_groups(uint32_t p_stream);

public:
	void plan();
	void read();
	const uint8_t *get_chunk_data(uint32_t p_stream, uint32_t p_chunk) const; // Null if it wasn't read.
	void clear(); // Including the streams, so they can be freed.
};
