#[vertex]

#version 450

#VERSION_DEFINES

void main() {
	vec2 base_arr[3] = vec2[](vec2(-1.0, -1.0), vec2(-1.0, 3.0), vec2(3.0, -1.0));
	gl_Position = vec4(base_arr[gl_VertexIndex], 0.0, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(set = 0, binding = 0) uniform sampler2D source_color;

#ifndef MODE_DEPTH
layout(location = 0) out vec4 frag_color;
#endif

#include "gaussian_splat_inc.glsl"

#if defined(USE_LIGHTING) || defined(MODE_DEPTH)

layout(set = 0, binding = 1) uniform usampler2D source_surface;

layout(set = 0, binding = 2, std140) uniform View {
	SplatView data;
}
view;

vec3 get_view_position(vec2 p_coord, float p_distance) {
	vec4 position = view.data.inv_projection * vec4(p_coord / view.data.half_size - 1.0, 1.0, 1.0);
	position.xyz /= position.w;
	bool orthogonal = view.data.projection[2][3] == 0.0;
	return orthogonal ? vec3(position.xy, -p_distance) : normalize(position.xyz) * p_distance;
}

#endif

#ifdef USE_LIGHTING

#include "../area_lights_inc.glsl"
#include "../light_data_inc.glsl"
#include "../oct_inc.glsl"
#include "../scene_data_inc.glsl"

// Must match GaussianSplats::LightingSettings.
struct LightingSettings {
	float scene_light_energy;
	uint layer_mask;
	bool has_baked_light; // The color already includes static lights.
	float surface_shading; // How much light depends on the direction that surfaces face.
	vec3 captured_light; // Multiplies the color.
	bool use_baked_normals; // Instead of estimating them.
};

layout(set = 0, binding = 3, std140) uniform Lighting {
	LightingSettings data[MAX_LIGHTING_SETTINGS];
}
lighting;

#ifndef MODE_NORMALS
layout(set = 0, binding = 4) uniform sampler2D source_normals;
#endif

#ifdef USE_PAINT
layout(set = 0, binding = 5) uniform usampler2D source_baked_normals;
layout(set = 0, binding = 6) uniform sampler2D source_original_color;
#endif

layout(set = 1, binding = 0, std140) uniform SceneDataBlock {
	SceneData data;
}
scene_data_block;

layout(set = 1, binding = 1, std430) restrict readonly buffer OmniLights {
	LightData data[];
}
omni_lights;

layout(set = 1, binding = 2, std430) restrict readonly buffer SpotLights {
	LightData data[];
}
spot_lights;

layout(set = 1, binding = 3, std430) restrict readonly buffer AreaLights {
	LightData data[];
}
area_lights;

layout(set = 1, binding = 4, std140) uniform DirectionalLights {
	DirectionalLightData data[MAX_DIRECTIONAL_LIGHT_DATA_STRUCTS];
}
directional_lights;

layout(set = 1, binding = 5, std430) restrict readonly buffer ClusterBuffer {
	uint data[];
}
cluster_buffer;

layout(set = 1, binding = 6) uniform texture2D shadow_atlas;
layout(set = 1, binding = 7) uniform texture2D directional_shadow_atlas;
layout(set = 1, binding = 8) uniform texture2D area_light_atlas;
layout(set = 1, binding = 9) uniform sampler shadow_sampler;
layout(set = 1, binding = 10) uniform sampler linear_sampler_with_mipmaps;
#ifndef MODE_NORMALS
layout(set = 1, binding = 11) uniform texture3D volumetric_fog_texture;
#ifdef USE_RADIANCE_OCTMAP_ARRAY
layout(set = 1, binding = 12) uniform texture2DArray radiance_octmap;
#else
layout(set = 1, binding = 12) uniform texture2D radiance_octmap;
#endif
#endif

layout(push_constant, std430) uniform Params {
	uint cluster_shift;
	uint cluster_width;
	uint cluster_type_size;
	uint max_cluster_element_count_div_32;
	uint directional_light_count;
	uint soft_shadow_samples;
	uint directional_soft_shadow_samples;
	uint fog_flags;
	float volumetric_fog_inv_length;
	float volumetric_fog_detail_spread;
	uint pad[2];
}
params;

// Must match GaussianSplats::FogFlags.
#define FOG_FLAG_ENABLED 1
#define FOG_FLAG_DEPTH 2
#define FOG_FLAG_VOLUMETRIC 4
#define FOG_FLAG_LEGACY_BLENDING 8

// Normals are estimated at half the resolution. Each of them belongs to the first of the pixels it covers.
#define NORMAL_SCALE 2

#ifdef MODE_NORMALS
vec2 frag_coord = floor(gl_FragCoord.xy) * float(NORMAL_SCALE) + 0.5;
#else
vec2 frag_coord = gl_FragCoord.xy;
#endif

// The order of lights in the cluster buffer, see ClusterBuilderRD::ElementType.
#define LIGHT_TYPE_OMNI 0
#define LIGHT_TYPE_SPOT 1
#define LIGHT_TYPE_AREA 2
#define LIGHT_TYPE_COUNT 3

// The following functions match how scene_forward_lights_inc.glsl lights geometry, except that splats are lit
// as if they were facing the light, unless surface shading is used. The normal for that is only an estimate,
// so there is no normal bias. Shadows are filtered, but don't get softer with the distance.

float quick_hash(vec2 pos) {
	const vec3 magic = vec3(0.06711056, 0.00583715, 52.9829189);
	return fract(magic.z * fract(dot(pos, magic.xy)));
}

mat2 get_disk_rotation() {
	float r = quick_hash(frag_coord + vec2(scene_data_block.data.taa_frame_count * 5.588238)) * M_TAU;
	float sr = sin(r);
	float cr = cos(r);
	return mat2(vec2(cr, -sr), vec2(sr, cr));
}

float sample_shadow(texture2D p_shadow, vec2 p_uv, float p_depth) {
	return textureLod(sampler2DShadow(p_shadow, shadow_sampler), vec3(p_uv, p_depth), 0.0);
}

float sample_directional_shadow(vec3 p_coord, vec2 p_scale, mat2 p_disk_rotation) {
	if (params.directional_soft_shadow_samples == 0) {
		return sample_shadow(directional_shadow_atlas, p_coord.xy, p_coord.z);
	}

	float sum = 0.0;
	for (uint i = 0; i < params.directional_soft_shadow_samples; i++) {
		sum += sample_shadow(directional_shadow_atlas, p_coord.xy + p_scale * (p_disk_rotation * scene_data_block.data.directional_soft_shadow_kernel[i].xy), p_coord.z);
	}
	return sum / float(params.directional_soft_shadow_samples);
}

float get_directional_split_shadow(uint p_light, uint p_split, vec3 p_position, mat2 p_disk_rotation) {
	vec4 position = vec4(p_position + directional_lights.data[p_light].direction * directional_lights.data[p_light].shadow_bias[p_split], 1.0);
	vec4 coord;
	switch (p_split) {
		case 0:
			coord = directional_lights.data[p_light].shadow_matrix1 * position;
			break;
		case 1:
			coord = directional_lights.data[p_light].shadow_matrix2 * position;
			break;
		case 2:
			coord = directional_lights.data[p_light].shadow_matrix3 * position;
			break;
		default:
			coord = directional_lights.data[p_light].shadow_matrix4 * position;
			break;
	}
	coord /= coord.w;

	// Adjust shadow blur with reference to the first split to reduce discrepancy between shadow splits.
	float blur_factor = directional_lights.data[p_light].blend_splits ? 1.0 : directional_lights.data[p_light].shadow_split_offsets.x / directional_lights.data[p_light].shadow_split_offsets[p_split];
	return sample_directional_shadow(coord.xyz, scene_data_block.data.directional_shadow_pixel_size * directional_lights.data[p_light].soft_shadow_scale * blur_factor, p_disk_rotation);
}

float get_directional_shadow(uint p_light, vec3 p_position, mat2 p_disk_rotation) {
	float depth = -p_position.z;
	vec4 split_offsets = directional_lights.data[p_light].shadow_split_offsets;
	uint split = depth < split_offsets.x ? 0 : (depth < split_offsets.y ? 1 : (depth < split_offsets.z ? 2 : 3));

	float shadow = get_directional_split_shadow(p_light, split, p_position, p_disk_rotation);
	if (directional_lights.data[p_light].blend_splits && split < 3) {
		float blend = smoothstep(split_offsets[split] * 0.9, split_offsets[split], depth);
		if (blend > 0.0) {
			shadow = mix(shadow, get_directional_split_shadow(p_light, split + 1, p_position, p_disk_rotation), blend);
		}
	}

	shadow = mix(shadow, 1.0, smoothstep(directional_lights.data[p_light].fade_from, directional_lights.data[p_light].fade_to, p_position.z)); // Done with negative values for performance.
	return mix(1.0, shadow, directional_lights.data[p_light].shadow_opacity);
}

// Omni and area lights use a dual paraboloid shadow map. Area lights only have the first half.
float get_paraboloid_shadow(LightData p_light, vec3 p_position, vec2 p_flip_offset, float p_inv_range, mat2 p_disk_rotation) {
	vec2 texel_size = scene_data_block.data.shadow_atlas_pixel_size;
	vec4 uv_rect = p_light.atlas_rect;
	uv_rect.xy += texel_size;
	uv_rect.zw -= texel_size * 2.0;

	vec3 local_position = (p_light.shadow_matrix * vec4(p_position, 1.0)).xyz;
	float light_distance = length(local_position);
	vec3 direction = local_position / max(light_distance, 1e-6);
	if (direction.z >= 0.0) {
		uv_rect.xy += p_flip_offset;
		p_flip_offset *= -1.0;
	}

	direction.z = 1.0 + abs(direction.z);
	vec2 coord = direction.xy / direction.z;
	float depth = 1.0 - (light_distance - p_light.shadow_bias) * p_inv_range;

	float shadow = 0.0;
	if (params.soft_shadow_samples == 0) {
		shadow = sample_shadow(shadow_atlas, uv_rect.xy + (coord * 0.5 + 0.5) * uv_rect.zw, depth);
	} else {
		vec2 offset_scale = p_light.soft_shadow_scale / direction.z * 2.0 * texel_size / uv_rect.zw;
		for (uint i = 0; i < params.soft_shadow_samples; i++) {
			vec2 sample_coord = coord + offset_scale * (p_disk_rotation * scene_data_block.data.soft_shadow_kernel[i].xy);
			float length_squared = dot(sample_coord, sample_coord);
			vec2 flip = vec2(0.0);
			if (length_squared > 1.0) {
				sample_coord *= 2.0 / sqrt(length_squared) - 1.0;
				flip = p_flip_offset;
			}
			shadow += sample_shadow(shadow_atlas, uv_rect.xy + (sample_coord * 0.5 + 0.5) * uv_rect.zw + flip, depth);
		}
		shadow /= float(params.soft_shadow_samples);
	}
	return mix(1.0, shadow, p_light.shadow_opacity);
}

float get_spot_shadow(LightData p_light, vec3 p_position, mat2 p_disk_rotation) {
	vec4 coord = p_light.shadow_matrix * vec4(p_position, 1.0);
	coord.z += p_light.shadow_bias;
	coord /= coord.w;
	vec2 uv = coord.xy * p_light.atlas_rect.zw + p_light.atlas_rect.xy;

	float shadow = 0.0;
	if (params.soft_shadow_samples == 0) {
		shadow = sample_shadow(shadow_atlas, uv, coord.z);
	} else {
		vec2 scale = p_light.soft_shadow_scale * scene_data_block.data.shadow_atlas_pixel_size;
		for (uint i = 0; i < params.soft_shadow_samples; i++) {
			shadow += sample_shadow(shadow_atlas, uv + scale * (p_disk_rotation * scene_data_block.data.soft_shadow_kernel[i].xy), coord.z);
		}
		shadow /= float(params.soft_shadow_samples);
	}
	return mix(1.0, shadow, p_light.shadow_opacity);
}

float get_omni_attenuation(float p_distance, float p_inv_range, float p_decay) {
	float nd = p_distance * p_inv_range;
	nd *= nd;
	nd *= nd; // nd^4
	nd = max(1.0 - nd, 0.0);
	nd *= nd; // nd^2
	return nd * pow(max(p_distance, 0.0001), -p_decay);
}

// Returns how much of the light a surface gets from a direction. The normal is only used for surface shading.
float get_incidence(vec3 p_normal, vec3 p_to_light, float p_surface_shading) {
	return mix(1.0, max(dot(p_normal, p_to_light), 0.0), p_surface_shading);
}

vec3 get_omni_light(LightData p_light, vec3 p_position, vec3 p_normal, float p_surface_shading, mat2 p_disk_rotation) {
	vec3 to_light = p_light.position - p_position;
	float light_distance = length(to_light);
	float attenuation = get_omni_attenuation(light_distance, p_light.inv_radius, p_light.attenuation);
	attenuation *= get_incidence(p_normal, to_light / max(light_distance, 1e-6), p_surface_shading);
	if (attenuation > 1e-6 && p_light.shadow_opacity > 0.001) {
		// Omni lights use the direction to store the offset between the two halves of the shadow map.
		attenuation *= get_paraboloid_shadow(p_light, p_position, p_light.direction.xy, p_light.inv_radius, p_disk_rotation);
	}
	return p_light.color * (attenuation / M_PI);
}

vec3 get_spot_light(LightData p_light, vec3 p_position, vec3 p_normal, float p_surface_shading, mat2 p_disk_rotation) {
	vec3 to_light = p_light.position - p_position;
	float light_distance = length(to_light);
	float attenuation = get_omni_attenuation(light_distance, p_light.inv_radius, p_light.attenuation);
	float scos = max(dot(-to_light / max(light_distance, 1e-6), p_light.direction), p_light.cone_angle);
	float spot_rim = max(1e-4, (1.0 - scos) / (1.0 - p_light.cone_angle));
	attenuation *= 1.0 - pow(spot_rim, p_light.cone_attenuation);
	attenuation *= get_incidence(p_normal, to_light / max(light_distance, 1e-6), p_surface_shading);
	if (attenuation > 1e-6 && p_light.shadow_opacity > 0.001) {
		attenuation *= get_spot_shadow(p_light, p_position, p_disk_rotation);
	}
	return p_light.color * (attenuation / M_PI);
}

vec3 get_area_light(LightData p_light, vec3 p_position, vec3 p_normal, float p_surface_shading, mat2 p_disk_rotation) {
	vec3 from_light = p_position - p_light.position;
	float width = length(p_light.area_width);
	float height = length(p_light.area_height);
	if (width < 1e-4 || height < 1e-4 || dot(p_light.direction, from_light) <= 0.0) {
		return vec3(0.0);
	}

	vec3 width_axis = p_light.area_width / width;
	vec3 height_axis = p_light.area_height / height;
	vec2 local_position = vec2(dot(from_light, width_axis), dot(from_light, height_axis));
	vec2 closest = clamp(local_position, -0.5 * vec2(width, height), 0.5 * vec2(width, height));
	vec3 to_light = width_axis * closest.x + height_axis * closest.y - from_light;
	float light_distance = length(to_light);
	if (light_distance < 1e-4) {
		return vec3(0.0);
	}

	float attenuation = get_omni_attenuation(light_distance, p_light.inv_radius, p_light.attenuation);
	if (attenuation <= 1e-6) {
		return vec3(0.0);
	}
	if (p_light.shadow_opacity > 0.001) {
		// Shadows of area lights reach further than their range, to cover it from the center.
		attenuation *= get_paraboloid_shadow(p_light, p_position, vec2(0.0), p_light.cone_attenuation, p_disk_rotation);
	}
	// The solid angle already decreases with the square of the distance.
	attenuation *= light_distance * light_distance;

	vec3 half_width = p_light.area_width * 0.5;
	vec3 half_height = p_light.area_height * 0.5;
	vec3 points[4];
	points[0] = -from_light - half_width - half_height;
	points[1] = -from_light + half_width - half_height;
	points[2] = -from_light + half_width + half_height;
	points[3] = -from_light - half_width + half_height;

	// There is no single direction to the light, so this turns the surface instead.
	vec3 normal = mix(to_light / light_distance, p_normal, p_surface_shading);
	float normal_length = length(normal);
	if (normal_length < 1e-4) {
		return vec3(0.0);
	}

	float diffuse;
	vec3 texture_color;
	ltc_evaluate_diff(normal / normal_length, points, p_light.projector_rect, p_light.cone_angle, area_light_atlas, linear_sampler_with_mipmaps, diffuse, texture_color);
	return p_light.color * texture_color * (diffuse / M_TAU * attenuation);
}

bool affects_splats(uint p_light_mask, uint p_bake_mode, LightingSettings p_settings) {
	return (p_light_mask & p_settings.layer_mask) != 0 && (!p_settings.has_baked_light || p_bake_mode != LIGHT_BAKE_STATIC);
}

vec3 get_scene_light(vec3 p_position, vec3 p_normal, float p_surface_shading, LightingSettings p_settings) {
	mat2 disk_rotation = get_disk_rotation();
	vec3 light = vec3(0.0);

	for (uint i = 0; i < params.directional_light_count; i++) {
		if (!affects_splats(directional_lights.data[i].mask, directional_lights.data[i].bake_mode, p_settings)) {
			continue;
		}
		float incidence = get_incidence(p_normal, directional_lights.data[i].direction, p_surface_shading);
		if (incidence > 0.0 && directional_lights.data[i].shadow_opacity > 0.001) {
			incidence *= get_directional_shadow(i, p_position, disk_rotation);
		}
		light += directional_lights.data[i].color * (directional_lights.data[i].energy / M_PI * incidence);
	}

	uvec2 cluster_position = uvec2(frag_coord) >> params.cluster_shift;
	uint cluster_offset = (params.cluster_width * cluster_position.y + cluster_position.x) * (params.max_cluster_element_count_div_32 + 32);
	uint cluster_z = uint(clamp((-p_position.z / scene_data_block.data.z_far) * 32.0, 0.0, 31.0));

	for (uint type = 0; type < LIGHT_TYPE_COUNT; type++) {
		// Range of lights in this slice of the cluster.
		uint range = cluster_buffer.data[cluster_offset + params.max_cluster_element_count_div_32 + cluster_z];
		uint first = range & 0xFFFF;
		uint last = range >> 16;

		for (uint word = first / 32; word * 32 < last; word++) {
			uint mask = cluster_buffer.data[cluster_offset + word];
			while (mask != 0) {
				uint index = word * 32 + findLSB(mask);
				mask &= mask - 1;
				if (index < first || index >= last) {
					continue;
				}

				if (type == LIGHT_TYPE_OMNI) {
					if (affects_splats(omni_lights.data[index].mask, omni_lights.data[index].bake_mode, p_settings)) {
						light += get_omni_light(omni_lights.data[index], p_position, p_normal, p_surface_shading, disk_rotation);
					}
				} else if (type == LIGHT_TYPE_SPOT) {
					if (affects_splats(spot_lights.data[index].mask, spot_lights.data[index].bake_mode, p_settings)) {
						light += get_spot_light(spot_lights.data[index], p_position, p_normal, p_surface_shading, disk_rotation);
					}
				} else if (affects_splats(area_lights.data[index].mask, area_lights.data[index].bake_mode, p_settings)) {
					light += get_area_light(area_lights.data[index], p_position, p_normal, p_surface_shading, disk_rotation);
				}
			}
		}

		cluster_offset += params.cluster_type_size;
	}

	return light;
}

#ifdef MODE_NORMALS

// Whether a light can reach a position, without considering shadows.
bool reaches_position(LightData p_light, uint p_type, vec3 p_position) {
	vec3 from_light = p_position - p_light.position;
	float light_distance = length(from_light);
	if (p_type == LIGHT_TYPE_AREA) {
		// Their range starts at the closest point.
		light_distance -= 0.5 * length(vec2(length(p_light.area_width), length(p_light.area_height)));
	} else if (p_type == LIGHT_TYPE_SPOT && dot(from_light, p_light.direction) <= p_light.cone_angle * light_distance) {
		return false;
	}
	return light_distance * p_light.inv_radius < 1.0;
}

// Checks if there is any light before doing the expensive work of estimating the normal.
bool has_scene_light(vec3 p_position, LightingSettings p_settings) {
	for (uint i = 0; i < params.directional_light_count; i++) {
		if (affects_splats(directional_lights.data[i].mask, directional_lights.data[i].bake_mode, p_settings)) {
			return true;
		}
	}

	uvec2 cluster_position = uvec2(frag_coord) >> params.cluster_shift;
	uint cluster_offset = (params.cluster_width * cluster_position.y + cluster_position.x) * (params.max_cluster_element_count_div_32 + 32);
	uint cluster_z = uint(clamp((-p_position.z / scene_data_block.data.z_far) * 32.0, 0.0, 31.0));

	for (uint type = 0; type < LIGHT_TYPE_COUNT; type++) {
		uint range = cluster_buffer.data[cluster_offset + params.max_cluster_element_count_div_32 + cluster_z];
		uint first = range & 0xFFFF;
		uint last = range >> 16;

		for (uint word = first / 32; word * 32 < last; word++) {
			uint mask = cluster_buffer.data[cluster_offset + word];
			while (mask != 0) {
				uint index = word * 32 + findLSB(mask);
				mask &= mask - 1;
				if (index < first || index >= last) {
					continue;
				}

				LightData light;
				if (type == LIGHT_TYPE_OMNI) {
					light = omni_lights.data[index];
				} else if (type == LIGHT_TYPE_SPOT) {
					light = spot_lights.data[index];
				} else {
					light = area_lights.data[index];
				}
				if (affects_splats(light.mask, light.bake_mode, p_settings) && reaches_position(light, type, p_position)) {
					return true;
				}
			}
		}

		cluster_offset += params.cluster_type_size;
	}

	return false;
}

// Splats only have normals if they were baked, and their shortest axis isn't a good replacement. Instead, this fits
// a plane to the surface around the pixel, which evens out bumps between splats.
#define NORMAL_SAMPLES 24
#define NORMAL_CANDIDATES 5
#define NORMAL_ITERATIONS 2
#define NORMAL_RADIUS 0.02 // Relative to the height of the viewport.
// Samples have less weight when they are off the plane by more than if it was tilted this much, in radians.
#define NORMAL_TOLERANCE 0.3

// Returns the depth in a form that changes linearly over a plane on the screen, which in perspective is the
// inverse. It's relative to `p_reference`. Returns 0 if there are no splats.
float get_planar_depth(ivec2 p_pixel, float p_reference, bool p_orthogonal) {
	if (any(lessThan(p_pixel, ivec2(0))) || any(greaterThanEqual(p_pixel, ivec2(view.data.half_size * 2.0)))) {
		return 0.0;
	}
	float surface_distance = uintBitsToFloat(texelFetch(source_surface, p_pixel, 0).r);
	if (surface_distance < 1e-6) {
		return 0.0;
	}
	if (p_orthogonal) {
		return surface_distance / p_reference;
	}
	vec2 ndc = (vec2(p_pixel) + 0.5) / view.data.half_size - 1.0;
	vec2 ray = (ndc + view.data.projection[2].xy) / vec2(view.data.projection[0][0], view.data.projection[1][1]);
	return p_reference * length(vec3(ray, 1.0)) / surface_distance;
}

// Change of the planar depth per pixel, towards a neighbor along each axis.
vec2 get_depth_slope(ivec2 p_pixel, ivec2 p_step, float p_center, float p_reference, bool p_orthogonal) {
	vec2 depth = vec2(get_planar_depth(p_pixel + ivec2(p_step.x, 0), p_reference, p_orthogonal), get_planar_depth(p_pixel + ivec2(0, p_step.y), p_reference, p_orthogonal));
	return mix((depth - p_center) / vec2(p_step), vec2(0.0), lessThanEqual(depth, vec2(0.0)));
}

// How much a sample belongs to a plane. The error is relative to the distance on the screen, so it's an angle.
float get_plane_weight(vec3 p_sample, vec3 p_origin, vec2 p_slope, float p_tolerance) {
	vec2 offset = p_sample.xy - p_origin.xy;
	float error = (p_sample.z - p_origin.z - dot(offset, p_slope)) / (p_tolerance * (length(offset) + 1.0));
	error *= error;
	return p_sample.z > 0.0 ? 1.0 / (1.0 + error * error) : 0.0;
}

// Returns the normal in view space, and how reliable it is.
vec4 estimate_normal(float p_distance) {
	bool orthogonal = view.data.projection[2][3] == 0.0;
	ivec2 pixel = ivec2(frag_coord);
	float center = get_planar_depth(pixel, p_distance, orthogonal);
	if (center <= 0.0) {
		return vec4(0.0);
	}

	// Converts slopes from per pixel to per unit at a depth of 1, or per unit if orthogonal.
	vec2 slope_scale = view.data.half_size * vec2(view.data.projection[0][0], view.data.projection[1][1]);
	if (orthogonal) {
		slope_scale *= p_distance;
	}

	vec3 samples[NORMAL_SAMPLES];
	float radius = max(NORMAL_RADIUS * 2.0 * view.data.half_size.y, 4.0);
	for (int i = 0; i < NORMAL_SAMPLES; i++) {
		// Evenly spread over a disk.
		float angle = float(i) * 2.39996323;
		ivec2 offset = ivec2(round(vec2(cos(angle), sin(angle)) * (sqrt((float(i) + 0.5) / float(NORMAL_SAMPLES)) * radius)));
		samples[i] = vec3(vec2(offset), get_planar_depth(pixel + offset, p_distance, orthogonal));
	}

	// Pixels at the edge of an object have different surfaces around them, or are a blend of them. Out of planes
	// in different directions, start with the one that fits the most samples.
	float inv_focal_length = 1.0 / min(abs(slope_scale.x), abs(slope_scale.y));
	int wide_step = max(int(radius * 0.35), 2);
	vec2 slope = vec2(0.0);
	float best_score = -1.0;
	for (int i = 0; i < NORMAL_CANDIDATES; i++) {
		ivec2 step = i == 4 ? ivec2(2) : ivec2((i & 1) != 0 ? wide_step : -wide_step, (i & 2) != 0 ? wide_step : -wide_step);
		vec2 candidate = get_depth_slope(pixel, step, center, p_distance, orthogonal);
		// Bumps have a larger effect on the depth of surfaces that are seen from the side.
		vec2 tilt = candidate * slope_scale;
		float tolerance = NORMAL_TOLERANCE * sqrt(1.0 + dot(tilt, tilt)) * inv_focal_length;
		float score = 0.0;
		for (int j = 0; j < NORMAL_SAMPLES; j++) {
			score += get_plane_weight(samples[j], vec3(0.0, 0.0, center), candidate, tolerance);
		}
		// Prefer the actual surfaces over a steep plane that connects the edge of an object with what is behind it.
		score /= sqrt(1.0 + dot(tilt, tilt));
		if (score > best_score) {
			best_score = score;
			slope = candidate;
		}
	}

	vec3 origin = vec3(0.0, 0.0, center);
	float weight_sum = 0.0;
	for (int iteration = 0; iteration < NORMAL_ITERATIONS; iteration++) {
		vec2 tilt = slope * slope_scale;
		float tolerance = NORMAL_TOLERANCE * sqrt(1.0 + dot(tilt, tilt)) * inv_focal_length;

		// Weighted least squares.
		weight_sum = 1e-6;
		vec3 sum = vec3(0.0); // Position and depth.
		vec3 square_sum = vec3(0.0); // XX, XY and YY.
		vec2 depth_sum = vec2(0.0);
		for (int i = 0; i < NORMAL_SAMPLES; i++) {
			float weight = get_plane_weight(samples[i], origin, slope, tolerance);
			weight_sum += weight;
			sum += samples[i] * weight;
			square_sum += samples[i].xxy * samples[i].xyy * weight;
			depth_sum += samples[i].xy * (samples[i].z * weight);
		}

		vec3 average = sum / weight_sum;
		vec3 covariance = square_sum / weight_sum - average.xxy * average.xyy;
		vec2 depth_covariance = depth_sum / weight_sum - average.xy * average.z;
		float determinant = covariance.x * covariance.z - covariance.y * covariance.y;
		if (determinant < 1.0) {
			break; // All on a line, such as for thin wires.
		}
		slope = vec2(covariance.z * depth_covariance.x - covariance.y * depth_covariance.y, covariance.x * depth_covariance.y - covariance.y * depth_covariance.x) / determinant;
		origin = average;
	}

	vec2 gradient = slope * slope_scale;
	vec3 normal;
	if (orthogonal) {
		normal = vec3(gradient, 1.0);
	} else {
		vec2 ray = (frag_coord / view.data.half_size - 1.0 + view.data.projection[2].xy) / vec2(view.data.projection[0][0], view.data.projection[1][1]);
		normal = vec3(-gradient, origin.z + dot(-origin.xy, slope) - dot(gradient, ray));
	}
	return vec4(normalize(normal), smoothstep(0.1, 0.3, weight_sum / float(NORMAL_SAMPLES)));
}

#else

// Averages the normals around the pixel that belong to the same surface.
vec4 get_estimated_normal(vec3 p_position) {
	ivec2 pixel = ivec2(frag_coord);
	ivec2 base = pixel / NORMAL_SCALE;
	vec2 blend = vec2(pixel - base * NORMAL_SCALE) / float(NORMAL_SCALE);
	ivec2 last = textureSize(source_normals, 0) - 1;

	vec4 sum = vec4(0.0);
	float weight_sum = 0.0;
	for (int i = 0; i < 4; i++) {
		ivec2 offset = ivec2(i & 1, i >> 1);
		vec2 blend_weights = mix(1.0 - blend, blend, bvec2(offset));
		float weight = blend_weights.x * blend_weights.y;
		ivec2 source = base + offset;
		if (weight <= 0.0 || any(greaterThan(source, last))) {
			continue;
		}
		vec4 normal = texelFetch(source_normals, source, 0);
		if (normal.w <= 0.0) {
			continue;
		}
		ivec2 source_pixel = source * NORMAL_SCALE;
		vec3 source_position = get_view_position(vec2(source_pixel) + 0.5, uintBitsToFloat(texelFetch(source_surface, source_pixel, 0).r));
		// How far the pixel is from the surface, relative to the distance to the camera.
		float error = dot(normal.xyz, p_position - source_position) / (length(p_position) * 0.005);
		weight /= 1.0 + error * error;
		sum += vec4(normal.xyz, normal.w) * weight;
		weight_sum += weight;
	}
	return weight_sum > 0.0 ? vec4(normalize(sum.xyz), sum.w / weight_sum) : vec4(0.0);
}

// The following functions match the fog of scene_forward_clustered.glsl.

vec3 get_sky_fog_color(vec3 p_position) {
	vec3 direction = scene_data_block.data.radiance_inverse_xform * p_position;
	vec2 uv = vec3_to_oct_with_border(direction, vec2(scene_data_block.data.radiance_border_size, 1.0 - scene_data_block.data.radiance_border_size * 2.0));
	// Always slightly blurred.
	float roughness = mix(1.0 / MAX_ROUGHNESS_LOD, 1.0, 1.0 - (abs(p_position.z) - scene_data_block.data.z_near) / (scene_data_block.data.z_far - scene_data_block.data.z_near));
#ifdef USE_RADIANCE_OCTMAP_ARRAY
	float layer;
	float blend = modf(roughness * MAX_ROUGHNESS_LOD, layer);
	vec3 color = textureLod(sampler2DArray(radiance_octmap, linear_sampler_with_mipmaps), vec3(uv, layer), 0.0).rgb;
	return mix(color, textureLod(sampler2DArray(radiance_octmap, linear_sampler_with_mipmaps), vec3(uv, layer + 1.0), 0.0).rgb, blend);
#else
	return textureLod(sampler2D(radiance_octmap, linear_sampler_with_mipmaps), uv, roughness * MAX_ROUGHNESS_LOD).rgb;
#endif
}

// Returns the light that fog adds, and how much is left of what is behind it.
vec4 get_fog(vec3 p_position) {
	vec3 fog_color = scene_data_block.data.fog_light_color;
	if (scene_data_block.data.fog_aerial_perspective > 0.0) {
		fog_color = mix(fog_color, get_sky_fog_color(p_position), scene_data_block.data.fog_aerial_perspective);
	}
	if (scene_data_block.data.fog_sun_scatter > 0.001) {
		vec3 direction = normalize(p_position);
		for (uint i = 0; i < params.directional_light_count; i++) {
			float amount = pow(max(dot(direction, directional_lights.data[i].direction), 0.0), 8.0);
			fog_color += directional_lights.data[i].color * (directional_lights.data[i].energy * amount * scene_data_block.data.fog_sun_scatter);
		}
	}

	float fog_amount;
	if ((params.fog_flags & FOG_FLAG_DEPTH) != 0) {
		float depth = smoothstep(scene_data_block.data.fog_depth_begin, scene_data_block.data.fog_depth_end, length(p_position));
		fog_amount = pow(depth, scene_data_block.data.fog_depth_curve) * scene_data_block.data.fog_density;
	} else {
		fog_amount = 1.0 - exp(min(0.0, -length(p_position) * scene_data_block.data.fog_density));
	}
	if (abs(scene_data_block.data.fog_height_density) >= 0.0001) {
		float height = dot(scene_data_block.data.inv_view_matrix[1], vec4(p_position, 1.0)) - scene_data_block.data.fog_height;
		fog_amount = max(1.0 - exp(min(0.0, height * scene_data_block.data.fog_height_density)), fog_amount);
	}
	return vec4(fog_color * fog_amount, 1.0 - fog_amount);
}

vec4 get_volumetric_fog(float p_depth) {
	vec3 coord = vec3(frag_coord / (view.data.half_size * 2.0), clamp(p_depth * params.volumetric_fog_inv_length, 0.0, 1.0));
	coord.z = pow(coord.z, params.volumetric_fog_detail_spread);
	return textureLod(sampler3D(volumetric_fog_texture, linear_sampler_with_mipmaps), coord, 0.0);
}

vec3 apply_fog(vec3 p_color, vec3 p_position) {
	vec4 fog = vec4(0.0, 0.0, 0.0, 1.0);
	if ((params.fog_flags & FOG_FLAG_ENABLED) != 0) {
		fog = get_fog(p_position);
	}
	if ((params.fog_flags & FOG_FLAG_VOLUMETRIC) != 0) {
		vec4 volumetric_fog = get_volumetric_fog(-p_position.z);
		if ((params.fog_flags & FOG_FLAG_LEGACY_BLENDING) == 0) {
			fog = vec4(fog.rgb * volumetric_fog.a + volumetric_fog.rgb, fog.a * volumetric_fog.a);
		} else if ((params.fog_flags & FOG_FLAG_ENABLED) != 0) {
			fog = vec4(mix(volumetric_fog.rgb, fog.rgb, volumetric_fog.a), fog.a * volumetric_fog.a);
		} else {
			fog = vec4(volumetric_fog.rgb * (1.0 - volumetric_fog.a), volumetric_fog.a);
		}
	}
	return p_color * fog.a + fog.rgb;
}

#ifdef USE_PAINT

vec4 get_baked_normal() {
	uint normal = texelFetch(source_baked_normals, ivec2(frag_coord), 0).r;
	if (normal == 0) {
		return vec4(0.0);
	}
	vec2 octahedron = vec2(normal & 4095u, (normal >> 12) & 4095u) / 4095.0 * 2.0 - 1.0;
	// It's short if there are splats without a normal, or they face different directions.
	return vec4(octahedron_to_normal(octahedron), smoothstep(0.0, 0.5, float(normal >> 24) / 255.0));
}

#endif

// Returns the normal in view space, and how reliable it is.
vec4 get_normal(vec3 p_position, LightingSettings p_settings) {
	if (p_settings.surface_shading <= 0.0) {
		return vec4(0.0);
	}
#ifdef USE_PAINT
	if (p_settings.use_baked_normals) {
		return get_baked_normal();
	}
#endif
	return get_estimated_normal(p_position);
}

#endif // MODE_NORMALS

#endif // USE_LIGHTING

#ifdef MODE_DEPTH

#ifdef USE_MOTION_VECTORS
layout(location = 0) out vec2 motion_vector;

// From the current view space to the clip space of the previous frame, for each lighting index.
layout(set = 0, binding = 3, std140) uniform Motion {
	mat4 data[MAX_LIGHTING_SETTINGS];
}
motion;
#endif

void main() {
	ivec2 pixel = ivec2(gl_FragCoord.xy);
	// There can only be one depth, so it's the one of what covers most of the pixel.
	if (texelFetch(source_color, pixel, 0).a < 0.5) {
		discard;
	}

	uint surface = texelFetch(source_surface, pixel, 0).r;
	vec3 position = get_view_position(gl_FragCoord.xy, uintBitsToFloat(surface));
	vec4 clip_position = view.data.projection * vec4(position, 1.0);
	gl_FragDepth = clip_position.z / clip_position.w;

#ifdef USE_MOTION_VECTORS
	vec4 previous_position = motion.data[surface & LIGHTING_INDEX_MASK] * vec4(position, 1.0);
	motion_vector = (previous_position.xy / previous_position.w - (clip_position.xy / clip_position.w - view.data.jitter)) * 0.5;
#endif
}

#elif defined(MODE_NORMALS)

void main() {
	frag_color = vec4(0.0);

	uint surface = texelFetch(source_surface, ivec2(frag_coord), 0).r;
	float surface_distance = uintBitsToFloat(surface);
	LightingSettings settings = lighting.data[surface & LIGHTING_INDEX_MASK];
	if (settings.scene_light_energy > 0.0 && settings.surface_shading > 0.0 && !settings.use_baked_normals && has_scene_light(get_view_position(frag_coord, surface_distance), settings)) {
		frag_color = estimate_normal(surface_distance);
	}
}

#else

void main() {
	vec4 color = texelFetch(source_color, ivec2(gl_FragCoord.xy), 0);
	if (color.a <= 0.0) {
		discard;
	}

	color.rgb = srgb_to_linear(color.rgb / color.a);

#ifdef USE_LIGHTING
	uint surface = texelFetch(source_surface, ivec2(gl_FragCoord.xy), 0).r;
	LightingSettings settings = lighting.data[surface & LIGHTING_INDEX_MASK];
	vec3 original_color = color.rgb;
#ifdef USE_PAINT
	original_color = srgb_to_linear(texelFetch(source_original_color, ivec2(gl_FragCoord.xy), 0).rgb / color.a);
#endif
	color.rgb *= settings.captured_light;
	vec3 position = get_view_position(frag_coord, uintBitsToFloat(surface));
	if (settings.scene_light_energy > 0.0) {
		vec4 normal = get_normal(position, settings);
		vec3 scene_light = get_scene_light(position, normal.xyz, settings.surface_shading * normal.w, settings);
		// Negative lights can't remove more than what is there.
		color.rgb = max(color.rgb + original_color * scene_light * settings.scene_light_energy, vec3(0.0));
	}
	if (params.fog_flags != 0) {
		color.rgb = apply_fog(color.rgb, position);
	}
#endif

	frag_color = vec4(color.rgb * color.a, color.a);
}

#endif // MODE_DEPTH
