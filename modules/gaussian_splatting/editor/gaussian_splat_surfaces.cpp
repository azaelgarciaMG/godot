/**************************************************************************/
/*  gaussian_splat_surfaces.cpp                                           */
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

#include "gaussian_splat_surfaces.h"

template <typename F>
void GaussianSplatSurfaces::_for_each_triangle(const Vector3 &p_position, float p_distance, F p_function) const {
	struct Query {
		F &function;
		bool operator()(void *p_data) {
			function(uint32_t(reinterpret_cast<uintptr_t>(p_data)));
			return false; // Continue.
		}
	};
	Query query = { p_function };
	bvh.aabb_query(AABB(p_position, Vector3()).grow(p_distance), query);
}

void GaussianSplatSurfaces::add_triangles(const Vector<Vector3> &p_vertices, const AABB &p_bounds) {
	const AABB reach = p_bounds.grow(MAX_DISTANCE + PARALLEL_DISTANCE);
	const Vector3 *vertices = p_vertices.ptr();
	for (int64_t i = 0; i + 2 < p_vertices.size(); i += 3) {
		Triangle triangle;
		triangle.face = Face3(vertices[i], vertices[i + 1], vertices[i + 2]);
		const AABB aabb = triangle.face.get_aabb();
		if (!aabb.is_finite() || !aabb.intersects_inclusive(reach)) {
			continue;
		}
		triangle.center = (vertices[i] + vertices[i + 1] + vertices[i + 2]) / 3.0;
		// Front faces are clockwise.
		const Vector3 cross = (vertices[i + 2] - vertices[i]).cross(vertices[i + 1] - vertices[i]);
		triangle.area = cross.length() * 0.5f;
		triangle.normal = cross.normalized();
		if (triangle.normal.is_zero_approx()) {
			continue;
		}
		bvh.insert(aabb, reinterpret_cast<void *>(uintptr_t(triangles.size())));
		triangles.push_back(triangle);
	}
}

void GaussianSplatSurfaces::optimize() {
	bvh.optimize_top_down(16);
}

Vector3 GaussianSplatSurfaces::get_smooth_normal(uint32_t p_triangle) const {
	const Triangle &triangle = triangles[p_triangle];
	Vector3 sum;
	_for_each_triangle(triangle.center, SMOOTH_RADIUS * 2.0f, [&](uint32_t p_index) {
		const Triangle &other = triangles[p_index];
		const float similarity = MAX(float(triangle.normal.dot(other.normal)), 0.0f);
		const float distance_squared = triangle.center.distance_squared_to(other.center);
		sum += other.normal * (other.area * Math::exp(-distance_squared / (2.0f * SMOOTH_RADIUS * SMOOTH_RADIUS)) * Math::pow(similarity, 8.0f));
	});
	return sum.is_zero_approx() ? triangle.normal : sum.normalized();
}

void GaussianSplatSurfaces::set_normals(const LocalVector<Vector3> &p_normals) {
	ERR_FAIL_COND(p_normals.size() != triangles.size());
	for (uint32_t i = 0; i < triangles.size(); i++) {
		triangles[i].normal = p_normals[i];
	}
}

Vector3 GaussianSplatSurfaces::find_normal(const Vector3 &p_position, const Basis &p_deviation, float *r_distance) const {
	// Most splats are very close to a surface, so begin with a small distance.
	float closest = Math::INF;
	int32_t result = -1;
	for (float distance = MAX_DISTANCE / 8.0f; distance <= MAX_DISTANCE; distance *= 2.0f) {
		_for_each_triangle(p_position, distance, [&](uint32_t p_index) {
			const float triangle_distance = triangles[p_index].face.get_closest_point_to(p_position).distance_to(p_position);
			if (triangle_distance < closest) {
				closest = triangle_distance;
				result = p_index;
			}
		});
		if (closest <= distance) {
			break; // Otherwise there can be a closer one that wasn't tested.
		}
	}
	if (closest > MAX_DISTANCE) {
		return Vector3();
	}

	// Only flat splats say something about the surface.
	const Vector3 deviations(p_deviation.get_column(0).length(), p_deviation.get_column(1).length(), p_deviation.get_column(2).length());
	const int shortest = deviations.min_axis_index();
	const float middle = MIN(deviations[(shortest + 1) % 3], deviations[(shortest + 2) % 3]);
	const float flatness = middle > 0.0f ? CLAMP((0.7f - float(deviations[shortest]) / middle) / 0.4f, 0.0f, 1.0f) : 0.0f;
	const Vector3 axis = p_deviation.get_column(shortest).normalized();
	if (flatness > 0.0f && !axis.is_zero_approx()) {
		const float parallel_distance = PARALLEL_DISTANCE * flatness;
		float lowest_cost = Math::INF;
		_for_each_triangle(p_position, closest + parallel_distance, [&](uint32_t p_index) {
			const Triangle &triangle = triangles[p_index];
			const float cost = triangle.face.get_closest_point_to(p_position).distance_to(p_position) + parallel_distance * (1.0f - Math::abs(float(axis.dot(triangle.normal))));
			if (cost < lowest_cost) {
				lowest_cost = cost;
				result = p_index;
			}
		});
	}
	if (r_distance) {
		*r_distance = (p_position - triangles[result].face.get_closest_point_to(p_position)).dot(triangles[result].normal);
	}
	return triangles[result].normal;
}

Vector3 GaussianSplatSurfaces::find_opposite_normal(const Vector3 &p_position, const Vector3 &p_normal, float &r_distance) const {
	float closest = MAX_THICKNESS;
	int32_t result = -1;
	_for_each_triangle(p_position, MAX_THICKNESS, [&](uint32_t p_index) {
		if (triangles[p_index].normal.dot(p_normal) < -0.7) {
			const float distance = triangles[p_index].face.get_closest_point_to(p_position).distance_to(p_position);
			if (distance < closest) {
				closest = distance;
				result = p_index;
			}
		}
	});
	if (result == -1) {
		return Vector3();
	}
	r_distance = (p_position - triangles[result].face.get_closest_point_to(p_position)).dot(triangles[result].normal);
	return triangles[result].normal;
}
