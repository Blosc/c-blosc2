/*
Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)
*/

#include "test_common.h"
#include <blosc2.h>
#include <stores.h>
#include "utils/filesystem.h"
#include "utils/stores.h"
#include "utils/path_trie.h"
#include "utils/msgpack.h"
#include "tree-store/tree-store-private.h"

#include <stdio.h>
#include <string.h>

int tests_run = 0;

#define RUN_TEST(func) \
    do { \
        mu_run_test(func); \
        s_tear_down(); \
        printf("FINISHED TEST: '" #func "'\n"); \
    } while (0)

static blosc2_tree_store* ts = NULL;
static char disk_store_path[128] = {0};
static bool disk_store_is_b2d = false;

#define KEYS_LENGTH 40
static const uint8_t* hierarchical_keys[] = {
    (const uint8_t*)"/key0/data0", (const uint8_t*)"/key0/data1",
    (const uint8_t*)"/key0/data2", (const uint8_t*)"/key0/data3",
    (const uint8_t*)"/key0/data4", (const uint8_t*)"/key0/data5",
    (const uint8_t*)"/key0/data6", (const uint8_t*)"/key0/data7",
    (const uint8_t*)"/key0/data8", (const uint8_t*)"/key0/data9",
    (const uint8_t*)"/key1/data0", (const uint8_t*)"/key1/data1",
    (const uint8_t*)"/key1/data2", (const uint8_t*)"/key1/data3",
    (const uint8_t*)"/key1/data4", (const uint8_t*)"/key1/data5",
    (const uint8_t*)"/key1/data6", (const uint8_t*)"/key1/data7",
    (const uint8_t*)"/key1/data8", (const uint8_t*)"/key1/data9",
    (const uint8_t*)"/key2/data0", (const uint8_t*)"/key2/data1",
    (const uint8_t*)"/key2/data2", (const uint8_t*)"/key2/data3",
    (const uint8_t*)"/key2/data4", (const uint8_t*)"/key2/data5",
    (const uint8_t*)"/key2/data6", (const uint8_t*)"/key2/data7",
    (const uint8_t*)"/key2/data8", (const uint8_t*)"/key2/data9",
    (const uint8_t*)"/key3/data0", (const uint8_t*)"/key3/data1",
    (const uint8_t*)"/key3/data2", (const uint8_t*)"/key3/data3",
    (const uint8_t*)"/key3/data4", (const uint8_t*)"/key3/data5",
    (const uint8_t*)"/key3/data6", (const uint8_t*)"/key3/data7",
    (const uint8_t*)"/key3/data8", (const uint8_t*)"/key3/data9",
};
static blosc2_schunk* schunks[KEYS_LENGTH] = {0};

static void s_tear_down(void) {
    if (ts != NULL) {
        blosc2_tree_store_free(ts);
        ts = NULL;
    }
    if (disk_store_path[0] != '\0') {
        if (disk_store_is_b2d) (void)fs_remove_dir_recursive(disk_store_path);
        else (void)remove(disk_store_path);
        disk_store_path[0] = '\0';
    }
}

static char* s_new_store(void) {
    return blosc2_tree_store_new(&ts, NULL, NULL, -1) == BLOSC2_ERROR_SUCCESS
               ? NULL
               : "Could not create an in-memory TreeStore";
}

static char* s_new_schunks(void) {
    blosc2_storage storage = {0};
    storage.contiguous = true;
    uint8_t bytes[4];
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        memset(bytes, (int)i, sizeof(bytes));
        schunks[i] = blosc2_schunk_new(&storage);
        if (schunks[i] == NULL) return "Could not create test SChunk";
        if (blosc2_schunk_append_buffer(schunks[i], bytes, sizeof(bytes)) < 0)
            return "Could not populate test SChunk";
    }
    return NULL;
}

static int s_set_keys(void) {
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        blosc2_store_value value = {
            .tag = BLOSC2_STORE_VALUE_SCHUNK,
            .schunk = schunks[i],
        };
        int rc = blosc2_tree_store_set(ts, hierarchical_keys[i], &value);
        if (rc < 0) return rc;
    }
    return BLOSC2_ERROR_SUCCESS;
}

static char* test_tree_store_new(void) {
    mu_assert("ERROR: NULL output pointer should be rejected",
              blosc2_tree_store_new(NULL, NULL, NULL, -1) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Could not create an in-memory TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: New TreeStore should be empty", blosc2_tree_store_get_length(ts) == 0);
    mu_assert("ERROR: New TreeStore should report the current container version",
              blosc2_tree_store_get_version(ts) == 2);
    blosc2_tree_store* view = NULL;
    mu_assert("ERROR: Could not create validation view",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/", &view) == 0);
    blosc2_tree_store* handles[] = {ts, view};
    for (size_t i = 0; i < 2; i++) {
        blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
        blosc2_store_value result = {0};
        mu_assert("ERROR: Empty get key was accepted",
                  blosc2_tree_store_get(handles[i], (const uint8_t*)"", &result) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Empty set key was accepted",
                  blosc2_tree_store_set(handles[i], (const uint8_t*)"", &value) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Empty remove key was accepted",
                  blosc2_tree_store_remove(handles[i], (const uint8_t*)"") == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Empty contains key was accepted",
                  !blosc2_tree_store_contains_key(handles[i], (const uint8_t*)""));
        value.schunk = NULL;
        mu_assert("ERROR: NULL SChunk was accepted",
                  blosc2_tree_store_set(handles[i], (const uint8_t*)"/data", &value) == BLOSC2_ERROR_INVALID_PARAM);
        value.tag = BLOSC2_STORE_VALUE_REMOTE;
        mu_assert("ERROR: Unsupported value type was accepted",
                  blosc2_tree_store_set(handles[i], (const uint8_t*)"/data", &value) == BLOSC2_ERROR_INVALID_PARAM);
        uint8_t** names = NULL;
        size_t count = 0;
        mu_assert("ERROR: Empty children prefix was accepted",
                  blosc2_tree_store_get_children(handles[i], (const uint8_t*)"", &names, &count) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Empty descendants prefix was accepted",
                  blosc2_tree_store_get_descendants(handles[i], (const uint8_t*)"", &names, &count) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: NULL list output was accepted",
                  blosc2_tree_store_get_children(handles[i], (const uint8_t*)"/", NULL, &count) == BLOSC2_ERROR_NULL_POINTER);
        mu_assert("ERROR: NULL descendants prefix was accepted",
                  blosc2_tree_store_get_descendants(handles[i], NULL, &names, &count) == BLOSC2_ERROR_NULL_POINTER);
        mu_assert("ERROR: Empty export path was accepted",
                  blosc2_tree_store_to_b2z(handles[i], (const uint8_t*)"") == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: NULL export path was accepted",
                  blosc2_tree_store_to_b2d(handles[i], NULL) == BLOSC2_ERROR_NULL_POINTER);
        mu_assert("ERROR: Empty walker root was accepted",
                  blosc2_tree_store_walker_new(handles[i], (const uint8_t*)"", true) == NULL);
        blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(handles[i], NULL, true);
        mu_assert("ERROR: NULL walker root did not default to root", walker != NULL);
        blosc2_tree_store_walker_free(walker);
    }
    blosc2_tree_store_free(view);
    return EXIT_SUCCESS;
}

static char* test_tree_store_set(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not set a nested key",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group/leaf", &value) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not set a second nested key",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group/other", &value) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: TreeStore length should count values, not structural groups",
              blosc2_tree_store_get_length(ts) == 2);
    mu_assert("ERROR: Setting a value on a structural group should fail",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group", &value) < 0);
    return EXIT_SUCCESS;
}

static char* test_tree_store_get(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not set test value",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group/leaf", &value) == BLOSC2_ERROR_SUCCESS);
    blosc2_store_value result = {0};
    mu_assert("ERROR: Could not get test value",
              blosc2_tree_store_get(ts, (const uint8_t*)"/group/leaf", &result) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Sparse get should return the original borrowed SChunk",
              result.tag == BLOSC2_STORE_VALUE_SCHUNK && result.schunk == schunks[0] && !result.needs_free);
    mu_assert("ERROR: Getting a structural group must report not found",
              blosc2_tree_store_get(ts, (const uint8_t*)"/group", &result) == BLOSC2_ERROR_NOT_FOUND);
    return EXIT_SUCCESS;
}

static char* test_tree_store_contains_key(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not set test value",
              blosc2_tree_store_set(ts, (const uint8_t*)"/a/b", &value) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: contains_key missed a stored key",
              blosc2_tree_store_contains_key(ts, (const uint8_t*)"/a/b"));
    mu_assert("ERROR: contains_key reported a structural group as a value",
              !blosc2_tree_store_contains_key(ts, (const uint8_t*)"/a"));
    mu_assert("ERROR: contains_key reported a missing key",
              !blosc2_tree_store_contains_key(ts, (const uint8_t*)"/missing"));
    return EXIT_SUCCESS;
}

static char* test_tree_store_remove(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not set test value",
              blosc2_tree_store_set(ts, (const uint8_t*)"/a/b", &value) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not remove test value",
              blosc2_tree_store_remove(ts, (const uint8_t*)"/a/b") == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Removed key is still present",
              !blosc2_tree_store_contains_key(ts, (const uint8_t*)"/a/b"));
    mu_assert("ERROR: Length did not decrease after removal", blosc2_tree_store_get_length(ts) == 0);
    mu_assert("ERROR: Removing a missing key should fail",
              blosc2_tree_store_remove(ts, (const uint8_t*)"/missing") == BLOSC2_ERROR_NOT_FOUND);
    return EXIT_SUCCESS;
}

static char* test_tree_store_length(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Could not insert 40 test keys", s_set_keys() == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Unexpected TreeStore length", blosc2_tree_store_get_length(ts) == KEYS_LENGTH);
    for (size_t i = 0; i < sizeof(hierarchical_keys) / sizeof(hierarchical_keys[0]); i++) {
        mu_assert("ERROR: Inserted hierarchical key is missing",
                  blosc2_tree_store_contains_key(ts, hierarchical_keys[i]));
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_threshold(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Unexpected initial threshold", blosc2_tree_store_get_threshold(ts) == -1);
    mu_assert("ERROR: Could not set threshold",
              blosc2_tree_store_set_threshold(ts, 4096) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Threshold getter returned the wrong value",
              blosc2_tree_store_get_threshold(ts) == 4096);
    return EXIT_SUCCESS;
}

static char* test_tree_store_version(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Unexpected TreeStore format version", blosc2_tree_store_get_version(ts) == 2);
    return EXIT_SUCCESS;
}

static char* test_tree_store_to_from_buffer(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not set test value",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group/leaf", &value) == BLOSC2_ERROR_SUCCESS);

    void* buffer = NULL;
    size_t buffer_size = 0;
    mu_assert("ERROR: Could not serialize TreeStore",
              blosc2_tree_store_to_buffer(ts, &buffer, &buffer_size) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Serialization returned an empty buffer", buffer != NULL && buffer_size > 0);

    blosc2_tree_store* restored = NULL;
    mu_assert("ERROR: Could not deserialize TreeStore",
              blosc2_tree_store_from_buffer(&restored, buffer, buffer_size) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Round-trip TreeStore has wrong length",
              blosc2_tree_store_get_length(restored) == 1);
    mu_assert("ERROR: Round-trip TreeStore lost its key",
              blosc2_tree_store_contains_key(restored, (const uint8_t*)"/group/leaf"));
    blosc2_store_value result = {0};
    mu_assert("ERROR: Could not read the round-trip value",
              blosc2_tree_store_get(restored, (const uint8_t*)"/group/leaf", &result) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Round-trip value has unexpected contents",
              result.schunk != NULL && result.schunk->nbytes == schunks[0]->nbytes);
    blosc2_store_value_free(&result);

    blosc2_tree_store_free(restored);
    free(buffer);
    return EXIT_SUCCESS;
}

static void s_free_node_names(uint8_t** names, size_t count) {
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
}

static char* test_tree_store_get_children(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Could not set keys", s_set_keys() == BLOSC2_ERROR_SUCCESS);
    uint8_t** names = NULL;
    size_t count = 0;
    mu_assert("ERROR: get_children failed",
              blosc2_tree_store_get_children(ts, (const uint8_t*)"/key0", &names, &count)
                  == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: get_children returned the wrong number of nodes", count == 10);
    for (size_t i = 0; i < count; i++) {
        char expected[32];
        snprintf(expected, sizeof(expected), "/key0/data%zu", i);
        //printf("Key: '%s'\n", expected);
        mu_assert("ERROR: get_children returned an unexpected key",
                  strcmp((const char*)names[i], expected) == 0);
    }
    s_free_node_names(names, count);

    names = NULL;
    count = 0;
    mu_assert("ERROR: get_children failed for the root",
              blosc2_tree_store_get_children(ts, (const uint8_t*)"/", &names, &count)
                  == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Root should have four structural children", count == 4);
    s_free_node_names(names, count);
    return EXIT_SUCCESS;
}

static char* test_tree_store_get_descendants(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Could not set keys", s_set_keys() == BLOSC2_ERROR_SUCCESS);
    uint8_t** names = NULL;
    size_t count = 0;
    mu_assert("ERROR: get_descendants failed",
              blosc2_tree_store_get_descendants(ts, (const uint8_t*)"/key0", &names, &count)
                  == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Subtree should contain its root and ten leaves", count == 11);
    mu_assert("ERROR: First descendant should be the subtree root",
              strcmp((const char*)names[0], "/key0") == 0);
    mu_assert("ERROR: Last descendant should be the final leaf",
              strcmp((const char*)names[10], "/key0/data9") == 0);
    s_free_node_names(names, count);

    names = NULL;
    count = 0;
    mu_assert("ERROR: get_descendants failed for the root",
              blosc2_tree_store_get_descendants(ts, (const uint8_t*)"/", &names, &count)
                  == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Whole tree should include root, four groups and 40 leaves", count == 45);
    mu_assert("ERROR: First result should be the root", strcmp((const char*)names[0], "/") == 0);
    s_free_node_names(names, count);
    return EXIT_SUCCESS;
}

static char* s_test_disk_store(bool b2d) {
    disk_store_is_b2d = b2d;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_store_%s_%ld.%s",
             b2d ? "b2d" : "b2z", (long)GETPID(), b2d ? "b2d" : "b2z");
    /* A PID-qualified path avoids interfering with other test runs. */
    if (b2d) (void)fs_remove_dir_recursive(disk_store_path);
    else (void)remove(disk_store_path);

    mu_assert("ERROR: Could not open a new disk-backed TreeStore",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path,
                                     BLOSC2_STORE_OPEN_MODE_WRONLY) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not set embedded-value threshold",
              blosc2_tree_store_set_threshold(ts, 5) == BLOSC2_ERROR_SUCCESS);

    blosc2_store_value value = {
        .tag = BLOSC2_STORE_VALUE_SCHUNK,
        .schunk = schunks[0],
    };
    mu_assert("ERROR: Could not write an embedded value",
              blosc2_tree_store_set(ts, hierarchical_keys[0], &value) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not disable embedding for subsequent values",
              blosc2_tree_store_set_threshold(ts, -1) == BLOSC2_ERROR_SUCCESS);
    for (size_t i = 1; i < KEYS_LENGTH; i++) {
        value.schunk = schunks[i];
        mu_assert("ERROR: Could not write an external value",
                  blosc2_tree_store_set(ts, hierarchical_keys[i], &value) == BLOSC2_ERROR_SUCCESS);
    }
    mu_assert("ERROR: Unexpected length before closing disk-backed TreeStore",
              blosc2_tree_store_get_length(ts) == KEYS_LENGTH);
    mu_assert("ERROR: Could not flush disk-backed TreeStore",
              blosc2_tree_store_close(ts) == BLOSC2_ERROR_SUCCESS);
    blosc2_tree_store_free(ts);
    ts = NULL;

    mu_assert("ERROR: Could not reopen disk-backed TreeStore read-only",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path,
                                     BLOSC2_STORE_OPEN_MODE_RDONLY) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Unexpected length after reopening disk-backed TreeStore",
              blosc2_tree_store_get_length(ts) == KEYS_LENGTH);
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        blosc2_store_value result = {0};
        mu_assert("ERROR: A key was lost after reopening disk-backed TreeStore",
                  blosc2_tree_store_contains_key(ts, hierarchical_keys[i]));
        mu_assert("ERROR: Could not read a key after reopening disk-backed TreeStore",
                  blosc2_tree_store_get(ts, hierarchical_keys[i], &result) == BLOSC2_ERROR_SUCCESS);
        mu_assert("ERROR: Reopened value has unexpected contents",
                  result.schunk != NULL && result.schunk->nbytes == schunks[i]->nbytes);
        blosc2_store_value_free(&result);
    }
    uint8_t** children = NULL;
    size_t child_count = 0;
    mu_assert("ERROR: Could not read structural children after reopening",
              blosc2_tree_store_get_children(ts, (const uint8_t*)"/key2",
                                             &children, &child_count) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Unexpected child count after reopening", child_count == 10);
    s_free_node_names(children, child_count);
    int64_t offset = -1;
    size_t length = 99;
    mu_assert("ERROR: NULL member key accepted",
              blosc2_tree_store_member_window(ts, NULL, &offset, &length) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Failed window did not clear outputs", offset == 0 && length == 0);
    mu_assert("ERROR: Empty member key accepted",
              blosc2_tree_store_member_window(ts, (const uint8_t*)"", &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    if (b2d) {
        mu_assert("ERROR: B2D member window accepted",
                  blosc2_tree_store_member_window(ts, hierarchical_keys[1], &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    } else {
        mu_assert("ERROR: Embedded member window accepted",
                  blosc2_tree_store_member_window(ts, hierarchical_keys[0], &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Missing member should return NOT_FOUND",
                  blosc2_tree_store_member_window(ts, (const uint8_t*)"/absent", &offset, &length) == BLOSC2_ERROR_NOT_FOUND);
        mu_assert("ERROR: Group member window accepted",
                  blosc2_tree_store_member_window(ts, (const uint8_t*)"/key0", &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
        mu_assert("ERROR: Could not obtain member window",
                  blosc2_tree_store_member_window(ts, hierarchical_keys[1], &offset, &length) == 0);
        mu_assert("ERROR: Invalid member window", offset > 0 && length > 0);
        blosc2_schunk* member = blosc2_schunk_open_offset(disk_store_path, offset);
        mu_assert("ERROR: Window offset does not point to container", member != NULL);
        uint8_t bytes[4];
        int rc = blosc2_schunk_decompress_chunk(member, 0, bytes, sizeof(bytes));
        blosc2_schunk_free(member);
        mu_assert("ERROR: Could not read member using offset", rc == 4 && bytes[0] == 1);
        blosc2_store_value result = {0};
        mu_assert("ERROR: Could not get window member",
                  blosc2_tree_store_get(ts, hierarchical_keys[1], &result) == 0);
        uint8_t* frame = NULL;
        bool needs_free = false;
        int64_t size = blosc2_schunk_to_buffer(result.schunk, &frame, &needs_free);
        if (needs_free) free(frame);
        blosc2_store_value_free(&result);
        mu_assert("ERROR: Member length differs from serialized container", size > 0 && (size_t)size == length);
        blosc2_tree_store* view = NULL;
        mu_assert("ERROR: Could not create window view",
                  blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/key0", &view) == 0);
        int64_t view_offset = 0;
        size_t view_length = 0;
        rc = blosc2_tree_store_member_window(view, (const uint8_t*)"/data1", &view_offset, &view_length);
        blosc2_tree_store_free(view);
        mu_assert("ERROR: View window differs from owner",
                  rc == 0 && view_offset == offset && view_length == length);
        blosc2_tree_store_free(ts);
        ts = NULL;
        mu_assert("ERROR: Could not reopen window source RDWR",
                  blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        mu_assert("ERROR: RDWR member window accepted",
                  blosc2_tree_store_member_window(ts, hierarchical_keys[1], &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_b2d(void) {
    return s_test_disk_store(true);
}

static char* test_tree_store_b2z(void) {
    return s_test_disk_store(false);
}

static char* test_store_storage_meta_abort(void) {
    char path[128];
    snprintf(path, sizeof(path), "tree_store_abort_%ld.b2d", (long)GETPID());
    (void)fs_remove_dir_recursive(path);

    b2_store_persistence storage = {0};
    mu_assert("ERROR: Could not initialize shared store storage",
              b2_store_persistence_init(&storage, BLOSC2_STORE_B2D,
                                    BLOSC2_STORE_OPEN_MODE_WRONLY,
                                    (const uint8_t*)path, NULL, -1) == BLOSC2_ERROR_SUCCESS);
    const uint8_t content[] = {7, 8, 9};
    mu_assert("ERROR: Could not add EmbedStore metalayer",
              b2_store_persistence_set_embed_meta(&storage, (const uint8_t*)"b2dict",
                                              content, sizeof(content)) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Reserved EmbedStore version metalayer should not be replaceable",
              b2_store_persistence_set_embed_meta(&storage, (const uint8_t*)"b2embed",
                                              content, sizeof(content)) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not create the B2D directory for abort test", fs_mkdir(path) == 0);

    blosc2_embed_store* recovered = NULL;
    mu_assert("ERROR: Could not abort shared store initialization",
              b2_store_persistence_abort(&storage, &recovered) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Abort should clear all owned storage fields",
              storage.urlpath == NULL && storage.tmpdir == NULL && storage.estore == NULL);
    mu_assert("ERROR: Abort did not remove the newly created B2D directory",
              fs_file_exists(path) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Abort did not return ownership of the EmbedStore", recovered != NULL);

    uint8_t* recovered_content = NULL;
    int32_t recovered_size = 0;
    mu_assert("ERROR: Recovered EmbedStore lost the added metalayer",
              blosc2_meta_get(recovered->schunk, "b2dict", &recovered_content,
                              &recovered_size) >= 0);
    mu_assert("ERROR: Recovered metalayer has incorrect contents",
              recovered_size == (int32_t)sizeof(content) &&
                  memcmp(recovered_content, content, sizeof(content)) == 0);
    free(recovered_content);
    blosc2_embed_store_free(recovered);
    return EXIT_SUCCESS;
}

static char* s_check_walker_container(blosc2_tree_store* store,
                                      blosc2_tree_store_walker* walker, const uint8_t* relative, bool owned,
                                      size_t* values) {
    blosc2_store_value actual = {0}, expected = {0};
    const uint8_t* key = blosc2_tree_store_walker_get_current_path(walker);
    char full[256];
    const uint8_t* suffix = relative;
    while (*suffix == '/') suffix++;
    snprintf(full, sizeof(full), "%s%s%s", (const char*)key,
             *suffix != '\0' && strcmp((const char*)key, "/") != 0 ? "/" : "",
             (const char*)suffix);
    int expected_rc = blosc2_tree_store_get(store, (const uint8_t*)full, &expected);
    int rc = blosc2_tree_store_walker_get_container(walker, relative, &actual);
    mu_assert("ERROR: Walker result differs from get()", rc == expected_rc);
    if (rc == BLOSC2_ERROR_NOT_FOUND) {
        mu_assert("ERROR: Group node returned a container",
                  actual.schunk == NULL && !actual.needs_free);
        size_t count = 0;
        const uint8_t* const* leaves = blosc2_tree_store_walker_get_leaf_nodes(walker, &count);
        for (size_t i = 0; i < count; i++) {
            char* error = s_check_walker_container(store, walker, leaves[i], owned, values);
            if (error != NULL) return error;
        }
        return EXIT_SUCCESS;
    }
    mu_assert("ERROR: Could not retrieve walker container", rc == 0);
    mu_assert("ERROR: Walker container has wrong type",
              actual.tag == BLOSC2_STORE_VALUE_SCHUNK && actual.schunk != NULL);
    mu_assert("ERROR: Walker container has wrong ownership", actual.needs_free == owned);
    if (!owned)
        mu_assert("ERROR: Sparse walker did not return borrowed SChunk",
                  actual.schunk == expected.schunk);
    uint8_t actual_bytes[4], expected_bytes[4];
    mu_assert("ERROR: Could not decompress walker container",
              blosc2_schunk_decompress_chunk(actual.schunk, 0, actual_bytes, sizeof(actual_bytes)) == 4);
    mu_assert("ERROR: Could not decompress expected container",
              blosc2_schunk_decompress_chunk(expected.schunk, 0, expected_bytes, sizeof(expected_bytes)) == 4);
    mu_assert("ERROR: Walker returned wrong contents",
              memcmp(actual_bytes, expected_bytes, sizeof(actual_bytes)) == 0);
    blosc2_store_value_free(&actual);
    blosc2_store_value_free(&expected);
    (*values)++;
    return EXIT_SUCCESS;
}

static char* s_check_walk(blosc2_tree_store* store, const uint8_t* root,
                          size_t expected_values, bool owned, bool topdown) {
    blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(store, root, topdown);
    mu_assert("ERROR: Could not create container walker", walker != NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Walker returned value before first next",
              blosc2_tree_store_walker_get_container(walker, (const uint8_t*)"/", &value) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Walker did not clear output", value.schunk == NULL);
    mu_assert("ERROR: Walker accepted NULL value",
              blosc2_tree_store_walker_get_container(walker, (const uint8_t*)"/", NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Walker accepted NULL relative path",
              blosc2_tree_store_walker_get_container(walker, NULL, &value) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Walker accepted empty relative path",
              blosc2_tree_store_walker_get_container(walker, (const uint8_t*)"", &value) == BLOSC2_ERROR_INVALID_PARAM);
    size_t values = 0;
    while (blosc2_tree_store_walker_next(walker)) {
        const uint8_t* current = blosc2_tree_store_walker_get_current_path(walker);
        if (topdown && strcmp((const char*)current, "/") == 0) {
            size_t extra = 0;
            const uint8_t* descendant = root == NULL
                                           ? (const uint8_t*)"key0/data1"
                                           : (const uint8_t*)"data1";
            mu_assert("ERROR: Relative descendant lookup failed",
                      s_check_walker_container(store, walker, descendant, owned, &extra) == NULL);
            const uint8_t* slashed = root == NULL
                                        ? (const uint8_t*)"/key0//data1/"
                                        : (const uint8_t*)"///data1/";
            mu_assert("ERROR: Slash-prefixed descendant lookup failed",
                      s_check_walker_container(store, walker, slashed, owned, &extra) == NULL);
            mu_assert("ERROR: Relative descendant lookups returned no values", extra == 2);
            if (root == NULL) {
                mu_assert("ERROR: Embedded or indexed descendant lookup failed",
                          s_check_walker_container(store, walker,
                              (const uint8_t*)"key0/data0", owned, &extra) == NULL);
            }
            mu_assert("ERROR: Missing descendant did not return NOT_FOUND",
                      blosc2_tree_store_walker_get_container(walker,
                          (const uint8_t*)"missing/data", &value) == BLOSC2_ERROR_NOT_FOUND);
            mu_assert("ERROR: Walker allowed parent navigation",
                      blosc2_tree_store_walker_get_container(walker,
                          (const uint8_t*)"../data1", &value) == BLOSC2_ERROR_INVALID_PARAM);
        }
        char* error = s_check_walker_container(store, walker, (const uint8_t*)"/", owned, &values);
        if (error != NULL) {
            blosc2_tree_store_walker_free(walker);
            return error;
        }
    }
    mu_assert("ERROR: Walker visited wrong number of values", values == expected_values);
    mu_assert("ERROR: Exhausted walker returned value",
              blosc2_tree_store_walker_get_container(walker, (const uint8_t*)"/", &value) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Exhausted walker did not clear output",
              value.schunk == NULL && !value.needs_free);
    blosc2_tree_store_walker_free(walker);
    return EXIT_SUCCESS;
}

static char* test_tree_store_walk(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Could not set keys", s_set_keys() == 0);

    blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(ts, NULL, true);
    mu_assert("ERROR: Could not create blosc2_tree_store_walker", walker != NULL);

    blosc2_store_value value = {0};
    mu_assert("ERROR: NULL walker accepted",
              blosc2_tree_store_walker_get_container(NULL, (const uint8_t*)"/", &value) == BLOSC2_ERROR_NULL_POINTER);
    size_t values = 0;
    while (blosc2_tree_store_walker_next(walker)) {

        const uint8_t* current_path = blosc2_tree_store_walker_get_current_path(walker);
        mu_assert("ERROR: Could not get current path", current_path != NULL);

        size_t leaf_size = 0;
        const uint8_t* const* leaf_nodes = blosc2_tree_store_walker_get_leaf_nodes(walker, &leaf_size);
        mu_assert("ERROR: Could not get leaf nodes", leaf_size == 0 || leaf_nodes != NULL);

        size_t struct_size = 0;
        const uint8_t* const* struct_nodes = blosc2_tree_store_walker_get_group_nodes(walker, &struct_size);
        mu_assert("ERROR: Could not get structural nodes", struct_size == 0 || struct_nodes != NULL);
        char* error = s_check_walker_container(ts, walker, (const uint8_t*)"/", false, &values);
        if (error != NULL) {
            blosc2_tree_store_walker_free(walker);
            return error;
        }

        //printf("[ '%s', [", (char*)current_path);
        //for (size_t i = 0; i < struct_size; i+=1) {
        //    printf("'%s' ", (char*)struct_nodes[i]);
        //}
        //printf("], [");
        //for (size_t i = 0; i < leaf_size; i+=1) {
        //    printf("'%s' ", (char*)leaf_nodes[i]);
        //}
        //printf("] ]\n");
    }
    blosc2_tree_store_walker_free(walker);
    mu_assert("ERROR: Memory walk missed values", values == KEYS_LENGTH);
    mu_assert("ERROR: Post-order memory walk failed",
              s_check_walk(ts, NULL, KEYS_LENGTH, false, false) == NULL);

    void* buffer = NULL;
    size_t size = 0;
    mu_assert("ERROR: Could not serialize walker source",
              blosc2_tree_store_to_buffer(ts, &buffer, &size) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not open walker buffer",
              blosc2_tree_store_from_buffer(&ts, buffer, size) == 0);
    char* error = s_check_walk(ts, NULL, KEYS_LENGTH, true, true);
    blosc2_tree_store_free(ts);
    ts = NULL;
    free(buffer);
    if (error != NULL) return error;

    return EXIT_SUCCESS;
}

static char* s_test_tree_store_walk_disk(bool b2d) {
    disk_store_is_b2d = b2d;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_walk_%ld.%s",
             (long)GETPID(), b2d ? "b2d" : "b2z");
    mu_assert("ERROR: Could not create disk walker source",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path,
                                     BLOSC2_STORE_OPEN_MODE_WRONLY) == 0);
    mu_assert("ERROR: Could not disable embedding", blosc2_tree_store_set_threshold(ts, -1) == 0);
    mu_assert("ERROR: Could not populate disk walker source", s_set_keys() == 0);
    blosc2_tree_store_walker* writer = blosc2_tree_store_walker_new(ts, hierarchical_keys[0], true);
    mu_assert("ERROR: Could not create WRONLY walker", writer != NULL);
    mu_assert("ERROR: Could not advance WRONLY walker", blosc2_tree_store_walker_next(writer));
    blosc2_store_value value = {0};
    mu_assert("ERROR: Walker bypassed WRONLY restriction",
              blosc2_tree_store_walker_get_container(writer, (const uint8_t*)"/", &value) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: WRONLY walker returned a container", value.schunk == NULL);
    blosc2_tree_store_walker_free(writer);
    mu_assert("ERROR: Could not enable embedding", blosc2_tree_store_set_threshold(ts, INT64_MAX) == 0);
    value = (blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not embed walker value",
              blosc2_tree_store_set(ts, hierarchical_keys[0], &value) == 0);
    mu_assert("ERROR: Could not close disk walker source", blosc2_tree_store_close(ts) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    const blosc2_store_open_mode modes[] = {BLOSC2_STORE_OPEN_MODE_RDONLY, BLOSC2_STORE_OPEN_MODE_RDWR};
    for (size_t m = 0; m < 2; m++) {
        mu_assert("ERROR: Could not reopen walker source",
                  blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, modes[m]) == 0);
        for (int topdown = 0; topdown < 2; topdown++) {
            mu_assert("ERROR: Disk walk failed",
                      s_check_walk(ts, NULL, KEYS_LENGTH, true, topdown != 0) == NULL);
            blosc2_tree_store* view = NULL;
            mu_assert("ERROR: Could not create disk walker view",
                      blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/key2", &view) == 0);
            char* error = s_check_walk(view, (const uint8_t*)"/", 10, true, topdown != 0);
            blosc2_tree_store_free(view);
            if (error != NULL) return error;
        }
        mu_assert("ERROR: Leaf-rooted disk walk failed",
                  s_check_walk(ts, hierarchical_keys[1], 1, true, true) == NULL);
        blosc2_tree_store_free(ts);
        ts = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_walk_b2d(void) { return s_test_tree_store_walk_disk(true); }
static char* test_tree_store_walk_b2z(void) { return s_test_tree_store_walk_disk(false); }

static char* s_test_tree_store_views(int backend) {
    if (backend == 0) {
        mu_assert("ERROR: Could not create owner", s_new_store() == NULL);
    } else {
        disk_store_is_b2d = backend == 1;
        snprintf(disk_store_path, sizeof(disk_store_path), "tree_view_%ld.%s",
                 (long)GETPID(), disk_store_is_b2d ? "b2d" : "b2z");
        mu_assert("ERROR: Could not create disk owner",
                  blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path,
                                         BLOSC2_STORE_OPEN_MODE_WRONLY) == 0);
    }

    blosc2_tree_store *view = NULL, *nested = NULL, *root = NULL, *leaf = NULL;
    mu_assert("ERROR: Could not create absent subtree view",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"//group//", &view) == 0);
    mu_assert("ERROR: An absent subtree should be empty", blosc2_tree_store_get_length(view) == 0);
    mu_assert("ERROR: Could not create nested view",
              blosc2_tree_store_get_subtree(view, (const uint8_t*)"/child", &nested) == 0);
    mu_assert("ERROR: Could not create root view",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/", &root) == 0);
    mu_assert("ERROR: View version differs",
              blosc2_tree_store_get_version(view) == blosc2_tree_store_get_version(ts));
    mu_assert("ERROR: Could not set shared threshold",
              blosc2_tree_store_set_threshold(view, INT64_MAX) == 0);
    mu_assert("ERROR: Owner did not see threshold",
              blosc2_tree_store_get_threshold(ts) == INT64_MAX);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not write through nested view",
              blosc2_tree_store_set(nested, (const uint8_t*)"data", &value) == 0);
    mu_assert("ERROR: Could not disable embedding", blosc2_tree_store_set_threshold(root, -1) == 0);
    mu_assert("ERROR: Could not write external value",
              blosc2_tree_store_set(view, (const uint8_t*)"/external", &value) == 0);
    mu_assert("ERROR: Owner did not see view writes",
              blosc2_tree_store_contains_key(ts, (const uint8_t*)"/group/child/data") &&
              blosc2_tree_store_contains_key(root, (const uint8_t*)"/group/external"));
    mu_assert("ERROR: View count includes wrong values", blosc2_tree_store_get_length(view) == 2);
    mu_assert("ERROR: Nested view count is wrong", blosc2_tree_store_get_length(nested) == 1);
    if (backend != 0) {
        blosc2_tree_store* embedded_leaf = NULL;
        mu_assert("ERROR: Could not create embedded leaf view",
                  blosc2_tree_store_get_subtree(nested, (const uint8_t*)"/data", &embedded_leaf) == 0);
        mu_assert("ERROR: Embedded leaf view count is wrong",
                  blosc2_tree_store_get_length(embedded_leaf) == 1);
        blosc2_tree_store_free(embedded_leaf);
    }
    uint8_t** names = NULL;
    size_t count = 0;
    mu_assert("ERROR: Could not list view",
              blosc2_tree_store_get_children(view, (const uint8_t*)"/", &names, &count) == 0);
    mu_assert("ERROR: Unexpected view children", count == 2);
    for (size_t i = 0; i < count; i++)
        mu_assert("ERROR: View child is not relative",
                  strcmp((const char*)names[i], "/child") == 0 ||
                  strcmp((const char*)names[i], "/external") == 0);
    s_free_node_names(names, count);
    blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(view, (const uint8_t*)"/", true);
    mu_assert("ERROR: Could not walk view", walker != NULL);
    mu_assert("ERROR: Could not advance view walker", blosc2_tree_store_walker_next(walker));
    mu_assert("ERROR: Walker path is not view-relative",
              strcmp((const char*)blosc2_tree_store_walker_get_current_path(walker), "/") == 0);
    blosc2_tree_store_walker_free(walker);
    void* buffer = NULL;
    size_t size = 0;
    mu_assert("ERROR: View should not export the whole owner",
              blosc2_tree_store_to_buffer(view, &buffer, &size) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not close view", blosc2_tree_store_close(view) == 0);
    blosc2_tree_store_free(view);
    view = NULL;
    mu_assert("ERROR: Nested view depended on intermediate view lifetime",
              blosc2_tree_store_contains_key(nested, (const uint8_t*)"/data"));
    mu_assert("ERROR: Could not remove through nested view",
              blosc2_tree_store_remove(nested, (const uint8_t*)"/data") == 0);
    mu_assert("ERROR: Deleted prefix still has values", blosc2_tree_store_get_length(nested) == 0);
    mu_assert("ERROR: Could not recreate deleted prefix",
              blosc2_tree_store_set(nested, (const uint8_t*)"/data", &value) == 0);
    mu_assert("ERROR: Could not create leaf-rooted view",
              blosc2_tree_store_get_subtree(nested, (const uint8_t*)"/data", &leaf) == 0);
    mu_assert("ERROR: Leaf view did not resolve its root",
              blosc2_tree_store_contains_key(leaf, (const uint8_t*)"/"));
    mu_assert("ERROR: Could not close owner", blosc2_tree_store_close(ts) == 0);
    if (backend != 0) {
        blosc2_tree_store_free(leaf);
        blosc2_tree_store_free(nested);
        blosc2_tree_store_free(root);
        blosc2_tree_store_free(ts);
        ts = NULL;
        mu_assert("ERROR: Could not reopen owner",
                  blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path,
                                         BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Could not create read-only view",
                  blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/group", &view) == 0);
        blosc2_store_value result = {0};
        mu_assert("ERROR: Could not read persisted view value",
                  blosc2_tree_store_get(view, (const uint8_t*)"/child/data", &result) == 0);
        blosc2_store_value_free(&result);
        mu_assert("ERROR: Read-only view allowed mutation",
                  blosc2_tree_store_set(view, (const uint8_t*)"/new", &value) < 0);
        blosc2_tree_store_free(view);
    } else {
        blosc2_store_value result = {0};
        mu_assert("ERROR: Leaf view could not read root",
                  blosc2_tree_store_get(leaf, (const uint8_t*)"/", &result) == 0);
        blosc2_store_value_free(&result);
        blosc2_tree_store_free(leaf);
        blosc2_tree_store_free(nested);
        blosc2_tree_store_free(root);
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_views_memory(void) { return s_test_tree_store_views(0); }
static char* test_tree_store_views_b2d(void) { return s_test_tree_store_views(1); }
static char* test_tree_store_views_b2z(void) { return s_test_tree_store_views(2); }

static char* test_tree_store_views_buffer(void) {
    mu_assert("ERROR: Could not create owner", s_new_store() == NULL);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not populate owner",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group/data", &value) == 0);
    void* buffer = NULL;
    size_t size = 0;
    mu_assert("ERROR: Could not serialize owner",
              blosc2_tree_store_to_buffer(ts, &buffer, &size) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not load buffer",
              blosc2_tree_store_from_buffer(&ts, buffer, size) == 0);
    blosc2_tree_store* view = NULL;
    mu_assert("ERROR: Empty prefix was accepted",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"", &view) ==
                  BLOSC2_ERROR_INVALID_PARAM && view == NULL);
    mu_assert("ERROR: Could not create buffer view",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/group", &view) == 0);
    blosc2_store_value result = {0};
    mu_assert("ERROR: Could not read buffer view",
              blosc2_tree_store_get(view, (const uint8_t*)"/data", &result) == 0);
    mu_assert("ERROR: Wrong value in buffer view",
              result.schunk->nbytes == schunks[0]->nbytes);
    blosc2_store_value_free(&result);
    mu_assert("ERROR: Empty key was accepted",
              blosc2_tree_store_get(view, (const uint8_t*)"", &result) ==
                  BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Buffer view allowed writing",
              blosc2_tree_store_set(view, (const uint8_t*)"/data", &value) < 0);
    blosc2_tree_store_free(view);
    blosc2_tree_store_free(ts);
    ts = NULL;
    free(buffer);
    return EXIT_SUCCESS;
}

static char* s_check_export(const uint8_t* path, size_t expected) {
    blosc2_tree_store* opened = NULL;
    mu_assert("ERROR: Could not reopen exported TreeStore",
              blosc2_tree_store_open(&opened, path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: Exported TreeStore has wrong length",
              blosc2_tree_store_get_length(opened) == expected);
    mu_assert("ERROR: Exported TreeStore lost its version",
              blosc2_tree_store_get_version(opened) == 2);
    for (size_t i = 0; i < expected; i++) {
        blosc2_store_value value = {0};
        mu_assert("ERROR: Exported key could not be read",
                  blosc2_tree_store_get(opened, hierarchical_keys[i], &value) == 0);
        uint8_t data[4] = {0};
        mu_assert("ERROR: Could not decompress exported value",
                  blosc2_schunk_decompress_chunk(value.schunk, 0, data, sizeof(data)) == 4);
        for (size_t j = 0; j < sizeof(data); j++)
            mu_assert("ERROR: Exported value changed", data[j] == (uint8_t)i);
        blosc2_store_value_free(&value);
    }
    blosc2_tree_store_free(opened);
    return EXIT_SUCCESS;
}

static char* test_tree_store_export(void) {
    char* directory = NULL;
    mu_assert("ERROR: Could not create export test directory", fs_create_tmp_dir(&directory) == 0);
    snprintf(disk_store_path, sizeof(disk_store_path), "%s", directory);
    disk_store_is_b2d = true;
    free(directory);
    char b2z[256], b2d[256], converted[256];
    snprintf(b2z, sizeof(b2z), "%s/source.b2z", disk_store_path);
    snprintf(b2d, sizeof(b2d), "%s/source.b2d", disk_store_path);
    mu_assert("ERROR: Could not create export source", s_new_store() == NULL);
    mu_assert("ERROR: NULL export source accepted",
              blosc2_tree_store_to_b2z(NULL, (const uint8_t*)b2z) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL export destination accepted",
              blosc2_tree_store_to_b2d(ts, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Wrong extension accepted",
              blosc2_tree_store_to_b2z(ts, (const uint8_t*)b2d) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not export empty source", blosc2_tree_store_to_b2z(ts, (const uint8_t*)b2z) == 0);
    mu_assert("ERROR: Empty export invalid", s_check_export((const uint8_t*)b2z, 0) == NULL);
    mu_assert("ERROR: Could not remove empty export", remove(b2z) == 0);
    mu_assert("ERROR: Could not populate export source", s_set_keys() == 0);
    mu_assert("ERROR: Could not export memory to B2Z", blosc2_tree_store_to_b2z(ts, (const uint8_t*)b2z) == 0);
    mu_assert("ERROR: Could not export memory to B2D", blosc2_tree_store_to_b2d(ts, (const uint8_t*)b2d) == 0);
    mu_assert("ERROR: Export overwrote existing destination",
              blosc2_tree_store_to_b2z(ts, (const uint8_t*)b2z) == BLOSC2_ERROR_FILE_WRITE);
    mu_assert("ERROR: Memory B2Z export invalid", s_check_export((const uint8_t*)b2z, KEYS_LENGTH) == NULL);
    mu_assert("ERROR: Memory B2D export invalid", s_check_export((const uint8_t*)b2d, KEYS_LENGTH) == NULL);
    blosc2_tree_store* view = NULL;
    mu_assert("ERROR: Could not create export view",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/key0", &view) == 0);
    mu_assert("ERROR: View export overwrote an existing destination",
              blosc2_tree_store_to_b2d(view, (const uint8_t*)b2d) == BLOSC2_ERROR_FILE_WRITE);
    blosc2_tree_store_free(view);
    void* buffer = NULL;
    size_t size = 0;
    mu_assert("ERROR: Could not serialize export source", blosc2_tree_store_to_buffer(ts, &buffer, &size) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not open contiguous source", blosc2_tree_store_from_buffer(&ts, buffer, size) == 0);
    for (int d = 0; d < 2; d++) {
        snprintf(converted, sizeof(converted), "%s/buffer.%s", disk_store_path, d ? "b2d" : "b2z");
        mu_assert("ERROR: Could not export contiguous source",
                  (d ? blosc2_tree_store_to_b2d(ts, (const uint8_t*)converted)
                     : blosc2_tree_store_to_b2z(ts, (const uint8_t*)converted)) == 0);
        mu_assert("ERROR: Contiguous export invalid", s_check_export((const uint8_t*)converted, KEYS_LENGTH) == NULL);
    }
    blosc2_tree_store_free(ts);
    ts = NULL;
    free(buffer);
    for (int d = 0; d < 2; d++) {
        for (int writable = 0; writable < 2; writable++) {
            const char* source = d ? b2z : b2d;
            mu_assert("ERROR: Could not open disk source",
                      blosc2_tree_store_open(&ts, (const uint8_t*)source,
                          writable ? BLOSC2_STORE_OPEN_MODE_RDWR : BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            if (writable) {
                mu_assert("ERROR: Could not enable embedding",
                          blosc2_tree_store_set_threshold(ts, INT64_MAX) == 0);
                blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
                mu_assert("ERROR: Could not embed value before conversion",
                          blosc2_tree_store_set(ts, hierarchical_keys[0], &value) == 0);
            }
            snprintf(converted, sizeof(converted), "%s/disk_%d.%s",
                     disk_store_path, writable, d ? "b2d" : "b2z");
            mu_assert("ERROR: Could not convert disk source",
                      (d ? blosc2_tree_store_to_b2d(ts, (const uint8_t*)converted)
                         : blosc2_tree_store_to_b2z(ts, (const uint8_t*)converted)) == 0);
            mu_assert("ERROR: Disk conversion invalid", s_check_export((const uint8_t*)converted, KEYS_LENGTH) == NULL);
            mu_assert("ERROR: Could not close disk source", blosc2_tree_store_close(ts) == 0);
            blosc2_tree_store_free(ts);
            ts = NULL;
        }
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_export_views(void) {
    char* directory = NULL;
    mu_assert("ERROR: Could not create export directory", fs_create_tmp_dir(&directory) == 0);
    snprintf(disk_store_path, sizeof(disk_store_path), "%s", directory);
    disk_store_is_b2d = true;
    free(directory);
    mu_assert("ERROR: Could not create owner", s_new_store() == NULL);
    mu_assert("ERROR: Could not populate owner", s_set_keys() == 0);

    for (int backend = 0; backend < 3; backend++) {
        blosc2_tree_store *source = ts, *parent = NULL, *view = NULL;
        char path[256];
        if (backend != 0) {
            snprintf(path, sizeof(path), "%s/owner.%s", disk_store_path, backend == 1 ? "b2d" : "b2z");
            mu_assert("ERROR: Could not export owner",
                      (backend == 1 ? blosc2_tree_store_to_b2d(ts, (const uint8_t*)path)
                                    : blosc2_tree_store_to_b2z(ts, (const uint8_t*)path)) == 0);
            mu_assert("ERROR: Could not reopen owner",
                      blosc2_tree_store_open(&source, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
            mu_assert("ERROR: Could not enable embedding",
                      blosc2_tree_store_set_threshold(source, INT64_MAX) == 0);
            blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
            mu_assert("ERROR: Could not embed test value",
                      blosc2_tree_store_set(source, hierarchical_keys[0], &value) == 0);
        }
        mu_assert("ERROR: Could not create parent view",
                  blosc2_tree_store_get_subtree(source, (const uint8_t*)"/", &parent) == 0);
        mu_assert("ERROR: Could not create nested export view",
                  blosc2_tree_store_get_subtree(parent, (const uint8_t*)"/key0", &view) == 0);
        blosc2_tree_store_free(parent);
        for (int d = 0; d < 2; d++) {
            snprintf(path, sizeof(path), "%s/view_%d.%s", disk_store_path, backend, d ? "b2d" : "b2z");
            mu_assert("ERROR: Could not export view",
                      (d ? blosc2_tree_store_to_b2d(view, (const uint8_t*)path)
                         : blosc2_tree_store_to_b2z(view, (const uint8_t*)path)) == 0);
            blosc2_tree_store* opened = NULL;
            mu_assert("ERROR: Could not reopen exported view",
                      blosc2_tree_store_open(&opened, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            mu_assert("ERROR: View export contains wrong number of values",
                      blosc2_tree_store_get_length(opened) == 10);
            mu_assert("ERROR: View export retained the owner prefix",
                      !blosc2_tree_store_contains_key(opened, hierarchical_keys[0]));
            for (int i = 0; i < 10; i++) {
                char key[32];
                snprintf(key, sizeof(key), "/data%d", i);
                blosc2_store_value value = {0};
                mu_assert("ERROR: Rebased key missing",
                          blosc2_tree_store_get(opened, (const uint8_t*)key, &value) == 0);
                uint8_t bytes[4];
                mu_assert("ERROR: Could not decompress exported view value",
                          blosc2_schunk_decompress_chunk(value.schunk, 0, bytes, sizeof(bytes)) == 4);
                mu_assert("ERROR: View value changed", bytes[0] == (uint8_t)i);
                blosc2_store_value_free(&value);
            }
            blosc2_tree_store_free(opened);
        }
        mu_assert("ERROR: Export modified source", blosc2_tree_store_get_length(source) == KEYS_LENGTH);
        blosc2_tree_store_free(view);
        if (source != ts) blosc2_tree_store_free(source);
    }
    return EXIT_SUCCESS;
}

static size_t freed_leaf_contents = 0;

static void s_free_leaf_contents(void* opaque) {
    int** contents = opaque;
    free(*contents);
    freed_leaf_contents++;
}

static char* test_path_trie_leaf_ownership(void) {
    path_trie trie = {0};
    freed_leaf_contents = 0;
    mu_assert("ERROR: Could not initialize ownership trie",
              path_trie_init(&trie, sizeof(int*), s_free_leaf_contents) == 0);
    int* contents = malloc(sizeof(*contents));
    mu_assert("ERROR: Could not allocate leaf contents", contents != NULL);
    *contents = 1;
    mu_assert("ERROR: Could not insert owned leaf",
              path_trie_set(&trie, (const uint8_t*)"/group/data", &contents) == 0);
    contents = malloc(sizeof(*contents));
    mu_assert("ERROR: Could not allocate replacement contents", contents != NULL);
    *contents = 2;
    mu_assert("ERROR: Could not overwrite owned leaf",
              path_trie_set(&trie, (const uint8_t*)"/group/data", &contents) == 0);
    mu_assert("ERROR: Overwrite did not destroy old contents", freed_leaf_contents == 1);
    contents = malloc(sizeof(*contents));
    mu_assert("ERROR: Could not allocate prefixed replacement", contents != NULL);
    *contents = 3;
    mu_assert("ERROR: Could not overwrite prefixed leaf",
              path_trie_set_prefix(&trie, (const uint8_t*)"/group",
                                    (const uint8_t*)"data", &contents) == 0);
    mu_assert("ERROR: Prefixed overwrite did not destroy old contents", freed_leaf_contents == 2);
    mu_assert("ERROR: Could not remove owned leaf",
              path_trie_remove(&trie, (const uint8_t*)"/group/data") == 0);
    mu_assert("ERROR: Removal did not destroy contents", freed_leaf_contents == 3);
    contents = malloc(sizeof(*contents));
    mu_assert("ERROR: Could not allocate destruction contents", contents != NULL);
    *contents = 4;
    mu_assert("ERROR: Could not insert leaf before destruction",
              path_trie_set_prefix(&trie, (const uint8_t*)"/group",
                                    (const uint8_t*)"data", &contents) == 0);
    path_trie_destroy(&trie);
    mu_assert("ERROR: Destruction did not destroy contents", freed_leaf_contents == 4);

    /* With no callback, PathTrie must still free every copied value. */
    mu_assert("ERROR: Could not initialize callback-free trie",
              path_trie_init(&trie, sizeof(int), NULL) == 0);
    int number = 1;
    mu_assert("ERROR: Could not insert callback-free leaf",
              path_trie_set(&trie, (const uint8_t*)"/group/data", &number) == 0);
    number = 2;
    mu_assert("ERROR: Could not replace callback-free leaf",
              path_trie_set(&trie, (const uint8_t*)"/group/data", &number) == 0);
    number = 3;
    mu_assert("ERROR: Could not replace callback-free prefixed leaf",
              path_trie_set_prefix(&trie, (const uint8_t*)"/group",
                                    (const uint8_t*)"data", &number) == 0);
    mu_assert("ERROR: Could not remove callback-free leaf",
              path_trie_remove(&trie, (const uint8_t*)"/group/data") == 0);
    mu_assert("ERROR: Could not insert callback-free leaf before destruction",
              path_trie_set(&trie, (const uint8_t*)"/data", &number) == 0);
    path_trie_destroy(&trie);
    return EXIT_SUCCESS;
}

static size_t freed_group_values = 0;

/* Group callbacks own the whole allocation, unlike leaf callbacks. */
static void s_free_group_value(void* value) {
    free(value);
    freed_group_values++;
}

static char* test_path_trie_group_values(void) {
    path_trie trie = {0};
    freed_group_values = 0;
    mu_assert("ERROR: Could not initialize group-value trie",
              path_trie_init(&trie, sizeof(int), NULL) == 0);
    trie.free_group_value = s_free_group_value;
    int number = 7;
    void* first = malloc(1);
    mu_assert("ERROR: Could not allocate group value", first != NULL);
    mu_assert("ERROR: Could not attach group value",
              path_trie_set_group_value(&trie, (const uint8_t*)"/a/b", first) == 0);
    mu_assert("ERROR: Group value was not borrowed correctly",
              path_trie_get_group_value(&trie, (const uint8_t*)"/a/b") == first);
    mu_assert("ERROR: Same-pointer set failed",
              path_trie_set_group_value(&trie, (const uint8_t*)"/a/b", first) == 0);
    mu_assert("ERROR: Same-pointer set released its value", freed_group_values == 0);

    void* replacement = malloc(1);
    mu_assert("ERROR: Could not allocate replacement", replacement != NULL);
    mu_assert("ERROR: Could not replace group value",
              path_trie_set_group_value(&trie, (const uint8_t*)"/a/b", replacement) == 0);
    mu_assert("ERROR: Replacement did not release old value", freed_group_values == 1);
    mu_assert("ERROR: Could not insert descendant",
              path_trie_set(&trie, (const uint8_t*)"/a/b/c/data", &number) == 0);
    mu_assert("ERROR: Could not remove descendant",
              path_trie_remove(&trie, (const uint8_t*)"/a/b/c/data") == 0);
    mu_assert("ERROR: Automatic pruning removed valued group",
              path_trie_find(&trie, (const uint8_t*)"/a/b") != NULL);
    mu_assert("ERROR: Automatic pruning retained empty child",
              path_trie_find(&trie, (const uint8_t*)"/a/b/c") == NULL);
    mu_assert("ERROR: Group values affected leaf count", trie.leaf_count == 0);
    mu_assert("ERROR: Could not delete group value",
              path_trie_delete_group_value(&trie, (const uint8_t*)"/a/b") == 0);
    mu_assert("ERROR: Deleting group value did not prune ancestors",
              path_trie_find(&trie, (const uint8_t*)"/a") == NULL);
    mu_assert("ERROR: Deleted value was not released", freed_group_values == 2);

    /* Explicit recursive removal includes both the top node and descendants. */
    const char* paths[] = {"/", "/a", "/a/b"};
    for (size_t i = 0; i < 3; i++) {
        void* value = malloc(1);
        mu_assert("ERROR: Could not allocate recursive group value", value != NULL);
        mu_assert("ERROR: Could not attach recursive group value",
                  path_trie_set_group_value(&trie, (const uint8_t*)paths[i], value) == 0);
    }
    mu_assert("ERROR: Could not insert recursive descendant",
              path_trie_set(&trie, (const uint8_t*)"/a/b/data", &number) == 0);
    mu_assert("ERROR: Could not recursively remove valued group",
              path_trie_remove(&trie, (const uint8_t*)"/a") == 0);
    mu_assert("ERROR: Recursive removal did not release both group values",
              freed_group_values == 4 && trie.leaf_count == 0);
    mu_assert("ERROR: Recursive removal retained its top node",
              path_trie_find(&trie, (const uint8_t*)"/a") == NULL);
    mu_assert("ERROR: Recursive removal affected root value",
              path_trie_get_group_value(&trie, (const uint8_t*)"/") != NULL);

    mu_assert("ERROR: Could not insert leaf before clearing root",
              path_trie_set(&trie, (const uint8_t*)"/new/data", &number) == 0);
    path_trie_node* root = trie.root;
    mu_assert("ERROR: Could not clear root", path_trie_remove(&trie, (const uint8_t*)"/") == 0);
    mu_assert("ERROR: Root clear did not preserve an empty root",
              trie.root == root && root->structural.children_length == 0 &&
              root->structural.children == NULL && root->structural.children_capacity == 0 &&
              root->structural.value == NULL && trie.leaf_count == 0);
    mu_assert("ERROR: Root clear did not release its own value", freed_group_values == 5);
    mu_assert("ERROR: Repeated root clear failed",
              path_trie_remove(&trie, (const uint8_t*)"/") == 0);
    mu_assert("ERROR: Trie cannot be reused after root clear",
              path_trie_set(&trie, (const uint8_t*)"/data", &number) == 0);

    void* rejected = malloc(1);
    mu_assert("ERROR: Could not allocate rejected value", rejected != NULL);
    mu_assert("ERROR: Group value accepted at leaf",
              path_trie_set_group_value(&trie, (const uint8_t*)"/data", rejected) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Failed set consumed its value", freed_group_values == 5);
    free(rejected);
    void* last = malloc(1);
    mu_assert("ERROR: Could not allocate destruction value", last != NULL);
    mu_assert("ERROR: Could not attach destruction value",
              path_trie_set_group_value(&trie, (const uint8_t*)"/", last) == 0);
    path_trie_destroy(&trie);
    mu_assert("ERROR: Destruction did not release root value", freed_group_values == 6);

    /* Without a callback, the trie still owns and frees the allocation. */
    mu_assert("ERROR: Could not initialize callback-free group trie",
              path_trie_init(&trie, sizeof(int), NULL) == 0);
    void* plain = malloc(1);
    mu_assert("ERROR: Could not allocate callback-free group value", plain != NULL);
    mu_assert("ERROR: Could not attach callback-free group value",
              path_trie_set_group_value(&trie, (const uint8_t*)"/group", plain) == 0);
    path_trie_destroy(&trie);
    return EXIT_SUCCESS;
}

static int s_attach_meta(blosc2_tree_store* store, const char* path, const char* text) {
    blosc2_store_vlmeta* meta = blosc2_store_vlmeta_new();
    if (meta == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
    int rc = text == NULL ? 0 :
        blosc2_store_vlmeta_add(meta, "note", (uint8_t*)text, (int32_t)strlen(text), NULL);
    if (rc == 0) rc = blosc2_tree_store_set_vlmeta(store, (const uint8_t*)path, meta);
    if (rc < 0) blosc2_store_vlmeta_free(meta);
    return rc;
}

static bool s_meta_equals(blosc2_tree_store* store, const char* path, const char* text) {
    blosc2_store_vlmeta* meta = NULL;
    if (blosc2_tree_store_get_vlmeta(store, (const uint8_t*)path, &meta) < 0 || meta == NULL) return false;
    if (text == NULL) return blosc2_store_vlmeta_get_length(meta) == 0;
    uint8_t* content = NULL;
    int32_t length = 0;
    int rc = blosc2_store_vlmeta_get(meta, "note", &content, &length);
    bool equal = rc == 0 && length == (int32_t)strlen(text) && memcmp(content, text, (size_t)length) == 0;
    free(content);
    return equal;
}

static char* test_tree_store_vlmeta_memory(void) {
    mu_assert("ERROR: Could not create metadata store", s_new_store() == NULL);
    blosc2_store_vlmeta* meta = (blosc2_store_vlmeta*)0x1;
    mu_assert("ERROR: Absent root metadata was materialized",
              blosc2_tree_store_get_vlmeta(ts, NULL, &meta) == 0 && meta == NULL);
    mu_assert("ERROR: Missing metadata group accepted",
              blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/missing", &meta) ==
                  BLOSC2_ERROR_NOT_FOUND && meta == NULL);
    mu_assert("ERROR: Missing metadata deletion is not idempotent",
              blosc2_tree_store_delete_vlmeta(ts, (const uint8_t*)"/missing") == 0);
    mu_assert("ERROR: Metadata NULL validation failed",
              blosc2_tree_store_get_vlmeta(NULL, NULL, &meta) == BLOSC2_ERROR_NULL_POINTER &&
              meta == NULL && blosc2_tree_store_get_vlmeta(ts, NULL, NULL) == BLOSC2_ERROR_NULL_POINTER &&
              blosc2_tree_store_set_vlmeta(ts, NULL, NULL) == BLOSC2_ERROR_NULL_POINTER &&
              blosc2_tree_store_delete_vlmeta(NULL, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Could not attach root/group metadata",
              s_attach_meta(ts, NULL, "root") == 0 &&
              s_attach_meta(ts, "/group", "group") == 0 &&
              s_attach_meta(ts, "/group/empty", NULL) == 0);
    mu_assert("ERROR: Metadata containers counted as leaves", blosc2_tree_store_get_length(ts) == 0);
    blosc2_tree_store* view = NULL;
    mu_assert("ERROR: Could not create metadata view",
              blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/group", &view) == 0);
    mu_assert("ERROR: View metadata not shared",
              blosc2_tree_store_get_vlmeta(view, NULL, &meta) == 0 && meta != NULL &&
              blosc2_tree_store_set_vlmeta(view, (const uint8_t*)"/", meta) == 0);
    blosc2_store_vlmeta* again = NULL;
    mu_assert("ERROR: Getter changed container identity",
              blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/group", &again) == 0 && again == meta);
    mu_assert("ERROR: Borrowed mutation failed",
              blosc2_store_vlmeta_update(meta, "note", (uint8_t*)"changed", 7, NULL) == 0 &&
              s_meta_equals(view, NULL, "changed"));
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Metadata group overwritten by leaf",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group", &value) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not create metadata sibling leaf",
              blosc2_tree_store_set(ts, (const uint8_t*)"/group/data", &value) == 0);
    blosc2_store_vlmeta* rejected = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not allocate rejected metadata", rejected != NULL);
    mu_assert("ERROR: Leaf paths accepted group metadata",
              blosc2_tree_store_set_vlmeta(ts, (const uint8_t*)"/group/data", rejected) ==
                  BLOSC2_ERROR_INVALID_PARAM &&
              blosc2_tree_store_set_vlmeta(ts, (const uint8_t*)"/group/data/child", rejected) ==
                  BLOSC2_ERROR_INVALID_PARAM &&
              blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/group/data", &again) ==
                  BLOSC2_ERROR_INVALID_PARAM && again == NULL);
    mu_assert("ERROR: Rejected set consumed caller metadata",
              blosc2_store_vlmeta_add(rejected, "alive", (uint8_t*)"yes", 3, NULL) == 0);
    blosc2_store_vlmeta_free(rejected);
    const char* invalid[] = {"", "/__vlmeta__", "/group/__VLMETA__", "/__vlmeta__/child", "/../x"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        const uint8_t* key = (const uint8_t*)invalid[i];
        mu_assert("ERROR: Reserved/invalid metadata path exposed",
                  blosc2_tree_store_get(ts, key, &value) == BLOSC2_ERROR_INVALID_PARAM &&
                  !blosc2_tree_store_contains_key(ts, key) &&
                  blosc2_tree_store_remove(ts, key) == BLOSC2_ERROR_INVALID_PARAM &&
                  blosc2_tree_store_get_vlmeta(ts, key, &again) == BLOSC2_ERROR_INVALID_PARAM);
    }
    mu_assert("ERROR: Removing the last attribute destroyed its group",
              blosc2_store_vlmeta_delete(meta, "note") == 0 && s_meta_equals(view, NULL, NULL));
    mu_assert("ERROR: Removing a group's last leaf discarded its metadata",
              blosc2_tree_store_remove(ts, (const uint8_t*)"/group/data") == 0 &&
              s_meta_equals(view, NULL, NULL));
    mu_assert("ERROR: Recursive view removal failed",
              blosc2_tree_store_remove(view, (const uint8_t*)"/") == 0 &&
              blosc2_tree_store_get_length(ts) == 0 && s_meta_equals(ts, NULL, "root") &&
              blosc2_tree_store_get_vlmeta(view, NULL, &again) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Removed view cannot recreate its group", s_attach_meta(view, NULL, "recreated") == 0);
    blosc2_tree_store_free(view);
    mu_assert("ERROR: Metadata deletion failed or was not idempotent",
              blosc2_tree_store_delete_vlmeta(ts, (const uint8_t*)"/group") == 0 &&
              blosc2_tree_store_delete_vlmeta(ts, (const uint8_t*)"/group") == 0);
    mu_assert("ERROR: Could not clear root", blosc2_tree_store_remove(ts, (const uint8_t*)"/") == 0);
    mu_assert("ERROR: Root is not reusable after removal", s_attach_meta(ts, NULL, "new root") == 0);
    return EXIT_SUCCESS;
}

static char* test_tree_store_vlmeta_buffer(void) {
    mu_assert("ERROR: Could not create buffer metadata source", s_new_store() == NULL);
    mu_assert("ERROR: Could not populate buffer metadata",
              s_attach_meta(ts, NULL, "root") == 0 && s_attach_meta(ts, "/g", "group") == 0 &&
              s_attach_meta(ts, "/g/empty", NULL) == 0);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not add buffer leaf", blosc2_tree_store_set(ts, (const uint8_t*)"/g/data", &value) == 0);
    void* buffer = NULL;
    size_t size = 0;
    mu_assert("ERROR: Could not export metadata buffer", blosc2_tree_store_to_buffer(ts, &buffer, &size) == 0);
    /* A second export must replace snapshots, not duplicate private carriers. */
    free(buffer);
    mu_assert("ERROR: Could not re-export metadata buffer", blosc2_tree_store_to_buffer(ts, &buffer, &size) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not load metadata buffer", blosc2_tree_store_from_buffer(&ts, buffer, size) == 0);
    mu_assert("ERROR: Buffer root metadata changed", s_meta_equals(ts, NULL, "root"));
    mu_assert("ERROR: Buffer group metadata changed", s_meta_equals(ts, "/g", "group"));
    mu_assert("ERROR: Buffer empty metadata changed", s_meta_equals(ts, "/g/empty", NULL));
    mu_assert("ERROR: Buffer metadata included in length", blosc2_tree_store_get_length(ts) == 1);
    blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(ts, NULL, true);
    size_t groups = 0, leaves = 0;
    mu_assert("ERROR: Could not walk metadata buffer", walker != NULL);
    while (blosc2_tree_store_walker_next(walker)) {
        const uint8_t* path = blosc2_tree_store_walker_get_current_path(walker);
        mu_assert("ERROR: Private carrier exposed in walker", strstr((const char*)path, "__vlmeta__") == NULL);
        size_t count = 0;
        blosc2_tree_store_walker_get_leaf_nodes(walker, &count);
        leaves += count;
        groups++;
    }
    blosc2_tree_store_walker_free(walker);
    mu_assert("ERROR: Walker omitted metadata-only groups", groups == 3 && leaves == 1);
    blosc2_tree_store_free(ts);
    ts = NULL;
    free(buffer);
    return EXIT_SUCCESS;
}

static char* test_tree_store_vlmeta_disk(void) {
    for (int zip = 0; zip < 2; zip++) {
        for (int embedded = 0; embedded < 2; embedded++) {
            disk_store_is_b2d = !zip;
            snprintf(disk_store_path, sizeof(disk_store_path), "tree_meta_%ld_%d.%s",
                     (long)GETPID(), embedded, zip ? "b2z" : "b2d");
            mu_assert("ERROR: Could not create disk metadata store",
                      blosc2_tree_store_new(&ts, (const uint8_t*)disk_store_path, NULL, embedded ? 1024 : 0) == 0);
            mu_assert("ERROR: Could not attach disk metadata",
                      s_attach_meta(ts, NULL, "root") == 0 && s_attach_meta(ts, "/g", "group") == 0 &&
                      s_attach_meta(ts, "/g/empty", NULL) == 0);
            blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
            mu_assert("ERROR: Could not add disk metadata leaf",
                      blosc2_tree_store_set(ts, (const uint8_t*)"/g/data", &value) == 0);
            mu_assert("ERROR: Could not close disk metadata store", blosc2_tree_store_close(ts) == 0);
            blosc2_tree_store_free(ts);
            ts = NULL;
            /* Exercise writable mmap close for both B2D and extracted B2Z. */
            blosc2_stdio_mmap mmap_file = blosc2_get_blosc2_stdio_mmap_defaults();
            mmap_file.mode = "r+";
            blosc2_io io = blosc2_get_blosc2_io_defaults();
            io.id = BLOSC2_IO_FILESYSTEM_MMAP;
            io.params = &mmap_file;
            mu_assert("ERROR: Could not open writable mmap metadata store",
                      blosc2_tree_store_open_udio(&ts, (const uint8_t*)disk_store_path,
                                                 BLOSC2_STORE_OPEN_MODE_RDWR, &io) == 0);
            /* No getter before this close: unloaded carriers must survive. */
            mu_assert("ERROR: Could not close unloaded metadata", blosc2_tree_store_close(ts) == 0);
            blosc2_tree_store_free(ts);
            ts = NULL;
            mmap_file = blosc2_get_blosc2_stdio_mmap_defaults();
            mmap_file.mode = "r";
            mu_assert("ERROR: Could not open read-only mmap metadata store",
                      blosc2_tree_store_open_udio(&ts, (const uint8_t*)disk_store_path,
                                                 BLOSC2_STORE_OPEN_MODE_RDONLY, &io) == 0);
            mu_assert("ERROR: Disk metadata changed",
                      s_meta_equals(ts, NULL, "root") && s_meta_equals(ts, "/g", "group") &&
                      s_meta_equals(ts, "/g/empty", NULL) && blosc2_tree_store_get_length(ts) == 1);
            blosc2_store_vlmeta* meta = NULL;
            mu_assert("ERROR: Could not borrow read-only metadata",
                      blosc2_tree_store_get_vlmeta(ts, NULL, &meta) == 0);
            mu_assert("ERROR: Could not mutate read-only borrowed container",
                      blosc2_store_vlmeta_update(meta, "note", (uint8_t*)"local", 5, NULL) == 0);
            mu_assert("ERROR: Read-only store accepted metadata ownership operations",
                      blosc2_tree_store_set_vlmeta(ts, NULL, meta) == BLOSC2_ERROR_INVALID_PARAM &&
                      blosc2_tree_store_delete_vlmeta(ts, NULL) == BLOSC2_ERROR_INVALID_PARAM &&
                      blosc2_tree_store_remove(ts, (const uint8_t*)"/g") == BLOSC2_ERROR_INVALID_PARAM);
            mu_assert("ERROR: Read-only metadata close failed", blosc2_tree_store_close(ts) == 0);
            blosc2_tree_store_free(ts);
            ts = NULL;
            mu_assert("ERROR: Could not reopen metadata for removal",
                      blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
            mu_assert("ERROR: Read-only mutation was persisted", s_meta_equals(ts, NULL, "root"));
            mu_assert("ERROR: Deleting group metadata removed its children",
                      blosc2_tree_store_delete_vlmeta(ts, (const uint8_t*)"/g") == 0 &&
                      blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) == 0 && meta == NULL &&
                      blosc2_tree_store_contains_key(ts, (const uint8_t*)"/g/data") &&
                      s_meta_equals(ts, "/g/empty", NULL));
            mu_assert("ERROR: Could not replace metadata without loading",
                      s_attach_meta(ts, "/g", "replacement") == 0);
            mu_assert("ERROR: Recursive disk metadata deletion failed",
                      blosc2_tree_store_remove(ts, (const uint8_t*)"/g") == 0 &&
                      blosc2_tree_store_get_length(ts) == 0);
            mu_assert("ERROR: Could not persist recursive deletion", blosc2_tree_store_close(ts) == 0);
            blosc2_tree_store_free(ts);
            ts = NULL;
            mu_assert("ERROR: Could not reopen removed metadata store",
                      blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            mu_assert("ERROR: Removed metadata group resurrected",
                      blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) ==
                          BLOSC2_ERROR_NOT_FOUND && meta == NULL && s_meta_equals(ts, NULL, "root"));
            s_tear_down();
        }
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_vlmeta_exports(void) {
    char source[128], converted_path[128], view_path[128];
    for (int embedded = 0; embedded < 2; embedded++) {
        snprintf(source, sizeof(source), "tree_meta_src_%ld.b2d", (long)GETPID());
        snprintf(converted_path, sizeof(converted_path), "tree_meta_copy_%ld.b2z", (long)GETPID());
        snprintf(view_path, sizeof(view_path), "tree_meta_view_%ld.b2d", (long)GETPID());
        mu_assert("ERROR: Could not create metadata export source", s_new_store() == NULL);
        mu_assert("ERROR: Could not set export threshold", blosc2_tree_store_set_threshold(ts, embedded ? 1024 : 0) == 0);
        mu_assert("ERROR: Could not populate export metadata",
                  s_attach_meta(ts, NULL, "root") == 0 && s_attach_meta(ts, "/g", "group") == 0 &&
                  s_attach_meta(ts, "/g/empty", NULL) == 0);
        blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
        mu_assert("ERROR: Could not populate export leaf", blosc2_tree_store_set(ts, (const uint8_t*)"/g/data", &value) == 0);
        mu_assert("ERROR: Could not export sparse metadata to B2D",
                  blosc2_tree_store_to_b2d(ts, (const uint8_t*)source) == 0);
        blosc2_tree_store_free(ts);
        ts = NULL;
        mu_assert("ERROR: Could not reopen metadata export",
                  blosc2_tree_store_open(&ts, (const uint8_t*)source, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        mu_assert("ERROR: Sparse export lost metadata", s_meta_equals(ts, NULL, "root"));
        mu_assert("ERROR: Could not replace pending exported metadata", s_attach_meta(ts, NULL, "updated") == 0);
        /* Group metadata remains unloaded while the whole store is converted. */
        mu_assert("ERROR: Disk conversion lost pending metadata",
                  blosc2_tree_store_to_b2z(ts, (const uint8_t*)converted_path) == 0);
        blosc2_tree_store_free(ts);
        ts = NULL;
        mu_assert("ERROR: Could not reopen converted metadata",
                  blosc2_tree_store_open(&ts, (const uint8_t*)converted_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Disk conversion changed metadata",
                  s_meta_equals(ts, NULL, "updated") && s_meta_equals(ts, "/g", "group"));
        FILE* file = fopen(converted_path, "rb");
        mu_assert("ERROR: Could not read metadata ZIP fixture", file != NULL && fseek(file, 0, SEEK_END) == 0);
        long length = ftell(file);
        mu_assert("ERROR: Invalid metadata ZIP size", length > 0 && fseek(file, 0, SEEK_SET) == 0);
        void* buffer = malloc((size_t)length);
        mu_assert("ERROR: Could not allocate metadata ZIP snapshot", buffer != NULL);
        mu_assert("ERROR: Could not read metadata ZIP snapshot",
                  fread(buffer, 1, (size_t)length, file) == (size_t)length && fclose(file) == 0);
        blosc2_tree_store* from_buffer = NULL;
        mu_assert("ERROR: Could not load disk carriers from ZIP buffer",
                  blosc2_tree_store_from_buffer(&from_buffer, buffer, (size_t)length) == 0 &&
                  s_meta_equals(from_buffer, NULL, "updated") &&
                  s_meta_equals(from_buffer, "/g", "group") &&
                  s_meta_equals(from_buffer, "/g/empty", NULL));
        blosc2_tree_store_free(from_buffer);
        free(buffer);
        blosc2_store_vlmeta* local = NULL;
        mu_assert("ERROR: Could not mutate export-only read-only metadata",
                  blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &local) == 0 &&
                  blosc2_store_vlmeta_update(local, "note", (uint8_t*)"not persisted", 13, NULL) == 0);
        mu_assert("ERROR: Could not convert read-only metadata back to B2D",
                  blosc2_tree_store_to_b2d(ts, (const uint8_t*)view_path) == 0);
        blosc2_tree_store* roundtrip = NULL;
        mu_assert("ERROR: Read-only conversion lost persisted metadata",
                  blosc2_tree_store_open(&roundtrip, (const uint8_t*)view_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0 &&
                  s_meta_equals(roundtrip, NULL, "updated") && s_meta_equals(roundtrip, "/g", "group"));
        blosc2_tree_store_free(roundtrip);
        mu_assert("ERROR: Could not remove roundtrip export", fs_remove_dir_recursive(view_path) == 0);
        blosc2_tree_store* view = NULL;
        mu_assert("ERROR: Could not create metadata export view",
                  blosc2_tree_store_get_subtree(ts, (const uint8_t*)"/g", &view) == 0);
        mu_assert("ERROR: Could not export metadata view",
                  blosc2_tree_store_to_b2d(view, (const uint8_t*)view_path) == 0);
        blosc2_tree_store_free(view);
        blosc2_tree_store_free(ts);
        ts = NULL;
        mu_assert("ERROR: Could not reopen exported metadata view",
                  blosc2_tree_store_open(&ts, (const uint8_t*)view_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: View metadata not rebased",
                  s_meta_equals(ts, NULL, "group") && s_meta_equals(ts, "/empty", NULL) &&
                  blosc2_tree_store_contains_key(ts, (const uint8_t*)"/data") &&
                  blosc2_tree_store_get_length(ts) == 1);
        blosc2_tree_store_free(ts);
        ts = NULL;
        mu_assert("ERROR: Could not clean metadata exports",
                  fs_remove_dir_recursive(source) == 0 && fs_remove_dir_recursive(view_path) == 0 &&
                  remove(converted_path) == 0);
    }
    return EXIT_SUCCESS;
}

static char* test_tree_store_vlmeta_lazy_retry(void) {
    disk_store_is_b2d = true;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_meta_lazy_%ld.b2d", (long)GETPID());
    mu_assert("ERROR: Could not create lazy metadata source",
              blosc2_tree_store_new(&ts, (const uint8_t*)disk_store_path, NULL, 0) == 0 &&
              s_attach_meta(ts, "/g", "original") == 0 && blosc2_tree_store_close(ts) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    char carrier[180];
    snprintf(carrier, sizeof(carrier), "%s/g/__vlmeta__.b2f", disk_store_path);
    for (int kind = 0; kind < 3; kind++) {
        FILE* file = fopen(carrier, "wb");
        mu_assert("ERROR: Could not corrupt lazy metadata carrier", file != NULL);
        mu_assert("ERROR: Could not write corrupt metadata carrier",
                  fwrite("invalid", 1, 7, file) == 7 && fclose(file) == 0);
        mu_assert("ERROR: Opening eagerly parsed group metadata",
                  blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        blosc2_store_vlmeta* meta = (blosc2_store_vlmeta*)0x1;
        mu_assert("ERROR: Corrupt metadata load did not fail cleanly",
                  blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) < 0 && meta == NULL);
        mu_assert("ERROR: Failed load was incorrectly cached",
                  blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) < 0 && meta == NULL);
        if (kind == 0) {
            /* Closing an unloaded, malformed carrier must not decode it. */
            mu_assert("ERROR: Closing unloaded metadata tried to parse it", blosc2_tree_store_close(ts) == 0);
        } else if (kind == 1) {
            blosc2_store_vlmeta* repaired = blosc2_store_vlmeta_new();
            blosc2_schunk* schunk = NULL;
            mu_assert("ERROR: Could not make repaired metadata",
                      repaired != NULL &&
                      blosc2_store_vlmeta_add(repaired, "note", (uint8_t*)"repaired", 8, NULL) == 0 &&
                      blosc2_store_vlmeta_to_schunk(repaired, &schunk) == 0);
            mu_assert("ERROR: Could not repair metadata carrier", fs_atomic_schunk_write(carrier, schunk) == 0);
            blosc2_schunk_free(schunk);
            blosc2_store_vlmeta_free(repaired);
            mu_assert("ERROR: Failed metadata getter cannot retry after repair", s_meta_equals(ts, "/g", "repaired"));
        } else {
            mu_assert("ERROR: Replacing malformed metadata attempted to load it",
                      s_attach_meta(ts, "/g", "replacement") == 0 &&
                      blosc2_tree_store_close(ts) == 0);
        }
        blosc2_tree_store_free(ts);
        ts = NULL;
    }
    mu_assert("ERROR: Could not reopen replaced metadata",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0 &&
              s_meta_equals(ts, "/g", "replacement"));
    mu_assert("ERROR: Could not change metadata tier",
              blosc2_tree_store_set_threshold(ts, 1024) == 0 && blosc2_tree_store_close(ts) == 0);
    mu_assert("ERROR: External carrier survived migration to EmbedStore",
              fs_file_exists(carrier) == BLOSC2_ERROR_NOT_FOUND);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not reopen migrated metadata",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0 &&
              s_meta_equals(ts, "/g", "replacement") &&
              blosc2_tree_store_set_threshold(ts, 0) == 0 && blosc2_tree_store_close(ts) == 0);
    mu_assert("ERROR: Metadata was not externalized", fs_file_exists(carrier) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    FILE* file = fopen(carrier, "wb");
    mu_assert("ERROR: Could not corrupt deletion fixture", file != NULL);
    mu_assert("ERROR: Could not close deletion fixture", fclose(file) == 0);
    mu_assert("ERROR: Could not reopen corrupt deletion fixture",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    mu_assert("ERROR: Deleting unloaded metadata decoded it",
              blosc2_tree_store_delete_vlmeta(ts, (const uint8_t*)"/g") == 0 &&
              fs_file_exists(carrier) == BLOSC2_ERROR_NOT_FOUND && blosc2_tree_store_close(ts) == 0);
    return EXIT_SUCCESS;
}

static char* test_tree_store_reject_sparse_embed(void) {
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    storage.contiguous = false;
    blosc2_embed_store* seed = NULL;
    mu_assert("ERROR: Could not create EmbedStore seed",
              blosc2_embed_store_new(&seed, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                     BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0 &&
              blosc2_embed_store_flush(seed) == 0);
    blosc2_schunk* schunk = blosc2_schunk_copy(seed->schunk, &storage);
    blosc2_embed_store_free(seed);
    mu_assert("ERROR: Could not create sparse EmbedStore fixture", schunk != NULL);
    blosc2_embed_store* estore = NULL;
    mu_assert("ERROR: Sparse EmbedStore fixture is invalid",
              blosc2_embed_store_from_schunk(&estore, schunk, false) == 0);
    mu_assert("ERROR: TreeStore accepted a sparse EmbedStore",
              blosc2_tree_store_new(&ts, NULL, estore, 0) == BLOSC2_ERROR_INVALID_PARAM && ts == NULL);
    mu_assert("ERROR: Rejected EmbedStore was consumed",
              estore->schunk == schunk && !estore->schunk->storage->contiguous);
    blosc2_embed_store_free(estore);
    return EXIT_SUCCESS;
}

static char* test_tree_store_vlmeta_carriers(void) {
    disk_store_is_b2d = true;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_meta_carriers_%ld.b2d", (long)GETPID());
    mu_assert("ERROR: Could not create carrier test store",
              blosc2_tree_store_new(&ts, (const uint8_t*)disk_store_path, NULL, 0) == 0 &&
              s_attach_meta(ts, "/g", "compressed original") == 0);
    blosc2_store_vlmeta* meta = NULL;
    blosc2_schunk* expected = NULL;
    mu_assert("ERROR: Could not create expected carrier",
              blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) == 0 &&
              blosc2_store_vlmeta_to_schunk(meta, &expected) == 0 &&
              blosc2_tree_store_close(ts) == 0);
    char carrier[180];
    snprintf(carrier, sizeof(carrier), "%s/g/__vlmeta__.b2f", disk_store_path);
    blosc2_schunk* raw = blosc2_schunk_open(carrier);
    mu_assert("ERROR: External metadata carrier is not a private SChunk",
              raw != NULL && raw->nchunks == 0 && raw->nmetalayers == 0 && raw->nvlmetalayers == 1);
    mu_assert("ERROR: Metadata persistence recompressed user attributes",
              raw->vlmetalayers[0]->content_len == expected->vlmetalayers[0]->content_len &&
              memcmp(raw->vlmetalayers[0]->content, expected->vlmetalayers[0]->content,
                     (size_t)raw->vlmetalayers[0]->content_len) == 0);
    blosc2_schunk_free(raw);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not reopen byte-preservation store",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0 &&
              blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) == 0 &&
              blosc2_tree_store_set_threshold(ts, 1024) == 0 && blosc2_tree_store_close(ts) == 0);
    blosc2_store_value embedded = {0};
    mu_assert("ERROR: Could not inspect embedded carrier",
              blosc2_embed_store_get(ts->owner.store_storage.estore, (const uint8_t*)"/g/__vlmeta__", &embedded) == 0);
    mu_assert("ERROR: Embedded migration recompressed user attributes",
              embedded.schunk->nvlmetalayers == 1 &&
              embedded.schunk->vlmetalayers[0]->content_len == expected->vlmetalayers[0]->content_len &&
              memcmp(embedded.schunk->vlmetalayers[0]->content, expected->vlmetalayers[0]->content,
                     (size_t)expected->vlmetalayers[0]->content_len) == 0);
    blosc2_store_value_free(&embedded);
    /* Deliberately create a duplicate private carrier as malformed input. */
    mu_assert("ERROR: Could not make duplicate carrier fixture", fs_atomic_schunk_write(carrier, expected) == 0);
    blosc2_schunk_free(expected);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Duplicate embedded/external metadata carriers accepted",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDONLY) ==
                  BLOSC2_ERROR_DATA && ts == NULL);
    return EXIT_SUCCESS;
}

static char* test_tree_store_vlmeta_close_retry(void) {
    disk_store_is_b2d = true;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_meta_retry_%ld.b2d", (long)GETPID());
    mu_assert("ERROR: Could not create close retry source",
              blosc2_tree_store_new(&ts, (const uint8_t*)disk_store_path, NULL, 0) == 0 &&
              s_attach_meta(ts, "/g", "pending") == 0);
    char obstruction[180];
    snprintf(obstruction, sizeof(obstruction), "%s/g", disk_store_path);
    FILE* file = fopen(obstruction, "wb");
    mu_assert("ERROR: Could not obstruct metadata directory", file != NULL);
    mu_assert("ERROR: Could not close metadata obstruction", fclose(file) == 0);
    mu_assert("ERROR: Metadata close failure incorrectly closed the store",
              blosc2_tree_store_close(ts) < 0 && !ts->owner.closed && s_meta_equals(ts, "/g", "pending"));
    mu_assert("ERROR: Could not clear metadata obstruction", remove(obstruction) == 0);
    mu_assert("ERROR: Failed metadata close cannot be retried",
              blosc2_tree_store_close(ts) == 0 && blosc2_tree_store_close(ts) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Metadata close retry lost pending state",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0 &&
              s_meta_equals(ts, "/g", "pending"));
    return EXIT_SUCCESS;
}

static char* test_tree_store_failed_moves_and_remove(void) {
    disk_store_is_b2d = true;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_move_%ld.b2d", (long)GETPID());
    const uint8_t* key = (const uint8_t*)"/g/a";
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not seed move test",
              blosc2_tree_store_new(&ts, (const uint8_t*)disk_store_path, NULL, 0) == 0 &&
              blosc2_tree_store_set(ts, key, &value) == 0 &&
              blosc2_tree_store_set(ts, (const uint8_t*)"/g/b", &value) == 0);
    char file[180], backup[180];
    snprintf(file, sizeof(file), "%s/g/a.b2f", disk_store_path);
    snprintf(backup, sizeof(backup), "%s/g/saved", disk_store_path);
    mu_assert("ERROR: Could not obstruct old member removal",
              rename(file, backup) == 0 && fs_mkdir(file) == 0);
    value.schunk = schunks[1];
    mu_assert("ERROR: Failed migration left a duplicate in EmbedStore",
              blosc2_tree_store_set_threshold(ts, 1024) == 0 &&
              blosc2_tree_store_set(ts, key, &value) < 0 &&
              !blosc2_embed_store_contains_key(ts->owner.store_storage.estore, key));
    mu_assert("ERROR: Partial removal left a stale leaf or lost the failed member",
              blosc2_tree_store_remove(ts, (const uint8_t*)"/g") < 0 &&
              blosc2_tree_store_get_length(ts) == 1 && blosc2_tree_store_contains_key(ts, key) &&
              !blosc2_tree_store_contains_key(ts, (const uint8_t*)"/g/b"));
    mu_assert("ERROR: Could not restore old member", RMDIR(file) == 0 && rename(backup, file) == 0);
    blosc2_store_value old = {0};
    mu_assert("ERROR: Failed move changed the original location", blosc2_tree_store_get(ts, key, &old) == 0);
    blosc2_store_value_free(&old);
    mu_assert("ERROR: Could not retry move and recursive removal",
              blosc2_tree_store_set(ts, key, &value) == 0 &&
              blosc2_tree_store_remove(ts, (const uint8_t*)"/g") == 0 &&
              blosc2_tree_store_get_length(ts) == 0 && blosc2_tree_store_close(ts) == 0);
    return EXIT_SUCCESS;
}

static char* test_tree_store_remove_mixed_groups(void) {
    disk_store_is_b2d = true;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_remove_mixed_%ld.b2d", (long)GETPID());
    mu_assert("ERROR: Could not create write-only metadata store",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_WRONLY) == 0);
    blosc2_store_vlmeta* meta = NULL;
    mu_assert("ERROR: Write-only getter accepted",
              blosc2_tree_store_get_vlmeta(ts, NULL, &meta) == BLOSC2_ERROR_INVALID_PARAM && meta == NULL);
    mu_assert("ERROR: Could not attach write-only metadata", s_attach_meta(ts, "/g", "parent") == 0);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not populate external half of mixed group",
              blosc2_tree_store_set_threshold(ts, 0) == 0 &&
              blosc2_tree_store_set(ts, (const uint8_t*)"/g/a", &value) == 0 &&
              blosc2_tree_store_set(ts, (const uint8_t*)"/g/sub/b", &value) == 0);
    mu_assert("ERROR: Could not populate embedded half of mixed group",
              blosc2_tree_store_set_threshold(ts, 1024) == 0 &&
              blosc2_tree_store_set(ts, (const uint8_t*)"/g/c", &value) == 0 &&
              blosc2_tree_store_set(ts, (const uint8_t*)"/g/sub/d", &value) == 0 &&
              s_attach_meta(ts, "/g/sub", "nested") == 0 &&
              s_attach_meta(ts, "/g/onlymeta", NULL) == 0 &&
              blosc2_tree_store_close(ts) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not reopen mixed group",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0 &&
              blosc2_tree_store_get_length(ts) == 4);
    mu_assert("ERROR: WRONLY creation did not persist b2tree", blosc2_tree_store_get_version(ts) == 2);
    mu_assert("ERROR: Could not remove metadata-only group",
              blosc2_tree_store_remove(ts, (const uint8_t*)"/g/onlymeta") == 0);
    mu_assert("ERROR: Could not recursively remove both storage tiers",
              blosc2_tree_store_remove(ts, (const uint8_t*)"/g") == 0 &&
              blosc2_tree_store_get_length(ts) == 0 &&
              blosc2_embed_store_get_length(ts->owner.store_storage.estore) == 0 &&
              blosc2_tree_store_close(ts) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Deleted mixed group was resurrected",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0 &&
              blosc2_tree_store_get_vlmeta(ts, (const uint8_t*)"/g", &meta) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Root cannot be cleared and reused",
              s_attach_meta(ts, NULL, "root") == 0 &&
              blosc2_tree_store_set(ts, (const uint8_t*)"/new", &value) == 0 &&
              blosc2_tree_store_remove(ts, (const uint8_t*)"/") == 0 &&
              s_attach_meta(ts, "/reused", NULL) == 0 && blosc2_tree_store_close(ts) == 0);
    return EXIT_SUCCESS;
}

static char* test_tree_store_supplied_embed(void) {
    blosc2_embed_store* estore = NULL;
    mu_assert("ERROR: Could not create supplied EmbedStore",
              blosc2_embed_store_new(&estore, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                     BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0);
    uint8_t bytes[] = {0, 42, 255};
    uint8_t* version = NULL;
    size_t version_size = 0;
    mu_assert("ERROR: Could not mark supplied TreeStore before appending data",
              msgpack_container_serialize_version(2, &version, &version_size) == 0 &&
              blosc2_meta_add(estore->schunk, "b2tree", version, (int32_t)version_size) >= 0);
    free(version);
    mu_assert("ERROR: Could not add supplied EmbedStore layers",
              blosc2_meta_add(estore->schunk, "custom", bytes, sizeof(bytes)) >= 0 &&
              blosc2_vlmeta_add(estore->schunk, "_object_registry", bytes, sizeof(bytes), NULL) >= 0);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]};
    mu_assert("ERROR: Could not populate supplied EmbedStore",
              blosc2_embed_store_set(estore, (const uint8_t*)"/g/data", &value) == 0);
    mu_assert("ERROR: Could not create TreeStore from supplied EmbedStore",
              blosc2_tree_store_new(&ts, NULL, estore, 0) == 0 && blosc2_tree_store_get_length(ts) == 1 &&
              s_attach_meta(ts, "/g", "metadata") == 0);
    disk_store_is_b2d = true;
    snprintf(disk_store_path, sizeof(disk_store_path), "tree_supplied_%ld.b2d", (long)GETPID());
    mu_assert("ERROR: Could not export supplied EmbedStore",
              blosc2_tree_store_to_b2d(ts, (const uint8_t*)disk_store_path) == 0);
    blosc2_tree_store_free(ts);
    ts = NULL;
    mu_assert("ERROR: Could not reopen supplied EmbedStore export",
              blosc2_tree_store_open(&ts, (const uint8_t*)disk_store_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0 &&
              blosc2_tree_store_get_length(ts) == 1 && s_meta_equals(ts, "/g", "metadata"));
    uint8_t* content = NULL;
    int32_t length = 0;
    mu_assert("ERROR: Owner export dropped fixed EmbedStore metadata",
              blosc2_meta_get(ts->owner.store_storage.estore->schunk, "custom", &content, &length) >= 0 &&
              length == sizeof(bytes) && memcmp(content, bytes, sizeof(bytes)) == 0);
    free(content);
    mu_assert("ERROR: Owner export dropped EmbedStore object registry",
              blosc2_vlmeta_get(ts->owner.store_storage.estore->schunk, "_object_registry", &content, &length) >= 0 &&
              length == sizeof(bytes) && memcmp(content, bytes, sizeof(bytes)) == 0);
    free(content);
    return EXIT_SUCCESS;
}

static char* s_run_tests(void) {
    RUN_TEST(test_tree_store_vlmeta_memory);
    RUN_TEST(test_tree_store_vlmeta_buffer);
    RUN_TEST(test_tree_store_vlmeta_disk);
    RUN_TEST(test_tree_store_vlmeta_exports);
    RUN_TEST(test_tree_store_vlmeta_lazy_retry);
    RUN_TEST(test_tree_store_reject_sparse_embed);
    RUN_TEST(test_tree_store_vlmeta_carriers);
    RUN_TEST(test_tree_store_vlmeta_close_retry);
    RUN_TEST(test_tree_store_failed_moves_and_remove);
    RUN_TEST(test_tree_store_remove_mixed_groups);
    RUN_TEST(test_tree_store_supplied_embed);
    RUN_TEST(test_path_trie_group_values);
    RUN_TEST(test_path_trie_leaf_ownership);
    RUN_TEST(test_tree_store_export_views);
    RUN_TEST(test_tree_store_export);
    RUN_TEST(test_tree_store_views_memory);
    RUN_TEST(test_tree_store_views_b2d);
    RUN_TEST(test_tree_store_views_b2z);
    RUN_TEST(test_tree_store_views_buffer);
    RUN_TEST(test_tree_store_new);
    RUN_TEST(test_tree_store_set);
    RUN_TEST(test_tree_store_get);
    RUN_TEST(test_tree_store_contains_key);
    RUN_TEST(test_tree_store_remove);
    RUN_TEST(test_tree_store_length);
    RUN_TEST(test_tree_store_threshold);
    RUN_TEST(test_tree_store_version);
    RUN_TEST(test_tree_store_to_from_buffer);
    RUN_TEST(test_tree_store_get_children);
    RUN_TEST(test_tree_store_get_descendants);
    RUN_TEST(test_tree_store_b2d);
    RUN_TEST(test_tree_store_b2z);
    RUN_TEST(test_store_storage_meta_abort);
    RUN_TEST(test_tree_store_walk);
    RUN_TEST(test_tree_store_walk_b2d);
    RUN_TEST(test_tree_store_walk_b2z);
    return EXIT_SUCCESS;
}

int main(void) {
    blosc2_init();
    char* result = s_new_schunks();
    if (result == NULL) result = s_run_tests();
    s_tear_down();
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        if (schunks[i] != NULL) blosc2_schunk_free(schunks[i]);
    }
    if (result != NULL) printf("\n (%s)\n", result);
    else printf("\n ALL TESTS PASSED\n");
    printf("\tTests run: %d\n", tests_run);
    blosc2_destroy();
    return result != EXIT_SUCCESS;
}
