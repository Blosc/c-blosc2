/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#ifndef BLOSC_DICT_STORE_PRIVATE_H
#define BLOSC_DICT_STORE_PRIVATE_H

#include <embed-store/embed-store-private.h>
#include <utils/hash_map.h>
#include <utils/stores.h>

/* Internal physical-name encoding, shared with the DictStore format tests.
 * The escaped copy belongs to the caller and must be freed with free(). */
int priv_dict_store_key_escape(const uint8_t* key, uint8_t** escaped);
/* Decode in place; the buffer is unspecified on error. */
int priv_dict_store_key_unescape_inplace(uint8_t* name);

// The discriminator is the blosc2_store_open_mode and the b2_ds_storage_type
typedef union {
    struct {
        int64_t offset;
        size_t length;
    }f_zip;

    struct {
        uint8_t* localpath; // (note): Localpath is used to store de filesystem path of the file associated in the key
    }f_dir;

    struct {
        blosc2_schunk* schunk;
    }f_mem;
}b2_ds_value;

typedef enum {
    B2_DS_VLMETA_ABSENT = 0,
    B2_DS_VLMETA_UNLOADED,
    B2_DS_VLMETA_LOADED,
} b2_ds_vlmeta_state;

struct blosc2_dict_store {
    hash_map map;
    b2_store_persistence store_storage;
    size_t buffer_size; // Used only when store_storage.urlpath is a borrowed contiguous buffer.
    // Non-NULL exactly when vlmeta_state is LOADED. ABSENT may still have a
    // persisted entry pending deletion; UNLOADED preserves the existing entry.
    blosc2_store_vlmeta* vlmeta;
    b2_ds_vlmeta_state vlmeta_state;
    bool closed;
};

typedef enum {
    B2_DS_ITER_EMBED,
    B2_DS_ITER_DICT,
}b2_ds_iter_state;

struct blosc2_dict_store_iter {
    union {
        hash_map_iter map_iter;
        blosc2_embed_store_iter embed_iter;
    };
    blosc2_dict_store* dstore;
    b2_ds_iter_state state;
};

#endif // BLOSC_DICT_STORE_PRIVATE_H
