/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#ifndef BLOSC_PATH_TRIE_H
#define BLOSC_PATH_TRIE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * path_trie - internal helper for the TreeStore.
 *
 * This is NOT part of the public API of the library. It is an auxiliary data
 * structure used by the TreeStore (which is allowed to see its internals) to
 * keep hierarchical keys, like "/some/key", in a tree of segments. The end
 * user only ever talks to the TreeStore API.
 *
 * Notes:
 *   - Children of a node are kept sorted by segment, so lookup is a binary
 *     search and iteration is ordered.
 *   - The public-facing string type is `const uint8_t *`; inside the struct
 *     the owned copies are plain `uint8_t *`.
 *   - Every key handed out by the traversal helpers is owned by the trie (or
 *     by the walker). The caller must copy it if it needs to outlive the call.
 *   - Group nodes own optional, opaque values. A value prevents automatic
 *     pruning, but never explicit recursive removal or destruction.
 */

typedef enum {
    NODE_ROOT,
    NODE_LEAF,
    NODE_STRUCTURAL,
    NODE_OBJECT,
}path_trie_node_type;

typedef struct path_trie_node path_trie_node;
struct path_trie_node {
    uint8_t* segment; // This is a string
    size_t segment_length;
    path_trie_node* parent;
    union {
        struct {
            void* value;
        }leaf;
        struct {
            path_trie_node** children;
            size_t children_length;
            size_t children_capacity;
            /* Optional opaque value. Owned by the trie; NULL when absent.
             * Valid for both NODE_ROOT and NODE_STRUCTURAL nodes. */
            void* value;
        }structural;
        struct {
            void* object;
        }object;
    };
    path_trie_node_type type;
};

/* For leaf values, release only owned contents of the copied value, not the
 * allocation passed to this callback. PathTrie frees that allocation itself,
 * including when the callback is NULL. */
typedef void (*path_trie_free_value)(void*);

/* Unlike the leaf callback, this releases the entire group value allocation,
 * including its contents. It must not perform persistence operations.
 * When NULL, group values are released with free(). */
typedef void (*path_trie_free_group_value)(void*);
typedef struct {
    path_trie_node* root;
    size_t leaf_count; // The amount of leafs in the trie
    size_t value_size; // Values are copied into trie-owned allocations.
    path_trie_free_value free_value;
    /* Configure after init, before attaching group values; do not change while
     * values are owned by the trie. */
    path_trie_free_group_value free_group_value;
}path_trie;

/*
 * Visitor used by the traversal helpers.
 *   key      : absolute key of the visited node. It is owned by the trie and
 *              is only valid during the call, so the user must copy it to keep
 *              it.
 *   userdata : opaque pointer passed through unchanged.
 * Return 0 to keep visiting, non-zero to stop early.
 */
typedef int (*path_trie_visit_fn)(const uint8_t* key, void* userdata);

/*
 * Stateful walker over the structural nodes of a subtree.
 *
 * It walks the groups (ROOT/STRUCTURAL) in `topdown` order and, for each one,
 * exposes the current node and its full path. The walker owns the path buffer
 * and rebuilds it on every step, so the caller must copy it if it needs to
 * outlive the walker or the next call to path_trie_walker_next().
 *
 * The walk is a cursor over the live tree driven by the parent links, so it
 * uses O(1) extra memory regardless of the tree size. Do not mutate the trie
 * while walking it.
 *
 * The child names (structural vs leaf) are not materialised here: the TreeStore
 * can read them straight from `current`'s children, since it is allowed to see
 * the internals.
 */
typedef struct path_trie_walker path_trie_walker;
struct path_trie_walker {
    path_trie_node* root;     // Subtree root (borrowed); the walk never goes above it
    path_trie_node* current;  // Current node (borrowed), valid after next() == true
    bool topdown;
    bool started;
    int error;

    uint8_t* path;            // Owned full path of `current`
    size_t path_length;
};

/* "Public" API (internal to the library) */

int path_trie_init(path_trie* trie, size_t value_size, path_trie_free_value free_value);
void path_trie_destroy(path_trie* trie);

path_trie_node* path_trie_find(const path_trie* trie, const uint8_t* key);
/* Missing groups return success and NULL. Leaf/object ancestors are invalid. */
int path_trie_find_group(const path_trie* trie, const uint8_t* key, path_trie_node** group);
int path_trie_get(const path_trie* trie, const uint8_t* key, void** value);
/* Borrow the node's value; NULL nodes and group nodes return NOT_FOUND. */
int path_trie_get_from_node(const path_trie_node* node, void** value);
/* Resolve relative_path from node, never from the trie root. Leading/repeated
 * slashes are ignored; slash-only paths address node itself. Reject NULL,
 * empty paths and '.'/'..' segments. The returned value is borrowed. */
int path_trie_get_from_node_relative(const path_trie_node* node,
                                     const uint8_t* relative_path, void** value);
int path_trie_get_prefix(const path_trie* trie, const uint8_t* prefix, const uint8_t* key, void** value);

// The key is borrowed; the value is copied (value_size bytes) into the trie.
int path_trie_set(path_trie* trie, const uint8_t* key, void* value);

/*
 * This is the same as set, with a difference, the prefix specifies the root of where to start.
 * For example, this key '/some/key' used in the normal set function can be used in this function like this:
 * prefix='/some' and key='key'.
 *
 * This, by itself does not seem very useful, but it really is when making views. A PathTrie view is just a pointer
 * to a PathTrie and a segment (prefix). This also applies to get_prefix.
 */
int path_trie_set_prefix(path_trie* trie, const uint8_t* prefix, const uint8_t* key, void* value);
/* Remove the addressed subtree, including its initial node's group value.
 * Values never prevent explicit removal. "/" clears all children and the root
 * value while preserving the root node. Afterwards, prune empty ancestors
 * without group values. Leaf count excludes group values. */
int path_trie_remove(path_trie* trie, const uint8_t* key);
/* Remove one subtree without pruning ancestors during a post-order traversal. */
void path_trie_remove_child(path_trie* trie, path_trie_node* node);

/*
 * Opaque group values.
 *
 * Values are attached to group nodes (root or structural) without copying.
 * Ownership transfers only on successful set; a value must not be shared
 * between nodes. Replacing it releases the previous value. Deleting it prunes
 * the group if childless, propagating upwards through empty, valueless groups.
 */

/* Materialise key as a group, creating missing parents. "/" addresses the root.
 * The path is rejected if it addresses a leaf or an opaque object. The returned
 * node is borrowed. */
int path_trie_ensure_group(path_trie* trie, const uint8_t* key, path_trie_node** group);

/* Attach a non-NULL value, creating the group if needed. Passing the value
 * already attached to that group is a successful no-op. */
int path_trie_set_group_value(path_trie* trie, const uint8_t* key, void* value);

/* Borrow the group's value, or NULL if the group or its value is
 * missing. Never creates a group. */
void* path_trie_get_group_value(const path_trie* trie, const uint8_t* key);

/* Release the group's value, pruning the group if it becomes empty.
 * Return NOT_FOUND if no group value exists. The root is never pruned. */
int path_trie_delete_group_value(path_trie* trie, const uint8_t* key);

/* Traversal helpers (visitor based) */
int path_trie_visit_children(path_trie* trie, const uint8_t* path,
                             path_trie_visit_fn visit, void* userdata);
int path_trie_walk(path_trie* trie, const uint8_t* path,
                   path_trie_visit_fn visit, void* userdata);

/* Stateful walker */
int path_trie_walker_init(path_trie_walker* walker, path_trie* trie,
                          const uint8_t* root, bool topdown);
void path_trie_walker_destroy(path_trie_walker* walker);
path_trie_walker* path_trie_walker_new(path_trie* trie, const uint8_t* root, bool topdown);
void path_trie_walker_free(path_trie_walker* walker);
bool path_trie_walker_next(path_trie_walker* walker);
int path_trie_walker_get_error(const path_trie_walker* walker);
path_trie_node* path_trie_walker_get_current_node(const path_trie_walker* walker);
const uint8_t* path_trie_walker_get_current_path(const path_trie_walker* walker, size_t* length);

#endif //BLOSC_PATH_TRIE_H
