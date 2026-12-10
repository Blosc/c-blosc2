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

static char* test_tree_store_walk(void) {
    mu_assert("ERROR: Could not create a TreeStore", s_new_store() == NULL);
    mu_assert("ERROR: Could not set keys", s_set_keys() == 0);

    blosc2_tree_store_walker* walker = blosc2_tree_store_walker_new(ts, NULL, true);
    mu_assert("ERROR: Could not create blosc2_tree_store_walker", walker != NULL);

    while (blosc2_tree_store_walker_next(walker)) {

        const uint8_t* current_path = blosc2_tree_store_walker_get_current_path(walker);
        mu_assert("ERROR: Could not get current path", current_path != NULL);

        size_t leaf_size = 0;
        const uint8_t* const* leaf_nodes = blosc2_tree_store_walker_get_leaf_nodes(walker, &leaf_size);
        mu_assert("ERROR: Could not get leaf nodes", leaf_size == 0 || leaf_nodes != NULL);

        size_t struct_size = 0;
        const uint8_t* const* struct_nodes = blosc2_tree_store_walker_get_group_nodes(walker, &struct_size);
        mu_assert("ERROR: Could not get structural nodes", struct_size == 0 || struct_nodes != NULL);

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

    return EXIT_SUCCESS;
}

static char* s_run_tests(void) {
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
