/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#ifndef BLOSC_TREE_STORE_PRIVATE_H
#define BLOSC_TREE_STORE_PRIVATE_H

#include <stores.h>
#include <utils/stores.h>
#include <utils/hash_map.h>
#include <utils/path_trie.h>

typedef struct {
    path_trie trie;                                  // Hierarchical index of the leaves (replaces DictStore's flat hash map)
    // TODO: Consider creating a map to store the object_registry
    //hash_map object_registry;
    b2_store_persistence store_storage;              // Used to manage persistence
    size_t buffer_size;                              // Size of the borrowed contiguous ZIP buffer.
    bool closed;                                     // To make blosc2_tree_store_close be a function that can be called multiple times, like DictStore
    bool attrs_dirty;                                // Group containers changed since the last persistence pass.
}tstore_owner;

typedef struct {
    tstore_owner* owner; // Borrowed ultimate owner; it must outlive the view.
    uint8_t* prefix; // Owned normalized absolute prefix, including the leading '/'.
    size_t prefix_length; // Excludes the terminating NUL.
}tstore_view;

struct blosc2_tree_store {
    union {
        tstore_owner owner;
        tstore_view view;
    };
    enum {TSTORE_VIEW = 1, TSTORE_OWNER = 2} type;
};

struct blosc2_tree_store_walker {
    path_trie_walker walker;
    tstore_owner* owner;
    uint8_t* prefix; // Owned view prefix; NULL for an owner walker.
    size_t prefix_length;

    // Borrowed names of the current node's children, split by kind. They are
    // rebuilt on every path_trie_walker_next() and stay valid until the next one.
    const uint8_t** structural;
    size_t structural_count;
    size_t structural_capacity;

    const uint8_t** leaves;
    size_t leaves_count;
    size_t leaves_capacity;
};

#endif //BLOSC_TREE_STORE_PRIVATE_H
