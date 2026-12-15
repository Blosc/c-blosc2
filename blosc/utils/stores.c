/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include <stores.h>
#include "stores.h"

#include <assert.h>
#include <string.h>

#include "filesystem.h"
#include "string_manipulation.h"
#include "ziputils.h"

const uint8_t b2e_name[] = "embed.b2e";
const uint8_t b2e_name_extensionless[] = "embed";
const uint8_t b2nd_extension[] = "b2nd";
const uint8_t schunk_extension[] = "b2f";
const uint8_t b2z_extension[] = "b2z";
const uint8_t b2d_extension[] = "b2d";
const char b2embed[] = "b2embed";
const char b2embed_msgpack_vlmeta[] = "estore_metadata";

void blosc2_store_value_free(blosc2_store_value* value) {
    if (value == NULL || !value->needs_free) {
        return;
    }
    if (value->tag == BLOSC2_STORE_VALUE_SCHUNK) {
        blosc2_schunk_free(value->schunk);
    } else if (value->tag == BLOSC2_STORE_VALUE_REMOTE) {
        free(value->remote.urlbase);
        free(value->remote.path);
    }
    *value = (blosc2_store_value){0};
}

/* == Store Storage API == */

int b2_store_persistence_init(
    b2_store_persistence* storage,
    b2_storage_type type,
    blosc2_store_open_mode mode,
    const uint8_t* urlpath,
    blosc2_embed_store* estore,
    int64_t threshold) {

    assert(storage != NULL);
    assert(type == BLOSC2_STORE_B2Z || type == BLOSC2_STORE_B2D);
    assert(mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
           mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
           mode == BLOSC2_STORE_OPEN_MODE_RDWR);

    assert(urlpath != NULL && urlpath[0] != '\0');
    assert(string_has_extension(urlpath, type == BLOSC2_STORE_B2Z ? b2z_extension : b2d_extension));
    if (estore != NULL && estore->schunk == NULL) {
        BLOSC_TRACE_ERROR("Cannot initialize storage with an invalid EmbedStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    /*
     * init() expects a fresh storage object. Reset it before acquiring
     * resources so that a failed urlpath copy leaves it safely destroyable.
     */
    *storage = (b2_store_persistence){0};
    int rc = string_duplicate(urlpath, &storage->urlpath);
    if (rc < 0) {
        return rc;
    }

    if (estore == NULL) {
        rc = blosc2_embed_store_new(&storage->estore, NULL,
                                    BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                    BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }
    } else {
        storage->estore = estore;
    }

    storage->threshold = threshold;
    storage->mode = mode;
    storage->storage_type = type;
    return BLOSC2_ERROR_SUCCESS;
}

int b2_store_persistence_set_embed_vlmeta(
    b2_store_persistence* storage,
    const uint8_t* vlmeta_key,
    const uint8_t* content,
    size_t content_size) {

    assert(storage != NULL);
    assert(storage->storage_type == BLOSC2_STORE_B2Z ||
           storage->storage_type == BLOSC2_STORE_B2D);
    assert(storage->estore != NULL);
    assert(vlmeta_key != NULL);
    assert(strcmp((const char*)vlmeta_key, b2embed) != 0);
    assert(strcmp((const char*)vlmeta_key, b2embed_msgpack_vlmeta) != 0);
    assert(content != NULL);
    assert(content_size > 0);

    /* blosc2_vlmeta_{add,update} take an int32_t content length. */
    assert(content_size <= INT32_MAX);

    int rc = blosc2_vlmeta_exists(storage->estore->schunk, (const char*)vlmeta_key);
    if (rc == BLOSC2_ERROR_NOT_FOUND) {
        rc = blosc2_vlmeta_add(storage->estore->schunk, (const char*)vlmeta_key,
                               (uint8_t*)content, (int32_t)content_size, NULL);
    } else if (rc >= 0) {
        rc = blosc2_vlmeta_update(storage->estore->schunk, (const char*)vlmeta_key,
                                  (uint8_t*)content, (int32_t)content_size, NULL);
    }

    return rc < 0 ? rc : BLOSC2_ERROR_SUCCESS;
}

int b2_store_persistence_set_embed_meta(
    b2_store_persistence* storage,
    const uint8_t* meta_key,
    const uint8_t* content,
    size_t content_size) {

    if (storage == NULL || storage->estore == NULL || meta_key == NULL) {
        BLOSC_TRACE_ERROR("Storage, EmbedStore and metalayer name must be non-NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (storage->estore->schunk == NULL) {
        BLOSC_TRACE_ERROR("Cannot add a metalayer to an invalid EmbedStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (meta_key[0] == '\0' || content_size > INT32_MAX ||
        (content_size > 0 && content == NULL)) {
        BLOSC_TRACE_ERROR("Invalid metalayer name or content size");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (strcmp((const char*)meta_key, b2embed) == 0) {
        BLOSC_TRACE_ERROR("The reserved '%s' metalayer cannot be modified", b2embed);
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int rc = blosc2_meta_exists(storage->estore->schunk, (const char*)meta_key);
    if (rc == BLOSC2_ERROR_NOT_FOUND) {
        rc = blosc2_meta_add(storage->estore->schunk, (const char*)meta_key,
                             (uint8_t*)content, (int32_t)content_size);
    } else if (rc >= 0) {
        rc = blosc2_meta_update(storage->estore->schunk, (const char*)meta_key,
                                (uint8_t*)content, (int32_t)content_size);
    }
    return rc < 0 ? rc : BLOSC2_ERROR_SUCCESS;
}

void b2_store_persistence_destroy(b2_store_persistence* storage) {
    if (storage == NULL) return;

    /* A writable mmap may still back embed.b2e in tmpdir. Release it before
       deleting the working directory (required by Windows). */
    if (storage->estore != NULL) blosc2_embed_store_free(storage->estore);
    if (storage->urlpath != NULL) free(storage->urlpath);
    if (storage->tmpdir != NULL) {
        /* Best-effort cleanup, whether or not close() published the archive. */
        (void)fs_remove_dir_recursive((const char*)storage->tmpdir);
        free(storage->tmpdir);
    }

    *storage = (b2_store_persistence){0};
}

int b2_store_persistence_abort(b2_store_persistence* storage, blosc2_embed_store** out_estore) {
    if (out_estore != NULL) *out_estore = NULL;
    if (storage == NULL) return BLOSC2_ERROR_NULL_POINTER;

    int rc = BLOSC2_ERROR_SUCCESS;
    if (storage->tmpdir != NULL) {
        int exists = fs_file_exists((const char*)storage->tmpdir);
        if (exists == BLOSC2_ERROR_SUCCESS) {
            int remove_rc = fs_remove_dir_recursive((const char*)storage->tmpdir);
            if (remove_rc < 0) rc = remove_rc;
        } else if (exists != BLOSC2_ERROR_NOT_FOUND) {
            rc = exists;
        }
    }
    if (storage->storage_type == BLOSC2_STORE_B2D &&
        storage->mode == BLOSC2_STORE_OPEN_MODE_WRONLY &&
        storage->urlpath != NULL) {
        int exists = fs_file_exists((const char*)storage->urlpath);
        if (exists == BLOSC2_ERROR_SUCCESS) {
            int remove_rc = fs_remove_dir_recursive((const char*)storage->urlpath);
            if (rc == BLOSC2_ERROR_SUCCESS && remove_rc < 0) rc = remove_rc;
        } else if (rc == BLOSC2_ERROR_SUCCESS && exists != BLOSC2_ERROR_NOT_FOUND) {
            rc = exists;
        }
    }

    if (out_estore != NULL) {
        *out_estore = storage->estore;
        storage->estore = NULL;
    }
    b2_store_persistence_destroy(storage);
    return rc;
}

int b2_store_persistence_remove_file(const b2_store_persistence* storage, const uint8_t* relative_path) {
    assert(storage != NULL);
    assert(relative_path != NULL);
    assert(relative_path[0] != '\0');
    assert(relative_path[0] != '/' && relative_path[0] != '\\');
    assert(storage->mode != BLOSC2_STORE_OPEN_MODE_RDONLY);
    assert(storage->storage_type == BLOSC2_STORE_B2Z ||
           storage->storage_type == BLOSC2_STORE_B2D);

    const uint8_t* base_path;
    if (storage->storage_type == BLOSC2_STORE_B2Z) {
        assert(storage->tmpdir != NULL);
        base_path = storage->tmpdir;
    } else {
        assert(storage->urlpath != NULL);
        base_path = storage->urlpath;
    }

    char* full_path = NULL;
    int rc = fs_path_join((const char*)base_path, (const char*)relative_path, &full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not build the path for the file to remove");
        return rc;
    }

    rc = fs_file_exists(full_path);
    if (rc == BLOSC2_ERROR_NOT_FOUND) {
        free(full_path);
        return BLOSC2_ERROR_SUCCESS;
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not check whether '%s' exists", full_path);
        free(full_path);
        return rc;
    }

    if (blosc2_remove_urlpath(full_path) != 0) {
        BLOSC_TRACE_ERROR("Could not remove '%s'", full_path);
        rc = BLOSC2_ERROR_FILE_REMOVE;
    } else {
        rc = BLOSC2_ERROR_SUCCESS;
    }

    free(full_path);
    return rc;
}

int b2_store_persistence_write(
    const b2_store_persistence* storage,
    const uint8_t* key,
    const uint8_t* relative_path,
    blosc2_store_value* value,
    b2_store_persistence_write_target* target) {

    assert(storage != NULL);
    assert(storage->estore != NULL);
    assert(key != NULL);
    assert(key[0] != '\0');
    assert(value != NULL);
    assert(target != NULL);
    assert(storage->mode != BLOSC2_STORE_OPEN_MODE_RDONLY);
    assert(storage->storage_type == BLOSC2_STORE_B2Z ||
           storage->storage_type == BLOSC2_STORE_B2D);

    bool store_in_embed = false;
    switch (value->tag) {
    case BLOSC2_STORE_VALUE_SCHUNK:
        assert(value->schunk != NULL);
        /* Match DictStore: smaller chunks are embedded; threshold <= 0 disables it. */
        store_in_embed = value->schunk->nbytes < storage->threshold;
        break;
    case BLOSC2_STORE_VALUE_REMOTE:
        assert(value->remote.urlbase != NULL);
        assert(value->remote.path != NULL);
        store_in_embed = true;
        break;
    default:
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    if (store_in_embed) {
        int rc = blosc2_embed_store_remove(storage->estore, key);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not remove the previous embedded value for key '%s'",
                              (const char*)key);
            return rc;
        }

        rc = blosc2_embed_store_set(storage->estore, key, value);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not store value in the EmbedStore for key '%s'",
                              (const char*)key);
            return rc;
        }
        *target = B2_STORE_WRITE_EMBEDDED;
        return BLOSC2_ERROR_SUCCESS;
    }

    assert(relative_path != NULL);
    assert(relative_path[0] != '\0');
    assert(relative_path[0] != '/' && relative_path[0] != '\\');

    const uint8_t* base_path;
    if (storage->storage_type == BLOSC2_STORE_B2Z) {
        assert(storage->tmpdir != NULL);
        base_path = storage->tmpdir;
    } else {
        assert(storage->urlpath != NULL);
        base_path = storage->urlpath;
    }

    char* full_path = NULL;
    int rc = fs_path_join((const char*)base_path, (const char*)relative_path, &full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not build the path for the value to write");
        return rc;
    }

    /* For hierarchical keys, create any parent directories before writing. */
    rc = fs_create_dir_recursive(full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create parent directories for '%s'", full_path);
        free(full_path);
        return rc;
    }

    rc = fs_atomic_schunk_write(full_path, value->schunk);
    free(full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not write the SChunk for key '%s'", (const char*)key);
        return rc;
    }

    *target = B2_STORE_WRITE_FILE;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_store_storage_persist_embed_store(
    const b2_store_persistence* storage,
    const uint8_t* directory) {

    assert(storage != NULL);
    assert(storage->estore != NULL);
    assert(directory != NULL);

    int rc = blosc2_embed_store_flush(storage->estore);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not flush the EmbedStore index");
        return rc;
    }
    rc = blosc2_schunk_flush(storage->estore->schunk);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not synchronize the EmbedStore backing storage");
        return rc;
    }

    char* embed_path = NULL;
    rc = fs_path_join((const char*)directory, (const char*)b2e_name, &embed_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not build the EmbedStore file path");
        return rc;
    }

    /*
     * When the EmbedStore is already backed by <directory>/embed.b2e, the flush
     * above wrote the index straight into that file (through the raw descriptor
     * or the memory mapping), so there is nothing to materialize. Rewriting it
     * through a temporary file and an atomic rename would be redundant and, on
     * Windows, impossible while the file is still memory-mapped. An in-memory
     * EmbedStore, or one living in another directory (e.g. the staging directory
     * used when converting between backends), still has to be written out.
     */
    const blosc2_schunk* estore_schunk = storage->estore->schunk;
    const char* backing = (estore_schunk != NULL && estore_schunk->storage != NULL)
                          ? (const char*)estore_schunk->storage->urlpath : NULL;
    if (backing != NULL && strcmp(backing, embed_path) == 0) {
        free(embed_path);
        return BLOSC2_ERROR_SUCCESS;
    }

    int64_t frame_size = blosc2_embed_store_to_file(storage->estore, (const uint8_t*)embed_path);
    free(embed_path);
    if (frame_size < 0) {
        BLOSC_TRACE_ERROR("Could not persist the EmbedStore");
        return (int)frame_size;
    }
    return BLOSC2_ERROR_SUCCESS;
}

typedef struct {
    const char* directory;
    zip_archive* archive;
    int64_t embed_size;
} s_archive_context;

static int s_archive_file(void* opaque, const char* relative, int64_t size) {
    s_archive_context* ctx = opaque;
    char* physical = NULL;
    int rc = fs_path_join(ctx->directory, relative, &physical);
    if (rc < 0) return rc;
    bool ok;
    if (strcmp(relative, (const char*)b2e_name) == 0) {
        ok = ctx->embed_size > 0 && ctx->embed_size <= size &&
             ziputils_writer_add_file_prefix(ctx->archive, (const uint8_t*)relative,
                                             physical, ctx->embed_size);
    } else {
        ok = ziputils_writer_add_file(ctx->archive, (const uint8_t*)relative, physical);
    }
    if (!ok) {
        BLOSC_TRACE_ERROR("Could not archive member '%s'", relative);
        rc = BLOSC2_ERROR_FILE_WRITE;
    }
    free(physical);
    return rc;
}

static int s_archive_directory(const uint8_t* directory, const char* destination, int64_t embed_size) {
    zip_archive archive = {0};
    if (!ziputils_writer_init_file(&archive, (const uint8_t*)destination)) {
        BLOSC_TRACE_ERROR("Could not create ZIP archive '%s'", destination);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    s_archive_context ctx = {.directory = (const char*)directory, .archive = &archive,
                            .embed_size = embed_size};
    int rc = fs_directory_foreach(ctx.directory, true, s_archive_file, &ctx);
    if (rc >= 0 && !ziputils_writer_finalize_file(&archive)) {
        BLOSC_TRACE_ERROR("Could not finalize ZIP archive '%s'", destination);
        rc = BLOSC2_ERROR_FILE_WRITE;
    }
    ziputils_writer_end(&archive);
    return rc;
}

int b2_store_persistence_flush(b2_store_persistence* storage) {
    assert(storage != NULL);
    assert(storage->estore != NULL);
    assert(storage->storage_type == BLOSC2_STORE_B2Z ||
           storage->storage_type == BLOSC2_STORE_B2D);
    assert(storage->mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_RDWR);

    if (storage->mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        return BLOSC2_ERROR_SUCCESS;
    }

    assert(storage->mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_RDWR);
    assert(storage->urlpath != NULL);

    if (storage->storage_type == BLOSC2_STORE_B2D) {
        return s_store_storage_persist_embed_store(storage, storage->urlpath);
    }

    /* B2Z: write the EmbedStore into the working directory before archiving it. */
    assert(storage->tmpdir != NULL);
    int rc = s_store_storage_persist_embed_store(storage, storage->tmpdir);
    if (rc < 0) {
        return rc;
    }

    char* temporary_archive = NULL;
    int fd = fs_create_tmp_file((const char*)storage->urlpath, &temporary_archive);
    if (fd < 0) {
        BLOSC_TRACE_ERROR("Could not create a temporary B2Z archive");
        return fd;
    }
    CLOSE(fd);

    rc = s_archive_directory(storage->tmpdir, temporary_archive,
                             blosc2_schunk_frame_len(storage->estore->schunk));
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not archive the B2Z working directory");
        blosc2_remove_urlpath(temporary_archive);
        free(temporary_archive);
        return rc;
    }

    rc = fs_sync_file(temporary_archive);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not synchronize the temporary B2Z archive");
        blosc2_remove_urlpath(temporary_archive);
        free(temporary_archive);
        return rc;
    }

    rc = fs_atomic_file_rename(temporary_archive, (const char*)storage->urlpath);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not atomically publish the B2Z archive");
        blosc2_remove_urlpath(temporary_archive);
        free(temporary_archive);
        return rc;
    }

    (void)fs_sync_parent_dir((const char*)storage->urlpath);

    free(temporary_archive);
    /* Keep the backing files alive until destroy() releases the EmbedStore,
       then removes tmpdir. In particular, do not unlink a live mmap here. */
    return BLOSC2_ERROR_SUCCESS;
}

static int s_extract_b2z(const uint8_t* urlpath, const uint8_t* tmpdir);

static int s_check_conversion_destination(const uint8_t* destination_urlpath,
                                         const uint8_t* expected_extension) {
    assert(destination_urlpath != NULL);
    assert(expected_extension != NULL);

    if (destination_urlpath[0] == '\0' ||
        !string_has_extension(destination_urlpath, expected_extension)) {
        BLOSC_TRACE_ERROR("Destination path has an invalid extension");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int rc = fs_file_exists((const char*)destination_urlpath);
    if (rc == BLOSC2_ERROR_SUCCESS) {
        BLOSC_TRACE_ERROR("Destination '%s' already exists", (const char*)destination_urlpath);
        return BLOSC2_ERROR_FILE_WRITE;
    }
    return rc == BLOSC2_ERROR_NOT_FOUND ? BLOSC2_ERROR_SUCCESS : rc;
}

int b2_store_persistence_to_b2z(
    b2_store_persistence* storage,
    const uint8_t* destination_urlpath) {
    assert(storage != NULL);
    assert(storage->storage_type == BLOSC2_STORE_B2D);
    assert(storage->urlpath != NULL);
    assert(storage->estore != NULL);
    assert(storage->mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_RDWR);
    assert(destination_urlpath != NULL);

    int rc = s_check_conversion_destination(destination_urlpath, b2z_extension);
    if (rc < 0) {
        return rc;
    }

    /* A writable source may have unflushed EmbedStore metadata. */
    if (storage->mode != BLOSC2_STORE_OPEN_MODE_RDONLY) {
        rc = s_store_storage_persist_embed_store(storage, storage->urlpath);
        if (rc < 0) {
            return rc;
        }
    }

    rc = fs_create_dir_recursive((const char*)destination_urlpath);
    if (rc < 0) {
        return rc;
    }

    char* temporary_archive = NULL;
    int fd = fs_create_tmp_file((const char*)destination_urlpath, &temporary_archive);
    if (fd < 0) {
        return fd;
    }
    CLOSE(fd);

    rc = s_archive_directory(storage->urlpath, temporary_archive,
                             blosc2_schunk_frame_len(storage->estore->schunk));
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not archive B2D directory '%s'", (const char*)storage->urlpath);
        blosc2_remove_urlpath(temporary_archive);
        free(temporary_archive);
        return rc;
    }

    rc = fs_sync_file(temporary_archive);
    if (rc < 0) {
        blosc2_remove_urlpath(temporary_archive);
        free(temporary_archive);
        return rc;
    }

    rc = fs_atomic_file_rename(temporary_archive, (const char*)destination_urlpath);
    if (rc < 0) {
        blosc2_remove_urlpath(temporary_archive);
    } else {
        (void)fs_sync_parent_dir((const char*)destination_urlpath);
    }
    free(temporary_archive);
    return rc;
}

static int s_open_b2d_directory(const uint8_t* base_path,
                                b2_store_open_entry_fn on_entry, void* ctx, bool recursive);

typedef struct {
    const char* source_dir;
    const char* destination_dir;
} s_copy_b2z_context;

static int s_copy_b2z_file(void* ctx, b2_store_disk_entry* entry) {
    const s_copy_b2z_context* copy = ctx;
    const char* relative_path = (const char*)entry->filename;
    char* source_path = NULL;
    char* destination_path = NULL;
    int rc = fs_path_join(copy->source_dir, relative_path, &source_path);
    if (rc >= 0) {
        rc = fs_path_join(copy->destination_dir, relative_path, &destination_path);
    }
    free(entry->filename);
    if (rc >= 0) {
        rc = fs_create_dir_recursive(destination_path);
    }
    if (rc < 0) {
        goto cleanup;
    }

    FILE* source = fopen(source_path, "rb");
    if (source == NULL) {
        rc = BLOSC2_ERROR_FILE_OPEN;
        goto cleanup;
    }
    FILE* destination = fopen(destination_path, "wb");
    if (destination == NULL) {
        fclose(source);
        rc = BLOSC2_ERROR_FILE_OPEN;
        goto cleanup;
    }

    uint8_t buffer[64 * 1024];
    size_t bytes_read;
    while ((bytes_read = fread(buffer, 1, sizeof(buffer), source)) > 0) {
        if (fwrite(buffer, 1, bytes_read, destination) != bytes_read) {
            rc = BLOSC2_ERROR_FILE_WRITE;
            break;
        }
    }
    if (rc >= 0 && ferror(source)) {
        rc = BLOSC2_ERROR_FILE_READ;
    }
    fclose(source);
    if (fclose(destination) != 0 && rc >= 0) {
        rc = BLOSC2_ERROR_FILE_WRITE;
    }

cleanup:
    free(source_path);
    free(destination_path);
    return rc;
}

int b2_store_persistence_to_b2d(
    b2_store_persistence* storage,
    const uint8_t* destination_urlpath) {
    assert(storage != NULL);
    assert(storage->storage_type == BLOSC2_STORE_B2Z);
    assert(storage->urlpath != NULL);
    assert(storage->estore != NULL);
    assert(storage->mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
           storage->mode == BLOSC2_STORE_OPEN_MODE_RDWR);
    assert(destination_urlpath != NULL);

    int rc = s_check_conversion_destination(destination_urlpath, b2d_extension);
    if (rc < 0) {
        return rc;
    }
    rc = fs_create_dir_recursive((const char*)destination_urlpath);
    if (rc < 0) {
        return rc;
    }

    char* staging_dir = NULL;
    rc = fs_create_tmp_dir_alongside((const char*)destination_urlpath, &staging_dir);
    if (rc < 0) {
        return rc;
    }

    bool writable = storage->mode != BLOSC2_STORE_OPEN_MODE_RDONLY;
    int working_dir_status = writable && storage->tmpdir != NULL
                           ? fs_file_exists((const char*)storage->tmpdir)
                           : BLOSC2_ERROR_NOT_FOUND;
    if (working_dir_status == BLOSC2_ERROR_SUCCESS) {
        s_copy_b2z_context copy = {
            .source_dir = (const char*)storage->tmpdir,
            .destination_dir = staging_dir,
        };
        rc = s_open_b2d_directory(storage->tmpdir, s_copy_b2z_file, &copy, true);
    } else if (working_dir_status == BLOSC2_ERROR_NOT_FOUND) {
        rc = s_extract_b2z(storage->urlpath, (const uint8_t*)staging_dir);
    } else {
        rc = working_dir_status;
    }
    if (rc < 0) {
        goto cleanup;
    }

    if (writable) {
        rc = s_store_storage_persist_embed_store(storage, (const uint8_t*)staging_dir);
        if (rc < 0) {
            goto cleanup;
        }
    }

    rc = fs_atomic_file_rename(staging_dir, (const char*)destination_urlpath);
    if (rc < 0) {
        goto cleanup;
    }
    (void)fs_sync_parent_dir((const char*)destination_urlpath);

cleanup:
    if (rc < 0) {
        (void)fs_remove_dir_recursive(staging_dir);
    }
    free(staging_dir);
    return rc;
}

typedef struct {
    b2_store_open_entry_fn on_entry;
    void* ctx;
} s_directory_context;

static int s_directory_entry(void* opaque, const char* relative, int64_t size) {
    s_directory_context* ctx = opaque;
    if (strcmp(relative, (const char*)b2e_name) == 0) return BLOSC2_ERROR_SUCCESS;
    if (size < 0 || (uint64_t)size > SIZE_MAX) return BLOSC2_ERROR_INVALID_PARAM;
    b2_store_disk_entry entry = {.offset = -1, .length = (size_t)size};
    int rc = string_duplicate((const uint8_t*)relative, &entry.filename);
    if (rc < 0) return rc;
    /* Ownership transfers to the store callback, including on failure. */
    return ctx->on_entry(ctx->ctx, &entry);
}

static int s_open_b2d_directory(const uint8_t* base_path,
                                b2_store_open_entry_fn on_entry, void* ctx, bool recursive) {
    assert(base_path != NULL && on_entry != NULL);
    s_directory_context directory_ctx = {.on_entry = on_entry, .ctx = ctx};
    return fs_directory_foreach((const char*)base_path, recursive, s_directory_entry, &directory_ctx);
}

typedef struct {
    b2_store_open_entry_fn on_entry;
    void* ctx;
    bool recursive;
    bool zip_offsets;
}zip_context;

/* Positive means skip this entry; negative means abort opening the store. */
static int s_b2z_entry_compression(zip_archive* archive, const zip_entry* entry) {
    assert(archive != NULL && entry != NULL && entry->filename != NULL);
    mz_zip_archive_file_stat stat;
    if (!mz_zip_reader_file_stat(&archive->archive, (mz_uint)entry->index, &stat)) {
        BLOSC_TRACE_ERROR("Could not read compression metadata for B2Z entry '%s'",
                          (const char*)entry->filename);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    if (stat.m_method == 0) return BLOSC2_ERROR_SUCCESS; /* ZIP STORED. */
    if (strcmp((const char*)entry->filename, (const char*)b2e_name) == 0) {
        BLOSC_TRACE_ERROR("Cannot open B2Z: EmbedStore '%s' uses ZIP compression method %u",
                          (const char*)entry->filename, (unsigned)stat.m_method);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    BLOSC_TRACE_ERROR("Ignoring B2Z entry '%s': ZIP compression method %u is not supported",
                      (const char*)entry->filename, (unsigned)stat.m_method);
    return 1;
}

static int s_zip_callback(zip_archive* archive, void* ctx, zip_entry* entry) {
    zip_context* zctx = ctx;
    size_t filename_length = strlen((const char*)entry->filename);
    if (filename_length > 0 &&
        (entry->filename[filename_length - 1] == '/' ||
         entry->filename[filename_length - 1] == '\\')) {
        free(entry->filename);
        return BLOSC2_ERROR_SUCCESS;
    }
    int compression = s_b2z_entry_compression(archive, entry);
    if (compression != BLOSC2_ERROR_SUCCESS) {
        free(entry->filename);
        return compression < 0 ? compression : BLOSC2_ERROR_SUCCESS;
    }
    if (strcmp((const char*)entry->filename, (const char*)b2e_name) == 0) {
        free(entry->filename);
        return BLOSC2_ERROR_SUCCESS;
    }
    if (!fs_relative_path_is_valid((const char*)entry->filename)) {
        BLOSC_TRACE_ERROR("Invalid B2Z member path '%s'", (const char*)entry->filename);
        free(entry->filename);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    /* No directory recursion: report only top-level files. */
    if (!zctx->recursive &&
        (strchr((const char*)entry->filename, '/') != NULL ||
         strchr((const char*)entry->filename, '\\') != NULL)) {
        free(entry->filename);
        return BLOSC2_ERROR_SUCCESS;
    }
    // Convert entries to b2_store_open_entry_fn args
    b2_store_disk_entry disk_entry;
    disk_entry.filename = entry->filename;
    disk_entry.offset = zctx->zip_offsets ? entry->offset : -1;
    disk_entry.length = entry->length;
    int rc = zctx->on_entry(zctx->ctx, &disk_entry);
    return rc;
}

static int s_open_b2z(const uint8_t* urlpath, b2_store_open_entry_fn on_entry,
                      void* ctx, bool recursive, bool zip_offsets) {
    assert(urlpath != NULL);
    assert(on_entry != NULL);
    zip_context zctx = {
        .on_entry = on_entry,
        .ctx = ctx,
        .recursive = recursive,
        .zip_offsets = zip_offsets,
    };
    int rc = ziputils_reader_file_foreach(urlpath, &zctx, s_zip_callback);
    return rc;
}

typedef struct {
    const uint8_t* tmpdir;
    bool embed_found;
} s_b2z_extract_context;

static int s_extract_b2z_entry(zip_archive* archive, void* ctx, zip_entry* entry) {
    s_b2z_extract_context* extract_ctx = ctx;
    const char* relative_path = (const char*)entry->filename;
    size_t length = strlen(relative_path);
    if (length > 0 && (relative_path[length - 1] == '/' || relative_path[length - 1] == '\\')) {
        free(entry->filename);
        return BLOSC2_ERROR_SUCCESS;
    }
    int compression = s_b2z_entry_compression(archive, entry);
    if (compression != BLOSC2_ERROR_SUCCESS) {
        free(entry->filename);
        return compression < 0 ? compression : BLOSC2_ERROR_SUCCESS;
    }
    if (!fs_relative_path_is_valid(relative_path)) {
        BLOSC_TRACE_ERROR("Unsafe path '%s' in B2Z archive", relative_path);
        free(entry->filename);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (strcmp(relative_path, (const char*)b2e_name) == 0) {
        extract_ctx->embed_found = true;
    }

    char* full_path = NULL;
    int rc = fs_path_join((const char*)extract_ctx->tmpdir, relative_path, &full_path);
    if (rc < 0) {
        free(entry->filename);
        return rc;
    }
    /* A fresh staging tree must not contain this file already. This also catches
       case-insensitive aliases on the destination filesystem, including embed.b2e. */
    rc = fs_file_exists(full_path);
    if (rc != BLOSC2_ERROR_NOT_FOUND) {
        BLOSC_TRACE_ERROR("Duplicate or conflicting archive path '%s'", relative_path);
        free(full_path);
        free(entry->filename);
        return rc < 0 ? rc : BLOSC2_ERROR_INVALID_PARAM;
    }
    rc = fs_create_dir_recursive(full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create parent directories for '%s'", full_path);
    } else if (!ziputils_reader_extract_to_file(archive, (const uint8_t*)full_path, entry->index)) {
        BLOSC_TRACE_ERROR("Could not extract '%s' from B2Z archive", relative_path);
        rc = BLOSC2_ERROR_FILE_WRITE;
    }
    free(full_path);
    free(entry->filename);
    return rc;
}

static int s_extract_b2z(const uint8_t* urlpath, const uint8_t* tmpdir) {
    s_b2z_extract_context extract_ctx = {.tmpdir = tmpdir, .embed_found = false};
    return ziputils_reader_file_foreach(urlpath, &extract_ctx, s_extract_b2z_entry);
}

typedef struct {
    bool embed_found;
} s_buffer_zip_context;

static int s_find_embed_in_buffer_zip(zip_archive* archive, void* ctx, zip_entry* entry) {
    (void)archive;
    s_buffer_zip_context* zip_ctx = ctx;
    if (strcmp((const char*)entry->filename, (const char*)b2e_name) == 0) {
        zip_ctx->embed_found = true;
    }
    free(entry->filename);
    return BLOSC2_ERROR_SUCCESS;
}

static int s_open_buffer_zip(const uint8_t* buffer, size_t buffer_size,
                             zip_archive* archive, s_buffer_zip_context* ctx) {
    if (buffer == NULL || buffer_size == 0 || archive == NULL || ctx == NULL) {
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (!ziputils_validate_heap((void*)buffer, buffer_size)) {
        BLOSC_TRACE_ERROR("The input buffer is not a valid ZIP archive");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (!ziputils_reader_init_heap(archive, (void*)buffer, buffer_size)) {
        BLOSC_TRACE_ERROR("Could not initialize ZIP reader from buffer");
        return BLOSC2_ERROR_FAILURE;
    }
    ctx->embed_found = false;
    int rc = ziputils_reader_foreach(archive, ctx, s_find_embed_in_buffer_zip);
    if (rc < 0) {
        ziputils_reader_end(archive);
        return rc;
    }
    if (!ctx->embed_found) {
        BLOSC_TRACE_ERROR("The input ZIP buffer does not contain '%s'", (const char*)b2e_name);
        ziputils_reader_end(archive);
        return BLOSC2_ERROR_NOT_FOUND;
    }
    return BLOSC2_ERROR_SUCCESS;
}

int b2_store_to_b2z_from_buffer(
    const uint8_t* buffer,
    size_t buffer_size,
    const uint8_t* destination_urlpath) {
    if (buffer == NULL || destination_urlpath == NULL) {
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (buffer_size == 0) {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int rc = s_check_conversion_destination(destination_urlpath, b2z_extension);
    if (rc < 0) {
        return rc;
    }
    rc = fs_create_dir_recursive((const char*)destination_urlpath);
    if (rc < 0) {
        return rc;
    }

    zip_archive archive = {0};
    s_buffer_zip_context zip_ctx = {0};
    rc = s_open_buffer_zip(buffer, buffer_size, &archive, &zip_ctx);
    if (rc < 0) {
        return rc;
    }
    ziputils_reader_end(&archive);

    char* temporary_file = NULL;
    int fd = fs_create_tmp_file((const char*)destination_urlpath, &temporary_file);
    if (fd < 0) {
        return fd;
    }
    CLOSE(fd);

    FILE* file = fopen(temporary_file, "wb");
    if (file == NULL) {
        BLOSC_TRACE_ERROR("Could not open temporary B2Z file '%s'", temporary_file);
        blosc2_remove_urlpath(temporary_file);
        free(temporary_file);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    if (fwrite(buffer, 1, buffer_size, file) != buffer_size) {
        BLOSC_TRACE_ERROR("Could not write ZIP buffer to '%s'", temporary_file);
        fclose(file);
        blosc2_remove_urlpath(temporary_file);
        free(temporary_file);
        return BLOSC2_ERROR_FILE_WRITE;
    }
    if (fclose(file) != 0) {
        BLOSC_TRACE_ERROR("Could not close temporary B2Z file '%s'", temporary_file);
        blosc2_remove_urlpath(temporary_file);
        free(temporary_file);
        return BLOSC2_ERROR_FILE_WRITE;
    }

    rc = fs_sync_file(temporary_file);
    if (rc < 0) {
        blosc2_remove_urlpath(temporary_file);
        free(temporary_file);
        return rc;
    }

    rc = fs_atomic_file_rename(temporary_file, (const char*)destination_urlpath);
    if (rc < 0) {
        blosc2_remove_urlpath(temporary_file);
    } else {
        (void)fs_sync_parent_dir((const char*)destination_urlpath);
    }
    free(temporary_file);
    return rc;
}

int b2_store_to_b2d_from_buffer(
    const uint8_t* buffer,
    size_t buffer_size,
    const uint8_t* destination_urlpath) {
    if (buffer == NULL || destination_urlpath == NULL) {
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (buffer_size == 0) {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int rc = s_check_conversion_destination(destination_urlpath, b2d_extension);
    if (rc < 0) {
        return rc;
    }
    rc = fs_create_dir_recursive((const char*)destination_urlpath);
    if (rc < 0) {
        return rc;
    }

    char* staging_dir = NULL;
    rc = fs_create_tmp_dir_alongside((const char*)destination_urlpath, &staging_dir);
    if (rc < 0) {
        return rc;
    }

    zip_archive archive = {0};
    s_buffer_zip_context zip_ctx = {0};
    rc = s_open_buffer_zip(buffer, buffer_size, &archive, &zip_ctx);
    if (rc < 0) {
        (void)fs_remove_dir_recursive(staging_dir);
        free(staging_dir);
        return rc;
    }

    s_b2z_extract_context extract_ctx = {
        .tmpdir = (const uint8_t*)staging_dir,
        .embed_found = false,
    };
    rc = ziputils_reader_foreach(&archive, &extract_ctx, s_extract_b2z_entry);
    ziputils_reader_end(&archive);
    if (rc >= 0 && !extract_ctx.embed_found) {
        rc = BLOSC2_ERROR_NOT_FOUND;
    }

    if (rc >= 0) {
        rc = fs_atomic_file_rename(staging_dir, (const char*)destination_urlpath);
    }
    if (rc < 0) {
        (void)fs_remove_dir_recursive(staging_dir);
    } else {
        (void)fs_sync_parent_dir((const char*)destination_urlpath);
    }
    free(staging_dir);
    return rc;
}

typedef struct {
    int64_t offset;
    bool found;
} s_embed_offset_context;

static int s_find_embed_offset(zip_archive* archive, void* ctx, zip_entry* entry) {
    s_embed_offset_context* offset_ctx = ctx;
    if (strcmp((const char*)entry->filename, (const char*)b2e_name) == 0) {
        int rc = s_b2z_entry_compression(archive, entry);
        if (rc < 0) {
            free(entry->filename);
            return rc;
        }
        offset_ctx->offset = entry->offset;
        offset_ctx->found = true;
    }
    free(entry->filename);
    return BLOSC2_ERROR_SUCCESS;
}

static int s_store_storage_open(
    b2_store_persistence* storage,
    b2_storage_type storage_type,
    const uint8_t* urlpath,
    blosc2_store_open_mode mode,
    blosc2_io* io,
    b2_store_open_entry_fn on_entry,
    void* ctx,
    bool recursive) {

    assert(storage != NULL);
    assert(storage_type == BLOSC2_STORE_B2Z || storage_type == BLOSC2_STORE_B2D);
    assert(urlpath != NULL && urlpath[0] != '\0');
    assert(string_has_extension(urlpath, storage_type == BLOSC2_STORE_B2Z ? b2z_extension : b2d_extension));
    assert(io != NULL);
    assert(on_entry != NULL);
    assert(mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
           mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
           mode == BLOSC2_STORE_OPEN_MODE_RDWR);
    // ctx can be NULL

    *storage = (b2_store_persistence){0};

    int path_status = fs_file_exists((const char*)urlpath);
    if (mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        if (path_status == BLOSC2_ERROR_SUCCESS) {
            BLOSC_TRACE_ERROR("Cannot open '%s' in WRONLY mode because it already exists",
                              (const char*)urlpath);
            return BLOSC2_ERROR_FILE_OPEN;
        }
        if (path_status != BLOSC2_ERROR_NOT_FOUND) {
            return path_status;
        }
    } else if (path_status != BLOSC2_ERROR_SUCCESS) {
        BLOSC_TRACE_ERROR("Cannot open '%s' because it does not exist", (const char*)urlpath);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    int rc = string_duplicate(urlpath, &storage->urlpath);
    if (rc < 0) {
        return rc;
    }
    storage->mode = mode;
    storage->storage_type = storage_type;

    if (mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        rc = blosc2_embed_store_new(&storage->estore, NULL,
                                    BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                    BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }

        if (storage_type == BLOSC2_STORE_B2D) {
            rc = fs_mkdir((const char*)urlpath);
            if (rc < 0) {
                b2_store_persistence_destroy(storage);
                return rc;
            }
        } else {
            rc = fs_create_tmp_dir((char**)&storage->tmpdir);
            if (rc < 0) {
                b2_store_persistence_destroy(storage);
                return rc;
            }
        }
        /* WRONLY starts a new store and must not enumerate existing entries. */
        return BLOSC2_ERROR_SUCCESS;
    }

    if (storage_type == BLOSC2_STORE_B2Z && mode == BLOSC2_STORE_OPEN_MODE_RDWR) {
        rc = fs_create_tmp_dir((char**)&storage->tmpdir);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }
        rc = s_extract_b2z(urlpath, storage->tmpdir);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }
    }

    blosc2_embed_store* estore = NULL;
    if (storage_type == BLOSC2_STORE_B2D) {
        char* embed_path = NULL;
        rc = fs_path_join((const char*)urlpath, (const char*)b2e_name, &embed_path);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }
        rc = blosc2_embed_store_open_udio(&estore, (const uint8_t*)embed_path, mode, io);
        free(embed_path);
        if (rc < 0) {
            if (estore != NULL) {
                blosc2_embed_store_free(estore);
            }
            b2_store_persistence_destroy(storage);
            return rc;
        }
    } else if (mode == BLOSC2_STORE_OPEN_MODE_RDWR) {
        char* embed_path = NULL;
        rc = fs_path_join((const char*)storage->tmpdir, (const char*)b2e_name, &embed_path);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }
        rc = blosc2_embed_store_open_udio(&estore, (const uint8_t*)embed_path, mode, io);
        free(embed_path);
        if (rc < 0) {
            if (estore != NULL) {
                blosc2_embed_store_free(estore);
            }
            b2_store_persistence_destroy(storage);
            return rc;
        }
    } else {
        /* The EmbedStore is an entry in the ZIP archive; obtain its data offset. */
        s_embed_offset_context offset_ctx = {0, false};
        rc = ziputils_reader_file_foreach(urlpath, &offset_ctx, s_find_embed_offset);
        if (rc < 0) {
            b2_store_persistence_destroy(storage);
            return rc;
        }
        if (!offset_ctx.found) {
            BLOSC_TRACE_ERROR("The B2Z archive does not contain '%s'", (const char*)b2e_name);
            b2_store_persistence_destroy(storage);
            return BLOSC2_ERROR_NOT_FOUND;
        }
        rc = blosc2_embed_store_open_offset_udio(&estore, urlpath, mode, offset_ctx.offset, io);
        if (rc < 0) {
            if (estore != NULL) {
                blosc2_embed_store_free(estore);
            }
            b2_store_persistence_destroy(storage);
            return rc;
        }
    }

    storage->estore = estore;

    if (storage_type == BLOSC2_STORE_B2Z) {
        rc = s_open_b2z(urlpath, on_entry, ctx, recursive,
                        mode != BLOSC2_STORE_OPEN_MODE_RDWR);
    } else {
        rc = s_open_b2d_directory(urlpath, on_entry, ctx, recursive);
    }
    if (rc < 0) {
        b2_store_persistence_destroy(storage);
        return rc;
    }
    return BLOSC2_ERROR_SUCCESS;
}

int b2_store_persistence_open(
    b2_store_persistence* storage, b2_storage_type storage_type,
    const uint8_t* urlpath, blosc2_store_open_mode mode,
    blosc2_io* io, b2_store_open_entry_fn on_entry, void* ctx) {
    return s_store_storage_open(storage, storage_type, urlpath, mode, io, on_entry, ctx, false);
}

int b2_store_persistence_open_recursive(
    b2_store_persistence* storage, b2_storage_type storage_type,
    const uint8_t* urlpath, blosc2_store_open_mode mode,
    blosc2_io* io, b2_store_open_entry_fn on_entry, void* ctx) {
    return s_store_storage_open(storage, storage_type, urlpath, mode, io, on_entry, ctx, true);
}

/* == Store Storage API == */
