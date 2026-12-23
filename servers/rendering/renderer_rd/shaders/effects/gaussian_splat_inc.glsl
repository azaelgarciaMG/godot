// Shared by all the Gaussian splat passes.

// Splats fade out at this many standard deviations, or earlier once their opacity isn't visible.
#define MAX_EXTENT 3.0
#define MIN_ALPHA (1.0 / 255.0)

// Side of the raster tiles, in pixels. Bins are made of whole tiles.
#define TILE_SIZE 16
// Splats are binned in chunks of consecutive splats in depth order.
#define CHUNK_SIZE 128
#define MAX_BINS 512
#define MAX_CHUNKS 65535

// Must match GaussianSplats::State.
struct SplatState {
	uint visible_count;
	uint chunk_count;
	uint offset_count; // Number of chunks times number of bins, and one more for the total.
	uint entry_count; // Splats over all bins. Can be larger than what fits in the entry buffer.
};

// Must match GaussianSplats::ViewUBO.
struct SplatView {
	mat4 projection;
	mat4 inv_projection;
	vec2 half_size; // Half the viewport size, in pixels.
	float near_distance; // Of the near plane.
	float pad;
};

struct ProjectedSplat {
	vec2 center; // In pixels.
	vec2 major_axis; // Direction of the longest axis, divided by its standard deviation in pixels.
	float axis_ratio; // Longest over shortest axis.
	float distance; // See get_view_distance(). The lowest bits are the lighting index.
	uint color_rg; // Half floats, sRGB-encoded.
	uint color_ba;
};

// What splats are sorted by, and compared with the scene. Unlike depth, the distance to the camera
// doesn't depend on where it looks. Otherwise, turning the camera would change the order of overlapping
// splats, and with it their blended color.
float get_view_distance(vec3 p_view_position, mat4 p_projection) {
	bool orthogonal = p_projection[2][3] == 0.0;
	return orthogonal ? -p_view_position.z : length(p_view_position);
}

// Clouds with the same lighting settings share an index. It replaces the lowest bits of the distance,
// which leaves a relative precision of 1/65536.
#define LIGHTING_INDEX_MASK 0xFFu
#define MAX_LIGHTING_SETTINGS 256

float pack_lighting_index(float p_distance, uint p_index) {
	return uintBitsToFloat((floatBitsToUint(p_distance) & ~LIGHTING_INDEX_MASK) | p_index);
}

// Slopes are stored relative to the distance, and scaled to make good use of half floats.
#define SLOPE_SCALE 256.0

// What lights in the scene need to know about a splat, besides what is in ProjectedSplat.
struct SplatSurface {
	uint slope; // Change of the distance per pixel, as half floats.
#ifdef USE_UNLIT_COLOR
	uint color_rg; // Color without captured and baked light, as sRGB-encoded half floats.
	uint color_b;
#endif
};

vec3 srgb_to_linear(vec3 p_color) {
	return mix(pow((p_color + vec3(0.055)) * (1.0 / 1.055), vec3(2.4)), p_color * (1.0 / 12.92), lessThan(p_color, vec3(0.04045)));
}

vec3 linear_to_srgb(vec3 p_color) {
	return mix(1.055 * pow(p_color, vec3(1.0 / 2.4)) - 0.055, p_color * 12.92, lessThan(p_color, vec3(0.0031308)));
}

struct SplatShape {
	vec2 direction; // Of the longest axis.
	vec2 half_size; // Along the longest and shortest axis, in pixels.
	vec2 bounds; // Half size of the axis-aligned bounds, in pixels.
};

SplatShape get_splat_shape(ProjectedSplat p_splat, float p_opacity) {
	float extent = min(MAX_EXTENT, sqrt(2.0 * log(max(p_opacity / MIN_ALPHA, 1.0))));
	float deviation = 1.0 / length(p_splat.major_axis);

	SplatShape shape;
	shape.direction = p_splat.major_axis * deviation;
	shape.half_size = vec2(deviation, deviation / p_splat.axis_ratio) * extent;
	vec2 major = shape.direction * shape.half_size.x;
	vec2 minor = shape.direction * shape.half_size.y;
	shape.bounds = sqrt(vec2(major.x * major.x + minor.y * minor.y, major.y * major.y + minor.x * minor.x));
	return shape;
}

// Checks a splat against a square of pixels. Can have false positives next to the corners.
bool splat_overlaps_square(SplatShape p_shape, vec2 p_offset, float p_half_side) {
	vec2 axis_offset = abs(vec2(dot(p_offset, p_shape.direction), dot(p_offset, vec2(-p_shape.direction.y, p_shape.direction.x))));
	float reach = p_half_side * (abs(p_shape.direction.x) + abs(p_shape.direction.y));
	return all(lessThanEqual(abs(p_offset), p_shape.bounds + p_half_side)) && all(lessThanEqual(axis_offset, p_shape.half_size + reach));
}
