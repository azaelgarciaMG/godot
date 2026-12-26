/**************************************************************************/
/*  resource_importer_gaussian_splat.cpp                                  */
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

#ifdef TOOLS_ENABLED

#include "resource_importer_gaussian_splat.h"

#include "gaussian_splat_ply.h"

#include "core/io/file_access.h"
#include "core/io/resource_saver.h"

String ResourceImporterGaussianSplat::get_importer_name() const {
	return "gaussian_splat";
}

String ResourceImporterGaussianSplat::get_visible_name() const {
	return "Gaussian Splat";
}

void ResourceImporterGaussianSplat::get_recognized_extensions(List<String> *p_extensions) const {
	p_extensions->push_back("ply");
}

String ResourceImporterGaussianSplat::get_save_extension() const {
	return "gsplat";
}

String ResourceImporterGaussianSplat::get_resource_type() const {
	return GaussianSplatData::get_class_static();
}

int ResourceImporterGaussianSplat::get_format_version() const {
	return 4; // Increase when changing the layout described in `RendererGaussianSplatStorage` or `GaussianSplatFile`.
}

void ResourceImporterGaussianSplat::get_import_options(const String &p_path, List<ImportOption> *r_options, int p_preset) const {
	r_options->push_back(ImportOption(PropertyInfo(Variant::BOOL, "flip_y_z"), true));
	r_options->push_back(ImportOption(PropertyInfo(Variant::INT, "max_sh_degree", PROPERTY_HINT_RANGE, "0,3,1"), 3));
	r_options->push_back(ImportOption(PropertyInfo(Variant::FLOAT, "min_opacity", PROPERTY_HINT_RANGE, "0,0.5,0.001"), 0.02));
}

bool ResourceImporterGaussianSplat::get_option_visibility(const String &p_path, const String &p_option, const HashMap<StringName, Variant> &p_options) const {
	return true;
}

Error ResourceImporterGaussianSplat::import(ResourceUID::ID p_source_id, const String &p_source_file, const String &p_save_path, const HashMap<StringName, Variant> &p_options, List<String> *r_platform_variants, List<String> *r_gen_files, Variant *r_metadata) {
	Error err;
	Ref<FileAccess> file = FileAccess::open(p_source_file, FileAccess::READ, &err);
	ERR_FAIL_COND_V_MSG(err != OK, err, vformat("Cannot open file \"%s\".", p_source_file));

	GaussianSplatPLY::Options options;
	options.flip_y_z = p_options["flip_y_z"];
	options.max_sh_degree = p_options["max_sh_degree"];
	options.min_opacity = p_options["min_opacity"];

	Ref<GaussianSplatData> data;
	data.instantiate();
	err = GaussianSplatPLY::load(file, options, data);
	ERR_FAIL_COND_V_MSG(err != OK, err, vformat("Cannot import \"%s\" as Gaussian splats.", p_source_file));

	return ResourceSaver::save(data, p_save_path + "." + get_save_extension());
}

#endif // TOOLS_ENABLED
