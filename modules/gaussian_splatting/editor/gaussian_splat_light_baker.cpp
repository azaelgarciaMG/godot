/**************************************************************************/
/*  gaussian_splat_light_baker.cpp                                        */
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

#include "gaussian_splat_light_baker.h"

#include "gaussian_splat_painter.h"

#include "core/config/project_settings.h"
#include "core/io/image.h"
#include "core/math/static_raycaster.h"
#include "core/object/worker_thread_pool.h"
#include "scene/3d/light_3d.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/multimesh_instance_3d.h"
#include "scene/resources/3d/world_3d.h"
#include "scene/resources/camera_attributes.h"
#include "scene/resources/material.h"
#include "scene/resources/multimesh.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

void GaussianSplatLightBaker::_add_light(Light3D *p_light) {
	// Same rules as for lightmaps.
	if (p_light->get_bake_mode() != Light3D::BAKE_STATIC || p_light->is_editor_only() || !(p_light->get_cull_mask() & node->get_layer_mask())) {
		return;
	}

	const Transform3D light_transform = p_light->get_global_transform();
	const bool use_physical_light_units = GLOBAL_GET("rendering/lights_and_shadows/use_physical_light_units");

	Light light;
	light.name = p_light->get_name();
	light.position = light_transform.origin;
	light.direction = -light_transform.basis.get_column(Vector3::AXIS_Z).normalized();
	light.size = p_light->get_param(Light3D::PARAM_SIZE);
	light.range = MAX(p_light->get_param(Light3D::PARAM_RANGE), 0.001f);
	light.attenuation = p_light->get_param(Light3D::PARAM_ATTENUATION);
	light.shadow = p_light->has_shadow();
	light.shadow_opacity = p_light->get_param(Light3D::PARAM_SHADOW_OPACITY);
	light.shadow_bias = p_light->get_param(Light3D::PARAM_SHADOW_BIAS);
	light.shadow_caster_mask = p_light->get_shadow_caster_mask();

	// The conversion of units has to match LightStorage. Lambertian surfaces divide by pi, which cancels out
	// when not using physical units.
	Color color = p_light->get_color().srgb_to_linear();
	float energy = p_light->get_param(Light3D::PARAM_ENERGY) * (p_light->is_negative() ? -1.0f : 1.0f);
	if (use_physical_light_units) {
		color *= p_light->get_correlated_color().srgb_to_linear();
		energy *= p_light->get_param(Light3D::PARAM_INTENSITY) / float(Math::PI);
	}

	if (DirectionalLight3D *directional_light = Object::cast_to<DirectionalLight3D>(p_light)) {
		if (directional_light->get_sky_mode() == DirectionalLight3D::SKY_MODE_SKY_ONLY) {
			return;
		}
		light.type = Light::TYPE_DIRECTIONAL;
		light.size = Math::tan(Math::deg_to_rad(light.size));
	} else if (Object::cast_to<OmniLight3D>(p_light)) {
		light.type = Light::TYPE_OMNI;
		if (use_physical_light_units) {
			energy /= float(Math::PI) * 4.0f;
		}
	} else if (Object::cast_to<SpotLight3D>(p_light)) {
		light.type = Light::TYPE_SPOT;
		light.cos_spot_angle = Math::cos(Math::deg_to_rad(p_light->get_param(Light3D::PARAM_SPOT_ANGLE)));
		light.inv_spot_attenuation = 1.0f / p_light->get_param(Light3D::PARAM_SPOT_ATTENUATION);
		if (use_physical_light_units) {
			energy /= float(Math::PI);
		}
	} else if (AreaLight3D *area_light = Object::cast_to<AreaLight3D>(p_light)) {
		light.type = Light::TYPE_AREA;
		const Vector2 area_size = area_light->get_area_size();
		if (area_size.x < 1e-4 || area_size.y < 1e-4) {
			return;
		}
		light.area_width = light_transform.basis.get_column(Vector3::AXIS_X).normalized() * area_size.x;
		light.area_height = light_transform.basis.get_column(Vector3::AXIS_Y).normalized() * area_size.y;
		if (area_light->is_area_normalizing_energy()) {
			energy /= area_size.x * area_size.y;
		}
		// The form factor already includes the division by pi.
		energy *= float(Math::PI);
		if (use_physical_light_units) {
			energy /= float(Math::PI) * 2.0f;
		}
		if (area_light->get_area_texture().is_valid()) {
			Ref<Image> image = area_light->get_area_texture()->get_image();
			if (image.is_valid() && !image->is_empty()) {
				image = image->duplicate();
				if (!image->is_compressed() || image->decompress() == OK) {
					// Shadows are blurry, so a few pixels are enough.
					image->clear_mipmaps();
					image->convert(Image::FORMAT_RGBAF);
					image->resize(16, 16, Image::INTERPOLATE_LANCZOS);
					light.area_image = image;
				}
			}
		}
	} else {
		return;
	}

	const Ref<CameraAttributes> camera_attributes = node->get_world_3d()->get_camera_attributes();
	if (camera_attributes.is_valid()) {
		energy *= use_physical_light_units ? camera_attributes->calculate_exposure_normalization() : camera_attributes->get_exposure_multiplier();
	}

	light.color = Vector3(color.r, color.g, color.b) * energy;
	light.indirect_energy = p_light->get_param(Light3D::PARAM_INDIRECT_ENERGY); // The same with physical units.
	lights.push_back(light);
}

void GaussianSplatLightBaker::_add_caster(const Vector<Vector3> &p_vertices, uint32_t p_layers) {
	if (p_vertices.is_empty()) {
		return;
	}
	if (raycaster.is_valid()) {
		raycaster->add_mesh(p_vertices, Vector<int32_t>(), caster_layers.size());
		caster_layers.push_back(p_layers);
	}
	surfaces.add_triangles(p_vertices, node->get_global_transform().xform(source->get_aabb()));
}

static void _append_triangles(const Ref<Mesh> &p_mesh, const MeshInstance3D *p_mesh_instance, const Ref<Material> &p_material_override, const Transform3D &p_transform, Vector<Vector3> &r_vertices) {
	for (int i = 0; i < p_mesh->get_surface_count(); i++) {
		if (p_mesh->surface_get_primitive_type(i) != Mesh::PRIMITIVE_TRIANGLES) {
			continue;
		}

		Ref<BaseMaterial3D> material = p_material_override;
		if (p_mesh_instance) {
			material = p_mesh_instance->get_active_material(i);
		} else if (p_material_override.is_null()) {
			material = p_mesh->surface_get_material(i);
		}
		if (material.is_valid() && material->get_transparency() == BaseMaterial3D::TRANSPARENCY_ALPHA) {
			continue; // Doesn't cast shadows.
		}

		const Array arrays = p_mesh->surface_get_arrays(i);
		if (arrays.size() != Mesh::ARRAY_MAX) {
			continue;
		}
		const Vector<Vector3> vertices = arrays[Mesh::ARRAY_VERTEX];
		const Vector<int> indices = arrays[Mesh::ARRAY_INDEX];
		const int count = (indices.is_empty() ? vertices.size() : indices.size()) / 3 * 3;
		const int first = r_vertices.size();
		r_vertices.resize_initialized(first + count);
		Vector3 *write = r_vertices.ptrw() + first;
		for (int j = 0; j < count; j++) {
			const int index = indices.is_empty() ? j : indices[j];
			ERR_FAIL_INDEX(index, vertices.size());
			write[j] = p_transform.xform(vertices[index]);
		}
	}
}

void GaussianSplatLightBaker::_add_casters(Node *p_node) {
	Node3D *node_3d = Object::cast_to<Node3D>(p_node);
	uint32_t layers = UINT32_MAX;
	Ref<Material> material_override;
	if (const GeometryInstance3D *geometry = Object::cast_to<GeometryInstance3D>(p_node)) {
		if (geometry->get_gi_mode() != GeometryInstance3D::GI_MODE_STATIC || geometry->get_cast_shadows_setting() == GeometryInstance3D::SHADOW_CASTING_SETTING_OFF) {
			return;
		}
		layers = geometry->get_layer_mask();
		material_override = geometry->get_material_override();
	}

	const Transform3D node_transform = node_3d->get_global_transform();
	Vector<Vector3> vertices;
	if (const MeshInstance3D *mesh_instance = Object::cast_to<MeshInstance3D>(p_node)) {
		// Skinned meshes are usually characters, which move.
		if (mesh_instance->get_mesh().is_valid() && mesh_instance->get_skin().is_null()) {
			_append_triangles(mesh_instance->get_mesh(), mesh_instance, material_override, node_transform, vertices);
		}
	} else if (const MultiMeshInstance3D *multimesh_instance = Object::cast_to<MultiMeshInstance3D>(p_node)) {
		const Ref<MultiMesh> multimesh = multimesh_instance->get_multimesh();
		if (multimesh.is_valid() && multimesh->get_mesh().is_valid() && multimesh->get_transform_format() == MultiMesh::TRANSFORM_3D) {
			const int count = multimesh->get_visible_instance_count() >= 0 ? multimesh->get_visible_instance_count() : multimesh->get_instance_count();
			for (int i = 0; i < count; i++) {
				_append_triangles(multimesh->get_mesh(), nullptr, material_override, node_transform * multimesh->get_instance_transform(i), vertices);
			}
		}
	} else if (p_node->is_class("CSGShape3D") || p_node->is_class("GridMap")) {
		const Array meshes = p_node->call("get_meshes");
		for (int i = 0; i + 1 < meshes.size(); i += 2) {
			const Ref<Mesh> mesh = meshes[i + 1];
			if (mesh.is_valid()) {
				_append_triangles(mesh, nullptr, material_override, node_transform * Transform3D(meshes[i]), vertices);
			}
		}
	}
	_add_caster(vertices, layers);
}

void GaussianSplatLightBaker::_find_nodes(Node *p_node, bool p_casters) {
	Node3D *node_3d = Object::cast_to<Node3D>(p_node);
	if (node_3d && node_3d->is_visible_in_tree() && node_3d->get_world_3d() == node->get_world_3d()) {
		if (p_casters) {
			_add_casters(node_3d);
		} else if (Light3D *light = Object::cast_to<Light3D>(p_node)) {
			_add_light(light);
		}
	}

	for (int i = 0; i < p_node->get_child_count(); i++) {
		Node *child = p_node->get_child(i);
		if (child->get_owner()) { // Otherwise it's a helper that isn't part of the scene.
			_find_nodes(child, p_casters);
		}
	}
}

void GaussianSplatLightBaker::_create_samples() {
	// Additive recurrence with the generalized golden ratio. Any range of consecutive samples covers the
	// space evenly, so splats can start anywhere to avoid patterns.
	constexpr int DIMENSIONS = 5;
	constexpr double RATIO = 1.1347241384015194; // Solution of x^6 = x + 1.
	double steps[DIMENSIONS];
	for (int i = 0; i < DIMENSIONS; i++) {
		steps[i] = Math::pow(1.0 / RATIO, i + 1.0);
	}

	samples.resize(SAMPLE_SETS * MAX_SAMPLES);
	for (uint32_t i = 0; i < samples.size(); i++) {
		float values[DIMENSIONS];
		for (int j = 0; j < DIMENSIONS; j++) {
			values[j] = Math::fract(0.5 + steps[j] * (i + 1));
		}

		// Uniform direction, and the distance of a 3D normal distribution. That one has no closed form, so
		// look for it. Outliers are left out, as they barely contribute to the look of a splat.
		const float z = values[0] * 2.0f - 1.0f;
		const float angle = values[1] * float(Math::TAU);
		const float radius = Math::sqrt(MAX(1.0f - z * z, 0.0f));
		const double target = values[2] * 0.97;
		double low = 0.0;
		double high = 3.0;
		for (int j = 0; j < 20; j++) {
			const double middle = (low + high) * 0.5;
			// Trapezoidal integral of the density.
			double sum = 0.0;
			for (int k = 1; k <= 32; k++) {
				const double x = middle * k / 32.0;
				sum += x * x * Math::exp(-0.5 * x * x) * (k == 32 ? 0.5 : 1.0);
			}
			if (sum * middle / 32.0 * Math::sqrt(2.0 / Math::PI) < target) {
				low = middle;
			} else {
				high = middle;
			}
		}
		samples[i].deviation = Vector3(radius * Math::cos(angle), radius * Math::sin(angle), z) * low;
		samples[i].cell = Vector3(values[0], values[1], values[2]) - Vector3(0.5, 0.5, 0.5);
		samples[i].light = Vector2(values[3], values[4]);
	}
}

float GaussianSplatLightBaker::_get_form_factor(const Vector3 (&p_corners)[4], const Vector3 &p_normal) {
	// Leave out what is behind the surface.
	Vector3 polygon[8];
	int count = 0;
	for (int i = 0; i < 4; i++) {
		const Vector3 &from = p_corners[i];
		const Vector3 &to = p_corners[(i + 1) % 4];
		const float from_height = from.dot(p_normal);
		const float to_height = to.dot(p_normal);
		if (from_height > 0.0f) {
			polygon[count++] = from.normalized();
		}
		if ((from_height > 0.0f) != (to_height > 0.0f)) {
			polygon[count++] = from.lerp(to, from_height / (from_height - to_height)).normalized();
		}
	}
	if (count < 3) {
		return 0.0f;
	}

	float sum = 0.0f;
	for (int i = 0; i < count; i++) {
		const Vector3 &from = polygon[i];
		const Vector3 &to = polygon[(i + 1) % count];
		sum += Math::acos(CLAMP(float(from.dot(to)), -1.0f, 1.0f)) * from.cross(to).normalized().dot(p_normal);
	}
	return Math::abs(sum) / float(Math::TAU);
}

Vector3 GaussianSplatLightBaker::_get_light(const Light &p_light, const Vector3 &p_position, const Vector2 &p_sample, Vector3 &r_ray, float &r_ray_length) const {
	// The part of round lights that a point sees is a disk.
	const auto get_disk_offset = [&](const Vector3 &p_direction) {
		if (p_light.size <= 0.0f) {
			return Vector3();
		}
		const Vector3 tangent = p_direction.get_any_perpendicular();
		const float angle = p_sample.x * float(Math::TAU);
		return (tangent * Math::cos(angle) + p_direction.cross(tangent) * Math::sin(angle)) * (Math::sqrt(p_sample.y) * p_light.size);
	};

	if (p_light.type == Light::TYPE_DIRECTIONAL) {
		r_ray = (-p_light.direction + get_disk_offset(p_light.direction)).normalized();
		r_ray_length = Math::INF;
		return p_light.color;
	}

	Vector3 to_light = p_light.position - p_position;
	if (p_light.type == Light::TYPE_AREA) {
		if (to_light.dot(p_light.direction) >= 0.0f) {
			return Vector3(); // Behind it.
		}
		const Vector3 half_width = p_light.area_width * 0.5f;
		const Vector3 half_height = p_light.area_height * 0.5f;
		const Vector3 corners[4] = {
			to_light - half_width - half_height,
			to_light + half_width - half_height,
			to_light + half_width + half_height,
			to_light - half_width + half_height,
		};
		const Vector3 nearest = to_light - half_width * CLAMP(to_light.dot(half_width) / half_width.length_squared(), -1.0f, 1.0f) - half_height * CLAMP(to_light.dot(half_height) / half_height.length_squared(), -1.0f, 1.0f);
		const float distance = nearest.length();
		if (distance >= p_light.range || distance < 1e-4f) {
			return Vector3();
		}

		r_ray = to_light + p_light.area_width * (p_sample.x - 0.5f) + p_light.area_height * (p_sample.y - 0.5f);
		r_ray_length = r_ray.length();
		r_ray /= r_ray_length;

		float falloff = distance / p_light.range;
		falloff = 1.0f - falloff * falloff * falloff * falloff;
		// The form factor already decreases with the square of the distance.
		const float energy = falloff * falloff * Math::pow(distance, 2.0f - p_light.attenuation) * _get_form_factor(corners, nearest / distance);
		Vector3 color = p_light.color * energy;
		if (p_light.area_image.is_valid()) {
			// Seen from the front, the horizontal axis goes the other way.
			const Size2i image_size = p_light.area_image->get_size();
			const Color pixel = p_light.area_image->get_pixel(MIN(int((1.0f - p_sample.x) * image_size.x), image_size.x - 1), MIN(int((1.0f - p_sample.y) * image_size.y), image_size.y - 1));
			const Color linear = pixel.srgb_to_linear();
			color *= Vector3(linear.r, linear.g, linear.b) * pixel.a;
		}
		return color;
	}

	const float distance = MAX(float(to_light.length()), 0.0001f);
	if (distance >= p_light.range) {
		return Vector3();
	}
	const Vector3 direction = to_light / distance;

	float falloff = distance / p_light.range;
	falloff = 1.0f - falloff * falloff * falloff * falloff;
	float energy = falloff * falloff * Math::pow(distance, -p_light.attenuation);
	if (p_light.type == Light::TYPE_SPOT) {
		const float cos_angle = -direction.dot(p_light.direction);
		if (cos_angle <= p_light.cos_spot_angle) {
			return Vector3();
		}
		const float rim = MAX(1e-4f, (1.0f - cos_angle) / (1.0f - p_light.cos_spot_angle));
		energy *= 1.0f - Math::pow(rim, p_light.inv_spot_attenuation);
	}

	r_ray = to_light + get_disk_offset(direction);
	r_ray_length = r_ray.length();
	r_ray /= MAX(r_ray_length, 1e-6f);
	return p_light.color * energy;
}

bool GaussianSplatLightBaker::_find_cell(const Vector3 &p_position, Vector3i &r_cell) const {
	const Vector3 position = (p_position - bounds.position) / cell_size;
	for (int i = 0; i < 3; i++) {
		if (position[i] < 0.0 || position[i] >= size[i]) {
			return false;
		}
		r_cell[i] = int(position[i]);
	}
	return true;
}

float GaussianSplatLightBaker::_get_density(const Vector3i &p_cell) const {
	if (p_cell.x < 0 || p_cell.y < 0 || p_cell.z < 0 || p_cell.x >= size.x || p_cell.y >= size.y || p_cell.z >= size.z) {
		return 0.0f;
	}
	return density[_get_index(p_cell, size)];
}

void GaussianSplatLightBaker::_fill_empty_cells(LocalVector<Color> &r_cells, const Vector3i &p_size) {
	if (p_size == Vector3i(1, 1, 1)) {
		return;
	}

	// Average groups of 8 cells, fill the holes that are left in the same way, and take what is missing from there.
	const Vector3i half_size = _get_indirect_size(p_size);
	LocalVector<Color> half;
	half.resize(half_size.x * half_size.y * half_size.z);
	for (Color &cell : half) {
		cell = Color(0, 0, 0, 0);
	}
	const auto for_each_cell = [&](auto p_function) {
		uint32_t index = 0;
		for (int z = 0; z < p_size.z; z++) {
			for (int y = 0; y < p_size.y; y++) {
				const uint32_t row = (z / 2 * half_size.y + y / 2) * half_size.x;
				for (int x = 0; x < p_size.x; x++) {
					p_function(r_cells[index++], half[row + x / 2]);
				}
			}
		}
	};
	for_each_cell([](const Color &p_cell, Color &r_half) {
		if (p_cell.a > 0.0f) {
			r_half += Color(p_cell.r, p_cell.g, p_cell.b, 1.0);
		}
	});
	for (Color &cell : half) {
		if (cell.a > 0.0f) {
			cell /= cell.a;
		}
	}
	_fill_empty_cells(half, half_size);
	for_each_cell([](Color &r_cell, const Color &p_half) {
		if (r_cell.a <= 0.0f) {
			r_cell = p_half;
		}
	});
}

bool GaussianSplatLightBaker::_find_splat_bounds(const Transform3D &p_transform, AABB &r_bounds) const {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	const PackedSplat *splats = reinterpret_cast<const PackedSplat *>(source_data.splats.ptr());
	const uint32_t splat_count = source->get_splat_count();

	LocalVector<float> positions[3];
	for (uint32_t i = 0; i < splat_count; i++) {
		const Vector3 position = p_transform.xform(Vector3(splats[i].position[0], splats[i].position[1], splats[i].position[2]));
		if (splats[i].opacity > UINT16_MAX / 10 && position.is_finite()) {
			for (int j = 0; j < 3; j++) {
				positions[j].push_back(position[j]);
			}
		}
	}
	if (positions[0].is_empty()) {
		return false;
	}
	const uint32_t outliers = positions[0].size() / 200;
	for (int i = 0; i < 3; i++) {
		positions[i].sort();
		r_bounds.position[i] = positions[i][outliers];
		r_bounds.size[i] = positions[i][positions[i].size() - 1 - outliers] - r_bounds.position[i];
	}
	return true;
}

bool GaussianSplatLightBaker::_find_bounds() {
	if (!_find_splat_bounds(node->get_global_transform(), splat_bounds)) {
		return false;
	}
	splat_bounds.grow_by(node->get_bake_cell_size() * SURFACE_MARGIN);
	light_bounds = splat_bounds;
	if (lights.is_empty()) {
		return true;
	}

	// Nothing changes where no light reaches, except for a bit of reflected light.
	AABB reach;
	bool is_everywhere = false;
	for (uint32_t i = 0; i < lights.size(); i++) {
		const Light &light = lights[i];
		is_everywhere = is_everywhere || light.type == Light::TYPE_DIRECTIONAL;
		const AABB aabb = AABB(light.position, Vector3()).grow(light.get_reach() + (node->get_bake_bounces() > 0 ? 1.0f : 0.0f));
		reach = i == 0 ? aabb : reach.merge(aabb);
	}
	if (!is_everywhere) {
		light_bounds = light_bounds.intersection(reach);
	}
	return light_bounds.has_volume();
}

void GaussianSplatLightBaker::_set_bounds(const AABB &p_bounds) {
	bounds = p_bounds;
	cell_size = node->get_bake_cell_size();
	while (true) {
		uint64_t cell_count = 1;
		bool fits = true;
		for (int i = 0; i < 3; i++) {
			const double cells = Math::ceil(double(bounds.size[i]) / cell_size);
			fits = fits && cells <= MAX_AXIS_CELLS;
			size[i] = MAX(int(MIN(cells, MAX_AXIS_CELLS)), 1);
			cell_count *= size[i];
		}
		if (fits && cell_count <= MAX_CELLS) {
			break;
		}
		cell_size *= 1.05f;
	}
	bounds.size = Vector3(size) * cell_size;
}

void GaussianSplatLightBaker::_create_grid() {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	const Transform3D transform = node->get_global_transform();
	const PackedSplat *splats = reinterpret_cast<const PackedSplat *>(source_data.splats.ptr());
	const uint32_t splat_count = source->get_splat_count();

	indirect_size = _get_indirect_size(size);
	density.clear();
	density.resize_initialized(size.x * size.y * size.z);
	colors.resize(indirect_size.x * indirect_size.y * indirect_size.z);
	for (Color &color : colors) {
		color = Color(0, 0, 0, 0);
	}

	const float inv_cell_volume = 1.0f / (cell_size * cell_size * cell_size);
	for (uint32_t i = 0; i < splat_count; i++) {
		const PackedSplat &splat = splats[i];
		const Vector3 center = transform.xform(Vector3(splat.position[0], splat.position[1], splat.position[2]));
		const Basis basis = transform.basis * _get_deviation(splat);
		const float opacity = splat.opacity / 65535.0f;

		float deviations[3] = { float(basis.get_column(0).length()), float(basis.get_column(1).length()), float(basis.get_column(2).length()) };
		SWAP(deviations[Vector3(deviations[0], deviations[1], deviations[2]).min_axis_index()], deviations[2]);
		if (!bounds.grow(MAX(deviations[0], deviations[1]) * 3.0f).has_point(center)) {
			continue;
		}

		// Spread it over the cells that it covers. The total is how opaque it is, summed over its area.
		const uint32_t sample_count = CLAMP(uint32_t(8.0f * (1.0f + deviations[0] / cell_size) * (1.0f + deviations[1] / cell_size)), 8u, samples.size());
		const float optical_depth = -Math::log(1.0f - MIN(opacity, 0.99f) * 0.7f);
		const float weight = optical_depth * float(Math::TAU) * deviations[0] * deviations[1] / sample_count * inv_cell_volume;
		Color color;
		for (int j = 0; j < 3; j++) {
			// Constant term of the spherical harmonics. Not even white paint reflects everything.
			color[j] = CLAMP(0.5f + 0.28209479f * Math::half_to_float(splat.color[j]), 0.0f, 0.95f);
		}
		color = color.srgb_to_linear() * weight;
		color.a = weight;
		const uint32_t first_sample = sample_count == samples.size() ? 0 : hash_murmur3_one_32(i) % (samples.size() - sample_count);
		for (uint32_t j = 0; j < sample_count; j++) {
			Vector3i cell;
			if (_find_cell(center + basis.xform(samples[first_sample + j].deviation), cell)) {
				density[_get_index(cell, size)] += weight;
				colors[_get_index(cell / 2, indirect_size)] += color;
			}
		}
	}
	for (Color &color : colors) {
		if (color.a > 0.0f) {
			color = Color(color.r / color.a, color.g / color.a, color.b / color.a, color.a);
		}
	}
	_find_empty_distances();
}

void GaussianSplatLightBaker::_find_active_cells() {
	LocalVector<uint8_t> active;
	active.resize_initialized(density.size());
	for (uint32_t i = 0; i < density.size(); i++) {
		active[i] = density[i] * cell_size > MIN_SURFACE_DENSITY;
	}

	// Add a margin along each axis, one after the other.
	const uint32_t strides[3] = { 1, uint32_t(size.x), uint32_t(size.x * size.y) };
	for (int axis = 0; axis < 3; axis++) {
		const uint32_t stride = strides[axis];
		for (uint32_t i = 0; i < active.size(); i++) {
			if (i / stride % size[axis] != 0) {
				continue; // Not the first one along the axis.
			}
			int last = -SURFACE_MARGIN - 1;
			for (int j = 0; j < size[axis] + SURFACE_MARGIN; j++) {
				if (j < size[axis] && active[i + j * stride] == 1) {
					last = j;
				}
				// Uses another value to not grow what was just added. This looks both ways, by going back.
				const int cell = j - SURFACE_MARGIN;
				if (cell >= 0 && active[i + cell * stride] == 0 && last >= cell - SURFACE_MARGIN) {
					active[i + cell * stride] = 2;
				}
			}
			for (int j = 0; j < size[axis]; j++) {
				active[i + j * stride] = active[i + j * stride] != 0;
			}
		}
	}

	direct_indices.resize(active.size());
	indirect_indices.resize(colors.size());
	for (int32_t &index : indirect_indices) {
		index = -1;
	}
	for (uint32_t i = 0; i < active.size(); i++) {
		direct_indices[i] = active[i] ? int32_t(active_cells.size()) : -1;
		if (active[i]) {
			active_cells.push_back(i);
			const uint32_t indirect_cell = _get_index(_get_cell(i, size) / 2, indirect_size);
			if (indirect_indices[indirect_cell] == -1) {
				indirect_indices[indirect_cell] = active_indirect_cells.size();
				active_indirect_cells.push_back(indirect_cell);
			}
		}
	}
	direct.resize_initialized(active_cells.size());
}

static float _get_luminance(const Vector3 &p_color) {
	return Math::abs(p_color.dot(Vector3(0.2126, 0.7152, 0.0722)));
}

void GaussianSplatLightBaker::_bake_direct_block(uint32_t p_index, void *p_userdata) {
	const Light &light = *current_light;
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, active_cells.size());
	const float reach = light.get_reach();
	const bool trace_meshes = light.shadow && raycaster.is_valid() && !caster_layers.is_empty();
	const bool trace_splats = light.shadow && !tracer.is_empty();

	for (uint32_t i = first; i < last; i++) {
		const Vector3 center = bounds.position + (Vector3(_get_cell(active_cells[i], size)) + Vector3(0.5, 0.5, 0.5)) * cell_size;
		if (light.type != Light::TYPE_DIRECTIONAL && center.distance_to(light.position) - cell_size > reach) {
			continue;
		}

		const Sample *cell_samples = &samples[(hash_murmur3_one_32(i) % SAMPLE_SETS) * MAX_SAMPLES];
		const uint32_t max_samples = light.size > 0.0f || light.type == Light::TYPE_AREA ? MAX_SAMPLES : MAX_SAMPLES_HARD;
		DirectCell sum;
		float visible = 0.0f;
		float visible_squared = 0.0f;
		uint32_t count = 0;
		while (count < max_samples) {
			const Sample &sample = cell_samples[count];
			const Vector3 position = center + sample.cell * cell_size;
			Vector3 direction;
			float distance = 0.0f;
			// These cells are only used for what surfaces reflect.
			const Vector3 value = _get_light(light, position, sample.light, direction, distance) * light.indirect_energy;
			float transmittance = 1.0f;
			if (value != Vector3()) {
				// Cells are close enough to the surface to not need all the bias, which would remove the shadows of thin objects.
				const float ray_start = MIN(light.shadow_bias, cell_size * RAY_OFFSET);
				if (trace_meshes && ray_start < distance) {
					StaticRaycaster::Ray ray(position, direction, ray_start, distance);
					if (raycaster->intersect(ray)) {
						transmittance = 0.0f;
					}
				}
				if (trace_splats && transmittance > 0.0f) {
					transmittance *= tracer.get_transmittance(position, direction, cell_size * RAY_OFFSET, distance);
				}
			}
			visible += transmittance;
			visible_squared += transmittance * transmittance;

			const Vector3 shadowed = value * Math::lerp(1.0f, transmittance, light.shadow_opacity);
			// Shadows need a direction too, as it's interpolated with cells that have light.
			const Vector3 weights = shadowed.abs() + value.abs() * 0.001f;
			sum.light += shadowed;
			for (int j = 0; j < 3; j++) {
				sum.directions[j] += direction * weights[j];
			}
			sum.weights += weights;
			count++;

			if (count >= MIN_SAMPLES && count % MIN_SAMPLES == 0) {
				// Only the borders of shadows need more samples, where they are different from each other.
				const float average = visible / count;
				const float variance = visible_squared / count - average * average;
				if (variance < MAX_ERROR * MAX_ERROR * count) {
					break;
				}
			}
		}
		direct[i].light += sum.light / count;
		for (int j = 0; j < 3; j++) {
			direct[i].directions[j] += sum.directions[j] / count;
		}
		direct[i].weights += sum.weights / count;
	}
}

void GaussianSplatLightBaker::_find_empty_distances() {
	empty_distances.resize(density.size());
	for (uint32_t i = 0; i < density.size(); i++) {
		empty_distances[i] = density[i] * cell_size > MIN_DENSITY ? 0 : UINT8_MAX;
	}

	// Once in each direction, taking the distance of the neighbors that were already visited.
	for (int pass = 0; pass < 2; pass++) {
		const int sign = pass == 0 ? 1 : -1;
		for (uint32_t i = 0; i < density.size(); i++) {
			const uint32_t index = pass == 0 ? i : density.size() - 1 - i;
			uint8_t &distance = empty_distances[index];
			if (distance == 0) {
				continue;
			}
			const Vector3i cell = _get_cell(index, size);
			for (int j = 0; j < 13; j++) {
				const Vector3i neighbor = cell + Vector3i(j % 3 - 1, j / 3 % 3 - 1, j / 9 - 1) * sign;
				if (neighbor.x >= 0 && neighbor.y >= 0 && neighbor.z >= 0 && neighbor.x < size.x && neighbor.y < size.y && neighbor.z < size.z) {
					distance = MIN(distance, MIN(empty_distances[_get_index(neighbor, size)], UINT8_MAX - 1) + 1);
				}
			}
		}
	}
}

Vector3 GaussianSplatLightBaker::_get_direction(uint32_t p_cell, uint32_t p_index) {
	// Additive recurrence with the generalized golden ratio, starting at a random point.
	const double x = 0.7548776662466927 * p_index + hash_murmur3_one_32(p_cell) / 4294967296.0;
	const double y = 0.5698402909980532 * p_index + hash_murmur3_one_32(p_cell, 1) / 4294967296.0;
	const float z = 1.0 - 2.0 * (x - Math::floor(x));
	const float radius = Math::sqrt(MAX(1.0f - z * z, 0.0f));
	const float angle = (y - Math::floor(y)) * Math::TAU;
	return Vector3(radius * Math::cos(angle), radius * Math::sin(angle), z);
}

bool GaussianSplatLightBaker::_trace_ray(const Vector3 &p_from, const Vector3 &p_direction, RayHit &r_hit) const {
	const float start = cell_size * RAY_OFFSET;
	float end = Math::INF;
	Vector3 mesh_normal;
	if (raycaster.is_valid() && !caster_layers.is_empty()) {
		StaticRaycaster::Ray ray(p_from, p_direction, start);
		if (raycaster->intersect(ray)) {
			end = ray.tfar;
			mesh_normal = -ray.normal.normalized(); // Front faces are clockwise here, but not for the raycaster.
			r_hit.is_mesh = true;
			r_hit.is_mesh_back = mesh_normal.dot(p_direction) > 0.0;
		}
	}

	// Go through the grid until splats or a mesh are in the way. Half a cell at a time is accurate enough.
	const float step = cell_size * 0.5f;
	float optical_depth = 0.0f;
	Vector3i cell;
	float distance = start;
	if (!_find_cell(p_from + p_direction * start, cell)) {
		bool is_inside = false;
		Vector3 entry;
		if (!bounds.find_intersects_ray(p_from, p_direction, is_inside, &entry) || is_inside) {
			return false; // It never enters the grid, or just left it.
		}
		distance = MAX(float(p_from.distance_to(entry)) + step, start);
		if (distance >= end) {
			return false; // The mesh is in front of the grid.
		}
	}
	while (true) {
		if (!_find_cell(p_from + p_direction * distance, cell)) {
			return false; // Nothing there.
		}
		const uint32_t index = _get_index(cell, size);
		optical_depth += density[index] * step;
		if (optical_depth > 1.0f || distance >= end) {
			break;
		}
		const float skip = (empty_distances[index] - 1.0f) * cell_size;
		distance = skip > step ? MIN(distance + skip, MAX(end, distance + step)) : distance + step;
	}

	const Color &color = colors[_get_index(cell / 2, indirect_size)];
	if (color.a <= 0.0f || !_find_cell(p_from + p_direction * MAX(distance - start, 0.0f), r_hit.front)) {
		return false;
	}
	r_hit.color = Vector3(color.r, color.g, color.b);

	Vector3 normal;
	if (Math::abs(end - distance) < MAX_MESH_DISTANCE) {
		normal = mesh_normal;
	} else {
		// The surface faces away from where the splats are. This is less accurate, as they aren't evenly distributed.
		for (int i = 0; i < 3; i++) {
			Vector3i offset;
			offset[i] = 1;
			normal[i] = _get_density(cell - offset) + _get_density(cell - offset * 2) - _get_density(cell + offset) - _get_density(cell + offset * 2);
		}
		normal.normalize();
	}
	if (normal.is_zero_approx()) {
		normal = -p_direction;
	}
	r_hit.normal = normal.dot(p_direction) > 0.0 ? -normal : normal;
	return true;
}

Vector3 GaussianSplatLightBaker::_reflect_direct_light(const RayHit &p_ray_hit, Hit &r_hit) const {
	const int32_t index = direct_indices[_get_index(p_ray_hit.front, size)];
	if (index == -1) {
		return Vector3();
	}
	const DirectCell &light = direct[index];
	Vector3 light_reflected;
	for (int i = 0; i < 3; i++) {
		if (light.weights[i] > 0.0) {
			// Light that comes from a single direction depends on the angle to it. What comes from everywhere reaches
			// a surface with a quarter of the strength on average.
			const Vector3 direction = light.directions[i] / light.weights[i];
			light_reflected[i] = light.light[i] * (MAX(p_ray_hit.normal.dot(direction), 0.0) + 0.25 * MAX(1.0 - direction.length(), 0.0));
		}
	}
	r_hit.albedo = Color(p_ray_hit.color.x, p_ray_hit.color.y, p_ray_hit.color.z).to_rgbe9995();
	r_hit.cell = MAX(indirect_indices[_get_index(p_ray_hit.front / 2, indirect_size)], 0);
	return light_reflected * p_ray_hit.color;
}

void GaussianSplatLightBaker::_find_hits_block(uint32_t p_index, void *p_userdata) {
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, active_indirect_cells.size());
	for (uint32_t i = first; i < last; i++) {
		const Vector3 center = bounds.position + (Vector3(_get_cell(active_indirect_cells[i], indirect_size)) * 2.0 + Vector3(1.0, 1.0, 1.0)) * cell_size;
		IndirectCell sum;
		for (uint32_t j = 0; j < DIRECTIONS; j++) {
			const Vector3 direction = _get_direction(i, j);
			RayHit ray_hit;
			Hit hit;
			const Vector3 light = _trace_ray(center, direction, ray_hit) ? _reflect_direct_light(ray_hit, hit) : Vector3();
			const float weight = _get_luminance(light);
			sum.light += light;
			sum.direction += direction * weight;
			sum.weight += weight;
			if (j < BOUNCE_DIRECTIONS) {
				hits[i * BOUNCE_DIRECTIONS + j] = hit;
			}
		}
		sum.light /= DIRECTIONS;
		sum.direction /= DIRECTIONS;
		sum.weight /= DIRECTIONS;
		reflected[i] = sum;
	}
}

void GaussianSplatLightBaker::_smooth_block(uint32_t p_index, void *p_userdata) {
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, active_indirect_cells.size());
	for (uint32_t i = first; i < last; i++) {
		const Vector3i cell = _get_cell(active_indirect_cells[i], indirect_size);
		IndirectCell sum;
		float total = 0.0f;
		for (int j = 0; j < 27; j++) {
			const Vector3i offset(j % 3 - 1, j / 3 % 3 - 1, j / 9 - 1);
			const Vector3i neighbor = cell + offset;
			if (neighbor.x < 0 || neighbor.y < 0 || neighbor.z < 0 || neighbor.x >= indirect_size.x || neighbor.y >= indirect_size.y || neighbor.z >= indirect_size.z) {
				continue;
			}
			const int32_t index = indirect_indices[_get_index(neighbor, indirect_size)];
			if (index == -1) {
				continue;
			}
			const float weight = smooth_weights[index] / (1 << (Math::abs(offset.x) + Math::abs(offset.y) + Math::abs(offset.z)));
			const IndirectCell &cell_light = (*smooth_source)[index];
			sum.light += cell_light.light * weight;
			sum.direction += cell_light.direction * weight;
			sum.weight += cell_light.weight * weight;
			total += weight;
		}
		if (total > 0.0f) {
			sum.light /= total;
			sum.direction /= total;
			sum.weight /= total;
			smooth_result[i] = sum;
		} else {
			smooth_result[i] = (*smooth_source)[i];
		}
	}
}

void GaussianSplatLightBaker::_smooth(LocalVector<IndirectCell> &r_cells) {
	smooth_result.resize(r_cells.size());
	for (int i = 0; i < SMOOTH_PASSES; i++) {
		smooth_source = &r_cells;
		_run(&GaussianSplatLightBaker::_smooth_block, r_cells.size(), 0.0f, 0.0f, String(), nullptr, nullptr);
		SWAP(r_cells, smooth_result);
	}
}

void GaussianSplatLightBaker::_bake_indirect_block(uint32_t p_index, void *p_userdata) {
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, active_indirect_cells.size());
	for (uint32_t i = first; i < last; i++) {
		IndirectCell sum;
		for (uint32_t j = 0; j < BOUNCE_DIRECTIONS; j++) {
			const Hit &hit = hits[i * BOUNCE_DIRECTIONS + j];
			if (hit.albedo == 0) {
				continue;
			}
			const Color albedo = Color::from_rgbe9995(hit.albedo);
			const Vector3 light = indirect[hit.cell].light * Vector3(albedo.r, albedo.g, albedo.b);
			const float weight = _get_luminance(light);
			sum.light += light;
			sum.direction += _get_direction(i, j) * weight;
			sum.weight += weight;
		}
		sum.light /= BOUNCE_DIRECTIONS;
		sum.direction /= BOUNCE_DIRECTIONS;
		sum.weight /= BOUNCE_DIRECTIONS;
		next_indirect[i] = sum;
	}
}

bool GaussianSplatLightBaker::_run(void (GaussianSplatLightBaker::*p_method)(uint32_t, void *), uint32_t p_count, float p_from, float p_to, const String &p_description, StepFunction p_step, void *p_userdata) {
	const uint32_t block_count = Math::division_round_up(p_count, BLOCK_SIZE);
	for (first_block = 0; first_block < block_count; first_block += BLOCKS_PER_STEP) {
		if (p_step && p_step(Math::lerp(p_from, p_to, float(first_block) / block_count), p_description, p_userdata)) {
			return false;
		}
		WorkerThreadPool::GroupID group = WorkerThreadPool::get_singleton()->add_template_group_task(this, p_method, (void *)nullptr, MIN(BLOCKS_PER_STEP, block_count - first_block), -1, true, SNAME("BakeGaussianSplatLight"));
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
	}
	return true;
}

bool GaussianSplatLightBaker::_run_with_light(void (GaussianSplatLightBaker::*p_method)(uint32_t, void *), uint32_t p_light, uint32_t p_count, float p_from, float p_to, StepFunction p_step, void *p_userdata) {
	current_light = &lights[p_light];

	HashSet<int> filtered_casters;
	if (current_light->shadow) {
		for (uint32_t j = 0; j < caster_layers.size(); j++) {
			if (!(caster_layers[j] & current_light->shadow_caster_mask)) {
				filtered_casters.insert(j);
			}
		}
	}
	if (!filtered_casters.is_empty()) {
		raycaster->set_mesh_filter(filtered_casters);
	}
	const bool finished = _run(p_method, p_count, p_from, p_to, vformat(TTR("Baking light: %s"), current_light->name), p_step, p_userdata);
	if (!filtered_casters.is_empty()) {
		raycaster->clear_mesh_filter();
	}
	return finished;
}

void GaussianSplatLightBaker::_smooth_normals_block(uint32_t p_index, void *p_userdata) {
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, smooth_normals.size());
	for (uint32_t i = first; i < last; i++) {
		smooth_normals[i] = surfaces.get_smooth_normal(i);
	}
}

bool GaussianSplatLightBaker::_smooth_surfaces(StepFunction p_step, void *p_userdata) {
	smooth_normals.resize(surfaces.get_triangle_count());
	for (int i = 0; i < NORMAL_SMOOTH_PASSES; i++) {
		if (!_run(&GaussianSplatLightBaker::_smooth_normals_block, smooth_normals.size(), 0.0f, 0.0f, TTR("Finding surfaces..."), p_step, p_userdata)) {
			return false;
		}
		surfaces.set_normals(smooth_normals);
	}
	return true;
}

bool GaussianSplatLightBaker::_prepare(GaussianSplat3D *p_node, Node *p_root, StepFunction p_step, void *p_userdata, String &r_error) {
	node = p_node;
	if (source.is_null() || source->get_splat_count() == 0) {
		r_error = TTR("There are no splats to bake light for.");
		return false;
	}
	source_data = source->get_packed_data();
	if (source_data.splats.is_empty()) {
		r_error = TTR("Can't read the Gaussian splats.");
		return false;
	}
	if (node->get_global_transform().basis.determinant() == 0.0) {
		r_error = TTR("The scale of the Gaussian splats can't be 0.");
		return false;
	}

	_find_nodes(p_root, false);
	const bool bake_probes = node->get_bake_probe_spacing() > 0.0f;
	if (lights.is_empty() && (!bake_probes || node->get_captured_light_energy() <= 0.0f)) {
		r_error = TTR("There are no lights to bake.\nSet the Bake Mode of the lights that should be baked to Static, and make sure that they are visible and that their Cull Mask includes a layer of the Gaussian splats.");
		return false;
	}

	if (p_step && p_step(0.0f, TTR("Preparing geometry..."), p_userdata)) {
		return false;
	}

	bool has_shadows = false;
	for (const Light &light : lights) {
		has_shadows = has_shadows || light.shadow;
	}
	const int bounces = node->get_bake_bounces();
	if (has_shadows || bounces > 0 || bake_probes) {
		raycaster = StaticRaycaster::create();
		if (raycaster.is_null() && has_shadows) {
			r_error = TTR("Shadows can't be baked, as the `raycast` module was disabled at compile-time.\nDisable the shadows of all static lights to bake without them.");
			return false;
		}
	}
	_find_nodes(p_root, true);
	surfaces.optimize();
	use_surfaces = surfaces.get_triangle_count() > 0;
	if (raycaster.is_valid()) {
		raycaster->commit();
	}

	_create_samples();
	if (!_find_bounds()) {
		r_error = TTR("No light reaches the Gaussian splats.\nMake sure that the range of the lights is large enough.");
		return false;
	}
	_set_bounds(light_bounds);
	if (has_shadows && node->is_baking_splat_shadows()) {
		const Transform3D transform = node->get_global_transform();
		const RendererGaussianSplatStorage::PackedSplat *splats = reinterpret_cast<const RendererGaussianSplatStorage::PackedSplat *>(source_data.splats.ptr());
		for (int i = 0; i < source->get_splat_count(); i++) {
			const Vector3 center = transform.xform(Vector3(splats[i].position[0], splats[i].position[1], splats[i].position[2]));
			tracer.add_splat(center, transform.basis * _get_deviation(splats[i]), splats[i].opacity / 65535.0f);
		}
		tracer.build(bounds, cell_size * 2.0f);
	}
	return true;
}

bool GaussianSplatLightBaker::_bake_grid(float p_from, float p_to, StepFunction p_step, void *p_userdata) {
	_find_active_cells();

	const float direct_end = Math::lerp(p_from, p_to, 0.6f);
	const float bounce_start = Math::lerp(p_from, p_to, 0.95f);
	for (uint32_t i = 0; i < lights.size(); i++) {
		if (!_run_with_light(&GaussianSplatLightBaker::_bake_direct_block, i, active_cells.size(), Math::lerp(p_from, direct_end, float(i) / lights.size()), Math::lerp(p_from, direct_end, float(i + 1) / lights.size()), p_step, p_userdata)) {
			return false;
		}
	}

	hits.resize_initialized(active_indirect_cells.size() * BOUNCE_DIRECTIONS);
	reflected.resize(active_indirect_cells.size());
	next_indirect.resize(active_indirect_cells.size());
	smooth_weights.resize(active_indirect_cells.size());
	for (uint32_t i = 0; i < active_indirect_cells.size(); i++) {
		// Light doesn't go through walls. The cells in them still need a value, so they are never at 0.
		const Vector3i cell = _get_cell(active_indirect_cells[i], indirect_size) * 2;
		float optical_depth = 0.0f;
		for (int j = 0; j < 8; j++) {
			optical_depth += _get_density(cell + Vector3i(j & 1, (j >> 1) & 1, j >> 2)) * cell_size * 0.25f;
		}
		smooth_weights[i] = Math::exp(-optical_depth) + 0.01f;
	}

	if (!_run(&GaussianSplatLightBaker::_find_hits_block, active_indirect_cells.size(), direct_end, bounce_start, TTR("Baking reflected light..."), p_step, p_userdata)) {
		return false;
	}
	_smooth(reflected);
	indirect = reflected;
	for (int i = 1; i < node->get_bake_bounces(); i++) {
		if (!_run(&GaussianSplatLightBaker::_bake_indirect_block, active_indirect_cells.size(), bounce_start, p_to, TTR("Baking reflected light..."), p_step, p_userdata)) {
			return false;
		}
		_smooth(next_indirect);
		for (uint32_t j = 0; j < indirect.size(); j++) {
			indirect[j].light = reflected[j].light + next_indirect[j].light;
			indirect[j].direction = reflected[j].direction + next_indirect[j].direction;
			indirect[j].weight = reflected[j].weight + next_indirect[j].weight;
		}
	}
	return true;
}

void GaussianSplatLightBaker::_create_probes() {
	// Aligned with the splats, so that they can move together with their light.
	const Transform3D transform = node->get_global_transform();
	_find_splat_bounds(Transform3D(), probe_bounds);
	float spacing = node->get_bake_probe_spacing();
	for (int i = 0; i < 3; i++) {
		// Splats on a plane still need a grid with a volume.
		const real_t missing = MAX(spacing / transform.basis.get_column(i).length() - probe_bounds.size[i], 0.0);
		probe_bounds.position[i] -= missing * 0.5;
		probe_bounds.size[i] += missing;
	}
	while (true) {
		uint64_t count = 1;
		bool fits = true;
		for (int i = 0; i < 3; i++) {
			const double intervals = Math::ceil(double(probe_bounds.size[i]) * transform.basis.get_column(i).length() / spacing);
			fits = fits && intervals < MAX_AXIS_PROBES;
			probe_size[i] = CLAMP(intervals, 1.0, MAX_AXIS_PROBES - 1.0) + 1;
			count *= probe_size[i];
		}
		if (fits && count <= MAX_PROBES) {
			break;
		}
		spacing *= 1.05f;
	}
	probes.resize(probe_size.x * probe_size.y * probe_size.z);
}

Vector3 GaussianSplatLightBaker::_get_probe_position(uint32_t p_index) const {
	return node->get_global_transform().xform(probe_bounds.position + probe_bounds.size * Vector3(_get_cell(p_index, probe_size)) / Vector3(probe_size - Vector3i(1, 1, 1)));
}

// Adds the light that comes from a direction. This turns it into the light that reaches surfaces that face any direction, divided
// by pi, so that it's how bright white paint would be. The weights are those of spherical harmonics after doing that, see
// `RendererGaussianSplatStorage::LightProbe`.
static void _add_probe_light(const Vector3 &p_direction, const Vector3 &p_light, Vector3 (&r_terms)[RendererGaussianSplatStorage::PROBE_TERMS]) {
	const Vector3 &d = p_direction;
	r_terms[0] += p_light;
	r_terms[1] += p_light * (2.0f * d.y);
	r_terms[2] += p_light * (2.0f * d.z);
	r_terms[3] += p_light * (2.0f * d.x);
	r_terms[4] += p_light * (3.75f * d.x * d.y);
	r_terms[5] += p_light * (3.75f * d.y * d.z);
	r_terms[6] += p_light * (0.3125f * (3.0f * d.z * d.z - 1.0f));
	r_terms[7] += p_light * (3.75f * d.x * d.z);
	r_terms[8] += p_light * (0.9375f * (d.x * d.x - d.y * d.y));
}

void GaussianSplatLightBaker::_bake_captured_probes_block(uint32_t p_index, void *p_userdata) {
	const Basis rotation = node->get_global_transform().basis.orthonormalized();
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, probes.size());
	for (uint32_t i = first; i < last; i++) {
		const Vector3 position = _get_probe_position(i);
		Probe probe;
		uint32_t mesh_count = 0;
		uint32_t back_count = 0;
		uint32_t covered_count = 0;
		for (uint32_t j = 0; j < PROBE_DIRECTIONS; j++) {
			const Vector3 direction = _get_direction(i, j);
			RayHit hit;
			if (_trace_ray(position, direction, hit)) {
				covered_count++;
				_add_probe_light(rotation.xform_inv(direction), hit.color, probe.captured);
			}
			mesh_count += hit.is_mesh;
			back_count += hit.is_mesh_back;
		}
		for (Vector3 &term : probe.captured) {
			term /= PROBE_DIRECTIONS;
		}
		probe.coverage = float(covered_count) / PROBE_DIRECTIONS;
		Vector3i cell;
		const bool is_in_surface = _find_cell(position, cell) && _get_density(cell) * cell_size > MIN_SURFACE_DENSITY;
		probe.is_valid = !is_in_surface && back_count <= mesh_count * MAX_PROBE_BACKS;
		probes[i] = probe;
	}
}

void GaussianSplatLightBaker::_bake_reflected_probes_block(uint32_t p_index, void *p_userdata) {
	const Basis rotation = node->get_global_transform().basis.orthonormalized();
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, probes.size());
	for (uint32_t i = first; i < last; i++) {
		Probe &probe = probes[i];
		if (!probe.is_valid) {
			continue;
		}
		const Vector3 position = _get_probe_position(i);
		for (uint32_t j = 0; j < PROBE_DIRECTIONS; j++) {
			const Vector3 direction = _get_direction(i, j);
			RayHit ray_hit;
			Hit hit;
			if (!_trace_ray(position, direction, ray_hit)) {
				continue;
			}
			Vector3 light = _reflect_direct_light(ray_hit, hit);
			if (hit.albedo != 0) {
				const IndirectCell &cell = indirect[hit.cell];
				const float shading = cell.weight > 0.0f ? MAX(1.0f + 2.0f * float(ray_hit.normal.dot(cell.direction)) / cell.weight, 0.0f) : 1.0f;
				light += cell.light * ray_hit.color * shading;
			}
			_add_probe_light(rotation.xform_inv(direction), light, probe.reflected);
		}
		for (Vector3 &term : probe.reflected) {
			term /= PROBE_DIRECTIONS;
		}
	}
}

void GaussianSplatLightBaker::_fill_invalid_probes() {
	LocalVector<uint32_t> invalid;
	for (uint32_t i = 0; i < probes.size(); i++) {
		if (!probes[i].is_valid) {
			invalid.push_back(i);
		}
	}
	// From the closest ones to the valid ones to the farthest ones.
	LocalVector<uint32_t> filled;
	while (!invalid.is_empty()) {
		filled.clear();
		for (uint32_t i = 0; i < invalid.size();) {
			const Vector3i cell = _get_cell(invalid[i], probe_size);
			Probe sum;
			int count = 0;
			for (int j = 0; j < 27; j++) {
				const Vector3i neighbor = cell + Vector3i(j % 3 - 1, j / 3 % 3 - 1, j / 9 - 1);
				if (neighbor.x < 0 || neighbor.y < 0 || neighbor.z < 0 || neighbor.x >= probe_size.x || neighbor.y >= probe_size.y || neighbor.z >= probe_size.z) {
					continue;
				}
				const Probe &probe = probes[_get_index(neighbor, probe_size)];
				if (!probe.is_valid) {
					continue;
				}
				for (int k = 0; k < RendererGaussianSplatStorage::PROBE_TERMS; k++) {
					sum.captured[k] += probe.captured[k];
					sum.reflected[k] += probe.reflected[k];
				}
				sum.coverage += probe.coverage;
				count++;
			}
			if (count == 0) {
				i++;
				continue;
			}
			for (int k = 0; k < RendererGaussianSplatStorage::PROBE_TERMS; k++) {
				sum.captured[k] /= count;
				sum.reflected[k] /= count;
			}
			sum.coverage /= count;
			probes[invalid[i]] = sum;
			filled.push_back(invalid[i]);
			invalid.remove_at_unordered(i);
		}
		if (filled.is_empty()) {
			break; // There are no valid ones.
		}
		for (uint32_t index : filled) {
			probes[index].is_valid = true;
		}
	}
}

void GaussianSplatLightBaker::_pack_probes(bool p_has_lights, GaussianSplatBakedLight::PackedData &r_data) const {
	using LightProbe = RendererGaussianSplatStorage::LightProbe;

	r_data.probe_bounds = probe_bounds;
	r_data.probe_size = probe_size;
	const auto pack = [&](const Vector3 &p_captured_light, float p_scene_light_energy) {
		Vector<uint8_t> packed;
		packed.resize(probes.size() * sizeof(LightProbe));
		LightProbe *write = reinterpret_cast<LightProbe *>(packed.ptrw());
		for (uint32_t i = 0; i < probes.size(); i++) {
			for (int j = 0; j < RendererGaussianSplatStorage::PROBE_TERMS; j++) {
				const Vector3 light = probes[i].captured[j] * p_captured_light + probes[i].reflected[j] * p_scene_light_energy;
				for (int k = 0; k < 3; k++) {
					write[i].light[j][k] = Math::make_half_float(light[k]);
				}
			}
			write[i].coverage = Math::make_half_float(probes[i].coverage);
		}
		return packed;
	};
	r_data.captured_probes = pack(Vector3(1, 1, 1), 0.0f);
	if (p_has_lights) {
		// The same light as in the paint.
		const Color captured_light = node->get_captured_light_color().srgb_to_linear() * node->get_captured_light_energy();
		r_data.lit_probes = pack(Vector3(captured_light.r, captured_light.g, captured_light.b), node->get_scene_light_energy());
	}
}

Basis GaussianSplatLightBaker::_get_deviation(const RendererGaussianSplatStorage::PackedSplat &p_splat) {
	const Vector3 scale(
			RendererGaussianSplatStorage::unpack_scale(p_splat.scale[0]),
			RendererGaussianSplatStorage::unpack_scale(p_splat.scale[1]),
			RendererGaussianSplatStorage::unpack_scale(p_splat.scale[2]));
	return Basis(RendererGaussianSplatStorage::unpack_rotation(p_splat.rotation), scale);
}

void GaussianSplatLightBaker::_find_surfaces_block(uint32_t p_index, void *p_userdata) {
	const Transform3D transform = node->get_global_transform();
	const uint32_t first = first_lit_splat + (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, lit_splats.size());
	for (uint32_t i = first; i < last; i++) {
		LitSplat &lit = lit_splats[i];
		const Vector3 position = transform.xform(Vector3(lit.splat.position[0], lit.splat.position[1], lit.splat.position[2]));
		if (position.is_finite()) {
			const Vector3 inherited_normal = lit.normal;
			lit.normal = surfaces.find_normal(position, transform.basis * _get_deviation(lit.splat), &lit.surface_distance);
			if (lit.normal == Vector3()) {
				continue;
			}
			float opposite_distance = 0.0f;
			const Vector3 opposite = surfaces.find_opposite_normal(position, lit.normal, opposite_distance);
			lit.has_opposite = opposite != Vector3();
			if (lit.has_opposite && lit.normal.dot(inherited_normal) < 0.0f) {
				lit.normal = opposite;
				lit.surface_distance = opposite_distance;
			}
		}
	}
}

void GaussianSplatLightBaker::_vote_sides_block(uint32_t p_index, void *p_userdata) {
	const uint32_t cell_count = vote_cell_starts.size() - 1;
	const uint32_t first_cell = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last_cell = MIN(first_cell + BLOCK_SIZE, cell_count);
	for (uint32_t i = first_cell; i < last_cell; i++) {
		uint32_t neighbors[27];
		uint32_t neighbor_count = 0;
		bool has_changes = false;
		for (int j = 0; j < 27; j++) {
			const uint32_t *neighbor = vote_cells.getptr(vote_order[vote_cell_starts[i]].key + Vector3i(j % 3 - 1, j / 3 % 3 - 1, j / 9 - 1));
			if (neighbor) {
				neighbors[neighbor_count++] = *neighbor;
				has_changes = has_changes || vote_cell_changes[*neighbor];
			}
		}
		if (!has_changes) {
			continue; // The result would be the same as before.
		}

		for (uint32_t j = vote_cell_starts[i]; j < vote_cell_starts[i + 1]; j++) {
			LitSplat &lit = lit_splats[vote_order[j].splat];
			if (!lit.has_opposite) {
				continue;
			}
			const Vote &own = votes[j];
			float sum = own.weight;
			for (uint32_t k = 0; k < neighbor_count; k++) {
				const uint32_t last = vote_cell_starts[neighbors[k] + 1];
				for (uint32_t l = vote_cell_starts[neighbors[k]]; l < last; l++) {
					const Vote &vote = votes[l];
					const float distance_squared = own.position.distance_squared_to(vote.position);
					if (distance_squared < VOTE_DISTANCE * VOTE_DISTANCE && l != j) {
						sum += vote.weight * Math::exp(-0.5f * distance_squared / (VOTE_DEVIATION * VOTE_DEVIATION)) * float(vote.normal.dot(own.normal));
					}
				}
			}
			if (sum < 0.0f) {
				float distance = 0.0f;
				lit.normal = surfaces.find_opposite_normal(own.position, own.normal, distance);
				lit.surface_distance = distance;
				next_vote_cell_changes[i] = true;
			}
		}
	}
}

void GaussianSplatLightBaker::_vote_sides() {
	const Transform3D transform = node->get_global_transform();
	vote_order.resize(lit_splats.size());
	for (uint32_t i = 0; i < lit_splats.size(); i++) {
		const RendererGaussianSplatStorage::PackedSplat &splat = lit_splats[i].splat;
		vote_order[i].splat = i;
		vote_order[i].key = Vector3i((transform.xform(Vector3(splat.position[0], splat.position[1], splat.position[2])) / VOTE_DISTANCE).floor());
	}
	vote_order.sort();

	// Votes that are close to each other are also close in memory, as there are very many pairs.
	votes.resize(vote_order.size());
	for (uint32_t i = 0; i < vote_order.size(); i++) {
		const RendererGaussianSplatStorage::PackedSplat &splat = lit_splats[vote_order[i].splat].splat;
		const Vector3 deviations(RendererGaussianSplatStorage::unpack_scale(splat.scale[0]), RendererGaussianSplatStorage::unpack_scale(splat.scale[1]), RendererGaussianSplatStorage::unpack_scale(splat.scale[2]));
		const float area = deviations.x * deviations.y * deviations.z / MAX(deviations[deviations.min_axis_index()], 1e-20f);
		votes[i].position = transform.xform(Vector3(splat.position[0], splat.position[1], splat.position[2]));
		votes[i].weight = MIN(area, 0.0001f) * splat.opacity;
		if (i == 0 || vote_order[i].key != vote_order[i - 1].key) {
			vote_cells.insert(vote_order[i].key, vote_cell_starts.size());
			vote_cell_starts.push_back(i);
		}
	}
	const uint32_t cell_count = vote_cell_starts.size();
	vote_cell_starts.push_back(votes.size());

	next_vote_cell_changes.resize(cell_count);
	for (bool &has_changed : next_vote_cell_changes) {
		has_changed = true;
	}
	for (int i = 0; i < VOTE_ROUNDS; i++) {
		vote_cell_changes = next_vote_cell_changes;
		for (uint32_t j = 0; j < cell_count; j++) {
			for (uint32_t k = vote_cell_starts[j]; vote_cell_changes[j] && k < vote_cell_starts[j + 1]; k++) {
				votes[k].normal = lit_splats[vote_order[k].splat].normal;
			}
			next_vote_cell_changes[j] = false;
		}
		_run(&GaussianSplatLightBaker::_vote_sides_block, cell_count, 0.0f, 0.0f, String(), nullptr, nullptr);
	}

	vote_order.reset();
	votes.reset();
	vote_cells = HashMap<Vector3i, uint32_t>();
	vote_cell_starts.reset();
	vote_cell_changes.reset();
	next_vote_cell_changes.reset();
}

void GaussianSplatLightBaker::_light_splats_block(uint32_t p_index, void *p_userdata) {
	const Light &light = *current_light;
	const Transform3D transform = node->get_global_transform();
	const float surface_shading = node->get_surface_shading();
	const uint32_t first = first_lit_splat + (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, lit_splats.size());
	const bool trace_meshes = light.shadow && raycaster.is_valid() && !caster_layers.is_empty();
	const bool trace_splats = light.shadow && !tracer.is_empty();
	const uint32_t max_samples = light.size > 0.0f || light.type == Light::TYPE_AREA ? MAX_SAMPLES : MAX_SAMPLES_HARD;

	for (uint32_t i = first; i < last; i++) {
		LitSplat &lit = lit_splats[i];
		const Vector3 center = transform.xform(Vector3(lit.splat.position[0], lit.splat.position[1], lit.splat.position[2]));
		if (!center.is_finite()) {
			continue;
		}
		const Basis deviation = transform.basis * _get_deviation(lit.splat);
		if (light.type != Light::TYPE_DIRECTIONAL) {
			const float radius = Math::sqrt(deviation.get_column(0).length_squared() + deviation.get_column(1).length_squared() + deviation.get_column(2).length_squared()) * 3.0f;
			if (center.distance_to(light.position) - radius > light.get_reach()) {
				continue;
			}
		}

		const bool has_normal = lit.normal != Vector3();
		const float ray_start = has_normal ? 0.0f : MIN(light.shadow_bias, cell_size * RAY_OFFSET);
		const Sample *splat_samples = &samples[(hash_murmur3_one_32(i) % SAMPLE_SETS) * MAX_SAMPLES];
		Vector3 sum;
		Vector3 deviation_sum;
		Vector3 product_sum; // Of the brightness and the deviation.
		float reaching_sum = 0.0f; // Without the direction of the surface.
		float unblocked_sum = 0.0f;
		float brightness_sum = 0.0f;
		float visible = 0.0f;
		float visible_squared = 0.0f;
		uint32_t count = 0;
		while (count < max_samples) {
			const Sample &sample = splat_samples[count];
			Vector3 position = center + deviation.xform(sample.deviation);
			if (has_normal) {
				// Some of the splat is behind the surface, which doesn't mean that it's in the shadow.
				const float height = (position - center).dot(lit.normal) + lit.surface_distance;
				position += lit.normal * MAX(SURFACE_OFFSET - height, 0.0f);
			}

			Vector3 direction;
			float distance = 0.0f;
			Vector3 value = _get_light(light, position, sample.light, direction, distance);
			const float unblocked = _get_luminance(value);
			if (has_normal && value != Vector3()) {
				value *= Math::lerp(1.0f, MAX(float(lit.normal.dot(direction)), 0.0f), surface_shading);
			}
			float transmittance = 1.0f;
			if (value != Vector3()) {
				if (trace_meshes && ray_start < distance) {
					StaticRaycaster::Ray ray(position, direction, ray_start, distance);
					if (raycaster->intersect(ray)) {
						transmittance = 0.0f;
					}
				}
				if (trace_splats && transmittance > 0.0f) {
					transmittance *= tracer.get_transmittance(position, direction, cell_size * RAY_OFFSET, distance);
				}
				value *= Math::lerp(1.0f, transmittance, light.shadow_opacity);
				reaching_sum += unblocked * Math::lerp(1.0f, transmittance, light.shadow_opacity);
				unblocked_sum += unblocked;
			}
			visible += transmittance;
			visible_squared += transmittance * transmittance;

			const float brightness = _get_luminance(value);
			sum += value;
			brightness_sum += brightness;
			deviation_sum += sample.deviation;
			product_sum += sample.deviation * brightness;
			count++;

			if (count >= MIN_SAMPLES && count % MIN_SAMPLES == 0) {
				const float average = visible / count;
				const float variance = visible_squared / count - average * average;
				if (variance < MAX_ERROR * MAX_ERROR * count) {
					break;
				}
			}
		}
		lit.light += sum / count;
		// Samples are evenly spread and have a deviation of 1, so the covariance is the slope.
		lit.slope += product_sum / count - deviation_sum * (brightness_sum / count / count);

		uint32_t light_index = &light - lights.ptr() + 1;
		if (bake_highlights && has_normal && brightness_sum > 0.0f && light_index <= RendererGaussianSplatStorage::MAX_HIGHLIGHT_LIGHTS) {
			float strength = reaching_sum / count;
			float visibility = reaching_sum / unblocked_sum;
			for (int j = 0; j < RendererGaussianSplatStorage::SPLAT_HIGHLIGHT_LIGHTS; j++) {
				if (strength > lit.highlight_strengths[j]) {
					SWAP(light_index, lit.highlight_lights[j]);
					SWAP(strength, lit.highlight_strengths[j]);
					SWAP(visibility, lit.highlight_visibilities[j]);
				}
			}
		}
	}
}

Color GaussianSplatLightBaker::_sample_cells(const LocalVector<Color> &p_cells, const Vector3 &p_position) const {
	const Vector3 position = (p_position - bounds.position) / (cell_size * 2.0f) - Vector3(0.5, 0.5, 0.5);
	const Vector3i base(position.floor());
	const Vector3 offset = position - position.floor();
	Color sum(0, 0, 0, 0);
	for (int i = 0; i < 8; i++) {
		const Vector3i corner(i & 1, (i >> 1) & 1, i >> 2);
		float weight = 1.0f;
		for (int j = 0; j < 3; j++) {
			weight *= corner[j] ? offset[j] : 1.0f - offset[j];
		}
		sum += p_cells[_get_index((base + corner).clamp(Vector3i(), indirect_size - Vector3i(1, 1, 1)), indirect_size)] * weight;
	}
	return sum;
}

void GaussianSplatLightBaker::_reflect_on_splats_block(uint32_t p_index, void *p_userdata) {
	const Transform3D transform = node->get_global_transform();
	const float surface_shading = node->get_surface_shading();
	const uint32_t first = first_lit_splat + (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, lit_splats.size());
	for (uint32_t i = first; i < last; i++) {
		LitSplat &lit = lit_splats[i];
		const Vector3 center = transform.xform(Vector3(lit.splat.position[0], lit.splat.position[1], lit.splat.position[2]));
		if (!center.is_finite()) {
			continue;
		}
		// Cells in the surface are darker than those in front of it.
		const Vector3 front = center + lit.normal * MAX(cell_size * REFLECTION_OFFSET - lit.surface_distance, 0.0f);
		const auto get_light = [&](const Vector3 &p_position) {
			if (!bounds.has_point(p_position)) {
				return Vector3();
			}
			const Color light = _sample_cells(reflected_light, p_position);
			const Color direction = _sample_cells(reflected_direction, p_position);
			const float shading = MAX(1.0f + 2.0f * surface_shading * float(lit.normal.dot(Vector3(direction.r, direction.g, direction.b))), 0.0f);
			return Vector3(light.r, light.g, light.b) * shading;
		};
		lit.light += get_light(front);
		const Basis deviation = transform.basis * _get_deviation(lit.splat);
		for (int j = 0; j < 3; j++) {
			const Vector3 axis = deviation.get_column(j);
			if (axis.length() > cell_size) {
				lit.slope[j] += (_get_luminance(get_light(front + axis)) - _get_luminance(get_light(front - axis))) * 0.5f;
			}
		}
	}
}

bool GaussianSplatLightBaker::_light_splats(uint32_t p_first, float p_from, float p_to, StepFunction p_step, void *p_userdata) {
	first_lit_splat = p_first;
	const uint32_t count = lit_splats.size() - p_first;
	if (use_surfaces) {
		if (!_run(&GaussianSplatLightBaker::_find_surfaces_block, count, p_from, p_from, TTR("Finding surfaces..."), p_step, p_userdata)) {
			return false;
		}
		if (p_first == 0) {
			_vote_sides(); // Those that are added later stay on the same side.
			uint32_t visible_count = 0;
			uint32_t covered_count = 0;
			for (const LitSplat &lit : lit_splats) {
				if (lit.splat.opacity > UINT16_MAX / 10) {
					visible_count++;
					covered_count += lit.normal != Vector3();
				}
			}
			if (covered_count < visible_count * MIN_SURFACE_COVERAGE) {
				use_surfaces = false;
				for (LitSplat &lit : lit_splats) {
					lit.normal = Vector3();
					lit.surface_distance = 0.0f;
				}
			}
		}
	}
	for (uint32_t i = 0; i < lights.size(); i++) {
		if (!_run_with_light(&GaussianSplatLightBaker::_light_splats_block, i, count, Math::lerp(p_from, p_to, float(i) / lights.size()), Math::lerp(p_from, p_to, float(i + 1) / lights.size()), p_step, p_userdata)) {
			return false;
		}
	}
	if (!reflected_light.is_empty()) {
		_run(&GaussianSplatLightBaker::_reflect_on_splats_block, count, p_to, p_to, String(), nullptr, nullptr);
	}
	return true;
}

float GaussianSplatLightBaker::_get_view_variation(uint32_t p_splat) const {
	using Storage = RendererGaussianSplatStorage;

	const Storage::PackedSplat &splat = reinterpret_cast<const Storage::PackedSplat *>(source_data.splats.ptr())[p_splat];
	const float scale = Math::half_to_float(splat.sh_scale);
	const int degree = source->get_sh_degree();
	if (degree == 0 || !(scale > 0.0f)) {
		return 0.0f;
	}
	const uint32_t *words = reinterpret_cast<const uint32_t *>(source_data.sh.ptr() + uint64_t(p_splat) * Storage::get_sh_stride(degree));
	const uint32_t count = ((degree + 1) * (degree + 1) - 1) * 3;
	float squared_sum = 0.0f;
	for (uint32_t i = 0; i < count; i++) {
		const float value = (float((words[i / 8] >> (i % 8 * 4)) & 15) / Storage::SH_QUANTIZED_MAX - 1.0f) * scale;
		squared_sum += value * value;
	}
	// The functions are orthonormal, so this is how far the color is from its average over all directions.
	return Math::sqrt(squared_sum / 3.0f / (4.0f * float(Math::PI)));
}

LocalVector<float> GaussianSplatLightBaker::_find_gloss() const {
	const Transform3D transform = node->get_global_transform();
	struct Average {
		float sum = 0.0f;
		float weight = 0.0f;
	};
	// Surfaces that face different directions don't mix, so there is a grid for each side.
	HashMap<Vector3i, Average> cells[6];
	const auto for_each_cell = [&](uint32_t p_splat, auto p_function) {
		const LitSplat &lit = lit_splats[p_splat];
		const Vector3 position = transform.xform(Vector3(lit.splat.position[0], lit.splat.position[1], lit.splat.position[2])) / GLOSS_CELL_SIZE;
		if (lit.normal == Vector3() || !position.is_finite()) {
			return;
		}
		const int axis = lit.normal.abs().max_axis_index();
		HashMap<Vector3i, Average> &side = cells[axis * 2 + (lit.normal[axis] < 0.0)];
		const Vector3 base = position.floor();
		const Vector3 offset = position - base;
		for (int i = 0; i < 8; i++) {
			const Vector3i corner(i & 1, (i >> 1) & 1, i >> 2);
			float weight = 1.0f;
			for (int j = 0; j < 3; j++) {
				weight *= corner[j] ? offset[j] : 1.0f - offset[j];
			}
			p_function(side, Vector3i(base) + corner, weight);
		}
	};

	for (uint32_t i = 0; i < source_count; i++) {
		const RendererGaussianSplatStorage::PackedSplat &splat = lit_splats[i].splat;
		// Splats that cover more of the surface matter more.
		Vector3 scale(RendererGaussianSplatStorage::unpack_scale(splat.scale[0]), RendererGaussianSplatStorage::unpack_scale(splat.scale[1]), RendererGaussianSplatStorage::unpack_scale(splat.scale[2]));
		scale = scale.min(Vector3(GLOSS_CELL_SIZE, GLOSS_CELL_SIZE, GLOSS_CELL_SIZE));
		const float area = scale.x * scale.y * scale.z / MAX(scale[scale.min_axis_index()], 1e-20);
		const float variation = _get_view_variation(i);
		for_each_cell(i, [&](HashMap<Vector3i, Average> &r_side, const Vector3i &p_cell, float p_weight) {
			Average &average = r_side[p_cell];
			average.sum += variation * area * splat.opacity * p_weight;
			average.weight += area * splat.opacity * p_weight;
		});
	}

	LocalVector<float> gloss;
	gloss.resize_initialized(packed_count);
	for (uint32_t i = 0; i < packed_count; i++) {
		Average average;
		for_each_cell(i, [&](HashMap<Vector3i, Average> &r_side, const Vector3i &p_cell, float p_weight) {
			const Average *cell = r_side.getptr(p_cell);
			if (cell && cell->weight > 0.0f) {
				average.sum += cell->sum / cell->weight * p_weight;
				average.weight += p_weight;
			}
		});
		if (average.weight > 0.0f) {
			gloss[i] = MIN(average.sum / average.weight / MAX_GLOSS_VARIATION, 1.0f);
		}
	}
	return gloss;
}

LocalVector<RendererGaussianSplatStorage::HighlightLight> GaussianSplatLightBaker::_get_highlight_lights() const {
	const Transform3D to_local = node->get_global_transform().affine_inverse();
	const float scale = Math::pow(Math::abs(float(to_local.basis.determinant())), 1.0f / 3.0f);
	LocalVector<RendererGaussianSplatStorage::HighlightLight> result;
	for (uint32_t i = 0; i < MIN(lights.size(), RendererGaussianSplatStorage::MAX_HIGHLIGHT_LIGHTS); i++) {
		const Light &light = lights[i];
		RendererGaussianSplatStorage::HighlightLight highlight = {};
		const Vector3 position = to_local.xform(light.position);
		const Vector3 direction = to_local.basis.xform(light.direction).normalized();
		const Vector3 half_width = to_local.basis.xform(light.area_width * 0.5f);
		const Vector3 half_height = to_local.basis.xform(light.area_height * 0.5f);
		Vector3 color = light.color;
		if (light.area_image.is_valid()) {
			Vector3 sum;
			const Size2i image_size = light.area_image->get_size();
			for (int y = 0; y < image_size.y; y++) {
				for (int x = 0; x < image_size.x; x++) {
					const Color pixel = light.area_image->get_pixel(x, y);
					const Color linear = pixel.srgb_to_linear();
					sum += Vector3(linear.r, linear.g, linear.b) * pixel.a;
				}
			}
			color *= sum / (image_size.x * image_size.y);
		}
		const bool is_directional = light.type == Light::TYPE_DIRECTIONAL;
		if (!is_directional) {
			// Distances are different in the space of the splats.
			color *= Math::pow(scale, light.type == Light::TYPE_AREA ? light.attenuation - 2.0f : light.attenuation);
		}
		for (int j = 0; j < 3; j++) {
			highlight.position[j] = position[j];
			highlight.color[j] = MAX(color[j], 0.0f);
			highlight.direction[j] = direction[j];
			highlight.half_width[j] = half_width[j];
			highlight.half_height[j] = half_height[j];
		}
		highlight.inv_range = is_directional ? 0.0f : 1.0f / (light.range * scale);
		highlight.attenuation = light.attenuation;
		highlight.cos_spot_angle = light.cos_spot_angle;
		highlight.size = is_directional ? light.size : light.size * scale;
		highlight.inv_spot_attenuation = light.type == Light::TYPE_SPOT ? light.inv_spot_attenuation : 0.0f;
		result.push_back(highlight);
	}
	return result;
}

uint32_t GaussianSplatLightBaker::_split_splats(uint32_t p_first, uint32_t p_max_count) {
	struct Candidate {
		float benefit = 0.0f;
		uint32_t splat = 0;
		int axis = 0;
		bool operator<(const Candidate &p_other) const { return benefit > p_other.benefit; }
	};
	LocalVector<Candidate> candidates;
	const Basis basis = node->get_global_transform().basis;
	const Color captured_color = node->get_captured_light_color().srgb_to_linear() * node->get_captured_light_energy();
	const float captured_light = _get_luminance(Vector3(captured_color.r, captured_color.g, captured_color.b));
	const float energy = node->get_scene_light_energy();
	for (uint32_t i = p_first; i < lit_splats.size(); i++) {
		if (i >= source_count && i < packed_count) {
			continue; // Lower levels of detail are small on the screen.
		}
		const LitSplat &lit = lit_splats[i];
		const float light = captured_light + _get_luminance(lit.light) * energy;
		const Basis deviation = basis * _get_deviation(lit.splat);
		const Vector3 lengths(deviation.get_column(0).length(), deviation.get_column(1).length(), deviation.get_column(2).length());
		Candidate candidate;
		candidate.splat = i;
		float largest_step = MAX_TINT_STEP;
		for (int j = 0; j < 3; j++) {
			if (lengths[j] < MIN_SPLIT_DEVIATION) {
				continue;
			}
			// How much the color changes along one standard deviation.
			const float slope = Math::abs(float(lit.slope[j])) * energy;
			const float step = 0.5f * (Math::pow(light + slope, 1.0f / 2.4f) - Math::pow(MAX(light - slope, 0.0f), 1.0f / 2.4f));
			if (step > largest_step) {
				largest_step = step;
				candidate.axis = j;
				// Large splats matter more, but also cost more.
				const float area = lengths.x * lengths.y * lengths.z / MAX(lengths[lengths.min_axis_index()], 1e-20);
				candidate.benefit = step * step * lit.splat.opacity * Math::sqrt(area);
			}
		}
		if (candidate.benefit > 0.0f) {
			candidates.push_back(candidate);
		}
	}

	const uint32_t count = MIN(candidates.size(), p_max_count / (GaussianSplatPainter::SPLIT_COUNT - 1));
	if (count < candidates.size()) {
		SortArray<Candidate> sorter;
		sorter.nth_element(0, candidates.size(), count, candidates.ptr());
	}
	for (uint32_t i = 0; i < count; i++) {
		const LitSplat original = lit_splats[candidates[i].splat];
		lit_splats[candidates[i].splat].is_split = true;
		RendererGaussianSplatStorage::PackedSplat parts[GaussianSplatPainter::SPLIT_COUNT];
		GaussianSplatPainter::split(original.splat, candidates[i].axis, parts);
		for (const RendererGaussianSplatStorage::PackedSplat &part : parts) {
			LitSplat lit;
			lit.splat = part;
			lit.source = original.source;
			lit.normal = original.normal;
			lit_splats.push_back(lit);
		}
	}
	return count * (GaussianSplatPainter::SPLIT_COUNT - 1);
}

Ref<GaussianSplatBakedLight> GaussianSplatLightBaker::bake(GaussianSplat3D *p_node, Node *p_root, StepFunction p_step, void *p_userdata, String &r_error) {
	using PackedPaint = RendererGaussianSplatStorage::PackedPaint;
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	ERR_FAIL_NULL_V(p_node, Ref<GaussianSplatBakedLight>());
	ERR_FAIL_NULL_V(p_root, Ref<GaussianSplatBakedLight>());

	source = p_node->get_splats();
	if (!_prepare(p_node, p_root, p_step, p_userdata, r_error)) {
		return Ref<GaussianSplatBakedLight>();
	}

	const bool bake_probes = node->get_bake_probe_spacing() > 0.0f;
	bool has_grid = false;
	if (bake_probes) {
		// The captured colors are also visible where no light reaches.
		_create_probes();
		_set_bounds(splat_bounds);
		_create_grid();
		if (!_run(&GaussianSplatLightBaker::_bake_captured_probes_block, probes.size(), 0.0f, 0.0f, TTR("Baking light for models..."), p_step, p_userdata)) {
			return Ref<GaussianSplatBakedLight>();
		}
		has_grid = light_bounds == splat_bounds;
		_set_bounds(light_bounds);
	}

	if (lights.is_empty()) {
		// Splats keep their captured light, so there is nothing to store for them.
		_fill_invalid_probes();
		GaussianSplatBakedLight::PackedData probe_data;
		_pack_probes(false, probe_data);
		Ref<GaussianSplatBakedLight> probe_light;
		probe_light.instantiate();
		ERR_FAIL_COND_V(probe_light->set_packed_data(source, probe_data) != OK, Ref<GaussianSplatBakedLight>());
		return probe_light;
	}

	// The grid is only needed for reflected light.
	const float grid_end = node->get_bake_bounces() > 0 ? 0.4f : 0.0f;
	if (node->get_bake_bounces() > 0) {
		if (!has_grid) {
			_create_grid();
		}
		if (!_bake_grid(0.0f, grid_end, p_step, p_userdata)) {
			return Ref<GaussianSplatBakedLight>();
		}
		if (bake_probes && !_run(&GaussianSplatLightBaker::_bake_reflected_probes_block, probes.size(), grid_end, grid_end, TTR("Baking light for models..."), p_step, p_userdata)) {
			return Ref<GaussianSplatBakedLight>();
		}
		const uint32_t cell_count = indirect_size.x * indirect_size.y * indirect_size.z;
		reflected_light.resize(cell_count);
		reflected_direction.resize(cell_count);
		for (uint32_t i = 0; i < cell_count; i++) {
			reflected_light[i] = Color(0, 0, 0, 0);
			reflected_direction[i] = Color(0, 0, 0, 0);
		}
		for (uint32_t i = 0; i < active_indirect_cells.size(); i++) {
			const IndirectCell &cell = indirect[i];
			const Vector3 direction = cell.weight > 0.0f ? cell.direction / cell.weight : Vector3();
			reflected_light[active_indirect_cells[i]] = Color(cell.light.x, cell.light.y, cell.light.z, 1.0);
			reflected_direction[active_indirect_cells[i]] = Color(direction.x, direction.y, direction.z, 1.0);
		}
		_fill_empty_cells(reflected_light, indirect_size);
		_fill_empty_cells(reflected_direction, indirect_size);
	}

	if (use_surfaces && !_smooth_surfaces(p_step, p_userdata)) {
		return Ref<GaussianSplatBakedLight>();
	}

	source_count = source->get_splat_count();
	bake_highlights = node->is_baking_highlights() && use_surfaces;
	packed_count = source_data.splats.size() / sizeof(PackedSplat);
	const uint32_t max_split_count = source_count * MAX_SPLIT_GROWTH;
	const PackedSplat *source_splats = reinterpret_cast<const PackedSplat *>(source_data.splats.ptr());
	lit_splats.reserve(packed_count + max_split_count + max_split_count / (GaussianSplatPainter::SPLIT_COUNT - 1));
	lit_splats.resize(packed_count);
	for (uint32_t i = 0; i < packed_count; i++) {
		lit_splats[i].splat = source_splats[i];
		lit_splats[i].source = i;
	}

	// Splats have a single color, so split large ones where the light changes.
	uint32_t first = 0;
	split_count = 0;
	for (int i = 0; i <= MAX_SPLIT_PASSES; i++) {
		// The first pass is the only one with all of them.
		if (!_light_splats(first, i == 0 ? grid_end : 0.9f, i == 0 ? 0.9f : 0.95f, p_step, p_userdata)) {
			return Ref<GaussianSplatBakedLight>();
		}
		if (i == MAX_SPLIT_PASSES) {
			break;
		}
		const uint32_t end = lit_splats.size();
		const uint32_t added = _split_splats(first, max_split_count - split_count);
		if (added == 0) {
			break;
		}
		split_count += added;
		first = end;
	}

	if (p_step && p_step(0.95f, TTR("Compressing light..."), p_userdata)) {
		return Ref<GaussianSplatBakedLight>();
	}

	// What remains of the splats that were added replaces the original ones, in the same chunk.
	LocalVector<uint32_t> pieces;
	for (uint32_t i = packed_count; i < lit_splats.size(); i++) {
		if (!lit_splats[i].is_split) {
			pieces.push_back(i);
		}
	}
	struct SourceComparator {
		const LitSplat *splats = nullptr;
		bool operator()(uint32_t p_a, uint32_t p_b) const { return splats[p_a].source != splats[p_b].source ? splats[p_a].source < splats[p_b].source : p_a < p_b; }
	};
	SortArray<uint32_t, SourceComparator> sorter;
	sorter.compare.splats = lit_splats.ptr();
	sorter.sort(pieces.ptr(), pieces.size());

	const uint32_t sh_stride = RendererGaussianSplatStorage::get_sh_stride(source->get_sh_degree());
	GaussianSplatBakedLight::PackedData data;
	if (bake_probes) {
		_fill_invalid_probes();
		_pack_probes(true, data);
	}
	ERR_FAIL_COND_V(data.paint.resize(uint64_t(packed_count + pieces.size()) * sizeof(PackedPaint)) != OK, Ref<GaussianSplatBakedLight>());
	ERR_FAIL_COND_V(data.splats.resize(uint64_t(pieces.size()) * sizeof(PackedSplat)) != OK, Ref<GaussianSplatBakedLight>());
	ERR_FAIL_COND_V(data.sh.resize(uint64_t(pieces.size()) * sh_stride) != OK, Ref<GaussianSplatBakedLight>());

	PackedPaint *paint_write = reinterpret_cast<PackedPaint *>(data.paint.ptrw());
	const Basis inverse = node->get_global_transform().basis.inverse();
	const Color captured_color = node->get_captured_light_color().srgb_to_linear() * node->get_captured_light_energy();
	const Vector3 captured_light(captured_color.r, captured_color.g, captured_color.b);
	for (uint32_t i = 0; i < packed_count + pieces.size(); i++) {
		const LitSplat &lit = lit_splats[i < packed_count ? i : pieces[i - packed_count]];
		const Vector3 tint = GaussianSplatPainter::get_tint(captured_light + lit.light * node->get_scene_light_energy());
		paint_write[i].tint = RendererGaussianSplatStorage::pack_tint(tint) | (lit.is_split ? RendererGaussianSplatStorage::PAINT_REPLACED_BIT : 0);
		// The renderer transforms it like a position, so that it's right again in the scene.
		paint_write[i].normal = lit.normal != Vector3() ? RendererGaussianSplatStorage::pack_normal(inverse.xform(lit.normal).normalized()) : 0;
	}

	if (bake_highlights) {
		const LocalVector<RendererGaussianSplatStorage::HighlightLight> highlight_lights = _get_highlight_lights();
		const LocalVector<float> gloss = _find_gloss();
		const uint64_t lights_size = highlight_lights.size() * sizeof(RendererGaussianSplatStorage::HighlightLight);
		ERR_FAIL_COND_V(data.highlights.resize(lights_size + uint64_t(packed_count + pieces.size()) * sizeof(uint32_t)) != OK, Ref<GaussianSplatBakedLight>());
		memcpy(data.highlights.ptrw(), highlight_lights.ptr(), lights_size);
		uint32_t *highlight_write = reinterpret_cast<uint32_t *>(data.highlights.ptrw() + lights_size);
		for (uint32_t i = 0; i < packed_count + pieces.size(); i++) {
			const LitSplat &lit = lit_splats[i < packed_count ? i : pieces[i - packed_count]];
			highlight_write[i] = lit.highlight_lights[0] != 0 ? RendererGaussianSplatStorage::pack_highlight(lit.highlight_lights, lit.highlight_visibilities, gloss[lit.source]) : 0;
		}
	}

	LocalVector<RendererGaussianSplatStorage::Chunk> source_chunks;
	if (source_data.chunks.is_empty()) {
		source_chunks = RendererGaussianSplatStorage::create_chunks(source_splats, packed_count);
	} else {
		source_chunks.resize(source_data.chunks.size() / sizeof(RendererGaussianSplatStorage::Chunk));
		memcpy(source_chunks.ptr(), source_data.chunks.ptr(), source_data.chunks.size());
	}
	LocalVector<RendererGaussianSplatStorage::BakedLightChunk> chunks;
	PackedSplat *splats_write = reinterpret_cast<PackedSplat *>(data.splats.ptrw());
	uint8_t *sh_write = data.sh.ptrw();
	uint32_t source_chunk = 0;
	for (uint32_t i = 0; i < pieces.size(); i++) {
		const LitSplat &lit = lit_splats[pieces[i]];
		splats_write[i] = lit.splat;
		if (sh_stride > 0) {
			memcpy(sh_write + uint64_t(i) * sh_stride, source_data.sh.ptr() + uint64_t(lit.source) * sh_stride, sh_stride);
		}
		while (lit.source - source_chunks[source_chunk].first_splat >= source_chunks[source_chunk].splat_count) {
			source_chunk++;
			ERR_FAIL_COND_V(source_chunk == source_chunks.size(), Ref<GaussianSplatBakedLight>());
		}
		if (chunks.is_empty() || chunks[chunks.size() - 1].chunk != source_chunk || chunks[chunks.size() - 1].splat_count == RendererGaussianSplatStorage::CHUNK_SPLATS) {
			chunks.push_back({ source_chunk, i, 0 });
		}
		chunks[chunks.size() - 1].splat_count++;
	}
	lit_splats.reset();
	if (!chunks.is_empty()) {
		data.chunks.resize(chunks.size() * sizeof(RendererGaussianSplatStorage::BakedLightChunk));
		memcpy(data.chunks.ptrw(), chunks.ptr(), data.chunks.size());
	}

	Ref<GaussianSplatBakedLight> result;
	result.instantiate();
	ERR_FAIL_COND_V(result->set_packed_data(source, data) != OK, Ref<GaussianSplatBakedLight>());
	result->set_bake_settings(node->get_light_settings());
	return result;
}
