/**************************************************************************/
/*  gaussian_splat_baked_light.cpp                                        */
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

#include "gaussian_splat_baked_light.h"

#include "core/io/compression.h"
#include "core/object/class_db.h"
#include "servers/rendering/rendering_server.h"

using Storage = RendererGaussianSplatStorage;

// Light is similar in splats that are close to each other, and those are next to each other. So this stores how much each
// value changes from one splat to the next, and puts the higher bytes of all of them together.
static Vector<uint8_t> _compress(const uint16_t *p_values, uint32_t p_stride, uint32_t p_count) {
	const uint64_t size = uint64_t(p_stride) * p_count;
	ERR_FAIL_COND_V(size * 2 > INT32_MAX, Vector<uint8_t>());
	if (size == 0) {
		return Vector<uint8_t>();
	}
	LocalVector<uint8_t> bytes;
	bytes.resize(size * 2);
	uint8_t *write = bytes.ptr();
	for (uint32_t i = 0; i < p_stride; i++) {
		uint16_t previous = 0;
		for (uint32_t j = 0; j < p_count; j++) {
			const uint16_t value = p_values[uint64_t(j) * p_stride + i];
			const uint16_t difference = value - previous;
			write[j] = difference & 0xFF;
			write[p_count + j] = difference >> 8;
			previous = value;
		}
		write += p_count * 2;
	}

	Vector<uint8_t> compressed;
	compressed.resize(Compression::get_max_compressed_buffer_size(bytes.size(), Compression::MODE_ZSTD));
	const int64_t compressed_size = Compression::compress(compressed.ptrw(), bytes.ptr(), bytes.size(), Compression::MODE_ZSTD);
	ERR_FAIL_COND_V(compressed_size < 0, Vector<uint8_t>());
	compressed.resize(compressed_size);
	return compressed;
}

static bool _decompress(const Vector<uint8_t> &p_compressed, uint32_t p_stride, uint32_t p_count, uint16_t *r_values) {
	const uint64_t size = uint64_t(p_stride) * p_count;
	if (size == 0) {
		return p_compressed.is_empty();
	}
	ERR_FAIL_COND_V(size * 2 > INT32_MAX, false);
	LocalVector<uint8_t> bytes;
	bytes.resize(size * 2);
	if (Compression::decompress(bytes.ptr(), bytes.size(), p_compressed.ptr(), p_compressed.size(), Compression::MODE_ZSTD) != int64_t(bytes.size())) {
		return false;
	}
	const uint8_t *read = bytes.ptr();
	for (uint32_t i = 0; i < p_stride; i++) {
		uint16_t value = 0;
		for (uint32_t j = 0; j < p_count; j++) {
			value += read[j] | (read[p_count + j] << 8);
			r_values[uint64_t(j) * p_stride + i] = value;
		}
		read += p_count * 2;
	}
	return true;
}

// Red, how much green and blue differ from it, and both components of the normal with fewer bits.
static constexpr uint32_t PAINT_VALUES = 5;
static constexpr uint32_t NORMAL_SHIFT = 6;
static constexpr uint32_t REPLACED_SHIFT = 10; // In the first value, after red.

static Vector<uint8_t> _compress_paint(const Vector<uint8_t> &p_paint) {
	const Storage::PackedPaint *paint = reinterpret_cast<const Storage::PackedPaint *>(p_paint.ptr());
	const uint32_t count = p_paint.size() / sizeof(Storage::PackedPaint);
	LocalVector<uint16_t> values;
	values.resize(uint64_t(count) * PAINT_VALUES);
	uint16_t *write = values.ptr();
	for (uint32_t i = 0; i < count; i++) {
		const uint32_t tint = paint[i].tint;
		const uint16_t red = tint & 1023;
		write[0] = red | ((tint & Storage::PAINT_REPLACED_BIT) ? 1 << REPLACED_SHIFT : 0);
		write[1] = ((tint >> 10) & 1023) - red;
		write[2] = ((tint >> 20) & 1023) - red;
		write[3] = (paint[i].normal & 0xFFFF) >> NORMAL_SHIFT;
		write[4] = paint[i].normal >> (16 + NORMAL_SHIFT);
		if (paint[i].normal != 0 && write[3] == 0 && write[4] == 0) {
			write[3] = 1; // Both are only 0 if there is none.
		}
		write += PAINT_VALUES;
	}
	return _compress(values.ptr(), PAINT_VALUES, count);
}

static bool _decompress_paint(const Vector<uint8_t> &p_compressed, uint32_t p_count, Vector<uint8_t> &r_paint) {
	LocalVector<uint16_t> values;
	values.resize(uint64_t(p_count) * PAINT_VALUES);
	if (!_decompress(p_compressed, PAINT_VALUES, p_count, values.ptr()) || r_paint.resize(uint64_t(p_count) * sizeof(Storage::PackedPaint)) != OK) {
		return false;
	}
	Storage::PackedPaint *paint = reinterpret_cast<Storage::PackedPaint *>(r_paint.ptrw());
	const uint16_t *read = values.ptr();
	const auto expand = [](uint32_t p_value) { return (p_value << NORMAL_SHIFT) | (p_value >> (16 - 2 * NORMAL_SHIFT)); };
	for (uint32_t i = 0; i < p_count; i++) {
		const uint32_t red = read[0] & 1023;
		paint[i].tint = red | (((read[1] + red) & 1023) << 10) | (((read[2] + red) & 1023) << 20) | (((read[0] >> REPLACED_SHIFT) & 1) ? Storage::PAINT_REPLACED_BIT : 0);
		paint[i].normal = expand(read[3] & 1023) | (expand(read[4] & 1023) << 16);
		read += PAINT_VALUES;
	}
	return true;
}

bool GaussianSplatBakedLight::_is_valid_probe_size(const Vector3i &p_size) {
	if (p_size == Vector3i()) {
		return true; // There are none.
	}
	for (int i = 0; i < 3; i++) {
		if (p_size[i] < 2 || p_size[i] > Storage::MAX_AXIS_PROBES) {
			return false;
		}
	}
	return true;
}

Error GaussianSplatBakedLight::set_packed_data(const Ref<GaussianSplatData> &p_source, const PackedData &p_data) {
	ERR_FAIL_COND_V(p_source.is_null(), ERR_INVALID_PARAMETER);
	const uint32_t paint_count = p_data.paint.size() / sizeof(Storage::PackedPaint);
	const uint32_t new_piece_count = p_data.splats.size() / sizeof(Storage::PackedSplat);
	ERR_FAIL_COND_V(!_is_valid_probe_size(p_data.probe_size), ERR_INVALID_DATA);
	const uint64_t probes_size = uint64_t(p_data.probe_size.x) * p_data.probe_size.y * p_data.probe_size.z * sizeof(Storage::LightProbe);
	const bool has_paint = probes_size == 0 || paint_count > 0;
	ERR_FAIL_COND_V(has_paint && paint_count != p_source->get_packed_splat_count() + new_piece_count, ERR_INVALID_DATA);
	ERR_FAIL_COND_V(!has_paint && (new_piece_count > 0 || !p_data.chunks.is_empty() || !p_data.highlights.is_empty()), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(uint64_t(p_data.captured_probes.size()) != probes_size || uint64_t(p_data.lit_probes.size()) != (has_paint ? probes_size : 0), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(uint64_t(p_data.sh.size()) != uint64_t(new_piece_count) * Storage::get_sh_stride(p_source->get_sh_degree()), ERR_INVALID_DATA);

	const int64_t highlights_size = int64_t(paint_count) * sizeof(uint32_t);
	const int64_t highlight_lights_size = p_data.highlights.is_empty() ? 0 : p_data.highlights.size() - highlights_size;
	ERR_FAIL_COND_V(highlight_lights_size < 0 || highlight_lights_size % sizeof(Storage::HighlightLight) != 0, ERR_INVALID_DATA);

	packed_splat_count = p_source->get_packed_splat_count();
	piece_count = new_piece_count;
	chunk_count = p_data.chunks.size() / sizeof(Storage::BakedLightChunk);
	sh_degree = p_source->get_sh_degree();
	source_hash = p_source->get_content_hash();
	bake_settings = Dictionary();
	paint = _compress_paint(p_data.paint);
	const auto compress = [](const Vector<uint8_t> &p_values, uint32_t p_stride) {
		return _compress(reinterpret_cast<const uint16_t *>(p_values.ptr()), p_stride / 2, p_values.size() / p_stride);
	};
	splats = compress(p_data.splats, sizeof(Storage::PackedSplat));
	sh = sh_degree > 0 ? compress(p_data.sh, Storage::get_sh_stride(sh_degree)) : Vector<uint8_t>();
	chunks = compress(p_data.chunks, sizeof(Storage::BakedLightChunk));
	highlight_lights = p_data.highlights.slice(0, highlight_lights_size);
	highlights = highlight_lights_size > 0 ? compress(p_data.highlights.slice(highlight_lights_size), sizeof(uint32_t)) : Vector<uint8_t>();
	probe_bounds = p_data.probe_bounds;
	probe_size = p_data.probe_size;
	captured_probes = compress(p_data.captured_probes, sizeof(Storage::LightProbe));
	lit_probes = compress(p_data.lit_probes, sizeof(Storage::LightProbe));

	_update_renderer(p_data);
	emit_changed();
	return OK;
}

GaussianSplatBakedLight::PackedData GaussianSplatBakedLight::get_packed_data() const {
	PackedData data;
	const auto decompress = [](const Vector<uint8_t> &p_compressed, uint32_t p_stride, uint32_t p_count, Vector<uint8_t> &r_values) {
		return r_values.resize(uint64_t(p_stride) * p_count) == OK && _decompress(p_compressed, p_stride / 2, p_count, reinterpret_cast<uint16_t *>(r_values.ptrw()));
	};
	Vector<uint8_t> highlight_values;
	const uint32_t probe_count = _get_probe_count();
	const bool has_paint = probe_count == 0 || !paint.is_empty();
	const bool valid = (!has_paint || _decompress_paint(paint, packed_splat_count + piece_count, data.paint)) &&
			decompress(splats, sizeof(Storage::PackedSplat), piece_count, data.splats) &&
			decompress(sh, Storage::get_sh_stride(sh_degree), piece_count, data.sh) &&
			decompress(chunks, sizeof(Storage::BakedLightChunk), chunk_count, data.chunks) &&
			(highlight_lights.is_empty() || decompress(highlights, sizeof(uint32_t), packed_splat_count + piece_count, highlight_values)) &&
			decompress(captured_probes, sizeof(Storage::LightProbe), probe_count, data.captured_probes) &&
			decompress(lit_probes, sizeof(Storage::LightProbe), has_paint ? probe_count : 0, data.lit_probes);
	ERR_FAIL_COND_V_MSG(!valid, PackedData(), vformat("The baked light of Gaussian splats is corrupt: \"%s\".", get_path()));
	if (!highlight_lights.is_empty()) {
		data.highlights = highlight_lights;
		data.highlights.append_array(highlight_values);
	}
	data.probe_bounds = probe_bounds;
	data.probe_size = probe_size;
	return data;
}

void GaussianSplatBakedLight::_update_renderer(const PackedData &p_data) {
	RS::get_singleton()->gaussian_splat_baked_light_set_data(baked_light, p_data.paint.is_empty() ? 0 : packed_splat_count, sh_degree, p_data.paint, p_data.splats, p_data.sh, p_data.chunks, p_data.highlights);
	RS::get_singleton()->gaussian_splat_baked_light_set_probes(baked_light, p_data.probe_bounds, p_data.probe_size, p_data.captured_probes, p_data.lit_probes);
}

bool GaussianSplatBakedLight::is_made_for(const Ref<GaussianSplatData> &p_splats) const {
	return p_splats.is_valid() && packed_splat_count == p_splats->get_packed_splat_count() && sh_degree == p_splats->get_sh_degree() && source_hash == int64_t(p_splats->get_content_hash());
}

void GaussianSplatBakedLight::set_bake_settings(const Dictionary &p_settings) {
	bake_settings = p_settings;
	emit_changed();
}

uint64_t GaussianSplatBakedLight::get_video_memory_size() const {
	const uint64_t probes_size = uint64_t(_get_probe_count()) * sizeof(Storage::LightProbe);
	if (paint.is_empty()) {
		return probes_size;
	}
	return probes_size * 2 + uint64_t(packed_splat_count) * sizeof(Storage::PackedPaint) + uint64_t(piece_count) * (sizeof(Storage::PackedPaint) + sizeof(Storage::PackedSplat) + Storage::get_sh_stride(sh_degree)) +
			(highlight_lights.is_empty() ? 0 : highlight_lights.size() + (uint64_t(packed_splat_count) + piece_count) * sizeof(uint32_t));
}

void GaussianSplatBakedLight::_set_data(const Dictionary &p_data) {
	packed_splat_count = 0;
	piece_count = 0;
	chunk_count = 0;
	sh_degree = 0;
	PackedData data;
	if (!p_data.is_empty()) {
		ERR_FAIL_COND_MSG(!p_data.has("packed_splat_count") || !p_data.has("source_hash"), "Baked light of Gaussian splats was made with another version of the engine. Bake it again.");
		const int new_splat_count = p_data["packed_splat_count"];
		const int new_piece_count = p_data.get("piece_count", 0);
		const int new_chunk_count = p_data.get("chunk_count", 0);
		const int new_sh_degree = p_data.get("sh_degree", 0);
		ERR_FAIL_COND(new_splat_count < 0 || new_piece_count < 0 || new_chunk_count < 0 || new_sh_degree < 0 || new_sh_degree > Storage::MAX_SH_DEGREE);
		ERR_FAIL_COND(int64_t(new_splat_count) + new_piece_count > INT32_MAX);
		packed_splat_count = new_splat_count;
		piece_count = new_piece_count;
		chunk_count = new_chunk_count;
		sh_degree = new_sh_degree;
	}
	source_hash = p_data.get("source_hash", 0);
	paint = p_data.get("paint", Vector<uint8_t>());
	splats = p_data.get("splats", Vector<uint8_t>());
	sh = p_data.get("sh", Vector<uint8_t>());
	chunks = p_data.get("chunks", Vector<uint8_t>());
	highlight_lights = p_data.get("highlight_lights", Vector<uint8_t>());
	highlights = p_data.get("highlights", Vector<uint8_t>());
	bake_settings = p_data.get("bake_settings", Dictionary());
	probe_bounds = p_data.get("probe_bounds", AABB());
	probe_size = p_data.get("probe_size", Vector3i());
	captured_probes = p_data.get("captured_probes", Vector<uint8_t>());
	lit_probes = p_data.get("lit_probes", Vector<uint8_t>());
	if (!_is_valid_probe_size(probe_size)) {
		ERR_PRINT("The probes in the baked light of Gaussian splats are invalid.");
		probe_size = Vector3i();
		captured_probes.clear();
		lit_probes.clear();
	}
	if (packed_splat_count > 0) {
		data = get_packed_data();
	}
	_update_renderer(data);
	emit_changed();
}

Dictionary GaussianSplatBakedLight::_get_data() const {
	Dictionary data;
	if (packed_splat_count > 0) {
		data["packed_splat_count"] = packed_splat_count;
		data["piece_count"] = piece_count;
		data["chunk_count"] = chunk_count;
		data["sh_degree"] = sh_degree;
		data["source_hash"] = source_hash;
		data["paint"] = paint;
		data["splats"] = splats;
		data["sh"] = sh;
		data["chunks"] = chunks;
		if (!highlight_lights.is_empty()) {
			data["highlight_lights"] = highlight_lights;
			data["highlights"] = highlights;
		}
		data["bake_settings"] = bake_settings;
		if (probe_size != Vector3i()) {
			data["probe_bounds"] = probe_bounds;
			data["probe_size"] = probe_size;
			data["captured_probes"] = captured_probes;
			data["lit_probes"] = lit_probes;
		}
	}
	return data;
}

void GaussianSplatBakedLight::_bind_methods() {
	ClassDB::bind_method(D_METHOD("is_made_for", "splats"), &GaussianSplatBakedLight::is_made_for);

	ClassDB::bind_method(D_METHOD("_set_data", "data"), &GaussianSplatBakedLight::_set_data);
	ClassDB::bind_method(D_METHOD("_get_data"), &GaussianSplatBakedLight::_get_data);

	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "_data", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NO_EDITOR | PROPERTY_USAGE_INTERNAL), "_set_data", "_get_data");
}

GaussianSplatBakedLight::GaussianSplatBakedLight() {
	baked_light = RS::get_singleton()->gaussian_splat_baked_light_create();
}

GaussianSplatBakedLight::~GaussianSplatBakedLight() {
	ERR_FAIL_NULL(RenderingServer::get_singleton());
	RS::get_singleton()->free_rid(baked_light);
}
