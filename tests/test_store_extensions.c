/*
 * Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
 * License: BSD 3-Clause (see LICENSE.txt)
 */
#include "test_common.h"
#include <stores.h>
#include "utils/filesystem.h"
#include "utils/stores.h"
#include "utils/ziputils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int tests_run = 0;

#define RUN_TEST(func) \
    do { \
        mu_run_test(func); \
        s_tear_down(); \
        printf("FINISHED TEST: '" #func "'\n"); \
    } while (0)

/* The user key "embed" must not collide with the private embed.b2e member. */
static const char* keys[] = {"embed", "array", "batch"};
static const char* members[] = {"embed.b2f", "array.b2nd", "batch.b2b"};
static const char* metalayers[] = {NULL, "b2nd", "batcharray"};

static char* directory = NULL;
static blosc2_tree_store* tree = NULL;
static blosc2_dict_store* dict = NULL;
static blosc2_schunk* chunks[3] = {0};
static void* buffer = NULL;
static size_t buffer_size = 0;

static void s_tear_down(void) {
    blosc2_tree_store_free(tree);
    tree = NULL;
    blosc2_dict_store_free(dict);
    dict = NULL;
    free(buffer);
    buffer = NULL;
    buffer_size = 0;
    if (directory != NULL) {
        (void)fs_remove_dir_recursive(directory);
        free(directory);
        directory = NULL;
    }
}

static int check_member(void* opaque, const char* name, int64_t size) {
    (void)size;
    unsigned* seen = opaque;
    if (strcmp(name, "embed.b2e") == 0) return 0;
    for (size_t i = 0; i < 3; i++) {
        if (strcmp(name, members[i]) == 0) {
            unsigned bit = 1u << i;
            if (*seen & bit) return BLOSC2_ERROR_FAILURE;
            *seen |= bit;
            return 0;
        }
    }
    return BLOSC2_ERROR_FAILURE;
}

static int check_zip_member(zip_archive* archive, void* opaque, zip_entry* entry) {
    (void)archive;
    int rc = check_member(opaque, (const char*)entry->filename, (int64_t)entry->length);
    free(entry->filename);
    return rc;
}

static char* s_new_chunks(void) {
    blosc2_storage storage = blosc2_get_blosc2_storage_defaults();
    blosc2_cparams cparams = blosc2_get_blosc2_cparams_defaults();
    cparams.typesize = 1;
    storage.cparams = &cparams;
    storage.contiguous = true;
    for (size_t i = 0; i < 3; i++) {
        chunks[i] = blosc2_schunk_new(&storage);
        mu_assert("ERROR: Could not create extension fixture", chunks[i] != NULL);
        uint8_t marker = (uint8_t)i;
        /* Only metalayer presence is relevant to extension selection; these
           markers do not model the higher-level array metadata formats. */
        if (metalayers[i] != NULL) {
            mu_assert("ERROR: Could not add type marker",
                      blosc2_meta_add(chunks[i], metalayers[i], &marker, 1) >= 0);
        }
        if (i == 2) {
            mu_assert("ERROR: BatchArray marker did not select b2b",
                      strcmp((const char*)b2_store_schunk_extension(chunks[i]), "b2b") == 0);
            mu_assert("ERROR: Could not test marker precedence",
                      blosc2_meta_add(chunks[i], "b2nd", &marker, 1) >= 0);
        }
        uint8_t data[16];
        memset(data, (int)i, sizeof(data));
        mu_assert("ERROR: Could not add fixture data",
                  blosc2_schunk_append_buffer(chunks[i], data, sizeof(data)) >= 0);
    }
    return EXIT_SUCCESS;
}

/* Add `is_tree` values and verify the member names in the serialized store,
 * then reopen it and check the values and their metalayers survive. */
static char* s_check_extensions(bool is_tree, int backend) {
    char path[1024];
    const uint8_t* urlpath = NULL;
    if (backend != 0) {
        mu_assert("ERROR: Could not create extension test directory", fs_create_tmp_dir(&directory) == 0);
        snprintf(path, sizeof(path), "%s/store_%d.%s", directory, is_tree,
                 backend == 1 ? "b2d" : "b2z");
        urlpath = (const uint8_t*)path;
    }

    int rc = is_tree ? blosc2_tree_store_new(&tree, urlpath, NULL, 0)
                     : blosc2_dict_store_new(&dict, urlpath, NULL, 0);
    mu_assert("ERROR: Could not create extension store", rc == 0);
    if (is_tree) {
        blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = chunks[0]};
        mu_assert("ERROR: A leaf replaced the root group",
                  blosc2_tree_store_set(tree, (const uint8_t*)"/", &value) == BLOSC2_ERROR_INVALID_PARAM &&
                  blosc2_tree_store_set(tree, (const uint8_t*)"///", &value) == BLOSC2_ERROR_INVALID_PARAM);
    }
    for (size_t i = 0; i < 3; i++) {
        blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = chunks[(i + 1) % 3]};
        rc = is_tree ? blosc2_tree_store_set(tree, (const uint8_t*)keys[i], &value)
                     : blosc2_dict_store_set(dict, (const uint8_t*)keys[i], &value);
        mu_assert("ERROR: Could not seed member with a different extension", rc == 0);
        value.schunk = chunks[i];
        rc = is_tree ? blosc2_tree_store_set(tree, (const uint8_t*)keys[i], &value)
                     : blosc2_dict_store_set(dict, (const uint8_t*)keys[i], &value);
        mu_assert("ERROR: Could not store typed value", rc == 0);
    }

    unsigned seen = 0;
    if (backend == 0) {
        rc = is_tree ? blosc2_tree_store_to_buffer(tree, &buffer, &buffer_size)
                     : blosc2_dict_store_to_buffer(dict, &buffer, &buffer_size);
        mu_assert("ERROR: Could not serialize extension store", rc == 0);
        zip_archive archive = {0};
        mu_assert("ERROR: Could not read extension ZIP",
                  ziputils_reader_init_heap(&archive, buffer, buffer_size));
        rc = ziputils_reader_foreach(&archive, &seen, check_zip_member);
        ziputils_reader_end(&archive);
        mu_assert("ERROR: Unexpected buffer member extension", rc == 0);
    } else {
        rc = is_tree ? blosc2_tree_store_close(tree) : blosc2_dict_store_close(dict);
        mu_assert("ERROR: Could not persist extension store", rc == 0);
        rc = backend == 1 ? fs_directory_foreach(path, false, check_member, &seen)
                          : ziputils_reader_file_foreach((const uint8_t*)path, &seen, check_zip_member);
        mu_assert("ERROR: Unexpected disk member extension", rc == 0);
    }
    mu_assert("ERROR: Missing typed members", seen == 7);

    blosc2_tree_store_free(tree);
    tree = NULL;
    blosc2_dict_store_free(dict);
    dict = NULL;

    if (backend == 0) {
        rc = is_tree ? blosc2_tree_store_from_buffer(&tree, buffer, buffer_size)
                     : blosc2_dict_store_from_buffer(&dict, buffer, buffer_size);
    } else {
        rc = is_tree ? blosc2_tree_store_open(&tree, urlpath, BLOSC2_STORE_OPEN_MODE_RDONLY)
                     : blosc2_dict_store_open(&dict, urlpath, BLOSC2_STORE_OPEN_MODE_RDONLY);
    }
    mu_assert("ERROR: Could not reopen typed members", rc == 0);

    for (size_t i = 0; i < 3; i++) {
        blosc2_store_value value = {0};
        rc = is_tree ? blosc2_tree_store_get(tree, (const uint8_t*)keys[i], &value)
                     : blosc2_dict_store_get(dict, (const uint8_t*)keys[i], &value);
        mu_assert("ERROR: Could not read typed member", rc == 0);
        uint8_t actual[16], expected[16];
        memset(expected, (int)i, sizeof(expected));
        bool type_ok = metalayers[i] == NULL || blosc2_meta_exists(value.schunk, metalayers[i]) >= 0;
        int decompressed = blosc2_schunk_decompress_chunk(value.schunk, 0, actual, sizeof(actual));
        blosc2_store_value_free(&value);
        mu_assert("ERROR: Typed member changed after reopening",
                  type_ok && decompressed == (int)sizeof(actual) &&
                  memcmp(actual, expected, sizeof(actual)) == 0);
    }

    blosc2_tree_store_free(tree);
    tree = NULL;
    blosc2_dict_store_free(dict);
    dict = NULL;
    free(buffer);
    buffer = NULL;
    buffer_size = 0;
    if (directory != NULL) {
        mu_assert("ERROR: Could not remove extension test directory",
                  fs_remove_dir_recursive(directory) == 0);
        free(directory);
        directory = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_store_schunk_extension(void) {
    mu_assert("ERROR: Incorrect extension for a plain SChunk",
              strcmp((const char*)b2_store_schunk_extension(chunks[0]), "b2f") == 0);
    mu_assert("ERROR: Incorrect extension for an NDArray SChunk",
              strcmp((const char*)b2_store_schunk_extension(chunks[1]), "b2nd") == 0);
    mu_assert("ERROR: Incorrect extension for a BatchArray SChunk",
              strcmp((const char*)b2_store_schunk_extension(chunks[2]), "b2b") == 0);
    return EXIT_SUCCESS;
}

static char* test_tree_store_extensions(void) {
    for (int backend = 0; backend < 3; backend++) {
        char* message = s_check_extensions(true, backend);
        if (message != NULL) return message;
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_extensions(void) {
    for (int backend = 0; backend < 3; backend++) {
        char* message = s_check_extensions(false, backend);
        if (message != NULL) return message;
    }
    return EXIT_SUCCESS;
}

static char* s_run_tests(void) {
    RUN_TEST(test_store_schunk_extension);
    RUN_TEST(test_tree_store_extensions);
    RUN_TEST(test_dict_store_extensions);
    return EXIT_SUCCESS;
}

int main(void) {
    blosc2_init();
    char* result = s_new_chunks();
    if (result == NULL) result = s_run_tests();
    s_tear_down();
    for (size_t i = 0; i < 3; i++) {
        if (chunks[i] != NULL) blosc2_schunk_free(chunks[i]);
    }
    if (result != NULL) printf("\n (%s)\n", result);
    else printf("\n ALL TESTS PASSED\n");
    printf("\tTests run: %d\n", tests_run);
    blosc2_destroy();
    return result != EXIT_SUCCESS;
}
