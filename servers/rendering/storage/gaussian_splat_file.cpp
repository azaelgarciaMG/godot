/**************************************************************************/
/*  gaussian_splat_file.cpp                                               */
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

#include "gaussian_splat_file.h"

#include "core/io/file_access_pack.h"
#include "core/object/worker_thread_pool.h"
#include "core/templates/hashfuncs.h"
#include "servers/rendering/storage/gaussian_splat_packing.h"

Ref<FileAccess> GaussianSplatFile::_open(const String &p_path, Header &r_header, Error &r_error) {
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::READ, &r_error);
	if (file.is_null()) {
		return file;
	}
	r_error = ERR_FILE_UNRECOGNIZED;
	if (file->get_buffer(reinterpret_cast<uint8_t *>(&r_header), sizeof(Header)) != sizeof(Header) || r_header.magic != MAGIC || (r_header.version != VERSION_PLAIN && r_header.version != VERSION_PACKED)) {
		return Ref<FileAccess>();
	}
	r_error = OK;
	return file;
}

uint64_t GaussianSplatFile::_get_data_offset(const Header &p_header) {
	const uint64_t chunk_size = sizeof(Chunk) + (p_header.version == VERSION_PACKED ? sizeof(uint32_t) : 0);
	const uint64_t end = sizeof(Header) + uint64_t(p_header.settings_size) + uint64_t(p_header.chunk_count) * chunk_size;
	return Math::division_round_up(end, uint64_t(DATA_ALIGNMENT)) * DATA_ALIGNMENT;
}

bool GaussianSplatFile::_is_same(const Header &p_header) const {
	return p_header.content_hash == content_hash && p_header.version == version && p_header.packed_hash == packed_hash;
}

Error GaussianSplatFile::save(const String &p_path, const Info &p_info, const Vector<uint8_t> &p_splats, const Vector<uint8_t> &p_sh, const Vector<uint8_t> &p_chunks, ResourceUID::ID p_uid, uint32_t p_content_hash) {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	ERR_FAIL_COND_V(p_info.sh_degree < 0 || p_info.sh_degree > RendererGaussianSplatStorage::MAX_SH_DEGREE, ERR_INVALID_PARAMETER);
	const uint32_t sh_stride = RendererGaussianSplatStorage::get_sh_stride(p_info.sh_degree);
	const uint32_t count = p_splats.size() / sizeof(PackedSplat);
	ERR_FAIL_COND_V(uint64_t(p_splats.size()) != uint64_t(count) * sizeof(PackedSplat), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(uint64_t(p_sh.size()) != uint64_t(count) * sh_stride, ERR_INVALID_DATA);
	ERR_FAIL_COND_V(p_chunks.size() % sizeof(Chunk) != 0, ERR_INVALID_DATA);

	const PackedSplat *splats = reinterpret_cast<const PackedSplat *>(p_splats.ptr());
	LocalVector<Chunk> chunks;
	if (p_chunks.is_empty()) {
		chunks = RendererGaussianSplatStorage::create_chunks(splats, count);
	} else {
		chunks.resize(p_chunks.size() / sizeof(Chunk));
		memcpy(chunks.ptr(), p_chunks.ptr(), p_chunks.size());
	}
	uint64_t chunk_end = 0;
	for (const Chunk &chunk : chunks) {
		ERR_FAIL_COND_V_MSG(chunk.first_splat != chunk_end, ERR_INVALID_DATA, "Can't save Gaussian splats with chunks that aren't in the same order.");
		ERR_FAIL_COND_V(chunk.splat_count > RendererGaussianSplatStorage::CHUNK_SPLATS, ERR_INVALID_DATA);
		chunk_end += chunk.splat_count;
	}
	ERR_FAIL_COND_V(chunk_end != count, ERR_INVALID_DATA);

	Header header;
	header.uid = uint64_t(p_uid);
	header.splat_count = p_info.splat_count;
	header.packed_splat_count = count;
	header.sh_degree = p_info.sh_degree;
	header.chunk_count = chunks.size();
	for (int i = 0; i < 3; i++) {
		header.aabb_position[i] = p_info.aabb.position[i];
		header.aabb_size[i] = p_info.aabb.size[i];
	}

	Error err = OK;
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE, &err);
	ERR_FAIL_COND_V_MSG(file.is_null(), err, vformat("Cannot save file \"%s\".", p_path));
	file->store_buffer(reinterpret_cast<const uint8_t *>(&header), sizeof(Header));
	file->store_buffer(reinterpret_cast<const uint8_t *>(chunks.ptr()), uint64_t(chunks.size()) * sizeof(Chunk));

	uint32_t hash = HASH_MURMUR3_SEED;
	const auto add_to_hash = [&](const uint8_t *p_data, uint32_t p_size) {
		if (p_size > 0) {
			hash = hash_murmur3_buffer(p_data, p_size, hash);
		}
	};
	LocalVector<uint8_t> packed;
	LocalVector<uint32_t> packed_sizes;
	for (const Chunk &chunk : chunks) {
		const uint8_t *chunk_sh = p_sh.ptr() + uint64_t(chunk.first_splat) * sh_stride;
		add_to_hash(reinterpret_cast<const uint8_t *>(splats + chunk.first_splat), chunk.splat_count * sizeof(PackedSplat));
		add_to_hash(chunk_sh, chunk.splat_count * sh_stride);
		const uint32_t begin = packed.size();
		GaussianSplatPacking::pack_chunk(splats + chunk.first_splat, chunk_sh, chunk.splat_count, p_info.sh_degree, packed);
		packed_sizes.push_back(packed.size() - begin);
		header.packed_hash = hash_murmur3_buffer(packed.ptr() + begin, packed.size() - begin, header.packed_hash);
	}
	file->store_buffer(reinterpret_cast<const uint8_t *>(packed_sizes.ptr()), uint64_t(packed_sizes.size()) * sizeof(uint32_t));
	while (file->get_position() < _get_data_offset(header)) {
		file->store_8(0);
	}
	file->store_buffer(packed.ptr(), packed.size());

	// Now it's complete.
	header.content_hash = p_content_hash != 0 ? p_content_hash : MAX(hash, 1u);
	file->seek(0);
	file->store_buffer(reinterpret_cast<const uint8_t *>(&header), sizeof(Header));
	err = file->get_error();
	return err == ERR_FILE_EOF ? OK : err;
}

Error GaussianSplatFile::_load(const String &p_path) {
	Header header;
	Error err = OK;
	Ref<FileAccess> file = _open(p_path, header, err);
	ERR_FAIL_COND_V_MSG(file.is_null(), err, vformat("Cannot open \"%s\" as Gaussian splats. It may have been made with another version of the engine.", p_path));
	ERR_FAIL_COND_V_MSG(header.content_hash == 0 || header.sh_degree > uint32_t(RendererGaussianSplatStorage::MAX_SH_DEGREE) || header.splat_count > header.packed_splat_count, ERR_FILE_CORRUPT, vformat("The file \"%s\" is corrupt.", p_path));
	ERR_FAIL_COND_V_MSG(header.flags != 0, ERR_FILE_UNRECOGNIZED, vformat("The Gaussian splats in \"%s\" have baked light in their colors, which isn't supported anymore. Use the original ones, and bake the light again.", p_path));

	path = p_path;
	content_hash = header.content_hash;
	version = header.version;
	packed_hash = header.packed_hash;
	info.splat_count = header.splat_count;
	info.packed_splat_count = header.packed_splat_count;
	info.sh_degree = header.sh_degree;
	info.aabb.position = Vector3(header.aabb_position[0], header.aabb_position[1], header.aabb_position[2]);
	info.aabb.size = Vector3(header.aabb_size[0], header.aabb_size[1], header.aabb_size[2]);
	splat_size = sizeof(RendererGaussianSplatStorage::PackedSplat) + get_sh_stride();
	data_offset = _get_data_offset(header);
	const uint64_t length = file->get_length();
	const bool is_packed = version == VERSION_PACKED;
	ERR_FAIL_COND_V_MSG(length < data_offset + (is_packed ? 0 : uint64_t(header.packed_splat_count) * splat_size), ERR_FILE_CORRUPT, vformat("The file \"%s\" is corrupt, as it's too small.", p_path));

	file->seek(sizeof(Header) + uint64_t(header.settings_size));
	chunks.resize(header.chunk_count);
	const uint64_t chunks_size = uint64_t(chunks.size()) * sizeof(Chunk);
	ERR_FAIL_COND_V(file->get_buffer(reinterpret_cast<uint8_t *>(chunks.ptr()), chunks_size) != chunks_size, ERR_FILE_CORRUPT);
	uint64_t chunk_end = 0;
	for (uint32_t i = 0; i < chunks.size(); i++) {
		const Chunk &chunk = chunks[i];
		const bool valid_parent = chunk.parent == RendererGaussianSplatStorage::NO_PARENT || (chunk.parent > i && chunk.parent < chunks.size());
		ERR_FAIL_COND_V_MSG(chunk.first_splat != chunk_end || chunk.splat_count > RendererGaussianSplatStorage::CHUNK_SPLATS || !valid_parent, ERR_FILE_CORRUPT, vformat("The file \"%s\" is corrupt.", p_path));
		chunk_end += chunk.splat_count;
	}
	ERR_FAIL_COND_V_MSG(chunk_end != info.packed_splat_count, ERR_FILE_CORRUPT, vformat("The file \"%s\" is corrupt.", p_path));

	if (is_packed) {
		LocalVector<uint32_t> packed_sizes;
		packed_sizes.resize(chunks.size());
		const uint64_t sizes_size = uint64_t(chunks.size()) * sizeof(uint32_t);
		ERR_FAIL_COND_V(file->get_buffer(reinterpret_cast<uint8_t *>(packed_sizes.ptr()), sizes_size) != sizes_size, ERR_FILE_CORRUPT);
		packed_offsets.resize(chunks.size());
		uint64_t packed_end = 0;
		for (uint32_t i = 0; i < chunks.size(); i++) {
			packed_end += packed_sizes[i];
			packed_offsets[i] = packed_end;
		}
		ERR_FAIL_COND_V_MSG(length < data_offset + packed_end, ERR_FILE_CORRUPT, vformat("The file \"%s\" is corrupt, as it's too small.", p_path));
	}

	// Files in packs can't change, and those that are encrypted are read as a whole each time they are opened. Others are
	// closed, so that the editor can replace them.
	if (PackedData::get_singleton() && !PackedData::get_singleton()->is_disabled() && PackedData::get_singleton()->has_path(p_path)) {
		packed_file = file;
	}
	return OK;
}

Ref<GaussianSplatFile> GaussianSplatFile::open(const String &p_path, Error *r_error) {
	Ref<GaussianSplatFile> file;
	file.instantiate();
	const Error err = file->_load(p_path);
	if (r_error) {
		*r_error = err;
	}
	return err == OK ? file : Ref<GaussianSplatFile>();
}

ResourceUID::ID GaussianSplatFile::get_uid(const String &p_path) {
	Header header;
	Error err = OK;
	return _open(p_path, header, err).is_valid() ? ResourceUID::ID(header.uid) : ResourceUID::INVALID_ID;
}

Error GaussianSplatFile::set_uid(const String &p_path, ResourceUID::ID p_uid) {
	Header header;
	Error err = OK;
	if (_open(p_path, header, err).is_null()) {
		return err;
	}
	Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::READ_WRITE, &err);
	ERR_FAIL_COND_V_MSG(file.is_null(), err, vformat("Cannot open file \"%s\".", p_path));
	file->seek(offsetof(Header, uid));
	file->store_64(uint64_t(p_uid));
	return OK;
}

uint64_t GaussianSplatFile::get_chunks_size(uint32_t p_first_chunk, uint32_t p_chunk_count) const {
	if (p_chunk_count == 0) {
		return 0;
	}
	ERR_FAIL_COND_V(p_first_chunk >= chunks.size() || p_chunk_count > chunks.size() - p_first_chunk, 0);
	const Chunk &last = chunks[p_first_chunk + p_chunk_count - 1];
	return uint64_t(last.first_splat + last.splat_count - chunks[p_first_chunk].first_splat) * splat_size;
}

Error GaussianSplatFile::read_chunks(uint32_t p_first_chunk, uint32_t p_chunk_count, uint8_t *r_data) {
	if (p_chunk_count == 0) {
		return OK;
	}
	ERR_FAIL_COND_V(p_first_chunk >= chunks.size() || p_chunk_count > chunks.size() - p_first_chunk, ERR_INVALID_PARAMETER);

	LocalVector<uint8_t> packed;
	const uint64_t size = get_chunks_size(p_first_chunk, p_chunk_count);
	const uint64_t packed_begin = version == VERSION_PACKED && p_first_chunk > 0 ? packed_offsets[p_first_chunk - 1] : 0;
	{
		MutexLock lock(mutex);
		Ref<FileAccess> file = packed_file;
		if (file.is_null()) {
			Header header;
			Error err = OK;
			file = _open(path, header, err);
			if (file.is_null()) {
				return err;
			}
			if (!_is_same(header)) {
				return ERR_FILE_UNRECOGNIZED;
			}
		}
		if (version == VERSION_PLAIN) {
			file->seek(data_offset + uint64_t(chunks[p_first_chunk].first_splat) * splat_size);
			return file->get_buffer(r_data, size) == size ? OK : ERR_FILE_CANT_READ;
		}
		packed.resize(packed_offsets[p_first_chunk + p_chunk_count - 1] - packed_begin);
		file->seek(data_offset + packed_begin);
		if (file->get_buffer(packed.ptr(), packed.size()) != packed.size()) {
			return ERR_FILE_CANT_READ;
		}
	}

	uint64_t begin = 0;
	for (uint32_t i = p_first_chunk; i < p_first_chunk + p_chunk_count; i++) {
		const uint64_t end = packed_offsets[i] - packed_begin;
		RendererGaussianSplatStorage::PackedSplat *splats = reinterpret_cast<RendererGaussianSplatStorage::PackedSplat *>(r_data);
		if (!GaussianSplatPacking::unpack_chunk(packed.ptr() + begin, end - begin, chunks[i].splat_count, info.sh_degree, splats, r_data + chunks[i].splat_count * sizeof(RendererGaussianSplatStorage::PackedSplat))) {
			return ERR_FILE_CORRUPT;
		}
		r_data += uint64_t(chunks[i].splat_count) * splat_size;
		begin = end;
	}
	return OK;
}

bool GaussianSplatFile::is_replaced() const {
	Header header;
	Error err = OK;
	return packed_file.is_null() && (_open(path, header, err).is_null() || !_is_same(header));
}

Error GaussianSplatFile::read_all(Vector<uint8_t> &r_splats, Vector<uint8_t> &r_sh, Vector<uint8_t> &r_chunks) {
	using PackedSplat = RendererGaussianSplatStorage::PackedSplat;

	const uint32_t sh_stride = get_sh_stride();
	Error err = r_splats.resize(uint64_t(info.packed_splat_count) * sizeof(PackedSplat));
	ERR_FAIL_COND_V(err != OK, err);
	err = r_sh.resize(uint64_t(info.packed_splat_count) * sh_stride);
	ERR_FAIL_COND_V(err != OK, err);
	err = r_chunks.resize(uint64_t(chunks.size()) * sizeof(Chunk));
	ERR_FAIL_COND_V(err != OK, err);
	if (chunks.is_empty()) {
		return OK;
	}
	memcpy(r_chunks.ptrw(), chunks.ptr(), r_chunks.size());

	uint8_t *splats_write = r_splats.ptrw();
	uint8_t *sh_write = r_sh.ptrw();
	constexpr uint32_t CHUNKS_PER_READ = 256;
	LocalVector<uint8_t> data;
	for (uint32_t first = 0; first < chunks.size(); first += CHUNKS_PER_READ) {
		const uint32_t chunk_count = MIN(CHUNKS_PER_READ, chunks.size() - first);
		data.resize(get_chunks_size(first, chunk_count));
		err = read_chunks(first, chunk_count, data.ptr());
		if (err != OK) {
			return err;
		}
		const uint8_t *read = data.ptr();
		for (uint32_t i = first; i < first + chunk_count; i++) {
			const uint64_t first_splat = chunks[i].first_splat;
			const uint32_t splat_count = chunks[i].splat_count;
			memcpy(splats_write + first_splat * sizeof(PackedSplat), read, splat_count * sizeof(PackedSplat));
			read += splat_count * sizeof(PackedSplat);
			if (sh_stride > 0) {
				memcpy(sh_write + first_splat * sh_stride, read, splat_count * sh_stride);
				read += splat_count * sh_stride;
			}
		}
	}
	return OK;
}

void GaussianSplatFile::_read_preloaded_part(uint32_t p_part, SafeFlag *r_failed) {
	const uint32_t first = first_preloaded_chunk + p_part * CHUNKS_PER_PRELOADED_PART;
	const uint32_t count = MIN(CHUNKS_PER_PRELOADED_PART, chunks.size() - first);
	if (read_chunks(first, count, preloaded_data.ptr() + get_chunks_size(first_preloaded_chunk, first - first_preloaded_chunk)) != OK) {
		r_failed->set();
	}
}

Error GaussianSplatFile::_read_preloaded_data() {
	const uint32_t count = chunks.size() - first_preloaded_chunk;
	if (version == VERSION_PLAIN || count <= CHUNKS_PER_PRELOADED_PART) {
		return read_chunks(first_preloaded_chunk, count, preloaded_data.ptr());
	}
	// Unpacking takes longer than reading.
	SafeFlag failed;
	const int part_count = Math::division_round_up(count, CHUNKS_PER_PRELOADED_PART);
	const WorkerThreadPool::GroupID group = WorkerThreadPool::get_singleton()->add_template_group_task(this, &GaussianSplatFile::_read_preloaded_part, &failed, part_count, -1, true, "GaussianSplatPreload");
	WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
	return failed.is_set() ? ERR_FILE_CANT_READ : OK;
}

Error GaussianSplatFile::preload(uint64_t p_max_size) {
	uint32_t first = chunks.size();
	while (first > 0 && get_chunks_size(first - 1, chunks.size() - first + 1) <= p_max_size) {
		first--;
	}
	for (uint32_t i = 0; i < first; i++) {
		if (chunks[i].parent == RendererGaussianSplatStorage::NO_PARENT) {
			first = i;
		}
	}
	first_preloaded_chunk = first;
	const uint64_t size = get_chunks_size(first, chunks.size() - first);
	ERR_FAIL_COND_V_MSG(size > UINT32_MAX, ERR_OUT_OF_MEMORY, vformat("The Gaussian splats in \"%s\" have too few levels of detail to be streamed.", path));
	preloaded_data.resize(size);
	const Error err = _read_preloaded_data();
	if (err != OK) {
		preloaded_data.reset();
		first_preloaded_chunk = chunks.size();
	}
	return err;
}
