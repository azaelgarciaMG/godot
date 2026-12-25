/**************************************************************************/
/*  gaussian_splat_ply.cpp                                                */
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

#include "gaussian_splat_ply.h"

#include "gaussian_splat_lod.h"

#include "core/io/file_access.h"
#include "core/math/quaternion.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

namespace {

enum PropertyType {
	TYPE_INT8,
	TYPE_UINT8,
	TYPE_INT16,
	TYPE_UINT16,
	TYPE_INT32,
	TYPE_UINT32,
	TYPE_FLOAT,
	TYPE_DOUBLE,
	TYPE_MAX,
};

constexpr uint32_t type_sizes[TYPE_MAX] = { 1, 1, 2, 2, 4, 4, 4, 8 };

PropertyType parse_type(const String &p_name) {
	static const char *names[TYPE_MAX][2] = {
		{ "char", "int8" },
		{ "uchar", "uint8" },
		{ "short", "int16" },
		{ "ushort", "uint16" },
		{ "int", "int32" },
		{ "uint", "uint32" },
		{ "float", "float32" },
		{ "double", "float64" },
	};
	for (int i = 0; i < TYPE_MAX; i++) {
		if (p_name == names[i][0] || p_name == names[i][1]) {
			return PropertyType(i);
		}
	}
	return TYPE_MAX;
}

struct Property {
	uint32_t offset = 0;
	PropertyType type = TYPE_MAX;
};

template <typename T>
T read_value(const uint8_t *p_source) {
	T value;
	memcpy(&value, p_source, sizeof(T));
	return value;
}

float read_property(const uint8_t *p_vertex, const Property &p_property) {
	const uint8_t *source = p_vertex + p_property.offset;
	switch (p_property.type) {
		case TYPE_INT8:
			return read_value<int8_t>(source);
		case TYPE_UINT8:
			return *source;
		case TYPE_INT16:
			return read_value<int16_t>(source);
		case TYPE_UINT16:
			return read_value<uint16_t>(source);
		case TYPE_INT32:
			return read_value<int32_t>(source);
		case TYPE_UINT32:
			return read_value<uint32_t>(source);
		case TYPE_FLOAT:
			return read_value<float>(source);
		case TYPE_DOUBLE:
			return read_value<double>(source);
		case TYPE_MAX:
			break;
	}
	return 0.0f;
}

// Sign of each spherical harmonics basis function after negating Y and Z.
constexpr float flip_signs[16] = { 1, -1, -1, 1, -1, 1, 1, -1, 1, -1, 1, -1, -1, 1, -1, 1 };

} // namespace

Error GaussianSplatPLY::load(const Ref<FileAccess> &p_file, const Options &p_options, const Ref<GaussianSplatData> &r_data) {
	ERR_FAIL_COND_V(p_file.is_null(), ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(r_data.is_null(), ERR_INVALID_PARAMETER);

	// Header.

	ERR_FAIL_COND_V_MSG(p_file->get_line().strip_edges() != "ply", ERR_FILE_UNRECOGNIZED, "Not a PLY file.");

	HashMap<String, Property> properties;
	int64_t vertex_count = -1;
	uint32_t vertex_stride = 0;
	bool in_vertex_element = false;
	bool header_finished = false;

	while (!p_file->eof_reached()) {
		const Vector<String> tokens = p_file->get_line().strip_edges().split(" ", false);
		if (tokens.is_empty()) {
			continue;
		}

		if (tokens[0] == "end_header") {
			header_finished = true;
			break;
		} else if (tokens[0] == "format") {
			ERR_FAIL_COND_V_MSG(tokens.size() < 2 || tokens[1] != "binary_little_endian", ERR_FILE_UNRECOGNIZED, "Only binary little-endian PLY files are supported.");
		} else if (tokens[0] == "element") {
			ERR_FAIL_COND_V(tokens.size() < 3, ERR_FILE_CORRUPT);
			in_vertex_element = tokens[1] == "vertex";
			if (in_vertex_element) {
				vertex_count = tokens[2].to_int();
			} else {
				ERR_FAIL_COND_V_MSG(vertex_count < 0, ERR_FILE_UNRECOGNIZED, vformat("The PLY file has a \"%s\" element before its vertices, so it isn't a supported Gaussian splat file.", tokens[1]));
			}
		} else if (tokens[0] == "property" && in_vertex_element) {
			ERR_FAIL_COND_V(tokens.size() < 3, ERR_FILE_CORRUPT);
			Property property;
			property.type = parse_type(tokens[1]);
			ERR_FAIL_COND_V_MSG(property.type == TYPE_MAX, ERR_FILE_UNRECOGNIZED, vformat("Unsupported PLY vertex property type: \"%s\".", tokens[1]));
			property.offset = vertex_stride;
			vertex_stride += type_sizes[property.type];
			properties[tokens[2]] = property;
		}
	}

	ERR_FAIL_COND_V_MSG(!header_finished, ERR_FILE_CORRUPT, "The PLY header is incomplete.");

	static const char *required_names[] = { "x", "y", "z", "opacity", "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3", "f_dc_0", "f_dc_1", "f_dc_2" };
	Property required[std_size(required_names)];
	for (size_t i = 0; i < std_size(required_names); i++) {
		const Property *property = properties.getptr(required_names[i]);
		ERR_FAIL_NULL_V_MSG(property, ERR_FILE_UNRECOGNIZED, vformat("The PLY file doesn't contain Gaussian splats, as its vertices have no \"%s\" property. Regular meshes and point clouds are not supported.", required_names[i]));
		required[i] = *property;
	}

	ERR_FAIL_COND_V_MSG(vertex_count <= 0, ERR_FILE_CORRUPT, "The PLY file has no vertices.");
	ERR_FAIL_COND_V_MSG(uint64_t(vertex_count) > (p_file->get_length() - p_file->get_position()) / vertex_stride, ERR_FILE_CORRUPT, "The PLY file is truncated.");

	// The remaining coefficients are stored one color channel after the other.
	int rest_count = 0;
	while (properties.has("f_rest_" + itos(rest_count))) {
		rest_count++;
	}
	int source_degree = -1;
	for (int degree = 0; degree <= RendererGaussianSplatStorage::MAX_SH_DEGREE; degree++) {
		if (rest_count == ((degree + 1) * (degree + 1) - 1) * 3) {
			source_degree = degree;
		}
	}
	ERR_FAIL_COND_V_MSG(source_degree < 0, ERR_FILE_UNRECOGNIZED, vformat("Unexpected number of spherical harmonics coefficients: %d.", rest_count));

	const int source_channel_size = rest_count / 3;
	const int sh_degree = CLAMP(p_options.max_sh_degree, 0, source_degree);
	const int coefficient_count = (sh_degree + 1) * (sh_degree + 1);

	LocalVector<Property> sh_properties; // RGB interleaved, without the constant term.
	for (int i = 0; i < coefficient_count - 1; i++) {
		for (int channel = 0; channel < 3; channel++) {
			sh_properties.push_back(properties["f_rest_" + itos(channel * source_channel_size + i)]);
		}
	}

	// Data.

	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;
	const uint32_t sh_stride = RendererGaussianSplatStorage::get_sh_stride(sh_degree);

	Vector<uint8_t> splats;
	Vector<uint8_t> sh;
	ERR_FAIL_COND_V(splats.resize(vertex_count * sizeof(PackedSplat)) != OK, ERR_OUT_OF_MEMORY);
	ERR_FAIL_COND_V(sh.resize_initialized(vertex_count * sh_stride) != OK, ERR_OUT_OF_MEMORY);
	uint8_t *splats_write = splats.ptrw();
	uint8_t *sh_write = sh.ptrw();

	constexpr float MAX_HALF_FLOAT = 65504.0f;
	float coefficients[((RendererGaussianSplatStorage::MAX_SH_DEGREE + 1) * (RendererGaussianSplatStorage::MAX_SH_DEGREE + 1) - 1) * 3];

	constexpr int64_t CHUNK_SIZE = 4096;
	LocalVector<uint8_t> chunk;
	chunk.resize(CHUNK_SIZE * vertex_stride);

	const Quaternion flip = Quaternion(1, 0, 0, 0);
	int splat_count = 0;
	int pruned_count = 0;

	for (int64_t first = 0; first < vertex_count; first += CHUNK_SIZE) {
		const int64_t chunk_count = MIN(CHUNK_SIZE, vertex_count - first);
		const uint64_t chunk_bytes = chunk_count * vertex_stride;
		ERR_FAIL_COND_V(p_file->get_buffer(chunk.ptr(), chunk_bytes) != chunk_bytes, ERR_FILE_CORRUPT);

		for (int64_t i = 0; i < chunk_count; i++) {
			const uint8_t *vertex = chunk.ptr() + i * vertex_stride;

			float values[std_size(required_names)];
			bool valid = true;
			for (size_t j = 0; j < std_size(required_names); j++) {
				values[j] = read_property(vertex, required[j]);
				valid = valid && Math::is_finite(values[j]);
			}

			Vector3 position(values[0], values[1], values[2]);
			// Scales are stored as logarithms, and opacity before applying a sigmoid.
			const Vector3 scale(Math::exp(values[4]), Math::exp(values[5]), Math::exp(values[6]));
			const float opacity = 1.0f / (1.0f + Math::exp(-values[3]));
			Quaternion rotation(values[8], values[9], values[10], values[7]);
			if (valid && opacity < p_options.min_opacity) {
				pruned_count++;
				continue;
			}
			if (!valid || !scale.is_finite() || rotation.length_squared() < CMP_EPSILON2) {
				continue; // Broken splats would spread to the bounds and the sorting.
			}
			rotation.normalize();

			if (p_options.flip_y_z) {
				position = Vector3(position.x, -position.y, -position.z);
				rotation = flip * rotation;
			}

			PackedSplat splat = {};
			splat.position[0] = position.x;
			splat.position[1] = position.y;
			splat.position[2] = position.z;
			splat.rotation = RendererGaussianSplatStorage::pack_rotation(rotation);
			for (int j = 0; j < 3; j++) {
				splat.scale[j] = RendererGaussianSplatStorage::pack_scale(scale[j]);
				splat.color[j] = Math::make_half_float(CLAMP(values[11 + j], -MAX_HALF_FLOAT, MAX_HALF_FLOAT));
			}
			splat.opacity = uint16_t(Math::round(opacity * 65535.0f));

			float sh_scale = 0.0f;
			for (uint32_t j = 0; j < sh_properties.size(); j++) {
				float coefficient = read_property(vertex, sh_properties[j]);
				if (!Math::is_finite(coefficient)) {
					coefficient = 0.0f;
				}
				if (p_options.flip_y_z) {
					coefficient *= flip_signs[j / 3 + 1];
				}
				coefficients[j] = CLAMP(coefficient, -MAX_HALF_FLOAT, MAX_HALF_FLOAT);
				sh_scale = MAX(sh_scale, Math::abs(coefficients[j]));
			}
			splat.sh_scale = Math::make_half_float(sh_scale);
			memcpy(splats_write + uint64_t(splat_count) * sizeof(PackedSplat), &splat, sizeof(PackedSplat));

			uint8_t *sh_target = sh_write + uint64_t(splat_count) * sh_stride;
			for (uint32_t word_start = 0; word_start < sh_properties.size(); word_start += 8) {
				uint32_t word = 0;
				for (uint32_t j = word_start; j < MIN(word_start + 8, sh_properties.size()); j++) {
					word |= RendererGaussianSplatStorage::pack_sh_coefficient(coefficients[j], sh_scale) << ((j - word_start) * 4);
				}
				memcpy(sh_target + word_start / 2, &word, sizeof(uint32_t));
			}
			splat_count++;
		}
	}

	ERR_FAIL_COND_V_MSG(splat_count == 0, ERR_FILE_CORRUPT, "The PLY file has no valid splats.");
	if (splat_count < vertex_count) {
		if (splat_count + pruned_count < vertex_count) {
			WARN_PRINT(vformat("Skipped %d invalid Gaussian splats.", vertex_count - splat_count - pruned_count));
		}
		splats.resize(uint64_t(splat_count) * sizeof(PackedSplat));
		sh.resize(uint64_t(splat_count) * sh_stride);
	}

	GaussianSplatLOD lod;
	const Error err = lod.build(splats, sh, sh_degree);
	ERR_FAIL_COND_V(err != OK, err);
	return r_data->set_packed_data(splat_count, sh_degree, lod.get_splats(), lod.get_sh(), lod.get_aabb(), lod.get_chunks());
}
