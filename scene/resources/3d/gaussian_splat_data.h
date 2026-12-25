/**************************************************************************/
/*  gaussian_splat_data.h                                                 */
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

#include "core/io/resource.h"
#include "core/math/aabb.h"

class GaussianSplatData : public Resource {
	GDCLASS(GaussianSplatData, Resource);

	RID gaussian_splat;

	int splat_count = 0;
	int sh_degree = 0;
	AABB aabb;
	Vector<uint8_t> splats;
	Vector<uint8_t> sh;
	Vector<uint8_t> chunks;
	Vector<uint8_t> paint;
	Dictionary bake_settings;
	mutable uint32_t splats_hash = 0; // Calculated when needed.

	void _set_data(const Dictionary &p_data);
	Dictionary _get_data() const;

protected:
	static void _bind_methods();

public:
	// Takes data packed as described in `RendererGaussianSplatStorage`. With chunks, there can be more splats after
	// the original ones, for lower levels of detail. With paint, the colors already include baked light.
	Error set_packed_data(int p_splat_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks = Vector<uint8_t>(), const Vector<uint8_t> &p_paint = Vector<uint8_t>());
	const Vector<uint8_t> &get_packed_splats() const { return splats; }
	const Vector<uint8_t> &get_packed_sh() const { return sh; }
	const Vector<uint8_t> &get_packed_chunks() const { return chunks; }
	const Vector<uint8_t> &get_packed_paint() const { return paint; }
	int get_packed_splat_count() const; // Includes the lower levels of detail.

	// Identifies the splats, to detect data that was made for others. It's never 0.
	uint32_t get_splats_hash() const;

	int get_splat_count() const { return splat_count; }
	int get_sh_degree() const { return sh_degree; }
	AABB get_aabb() const { return aabb; }
	bool has_baked_light() const { return !paint.is_empty(); }

	// How light was baked, to know when it's outdated and to bake it again. See `GaussianSplat3D`.
	void set_bake_settings(const Dictionary &p_settings);
	Dictionary get_bake_settings() const { return bake_settings; }

	virtual RID get_rid() const override { return gaussian_splat; }

	GaussianSplatData();
	~GaussianSplatData();
};
