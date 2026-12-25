/**************************************************************************/
/*  gaussian_splat_lod.h                                                  */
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
#include "core/templates/local_vector.h"
#include "core/templates/vector.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

// Prepares splats for the renderer. First they are sorted, so that chunks of consecutive ones are small and can be
// culled. Then chunks are merged in pairs, with half of the splats in the result. Doing the same with those chunks
// results in a tree, where the renderer picks the ones with just enough detail for their size on the screen.
class GaussianSplatLOD {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;
	using PackedPaint = RendererGaussianSplatStorage::PackedPaint;
	using Chunk = RendererGaussianSplatStorage::Chunk;

	static constexpr uint32_t CHUNK_SPLATS = RendererGaussianSplatStorage::CHUNK_SPLATS;
	static constexpr int MAX_COEFFICIENTS = ((RendererGaussianSplatStorage::MAX_SH_DEGREE + 1) * (RendererGaussianSplatStorage::MAX_SH_DEGREE + 1) - 1) * 3;
	// Splats larger than this, relative to the usual size, are kept apart from others. They would make the bounds of
	// their chunks too large.
	static constexpr float LARGE_SPLAT = 8.0f;
	// How bad it is to merge splats with different colors, compared to those far away from each other.
	static constexpr float COLOR_WEIGHT = 4.0f;
	static constexpr float SHAPE_WEIGHT = 1.0f;
	// How much the contrast within a chunk matters for its error. The usual contrast makes pictures differ by about
	// 45 dB from the original splats at the default LOD threshold.
	static constexpr float USUAL_CONTRAST = 0.25f;
	static constexpr float USUAL_BAKED_CONTRAST = 0.3f; // Baked light adds contrast, so this results in the same quality.
	static constexpr float MIN_CONTRAST_FACTOR = 0.5f;
	static constexpr float MAX_CONTRAST_FACTOR = 5.0f;
	// Dark splats still need some detail, as a real-time light can reach them. This is how much of their color without
	// baked light counts.
	static constexpr float ORIGINAL_COLOR_WEIGHT = 0.5f;
	// Merged splats don't have a normal if those of the original ones mostly cancel out.
	static constexpr float MIN_NORMAL_LENGTH = 0.3f;

	struct SortedSplat {
		uint64_t key = 0;
		uint32_t index = 0;
		bool operator<(const SortedSplat &p_other) const { return key != p_other.key ? key < p_other.key : index < p_other.index; }
	};

	struct Children {
		uint32_t chunks[2] = {};
	};

public:
	// A splat, or several that were merged.
	struct Cluster {
		float mass = 0.0f; // How much it adds to the picture. This is the opacity times the area.
		float opacity = 0.0f; // If all of its splats were in the same place.
		float position[3] = {};
		float covariance[6] = {}; // XX, YY, ZZ, XY, XZ, YZ.
		float color[3] = {};
		float visible_color[3] = {}; // What differences are judged by. Not the same if there is baked light.
		float variance = 0.0f; // Average squared distance to the original splats.

		static Cluster from_splat(const PackedSplat &p_splat);
		PackedSplat to_splat() const; // Without spherical harmonics.
		void merge(const Cluster &p_other);
		float get_cost(const Cluster &p_other) const; // Of merging both.
	};

private:
	int sh_degree = 0;
	uint32_t sh_stride = 0;
	int coefficient_count = 0;

	Vector<uint8_t> splats;
	Vector<uint8_t> sh;
	Vector<uint8_t> paint; // Can be empty.
	PackedSplat *splats_write = nullptr;
	uint8_t *sh_write = nullptr;
	PackedPaint *paint_write = nullptr;
	LocalVector<float> variances; // Per splat.
	LocalVector<Chunk> chunks;
	LocalVector<Children> children; // Per chunk.
	uint32_t first_chunk = 0; // Of the current level.

	void _sort(const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_paint, uint32_t p_count);
	void _find_bounds(uint32_t p_index, void *p_userdata);
	void _merge_chunks(uint32_t p_index, void *p_userdata);

public:
	// The original splats come first in the result, but in another order. Coarser ones follow. Paint is optional.
	Error build(const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, int p_sh_degree, const Vector<uint8_t> &p_paint = Vector<uint8_t>());

	const Vector<uint8_t> &get_splats() const { return splats; }
	const Vector<uint8_t> &get_sh() const { return sh; }
	const Vector<uint8_t> &get_paint() const { return paint; }
	Vector<uint8_t> get_chunks() const;
	AABB get_aabb() const { return chunks.is_empty() ? AABB() : chunks[chunks.size() - 1].get_aabb(); }
};
