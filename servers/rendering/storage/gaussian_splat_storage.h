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
#include "core/math/basis.h"
#include "core/math/color.h"
#include "core/math/quaternion.h"
#include "core/math/transform_3d.h"
#include "core/math/vector2.h"
#include "core/math/vector3i.h"
#include "core/templates/paged_array.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"

// Storage for 3D Gaussian splat clouds.
//
// This base class doubles as the implementation for rendering backends without splat support, which
// hand out null RIDs and ignore everything else. Only the RD backend overrides it.
class RendererGaussianSplatStorage {
	static float _get_lod_fade(float p_error, float p_max_error) {
		if (p_error <= p_max_error * LOD_FADE_START) {
			return 1.0f;
		}
		return p_error >= p_max_error ? 0.0f : (p_max_error - p_error) / (p_max_error * (1.0f - LOD_FADE_START));
	}

public:
	static constexpr int MAX_SH_DEGREE = 3;

	// Scales are stored as base 2 logarithms, between these.
	static constexpr float MIN_LOG_SCALE = -32.0f;
	static constexpr float MAX_LOG_SCALE = 32.0f;

	// Spherical harmonics coefficients are stored in 4 bits, relative to the largest one of their splat.
	static constexpr int SH_QUANTIZED_MAX = 7;

	// Memory layout of one splat, shared by the resource that packs it and the shader that reads it.
	struct PackedSplat {
		float position[3];
		uint32_t rotation; // See pack_rotation().
		uint16_t scale[3]; // Standard deviation along each local axis, see pack_scale().
		uint16_t opacity; // Normalized.
		uint16_t color[3]; // Constant term of the spherical harmonics, as half floats.
		uint16_t sh_scale; // Largest magnitude of the other coefficients, as half float.
	};
	static_assert(sizeof(PackedSplat) == 32);

	// Splats are culled in chunks of consecutive ones. Chunks can form a tree for the level of detail, where the
	// splats of each chunk replace those of all chunks below it.
	static constexpr uint32_t CHUNK_SPLATS = 256;
	static constexpr uint32_t NO_PARENT = UINT32_MAX;
	struct Chunk {
		float position[3]; // Of the bounds, which also enclose the chunks below it.
		float size[3];
		uint32_t first_splat;
		uint32_t splat_count;
		float error; // How far off its splats are from the original ones. Can't be lower than for the chunks below it.
		uint32_t parent; // Always comes later, or NO_PARENT.

		AABB get_aabb() const { return AABB(Vector3(position[0], position[1], position[2]), Vector3(size[0], size[1], size[2])); }
		void set_aabb(const AABB &p_aabb) {
			for (int i = 0; i < 3; i++) {
				position[i] = p_aabb.position[i];
				size[i] = p_aabb.size[i];
			}
		}
	};
	static_assert(sizeof(Chunk) == 40);

	// Chunks fade in and out while their error on the screen is between this fraction of the allowed one and all of it.
	static constexpr float LOD_FADE_START = 0.8f;

	// How much of a chunk is drawn. Parents never have a lower error, so this adds up to 1 for each of the finest
	// chunks and those above it.
	static float get_lod_weight(float p_error, float p_parent_error, float p_max_error) {
		return _get_lod_fade(p_error, p_max_error) - _get_lod_fade(p_parent_error, p_max_error);
	}

	// The other coefficients are in a separate buffer, as their number depends on the degree. They are RGB
	// interleaved, and use 4 bits each from the lowest to the highest bits of 32-bit words. Each splat is
	// padded to a whole number of words.
	static constexpr uint32_t get_sh_stride(int p_sh_degree) {
		return (((p_sh_degree + 1) * (p_sh_degree + 1) - 1) * 3 + 7) / 8 * sizeof(uint32_t);
	}

	// Leaves out the largest component, which follows from the others in a normalized quaternion. The
	// remaining ones can't be larger than sqrt(0.5), and use 10 bits each.
	static uint32_t pack_rotation(const Quaternion &p_rotation) {
		int largest = 0;
		for (int i = 1; i < 4; i++) {
			if (Math::abs(p_rotation[i]) > Math::abs(p_rotation[largest])) {
				largest = i;
			}
		}
		const float sign = p_rotation[largest] < 0.0 ? -1.0f : 1.0f;

		uint32_t packed = uint32_t(largest) << 30;
		int shift = 0;
		for (int i = 0; i < 4; i++) {
			if (i != largest) {
				const float normalized = float(p_rotation[i]) * sign * float(Math::SQRT12) + 0.5f;
				packed |= uint32_t(CLAMP(Math::round(normalized * 1023.0f), 0.0f, 1023.0f)) << shift;
				shift += 10;
			}
		}
		return packed;
	}

	static Quaternion unpack_rotation(uint32_t p_packed) {
		const int largest = p_packed >> 30;
		Quaternion rotation;
		float squared_sum = 0.0f;
		int shift = 0;
		for (int i = 0; i < 4; i++) {
			if (i != largest) {
				const float component = (float((p_packed >> shift) & 1023) / 1023.0f - 0.5f) * float(Math::SQRT2);
				rotation[i] = component;
				squared_sum += component * component;
				shift += 10;
			}
		}
		rotation[largest] = Math::sqrt(MAX(1.0f - squared_sum, 0.0f));
		return rotation.normalized();
	}

	static uint16_t pack_scale(float p_scale) {
		const float normalized = (Math::log2(MAX(p_scale, 1e-30f)) - MIN_LOG_SCALE) / (MAX_LOG_SCALE - MIN_LOG_SCALE);
		return uint16_t(CLAMP(Math::round(normalized * 65535.0f), 0.0f, 65535.0f));
	}

	static float unpack_scale(uint16_t p_packed) {
		return Math::pow(2.0f, MIN_LOG_SCALE + float(p_packed) / 65535.0f * (MAX_LOG_SCALE - MIN_LOG_SCALE));
	}

	// Splats are cut off at 3 standard deviations.
	static AABB get_splat_aabb(const PackedSplat &p_splat) {
		const Basis rotation(unpack_rotation(p_splat.rotation));
		Vector3 extents;
		for (int i = 0; i < 3; i++) {
			const Vector3 axis = rotation.get_column(i) * unpack_scale(p_splat.scale[i]);
			extents += axis * axis;
		}
		extents = Vector3(Math::sqrt(extents.x), Math::sqrt(extents.y), Math::sqrt(extents.z)) * 3.0;
		return AABB(Vector3(p_splat.position[0], p_splat.position[1], p_splat.position[2]) - extents, extents * 2.0);
	}

	static uint32_t pack_sh_coefficient(float p_coefficient, float p_sh_scale) {
		const float normalized = p_sh_scale > 0.0f ? p_coefficient / p_sh_scale : 0.0f;
		return uint32_t(CLAMP(int(Math::round(normalized * SH_QUANTIZED_MAX)), -SH_QUANTIZED_MAX, SH_QUANTIZED_MAX) + SH_QUANTIZED_MAX);
	}

	// Splats that were painted with baked light have this too. Their colors already include the light, so it's only
	// needed to add the light of real-time lights.
	struct PackedPaint {
		uint32_t tint; // What the original color was multiplied by, see pack_tint().
		uint32_t normal; // Of the surface that the splat lies on, see pack_normal().
	};
	static_assert(sizeof(PackedPaint) == 8);

	// Tints aren't lower than this, which already looks black. Otherwise the original color would be lost.
	static constexpr float MIN_LOG_TINT = -5.0f;
	static constexpr float MAX_LOG_TINT = 5.0f;

	// Stored as base 2 logarithms with 10 bits each, with red in the lowest ones.
	static uint32_t pack_tint(const Vector3 &p_tint) {
		uint32_t packed = 0;
		for (int i = 0; i < 3; i++) {
			const float normalized = (Math::log2(MAX(float(p_tint[i]), 1e-30f)) - MIN_LOG_TINT) / (MAX_LOG_TINT - MIN_LOG_TINT);
			packed |= uint32_t(CLAMP(Math::round(normalized * 1023.0f), 0.0f, 1023.0f)) << (i * 10);
		}
		return packed;
	}

	static Vector3 unpack_tint(uint32_t p_packed) {
		Vector3 tint;
		for (int i = 0; i < 3; i++) {
			tint[i] = Math::pow(2.0f, MIN_LOG_TINT + float((p_packed >> (i * 10)) & 1023) / 1023.0f * (MAX_LOG_TINT - MIN_LOG_TINT));
		}
		return tint;
	}

	// Colors are sRGB-encoded, where multiplying the light is almost the same as multiplying the color, once shifted by
	// a constant. These take the constant term of the spherical harmonics. The other coefficients are just multiplied.
	static constexpr float SH_CONSTANT = 0.28209479f;
	static constexpr float TINT_OFFSET = (0.5f + 0.055f) / SH_CONSTANT;
	static float apply_tint(float p_color, float p_tint) { return (p_color + TINT_OFFSET) * p_tint - TINT_OFFSET; }
	static float remove_tint(float p_color, float p_tint) { return (p_color + TINT_OFFSET) / p_tint - TINT_OFFSET; }

	// Baked light is a grid of cells, which is transformed from the unit cube. There are several textures, one
	// after the other. All of them have 4 bytes per cell, and those of indirect light have half the resolution:
	// - Light that comes straight from lights, as RGBE9995. This is what a surface facing it receives.
	// - Average direction towards that light for each color channel, along the axes of the grid and as signed
	//   normalized values. It's shorter than 1 when light comes from different directions.
	// - Light reflected by surfaces, as RGBE9995. This is the average of what surfaces facing any direction receive.
	// - Average direction towards that light.
	enum BakedLightTexture {
		BAKED_LIGHT_TEXTURE_DIRECT,
		BAKED_LIGHT_TEXTURE_DIRECT_DIRECTION_RED,
		BAKED_LIGHT_TEXTURE_DIRECT_DIRECTION_GREEN,
		BAKED_LIGHT_TEXTURE_DIRECT_DIRECTION_BLUE,
		BAKED_LIGHT_TEXTURE_INDIRECT,
		BAKED_LIGHT_TEXTURE_INDIRECT_DIRECTION,
		BAKED_LIGHT_TEXTURE_MAX,
	};

	static Vector3i get_indirect_light_size(const Vector3i &p_size) {
		return Vector3i((p_size.x + 1) / 2, (p_size.y + 1) / 2, (p_size.z + 1) / 2);
	}

	static uint64_t get_baked_light_size(const Vector3i &p_size) {
		const Vector3i indirect_size = get_indirect_light_size(p_size);
		return (uint64_t(p_size.x) * p_size.y * p_size.z * BAKED_LIGHT_TEXTURE_INDIRECT + uint64_t(indirect_size.x) * indirect_size.y * indirect_size.z * (BAKED_LIGHT_TEXTURE_MAX - BAKED_LIGHT_TEXTURE_INDIRECT)) * sizeof(uint32_t);
	}

	// Octahedral mapping. 0 means that there is none.
	static uint32_t pack_normal(const Vector3 &p_normal) {
		const Vector2 encoded = p_normal.octahedron_encode();
		const uint32_t x = CLAMP(Math::round(encoded.x * 65535.0f), 0.0f, 65535.0f);
		const uint32_t y = CLAMP(Math::round(encoded.y * 65535.0f), 0.0f, 65535.0f);
		return MAX(x | (y << 16), 1u);
	}

	static Vector3 unpack_normal(uint32_t p_packed) {
		return p_packed != 0 ? Vector3::octahedron_decode(Vector2(p_packed & 0xFFFF, p_packed >> 16) / 65535.0f) : Vector3();
	}

	virtual RID gaussian_splat_allocate() { return RID(); }
	virtual void gaussian_splat_initialize(RID p_rid) {}
	virtual void gaussian_splat_free(RID p_rid) {}

	virtual void gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_paint) {}
	virtual AABB gaussian_splat_get_aabb(RID p_gaussian_splat) const { return AABB(); }

	virtual RID gaussian_splat_instance_create(RID p_gaussian_splat) { return RID(); }
	virtual void gaussian_splat_instance_free(RID p_instance) {}
	virtual void gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform) {}
	virtual void gaussian_splat_instance_set_layer_mask(RID p_instance, uint32_t p_mask) {}
	virtual void gaussian_splat_instance_set_lighting(RID p_instance, const Color &p_captured_light, float p_scene_light_energy, float p_surface_shading) {}
	virtual void gaussian_splat_instance_set_lod_bias(RID p_instance, float p_lod_bias) {}
	// Normals are optional. There is one for each splat, see pack_normal().
	virtual void gaussian_splat_instance_set_baked_light(RID p_instance, const Transform3D &p_transform, const Vector3i &p_size, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_normals) {}

	// Instances that survived culling for the view about to be rendered. Set right before the scene is
	// rendered and cleared right after, so the scene renderer interface doesn't need to know about splats.
	virtual void set_visible_instances(const PagedArray<RID> *p_instances) {}

	virtual ~RendererGaussianSplatStorage() {}
};
