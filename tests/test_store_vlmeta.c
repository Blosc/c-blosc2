/*
 * Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
 * License: BSD 3-Clause (see LICENSE.txt)
 */
#include "test_common.h"
#include <stores.h>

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

static blosc2_store_vlmeta* vlmeta = NULL;

static void s_tear_down(void) {
    blosc2_store_vlmeta_free(vlmeta);
    vlmeta = NULL;
}

/* Deterministic bytes, including embedded NULs and incompressible data. */
static void s_fill_content(uint8_t* buffer, size_t size, uint32_t seed) {
    uint32_t state = seed * 2654435761u + 1u;
    for (size_t i = 0; i < size; i++) {
        state = state * 1103515245u + 12345u;
        buffer[i] = (uint8_t)(state >> 16);
    }
    if (size > 1) buffer[1] = 0;
}

static bool s_check_get(const char* name, const uint8_t* expected, size_t expected_size) {
    uint8_t* content = (uint8_t*)0x1;
    size_t content_len = (size_t)-1;
    int rc = blosc2_store_vlmeta_get(vlmeta, (const uint8_t*)name, &content, &content_len);
    bool ok = rc == BLOSC2_ERROR_SUCCESS && content_len == expected_size &&
              (expected_size == 0 || memcmp(content, expected, expected_size) == 0);
    free(content);
    return ok;
}

static bool s_has_name(char** names, int count, const char* name) {
    for (int i = 0; i < count; i++) {
        if (strcmp(names[i], name) == 0) return true;
    }
    return false;
}

static char* test_store_vlmeta_new(void) {
    char* names[1] = {NULL};
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    mu_assert("ERROR: New vlmeta is not empty", blosc2_store_vlmeta_get_length(vlmeta) == 0);
    mu_assert("ERROR: Empty vlmeta returned names", blosc2_store_vlmeta_get_names(vlmeta, names) == 0);
    mu_assert("ERROR: NULL handle reported a length", blosc2_store_vlmeta_get_length(NULL) == 0);
    blosc2_store_vlmeta_free(NULL);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_inline(void) {
    uint8_t first[16], second[16], updated[32];
    s_fill_content(first, sizeof(first), 1);
    s_fill_content(second, sizeof(second), 2);
    memset(updated, 0xA5, sizeof(updated));
    updated[0] = 0;

    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    mu_assert("ERROR: Could not set the first entry",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"first", first,
                                      (int32_t)sizeof(first), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Wrong length after one entry", blosc2_store_vlmeta_get_length(vlmeta) == 1);
    mu_assert("ERROR: Could not set the second entry",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"second", second,
                                      (int32_t)sizeof(second), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Wrong length after two entries", blosc2_store_vlmeta_get_length(vlmeta) == 2);
    mu_assert("ERROR: First entry did not round-trip", s_check_get("first", first, sizeof(first)));
    mu_assert("ERROR: Second entry did not round-trip", s_check_get("second", second, sizeof(second)));

    mu_assert("ERROR: Could not update an inline entry",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"first", updated,
                                      (int32_t)sizeof(updated), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Update changed the length", blosc2_store_vlmeta_get_length(vlmeta) == 2);
    mu_assert("ERROR: Updated entry did not round-trip", s_check_get("first", updated, sizeof(updated)));
    mu_assert("ERROR: Update modified the sibling", s_check_get("second", second, sizeof(second)));

    mu_assert("ERROR: Could not delete the first entry",
              blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)"first") == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Delete did not shrink the length", blosc2_store_vlmeta_get_length(vlmeta) == 1);
    mu_assert("ERROR: Delete corrupted the shifted entry", s_check_get("second", second, sizeof(second)));
    mu_assert("ERROR: Could not delete the last entry",
              blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)"second") == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Delete did not empty the container", blosc2_store_vlmeta_get_length(vlmeta) == 0);
    mu_assert("ERROR: Deleting a missing entry succeeded",
              blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)"second") == BLOSC2_ERROR_NOT_FOUND);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_promote(void) {
    uint8_t contents[4][64];
    char* names[4];
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    for (int i = 0; i < 4; i++) {
        char name[8];
        s_fill_content(contents[i], sizeof(contents[i]), (uint32_t)i + 10);
        snprintf(name, sizeof(name), "k%d", i);
        mu_assert("ERROR: Could not set an entry",
                  blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)name, contents[i],
                                          (int32_t)sizeof(contents[i]), NULL) == BLOSC2_ERROR_SUCCESS);
        mu_assert("ERROR: Wrong length while filling the container",
                  blosc2_store_vlmeta_get_length(vlmeta) == (size_t)i + 1);
    }
    for (int i = 0; i < 4; i++) {
        char name[8];
        snprintf(name, sizeof(name), "k%d", i);
        mu_assert("ERROR: Promoted entry did not round-trip",
                  s_check_get(name, contents[i], sizeof(contents[i])));
    }

    uint8_t updated[40];
    s_fill_content(updated, sizeof(updated), 99);
    mu_assert("ERROR: Could not update a promoted entry",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"k1", updated,
                                      (int32_t)sizeof(updated), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Updating a promoted entry changed the length",
              blosc2_store_vlmeta_get_length(vlmeta) == 4);
    mu_assert("ERROR: Updated promoted entry did not round-trip",
              s_check_get("k1", updated, sizeof(updated)));

    mu_assert("ERROR: Could not delete a promoted entry",
              blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)"k2") == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Deleting a promoted entry did not shrink the length",
              blosc2_store_vlmeta_get_length(vlmeta) == 3);
    mu_assert("ERROR: Deleted promoted entry is still readable",
              !s_check_get("k2", contents[2], sizeof(contents[2])));
    mu_assert("ERROR: Delete corrupted another promoted entry",
              s_check_get("k3", contents[3], sizeof(contents[3])));

    mu_assert("ERROR: Wrong number of names",
              blosc2_store_vlmeta_get_names(vlmeta, names) == 3);
    mu_assert("ERROR: Missing promoted names",
              s_has_name(names, 3, "k0") && s_has_name(names, 3, "k1") &&
              s_has_name(names, 3, "k3"));
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_many(void) {
    enum { COUNT = 100, KEPT = COUNT / 2 };
    char* names[KEPT];
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    for (int i = 0; i < COUNT; i++) {
        char name[16];
        uint8_t content[8];
        snprintf(name, sizeof(name), "key%03d", i);
        s_fill_content(content, sizeof(content), (uint32_t)i);
        mu_assert("ERROR: Could not set a bulk entry",
                  blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)name, content,
                                          (int32_t)sizeof(content), NULL) == BLOSC2_ERROR_SUCCESS);
    }
    mu_assert("ERROR: Wrong length after bulk inserts",
              blosc2_store_vlmeta_get_length(vlmeta) == COUNT);
    for (int i = 0; i < COUNT; i += 2) {
        char name[16];
        snprintf(name, sizeof(name), "key%03d", i);
        mu_assert("ERROR: Could not delete a bulk entry",
                  blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)name) == BLOSC2_ERROR_SUCCESS);
    }
    mu_assert("ERROR: Wrong length after bulk deletes",
              blosc2_store_vlmeta_get_length(vlmeta) == KEPT);
    for (int i = 1; i < COUNT; i += 2) {
        char name[16];
        uint8_t expected[8];
        snprintf(name, sizeof(name), "key%03d", i);
        s_fill_content(expected, sizeof(expected), (uint32_t)i);
        mu_assert("ERROR: Surviving bulk entry did not round-trip",
                  s_check_get(name, expected, sizeof(expected)));
    }
    mu_assert("ERROR: Names do not match the surviving entries",
              blosc2_store_vlmeta_get_names(vlmeta, names) == KEPT);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_validation(void) {
    const char* boundary = "0123456789012345678901234567890";
    const char* too_long = "01234567890123456789012345678901";
    uint8_t content[4] = {1, 2, 3, 4};
    uint8_t* out = (uint8_t*)0x1;
    size_t out_len = (size_t)-1;

    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    mu_assert("ERROR: NULL handle accepted by set",
              blosc2_store_vlmeta_set(NULL, (const uint8_t*)"x", content, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted by set",
              blosc2_store_vlmeta_set(vlmeta, NULL, content, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL content accepted by set",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"x", NULL, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Empty content accepted by set",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"x", content, 0, NULL) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Oversized name accepted by set",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)too_long, content, 4, NULL) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Boundary-length name was rejected",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)boundary, content, 4, NULL) ==
              BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not delete the boundary-length name",
              blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)boundary) == BLOSC2_ERROR_SUCCESS);

    mu_assert("ERROR: Missing get succeeded",
              blosc2_store_vlmeta_get(vlmeta, (const uint8_t*)"missing", &out, &out_len) ==
              BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Failed get did not clear its outputs", out == NULL && out_len == 0);
    mu_assert("ERROR: NULL name accepted by get",
              blosc2_store_vlmeta_get(vlmeta, NULL, &out, &out_len) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL content accepted by get",
              blosc2_store_vlmeta_get(vlmeta, (const uint8_t*)"x", NULL, &out_len) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL length accepted by get",
              blosc2_store_vlmeta_get(vlmeta, (const uint8_t*)"x", &out, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL handle accepted by delete",
              blosc2_store_vlmeta_delete(NULL, (const uint8_t*)"x") == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted by delete",
              blosc2_store_vlmeta_delete(vlmeta, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Missing delete succeeded",
              blosc2_store_vlmeta_delete(vlmeta, (const uint8_t*)"missing") == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: NULL names array accepted",
              blosc2_store_vlmeta_get_names(vlmeta, NULL) == BLOSC2_ERROR_NULL_POINTER);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_compression(void) {
    blosc2_cparams cparams = blosc2_get_blosc2_cparams_defaults();
    uint8_t content[300];
    cparams.clevel = 1;
    cparams.typesize = 4;
    s_fill_content(content, sizeof(content), 42);

    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    mu_assert("ERROR: Could not set with explicit cparams",
              blosc2_store_vlmeta_set(vlmeta, (const uint8_t*)"typed", content,
                                      (int32_t)sizeof(content), &cparams) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Explicit cparams broke the round-trip",
              s_check_get("typed", content, sizeof(content)));
    return EXIT_SUCCESS;
}

static char* s_run_tests(void) {
    RUN_TEST(test_store_vlmeta_new);
    RUN_TEST(test_store_vlmeta_inline);
    RUN_TEST(test_store_vlmeta_promote);
    RUN_TEST(test_store_vlmeta_many);
    RUN_TEST(test_store_vlmeta_validation);
    RUN_TEST(test_store_vlmeta_compression);
    return EXIT_SUCCESS;
}

int main(void) {
    blosc2_init();
    char* result = s_run_tests();
    s_tear_down();
    if (result != NULL) printf("\n (%s)\n", result);
    else printf("\n ALL TESTS PASSED\n");
    printf("\tTests run: %d\n", tests_run);
    blosc2_destroy();
    return result != EXIT_SUCCESS;
}