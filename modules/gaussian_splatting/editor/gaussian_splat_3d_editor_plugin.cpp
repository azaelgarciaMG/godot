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
	const Ref<GaussianSplatBakedLight> light = node->get_baked_light();
	if (light.is_valid() && light->get_path().is_resource_file()) {
		_bake_to_file(light->get_path());
		return;
	}

	const Node *scene_root = EditorNode::get_singleton()->get_edited_scene();
	const String scene_path = scene_root ? scene_root->get_scene_file_path() : String();
	const String directory = scene_path.is_empty() ? "res://" : scene_path.get_basename() + "_";
	file_dialog->set_current_path(directory + String(node->get_name()).to_snake_case().validate_filename() + "_light.res");
	file_dialog->popup_file_dialog();
}

void GaussianSplat3DEditorPlugin::_bake_to_file(const String &p_path) {
	GaussianSplat3D *node = ObjectDB::get_instance<GaussianSplat3D>(node_id);
	Node *scene_root = EditorNode::get_singleton()->get_edited_scene();
	if (!node || !scene_root) {
		return;
	}

	if (node->get_splats().is_valid() && node->get_splats()->get_path() == p_path) {
		EditorNode::get_singleton()->show_warning(TTR("The light can't replace the Gaussian splats that it's baked for.\nChoose another file."));
		return;
	}

	String error;
	GaussianSplatLightBaker baker;
	Ref<GaussianSplatBakedLight> baked;
	{
		EditorProgress progress("bake_gaussian_splat_light", TTR("Bake Gaussian Splat Light"), 1000, true);
		const auto step = [](float p_progress, const String &p_description, void *p_userdata) {
			return static_cast<EditorProgress *>(p_userdata)->step(p_description, int(p_progress * 1000), false);
		};
		baked = baker.bake(node, scene_root, step, &progress, error);
	}
	if (baked.is_null()) {
		if (!error.is_empty()) {
			EditorNode::get_singleton()->show_warning(error);
		}
		return;
	}

	const Error err = ResourceSaver::save(baked, p_path);
	if (err != OK) {
		EditorNode::get_singleton()->show_warning(vformat(TTR("Can't save the baked light to \"%s\" (error: %s)."), p_path, error_names[err]));
		return;
	}

	// Update what is already loaded from that file, so everything that uses it keeps doing so. There is nothing
	// to undo then, just like when baking other kinds of light, as the file was overwritten.
	const uint64_t size = baked->get_video_memory_size();
	baked = ResourceCache::get_ref(p_path);
	if (baked.is_valid()) {
		baked->reload_from_file();
	} else {
		baked = ResourceLoader::load(p_path);
	}
	ERR_FAIL_COND(baked.is_null());

	if (node->get_baked_light() != baked) {
		EditorUndoRedoManager *undo_redo = EditorUndoRedoManager::get_singleton();
		undo_redo->create_action(TTR("Bake Gaussian Splat Light"));
		undo_redo->add_do_property(node, "baked_light", baked);
		undo_redo->add_undo_property(node, "baked_light", node->get_baked_light());
		undo_redo->commit_action();
	}

	if (baker.get_light_count() == 0) {
		EditorToaster::get_singleton()->popup_str(TTR("There are no static lights, so only the light that the splats shine on models was baked.") + " " + vformat(TTR("The light uses %s of video memory."), String::humanize_size(size)), EditorToaster::SEVERITY_WARNING);
		return;
	}

	const String message = vformat(TTRN("Baked %d light.", "Baked %d lights.", baker.get_light_count()), baker.get_light_count()) + " " + vformat(TTR("The light uses %s of video memory."), String::humanize_size(size));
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
	bake->set_tooltip_text(TTR("Bakes the lights with a static bake mode, so that there is no lighting to calculate for them while rendering. The splats don't change, and can be used with other light in other scenes."));
	bake->hide();
	bake->connect(SceneStringName(pressed), callable_mp(this, &GaussianSplat3DEditorPlugin::_bake_pressed));
	add_control_to_container(CONTAINER_SPATIAL_EDITOR_MENU, bake);

	file_dialog = memnew(EditorFileDialog);
	file_dialog->set_file_mode(EditorFileDialog::FILE_MODE_SAVE_FILE);
	file_dialog->add_filter("*.res", TTR("Baked Light"));
	file_dialog->set_title(TTR("Save Baked Light"));
	file_dialog->connect("file_selected", callable_mp(this, &GaussianSplat3DEditorPlugin::_bake_to_file));
	bake->add_child(file_dialog);
}
