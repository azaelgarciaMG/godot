/**************************************************************************/
/*  gaussian_splat_lod.cpp                                                */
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

#include "gaussian_splat_lod.h"

#include "core/math/quaternion.h"
#include "core/object/worker_thread_pool.h"

using Storage = RendererGaussianSplatStorage;

GaussianSplatLOD::Cluster GaussianSplatLOD::Cluster::from_splat(const PackedSplat &p_splat) {
	Cluster cluster;
	const Basis rotation(Storage::unpack_rotation(p_splat.rotation));
	float scale[3];
	for (int i = 0; i < 3; i++) {
		cluster.position[i] = p_splat.position[i];
		cluster.color[i] = Math::half_to_float(p_splat.color[i]);
		cluster.visible_color[i] = cluster.color[i];
		scale[i] = Storage::unpack_scale(p_splat.scale[i]);
	}
	constexpr int axes[6][2] = { { 0, 0 }, { 1, 1 }, { 2, 2 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };
	for (int i = 0; i < 6; i++) {
		for (int j = 0; j < 3; j++) {
			cluster.covariance[i] += rotation.rows[axes[i][0]][j] * rotation.rows[axes[i][1]][j] * scale[j] * scale[j];
		}
	}
	cluster.opacity = p_splat.opacity / 65535.0f;
	const float shortest = MIN(scale[0], MIN(scale[1], scale[2]));
	cluster.mass = MAX(cluster.opacity * scale[0] * scale[1] * scale[2] / MAX(shortest, 1e-20f), 1e-20f);
	return cluster;
}

GaussianSplatLOD::PackedSplat GaussianSplatLOD::Cluster::to_splat() const {
	Basis matrix(covariance[0], covariance[3], covariance[4], covariance[3], covariance[1], covariance[5], covariance[4], covariance[5], covariance[2]);
	// Tiny values are lost when looking for the axes otherwise.
	const float trace = MAX(covariance[0] + covariance[1] + covariance[2], 1e-20f);
	for (int i = 0; i < 3; i++) {
		matrix.rows[i] /= trace;
	}
	Basis rotation = matrix.diagonalize().transposed();
	if (rotation.determinant() < 0.0) {
		rotation.set_column(2, -rotation.get_column(2));
	}
	float scale[3];
	for (int i = 0; i < 3; i++) {
		scale[i] = Math::sqrt(MAX(float(matrix.rows[i][i]), 1e-10f) * trace);
	}

	// Splats next to each other cover more than a single one with the same opacity, so make up for it with the size.
	const float area = scale[0] * scale[1] * scale[2] / MIN(scale[0], MIN(scale[1], scale[2]));
	const float new_opacity = MIN(mass / area, opacity);
	const float growth = CLAMP(Math::sqrt(mass / (area * MAX(new_opacity, 1e-6f))), 1.0f, 1.25f);

	PackedSplat splat = {};
	for (int i = 0; i < 3; i++) {
		splat.position[i] = position[i];
		splat.scale[i] = Storage::pack_scale(scale[i] * growth);
		splat.color[i] = Math::make_half_float(color[i]);
	}
	splat.rotation = Storage::pack_rotation(rotation.get_rotation_quaternion());
	splat.opacity = uint16_t(Math::round(CLAMP(new_opacity, 0.0f, 1.0f) * 65535.0f));
	return splat;
}

void GaussianSplatLOD::Cluster::merge(const Cluster &p_other) {
	const float weight = p_other.mass / (mass + p_other.mass);
	float offset[3];
	float distance_squared = 0.0f;
	for (int i = 0; i < 3; i++) {
		offset[i] = p_other.position[i] - position[i];
		distance_squared += offset[i] * offset[i];
	}
	const float spread = weight * (1.0f - weight);
	const float products[6] = { offset[0] * offset[0], offset[1] * offset[1], offset[2] * offset[2], offset[0] * offset[1], offset[0] * offset[2], offset[1] * offset[2] };
	for (int i = 0; i < 6; i++) {
		covariance[i] = Math::lerp(covariance[i], p_other.covariance[i], weight) + products[i] * spread;
	}
	for (int i = 0; i < 3; i++) {
		position[i] += offset[i] * weight;
		color[i] = Math::lerp(color[i], p_other.color[i], weight);
		visible_color[i] = Math::lerp(visible_color[i], p_other.visible_color[i], weight);
	}
	variance = Math::lerp(variance, p_other.variance, weight) + distance_squared * spread;
	opacity = 1.0f - (1.0f - opacity) * (1.0f - p_other.opacity);
	mass += p_other.mass;
}

float GaussianSplatLOD::Cluster::get_cost(const Cluster &p_other) const {
	float distance = 0.0f;
	float color_distance = 0.0f;
	float shape_distance = 0.0f;
	for (int i = 0; i < 3; i++) {
		const float offset = position[i] - p_other.position[i];
		distance += offset * offset;
		const float color_offset = visible_color[i] - p_other.visible_color[i];
		color_distance += color_offset * color_offset;
		const float same_axis = covariance[i] - p_other.covariance[i];
		const float other_axes = covariance[i + 3] - p_other.covariance[i + 3];
		shape_distance += same_axis * same_axis + 2.0f * other_axes * other_axes;
	}
	const float size_squared = MIN(covariance[0] + covariance[1] + covariance[2], p_other.covariance[0] + p_other.covariance[1] + p_other.covariance[2]);
	distance += SHAPE_WEIGHT * Math::sqrt(shape_distance) + COLOR_WEIGHT * size_squared * color_distance;
	return distance * (mass * p_other.mass / (mass + p_other.mass));
}

static uint64_t _spread_bits(uint64_t p_value) {
	p_value &= 0xFFFFF;
	p_value = (p_value | (p_value << 32)) & 0x1F00000000FFFFULL;
	p_value = (p_value | (p_value << 16)) & 0x1F0000FF0000FFULL;
	p_value = (p_value | (p_value << 8)) & 0x100F00F00F00F00FULL;
	p_value = (p_value | (p_value << 4)) & 0x10C30C30C30C30C3ULL;
	return (p_value | (p_value << 2)) & 0x1249249249249249ULL;
}

void GaussianSplatLOD::_sort(const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_paint, uint32_t p_count) {
	const PackedSplat *source = reinterpret_cast<const PackedSplat *>(p_splats.ptr());

	AABB bounds;
	LocalVector<uint16_t> sizes; // Logarithmic.
	sizes.resize(p_count);
	for (uint32_t i = 0; i < p_count; i++) {
		const Vector3 position(source[i].position[0], source[i].position[1], source[i].position[2]);
		if (i == 0) {
			bounds.position = position;
		} else {
			bounds.expand_to(position);
		}
		sizes[i] = MAX(source[i].scale[0], MAX(source[i].scale[1], source[i].scale[2]));
	}
	LocalVector<uint16_t> sorted_sizes(sizes);
	SortArray<uint16_t> size_sorter;
	size_sorter.nth_element(0, p_count, p_count / 2, sorted_sizes.ptr());
	const float usual_size = Storage::unpack_scale(sorted_sizes[p_count / 2]);

	LocalVector<SortedSplat> order;
	order.resize(p_count);
	const Vector3 to_grid = Vector3(1048575.0, 1048575.0, 1048575.0) / bounds.size.maxf(1e-6);
	const float cell_scale = MIN(to_grid.x, MIN(to_grid.y, to_grid.z)); // The same for all axes, so that chunks aren't stretched.
	for (uint32_t i = 0; i < p_count; i++) {
		const float size = Storage::unpack_scale(sizes[i]) / usual_size;
		const uint64_t size_class = size > LARGE_SPLAT * LARGE_SPLAT ? 2 : (size > LARGE_SPLAT ? 1 : 0);
		order[i].key = size_class << 60;
		for (int j = 0; j < 3; j++) {
			order[i].key |= _spread_bits(uint64_t((source[i].position[j] - bounds.position[j]) * cell_scale)) << j;
		}
		order[i].index = i;
	}
	order.sort();

	for (uint32_t i = 0; i < p_count; i++) {
		splats_write[i] = source[order[i].index];
		memcpy(sh_write + uint64_t(i) * sh_stride, p_sh.ptr() + uint64_t(order[i].index) * sh_stride, sh_stride);
		if (paint_write) {
			paint_write[i] = reinterpret_cast<const PackedPaint *>(p_paint.ptr())[order[i].index];
		}
	}
}

void GaussianSplatLOD::_find_bounds(uint32_t p_index, void *p_userdata) {
	Chunk &chunk = chunks[first_chunk + p_index];
	AABB aabb = Storage::get_splat_aabb(splats_write[chunk.first_splat]);
	for (uint32_t i = 1; i < chunk.splat_count; i++) {
		aabb.merge_with(Storage::get_splat_aabb(splats_write[chunk.first_splat + i]));
	}
	chunk.set_aabb(aabb);
}

void GaussianSplatLOD::_merge_chunks(uint32_t p_index, void *p_userdata) {
	const uint32_t chunk_index = first_chunk + p_index;
	Chunk &chunk = chunks[chunk_index];

	struct MergedSplat {
		Cluster cluster;
		float coefficients[MAX_COEFFICIENTS];
		Vector3 tint;
		Vector3 normal; // Shorter if they were different.
	};
	LocalVector<MergedSplat> merged;
	merged.reserve(CHUNK_SPLATS * 2);
	for (uint32_t i = 0; i < 2; i++) {
		const Chunk &child = chunks[children[chunk_index].chunks[i]];
		for (uint32_t j = child.first_splat; j < child.first_splat + child.splat_count; j++) {
			MergedSplat splat;
			splat.cluster = Cluster::from_splat(splats_write[j]);
			splat.cluster.variance = variances[j];
			const float sh_scale = Math::half_to_float(splats_write[j].sh_scale);
			for (int k = 0; k < coefficient_count; k++) {
				uint32_t word;
				memcpy(&word, sh_write + uint64_t(j) * sh_stride + k / 8 * sizeof(uint32_t), sizeof(uint32_t));
				splat.coefficients[k] = (int((word >> (k % 8 * 4)) & 15) - Storage::SH_QUANTIZED_MAX) * sh_scale / Storage::SH_QUANTIZED_MAX;
			}
			if (paint_write) {
				splat.tint = Storage::unpack_tint(paint_write[j].tint);
				splat.normal = Storage::unpack_normal(paint_write[j].normal);
				for (int k = 0; k < 3; k++) {
					const float original_color = Storage::remove_tint(splat.cluster.color[k], splat.tint[k]);
					splat.cluster.visible_color[k] = Math::lerp(splat.cluster.color[k], original_color, ORIGINAL_COLOR_WEIGHT);
				}
			}
			merged.push_back(splat);
		}
	}

	// Merge the two splats that are the best match, until few enough are left.
	const uint32_t count = merged.size();
	uint32_t closest[CHUNK_SPLATS * 2] = {};
	float costs[CHUNK_SPLATS * 2];
	bool removed[CHUNK_SPLATS * 2] = {};
	const auto find_closest = [&](uint32_t p_splat) {
		costs[p_splat] = Math::INF;
		closest[p_splat] = p_splat;
		for (uint32_t i = 0; i < count; i++) {
			if (i != p_splat && !removed[i]) {
				const float cost = merged[p_splat].cluster.get_cost(merged[i].cluster);
				if (cost < costs[p_splat]) {
					costs[p_splat] = cost;
					closest[p_splat] = i;
				}
			}
		}
	};
	if (count > chunk.splat_count) {
		for (uint32_t i = 0; i < count; i++) {
			find_closest(i);
		}
	}
	for (uint32_t remaining = count; remaining > chunk.splat_count; remaining--) {
		uint32_t best = 0;
		float best_cost = Math::INF;
		for (uint32_t i = 0; i < count; i++) {
			if (!removed[i] && costs[i] <= best_cost) {
				best = i;
				best_cost = costs[i];
			}
		}
		const uint32_t other = closest[best];
		ERR_FAIL_COND(other == best);
		const float weight = merged[other].cluster.mass / (merged[best].cluster.mass + merged[other].cluster.mass);
		merged[best].cluster.merge(merged[other].cluster);
		for (int i = 0; i < coefficient_count; i++) {
			merged[best].coefficients[i] = Math::lerp(merged[best].coefficients[i], merged[other].coefficients[i], weight);
		}
		merged[best].tint = merged[best].tint.lerp(merged[other].tint, weight);
		merged[best].normal = merged[best].normal.lerp(merged[other].normal, weight);
		removed[other] = true;
		find_closest(best);
		for (uint32_t i = 0; i < count; i++) {
			if (!removed[i] && i != best && (closest[i] == best || closest[i] == other)) {
				find_closest(i);
			}
		}
	}

	uint32_t target = chunk.first_splat;
	float variance_sum = 0.0f;
	float mass_sum = 0.0f;
	float color_sum[3] = {};
	float color_square_sum = 0.0f;
	for (uint32_t i = 0; i < count; i++) {
		if (removed[i]) {
			continue;
		}
		PackedSplat splat = merged[i].cluster.to_splat();
		float sh_scale = 0.0f;
		for (int j = 0; j < coefficient_count; j++) {
			sh_scale = MAX(sh_scale, Math::abs(merged[i].coefficients[j]));
		}
		splat.sh_scale = Math::make_half_float(sh_scale);
		for (int word_start = 0; word_start < coefficient_count; word_start += 8) {
			uint32_t word = 0;
			for (int j = word_start; j < MIN(word_start + 8, coefficient_count); j++) {
				word |= Storage::pack_sh_coefficient(merged[i].coefficients[j], sh_scale) << ((j - word_start) * 4);
			}
			memcpy(sh_write + uint64_t(target) * sh_stride + word_start / 2, &word, sizeof(uint32_t));
		}
		splats_write[target] = splat;
		if (paint_write) {
			paint_write[target].tint = Storage::pack_tint(merged[i].tint);
			paint_write[target].normal = merged[i].normal.length() > MIN_NORMAL_LENGTH ? Storage::pack_normal(merged[i].normal.normalized()) : 0;
		}
		variances[target] = merged[i].cluster.variance;
		variance_sum += merged[i].cluster.variance * merged[i].cluster.mass;
		mass_sum += merged[i].cluster.mass;
		for (int j = 0; j < 3; j++) {
			const float color = merged[i].cluster.visible_color[j];
			color_sum[j] += color * merged[i].cluster.mass;
			color_square_sum += color * color * merged[i].cluster.mass;
		}
		target++;
	}

	_find_bounds(p_index, nullptr);
	AABB aabb = chunk.get_aabb();
	// Splats that are a bit off are easy to see at the edges of objects, but not on a plain wall.
	mass_sum = MAX(mass_sum, 1e-20f);
	float color_variance = color_square_sum / mass_sum;
	for (float color : color_sum) {
		color_variance -= (color / mass_sum) * (color / mass_sum);
	}
	const float contrast = Math::sqrt(MAX(color_variance, 0.0f) / 3.0f);
	chunk.error = Math::sqrt(variance_sum / mass_sum) * CLAMP(contrast / (paint_write ? USUAL_BAKED_CONTRAST : USUAL_CONTRAST), MIN_CONTRAST_FACTOR, MAX_CONTRAST_FACTOR);
	for (uint32_t i = 0; i < 2; i++) {
		const Chunk &child = chunks[children[chunk_index].chunks[i]];
		aabb.merge_with(child.get_aabb());
		chunk.error = MAX(chunk.error, child.error);
	}
	chunk.set_aabb(aabb);
}

Error GaussianSplatLOD::build(const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, int p_sh_degree, const Vector<uint8_t> &p_paint) {
	sh_degree = p_sh_degree;
	sh_stride = Storage::get_sh_stride(sh_degree);
	coefficient_count = ((sh_degree + 1) * (sh_degree + 1) - 1) * 3;
	const uint32_t count = p_splats.size() / sizeof(PackedSplat);
	ERR_FAIL_COND_V(count == 0 || uint64_t(p_sh.size()) != uint64_t(count) * sh_stride, ERR_INVALID_DATA);
	ERR_FAIL_COND_V(!p_paint.is_empty() && uint64_t(p_paint.size()) != uint64_t(count) * sizeof(PackedPaint), ERR_INVALID_DATA);

	// The number of chunks and splats of each level is known in advance.
	chunks.clear();
	children.clear();
	uint32_t total = 0;
	for (uint32_t first = 0; first < count; first += CHUNK_SPLATS) {
		Chunk chunk = {};
		chunk.first_splat = first;
		chunk.splat_count = MIN(CHUNK_SPLATS, count - first);
		chunk.parent = Storage::NO_PARENT;
		chunks.push_back(chunk);
		children.push_back(Children());
		total += chunk.splat_count;
	}
	LocalVector<uint32_t> level_starts;
	level_starts.push_back(0);
	uint32_t level_first = 0;
	uint32_t orphan = Storage::NO_PARENT; // Without a partner in its level.
	while (true) {
		LocalVector<uint32_t> level;
		for (uint32_t i = level_first; i < chunks.size(); i++) {
			level.push_back(i);
		}
		if (orphan != Storage::NO_PARENT) {
			level.push_back(orphan);
			orphan = Storage::NO_PARENT;
		}
		if (level.size() == 1) {
			break;
		}
		if (level.size() % 2 == 1) {
			orphan = level[level.size() - 1];
		}
		level_first = chunks.size();
		level_starts.push_back(level_first);
		for (uint32_t i = 0; i + 1 < level.size(); i += 2) {
			Chunk chunk = {};
			chunk.first_splat = total;
			chunk.splat_count = MIN(CHUNK_SPLATS, chunks[level[i]].splat_count + chunks[level[i + 1]].splat_count);
			chunk.parent = Storage::NO_PARENT;
			total += chunk.splat_count;
			Children pair;
			for (uint32_t j = 0; j < 2; j++) {
				pair.chunks[j] = level[i + j];
				chunks[level[i + j]].parent = chunks.size();
			}
			children.push_back(pair);
			chunks.push_back(chunk);
		}
	}

	splats = Vector<uint8_t>();
	sh = Vector<uint8_t>();
	paint = Vector<uint8_t>();
	ERR_FAIL_COND_V(splats.resize(uint64_t(total) * sizeof(PackedSplat)) != OK, ERR_OUT_OF_MEMORY);
	ERR_FAIL_COND_V(sh.resize_initialized(uint64_t(total) * sh_stride) != OK, ERR_OUT_OF_MEMORY);
	splats_write = reinterpret_cast<PackedSplat *>(splats.ptrw());
	sh_write = sh.ptrw();
	paint_write = nullptr;
	if (!p_paint.is_empty()) {
		ERR_FAIL_COND_V(paint.resize(uint64_t(total) * sizeof(PackedPaint)) != OK, ERR_OUT_OF_MEMORY);
		paint_write = reinterpret_cast<PackedPaint *>(paint.ptrw());
	}
	variances.clear();
	variances.resize_initialized(total);

	_sort(p_splats, p_sh, p_paint, count);
	level_starts.push_back(chunks.size());
	for (uint32_t i = 0; i + 1 < level_starts.size(); i++) {
		first_chunk = level_starts[i];
		WorkerThreadPool::GroupID group = WorkerThreadPool::get_singleton()->add_template_group_task(this, i == 0 ? &GaussianSplatLOD::_find_bounds : &GaussianSplatLOD::_merge_chunks, (void *)nullptr, level_starts[i + 1] - first_chunk, -1, true, SNAME("GaussianSplatLOD"));
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
	}
	return OK;
}

Vector<uint8_t> GaussianSplatLOD::get_chunks() const {
	Vector<uint8_t> packed;
	packed.resize(chunks.size() * sizeof(Chunk));
	memcpy(packed.ptrw(), chunks.ptr(), packed.size());
	return packed;
}
