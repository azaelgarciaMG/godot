#[compute]

#version 450

#VERSION_DEFINES

// Bitonic sort of the visible splats, from nearest to farthest. The number of splats is only known by
// the GPU, so this is dispatched indirectly with arguments from gaussian_splat_bin.glsl.
//
// MODE_BLOCK: Fully sorts blocks of BLOCK_SIZE.
// MODE_STEP: Does one step of merging sequences that are too large for a block.
// MODE_MERGE: Does all remaining steps, once they fit in a block.

#include "gaussian_splat_inc.glsl"

#define BLOCK_SIZE 1024
#define PAIRS_PER_INVOCATION 2

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) restrict readonly buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 1, std430) restrict buffer SortBuffer {
	uvec2 data[];
}
sort_buffer;

layout(push_constant, std430) uniform Params {
	uint stride; // Between compared elements.
	bool mirror; // Set in the first step of a merge, which compares with the second sequence reversed.
	uint pad[2];
}
params;

// Returns the two elements compared by a pair, for sequences of twice the stride.
uvec2 get_pair(uint p_pair, uint p_stride, bool p_mirror) {
	uint low = p_pair & (p_stride - 1);
	uint base = (p_pair - low) * 2;
	return uvec2(base + low, p_mirror ? base + p_stride * 2 - 1 - low : base + low + p_stride);
}

#ifdef MODE_STEP

void main() {
	uint count = state.data.visible_count;
	for (uint i = 0; i < PAIRS_PER_INVOCATION; i++) {
		uvec2 pair = get_pair(gl_GlobalInvocationID.x * PAIRS_PER_INVOCATION + i, params.stride, params.mirror);
		// Missing elements count as the largest ones, so they are always in place already.
		if (pair.y < count) {
			uvec2 a = sort_buffer.data[pair.x];
			uvec2 b = sort_buffer.data[pair.y];
			if (a.x > b.x) {
				sort_buffer.data[pair.x] = b;
				sort_buffer.data[pair.y] = a;
			}
		}
	}
}

#else

shared uvec2 block[BLOCK_SIZE];

void run_step(uint p_stride, bool p_mirror, uint p_count) {
	for (uint i = 0; i < PAIRS_PER_INVOCATION; i++) {
		uvec2 pair = get_pair(gl_LocalInvocationIndex * PAIRS_PER_INVOCATION + i, p_stride, p_mirror);
		if (pair.y < p_count) {
			uvec2 a = block[pair.x];
			uvec2 b = block[pair.y];
			if (a.x > b.x) {
				block[pair.x] = b;
				block[pair.y] = a;
			}
		}
	}
	memoryBarrierShared();
	barrier();
}

void main() {
	uint first = gl_WorkGroupID.x * BLOCK_SIZE;
	uint total = state.data.visible_count;
	uint count = total > first ? min(total - first, BLOCK_SIZE) : 0;

	for (uint i = gl_LocalInvocationIndex; i < count; i += gl_WorkGroupSize.x) {
		block[i] = sort_buffer.data[first + i];
	}
	memoryBarrierShared();
	barrier();

#ifdef MODE_BLOCK
	for (uint size = 1; size < BLOCK_SIZE; size *= 2) {
		run_step(size, true, count);
		for (uint stride = size / 2; stride > 0; stride /= 2) {
			run_step(stride, false, count);
		}
	}
#else
	for (uint stride = BLOCK_SIZE / 2; stride > 0; stride /= 2) {
		run_step(stride, false, count);
	}
#endif

	for (uint i = gl_LocalInvocationIndex; i < count; i += gl_WorkGroupSize.x) {
		sort_buffer.data[first + i] = block[i];
	}
}

#endif
