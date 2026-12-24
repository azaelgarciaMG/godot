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

#include "core/io/resource.h"
#include "scene/resources/3d/gaussian_splat_data.h"

class GaussianSplatBakedLight : public Resource {
	GDCLASS(GaussianSplatBakedLight, Resource);

	Transform3D transform;
	Vector3i size;
	Vector<uint8_t> data;
	Vector<uint8_t> normals;
	uint32_t splats_hash = 0;

	void _set_grid(const Dictionary &p_grid);
	Dictionary _get_grid() const;

protected:
	static void _bind_methods();

public:
	// The transform is from the unit cube to the node. See RendererGaussianSplatStorage for the layout of the
	// data. Normals are optional, there is one for each splat as packed by pack_normal(). The hash is the one of
	// the splats that light was baked for.
	Error set_grid(const Transform3D &p_transform, const Vector3i &p_size, const Vector<uint8_t> &p_data, const Vector<uint8_t> &p_normals, uint32_t p_splats_hash);
	Transform3D get_grid_transform() const { return transform; }
	Vector3i get_grid_size() const { return size; }
	const Vector<uint8_t> &get_grid_data() const { return data; }
	const Vector<uint8_t> &get_normals() const { return normals; }
	uint32_t get_splats_hash() const { return splats_hash; }

	bool is_made_for(const Ref<GaussianSplatData> &p_splats) const;
	Color get_light(const Vector3 &p_position) const;
};
