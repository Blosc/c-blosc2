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
#include <utils/key.h>
#include <utils/string_manipulation.h>
#include <utils/ziputils.h>
#include <inttypes.h>

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <b2nd.h>
#include <fcntl.h>

#include "msgpack.h"

typedef blosc2_dict_store dict_store;

/* == Static functions (and some constants) == */

#define B2DICT_DEFAULT_VERSION 1

static const char b2dict_meta[] = "b2dict";
static const uint8_t b2e_name[] = "embed.b2e"; // Used to identify the EmbedStore in the filesystem
static const uint8_t b2e_name_extensionless[] = "embed";
static const uint8_t b2z_extension[] = "b2z";
static const uint8_t b2d_extension[] = "b2d";
static const uint8_t schunk_extension[] = "b2f";
static const uint8_t b2nd_extension[] = "b2nd";

// Enum used to specify if a value was inserted in the EmbedStore successfully
enum {
    EMBED_INSERTED = 1,
    EMBED_NOT_INSERTED = 2,
};

/* # Dict functions */

static int s_dict_store_alloc(dict_store** dstore, cb_free_value free_value) {
    dict_store *ds = calloc(1, sizeof(dict_store));
    if (ds == NULL) {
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

static int s_dict_store_alloc_urlpath(dict_store** dstore, const uint8_t* urlpath, b2_ds_storage_type storage_type, blosc2_store_open_mode mode, cb_free_value cb) {
    *dstore = NULL;
    dict_store *pds = NULL;
    int error_code = s_dict_store_alloc(&pds, cb);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("Could not allocate memory for blosc2_dict_store structure");
        return error_code;
    }
    error_code = string_duplicate(urlpath, (uint8_t**)&pds->urlpath);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("Could not allocate memory to duplicate string");
        blosc2_dict_store_free(pds);
        return error_code;
    }
    pds->urlpath_length = strlen((const char*)pds->urlpath);
    pds->mode = mode;
    pds->storage_type = storage_type;
    *dstore = pds;
    return error_code;
}

static void s_blosc2_store_value_set_local(blosc2_store_value* item, blosc2_schunk* schunk) {
    item->tag = BLOSC2_STORE_VALUE_SCHUNK;
    item->schunk = schunk;
}

static void s_b2_ds_value_free_dir(void* ptr) {
    b2_ds_value* value = (b2_ds_value*)ptr;
    free(value->f_dir.localpath);
}

static void s_dict_store_iter_init(blosc2_dict_store_iter* iter, dict_store* dstore) {
    if (dstore->estore != NULL) {
        priv_embed_store_iter_init(&iter->embed_iter, dstore->estore);
        iter->state = B2_DS_ITER_EMBED;
    } else {
        hash_map_iter_init(&iter->map_iter, &dstore->map),
        iter->state = B2_DS_ITER_DICT;
    }
    iter->dstore = dstore;
}

// # END Dict functions

static bool s_schunk_is_ndarray(blosc2_schunk *schunk) {
    return blosc2_meta_exists(schunk, "b2nd") >= 0;
}

/* Extension used to persist a schunk on disk: ndarrays have their own. */
static const uint8_t* s_schunk_extension(const blosc2_schunk* schunk) {
    return s_schunk_is_ndarray((blosc2_schunk*)schunk) ? b2nd_extension : schunk_extension;
}

/* Return a malloc-ed copy of `key` with the schunk's extension appended. */
static int s_add_extension_to_key(const uint8_t* key, blosc2_schunk* container, uint8_t** pkey_with_extension, size_t* length) {
    int rc = string_append_extension(key, s_schunk_extension(container), pkey_with_extension);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not add extension to key");
        return rc;
    }
    if (length != NULL) {
        *length = strlen((const char*)*pkey_with_extension);
    }
    return BLOSC2_ERROR_SUCCESS;
}

static b2_ds_storage_type s_get_storage_type_from_extension(const uint8_t* urlpath) {
    if (string_has_extension(urlpath, b2z_extension)) {
        return BLOSC2_STORE_B2Z;
    }
    if (string_has_extension(urlpath, b2d_extension)) {
        return BLOSC2_STORE_B2D;
    }
    return -1;
}

static int s_try_load_embed_store_from_zip(dict_store* dstore, blosc2_io* io) {
    assert(dstore != NULL);
    assert(io != NULL);

    b2_ds_value* value = hash_map_get(&dstore->map, b2e_name_extensionless); // The EmbedStore is always at the top level directory
    if (value == NULL) return BLOSC2_ERROR_SUCCESS; // The EmbedStore was not detected

    blosc2_store_open_mode mode = dstore->mode;
    int64_t offset = value->f_zip.offset;
    blosc2_embed_store* estore = NULL;
    int rc = blosc2_embed_store_open_offset_udio(&estore, dstore->urlpath, mode, offset, io);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not open EmbedStore from zip");
        return rc;
    }

    dstore->estore = estore;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_try_load_embed_store_from_dir(dict_store* dstore, blosc2_io* io) {
    assert(dstore != NULL);
    assert(io != NULL);

    b2_ds_value* value = hash_map_get(&dstore->map, b2e_name_extensionless); // The EmbedStore is always at the top level directory
    if (value == NULL) return BLOSC2_ERROR_SUCCESS; // The EmbedStore was not detected

    blosc2_store_open_mode mode = dstore->mode;
    uint8_t* prefix;
    if (dstore->storage_type == BLOSC2_STORE_B2Z) {
        prefix = dstore->tmpdir;
    } else {
        prefix = dstore->urlpath;
    }
    uint8_t* joined_path = NULL;
    int rc = fs_path_join((const char*)prefix, (const char*)value->f_dir.localpath, (char**)&joined_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not join paths");
        return rc;
    }
    blosc2_embed_store* estore = NULL;
    rc = blosc2_embed_store_open_udio(&estore, joined_path, mode, io);
    free(joined_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not open EmbedStore from dir");
        return rc;
    }
    dstore->estore = estore;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_try_load_embed_store(dict_store* dstore, blosc2_io* io) {
    assert(dstore != NULL);
    assert(dstore->storage_type == BLOSC2_STORE_B2D || dstore->storage_type == BLOSC2_STORE_B2Z || dstore->storage_type == BLOSC2_STORE_CONTIGUOUS);
    assert(io != NULL);

    b2_ds_storage_type storage_type = dstore->storage_type;
    blosc2_store_open_mode mode = dstore->mode;

    int rc = BLOSC2_ERROR_SUCCESS;
    if (mode == BLOSC2_STORE_OPEN_MODE_RDONLY && (storage_type == BLOSC2_STORE_B2Z || storage_type == BLOSC2_STORE_CONTIGUOUS)) {
        rc = s_try_load_embed_store_from_zip(dstore, io);
    } else {
        rc = s_try_load_embed_store_from_dir(dstore, io);
    }
    if (rc < 0) {
        return rc;
    }
    hash_map_remove(&dstore->map, b2e_name_extensionless);
    return rc;
}

static int s_zip_write_all_pairs(const dict_store *ds, zip_archive *za) {
    assert(ds != NULL && za != NULL);

    int rc = BLOSC2_ERROR_SUCCESS;
    // The inner EmbedStore travels as its own entry so it survives the roundtrip.
    if (ds->estore != NULL) {
        uint8_t* estore_buffer = NULL;
        size_t estore_size = 0;
        rc = blosc2_embed_store_flush(ds->estore);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not flush the EmbedStore index");
            return rc;
        }
        rc = blosc2_embed_store_to_buffer(ds->estore, &estore_buffer, &estore_size);
        if (rc != 0) {
            return rc;
        }
        bool ok = ziputils_writer_add_entry(za, b2e_name, estore_buffer, estore_size);
        free(estore_buffer);
        if (!ok) {
            BLOSC_TRACE_ERROR("Could not add the EmbedStore to the zip archive");
            return BLOSC2_ERROR_WRITE_BUFFER;
        }
    }

    hash_map_iter iter = {0};
    hash_map_iter* piter = &iter;
    hash_map_iter_init(&iter, &ds->map);
    while (hash_map_iter_next(piter)) {
        const uint8_t* key = hash_map_iter_get_key(piter);
        b2_ds_value* value = hash_map_iter_get_value(piter);
        blosc2_schunk* schunk = value->f_mem.schunk;

        uint8_t* concat = NULL;
        rc = s_add_extension_to_key(key, schunk, &concat, NULL);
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
        bool ok = ziputils_writer_add_entry(za, concat, frame_buffer, (size_t)frame_len);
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

// A function call frame does not have ownership of its parameters
static int s_b2d_fill_pairs_recursive(dict_store* dstore, const char* abs_path) {
#if defined(_WIN32) && !defined(__MINGW32__)
size_t path_len = strlen(abs_path);

    if (path_len > SIZE_MAX - 3) {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    // Build search pattern: abs_path\*
    char* search_path = malloc(path_len + 3);
    if (search_path == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }

    snprintf(search_path, path_len + 3, "%s%s*",
             abs_path,
             (path_len > 0 && abs_path[path_len - 1] != '/' &&
              abs_path[path_len - 1] != '\\') ? "\\" : "");

    WIN32_FIND_DATAA find_data;
    HANDLE hFind = FindFirstFileA(search_path, &find_data);

    free(search_path);

    if (hFind == INVALID_HANDLE_VALUE) {
        BLOSC_TRACE_ERROR("Could not open directory at %s", abs_path);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    int rc = BLOSC2_ERROR_SUCCESS;

    do {
        const char* filename = find_data.cFileName;

        // Keep embed.b2e in the map until s_try_load_embed_store opens it.
        if (strcmp(filename, ".") == 0 || strcmp(filename, "..") == 0) {
            continue;
        }

        char* new_abs_path = NULL;
        rc = fs_path_join(abs_path, filename, &new_abs_path);

        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not join paths");
            break;
        }

        DWORD attributes = find_data.dwFileAttributes;

        if (attributes & FILE_ATTRIBUTE_DIRECTORY) {

            // Do not follow symbolic links or junctions.
            if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                free(new_abs_path);
                continue;
            }

            rc = s_b2d_fill_pairs_recursive(dstore, new_abs_path);
            free(new_abs_path);

            if (rc < 0) {
                break;
            }

        } else if (!(attributes & FILE_ATTRIBUTE_DEVICE) &&
                   !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {

            size_t ignore_offset = dstore->urlpath_length;

            if (new_abs_path[ignore_offset] == '/' ||
                new_abs_path[ignore_offset] == '\\') {
                ignore_offset += 1;
            }

            uint8_t* localpath = NULL;
            rc = string_duplicate(
                (const uint8_t*)&new_abs_path[ignore_offset],
                &localpath
            );

            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not duplicate string");
                free(new_abs_path);
                break;
            }

            free(new_abs_path);

            uint8_t* key = NULL;
            rc = string_remove_extension(localpath, &key);

            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not remove extension to localpath");
                free(localpath);
                break;
            }

            b2_ds_value value;
            value.f_dir.localpath = localpath;
            value.f_dir.localpath_length = strlen((const char*)localpath);

            bool needs_free = false;
            rc = hash_map_put(&dstore->map, key, &value, &needs_free);

            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not insert element in map");
                free(localpath);
                free(key);
                break;
            }

            if (needs_free) {
                free(key);
            }

        } else {
            BLOSC_TRACE_ERROR("An unexpected file type was found");
            free(new_abs_path);
            rc = BLOSC2_ERROR_FAILURE;
            break;
        }

    } while (FindNextFileA(hFind, &find_data));

    FindClose(hFind);
    return rc;
#else
    DIR* dir = opendir(abs_path);
    if (dir == NULL) {
        BLOSC_TRACE_ERROR("Could not open directory at %s", abs_path);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    int rc = BLOSC2_ERROR_SUCCESS;
    struct dirent* entry;
    while ( (entry = readdir(dir)) != NULL ) {
        const char* filename = entry->d_name;

        if (strcmp(filename, ".") == 0 || strcmp(filename, "..") == 0) {
            continue;
        }

        char* new_abs_path = NULL;
        rc = fs_path_join(abs_path, filename, &new_abs_path);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not join paths");
            break;
        }
        struct stat st;
        if (stat(new_abs_path, &st) < 0) {
            BLOSC_TRACE_ERROR("Could not make stat");
            free(new_abs_path);
            rc = BLOSC2_ERROR_FILE_READ;
            break;
        }

        if (S_ISDIR(st.st_mode)) {
            rc = s_b2d_fill_pairs_recursive(dstore, new_abs_path);
            free(new_abs_path);
            if (rc < 0) break;
        } else if (S_ISREG(st.st_mode)) {

            size_t ignore_offset = dstore->urlpath_length;
            if (new_abs_path[ignore_offset] == '/') {
                ignore_offset += 1;
            }

            uint8_t* localpath = NULL;
            rc = string_duplicate((const uint8_t*)&new_abs_path[ignore_offset], &localpath);
            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not duplicate string");
                free(new_abs_path);
                break;
            }
            free(new_abs_path);

            uint8_t* key = NULL;
            rc = string_remove_extension(localpath, &key);
            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not remove extension to localpath");
                free(localpath);
                break;
            }
            b2_ds_value value;
            value.f_dir.localpath = localpath;
            value.f_dir.localpath_length = strlen((const char*)localpath);
            bool needs_free = false;
            rc = hash_map_put(&dstore->map, key, &value, &needs_free);
            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not insert element in map");
                free(localpath);
                free(key);
                break;
            }
            if (needs_free) free(key);

        } else {
            BLOSC_TRACE_ERROR("An unexpected file type was found");
            free(new_abs_path);
            rc = BLOSC2_ERROR_FAILURE;
            break;
        }
    }
    closedir(dir);
    return rc;
#endif
}

static int s_b2d_fill_pairs(dict_store *ds) {
    assert(ds != NULL);
    return s_b2d_fill_pairs_recursive(ds, (const char*)ds->urlpath);
}

static int s_b2z_rdonly_entry(zip_archive* za, void* ctx, zip_entry* entry) {
    (void)za;
    dict_store* ds = ctx;

    int rc = string_remove_extension_inplace(entry->filename);
    if (rc != 0) {
        BLOSC_TRACE_ERROR("Could not allocate memory to remove extension");
        free(entry->filename);
        return rc;
    }

    b2_ds_value val = {0};
    val.f_zip.offset = entry->offset;
    val.f_zip.length = entry->length;
    bool needs_free = false;
    rc = hash_map_put(&ds->map, entry->filename, &val, &needs_free);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not put element in hash_map");
        free(entry->filename);
        return rc;
    }
    if (needs_free) {
        free(entry->filename);
    }
    return BLOSC2_ERROR_SUCCESS;
}

static int s_b2z_rdwr_entry(zip_archive* za, void* ctx, zip_entry* entry) {
    dict_store* ds = ctx;

    char* full_path = NULL;
    int rc = fs_path_join((const char*)ds->tmpdir, (const char*)entry->filename, &full_path);
    if (rc != 0) {
        BLOSC_TRACE_ERROR("Could not build path for %s", (const char*)entry->filename);
        free(entry->filename);
        return rc;
    }

    uint8_t* key = NULL;
    rc = string_remove_extension(entry->filename, &key);
    if (rc != 0) {
        BLOSC_TRACE_ERROR("Could not remove extension");
        free(full_path);
        free(entry->filename);
        return rc;
    }

    rc = fs_create_dir_recursive((const char*)full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create directory recurisvely");
        free(key);
        free(full_path);
        free(entry->filename);
        return rc;
    }
    if (!ziputils_reader_extract_to_file(za, (const uint8_t*)full_path, entry->index)) {
        BLOSC_TRACE_ERROR("Could not extract file in archive to file in filesystem");
        free(key);
        free(full_path);
        free(entry->filename);
        return BLOSC2_ERROR_FAILURE;
    }
    free(full_path);

    b2_ds_value val = {0};
    val.f_dir.localpath = entry->filename;
    val.f_dir.localpath_length = entry->filename_length;
    bool needs_free = false;
    rc = hash_map_put(&ds->map, key, &val, &needs_free);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Coudl not set element in hash_map");
        free(key);
        free(entry->filename);
        return rc;
    }
    if (needs_free) {
        free(key);
    }
    return BLOSC2_ERROR_SUCCESS;
}

static int s_b2z_heap_entry(zip_archive* za, void* ctx, zip_entry* entry) {
    (void)za;
    dict_store* ds = ctx;

    int rc = string_remove_extension_inplace(entry->filename);
    if (rc != 0) {
        BLOSC_TRACE_ERROR("Could not remove extension to %s", (const char*)entry->filename);
        free(entry->filename);
        return rc;
    }

    b2_ds_value val = {0};
    val.f_zip.offset = entry->offset;
    val.f_zip.length = entry->length;
    bool needs_free = false;
    rc = hash_map_put(&ds->map, entry->filename, &val, &needs_free);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not put item in hash_map");
        free(entry->filename);
        return rc;
    }
    if (needs_free) free(entry->filename);
    return BLOSC2_ERROR_SUCCESS;
}

// (note) If the nomenclature of the function is confuse, here there is an explanation
// s means static; open refers to the blosc2_dict_store function that it supports; read refers to the open mode and
// b2z refers to the storage type
static int s_open_rdonly_b2z(dict_store **ds, const uint8_t* urlpath) {
    assert(ds != NULL);
    assert(urlpath != NULL);
    // urlpath must be a valid storage point to a b2z file

    zip_archive *za = ziputils_archive_new();
    if (za == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate memory for zip_archive struct");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    if (!ziputils_reader_init_file(za, urlpath)) {
        BLOSC_TRACE_ERROR("Could not init zip_archive reader");
        ziputils_archive_free(za);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    dict_store *pds = NULL;
    int error_code = s_dict_store_alloc_urlpath(&pds, urlpath, BLOSC2_STORE_B2Z, BLOSC2_STORE_OPEN_MODE_RDONLY, NULL);
    if (error_code == 0) {
        error_code = ziputils_reader_foreach(za, pds, s_b2z_rdonly_entry);
        if (error_code == 0) {
            *ds = pds;
        } else {
            blosc2_dict_store_free(pds);
        }
    } else {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store");
    }

    ziputils_reader_end(za);
    ziputils_archive_free(za);
    return error_code;
}

static int s_open_rdonly_b2d(dict_store **ds, const uint8_t* urlpath) {
    assert(ds != NULL);
    assert(urlpath != NULL);

    struct stat st;
    if (stat((const char*)urlpath, &st) < 0) {
        BLOSC_TRACE_ERROR("Could not lstat directory");
        return BLOSC2_ERROR_FILE_OPEN;
    }
    if ((st.st_mode & S_IFMT) != S_IFDIR) {
        BLOSC_TRACE_ERROR("%s should be a directory", (const char*)urlpath);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    dict_store *pds = NULL;
    int error_code = BLOSC2_ERROR_SUCCESS;
    error_code = s_dict_store_alloc_urlpath(&pds, urlpath, BLOSC2_STORE_B2D, BLOSC2_STORE_OPEN_MODE_RDONLY, s_b2_ds_value_free_dir);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store");
        return error_code;
    }

    error_code = s_b2d_fill_pairs(pds);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not fill entries from %s", (const char*)urlpath);
        blosc2_dict_store_free(pds);
        return error_code;
    }

    *ds = pds;
    return error_code;
}


static int s_open_wronly_b2z(dict_store **ds, const uint8_t* urlpath) {

    dict_store *pds = NULL;
    uint8_t* tmpdir = NULL;
    int error_code = BLOSC2_ERROR_SUCCESS;

    error_code = s_dict_store_alloc_urlpath(&pds, urlpath, BLOSC2_STORE_B2Z, BLOSC2_STORE_OPEN_MODE_WRONLY, s_b2_ds_value_free_dir);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store");
        return error_code;
    }

    error_code = fs_create_tmp_dir((char**)&tmpdir);
    if (error_code != 0) {
        blosc2_dict_store_free(pds);
        return error_code;
    }
    pds->tmpdir = tmpdir;
    pds->tmpdir_length = strlen((const char*)tmpdir);
    *ds = pds;
    return error_code;
}

static int s_open_wronly_b2d(dict_store **ds, const uint8_t* urlpath) {

    if (MKDIR((const char*)urlpath) != 0) {
        BLOSC_TRACE_ERROR("Could not create directory at %s", (const char*)urlpath);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    dict_store *pds = NULL;
    int error_code = BLOSC2_ERROR_SUCCESS;
    error_code = s_dict_store_alloc_urlpath(&pds, urlpath, BLOSC2_STORE_B2D, BLOSC2_STORE_OPEN_MODE_WRONLY, s_b2_ds_value_free_dir);
    if (error_code != 0) {
        rmdir((const char*)urlpath);
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store");
        return error_code;
    }

    *ds = pds;
    return BLOSC2_ERROR_SUCCESS;
}


static int s_open_rdwr_b2z(dict_store **ds, const uint8_t* urlpath) {
    assert(ds != NULL && urlpath != NULL);

    bool free_pds = true;
    dict_store *pds = NULL;
    bool remove_tmpdir = true;
    uint8_t* tmpdir = NULL;
    zip_archive *za = NULL;

    int error_code = s_dict_store_alloc_urlpath(&pds, urlpath, BLOSC2_STORE_B2Z, BLOSC2_STORE_OPEN_MODE_RDWR, s_b2_ds_value_free_dir);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store");
        return error_code;
    }

    error_code = fs_create_tmp_dir((char**)&tmpdir);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not create temporal directory at %s", (const char*)urlpath);
        blosc2_dict_store_free(pds);
        return error_code;
    }
    pds->tmpdir = tmpdir;
    pds->tmpdir_length = strlen((const char*)tmpdir);

    za = ziputils_archive_new();
    if (za == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate new zip_archive");
        fs_remove_dir_recursive((const char*)tmpdir);
        blosc2_dict_store_free(pds);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    if (!ziputils_reader_init_file(za, urlpath)) {
        BLOSC_TRACE_ERROR("Could not initialize zip_archive reader where urlpath is %s", (const char*)urlpath);
        error_code = BLOSC2_ERROR_FILE_OPEN;
        goto cleanup;
    }

    error_code = ziputils_reader_foreach(za, pds, s_b2z_rdwr_entry);
    if (error_code == 0) {
        free_pds = false;
        remove_tmpdir = false;
        *ds = pds;
    }

cleanup:
    if (remove_tmpdir) {
        fs_remove_dir_recursive((const char*)tmpdir);
    }
    if (free_pds) {
        *ds = NULL;
        blosc2_dict_store_free(pds);
    }
    ziputils_reader_end(za);
    ziputils_archive_free(za);
    return error_code;
}

static int s_open_rdwr_b2d(dict_store **ds, const uint8_t* urlpath) {
    // Iterate through the directory and store keys with the localpath

    *ds = NULL;
    struct stat st = {0};
    if (stat((const char*)urlpath, &st) != 0) {
        BLOSC_TRACE_ERROR("Could not make stat over %s", (const char*)urlpath);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    if ((st.st_mode & S_IFMT) != S_IFDIR) {
        BLOSC_TRACE_ERROR("%s is not a directory", (const char*)urlpath);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    int error_code = BLOSC2_ERROR_SUCCESS;
    dict_store *pds = NULL;
    error_code = s_dict_store_alloc_urlpath(&pds, urlpath, BLOSC2_STORE_B2D, BLOSC2_STORE_OPEN_MODE_RDWR, s_b2_ds_value_free_dir);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_dict_store");
        return error_code;
    }

    error_code = s_b2d_fill_pairs(pds);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not fill entries from directory");
        blosc2_dict_store_free(pds);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    *ds = pds;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_open(dict_store** ds, const uint8_t* urlpath, b2_ds_storage_type storage_type, blosc2_store_open_mode mode) {
    assert(ds != NULL);
    assert(urlpath != NULL);
    assert(storage_type == BLOSC2_STORE_B2Z || storage_type == BLOSC2_STORE_B2D);
    // urlpath must point to a valid storage location

    // The existence policy depends on the mode: RDONLY/RDWR require the path to
    // exist, while WRONLY requires it not to.
    int inode = fs_file_exists((const char*)urlpath);
    switch (mode) {
        case BLOSC2_STORE_OPEN_MODE_RDONLY:
        case BLOSC2_STORE_OPEN_MODE_RDWR:
            if (inode != BLOSC2_ERROR_SUCCESS) {
                BLOSC_TRACE_ERROR("Cannot open %s because it does not exist", (const char*)urlpath);
                return BLOSC2_ERROR_FILE_OPEN;
            }
            break;
        case BLOSC2_STORE_OPEN_MODE_WRONLY:
            if (inode == BLOSC2_ERROR_SUCCESS) {
                BLOSC_TRACE_ERROR("Cannot open %s because it already exists", (const char*)urlpath);
                return BLOSC2_ERROR_FILE_OPEN;
            }
            break;
        default:
            return BLOSC2_ERROR_INVALID_PARAM;
    }

    if (storage_type == BLOSC2_STORE_B2Z) {
        switch (mode) {
            case BLOSC2_STORE_OPEN_MODE_RDONLY: return s_open_rdonly_b2z(ds, urlpath);
            case BLOSC2_STORE_OPEN_MODE_WRONLY: return s_open_wronly_b2z(ds, urlpath);
            case BLOSC2_STORE_OPEN_MODE_RDWR:   return s_open_rdwr_b2z(ds, urlpath);
            default: break;
        }
    } else if (storage_type == BLOSC2_STORE_B2D) {
        switch (mode) {
            case BLOSC2_STORE_OPEN_MODE_RDONLY: return s_open_rdonly_b2d(ds, urlpath);
            case BLOSC2_STORE_OPEN_MODE_WRONLY: return s_open_wronly_b2d(ds, urlpath);
            case BLOSC2_STORE_OPEN_MODE_RDWR:   return s_open_rdwr_b2d(ds, urlpath);
            default: break;
        }
    }
    return BLOSC2_ERROR_INVALID_PARAM;
}

// (note): s_get_mem_sparse is implemented directly in the switch statement in blosc2_dict_store_get
static int s_get_mem_contiguous(const dict_store *ds, b2_ds_value* value, blosc2_store_value* item) {
    assert(ds != NULL && value != NULL && item != NULL);
    assert(ds->storage_type == BLOSC2_STORE_CONTIGUOUS);
    assert(ds->mode == BLOSC2_STORE_OPEN_MODE_RDONLY);

    int64_t offset = value->f_zip.offset;
    size_t length = value->f_zip.length;
    uint8_t* ptr = &ds->urlpath[offset];
    blosc2_schunk* schunk = blosc2_schunk_from_buffer(ptr, (int64_t)length, true);
    if (schunk == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    s_blosc2_store_value_set_local(item, schunk);
    item->needs_free = true;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_get_b2x(dict_store *ds, b2_ds_value* value, blosc2_store_value* item) {
    assert(ds != NULL && value != NULL && value != NULL && item != NULL);
    assert(ds->mode == BLOSC2_STORE_OPEN_MODE_RDONLY || ds->mode == BLOSC2_STORE_OPEN_MODE_RDWR);
    assert(ds->storage_type == BLOSC2_STORE_B2Z || ds->storage_type == BLOSC2_STORE_B2D);

    bool free_path = false;
    int64_t offset = 0;
    uint8_t* path = NULL;

    switch (ds->mode) {
    case BLOSC2_STORE_OPEN_MODE_RDONLY:
        if (ds->storage_type == BLOSC2_STORE_B2Z) {
            offset = value->f_zip.offset;
            path = ds->urlpath;
            break;
        }
        /* Intentional fallthrough */
    case BLOSC2_STORE_OPEN_MODE_RDWR:{
        char* concat = NULL;
        const uint8_t* base = (ds->storage_type == BLOSC2_STORE_B2Z) ? ds->tmpdir : ds->urlpath;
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
        s_blosc2_store_value_set_local(item, schunk);
        item->needs_free = true;
    }
    if (free_path) free((void*)path);
    return error_code;
}

static int s_get_from_value(dict_store* ds, b2_ds_value* value, blosc2_store_value* item) {
    assert(ds != NULL && value != NULL && item != NULL);
    assert(ds->mode != BLOSC2_STORE_OPEN_MODE_WRONLY);

    int rc = BLOSC2_ERROR_SUCCESS;
    switch (ds->storage_type) {
    case BLOSC2_STORE_SPARSE:
        s_blosc2_store_value_set_local(item, value->f_mem.schunk);
        item->needs_free = false;  // borrowed from the caller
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
    assert(ds != NULL || key != NULL || schunk != NULL);
    assert(ds->mode != BLOSC2_STORE_OPEN_MODE_RDONLY);
    assert(ds->storage_type == BLOSC2_STORE_B2Z || ds->storage_type == BLOSC2_STORE_B2D);
    // Also, key is malloc-ed

    int rc = BLOSC2_ERROR_SUCCESS;

    uint8_t* localpath = NULL;
    size_t localpath_length = 0;

    b2_ds_value* value = hash_map_get(&ds->map, key);
    bool owns_localpath = value == NULL;
    if (value != NULL) {
        localpath = value->f_dir.localpath;
        localpath_length = value->f_dir.localpath_length;
    } else {
        rc = s_add_extension_to_key(key, schunk, &localpath, &localpath_length);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not add extension to %s", (const char*)key);
            goto cleanup;
        }
    }

    // Build full path
    char* full_path = NULL;
    const uint8_t* base = (ds->storage_type == BLOSC2_STORE_B2Z) ? ds->tmpdir : ds->urlpath;
    rc = fs_path_join((const char*)base, (const char*)localpath, &full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not allocate memory for path concatenation");
        goto cleanup;
    }
    rc = fs_create_dir_recursive((const char*)full_path);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create recursively the directory");
        free(full_path);
        goto cleanup;
    }
    if (fs_atomic_schunk_write((const char*)full_path, schunk) < 0) {
        BLOSC_TRACE_ERROR("Could not write atomically the schunk to %s", (const char*)full_path);
        free(full_path);
        rc = BLOSC2_ERROR_FILE_WRITE;
        goto cleanup;
    }
    free(full_path);
    if (value == NULL) {
        b2_ds_value v = {0};
        v.f_dir.localpath = localpath;
        v.f_dir.localpath_length = localpath_length;
        rc = hash_map_set(&ds->map, key, &v);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not set hash");
            goto cleanup;
        }
        owns_localpath = false;
    }
cleanup:
    if (owns_localpath) free(localpath);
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

    const uint8_t* buffer = dstore->urlpath;
    size_t buffer_size = dstore->urlpath_length;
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

#ifndef _WIN32
    // Make sure the new archive is on disk before replacing the destination
    error_code = fs_sync_file(tmp_file_path);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("Could not synchronize the temporal archive");
        goto cleanup;
    }
#endif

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

static int s_persist_embed_store( blosc2_embed_store* estore, const uint8_t* urlpath, size_t urlpath_length ) {
    assert(estore != NULL);
    assert(urlpath != NULL);

    (void)urlpath_length;  // no longer needed now that the path is built with fs_path_join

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

static int s_to_b2z_from_b2d(dict_store *ds, const uint8_t* destination_urlpath) {
    assert(ds != NULL && destination_urlpath != NULL);

    if (ds->estore != NULL && blosc2_embed_store_get_length(ds->estore) > 0 &&
        ds->mode != BLOSC2_STORE_OPEN_MODE_RDONLY) {
        int rc = s_persist_embed_store(ds->estore, ds->urlpath, ds->urlpath_length);
        if (rc < 0) {
            return rc;
        }
    }

    if (!ziputils_archive_directory(ds->urlpath, destination_urlpath)) {
        BLOSC_TRACE_ERROR("Could not archive directory %s from b2z", (const char*)destination_urlpath);
        return BLOSC2_ERROR_FAILURE;
    }
    return BLOSC2_ERROR_SUCCESS;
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
        rc = s_add_extension_to_key(key, schunk, &key_with_extension, NULL);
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
    if (rc == 0 && ds->estore != NULL && blosc2_embed_store_get_length(ds->estore) > 0) {
        rc = s_persist_embed_store(ds->estore, destination_urlpath, 0);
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
        rc = s_add_extension_to_key(key, item.schunk, &key_with_extension, NULL);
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

    if (rc == 0 && ds->estore != NULL && blosc2_embed_store_get_length(ds->estore) > 0) {
        rc = s_persist_embed_store(ds->estore, (const uint8_t*)tmp_dir_path, 0);
    }

    if (rc == 0) {
        // Atomically move the staged directory into place. The destination was
        // checked to be absent by blosc2_dict_store_to_b2d().
        rc = fs_atomic_file_rename(tmp_dir_path, (const char*)destination_urlpath);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not atomically rename %s to %s", tmp_dir_path, (const char*)destination_urlpath);
        } else {
            renamed = true;
#ifndef _WIN32
            // Make sure the rename is durable before reporting success
            (void)fs_sync_parent_dir((const char*)destination_urlpath);
#endif
        }
    }

    if (!renamed) {
        BLOSC_TRACE_ERROR("There was an error creating a b2d from a contiguous DictStore");
        fs_remove_dir_recursive(tmp_dir_path);
    }
    free(tmp_dir_path);
    return rc;
}

static int s_to_b2d_from_b2z(dict_store *ds, const uint8_t* destination_urlpath) {
    assert(ds != NULL && destination_urlpath != NULL);

    int error_code = BLOSC2_ERROR_SUCCESS;

    switch (ds->mode) {
        case BLOSC2_STORE_OPEN_MODE_RDONLY: {
            BLOSC_TRACE_ERROR("Cannot write to the filesystem in RDONLY mode");
            error_code = BLOSC2_ERROR_FILE_WRITE;
            break;
        }
        case BLOSC2_STORE_OPEN_MODE_WRONLY:
        case BLOSC2_STORE_OPEN_MODE_RDWR: {
            hash_map_iter iter = {0};
            hash_map_iter* piter = &iter;
            hash_map_iter_init(piter, &ds->map);

            const uint8_t* tmpdir = ds->tmpdir;

            while (hash_map_iter_next(piter)) {
                b2_ds_value* value = hash_map_iter_get_value(piter);
                const uint8_t* localpath = value->f_dir.localpath;

                char* full_path_origin = NULL;
                error_code = fs_path_join((const char*)tmpdir, (const char*)localpath, &full_path_origin);
                if (error_code != 0) {
                    BLOSC_TRACE_ERROR("Could not build the source path");
                    break;
                }
                char* full_path_destination = NULL;
                error_code = fs_path_join((const char*)destination_urlpath, (const char*)localpath, &full_path_destination);
                if (error_code != 0) {
                    BLOSC_TRACE_ERROR("Could not build the destination path");
                    free(full_path_origin);
                    break;
                }
                if (fs_create_dir_recursive((const char*)full_path_destination) != 0) {
                    BLOSC_TRACE_ERROR("Could not create directories at %s", (const char*)full_path_destination);
                    free(full_path_origin);
                    free(full_path_destination);
                    error_code = BLOSC2_ERROR_FAILURE;
                    break;
                }

                blosc2_schunk* schunk = blosc2_schunk_open((const char*)full_path_origin);
                if (schunk == NULL) {
                    BLOSC_TRACE_ERROR("Could not read schunk from %s", (const char*)full_path_origin);
                    free(full_path_origin);
                    free(full_path_destination);
                    error_code = BLOSC2_ERROR_FILE_READ;
                    break;
                }
                if (blosc2_schunk_to_file(schunk, (const char*)full_path_destination) < 0) {
                    BLOSC_TRACE_ERROR("Could not write schunk to %s", (const char*)full_path_destination);
                    blosc2_schunk_free(schunk);
                    free(full_path_origin);
                    free(full_path_destination);
                    error_code = BLOSC2_ERROR_FILE_WRITE;
                    break;
                }
                blosc2_schunk_free(schunk); // Free memory allocated
                free(full_path_origin);
                free(full_path_destination);
            }
            break;
        }
    }

    if (error_code == BLOSC2_ERROR_SUCCESS && ds->estore != NULL &&
        blosc2_embed_store_get_length(ds->estore) > 0) {
        error_code = s_persist_embed_store(ds->estore, destination_urlpath, 0);
    }

    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not convert the b2z dictionary to a b2d directory");
        if (fs_file_exists((const char*)destination_urlpath) == BLOSC2_ERROR_SUCCESS) {
            fs_remove_dir_recursive((const char*)destination_urlpath);
        }
    }

    return error_code;
}

static int s_remove_b2x(dict_store* ds, const uint8_t* key) {
    assert(ds != NULL && key != NULL);
    assert(ds->mode != BLOSC2_STORE_OPEN_MODE_RDONLY);
    assert(ds->storage_type == BLOSC2_STORE_B2Z || ds->storage_type == BLOSC2_STORE_B2D);

    b2_ds_value* value = hash_map_get(&ds->map, key);
    if (value == NULL) {
        // The key was not found, so there is nothing to remove
        return BLOSC2_ERROR_SUCCESS;
    }

    uint8_t* localpath = value->f_dir.localpath;

    char* full_path = NULL;
    const uint8_t* base = (ds->storage_type == BLOSC2_STORE_B2Z) ? ds->tmpdir : ds->urlpath;
    int error_code = fs_path_join((const char*)base, (const char*)localpath, &full_path);
    if (error_code != BLOSC2_ERROR_SUCCESS) {
        BLOSC_TRACE_ERROR("Could not allocate memory to create path");
        return error_code;
    }

    if (blosc2_remove_urlpath(full_path) != 0) {
        BLOSC_TRACE_ERROR("Could not remove %s", full_path);
        error_code = BLOSC2_ERROR_FILE_REMOVE;
    }

    free((void*)full_path);
    if (error_code == BLOSC2_ERROR_SUCCESS) {
        // Only drop the in-memory entry once the file is gone, so that a failed
        // removal leaves both the index and the filesystem consistent. This also
        // frees the value (and its localpath) through the hash_map's free_value
        // callback.
        hash_map_remove(&ds->map, key);
    }
    return error_code;
}

static int s_close_b2z( dict_store *ds ) {
    assert(ds != NULL);
    int error_code = BLOSC2_ERROR_SUCCESS;
    switch (ds->mode) {
        case BLOSC2_STORE_OPEN_MODE_RDONLY: return BLOSC2_ERROR_SUCCESS;
        case BLOSC2_STORE_OPEN_MODE_WRONLY:
        case BLOSC2_STORE_OPEN_MODE_RDWR: {
            // Compress temporal directory
            if (ds->estore != NULL) {
                error_code = s_persist_embed_store(ds->estore, ds->tmpdir, ds->tmpdir_length);
                if (error_code < 0) {
                    BLOSC_TRACE_ERROR("Could not persist EmbedStore when closing B2Z");
                    break;
                }
            }
            uint8_t* tmp_file_path = NULL;
            int fd = fs_create_tmp_file((const char*)ds->urlpath, (char**)&tmp_file_path);
            if (fd < 0) {
                BLOSC_TRACE_ERROR("Could not create a temporal file to persist the B2Z");
                error_code = fd;
                break;
            }
            CLOSE(fd);

            if (!ziputils_archive_directory(ds->tmpdir, tmp_file_path)) {
                BLOSC_TRACE_ERROR("Could not archive directory");
                blosc2_remove_urlpath((const char*)tmp_file_path);
                free(tmp_file_path);
                error_code = BLOSC2_ERROR_FILE_WRITE;
                break;
            }

#ifndef _WIN32
            // Make sure the new archive is on disk before replacing the original
            error_code = fs_sync_file((const char*)tmp_file_path);
            if (error_code < 0) {
                BLOSC_TRACE_ERROR("Could not synchronize the temporal archive");
                blosc2_remove_urlpath((const char*)tmp_file_path);
                free(tmp_file_path);
                break;
            }
#endif

            // Atomic rename
            error_code = fs_atomic_file_rename((const char*)tmp_file_path, (const char*)ds->urlpath);
            if (error_code < 0) {
                BLOSC_TRACE_ERROR("Could not atomically rename file when closing B2Z");
                blosc2_remove_urlpath((const char*)tmp_file_path);
                free(tmp_file_path);
                break;
            }

#ifndef _WIN32
            (void)fs_sync_parent_dir((const char*)ds->urlpath);
#endif

            // Remove temporal directory
            error_code = fs_remove_dir_recursive((const char*)ds->tmpdir);
            if (error_code < 0) {
                BLOSC_TRACE_ERROR("Could not remove directory recursively");
                free(tmp_file_path);
                break;
            }

            free(tmp_file_path);

            break;
        }
        default: return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not close B2Z");
    }
    return error_code;
}

static int s_close_b2d(dict_store* ds) {
    assert(ds != NULL);
    int rc = BLOSC2_ERROR_SUCCESS;
    if ((ds->mode == BLOSC2_STORE_OPEN_MODE_WRONLY || ds->mode == BLOSC2_STORE_OPEN_MODE_RDWR) &&
        ds->estore != NULL) {
        rc = s_persist_embed_store(ds->estore, ds->urlpath, ds->urlpath_length);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not persist EmbedStore while closing B2D");
        }
    }
    return rc;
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

    int rc = blosc2_embed_store_remove(estore, key);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not remove element with key '%s' from EmbedStore to overwrite it later", (const char*)key);
    }
    rc = blosc2_embed_store_set(estore, key, value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("There was an error while inserting SChunk to DictStore's inner EmbedStore with key '%s'", (const char*)key);
        return rc;
    }
    return EMBED_INSERTED;
}

static int s_add_meta_to_estore(blosc2_embed_store* estore, const char* name) {
    assert(estore != NULL);
    assert(blosc2_meta_exists(estore->schunk, name) < 0);

    uint8_t* content = NULL;
    size_t content_len = 0;
    int rc = msgpack_container_serialize_version(B2DICT_DEFAULT_VERSION, &content, &content_len);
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

/* == END Static functions (and some constants) == */

int blosc2_dict_store_new(blosc2_dict_store** dstore, const uint8_t* urlpath, blosc2_embed_store* estore, int64_t threshold) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("blosc2_dict_store pointer cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *dstore = NULL;

    b2_ds_storage_type storage_type = BLOSC2_STORE_SPARSE;
    blosc2_store_open_mode open_mode = BLOSC2_STORE_OPEN_MODE_RDWR;
    cb_free_value cb = NULL;

    if (urlpath != NULL) {
        if (!string_has_extension(urlpath, b2z_extension) && !string_has_extension(urlpath, b2d_extension)) {
            BLOSC_TRACE_ERROR("urlpath must contain an extension, either b2z or b2d");
            return BLOSC2_ERROR_INVALID_PARAM;
        }
        if (urlpath[0] == '\0' || fs_file_exists((const char*)urlpath) == BLOSC2_ERROR_SUCCESS) {
            BLOSC_TRACE_ERROR("urlpath cannot be equal to the empty string");
            return BLOSC2_ERROR_INVALID_PARAM;
        }

        storage_type = s_get_storage_type_from_extension(urlpath);
        if ((int)storage_type == -1) {
            BLOSC_TRACE_ERROR("Could not infer storage type from urlpath, a valid extension must be provided");
            return BLOSC2_ERROR_INVALID_PARAM;
        }
        if (storage_type == BLOSC2_STORE_B2Z || storage_type == BLOSC2_STORE_B2D) {
            cb = s_b2_ds_value_free_dir;
        }
    }

    dict_store* ds = NULL;
    int rc = BLOSC2_ERROR_SUCCESS;
    if (urlpath != NULL) {
        rc = s_dict_store_alloc_urlpath(&ds, urlpath, storage_type, open_mode, cb);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not allocate memory for DictStore");
            return rc;
        }
        if (storage_type == BLOSC2_STORE_B2Z) {
            uint8_t* tmpdir = NULL;
            if ((rc = fs_create_tmp_dir((char**)&tmpdir)) != 0) {
                BLOSC_TRACE_ERROR("Could not create temporal directory");
                blosc2_dict_store_free(ds);
                return rc;
            }
            ds->tmpdir = tmpdir;
            ds->tmpdir_length = strlen((const char*)tmpdir);
        } else {
            rc = fs_mkdir((const char*)urlpath);
            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not create directory at %s", (const char*)urlpath);
                blosc2_dict_store_free(ds);
                return rc;
            }
        }
    } else {
        rc = s_dict_store_alloc(&ds, cb);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not allocate memory for DictStore");
            return rc;
        }
        ds->storage_type = storage_type;
        ds->mode = open_mode;
    }

    if (estore != NULL) {
        if (blosc2_meta_exists(estore->schunk, b2dict_meta) < 0) {
            // It does not exist
            rc = s_add_meta_to_estore(estore, b2dict_meta);
            if (rc < 0) {
                BLOSC_TRACE_ERROR("Could not set meta '%s' to the inner EmbedStore", b2dict_meta);
                blosc2_dict_store_free(ds);
                return rc;
            }
        }
        ds->estore = estore;
    } else if (threshold >= 0) {
        // Create new EmbedStore
        blosc2_embed_store* new_estore = NULL;
        rc = blosc2_embed_store_new(&new_estore, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE, BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not create EmbedStore for the DicStore");
            blosc2_dict_store_free(ds);
            return rc;
        }
        rc = s_add_meta_to_estore(new_estore, b2dict_meta);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not set meta '%s' to the inner EmbedStore", b2dict_meta);
            blosc2_dict_store_free(ds);
            return rc;
        }
        ds->estore = new_estore;
    } // else ds->estore == NULL (calloc does that for us)
    ds->threshold = threshold;

    *dstore = ds;
    return rc;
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

    b2_ds_storage_type storage_type = s_get_storage_type_from_extension(urlpath);
    if ((int)storage_type == -1) { // error
        BLOSC_TRACE_ERROR("Could not infer the storage type from the urlpath's extension");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    blosc2_dict_store* tmp_dstore = NULL;
    int error_code = s_open(&tmp_dstore, urlpath, storage_type, mode);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not open %s", (const char*)urlpath);
        return error_code;
    }

    error_code = s_try_load_embed_store(tmp_dstore, io);
    if (error_code < 0) {
        BLOSC_TRACE_ERROR("There was an error while attempting to load the EmbedStore");
        blosc2_dict_store_free(tmp_dstore);
        return error_code;
    }
    *dstore = tmp_dstore;

    return error_code;
}

int blosc2_dict_store_close(blosc2_dict_store *dstore) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("blosc2_dict_store pointer must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }

    switch (dstore->storage_type) {
        case BLOSC2_STORE_CONTIGUOUS:
        case BLOSC2_STORE_SPARSE: {
            return BLOSC2_ERROR_SUCCESS;
        }
        case BLOSC2_STORE_B2Z: {
            int error_code = s_close_b2z(dstore);
            if (error_code != 0) {
                BLOSC_TRACE_ERROR("Could not close B2Z DictStore");
            }
            return error_code;
        }
        case BLOSC2_STORE_B2D: {
            int error_code = s_close_b2d(dstore);
            if (error_code != 0) {
                BLOSC_TRACE_ERROR("Could not close B2D DictStore");
            }
            return error_code;
        }
        default: {
            BLOSC_TRACE_ERROR("DictStore was neither in memory, nor a B2Z storage, nor a B2D storage");
            return BLOSC2_ERROR_INVALID_PARAM;
        }
    }
}

void blosc2_dict_store_free(blosc2_dict_store* dstore) {
    assert(dstore != NULL);
    hash_map_free_struct(&dstore->map);
    if (dstore->urlpath != NULL && dstore->storage_type != BLOSC2_STORE_CONTIGUOUS) free(dstore->urlpath);
    if (dstore->tmpdir != NULL) free(dstore->tmpdir);
    if (dstore->estore != NULL) blosc2_embed_store_free(dstore->estore); // Remember that dstore->estore could be NULL
    free(dstore);
}

size_t blosc2_dict_store_get_length(blosc2_dict_store *dstore) {
    assert(dstore != NULL);
    size_t length = dstore->map.length;
    if (dstore->estore != NULL) {
        length += blosc2_embed_store_get_length(dstore->estore);
    }
    return length;
}

size_t blosc2_dict_store_get_capacity(blosc2_dict_store *dstore) {
    assert(dstore != NULL);
    return dstore->map.capacity;
}

blosc2_store_open_mode blosc2_dict_store_get_open_mode(blosc2_dict_store *dstore) {
    assert(dstore != NULL);
    return dstore->mode;
}

bool blosc2_dict_store_contains_key(const blosc2_dict_store* dstore, const uint8_t* key) {
    if (dstore == NULL || key == NULL) return false;

    bool contains = false;
    if (dstore->estore != NULL && blosc2_embed_store_contains_key(dstore->estore, key)) {
        contains = true;
    } else {
        contains = hash_map_contains_key(&dstore->map, key);
    }
    return contains;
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
    if (fs_file_exists((const char*)destination_urlpath) == 0) {
        BLOSC_TRACE_ERROR("%s already exists in the filesystem, aborting...", (const char*)destination_urlpath);
        return BLOSC2_ERROR_FILE_WRITE;
    }

    int error_code = BLOSC2_ERROR_SUCCESS;
    switch (dstore->storage_type) {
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
            error_code = s_to_b2z_from_b2d(dstore, destination_urlpath);
            break;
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
    if (fs_file_exists((const char*)destination_urlpath) == 0) {
        BLOSC_TRACE_ERROR("%s already exists in the filesystem, aborting...", (const char*)destination_urlpath);
        return BLOSC2_ERROR_FILE_WRITE;
    }
    int error_code = BLOSC2_ERROR_SUCCESS;
    switch (dstore->storage_type) {
        case BLOSC2_STORE_SPARSE: {
            error_code = s_to_b2d_from_sparse(dstore, destination_urlpath);
            break;
        }
        case BLOSC2_STORE_CONTIGUOUS: {
            error_code = s_to_b2d_from_contiguous(dstore, destination_urlpath);
            break;
        }
        case BLOSC2_STORE_B2Z: {
            error_code = s_to_b2d_from_b2z(dstore, destination_urlpath);
            break;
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
    if (dstore->storage_type == BLOSC2_STORE_B2D || dstore->storage_type == BLOSC2_STORE_B2Z || dstore->storage_type == BLOSC2_STORE_CONTIGUOUS) {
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

    int error_code = s_zip_write_all_pairs(dstore, za);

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
    bool free_dict_store = true;

    zip_archive *za = ziputils_archive_new();
    if (za == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate space for zip_archive");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    if (!ziputils_reader_init_heap(za, buffer, size)) {
        BLOSC_TRACE_ERROR("Could not init zip_archive reader from buffer");
        ziputils_archive_free(za);
        return BLOSC2_ERROR_FAILURE;
    }

    dict_store *ds = NULL;
    int error_code = s_dict_store_alloc(&ds, NULL);
    if (error_code != 0) {
        BLOSC_TRACE_ERROR("Could not allocate space for the blosc2_dict_store structure");
        free_dict_store = false;
        goto cleanup;
    }
    ds->storage_type = BLOSC2_STORE_CONTIGUOUS;
    ds->mode = BLOSC2_STORE_OPEN_MODE_RDONLY;
    ds->urlpath = buffer;
    ds->urlpath_length = size;

    error_code = ziputils_reader_foreach(za, ds, s_b2z_heap_entry);

    // Get EmbedStore
    b2_ds_value* value = hash_map_get(&ds->map, b2e_name_extensionless);
    if (value != NULL) {
        int64_t offset = value->f_zip.offset;
        size_t length = value->f_zip.length;
        blosc2_schunk* schunk = blosc2_schunk_from_buffer(&ds->urlpath[offset], (int64_t)length, true);
        if (schunk == NULL) {
            BLOSC_TRACE_ERROR("Could not get EmbedStore from buffer");
            error_code = BLOSC2_ERROR_FAILURE;
            goto cleanup;
        }
        blosc2_embed_store* estore = NULL;
        error_code = blosc2_embed_store_from_schunk(&estore, schunk, false);
        if (error_code < 0) {
            BLOSC_TRACE_ERROR("Could not get EmbedStore from SChunk");
            blosc2_schunk_free(schunk);
            goto cleanup;
        }
        estore->mode = ds->mode;
        ds->estore = estore;
        hash_map_remove(&ds->map, b2e_name_extensionless);
    }

    if (error_code == 0) {
        free_dict_store = false;
        *dstore = ds;
    }

cleanup:
    ziputils_reader_end(za);
    ziputils_archive_free(za);
    if (free_dict_store) blosc2_dict_store_free(ds);

    return error_code;
}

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

int blosc2_dict_store_get(blosc2_dict_store* dstore, const uint8_t* key, blosc2_store_value* item) {
    if (dstore == NULL || key == NULL || item == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (dstore->mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        BLOSC_TRACE_ERROR("Cannot access items in WRONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *item = (blosc2_store_value){0};

    int error_code = BLOSC2_ERROR_SUCCESS;


    // EmbedStore
    if (dstore->estore != NULL) {
        error_code = blosc2_embed_store_get(dstore->estore, key, item);
        if (error_code == BLOSC2_ERROR_SUCCESS) {
            return BLOSC2_ERROR_SUCCESS;
        }
        if (error_code != BLOSC2_ERROR_NOT_FOUND && error_code < 0) {
            BLOSC_TRACE_ERROR("Element could not be retrieved from EmbedStore");
            return error_code;
        }
        // The element was not found.
    }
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
    if (ds->mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot call set when open_mode is RDONLY");
        return BLOSC2_ERROR_FAILURE;
    }
    if (key[0] == '\0') {
        BLOSC_TRACE_ERROR("key cannot be equal to the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int error_code = BLOSC2_ERROR_SUCCESS;

    // EmbedStore
    if (ds->estore != NULL) {
        error_code = s_try_set_value_in_embed(ds->estore, ds->threshold, key, value);
        if (error_code < 0) {
            BLOSC_TRACE_ERROR("The element was suitable for insertion, but it couldn't be inserted");
            return error_code;
        }
        if (error_code == EMBED_INSERTED) {
            // The EmbedStore owns the key now: drop any stale copy from the map
            // (or its backing file) so the key lives in a single level.
            switch (ds->storage_type) {
                case BLOSC2_STORE_SPARSE:
                    hash_map_remove(&ds->map, key);
                    error_code = BLOSC2_ERROR_SUCCESS;
                    break;
                case BLOSC2_STORE_B2Z:
                case BLOSC2_STORE_B2D:
                    error_code = s_remove_b2x(ds, key);
                    break;
                default:
                    error_code = BLOSC2_ERROR_SUCCESS;
                    break;
            }
            return error_code;
        }
        // EMBED_NOT_INSERTED
    } else if (value->tag == BLOSC2_STORE_VALUE_REMOTE) {
        BLOSC_TRACE_ERROR("Cannot estore remote value if no EmbedStore was created for this DictStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    // EmbedStore END

    blosc2_schunk* container = value->schunk;
    // Try insert it in the DictStore
    switch (ds->storage_type) {
        case BLOSC2_STORE_SPARSE: {
            b2_ds_value v = {0};
            v.f_mem.schunk = value->schunk;
            error_code = hash_map_set(&ds->map, key, &v);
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

    // The map owns the key now: drop any stale copy from the EmbedStore.
    if (error_code == BLOSC2_ERROR_SUCCESS && ds->estore != NULL &&
        blosc2_embed_store_contains_key(ds->estore, key)) {
        error_code = blosc2_embed_store_remove(ds->estore, key);
    }

    return error_code;
}

int64_t blosc2_dict_store_get_threshold(blosc2_dict_store* dstore) {
    assert(dstore != NULL);
    return dstore->threshold;
}

int blosc2_dict_store_set_threshold(blosc2_dict_store* dstore, int64_t threshold) {
    if (dstore == NULL) {
        BLOSC_TRACE_ERROR("dstore cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    // Threshold can be <= 0, in that case, it is assumed that the user does not want to use the EmbedStore anymore.
    dstore->threshold = threshold;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_dict_store_remove( blosc2_dict_store* ds, const uint8_t* key ) {
    if (ds == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (ds->mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot remove elements in RDONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    int error_code = BLOSC2_ERROR_SUCCESS;

    // EmbedStore
    if (ds->estore != NULL && blosc2_embed_store_contains_key(ds->estore, key)) {
        error_code = blosc2_embed_store_remove(ds->estore, key);
        if (error_code < 0) {
            BLOSC_TRACE_ERROR("Item was found in the DictStore's inner EmbedStore, but could not be removed");
        }
        return error_code;
    }
    // EmbedStore END

    switch (ds->storage_type) {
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

const uint8_t* blosc2_dict_store_iter_get_key( blosc2_dict_store_iter *iter ) {
    assert(iter != NULL);
    if (iter->state == B2_DS_ITER_EMBED) {
        return blosc2_embed_store_iter_get_key(&iter->embed_iter);
    }
    return hash_map_iter_get_key(&iter->map_iter);
}

int blosc2_dict_store_iter_get_container( blosc2_dict_store_iter *iter, blosc2_store_value* item ) {
    if (iter == NULL || item == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (iter->dstore->mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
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
