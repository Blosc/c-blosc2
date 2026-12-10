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

struct blosc2_tree_store {
    path_trie trie;           // Hierarchical index of the leaves (replaces DictStore's flat hash map)
    // TODO: Consider creating a map to store the object_registry
    //hash_map object_registry;
    b2_store_persistence store_storage; // Used to manage persistence
    bool closed; // To make blosc2_tree_store_close be a function that can be called multiple times, like DictStore
};

struct blosc2_tree_store_walker {
    path_trie_walker walker;
    blosc2_tree_store* tstore;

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
