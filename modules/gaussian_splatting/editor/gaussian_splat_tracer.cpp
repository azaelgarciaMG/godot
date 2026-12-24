/**************************************************************************/
/*  gaussian_splat_tracer.cpp                                             */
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

#include "gaussian_splat_tracer.h"

template <typename F>
void GaussianSplatTracer::_for_each_cell(const Level &p_level, uint32_t p_splat, F p_function) const {
	const Vector3 position = splats[p_splat].position - bounds.position;
	const Vector3 from = (position - extents[p_splat]) / p_level.cell_size;
	const Vector3 to = (position + extents[p_splat]) / p_level.cell_size;
	Vector3i first;
	Vector3i last;
	for (int i = 0; i < 3; i++) {
		if (to[i] < 0.0 || from[i] >= p_level.size[i]) {
			return;
		}
		first[i] = MAX(from[i], 0.0);
		last[i] = MIN(to[i], p_level.size[i] - 1.0);
	}
	for (int z = first.z; z <= last.z; z++) {
		for (int y = first.y; y <= last.y; y++) {
			for (int x = first.x; x <= last.x; x++) {
				p_function((z * p_level.size.y + y) * p_level.size.x + x);
			}
		}
	}
}

void GaussianSplatTracer::add_splat(const Vector3 &p_position, const Basis &p_deviation, float p_opacity) {
	if (p_opacity < MIN_TRANSMITTANCE) {
		return;
	}

	// Very flat splats would have an infinite inverse.
	const float min_deviation = MAX(p_deviation.get_column(0).length(), MAX(p_deviation.get_column(1).length(), p_deviation.get_column(2).length())) * 1e-3f;
	Splat splat;
	splat.position = p_position;
	Vector3 extent;
	for (int i = 0; i < 3; i++) {
		const Vector3 column = p_deviation.get_column(i);
		const float deviation = column.length();
		if (deviation <= 0.0f) {
			return;
		}
		splat.inv_deviation.rows[i] = column / (deviation * MAX(deviation, min_deviation));
		extent += column * column;
	}
	splat.opacity = p_opacity;
	splats.push_back(splat);
	extents.push_back(Vector3(Math::sqrt(extent.x), Math::sqrt(extent.y), Math::sqrt(extent.z)) * MAX_EXTENT);
}

void GaussianSplatTracer::build(const AABB &p_bounds, float p_cell_size) {
	bounds = p_bounds;

	float cell_size = p_cell_size;
	for (Level &level : levels) {
		level.cell_size = cell_size;
		for (int i = 0; i < 3; i++) {
			level.size[i] = MAX(int(Math::ceil(bounds.size[i] / cell_size)), 1);
		}
		cell_size *= LEVEL_SCALE;
	}

	// Splats that are close to each other should also be in memory, as rays go through all of them.
	struct SortedSplat {
		uint32_t cell = 0;
		uint32_t index = 0;
		bool operator<(const SortedSplat &p_other) const { return cell < p_other.cell; }
	};
	LocalVector<SortedSplat> order;
	order.resize(splats.size());
	for (uint32_t i = 0; i < splats.size(); i++) {
		const Vector3i cell = Vector3i((splats[i].position - bounds.position) / (p_cell_size * LEVEL_SCALE)).clampi(0, 1023);
		order[i].cell = (cell.z << 20) | (cell.y << 10) | cell.x;
		order[i].index = i;
	}
	order.sort();
	LocalVector<Splat> sorted_splats;
	LocalVector<Vector3> sorted_extents;
	sorted_splats.reserve(splats.size());
	sorted_extents.reserve(splats.size());
	for (const SortedSplat &sorted : order) {
		sorted_splats.push_back(splats[sorted.index]);
		sorted_extents.push_back(extents[sorted.index]);
	}
	splats = std::move(sorted_splats);
	extents = std::move(sorted_extents);

	for (uint32_t i = 0; i < splats.size(); i++) {
		const float size = extents[i][extents[i].max_axis_index()] * 2.0f;
		int level = 0;
		while (level < LEVELS - 1 && size > levels[level].cell_size * LEVEL_SCALE) {
			level++;
		}
		levels[level].splats.push_back(i);
	}

	for (Level &level : levels) {
		level.starts.resize_initialized(uint32_t(level.size.x * level.size.y * level.size.z) + 1);
		for (uint32_t splat : level.splats) {
			_for_each_cell(level, splat, [&](uint32_t p_cell) { level.starts[p_cell]++; });
		}
		uint32_t total = 0;
		for (uint32_t &start : level.starts) {
			total += start;
			start = total;
		}
		level.items.resize(total);
		// Going backwards turns the end of each cell into its start.
		for (uint32_t splat : level.splats) {
			_for_each_cell(level, splat, [&](uint32_t p_cell) { level.items[--level.starts[p_cell]] = splat; });
		}
		level.splats.reset();
	}
	extents.reset();
}

void GaussianSplatTracer::_trace(const Level &p_level, const Vector3 &p_from, const Vector3 &p_direction, float p_min, float p_max, float &r_transmittance) const {
	const Vector3 start = p_from + p_direction * p_min - bounds.position;
	Vector3i cell;
	Vector3i step;
	float next[3];
	float delta[3];
	for (int i = 0; i < 3; i++) {
		cell[i] = CLAMP(int(Math::floor(start[i] / p_level.cell_size)), 0, p_level.size[i] - 1);
		step[i] = p_direction[i] > 0.0 ? 1 : -1;
		if (Math::abs(p_direction[i]) < 1e-9) {
			next[i] = Math::INF;
			delta[i] = Math::INF;
		} else {
			next[i] = p_min + ((cell[i] + (step[i] > 0 ? 1 : 0)) * p_level.cell_size - start[i]) / p_direction[i];
			delta[i] = p_level.cell_size / Math::abs(p_direction[i]);
		}
	}

	float from = p_min;
	while (true) {
		const int axis = next[0] < next[1] ? (next[0] < next[2] ? 0 : 2) : (next[1] < next[2] ? 1 : 2);
		const float to = MIN(next[axis], p_max);

		const uint32_t index = (cell.z * p_level.size.y + cell.y) * p_level.size.x + cell.x;
		for (uint32_t i = p_level.starts[index]; i < p_level.starts[index + 1]; i++) {
			const Splat &splat = splats[p_level.items[i]];
			const Vector3 offset = splat.inv_deviation.xform(p_from - splat.position);
			const Vector3 direction = splat.inv_deviation.xform(p_direction);
			// Splats are in several cells, but only count in the one where the ray is closest to the center.
			const float closest = -offset.dot(direction) / direction.length_squared();
			if (closest < from || closest >= to) {
				continue;
			}
			const float distance_squared = (offset + direction * closest).length_squared();
			if (distance_squared < MAX_EXTENT * MAX_EXTENT) {
				r_transmittance *= 1.0f - splat.opacity * Math::exp(-0.5f * distance_squared);
			}
		}

		if (next[axis] >= p_max || r_transmittance < MIN_TRANSMITTANCE) {
			return;
		}
		from = to;
		next[axis] += delta[axis];
		cell[axis] += step[axis];
		if (cell[axis] < 0 || cell[axis] >= p_level.size[axis]) {
			return;
		}
	}
}

float GaussianSplatTracer::get_transmittance(const Vector3 &p_from, const Vector3 &p_direction, float p_min, float p_max) const {
	// Only the part inside of the bounds.
	float min = p_min;
	float max = p_max;
	for (int i = 0; i < 3; i++) {
		const float from = bounds.position[i] - p_from[i];
		const float to = from + bounds.size[i];
		if (Math::abs(p_direction[i]) < 1e-9) {
			if (from > 0.0f || to < 0.0f) {
				return 1.0f;
			}
			continue;
		}
		const float a = from / p_direction[i];
		const float b = to / p_direction[i];
		min = MAX(min, MIN(a, b));
		max = MIN(max, MAX(a, b));
	}

	float transmittance = 1.0f;
	for (const Level &level : levels) {
		if (min >= max || transmittance < MIN_TRANSMITTANCE) {
			break;
		}
		if (!level.items.is_empty()) {
			_trace(level, p_from, p_direction, min, max, transmittance);
		}
	}
	return transmittance < MIN_TRANSMITTANCE ? 0.0f : transmittance;
}
