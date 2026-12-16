/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include <blosc2.h>
#include <blosc-private.h>
#include "ziputils.h"
#include <assert.h>
#include <stdio.h>

zip_archive* ziputils_archive_new() {
    return calloc(1, sizeof(zip_archive));
}

void ziputils_archive_free( zip_archive* za ) {
    if (za != NULL) {
        free(za);
    }
}

bool ziputils_validate_file(const uint8_t* archive_path) {
    mz_zip_error error; // Not used
    return mz_zip_validate_file_archive((const char*)archive_path, MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY | MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY, &error);
}

bool ziputils_validate_heap(void* cbuffer, size_t cbuffer_size) {
    mz_zip_error error = 0;
    return mz_zip_validate_mem_archive(cbuffer, cbuffer_size, MZ_ZIP_FLAG_VALIDATE_HEADERS_ONLY | MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY, &error);
}

bool ziputils_writer_init_file( zip_archive* za, const uint8_t* archive_path ) {
    return mz_zip_writer_init_file_v2(&za->archive, (const char*)archive_path, 0, MZ_ZIP_FLAG_WRITE_ZIP64);
}

bool ziputils_writer_init_heap( zip_archive* za ) {
    return mz_zip_writer_init_heap_v2(&za->archive, 0, 0, MZ_ZIP_FLAG_WRITE_ZIP64);
}

bool ziputils_writer_add_entry( zip_archive* za, const uint8_t* file_name, void* incoming_buffer, size_t buffer_size ) {
    return mz_zip_writer_add_mem(&za->archive, (const char*)file_name, incoming_buffer, buffer_size, MZ_NO_COMPRESSION);
}

bool ziputils_writer_add_file(zip_archive* za, const uint8_t* member, const char* physical_path) {
    return mz_zip_writer_add_file(&za->archive, (const char*)member, physical_path, "", 0, MZ_NO_COMPRESSION);
}

typedef struct {
    FILE* file;
    mz_uint64 length;
    mz_uint64 offset;
} ziputils_file_prefix;

/* miniz streams this callback sequentially. Cap each read: its max_size
   argument alone rejects oversized reads rather than limiting them. */
static size_t s_read_file_prefix(void* opaque, mz_uint64 offset, void* buffer, size_t size) {
    assert(opaque != NULL && buffer != NULL);
    ziputils_file_prefix* ctx = opaque;
    if (offset != ctx->offset || offset >= ctx->length) return 0;
    mz_uint64 remaining = ctx->length - offset;
    if (remaining < size) size = (size_t)remaining;
    size_t read = fread(buffer, 1, size, ctx->file);
    ctx->offset += read;
    return read;
}

bool ziputils_writer_add_file_prefix(zip_archive* za, const uint8_t* member,
                                    const char* physical_path, int64_t length) {
    if (length < 0) return false;
    FILE* file = fopen(physical_path, "rb");
    if (file == NULL) return false;
    ziputils_file_prefix ctx = {.file = file, .length = (mz_uint64)length, .offset = 0};
    bool ok = mz_zip_writer_add_read_buf_callback(&za->archive, (const char*)member,
        s_read_file_prefix, &ctx, ctx.length, NULL, NULL, 0, MZ_NO_COMPRESSION,
        NULL, 0, NULL, 0);
    ok = ok && ctx.offset == ctx.length && !ferror(file);
    if (fclose(file) != 0) ok = false;
    return ok;
}

bool ziputils_writer_finalize_file( zip_archive* za ) {
    return mz_zip_writer_finalize_archive(&za->archive);
}

bool ziputils_writer_finalize_heap( zip_archive* za, void** buffer, size_t* size ) {
    return mz_zip_writer_finalize_heap_archive(&za->archive, buffer, size);
}

void ziputils_writer_end( zip_archive* za ) {
    mz_zip_writer_end(&za->archive);
}

bool ziputils_writer_init_from_reader( zip_archive* za, const uint8_t* file_path ) {
    return mz_zip_writer_init_from_reader(&za->archive, (const char*)file_path);
}

/* The archive path must exist */
bool ziputils_reader_init_file( zip_archive* za, const uint8_t* archive_path ) {
    return mz_zip_reader_init_file(&za->archive, (const char*)archive_path, MZ_NO_COMPRESSION);
}

bool ziputils_reader_init_heap( zip_archive* za, void* buffer, size_t buffer_size ) {
    return mz_zip_reader_init_mem(&za->archive, buffer, buffer_size, 0);
}

bool ziputils_reader_extract_to_file( zip_archive *za, const uint8_t* dest_filename, size_t file_index ) {
    return mz_zip_reader_extract_to_file(&za->archive, file_index, (const char*)dest_filename, MZ_NO_COMPRESSION);
}

void ziputils_reader_end( zip_archive* za ) {
    mz_zip_reader_end(&za->archive);
}

static void s_init_iter(zip_archive_iter* iter, zip_archive* za) {
    iter->archive = &za->archive;
    iter->index = 0;
    iter->consumed_entries = 0;
    iter->total_entries = mz_zip_reader_get_num_files( &za->archive );
}

/* Iterator functions */
zip_archive_iter* ziputils_reader_init_iter( zip_archive *za ) {
    zip_archive_iter *iter = NULL;
    iter = malloc(sizeof(zip_archive_iter));
    s_init_iter(iter, za);
    return iter;
}

void ziputils_reader_iter_free( zip_archive_iter *iter ) {
    free(iter);
}

bool ziputils_reader_iter_next( zip_archive_iter *iter ) {
    if (iter == NULL) return false;

    for (size_t i = iter->consumed_entries; i < iter->total_entries; i+=1) {
        bool ok = mz_zip_reader_file_stat(iter->archive, i, &iter->stat);
        if (ok && !iter->stat.m_is_directory) {
            // We are not looking for directories, we are looking for leafs
            iter->index = iter->stat.m_file_index;
            iter->consumed_entries = i + 1;
            return true;
        }
    }
    iter->consumed_entries = iter->total_entries;
    return false;
}

bool ziputils_reader_file_iter_next_with_dirs( zip_archive_iter *iter ) {
    if (iter == NULL) return false;

    for (size_t i = iter->consumed_entries; i < iter->total_entries; i+=1) {
        bool ok = mz_zip_reader_file_stat(iter->archive, i, &iter->stat);
        if (ok) {
            // We are not looking for directories, we are looking for leafs
            iter->index = iter->stat.m_file_index;
            iter->consumed_entries = i + 1;
            return true;
        }
    }
    iter->consumed_entries = iter->total_entries;
    return false;
}

bool ziputils_reader_iter_is_dir( zip_archive_iter *iter ) {
    return iter->stat.m_is_directory;
}

int ziputils_reader_iter_get_filename( zip_archive_iter *iter, uint8_t** pfilename_buffer, size_t* pfilename_length ) {
    if (iter == NULL || pfilename_length == NULL || pfilename_buffer == NULL) return BLOSC2_ERROR_INVALID_PARAM;

    char mock = '1';
    size_t filename_length = mz_zip_reader_get_filename(iter->archive, iter->index, &mock, 0 );
    if (filename_length <= 0 || mock == '\0') return BLOSC2_ERROR_NOT_FOUND; // Look at the code of mz_zip_reader_get_filename

    // if mz_zip_reader_get_filename succeeds with the parameters shown in the previous line, returns the size of the
    // filename including the null character terminator '\0'
    uint8_t* filename_buffer = malloc(filename_length);
    if (filename_buffer == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;

    if (mz_zip_reader_get_filename(iter->archive, iter->index, (char*)filename_buffer, filename_length) != filename_length ||
        strlen((const char*)filename_buffer) + 1 != filename_length) {
        BLOSC_TRACE_ERROR("Invalid ZIP member name");
        free(filename_buffer);
        return BLOSC2_ERROR_DATA;
    }

    *pfilename_buffer = filename_buffer;
    *pfilename_length = filename_length;
    return BLOSC2_ERROR_SUCCESS;
}

uint64_t ziputils_reader_iter_get_offset( zip_archive_iter *iter ) {

    uint8_t header[ZIP_LDH_SIZE];
    const uint64_t header_ofs = iter->stat.m_local_header_ofs;

    if (mz_zip_read_archive_data(iter->archive, header_ofs, header, sizeof(header)) != sizeof(header)) {
        return 0; // (todo): Better error handling
    }

    if (MZ_READ_LE32(header) != ZIP_LDH_SIGNATURE) {
        return 0; // (todo): Better error handling
    }

    const uint16_t filename_len = MZ_READ_LE16(header + ZIP_LDH_FILENAME_LEN_OFS);
    const uint16_t extra_len = MZ_READ_LE16(header + ZIP_LDH_EXTRA_LEN_OFS);

    return header_ofs + ZIP_LDH_SIZE + filename_len + extra_len;
}

size_t ziputils_reader_iter_get_length ( zip_archive_iter *iter ) {
    return iter->stat.m_uncomp_size; // Because in Blosc2 deflate is not used, m_uncomp_size should be equal to m_comp_size
}

size_t ziputils_reader_iter_get_file_index( zip_archive_iter *iter ) {
    return iter->index;
}

int ziputils_reader_file_foreach(const uint8_t* urlpath, void* ctx, ziputils_foreach_cb callback) {
    assert(ctx != NULL);
    assert(urlpath != NULL);
    assert(callback != NULL);

    zip_archive archive = {0};
    if (!ziputils_reader_init_file(&archive, urlpath)) {
        BLOSC_TRACE_ERROR("Could not init zip reader");
        return BLOSC2_ERROR_FILE_OPEN;
    }

    zip_archive_iter iter;
    zip_archive_iter* piter = &iter;
    s_init_iter(piter, &archive);

    int rc = BLOSC2_ERROR_SUCCESS;
    while (ziputils_reader_iter_next(piter)) {
        zip_entry entry;
        entry.offset = (int64_t)ziputils_reader_iter_get_offset(piter);
        entry.length = ziputils_reader_iter_get_length(piter);
        entry.index = ziputils_reader_iter_get_file_index(piter);
        rc = ziputils_reader_iter_get_filename(piter, &entry.filename, &entry.filename_length);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not get filename from zip archive");
            break;
        }
        rc = callback(&archive, ctx, &entry);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not run callback");
            break;
        }
    }

    ziputils_reader_end(&archive);

    return rc;
}

int ziputils_reader_foreach(zip_archive* archive, void* ctx, ziputils_foreach_cb callback) {
    assert(archive != NULL);
    assert(ctx != NULL);
    assert(callback != NULL);

    zip_archive_iter iter;
    zip_archive_iter* piter = &iter;
    s_init_iter(piter, archive);

    int rc = BLOSC2_ERROR_SUCCESS;
    while (ziputils_reader_iter_next(piter)) {
        zip_entry entry;
        entry.offset = (int64_t)ziputils_reader_iter_get_offset(piter);
        entry.length = ziputils_reader_iter_get_length(piter);
        entry.index = ziputils_reader_iter_get_file_index(piter);
        rc = ziputils_reader_iter_get_filename(piter, &entry.filename, &entry.filename_length);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not get filename from zip archive");
            break;
        }
        rc = callback(archive, ctx, &entry);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not run callback");
            break;
        }
    }

    return rc;
}
