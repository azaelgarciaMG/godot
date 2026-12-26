/**************************************************************************/
/*  gaussian_splat_file.h                                                 */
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

#include "core/io/file_access.h"
#include "core/io/resource_uid.h"
#include "core/object/ref_counted.h"
#include "core/os/mutex.h"
#include "core/templates/local_vector.h"
#include "core/templates/safe_refcount.h"
#include "servers/rendering/storage/gaussian_splat_storage.h"

// A file with splats that can be read in parts.
//
// It has a header, the chunks, and then the splats of each chunk together with their spherical harmonics. Parents come after
// the chunks below them, so the end of the file has the lowest levels of detail.
//
// The splats are smaller in the file than in memory, see GaussianSplatPacking.
class GaussianSplatFile : public RefCounted {
	GDSOFTCLASS(GaussianSplatFile, RefCounted);

	using Chunk = RendererGaussianSplatStorage::Chunk;

public:
	struct Info {
		uint32_t splat_count = 0; // Without the lower levels of detail.
		uint32_t packed_splat_count = 0;
		int sh_degree = 0;
		AABB aabb;
	};

private:
	static constexpr uint32_t MAGIC = 0x4C505347; // "GSPL"
	enum Version {
		VERSION_PLAIN = 1, // The splats are the same as in memory. Can only be read.
		VERSION_PACKED = 2, // Has the size of each packed chunk after the chunks.
	};
	static constexpr uint32_t DATA_ALIGNMENT = 16;
	struct Header {
		uint32_t magic = MAGIC;
		uint32_t version = VERSION_PACKED;
		uint64_t uid = 0;
		uint32_t content_hash = 0; // Of the splats before packing them. 0 while the file is being written.
		uint32_t flags = 0; // Older files have some if there is baked light in their colors, which isn't supported anymore.
		uint32_t splat_count = 0;
		uint32_t packed_splat_count = 0;
		uint32_t sh_degree = 0;
		uint32_t chunk_count = 0;
		uint32_t settings_size = 0; // Older files have something before the chunks that isn't needed.
		float aabb_position[3] = {};
		float aabb_size[3] = {};
		uint32_t packed_hash = 0; // Of the packed splats.
	};
	static_assert(sizeof(Header) == 72);

	String path;
	Info info;
	LocalVector<Chunk> chunks;
	uint32_t content_hash = 0;
	uint32_t splat_size = 0; // Of everything that belongs to a splat.
	uint64_t data_offset = 0;
	uint32_t version = VERSION_PACKED;
	uint32_t packed_hash = 0;
	LocalVector<uint64_t> packed_offsets; // Where each packed chunk ends, relative to the data.

	Mutex mutex;
	Ref<FileAccess> packed_file;

	LocalVector<uint8_t> preloaded_data;
	uint32_t first_preloaded_chunk = 0;
	static constexpr uint32_t CHUNKS_PER_PRELOADED_PART = 256;
	void _read_preloaded_part(uint32_t p_part, SafeFlag *r_failed);
	Error _read_preloaded_data();

	static Ref<FileAccess> _open(const String &p_path, Header &r_header, Error &r_error);
	static uint64_t _get_data_offset(const Header &p_header);
	bool _is_same(const Header &p_header) const;
	Error _load(const String &p_path);

public:
	// Without chunks, the file has no levels of detail. The number of packed splats in `Info` is ignored, as it comes from
	// the data. The hash is the one of the original splats, if they already come from a file.
	static Error save(const String &p_path, const Info &p_info, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_chunks, ResourceUID::ID p_uid = ResourceUID::INVALID_ID, uint32_t p_content_hash = 0);
	static Ref<GaussianSplatFile> open(const String &p_path, Error *r_error = nullptr); // Doesn't read the splats.

	static ResourceUID::ID get_uid(const String &p_path);
	static Error set_uid(const String &p_path, ResourceUID::ID p_uid);

	const String &get_path() const { return path; }
	const Info &get_info() const { return info; }
	// Of the splats before packing them, never 0. Stays the same when importing or saving the same splats again.
	uint32_t get_content_hash() const { return content_hash; }
	const LocalVector<Chunk> &get_chunks() const { return chunks; }
	uint32_t get_sh_stride() const { return RendererGaussianSplatStorage::get_sh_stride(info.sh_degree); }

	// Reads consecutive chunks. Each has all splats, and then the spherical harmonics. This fails if the file was replaced
	// since it was opened. Can be called from any thread.
	Error read_chunks(uint32_t p_first_chunk, uint32_t p_chunk_count, uint8_t *r_data);
	uint64_t get_chunks_size(uint32_t p_first_chunk, uint32_t p_chunk_count) const;
	bool is_replaced() const;

	// Reads everything, in the same layout that is used to save it.
	Error read_all(Vector<uint8_t> &r_splats, Vector<uint8_t> &r_sh, Vector<uint8_t> &r_chunks);

	// Keeps the last chunks in memory, up to a number of bytes, for the renderer to start with. These are the lowest
	// levels of detail, and always include the chunks without a parent.
	Error preload(uint64_t p_max_size);
	const LocalVector<uint8_t> &get_preloaded_data() const { return preloaded_data; }
	uint32_t get_first_preloaded_chunk() const { return first_preloaded_chunk; }
	void clear_preloaded_data() { preloaded_data.reset(); }
};
