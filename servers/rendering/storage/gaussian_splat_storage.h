/**************************************************************************/
/*  gaussian_splat_storage.h                                              */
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
#include "core/math/transform_3d.h"
#include "core/templates/paged_array.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"

// Storage for 3D Gaussian splat clouds.
//
// This base class doubles as the implementation for rendering backends without splat support, which
// hand out null RIDs and ignore everything else. Only the RD backend overrides it.
class RendererGaussianSplatStorage {
public:
	// Memory layout of one splat, shared by the resource that packs it and the shader that reads it.
	struct PackedSplat {
		float position[3];
		float opacity;
		float rotation[4]; // Quaternion, XYZW.
		float scale[3]; // Standard deviation along each local axis.
		float pad;
	};
	static_assert(sizeof(PackedSplat) == 48);

	static constexpr int MAX_SH_DEGREE = 3;

	// Spherical harmonics are half floats, RGB interleaved, starting at the constant term. Each splat
	// is padded to a whole number of 32-bit words.
	static constexpr uint32_t get_sh_stride(int p_sh_degree) {
		return ((p_sh_degree + 1) * (p_sh_degree + 1) * 3 + 1) / 2 * sizeof(uint32_t);
	}

	virtual RID gaussian_splat_allocate() { return RID(); }
	virtual void gaussian_splat_initialize(RID p_rid) {}
	virtual void gaussian_splat_free(RID p_rid) {}

	virtual void gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb) {}
	virtual AABB gaussian_splat_get_aabb(RID p_gaussian_splat) const { return AABB(); }

	virtual RID gaussian_splat_instance_create(RID p_gaussian_splat) { return RID(); }
	virtual void gaussian_splat_instance_free(RID p_instance) {}
	virtual void gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform) {}

	// Instances that survived culling for the view about to be rendered. Set right before the scene is
	// rendered and cleared right after, so the scene renderer interface doesn't need to know about splats.
	virtual void set_visible_instances(const PagedArray<RID> *p_instances) {}

	virtual ~RendererGaussianSplatStorage() {}
};
