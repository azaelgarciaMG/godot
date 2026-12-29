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
#include "core/object/ref_counted.h"
#include "core/templates/local_vector.h"
#include "core/templates/paged_array.h"
#include "core/templates/rid.h"
#include "core/templates/vector.h"

class GaussianSplatFile;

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
	// chunks and those above it. The lowest fades are for chunks that have to replace those below them no matter the
	// error, as they aren't loaded. They can't be lower for the chunks below than for the parent.
	static float get_lod_weight(float p_error, float p_parent_error, float p_max_error, float p_min_fade = 0.0f, float p_parent_min_fade = 0.0f) {
		return MAX(_get_lod_fade(p_error, p_max_error), p_min_fade) - MAX(_get_lod_fade(p_parent_error, p_max_error), p_parent_min_fade);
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

	// For splats without levels of detail. If their order doesn't keep chunks small, this is mostly useful for the limited
	// number of splats in each.
	static LocalVector<Chunk> create_chunks(const PackedSplat *p_splats, uint32_t p_count) {
		LocalVector<Chunk> chunks;
		for (uint32_t first = 0; first < p_count; first += CHUNK_SPLATS) {
			Chunk chunk = {};
			chunk.first_splat = first;
			chunk.splat_count = MIN(CHUNK_SPLATS, p_count - first);
			chunk.parent = NO_PARENT;
			AABB aabb = get_splat_aabb(p_splats[first]);
			for (uint32_t i = 1; i < chunk.splat_count; i++) {
				aabb.merge_with(get_splat_aabb(p_splats[first + i]));
			}
			chunk.set_aabb(aabb);
			chunks.push_back(chunk);
		}
		return chunks;
	}

	static uint32_t pack_sh_coefficient(float p_coefficient, float p_sh_scale) {
		const float normalized = p_sh_scale > 0.0f ? p_coefficient / p_sh_scale : 0.0f;
		return uint32_t(CLAMP(int(Math::round(normalized * SH_QUANTIZED_MAX)), -SH_QUANTIZED_MAX, SH_QUANTIZED_MAX) + SH_QUANTIZED_MAX);
	}

	// Baked light is separate from the splats, so that several of them can share the same ones. It has this for each splat.
	struct PackedPaint {
		uint32_t tint; // What the color is multiplied by, see pack_tint().
		uint32_t normal; // Of the surface that the splat lies on, see pack_normal().
	};
	static_assert(sizeof(PackedPaint) == 8);

	// Tints aren't lower than this, which already looks black.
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

	// Only the brightest component, with 8 bits.
	static uint8_t get_tint_level(uint32_t p_packed) {
		return MAX(MAX(p_packed & 1023, (p_packed >> 10) & 1023), (p_packed >> 20) & 1023) >> 2;
	}

	// How bright the baked light of each chunk is, up to 1. Differences between its splats and the original ones are as much
	// harder to see. Takes the levels of the tints, and is never lower than for the chunks below, like the error.
	static LocalVector<float> get_chunk_brightness(const LocalVector<Chunk> &p_chunks, const LocalVector<uint8_t> &p_tint_levels) {
		float squares[256];
		for (int i = 0; i < 256; i++) {
			const float tint = Math::pow(2.0f, MIN_LOG_TINT + (i * 4 + 1.5f) / 1023.0f * (MAX_LOG_TINT - MIN_LOG_TINT));
			squares[i] = tint * tint;
		}
		LocalVector<float> brightness;
		brightness.resize_initialized(p_chunks.size());
		for (uint32_t i = 0; i < p_chunks.size(); i++) {
			const Chunk &chunk = p_chunks[i];
			float sum = 0.0f;
			for (uint32_t j = 0; j < chunk.splat_count; j++) {
				sum += squares[p_tint_levels[chunk.first_splat + j]];
			}
			brightness[i] = MAX(brightness[i], MIN(Math::sqrt(sum / MAX(chunk.splat_count, 1u)), 1.0f));
			if (chunk.parent != NO_PARENT) {
				brightness[chunk.parent] = MAX(brightness[chunk.parent], brightness[i]);
			}
		}
		return brightness;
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

	// Splats that are too large for how much the light changes are replaced by pieces, which are only drawn together with
	// this light. Their paint comes after the one of all other splats.
	static constexpr uint32_t PAINT_REPLACED_BIT = 1u << 30; // In the tint. The splat has pieces.
	struct BakedLightChunk {
		uint32_t chunk; // The one with the splats that are replaced. Never decreases.
		uint32_t first_splat; // Of the pieces.
		uint32_t splat_count; // Up to CHUNK_SPLATS.
	};
	static_assert(sizeof(BakedLightChunk) == 12);

	// Highlights are optional. They start with the lights, followed by a value for each splat, in the order of the paint.
	struct HighlightLight {
		float position[3]; // All of this is in the space of the splats.
		float inv_range; // 0 if it's directional.
		float color[3]; // At a distance of 1.
		float attenuation;
		float direction[3];
		float cos_spot_angle;
		float half_width[3]; // Of area lights.
		float size; // Radius, or its tangent for directional lights.
		float half_height[3];
		float inv_spot_attenuation; // 0 if it isn't a spot.
	};
	static_assert(sizeof(HighlightLight) == 80);

	static constexpr uint32_t MAX_HIGHLIGHT_LIGHTS = 255;
	static constexpr int SPLAT_HIGHLIGHT_LIGHTS = 2;

	// From the lowest to the highest bits: the lights that matter most, how much of each of them is visible, and how glossy
	// the splat is. Lights have 8 bits each and start at 1, 0 is none. Their visibility has 5 bits, and the gloss 6 bits.
	static uint32_t pack_highlight(const uint32_t (&p_lights)[SPLAT_HIGHLIGHT_LIGHTS], const float (&p_visibilities)[SPLAT_HIGHLIGHT_LIGHTS], float p_gloss) {
		uint32_t packed = uint32_t(Math::round(CLAMP(p_gloss, 0.0f, 1.0f) * 63.0f)) << 26;
		for (int i = 0; i < SPLAT_HIGHLIGHT_LIGHTS; i++) {
			const uint32_t visibility = Math::round(CLAMP(p_visibilities[i], 0.0f, 1.0f) * 31.0f);
			if (visibility > 0) {
				packed |= (p_lights[i] << (i * 8)) | (visibility << (16 + i * 5));
			}
		}
		return packed;
	}

	// The light that splats shine on models, at a point of a grid. White paint that faces a direction, in the space of the
	// splats, is as bright as the sum of the first term, and the other ones multiplied by these, in this order:
	// y, z, x, x * y, y * z, 3 * z * z - 1, x * z, x * x - y * y
	static constexpr int PROBE_TERMS = 9;
	struct LightProbe {
		uint16_t light[PROBE_TERMS][3]; // RGB, as half floats.
		uint16_t coverage; // As half float. How much of the surroundings are splats, the rest lets the light of the environment through.
	};
	static constexpr int PROBE_TEXELS = 7; // With 4 half floats each.
	static_assert(sizeof(LightProbe) == PROBE_TEXELS * 4 * sizeof(uint16_t));
	static constexpr int MAX_AXIS_PROBES = 256; // Limited by the size of 3D textures, which have the texels one after the other along the last axis.

	virtual RID gaussian_splat_allocate() { return RID(); }
	virtual void gaussian_splat_initialize(RID p_rid) {}
	virtual void gaussian_splat_free(RID p_rid) {}

	virtual void gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks) {}
	// Only loads what is needed for the views that were rendered recently.
	virtual void gaussian_splat_set_file(RID p_gaussian_splat, const Ref<GaussianSplatFile> &p_file) {}
	virtual AABB gaussian_splat_get_aabb(RID p_gaussian_splat) const { return AABB(); }

	virtual RID gaussian_splat_baked_light_allocate() { return RID(); }
	virtual void gaussian_splat_baked_light_initialize(RID p_rid) {}
	virtual void gaussian_splat_baked_light_free(RID p_rid) {}
	virtual void gaussian_splat_baked_light_set_data(RID p_baked_light, int p_count, int p_sh_degree, const Vector<uint8_t> &p_paint, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_highlights) {}
	virtual void gaussian_splat_baked_light_set_probes(RID p_baked_light, const AABB &p_bounds, const Vector3i &p_size, const Vector<uint8_t> &p_captured, const Vector<uint8_t> &p_lit) {}

	virtual RID gaussian_splat_instance_create(RID p_gaussian_splat) { return RID(); }
	virtual void gaussian_splat_instance_free(RID p_instance) {}
	virtual void gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform, bool p_teleported) {}
	virtual void gaussian_splat_instance_set_layer_mask(RID p_instance, uint32_t p_mask) {}
	virtual void gaussian_splat_instance_set_lighting(RID p_instance, const Color &p_captured_light, float p_scene_light_energy, float p_surface_shading, float p_captured_reflections) {}
	virtual void gaussian_splat_instance_set_lod_bias(RID p_instance, float p_lod_bias) {}
	virtual void gaussian_splat_instance_set_baked_light(RID p_instance, RID p_baked_light, RID p_second_baked_light, float p_blend, float p_highlight_energy, float p_highlight_roughness, float p_highlight_min_gloss) {}
	virtual void gaussian_splat_instance_set_relief(RID p_instance, RID p_height_texture, RID p_paint_texture, const Transform3D &p_area, float p_depth) {}

	// Instances that survived culling for the view about to be rendered. Set right before the scene is
	// rendered and cleared right after, so the scene renderer interface doesn't need to know about splats.
	virtual void set_visible_instances(const PagedArray<RID> *p_instances) {}

	virtual ~RendererGaussianSplatStorage() {}
};
