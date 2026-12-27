/**************************************************************************/
/*  gaussian_splat_surfaces.h                                             */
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
#include "core/math/dynamic_bvh.h"
#include "core/math/face3.h"
#include "core/templates/local_vector.h"
#include "core/templates/vector.h"

// Finds out which direction the surface that a Gaussian splat lies on is facing.
//
// The shortest axis of a splat is too inaccurate for that, so this uses a mesh of the same capture. Such a mesh
// is a bit bumpy, so its normals are smoothed, but not across edges.
class GaussianSplatSurfaces {
	static constexpr float MAX_DISTANCE = 0.15f; // Splats farther away don't have a surface.
	static constexpr float SMOOTH_RADIUS = 0.03f; // Standard deviation.
	// How much farther away a surface can be if the splat is parallel to it, unlike the closest one. This
	// separates the sides of an edge.
	static constexpr float PARALLEL_DISTANCE = 0.04f;
	static constexpr float MAX_THICKNESS = 0.08f; // Of objects where splats can end up closer to the wrong side.

	struct Triangle {
		Face3 face;
		Vector3 center;
		Vector3 normal; // Null if it doesn't have an area.
		float area = 0.0f;
	};

	LocalVector<Triangle> triangles;
	mutable DynamicBVH bvh; // Queries don't change it, but they aren't const.

	template <typename F>
	void _for_each_triangle(const Vector3 &p_position, float p_distance, F p_function) const;

public:
	// Leaves out what is outside of the bounds.
	void add_triangles(const Vector<Vector3> &p_vertices, const AABB &p_bounds);
	// Makes looking for triangles faster, after adding all of them.
	void optimize();
	uint32_t get_triangle_count() const { return triangles.size(); }

	Vector3 get_smooth_normal(uint32_t p_triangle) const;
	void set_normals(const LocalVector<Vector3> &p_normals);

	// The columns of the basis are the axes of the splat, with the length of the standard deviation. Returns a
	// null vector if there is no surface. The distance is how far the splat is in front of it.
	Vector3 find_normal(const Vector3 &p_position, const Basis &p_deviation, float *r_distance = nullptr) const;
	// Looks for the other side of a thin object. Returns a null vector if there is none.
	Vector3 find_opposite_normal(const Vector3 &p_position, const Vector3 &p_normal, float &r_distance) const;
};
