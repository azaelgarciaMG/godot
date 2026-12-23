#[compute]

#version 450

#VERSION_DEFINES

// Lists the splats overlapping each screen bin, keeping them sorted by depth.
//
// MODE_SETUP: Writes the indirect dispatch arguments, once the number of visible splats is known.
// MODE_COUNT: Counts the splats of each chunk that overlap each bin.
// MODE_REDUCE and MODE_SCAN: Turn the counts into offsets with a prefix sum. As counts are ordered by
// bin first and chunk second, each bin ends up with a contiguous list in the order of the chunks.
// MODE_SCATTER: Writes the lists.

#include "gaussian_splat_inc.glsl"

#define SCAN_BLOCK_SIZE 1024
#define SCAN_LEVELS 3

#define SORT_BLOCK_SIZE 1024

layout(push_constant, std430) uniform Params {
	uvec2 bin_grid;
	uint bin_size; // In pixels.
	uint entry_capacity;
	uvec3 level_offsets; // Where each level of the prefix sum starts.
	uint level;
}
params;

#ifdef MODE_SETUP

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) restrict buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 1, std430) restrict writeonly buffer Offsets {
	uint data[];
}
offsets;

// Must match the order in GaussianSplats::IndirectDispatch.
layout(set = 0, binding = 2, std430) restrict writeonly buffer DispatchArguments {
	uint data[];
}
dispatch_arguments;

void set_dispatch(uint p_index, uint p_groups) {
	dispatch_arguments.data[p_index * 3 + 0] = p_groups;
	dispatch_arguments.data[p_index * 3 + 1] = 1;
	dispatch_arguments.data[p_index * 3 + 2] = 1;
}

void main() {
	uint count = state.data.visible_count;
	// This drops the farthest splats if there are too many.
	uint chunk_count = min((count + CHUNK_SIZE - 1) / CHUNK_SIZE, MAX_CHUNKS);
	uint bin_count = params.bin_grid.x * params.bin_grid.y;
	uint offset_count = chunk_count * bin_count + 1;

	state.data.chunk_count = chunk_count;
	state.data.offset_count = offset_count;
	// The prefix sum leaves the total here.
	offsets.data[offset_count - 1] = 0;

	uint index = 0;
	set_dispatch(index++, chunk_count);

	uint level_size = offset_count;
	for (uint i = 0; i < SCAN_LEVELS; i++) {
		level_size = (level_size + SCAN_BLOCK_SIZE - 1) / SCAN_BLOCK_SIZE;
		set_dispatch(index++, level_size);
	}

	set_dispatch(index++, (count + SORT_BLOCK_SIZE - 1) / SORT_BLOCK_SIZE);
	// Each of the following merges sorted sequences, if there is more than one.
	uint padded_blocks = count > SORT_BLOCK_SIZE ? 2u << findMSB((count - 1) / SORT_BLOCK_SIZE) : 0;
	for (uint size = 1; size < 65536; size *= 2) {
		set_dispatch(index++, size < padded_blocks ? padded_blocks : 0);
	}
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
				entries.data[entry] = splat_index;
			}
		}
	}
#endif
}

#endif

#if defined(MODE_REDUCE) || defined(MODE_SCAN)

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

#define VALUES_PER_INVOCATION (SCAN_BLOCK_SIZE / 256)

layout(set = 0, binding = 0, std430) restrict buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 1, std430) restrict buffer Offsets {
	uint data[];
}
offsets;

shared uint sums[256];

void main() {
	uint local_index = gl_LocalInvocationIndex;

	uint level_size = state.data.offset_count;
	for (uint i = 0; i < params.level; i++) {
		level_size = (level_size + SCAN_BLOCK_SIZE - 1) / SCAN_BLOCK_SIZE;
	}

	uint first = gl_WorkGroupID.x * SCAN_BLOCK_SIZE + local_index * VALUES_PER_INVOCATION;
	uint values[VALUES_PER_INVOCATION];
	uint sum = 0;
	for (uint i = 0; i < VALUES_PER_INVOCATION; i++) {
		values[i] = first + i < level_size ? offsets.data[params.level_offsets[params.level] + first + i] : 0;
		sum += values[i];
	}

	sums[local_index] = sum;
	memoryBarrierShared();
	barrier();

	for (uint size = 1; size < 256; size *= 2) {
		if ((local_index & size) != 0) {
			sums[local_index] += sums[(local_index & ~(size - 1)) - 1];
		}
		memoryBarrierShared();
		barrier();
	}

#ifdef MODE_REDUCE
	if (local_index == 0) {
		offsets.data[params.level_offsets[params.level + 1] + gl_WorkGroupID.x] = sums[255];
	}
#else
	uint value = local_index > 0 ? sums[local_index - 1] : 0;
	if (params.level + 1 < SCAN_LEVELS) {
		value += offsets.data[params.level_offsets[params.level + 1] + gl_WorkGroupID.x];
	}
	for (uint i = 0; i < VALUES_PER_INVOCATION; i++) {
		if (first + i < level_size) {
			offsets.data[params.level_offsets[params.level] + first + i] = value;
			if (params.level == 0 && first + i == level_size - 1) {
				state.data.entry_count = value;
			}
		}
		value += values[i];
	}
#endif
}

#endif
