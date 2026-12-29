/**************************************************************************/
/*  gaussian_splat_streaming.cpp                                          */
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

#include "gaussian_splat_streaming.h"

void GaussianSplatView::setup(const Projection &p_projection, const Transform3D &p_model_view, bool p_orthogonal, float p_z_near, float p_z_far, float p_lod_bias) {
	// The planes where clip-space coordinates are within the limits.
	const Projection to_clip = p_projection * Projection(p_model_view);
	const auto get_row = [&](int p_row, float *r_row) {
		for (int i = 0; i < 4; i++) {
			r_row[i] = to_clip.columns[i][p_row];
		}
	};
	float row_x[4], row_y[4], row_w[4];
	get_row(0, row_x);
	get_row(1, row_y);
	get_row(3, row_w);
	// Splats next to the borders reach a bit farther than they should, see MAX_SHAPE_NDC in the shader.
	constexpr float MARGIN = 1.06f;
	for (int i = 0; i < 4; i++) {
		planes[0][i] = MARGIN * row_w[i] + row_x[i];
		planes[1][i] = MARGIN * row_w[i] - row_x[i];
		planes[2][i] = MARGIN * row_w[i] + row_y[i];
		planes[3][i] = MARGIN * row_w[i] - row_y[i];
		const float view_z = i < 3 ? p_model_view.basis.rows[2][i] : p_model_view.origin.z;
		planes[4][i] = -view_z;
		planes[5][i] = view_z;
	}
	planes[4][3] -= p_z_near;
	planes[5][3] += p_z_far;

	const Vector3 camera = p_model_view.affine_inverse().origin;
	for (int i = 0; i < 3; i++) {
		camera_position[i] = camera[i];
	}
	orthogonal = p_orthogonal;
	const Vector3 scale = p_model_view.basis.get_scale_abs();
	const float max_scale = scale[scale.max_axis_index()];
	const float min_scale = MAX(float(scale[scale.min_axis_index()]), 1e-20f);
	min_distance = p_z_near / min_scale;
	error_scale = max_scale * p_lod_bias / float(p_projection.get_lod_multiplier());
	if (!orthogonal) {
		error_scale /= min_scale; // Distances are in the space of the cloud.
	}
}

void GaussianSplatView::grow(float p_distance) {
	for (float *plane : planes) {
		plane[3] += p_distance * Math::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
	}
}

uint32_t GaussianSplatStream::get_child_count(uint32_t p_chunk) const {
	uint32_t count = 0;
	for (uint32_t i = first_children[p_chunk]; i != NONE; i = next_siblings[i]) {
		count++;
	}
	return count;
}

void GaussianSplatStream::setup(const Ref<GaussianSplatFile> &p_file) {
	file = p_file;
	const LocalVector<Chunk> &chunks = file->get_chunks();
	first_children.resize(chunks.size());
	next_siblings.resize(chunks.size());
	slots.resize(chunks.size());
	details.resize(chunks.size());
	loaded_count = 0;
	root_count = 0;
	for (uint32_t i = 0; i < chunks.size(); i++) {
		first_children[i] = NONE;
		next_siblings[i] = NONE;
		slots[i] = NONE;
		details[i] = 0.0f;
	}
	for (uint32_t i = 0; i < chunks.size(); i++) {
		const uint32_t parent = chunks[i].parent;
		if (parent != RendererGaussianSplatStorage::NO_PARENT) {
			next_siblings[i] = first_children[parent];
			first_children[parent] = i;
		} else {
			root_count++;
		}
	}
}

void GaussianSplatStreamingJob::_find_groups(uint32_t p_stream) {
	const GaussianSplatStream *stream = streams[p_stream].ptr();
	const LocalVector<GaussianSplatStream::Chunk> &chunks = stream->get_chunks();
	ranks.resize(chunks.size());
	wanted.resize(chunks.size());
	errors.resize(chunks.size());
	planes.resize(chunks.size());
	for (uint32_t i = 0; i < chunks.size(); i++) {
		ranks[i] = 0.0f;
		wanted[i] = false;
	}

	constexpr uint8_t OUTSIDE = 1 << GaussianSplatView::PLANE_COUNT;
	for (const View &view : views) {
		if (view.stream != stream) {
			continue;
		}
		const float inv_max_error = 1.0f / MAX(view.max_error, 1e-6f);
		// Parents come after the chunks below them. Neither their error nor what they enclose is smaller, so they
		// always matter at least as much.
		for (uint32_t i = chunks.size(); i > 0; i--) {
			const uint32_t index = i - 1;
			const GaussianSplatStream::Chunk &chunk = chunks[index];
			const bool has_parent = chunk.parent != RendererGaussianSplatStorage::NO_PARENT;
			const uint8_t parent_planes = has_parent ? planes[chunk.parent] : GaussianSplatView::ALL_PLANES;
			uint8_t crossed_planes = OUTSIDE;
			if (parent_planes != OUTSIDE && !view.view.is_visible(chunk, parent_planes, crossed_planes)) {
				crossed_planes = OUTSIDE;
			}
			planes[index] = crossed_planes;
			const float error = view.view.get_error(chunk) * inv_max_error;
			errors[index] = has_parent ? MIN(error, errors[chunk.parent]) : error;
			ranks[index] = MAX(ranks[index], errors[index] * (crossed_planes == OUTSIDE ? OUTSIDE_WEIGHT : 1.0f));
			wanted[index] = wanted[index] || errors[index] > LOAD_START;
		}
	}

	for (uint32_t i = 0; i < chunks.size(); i++) {
		if (!stream->has_children(i)) {
			continue;
		}
		if (stream->are_children_loaded(i)) {
			replaceable_groups.push_back({ p_stream, i, stream->get_child_count(i), ranks[i] });
		} else if (wanted[i] && !stream->has_failed) {
			wanted_groups.push_back({ p_stream, i, stream->get_child_count(i), ranks[i] });
		}
	}
}

void GaussianSplatStreamingJob::plan() {
	unloaded_groups.clear();
	loaded_groups.clear();
	replaceable_groups.clear();
	wanted_groups.clear();
	for (uint32_t i = 0; i < streams.size(); i++) {
		_find_groups(i);
	}

	// From the ones that matter most, and with parents before the chunks below them.
	struct WantedOrder {
		bool operator()(const Group &p_a, const Group &p_b) const {
			if (p_a.rank != p_b.rank) {
				return p_a.rank > p_b.rank;
			}
			return p_a.stream != p_b.stream ? p_a.stream < p_b.stream : p_a.parent > p_b.parent;
		}
	};
	// The other way around, so the chunks below are always unloaded first.
	struct ReplaceableOrder {
		bool operator()(const Group &p_a, const Group &p_b) const { return WantedOrder()(p_b, p_a); }
	};
	wanted_groups.sort_custom<WantedOrder>();
	replaceable_groups.sort_custom<ReplaceableOrder>();

	uint32_t available = free_slots;
	uint32_t chunk_count = 0;
	uint32_t next_replaceable = 0;
	for (const Group &group : wanted_groups) {
		if (chunk_count > 0 && chunk_count + group.child_count > max_loaded_chunks) {
			break;
		}
		const uint32_t first_replaced = next_replaceable;
		uint32_t replaced_count = 0;
		while (available + replaced_count < group.child_count && next_replaceable < replaceable_groups.size() && replaceable_groups[next_replaceable].rank * REPLACE_RATIO < group.rank) {
			replaced_count += replaceable_groups[next_replaceable].child_count;
			next_replaceable++;
		}
		if (available + replaced_count < group.child_count) {
			break;
		}
		for (uint32_t i = first_replaced; i < next_replaceable; i++) {
			unloaded_groups.push_back(replaceable_groups[i]);
		}
		available += replaced_count - group.child_count;
		chunk_count += group.child_count;
		loaded_groups.push_back(group);
	}
}

const uint8_t *GaussianSplatStreamingJob::get_chunk_data(uint32_t p_stream, uint32_t p_chunk) const {
	uint32_t begin = 0;
	uint32_t end = loaded_chunks.size();
	while (begin < end) {
		const uint32_t middle = (begin + end) / 2;
		const LoadedChunk &chunk = loaded_chunks[middle];
		if (chunk.stream == p_stream && chunk.chunk == p_chunk) {
			return data.ptr() + chunk.data_offset;
		}
		if (chunk.stream < p_stream || (chunk.stream == p_stream && chunk.chunk < p_chunk)) {
			begin = middle + 1;
		} else {
			end = middle;
		}
	}
	return nullptr;
}

void GaussianSplatStreamingJob::read() {
	loaded_chunks.clear();
	failed_streams.clear();
	for (const Group &group : loaded_groups) {
		const GaussianSplatStream *stream = streams[group.stream].ptr();
		for (uint32_t i = stream->first_children[group.parent]; i != GaussianSplatStream::NONE; i = stream->next_siblings[i]) {
			loaded_chunks.push_back({ group.stream, i, 0 });
		}
	}
	struct ChunkOrder {
		bool operator()(const LoadedChunk &p_a, const LoadedChunk &p_b) const {
			return p_a.stream != p_b.stream ? p_a.stream < p_b.stream : p_a.chunk < p_b.chunk;
		}
	};
	loaded_chunks.sort_custom<ChunkOrder>();

	uint32_t size = 0;
	for (LoadedChunk &chunk : loaded_chunks) {
		chunk.data_offset = size;
		size += streams[chunk.stream]->file->get_chunks_size(chunk.chunk, 1);
	}
	data.resize(size);

	// Neighbors can be read at once.
	for (uint32_t first = 0; first < loaded_chunks.size();) {
		const uint32_t stream = loaded_chunks[first].stream;
		uint32_t end = first + 1;
		while (end < loaded_chunks.size() && loaded_chunks[end].stream == stream && loaded_chunks[end].chunk == loaded_chunks[end - 1].chunk + 1) {
			end++;
		}
		if (failed_streams.is_empty() || failed_streams[failed_streams.size() - 1] != stream) {
			GaussianSplatFile *file = streams[stream]->file.ptr();
			if (file->read_chunks(loaded_chunks[first].chunk, end - first, data.ptr() + loaded_chunks[first].data_offset) != OK) {
				failed_streams.push_back(stream);
				// The editor loads files again after replacing them, so that isn't an error.
				if (!file->is_replaced()) {
					ERR_PRINT(vformat("Can't read Gaussian splats from \"%s\". They will have less detail.", file->get_path()));
				}
			}
		}
		first = end;
	}
}

void GaussianSplatStreamingJob::clear() {
	streams.clear();
	views.clear();
	unloaded_groups.clear();
	loaded_groups.clear();
	loaded_chunks.clear();
	failed_streams.clear();
}
