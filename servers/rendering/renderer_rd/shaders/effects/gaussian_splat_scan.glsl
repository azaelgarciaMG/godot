#[compute]

#version 450

#VERSION_DEFINES

// Prefix sum over the counters of gaussian_splat_sort.glsl or gaussian_splat_bin.glsl, which turns them into
// the offset where each of them starts.
//
// MODE_REDUCE: Adds up blocks of counters, which are the counters of the next level.
// MODE_SCAN: Turns the counters of a level into offsets, starting at those of the next level.

#include "gaussian_splat_inc.glsl"

#define SCAN_BLOCK_SIZE 1024
#define SCAN_LEVELS 3

layout(push_constant, std430) uniform Params {
	uvec3 level_offsets; // Where each level starts.
	uint level;
	bool sorting; // Whether the counters are those of the sort.
	uint pad[3];
}
params;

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

	uint level_size = params.sorting ? state.data.sort_offset_count : state.data.offset_count;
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
			if (!params.sorting && params.level == 0 && first + i == level_size - 1) {
				state.data.entry_count = value;
			}
		}
		value += values[i];
	}
#endif
}
