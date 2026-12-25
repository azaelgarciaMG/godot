#[compute]

#version 450

#VERSION_DEFINES

// Lists the splats overlapping each screen bin, keeping them sorted by depth.
//
// MODE_SETUP: Writes the indirect dispatch arguments, once the number of visible splats is known.
// MODE_COUNT: Counts the splats of each chunk that overlap each bin.
// MODE_SCATTER: Writes the lists, after gaussian_splat_scan.glsl turned the counts into offsets. As counts are
// ordered by bin first and chunk second, each bin ends up with a contiguous list in the order of the chunks.

#include "gaussian_splat_inc.glsl"

#define SCAN_BLOCK_SIZE 1024
#define SCAN_LEVELS 3
#define SORT_BLOCK_SIZE 512
#define SORT_DIGITS 256

layout(push_constant, std430) uniform Params {
	uvec2 bin_grid;
	uint bin_size; // In pixels.
	uint entry_capacity;
}
params;

#ifdef MODE_SETUP

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) restrict buffer State {
	SplatState data;
}
state;

// Must match the order in GaussianSplats::IndirectDispatch.
layout(set = 0, binding = 1, std430) restrict writeonly buffer DispatchArguments {
	uint data[];
}
dispatch_arguments;

void set_dispatch(uint p_index, uint p_groups) {
	dispatch_arguments.data[p_index * 3 + 0] = p_groups;
	dispatch_arguments.data[p_index * 3 + 1] = 1;
	dispatch_arguments.data[p_index * 3 + 2] = 1;
}

void set_scan_dispatches(uint p_index, uint p_count) {
	for (uint i = 0; i < SCAN_LEVELS; i++) {
		p_count = (p_count + SCAN_BLOCK_SIZE - 1) / SCAN_BLOCK_SIZE;
		set_dispatch(p_index + i, p_count);
	}
}

void main() {
	uint count = state.data.visible_count;
	// This drops the farthest splats if there are too many.
	uint chunk_count = min((count + CHUNK_SIZE - 1) / CHUNK_SIZE, MAX_CHUNKS);
	state.data.chunk_count = chunk_count;
	state.data.offset_count = chunk_count * params.bin_grid.x * params.bin_grid.y + 1;
	set_dispatch(0, chunk_count);
	set_scan_dispatches(1, state.data.offset_count);

	uint sort_blocks = (count + SORT_BLOCK_SIZE - 1) / SORT_BLOCK_SIZE;
	state.data.sort_offset_count = sort_blocks * SORT_DIGITS;
	set_dispatch(1 + SCAN_LEVELS, sort_blocks);
	set_scan_dispatches(2 + SCAN_LEVELS, state.data.sort_offset_count);
}

#endif

#if defined(MODE_COUNT) || defined(MODE_SCATTER)

layout(local_size_x = CHUNK_SIZE, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) restrict readonly buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 1, std430) restrict buffer Offsets {
	uint data[];
}
offsets;

layout(set = 0, binding = 2, std430) restrict readonly buffer ProjectedSplats {
	ProjectedSplat data[];
}
projected_splats;

layout(set = 0, binding = 3, std430) restrict readonly buffer SortBuffer {
	uvec2 data[];
}
sort_buffer;

#ifdef MODE_SCATTER
layout(set = 0, binding = 4, std430) restrict writeonly buffer Entries {
	uint data[];
}
entries;
#endif

#define MASK_WORDS (CHUNK_SIZE / 32)

// One bit per splat of the chunk, for each bin.
shared uint masks[MAX_BINS * MASK_WORDS];

void main() {
	uint local_index = gl_LocalInvocationIndex;
	uint bin_count = params.bin_grid.x * params.bin_grid.y;

	for (uint i = local_index; i < bin_count * MASK_WORDS; i += CHUNK_SIZE) {
		masks[i] = 0;
	}
	memoryBarrierShared();
	barrier();

	uint sorted_index = gl_GlobalInvocationID.x;
	bool valid = sorted_index < state.data.visible_count;

	uint splat_index = 0;
	SplatShape shape;
	vec2 center;
	ivec2 first_bin = ivec2(0);
	ivec2 last_bin = ivec2(-1);
	uint mask_word = local_index / 32;
	uint mask_bit = 1u << (local_index % 32);
	float half_side = float(params.bin_size) * 0.5;

	if (valid) {
		splat_index = sort_buffer.data[sorted_index].y;
		ProjectedSplat splat = projected_splats.data[splat_index];
		shape = get_splat_shape(splat, unpackHalf2x16(splat.color_ba).y);
		center = splat.center;

		// Clamped as floats first, as splats can be much larger than the screen.
		vec2 grid = vec2(params.bin_grid);
		first_bin = ivec2(clamp(floor((center - shape.bounds) / float(params.bin_size)), vec2(0.0), grid));
		last_bin = ivec2(clamp(floor((center + shape.bounds) / float(params.bin_size)), vec2(-1.0), grid - 1.0));

		for (int y = first_bin.y; y <= last_bin.y; y++) {
			for (int x = first_bin.x; x <= last_bin.x; x++) {
				if (splat_overlaps_square(shape, (vec2(x, y) + 0.5) * float(params.bin_size) - center, half_side)) {
					atomicOr(masks[(uint(y) * params.bin_grid.x + uint(x)) * MASK_WORDS + mask_word], mask_bit);
				}
			}
		}
	}
	memoryBarrierShared();
	barrier();

	uint chunk_count = state.data.chunk_count;

#ifdef MODE_COUNT
	if (sorted_index == 0) {
		// The prefix sum leaves the total here.
		offsets.data[state.data.offset_count - 1] = 0;
	}
	for (uint bin = local_index; bin < bin_count; bin += CHUNK_SIZE) {
		uint count = 0;
		for (uint i = 0; i < MASK_WORDS; i++) {
			count += bitCount(masks[bin * MASK_WORDS + i]);
		}
		offsets.data[bin * chunk_count + gl_WorkGroupID.x] = count;
	}
#else
	for (int y = first_bin.y; y <= last_bin.y; y++) {
		for (int x = first_bin.x; x <= last_bin.x; x++) {
			uint bin = uint(y) * params.bin_grid.x + uint(x);
			uint word = masks[bin * MASK_WORDS + mask_word];
			if ((word & mask_bit) == 0) {
				continue;
			}

			uint entry = offsets.data[bin * chunk_count + gl_WorkGroupID.x] + bitCount(word & (mask_bit - 1));
			for (uint i = 0; i < mask_word; i++) {
				entry += bitCount(masks[bin * MASK_WORDS + i]);
			}
			if (entry < params.entry_capacity) {
				vec2 bin_position = center / float(params.bin_size) - vec2(x, y);
				vec2 bin_bounds = shape.bounds / float(params.bin_size);
				uvec2 first_part = uvec2(clamp(floor((bin_position - bin_bounds) * 4.0), 0.0, 3.0));
				uvec2 last_part = uvec2(clamp(floor((bin_position + bin_bounds) * 4.0), 0.0, 3.0));
				uint parts = first_part.x | (first_part.y << 2) | (last_part.x << 4) | (last_part.y << 6);
				entries.data[entry] = splat_index | (parts << ENTRY_INDEX_BITS);
			}
		}
	}
#endif
}

#endif
