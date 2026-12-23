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

layout(location = 0) out vec4 frag_color;

#ifdef USE_LIGHTING

#include "../area_lights_inc.glsl"
#include "../light_data_inc.glsl"
#include "../scene_data_inc.glsl"
#include "gaussian_splat_inc.glsl"

layout(set = 0, binding = 1) uniform usampler2D source_surface;

layout(set = 0, binding = 2, std140) uniform View {
	SplatView data;
}
view;

// Must match GaussianSplats::LightingSettings.
struct LightingSettings {
	float captured_light_energy;
	float scene_light_energy;
	uint layer_mask;
	uint pad;
};

layout(set = 0, binding = 3, std140) uniform Lighting {
	LightingSettings data[MAX_LIGHTING_SETTINGS];
}
lighting;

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

layout(push_constant, std430) uniform Params {
	uint cluster_shift;
	uint cluster_width;
	uint cluster_type_size;
	uint max_cluster_element_count_div_32;
	uint directional_light_count;
	uint soft_shadow_samples;
	uint directional_soft_shadow_samples;
	uint pad;
}
params;

// The order of lights in the cluster buffer, see ClusterBuilderRD::ElementType.
#define LIGHT_TYPE_OMNI 0
#define LIGHT_TYPE_SPOT 1
#define LIGHT_TYPE_AREA 2
#define LIGHT_TYPE_COUNT 3

// The following functions match how scene_forward_lights_inc.glsl lights geometry, except that they don't
// use a normal. Splats don't have a reliable one, so they are lit as if they were facing the light. This
// also means that there is no normal bias. Shadows are filtered, but don't get softer with the distance.

float quick_hash(vec2 pos) {
	const vec3 magic = vec3(0.06711056, 0.00583715, 52.9829189);
	return fract(magic.z * fract(dot(pos, magic.xy)));
}

mat2 get_disk_rotation() {
	float r = quick_hash(gl_FragCoord.xy + vec2(scene_data_block.data.taa_frame_count * 5.588238)) * M_TAU;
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

vec3 get_omni_light(LightData p_light, vec3 p_position, mat2 p_disk_rotation) {
	float attenuation = get_omni_attenuation(distance(p_light.position, p_position), p_light.inv_radius, p_light.attenuation);
	if (attenuation > 1e-6 && p_light.shadow_opacity > 0.001) {
		// Omni lights use the direction to store the offset between the two halves of the shadow map.
		attenuation *= get_paraboloid_shadow(p_light, p_position, p_light.direction.xy, p_light.inv_radius, p_disk_rotation);
	}
	return p_light.color * (attenuation / M_PI);
}

vec3 get_spot_light(LightData p_light, vec3 p_position, mat2 p_disk_rotation) {
	vec3 to_light = p_light.position - p_position;
	float light_distance = length(to_light);
	float attenuation = get_omni_attenuation(light_distance, p_light.inv_radius, p_light.attenuation);
	float scos = max(dot(-to_light / max(light_distance, 1e-6), p_light.direction), p_light.cone_angle);
	float spot_rim = max(1e-4, (1.0 - scos) / (1.0 - p_light.cone_angle));
	attenuation *= 1.0 - pow(spot_rim, p_light.cone_attenuation);
	if (attenuation > 1e-6 && p_light.shadow_opacity > 0.001) {
		attenuation *= get_spot_shadow(p_light, p_position, p_disk_rotation);
	}
	return p_light.color * (attenuation / M_PI);
}

vec3 get_area_light(LightData p_light, vec3 p_position, mat2 p_disk_rotation) {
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

	float diffuse;
	vec3 texture_color;
	ltc_evaluate_diff(to_light / light_distance, points, p_light.projector_rect, p_light.cone_angle, area_light_atlas, linear_sampler_with_mipmaps, diffuse, texture_color);
	return p_light.color * texture_color * (diffuse / M_TAU * attenuation);
}

vec3 get_scene_light(vec3 p_position, uint p_layer_mask) {
	mat2 disk_rotation = get_disk_rotation();
	vec3 light = vec3(0.0);

	for (uint i = 0; i < params.directional_light_count; i++) {
		if ((directional_lights.data[i].mask & p_layer_mask) == 0) {
			continue;
		}
		float shadow = directional_lights.data[i].shadow_opacity > 0.001 ? get_directional_shadow(i, p_position, disk_rotation) : 1.0;
		light += directional_lights.data[i].color * (directional_lights.data[i].energy / M_PI * shadow);
	}

	uvec2 cluster_position = uvec2(gl_FragCoord.xy) >> params.cluster_shift;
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
					if ((omni_lights.data[index].mask & p_layer_mask) != 0) {
						light += get_omni_light(omni_lights.data[index], p_position, disk_rotation);
					}
				} else if (type == LIGHT_TYPE_SPOT) {
					if ((spot_lights.data[index].mask & p_layer_mask) != 0) {
						light += get_spot_light(spot_lights.data[index], p_position, disk_rotation);
					}
				} else if ((area_lights.data[index].mask & p_layer_mask) != 0) {
					light += get_area_light(area_lights.data[index], p_position, disk_rotation);
				}
			}
		}

		cluster_offset += params.cluster_type_size;
	}

	return light;
}

vec3 get_view_position(float p_distance) {
	vec4 position = view.data.inv_projection * vec4(gl_FragCoord.xy / view.data.half_size - 1.0, 1.0, 1.0);
	position.xyz /= position.w;
	bool orthogonal = view.data.projection[2][3] == 0.0;
	return orthogonal ? vec3(position.xy, -p_distance) : normalize(position.xyz) * p_distance;
}

#endif // USE_LIGHTING

vec3 srgb_to_linear(vec3 p_color) {
	return mix(pow((p_color + vec3(0.055)) * (1.0 / 1.055), vec3(2.4)), p_color * (1.0 / 12.92), lessThan(p_color, vec3(0.04045)));
}

void main() {
	vec4 color = texelFetch(source_color, ivec2(gl_FragCoord.xy), 0);
	if (color.a <= 0.0) {
		discard;
	}

	color.rgb = srgb_to_linear(color.rgb / color.a);

#ifdef USE_LIGHTING
	uint surface = texelFetch(source_surface, ivec2(gl_FragCoord.xy), 0).r;
	LightingSettings settings = lighting.data[surface & LIGHTING_INDEX_MASK];
	vec3 light = vec3(settings.captured_light_energy);
	if (settings.scene_light_energy > 0.0) {
		light += settings.scene_light_energy * get_scene_light(get_view_position(uintBitsToFloat(surface)), settings.layer_mask);
	}
	// Negative lights can't remove more than what is there.
	color.rgb *= max(light, vec3(0.0));
#endif

	frag_color = vec4(color.rgb * color.a, color.a);
}
