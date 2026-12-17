/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include "dict-store-private.h"
#include <embed-store/embed-store-private.h>
#include <utils/filesystem.h>
#include <utils/string_manipulation.h>
#include <utils/ziputils.h>
#include <inttypes.h>

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <utils/msgpack.h>

typedef blosc2_dict_store dict_store;

/* == Static functions (and some constants) == */

#define B2DICT_DEFAULT_VERSION 2

static const char b2dict_meta[] = "b2dict";
static const char b2dict_vlmeta[] = "b2dict_vlmeta";

/* Flat names use %HH escapes, preserving the on-disk format on Windows and
 * in ZIP members. Uppercase bytes are escaped to avoid case-folding collisions. */
static bool s_key_is_device_name(const char* key) {
    size_t stem = strcspn(key, ".");
    if (stem == 3)
        return !memcmp(key, "con", 3) || !memcmp(key, "prn", 3) ||
               !memcmp(key, "aux", 3) || !memcmp(key, "nul", 3);
    return stem == 4 && key[3] >= '1' && key[3] <= '9' &&
           (!memcmp(key, "com", 3) || !memcmp(key, "lpt", 3));
}

int priv_dict_store_key_escape(const uint8_t* to_encode, uint8_t** encoded) {
    assert(to_encode != NULL);
    assert(encoded != NULL);
    static const char hex[] = "0123456789abcdef";
    size_t n = strlen((const char*)to_encode);
    if (n > (SIZE_MAX - 1) / 3) return BLOSC2_ERROR_MAX_BUFSIZE_EXCEEDED;
    uint8_t* buffer = malloc(n * 3 + 1);
    if (buffer == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;

    uint8_t* t = buffer;
    const uint8_t* ptr = to_encode;
    bool escape_first = *ptr == '.' || s_key_is_device_name((const char*)ptr);
    while (*ptr != '\0') {
        uint8_t current = *ptr;
        if (current == '/') {
            *t++ = '-';
        } else if ((ptr == to_encode && escape_first) ||
                   !((current >= 'a' && current <= 'z') || (current >= '0' && current <= '9') ||
                     current == '_' || current == '.')) {
            *t++ = '%';
            *t++ = hex[current >> 4];
            *t++ = hex[current & 0x0f];
        } else {
            *t++ = current;
        }
        ptr++;
    }
    *t = '\0';
    *encoded = buffer;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_key_hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int priv_dict_store_key_unescape_inplace(uint8_t* f) {
    assert(f != NULL);
    uint8_t* t = f;
    while (*f) {
        if (*f == '-') {
            *t++ = '/'; f++;
        } else if (*f == '%') {
            if (f[1] == '\0' || f[2] == '\0') return BLOSC2_ERROR_FAILURE;
            int a = s_key_hexval(f[1]);
            int b = s_key_hexval(f[2]);
            if (a < 0 || b < 0) return BLOSC2_ERROR_FAILURE;
            uint8_t c = (uint8_t)((a << 4) | b);
            if (c == '\0') return BLOSC2_ERROR_FAILURE;
            *t++ = c; f += 3;
        } else if (*f == '\\') {
            /* Legacy \xHH escapes are not valid in the %HH format. */
            return BLOSC2_ERROR_FAILURE;
        } else {
            *t++ = *f++;
        }
    }
    *t = '\0';
    return BLOSC2_ERROR_SUCCESS;
}

// Enum used to specify if a value was inserted in the EmbedStore successfully
enum {
    EMBED_INSERTED = 1,
    EMBED_NOT_INSERTED = 2,
};

/* # Dict functions */

static int s_dict_store_alloc(dict_store** dstore, cb_free_value free_value) {
    dict_store *ds = calloc(1, sizeof(dict_store));
    if (ds == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate DictStore");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }

    int rc = hash_map_init(&ds->map, sizeof(b2_ds_value), free_value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not init hash map");
        free(ds);
        return rc;
    }
    *dstore = ds;

    return rc;
}

static void s_b2_ds_value_free_dir(void* ptr) {
    b2_ds_value* value = (b2_ds_value*)ptr;
    free(value->f_dir.localpath);
}

static void s_dict_store_iter_init(blosc2_dict_store_iter* iter, dict_store* dstore) {
    priv_embed_store_iter_init(&iter->embed_iter, dstore->store_storage.estore);
    iter->state = B2_DS_ITER_EMBED;
    iter->dstore = dstore;
}

// # END Dict functions

/* Return a malloc-ed copy of `key` with the schunk's extension appended. */
static int s_add_extension_to_key(const uint8_t* key, blosc2_schunk* container, uint8_t** pkey_with_extension, size_t* length) {
    int rc = string_append_extension(key, b2_store_schunk_extension(container), pkey_with_extension);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not add extension to key");
        return rc;
    }
    if (length != NULL) {
        *length = strlen((const char*)*pkey_with_extension);
    }
    return BLOSC2_ERROR_SUCCESS;
}

/* Escape `key` so it becomes a flat, filesystem-safe name and append the
   container's extension. The result is malloc-ed and owned by the caller. */
static int s_escape_key_and_add_extension(const uint8_t* key, blosc2_schunk* container, uint8_t** pkey_with_extension, size_t* length) {
    uint8_t* escaped = NULL;
    int rc = priv_dict_store_key_escape(key, &escaped);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not escape key '%s'", (const char*)key);
        return rc;
    }
    rc = s_add_extension_to_key(escaped, container, pkey_with_extension, length);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not add extension to key '%s'", (const char*)escaped);
    }
    free(escaped);
    return rc;
}

static b2_storage_type s_get_storage_type_from_extension(const uint8_t* urlpath) {
    if (string_has_extension(urlpath, b2z_extension)) {
        return BLOSC2_STORE_B2Z;
    }
    if (string_has_extension(urlpath, b2d_extension)) {
        return BLOSC2_STORE_B2D;
    }
    return -1;
}

static int s_get_key_from_disk_inplace(uint8_t* filename) {
    assert(filename != NULL);

    int rc = string_remove_extension_inplace(filename);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not remove extension from filename");
        return rc;
    }

    rc = priv_dict_store_key_unescape_inplace(filename);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not unescape filename");
    }
    return rc;
}

static int s_ensure_meta_in_estore(blosc2_embed_store* estore, const char* name);

static int s_estore_new(dict_store* dstore) {
    assert(dstore != NULL);
    assert(dstore->store_storage.estore == NULL);

    blosc2_embed_store* estore = NULL;
    int rc = blosc2_embed_store_new(&estore, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE, BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create EmbedStore");
        return rc;
    }
    rc = s_ensure_meta_in_estore(estore, b2dict_meta);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not add the DictStore version metalayer");
        blosc2_embed_store_free(estore);
        return rc;
    }

    dstore->store_storage.estore = estore;
    return BLOSC2_ERROR_SUCCESS;
}

// (note): s_get_mem_sparse is implemented directly in the switch statement in blosc2_dict_store_get
static int s_get_mem_contiguous(const dict_store *ds, b2_ds_value* value, blosc2_store_value* item) {
    assert(ds != NULL && value != NULL && item != NULL);
    assert(ds->store_storage.storage_type == BLOSC2_STORE_CONTIGUOUS);
    assert(ds->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY);

    int64_t offset = value->f_zip.offset;
    size_t length = value->f_zip.length;
    uint8_t* ptr = &ds->store_storage.urlpath[offset];
    blosc2_schunk* schunk = blosc2_schunk_from_buffer(ptr, (int64_t)length, true);
    if (schunk == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    blosc2_store_value_set_schunk(item, schunk, true);
    return BLOSC2_ERROR_SUCCESS;
}

static int s_get_b2x(const dict_store *ds, b2_ds_value* value, blosc2_store_value* item) {
    assert(ds != NULL && value != NULL && value != NULL && item != NULL);
    assert(ds->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY || ds->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDWR);
    assert(ds->store_storage.storage_type == BLOSC2_STORE_B2Z || ds->store_storage.storage_type == BLOSC2_STORE_B2D);

    bool free_path = false;
    int64_t offset = 0;
    uint8_t* path = NULL;

    switch (ds->store_storage.mode) {
    case BLOSC2_STORE_OPEN_MODE_RDONLY:
        if (ds->store_storage.storage_type == BLOSC2_STORE_B2Z) {
            offset = value->f_zip.offset;
            path = ds->store_storage.urlpath;
            break;
        }
        /* Intentional fallthrough */
    case BLOSC2_STORE_OPEN_MODE_RDWR:{
        char* concat = NULL;
        const uint8_t* base = (ds->store_storage.storage_type == BLOSC2_STORE_B2Z) ? ds->store_storage.tmpdir : ds->store_storage.urlpath;
        int rc = fs_path_join((const char*)base, (const char*)value->f_dir.localpath, &concat);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not build path for the requested key");
            return rc;
        }
        free_path = true;
        path = (uint8_t*)concat;
        break;
    }
    default:
        BLOSC_TRACE_ERROR("Invalid open mode found");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    blosc2_schunk* schunk = blosc2_schunk_open_offset((const char*)path, offset);
    int error_code = BLOSC2_ERROR_SUCCESS;
    if (schunk == NULL) {
        BLOSC_TRACE_ERROR("Could not open schunk at file %s with offset %" PRId64 "", (const char*)path, offset);
        error_code = BLOSC2_ERROR_FILE_OPEN;
    } else {
        blosc2_store_value_set_schunk(item, schunk, true);
    }
    if (free_path) free((void*)path);
    return error_code;
}

static int s_get_from_value(const dict_store* ds, b2_ds_value* value, blosc2_store_value* item) {
    assert(ds != NULL && value != NULL && item != NULL);
    assert(ds->store_storage.mode != BLOSC2_STORE_OPEN_MODE_WRONLY);

    int rc = BLOSC2_ERROR_SUCCESS;
    switch (ds->store_storage.storage_type) {
    case BLOSC2_STORE_SPARSE:
        blosc2_store_value_set_schunk(item, value->f_mem.schunk, false);
        break;
    case BLOSC2_STORE_CONTIGUOUS:
        rc = s_get_mem_contiguous(ds, value, item);
        break;
    case BLOSC2_STORE_B2Z:
    case BLOSC2_STORE_B2D:
        rc = s_get_b2x(ds, value, item);
        break;
    default:
        BLOSC_TRACE_ERROR("Invalid storage_type found");
        rc = BLOSC2_ERROR_INVALID_PARAM;
    }

    return rc;
}

static int s_set_b2x(dict_store* ds, const uint8_t* key, blosc2_schunk* schunk) {
    assert(ds != NULL && key != NULL && schunk != NULL);
    assert(ds->store_storage.mode != BLOSC2_STORE_OPEN_MODE_RDONLY);
    assert(ds->store_storage.storage_type == BLOSC2_STORE_B2Z || ds->store_storage.storage_type == BLOSC2_STORE_B2D);
    uint8_t* localpath = NULL;
    int rc = s_escape_key_and_add_extension(key, schunk, &localpath, NULL);
    if (rc < 0) return rc;
    b2_ds_value* value = hash_map_get(&ds->map, key);
    bool inserted = value == NULL;
    if (inserted) {
        b2_ds_value empty = {0};
        rc = hash_map_set(&ds->map, key, &empty);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not reserve DictStore entry");
            free(localpath);
            return rc;
        }
        value = hash_map_get(&ds->map, key);
    }

    blosc2_store_value store_value = {0};
    blosc2_store_value_set_schunk(&store_value, schunk, false);
    b2_store_persistence_write_target target;
    rc = b2_store_persistence_write(&ds->store_storage, key, localpath,
                                &store_value, &target);
    if (rc == 0) {
        assert(target == B2_STORE_WRITE_FILE);
        if (!inserted || blosc2_embed_store_contains_key(ds->store_storage.estore, key))
            rc = b2_store_finish_move(&ds->store_storage, key, value->f_dir.localpath, localpath);
    }
    if (rc < 0) {
        if (inserted) hash_map_remove(&ds->map, key);
        free(localpath);
    } else {
        free(value->f_dir.localpath);
        value->f_dir.localpath = localpath;
    }
    return rc;
}

static int s_persist_embed_store(blosc2_embed_store* estore, const uint8_t* urlpath) {
    assert(estore != NULL);
    assert(urlpath != NULL);

    int rc = blosc2_embed_store_flush(estore);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not close EmbedStore");
        return rc;
    }
    char* concat = NULL;
    rc = fs_path_join((const char*)urlpath, (const char*)b2e_name, &concat);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not allocate memory to concat paths");
        return rc;
    }

    int64_t fileframe_size = blosc2_embed_store_to_file(estore, (const uint8_t*)concat);
    if (fileframe_size < 0) {
        BLOSC_TRACE_ERROR("There was an error while persisting the EmbedStore to %s", (const char*)concat);
        rc = (int)fileframe_size;
    }
    free(concat);

    return rc;
}

static int s_zip_write_all_pairs(const dict_store *ds, zip_archive *za) {
    assert(ds != NULL && za != NULL);
    assert(ds->store_storage.estore != NULL);

    int rc = BLOSC2_ERROR_SUCCESS;
    // The inner EmbedStore travels as its own entry so it survives the roundtrip.
    uint8_t* estore_buffer = NULL;
    size_t estore_size = 0;
    rc = blosc2_embed_store_flush(ds->store_storage.estore);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not flush the EmbedStore index");
        return rc;
    }
    rc = blosc2_embed_store_to_buffer(ds->store_storage.estore, &estore_buffer, &estore_size);
    if (rc != 0) {
        return rc;
    }
    bool ok = ziputils_writer_add_entry(za, b2e_name, estore_buffer, estore_size);
    free(estore_buffer);
    if (!ok) {
        BLOSC_TRACE_ERROR("Could not add the EmbedStore to the zip archive");
        return BLOSC2_ERROR_WRITE_BUFFER;
    }

    hash_map_iter iter = {0};
    hash_map_iter* piter = &iter;
    hash_map_iter_init(&iter, &ds->map);
    while (hash_map_iter_next(piter)) {
        const uint8_t* key = hash_map_iter_get_key(piter);
        b2_ds_value* value = hash_map_iter_get_value(piter);
        blosc2_schunk* schunk = value->f_mem.schunk;

        uint8_t* concat = NULL;
        rc = s_escape_key_and_add_extension(key, schunk, &concat, NULL);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not allocate memory to set extension to key");
            break;
        }

        uint8_t* frame_buffer = NULL;
        bool needs_free = false;
        int64_t frame_len = blosc2_schunk_to_buffer(schunk, &frame_buffer, &needs_free);
        if (frame_len < 0) {
            BLOSC_TRACE_ERROR("Could not convert schunk to cframe");
            rc = (int)frame_len;
            free(concat);
            break;
        }
        ok = ziputils_writer_add_entry(za, concat, frame_buffer, (size_t)frame_len);
        if (needs_free) free(frame_buffer);
        free(concat);
        if (!ok) {
            BLOSC_TRACE_ERROR("Could not add cframe to zip archive");
            rc = BLOSC2_ERROR_WRITE_BUFFER;
            break;
        }
    }

    return rc;
}

static int s_to_b2z_from_sparse(dict_store *ds, const uint8_t* destination_urlpath) {
    assert(ds != NULL && destination_urlpath != NULL);

    zip_archive *za = ziputils_archive_new();
    if (za == NULL) {
        BLOSC_TRACE_ERROR("Could allocate memory for zip archive");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    if(!ziputils_writer_init_file(za, destination_urlpath)) {
        ziputils_archive_free(za);
        BLOSC_TRACE_ERROR("Could not initialize zip writer");
        return BLOSC2_ERROR_FILE_OPEN;
    }

    int error_code = s_zip_write_all_pairs(ds, za);

    if (error_code == 0) {
        if (!ziputils_writer_finalize_file(za)) {
            BLOSC_TRACE_ERROR("Could not finalize zip archive");
            error_code = BLOSC2_ERROR_FILE_WRITE;
        }
    }
    ziputils_writer_end(za);
    ziputils_archive_free(za);
    return error_code;
}

static int s_to_b2z_from_contiguous(const dict_store* dstore, const uint8_t* destination_urlpath) {
    assert(dstore != NULL);
    assert(destination_urlpath != NULL);

    const char* destination = (const char*)destination_urlpath;
    char* tmp_file_path = NULL;
    int fd = fs_create_tmp_file(destination, &tmp_file_path);
    if (fd < 0) {
        BLOSC_TRACE_ERROR("Could not create a temporal file to dump the contiguous DictStore");
        return fd;
    }
    CLOSE(fd);

    int error_code = BLOSC2_ERROR_SUCCESS;
    FILE* f = fopen(tmp_file_path, "wb");
    if (f == NULL) {
        BLOSC_TRACE_ERROR("Could not open file located at %s", tmp_file_path);
        error_code = BLOSC2_ERROR_FILE_OPEN;
        goto cleanup;
    }

    const uint8_t* buffer = dstore->store_storage.urlpath;
    size_t buffer_size = dstore->buffer_size;
    if (fwrite(buffer, 1, buffer_size, f) != buffer_size) {
        BLOSC_TRACE_ERROR("Could not write buffer to file at %s", tmp_file_path);
        fclose(f);
        error_code = BLOSC2_ERROR_FILE_WRITE;
        goto cleanup;
    }
    if (fclose(f) != 0) {
        BLOSC_TRACE_ERROR("Could not close file at %s", tmp_file_path);
        error_code = BLOSC2_ERROR_FILE_WRITE;
        goto cleanup;
    }

    // Make sure the new archive is on disk before replacing the destination
    error_code = fs_sync_file(tmp_file_path);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("Could not synchronize the temporal archive");
        goto cleanup;
    }

    error_code = fs_atomic_file_rename(tmp_file_path, destination);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("Could not atomically rename file from %s to %s", tmp_file_path, destination);
        goto cleanup;
    }

cleanup:
    if (error_code < 0) {
        blosc2_remove_urlpath(tmp_file_path);
    }
    free(tmp_file_path);
    return error_code;
}

static int s_to_b2d_from_sparse(dict_store *ds, const uint8_t* destination_urlpath) {
    assert(ds != NULL && destination_urlpath != NULL);

    int rc = BLOSC2_ERROR_SUCCESS;
    hash_map_iter iter = {0};
    hash_map_iter* piter= &iter;
    hash_map_iter_init(piter, &ds->map);

    while (hash_map_iter_next(piter)) {
        const uint8_t* key = hash_map_iter_get_key(piter);
        b2_ds_value* value = hash_map_iter_get_value(piter);
        blosc2_schunk* schunk = value->f_mem.schunk;

        uint8_t* key_with_extension = NULL;
        rc = s_escape_key_and_add_extension(key, schunk, &key_with_extension, NULL);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not add extension to key");
            break;
        }

        char* full_path = NULL;
        rc = fs_path_join((const char*)destination_urlpath, (const char*)key_with_extension, &full_path);
        free(key_with_extension);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not build destination path");
            break;
        }
        rc = fs_create_dir_recursive((const char*)full_path);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not create directory at %s", (const char*)full_path);
            free(full_path);
            break;
        }
        if (blosc2_schunk_to_file(schunk, (const char*)full_path) < 0) {
            BLOSC_TRACE_ERROR("Could not write schunk to %s", (const char*)full_path);
            free(full_path);
            rc = BLOSC2_ERROR_FILE_WRITE;
            break;
        }
        free(full_path);
    }
    if (rc == 0) {
        rc = s_persist_embed_store(ds->store_storage.estore, destination_urlpath);
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("There was an error creating a b2d from memory");
        if (fs_file_exists((const char*)destination_urlpath) == BLOSC2_ERROR_SUCCESS) {
            fs_remove_dir_recursive((const char*)destination_urlpath);
        }
    }
    return rc;
}

static int s_to_b2d_from_contiguous(dict_store* ds, const uint8_t* destination_urlpath) {
    assert(ds != NULL);
    assert(destination_urlpath != NULL);

    // A MEMORY_CONTIGUOUS store keeps the b2z image in memory: ds->map holds one
    // entry per key and the inner EmbedStore travels as its own entry. Write every
    // map entry as a file and persist the EmbedStore separately (exactly like
    // s_to_b2d_from_sparse()), so a key never lands in both the files and embed.b2e.
    //
    // Everything is staged in a temporary directory next to the destination and
    // renamed into place at the end, so a failed dump never leaves a partial b2d.
    // fs_create_dir_recursive() only creates the parents, which is exactly what the
    // staging directory needs to exist.
    int rc = fs_create_dir_recursive((const char*)destination_urlpath);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create the parent directory of %s", (const char*)destination_urlpath);
        return rc;
    }

    char* tmp_dir_path = NULL;
    rc = fs_create_tmp_dir_alongside((const char*)destination_urlpath, &tmp_dir_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create a temporal directory to dump the contiguous DictStore");
        return rc;
    }
    bool renamed = false;

    hash_map_iter iter = {0};
    hash_map_iter_init(&iter, &ds->map);
    while (hash_map_iter_next(&iter)) {
        const uint8_t* key = hash_map_iter_get_key(&iter);
        b2_ds_value* value = hash_map_iter_get_value(&iter);

        blosc2_store_value item = {0};
        rc = s_get_mem_contiguous(ds, value, &item);
        if (rc < 0) {
            break;
        }

        uint8_t* key_with_extension = NULL;
        rc = s_escape_key_and_add_extension(key, item.schunk, &key_with_extension, NULL);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not add extension to key");
            blosc2_store_value_free(&item);
            break;
        }

        char* full_path = NULL;
        rc = fs_path_join(tmp_dir_path, (const char*)key_with_extension, &full_path);
        free(key_with_extension);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not build destination path");
            blosc2_store_value_free(&item);
            break;
        }
        rc = fs_create_dir_recursive((const char*)full_path);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not create directory at %s", (const char*)full_path);
            free(full_path);
            blosc2_store_value_free(&item);
            break;
        }
        if (blosc2_schunk_to_file(item.schunk, (const char*)full_path) < 0) {
            BLOSC_TRACE_ERROR("Could not write schunk to %s", (const char*)full_path);
            free(full_path);
            blosc2_store_value_free(&item);
            rc = BLOSC2_ERROR_FILE_WRITE;
            break;
        }
        free(full_path);
        blosc2_store_value_free(&item);
    }

    if (rc == 0) {
        rc = s_persist_embed_store(ds->store_storage.estore, (const uint8_t*)tmp_dir_path);
    }

    if (rc == 0) {
        // Atomically move the staged directory into place. The destination was
        // checked to be absent by blosc2_dict_store_to_b2d().
        rc = fs_atomic_file_rename(tmp_dir_path, (const char*)destination_urlpath);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not atomically rename %s to %s", tmp_dir_path, (const char*)destination_urlpath);
        } else {
            renamed = true;
            // Make sure the rename is durable before reporting success
            (void)fs_sync_parent_dir((const char*)destination_urlpath);
        }
    }

    if (!renamed) {
        BLOSC_TRACE_ERROR("There was an error creating a b2d from a contiguous DictStore");
        fs_remove_dir_recursive(tmp_dir_path);
    }
    free(tmp_dir_path);
    return rc;
}

static int s_remove_b2x(dict_store* ds, const uint8_t* key) {
    assert(ds != NULL && key != NULL);
    assert(ds->store_storage.mode != BLOSC2_STORE_OPEN_MODE_RDONLY);
    assert(ds->store_storage.storage_type == BLOSC2_STORE_B2Z || ds->store_storage.storage_type == BLOSC2_STORE_B2D);

    b2_ds_value* value = hash_map_get(&ds->map, key);
    if (value == NULL) {
        // The key was not found, so there is nothing to remove
        return BLOSC2_ERROR_SUCCESS;
    }

    int error_code = b2_store_persistence_remove_file(&ds->store_storage, value->f_dir.localpath);
    if (error_code == BLOSC2_ERROR_SUCCESS) {
        // Only drop the in-memory entry once the file is gone, so that a failed
        // removal leaves both the index and the filesystem consistent. This also
        // frees the value (and its localpath) through the hash_map's free_value
        // callback.
        hash_map_remove(&ds->map, key);
    }
    return error_code;
}

static int s_try_set_value_in_embed(blosc2_embed_store* estore, int64_t threshold, const uint8_t* key, blosc2_store_value* value) {
    assert(estore != NULL);
    assert(value != NULL);
    // Threshold may be <= 0. In that case, we are wasting time

    switch (value->tag) {
    case BLOSC2_STORE_VALUE_SCHUNK:{
        blosc2_schunk* schunk = value->schunk;
        int64_t nbytes = schunk->nbytes;
        if (nbytes < threshold) {
            break;
        }
        return EMBED_NOT_INSERTED;
    }
    case BLOSC2_STORE_VALUE_REMOTE:{
        // It is always inserted
        break;
    }
    default:
        BLOSC_TRACE_ERROR("An unexpected tag was found on value");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int rc = priv_embed_store_upsert(estore, key, value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("There was an error while inserting SChunk to DictStore's inner EmbedStore with key '%s'", (const char*)key);
        return rc;
    }
    return EMBED_INSERTED;
}

static int s_ensure_meta_in_estore(blosc2_embed_store* estore, const char* name) {
    assert(estore != NULL);

    int rc = blosc2_meta_exists(estore->schunk, name);
    if (rc >= 0) return BLOSC2_ERROR_SUCCESS;
    if (rc != BLOSC2_ERROR_NOT_FOUND) return rc;

    uint8_t* content = NULL;
    size_t content_len = 0;
    rc = msgpack_container_serialize_version(B2DICT_DEFAULT_VERSION, &content, &content_len);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not serialize version for the inner EmbedStore");
        return rc;
    }
    // blosc2_meta_add() returns the new metalayer index (>= 0) on success, so it must not be
    // propagated as a status code; and the caller still owns `content` (meta_add copies it).
    rc = blosc2_meta_add(estore->schunk, name, content, (int32_t)content_len);
    free(content);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not insert the new metalayer '%s' into the inner EmbedStore", name);
        return rc;
    }
    assert(blosc2_meta_exists(estore->schunk, name) >= 0);
    return BLOSC2_ERROR_SUCCESS;
}

static int s_dict_store_open_entry(void* ctx, b2_store_disk_entry* entry) {
    dict_store* ds = ctx;
    assert(ds != NULL && entry != NULL && entry->filename != NULL);

    uint8_t* key = NULL;
    int rc = string_duplicate(entry->filename, &key);
    if (rc < 0) {
        free(entry->filename);
        entry->filename = NULL;
        return rc;
    }
    rc = s_get_key_from_disk_inplace(key);
    if (rc < 0) {
        free(key);
        free(entry->filename);
        entry->filename = NULL;
        return rc;
    }

    b2_ds_value value = {0};
    bool zip_readonly = entry->offset >= 0;
    if (zip_readonly) {
        value.f_zip.offset = entry->offset;
        value.f_zip.length = entry->length;
    } else {
        value.f_dir.localpath = entry->filename;
    }

    bool needs_free = false;
    if (key[0] == '\0' || hash_map_contains_key(&ds->map, key)) {
        BLOSC_TRACE_ERROR("Empty or duplicate DictStore member key");
        rc = BLOSC2_ERROR_DATA;
    } else {
        rc = hash_map_put(&ds->map, key, &value, &needs_free);
    }
    if (rc < 0) {
        /* The insertion failed, so nothing took ownership of the member name. */
        free(key);
        free(entry->filename);
        entry->filename = NULL;
        return rc;
    }
    if (needs_free) free(key);
    if (zip_readonly) free(entry->filename);
    entry->filename = NULL;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_dict_store_abort_new(dict_store* ds, bool caller_owns_estore, int error) {
    if (ds->store_storage.storage_type == BLOSC2_STORE_B2D &&
        ds->store_storage.urlpath != NULL) {
        (void)fs_remove_dir_recursive((const char*)ds->store_storage.urlpath);
    }

    blosc2_store_vlmeta_free(ds->vlmeta);
    ds->vlmeta = NULL;
    blosc2_embed_store* recovered = NULL;
    (void)b2_store_persistence_abort(&ds->store_storage,
                                 caller_owns_estore ? &recovered : NULL);
    hash_map_free_struct(&ds->map);
    free(ds);
    return error;
}

static int s_dict_store_save_vlmeta(dict_store* ds) {
    assert(ds != NULL);
    if (ds->store_storage.estore == NULL ||
        ds->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
        ds->vlmeta_state == B2_DS_VLMETA_UNLOADED) {
        return BLOSC2_ERROR_SUCCESS;
    }
    int rc = b2_store_vlmeta_save(ds->store_storage.estore, b2dict_vlmeta, ds->vlmeta);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not persist the DictStore metadata");
    }
    return rc;
}

static int s_dict_store_init_vlmeta(dict_store* ds) {
    assert(ds != NULL);
    if (ds->store_storage.estore == NULL) return BLOSC2_ERROR_SUCCESS;
    /* Only discover the entry here; the getter materializes it on demand. */
    int rc = blosc2_vlmeta_exists(ds->store_storage.estore->schunk, b2dict_vlmeta);
    if (rc == BLOSC2_ERROR_NOT_FOUND) {
        ds->vlmeta_state = B2_DS_VLMETA_ABSENT;
        return BLOSC2_ERROR_SUCCESS;
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not discover the DictStore metadata");
        return rc;
    }
    ds->vlmeta_state = B2_DS_VLMETA_UNLOADED;
    return BLOSC2_ERROR_SUCCESS;
}

/* == END Static functions (and some constants) == */

int blosc2_dict_store_new(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_embed_store* estore, int64_t threshold) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("blosc2_dict_store pointer cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *dstore = NULL;
    if (estore != NULL && (estore->schunk == NULL || estore->schunk->storage == NULL ||
                           !estore->schunk->storage->contiguous)) {
        BLOSC_TRACE_ERROR("DictStore requires a contiguous EmbedStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    b2_storage_type storage_type = BLOSC2_STORE_SPARSE;
    blosc2_store_open_mode open_mode = BLOSC2_STORE_OPEN_MODE_RDWR;
    dict_store* ds = NULL;
    int rc = s_dict_store_alloc(&ds, urlpath != NULL ? s_b2_ds_value_free_dir : NULL);
    if (rc < 0) return rc;

    if (urlpath == NULL) {
        ds->store_storage.storage_type = storage_type;
        ds->store_storage.mode = open_mode;
        ds->store_storage.threshold = threshold;
        if (estore != NULL) {
            rc = s_ensure_meta_in_estore(estore, b2dict_meta);
            if (rc < 0) {
                blosc2_dict_store_free(ds);
                return rc;
            }
            ds->store_storage.estore = estore;
        } else {
            rc = s_estore_new(ds);
            if (rc < 0) {
                blosc2_dict_store_free(ds);
                return rc;
            }
        }
        rc = s_dict_store_init_vlmeta(ds);
        if (rc < 0) {
            return s_dict_store_abort_new(ds, estore != NULL, rc);
        }
        *dstore = ds;
        return BLOSC2_ERROR_SUCCESS;
    }

    if (urlpath[0] == '\0' ||
        (!string_has_extension(urlpath, b2z_extension) &&
         !string_has_extension(urlpath, b2d_extension)) ||
        fs_file_exists((const char*)urlpath) == BLOSC2_ERROR_SUCCESS) {
        blosc2_dict_store_free(ds);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    storage_type = s_get_storage_type_from_extension(urlpath);
    if ((int)storage_type == -1) {
        blosc2_dict_store_free(ds);
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    rc = b2_store_persistence_init(&ds->store_storage, storage_type, open_mode,
                               urlpath, estore, threshold);
    if (rc < 0) {
        blosc2_dict_store_free(ds);
        return rc;
    }

    if (storage_type == BLOSC2_STORE_B2Z) {
        rc = fs_create_tmp_dir((char**)&ds->store_storage.tmpdir);
    } else {
        rc = fs_mkdir((const char*)urlpath);
    }
    if (rc < 0) {
        return s_dict_store_abort_new(ds, estore != NULL, rc);
    }
    rc = s_ensure_meta_in_estore(ds->store_storage.estore, b2dict_meta);
    if (rc < 0) {
        return s_dict_store_abort_new(ds, estore != NULL, rc);
    }
    rc = s_dict_store_init_vlmeta(ds);
    if (rc < 0) {
        return s_dict_store_abort_new(ds, estore != NULL, rc);
    }

    *dstore = ds;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_dict_store_open(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_store_open_mode open_mode) {
    blosc2_io io = blosc2_get_blosc2_io_defaults();
    return blosc2_dict_store_open_udio(dstore, urlpath, open_mode, &io);
}

int blosc2_dict_store_open_udio(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_store_open_mode mode, blosc2_io* io) {
    if (dstore == NULL || urlpath == NULL || io == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *dstore = NULL;
    if (urlpath[0] == '\0') {
        BLOSC_TRACE_ERROR("urlpath must be different from the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (mode != BLOSC2_STORE_OPEN_MODE_RDONLY &&
        mode != BLOSC2_STORE_OPEN_MODE_WRONLY &&
        mode != BLOSC2_STORE_OPEN_MODE_RDWR) {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    b2_storage_type storage_type = s_get_storage_type_from_extension(urlpath);
    if ((int)storage_type == -1) { // error
        BLOSC_TRACE_ERROR("Could not infer the storage type from the urlpath's extension");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    blosc2_dict_store* tmp_dstore = NULL;
    cb_free_value callback = (storage_type == BLOSC2_STORE_B2Z &&
                              mode == BLOSC2_STORE_OPEN_MODE_RDONLY)
                             ? NULL : s_b2_ds_value_free_dir;
    int rc = s_dict_store_alloc(&tmp_dstore, callback);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not allocate DictStore");
        return rc;
    }
    rc = b2_store_persistence_open(&tmp_dstore->store_storage, storage_type, urlpath,
                               mode, io, s_dict_store_open_entry, tmp_dstore);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not open %s", (const char*)urlpath);
        b2_store_persistence_destroy(&tmp_dstore->store_storage);
        blosc2_dict_store_free(tmp_dstore);
        return rc;
    }
    if (mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        rc = s_ensure_meta_in_estore(tmp_dstore->store_storage.estore, b2dict_meta);
        if (rc < 0) {
            (void)b2_store_persistence_abort(&tmp_dstore->store_storage, NULL);
            hash_map_free_struct(&tmp_dstore->map);
            free(tmp_dstore);
            return rc;
        }
    }
    rc = s_dict_store_init_vlmeta(tmp_dstore);
    if (rc < 0) {
        b2_store_persistence_destroy(&tmp_dstore->store_storage);
        blosc2_dict_store_free(tmp_dstore);
        return rc;
    }
    *dstore = tmp_dstore;

    return rc;
}

int blosc2_dict_store_close(blosc2_dict_store *dstore) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("blosc2_dict_store pointer must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->closed) return BLOSC2_ERROR_SUCCESS;

    int rc = s_dict_store_save_vlmeta(dstore);
    if (rc < 0) return rc;

    switch (dstore->store_storage.storage_type) {
        case BLOSC2_STORE_CONTIGUOUS:
        case BLOSC2_STORE_SPARSE: {
            break;
        }
        case BLOSC2_STORE_B2Z:
        case BLOSC2_STORE_B2D: {
            rc = b2_store_persistence_flush(&dstore->store_storage);
            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not flush disk-backed DictStore");
            }
            break;
        }
        default: {
            BLOSC_TRACE_ERROR("DictStore storage is not initialized");
            return BLOSC2_ERROR_INVALID_PARAM;
        }
    }
    if (rc == BLOSC2_ERROR_SUCCESS) dstore->closed = true;
    return rc;
}

void blosc2_dict_store_free(blosc2_dict_store* dstore) {
    if (dstore == NULL) return;
    blosc2_store_vlmeta_free(dstore->vlmeta);
    hash_map_free_struct(&dstore->map);
    if (dstore->store_storage.storage_type == BLOSC2_STORE_CONTIGUOUS) {
        dstore->store_storage.urlpath = NULL; // Borrowed from the caller.
    }
    b2_store_persistence_destroy(&dstore->store_storage);
    free(dstore);
}

int blosc2_dict_store_member_window(blosc2_dict_store* dstore, const uint8_t* key,
                                    int64_t* offset, size_t* length) {
    if (offset != NULL) *offset = 0;
    if (length != NULL) *length = 0;
    if (dstore == NULL || key == NULL || offset == NULL || length == NULL) {
        BLOSC_TRACE_ERROR("Arguments must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (key[0] == '\0') {
        BLOSC_TRACE_ERROR("Member key cannot be empty");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (dstore->store_storage.storage_type != BLOSC2_STORE_B2Z ||
        dstore->store_storage.mode != BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("member_window requires a B2Z DictStore opened in RDONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (blosc2_embed_store_contains_key(dstore->store_storage.estore, key)) {
        BLOSC_TRACE_ERROR("Embedded values do not have an independent ZIP member window");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    const b2_ds_value* value = hash_map_get(&dstore->map, key);
    if (value == NULL) {
        BLOSC_TRACE_ERROR("The key '%s' does not exist", (const char*)key);
        return BLOSC2_ERROR_NOT_FOUND;
    }
    *offset = value->f_zip.offset;
    *length = value->f_zip.length;
    return BLOSC2_ERROR_SUCCESS;
}

size_t blosc2_dict_store_get_length(const blosc2_dict_store *dstore) {
    assert(dstore != NULL);
    return dstore->map.length + blosc2_embed_store_get_length(dstore->store_storage.estore);
}

blosc2_store_open_mode blosc2_dict_store_get_open_mode(const blosc2_dict_store *dstore) {
    assert(dstore != NULL);
    return dstore->store_storage.mode;
}

bool blosc2_dict_store_contains_key(const blosc2_dict_store* dstore, const uint8_t* key) {
    if (dstore == NULL || key == NULL) return false;
    return blosc2_embed_store_contains_key(dstore->store_storage.estore, key) || hash_map_contains_key(&dstore->map, key);
}

int blosc2_dict_store_to_b2z(blosc2_dict_store *dstore, const uint8_t* destination_urlpath) {
    if (dstore == NULL || destination_urlpath == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (!string_has_extension(destination_urlpath, (const uint8_t*)"b2z")) {
        BLOSC_TRACE_ERROR("destination_urlpath does not contain b2z as an extension");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    int rc = s_dict_store_save_vlmeta(dstore);
    if (rc < 0) return rc;
    if (dstore->store_storage.storage_type == BLOSC2_STORE_B2D) {
        return b2_store_persistence_to_b2z(&dstore->store_storage, destination_urlpath);
    }
    if (fs_file_exists((const char*)destination_urlpath) == 0) {
        BLOSC_TRACE_ERROR("%s already exists in the filesystem, aborting...", (const char*)destination_urlpath);
        return BLOSC2_ERROR_FILE_WRITE;
    }

    int error_code = BLOSC2_ERROR_SUCCESS;
    switch (dstore->store_storage.storage_type) {
        case BLOSC2_STORE_SPARSE: {
            error_code = s_to_b2z_from_sparse(dstore, destination_urlpath);
            break;
        }
        case BLOSC2_STORE_CONTIGUOUS:{
            error_code = s_to_b2z_from_contiguous(dstore, destination_urlpath);
            break;
        }
        case BLOSC2_STORE_B2Z: {
            BLOSC_TRACE_ERROR("Cannot make a to_b2z from a b2z");
            return BLOSC2_ERROR_FAILURE;
        }
        case BLOSC2_STORE_B2D: {
            return BLOSC2_ERROR_INVALID_PARAM;
        }
        default:
            BLOSC_TRACE_ERROR("Unexpected storage type found");
            error_code = BLOSC2_ERROR_INVALID_PARAM;
    }

    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not dump to b2z");
    }
    return error_code;
}

int blosc2_dict_store_to_b2d(blosc2_dict_store *dstore, const uint8_t* destination_urlpath) {
    if (dstore == NULL || destination_urlpath == NULL) {
        BLOSC_TRACE_ERROR("Every parameter must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (!string_has_extension(destination_urlpath, b2d_extension)) {
        BLOSC_TRACE_ERROR("destination_urlpath does not contain b2d as an extension");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    int rc = s_dict_store_save_vlmeta(dstore);
    if (rc < 0) return rc;
    if (dstore->store_storage.storage_type == BLOSC2_STORE_B2Z) {
        return b2_store_persistence_to_b2d(&dstore->store_storage, destination_urlpath);
    }
    if (fs_file_exists((const char*)destination_urlpath) == 0) {
        BLOSC_TRACE_ERROR("%s already exists in the filesystem, aborting...", (const char*)destination_urlpath);
        return BLOSC2_ERROR_FILE_WRITE;
    }
    if (dstore->store_storage.storage_type == BLOSC2_STORE_SPARSE) {
        /* Sparse stores write directly into the destination, including when
           metadata-only. Contiguous stores publish a staging directory by
           rename, so their destination must remain absent (required by Windows). */
        rc = fs_create_dir_recursive((const char*)destination_urlpath);
        if (rc == 0) rc = fs_mkdir((const char*)destination_urlpath);
        if (rc < 0) return rc;
    }
    int error_code = BLOSC2_ERROR_SUCCESS;
    switch (dstore->store_storage.storage_type) {
        case BLOSC2_STORE_SPARSE: {
            error_code = s_to_b2d_from_sparse(dstore, destination_urlpath);
            break;
        }
        case BLOSC2_STORE_CONTIGUOUS: {
            error_code = s_to_b2d_from_contiguous(dstore, destination_urlpath);
            break;
        }
        case BLOSC2_STORE_B2Z: {
            return BLOSC2_ERROR_INVALID_PARAM;
        }
        case BLOSC2_STORE_B2D: {
            error_code = BLOSC2_ERROR_FAILURE;
            BLOSC_TRACE_ERROR("Cannot make a to_b2d from a b2d");
            break;
        }
        default:
            BLOSC_TRACE_ERROR("Unexpected storage_type found");
            error_code = BLOSC2_ERROR_INVALID_PARAM;
    }

    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not dump to b2d");
    }
    return error_code;
}

int blosc2_dict_store_to_buffer(blosc2_dict_store *dstore, void** pbuffer, size_t* psize) {
    if (dstore == NULL || pbuffer == NULL || psize == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->store_storage.storage_type == BLOSC2_STORE_B2D || dstore->store_storage.storage_type == BLOSC2_STORE_B2Z || dstore->store_storage.storage_type == BLOSC2_STORE_CONTIGUOUS) {
        BLOSC_TRACE_ERROR("This function is only supported for B2_DS_MEMORY storage type");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *pbuffer = NULL;
    *psize = 0;

    zip_archive *za = ziputils_archive_new();
    if (za == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate memory for zip_archive");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    if (!ziputils_writer_init_heap(za)) {
        BLOSC_TRACE_ERROR("Could not init zip heap writer");
        ziputils_archive_free(za);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }

    int error_code = s_dict_store_save_vlmeta(dstore);
    if (error_code < 0) {
        ziputils_writer_end(za);
        ziputils_archive_free(za);
        return error_code;
    }
    error_code = s_zip_write_all_pairs(dstore, za);

    if (error_code == BLOSC2_ERROR_SUCCESS) {
        if (!ziputils_writer_finalize_heap(za, pbuffer, psize)) {
            BLOSC_TRACE_ERROR("Could not finalize zip archive");
            error_code = BLOSC2_ERROR_MEMORY_ALLOC;
        }
    }

    ziputils_writer_end(za);
    ziputils_archive_free(za);
    return error_code;
}

int blosc2_dict_store_from_buffer(blosc2_dict_store** dstore, void* buffer, size_t size) {
    if (dstore == NULL || buffer == NULL) {
        BLOSC_TRACE_ERROR("Cannot pass NULL arguments to this function");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (size == 0) {
        BLOSC_TRACE_ERROR("Size must be greater than 0");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *dstore = NULL;
    dict_store *ds = NULL;
    int rc = s_dict_store_alloc(&ds, NULL);
    if (rc < 0) return rc;
    ds->buffer_size = size;
    rc = b2_store_open_buffer(&ds->store_storage, buffer, size, s_dict_store_open_entry, ds, false);
    if (rc == 0) rc = s_dict_store_init_vlmeta(ds);
    if (rc < 0) blosc2_dict_store_free(ds);
    else *dstore = ds;
    return rc;
}

int blosc2_dict_store_get(const blosc2_dict_store* dstore, const uint8_t* key, blosc2_store_value* item) {
    if (dstore == NULL || key == NULL || item == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->store_storage.mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        BLOSC_TRACE_ERROR("Cannot access items in WRONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *item = (blosc2_store_value){0};

    int error_code = BLOSC2_ERROR_SUCCESS;


    // EmbedStore
    error_code = blosc2_embed_store_get(dstore->store_storage.estore, key, item);
    if (error_code == BLOSC2_ERROR_SUCCESS) {
        return BLOSC2_ERROR_SUCCESS;
    }
    if (error_code != BLOSC2_ERROR_NOT_FOUND && error_code < 0) {
        BLOSC_TRACE_ERROR("Element could not be retrieved from EmbedStore");
        return error_code;
    }
    // The element was not found.
    // EmbedStore END

    b2_ds_value* value = hash_map_get(&dstore->map, key);

    if (value == NULL) {
        return BLOSC2_ERROR_NOT_FOUND;
    }

    error_code = s_get_from_value(dstore, value, item);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not retrieve schunk with key: %s", (const char*)key);
    }
    return error_code;
}

int blosc2_dict_store_set( blosc2_dict_store* ds, const uint8_t* key, blosc2_store_value* value ) {
    if (value == NULL || ds == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (ds->closed || ds->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot write to a closed or read-only DictStore");
        return BLOSC2_ERROR_FAILURE;
    }
    if (value->tag == BLOSC2_STORE_VALUE_SCHUNK && value->schunk == NULL) {
        BLOSC_TRACE_ERROR("Cannot store a NULL SChunk");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (key[0] == '\0') {
        BLOSC_TRACE_ERROR("key cannot be equal to the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int error_code = BLOSC2_ERROR_SUCCESS;

    // EmbedStore
    error_code = s_try_set_value_in_embed(ds->store_storage.estore, ds->store_storage.threshold, key, value);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("The element was suitable for insertion, but it couldn't be inserted");
        return error_code;
    }
    if (error_code == EMBED_INSERTED) {
        // The EmbedStore owns the key now: drop any stale copy from the map
        // (or its backing file) so the key lives in a single level.
        switch (ds->store_storage.storage_type) {
            case BLOSC2_STORE_SPARSE:
                hash_map_remove(&ds->map, key);
                error_code = BLOSC2_ERROR_SUCCESS;
                break;
            case BLOSC2_STORE_B2Z:
            case BLOSC2_STORE_B2D:
                error_code = s_remove_b2x(ds, key);
                if (error_code < 0 && blosc2_embed_store_remove(ds->store_storage.estore, key) < 0)
                    BLOSC_TRACE_ERROR("Could not roll back embedded DictStore snapshot");
                break;
            default:
                error_code = BLOSC2_ERROR_SUCCESS;
                break;
        }
        return error_code;
    }
    // EMBED_NOT_INSERTED
    if (value->tag == BLOSC2_STORE_VALUE_REMOTE) {
        BLOSC_TRACE_ERROR("Cannot estore remote value if no EmbedStore was created for this DictStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    // EmbedStore END

    blosc2_schunk* container = value->schunk;
    // Try insert it in the DictStore
    switch (ds->store_storage.storage_type) {
        case BLOSC2_STORE_SPARSE: {
            b2_ds_value v = {0};
            v.f_mem.schunk = value->schunk;
            error_code = hash_map_set(&ds->map, key, &v);
            if (error_code == 0 && blosc2_embed_store_contains_key(ds->store_storage.estore, key))
                error_code = blosc2_embed_store_remove(ds->store_storage.estore, key);
            break;
        }
        case BLOSC2_STORE_B2Z:
        case BLOSC2_STORE_B2D: {
            error_code = s_set_b2x(ds, key, container);
            if (error_code != 0) {
                BLOSC_TRACE_ERROR("Could not set schunk with key: %s", (const char*)key);
            }
            break;
        }
        default: error_code = BLOSC2_ERROR_INVALID_PARAM;
    }

    return error_code;
}

int64_t blosc2_dict_store_get_threshold(const blosc2_dict_store* dstore) {
    assert(dstore != NULL);
    return dstore->store_storage.threshold;
}

int blosc2_dict_store_set_threshold(blosc2_dict_store* dstore, int64_t threshold) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("dstore cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    // Threshold can be <= 0, in that case, it is assumed that the user does not want to use the EmbedStore anymore.
    dstore->store_storage.threshold = threshold;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_dict_store_remove( blosc2_dict_store* ds, const uint8_t* key ) {
    if (ds == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (ds->closed || ds->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot remove elements from a closed or read-only DictStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int error_code = BLOSC2_ERROR_SUCCESS;

    // EmbedStore
    if (blosc2_embed_store_contains_key(ds->store_storage.estore, key)) {
        error_code = blosc2_embed_store_remove(ds->store_storage.estore, key);
        if (error_code < 0) {
            BLOSC_TRACE_ERROR("Item was found in the DictStore's inner EmbedStore, but could not be removed");
        }
        return error_code;
    }
    // EmbedStore END

    switch (ds->store_storage.storage_type) {
    case BLOSC2_STORE_B2Z:
    case BLOSC2_STORE_B2D:
        error_code = s_remove_b2x(ds, key);
        if (error_code < 0) {
            BLOSC_TRACE_ERROR("Could not remove element with key  %s", (const char*)key);
        }
        break;
    case BLOSC2_STORE_SPARSE:
        // This returns true if deleted, false if not. It cannot fail in MEMORY_SPARSE
        hash_map_remove(&ds->map, key);
        break;
    default:
        BLOSC_TRACE_ERROR("Invalid storage_type detected");
        error_code = BLOSC2_ERROR_INVALID_PARAM;
    }

    return error_code;
}

/* Store metadata API */
int blosc2_dict_store_set_vlmeta(blosc2_dict_store* dstore, blosc2_store_vlmeta* vlmeta) {
    if (dstore == NULL || vlmeta == NULL) {
        BLOSC_TRACE_ERROR("Arguments must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->closed ||
        dstore->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot set DictStore metadata in this mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (dstore->vlmeta == vlmeta) return BLOSC2_ERROR_SUCCESS;

    /* Ownership transfers only on success: checks above already passed. */
    blosc2_store_vlmeta_free(dstore->vlmeta);
    dstore->vlmeta = vlmeta;
    dstore->vlmeta_state = B2_DS_VLMETA_LOADED;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_dict_store_get_vlmeta(blosc2_dict_store* dstore, blosc2_store_vlmeta** vlmeta) {
    if (vlmeta != NULL) *vlmeta = NULL;
    if (dstore == NULL || vlmeta == NULL) {
        BLOSC_TRACE_ERROR("DictStore and metadata output must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->vlmeta_state == B2_DS_VLMETA_UNLOADED) {
        blosc2_store_vlmeta* loaded = NULL;
        int rc = b2_store_vlmeta_load(dstore->store_storage.estore, b2dict_vlmeta, &loaded);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not load the DictStore metadata");
            return rc;
        }
        dstore->vlmeta = loaded;
        dstore->vlmeta_state = loaded != NULL ? B2_DS_VLMETA_LOADED : B2_DS_VLMETA_ABSENT;
    }
    *vlmeta = dstore->vlmeta;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_dict_store_delete_vlmeta(blosc2_dict_store* dstore) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("The DictStore cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->closed ||
        dstore->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot delete DictStore metadata in this mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    blosc2_store_vlmeta_free(dstore->vlmeta);
    dstore->vlmeta = NULL;
    dstore->vlmeta_state = B2_DS_VLMETA_ABSENT;
    return BLOSC2_ERROR_SUCCESS;
}

/* Iterator functions */
blosc2_dict_store_iter* blosc2_dict_store_iter_new( blosc2_dict_store *dstore ) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("ds must not be equal to NULL");
        return NULL;
    }

    blosc2_dict_store_iter* iter = calloc(1, sizeof(blosc2_dict_store_iter));
    if (iter == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store_iter");
        return NULL;
    }

    s_dict_store_iter_init(iter, dstore);
    return iter;
}

void blosc2_dict_store_iter_free( blosc2_dict_store_iter* iter ) {
    assert(iter != NULL);
    free(iter);
}

bool blosc2_dict_store_iter_next( blosc2_dict_store_iter *iter ) {
    assert(iter != NULL);
    bool next = false;
    if (iter->state == B2_DS_ITER_EMBED) {
        next = blosc2_embed_store_iter_next(&iter->embed_iter);
        if (!next) {
            iter->state = B2_DS_ITER_DICT;
            memset(&iter->map_iter, 0, sizeof(iter->map_iter));
            hash_map_iter_init(&iter->map_iter, &iter->dstore->map);
            next = hash_map_iter_next(&iter->map_iter);
        }
    } else {
        next = hash_map_iter_next(&iter->map_iter);
    }
    return next;
}

const uint8_t* blosc2_dict_store_iter_get_key( const blosc2_dict_store_iter *iter ) {
    assert(iter != NULL);
    if (iter->state == B2_DS_ITER_EMBED) {
        return blosc2_embed_store_iter_get_key(&iter->embed_iter);
    }
    return hash_map_iter_get_key(&iter->map_iter);
}

int blosc2_dict_store_iter_get_container( const blosc2_dict_store_iter *iter, blosc2_store_value* item ) {
    if (iter == NULL || item == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (iter->dstore->store_storage.mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        BLOSC_TRACE_ERROR("Cannot retrieve container from iterator in WRONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *item = (blosc2_store_value){0};

    int rc = BLOSC2_ERROR_SUCCESS;
    if (iter->state == B2_DS_ITER_EMBED) {
        rc = blosc2_embed_store_iter_get_container(&iter->embed_iter, item);
    } else {
        b2_ds_value* value = hash_map_iter_get_value(&iter->map_iter);
        rc = s_get_from_value(iter->dstore, value, item);
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not retrieve item");
    }
    return rc;
}
