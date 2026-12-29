#[compute]

#version 450

#VERSION_DEFINES

// Projects 3D Gaussians to screen-space ellipses and writes their sort keys.
// Based on "3D Gaussian Splatting for Real-Time Radiance Field Rendering" (Kerbl et al., 2023).

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

// Must match RendererGaussianSplatStorage::PackedSplat.
struct Splat {
	vec3 position;
	uint rotation;
	uint scale_xy;
	uint scale_z_opacity;
	uint color_rg;
	uint color_b_sh_scale;
};

#include "gaussian_splat_inc.glsl"

layout(set = 0, binding = 0, std430) restrict writeonly buffer ProjectedSplats {
	ProjectedSplat data[];
}
projected_splats;

layout(set = 0, binding = 1, std430) restrict buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 2, std140) uniform View {
	SplatView data;
}
view;

layout(set = 0, binding = 3, std430) restrict writeonly buffer SortBuffer {
	uvec2 data[]; // Key, and projected splat index.
}
sort_buffer;

struct VisibleChunk {
	uint first_splat;
	uint splat_count;
	float weight; // Below 1 while fading to another level of detail, which is drawn at the same time.
	uint first_sh; // In 32-bit words.
	uint first_paint;
};

layout(set = 0, binding = 5, std430) restrict readonly buffer VisibleChunks {
	VisibleChunk data[]; // Each has its own workgroup.
}
visible_chunks;

#ifdef USE_LIGHTING
layout(set = 0, binding = 4, std430) restrict writeonly buffer SplatSurfaces {
	SplatSurface data[];
}
splat_surfaces;
#endif

layout(set = 1, binding = 0, std430) restrict readonly buffer Splats {
	Splat data[];
}
splats;

layout(set = 1, binding = 1, std430) restrict readonly buffer SphericalHarmonics {
	uint data[];
}
spherical_harmonics;

// See RendererGaussianSplatStorage::PackedPaint. These are only dummies if they aren't needed.
layout(set = 1, binding = 2, std430) restrict readonly buffer Paint {
	uvec2 data[];
}
paint;

layout(set = 1, binding = 3, std430) restrict readonly buffer SecondPaint {
	uvec2 data[];
}
second_paint;

// See RendererGaussianSplatStorage::HighlightLight. The values of the splats come after the lights.
layout(set = 1, binding = 4, std430) restrict readonly buffer Highlights {
	uint data[];
}
highlights;

layout(set = 1, binding = 5, std430) restrict readonly buffer SecondHighlights {
	uint data[];
}
second_highlights;

#ifdef USE_RELIEF
layout(set = 2, binding = 0) uniform sampler2D relief_heights;
layout(set = 2, binding = 1) uniform sampler2D relief_paint;

// Must match GaussianSplatStorage::ReliefUBO.
layout(set = 2, binding = 2, std140) uniform Relief {
	vec4 to_area[3]; // Rows of a 3x4 matrix. Inside of the area, all coordinates are between -0.5 and 0.5.
	vec4 offset; // Of a height of 1, in the space of the splat cloud.
}
relief;
#endif

layout(push_constant, std430) uniform Params {
	vec4 model_view[3]; // Rows of a 3x4 matrix.
	vec3 camera_position; // In the space of the splat cloud.
	uint first_chunk;
	uint sh_degree;
	uint sh_stride; // In 32-bit words.
	uint lighting_index;
	uint paint_flags;
	vec3 captured_light; // White if the scene lights the splats too, which applies both for each pixel.
	float baked_light_blend; // How much of the second baked light there is.
	vec3 captured_tint;
	float captured_reflections; // How much there is of the colors that depend on the view.
	uint highlight_light_counts; // Of both baked lights, with 16 bits each.
	float highlight_energy;
	float highlight_roughness;
	float highlight_min_gloss;
}
params;

// Must match GaussianSplats::PaintFlags.
#define PAINT_BAKED_LIGHT 1u
#define PAINT_SECOND_BAKED_LIGHT 2u
#define PAINT_BLEND 4u

// Must match RendererGaussianSplatStorage::PAINT_REPLACED_BIT.
#define PAINT_REPLACED_BIT (1u << 30)

// The shape of splats is projected as if their center wasn't farther out than this, in NDC. The linear
// approximation breaks down at grazing angles, and would stretch them over the whole screen. Dropping
// them instead makes large splats pop in and out at the borders.
#define MAX_SHAPE_NDC 1.05
// Splats fade out when their center is within this many standard deviations of the near plane.
#define NEAR_FADE_DEVIATIONS 3.0
// Low-pass filter that keeps splats from getting thinner than a pixel, in pixels squared.
#define PIXEL_VARIANCE 0.3

// Must match RendererGaussianSplatStorage.
#define MIN_LOG_SCALE -32.0
#define MAX_LOG_SCALE 32.0
#define SH_QUANTIZED_MAX 7.0

vec4 unpack_rotation(uint p_rotation) {
	vec3 components = vec3((uvec3(p_rotation) >> uvec3(0, 10, 20)) & 1023u) * (sqrt(2.0) / 1023.0) - sqrt(0.5);
	float largest = sqrt(max(1.0 - dot(components, components), 0.0));
	switch (p_rotation >> 30) {
		case 0:
			return vec4(largest, components);
		case 1:
			return vec4(components.x, largest, components.yz);
		case 2:
			return vec4(components.xy, largest, components.z);
		default:
			return vec4(components, largest);
	}
}

// Normalized to the scale of the splat. The constant term isn't included, so coefficients start at 1.
vec3 get_sh(uint p_base, uint p_coefficient) {
	uint first = (p_coefficient - 1) * 3;
	vec3 value;
	for (uint i = 0; i < 3; i++) {
		uint index = first + i;
		value[i] = float((spherical_harmonics.data[p_base + (index >> 3)] >> ((index & 7u) * 4)) & 15u);
	}
	return value / SH_QUANTIZED_MAX - 1.0;
}

vec3 evaluate_color(uint p_sh_base, vec3 p_constant, float p_sh_scale, vec3 p_direction) {
	float x = p_direction.x;
	float y = p_direction.y;
	float z = p_direction.z;

	vec3 color = vec3(0.0);

	if (params.sh_degree >= 1) {
		color += 0.4886025119029199 * (-y * get_sh(p_sh_base, 1) + z * get_sh(p_sh_base, 2) - x * get_sh(p_sh_base, 3));
	}

	float xx = x * x;
	float yy = y * y;
	float zz = z * z;

	if (params.sh_degree >= 2) {
		color += 1.0925484305920792 * (x * y * get_sh(p_sh_base, 4) - y * z * get_sh(p_sh_base, 5) - x * z * get_sh(p_sh_base, 7));
		color += 0.31539156525252005 * (2.0 * zz - xx - yy) * get_sh(p_sh_base, 6);
		color += 0.5462742152960396 * (xx - yy) * get_sh(p_sh_base, 8);
	}

	if (params.sh_degree >= 3) {
		color -= 0.5900435899266435 * y * (3.0 * xx - yy) * get_sh(p_sh_base, 9);
		color += 2.890611442640554 * x * y * z * get_sh(p_sh_base, 10);
		color -= 0.4570457994644658 * y * (4.0 * zz - xx - yy) * get_sh(p_sh_base, 11);
		color += 0.3731763325901154 * z * (2.0 * zz - 3.0 * xx - 3.0 * yy) * get_sh(p_sh_base, 12);
		color -= 0.4570457994644658 * x * (4.0 * zz - xx - yy) * get_sh(p_sh_base, 13);
		color += 1.445305721320277 * z * (xx - yy) * get_sh(p_sh_base, 14);
		color -= 0.5900435899266435 * x * (xx - 3.0 * yy) * get_sh(p_sh_base, 15);
	}

	return vec3(0.5) + 0.28209479177387814 * p_constant + color * p_sh_scale;
}

#define M_PI 3.14159265359
#define HIGHLIGHT_LIGHT_WORDS 20
// How much light surfaces reflect when they are seen from the front, like for materials with the default specular.
#define HIGHLIGHT_REFLECTANCE 0.04
// Highlights reach their full strength at this many times the lowest gloss.
#define HIGHLIGHT_GLOSS_RANGE 2.5

vec4 get_highlight_data(bool p_second, uint p_light, uint p_index) {
	uint first = p_light * HIGHLIGHT_LIGHT_WORDS + p_index * 4;
	if (p_second) {
		return uintBitsToFloat(uvec4(second_highlights.data[first], second_highlights.data[first + 1], second_highlights.data[first + 2], second_highlights.data[first + 3]));
	}
	return uintBitsToFloat(uvec4(highlights.data[first], highlights.data[first + 1], highlights.data[first + 2], highlights.data[first + 3]));
}

// The reflection of a light on a glossy surface, in the space of the splats. This matches the light that the splat got when
// baking, and the reflections of scene_forward_lights_inc.glsl.
vec3 get_highlight(bool p_second, uint p_light, vec3 p_position, vec3 p_normal, vec3 p_to_camera) {
	vec4 position_range = get_highlight_data(p_second, p_light, 0);
	vec4 color_attenuation = get_highlight_data(p_second, p_light, 1);
	vec4 direction_angle = get_highlight_data(p_second, p_light, 2);
	vec4 width_size = get_highlight_data(p_second, p_light, 3);
	vec4 height_spot = get_highlight_data(p_second, p_light, 4);

	vec3 reflected = reflect(-p_to_camera, p_normal);
	float energy = 1.0;
	float spread; // How large the light looks from here, as the tangent of the angle.
	vec3 to_light;
	if (position_range.w <= 0.0) {
		to_light = -direction_angle.xyz;
		spread = width_size.w;
		vec3 center_to_ray = dot(to_light, reflected) * reflected - to_light;
		to_light += center_to_ray * min(spread / max(length(center_to_ray), 1e-6), 1.0);
	} else {
		to_light = position_range.xyz - p_position;
		float width_squared = dot(width_size.xyz, width_size.xyz);
		float height_squared = dot(height_spot.xyz, height_spot.xyz);
		float light_distance;
		if (width_squared > 0.0) {
			float cos_light = -dot(normalize(to_light), direction_angle.xyz);
			if (cos_light <= 0.0) {
				return vec3(0.0);
			}
			// Take the point of the light that the reflection comes closest to.
			float along = dot(reflected, direction_angle.xyz);
			vec3 hit = along < -1e-4 ? reflected * (dot(to_light, direction_angle.xyz) / along) : reflected * length(to_light);
			vec3 offset = hit - to_light;
			vec3 center = to_light;
			to_light += width_size.xyz * clamp(dot(offset, width_size.xyz) / width_squared, -1.0, 1.0) + height_spot.xyz * clamp(dot(offset, height_spot.xyz) / height_squared, -1.0, 1.0);
			vec3 nearest = center - width_size.xyz * clamp(dot(center, width_size.xyz) / width_squared, -1.0, 1.0) - height_spot.xyz * clamp(dot(center, height_spot.xyz) / height_squared, -1.0, 1.0);
			light_distance = length(nearest);
			float area = 4.0 * sqrt(width_squared * height_squared);
			energy = light_distance * light_distance * min(area * cos_light / (M_PI * dot(center, center)), 1.0);
			spread = 0.5 * sqrt(area) / length(center);
		} else {
			light_distance = length(to_light);
			spread = width_size.w / max(light_distance, 1e-6);
			vec3 center_to_ray = dot(to_light, reflected) * reflected - to_light;
			to_light += center_to_ray * min(width_size.w / max(length(center_to_ray), 1e-6), 1.0);
			if (height_spot.w > 0.0) {
				float cos_angle = dot(p_position - position_range.xyz, direction_angle.xyz) / max(light_distance, 1e-6);
				float rim = max((1.0 - max(cos_angle, direction_angle.w)) / (1.0 - direction_angle.w), 1e-4);
				energy *= 1.0 - pow(rim, height_spot.w);
			}
		}
		float falloff = light_distance * position_range.w;
		falloff = max(1.0 - falloff * falloff * falloff * falloff, 0.0);
		energy *= falloff * falloff * pow(max(light_distance, 1e-4), -color_attenuation.w);
	}

	to_light = normalize(to_light);
	float cos_light = dot(p_normal, to_light);
	if (cos_light <= 0.0 || energy <= 0.0) {
		return vec3(0.0);
	}
	float cos_camera = max(dot(p_normal, p_to_camera), 0.05);
	vec3 half_vector = normalize(to_light + p_to_camera);
	float cos_half = max(dot(p_normal, half_vector), 0.0);

	// GGX, where the size of the light makes the reflection wider but not brighter.
	float alpha = params.highlight_roughness * params.highlight_roughness;
	float wide_alpha = min(alpha + 0.5 * spread, 1.0);
	float alpha_squared = alpha * alpha;
	float denominator = cos_half * cos_half * (alpha_squared - 1.0) + 1.0;
	float distribution = alpha_squared / (denominator * denominator); // Without the division by pi, which light energies don't have either.
	distribution *= (alpha / wide_alpha) * (alpha / wide_alpha);
	float visibility = 0.5 / mix(2.0 * cos_light * cos_camera, cos_light + cos_camera, alpha);
	float fresnel = HIGHLIGHT_REFLECTANCE + (1.0 - HIGHLIGHT_REFLECTANCE) * pow(1.0 - clamp(dot(to_light, half_vector), 0.0, 1.0), 5.0);
	return color_attenuation.rgb * (energy * distribution * visibility * fresnel * cos_light);
}

// Of the lights that matter most for the splat.
vec3 get_highlights(bool p_second, uint p_packed, vec3 p_position, uint p_normal, vec3 p_to_camera) {
	float gloss = params.highlight_min_gloss > 0.0 ? smoothstep(1.0, HIGHLIGHT_GLOSS_RANGE, float(p_packed >> 26) / (63.0 * params.highlight_min_gloss)) : 1.0;
	if (gloss <= 0.0 || p_normal == 0) {
		return vec3(0.0);
	}
	vec3 normal = unpack_normal(p_normal);
	// The other side of a surface doesn't get the same light.
	float facing = smoothstep(-0.1, 0.1, dot(normal, p_to_camera));
	vec3 sum = vec3(0.0);
	for (uint i = 0; i < 2 && facing > 0.0; i++) {
		uint light = (p_packed >> (i * 8)) & 255u;
		if (light != 0) {
			sum += get_highlight(p_second, light - 1, p_position, normal, p_to_camera) * (float((p_packed >> (16 + i * 5)) & 31u) / 31.0);
		}
	}
	return sum * (gloss * facing);
}

mat3 quaternion_to_matrix(vec4 q) {
	vec3 q2 = q.xyz * 2.0;
	float xx = q.x * q2.x;
	float yy = q.y * q2.y;
	float zz = q.z * q2.z;
	float xy = q.x * q2.y;
	float xz = q.x * q2.z;
	float yz = q.y * q2.z;
	vec3 w = q.w * q2;
	return mat3(
			1.0 - yy - zz, xy + w.z, xz - w.y,
			xy - w.z, 1.0 - xx - zz, yz + w.x,
			xz + w.y, yz - w.x, 1.0 - xx - yy);
}

#ifdef USE_RELIEF
// Takes the texture as a function that moves the points of a splat, and approximates it by a linear one that keeps the splat
// a Gaussian. Returns the height at its center, and how it changes along the axes of the splat cloud.
float get_relief(vec2 p_uv, mat3 p_shape, out vec3 r_gradient) {
	vec3 axis_x = relief.to_area[0].xyz;
	vec3 axis_y = -relief.to_area[1].xyz;
	vec2 texel = 1.0 / vec2(textureSize(relief_heights, 0));
	// Large splats don't follow details that are smaller than them.
	vec2 deviation = vec2(length(axis_x * p_shape), length(axis_y * p_shape));
	vec2 reach = max(deviation, texel);

	float middle = textureLod(relief_heights, p_uv, 0.0).r;
	vec2 before = vec2(textureLod(relief_heights, p_uv - vec2(reach.x, 0.0), 0.0).r, textureLod(relief_heights, p_uv - vec2(0.0, reach.y), 0.0).r);
	vec2 after = vec2(textureLod(relief_heights, p_uv + vec2(reach.x, 0.0), 0.0).r, textureLod(relief_heights, p_uv + vec2(0.0, reach.y), 0.0).r);
	vec2 slope = (after - before) / (2.0 * reach);
	r_gradient = axis_x * slope.x + axis_y * slope.y;

	vec2 weight = deviation / reach;
	float height = middle + 0.5 * dot(before + after - 2.0 * middle, weight * weight);
	vec2 low = min(before, after);
	vec2 high = max(before, after);
	return clamp(height, min(middle, min(low.x, low.y)), max(middle, max(high.x, high.y)));
}
#endif

void main() {
	VisibleChunk chunk = visible_chunks.data[params.first_chunk + gl_WorkGroupID.x];
	if (gl_LocalInvocationIndex >= chunk.splat_count) {
		return;
	}
	uint index = chunk.first_splat + gl_LocalInvocationIndex;

	Splat splat = splats.data[index];
	vec2 scale_z_opacity = unpackUnorm2x16(splat.scale_z_opacity);
	float opacity = scale_z_opacity.y;
	float weight = chunk.weight;

	// If the baked light replaces this splat by others, they are in another chunk.
	uint paint_index = chunk.first_paint + gl_LocalInvocationIndex;
	uvec2 splat_paint = uvec2(0);
	vec3 tint = vec3(1.0);
	if ((params.paint_flags & PAINT_BAKED_LIGHT) != 0) {
		splat_paint = paint.data[paint_index];
		tint = unpack_tint(splat_paint.x);
	}
	if ((params.paint_flags & PAINT_BLEND) != 0) {
		if ((params.paint_flags & PAINT_BAKED_LIGHT) == 0) {
			tint = params.captured_tint;
		}
		uvec2 other_paint = uvec2(0);
		vec3 other_tint = params.captured_tint;
		if ((params.paint_flags & PAINT_SECOND_BAKED_LIGHT) != 0) {
			other_paint = second_paint.data[paint_index];
			other_tint = unpack_tint(other_paint.x);
		}
		float amount = (splat_paint.x & PAINT_REPLACED_BIT) != 0 ? 0.0 : 1.0 - params.baked_light_blend;
		float other_amount = (other_paint.x & PAINT_REPLACED_BIT) != 0 ? 0.0 : params.baked_light_blend;
		weight *= amount + other_amount;
		tint = pow(mix(pow(tint, vec3(2.4)), pow(other_tint, vec3(2.4)), other_amount / max(amount + other_amount, 0.0001)), vec3(1.0 / 2.4));
		splat_paint.y = splat_paint.y != 0 ? splat_paint.y : other_paint.y;
	} else if ((splat_paint.x & PAINT_REPLACED_BIT) != 0) {
		return;
	}

	if (weight < 1.0) {
		// The same as part of that many layers.
		opacity = 1.0 - pow(1.0 - min(opacity, 0.9999), weight);
	}
	if (opacity <= MIN_ALPHA) {
		return;
	}

	vec4 position = vec4(splat.position, 1.0);
	mat3 shape_axes = quaternion_to_matrix(unpack_rotation(splat.rotation));
	vec3 scale = exp2(mix(vec3(MIN_LOG_SCALE), vec3(MAX_LOG_SCALE), vec3(unpackUnorm2x16(splat.scale_xy), scale_z_opacity.x)));
#ifdef USE_RELIEF
	vec3 relief_tint = vec3(1.0);
	float relief_priority = 0.0;
	vec3 area_position = vec3(dot(relief.to_area[0], position), dot(relief.to_area[1], position), dot(relief.to_area[2], position));
	if (all(lessThan(abs(area_position), vec3(0.5)))) {
		vec2 uv = vec2(area_position.x, -area_position.y) + 0.5;
		vec4 area_paint = textureLod(relief_paint, uv, 0.0);
		opacity *= clamp(area_paint.a, 0.0, 1.0);
		if (opacity <= MIN_ALPHA) {
			return;
		}
		relief_tint = area_paint.rgb;

		vec3 gradient;
		float height = get_relief(uv, mat3(shape_axes[0] * scale.x, shape_axes[1] * scale.y, shape_axes[2] * scale.z), gradient);
		relief_priority = textureLod(relief_heights, uv, 0.0).g * length(relief.offset.xyz * mat3(params.model_view[0].xyz, params.model_view[1].xyz, params.model_view[2].xyz));
		position.xyz += relief.offset.xyz * height;
		shape_axes += outerProduct(relief.offset.xyz, gradient * shape_axes);
		if (splat_paint.y != 0) {
			vec3 normal = unpack_normal(splat_paint.y);
			float stretch = 1.0 + dot(gradient, relief.offset.xyz);
			splat_paint.y = pack_normal(normalize(normal - gradient * (dot(relief.offset.xyz, normal) / (abs(stretch) < 1e-3 ? 1e-3 : stretch))));
		}
	}
#endif
	vec3 view_position = vec3(dot(params.model_view[0], position), dot(params.model_view[1], position), dot(params.model_view[2], position));
	vec4 clip = view.data.projection * vec4(view_position, 1.0);

	if (view_position.z >= 0.0 || clip.w <= 0.0 || clip.z < 0.0 || clip.z > clip.w) {
		return;
	}

	vec3 ndc = clip.xyz / clip.w;

	// Factor of the view-space covariance, which is `transform * transpose(transform)`.
	mat3 transform = transpose(mat3(params.model_view[0].xyz, params.model_view[1].xyz, params.model_view[2].xyz)) * shape_axes;
	transform[0] *= scale.x;
	transform[1] *= scale.y;
	transform[2] *= scale.z;

	// Splats disappear once their center is behind the near plane, so fade them out when getting close.
	float deviation = length(vec3(transform[0].z, transform[1].z, transform[2].z));
	opacity *= smoothstep(0.0, 1.0, (-view_position.z - view.data.near_distance) / max(deviation * NEAR_FADE_DEVIATIONS, view.data.near_distance));
	if (opacity <= MIN_ALPHA) {
		return;
	}

	// Jacobian of the projection to pixels. Written in terms of the matrix rows so that it holds for
	// orthogonal and off-center projections too.
	vec3 row_x = vec3(view.data.projection[0][0], view.data.projection[1][0], view.data.projection[2][0]);
	vec3 row_y = vec3(view.data.projection[0][1], view.data.projection[1][1], view.data.projection[2][1]);
	vec3 row_w = vec3(view.data.projection[0][3], view.data.projection[1][3], view.data.projection[2][3]);
	vec2 shape_ndc = clamp(ndc.xy, vec2(-MAX_SHAPE_NDC), vec2(MAX_SHAPE_NDC));
	vec3 pixel_x = ((row_x - shape_ndc.x * row_w) * (view.data.half_size.x / clip.w)) * transform;
	vec3 pixel_y = ((row_y - shape_ndc.y * row_w) * (view.data.half_size.y / clip.w)) * transform;

	// Screen-space covariance.
	float a = dot(pixel_x, pixel_x) + PIXEL_VARIANCE;
	float b = dot(pixel_x, pixel_y);
	float c = dot(pixel_y, pixel_y) + PIXEL_VARIANCE;

	float middle = 0.5 * (a + c);
	float radius = length(vec2(0.5 * (a - c), b));
	float major = middle + radius;
	float minor = max(middle - radius, PIXEL_VARIANCE);

	vec2 direction = vec2(1.0, 0.0);
	if (radius > 1e-6 * middle) {
		direction = normalize(a >= c ? vec2(major - c, b) : vec2(b, major - a));
	}

	vec2 center = (ndc.xy + 1.0) * view.data.half_size;

	ProjectedSplat projected;
	projected.center = center;
	projected.major_axis = direction / sqrt(major);
	projected.axis_ratio = sqrt(major / minor);
	float view_distance = get_view_distance(view_position, view.data.projection);
	projected.distance = pack_lighting_index(view_distance, params.lighting_index);

	// The center can be outside of the screen, but some of the splat has to be inside.
	SplatShape shape = get_splat_shape(projected, opacity);
	if (any(greaterThan(abs(center - view.data.half_size), view.data.half_size + shape.bounds))) {
		return;
	}

	bool orthogonal = view.data.projection[2][3] == 0.0;
	vec3 direction_from_camera = normalize(orthogonal ? -params.model_view[2].xyz : position.xyz - params.camera_position);
	vec2 color_b_sh_scale = unpackHalf2x16(splat.color_b_sh_scale);
	vec3 constant_color = vec3(unpackHalf2x16(splat.color_rg), color_b_sh_scale.x);
	vec3 color = evaluate_color(chunk.first_sh + gl_LocalInvocationIndex * params.sh_stride, constant_color, color_b_sh_scale.y * params.captured_reflections, direction_from_camera);

	vec3 original_color = max(color, vec3(0.0));
	if (params.paint_flags != 0) {
		color = (color + 0.055) * tint - 0.055;
	}
	color = max(color, vec3(0.0));
#ifdef USE_RELIEF
	color *= relief_tint;
	original_color *= relief_tint;
#endif

	// Light that doesn't depend on the pixel is applied here. The curve of sRGB is a power of a linear
	// function, except for very dark colors, so this looks the same as lighting the blended color.
	vec3 lit_color = params.captured_light == vec3(1.0) ? color : linear_to_srgb(srgb_to_linear(color) * params.captured_light);
	if (params.highlight_light_counts != 0) {
		vec3 highlight = vec3(0.0);
		uint light_count = params.highlight_light_counts & 0xFFFFu;
		float blend = (params.paint_flags & PAINT_BLEND) != 0 ? params.baked_light_blend : 0.0;
		if (light_count > 0) {
			highlight += get_highlights(false, highlights.data[light_count * HIGHLIGHT_LIGHT_WORDS + paint_index], position.xyz, splat_paint.y, -direction_from_camera) * (1.0 - blend);
		}
		light_count = params.highlight_light_counts >> 16;
		if (light_count > 0) {
			highlight += get_highlights(true, second_highlights.data[light_count * HIGHLIGHT_LIGHT_WORDS + paint_index], position.xyz, splat_paint.y, -direction_from_camera) * blend;
		}
		if (any(greaterThan(highlight, vec3(0.0)))) {
			lit_color = linear_to_srgb(srgb_to_linear(lit_color) + highlight * params.highlight_energy);
		}
	}
	projected.color_rg = packHalf2x16(lit_color.rg);
	projected.color_ba = packHalf2x16(vec2(lit_color.b, opacity));

	uint output_index = atomicAdd(state.data.visible_count, 1);
	projected_splats.data[output_index] = projected;
#ifdef USE_LIGHTING
	// Most splats are flat and lie on a surface. This follows its slope, by taking the average distance of
	// the Gaussian at each pixel.
	vec3 distance_axis = (orthogonal ? vec3(0.0, 0.0, -1.0) : view_position / view_distance) * transform;
	vec2 covariance = vec2(dot(distance_axis, pixel_x), dot(distance_axis, pixel_y));
	vec2 slope = vec2(c * covariance.x - b * covariance.y, a * covariance.y - b * covariance.x) / (a * c - b * b);

	SplatSurface surface;
	surface.slope = packHalf2x16(slope * (SLOPE_SCALE / view_distance));
#ifdef USE_PAINT
	uint baked_normal = splat_paint.y;
	surface.normal = 0;
	if (baked_normal != 0) {
		vec3 normal = unpack_normal(baked_normal);
		normal = normalize(vec3(dot(params.model_view[0].xyz, normal), dot(params.model_view[1].xyz, normal), dot(params.model_view[2].xyz, normal)));
		// Normals of thin objects can be those of the other side, so reverse what faces away from the camera.
		// Close to the silhouette the side is right, but the normal isn't exact, so mirror it instead.
		vec3 away = orthogonal ? vec3(0.0, 0.0, -1.0) : view_position / view_distance;
		float facing_away = dot(normal, away);
		vec3 mirrored_normal = normal - 2.0 * max(facing_away, 0.0) * away;
		normal = mix(mirrored_normal, -normal, smoothstep(0.1, 0.3, facing_away));
		surface.normal = pack_normal(normal);
	}
	surface.original_color_rg = packHalf2x16(original_color.rg);
	surface.original_color_b = packHalf2x16(vec2(original_color.b, 0.0));
#endif
	splat_surfaces.data[output_index] = surface;
#endif
	// Distances are positive, so their bits sort like the values. Starting at the near plane, 24 bits are enough
	// for a relative precision of 1/524288 at any distance.
	float sort_distance = view_distance;
#ifdef USE_RELIEF
	sort_distance -= relief_priority;
#endif
	uint key = floatBitsToUint(max(sort_distance, view.data.near_distance)) - floatBitsToUint(view.data.near_distance);
	sort_buffer.data[output_index] = uvec2(key >> 4, output_index);
}
