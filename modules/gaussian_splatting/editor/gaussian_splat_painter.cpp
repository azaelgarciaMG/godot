/**************************************************************************/
/*  gaussian_splat_painter.cpp                                            */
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

#include "gaussian_splat_painter.h"

using Storage = RendererGaussianSplatStorage;

Vector3 GaussianSplatPainter::get_tint(const Vector3 &p_light) {
	Vector3 tint;
	for (int i = 0; i < 3; i++) {
		tint[i] = Math::pow(MAX(float(p_light[i]), 0.0f), 1.0f / 2.4f);
	}
	return Storage::unpack_tint(Storage::pack_tint(tint));
}

void GaussianSplatPainter::paint(const Vector3 &p_tint, int p_sh_degree, PackedSplat &r_splat, uint32_t *r_sh) {
	for (int i = 0; i < 3; i++) {
		r_splat.color[i] = Math::make_half_float(Storage::apply_tint(Math::half_to_float(r_splat.color[i]), p_tint[i]));
	}

	// The other coefficients are relative to the largest one, which can be another one now.
	const int coefficient_count = ((p_sh_degree + 1) * (p_sh_degree + 1) - 1) * 3;
	float coefficients[((Storage::MAX_SH_DEGREE + 1) * (Storage::MAX_SH_DEGREE + 1) - 1) * 3];
	const float old_scale = Math::half_to_float(r_splat.sh_scale) / Storage::SH_QUANTIZED_MAX;
	float scale = 0.0f;
	for (int i = 0; i < coefficient_count; i++) {
		coefficients[i] = (int((r_sh[i / 8] >> (i % 8 * 4)) & 15) - Storage::SH_QUANTIZED_MAX) * old_scale * p_tint[i % 3];
		scale = MAX(scale, Math::abs(coefficients[i]));
		if (i % 8 == 7 || i == coefficient_count - 1) {
			r_sh[i / 8] = 0;
		}
	}
	r_splat.sh_scale = Math::make_half_float(scale);
	for (int i = 0; i < coefficient_count; i++) {
		r_sh[i / 8] |= Storage::pack_sh_coefficient(coefficients[i], scale) << (i % 8 * 4);
	}
}

void GaussianSplatPainter::split(const PackedSplat &p_splat, int p_axis, PackedSplat (&r_splats)[SPLIT_COUNT]) {
	// Opacities don't add up when blending, so how to split a splat depends on its own opacity. These were found by
	// minimizing the difference seen from the side, while keeping the total opacity. It's at most 0.06 for opaque
	// splats, and 0.02 for half of the opacity. More and narrower splats would be a bit closer, but they cover more
	// pixels in total, which makes them slower to render. Each row is for a tenth of opacity more, and has:
	// - Distance of the outer ones to the center, relative to the standard deviation.
	// - Opacity of the center and outer ones, relative to the original one.
	// - Width along the other axes, relative to the original one. Overlapping splats are more opaque at the edges.
	static constexpr float TABLE[11][4] = {
		{ 1.0818f, 0.9072f, 0.4402f, 1.0153f },
		{ 1.0716f, 0.9128f, 0.4468f, 1.0128f },
		{ 1.0592f, 0.9191f, 0.4552f, 1.0096f },
		{ 1.0461f, 0.9266f, 0.4644f, 1.0058f },
		{ 1.0312f, 0.9344f, 0.4743f, 1.0025f },
		{ 1.0147f, 0.9425f, 0.4857f, 0.9989f },
		{ 0.9971f, 0.9519f, 0.4986f, 0.9949f },
		{ 0.9793f, 0.9669f, 0.5119f, 0.9866f },
		{ 0.9585f, 0.9846f, 0.5277f, 0.9779f },
		{ 0.9474f, 1.0000f, 0.5427f, 0.9690f },
		{ 0.8804f, 1.0000f, 0.5887f, 0.9736f },
	};

	const float opacity = p_splat.opacity / 65535.0f;
	const int row = MIN(int(opacity * 10.0f), 9);
	float values[4];
	for (int i = 0; i < 4; i++) {
		values[i] = Math::lerp(TABLE[row][i], TABLE[row + 1][i], opacity * 10.0f - row);
	}

	const float scale = Storage::unpack_scale(p_splat.scale[p_axis]);
	const Vector3 axis = Basis(Storage::unpack_rotation(p_splat.rotation)).get_column(p_axis) * scale;
	for (int i = 0; i < SPLIT_COUNT; i++) {
		const float offset = i == 0 ? 0.0f : (i == 1 ? values[0] : -values[0]);
		r_splats[i] = p_splat;
		for (int j = 0; j < 3; j++) {
			r_splats[i].position[j] += axis[j] * offset;
			r_splats[i].scale[j] = Storage::pack_scale(Storage::unpack_scale(p_splat.scale[j]) * (j == p_axis ? SPLIT_WIDTH : values[3]));
		}
		r_splats[i].opacity = uint16_t(Math::round(MIN(opacity * values[i == 0 ? 1 : 2], 1.0f) * 65535.0f));
	}
}
