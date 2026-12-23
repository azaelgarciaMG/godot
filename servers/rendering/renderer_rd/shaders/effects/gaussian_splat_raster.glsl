#[vertex]

#version 450

#VERSION_DEFINES

// Must match gaussian_splat_project.glsl.
struct ProjectedSplat {
	vec4 center_extent;
	vec4 axes;
	vec4 color;
};

layout(set = 0, binding = 0, std430) restrict readonly buffer ProjectedSplats {
	ProjectedSplat data[];
}
projected_splats;

layout(set = 0, binding = 1, std430) restrict readonly buffer SortBuffer {
	vec2 data[];
}
sort_buffer;

layout(location = 0) flat out vec4 color_interp;
layout(location = 1) out vec2 offset_interp;

const vec2 corners[6] = vec2[](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

void main() {
	// All quads go in a single instance, as primitives are guaranteed to blend in order.
	uint order = uint(gl_VertexIndex) / 6;
	vec2 corner = corners[uint(gl_VertexIndex) % 6];

	ProjectedSplat splat = projected_splats.data[uint(sort_buffer.data[order].y)];

	color_interp = splat.color;
	offset_interp = corner * splat.center_extent.w;
	gl_Position = vec4(splat.center_extent.xy + corner.x * splat.axes.xy + corner.y * splat.axes.zw, splat.center_extent.z, 1.0);
}

#[fragment]

#version 450

#VERSION_DEFINES

layout(location = 0) flat in vec4 color_interp;
layout(location = 1) in vec2 offset_interp;

#ifdef USE_DEPTH_TEXTURE
layout(set = 1, binding = 0) uniform sampler2D scene_depth;
#endif

layout(location = 0) out vec4 frag_color;

void main() {
#ifdef USE_DEPTH_TEXTURE
	// Depth is reversed, larger values are closer.
	if (gl_FragCoord.z < texelFetch(scene_depth, ivec2(gl_FragCoord.xy), 0).r) {
		discard;
	}
#endif

	float alpha = color_interp.a * exp(-0.5 * dot(offset_interp, offset_interp));
	if (alpha < 1.0 / 255.0) {
		discard;
	}

	// Blended with premultiplied alpha, in the sRGB-encoded space splats are trained in.
	frag_color = vec4(color_interp.rgb * alpha, alpha);
}
