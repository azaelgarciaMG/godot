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

#include "core/templates/local_vector.h"
#include "core/templates/rid_owner.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"
#include "servers/rendering/storage/utilities.h"

namespace RendererRD {

class GaussianSplatStorage : public RendererGaussianSplatStorage {
public:
	struct GaussianSplat {
		uint32_t count = 0;
		int sh_degree = 0;
		RID splat_buffer;
		RID sh_buffer;
		RID paint_buffer; // Null if there is no baked light in their colors.
		bool paint_has_normals = false;
		AABB aabb;
		LocalVector<Chunk> chunks;
		Dependency dependency;
	};

	struct Instance {
		RID gaussian_splat;
		Transform3D transform;
		uint32_t layer_mask = 1;
		Color captured_light = Color(1, 1, 1); // Linear.
		float scene_light_energy = 1.0f;
		float surface_shading = 0.0f;
		float lod_bias = 1.0f;
		Transform3D baked_light_transform; // From the unit cube.
		Vector3i baked_light_size;
		RID baked_light_textures[BAKED_LIGHT_TEXTURE_MAX]; // Null if there is none.
		RID normal_buffer; // Same.
		uint32_t normal_count = 0;
	};

private:
	static inline GaussianSplatStorage *singleton = nullptr;

	mutable RID_Owner<GaussianSplat, true> gaussian_splat_owner;
	mutable RID_Owner<Instance> instance_owner;

	const PagedArray<RID> *visible_instances = nullptr;

	void _clear_data(GaussianSplat *p_gaussian_splat);
	void _clear_baked_light(Instance *p_instance);

public:
	static GaussianSplatStorage *get_singleton() { return singleton; }

	virtual RID gaussian_splat_allocate() override;
	virtual void gaussian_splat_initialize(RID p_rid) override;
	virtual void gaussian_splat_free(RID p_rid) override;

	virtual void gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_paint) override;
	virtual AABB gaussian_splat_get_aabb(RID p_gaussian_splat) const override;

	virtual RID gaussian_splat_instance_create(RID p_gaussian_splat) override;
	virtual void gaussian_splat_instance_free(RID p_instance) override;
	virtual void gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform) override;
	virtual void gaussian_splat_instance_set_layer_mask(RID p_instance, uint32_t p_mask) override;
	virtual void gaussian_splat_instance_set_lighting(RID p_instance, const Color &p_captured_light, float p_scene_light_energy, float p_surface_shading) override;
	virtual void gaussian_splat_instance_set_lod_bias(RID p_instance, float p_lod_bias) override;
	virtual void gaussian_splat_instance_set_baked_light(RID p_instance, const Transform3D &p_transform, const Vector3i &p_size, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_normals) override;

	virtual void set_visible_instances(const PagedArray<RID> *p_instances) override { visible_instances = p_instances; }
	const PagedArray<RID> *get_visible_instances() const { return visible_instances; }

	bool owns_gaussian_splat(RID p_rid) const { return gaussian_splat_owner.owns(p_rid); }
	const GaussianSplat *get_gaussian_splat(RID p_rid) const { return gaussian_splat_owner.get_or_null(p_rid); }
	const Instance *get_instance(RID p_rid) const { return instance_owner.get_or_null(p_rid); }
	Dependency *gaussian_splat_get_dependency(RID p_gaussian_splat) const;

	GaussianSplatStorage();
	virtual ~GaussianSplatStorage();
};

} // namespace RendererRD
