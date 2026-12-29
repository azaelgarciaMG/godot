/**************************************************************************/
/*  gaussian_splat_light_baker.h                                          */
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

#include "gaussian_splat_surfaces.h"
#include "gaussian_splat_tracer.h"

#include "core/math/color.h"
#include "core/math/vector3i.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "scene/3d/gaussian_splat_3d.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

class Image;
class Light3D;
class Node;
class StaticRaycaster;

// Calculates the light that static lights add to the splats, including the shadows of static geometry
// and optionally of the splats themselves, and light reflected by them.
//
// Lights work like in gaussian_splat_composite.glsl, so splats look the same after baking. The difference is
// that shadows are traced, which makes them as soft as the size of the light says.
//
// Reflected light changes slowly, so it's calculated in a grid around the splats:
// - Splats are turned into a grid with their density, and another one with their color.
// - Light that comes straight from lights is calculated for each cell close to splats, together with its direction.
// - Rays in all directions look for the surfaces that each cell sees. They reflect the light of the cell in
//   front of them, with the color of the splats. This repeats for each bounce.
//
// Then each splat gets light:
// - If there is a mesh of the capture, it says which direction the surface of the splat is facing.
// - Light that comes straight from lights is calculated for the splat itself, and reflected light is taken from the grid.
// - Large splats are split where the light changes, and the new ones get their own light. The splats themselves don't
//   change, as other lights can use them too. Instead, the result includes the new ones and which others they replace.
// - For highlights, which depend on the view, it remembers the lights that reach each splat instead of the result.
//
// Models get light from probes, in a grid around the splats. Rays in all directions look for the splats that each probe sees,
// and add up their captured colors, and separately the light that they reflect.
class GaussianSplatLightBaker {
public:
	// Returns whether to cancel.
	typedef bool (*StepFunction)(float p_progress, const String &p_description, void *p_userdata);

private:
	struct Light {
		enum Type {
			TYPE_DIRECTIONAL,
			TYPE_OMNI,
			TYPE_SPOT,
			TYPE_AREA,
		};

		Type type = TYPE_DIRECTIONAL;
		String name;
		Vector3 color; // Linear, multiplied by the energy.
		float indirect_energy = 1.0f; // Multiplies light that is reflected at least once.
		Vector3 position;
		Vector3 direction;
		float size = 0.0f; // Radius, or its tangent for directional lights.
		float range = 0.0f;
		float attenuation = 0.0f;
		float cos_spot_angle = 0.0f;
		float inv_spot_attenuation = 0.0f;
		Vector3 area_width;
		Vector3 area_height;
		Ref<Image> area_image;

		bool shadow = false;
		float shadow_opacity = 0.0f;
		float shadow_bias = 0.0f;
		uint32_t shadow_caster_mask = 0;

		float get_reach() const { return range + (area_width.length() + area_height.length()) * 0.5f; }
	};

	// One way to pick a point of a splat or cell, and a point of a light.
	struct Sample {
		Vector3 deviation; // Follows a normal distribution.
		Vector3 cell; // Between -0.5 and 0.5.
		Vector2 light; // Between 0 and 1.
	};

	static constexpr uint32_t MIN_SAMPLES = 16; // Enough where nothing changes.
	static constexpr uint32_t MAX_SAMPLES = 256;
	static constexpr uint32_t MAX_SAMPLES_HARD = 64; // For lights without a size, which have sharp shadows.
	static constexpr float MAX_ERROR = 0.02f; // Of the visibility of the light, below it there is no need for more samples.
	static constexpr uint32_t SAMPLE_SETS = 16;
	static constexpr uint32_t BLOCK_SIZE = 256; // In cells.
	static constexpr uint32_t BLOCKS_PER_STEP = 256;
	// To look for light that is reflected once. A small lit area can be the only one, so it needs many of them.
	static constexpr uint32_t DIRECTIONS = 512;
	// To look for light that is reflected more often, which is similar everywhere.
	static constexpr uint32_t BOUNCE_DIRECTIONS = 64;
	static constexpr int SMOOTH_PASSES = 3;
	// Cells that are less opaque than this are skipped when looking for surfaces.
	static constexpr float MIN_DENSITY = 0.001f;
	static constexpr uint32_t MAX_CELLS = 1 << 24;
	static constexpr int MAX_AXIS_CELLS = 1024;
	// Surfaces are where the opacity along a cell is higher than this.
	static constexpr float MIN_SURFACE_DENSITY = 0.05f;
	// Cells this far away from surfaces have light, as it's taken from a distance.
	static constexpr int SURFACE_MARGIN = 3;
	// Rays start this many cells away, so that they don't hit the surface that they come from.
	static constexpr float RAY_OFFSET = 1.5f;
	// A mesh that is this close to where splats stop a ray says which direction they are facing.
	static constexpr float MAX_MESH_DISTANCE = 0.1f;
	static constexpr int NORMAL_SMOOTH_PASSES = 3;

	static constexpr uint32_t PROBE_DIRECTIONS = 2048;
	static constexpr uint32_t MAX_PROBES = 1 << 16;
	static constexpr int MAX_AXIS_PROBES = 128;
	// Probes are inside of walls or objects if more than this much of what they see of meshes is the back of them.
	static constexpr float MAX_PROBE_BACKS = 0.25f;
	// If fewer splats have a surface, there is no mesh of the capture, or it's incomplete.
	static constexpr float MIN_SURFACE_COVERAGE = 0.75f;

	// Points of splats are moved this far in front of their surface. It's a bit bumpy, and would shadow itself.
	static constexpr float SURFACE_OFFSET = 0.02f;
	// Reflected light is taken from this many cells in front of the surface.
	static constexpr float REFLECTION_OFFSET = 1.25f;
	// Splats of thin objects can end up on the wrong side, so they follow the others around them.
	static constexpr float VOTE_DISTANCE = 0.05f;
	static constexpr float VOTE_DEVIATION = 0.02f;
	static constexpr int VOTE_ROUNDS = 3;
	// Splats are split if their color would change by more than this along one standard deviation. Shadows of dim lights need it this low.
	static constexpr float MAX_TINT_STEP = 0.02f;
	static constexpr float MIN_SPLIT_DEVIATION = 0.02f; // In meters. Smaller ones already show enough detail.
	static constexpr float MAX_SPLIT_GROWTH = 0.12f; // Of the number of splats. The cost of rendering them grows about as much.
	static constexpr int MAX_SPLIT_PASSES = 8;
	// Splats are most glossy if their captured color changes with the view by this much.
	static constexpr float MAX_GLOSS_VARIATION = 0.125f;
	static constexpr float GLOSS_CELL_SIZE = 0.15f; // It's averaged over about this distance, as it's different for each splat.

	struct DirectCell {
		Vector3 light;
		// For each color channel. These aren't normalized, the length is relative to the weight.
		Vector3 directions[3];
		Vector3 weights;
	};

	struct IndirectCell {
		Vector3 light;
		Vector3 direction;
		float weight = 0.0f;
	};

	// What a ray sees.
	struct RayHit {
		Vector3 color; // Of the splats, without light.
		Vector3 normal; // Towards the ray.
		Vector3i front; // The cell in front of the surface.
		// These are also set if there are no splats.
		bool is_mesh = false;
		bool is_mesh_back = false;
	};

	// What a cell sees in some direction.
	struct Hit {
		uint32_t albedo = 0; // As RGBE9995.
		uint32_t cell = 0; // The one with the indirect light that gets reflected.
	};

	struct Probe {
		Vector3 captured[RendererGaussianSplatStorage::PROBE_TERMS];
		Vector3 reflected[RendererGaussianSplatStorage::PROBE_TERMS]; // Light of the static lights.
		float coverage = 0.0f; // How much of the surroundings isn't empty.
		bool is_valid = false;
	};

	struct LitSplat {
		RendererGaussianSplatStorage::PackedSplat splat;
		uint32_t source = 0; // The original one.
		bool has_opposite = false; // On a thin object, where there is another surface close to it.
		bool is_split = false; // Replaced by others.
		float surface_distance = 0.0f; // How far it is in front of the surface.
		Vector3 normal; // Null if there is no surface.
		Vector3 light;
		Vector3 slope; // How much brighter the light is after going one standard deviation along each axis.
		// The lights with the strongest highlights, starting at 1.
		uint32_t highlight_lights[RendererGaussianSplatStorage::SPLAT_HIGHLIGHT_LIGHTS] = {};
		float highlight_strengths[RendererGaussianSplatStorage::SPLAT_HIGHLIGHT_LIGHTS] = {};
		float highlight_visibilities[RendererGaussianSplatStorage::SPLAT_HIGHLIGHT_LIGHTS] = {};
	};

	struct VoteSplat {
		Vector3i key; // Cell of the grid.
		uint32_t splat = 0;
		bool operator<(const VoteSplat &p_other) const { return key < p_other.key; }
	};

	struct Vote {
		Vector3 position;
		float weight = 0.0f;
		Vector3 normal;
	};

	GaussianSplat3D *node = nullptr;
	Ref<GaussianSplatData> source;
	GaussianSplatData::PackedData source_data;

	AABB splat_bounds; // Without outliers.
	AABB light_bounds; // The part of it that lights reach.
	// Of the grid.
	AABB bounds;
	float cell_size = 0.0f;
	Vector3i size;
	Vector3i indirect_size;
	LocalVector<float> density; // Per cell, how opaque it is per unit of distance.
	LocalVector<uint8_t> empty_distances; // Per cell, how many cells away the closest one that isn't empty is.
	LocalVector<Color> colors; // Per indirect cell. The alpha is the weight.
	LocalVector<uint32_t> active_cells;
	LocalVector<uint32_t> active_indirect_cells;
	LocalVector<DirectCell> direct; // Per active cell.
	LocalVector<int32_t> direct_indices; // Per cell, -1 if it isn't active.
	LocalVector<IndirectCell> indirect; // Per active indirect cell.
	LocalVector<IndirectCell> reflected; // Same, but only what is reflected once.
	LocalVector<IndirectCell> next_indirect;
	LocalVector<float> smooth_weights; // Per active indirect cell, how much others can use of it.
	LocalVector<int32_t> indirect_indices;
	LocalVector<Hit> hits; // For each of the bounce directions of each active indirect cell.
	GaussianSplatTracer tracer;
	GaussianSplatSurfaces surfaces;
	LocalVector<Vector3> smooth_normals; // For each triangle of the surfaces.
	LocalVector<LitSplat> lit_splats;
	uint32_t first_lit_splat = 0;
	LocalVector<VoteSplat> vote_order; // Sorted by cell.
	LocalVector<Vote> votes; // In the same order.
	HashMap<Vector3i, uint32_t> vote_cells; // The index of each of them.
	LocalVector<uint32_t> vote_cell_starts; // The first vote of each cell, and the end of the last one.
	LocalVector<bool> vote_cell_changes; // Whether splats in the cell switched sides in the last round.
	LocalVector<bool> next_vote_cell_changes;
	uint32_t source_count = 0; // Without lower levels of detail.
	uint32_t packed_count = 0;
	uint32_t split_count = 0;
	bool use_surfaces = false; // Only if most splats have one.
	LocalVector<Color> reflected_light; // Per indirect cell, also where it isn't active.
	LocalVector<Color> reflected_direction;
	LocalVector<Probe> probes;
	AABB probe_bounds; // From the first to the last one, in the space of the splats.
	Vector3i probe_size;

	LocalVector<Light> lights;
	Ref<StaticRaycaster> raycaster;
	LocalVector<uint32_t> caster_layers;
	LocalVector<Sample> samples;

	const Light *current_light = nullptr;
	bool bake_highlights = false;
	const LocalVector<IndirectCell> *smooth_source = nullptr;
	LocalVector<IndirectCell> smooth_result;
	uint32_t first_block = 0;

	void _add_light(Light3D *p_light);
	void _add_caster(const Vector<Vector3> &p_vertices, uint32_t p_layers);
	void _add_casters(Node *p_node);
	void _find_nodes(Node *p_node, bool p_casters);
	void _create_samples();

	static float _get_form_factor(const Vector3 (&p_corners)[4], const Vector3 &p_normal);
	// Light reaching a point if there is nothing in between, and the ray to test for that.
	Vector3 _get_light(const Light &p_light, const Vector3 &p_position, const Vector2 &p_sample, Vector3 &r_ray, float &r_ray_length) const;

	static uint32_t _get_index(const Vector3i &p_cell, const Vector3i &p_size) { return (uint32_t(p_cell.z) * p_size.y + p_cell.y) * p_size.x + p_cell.x; }
	static Vector3i _get_cell(uint32_t p_index, const Vector3i &p_size) { return Vector3i(p_index % p_size.x, p_index / p_size.x % p_size.y, p_index / p_size.x / p_size.y); }
	// Returns whether it's inside of the grid.
	bool _find_cell(const Vector3 &p_position, Vector3i &r_cell) const;
	float _get_density(const Vector3i &p_cell) const;

	static Vector3i _get_indirect_size(const Vector3i &p_size) { return (p_size + Vector3i(1, 1, 1)) / 2; }

	// Replaces cells without a weight, which is the alpha, by the average of the closest ones that have it.
	static void _fill_empty_cells(LocalVector<Color> &r_cells, const Vector3i &p_size);

	// Of the splats after transforming them. Captures usually have some splats that are very far away, so this ignores the
	// outermost ones. Returns false if none are left.
	bool _find_splat_bounds(const Transform3D &p_transform, AABB &r_bounds) const;
	// Returns false if no light reaches the splats.
	bool _find_bounds();
	// Chooses the size of the grid.
	void _set_bounds(const AABB &p_bounds);
	void _create_grid();
	void _find_active_cells();
	void _find_empty_distances();
	// Directions are evenly spread over a sphere, also if only the first ones are used. Each cell has other ones,
	// because the same ones everywhere would result in visible patterns.
	static Vector3 _get_direction(uint32_t p_cell, uint32_t p_index);
	// Returns false if there are no splats. Rays can start outside of the grid.
	bool _trace_ray(const Vector3 &p_from, const Vector3 &p_direction, RayHit &r_hit) const;
	// Returns the light that comes straight from lights and is reflected there. Without light in the cell, the hit doesn't change.
	Vector3 _reflect_direct_light(const RayHit &p_ray_hit, Hit &r_hit) const;

	void _bake_direct_block(uint32_t p_index, void *p_userdata);
	void _find_hits_block(uint32_t p_index, void *p_userdata);
	void _smooth_block(uint32_t p_index, void *p_userdata);
	void _bake_indirect_block(uint32_t p_index, void *p_userdata);
	void _smooth(LocalVector<IndirectCell> &r_cells);
	bool _smooth_surfaces(StepFunction p_step, void *p_userdata);
	void _smooth_normals_block(uint32_t p_index, void *p_userdata);
	// Returns false if it was canceled.
	bool _run(void (GaussianSplatLightBaker::*p_method)(uint32_t, void *), uint32_t p_count, float p_from, float p_to, const String &p_description, StepFunction p_step, void *p_userdata);
	bool _run_with_light(void (GaussianSplatLightBaker::*p_method)(uint32_t, void *), uint32_t p_light, uint32_t p_count, float p_from, float p_to, StepFunction p_step, void *p_userdata);

	bool _prepare(GaussianSplat3D *p_node, Node *p_root, StepFunction p_step, void *p_userdata, String &r_error);
	bool _bake_grid(float p_from, float p_to, StepFunction p_step, void *p_userdata);

	void _create_probes();
	Vector3 _get_probe_position(uint32_t p_index) const; // In the scene.
	void _bake_captured_probes_block(uint32_t p_index, void *p_userdata);
	void _bake_reflected_probes_block(uint32_t p_index, void *p_userdata);
	// Those inside of walls and objects get the light of the ones around them.
	void _fill_invalid_probes();
	void _pack_probes(bool p_has_lights, GaussianSplatBakedLight::PackedData &r_data) const;

	// The columns are the axes of the splat, with the length of the standard deviation.
	static Basis _get_deviation(const RendererGaussianSplatStorage::PackedSplat &p_splat);
	Color _sample_cells(const LocalVector<Color> &p_cells, const Vector3 &p_position) const;
	void _find_surfaces_block(uint32_t p_index, void *p_userdata);
	void _vote_sides_block(uint32_t p_index, void *p_userdata);
	void _vote_sides();
	void _light_splats_block(uint32_t p_index, void *p_userdata);
	void _reflect_on_splats_block(uint32_t p_index, void *p_userdata);
	// Calculates the light of all splats from the first one on. Returns false if it was canceled.
	bool _light_splats(uint32_t p_first, float p_from, float p_to, StepFunction p_step, void *p_userdata);
	// How much the captured color of a splat changes with the view.
	float _get_view_variation(uint32_t p_splat) const;
	// How glossy the capture says that each of the splats is, between 0 and 1.
	LocalVector<float> _find_gloss() const;
	// The lights as the renderer needs them, in the space of the splats.
	LocalVector<RendererGaussianSplatStorage::HighlightLight> _get_highlight_lights() const;
	// Adds the new ones at the end. Returns how many more there are.
	uint32_t _split_splats(uint32_t p_first, uint32_t p_max_count);

public:
	// Returns null in case of an error, or without one if it was canceled.
	Ref<GaussianSplatBakedLight> bake(GaussianSplat3D *p_node, Node *p_root, StepFunction p_step, void *p_userdata, String &r_error);

	int get_split_count() const { return split_count; }
	int get_light_count() const { return lights.size(); }
	// Can be larger than what was asked for, to not run out of memory.
	float get_cell_size() const { return cell_size; }
};
