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

	Vector<uint8_t> data;
	uint32_t splats_hash = 0;

	void _set_data(const Vector<uint8_t> &p_data);
	void _set_splats_hash(uint32_t p_hash);

protected:
	static void _bind_methods();

public:
	// One value per splat, packed as RGBE9995. The hash is the one of the splats it was made for.
	void set_data(const Vector<uint8_t> &p_data, uint32_t p_splats_hash);
	const Vector<uint8_t> &get_data() const { return data; }

	uint32_t get_splats_hash() const { return splats_hash; }
	bool is_made_for(const Ref<GaussianSplatData> &p_splats) const;

	int get_splat_count() const;
	Color get_splat_light(int p_index) const;
};
