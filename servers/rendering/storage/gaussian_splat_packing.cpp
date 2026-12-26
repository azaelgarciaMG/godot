/**************************************************************************/
/*  gaussian_splat_packing.cpp                                            */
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

#include "gaussian_splat_packing.h"

#include "core/io/marshalls.h"

// The middle one of the sizes of all splats, where the size of each is the middle one of its axes.
float GaussianSplatPacking::_get_usual_size(const PackedSplat *p_splats, uint32_t p_count) {
	uint16_t sizes[RendererGaussianSplatStorage::CHUNK_SPLATS];
	for (uint32_t i = 0; i < p_count; i++) {
		const uint16_t *scale = p_splats[i].scale;
		sizes[i] = MAX(MIN(scale[0], scale[1]), MIN(MAX(scale[0], scale[1]), scale[2]));
	}
	SortArray<uint16_t> sorter;
	sorter.nth_element(0, p_count, p_count / 2, sizes);
	// Rounded like the stored ones, so that nothing changes when packing the same splats again.
	const uint32_t rounded = ((sizes[p_count / 2] + (1 << (SCALE_SHIFT - 1))) >> SCALE_SHIFT) << SCALE_SHIFT;
	return RendererGaussianSplatStorage::unpack_scale(MIN(rounded, uint32_t(UINT16_MAX)));
}

void GaussianSplatPacking::pack_chunk(const PackedSplat *p_splats, const uint8_t *p_sh, uint32_t p_count, int p_sh_degree, LocalVector<uint8_t> &r_data) {
	constexpr uint32_t CHUNK_SPLATS = RendererGaussianSplatStorage::CHUNK_SPLATS;
	ERR_FAIL_COND(p_count > CHUNK_SPLATS);
	if (p_count == 0) {
		return;
	}

	Header header;
	float size = 0.0f;
	for (int i = 0; i < 3; i++) {
		float lowest = p_splats[0].position[i];
		float highest = lowest;
		for (uint32_t j = 1; j < p_count; j++) {
			lowest = MIN(lowest, p_splats[j].position[i]);
			highest = MAX(highest, p_splats[j].position[i]);
		}
		header.position[i] = lowest;
		size = MAX(size, highest - lowest);
	}
	header.position_step = MAX(MAX(_get_usual_size(p_splats, p_count) / POSITION_STEPS, size / MAX_POSITION_STEPS), 1e-30f);

	int32_t columns[MAX_COLUMN_COUNT][CHUNK_SPLATS];
	const int column_count = COLUMN_COUNT + _get_sh_column_count(p_sh_degree);
	const uint32_t sh_stride = RendererGaussianSplatStorage::get_sh_stride(p_sh_degree);
	for (uint32_t i = 0; i < p_count; i++) {
		const PackedSplat &splat = p_splats[i];
		int32_t color[3];
		for (int j = 0; j < 3; j++) {
			columns[COLUMN_POSITION + j][i] = int32_t(Math::round((splat.position[j] - header.position[j]) / header.position_step));
			columns[COLUMN_ROTATION + j][i] = (splat.rotation >> (j * 10)) & 1023;
			columns[COLUMN_SCALE + j][i] = (splat.scale[j] + (1 << (SCALE_SHIFT - 1))) >> SCALE_SHIFT;
			const float component = Math::half_to_float(splat.color[j]);
			color[j] = Math::is_nan(component) ? 0 : int32_t(Math::round(CLAMP(component, -MAX_COLOR, MAX_COLOR) * COLOR_STEPS));
		}
		columns[COLUMN_ROTATION + 3][i] = splat.rotation >> 30;
		columns[COLUMN_COLOR][i] = color[1];
		columns[COLUMN_COLOR + 1][i] = color[0] - color[1];
		columns[COLUMN_COLOR + 2][i] = color[2] - color[1];
		columns[COLUMN_OPACITY][i] = (splat.opacity + 128) / 257;
		columns[COLUMN_SH_SCALE][i] = (splat.sh_scale + (1 << (SH_SCALE_SHIFT - 1))) >> SH_SCALE_SHIFT;
		for (int j = COLUMN_COUNT; j < column_count; j++) {
			const int coefficient = j - COLUMN_COUNT;
			columns[j][i] = (p_sh[i * sh_stride + coefficient / 2] >> ((coefficient & 1) * 4)) & 15;
		}
	}

	// The lowest value in the upper 24 bits, and the number of bits of the others.
	uint32_t encoded_columns[MAX_COLUMN_COUNT];
	int32_t lowest_values[MAX_COLUMN_COUNT];
	uint64_t bit_count = 0;
	for (int i = 0; i < column_count; i++) {
		int32_t lowest = columns[i][0];
		int32_t highest = lowest;
		for (uint32_t j = 1; j < p_count; j++) {
			lowest = MIN(lowest, columns[i][j]);
			highest = MAX(highest, columns[i][j]);
		}
		uint32_t bits = 0;
		while ((uint32_t(highest - lowest) >> bits) != 0) {
			bits++;
		}
		lowest_values[i] = lowest;
		encoded_columns[i] = (uint32_t(lowest) << 8) | bits;
		bit_count += uint64_t(bits) * p_count;
	}

	const uint64_t begin = r_data.size();
	r_data.resize(begin + sizeof(Header) + column_count * sizeof(uint32_t) + Math::division_round_up(bit_count, uint64_t(8)));
	uint8_t *write = r_data.ptr() + begin;
	memcpy(write, &header, sizeof(Header));
	write += sizeof(Header);
	memcpy(write, encoded_columns, column_count * sizeof(uint32_t));
	write += column_count * sizeof(uint32_t);
	uint64_t pending = 0;
	uint32_t pending_bits = 0;
	for (int i = 0; i < column_count; i++) {
		const uint32_t bits = encoded_columns[i] & 0xFF;
		if (bits == 0) {
			continue;
		}
		for (uint32_t j = 0; j < p_count; j++) {
			pending |= uint64_t(columns[i][j] - lowest_values[i]) << pending_bits;
			pending_bits += bits;
			while (pending_bits >= 8) {
				*write++ = uint8_t(pending);
				pending >>= 8;
				pending_bits -= 8;
			}
		}
	}
	if (pending_bits > 0) {
		*write++ = uint8_t(pending);
	}
}

bool GaussianSplatPacking::unpack_chunk(const uint8_t *p_data, uint64_t p_size, uint32_t p_count, int p_sh_degree, PackedSplat *r_splats, uint8_t *r_sh) {
	constexpr uint32_t CHUNK_SPLATS = RendererGaussianSplatStorage::CHUNK_SPLATS;
	if (p_count == 0) {
		return p_size == 0;
	}
	const int column_count = COLUMN_COUNT + _get_sh_column_count(p_sh_degree);
	const uint64_t columns_size = column_count * sizeof(uint32_t);
	if (p_count > CHUNK_SPLATS || p_size < sizeof(Header) + columns_size) {
		return false;
	}
	Header header;
	memcpy(&header, p_data, sizeof(Header));
	uint32_t encoded_columns[MAX_COLUMN_COUNT];
	memcpy(encoded_columns, p_data + sizeof(Header), columns_size);
	uint64_t bit_count = 0;
	for (int i = 0; i < column_count; i++) {
		const uint32_t bits = encoded_columns[i] & 0xFF;
		if (bits > MAX_BITS) {
			return false;
		}
		bit_count += uint64_t(bits) * p_count;
	}
	const uint8_t *values = p_data + sizeof(Header) + columns_size;
	const uint64_t values_size = p_size - sizeof(Header) - columns_size;
	if (values_size != Math::division_round_up(bit_count, uint64_t(8))) {
		return false;
	}

	int32_t columns[MAX_COLUMN_COUNT][CHUNK_SPLATS];
	uint64_t position = 0;
	for (int i = 0; i < column_count; i++) {
		const int32_t lowest = int32_t(encoded_columns[i]) >> 8;
		const uint32_t bits = encoded_columns[i] & 0xFF;
		const uint32_t mask = (1u << bits) - 1;
		for (uint32_t j = 0; j < p_count; j++) {
			// Up to 31 bits are needed, as the first one can be anywhere in a byte.
			const uint64_t byte = position >> 3;
			uint32_t value = 0;
			if (byte + sizeof(uint32_t) <= values_size) {
				value = decode_uint32(values + byte);
			} else {
				for (uint64_t k = byte; k < values_size; k++) {
					value |= uint32_t(values[k]) << ((k - byte) * 8);
				}
			}
			columns[i][j] = lowest + int32_t((value >> (position & 7)) & mask);
			position += bits;
		}
	}

	const uint32_t sh_stride = RendererGaussianSplatStorage::get_sh_stride(p_sh_degree);
	for (uint32_t i = 0; i < p_count; i++) {
		PackedSplat &splat = r_splats[i];
		const int32_t green = columns[COLUMN_COLOR][i];
		const int32_t color[3] = { green + columns[COLUMN_COLOR + 1][i], green, green + columns[COLUMN_COLOR + 2][i] };
		splat.rotation = uint32_t(columns[COLUMN_ROTATION + 3][i]) << 30;
		for (int j = 0; j < 3; j++) {
			splat.position[j] = header.position[j] + float(columns[COLUMN_POSITION + j][i]) * header.position_step;
			splat.rotation |= uint32_t(columns[COLUMN_ROTATION + j][i]) << (j * 10);
			splat.scale[j] = MIN(uint32_t(columns[COLUMN_SCALE + j][i]) << SCALE_SHIFT, uint32_t(UINT16_MAX));
			splat.color[j] = Math::make_half_float(float(color[j]) / COLOR_STEPS);
		}
		splat.opacity = columns[COLUMN_OPACITY][i] * 257;
		splat.sh_scale = MIN(uint32_t(columns[COLUMN_SH_SCALE][i]) << SH_SCALE_SHIFT, 0x7BFFu); // The largest one that isn't infinite.
		if (sh_stride > 0) {
			uint8_t *sh = r_sh + uint64_t(i) * sh_stride;
			memset(sh, 0, sh_stride);
			for (int j = COLUMN_COUNT; j < column_count; j++) {
				const int coefficient = j - COLUMN_COUNT;
				sh[coefficient / 2] |= columns[j][i] << ((coefficient & 1) * 4);
			}
		}
	}
	return true;
}
