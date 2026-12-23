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
	lights.push_back(light);
}

void GaussianSplatLightBaker::_add_caster(const Vector<Vector3> &p_vertices, uint32_t p_layers) {
	if (!p_vertices.is_empty()) {
		raycaster->add_mesh(p_vertices, Vector<int32_t>(), caster_layers.size());
		caster_layers.push_back(p_layers);
	}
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

void GaussianSplatLightBaker::_bake_block(uint32_t p_index, void *p_userdata) {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	const Light &light = *current_light;
	const PackedSplat *splats = reinterpret_cast<const PackedSplat *>(packed_splats->ptr());
	const uint32_t first = (first_block + p_index) * BLOCK_SIZE;
	const uint32_t last = MIN(first + BLOCK_SIZE, splat_count);
	const float transform_scale = MAX(transform.basis.get_column(0).length(), MAX(transform.basis.get_column(1).length(), transform.basis.get_column(2).length()));
	const float reach = light.range + (light.area_width.length() + light.area_height.length()) * 0.5f;
	const bool trace = light.shadow && raycaster.is_valid() && !caster_layers.is_empty();

	for (uint32_t i = first; i < last; i++) {
		const PackedSplat &splat = splats[i];
		const Vector3 center = transform.xform(Vector3(splat.position[0], splat.position[1], splat.position[2]));
		const Vector3 scale(
				RendererGaussianSplatStorage::unpack_scale(splat.scale[0]),
				RendererGaussianSplatStorage::unpack_scale(splat.scale[1]),
				RendererGaussianSplatStorage::unpack_scale(splat.scale[2]));

		if (light.type != Light::TYPE_DIRECTIONAL && center.distance_to(light.position) - scale[scale.max_axis_index()] * transform_scale * 3.0f > reach) {
			continue;
		}

		const Basis basis = transform.basis * Basis(RendererGaussianSplatStorage::unpack_rotation(splat.rotation), scale);
		const Sample *splat_samples = &samples[(hash_murmur3_one_32(i) % SAMPLE_SETS) * MAX_SAMPLES];

		Vector3 sum;
		uint32_t occluded = 0;
		uint32_t count = 0;
		while (count < MAX_SAMPLES) {
			const Sample &sample = splat_samples[count];
			const Vector3 position = center + basis.xform(sample.deviation);
			Vector3 direction;
			float distance = 0.0f;
			Vector3 value = _get_light(light, position, sample.light, direction, distance);
			if (trace && value != Vector3() && light.shadow_bias < distance) {
				StaticRaycaster::Ray ray(position, direction, light.shadow_bias, distance);
				if (raycaster->intersect(ray)) {
					value *= 1.0f - light.shadow_opacity;
					occluded++;
				}
			}
			sum += value;
			count++;

			if (count == MIN_SAMPLES && (occluded == 0 || occluded == count)) {
				break; // Not at the border of a shadow.
			}
		}
		result[i] += sum / count;
	}
}

Ref<GaussianSplatBakedLight> GaussianSplatLightBaker::bake(GaussianSplat3D *p_node, Node *p_root, StepFunction p_step, void *p_userdata, String &r_error) {
	ERR_FAIL_NULL_V(p_node, Ref<GaussianSplatBakedLight>());
	ERR_FAIL_NULL_V(p_root, Ref<GaussianSplatBakedLight>());

	node = p_node;
	const Ref<GaussianSplatData> data = node->get_splats();
	if (data.is_null() || data->get_splat_count() == 0) {
		r_error = TTR("There are no splats to bake light for.");
		return Ref<GaussianSplatBakedLight>();
	}
	packed_splats = &data->get_packed_splats();
	splat_count = data->get_splat_count();
	transform = node->get_global_transform();

	_find_nodes(p_root, false);
	if (lights.is_empty()) {
		r_error = TTR("There are no lights to bake.\nSet the Bake Mode of the lights that should be baked to Static, and make sure that they are visible and that their Cull Mask includes a layer of the Gaussian splats.");
		return Ref<GaussianSplatBakedLight>();
	}

	bool has_shadows = false;
	for (const Light &light : lights) {
		has_shadows = has_shadows || light.shadow;
	}
	if (has_shadows) {
		if (p_step && p_step(0.0f, TTR("Preparing geometry..."), p_userdata)) {
			return Ref<GaussianSplatBakedLight>();
		}
		raycaster = StaticRaycaster::create();
		if (raycaster.is_null()) {
			r_error = TTR("Shadows can't be baked, as the `raycast` module was disabled at compile-time.\nDisable the shadows of all static lights to bake without them.");
			return Ref<GaussianSplatBakedLight>();
		}
		_find_nodes(p_root, true);
		raycaster->commit();
	}

	_create_samples();
	result.resize_initialized(splat_count);

	const uint32_t block_count = Math::division_round_up(splat_count, BLOCK_SIZE);
	for (uint32_t i = 0; i < lights.size(); i++) {
		current_light = &lights[i];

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

		for (first_block = 0; first_block < block_count; first_block += BLOCKS_PER_STEP) {
			if (p_step && p_step((i + float(first_block) / block_count) / lights.size(), vformat(TTR("Baking light: %s"), current_light->name), p_userdata)) {
				return Ref<GaussianSplatBakedLight>();
			}
			WorkerThreadPool::GroupID group = WorkerThreadPool::get_singleton()->add_template_group_task(this, &GaussianSplatLightBaker::_bake_block, (void *)nullptr, MIN(BLOCKS_PER_STEP, block_count - first_block), -1, true, SNAME("BakeGaussianSplatLight"));
			WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
		}

		if (!filtered_casters.is_empty()) {
			raycaster->clear_mesh_filter();
		}
	}

	Vector<uint8_t> packed;
	packed.resize(splat_count * sizeof(uint32_t));
	uint32_t *write = reinterpret_cast<uint32_t *>(packed.ptrw());
	for (uint32_t i = 0; i < splat_count; i++) {
		write[i] = Color(result[i].x, result[i].y, result[i].z).to_rgbe9995();
	}

	Ref<GaussianSplatBakedLight> baked_light;
	baked_light.instantiate();
	baked_light->set_data(packed, data->get_splats_hash());
	return baked_light;
}
