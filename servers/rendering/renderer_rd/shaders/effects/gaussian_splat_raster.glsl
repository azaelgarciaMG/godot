#[compute]

#version 450

#VERSION_DEFINES

// Draws the splats of one tile, from front to back. This stops as soon as all of its pixels are opaque
// or behind the scene, which is usually long before the end of the list.

#include "gaussian_splat_inc.glsl"

layout(local_size_x = TILE_SIZE, local_size_y = TILE_SIZE, local_size_z = 1) in;

#define INVOCATION_COUNT (TILE_SIZE * TILE_SIZE)
#define BATCH_SIZE 128
// Each batch is filled with splats from this many entries. Most of them don't cover the tile.
#define ENTRIES_PER_INVOCATION 1
#define WINDOW_SIZE (INVOCATION_COUNT * ENTRIES_PER_INVOCATION)
#define WINDOW_WORDS (WINDOW_SIZE / 32)
// Pixels count as opaque once this little of what is behind them would be visible.
#define MAX_TRANSMITTANCE (1.0 / 128.0)
// Pixels only go through the splats overlapping their part of the tile.
#define SUBTILE_SIZE 8
#define SUBTILES_PER_SIDE (TILE_SIZE / SUBTILE_SIZE)
#define SUBTILE_COUNT (SUBTILES_PER_SIDE * SUBTILES_PER_SIDE)
#define MASK_WORDS (BATCH_SIZE / 32)

layout(set = 0, binding = 0, std430) restrict readonly buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 1, std430) restrict readonly buffer Offsets {
	uint data[];
}
offsets;

layout(set = 0, binding = 2, std430) restrict readonly buffer ProjectedSplats {
	ProjectedSplat data[];
}
projected_splats;

layout(set = 0, binding = 3, std430) restrict readonly buffer Entries {
	uint data[];
}
entries;

layout(set = 0, binding = 4) uniform sampler2D scene_depth;

layout(rgba16f, set = 0, binding = 5) uniform restrict writeonly image2D dest_color;

layout(set = 0, binding = 6, std140) uniform View {
	SplatView data;
}
view;

#ifdef USE_LIGHTING
layout(set = 0, binding = 7, std430) restrict readonly buffer SplatSurfaces {
	SplatSurface data[];
}
splat_surfaces;

// Distance to the surface, as float bits with the lighting index.
layout(r32ui, set = 0, binding = 8) uniform restrict writeonly uimage2D dest_surface;
#endif

#ifdef USE_BAKED_NORMALS
// Octahedral mapping with 12 bits per axis, and the length of the average with 8 bits. 0 if there is none.
layout(r32ui, set = 0, binding = 9) uniform restrict writeonly uimage2D dest_normal;
#endif

#ifdef USE_PAINT
layout(rgba16f, set = 0, binding = 10) uniform restrict writeonly image2D dest_original_color;
#endif

layout(push_constant, std430) uniform Params {
	uvec2 bin_grid;
	uint bin_size; // In pixels.
	uint entry_capacity;
	ivec2 screen_size;
	uint pad[2];
}
params;

shared ProjectedSplat batch[BATCH_SIZE];
#ifdef USE_LIGHTING
shared vec3 batch_surfaces[BATCH_SIZE]; // Depth value at the center, and how it changes per pixel.
#endif
#ifdef USE_BAKED_NORMALS
shared vec3 batch_normals[BATCH_SIZE]; // Null if there is none.
#endif
#ifdef USE_PAINT
shared vec3 batch_original_colors[BATCH_SIZE];
#endif
shared uint batch_masks[SUBTILE_COUNT * MASK_WORDS]; // Splats of the batch that overlap each subtile.
shared uint window_masks[WINDOW_WORDS]; // Entries of the window that can cover the tile.
shared uint unfinished;

// Whether the part of the bin that is covered by a splat includes some of the tile.
bool entry_overlaps_tile(uint p_entry, uvec2 p_first_part, uvec2 p_last_part) {
	uvec4 parts = (uvec4(p_entry) >> uvec4(ENTRY_INDEX_BITS, ENTRY_INDEX_BITS + 2, ENTRY_INDEX_BITS + 4, ENTRY_INDEX_BITS + 6)) & 3u;
	return all(lessThanEqual(parts.xy, p_last_part)) && all(greaterThanEqual(parts.zw, p_first_part));
}

void main() {
	uint local_index = gl_LocalInvocationIndex;
	// Consecutive invocations usually run in lockstep, so they are kept within the same subtile.
	uint subtile = local_index / (SUBTILE_SIZE * SUBTILE_SIZE);
	uint subtile_pixel = local_index % (SUBTILE_SIZE * SUBTILE_SIZE);
	uvec2 local_position = uvec2(subtile % SUBTILES_PER_SIDE, subtile / SUBTILES_PER_SIDE) * SUBTILE_SIZE + uvec2(subtile_pixel % SUBTILE_SIZE, subtile_pixel / SUBTILE_SIZE);
	ivec2 pixel = ivec2(gl_WorkGroupID.xy * TILE_SIZE + local_position);
	vec2 position = vec2(pixel) + 0.5;
	vec2 tile_center = (vec2(gl_WorkGroupID.xy) + 0.5) * float(TILE_SIZE);

	uvec2 bin_position = gl_WorkGroupID.xy * TILE_SIZE / params.bin_size;
	uint bin = bin_position.y * params.bin_grid.x + bin_position.x;
	uint chunk_count = state.data.chunk_count;
	uint first = min(offsets.data[bin * chunk_count], params.entry_capacity);
	uint last = min(offsets.data[(bin + 1) * chunk_count], params.entry_capacity);

	uvec2 tile_in_bin = gl_WorkGroupID.xy * TILE_SIZE - bin_position * params.bin_size;
	uvec2 first_part = tile_in_bin * 4 / params.bin_size;
	uvec2 last_part = (tile_in_bin + TILE_SIZE - 1) * 4 / params.bin_size;

	bool on_screen = all(lessThan(pixel, params.screen_size));
	bool finished = !on_screen;
	float scene_distance = 1e30;
	if (on_screen) {
		float depth = texelFetch(scene_depth, pixel, 0).r;
		// Depth is reversed, so zero is the far plane.
		if (depth > 0.0) {
			vec4 view_position = view.data.inv_projection * vec4(position / view.data.half_size - 1.0, depth, 1.0);
			scene_distance = get_view_distance(view_position.xyz / view_position.w, view.data.projection);
		}
	}
	vec3 color = vec3(0.0);
	float transmittance = 1.0;
#ifdef USE_LIGHTING
	// In perspective, the inverse of the distance is what changes linearly over a flat surface.
	bool orthogonal = view.data.projection[2][3] == 0.0;
	float distance_sum = 0.0;
	float weight_sum = 0.0;
	uint lighting_index = 0;
#endif
#ifdef USE_BAKED_NORMALS
	vec3 normal_sum = vec3(0.0);
#endif
#ifdef USE_PAINT
	vec3 original_color = vec3(0.0);
#endif

	uint window_first = first;
	while (window_first < last) {
		for (uint i = local_index; i < SUBTILE_COUNT * MASK_WORDS; i += INVOCATION_COUNT) {
			batch_masks[i] = 0;
		}
		if (local_index < WINDOW_WORDS) {
			window_masks[local_index] = 0;
		}
		if (local_index == 0) {
			unfinished = 0;
		}
		memoryBarrierShared();
		barrier();

		uint window_entries[ENTRIES_PER_INVOCATION];
		for (uint i = 0; i < ENTRIES_PER_INVOCATION; i++) {
			uint index = i * INVOCATION_COUNT + local_index;
			if (window_first + index < last) {
				window_entries[i] = entries.data[window_first + index];
				if (entry_overlaps_tile(window_entries[i], first_part, last_part)) {
					atomicOr(window_masks[index / 32], 1u << (index % 32));
				}
			}
		}
		memoryBarrierShared();
		barrier();

		// Take as many entries as fit in the batch, and the others next time.
		uint word_starts[WINDOW_WORDS];
		uint window_words = 0;
		uint batch_count = 0;
		while (window_words < WINDOW_WORDS) {
			uint count = bitCount(window_masks[window_words]);
			if (batch_count + count > BATCH_SIZE) {
				break;
			}
			word_starts[window_words++] = batch_count;
			batch_count += count;
		}
		window_first += window_words * 32;

		for (uint entry = 0; entry < ENTRIES_PER_INVOCATION; entry++) {
			uint window_index = entry * INVOCATION_COUNT + local_index;
			uint word = window_index / 32;
			uint bit = 1u << (window_index % 32);
			if (word >= window_words || (window_masks[word] & bit) == 0) {
				continue;
			}
			uint batch_index = word_starts[word] + bitCount(window_masks[word] & (bit - 1));
			uint splat_index = window_entries[entry] & ((1u << ENTRY_INDEX_BITS) - 1);
			ProjectedSplat splat = projected_splats.data[splat_index];
			SplatShape shape = get_splat_shape(splat, unpackHalf2x16(splat.color_ba).y);
			if (splat_overlaps_square(shape, tile_center - splat.center, float(TILE_SIZE) * 0.5)) {
				batch[batch_index] = splat;
#ifdef USE_LIGHTING
				SplatSurface splat_surface = splat_surfaces.data[splat_index];
				vec2 slope = unpackHalf2x16(splat_surface.slope) / SLOPE_SCALE;
				batch_surfaces[batch_index] = orthogonal ? vec3(1.0, slope) * splat.distance : vec3(1.0, -slope) / splat.distance;
#endif
#ifdef USE_BAKED_NORMALS
				batch_normals[batch_index] = splat_surface.normal != 0 ? unpack_normal(splat_surface.normal) : vec3(0.0);
#endif
#ifdef USE_PAINT
				batch_original_colors[batch_index] = vec3(unpackHalf2x16(splat_surface.original_color_rg), unpackHalf2x16(splat_surface.original_color_b).x);
#endif
				for (uint i = 0; i < SUBTILE_COUNT; i++) {
					vec2 subtile_center = (vec2(gl_WorkGroupID.xy * SUBTILES_PER_SIDE + uvec2(i % SUBTILES_PER_SIDE, i / SUBTILES_PER_SIDE)) + 0.5) * float(SUBTILE_SIZE);
					if (splat_overlaps_square(shape, subtile_center - splat.center, float(SUBTILE_SIZE) * 0.5)) {
						atomicOr(batch_masks[i * MASK_WORDS + batch_index / 32], 1u << (batch_index % 32));
					}
				}
			}
		}
		memoryBarrierShared();
		barrier();

		for (uint i = 0; i < MASK_WORDS && !finished; i++) {
			uint mask = batch_masks[subtile * MASK_WORDS + i];
			while (mask != 0) {
				uint index = i * 32 + findLSB(mask);
				mask &= mask - 1;

				// All of the following splats are behind the scene too.
				if (batch[index].distance > scene_distance) {
					finished = true;
					break;
				}

				vec2 offset = position - batch[index].center;
				vec2 major_axis = batch[index].major_axis;
				vec2 deviation = vec2(dot(offset, major_axis), dot(offset, vec2(-major_axis.y, major_axis.x)) * batch[index].axis_ratio);
				float distance_squared = dot(deviation, deviation);
				if (distance_squared > MAX_EXTENT * MAX_EXTENT) {
					continue;
				}

				vec2 color_ba = unpackHalf2x16(batch[index].color_ba);
				float alpha = color_ba.y * exp(-0.5 * distance_squared);
				if (alpha < MIN_ALPHA) {
					continue;
				}

#ifdef USE_LIGHTING
				float weight = alpha * transmittance;
				vec3 surface = batch_surfaces[index];
				// Limited because splats can extend past the horizon of the surface.
				float surface_depth = max(surface.x + dot(offset, surface.yz), surface.x * 0.1);
				// Averaging the inverse would give too much weight to faint splats near the camera.
				distance_sum += (orthogonal ? surface_depth : 1.0 / surface_depth) * weight;
				weight_sum += weight;
#ifdef USE_BAKED_NORMALS
				normal_sum += batch_normals[index] * weight;
#endif
				// The splat that makes the pixel mostly opaque decides, as settings can't be blended.
				if (transmittance > 0.5) {
					lighting_index = floatBitsToUint(batch[index].distance) & LIGHTING_INDEX_MASK;
				}
#endif

				// Blended in the sRGB-encoded space splats are trained in.
				color += vec3(unpackHalf2x16(batch[index].color_rg), color_ba.x) * (alpha * transmittance);
#ifdef USE_PAINT
				original_color += batch_original_colors[index] * (alpha * transmittance);
#endif
				transmittance *= 1.0 - alpha;
				if (transmittance < MAX_TRANSMITTANCE) {
					// Fill in for the splats that are skipped, assuming that they have the same color.
					color /= 1.0 - transmittance;
#ifdef USE_PAINT
					original_color /= 1.0 - transmittance;
#endif
					transmittance = 0.0;
					finished = true;
					break;
				}
			}
		}

		if (!finished) {
			atomicOr(unfinished, 1);
		}
		memoryBarrierShared();
		barrier();

		bool stop = unfinished == 0;
		// Everyone has to read this before it's reset.
		barrier();
		if (stop) {
			break;
		}
	}

	if (on_screen) {
		imageStore(dest_color, pixel, vec4(color, 1.0 - transmittance));
#ifdef USE_LIGHTING
		float surface_distance = distance_sum / max(weight_sum, 1e-6);
		imageStore(dest_surface, pixel, uvec4(floatBitsToUint(pack_lighting_index(surface_distance, lighting_index))));
#endif
#ifdef USE_BAKED_NORMALS
		uint packed_normal = 0;
		float normal_length = length(normal_sum);
		if (normal_length > 0.0) {
			uvec2 octahedron = uvec2(round((normal_to_octahedron(normal_sum / normal_length) * 0.5 + 0.5) * 4095.0));
			uint average_length = uint(round(min(normal_length / weight_sum, 1.0) * 255.0));
			packed_normal = octahedron.x | (octahedron.y << 12) | (average_length << 24);
		}
		imageStore(dest_normal, pixel, uvec4(packed_normal));
#endif
#ifdef USE_PAINT
		imageStore(dest_original_color, pixel, vec4(original_color, 1.0 - transmittance));
#endif
	}
}
