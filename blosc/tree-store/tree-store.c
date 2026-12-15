/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include "tree-store-private.h"
#include <embed-store/embed-store-private.h>

#include <utils/filesystem.h>
#include <utils/msgpack.h>
#include <utils/string_manipulation.h>
#include <utils/ziputils.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef blosc2_tree_store tree_store;

/* == Static functions and some constants == */
static const char object_registry[] = "_object_registry";
static const uint8_t b2tree[] = "b2tree";
static const uint8_t vlmeta_segment[] = "__vlmeta__";

/* Reserved at every depth, including descendants of the internal member. */
static bool s_tree_store_key_is_private(const uint8_t* key) {
    assert(key != NULL);
    const char* cursor = (const char*)key;
    while (*cursor != '\0') {
        if (*cursor == '/') { cursor++; continue; }
        const char* start = cursor;
        while (*cursor != '\0' && *cursor != '/') cursor++;
        if ((size_t)(cursor - start) == sizeof(vlmeta_segment) - 1) {
            size_t i = 0;
            for (; i < sizeof(vlmeta_segment) - 1; i++) {
                unsigned char c = (unsigned char)start[i];
                if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + ('a' - 'A'));
                if (c != vlmeta_segment[i]) break;
            }
            if (i == sizeof(vlmeta_segment) - 1) return true;
        }
    }
    return false;
}

static bool s_tree_store_user_key_valid(const uint8_t* key) {
    assert(key != NULL);
    if (key[0] == '\0' || strchr((const char*)key, '\\') != NULL ||
        s_tree_store_key_is_private(key)) return false;
    const char* cursor = (const char*)key;
    while (*cursor != '\0') {
        if (*cursor == '/') { cursor++; continue; }
        const char* start = cursor;
        while (*cursor != '\0' && *cursor != '/') cursor++;
        size_t length = (size_t)(cursor - start);
        if ((length == 1 && start[0] == '.') ||
            (length == 2 && start[0] == '.' && start[1] == '.')) return false;
    }
    return true;
}

static uint8_t* s_tree_store_node_key(const path_trie_node* node);
static int s_tree_store_persist_attrs(tstore_owner* owner);

/* Views borrow the ultimate owner, but own their normalized absolute prefix. */
static const tstore_owner* s_tree_store_owner(const tree_store* ts) {
    assert(ts != NULL);
    assert(ts->type == TSTORE_OWNER || ts->type == TSTORE_VIEW);
    return ts->type == TSTORE_VIEW ? ts->view.owner : &ts->owner;
}

static int s_tree_store_join_key(const uint8_t* prefix, size_t prefix_len,
                                 const uint8_t* key, uint8_t** full) {
    assert(prefix != NULL || prefix_len == 0);
    assert(key != NULL && key[0] != '\0');
    assert(full != NULL);
    *full = NULL;
    size_t key_len = strlen((const char*)key);
    if (prefix_len > SIZE_MAX - 2 || key_len > SIZE_MAX - prefix_len - 2) {
        BLOSC_TRACE_ERROR("TreeStore key length overflows the allocation size");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    uint8_t* result = malloc(prefix_len + key_len + 2);
    if (result == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate the full TreeStore key");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    size_t pos = 0;
    if (prefix_len > 1) {
        memcpy(result, prefix, prefix_len);
        pos = prefix_len;
    }
    const uint8_t* cursor = key;
    while (*cursor != '\0') {
        if (*cursor == '/') { cursor++; continue; }
        const uint8_t* start = cursor;
        while (*cursor != '\0' && *cursor != '/') cursor++;
        result[pos++] = '/';
        memcpy(result + pos, start, (size_t)(cursor - start));
        pos += (size_t)(cursor - start);
    }
    if (pos == 0) result[pos++] = '/';
    result[pos] = '\0';
    *full = result;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_tree_store_full_key(const tree_store* ts, const uint8_t* key, uint8_t** full) {
    assert(ts != NULL);
    assert(key != NULL && key[0] != '\0');
    assert(full != NULL);
    if (ts->type == TSTORE_VIEW)
        return s_tree_store_join_key(ts->view.prefix, ts->view.prefix_length, key, full);
    return s_tree_store_join_key(NULL, 0, key, full);
}

static const uint8_t* s_tree_store_relative_key(const uint8_t* full, const uint8_t* prefix,
                                               size_t prefix_len) {
    assert(full != NULL && prefix != NULL);
    assert(prefix_len > 0);
    if (prefix_len == 1 && prefix[0] == '/') return full;
    return full[prefix_len] == '\0' ? (const uint8_t*)"/" : full + prefix_len;
}

static bool s_schunk_is_ndarray(blosc2_schunk* schunk) {
    assert(schunk != NULL);
    return blosc2_meta_exists(schunk, "b2nd") >= 0;
}

typedef struct {
    const tree_store* tstore;
    zip_archive* archive;
    int error;
} tree_store_zip_context;

static int s_tree_store_add_zip_value(const uint8_t* key, void* context) {
    assert(key != NULL && context != NULL);
    tree_store_zip_context* ctx = context;
    void* opaque = NULL;
    int rc = path_trie_get(&ctx->tstore->owner.trie, key, &opaque);
    blosc2_schunk* schunk = NULL;
    uint8_t* metadata_key = NULL;
    if (rc == BLOSC2_ERROR_NOT_FOUND) {
        path_trie_node* node = path_trie_find(&ctx->tstore->owner.trie, key);
        if (node == NULL || (node->type != NODE_ROOT && node->type != NODE_STRUCTURAL) ||
            node->structural.vlmeta == NULL) return 0;
        schunk = node->structural.vlmeta;
        rc = s_tree_store_join_key(key, strlen((const char*)key), vlmeta_segment, &metadata_key);
        if (rc == BLOSC2_ERROR_SUCCESS) key = metadata_key;
    } else if (rc == BLOSC2_ERROR_SUCCESS) {
        b2_store_persistence_value* stored = opaque;
        schunk = stored->f_mem.schunk;
    }
    if (rc < 0) {
        ctx->error = rc;
        return 1;
    }
    uint8_t* name = NULL;
    rc = string_append_extension(key, s_schunk_is_ndarray(schunk) ? b2nd_extension : schunk_extension,
                                 &name);
    free(metadata_key);
    if (rc < 0) {
        ctx->error = rc;
        return 1;
    }
    if (name[0] == '/') {
        memmove(name, name + 1, strlen((const char*)name));
    }
    uint8_t* frame = NULL;
    bool needs_free = false;
    int64_t frame_size = blosc2_schunk_to_buffer(schunk, &frame, &needs_free);
    if (frame_size < 0) rc = (int)frame_size;
    else if (!ziputils_writer_add_entry(ctx->archive, name, frame, (size_t)frame_size))
        rc = BLOSC2_ERROR_WRITE_BUFFER;
    if (needs_free) free(frame);
    free(name);
    if (rc < 0) {
        ctx->error = rc;
        return 1;
    }
    return 0;
}

static int s_tree_store_add_version(b2_store_persistence* storage) {
    assert(storage != NULL && storage->estore != NULL);
    blosc2_embed_store* estore = storage->estore;
    int rc = blosc2_meta_exists(estore->schunk, (const char*)b2tree);
    if (rc >= 0) return BLOSC2_ERROR_SUCCESS;
    if (rc != BLOSC2_ERROR_NOT_FOUND) return rc;
    uint8_t* packed = NULL;
    size_t packed_size = 0;
    rc = msgpack_container_serialize_version(2, &packed, &packed_size);
    if (rc < 0) return rc;
    /* DictStore/TreeStore owns the policy and version; shared storage only
       provides the checked EmbedStore metalayer operation. */
    rc = b2_store_persistence_set_embed_meta(storage, b2tree,
                                         packed, packed_size);
    free(packed);
    return rc < 0 ? rc : BLOSC2_ERROR_SUCCESS;
}

static int s_tree_store_owner_get_value(const tstore_owner* owner, b2_store_persistence_value* stored,
                                       blosc2_store_value* value) {
    assert(owner != NULL && stored != NULL && value != NULL);
    if (owner->store_storage.storage_type == BLOSC2_STORE_SPARSE) {
        blosc2_store_value_set_schunk(value, stored->f_mem.schunk, false);
        return BLOSC2_ERROR_SUCCESS;
    }
    if (owner->store_storage.storage_type == BLOSC2_STORE_CONTIGUOUS) {
        blosc2_schunk* schunk = blosc2_schunk_from_buffer(
            owner->store_storage.urlpath + stored->f_zip.offset,
            (int64_t)stored->f_zip.length, true);
        if (schunk == NULL) {
            BLOSC_TRACE_ERROR("Could not load the TreeStore value from its ZIP buffer");
            return BLOSC2_ERROR_FILE_OPEN;
        }
        blosc2_store_value_set_schunk(value, schunk, true);
        return BLOSC2_ERROR_SUCCESS;
    }
    bool free_path = false;
    const char* path = NULL;
    int64_t offset = 0;
    if (owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY &&
        owner->store_storage.storage_type == BLOSC2_STORE_B2Z) {
        path = (const char*)owner->store_storage.urlpath;
        offset = stored->f_zip.offset;
    } else {
        const char* base = owner->store_storage.storage_type == BLOSC2_STORE_B2Z
                               ? (const char*)owner->store_storage.tmpdir
                               : (const char*)owner->store_storage.urlpath;
        char* joined = NULL;
        int rc = fs_path_join(base, (const char*)stored->f_dir.localpath, &joined);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not build the external TreeStore value path");
            return rc;
        }
        path = joined;
        free_path = true;
    }
    blosc2_schunk* schunk = blosc2_schunk_open_offset(path, offset);
    if (free_path) free((void*)path);
    if (schunk == NULL) {
        BLOSC_TRACE_ERROR("Could not open the external TreeStore value");
        return BLOSC2_ERROR_FILE_OPEN;
    }
    blosc2_store_value_set_schunk(value, schunk, true);
    return BLOSC2_ERROR_SUCCESS;
}

/* Materialize an independent memory frame: never retain an open/mapped member
 * that would prevent its atomic replacement on Windows. */
static blosc2_schunk* s_tree_store_copy_schunk(blosc2_schunk* source) {
    assert(source != NULL);
    uint8_t* frame = NULL;
    bool needs_free = false;
    int64_t length = blosc2_schunk_to_buffer(source, &frame, &needs_free);
    if (length < 0) return NULL;
    blosc2_schunk* copy = blosc2_schunk_from_buffer(frame, length, true);
    if (needs_free) free(frame);
    return copy;
}

/* Embedded leaves are not indexed in the trie. Check all ancestors before
 * creating a group so attributes cannot turn such a leaf into a group. */
static int s_tree_store_group(tstore_owner* owner, const uint8_t* path, bool create,
                              path_trie_node** node) {
    assert(owner != NULL && path != NULL && path[0] == '/' && node != NULL);
    *node = NULL;
    uint8_t* prefix = NULL;
    int rc = string_duplicate(path, &prefix);
    if (rc < 0) return rc;
    for (size_t i = 1; ; i++) {
        if (prefix[i] != '/' && prefix[i] != '\0') continue;
        uint8_t saved = prefix[i];
        prefix[i] = '\0';
        bool leaf = blosc2_embed_store_contains_key(owner->store_storage.estore, prefix);
        prefix[i] = saved;
        if (leaf) { free(prefix); return BLOSC2_ERROR_INVALID_PARAM; }
        if (saved == '\0') break;
    }
    free(prefix);
    *node = path_trie_find(&owner->trie, path);
    if (*node != NULL) {
        return ((*node)->type == NODE_ROOT || (*node)->type == NODE_STRUCTURAL)
                   ? BLOSC2_ERROR_SUCCESS : BLOSC2_ERROR_INVALID_PARAM;
    }
    return create ? path_trie_ensure_group(&owner->trie, path, node) : BLOSC2_ERROR_NOT_FOUND;
}

/* A persisted metadata key must end with the reserved segment; it may not
 * contain that segment anywhere else. Normalized group paths are validated
 * here, at the external-data boundary. */
static int s_tree_store_load_attrs(tstore_owner* owner, const uint8_t* key,
                                   blosc2_schunk* schunk) {
    assert(owner != NULL && key != NULL && schunk != NULL);
    uint8_t* full = NULL;
    int rc = s_tree_store_join_key(NULL, 0, key, &full);
    if (rc < 0) return rc;
    if (strcmp((const char*)full + (key[0] == '/' ? 0 : 1), (const char*)key) != 0) {
        free(full);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    char* slash = strrchr((char*)full, '/');
    if (strcmp(slash + 1, (const char*)vlmeta_segment) != 0) {
        free(full);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (slash == (char*)full) slash[1] = '\0';
    else *slash = '\0';
    if (!s_tree_store_user_key_valid(full) ||
        (full[1] != '\0' && !fs_relative_path_is_valid((const char*)full + 1))) {
        free(full);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    path_trie_node* node = NULL;
    rc = s_tree_store_group(owner, full, true, &node);
    free(full);
    if (rc < 0) return rc;
    if (node->structural.vlmeta != NULL) return BLOSC2_ERROR_INVALID_PARAM;
    blosc2_schunk* copy = s_tree_store_copy_schunk(schunk);
    if (copy == NULL) return BLOSC2_ERROR_SCHUNK_COPY;
    return path_trie_node_set_vlmeta(node, copy);
}

static int s_tree_store_load_embed_attrs(tstore_owner* owner) {
    assert(owner != NULL && owner->store_storage.estore != NULL);
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(owner->store_storage.estore);
    if (iter == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    int rc = BLOSC2_ERROR_SUCCESS;
    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        if (!s_tree_store_key_is_private(key)) {
            path_trie_node* node = path_trie_find(&owner->trie, key);
            if (node != NULL && (node->type == NODE_ROOT || node->type == NODE_STRUCTURAL)) {
                rc = BLOSC2_ERROR_INVALID_PARAM;
                break;
            }
            continue;
        }
        blosc2_store_value value = {0};
        rc = blosc2_embed_store_iter_get_container(iter, &value);
        if (rc == BLOSC2_ERROR_SUCCESS) {
            rc = value.tag == BLOSC2_STORE_VALUE_SCHUNK
                     ? s_tree_store_load_attrs(owner, key, value.schunk)
                     : BLOSC2_ERROR_INVALID_PARAM;
        }
        blosc2_store_value_free(&value);
        if (rc < 0) break;
    }
    blosc2_embed_store_iter_free(iter);
    return rc;
}

/* Infer the on-disk backend from the urlpath extension (same rule as DictStore). */
static b2_storage_type s_get_storage_type_from_extension(const uint8_t* urlpath) {
    assert(urlpath != NULL);
    if (string_has_extension(urlpath, b2z_extension)) {
        return BLOSC2_STORE_B2Z;
    }
    if (string_has_extension(urlpath, b2d_extension)) {
        return BLOSC2_STORE_B2D;
    }
    return -1;
}

/* Append a borrowed name to a growable array of names. */
static int s_name_array_append(const uint8_t*** parray, size_t* pcount, size_t* pcapacity,
                               const uint8_t* name) {
    assert(parray != NULL && pcount != NULL && pcapacity != NULL && name != NULL);
    if (*pcount == *pcapacity) {
        size_t new_capacity = *pcapacity == 0 ? 4 : *pcapacity * 2;
        const uint8_t** grown = realloc((void*)*parray, new_capacity * sizeof(*grown));
        if (grown == NULL) {
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        *parray = grown;
        *pcapacity = new_capacity;
    }
    (*parray)[(*pcount)++] = name;
    return BLOSC2_ERROR_SUCCESS;
}

/* Rebuild the walker's child name lists from its current node. */
static int s_walker_collect_children(blosc2_tree_store_walker* walker) {
    assert(walker != NULL);
    walker->structural_count = 0;
    walker->leaves_count = 0;

    path_trie_node* node = path_trie_walker_get_current_node(&walker->walker);
    if (node == NULL || (node->type != NODE_ROOT && node->type != NODE_STRUCTURAL)) {
        return BLOSC2_ERROR_SUCCESS;
    }

    for (size_t i = 0; i < node->structural.children_length; i++) {
        path_trie_node* child = node->structural.children[i];
        int rc;
        if (child->type == NODE_STRUCTURAL) {
            rc = s_name_array_append(&walker->structural, &walker->structural_count,
                                     &walker->structural_capacity, child->segment);
        } else {
            rc = s_name_array_append(&walker->leaves, &walker->leaves_count,
                                     &walker->leaves_capacity, child->segment);
        }
        if (rc < 0) {
            return rc;
        }
    }
    return BLOSC2_ERROR_SUCCESS;
}

static void s_path_trie_free_value_dir(void* v) {
    assert(v != NULL);
    b2_store_persistence_value* value = v;
    if (value->f_dir.localpath != NULL) free(value->f_dir.localpath);
}

/* Now I need the open callbacks */

static int s_open_callback_dir(void* ctx, b2_store_disk_entry* entry) {
    assert(ctx != NULL);
    assert(entry != NULL);
    tree_store* tstore = ctx;

    uint8_t* filename = entry->filename;
    uint8_t* key = NULL;
    int rc = string_remove_extension(filename, &key);
    if (rc < 0) {
        free(filename);
        return rc;
    }
    b2_store_persistence_value value = {0};
    value.f_dir.localpath = filename;
    value.f_dir.localpath_length = strlen((char*)filename);
    if (s_tree_store_key_is_private(key)) {
        blosc2_store_value loaded = {0};
        rc = s_tree_store_owner_get_value(&tstore->owner, &value, &loaded);
        if (rc == BLOSC2_ERROR_SUCCESS)
            rc = s_tree_store_load_attrs(&tstore->owner, key, loaded.schunk);
        blosc2_store_value_free(&loaded);
        free(filename);
        free(key);
        return rc;
    }
    rc = path_trie_set(&tstore->owner.trie, key, &value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not insert key: %s", (char*)filename);
        free(filename);
    }
    free(key);

    return rc;
}

static int s_open_callback_zip(void* ctx, b2_store_disk_entry* entry) {
    assert(ctx != NULL);
    assert(entry != NULL);
    tree_store* tstore = ctx;

    uint8_t* filename = entry->filename;
    uint8_t* key = NULL;
    int rc = string_remove_extension(filename, &key);
    if (rc < 0) {
        free(filename);
        return rc;
    }
    b2_store_persistence_value value = {0};
    value.f_zip.offset = entry->offset;
    value.f_zip.length = entry->length;
    if (s_tree_store_key_is_private(key)) {
        blosc2_store_value loaded = {0};
        rc = s_tree_store_owner_get_value(&tstore->owner, &value, &loaded);
        if (rc == BLOSC2_ERROR_SUCCESS)
            rc = s_tree_store_load_attrs(&tstore->owner, key, loaded.schunk);
        blosc2_store_value_free(&loaded);
    } else {
        rc = path_trie_set(&tstore->owner.trie, key, &value);
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not insert key '%s' while opening zip file", (char*)filename);
    }
    free(key);
    free(filename);

    return rc;
}

static b2_store_open_entry_fn s_b2_store_storage_get_open_callback(
    b2_storage_type storage_type,
    blosc2_store_open_mode mode) {

    if (storage_type == BLOSC2_STORE_B2Z && mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        return s_open_callback_zip;
    }
    return s_open_callback_dir;
}

static path_trie_free_value s_path_trie_free_value_get(
    b2_storage_type storage_type,
    blosc2_store_open_mode mode) {

    switch (storage_type) {
    case BLOSC2_STORE_SPARSE:
    case BLOSC2_STORE_CONTIGUOUS:
        return NULL;
    case BLOSC2_STORE_B2Z:
        return mode == BLOSC2_STORE_OPEN_MODE_RDONLY ? NULL
                                                     : s_path_trie_free_value_dir;
    case BLOSC2_STORE_B2D:
        return s_path_trie_free_value_dir;
    default:
        BLOSC_TRACE_ERROR("Could not get PathTrie free value callback");
        // It will only trigger if a new storage type is added
        return NULL;
    }
}

static int s_tree_store_new(tree_store** tstore, path_trie_free_value free_value) {
    assert(tstore != NULL);
    // free_value can be NULL

    tree_store* ts = calloc(1, sizeof(tree_store));
    if (ts == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate memory for a blosc2_tree_store");
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    ts->type = TSTORE_OWNER;
    int rc = path_trie_init(&ts->owner.trie, sizeof(b2_store_persistence_value), free_value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not init PathTrie in blosc2_tree_store");
        free(ts);
        return rc;
    }
    *tstore = ts;
    return rc;
}

static bool s_open_mode_is_right(blosc2_store_open_mode mode) {
    switch (mode) {
    case BLOSC2_STORE_OPEN_MODE_RDONLY:
    case BLOSC2_STORE_OPEN_MODE_WRONLY:
    case BLOSC2_STORE_OPEN_MODE_RDWR:
        return true;
    default:
        return false;
    }
}

static int s_tree_store_owner_get(const tstore_owner* owner, const uint8_t* key,
                            blosc2_store_value* value) {
    assert(owner != NULL);
    assert(key != NULL && key[0] != '\0');
    assert(value != NULL);
    if (owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        BLOSC_TRACE_ERROR("Cannot access items in WRONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *value = (blosc2_store_value){0};

    int rc = blosc2_embed_store_get(owner->store_storage.estore, key, value);
    if (rc == BLOSC2_ERROR_SUCCESS) return rc;
    if (rc != BLOSC2_ERROR_NOT_FOUND) {
        BLOSC_TRACE_ERROR("Could not retrieve the TreeStore value from EmbedStore");
        return rc;
    }

    void* stored = NULL;
    rc = path_trie_get(&owner->trie, key, &stored);
    if (rc < 0) return rc;
    if (stored == NULL) return BLOSC2_ERROR_NOT_FOUND;
    return s_tree_store_owner_get_value(owner, stored, value);
}

static int s_tree_store_owner_get_from_node_relative(const tstore_owner* owner, const path_trie_node* node,
                                      const uint8_t* relative_path,
                                      blosc2_store_value* value) {
    assert(owner != NULL);
    assert(relative_path != NULL && relative_path[0] != '\0');
    assert(value != NULL);
    /* A NULL node is a normal walker state before/after traversal. */
    *value = (blosc2_store_value){0};
    if (owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_WRONLY) {
        BLOSC_TRACE_ERROR("Cannot retrieve walker values in WRONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    void* stored = NULL;
    int rc = path_trie_get_from_node_relative(node, relative_path, &stored);
    if (rc < 0) return rc;
    if (stored == NULL) return BLOSC2_ERROR_NOT_FOUND;
    return s_tree_store_owner_get_value(owner, stored, value);
}

static int s_tree_store_owner_set(tstore_owner* owner, const uint8_t* key, blosc2_store_value* value) {
    assert(owner != NULL);
    assert(key != NULL && key[0] != '\0');
    assert(value != NULL);
    assert(value->tag == BLOSC2_STORE_VALUE_SCHUNK && value->schunk != NULL);
    if (owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot call set when open_mode is RDONLY");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (owner->closed) {
        BLOSC_TRACE_ERROR("Cannot set values in a closed TreeStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    path_trie_node* existing = path_trie_find(&owner->trie, key);
    if (existing != NULL && (existing->type == NODE_ROOT || existing->type == NODE_STRUCTURAL))
        return BLOSC2_ERROR_INVALID_PARAM;

    if (owner->store_storage.storage_type == BLOSC2_STORE_SPARSE) {
        b2_store_persistence_value stored = {0};
        stored.f_mem.schunk = value->schunk;
        return path_trie_set(&owner->trie, key, &stored);
    }

    const uint8_t* ext = s_schunk_is_ndarray(value->schunk) ? b2nd_extension : schunk_extension;
    uint8_t* relative_path = NULL;
    const uint8_t* relative_key = key[0] == '/' ? key + 1 : key;
    int rc = string_append_extension(relative_key, ext, &relative_path);
    if (rc < 0) return rc;
    void* previous = NULL;
    (void)path_trie_get(&owner->trie, key, &previous);
    b2_store_persistence_write_target target;
    rc = b2_store_persistence_write(&owner->store_storage, key, relative_path, value, &target);
    if (rc < 0) {
        free(relative_path);
        return rc;
    }
    if (target == B2_STORE_WRITE_EMBEDDED) {
        if (previous != NULL && owner->store_storage.storage_type != BLOSC2_STORE_SPARSE) {
            b2_store_persistence_value* old = previous;
            rc = b2_store_persistence_remove_file(&owner->store_storage, old->f_dir.localpath);
            if (rc < 0) {
                free(relative_path);
                return rc;
            }
        }
        rc = path_trie_remove(&owner->trie, key);
        if (rc == BLOSC2_ERROR_NOT_FOUND) rc = BLOSC2_ERROR_SUCCESS;
    } else {
        if (blosc2_embed_store_contains_key(owner->store_storage.estore, key)) {
            rc = blosc2_embed_store_remove(owner->store_storage.estore, key);
            if (rc < 0) {
                free(relative_path);
                return rc;
            }
        }
        b2_store_persistence_value stored = {0};
        stored.f_dir.localpath = relative_path;
        stored.f_dir.localpath_length = strlen((const char*)relative_path);
        rc = path_trie_set(&owner->trie, key, &stored);
        if (rc == BLOSC2_ERROR_SUCCESS) relative_path = NULL;
    }
    free(relative_path);
    return rc;
}

static int s_tree_store_owner_remove(tstore_owner* owner, const uint8_t* key) {
    assert(owner != NULL);
    assert(key != NULL && key[0] != '\0');
    if (owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("Cannot remove elements in RDONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    if (owner->closed) {
        BLOSC_TRACE_ERROR("Cannot remove values from a closed TreeStore");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (blosc2_embed_store_contains_key(owner->store_storage.estore, key))
        return blosc2_embed_store_remove(owner->store_storage.estore, key);

    void* stored = NULL;
    int rc = path_trie_get(&owner->trie, key, &stored);
    if (rc < 0) return rc;
    if (owner->store_storage.storage_type == BLOSC2_STORE_B2D ||
        owner->store_storage.storage_type == BLOSC2_STORE_B2Z) {
        b2_store_persistence_value* disk_value = stored;
        rc = b2_store_persistence_remove_file(&owner->store_storage, disk_value->f_dir.localpath);
        if (rc < 0) return rc;
    }
    return path_trie_remove(&owner->trie, key);
}

static bool s_tree_store_owner_contains_key(const tstore_owner* owner, const uint8_t* key) {
    assert(owner != NULL);
    assert(key != NULL && key[0] != '\0');
    if (blosc2_embed_store_contains_key(owner->store_storage.estore, key)) return true;
    void* value = NULL;
    return path_trie_get(&owner->trie, key, &value) == BLOSC2_ERROR_SUCCESS;
}

static int s_tree_store_view_get(const tstore_view* view, const uint8_t* key,
                                blosc2_store_value* value) {
    assert(view != NULL && view->owner != NULL);
    assert(key != NULL && key[0] != '\0');
    assert(value != NULL);
    *value = (blosc2_store_value){0};
    uint8_t* full = NULL;
    int rc = s_tree_store_join_key(view->prefix, view->prefix_length, key, &full);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not resolve view key for get");
        return rc;
    }
    rc = s_tree_store_owner_get(view->owner, full, value);
    free(full);
    return rc;
}

static int s_tree_store_view_set(const tstore_view* view, const uint8_t* key,
                                blosc2_store_value* value) {
    assert(view != NULL && view->owner != NULL);
    assert(key != NULL && key[0] != '\0');
    assert(value != NULL && value->tag == BLOSC2_STORE_VALUE_SCHUNK && value->schunk != NULL);
    uint8_t* full = NULL;
    int rc = s_tree_store_join_key(view->prefix, view->prefix_length, key, &full);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not resolve view key for set");
        return rc;
    }
    rc = s_tree_store_owner_set(view->owner, full, value);
    free(full);
    return rc;
}

static int s_tree_store_view_remove(const tstore_view* view, const uint8_t* key) {
    assert(view != NULL && view->owner != NULL);
    assert(key != NULL && key[0] != '\0');
    uint8_t* full = NULL;
    int rc = s_tree_store_join_key(view->prefix, view->prefix_length, key, &full);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not resolve view key for remove");
        return rc;
    }
    rc = s_tree_store_owner_remove(view->owner, full);
    free(full);
    return rc;
}

static bool s_tree_store_view_contains_key(const tstore_view* view, const uint8_t* key) {
    assert(view != NULL && view->owner != NULL);
    assert(key != NULL && key[0] != '\0');
    uint8_t* full = NULL;
    int rc = s_tree_store_join_key(view->prefix, view->prefix_length, key, &full);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not resolve view key for contains_key");
        return false;
    }
    bool found = s_tree_store_owner_contains_key(view->owner, full);
    free(full);
    return found;
}

/* Keep borrowed/opened values alive until the sparse snapshot has been exported. */
static int s_tree_store_export_view(tree_store* view, const uint8_t* destination, bool b2d) {
    assert(view != NULL && view->type == TSTORE_VIEW);
    assert(destination != NULL && destination[0] != '\0');
    const tstore_owner* owner = s_tree_store_owner(view);
    if (owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_WRONLY ||
        blosc2_tree_store_contains_key(view, (const uint8_t*)"/"))
        return BLOSC2_ERROR_INVALID_PARAM;

    uint8_t** names = NULL;
    size_t count = 0;
    int rc = blosc2_tree_store_get_descendants(view, (const uint8_t*)"/", &names, &count);
    if (rc == BLOSC2_ERROR_NOT_FOUND) rc = BLOSC2_ERROR_SUCCESS;
    if (rc < 0) return rc;

    tree_store* snapshot = NULL;
    blosc2_store_value* values = NULL;
    rc = blosc2_tree_store_new(&snapshot, NULL, NULL, -1);
    if (rc < 0) goto cleanup;
    if (count > 0) {
        values = calloc(count, sizeof(*values));
        if (values == NULL) {
            rc = BLOSC2_ERROR_MEMORY_ALLOC;
            goto cleanup;
        }
    }
    for (size_t i = 0; i < count; i++) {
        rc = blosc2_tree_store_get(view, names[i], &values[i]);
        if (rc == BLOSC2_ERROR_NOT_FOUND) {
            uint8_t* full = NULL;
            rc = s_tree_store_full_key(view, names[i], &full);
            if (rc < 0) goto cleanup;
            path_trie_node* group = path_trie_find(&owner->trie, full);
            free(full);
            if (group != NULL && (group->type == NODE_ROOT || group->type == NODE_STRUCTURAL) &&
                group->structural.vlmeta != NULL) {
                path_trie_node* target = NULL;
                rc = path_trie_ensure_group(&snapshot->owner.trie, names[i], &target);
                if (rc < 0) goto cleanup;
                blosc2_schunk* copy = s_tree_store_copy_schunk(group->structural.vlmeta);
                if (copy == NULL) { rc = BLOSC2_ERROR_SCHUNK_COPY; goto cleanup; }
                rc = path_trie_node_set_vlmeta(target, copy);
            } else {
                rc = BLOSC2_ERROR_SUCCESS;
            }
            if (rc < 0) goto cleanup;
            continue;
        }
        if (rc < 0) goto cleanup;
        rc = blosc2_tree_store_set(snapshot, names[i], &values[i]);
        if (rc < 0) goto cleanup;
    }
    rc = b2d ? blosc2_tree_store_to_b2d(snapshot, destination)
             : blosc2_tree_store_to_b2z(snapshot, destination);

cleanup:
    blosc2_tree_store_free(snapshot);
    for (size_t i = 0; i < count; i++) {
        if (values != NULL) blosc2_store_value_free(&values[i]);
        free(names[i]);
    }
    free(values);
    free(names);
    return rc;
}

static int s_tree_store_to_disk(tree_store* tstore, const uint8_t* destination, bool b2d) {
    assert(tstore != NULL);
    assert(tstore->type == TSTORE_OWNER || tstore->type == TSTORE_VIEW);
    assert(destination != NULL && destination[0] != '\0');
    assert(string_has_extension(destination, b2d ? b2d_extension : b2z_extension));

    int rc = fs_file_exists((const char*)destination);
    if (rc == BLOSC2_ERROR_SUCCESS) return BLOSC2_ERROR_FILE_WRITE;
    if (rc != BLOSC2_ERROR_NOT_FOUND) return rc;
    if (tstore->type == TSTORE_VIEW)
        return s_tree_store_export_view(tstore, destination, b2d);

    b2_store_persistence* storage = &tstore->owner.store_storage;
    b2_storage_type target = b2d ? BLOSC2_STORE_B2D : BLOSC2_STORE_B2Z;
    if (storage->storage_type == target) return BLOSC2_ERROR_FAILURE;

    rc = s_tree_store_persist_attrs(&tstore->owner);
    if (rc < 0) return rc;

    if (storage->storage_type == BLOSC2_STORE_B2D)
        return b2_store_persistence_to_b2z(storage, destination);
    if (storage->storage_type == BLOSC2_STORE_B2Z)
        return b2_store_persistence_to_b2d(storage, destination);

    void* buffer = NULL;
    size_t size = 0;
    bool owns_buffer = false;
    if (storage->storage_type == BLOSC2_STORE_SPARSE) {
        rc = blosc2_tree_store_to_buffer(tstore, &buffer, &size);
        if (rc < 0) return rc;
        owns_buffer = true;
    } else if (storage->storage_type == BLOSC2_STORE_CONTIGUOUS) {
        buffer = storage->urlpath;
        size = tstore->owner.buffer_size;
    } else {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    rc = b2d ? b2_store_to_b2d_from_buffer(buffer, size, destination)
             : b2_store_to_b2z_from_buffer(buffer, size, destination);
    if (owns_buffer) free(buffer);
    return rc;
}

typedef struct {
    uint8_t** names;
    size_t count;
    size_t capacity;
    int error;
} tree_store_names;

static int s_tree_store_names_append(const uint8_t* name, void* context) {
    assert(name != NULL && context != NULL);
    tree_store_names* names = context;
    for (size_t i = 0; i < names->count; i++) {
        if (strcmp((const char*)names->names[i], (const char*)name) == 0) return 0;
    }
    if (names->count == names->capacity) {
        size_t capacity = names->capacity == 0 ? 8 : names->capacity * 2;
        uint8_t** grown = realloc(names->names, capacity * sizeof(*grown));
        if (grown == NULL) {
            names->error = BLOSC2_ERROR_MEMORY_ALLOC;
            return 1;
        }
        names->names = grown;
        names->capacity = capacity;
    }
    size_t length = strlen((const char*)name) + 1;
    uint8_t* copy = malloc(length);
    if (copy == NULL) {
        names->error = BLOSC2_ERROR_MEMORY_ALLOC;
        return 1;
    }
    memcpy(copy, name, length);
    names->names[names->count++] = copy;
    return 0;
}

static bool s_tree_store_key_is_under(const char* key, const char* prefix) {
    assert(key != NULL && prefix != NULL);
    size_t prefix_len = strlen(prefix);
    if (strcmp(key, prefix) == 0) return true;
    if (prefix_len == 1 && prefix[0] == '/') return key[0] == '/';
    return strncmp(key, prefix, prefix_len) == 0 && key[prefix_len] == '/';
}

static int s_tree_store_owner_collect_embed_children(const tstore_owner* owner,
                                               const char* prefix, tree_store_names* names,
                                               bool* prefix_exists) {
    assert(owner != NULL && prefix != NULL && names != NULL && prefix_exists != NULL);
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(owner->store_storage.estore);
    if (iter == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    int rc = BLOSC2_ERROR_SUCCESS;
    while (blosc2_embed_store_iter_next(iter)) {
        const char* key = (const char*)blosc2_embed_store_iter_get_key(iter);
        if (key != NULL && s_tree_store_key_is_private((const uint8_t*)key)) continue;
        if (key == NULL || !s_tree_store_key_is_under(key, prefix)) continue;
        *prefix_exists = true;
        if (strcmp(key, prefix) == 0) continue;
        const char* remainder = prefix[0] == '/' && prefix[1] == '\0'
                                    ? key + 1
                                    : key + strlen(prefix) + 1;
        const char* slash = strchr(remainder, '/');
        size_t segment_len = slash == NULL ? strlen(remainder) : (size_t)(slash - remainder);
        size_t prefix_len = strlen(prefix);
        bool root = prefix_len == 1 && prefix[0] == '/';
        size_t child_len = prefix_len + (root ? 0 : 1) + segment_len;
        uint8_t* child = malloc(child_len + 1);
        if (child == NULL) {
            rc = BLOSC2_ERROR_MEMORY_ALLOC;
            break;
        }
        memcpy(child, prefix, prefix_len);
        size_t pos = prefix_len;
        if (!root) child[pos++] = '/';
        memcpy(child + pos, remainder, segment_len);
        child[child_len] = '\0';
        rc = s_tree_store_names_append(child, names);
        free(child);
        if (rc < 0 || names->error < 0) {
            if (rc == BLOSC2_ERROR_SUCCESS) rc = names->error;
            break;
        }
    }
    blosc2_embed_store_iter_free(iter);
    return rc;
}

static int s_tree_store_owner_collect_embed_descendants(const tstore_owner* owner,
                                                  const char* prefix, tree_store_names* names,
                                                  bool* found) {
    assert(owner != NULL && prefix != NULL && names != NULL && found != NULL);
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(owner->store_storage.estore);
    if (iter == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    int rc = BLOSC2_ERROR_SUCCESS;
    while (blosc2_embed_store_iter_next(iter)) {
        const char* key = (const char*)blosc2_embed_store_iter_get_key(iter);
        if (key != NULL && s_tree_store_key_is_private((const uint8_t*)key)) continue;
        if (key == NULL || !s_tree_store_key_is_under(key, prefix)) continue;
        *found = true;
        if (strcmp(key, prefix) == 0) continue;

        const char* cursor = prefix[0] == '/' && prefix[1] == '\0'
                                 ? key + 1
                                 : key + strlen(prefix) + 1;
        size_t current_len = strlen(prefix);
        uint8_t* current = malloc(current_len + 1);
        if (current == NULL) {
            rc = BLOSC2_ERROR_MEMORY_ALLOC;
            break;
        }
        memcpy(current, prefix, current_len + 1);
        while (*cursor != '\0') {
            const char* slash = strchr(cursor, '/');
            size_t segment_len = slash == NULL ? strlen(cursor) : (size_t)(slash - cursor);
            bool root = current_len == 1 && current[0] == '/';
            size_t child_len = current_len + (root ? 0 : 1) + segment_len;
            uint8_t* child = malloc(child_len + 1);
            if (child == NULL) {
                BLOSC_TRACE_ERROR("Could not allocate an embedded descendant path");
                rc = BLOSC2_ERROR_MEMORY_ALLOC;
                break;
            }
            memcpy(child, current, current_len);
            size_t pos = current_len;
            if (!root) child[pos++] = '/';
            memcpy(child + pos, cursor, segment_len);
            child[child_len] = '\0';
            rc = s_tree_store_names_append(child, names);
            free(current);
            current = child;
            current_len = child_len;
            if (rc < 0 || names->error < 0) {
                if (rc == BLOSC2_ERROR_SUCCESS) rc = names->error;
                break;
            }
            if (slash == NULL) break;
            cursor = slash + 1;
        }
        free(current);
        if (rc < 0) break;
    }
    blosc2_embed_store_iter_free(iter);
    return rc;
}

/* Build a normalized absolute key from a trie node. */
static uint8_t* s_tree_store_node_key(const path_trie_node* node) {
    assert(node != NULL);
    if (node->parent == NULL) {
        uint8_t* root = malloc(2);
        if (root != NULL) {
            root[0] = '/';
            root[1] = '\0';
        }
        return root;
    }
    size_t length = 0;
    for (const path_trie_node* current = node; current != NULL && current->parent != NULL;
         current = current->parent) {
        length += current->segment_length + 1;
    }
    uint8_t* key = malloc(length + 1);
    if (key == NULL) return NULL;
    key[length] = '\0';
    size_t pos = length;
    for (const path_trie_node* current = node; current != NULL && current->parent != NULL;
         current = current->parent) {
        pos -= current->segment_length;
        memcpy(key + pos, current->segment, current->segment_length);
        key[--pos] = '/';
    }
    return key;
}

static int s_tree_store_persist_attrs(tstore_owner* owner) {
    assert(owner != NULL);
    b2_store_persistence* storage = &owner->store_storage;
    if (!owner->attrs_dirty || storage->mode == BLOSC2_STORE_OPEN_MODE_RDONLY ||
        (storage->storage_type != BLOSC2_STORE_B2D && storage->storage_type != BLOSC2_STORE_B2Z))
        return BLOSC2_ERROR_SUCCESS;
    path_trie_walker walker = {0};
    int rc = path_trie_walker_init(&walker, &owner->trie, (const uint8_t*)"/", true);
    if (rc < 0) return rc;
    while (path_trie_walker_next(&walker)) {
        blosc2_schunk* schunk = walker.current->structural.vlmeta;
        if (schunk == NULL) continue;
        uint8_t* key = NULL;
        uint8_t* member = NULL;
        rc = s_tree_store_join_key(walker.path, walker.path_length, vlmeta_segment, &key);
        if (rc == BLOSC2_ERROR_SUCCESS)
            rc = string_append_extension(key + 1, schunk_extension, &member);
        if (rc == BLOSC2_ERROR_SUCCESS) {
            if (schunk->nbytes < storage->threshold) {
                rc = priv_embed_store_set_schunk(storage->estore, key, schunk);
                if (rc == BLOSC2_ERROR_SUCCESS)
                    rc = b2_store_persistence_remove_file(storage, member);
            } else {
                blosc2_store_value value = {0};
                blosc2_store_value_set_schunk(&value, schunk, false);
                b2_store_persistence_write_target target;
                rc = b2_store_persistence_write(storage, key, member, &value, &target);
                if (rc == BLOSC2_ERROR_SUCCESS)
                    rc = blosc2_embed_store_remove(storage->estore, key);
            }
        }
        free(member);
        free(key);
        if (rc < 0) break;
    }
    if (rc == BLOSC2_ERROR_SUCCESS) rc = path_trie_walker_get_error(&walker);
    path_trie_walker_destroy(&walker);
    if (rc == BLOSC2_ERROR_SUCCESS) owner->attrs_dirty = false;
    return rc;
}

static int s_tree_store_names_finish(tree_store_names* names, uint8_t*** node_names,
                                     size_t* size, int rc) {
    assert(names != NULL && node_names != NULL && size != NULL);
    if (rc == BLOSC2_ERROR_SUCCESS && names->error < 0) rc = names->error;
    if (rc < 0) {
        for (size_t i = 0; i < names->count; i++) free(names->names[i]);
        free(names->names);
        return rc;
    }
    *node_names = names->names;
    *size = names->count;
    return BLOSC2_ERROR_SUCCESS;
}

static int s_tree_store_owner_get_children(const tstore_owner* owner, const uint8_t* prefix,
                                     uint8_t*** node_names, size_t* size);
static int s_tree_store_owner_get_descendants(const tstore_owner* owner, const uint8_t* prefix,
                                        uint8_t*** node_names, size_t* size);

static int s_tree_store_view_names(const tree_store* ts, const uint8_t* prefix,
                                   uint8_t*** names, size_t* count, bool descendants) {
    assert(ts != NULL && ts->type == TSTORE_VIEW);
    assert(prefix != NULL && prefix[0] != '\0');
    assert(names != NULL && count != NULL);
    uint8_t* full = NULL;
    int rc = s_tree_store_full_key(ts, prefix, &full);
    if (rc == BLOSC2_ERROR_SUCCESS) {
        rc = descendants
             ? s_tree_store_owner_get_descendants(ts->view.owner, full, names, count)
             : s_tree_store_owner_get_children(ts->view.owner, full, names, count);
    }
    free(full);
    if (rc < 0) return rc;
    for (size_t i = 0; i < *count; i++) {
        const uint8_t* relative = s_tree_store_relative_key(
            (*names)[i], ts->view.prefix, ts->view.prefix_length);
        memmove((*names)[i], relative, strlen((const char*)relative) + 1);
    }
    return BLOSC2_ERROR_SUCCESS;
}

static int s_tree_store_owner_get_children(const tstore_owner* owner, const uint8_t* prefix,
                                    uint8_t*** node_names, size_t* size) {
    assert(owner != NULL && prefix != NULL && prefix[0] != '\0');
    assert(node_names != NULL && size != NULL);
    tree_store_names names = {0};
    bool prefix_exists = path_trie_find(&owner->trie, prefix) != NULL;
    int rc = path_trie_visit_children((path_trie*)&owner->trie, prefix,
                                      s_tree_store_names_append, &names);
    if (rc == BLOSC2_ERROR_NOT_FOUND) rc = BLOSC2_ERROR_SUCCESS;
    if (rc == BLOSC2_ERROR_SUCCESS)
        rc = s_tree_store_owner_collect_embed_children(owner, (const char*)prefix, &names,
                                                 &prefix_exists);
    if (rc == BLOSC2_ERROR_SUCCESS && names.count == 0 && !prefix_exists)
        rc = BLOSC2_ERROR_NOT_FOUND;
    return s_tree_store_names_finish(&names, node_names, size, rc);
}

static int s_tree_store_owner_get_descendants(const tstore_owner* owner, const uint8_t* prefix,
                                       uint8_t*** node_names, size_t* size) {
    assert(owner != NULL && prefix != NULL && prefix[0] != '\0');
    assert(node_names != NULL && size != NULL);
    tree_store_names names = {0};
    path_trie_node* node = path_trie_find(&owner->trie, prefix);
    int rc = BLOSC2_ERROR_SUCCESS;
    bool found = node != NULL;
    if (node != NULL) {
        uint8_t* root_key = s_tree_store_node_key(node);
        if (root_key == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
        rc = s_tree_store_names_append(root_key, &names);
        free(root_key);
        if (names.error < 0) rc = names.error;
        if (rc == BLOSC2_ERROR_SUCCESS &&
            (node->type == NODE_ROOT || node->type == NODE_STRUCTURAL)) {
            rc = path_trie_walk((path_trie*)&owner->trie, prefix,
                                s_tree_store_names_append, &names);
        }
    }
    if (rc == BLOSC2_ERROR_SUCCESS)
        rc = s_tree_store_owner_collect_embed_descendants(owner, (const char*)prefix, &names, &found);
    if (rc == BLOSC2_ERROR_SUCCESS && !found) rc = BLOSC2_ERROR_NOT_FOUND;
    return s_tree_store_names_finish(&names, node_names, size, rc);
}

static int s_tree_store_get_names(const tree_store* tstore, const uint8_t* prefix,
                                  uint8_t*** node_names, size_t* size, bool descendants) {
    assert(tstore != NULL);
    assert(prefix != NULL && prefix[0] != '\0');
    assert(node_names != NULL && size != NULL);
    *node_names = NULL;
    *size = 0;
    if (tstore->type == TSTORE_VIEW)
        return s_tree_store_view_names(tstore, prefix, node_names, size, descendants);
    return descendants
           ? s_tree_store_owner_get_descendants(&tstore->owner, prefix, node_names, size)
           : s_tree_store_owner_get_children(&tstore->owner, prefix, node_names, size);
}

/* == Public API == */

/* Resolve group attributes through the ultimate owner, without borrowing a
 * node across calls (views remain valid after node removal/recreation). */
static int s_tree_store_attr_node(const tree_store* tstore, const uint8_t* path,
                                  bool write, bool create, path_trie_node** node) {
    assert(node != NULL);
    *node = NULL;
    if (tstore == NULL || path == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (!s_tree_store_user_key_valid(path)) return BLOSC2_ERROR_INVALID_PARAM;
    tstore_owner* owner = tstore->type == TSTORE_VIEW ? tstore->view.owner
                                                     : (tstore_owner*)&tstore->owner;
    if (owner->closed ||
        (write && owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_RDONLY) ||
        (!write && owner->store_storage.mode == BLOSC2_STORE_OPEN_MODE_WRONLY))
        return BLOSC2_ERROR_INVALID_PARAM;
    uint8_t* full = NULL;
    int rc = s_tree_store_full_key(tstore, path, &full);
    if (rc < 0) return rc;
    if (full[1] != '\0' && !fs_relative_path_is_valid((const char*)full + 1))
        rc = BLOSC2_ERROR_INVALID_PARAM;
    else
        rc = s_tree_store_group(owner, full, create, node);
    free(full);
    return rc;
}

int blosc2_tree_store_attr_set(blosc2_tree_store* tstore, const uint8_t* path,
                               const uint8_t* name, const uint8_t* content, size_t content_size) {
    if (name == NULL || (content_size > 0 && content == NULL)) return BLOSC2_ERROR_NULL_POINTER;
    if (name[0] == '\0' || content_size > INT32_MAX) return BLOSC2_ERROR_INVALID_PARAM;
    path_trie_node* node = NULL;
    int rc = s_tree_store_attr_node(tstore, path, true, true, &node);
    if (rc < 0) return rc;
    blosc2_schunk* schunk = node->structural.vlmeta;
    bool fresh = schunk == NULL;
    if (fresh) {
        blosc2_storage storage = blosc2_get_blosc2_storage_defaults();
        blosc2_cparams cparams = blosc2_get_blosc2_cparams_defaults();
        cparams.typesize = 1;
        storage.cparams = &cparams;
        storage.contiguous = true;
        schunk = blosc2_schunk_new(&storage);
        if (schunk == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    rc = blosc2_vlmeta_exists(schunk, (const char*)name);
    blosc2_cparams cparams = blosc2_get_blosc2_cparams_defaults();
    cparams.typesize = 1;
    if (rc >= 0)
        rc = blosc2_vlmeta_update(schunk, (const char*)name, (uint8_t*)content,
                                  (int32_t)content_size, &cparams);
    else if (rc == BLOSC2_ERROR_NOT_FOUND)
        rc = blosc2_vlmeta_add(schunk, (const char*)name, (uint8_t*)content,
                               (int32_t)content_size, &cparams);
    if (rc < 0) {
        if (fresh) blosc2_schunk_free(schunk);
        return rc;
    }
    if (fresh) (void)path_trie_node_set_vlmeta(node, schunk);
    tstore_owner* owner = tstore->type == TSTORE_VIEW ? tstore->view.owner : &tstore->owner;
    owner->attrs_dirty = true;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_tree_store_attr_get(const blosc2_tree_store* tstore, const uint8_t* path,
                               const uint8_t* name, uint8_t** content, size_t* content_size) {
    if (content != NULL) *content = NULL;
    if (content_size != NULL) *content_size = 0;
    if (name == NULL || content == NULL || content_size == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (name[0] == '\0') return BLOSC2_ERROR_INVALID_PARAM;
    path_trie_node* node = NULL;
    int rc = s_tree_store_attr_node(tstore, path, false, false, &node);
    if (rc < 0) return rc;
    if (node->structural.vlmeta == NULL) return BLOSC2_ERROR_NOT_FOUND;
    int32_t length = 0;
    rc = blosc2_vlmeta_get(node->structural.vlmeta, (const char*)name, content, &length);
    if (rc < 0) return rc;
    *content_size = (size_t)length;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_tree_store_attr_remove(blosc2_tree_store* tstore, const uint8_t* path,
                                  const uint8_t* name) {
    if (name == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (name[0] == '\0') return BLOSC2_ERROR_INVALID_PARAM;
    path_trie_node* node = NULL;
    int rc = s_tree_store_attr_node(tstore, path, true, false, &node);
    if (rc < 0) return rc;
    if (node->structural.vlmeta == NULL) return BLOSC2_ERROR_NOT_FOUND;
    rc = blosc2_vlmeta_delete(node->structural.vlmeta, (const char*)name);
    if (rc < 0) return rc;
    tstore_owner* owner = tstore->type == TSTORE_VIEW ? tstore->view.owner : &tstore->owner;
    owner->attrs_dirty = true;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_tree_store_attr_exists(const blosc2_tree_store* tstore, const uint8_t* path,
                                  const uint8_t* name) {
    if (name == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (name[0] == '\0') return BLOSC2_ERROR_INVALID_PARAM;
    path_trie_node* node = NULL;
    int rc = s_tree_store_attr_node(tstore, path, false, false, &node);
    if (rc < 0) return rc;
    if (node->structural.vlmeta == NULL) return BLOSC2_ERROR_NOT_FOUND;
    rc = blosc2_vlmeta_exists(node->structural.vlmeta, (const char*)name);
    return rc < 0 ? rc : BLOSC2_ERROR_SUCCESS;
}

int blosc2_tree_store_attr_get_names(const blosc2_tree_store* tstore, const uint8_t* path,
                                     uint8_t*** names, size_t* count) {
    if (names != NULL) *names = NULL;
    if (count != NULL) *count = 0;
    if (names == NULL || count == NULL) return BLOSC2_ERROR_NULL_POINTER;
    path_trie_node* node = NULL;
    int rc = s_tree_store_attr_node(tstore, path, false, false, &node);
    if (rc == BLOSC2_ERROR_NOT_FOUND) return BLOSC2_ERROR_SUCCESS;
    if (rc < 0) return rc;
    if (node->structural.vlmeta == NULL) return BLOSC2_ERROR_SUCCESS;
    tree_store_names result = {0};
    blosc2_schunk* schunk = node->structural.vlmeta;
    for (int i = 0; i < schunk->nvlmetalayers; i++) {
        if (s_tree_store_names_append((const uint8_t*)schunk->vlmetalayers[i]->name, &result)) break;
    }
    return s_tree_store_names_finish(&result, names, count, BLOSC2_ERROR_SUCCESS);
}

int blosc2_tree_store_new(blosc2_tree_store** tstore, const uint8_t* urlpath, blosc2_embed_store* estore, int64_t threshold) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("blosc2_tree_store pointer cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *tstore = NULL;

    b2_storage_type storage_type = BLOSC2_STORE_SPARSE;
    blosc2_store_open_mode mode = BLOSC2_STORE_OPEN_MODE_RDWR;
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
    }

    tree_store* ts = NULL;
    path_trie_free_value free_value = s_path_trie_free_value_get(storage_type, mode);
    int rc = s_tree_store_new(&ts, free_value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create TreeStore");
        return rc;
    }

    if (urlpath == NULL) {
        ts->owner.store_storage.storage_type = BLOSC2_STORE_SPARSE;
        ts->owner.store_storage.mode = BLOSC2_STORE_OPEN_MODE_RDWR;
        ts->owner.store_storage.threshold = threshold;
        ts->owner.store_storage.estore = estore;
        if (ts->owner.store_storage.estore == NULL) {
            rc = blosc2_embed_store_new(&ts->owner.store_storage.estore, NULL,
                                        BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                        BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE);
        }
    } else {
    rc = b2_store_persistence_init(
        &ts->owner.store_storage,
        storage_type,
        mode,
        urlpath,
        estore,
        threshold
    );
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not init b2_store_storage");
        path_trie_destroy(&ts->owner.trie);
        free(ts);
        return rc;
    }
    if (urlpath != NULL) {
        rc = storage_type == BLOSC2_STORE_B2Z
                 ? fs_create_tmp_dir((char**)&ts->owner.store_storage.tmpdir)
                 : fs_mkdir((const char*)urlpath);
        if (rc < 0) {
            blosc2_embed_store* returned = NULL;
            (void)b2_store_persistence_abort(&ts->owner.store_storage, estore != NULL ? &returned : NULL);
            path_trie_destroy(&ts->owner.trie);
            free(ts);
            return rc;
        }
    }
    rc = s_tree_store_add_version(&ts->owner.store_storage);
    if (rc == BLOSC2_ERROR_SUCCESS) rc = s_tree_store_load_embed_attrs(&ts->owner);
    if (rc < 0) {
        if (urlpath != NULL) ts->owner.store_storage.mode = BLOSC2_STORE_OPEN_MODE_WRONLY;
        blosc2_embed_store* returned = NULL;
        (void)b2_store_persistence_abort(&ts->owner.store_storage, estore != NULL ? &returned : NULL);
        path_trie_destroy(&ts->owner.trie);
        free(ts);
        return rc;
    }

    *tstore = ts;
    return rc;
}


int blosc2_tree_store_open(blosc2_tree_store** tstore, const uint8_t* urlpath, blosc2_store_open_mode mode) {
    blosc2_io io = blosc2_get_blosc2_io_defaults();
    return blosc2_tree_store_open_udio(tstore, urlpath, mode, &io);
}


int blosc2_tree_store_open_udio(blosc2_tree_store** tstore, const uint8_t* urlpath, blosc2_store_open_mode mode, blosc2_io* io) {
    if (tstore == NULL || urlpath == NULL || io == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *tstore = NULL;
    if (urlpath[0] == '\0') {
        BLOSC_TRACE_ERROR("urlpath must be different from the empty string");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    b2_storage_type storage_type = s_get_storage_type_from_extension(urlpath);
    if ((int)storage_type == -1) {
        BLOSC_TRACE_ERROR("Could not infer the storage type from the urlpath's extension");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (!s_open_mode_is_right(mode)) {
        BLOSC_TRACE_ERROR("blosc2_store_open_mode is not right");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    tree_store* ts = NULL;
    path_trie_free_value free_value = s_path_trie_free_value_get(storage_type, mode);
    int rc = s_tree_store_new(&ts, free_value);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not create a new blosc2_tree_store");
        return rc;
    }

    b2_store_open_entry_fn open_entry = s_b2_store_storage_get_open_callback(storage_type, mode);
    rc = b2_store_persistence_open_recursive(
        &ts->owner.store_storage,
        storage_type,
        urlpath,
        mode,
        io,
        open_entry,
        ts
    );
    if (rc == BLOSC2_ERROR_SUCCESS) rc = s_tree_store_load_embed_attrs(&ts->owner);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not open store located at %s", (char*)urlpath);
        blosc2_tree_store_free(ts);
        return rc;
    }
    *tstore = ts;
    return BLOSC2_ERROR_SUCCESS;
}


int blosc2_tree_store_close(blosc2_tree_store* tstore) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("blosc2_tree_store pointer must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (tstore->type == TSTORE_VIEW) return BLOSC2_ERROR_SUCCESS;
    if (tstore->owner.closed) return BLOSC2_ERROR_SUCCESS;

    int rc = s_tree_store_persist_attrs(&tstore->owner);
    if (rc < 0) return rc;
    if (tstore->owner.store_storage.storage_type == BLOSC2_STORE_B2D ||
        tstore->owner.store_storage.storage_type == BLOSC2_STORE_B2Z) {
        rc = b2_store_persistence_flush(&tstore->owner.store_storage);
    }
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not close the TreeStore");
    }
    if (rc == BLOSC2_ERROR_SUCCESS) tstore->owner.closed = true;
    return rc;
}


void blosc2_tree_store_free(blosc2_tree_store* tstore) {
    if (tstore == NULL) return;
    if (tstore->type == TSTORE_VIEW) {
        free(tstore->view.prefix);
        free(tstore);
        return;
    }
    /* A contiguous TreeStore borrows its ZIP buffer, as DictStore does. */
    if (tstore->owner.store_storage.storage_type == BLOSC2_STORE_CONTIGUOUS)
        tstore->owner.store_storage.urlpath = NULL;
    b2_store_persistence_destroy(&tstore->owner.store_storage);
    path_trie_destroy(&tstore->owner.trie);
    free(tstore);
}


int blosc2_tree_store_get(const blosc2_tree_store* tstore, const uint8_t* key,
                          blosc2_store_value* value) {
    if (tstore == NULL || key == NULL || value == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *value = (blosc2_store_value){0};
    if (!s_tree_store_user_key_valid(key)) {
        BLOSC_TRACE_ERROR("TreeStore key is empty, reserved or contains dot segments");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (tstore->type == TSTORE_VIEW)
        return s_tree_store_view_get(&tstore->view, key, value);
    return s_tree_store_owner_get(&tstore->owner, key, value);
}


int blosc2_tree_store_set(blosc2_tree_store* tstore, const uint8_t* key,
                          blosc2_store_value* value) {
    if (tstore == NULL || key == NULL || value == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (!s_tree_store_user_key_valid(key) ||
        value->tag != BLOSC2_STORE_VALUE_SCHUNK || value->schunk == NULL) {
        BLOSC_TRACE_ERROR("TreeStore set requires a valid non-reserved key and a non-NULL SChunk value");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (tstore->type == TSTORE_VIEW)
        return s_tree_store_view_set(&tstore->view, key, value);
    return s_tree_store_owner_set(&tstore->owner, key, value);
}


int blosc2_tree_store_remove(blosc2_tree_store* tstore, const uint8_t* key) {
    if (tstore == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (!s_tree_store_user_key_valid(key)) {
        BLOSC_TRACE_ERROR("TreeStore key is empty, reserved or contains dot segments");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (tstore->type == TSTORE_VIEW)
        return s_tree_store_view_remove(&tstore->view, key);
    return s_tree_store_owner_remove(&tstore->owner, key);
}


size_t blosc2_tree_store_get_length(const blosc2_tree_store* tstore) {
    if (tstore == NULL) return 0;
    if (tstore->type == TSTORE_VIEW) {
        uint8_t** names = NULL;
        size_t count = 0;
        size_t length = blosc2_tree_store_contains_key(tstore, (const uint8_t*)"/") ? 1 : 0;
        if (blosc2_tree_store_get_descendants(tstore, (const uint8_t*)"/",
                                             &names, &count) < 0) return 0;
        for (size_t i = 0; i < count; i++) {
            if (strcmp((const char*)names[i], "/") != 0 &&
                blosc2_tree_store_contains_key(tstore, names[i])) length++;
            free(names[i]);
        }
        free(names);
        return length;
    }

    size_t length = tstore->owner.trie.leaf_count;
    blosc2_embed_store_iter iter = {0};
    priv_embed_store_iter_init(&iter, tstore->owner.store_storage.estore);
    while (blosc2_embed_store_iter_next(&iter)) {
        if (!s_tree_store_key_is_private(blosc2_embed_store_iter_get_key(&iter))) length++;
    }
    return length;
}


bool blosc2_tree_store_contains_key(const blosc2_tree_store* tstore, const uint8_t* key) {
    if (tstore == NULL || key == NULL) return false;
    if (!s_tree_store_user_key_valid(key)) return false;
    if (tstore->type == TSTORE_VIEW)
        return s_tree_store_view_contains_key(&tstore->view, key);
    return s_tree_store_owner_contains_key(&tstore->owner, key);
}


int64_t blosc2_tree_store_get_threshold(const blosc2_tree_store* tstore) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("tstore cannot be NULL");
        return 0;
    }
    return s_tree_store_owner(tstore)->store_storage.threshold;
}


int blosc2_tree_store_set_threshold(blosc2_tree_store* tstore, int64_t threshold) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("tstore cannot be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    // Threshold can be <= 0, in that case, it is assumed that the user does not want to use the EmbedStore anymore.
    tstore_owner* owner = tstore->type == TSTORE_VIEW ? tstore->view.owner : &tstore->owner;
    owner->store_storage.threshold = threshold;
    return BLOSC2_ERROR_SUCCESS;
}


int blosc2_tree_store_get_version(const blosc2_tree_store* tstore) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("Cannot return version from a NULL pointer");
        return BLOSC2_ERROR_NULL_POINTER;
    }

    uint8_t* packed = NULL;
    int32_t packed_size = 0;
    int rc = blosc2_meta_get(s_tree_store_owner(tstore)->store_storage.estore->schunk, (const char*)b2tree,
                             &packed, &packed_size);
    if (rc < 0) return rc;
    int version = msgpack_validate_and_return_version(packed, (size_t)packed_size);
    free(packed);
    return version;
}

blosc2_store_open_mode blosc2_tree_store_get_open_mode(const blosc2_tree_store* tstore) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("tstore must be different from NULL");
        return -1;
    }
    const tstore_owner* owner;
    if (tstore->type == TSTORE_VIEW) {
        owner = tstore->view.owner;
    } else {
        owner = &tstore->owner;
    }
    return owner->store_storage.mode;
}


int blosc2_tree_store_to_buffer(const blosc2_tree_store* tstore, void** pbuffer, size_t* psize) {
    if (tstore == NULL || pbuffer == NULL || psize == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (tstore->type == TSTORE_VIEW ||
        tstore->owner.store_storage.storage_type != BLOSC2_STORE_SPARSE) {
        BLOSC_TRACE_ERROR("This function is only supported for in-memory storage type");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *pbuffer = NULL;
    *psize = 0;

    zip_archive* za = ziputils_archive_new();
    if (za == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    int rc = BLOSC2_ERROR_SUCCESS;
    if (!ziputils_writer_init_heap(za)) {
        ziputils_archive_free(za);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    /* Build an export index without the persisted metadata snapshots. The
       live node containers below are authoritative, including in sparse
       stores initialized with an existing EmbedStore. */
    blosc2_embed_store* export_embed = NULL;
    rc = blosc2_embed_store_new(&export_embed, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE);
    if (rc == BLOSC2_ERROR_SUCCESS) {
        blosc2_schunk* source = tstore->owner.store_storage.estore->schunk;
        for (int i = 0; i < source->nmetalayers && rc >= 0; i++) {
            blosc2_metalayer* layer = source->metalayers[i];
            if (strcmp(layer->name, b2embed) == 0) continue;
            rc = blosc2_meta_add(export_embed->schunk, layer->name, layer->content, layer->content_len);
        }
        for (int i = 0; i < source->nvlmetalayers && rc >= 0; i++) {
            const char* name = source->vlmetalayers[i]->name;
            if (strcmp(name, b2embed_msgpack_vlmeta) == 0) continue;
            uint8_t* content = NULL;
            int32_t length = 0;
            rc = blosc2_vlmeta_get(source, name, &content, &length);
            if (rc >= 0)
                rc = blosc2_vlmeta_add(export_embed->schunk, name, content, length, NULL);
            free(content);
        }
        if (rc >= 0) rc = BLOSC2_ERROR_SUCCESS;
    }
    if (rc == BLOSC2_ERROR_SUCCESS) {
        blosc2_embed_store_iter iter = {0};
        priv_embed_store_iter_init(&iter, tstore->owner.store_storage.estore);
        while (blosc2_embed_store_iter_next(&iter)) {
            const uint8_t* key = blosc2_embed_store_iter_get_key(&iter);
            if (s_tree_store_key_is_private(key)) continue;
            blosc2_store_value value = {0};
            rc = blosc2_embed_store_iter_get_container(&iter, &value);
            if (rc == BLOSC2_ERROR_SUCCESS) rc = blosc2_embed_store_set(export_embed, key, &value);
            blosc2_store_value_free(&value);
            if (rc < 0) break;
        }
        if (rc == BLOSC2_ERROR_SUCCESS) rc = blosc2_embed_store_flush(export_embed);
    }
    uint8_t* estore_buffer = NULL;
    size_t estore_size = 0;
    if (rc == BLOSC2_ERROR_SUCCESS)
        rc = blosc2_embed_store_to_buffer(export_embed, &estore_buffer, &estore_size);
    if (export_embed != NULL) blosc2_embed_store_free(export_embed);
    if (rc == BLOSC2_ERROR_SUCCESS &&
        !ziputils_writer_add_entry(za, b2e_name, estore_buffer, estore_size))
        rc = BLOSC2_ERROR_WRITE_BUFFER;
    free(estore_buffer);
    tree_store_zip_context context = {.tstore = tstore, .archive = za};
    if (rc == BLOSC2_ERROR_SUCCESS && s_tree_store_add_zip_value((const uint8_t*)"/", &context))
        rc = context.error;
    if (rc == BLOSC2_ERROR_SUCCESS)
        rc = path_trie_walk((path_trie*)&tstore->owner.trie, (const uint8_t*)"/",
                            s_tree_store_add_zip_value, &context);
    if (rc == BLOSC2_ERROR_SUCCESS) rc = context.error;
    if (rc == BLOSC2_ERROR_SUCCESS && !ziputils_writer_finalize_heap(za, pbuffer, psize))
        rc = BLOSC2_ERROR_MEMORY_ALLOC;
    ziputils_writer_end(za);
    ziputils_archive_free(za);
    if (rc < 0) {
        free(*pbuffer);
        *pbuffer = NULL;
        *psize = 0;
    }
    return rc;
}


int blosc2_tree_store_to_b2z(blosc2_tree_store* tstore, const uint8_t* destination_urlpath) {
    if (tstore == NULL || destination_urlpath == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (destination_urlpath[0] == '\0' || !string_has_extension(destination_urlpath, b2z_extension))
        return BLOSC2_ERROR_INVALID_PARAM;
    return s_tree_store_to_disk(tstore, destination_urlpath, false);
}


int blosc2_tree_store_to_b2d(blosc2_tree_store* tstore, const uint8_t* destination_urlpath) {
    if (tstore == NULL || destination_urlpath == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (destination_urlpath[0] == '\0' || !string_has_extension(destination_urlpath, b2d_extension))
        return BLOSC2_ERROR_INVALID_PARAM;
    return s_tree_store_to_disk(tstore, destination_urlpath, true);
}


int blosc2_tree_store_from_buffer(blosc2_tree_store** tstore, void* buffer, size_t size) {
    if (tstore == NULL || buffer == NULL) {
        BLOSC_TRACE_ERROR("Cannot pass NULL arguments to this function");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (size == 0) {
        BLOSC_TRACE_ERROR("Size must be greater than 0");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *tstore = NULL;

    zip_archive* za = ziputils_archive_new();
    if (za == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    if (!ziputils_reader_init_heap(za, buffer, size)) {
        ziputils_archive_free(za);
        return BLOSC2_ERROR_FAILURE;
    }
    tree_store* ts = NULL;
    int rc = s_tree_store_new(&ts, NULL);
    if (rc < 0) goto from_buffer_done;
    ts->owner.store_storage.storage_type = BLOSC2_STORE_CONTIGUOUS;
    ts->owner.store_storage.mode = BLOSC2_STORE_OPEN_MODE_RDONLY;
    ts->owner.store_storage.urlpath = buffer;
    ts->owner.buffer_size = size;
    ts->owner.store_storage.estore = NULL;
    zip_archive_iter* iter = ziputils_reader_init_iter(za);
    if (iter == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto from_buffer_done; }
    while (ziputils_reader_iter_next(iter)) {
        if (ziputils_reader_iter_is_dir(iter)) continue;
        uint8_t* name = NULL;
        size_t name_len = 0;
        rc = ziputils_reader_iter_get_filename(iter, &name, &name_len);
        if (rc < 0) break;
        int64_t offset = (int64_t)ziputils_reader_iter_get_offset(iter);
        size_t length = ziputils_reader_iter_get_length(iter);
        if (strcmp((char*)name, (const char*)b2e_name) == 0) {
            blosc2_schunk* sc = blosc2_schunk_from_buffer((uint8_t*)buffer + offset, (int64_t)length, true);
            if (sc == NULL) rc = BLOSC2_ERROR_FAILURE;
            else rc = blosc2_embed_store_from_schunk(&ts->owner.store_storage.estore, sc, false);
        } else {
            b2_store_disk_entry entry = {.filename = name, .offset = offset, .length = length};
            rc = s_open_callback_zip(ts, &entry);
            name = NULL; /* The callback owns the filename. */
        }
        free(name);
        if (rc < 0) break;
    }
    ziputils_reader_iter_free(iter);
    if (rc == BLOSC2_ERROR_SUCCESS && ts->owner.store_storage.estore == NULL)
        rc = BLOSC2_ERROR_INVALID_PARAM;
    if (rc == BLOSC2_ERROR_SUCCESS) rc = s_tree_store_load_embed_attrs(&ts->owner);
    if (rc == BLOSC2_ERROR_SUCCESS) *tstore = ts;
from_buffer_done:
    if (rc < 0) blosc2_tree_store_free(ts);
    ziputils_reader_end(za);
    ziputils_archive_free(za);
    return rc;
}


int blosc2_tree_store_get_subtree(blosc2_tree_store* tstore, const uint8_t* prefix,
                                  blosc2_tree_store** subtree) {
    if (subtree == NULL) {
        BLOSC_TRACE_ERROR("Subtree output must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *subtree = NULL;
    if (tstore == NULL || prefix == NULL) {
        BLOSC_TRACE_ERROR("TreeStore and subtree prefix must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (!s_tree_store_user_key_valid(prefix)) {
        BLOSC_TRACE_ERROR("Subtree prefix is empty, reserved or contains dot segments");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    uint8_t* full = NULL;
    int rc = s_tree_store_full_key(tstore, prefix, &full);
    if (rc < 0) return rc;
    tree_store* view = calloc(1, sizeof(*view));
    if (view == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate a TreeStore view");
        free(full);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    view->type = TSTORE_VIEW;
    view->view.owner = tstore->type == TSTORE_VIEW ? tstore->view.owner : &tstore->owner;
    view->view.prefix = full;
    view->view.prefix_length = strlen((const char*)full);
    *subtree = view;
    return BLOSC2_ERROR_SUCCESS;
}

int blosc2_tree_store_member_window(blosc2_tree_store* tstore, const uint8_t* key, int64_t* offset, size_t* length) {
    if (offset != NULL) *offset = 0;
    if (length != NULL) *length = 0;
    if (tstore == NULL || key == NULL || offset == NULL || length == NULL) {
        BLOSC_TRACE_ERROR("Arguments must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    if (!s_tree_store_user_key_valid(key)) {
        BLOSC_TRACE_ERROR("Member key is empty, reserved or contains dot segments");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    const tstore_owner* owner = s_tree_store_owner(tstore);
    if (owner->store_storage.storage_type != BLOSC2_STORE_B2Z || owner->store_storage.mode != BLOSC2_STORE_OPEN_MODE_RDONLY) {
        BLOSC_TRACE_ERROR("For member_window to work, the TreeStore must be a B2Z store and in RDONLY mode");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    const uint8_t* resolved = key;
    uint8_t* allocated = NULL;
    if (tstore->type == TSTORE_VIEW) {
        int rc = s_tree_store_join_key(tstore->view.prefix, tstore->view.prefix_length, key, &allocated);
        if (rc < 0) {
            BLOSC_TRACE_ERROR("Could not resolve member key relative to the TreeStore view");
            return rc;
        }
        resolved = allocated;
    }
    if (blosc2_embed_store_contains_key(owner->store_storage.estore, resolved)) {
        BLOSC_TRACE_ERROR("Embedded values do not have an independent ZIP member window");
        free(allocated);
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    path_trie_node* node = path_trie_find(&owner->trie, resolved);
    free(allocated);
    if (node == NULL) {
        BLOSC_TRACE_ERROR("The key '%s' does not exist", (const char*)key);
        return BLOSC2_ERROR_NOT_FOUND;
    }
    switch (node->type) {
    case NODE_ROOT:
    case NODE_OBJECT:
    case NODE_STRUCTURAL:
        BLOSC_TRACE_ERROR("Only externalized leaf values have a ZIP member window");
        return BLOSC2_ERROR_INVALID_PARAM;
    case NODE_LEAF: {
        b2_store_persistence_value* value = node->leaf.value;
        if (value == NULL) {
            BLOSC_TRACE_ERROR("A value was expected but it was not found");
            return BLOSC2_ERROR_FAILURE;
        }
        *offset = value->f_zip.offset;
        *length = value->f_zip.length;
        return BLOSC2_ERROR_SUCCESS;
    }
    default:
        BLOSC_TRACE_ERROR("Node type is invalid");
        return BLOSC2_ERROR_FAILURE;
    }
}


int blosc2_tree_store_get_children(const blosc2_tree_store* tstore, const uint8_t* prefix,
                                    uint8_t*** node_names, size_t* size) {
    if (tstore == NULL || prefix == NULL || node_names == NULL || size == NULL)
        return BLOSC2_ERROR_NULL_POINTER;
    *node_names = NULL;
    *size = 0;
    if (!s_tree_store_user_key_valid(prefix)) return BLOSC2_ERROR_INVALID_PARAM;
    return s_tree_store_get_names(tstore, prefix, node_names, size, false);
}


int blosc2_tree_store_get_descendants(const blosc2_tree_store* tstore, const uint8_t* prefix,
                                       uint8_t*** node_names, size_t* size) {
    if (tstore == NULL || prefix == NULL || node_names == NULL || size == NULL)
        return BLOSC2_ERROR_NULL_POINTER;
    *node_names = NULL;
    *size = 0;
    if (!s_tree_store_user_key_valid(prefix)) return BLOSC2_ERROR_INVALID_PARAM;
    return s_tree_store_get_names(tstore, prefix, node_names, size, true);
}


blosc2_tree_store_walker* blosc2_tree_store_walker_new(blosc2_tree_store* tstore, const uint8_t* root, bool topdown) {
    if (tstore == NULL) {
        BLOSC_TRACE_ERROR("tstore cannot be NULL");
        return NULL;
    }

    if (root == NULL) root = (const uint8_t*)"/";
    if (!s_tree_store_user_key_valid(root)) {
        BLOSC_TRACE_ERROR("Walker root is empty, reserved or contains dot segments");
        return NULL;
    }
    blosc2_tree_store_walker* walker = calloc(1, sizeof(blosc2_tree_store_walker));
    if (walker == NULL) {
        BLOSC_TRACE_ERROR("Could not allocate blosc2_tree_store_walker");
        return NULL;
    }
    walker->owner = tstore->type == TSTORE_VIEW ? tstore->view.owner : &tstore->owner;
    uint8_t* full = NULL;
    const uint8_t* walk_root = root;
    if (tstore->type == TSTORE_VIEW) {
        if (s_tree_store_full_key(tstore, root, &full) < 0 ||
            string_duplicate(tstore->view.prefix, &walker->prefix) < 0) {
            free(full);
            free(walker);
            return NULL;
        }
        walker->prefix_length = tstore->view.prefix_length;
        walk_root = full;
    }

    int rc = path_trie_walker_init(&walker->walker, &walker->owner->trie, walk_root, topdown);
    free(full);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not initialise the path trie walker");
        free(walker->prefix);
        free(walker);
        return NULL;
    }
    return walker;
}


void blosc2_tree_store_walker_free(blosc2_tree_store_walker* walker) {
    if (walker == NULL) return;
    path_trie_walker_destroy(&walker->walker);
    free(walker->structural);
    free(walker->leaves);
    free(walker->prefix);
    free(walker);
}


bool blosc2_tree_store_walker_next(blosc2_tree_store_walker* walker) {
    if (walker == NULL) {
        BLOSC_TRACE_ERROR("walker cannot be NULL");
        return false;
    }

    if (!path_trie_walker_next(&walker->walker)) {
        walker->structural_count = 0;
        walker->leaves_count = 0;
        return false;
    }

    int rc = s_walker_collect_children(walker);
    if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not collect the children of the current node");
        walker->structural_count = 0;
        walker->leaves_count = 0;
        return false;
    }
    return true;
}


const uint8_t* blosc2_tree_store_walker_get_current_path(const blosc2_tree_store_walker* walker) {
    if (walker == NULL) {
        BLOSC_TRACE_ERROR("walker cannot be NULL");
        return NULL;
    }

    // Borrowed from the path trie walker: it owns the buffer and reuses it on
    // every next(), so the caller must duplicate it to keep it around.
    const uint8_t* full = path_trie_walker_get_current_path(&walker->walker, NULL);
    if (full == NULL || walker->prefix == NULL) return full;
    return s_tree_store_relative_key(full, walker->prefix, walker->prefix_length);
}


const uint8_t* const* blosc2_tree_store_walker_get_group_nodes(const blosc2_tree_store_walker* walker, size_t* size) {
    if (walker == NULL || size == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return NULL;
    }
    *size = walker->structural_count;
    return (const uint8_t* const*)walker->structural;
}


const uint8_t* const* blosc2_tree_store_walker_get_leaf_nodes(const blosc2_tree_store_walker* walker, size_t* size) {
    if (walker == NULL || size == NULL) {
        BLOSC_TRACE_ERROR("All parameters must be different from NULL");
        return NULL;
    }
    *size = walker->leaves_count;
    return (const uint8_t* const*)walker->leaves;
}

int blosc2_tree_store_walker_get_container(const blosc2_tree_store_walker* walker, const uint8_t* relative_leaf, blosc2_store_value* value) {
    if (walker == NULL || relative_leaf == NULL || value == NULL) {
        BLOSC_TRACE_ERROR("Arguments must be different from NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *value = (blosc2_store_value){0};

    if (!s_tree_store_user_key_valid(relative_leaf)) {
        BLOSC_TRACE_ERROR("Walker path is empty, reserved or contains dot segments");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    const path_trie_walker* ptwalk = &walker->walker;
    path_trie_node* current = path_trie_walker_get_current_node(ptwalk);
    int rc = s_tree_store_owner_get_from_node_relative(walker->owner, current, relative_leaf, value);
    if (rc != BLOSC2_ERROR_NOT_FOUND || current == NULL) return rc;

    /* Embedded-only descendants are not in the trie. Build their full key
       from the current path, without resolving that path from the trie root. */
    const uint8_t* path = path_trie_walker_get_current_path(ptwalk, NULL);
    uint8_t* full = NULL;
    rc = s_tree_store_join_key(path, strlen((const char*)path), relative_leaf, &full);
    if (rc == BLOSC2_ERROR_SUCCESS)
        rc = blosc2_embed_store_get(walker->owner->store_storage.estore, full, value);
    free(full);
    return rc;
}
