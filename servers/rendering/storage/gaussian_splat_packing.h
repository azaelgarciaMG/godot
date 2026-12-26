/**************************************************************************/
/*  gaussian_splat_packing.h                                              */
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

#include "core/templates/local_vector.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

// Makes splats smaller for files. This isn't lossless, but the difference can't be seen.
//
// Each chunk is packed on its own, so that any of them can be read without the others. Its splats are close to each other,
// so everything is stored relative to the lowest value in the chunk, with only as many bits as the highest one needs. That
// results in about the same size as general-purpose compression of several chunks at once.
//
// A packed chunk has a header, the columns, and then the values of one column after the other.
class GaussianSplatPacking {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	// Errors of the position are the most visible ones, so it gets the most precision. What can be seen depends on the size
	// of the splats, so this is how many steps there are in the usual size of those in the chunk.
	static constexpr float POSITION_STEPS = 256.0f;
	static constexpr float MAX_POSITION_STEPS = 1 << 20; // In the whole chunk.
	static constexpr int SCALE_SHIFT = 4; // 1/64 of a power of two.
	static constexpr float COLOR_STEPS = 128.0f; // Colors are multiplied by 0.28, so this is less than half a step of 8 bits.
	static constexpr float MAX_COLOR = 32000.0f;
	static constexpr int SH_SCALE_SHIFT = 5;

	struct Header {
		float position[3] = {};
		float position_step = 0.0f;
	};
	static_assert(sizeof(Header) == 16);

	enum {
		COLUMN_POSITION = 0,
		COLUMN_ROTATION = 3,
		COLUMN_SCALE = 7,
		COLUMN_COLOR = 10, // Green, and the difference of the others from it.
		COLUMN_OPACITY = 13,
		COLUMN_SH_SCALE = 14,
		COLUMN_COUNT = 15,
	};
	static constexpr int MAX_BITS = 24;
	static constexpr int MAX_COLUMN_COUNT = COLUMN_COUNT + ((RendererGaussianSplatStorage::MAX_SH_DEGREE + 1) * (RendererGaussianSplatStorage::MAX_SH_DEGREE + 1) - 1) * 3;

	static int _get_sh_column_count(int p_sh_degree) { return ((p_sh_degree + 1) * (p_sh_degree + 1) - 1) * 3; }
	static float _get_usual_size(const PackedSplat *p_splats, uint32_t p_count);

public:
	// Adds to the data.
	static void pack_chunk(const PackedSplat *p_splats, const uint8_t *p_sh, uint32_t p_count, int p_sh_degree, LocalVector<uint8_t> &r_data);
	// Returns whether the data is valid.
	static bool unpack_chunk(const uint8_t *p_data, uint64_t p_size, uint32_t p_count, int p_sh_degree, PackedSplat *r_splats, uint8_t *r_sh);
};
