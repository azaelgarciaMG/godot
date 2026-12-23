#[compute]

#version 450

#VERSION_DEFINES

// Projects 3D Gaussians to screen-space ellipses and writes their sort keys.
// Based on "3D Gaussian Splatting for Real-Time Radiance Field Rendering" (Kerbl et al., 2023).

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

// Must match RendererGaussianSplatStorage::PackedSplat.
struct Splat {
	vec4 position_opacity;
	vec4 rotation; // Quaternion, XYZW.
	vec4 scale;
};

// Must match gaussian_splat_raster.glsl.
struct ProjectedSplat {
	vec4 center_extent; // NDC position, and quad half-size in standard deviations.
	vec4 axes; // Quad half-axes in NDC (major XY, minor XY).
	vec4 color; // sRGB-encoded color, and opacity.
};

layout(set = 0, binding = 0, std430) restrict writeonly buffer ProjectedSplats {
	ProjectedSplat data[];
}
projected_splats;

layout(set = 0, binding = 1, std430) restrict buffer DrawArguments {
	uint vertex_count;
	uint instance_count;
	uint first_vertex;
	uint first_instance;
}
draw_arguments;

layout(set = 0, binding = 2, std140) uniform View {
	mat4 projection;
	vec2 half_size; // Half the viewport size, in pixels.
	vec2 pad;
}
view;

// Has to stay identical to the declaration in sort.glsl, which binds the same uniform set.
layout(set = 1, binding = 0, std430) restrict buffer SortBuffer {
	vec2 data[];
}
sort_buffer;

layout(set = 2, binding = 0, std430) restrict readonly buffer Splats {
	Splat data[];
}
splats;

layout(set = 2, binding = 1, std430) restrict readonly buffer SphericalHarmonics {
	uint data[];
}
spherical_harmonics;

layout(push_constant, std430) uniform Params {
	vec4 model_view[3]; // Rows of a 3x4 matrix.
	vec3 camera_position; // In the space of the splat cloud.
	uint splat_count;
	uint output_offset;
	uint sh_degree;
	uint sh_stride; // In 32-bit words.
	uint pad;
}
params;

// Sorts after every visible splat, as those have a negative view-space Z.
#define CULLED_SORT_KEY 1e20
// Centers can be this far outside of the screen before the splat is dropped.
#define CULL_MARGIN 1.2
// Low-pass filter that keeps splats from getting thinner than a pixel, in pixels squared.
#define PIXEL_VARIANCE 0.3
#define MAX_EXTENT 3.0
#define MIN_ALPHA (1.0 / 255.0)

vec3 get_sh(uint p_splat, uint p_coefficient) {
	uint base = p_splat * params.sh_stride;
	uint first = p_coefficient * 3;
	vec3 value;
	for (uint i = 0; i < 3; i++) {
		uint index = first + i;
		vec2 pair = unpackHalf2x16(spherical_harmonics.data[base + (index >> 1)]);
		value[i] = (index & 1u) == 0u ? pair.x : pair.y;
	}
	return value;
}

vec3 evaluate_color(uint p_splat, vec3 p_direction) {
	float x = p_direction.x;
	float y = p_direction.y;
	float z = p_direction.z;

	vec3 color = vec3(0.5) + 0.28209479177387814 * get_sh(p_splat, 0);

	if (params.sh_degree >= 1) {
		color += 0.4886025119029199 * (-y * get_sh(p_splat, 1) + z * get_sh(p_splat, 2) - x * get_sh(p_splat, 3));
	}

	float xx = x * x;
	float yy = y * y;
	float zz = z * z;

	if (params.sh_degree >= 2) {
		color += 1.0925484305920792 * (x * y * get_sh(p_splat, 4) - y * z * get_sh(p_splat, 5) - x * z * get_sh(p_splat, 7));
		color += 0.31539156525252005 * (2.0 * zz - xx - yy) * get_sh(p_splat, 6);
		color += 0.5462742152960396 * (xx - yy) * get_sh(p_splat, 8);
	}

	if (params.sh_degree >= 3) {
		color -= 0.5900435899266435 * y * (3.0 * xx - yy) * get_sh(p_splat, 9);
		color += 2.890611442640554 * x * y * z * get_sh(p_splat, 10);
		color -= 0.4570457994644658 * y * (4.0 * zz - xx - yy) * get_sh(p_splat, 11);
		color += 0.3731763325901154 * z * (2.0 * zz - 3.0 * xx - 3.0 * yy) * get_sh(p_splat, 12);
		color -= 0.4570457994644658 * x * (4.0 * zz - xx - yy) * get_sh(p_splat, 13);
		color += 1.445305721320277 * z * (xx - yy) * get_sh(p_splat, 14);
		color -= 0.5900435899266435 * x * (xx - 3.0 * yy) * get_sh(p_splat, 15);
	}

	return max(color, vec3(0.0));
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

void main() {
	uint index = gl_GlobalInvocationID.x;
	if (index >= params.splat_count) {
		return;
	}

	uint output_index = params.output_offset + index;
	sort_buffer.data[output_index] = vec2(CULLED_SORT_KEY, float(output_index));

	Splat splat = splats.data[index];
	float opacity = splat.position_opacity.w;
	if (opacity <= MIN_ALPHA) {
		return;
	}

	vec4 position = vec4(splat.position_opacity.xyz, 1.0);
	vec3 view_position = vec3(dot(params.model_view[0], position), dot(params.model_view[1], position), dot(params.model_view[2], position));
	vec4 clip = view.projection * vec4(view_position, 1.0);

	if (clip.w <= 0.0 || clip.z < 0.0 || clip.z > clip.w || any(greaterThan(abs(clip.xy), vec2(clip.w * CULL_MARGIN)))) {
		return;
	}

	vec3 ndc = clip.xyz / clip.w;

	// Factor of the view-space covariance, which is `transform * transpose(transform)`.
	mat3 transform = transpose(mat3(params.model_view[0].xyz, params.model_view[1].xyz, params.model_view[2].xyz)) * quaternion_to_matrix(splat.rotation);
	transform[0] *= splat.scale.x;
	transform[1] *= splat.scale.y;
	transform[2] *= splat.scale.z;

	// Jacobian of the projection to pixels. Written in terms of the matrix rows so that it holds for
	// orthogonal and off-center projections too.
	vec3 row_x = vec3(view.projection[0][0], view.projection[1][0], view.projection[2][0]);
	vec3 row_y = vec3(view.projection[0][1], view.projection[1][1], view.projection[2][1]);
	vec3 row_w = vec3(view.projection[0][3], view.projection[1][3], view.projection[2][3]);
	vec3 pixel_x = ((row_x - ndc.x * row_w) * (view.half_size.x / clip.w)) * transform;
	vec3 pixel_y = ((row_y - ndc.y * row_w) * (view.half_size.y / clip.w)) * transform;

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

	// Cut the quad where the splat stops being visible.
	float extent = min(MAX_EXTENT, sqrt(2.0 * log(opacity / MIN_ALPHA)));

	ProjectedSplat projected;
	projected.center_extent = vec4(ndc, extent);
	projected.axes.xy = direction * (sqrt(major) * extent) / view.half_size;
	projected.axes.zw = vec2(-direction.y, direction.x) * (sqrt(minor) * extent) / view.half_size;
	projected.color = vec4(evaluate_color(index, normalize(position.xyz - params.camera_position)), opacity);
	projected_splats.data[output_index] = projected;

	// Ascending order draws the farthest splats first.
	sort_buffer.data[output_index].x = view_position.z;
	atomicAdd(draw_arguments.vertex_count, 6);
}
