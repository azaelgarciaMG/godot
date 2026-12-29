/**************************************************************************/
/*  gaussian_splat_baked_light.h                                          */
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

#include "scene/resources/3d/gaussian_splat_data.h"

// The light of static lights on splats, see `RendererGaussianSplatStorage::PackedPaint`. It also has the light that splats shine
// on models, see `RendererGaussianSplatStorage::LightProbe`. If there were no static lights, that's the only one.
class GaussianSplatBakedLight : public Resource {
	GDCLASS(GaussianSplatBakedLight, Resource);

	RID baked_light;

	int packed_splat_count = 0;
	int piece_count = 0;
	int chunk_count = 0;
	int sh_degree = 0;
	int64_t source_hash = 0;
	Dictionary bake_settings;
	// Compressed, as the renderer has the rest.
	Vector<uint8_t> paint;
	Vector<uint8_t> splats;
	Vector<uint8_t> sh;
	Vector<uint8_t> chunks;
	Vector<uint8_t> highlight_lights; // Not compressed. Empty if there are no highlights.
	Vector<uint8_t> highlights;
	AABB probe_bounds;
	Vector3i probe_size;
	Vector<uint8_t> captured_probes;
	Vector<uint8_t> lit_probes;

	static bool _is_valid_probe_size(const Vector3i &p_size);
	uint32_t _get_probe_count() const { return probe_size.x * probe_size.y * probe_size.z; }
	void _set_data(const Dictionary &p_data);
	Dictionary _get_data() const;

protected:
	static void _bind_methods();

public:
	struct PackedData {
		Vector<uint8_t> paint; // Of all splats with their lower levels of detail, and then of the pieces.
		Vector<uint8_t> splats; // The pieces.
		Vector<uint8_t> sh;
		Vector<uint8_t> chunks;
		Vector<uint8_t> highlights; // Optional, for the same splats as the paint. Starts with the lights.
		// Optional. How many probes there are along each axis, and the bounds from the first to the last one, in the space of the splats.
		Vector3i probe_size;
		AABB probe_bounds;
		Vector<uint8_t> captured_probes; // The light of the original colors.
		Vector<uint8_t> lit_probes; // The light of the splats with this paint. Empty if there is none.
	};

	Error set_packed_data(const Ref<GaussianSplatData> &p_source, const PackedData &p_data);
	PackedData get_packed_data() const; // Slow, as this decompresses it.

	bool is_made_for(const Ref<GaussianSplatData> &p_splats) const;

	// How light was baked, to know when it's outdated. See `GaussianSplat3D`.
	void set_bake_settings(const Dictionary &p_settings);
	Dictionary get_bake_settings() const { return bake_settings; }

	uint64_t get_video_memory_size() const;

	virtual RID get_rid() const override { return baked_light; }

	GaussianSplatBakedLight();
	~GaussianSplatBakedLight();

private:
	void _update_renderer(const PackedData &p_data);
};
