/**************************************************************************/
/*  gaussian_splat_3d_editor_plugin.cpp                                   */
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

#include "gaussian_splat_3d_editor_plugin.h"

#include "gaussian_splat_light_baker.h"

#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/object/callable_mp.h"
#include "editor/editor_node.h"
#include "editor/editor_string_names.h"
#include "editor/editor_undo_redo_manager.h"
#include "editor/gui/editor_file_dialog.h"
#include "editor/gui/editor_toaster.h"
#include "scene/gui/button.h"

void GaussianSplat3DEditorPlugin::_bake_pressed() {
	GaussianSplat3D *node = ObjectDB::get_instance<GaussianSplat3D>(node_id);
	if (!node) {
		return;
	}

	// Bake to the same file as the last time.
	const Ref<GaussianSplatData> splats = node->get_splats();
	if (splats.is_valid() && splats->has_baked_light() && splats->get_path().is_resource_file()) {
		_bake_to_file(splats->get_path());
		return;
	}

	const Node *scene_root = EditorNode::get_singleton()->get_edited_scene();
	const String scene_path = scene_root ? scene_root->get_scene_file_path() : String();
	const String directory = scene_path.is_empty() ? "res://" : scene_path.get_basename() + "_";
	file_dialog->set_current_path(directory + String(node->get_name()).to_snake_case().validate_filename() + "_baked.res");
	file_dialog->popup_file_dialog();
}

Ref<GaussianSplatData> GaussianSplat3DEditorPlugin::_get_source(const Ref<GaussianSplatData> &p_splats, String &r_error) {
	if (p_splats.is_null()) {
		return p_splats; // The baker has an error for this.
	}
	if (!p_splats->has_baked_light()) {
		// They are replaced in the scene, so without a file they would be gone.
		if (!p_splats->get_path().is_resource_file()) {
			r_error = TTR("The Gaussian splats have to be saved to a file before baking light, as they are needed to bake again.");
			return Ref<GaussianSplatData>();
		}
		return p_splats;
	}

	const Dictionary settings = p_splats->get_bake_settings();
	const String path = settings.get("source_path", String());
	Ref<GaussianSplatData> source;
	for (const String &file : { String(settings.get("source", String())), path }) {
		if (source.is_null() && !file.is_empty() && ResourceLoader::exists(file)) {
			source = ResourceLoader::load(file);
		}
	}
	if (source.is_null() || source->has_baked_light()) {
		r_error = vformat(TTR("Can't find the Gaussian splats without baked light, which were at \"%s\".\nAssign them to the Splats property to bake again."), path);
		return Ref<GaussianSplatData>();
	}
	return source;
}

void GaussianSplat3DEditorPlugin::_bake_to_file(const String &p_path) {
	GaussianSplat3D *node = ObjectDB::get_instance<GaussianSplat3D>(node_id);
	Node *scene_root = EditorNode::get_singleton()->get_edited_scene();
	if (!node || !scene_root) {
		return;
	}

	String error;
	const Ref<GaussianSplatData> source = _get_source(node->get_splats(), error);
	if (error.is_empty() && source.is_valid() && source->get_path() == p_path) {
		error = TTR("The splats with baked light can't replace the original ones, as they are needed to bake again.\nChoose another file.");
	}
	if (!error.is_empty()) {
		EditorNode::get_singleton()->show_warning(error);
		return;
	}

	GaussianSplatLightBaker baker;
	Ref<GaussianSplatData> baked;
	{
		EditorProgress progress("bake_gaussian_splat_light", TTR("Bake Gaussian Splat Light"), 1000, true);
		const auto step = [](float p_progress, const String &p_description, void *p_userdata) {
			return static_cast<EditorProgress *>(p_userdata)->step(p_description, int(p_progress * 1000), false);
		};
		baked = baker.paint(node, source, scene_root, step, &progress, error);
	}
	if (baked.is_null()) {
		if (!error.is_empty()) {
			EditorNode::get_singleton()->show_warning(error);
		}
		return;
	}

	const Error err = ResourceSaver::save(baked, p_path, ResourceSaver::FLAG_COMPRESS);
	if (err != OK) {
		EditorNode::get_singleton()->show_warning(vformat(TTR("Can't save the splats with baked light to \"%s\" (error: %s)."), p_path, error_names[err]));
		return;
	}

	// Update what is already loaded from that file, so everything that uses it keeps doing so. There is nothing
	// to undo then, just like when baking other kinds of light, as the file was overwritten.
	Ref<GaussianSplatData> loaded = ResourceCache::get_ref(p_path);
	if (loaded.is_valid()) {
		loaded->set_packed_data(baked->get_splat_count(), baked->get_sh_degree(), baked->get_packed_splats(), baked->get_packed_sh(), baked->get_aabb(), baked->get_packed_chunks(), baked->get_packed_paint());
		loaded->set_bake_settings(baked->get_bake_settings());
		baked = loaded;
	} else {
		baked->set_path(p_path, true);
	}

	if (node->get_splats() != baked || node->get_baked_light().is_valid()) {
		EditorUndoRedoManager *undo_redo = EditorUndoRedoManager::get_singleton();
		undo_redo->create_action(TTR("Bake Gaussian Splat Light"));
		undo_redo->add_do_property(node, "splats", baked);
		undo_redo->add_do_property(node, "baked_light", Ref<GaussianSplatBakedLight>());
		undo_redo->add_undo_property(node, "splats", node->get_splats());
		undo_redo->add_undo_property(node, "baked_light", node->get_baked_light());
		undo_redo->commit_action();
	}

	const uint64_t memory = baked->get_packed_splats().size() + baked->get_packed_sh().size() + baked->get_packed_chunks().size() + baked->get_packed_paint().size();
	const String message = vformat(TTRN("Baked %d light.", "Baked %d lights.", baker.get_light_count()), baker.get_light_count()) + " " + vformat(TTR("There are %d splats, which use %s of video memory."), baked->get_splat_count(), String::humanize_size(memory));
	if (baker.get_cell_size() > node->get_bake_cell_size()) {
		EditorToaster::get_singleton()->popup_str(message + " " + vformat(TTR("The cell size was increased to %s m, as the scene is too large for smaller cells."), String::num(baker.get_cell_size(), 3)), EditorToaster::SEVERITY_WARNING);
	} else {
		EditorToaster::get_singleton()->popup_str(message);
	}
}

void GaussianSplat3DEditorPlugin::edit(Object *p_object) {
	const GaussianSplat3D *node = Object::cast_to<GaussianSplat3D>(p_object);
	node_id = node ? node->get_instance_id() : ObjectID();
}

bool GaussianSplat3DEditorPlugin::handles(Object *p_object) const {
	return Object::cast_to<GaussianSplat3D>(p_object) != nullptr;
}

void GaussianSplat3DEditorPlugin::make_visible(bool p_visible) {
	bake->set_visible(p_visible);
}

GaussianSplat3DEditorPlugin::GaussianSplat3DEditorPlugin() {
	bake = memnew(Button);
	bake->set_theme_type_variation(SceneStringName(FlatButton));
	bake->set_button_icon(EditorNode::get_singleton()->get_editor_theme()->get_icon(SNAME("Bake"), EditorStringName(EditorIcons)));
	bake->set_text(TTR("Bake Light"));
	bake->set_tooltip_text(TTR("Bakes the lights with a static bake mode, by changing the colors of the splats. There is no lighting to calculate for them while rendering then."));
	bake->hide();
	bake->connect(SceneStringName(pressed), callable_mp(this, &GaussianSplat3DEditorPlugin::_bake_pressed));
	add_control_to_container(CONTAINER_SPATIAL_EDITOR_MENU, bake);

	file_dialog = memnew(EditorFileDialog);
	file_dialog->set_file_mode(EditorFileDialog::FILE_MODE_SAVE_FILE);
	file_dialog->add_filter("*.res", TTR("Gaussian Splats"));
	file_dialog->set_title(TTR("Save Splats with Baked Light"));
	file_dialog->connect("file_selected", callable_mp(this, &GaussianSplat3DEditorPlugin::_bake_to_file));
	bake->add_child(file_dialog);
}
