/**************************************************************************/
/*  gaussian_splat_storage.h                                              */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "core/object/worker_thread_pool.h"
#include "core/templates/local_vector.h"
#include "core/templates/rid_owner.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"
#include "servers/rendering/storage/gaussian_splat_streaming.h"
#include "servers/rendering/storage/utilities.h"

namespace RendererRD {

// Splats that come from a file share a pool of video memory, which only has the chunks that are needed at the moment.
// Others have their own buffers, with everything in them.
class GaussianSplatStorage : public RendererGaussianSplatStorage {
public:
	struct GaussianSplat {
		uint32_t count = 0;
		int sh_degree = 0;
		AABB aabb;
		Dependency dependency;
		Ref<GaussianSplatStream> stream;
		// Not used for streams.
		RID splat_buffer;
		RID sh_buffer;
		LocalVector<Chunk> chunks;
	};

	// A grid of `LightProbe`.
	struct BakedProbes {
		AABB bounds; // From the first to the last one, in the space of the splats.
		Vector3i size;
		// With one layer after the other along the last axis, which have 4 of the values of all probes.
		RID captured_texture; // Light of the original colors. Null if there are no probes.
		RID lit_texture; // Light of the splats with their baked light. Null if there is none.
	};

	// The light that an instance shines on models. While blending two baked lights, there is one for each of them.
	struct ProbeVolume {
		const BakedProbes *probes = nullptr;
		RID texture;
		Color light; // Multiplies it.
		float weight = 0.0f;
	};

	struct BakedLight {
		uint32_t splat_count = 0; // Of the cloud that it was made for.
		int sh_degree = 0;
		bool has_normals = false;
		RID paint_buffer;
		RID highlight_buffer; // Null if there are none.
		uint32_t highlight_light_count = 0;
		BakedProbes probes; // Doesn't need the rest.
		// Of the pieces.
		RID splat_buffer;
		RID sh_buffer;
		LocalVector<BakedLightChunk> chunks;
		LocalVector<uint8_t> tint_levels; // Of the cloud's splats, until the light is used.
		LocalVector<float> chunk_brightness; // Of the cloud's chunks, once the light is used. See get_chunk_brightness().
	};

	struct Instance {
		RID gaussian_splat;
		RID baked_lights[2];
		float baked_light_blend = 0.0f; // How much of the second one there is.
		float highlight_energy = 1.0f;
		float highlight_roughness = 0.3f;
		float highlight_min_gloss = 0.2f;
		Transform3D transform;
		Transform3D previous_transform; // Before the frame in which it changed.
		uint64_t transform_frame = UINT64_MAX;
		uint32_t layer_mask = 1;
		Color captured_light = Color(1, 1, 1); // Linear.
		float scene_light_energy = 1.0f;
		float surface_shading = 0.0f;
		float captured_reflections = 1.0f; // How much there is of the colors that depend on the view.
		float lod_bias = 1.0f;
		// Moves and paints the splats in an area. Without a buffer, there is none.
		RID relief_buffer; // ReliefUBO.
		RID relief_heights;
		RID relief_paint;
		float relief_depth = 0.0f; // How far splats can move.
	};

	// Must match gaussian_splat_project.glsl.
	struct ReliefUBO {
		float to_area[12];
		float offset[3];
		float pad;
	};

private:
	static inline GaussianSplatStorage *singleton = nullptr;

	mutable RID_Owner<GaussianSplat, true> gaussian_splat_owner;
	mutable RID_Owner<BakedLight, true> baked_light_owner;
	mutable RID_Owner<Instance> instance_owner;

	const PagedArray<RID> *visible_instances = nullptr;

	void _clear_data(GaussianSplat *p_gaussian_splat);
	void _clear_baked_light(BakedLight *p_baked_light); // Except for the probes.
	static void _clear_probes(BakedProbes &p_probes);
	static RID _create_probe_texture(const Vector<uint8_t> &p_probes, const Vector3i &p_size);

	// How long it takes for chunks to appear once they are loaded, in seconds.
	static constexpr float STREAM_FADE_TIME = 0.25f;
	static constexpr uint32_t MAX_STREAMED_CHUNKS = 256; // Per frame. This limits the time it takes to upload them.

	// Has a slot of the same size for each chunk.
	struct StreamPool {
		uint32_t capacity = 0;
		uint32_t sh_stride = 0; // The largest one.
		RID splat_buffer;
		RID sh_buffer;
		LocalVector<uint32_t> free_slots;
	} stream_pool;

	struct StreamGroup {
		Ref<GaussianSplatStream> stream;
		uint32_t parent = 0;
	};

	struct StreamUpload {
		uint32_t slot = 0;
		uint32_t splat_count = 0;
		const uint8_t *data = nullptr; // As in the file.
		bool operator<(const StreamUpload &p_other) const { return slot < p_other.slot; }
	};

	LocalVector<Ref<GaussianSplatStream>> streams;
	LocalVector<Ref<GaussianSplatStream>> new_streams; // Nothing of them is loaded yet.
	LocalVector<StreamGroup> fading_groups;
	LocalVector<GaussianSplatStreamingJob::View> stream_views; // Of the current frame.
	LocalVector<GaussianSplatStreamingJob::View> last_stream_views; // That nothing else has to be loaded for.
	GaussianSplatStreamingJob stream_job;
	WorkerThreadPool::TaskID stream_task = WorkerThreadPool::INVALID_TASK_ID;
	uint64_t last_stream_frame = UINT64_MAX;
	uint64_t last_stream_ticks = 0;
	uint32_t max_stream_capacity = UINT32_MAX; // Lower once there is no memory for more.

	static void _run_stream_job(void *p_job);
	void _finish_stream_job();
	void _start_stream_job();
	void _remove_stream(const Ref<GaussianSplatStream> &p_stream);
	void _load_new_streams();
	void _load_stream_chunk(const Ref<GaussianSplatStream> &p_stream, uint32_t p_chunk, const uint8_t *p_data, LocalVector<StreamUpload> &r_uploads);
	void _unload_stream_group(const Ref<GaussianSplatStream> &p_stream, uint32_t p_parent);
	void _unload_stream_groups(uint32_t p_chunk_count);
	void _upload_stream_chunks(LocalVector<StreamUpload> &p_uploads, uint32_t p_sh_stride);
	void _update_stream_pool();
	bool _resize_stream_pool(uint32_t p_capacity, uint32_t p_sh_stride);
	void _free_stream_pool();

public:
	static GaussianSplatStorage *get_singleton() { return singleton; }

	virtual RID gaussian_splat_allocate() override;
	virtual void gaussian_splat_initialize(RID p_rid) override;
	virtual void gaussian_splat_free(RID p_rid) override;

	virtual void gaussian_splat_set_data(RID p_gaussian_splat, int p_count, int p_sh_degree, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const AABB &p_aabb, const Vector<uint8_t> &p_chunks) override;
	virtual void gaussian_splat_set_file(RID p_gaussian_splat, const Ref<GaussianSplatFile> &p_file) override;
	virtual AABB gaussian_splat_get_aabb(RID p_gaussian_splat) const override;

	RID gaussian_splat_get_splat_buffer(const GaussianSplat *p_gaussian_splat) const { return p_gaussian_splat->stream.is_valid() ? stream_pool.splat_buffer : p_gaussian_splat->splat_buffer; }
	RID gaussian_splat_get_sh_buffer(const GaussianSplat *p_gaussian_splat) const { return p_gaussian_splat->stream.is_valid() ? stream_pool.sh_buffer : p_gaussian_splat->sh_buffer; }
	const LocalVector<Chunk> &gaussian_splat_get_chunks(const GaussianSplat *p_gaussian_splat) const { return p_gaussian_splat->stream.is_valid() ? p_gaussian_splat->stream->get_chunks() : p_gaussian_splat->chunks; }
	// The first splat of a loaded chunk in the buffer, and its first word in the one with the spherical harmonics.
	uint32_t gaussian_splat_get_first_splat(const GaussianSplat *p_gaussian_splat, uint32_t p_chunk) const { return p_gaussian_splat->stream.is_valid() ? p_gaussian_splat->stream->slots[p_chunk] * CHUNK_SPLATS : p_gaussian_splat->chunks[p_chunk].first_splat; }
	uint32_t gaussian_splat_get_first_sh(const GaussianSplat *p_gaussian_splat, uint32_t p_chunk) const { return gaussian_splat_get_first_splat(p_gaussian_splat, p_chunk) * ((p_gaussian_splat->stream.is_valid() ? stream_pool.sh_stride : get_sh_stride(p_gaussian_splat->sh_degree)) / sizeof(uint32_t)); }

	// Has to be called for each view that is rendered, so that what it needs is loaded in the next frames.
	void add_stream_view(const GaussianSplat *p_gaussian_splat, const GaussianSplatView &p_view, float p_max_error);
	void update_streams();

	virtual RID gaussian_splat_baked_light_allocate() override;
	virtual void gaussian_splat_baked_light_initialize(RID p_rid) override;
	virtual void gaussian_splat_baked_light_free(RID p_rid) override;
	virtual void gaussian_splat_baked_light_set_data(RID p_baked_light, int p_count, int p_sh_degree, const Vector<uint8_t> &p_paint, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_chunks, const Vector<uint8_t> &p_highlights) override;
	virtual void gaussian_splat_baked_light_set_probes(RID p_baked_light, const AABB &p_bounds, const Vector3i &p_size, const Vector<uint8_t> &p_captured, const Vector<uint8_t> &p_lit) override;

	bool owns_baked_light(RID p_rid) const { return baked_light_owner.owns(p_rid); }
	// Null if it can't be used for these splats.
	const BakedLight *get_baked_light(RID p_rid, const GaussianSplat *p_gaussian_splat);

	virtual RID gaussian_splat_instance_create(RID p_gaussian_splat) override;
	virtual void gaussian_splat_instance_free(RID p_instance) override;
	virtual void gaussian_splat_instance_set_transform(RID p_instance, const Transform3D &p_transform, bool p_teleported) override;
	virtual void gaussian_splat_instance_set_layer_mask(RID p_instance, uint32_t p_mask) override;
	virtual void gaussian_splat_instance_set_lighting(RID p_instance, const Color &p_captured_light, float p_scene_light_energy, float p_surface_shading, float p_captured_reflections) override;
	virtual void gaussian_splat_instance_set_lod_bias(RID p_instance, float p_lod_bias) override;
	virtual void gaussian_splat_instance_set_baked_light(RID p_instance, RID p_baked_light, RID p_second_baked_light, float p_blend, float p_highlight_energy, float p_highlight_roughness, float p_highlight_min_gloss) override;
	virtual void gaussian_splat_instance_set_relief(RID p_instance, RID p_height_texture, RID p_paint_texture, const Transform3D &p_area, float p_depth) override;

	virtual void set_visible_instances(const PagedArray<RID> *p_instances) override { visible_instances = p_instances; }
	const PagedArray<RID> *get_visible_instances() const { return visible_instances; }

	bool owns_gaussian_splat(RID p_rid) const { return gaussian_splat_owner.owns(p_rid); }
	const GaussianSplat *get_gaussian_splat(RID p_rid) const { return gaussian_splat_owner.get_or_null(p_rid); }
	const Instance *get_instance(RID p_rid) const { return instance_owner.get_or_null(p_rid); }
	// Of the last frame.
	const Transform3D &gaussian_splat_instance_get_previous_transform(const Instance *p_instance) const;
	// Returns how many there are.
	int gaussian_splat_instance_get_probe_volumes(const Instance *p_instance, ProbeVolume (&r_volumes)[2]);
	Dependency *gaussian_splat_get_dependency(RID p_gaussian_splat) const;

	GaussianSplatStorage();
	virtual ~GaussianSplatStorage();
};

} // namespace RendererRD
