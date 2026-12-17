/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#ifndef BLOSC_UTILS_STORES_H
#define BLOSC_UTILS_STORES_H

#include <stdint.h>

extern const uint8_t b2e_name[];
extern const uint8_t b2nd_extension[];
extern const uint8_t schunk_extension[];
extern const uint8_t object_array_extension[];
extern const uint8_t object_array_old_meta[];
extern const uint8_t object_array_new_meta[];
extern const uint8_t batch_array_extension[];
extern const uint8_t batch_array_meta[];
extern const uint8_t b2z_extension[];
extern const uint8_t b2d_extension[];
extern const char b2embed[];
extern const char b2embed_msgpack_vlmeta[];

/* Borrow the extension selected by the SChunk's metalayers. BatchArray takes
 * precedence over b2nd; untyped SChunks use b2f. schunk must be non-NULL. */
const uint8_t* b2_store_schunk_extension(blosc2_schunk* schunk);

/*
 * Persist a store metadata container as a reserved vlmeta of the given
 * EmbedStore. Passing NULL removes the key. The destination must be writable.
 * The document is a MessagePack map[str, bin] of original compressed Blosc
 * buffers; the outer vlmeta uses clevel=0. Loading copies compressed values
 * without decompressing or recompressing them. A missing key yields NULL.
 */
int b2_store_vlmeta_save(blosc2_embed_store* estore, const char* key,
                         const blosc2_store_vlmeta* vlmeta);
int b2_store_vlmeta_load(blosc2_embed_store* estore, const char* key,
                         blosc2_store_vlmeta** vlmeta);

typedef enum {
    BLOSC2_STORE_SPARSE,
    BLOSC2_STORE_CONTIGUOUS,
    BLOSC2_STORE_B2Z,
    BLOSC2_STORE_B2D,
}b2_storage_type;

// This struct is declared here because both the DictStore and the TreeStore need it
typedef union {
    struct {
        blosc2_schunk* schunk;
    }f_mem;
    struct {
        int64_t offset;
        size_t length;
    }f_zip;
    struct {
        uint8_t* localpath;
        size_t localpath_length;
    }f_dir;
}b2_store_persistence_value;

/**
 * Shared disk persistence for DictStore and TreeStore, independent of their indexes.
 * The caller validates and selects B2D or B2Z before calling init or open.
 * SPARSE and CONTIGUOUS storage are managed by the caller.
 */
typedef struct {
    uint8_t* urlpath;
    uint8_t* tmpdir;

    blosc2_embed_store* estore;
    int64_t threshold;
    blosc2_store_open_mode mode;
    b2_storage_type storage_type;
}b2_store_persistence;

typedef enum {
    B2_STORE_WRITE_EMBEDDED,
    B2_STORE_WRITE_FILE,
}b2_store_persistence_write_target;

int b2_store_persistence_init(
    b2_store_persistence* storage,
    b2_storage_type type,
    blosc2_store_open_mode mode,
    const uint8_t* urlpath,
    blosc2_embed_store* estore,
    int64_t threshold);

// Also accepts a zero-initialized object or one left by a failed init or open.
void b2_store_persistence_destroy(b2_store_persistence* storage);

/*
 * Roll back a failed initialization: remove tmpdir and, for B2D WRONLY,
 * urlpath; release the storage resources; and zero the struct.
 *
 * If out_estore is non-NULL, ownership of the EmbedStore is returned through
 * it. Otherwise the EmbedStore is freed along with the other resources.
 */
int b2_store_persistence_abort(b2_store_persistence* storage, blosc2_embed_store** out_estore);

/*
 * Adds or updates a user-defined metalayer in the EmbedStore's backing
 * SChunk. The reserved "b2embed" version metalayer cannot be replaced here.
 * The content buffer is borrowed; the metadata API stores its own copy.
 */
int b2_store_persistence_set_embed_meta(
    b2_store_persistence* storage,
    const uint8_t* meta_key,
    const uint8_t* content,
    size_t content_size);

// If this function returns an error code, then target should be ignored
int b2_store_persistence_write(
    const b2_store_persistence* storage,
    const uint8_t* key, // This is needed in case the value is stored in the EmbedStore
    const uint8_t* relative_path, // Canonical member name, '/' separators, no root or dot segments.
    blosc2_store_value* value,
    b2_store_persistence_write_target* target);

/* Finish a move across tiers or extensions. On failure discard the newly
 * written member and leave the old index entry in place. */
int b2_store_finish_move(const b2_store_persistence* storage, const uint8_t* key,
                         const uint8_t* old_path, const uint8_t* new_path);

// In case the file is not found it successfully returns, in case it finds the file but can't remove it, returns an error
int b2_store_persistence_remove_file(const b2_store_persistence* storage, const uint8_t* relative_path);

/* Publish B2Z without removing tmpdir: destroy releases the EmbedStore first,
 * then removes its backing directory. */
int b2_store_persistence_flush(b2_store_persistence* storage);

/* Convert an opened B2Z storage to a new B2D directory. */
int b2_store_persistence_to_b2d(
    b2_store_persistence* storage,
    const uint8_t* destination_urlpath);

/* Convert an opened B2D storage to a new B2Z archive. */
int b2_store_persistence_to_b2z(
    b2_store_persistence* storage,
    const uint8_t* destination_urlpath);

/*
 * Convert a contiguous ZIP buffer to a new B2D directory or B2Z archive.
 * The buffer is borrowed and must contain the required root-level embed.b2e.
 */
int b2_store_to_b2d_from_buffer(
    const uint8_t* buffer,
    size_t buffer_size,
    const uint8_t* destination_urlpath);

int b2_store_to_b2z_from_buffer(
    const uint8_t* buffer,
    size_t buffer_size,
    const uint8_t* destination_urlpath);

typedef struct {
    uint8_t* filename; // Canonical relative member name using '/'; on_entry owns and frees it.
    int64_t offset; // ZIP member offset, or -1 for a file in the working directory.
    size_t length;
}b2_store_disk_entry;

typedef int (*b2_store_open_entry_fn)(void* ctx, b2_store_disk_entry* entry);

int b2_store_open_buffer(b2_store_persistence* storage, void* buffer, size_t size,
                         b2_store_open_entry_fn on_entry, void* ctx, bool recursive);
/*
 * It does not follow subdirectories, in other words, it just takes into account the first level of a B2D store
 */
int b2_store_persistence_open(
    b2_store_persistence* storage,
    b2_storage_type storage_type,
    const uint8_t* urlpath,
    blosc2_store_open_mode mode,
    blosc2_io* io,
    b2_store_open_entry_fn on_entry,
    void* ctx);

/*
 * This does exactly the same as the previous function but, if it sees a directory in the urlpath, it will recursively
 * descend to it. This is ideal if some store wants to take into account de different subdirectories in a B2D
 */
int b2_store_persistence_open_recursive(
    b2_store_persistence* storage,
    b2_storage_type storage_type,
    const uint8_t* urlpath,
    blosc2_store_open_mode mode,
    blosc2_io* io,
    b2_store_open_entry_fn on_entry,
    void* ctx);



#endif //BLOSC_UTILS_STORES_H
