/**************************************************************************/
/*  gaussian_splat_painter.h                                              */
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

#include "servers/rendering/storage/gaussian_splat_storage.h"

// Changes the color of Gaussian splats as if they were lit. This includes all of the spherical harmonics, so splats
// keep how they look from each direction.
class GaussianSplatPainter {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

public:
	// Takes linear light. The result is what can be stored, so it's never entirely black.
	static Vector3 get_tint(const Vector3 &p_light);
	static void paint(const Vector3 &p_tint, int p_sh_degree, PackedSplat &r_splat, uint32_t *r_sh);

	// Replaces a splat by several that are narrower along one of its axes, so that they can have different
	// colors. Together they look the same as before. The one in the center comes first.
	static constexpr int SPLIT_COUNT = 3;
	static constexpr float SPLIT_WIDTH = 0.55f;
	static void split(const PackedSplat &p_splat, int p_axis, PackedSplat (&r_splats)[SPLIT_COUNT]);
};
