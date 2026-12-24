/**************************************************************************/
/*  gaussian_splat_tracer.h                                               */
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

#include "core/math/aabb.h"
#include "core/math/basis.h"
#include "core/math/vector3i.h"
#include "core/templates/local_vector.h"

// Finds out how much light Gaussian splats let through between two points.
//
// Splats are listed in the cells of a grid that they overlap. Sizes vary a lot, so there are several grids
// with increasingly large cells, and each splat is only in one of them.
class GaussianSplatTracer {
	static constexpr int LEVELS = 4;
	static constexpr int LEVEL_SCALE = 4;
	static constexpr float MAX_EXTENT = 3.0f; // In standard deviations.
	static constexpr float MIN_TRANSMITTANCE = 0.01f; // Counts as nothing.

	struct Splat {
		Vector3 position;
		Basis inv_deviation; // To a space where the splat has a deviation of 1 in all directions.
		float opacity = 0.0f;
	};

	struct Level {
		float cell_size = 0.0f;
		Vector3i size;
		LocalVector<uint32_t> starts; // First item of each cell, and the end of the last one.
		LocalVector<uint32_t> items;
		LocalVector<uint32_t> splats; // Only used to build it.
	};

	AABB bounds;
	LocalVector<Splat> splats;
	LocalVector<Vector3> extents; // Only used to build the grids.
	Level levels[LEVELS];

	template <typename F>
	void _for_each_cell(const Level &p_level, uint32_t p_splat, F p_function) const;
	void _trace(const Level &p_level, const Vector3 &p_from, const Vector3 &p_direction, float p_min, float p_max, float &r_transmittance) const;

public:
	// The columns of the basis are the axes of the splat, with the length of the standard deviation.
	void add_splat(const Vector3 &p_position, const Basis &p_deviation, float p_opacity);
	// Leaves out what is outside of the bounds.
	void build(const AABB &p_bounds, float p_cell_size);

	bool is_empty() const { return splats.is_empty(); }
	float get_transmittance(const Vector3 &p_from, const Vector3 &p_direction, float p_min, float p_max) const;
};
