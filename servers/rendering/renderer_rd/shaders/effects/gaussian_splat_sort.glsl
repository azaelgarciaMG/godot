#[compute]

#version 450

#VERSION_DEFINES

// Radix sort of the visible splats, from nearest to farthest. The number of splats is only known by the GPU, so
// this is dispatched indirectly with arguments from gaussian_splat_bin.glsl. Each pass sorts by the next digit of
// the key, and keeps the order of splats with the same one.
//
// MODE_COUNT: Counts how often each digit appears in each block of splats.
// MODE_SCATTER: Moves splats to their new place, after gaussian_splat_scan.glsl turned the counts into offsets.

#include "gaussian_splat_inc.glsl"

#define BLOCK_SIZE 512
#define DIGITS 256
#define INVOCATIONS 256
#define SPLATS_PER_INVOCATION (BLOCK_SIZE / INVOCATIONS)

layout(local_size_x = INVOCATIONS, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) restrict readonly buffer State {
	SplatState data;
}
state;

layout(set = 0, binding = 1, std430) restrict readonly buffer Source {
	uvec2 data[]; // Key and projected splat index.
}
source;

// Ordered by digit first and block second.
layout(set = 0, binding = 2, std430) restrict buffer Offsets {
	uint data[];
}
offsets;

#ifdef MODE_SCATTER
layout(set = 0, binding = 3, std430) restrict writeonly buffer Destination {
	uvec2 data[];
}
destination;
#endif

layout(push_constant, std430) uniform Params {
	uint shift; // Of the lowest bit of the digit.
	uint pad[3];
}
params;

#ifdef MODE_COUNT

shared uint counts[DIGITS];

void main() {
	uint local_index = gl_LocalInvocationIndex;
	counts[local_index] = 0;
	memoryBarrierShared();
	barrier();

	for (uint i = local_index; i < BLOCK_SIZE; i += INVOCATIONS) {
		uint index = gl_WorkGroupID.x * BLOCK_SIZE + i;
		if (index < state.data.visible_count) {
			atomicAdd(counts[(source.data[index].x >> params.shift) & (DIGITS - 1)], 1);
		}
	}
	memoryBarrierShared();
	barrier();

	uint block_count = state.data.sort_offset_count / DIGITS;
	offsets.data[local_index * block_count + gl_WorkGroupID.x] = counts[local_index];
}

#endif

#ifdef MODE_SCATTER

#define MASK_WORDS (BLOCK_SIZE / 32)

// One bit per splat of the block, for each digit. Tells how many splats with the same digit come before.
shared uint masks[DIGITS * MASK_WORDS];

void main() {
	uint local_index = gl_LocalInvocationIndex;
	for (uint i = local_index; i < DIGITS * MASK_WORDS; i += INVOCATIONS) {
		masks[i] = 0;
	}
	memoryBarrierShared();
	barrier();

	uvec2 splats[SPLATS_PER_INVOCATION];
	for (uint i = 0; i < SPLATS_PER_INVOCATION; i++) {
		uint block_index = i * INVOCATIONS + local_index;
		uint index = gl_WorkGroupID.x * BLOCK_SIZE + block_index;
		if (index < state.data.visible_count) {
			splats[i] = source.data[index];
			uint digit = (splats[i].x >> params.shift) & (DIGITS - 1);
			atomicOr(masks[digit * MASK_WORDS + block_index / 32], 1u << (block_index % 32));
		}
	}
	memoryBarrierShared();
	barrier();

	uint block_count = state.data.sort_offset_count / DIGITS;
	for (uint i = 0; i < SPLATS_PER_INVOCATION; i++) {
		uint block_index = i * INVOCATIONS + local_index;
		if (gl_WorkGroupID.x * BLOCK_SIZE + block_index < state.data.visible_count) {
			uint digit = (splats[i].x >> params.shift) & (DIGITS - 1);
			uint word = block_index / 32;
			uint rank = bitCount(masks[digit * MASK_WORDS + word] & ((1u << (block_index % 32)) - 1));
			for (uint j = 0; j < word; j++) {
				rank += bitCount(masks[digit * MASK_WORDS + j]);
			}
			destination.data[offsets.data[digit * block_count + gl_WorkGroupID.x] + rank] = splats[i];
		}
	}
}

#endif
