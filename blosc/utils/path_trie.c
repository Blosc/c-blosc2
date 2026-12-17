/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include "path_trie.h"
#include <blosc2.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define NODE_INITIAL_CAPACITY 4
#define NODE_RESIZE_FACTOR 2

/*
 * Here, keys will be separated by '/' strings, for example, a valid key is 'a/valid/key'. Or this, '/a/valid/key' is
 * also allowed
 */

static bool node_is_structural(const path_trie_node* node) {
    return node->type == NODE_ROOT || node->type == NODE_STRUCTURAL;
}

static path_trie_node* node_new(const uint8_t* segment, size_t segment_length, path_trie_node* parent, path_trie_node_type type) {
    assert(segment != NULL);
    path_trie_node* node = calloc(1, sizeof(path_trie_node));
    if (node == NULL) return NULL;

    uint8_t* node_segment = malloc(segment_length + 1);
    if (node_segment == NULL) {
        free(node);
        return NULL;
    }
    memcpy(node_segment, segment, segment_length);
    node_segment[segment_length] = '\0';
    node->segment = node_segment;
    node->segment_length = segment_length;
    node->parent = parent;
    node->type = type;
    //node->meta = NULL;
    return node;
}

/* The callback destroys contents, never the trie-owned value allocation. */
static void leaf_value_free(path_trie* trie, void* value) {
    assert(trie != NULL);
    if (value != NULL && trie->free_value != NULL) trie->free_value(value);
    free(value);
}

static void group_value_free(path_trie* trie, path_trie_node* node) {
    assert(trie != NULL);
    assert(node != NULL && node_is_structural(node));
    if (node->structural.value == NULL) return;
    if (trie->free_group_value != NULL) {
        trie->free_group_value(node->structural.value);
    } else {
        free(node->structural.value);
    }
    node->structural.value = NULL;
}

static void node_clear_group(path_trie* trie, path_trie_node* node);

// Recursive function
static void node_free(path_trie* trie, path_trie_node* node) {
    if (node == NULL) return;
    switch (node->type) {
    case NODE_LEAF:
        leaf_value_free(trie, node->leaf.value);
        break;
    case NODE_OBJECT:
        if (trie->free_value != NULL && node->object.object != NULL) {
            trie->free_value(node->object.object);
        }
        break;
    case NODE_ROOT:
    case NODE_STRUCTURAL:
        node_clear_group(trie, node);
        break;
    }
    free(node->segment);
    free(node);
}

/* Also used to clear the root without freeing the root node itself. */
static void node_clear_group(path_trie* trie, path_trie_node* node) {
    assert(trie != NULL);
    assert(node != NULL && node_is_structural(node));
    group_value_free(trie, node);
    for (size_t i = 0; i < node->structural.children_length; i++) {
        node_free(trie, node->structural.children[i]);
    }
    free(node->structural.children);
    node->structural.children = NULL;
    node->structural.children_length = 0;
    node->structural.children_capacity = 0;
}

static const uint8_t* next_segment(const uint8_t* key, size_t* ppos, size_t* plength) {
    assert(ppos != NULL);
    assert(plength != NULL);

    size_t pos = *ppos;
    size_t length = *plength;
    const uint8_t* next_start = (uint8_t*)((uintptr_t)key + pos + length);
    for (; *next_start == '/' && *next_start != '\0'; next_start++){}
    if (*next_start == '\0') {
        return NULL;
    }

    const uint8_t* end = next_start;
    for (; *end != '/' && *end != '\0'; end++){}
    end -= 1;
    *ppos = next_start - key;
    *plength = end - next_start + 1;
    return next_start;
}

static bool is_last_segment(const uint8_t* key, size_t pos, size_t length) {
    assert(key != NULL);

    const uint8_t* ptr = (uint8_t*)( (uintptr_t)key + pos + length );
    for (; *ptr == '/' && *ptr != '\0'; ptr++) {}
    return *ptr == '\0';
}

static int segment_cmp(const uint8_t* a, size_t alen, const uint8_t* b, size_t blen) {
    size_t min = alen < blen ? alen : blen;
    int r = memcmp(a, b, min);
    if (r != 0) {
        return r;
    }
    if (alen < blen) return -1;
    if (blen < alen) return  1;
    return 0;
}

static path_trie_node* node_get_child(const path_trie_node* node, const uint8_t* segment, size_t segment_length) {
    assert(node != NULL);
    assert(segment != NULL);
    assert(segment_length > 0);

    if (!node_is_structural(node)) {
        return NULL;
    }

    path_trie_node** children = node->structural.children;
    size_t low = 0;
    size_t high = node->structural.children_length;

    while (low < high) {
        size_t middle = low + (high - low) / 2;
        path_trie_node* child = children[middle];
        int cmp = segment_cmp(child->segment, child->segment_length, segment, segment_length);
        if (cmp == 0) {
            return child;
        }
        if (cmp < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }

    return NULL;
}

static int node_add_child(path_trie_node* parent, path_trie_node* child) {
    assert(parent != NULL);
    assert(node_is_structural(parent));
    assert(child != NULL);
    assert(child->segment != NULL);
    assert(node_get_child(parent, child->segment, child->segment_length) == NULL);

    if (parent->structural.children_length == parent->structural.children_capacity) {
        size_t cap = parent->structural.children_capacity;
        size_t new_capacity = (parent->structural.children == NULL || cap == 0)
                              ? NODE_INITIAL_CAPACITY
                              : cap * NODE_RESIZE_FACTOR;

        // Realloc: the size goes in bytes
        path_trie_node** grown = realloc(parent->structural.children,
                                         new_capacity * sizeof(path_trie_node*));
        if (grown == NULL) {
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        parent->structural.children = grown;
        parent->structural.children_capacity = new_capacity;
    }

    // Re-read the pointer: realloc could have moved the block
    path_trie_node** children = parent->structural.children;
    size_t length = parent->structural.children_length;

    // lower_bound: first child >= child
    size_t low = 0;
    size_t high = length;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int cmp = segment_cmp(children[middle]->segment, children[middle]->segment_length,
                              child->segment, child->segment_length);
        if (cmp < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }

    // Make room and place the child keeping the order
    if (low < length) {
        memmove(&children[low + 1], &children[low],
                (length - low) * sizeof(path_trie_node*));
    }
    children[low] = child;
    parent->structural.children_length = length + 1;
    child->parent = parent;

    return BLOSC2_ERROR_SUCCESS;
}

static void node_remove_child(path_trie_node* parent, path_trie_node* child) {
    assert(parent != NULL);
    assert(node_is_structural(parent));
    assert(child != NULL);
    assert(child->segment != NULL);
    assert(child->parent == parent);
    assert(parent->structural.children_length > 0);

    path_trie_node** children = parent->structural.children;
    size_t length = parent->structural.children_length;

    // Locate the child's index (children is sorted): lower_bound of the segment
    size_t low = 0;
    size_t high = length;   /* exclusive */
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int cmp = segment_cmp(children[middle]->segment, children[middle]->segment_length,
                              child->segment, child->segment_length);
        if (cmp < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }

    // Precondition: the child is present and it is the one we think it is
    assert(low < length);
    assert(children[low] == child);

    // Close the gap preserving the order
    if (low + 1 < length) {
        memmove(&children[low], &children[low + 1],
                (length - low - 1) * sizeof(path_trie_node*));
    }
    parent->structural.children_length = length - 1;

    child->parent = NULL;   /* it is now detached */
}

/*
 * Detach and free `node` while it is an empty group without a value, then
 * climb to its parent and repeat. The root is never pruned, and a group holding
 * an opaque value survives even when it has no children.
 */
static void node_prune_empty_groups(path_trie* trie, path_trie_node* node) {
    assert(trie != NULL);
    assert(trie->root != NULL);

    while (node != NULL && node != trie->root &&
           node->type == NODE_STRUCTURAL &&
           node->structural.children_length == 0 &&
           node->structural.value == NULL) {
        path_trie_node* parent = node->parent;
        node_remove_child(parent, node);
        node_free(trie, node);
        node = parent;
    }
}

/* Count the value bearing nodes (LEAF/OBJECT) in a subtree */
static size_t node_count_values(const path_trie_node* node) {
    size_t count = (node->type == NODE_LEAF || node->type == NODE_OBJECT) ? 1 : 0;
    if (node_is_structural(node)) {
        for (size_t i = 0; i < node->structural.children_length; i++) {
            count += node_count_values(node->structural.children[i]);
        }
    }
    return count;
}

/*
 * Build the absolute key of `node` into a freshly allocated string.
 * The caller owns the result. Returns NULL on allocation failure.
 */
static uint8_t* node_build_key(const path_trie_node* node, size_t* out_length) {
    /* The root is the only node without a parent: its key is "/" */
    if (node->parent == NULL) {
        uint8_t* root_key = malloc(2);
        if (root_key == NULL) {
            return NULL;
        }
        root_key[0] = '/';
        root_key[1] = '\0';
        if (out_length != NULL) {
            *out_length = 1;
        }
        return root_key;
    }

    size_t length = 0;
    for (const path_trie_node* n = node; n != NULL && n->parent != NULL; n = n->parent) {
        length += n->segment_length + 1;  /* segment plus its '/' */
    }
    uint8_t* key = malloc(length + 1);
    if (key == NULL) {
        return NULL;
    }
    /* Write the key backwards, from the leaf up to the root. */
    key[length] = '\0';
    size_t pos = length;
    for (const path_trie_node* n = node; n != NULL && n->parent != NULL; n = n->parent) {
        pos -= n->segment_length;
        memcpy(key + pos, n->segment, n->segment_length);
        pos -= 1;
        key[pos] = '/';
    }
    if (out_length != NULL) {
        *out_length = length;
    }
    return key;
}

/* "Public" API */

int path_trie_init(path_trie* trie, size_t value_size, path_trie_free_value free_value) {
    assert(trie != NULL);
    assert(value_size > 0);
    memset(trie, 0, sizeof(path_trie));

    trie->leaf_count = 0;
    trie->value_size = value_size;
    trie->free_value = free_value;
    trie->root = node_new((const uint8_t*)"/", sizeof("/") - 1, NULL, NODE_ROOT);
    if (trie->root == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;

    return BLOSC2_ERROR_SUCCESS;
}

static int dig_nodes_from_node(path_trie_node* root, const uint8_t* key, path_trie_node_type last_node_type, path_trie_node** last_node) {
    assert(root != NULL); // Root must belong in the tree
    assert(key != NULL);
    assert(last_node != NULL);

    if (key[0] == '\0') {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    path_trie_node* node = root;
    const uint8_t* segment;
    size_t pos = 0;
    size_t length = 0;

    while ( ( segment = next_segment(key, &pos, &length) ) != NULL ) {
        bool is_last = is_last_segment(key, pos, length);
        path_trie_node* child = node_get_child(node, segment, length);

        if (child == NULL) {
            child = node_new(
                segment,
                length,
                node,
                is_last ? last_node_type : NODE_STRUCTURAL
            );
            if (child == NULL) {
                return BLOSC2_ERROR_MEMORY_ALLOC;
            }
            int rc = node_add_child(node, child);
            if (rc < 0) {
                /* The new node is not linked and only owns its segment. */
                free(child->segment);
                free(child);
                return rc;
            }
        } else if (!is_last && (child->type == NODE_LEAF || child->type == NODE_OBJECT)) {
            return BLOSC2_ERROR_INVALID_PARAM;
        } else if (is_last && last_node_type != child->type) {
            return BLOSC2_ERROR_INVALID_PARAM;
        }
        node = child;
    }
    if (node->type != last_node_type &&
        !(node->type == NODE_ROOT && last_node_type == NODE_STRUCTURAL)) {
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    *last_node = node;
    return BLOSC2_ERROR_SUCCESS;
}

static int dig_nodes_prefix(path_trie* trie, const uint8_t* prefix, const uint8_t* key, path_trie_node_type last_node_type, path_trie_node** last_node) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(prefix != NULL);
    assert(key != NULL);
    assert(last_node != NULL);

    if (prefix[0] == '\0' || key[0] == '\0') {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    path_trie_node* node = NULL;
    int rc = dig_nodes_from_node(trie->root, prefix, NODE_STRUCTURAL, &node);
    if (rc < 0) {
        return rc;
    }
    rc = dig_nodes_from_node(node, key, last_node_type, last_node);
    if (rc < 0) {
        return rc;
    }
    return BLOSC2_ERROR_SUCCESS;
}

int path_trie_set(path_trie* trie, const uint8_t* key, void* value) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(key != NULL);
    assert(value != NULL);

    void* value_copy = malloc(trie->value_size);
    if (value_copy == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    memcpy(value_copy, value, trie->value_size);

    path_trie_node* node = trie->root;
    size_t pos = 0;
    size_t length = 0;
    const uint8_t* segment = NULL;

    while ( ( segment = next_segment(key, &pos, &length) ) != NULL ) {
        bool is_last = is_last_segment(key, pos, length);
        path_trie_node* child = node_get_child(node, segment, length);

        if (child == NULL) {
            /* Create it: a leaf if it is the last segment, else a group */
            path_trie_node_type type = is_last ? NODE_LEAF : NODE_STRUCTURAL;
            child = node_new(segment, length, node, type);
            if (child == NULL) {
                node_prune_empty_groups(trie, node);
                free(value_copy);
                return BLOSC2_ERROR_MEMORY_ALLOC;
            }
            int rc = node_add_child(node, child);
            if (rc < 0) {
                node_free(trie, child);
                node_prune_empty_groups(trie, node);
                free(value_copy);
                return rc;
            }
            if (is_last) {
                child->leaf.value = value_copy;
                trie->leaf_count += 1;
                return BLOSC2_ERROR_SUCCESS;
            }
        } else if (is_last) {
            if (child->type == NODE_STRUCTURAL || child->type == NODE_OBJECT) {
                /* Refuse to store data on a path that is already a group/object */
                free(value_copy);
                return BLOSC2_ERROR_INVALID_PARAM;
            }
            /* Replace an existing leaf value */
            leaf_value_free(trie, child->leaf.value);
            child->leaf.value = value_copy;
            return BLOSC2_ERROR_SUCCESS;
        } else if (child->type == NODE_LEAF || child->type == NODE_OBJECT) {
            /* Cannot descend through a leaf or an opaque object */
            free(value_copy);
            return BLOSC2_ERROR_INVALID_PARAM;
        }

        node = child;
    }

    /* The root is always a group. */
    free(value_copy);
    BLOSC_TRACE_ERROR("Cannot store a leaf at the trie root");
    return BLOSC2_ERROR_INVALID_PARAM;
}

int path_trie_set_prefix(path_trie* trie, const uint8_t* prefix, const uint8_t* key, void* value) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(prefix != NULL);
    assert(key != NULL);
    assert(value != NULL);

    if (prefix[0] == '\0' || key[0] == '\0') {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    void* value_copy = malloc(trie->value_size);
    if (value_copy == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    memcpy(value_copy, value, trie->value_size);

    path_trie_node* node = NULL;
    int rc = dig_nodes_prefix(trie, prefix, key, NODE_LEAF, &node);
    if (rc < 0) {
        free(value_copy);
        return rc;
    }

    if (node->leaf.value == NULL) {
        trie->leaf_count += 1;
    } else {
        leaf_value_free(trie, node->leaf.value);
    }
    node->leaf.value = value_copy;
    return BLOSC2_ERROR_SUCCESS;
}

static int find_node(const path_trie* trie, const uint8_t* key, path_trie_node** result) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(key != NULL);

    assert(result != NULL);
    *result = NULL;
    path_trie_node* node = trie->root;
    size_t pos = 0;
    size_t length = 0;
    const uint8_t* segment = NULL;

    while ( ( segment = next_segment(key, &pos, &length) ) != NULL ) {
        if (!node_is_structural(node)) return BLOSC2_ERROR_INVALID_PARAM;
        node = node_get_child(node, segment, length);
        if (node == NULL) return 0;
    }
    *result = node;
    return 0;
}

path_trie_node* path_trie_find(const path_trie* trie, const uint8_t* key) {
    path_trie_node* node;
    (void)find_node(trie, key, &node);
    return node;
}

int path_trie_find_group(const path_trie* trie, const uint8_t* key, path_trie_node** group) {
    int rc = find_node(trie, key, group);
    if (rc < 0 || (*group != NULL && !node_is_structural(*group))) {
        *group = NULL;
        BLOSC_TRACE_ERROR("A leaf or object cannot be a group or have children");
        return BLOSC2_ERROR_INVALID_PARAM;
    }
    return 0;
}

int path_trie_get_from_node(const path_trie_node* node, void** value) {
    assert(value != NULL);
    *value = NULL;

    if (node == NULL) return BLOSC2_ERROR_NOT_FOUND;

    if (node->type == NODE_LEAF) {
        *value = node->leaf.value;
        return BLOSC2_ERROR_SUCCESS;
    }
    if (node->type == NODE_OBJECT) {
        *value = node->object.object;
        return BLOSC2_ERROR_SUCCESS;
    }
    /* A group (ROOT/STRUCTURAL) does not hold a value */
    return BLOSC2_ERROR_NOT_FOUND;
}

int path_trie_get_from_node_relative(const path_trie_node* node,
                                     const uint8_t* relative_path, void** value) {
    if (value == NULL) return BLOSC2_ERROR_NULL_POINTER;
    *value = NULL;
    if (relative_path == NULL) return BLOSC2_ERROR_NULL_POINTER;
    if (relative_path[0] == '\0') return BLOSC2_ERROR_INVALID_PARAM;

    size_t pos = 0, length = 0;
    const uint8_t* segment = NULL;
    /* Validate the entire path, even if an earlier segment does not exist. */
    while ((segment = next_segment(relative_path, &pos, &length)) != NULL) {
        if ((length == 1 && segment[0] == '.') ||
            (length == 2 && segment[0] == '.' && segment[1] == '.'))
            return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (node == NULL) return BLOSC2_ERROR_NOT_FOUND;
    pos = length = 0;
    while ((segment = next_segment(relative_path, &pos, &length)) != NULL) {
        node = node_get_child(node, segment, length);
        if (node == NULL) return BLOSC2_ERROR_NOT_FOUND;
    }
    return path_trie_get_from_node(node, value);
}

int path_trie_get(const path_trie* trie, const uint8_t* key, void** value) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(key != NULL);
    assert(value != NULL);
    *value = NULL;

    path_trie_node* node = path_trie_find(trie, key);
    return path_trie_get_from_node(node, value);
}

int path_trie_get_prefix(const path_trie* trie, const uint8_t* prefix, const uint8_t* key, void** value) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(prefix != NULL);
    assert(key != NULL);
    assert(value != NULL);
    *value = NULL;

    if (prefix[0] == '\0' || key[0] == '\0') {
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    path_trie_node* node = path_trie_find(trie, prefix);
    if (node == NULL) return BLOSC2_ERROR_NOT_FOUND;

    const uint8_t* segment = NULL;
    size_t pos = 0;
    size_t length = 0;
    while ( (segment = next_segment(key, &pos, &length)) != NULL) {
        path_trie_node* child = node_get_child(node, segment, length);

        if (child == NULL) {
            return BLOSC2_ERROR_NOT_FOUND;
        }

        node = child;
    }

    if (node->type == NODE_LEAF) {
        *value = node->leaf.value;
        return BLOSC2_ERROR_SUCCESS;
    }
    if (node->type == NODE_OBJECT) {
        *value = node->object.object;
        return BLOSC2_ERROR_SUCCESS;
    }
    return BLOSC2_ERROR_NOT_FOUND;
}

void path_trie_remove_child(path_trie* trie, path_trie_node* node) {
    assert(trie != NULL && node != NULL && node->parent != NULL);
    trie->leaf_count -= node_count_values(node);
    node_remove_child(node->parent, node);
    node_free(trie, node);
}

int path_trie_remove(path_trie* trie, const uint8_t* key) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(key != NULL);

    path_trie_node* node = path_trie_find(trie, key);
    if (node == NULL) {
        return BLOSC2_ERROR_NOT_FOUND;
    }

    if (node == trie->root) {
        trie->leaf_count = 0;
        node_clear_group(trie, node);
        return BLOSC2_ERROR_SUCCESS;
    }

    path_trie_node* parent = node->parent;
    path_trie_remove_child(trie, node);

    node_prune_empty_groups(trie, parent);
    return BLOSC2_ERROR_SUCCESS;
}

int path_trie_ensure_group(path_trie* trie, const uint8_t* key, path_trie_node** group) {
    if (group == NULL) {
        BLOSC_TRACE_ERROR("Group output must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *group = NULL;
    if (trie == NULL || trie->root == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("Trie and key must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }

    int rc = dig_nodes_from_node(trie->root, key, NODE_STRUCTURAL, group);
    if (rc == BLOSC2_ERROR_INVALID_PARAM) {
        BLOSC_TRACE_ERROR("Path does not address a group");
    }
    return rc;
}

int path_trie_set_group_value(path_trie* trie, const uint8_t* key, void* value) {
    if (trie == NULL || trie->root == NULL || key == NULL || value == NULL) {
        BLOSC_TRACE_ERROR("Trie, key and group value must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }

    path_trie_node* group = NULL;
    int rc = path_trie_ensure_group(trie, key, &group);
    if (rc < 0) {
        return rc;
    }

    /* Same value: the trie already owns it, replacing would free it. */
    if (group->structural.value == value) {
        return BLOSC2_ERROR_SUCCESS;
    }

    group_value_free(trie, group);
    group->structural.value = value;
    return BLOSC2_ERROR_SUCCESS;
}

void* path_trie_get_group_value(const path_trie* trie, const uint8_t* key) {
    if (trie == NULL || trie->root == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("Trie and key must not be NULL");
        return NULL;
    }

    path_trie_node* node = path_trie_find(trie, key);
    if (node == NULL || !node_is_structural(node)) {
        return NULL;
    }
    return node->structural.value;
}

int path_trie_delete_group_value(path_trie* trie, const uint8_t* key) {
    if (trie == NULL || trie->root == NULL || key == NULL) {
        BLOSC_TRACE_ERROR("Trie and key must not be NULL");
        return BLOSC2_ERROR_NULL_POINTER;
    }

    path_trie_node* node = path_trie_find(trie, key);
    if (node == NULL || !node_is_structural(node) || node->structural.value == NULL) {
        return BLOSC2_ERROR_NOT_FOUND;
    }

    group_value_free(trie, node);

    /* The root keeps existing; regular groups may disappear when empty. */
    if (node != trie->root) {
        node_prune_empty_groups(trie, node);
    }
    return BLOSC2_ERROR_SUCCESS;
}

void path_trie_destroy(path_trie* trie) {
    if (trie == NULL) return;
    node_free(trie, trie->root);
    trie->root = NULL;
    trie->leaf_count = 0;
}

/* Traversal helpers (visitor based) */

/* Visit the direct children of `node` (one level). */
static int visit_children_of(path_trie_node* node, path_trie_visit_fn visit, void* userdata) {
    if (!node_is_structural(node)) return BLOSC2_ERROR_SUCCESS;
    for (size_t i = 0; i < node->structural.children_length; i++) {
        uint8_t* key = node_build_key(node->structural.children[i], NULL);
        if (key == NULL) {
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        int stop = visit(key, userdata);
        free(key);
        if (stop) {
            break;
        }
    }
    return BLOSC2_ERROR_SUCCESS;
}

/* Depth-first visit of every descendant of `node` (pre-order). */
static int walk_subtree(path_trie_node* node, path_trie_visit_fn visit, void* userdata) {
    if (!node_is_structural(node)) return BLOSC2_ERROR_SUCCESS;
    for (size_t i = 0; i < node->structural.children_length; i++) {
        path_trie_node* child = node->structural.children[i];
        uint8_t* key = node_build_key(child, NULL);
        if (key == NULL) {
            return BLOSC2_ERROR_MEMORY_ALLOC;
        }
        int stop = visit(key, userdata);
        free(key);
        if (stop) {
            return BLOSC2_ERROR_SUCCESS;
        }
        int rc = walk_subtree(child, visit, userdata);
        if (rc < 0) {
            return rc;
        }
    }
    return BLOSC2_ERROR_SUCCESS;
}

int path_trie_visit_children(path_trie* trie, const uint8_t* path,
                             path_trie_visit_fn visit, void* userdata) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(path != NULL);
    assert(visit != NULL);
    path_trie_node* node = path_trie_find(trie, path);
    if (node == NULL) {
        return BLOSC2_ERROR_NOT_FOUND;
    }
    return visit_children_of(node, visit, userdata);
}

int path_trie_walk(path_trie* trie, const uint8_t* path,
                   path_trie_visit_fn visit, void* userdata) {
    assert(trie != NULL);
    assert(trie->root != NULL);
    assert(path != NULL);
    assert(visit != NULL);
    path_trie_node* node = path_trie_find(trie, path);
    if (node == NULL) {
        return BLOSC2_ERROR_NOT_FOUND;
    }
    return walk_subtree(node, visit, userdata);
}

/* Stateful walker
 *
 * It does NOT materialise the traversal: it advances a cursor through the live
 * tree using the parent links, so it needs O(1) extra memory even for a huge
 * tree. This is safe because the tree is not meant to be mutated while walked.
 */

/*
 * First structural child of `node`, or NULL. Children are kept sorted, so this
 * is the group with the smallest segment.
 */
static path_trie_node* node_first_structural_child(path_trie_node* node) {
    if (!node_is_structural(node)) return NULL;
    path_trie_node** children = node->structural.children;
    for (size_t i = 0; i < node->structural.children_length; i++) {
        if (children[i]->type == NODE_STRUCTURAL) {
            return children[i];
        }
    }
    return NULL;
}

/*
 * Structural sibling right after `node`, or NULL. Children are sorted, so we
 * locate `node` by binary search and scan forward for the next group (skipping
 * leaves and objects).
 */
static path_trie_node* node_next_structural_sibling(path_trie_node* node) {
    path_trie_node* parent = node->parent;
    if (!node_is_structural(parent)) return NULL;

    path_trie_node** children = parent->structural.children;
    size_t length = parent->structural.children_length;

    /* lower_bound of node's segment */
    size_t low = 0;
    size_t high = length;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int cmp = segment_cmp(children[middle]->segment, children[middle]->segment_length,
                              node->segment, node->segment_length);
        if (cmp < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    assert(low < length && children[low] == node);

    for (size_t i = low + 1; i < length; i++) {
        if (children[i]->type == NODE_STRUCTURAL) {
            return children[i];
        }
    }
    return NULL;
}

/*
 * First node of `node`'s subtree in post-order: keep descending through the
 * first structural child. If there is none, `node` itself is the first.
 */
static path_trie_node* node_postorder_first(path_trie_node* node) {
    path_trie_node* child;
    while ((child = node_first_structural_child(node)) != NULL) {
        node = child;
    }
    return node;
}

/*
 * Next node in the walk, or NULL when the subtree is exhausted.
 *   top-down : pre-order  (a group before its children)
 *   bottom-up: post-order (a group after its children)
 */
static path_trie_node* walker_successor(path_trie_walker* walker) {
    path_trie_node* node = walker->current;

    if (walker->topdown) {
        /* Descend into the first group... */
        path_trie_node* child = node_first_structural_child(node);
        if (child != NULL) {
            return child;
        }
        /* ...or climb until a group with a following group is found. */
        while (node != walker->root) {
            path_trie_node* sibling = node_next_structural_sibling(node);
            if (sibling != NULL) {
                return sibling;
            }
            node = node->parent;
        }
        return NULL;
    }

    /* Post-order: the subtree root is the very last node. */
    if (node == walker->root) {
        return NULL;
    }
    path_trie_node* sibling = node_next_structural_sibling(node);
    if (sibling != NULL) {
        return node_postorder_first(sibling);
    }
    return node->parent;
}

/* Rebuild the owned current path for `current`. */
static int walker_update(path_trie_walker* walker) {
    size_t length = 0;
    uint8_t* path = node_build_key(walker->current, &length);
    if (path == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    free(walker->path);
    walker->path = path;
    walker->path_length = length;
    return BLOSC2_ERROR_SUCCESS;
}

int path_trie_walker_init(path_trie_walker* walker, path_trie* trie,
                          const uint8_t* root, bool topdown) {
    assert(walker != NULL);
    assert(trie != NULL);
    assert(trie->root != NULL);
    memset(walker, 0, sizeof(path_trie_walker));
    walker->error = BLOSC2_ERROR_SUCCESS;
    walker->topdown = topdown;

    const uint8_t* start = root != NULL ? root : (const uint8_t*)"/";
    walker->root = path_trie_find(trie, start);
    if (walker->root == NULL) {
        return BLOSC2_ERROR_NOT_FOUND;
    }
    return BLOSC2_ERROR_SUCCESS;
}

void path_trie_walker_destroy(path_trie_walker* walker) {
    if (walker == NULL) return;
    free(walker->path);
    memset(walker, 0, sizeof(path_trie_walker));
}

path_trie_walker* path_trie_walker_new(path_trie* trie, const uint8_t* root, bool topdown) {
    path_trie_walker* walker = malloc(sizeof(path_trie_walker));
    if (walker == NULL) return NULL;
    int rc = path_trie_walker_init(walker, trie, root, topdown);
    if (rc < 0) {
        free(walker);
        return NULL;
    }
    return walker;
}

void path_trie_walker_free(path_trie_walker* walker) {
    if (walker == NULL) return;
    path_trie_walker_destroy(walker);
    free(walker);
}

bool path_trie_walker_next(path_trie_walker* walker) {
    assert(walker != NULL);

    if (!walker->started) {
        walker->started = true;
        walker->current = walker->topdown ? walker->root : node_postorder_first(walker->root);
    } else {
        walker->current = walker_successor(walker);
    }

    if (walker->current == NULL) {
        return false;
    }

    int rc = walker_update(walker);
    if (rc < 0) {
        walker->error = rc;
        walker->current = NULL;
        return false;
    }
    return true;
}

int path_trie_walker_get_error(const path_trie_walker* walker) {
    assert(walker != NULL);
    return walker->error;
}

path_trie_node* path_trie_walker_get_current_node(const path_trie_walker* walker) {
    assert(walker != NULL);
    return walker->current;
}

const uint8_t* path_trie_walker_get_current_path(const path_trie_walker* walker, size_t* length) {
    assert(walker != NULL);
    if (walker->current == NULL) {
        if (length != NULL) *length = 0;
        return NULL;
    }
    if (length != NULL) *length = walker->path_length;
    return walker->path;
}
