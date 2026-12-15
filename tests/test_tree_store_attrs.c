/*
 * Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
 * License: BSD 3-Clause (see LICENSE.txt)
 */
#include "test_common.h"
#include <blosc2.h>
#include <stores.h>
#include "utils/filesystem.h"
#include "utils/path_trie.h"
#include "utils/ziputils.h"
#include "utils/stores.h"
#include "utils/msgpack.h"
#include "tree-store/tree-store-private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define U(s) ((const uint8_t*)(s))

int tests_run = 0;
static char* directory;
static blosc2_tree_store *store, *view, *nested, *opened;
static blosc2_schunk* data;
static void* buffer;

/* MessagePack string "Alice" and integer 2: the API stores these bytes without
 * decoding them, just as Python's SChunk.vlmeta expects. */
static const uint8_t author[] = {0xa5, 'A', 'l', 'i', 'c', 'e'};
static const uint8_t version[] = {2};

static blosc2_schunk* new_schunk(void) {
    blosc2_storage storage = blosc2_get_blosc2_storage_defaults();
    storage.contiguous = true;
    return blosc2_schunk_new(&storage);
}

static void cleanup(void) {
    blosc2_tree_store_free(nested); nested = NULL;
    blosc2_tree_store_free(view); view = NULL;
    blosc2_tree_store_free(opened); opened = NULL;
    blosc2_tree_store_free(store); store = NULL;
    if (data != NULL) blosc2_schunk_free(data);
    data = NULL;
    free(buffer); buffer = NULL;
    if (directory != NULL) {
        (void)fs_remove_dir_recursive(directory);
        free(directory);
        directory = NULL;
    }
}

static bool matches(blosc2_tree_store* ts, const char* path, const char* name,
                     const uint8_t* expected, size_t size) {
    uint8_t* content = NULL;
    size_t length = 0;
    int rc = blosc2_tree_store_attr_get(ts, U(path), U(name), &content, &length);
    bool ok = rc == 0 && length == size && (size == 0 || memcmp(content, expected, size) == 0);
    free(content);
    return ok;
}

static void free_names(uint8_t** names, size_t count) {
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
}

static char* check_hidden(blosc2_tree_store* ts) {
    uint8_t** names = NULL;
    size_t count = 0;
    mu_assert("ERROR: Could not list descendants",
              blosc2_tree_store_get_descendants(ts, U("/"), &names, &count) == 0);
    bool hidden = true;
    for (size_t i = 0; i < count; i++)
        if (strstr((const char*)names[i], "__vlmeta__") != NULL) hidden = false;
    free_names(names, count);
    mu_assert("ERROR: Internal metadata leaked into descendants", hidden);
    blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(ts, U("/"), true);
    mu_assert("ERROR: Could not create metadata walker", walker != NULL);
    size_t groups = 0;
    while (blosc2_tree_store_walker_next(walker)) {
        groups++;
        const uint8_t* const* leaves = blosc2_tree_store_walker_get_leaf_nodes(walker, &count);
        for (size_t i = 0; i < count; i++)
            if (strcmp((const char*)leaves[i], "__vlmeta__") == 0) hidden = false;
        blosc2_store_value value = {0};
        if (blosc2_tree_store_walker_get_container(walker, U("__vlmeta__"), &value) !=
            BLOSC2_ERROR_INVALID_PARAM) hidden = false;
        blosc2_store_value_free(&value);
    }
    blosc2_tree_store_walker_free(walker);
    mu_assert("ERROR: Internal metadata leaked through the walker", hidden);
    mu_assert("ERROR: Metadata-only groups were not walked", groups >= 2);
    return NULL;
}

static char* test_path_trie_vlmeta(void) {
    path_trie trie = {0};
    path_trie_node* group = NULL;
    int number = 1;
    mu_assert("ERROR: Could not initialize trie", path_trie_init(&trie, sizeof(number), NULL) == 0);
    mu_assert("ERROR: Could not create empty group", path_trie_ensure_group(&trie, U("/group"), &group) == 0);
    blosc2_schunk* attrs = new_schunk();
    mu_assert("ERROR: Could not create attribute container", attrs != NULL);
    mu_assert("ERROR: NULL node accepted", path_trie_node_set_vlmeta(NULL, attrs) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL container accepted", path_trie_node_set_vlmeta(group, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Could not associate container", path_trie_node_set_vlmeta(group, attrs) == 0);
    mu_assert("ERROR: Same pointer assignment failed", path_trie_node_set_vlmeta(group, attrs) == 0);
    mu_assert("ERROR: Could not insert leaf", path_trie_set(&trie, U("/group/data"), &number) == 0);
    path_trie_node* leaf = path_trie_find(&trie, U("/group/data"));
    blosc2_schunk* replacement = new_schunk();
    mu_assert("ERROR: Could not create replacement", replacement != NULL);
    mu_assert("ERROR: Leaf accepted metadata",
              path_trie_node_set_vlmeta(leaf, replacement) == BLOSC2_ERROR_INVALID_PARAM);
    path_trie_node object = {.type = NODE_OBJECT};
    mu_assert("ERROR: Object accepted metadata",
              path_trie_node_set_vlmeta(&object, replacement) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not replace metadata", path_trie_node_set_vlmeta(group, replacement) == 0);
    mu_assert("ERROR: Could not remove last child", path_trie_remove(&trie, U("/group/data")) == 0);
    mu_assert("ERROR: Group with metadata was pruned", path_trie_find(&trie, U("/group")) == group);
    attrs = new_schunk();
    mu_assert("ERROR: Could not create root metadata", attrs != NULL);
    mu_assert("ERROR: Root rejected metadata", path_trie_node_set_vlmeta(trie.root, attrs) == 0);
    mu_assert("ERROR: Metadata counted as a leaf", trie.leaf_count == 0);
    path_trie_destroy(&trie);
    return NULL;
}

static char* test_attrs_memory(void) {
    mu_assert("ERROR: Could not create store", blosc2_tree_store_new(&store, NULL, NULL, 0) == 0);
    mu_assert("ERROR: Could not set root attribute",
              blosc2_tree_store_attr_set(store, U("/"), U("author"), author, sizeof(author)) == 0);
    mu_assert("ERROR: Could not set group attribute",
              blosc2_tree_store_attr_set(store, U("/group"), U("author"), author, sizeof(author)) == 0);
    mu_assert("ERROR: Could not set second field",
              blosc2_tree_store_attr_set(store, U("/group"), U("version"), version, sizeof(version)) == 0);
    mu_assert("ERROR: Could not get group", matches(store, "/group", "author", author, sizeof(author)));
    mu_assert("ERROR: Could not update field",
              blosc2_tree_store_attr_set(store, U("/group"), U("author"), version, sizeof(version)) == 0);
    mu_assert("ERROR: Update changed another field", matches(store, "/group", "version", version, sizeof(version)));
    mu_assert("ERROR: Group update changed root", matches(store, "/", "author", author, sizeof(author)));
    mu_assert("ERROR: Updated field missing", blosc2_tree_store_attr_exists(store, U("/group"), U("author")) == 0);
    mu_assert("ERROR: Missing attribute found",
              blosc2_tree_store_attr_exists(store, U("/group"), U("missing")) == BLOSC2_ERROR_NOT_FOUND);
    uint8_t** names = NULL;
    size_t count = 0;
    mu_assert("ERROR: Could not list fields", blosc2_tree_store_attr_get_names(store, U("/group"), &names, &count) == 0);
    bool fields = count == 2 &&
        ((strcmp((char*)names[0], "author") == 0 && strcmp((char*)names[1], "version") == 0) ||
         (strcmp((char*)names[1], "author") == 0 && strcmp((char*)names[0], "version") == 0));
    free_names(names, count);
    mu_assert("ERROR: Wrong attribute names", fields);
    mu_assert("ERROR: Could not remove field", blosc2_tree_store_attr_remove(store, U("/group"), U("author")) == 0);
    mu_assert("ERROR: Removal changed another field", matches(store, "/group", "version", version, sizeof(version)));
    mu_assert("ERROR: Missing remove did not fail",
              blosc2_tree_store_attr_remove(store, U("/group"), U("author")) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Could not remove last field", blosc2_tree_store_attr_remove(store, U("/group"), U("version")) == 0);
    mu_assert("ERROR: Could not list empty group", blosc2_tree_store_attr_get_names(store, U("/group"), &names, &count) == 0);
    mu_assert("ERROR: Empty fields result not empty", count == 0 && names == NULL);
    mu_assert("ERROR: Attributes counted as data", blosc2_tree_store_get_length(store) == 0);
    mu_assert("ERROR: Group reported as a value", !blosc2_tree_store_contains_key(store, U("/group")));

    data = new_schunk();
    mu_assert("ERROR: Could not create data", data != NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = data};
    mu_assert("ERROR: Could not insert leaf", blosc2_tree_store_set(store, U("/group/data"), &value) == 0);
    mu_assert("ERROR: Leaf accepted attributes",
              blosc2_tree_store_attr_set(store, U("/group/data"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Leaf descendant accepted attributes",
              blosc2_tree_store_attr_set(store, U("/group/data/sub"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Group was overwritten by a value",
              blosc2_tree_store_set(store, U("/group"), &value) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not remove leaf", blosc2_tree_store_remove(store, U("/group/data")) == 0);
    uint8_t** children = NULL;
    mu_assert("ERROR: Metadata-only group was pruned", blosc2_tree_store_get_children(store, U("/"), &children, &count) == 0);
    bool retained = count == 1 && strcmp((char*)children[0], "/group") == 0;
    free_names(children, count);
    mu_assert("ERROR: Empty group missing", retained);

    mu_assert("ERROR: Could not create view", blosc2_tree_store_get_subtree(store, U("/group"), &view) == 0);
    mu_assert("ERROR: Could not write view root", blosc2_tree_store_attr_set(view, U("/"), U("view"), version, 1) == 0);
    mu_assert("ERROR: View write invisible to owner", matches(store, "/group", "view", version, 1));
    mu_assert("ERROR: Could not create nested view", blosc2_tree_store_get_subtree(view, U("/nested"), &nested) == 0);
    blosc2_tree_store_free(view); view = NULL;
    mu_assert("ERROR: Nested view depended on parent", blosc2_tree_store_attr_set(nested, U("/"), U("note"), author, sizeof(author)) == 0);
    mu_assert("ERROR: Nested view resolved incorrectly", matches(store, "/group/nested", "note", author, sizeof(author)));
    mu_assert("ERROR: Could not set zero-byte field", blosc2_tree_store_attr_set(store, U("/group"), U("empty"), NULL, 0) == 0);
    mu_assert("ERROR: Zero-byte field mismatch", matches(store, "/group", "empty", NULL, 0));
    return check_hidden(store);
}

static char* test_attrs_validation(void) {
    mu_assert("ERROR: Could not create store", blosc2_tree_store_new(&store, NULL, NULL, 0) == 0);
    data = new_schunk();
    mu_assert("ERROR: Could not create data", data != NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = data};
    const char* reserved[] = {"/__vlmeta__", "/group/__vlmeta__", "group//__vlmeta__/",
                              "/group/__vlmeta__/child", "/group/__VLMETA__",
                              "/group\\__vlmeta__"};
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); i++) {
        const uint8_t* path = U(reserved[i]);
        mu_assert("ERROR: Reserved set accepted", blosc2_tree_store_set(store, path, &value) == BLOSC2_ERROR_INVALID_PARAM);
        blosc2_store_value got = {0};
        mu_assert("ERROR: Reserved get accepted", blosc2_tree_store_get(store, path, &got) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Reserved remove accepted", blosc2_tree_store_remove(store, path) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Reserved contains accepted", !blosc2_tree_store_contains_key(store, path));
        mu_assert("ERROR: Reserved subtree accepted", blosc2_tree_store_get_subtree(store, path, &view) == BLOSC2_ERROR_INVALID_PARAM && view == NULL);
        mu_assert("ERROR: Reserved walker accepted", blosc2_tree_store_walker_new(store, path, true) == NULL);
        uint8_t** names = NULL;
        size_t count = 0;
        mu_assert("ERROR: Reserved children accepted", blosc2_tree_store_get_children(store, path, &names, &count) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Reserved descendants accepted", blosc2_tree_store_get_descendants(store, path, &names, &count) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Reserved attribute path accepted", blosc2_tree_store_attr_set(store, path, U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
        int64_t offset = -1;
        size_t length = 1;
        mu_assert("ERROR: Reserved member window accepted", blosc2_tree_store_member_window(store, path, &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    }
    mu_assert("ERROR: NULL store accepted", blosc2_tree_store_attr_set(NULL, U("/"), U("x"), version, 1) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL path accepted", blosc2_tree_store_attr_set(store, NULL, U("x"), version, 1) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted", blosc2_tree_store_attr_set(store, U("/"), NULL, version, 1) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Empty name accepted", blosc2_tree_store_attr_set(store, U("/"), U(""), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: NULL content accepted", blosc2_tree_store_attr_set(store, U("/"), U("x"), NULL, 1) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Oversized content accepted", blosc2_tree_store_attr_set(store, U("/"), U("x"), version, (size_t)INT32_MAX + 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Parent path accepted", blosc2_tree_store_attr_set(store, U("/a/../b"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Empty path accepted", blosc2_tree_store_attr_set(store, U(""), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    uint8_t* content = (uint8_t*)store;
    size_t size = 1;
    mu_assert("ERROR: Missing field unexpectedly read", blosc2_tree_store_attr_get(store, U("/"), U("missing"), &content, &size) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Failed get did not clear outputs", content == NULL && size == 0);
    mu_assert("ERROR: NULL get output accepted", blosc2_tree_store_attr_get(store, U("/"), U("x"), NULL, &size) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Could not close memory store", blosc2_tree_store_close(store) == 0);
    mu_assert("ERROR: Closed set accepted", blosc2_tree_store_attr_set(store, U("/"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Closed remove accepted", blosc2_tree_store_attr_remove(store, U("/"), U("x")) == BLOSC2_ERROR_INVALID_PARAM);
    return NULL;
}

static char* seed(blosc2_tree_store* ts) {
    mu_assert("ERROR: Could not seed root", blosc2_tree_store_attr_set(ts, U("/"), U("author"), author, sizeof(author)) == 0);
    mu_assert("ERROR: Could not seed group", blosc2_tree_store_attr_set(ts, U("/group"), U("author"), author, sizeof(author)) == 0);
    mu_assert("ERROR: Could not seed second field", blosc2_tree_store_attr_set(ts, U("/group"), U("version"), version, 1) == 0);
    mu_assert("ERROR: Could not seed nested group", blosc2_tree_store_attr_set(ts, U("/group/nested"), U("version"), version, 1) == 0);
    mu_assert("ERROR: Could not seed empty group", blosc2_tree_store_attr_set(ts, U("/group/empty"), U("temporary"), version, 1) == 0);
    mu_assert("ERROR: Could not empty group", blosc2_tree_store_attr_remove(ts, U("/group/empty"), U("temporary")) == 0);
    return NULL;
}

static char* verify(blosc2_tree_store* ts) {
    mu_assert("ERROR: Root attributes not persisted", matches(ts, "/", "author", author, sizeof(author)));
    mu_assert("ERROR: Group attributes not persisted", matches(ts, "/group", "author", author, sizeof(author)));
    mu_assert("ERROR: Second field not persisted", matches(ts, "/group", "version", version, 1));
    mu_assert("ERROR: Nested attributes not persisted", matches(ts, "/group/nested", "version", version, 1));
    uint8_t** names = NULL;
    size_t count = 0;
    mu_assert("ERROR: Empty group not persisted", blosc2_tree_store_get_children(ts, U("/group/empty"), &names, &count) == 0);
    mu_assert("ERROR: Empty group has children", count == 0 && names == NULL);
    mu_assert("ERROR: Attributes counted as values", blosc2_tree_store_get_length(ts) == 0);
    return check_hidden(ts);
}

static char* test_attrs_buffer_and_export(void) {
    mu_assert("ERROR: Could not create directory", fs_create_tmp_dir(&directory) == 0);
    mu_assert("ERROR: Could not create memory store", blosc2_tree_store_new(&store, NULL, NULL, 0) == 0);
    char* error = seed(store);
    if (error != NULL) return error;
    size_t size = 0;
    mu_assert("ERROR: Could not serialize attributes", blosc2_tree_store_to_buffer(store, &buffer, &size) == 0);
    mu_assert("ERROR: Could not deserialize attributes", blosc2_tree_store_from_buffer(&opened, buffer, size) == 0);
    mu_assert("ERROR: Export lost container version", blosc2_tree_store_get_version(opened) == 2);
    error = verify(opened);
    if (error != NULL) return error;
    mu_assert("ERROR: Buffer allowed attribute writes", blosc2_tree_store_attr_set(opened, U("/"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    blosc2_tree_store_free(opened); opened = NULL;
    free(buffer); buffer = NULL;
    mu_assert("ERROR: Could not create view", blosc2_tree_store_get_subtree(store, U("/group"), &view) == 0);
    for (int d = 0; d < 2; d++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/view.%s", directory, d ? "b2d" : "b2z");
        mu_assert("ERROR: Could not export group attributes",
                  (d ? blosc2_tree_store_to_b2d(view, U(path)) : blosc2_tree_store_to_b2z(view, U(path))) == 0);
        mu_assert("ERROR: Could not open exported group", blosc2_tree_store_open(&opened, U(path), BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: View root attributes not rebased", matches(opened, "/", "author", author, sizeof(author)));
        mu_assert("ERROR: View nested attributes not rebased", matches(opened, "/nested", "version", version, 1));
        uint8_t** names = NULL;
        size_t count = 0;
        mu_assert("ERROR: View export lost empty group", blosc2_tree_store_get_children(opened, U("/empty"), &names, &count) == 0 && count == 0);
        free_names(names, count);
        mu_assert("ERROR: View export retained owner prefix",
                  blosc2_tree_store_attr_exists(opened, U("/group"), U("author")) == BLOSC2_ERROR_NOT_FOUND);
        blosc2_tree_store_free(opened); opened = NULL;
    }
    return NULL;
}

static char* test_attrs_disk(void) {
    mu_assert("ERROR: Could not create directory", fs_create_tmp_dir(&directory) == 0);
    for (int backend = 0; backend < 2; backend++) {
        for (int embed = 0; embed < 2; embed++) {
            char path[512], converted[512], view_path[512];
            snprintf(path, sizeof(path), "%s/store_%d.%s", directory, embed, backend ? "b2z" : "b2d");
            snprintf(converted, sizeof(converted), "%s/converted_%d.%s", directory, embed, backend ? "b2d" : "b2z");
            snprintf(view_path, sizeof(view_path), "%s/view_%d_%d.b2z", directory, backend, embed);
            mu_assert("ERROR: Could not create disk store", blosc2_tree_store_new(&store, U(path), NULL, embed ? INT64_MAX : 0) == 0);
            char* error = seed(store);
            if (error != NULL) return error;
            mu_assert("ERROR: Could not convert live attributes",
                      (backend ? blosc2_tree_store_to_b2d(store, U(converted)) : blosc2_tree_store_to_b2z(store, U(converted))) == 0);
            mu_assert("ERROR: Could not open converted store", blosc2_tree_store_open(&opened, U(converted), BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            error = verify(opened);
            if (error != NULL) return error;
            blosc2_tree_store_free(opened); opened = NULL;
            mu_assert("ERROR: Could not close disk store", blosc2_tree_store_close(store) == 0);
            blosc2_tree_store_free(store); store = NULL;
            mu_assert("ERROR: Could not reopen disk store", blosc2_tree_store_open(&store, U(path), BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
            error = verify(store);
            if (error != NULL) return error;
            mu_assert("ERROR: Could not export disk view", blosc2_tree_store_get_subtree(store, U("/group"), &view) == 0);
            mu_assert("ERROR: Could not persist disk view", blosc2_tree_store_to_b2z(view, U(view_path)) == 0);
            blosc2_tree_store_free(view); view = NULL;
            mu_assert("ERROR: Could not open disk view export", blosc2_tree_store_open(&opened, U(view_path), BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            mu_assert("ERROR: Disk view root attributes missing", matches(opened, "/", "author", author, sizeof(author)));
            blosc2_tree_store_free(opened); opened = NULL;

            /* Exercise both storage migrations, including replacement of an
             * already embedded snapshot without deleting it first. */
            for (int pass = 0; pass < 3; pass++) {
                mu_assert("ERROR: Could not change embedding threshold", blosc2_tree_store_set_threshold(store, pass == 1 ? 0 : INT64_MAX) == 0);
                uint8_t updated = (uint8_t)(pass + 3);
                mu_assert("ERROR: Could not update disk attribute", blosc2_tree_store_attr_set(store, U("/group"), U("version"), &updated, 1) == 0);
                mu_assert("ERROR: Could not remove nested attribute", blosc2_tree_store_attr_remove(store, U("/group/nested"), U("version")) == 0);
                mu_assert("ERROR: Could not close updated store", blosc2_tree_store_close(store) == 0);
                blosc2_tree_store_free(store); store = NULL;
                mu_assert("ERROR: Could not reopen updated store", blosc2_tree_store_open(&store, U(path), BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
                mu_assert("ERROR: Updated field not persisted", matches(store, "/group", "version", &updated, 1));
                mu_assert("ERROR: Update lost sibling", matches(store, "/group", "author", author, sizeof(author)));
                mu_assert("ERROR: Removed field reappeared", blosc2_tree_store_attr_exists(store, U("/group/nested"), U("version")) == BLOSC2_ERROR_NOT_FOUND);
                if (pass != 2)
                    mu_assert("ERROR: Could not recreate nested attribute", blosc2_tree_store_attr_set(store, U("/group/nested"), U("version"), version, 1) == 0);
            }
            mu_assert("ERROR: Could not close migrated store", blosc2_tree_store_close(store) == 0);
            blosc2_tree_store_free(store); store = NULL;
            mu_assert("ERROR: Could not open read-only", blosc2_tree_store_open(&store, U(path), BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            mu_assert("ERROR: RDONLY set accepted", blosc2_tree_store_attr_set(store, U("/"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
            mu_assert("ERROR: RDONLY remove accepted", blosc2_tree_store_attr_remove(store, U("/"), U("author")) == BLOSC2_ERROR_INVALID_PARAM);
            mu_assert("ERROR: Read-only attributes missing", matches(store, "/", "author", author, sizeof(author)));
            error = check_hidden(store);
            if (error != NULL) return error;
            blosc2_tree_store_free(store); store = NULL;
        }
    }
    return NULL;
}

static char* test_attrs_modes_and_mmap(void) {
    mu_assert("ERROR: Could not create directory", fs_create_tmp_dir(&directory) == 0);
    for (int backend = 0; backend < 2; backend++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/writeonly.%s", directory, backend ? "b2z" : "b2d");
        mu_assert("ERROR: Could not open WRONLY", blosc2_tree_store_open(&store, U(path), BLOSC2_STORE_OPEN_MODE_WRONLY) == 0);
        mu_assert("ERROR: Could not enable embedding", blosc2_tree_store_set_threshold(store, INT64_MAX) == 0);
        mu_assert("ERROR: WRONLY first write failed", blosc2_tree_store_attr_set(store, U("/group"), U("author"), author, sizeof(author)) == 0);
        mu_assert("ERROR: WRONLY second write failed", blosc2_tree_store_attr_set(store, U("/group"), U("version"), version, 1) == 0);
        mu_assert("ERROR: WRONLY remove failed", blosc2_tree_store_attr_remove(store, U("/group"), U("version")) == 0);
        mu_assert("ERROR: WRONLY read accepted", blosc2_tree_store_attr_exists(store, U("/group"), U("author")) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Could not close WRONLY", blosc2_tree_store_close(store) == 0);
        blosc2_tree_store_free(store); store = NULL;
        blosc2_stdio_mmap mmap = BLOSC2_STDIO_MMAP_DEFAULTS;
        mmap.mode = "r+";
        mmap.initial_mapping_size = 64 * 1024;
        blosc2_io io = {.id = BLOSC2_IO_FILESYSTEM_MMAP, .params = &mmap};
        mu_assert("ERROR: Could not open writable mmap", blosc2_tree_store_open_udio(&store, U(path), BLOSC2_STORE_OPEN_MODE_RDWR, &io) == 0);
        mu_assert("ERROR: Writable mmap attributes missing", matches(store, "/group", "author", author, sizeof(author)));
        mu_assert("ERROR: Could not enable mmap embedding", blosc2_tree_store_set_threshold(store, INT64_MAX) == 0);
        mu_assert("ERROR: Writable mmap update failed", blosc2_tree_store_attr_set(store, U("/group"), U("version"), version, 1) == 0);
        char working[1024] = {0};
        if (backend) {
            int length = snprintf(working, sizeof(working), "%s", store->owner.store_storage.tmpdir);
            mu_assert("ERROR: Working directory path too long", length >= 0 && (size_t)length < sizeof(working));
        }
        mu_assert("ERROR: Writable mmap close failed", blosc2_tree_store_close(store) == 0);
        if (backend) {
            mu_assert("ERROR: Close removed a live mmap backing directory", fs_file_exists(working) == 0);
            mu_assert("ERROR: Published B2Z unavailable before free",
                      blosc2_tree_store_open(&opened, U(path), BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            mu_assert("ERROR: Published mmap update unavailable before free",
                      matches(opened, "/group", "version", version, 1));
            blosc2_tree_store_free(opened); opened = NULL;
        }
        blosc2_tree_store_free(store); store = NULL;
        if (backend)
            mu_assert("ERROR: Free left the mmap working directory behind",
                      fs_file_exists(working) == BLOSC2_ERROR_NOT_FOUND);
        mmap.mode = "r";
        mu_assert("ERROR: Could not open read-only mmap", blosc2_tree_store_open_udio(&store, U(path), BLOSC2_STORE_OPEN_MODE_RDONLY, &io) == 0);
        mu_assert("ERROR: Mmap update not persisted", matches(store, "/group", "version", version, 1));
        blosc2_tree_store_free(store); store = NULL;
    }
    return NULL;
}

/* Construct the Python layout directly through EmbedStore: the carriers are
 * ordinary stored SChunks whose vlmeta values contain MessagePack bytes. */
static char* test_attrs_import_layout(void) {
    blosc2_embed_store* embed = NULL;
    mu_assert("ERROR: Could not create import EmbedStore",
              blosc2_embed_store_new(&embed, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                     BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0);
    uint8_t* packed = NULL;
    size_t packed_size = 0;
    mu_assert("ERROR: Could not serialize imported version", msgpack_container_serialize_version(2, &packed, &packed_size) == 0);
    mu_assert("ERROR: Could not set imported version", blosc2_meta_add(embed->schunk, "b2tree", packed, (int32_t)packed_size) >= 0);
    free(packed);
    data = new_schunk();
    mu_assert("ERROR: Could not create imported SChunk", data != NULL);
    mu_assert("ERROR: Could not seed imported attributes",
              blosc2_vlmeta_add(data, "author", (uint8_t*)author, sizeof(author), NULL) >= 0);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = data};
    mu_assert("ERROR: Could not embed root metadata", blosc2_embed_store_set(embed, U("/__vlmeta__"), &value) == 0);
    mu_assert("ERROR: Could not embed group metadata", blosc2_embed_store_set(embed, U("/group/__vlmeta__"), &value) == 0);
    mu_assert("ERROR: Could not embed ordinary value", blosc2_embed_store_set(embed, U("/leaf"), &value) == 0);
    mu_assert("ERROR: Could not add container metadata",
              blosc2_vlmeta_add(embed->schunk, "_object_registry", (uint8_t*)version, 1, NULL) >= 0);
    mu_assert("ERROR: Could not import embedded layout", blosc2_tree_store_new(&store, NULL, embed, 0) == 0);
    mu_assert("ERROR: Imported root attributes missing", matches(store, "/", "author", author, sizeof(author)));
    mu_assert("ERROR: Imported group attributes missing", matches(store, "/group", "author", author, sizeof(author)));
    mu_assert("ERROR: Imported metadata counted as leaves", blosc2_tree_store_get_length(store) == 1);
    mu_assert("ERROR: Embedded leaf accepted attributes",
              blosc2_tree_store_attr_set(store, U("/leaf"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Embedded leaf ancestor accepted attributes",
              blosc2_tree_store_attr_set(store, U("/leaf/sub"), U("x"), version, 1) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not update imported attribute",
              blosc2_tree_store_attr_set(store, U("/group"), U("author"), version, 1) == 0);
    size_t size = 0;
    mu_assert("ERROR: Could not export imported layout", blosc2_tree_store_to_buffer(store, &buffer, &size) == 0);
    mu_assert("ERROR: Could not reopen imported layout", blosc2_tree_store_from_buffer(&opened, buffer, size) == 0);
    mu_assert("ERROR: Export retained stale embedded snapshot", matches(opened, "/group", "author", version, 1));
    mu_assert("ERROR: Export changed independent root", matches(opened, "/", "author", author, sizeof(author)));
    mu_assert("ERROR: Export lost embedded value", blosc2_tree_store_get_length(opened) == 1);
    char* error = check_hidden(opened);
    if (error != NULL) return error;

    /* Check custom container vlmeta survives the filtered export as well. */
    zip_archive archive = {0};
    mu_assert("ERROR: Could not read exported ZIP", ziputils_reader_init_heap(&archive, buffer, size));
    zip_archive_iter* iter = ziputils_reader_init_iter(&archive);
    mu_assert("ERROR: Could not enumerate exported ZIP", iter != NULL);
    bool registry = false;
    while (ziputils_reader_iter_next(iter)) {
        uint8_t* name = NULL;
        size_t length = 0;
        if (ziputils_reader_iter_get_filename(iter, &name, &length) < 0) break;
        if (strcmp((char*)name, "embed.b2e") == 0) {
            blosc2_schunk* sc = blosc2_schunk_from_buffer(
                (uint8_t*)buffer + ziputils_reader_iter_get_offset(iter),
                (int64_t)ziputils_reader_iter_get_length(iter), true);
            if (sc != NULL) {
                registry = blosc2_vlmeta_exists(sc, "_object_registry") >= 0;
                blosc2_schunk_free(sc);
            }
        }
        free(name);
    }
    ziputils_reader_iter_free(iter);
    ziputils_reader_end(&archive);
    mu_assert("ERROR: Export lost custom container vlmeta", registry);
    return NULL;
}

static char* test_attrs_reject_malformed(void) {
    for (int kind = 0; kind < 5; kind++) {
        blosc2_embed_store* embed = NULL;
        mu_assert("ERROR: Could not create malformed fixture index",
                  blosc2_embed_store_new(&embed, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                         BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0);
        data = new_schunk();
        mu_assert("ERROR: Could not create fixture SChunk", data != NULL);
        blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = data};
        if (kind == 1)
            mu_assert("ERROR: Could not seed duplicate metadata", blosc2_embed_store_set(embed, U("/group/__vlmeta__"), &value) == 0);
        if (kind == 2)
            mu_assert("ERROR: Could not seed conflicting leaf", blosc2_embed_store_set(embed, U("/group"), &value) == 0);
        mu_assert("ERROR: Could not flush fixture", blosc2_embed_store_flush(embed) == 0);
        uint8_t* index = NULL;
        size_t index_size = 0;
        mu_assert("ERROR: Could not serialize fixture index", blosc2_embed_store_to_buffer(embed, &index, &index_size) == 0);
        blosc2_embed_store_free(embed);
        uint8_t* frame = NULL;
        bool needs_free = false;
        int64_t frame_size = blosc2_schunk_to_buffer(data, &frame, &needs_free);
        mu_assert("ERROR: Could not serialize fixture carrier", frame_size > 0);
        zip_archive archive = {0};
        mu_assert("ERROR: Could not create malformed ZIP", ziputils_writer_init_heap(&archive));
        /* Put the metadata before embed.b2e to exercise order independence. */
        const char* member = kind == 3 ? "group/__vlmeta__/child.b2f" : "group/__vlmeta__.b2f";
        const uint8_t invalid[] = {0, 1, 2, 3};
        mu_assert("ERROR: Could not add fixture metadata",
                  ziputils_writer_add_entry(&archive, U(member),
                      kind == 0 ? (void*)invalid : frame, kind == 0 ? sizeof(invalid) : (size_t)frame_size));
        mu_assert("ERROR: Could not add fixture index", ziputils_writer_add_entry(&archive, U("embed.b2e"), index, index_size));
        if (kind == 4)
            mu_assert("ERROR: Could not add duplicate carrier",
                      ziputils_writer_add_entry(&archive, U("group/__vlmeta__.b2f"), frame, (size_t)frame_size));
        size_t size = 0;
        mu_assert("ERROR: Could not finish malformed fixture", ziputils_writer_finalize_heap(&archive, &buffer, &size));
        ziputils_writer_end(&archive);
        free(index);
        if (needs_free) free(frame);
        mu_assert("ERROR: Malformed metadata accepted", blosc2_tree_store_from_buffer(&opened, buffer, size) < 0 && opened == NULL);
        free(buffer); buffer = NULL;
        blosc2_schunk_free(data); data = NULL;
    }
    return NULL;
}

static char* run_tests(void) {
#define RUN(test) do { mu_run_test(test); cleanup(); } while (0)
    RUN(test_path_trie_vlmeta);
    RUN(test_attrs_memory);
    RUN(test_attrs_validation);
    RUN(test_attrs_buffer_and_export);
    RUN(test_attrs_disk);
    RUN(test_attrs_modes_and_mmap);
    RUN(test_attrs_import_layout);
    RUN(test_attrs_reject_malformed);
    return NULL;
}

int main(void) {
    blosc2_init();
    char* result = run_tests();
    cleanup();
    if (result != NULL) printf("%s\n", result);
    else printf("ALL ATTRIBUTE TESTS PASSED (%d tests)\n", tests_run);
    blosc2_destroy();
    return result != NULL;
}
