/*
 * Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
 * License: BSD 3-Clause (see LICENSE.txt)
 */
#include "test_common.h"
#include <stores.h>
#include "blosc-private.h"
#include "frame.h"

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
static blosc2_schunk* source = NULL;
static blosc2_schunk* converted = NULL;
static blosc2_schunk* reopened = NULL;

static void s_tear_down(void) {
    blosc2_store_vlmeta_free(vlmeta);
    vlmeta = NULL;
    if (source != NULL) blosc2_schunk_free(source);
    if (converted != NULL) blosc2_schunk_free(converted);
    if (reopened != NULL) blosc2_schunk_free(reopened);
    source = converted = reopened = NULL;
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
    int32_t content_len = -1;
    int rc = blosc2_store_vlmeta_get(vlmeta, name, &content, &content_len);
    bool ok = rc == BLOSC2_ERROR_SUCCESS && (size_t)content_len == expected_size &&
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

static char* test_store_vlmeta_basic(void) {
    uint8_t first[16], second[16], updated[32];
    s_fill_content(first, sizeof(first), 1);
    s_fill_content(second, sizeof(second), 2);
    memset(updated, 0xA5, sizeof(updated));
    updated[0] = 0;

    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    mu_assert("ERROR: Could not add the first entry",
              blosc2_store_vlmeta_add(vlmeta, "first", first,
                                      (int32_t)sizeof(first), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Wrong length after one entry", blosc2_store_vlmeta_get_length(vlmeta) == 1);
    mu_assert("ERROR: Could not add the second entry",
              blosc2_store_vlmeta_add(vlmeta, "second", second,
                                      (int32_t)sizeof(second), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Wrong length after two entries", blosc2_store_vlmeta_get_length(vlmeta) == 2);
    mu_assert("ERROR: First entry did not round-trip", s_check_get("first", first, sizeof(first)));
    mu_assert("ERROR: Second entry did not round-trip", s_check_get("second", second, sizeof(second)));
    mu_assert("ERROR: Existing entry was not found",
              blosc2_store_vlmeta_exists(vlmeta, "first") == 0);
    mu_assert("ERROR: Missing entry was found",
              blosc2_store_vlmeta_exists(vlmeta, "missing") == BLOSC2_ERROR_NOT_FOUND);

    mu_assert("ERROR: Duplicate add succeeded",
              blosc2_store_vlmeta_add(vlmeta, "first", updated,
                                      (int32_t)sizeof(updated), NULL) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Duplicate add changed the length", blosc2_store_vlmeta_get_length(vlmeta) == 2);
    mu_assert("ERROR: Duplicate add modified the entry", s_check_get("first", first, sizeof(first)));

    mu_assert("ERROR: Could not update an entry",
              blosc2_store_vlmeta_update(vlmeta, "first", updated,
                                         (int32_t)sizeof(updated), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Update changed the length", blosc2_store_vlmeta_get_length(vlmeta) == 2);
    mu_assert("ERROR: Updated entry did not round-trip", s_check_get("first", updated, sizeof(updated)));
    mu_assert("ERROR: Update modified the sibling", s_check_get("second", second, sizeof(second)));

    mu_assert("ERROR: Could not delete the first entry",
              blosc2_store_vlmeta_delete(vlmeta, "first") == 1);
    mu_assert("ERROR: Delete did not shrink the length", blosc2_store_vlmeta_get_length(vlmeta) == 1);
    mu_assert("ERROR: Delete corrupted the remaining entry", s_check_get("second", second, sizeof(second)));
    mu_assert("ERROR: Could not delete the last entry",
              blosc2_store_vlmeta_delete(vlmeta, "second") == 0);
    mu_assert("ERROR: Delete did not empty the container", blosc2_store_vlmeta_get_length(vlmeta) == 0);
    mu_assert("ERROR: Deleting a missing entry succeeded",
              blosc2_store_vlmeta_delete(vlmeta, "second") == BLOSC2_ERROR_NOT_FOUND);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_small_set(void) {
    uint8_t contents[4][64];
    char* names[4];
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    for (int i = 0; i < 4; i++) {
        char name[8];
        s_fill_content(contents[i], sizeof(contents[i]), (uint32_t)i + 10);
        snprintf(name, sizeof(name), "k%d", i);
        mu_assert("ERROR: Could not add an entry",
                  blosc2_store_vlmeta_add(vlmeta, name, contents[i],
                                          (int32_t)sizeof(contents[i]), NULL) == BLOSC2_ERROR_SUCCESS);
        mu_assert("ERROR: Wrong length while filling the container",
                  blosc2_store_vlmeta_get_length(vlmeta) == (size_t)i + 1);
    }
    for (int i = 0; i < 4; i++) {
        char name[8];
        snprintf(name, sizeof(name), "k%d", i);
        mu_assert("ERROR: Entry did not round-trip",
                  s_check_get(name, contents[i], sizeof(contents[i])));
    }

    uint8_t updated[40];
    s_fill_content(updated, sizeof(updated), 99);
    mu_assert("ERROR: Could not update an entry",
              blosc2_store_vlmeta_update(vlmeta, "k1", updated,
                                         (int32_t)sizeof(updated), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Updating an entry changed the length",
              blosc2_store_vlmeta_get_length(vlmeta) == 4);
    mu_assert("ERROR: Updated entry did not round-trip",
              s_check_get("k1", updated, sizeof(updated)));

    mu_assert("ERROR: Could not delete an entry",
              blosc2_store_vlmeta_delete(vlmeta, "k2") == 3);
    mu_assert("ERROR: Deleting an entry did not shrink the length",
              blosc2_store_vlmeta_get_length(vlmeta) == 3);
    mu_assert("ERROR: Deleted entry is still readable",
              !s_check_get("k2", contents[2], sizeof(contents[2])));
    mu_assert("ERROR: Delete corrupted another entry",
              s_check_get("k3", contents[3], sizeof(contents[3])));

    mu_assert("ERROR: Wrong number of names",
              blosc2_store_vlmeta_get_names(vlmeta, names) == 3);
    mu_assert("ERROR: Missing names",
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
        mu_assert("ERROR: Could not add a bulk entry",
                  blosc2_store_vlmeta_add(vlmeta, name, content,
                                          (int32_t)sizeof(content), NULL) == BLOSC2_ERROR_SUCCESS);
    }
    mu_assert("ERROR: Wrong length after bulk inserts",
              blosc2_store_vlmeta_get_length(vlmeta) == COUNT);
    for (int i = 0; i < COUNT; i += 2) {
        char name[16];
        snprintf(name, sizeof(name), "key%03d", i);
        mu_assert("ERROR: Could not delete a bulk entry",
                  blosc2_store_vlmeta_delete(vlmeta, name) >= 0);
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
    int32_t out_len = -1;

    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    mu_assert("ERROR: NULL handle accepted by add",
              blosc2_store_vlmeta_add(NULL, "x", content, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted by add",
              blosc2_store_vlmeta_add(vlmeta, NULL, content, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL content accepted by add",
              blosc2_store_vlmeta_add(vlmeta, "x", NULL, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Empty content accepted by add",
              blosc2_store_vlmeta_add(vlmeta, "x", content, 0, NULL) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Empty name accepted by add",
              blosc2_store_vlmeta_add(vlmeta, "", content, 4, NULL) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Oversized name accepted by add",
              blosc2_store_vlmeta_add(vlmeta, too_long, content, 4, NULL) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Boundary-length name was rejected",
              blosc2_store_vlmeta_add(vlmeta, boundary, content, 4, NULL) ==
              BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Boundary-length name was not found",
              blosc2_store_vlmeta_exists(vlmeta, boundary) == 0);
    mu_assert("ERROR: Missing name was found",
              blosc2_store_vlmeta_exists(vlmeta, "missing") == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: NULL handle accepted by exists",
              blosc2_store_vlmeta_exists(NULL, "x") == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted by exists",
              blosc2_store_vlmeta_exists(vlmeta, NULL) == BLOSC2_ERROR_NULL_POINTER);

    mu_assert("ERROR: NULL handle accepted by update",
              blosc2_store_vlmeta_update(NULL, "x", content, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted by update",
              blosc2_store_vlmeta_update(vlmeta, NULL, content, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL content accepted by update",
              blosc2_store_vlmeta_update(vlmeta, "x", NULL, 4, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Empty content accepted by update",
              blosc2_store_vlmeta_update(vlmeta, "x", content, 0, NULL) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Updating a missing entry succeeded",
              blosc2_store_vlmeta_update(vlmeta, "x", content, 4, NULL) ==
              BLOSC2_ERROR_NOT_FOUND);

    mu_assert("ERROR: Could not delete the boundary-length name",
              blosc2_store_vlmeta_delete(vlmeta, boundary) == 0);

    mu_assert("ERROR: Missing get succeeded",
              blosc2_store_vlmeta_get(vlmeta, "missing", &out, &out_len) ==
              BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Failed get did not clear its outputs", out == NULL && out_len == 0);
    mu_assert("ERROR: NULL name accepted by get",
              blosc2_store_vlmeta_get(vlmeta, NULL, &out, &out_len) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL content accepted by get",
              blosc2_store_vlmeta_get(vlmeta, "x", NULL, &out_len) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL length accepted by get",
              blosc2_store_vlmeta_get(vlmeta, "x", &out, NULL) ==
              BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL handle accepted by delete",
              blosc2_store_vlmeta_delete(NULL, "x") == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: NULL name accepted by delete",
              blosc2_store_vlmeta_delete(vlmeta, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Missing delete succeeded",
              blosc2_store_vlmeta_delete(vlmeta, "missing") == BLOSC2_ERROR_NOT_FOUND);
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
    mu_assert("ERROR: Could not add with explicit cparams",
              blosc2_store_vlmeta_add(vlmeta, "typed", content,
                                      (int32_t)sizeof(content), &cparams) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Explicit cparams broke the round-trip",
              s_check_get("typed", content, sizeof(content)));
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_iterator(void) {
    enum { COUNT = 5 };
    uint8_t contents[COUNT][32];
    bool seen[COUNT] = {false};

    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create the vlmeta handle", vlmeta != NULL);
    blosc2_store_vlmeta_iter* iter = blosc2_store_vlmeta_iter_new(vlmeta);
    mu_assert("ERROR: Could not create an iterator for an empty handle", iter != NULL);
    mu_assert("ERROR: Empty iterator was positioned", !blosc2_store_vlmeta_iter_next(iter));
    mu_assert("ERROR: Empty iterator returned a key",
              blosc2_store_vlmeta_iter_get_key(iter) == NULL);
    blosc2_store_vlmeta_iter_free(iter);

    for (int i = 0; i < COUNT; i++) {
        char name[16];
        snprintf(name, sizeof(name), "iter%d", i);
        s_fill_content(contents[i], sizeof(contents[i]), (uint32_t)i + 50);
        mu_assert("ERROR: Could not add an iterated entry",
                  blosc2_store_vlmeta_add(vlmeta, name, contents[i],
                                          (int32_t)sizeof(contents[i]), NULL) == BLOSC2_ERROR_SUCCESS);
    }

    iter = blosc2_store_vlmeta_iter_new(vlmeta);
    mu_assert("ERROR: Could not create the iterator", iter != NULL);
    mu_assert("ERROR: Iterator returned a key before next()",
              blosc2_store_vlmeta_iter_get_key(iter) == NULL);

    int visited = 0;
    while (blosc2_store_vlmeta_iter_next(iter)) {
        const uint8_t* key = blosc2_store_vlmeta_iter_get_key(iter);
        mu_assert("ERROR: Iterator returned a NULL key", key != NULL);
        int index = -1;
        mu_assert("ERROR: Unexpected iterator key",
                  sscanf((const char*)key, "iter%d", &index) == 1 &&
                  index >= 0 && index < COUNT);
        mu_assert("ERROR: Iterator yielded a duplicate", !seen[index]);
        seen[index] = true;

        uint8_t* content = NULL;
        int32_t content_len = 0;
        mu_assert("ERROR: Could not read the iterated content",
                  blosc2_store_vlmeta_iter_get_contents(iter, &content, &content_len) ==
                  BLOSC2_ERROR_SUCCESS);
        mu_assert("ERROR: Iterated content differs",
                  (size_t)content_len == sizeof(contents[index]) &&
                  memcmp(content, contents[index], sizeof(contents[index])) == 0);
        free(content);
        visited++;
    }
    mu_assert("ERROR: Iterator did not visit all entries", visited == COUNT);
    for (int i = 0; i < COUNT; i++) {
        mu_assert("ERROR: Iterator left an entry unvisited", seen[i]);
    }

    mu_assert("ERROR: Exhausted iterator returned a key",
              blosc2_store_vlmeta_iter_get_key(iter) == NULL);
    uint8_t* stale = (uint8_t*)0x1;
    int32_t stale_len = -1;
    mu_assert("ERROR: Exhausted iterator returned content",
              blosc2_store_vlmeta_iter_get_contents(iter, &stale, &stale_len) ==
              BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Failed iterator get did not clear its outputs",
              stale == NULL && stale_len == 0);
    mu_assert("ERROR: Advancing an exhausted iterator succeeded",
              !blosc2_store_vlmeta_iter_next(iter));

    blosc2_store_vlmeta_iter_free(iter);
    blosc2_store_vlmeta_iter_free(NULL);
    mu_assert("ERROR: NULL iterator advanced", !blosc2_store_vlmeta_iter_next(NULL));
    mu_assert("ERROR: NULL iterator returned a key",
              blosc2_store_vlmeta_iter_get_key(NULL) == NULL);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_schunk_empty(void) {
    blosc2_schunk* out = (blosc2_schunk*)0x1;
    blosc2_store_vlmeta* meta = (blosc2_store_vlmeta*)0x1;
    mu_assert("ERROR: NULL metadata accepted by to_schunk",
              blosc2_store_vlmeta_to_schunk(NULL, &out) == BLOSC2_ERROR_NULL_POINTER && out == NULL);
    mu_assert("ERROR: NULL SChunk accepted by from_schunk",
              blosc2_store_vlmeta_from_schunk(NULL, &meta) == BLOSC2_ERROR_NULL_POINTER && meta == NULL);
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create empty conversion metadata", vlmeta != NULL);
    mu_assert("ERROR: NULL SChunk output accepted",
              blosc2_store_vlmeta_to_schunk(vlmeta, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Could not convert empty metadata",
              blosc2_store_vlmeta_to_schunk(vlmeta, &converted) == 0 && converted != NULL);
    mu_assert("ERROR: Empty conversion produced data or fixed metadata",
              converted->nchunks == 0 && converted->nbytes == 0 && converted->cbytes == 0 &&
              converted->nmetalayers == 0 && converted->nvlmetalayers == 0 &&
              converted->storage->contiguous && converted->storage->urlpath == NULL);
    mu_assert("ERROR: NULL metadata output accepted",
              blosc2_store_vlmeta_from_schunk(converted, NULL) == BLOSC2_ERROR_NULL_POINTER);
    uint8_t* frame = NULL;
    bool needs_free = false;
    int64_t frame_len = blosc2_schunk_to_buffer(converted, &frame, &needs_free);
    mu_assert("ERROR: Empty converted SChunk is not serializable", frame_len > 0);
    reopened = blosc2_schunk_from_buffer(frame, frame_len, true);
    if (needs_free) free(frame);
    mu_assert("ERROR: Empty converted frame cannot be opened", reopened != NULL);
    blosc2_store_vlmeta_free(vlmeta);
    vlmeta = NULL;
    mu_assert("ERROR: Empty SChunk conversion did not create an empty handle",
              blosc2_store_vlmeta_from_schunk(reopened, &vlmeta) == 0 && vlmeta != NULL &&
              blosc2_store_vlmeta_get_length(vlmeta) == 0);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_schunk_roundtrip(void) {
    const char* names[] = {"first", "0123456789012345678901234567890", "binary", "last"};
    uint8_t contents[4][512];
    for (int contiguous = 0; contiguous < 2; contiguous++) {
        blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
        storage.contiguous = contiguous != 0;
        source = blosc2_schunk_new(&storage);
        mu_assert("ERROR: Could not create conversion source", source != NULL);
        uint8_t fixed[] = {1, 0, 2};
        mu_assert("ERROR: Could not add fixed metadata to source",
                  blosc2_meta_add(source, "ignored", fixed, sizeof(fixed)) >= 0);
        mu_assert("ERROR: Could not add data to source",
                  blosc2_schunk_append_buffer(source, fixed, sizeof(fixed)) == 1);
        for (int i = 0; i < 4; i++) {
            s_fill_content(contents[i], sizeof(contents[i]), (uint32_t)i + 70);
            blosc2_cparams cp = blosc2_get_blosc2_cparams_defaults();
            cp.clevel = (uint8_t)(i * 3);
            cp.typesize = 1 << i;
            mu_assert("ERROR: Could not add source vlmetalayer",
                      blosc2_vlmeta_add(source, names[i], contents[i], sizeof(contents[i]), &cp) == i);
        }
        mu_assert("ERROR: Could not copy source metadata",
                  blosc2_store_vlmeta_from_schunk(source, &vlmeta) == 0);
        mu_assert("ERROR: Conversion included fixed metadata",
                  blosc2_store_vlmeta_get_length(vlmeta) == 4 &&
                  blosc2_store_vlmeta_exists(vlmeta, "ignored") == BLOSC2_ERROR_NOT_FOUND);
        mu_assert("ERROR: Could not convert metadata to SChunk",
                  blosc2_store_vlmeta_to_schunk(vlmeta, &converted) == 0);
        mu_assert("ERROR: Conversion copied source chunks or fixed metadata",
                  converted->nchunks == 0 && converted->nbytes == 0 && converted->cbytes == 0 &&
                  converted->nmetalayers == 0 && converted->nvlmetalayers == 4 &&
                  converted->storage->contiguous);
        for (int i = 0; i < 4; i++) {
            int index = blosc2_vlmeta_exists(converted, names[i]);
            mu_assert("ERROR: Converted metadata name is missing", index >= 0);
            const blosc2_metalayer* original = source->vlmetalayers[i];
            const blosc2_metalayer* copy = converted->vlmetalayers[index];
            mu_assert("ERROR: Conversion changed compressed bytes or borrowed source memory",
                      original->content_len == copy->content_len &&
                      original->content != copy->content && original->name != copy->name &&
                      memcmp(original->content, copy->content, (size_t)copy->content_len) == 0);
            mu_assert("ERROR: Converted logical content changed",
                      s_check_get(names[i], contents[i], sizeof(contents[i])));
        }
        uint8_t* frame = NULL;
        bool needs_free = false;
        int64_t frame_len = blosc2_schunk_to_buffer(converted, &frame, &needs_free);
        mu_assert("ERROR: Converted SChunk could not be serialized", frame_len > 0);
        reopened = blosc2_schunk_from_buffer(frame, frame_len, true);
        if (needs_free) free(frame);
        mu_assert("ERROR: Converted CFrame lost metadata",
                  reopened != NULL && reopened->nvlmetalayers == 4 && reopened->nchunks == 0);
        for (int i = 0; i < 4; i++) {
            int index = blosc2_vlmeta_exists(reopened, names[i]);
            mu_assert("ERROR: Persisted metadata name is missing", index >= 0);
            const blosc2_metalayer* original = source->vlmetalayers[i];
            const blosc2_metalayer* copy = reopened->vlmetalayers[index];
            mu_assert("ERROR: CFrame serialization changed compressed metadata",
                      original->content_len == copy->content_len &&
                      memcmp(original->content, copy->content, (size_t)copy->content_len) == 0);
        }
        /* Mutations in either source must not affect the converted copy. */
        uint8_t replacement[] = {99, 0, 42};
        mu_assert("ERROR: Could not mutate source SChunk",
                  blosc2_vlmeta_update(source, names[0], replacement, sizeof(replacement), NULL) >= 0);
        mu_assert("ERROR: Source mutation changed the metadata copy",
                  s_check_get(names[0], contents[0], sizeof(contents[0])));
        blosc2_schunk_free(source);
        source = NULL;
        mu_assert("ERROR: Could not mutate source metadata",
                  blosc2_store_vlmeta_update(vlmeta, names[0], replacement, sizeof(replacement), NULL) == 0);
        uint8_t* content = NULL;
        int32_t content_len = 0;
        mu_assert("ERROR: Metadata mutation changed the SChunk copy",
                  blosc2_vlmeta_get(converted, names[0], &content, &content_len) == 0 &&
                  content_len == sizeof(contents[0]) &&
                  memcmp(content, contents[0], sizeof(contents[0])) == 0);
        free(content);
        blosc2_schunk_free(converted);
        converted = NULL;
        mu_assert("ERROR: Destroying the converted SChunk invalidated metadata",
                  s_check_get(names[0], replacement, sizeof(replacement)));
        blosc2_store_vlmeta_free(vlmeta);
        vlmeta = NULL;
        mu_assert("ERROR: Could not import persisted metadata",
                  blosc2_store_vlmeta_from_schunk(reopened, &vlmeta) == 0);
        blosc2_schunk_free(reopened);
        reopened = NULL;
        for (int i = 0; i < 4; i++) {
            mu_assert("ERROR: Imported metadata borrowed memory from its CFrame",
                      s_check_get(names[i], contents[i], sizeof(contents[i])));
        }
        blosc2_store_vlmeta_free(vlmeta);
        vlmeta = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_schunk_invalid(void) {
    /* A synthetic cached list lets us test malformed entries without making
     * the SChunk destructor own any deliberately invalid pointers/counts. */
    blosc2_schunk fixture = {0};
    blosc2_store_vlmeta* output = (blosc2_store_vlmeta*)0x1;
    fixture.nvlmetalayers = -1;
    mu_assert("ERROR: Negative vlmetalayer count accepted",
              blosc2_store_vlmeta_from_schunk(&fixture, &output) == BLOSC2_ERROR_DATA && output == NULL);
    fixture.nvlmetalayers = BLOSC2_MAX_VLMETALAYERS + 1;
    mu_assert("ERROR: Excessive vlmetalayer count accepted",
              blosc2_store_vlmeta_from_schunk(&fixture, &output) == BLOSC2_ERROR_DATA && output == NULL);
    uint8_t input[] = {1, 0, 2, 255};
    uint8_t compressed[sizeof(input) + BLOSC2_MAX_OVERHEAD];
    int cbytes = blosc2_compress(5, 0, 1, input, sizeof(input), compressed, sizeof(compressed));
    mu_assert("ERROR: Could not compress validation fixture", cbytes > 0);
    blosc2_metalayer first = {.name = "first", .content = compressed, .content_len = cbytes};
    blosc2_metalayer second = {.name = "second", .content = compressed, .content_len = cbytes};
    fixture.nvlmetalayers = 2;
    fixture.vlmetalayers[0] = &first;
    fixture.vlmetalayers[1] = &second;
    /* Each failure occurs after copying the first valid entry. */
    for (int kind = 0; kind < 10; kind++) {
        second = (blosc2_metalayer){.name = "second", .content = compressed, .content_len = cbytes};
        fixture.vlmetalayers[1] = &second;
        switch (kind) {
            case 0: fixture.vlmetalayers[1] = NULL; break;
            case 1: second.name = NULL; break;
            case 2: second.name = ""; break;
            case 3: second.name = "01234567890123456789012345678901"; break;
            case 4: second.name = "first"; break;
            case 5: second.content = NULL; break;
            case 6: second.content_len = -1; break;
            case 7: second.content_len = 0; break;
            case 8: second.content_len = 1; break;
            case 9: second.content_len = cbytes - 1; break;
        }
        output = (blosc2_store_vlmeta*)0x1;
        mu_assert("ERROR: Invalid SChunk metadata accepted or output not cleared",
                  blosc2_store_vlmeta_from_schunk(&fixture, &output) == BLOSC2_ERROR_DATA &&
                  output == NULL);
        mu_assert("ERROR: Failed conversion modified source metadata",
                  fixture.nvlmetalayers == 2 && fixture.vlmetalayers[0] == &first &&
                  first.content == compressed && first.content_len == cbytes);
    }
    uint8_t empty[BLOSC2_MAX_OVERHEAD];
    int empty_len = blosc2_compress(5, 0, 1, input, 0, empty, sizeof(empty));
    mu_assert("ERROR: Could not create empty-content SChunk fixture", empty_len > 0);
    second = (blosc2_metalayer){.name = "second", .content = empty, .content_len = empty_len};
    fixture.vlmetalayers[1] = &second;
    mu_assert("ERROR: Empty logical content accepted by conversion",
              blosc2_store_vlmeta_from_schunk(&fixture, &output) == BLOSC2_ERROR_DATA && output == NULL);
    second = (blosc2_metalayer){.name = "second", .content = compressed, .content_len = cbytes};
    mu_assert("ERROR: Failed conversion prevented a subsequent valid conversion",
              blosc2_store_vlmeta_from_schunk(&fixture, &vlmeta) == 0 &&
              blosc2_store_vlmeta_get_length(vlmeta) == 2 &&
              s_check_get("first", input, sizeof(input)) && s_check_get("second", input, sizeof(input)));
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_schunk_limit(void) {
    uint8_t content[] = {1, 0, 255};
    blosc2_cparams cp = blosc2_get_blosc2_cparams_defaults();
    cp.clevel = 0;
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create limit metadata", vlmeta != NULL);
    for (int i = 0; i < BLOSC2_MAX_VLMETALAYERS; i++) {
        /* Short, unique printable names keep even 8192 entries within the
         * frame's uint16-sized name/offset index. */
        char name[3] = {(char)('!' + i), 0, 0};
        if (i >= 90) {
            name[0] = (char)('!' + (i - 90) / 90);
            name[1] = (char)('!' + (i - 90) % 90);
        }
        mu_assert("ERROR: Could not fill metadata up to the SChunk limit",
                  blosc2_store_vlmeta_add(vlmeta, name, content, sizeof(content), &cp) == 0);
    }
    mu_assert("ERROR: Could not convert the maximum vlmetalayer count",
              blosc2_store_vlmeta_to_schunk(vlmeta, &converted) == 0 &&
              converted->nvlmetalayers == BLOSC2_MAX_VLMETALAYERS);
    int64_t tick = converted->change_tick;
    mu_assert("ERROR: Full SChunk accepted an additional vlmetalayer",
              blosc2_vlmeta_add(converted, "overflow", content, sizeof(content), &cp) ==
                  BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Rejected SChunk add changed metadata state",
              converted->nvlmetalayers == BLOSC2_MAX_VLMETALAYERS && converted->change_tick == tick &&
              blosc2_vlmeta_exists(converted, "overflow") == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Full SChunk cannot update an existing vlmetalayer",
              blosc2_vlmeta_update(converted, "!", content, sizeof(content), &cp) >= 0);
    blosc2_store_vlmeta_free(vlmeta);
    vlmeta = NULL;
    uint8_t* frame = NULL;
    bool needs_free = false;
    int64_t frame_len = blosc2_schunk_to_buffer(converted, &frame, &needs_free);
    mu_assert("ERROR: Maximum-size metadata SChunk is not serializable", frame_len > 0);
    reopened = blosc2_schunk_from_buffer(frame, frame_len, true);
    if (needs_free) free(frame);
    mu_assert("ERROR: Could not reopen maximum-size metadata",
              reopened != NULL && reopened->nvlmetalayers == BLOSC2_MAX_VLMETALAYERS);
    mu_assert("ERROR: Could not import maximum-size metadata",
              blosc2_store_vlmeta_from_schunk(reopened, &vlmeta) == 0 &&
              blosc2_store_vlmeta_get_length(vlmeta) == BLOSC2_MAX_VLMETALAYERS);
    mu_assert("ERROR: Imported metadata accepted too many entries",
              blosc2_store_vlmeta_add(vlmeta, "overflow", content, sizeof(content), NULL) ==
                  BLOSC2_ERROR_INVALID_PARAM);
    for (int i = 0; i < BLOSC2_MAX_VLMETALAYERS; i++) {
        char name[3] = {(char)('!' + i), 0, 0};
        if (i >= 90) {
            name[0] = (char)('!' + (i - 90) / 90);
            name[1] = (char)('!' + (i - 90) % 90);
        }
        mu_assert("ERROR: Maximum-size conversion lost an entry",
                  s_check_get(name, content, sizeof(content)));
    }
    mu_assert("ERROR: Could not delete a vlmetalayer from a full SChunk",
              blosc2_vlmeta_delete(converted, "!") >= 0);
    mu_assert("ERROR: Could not reuse a freed vlmetalayer slot",
              blosc2_vlmeta_add(converted, "overflow", content, sizeof(content), &cp) >= 0 &&
              converted->nvlmetalayers == BLOSC2_MAX_VLMETALAYERS);
    s_tear_down();

    /* With maximum-length names, the index limit is reached before the count
     * limit. The last fitting index succeeds; one more name must fail cleanly. */
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create index-limit metadata", vlmeta != NULL);
    int count = (UINT16_MAX - 6) / (BLOSC2_METALAYER_NAME_MAXLEN + 6);
    for (int i = 0; i < count; i++) {
        char name[BLOSC2_METALAYER_NAME_MAXLEN + 1];
        snprintf(name, sizeof(name), "%031d", i);
        mu_assert("ERROR: Could not fill metadata up to the frame index limit",
                  blosc2_store_vlmeta_add(vlmeta, name, content, sizeof(content), &cp) == 0);
    }
    mu_assert("ERROR: Fitting metadata index was rejected",
              blosc2_store_vlmeta_to_schunk(vlmeta, &converted) == 0 &&
              converted->nvlmetalayers == count);
    char name[BLOSC2_METALAYER_NAME_MAXLEN + 1];
    snprintf(name, sizeof(name), "%031d", count);
    tick = converted->change_tick;
    mu_assert("ERROR: Public SChunk add ignored the frame index limit",
              blosc2_vlmeta_add(converted, name, content, sizeof(content), &cp) ==
                  BLOSC2_ERROR_INVALID_PARAM &&
              converted->nvlmetalayers == count && converted->change_tick == tick);
    mu_assert("ERROR: Failed SChunk add retained an overflowing entry",
              blosc2_vlmeta_exists(converted, name) == BLOSC2_ERROR_NOT_FOUND);
    uint8_t* unchanged_frame = NULL;
    bool unchanged_needs_free = false;
    int64_t unchanged_len = blosc2_schunk_to_buffer(converted, &unchanged_frame, &unchanged_needs_free);
    mu_assert("ERROR: Failed SChunk add left an unserializable frame", unchanged_len > 0);
    reopened = blosc2_schunk_from_buffer(unchanged_frame, unchanged_len, true);
    if (unchanged_needs_free) free(unchanged_frame);
    mu_assert("ERROR: Failed SChunk add corrupted the existing frame",
              reopened != NULL && reopened->nvlmetalayers == count);
    blosc2_schunk_free(converted);
    converted = NULL;
    mu_assert("ERROR: Could not add overflowing index entry",
              blosc2_store_vlmeta_add(vlmeta, name, content, sizeof(content), &cp) == 0);
    blosc2_schunk* output = (blosc2_schunk*)0x1;
    mu_assert("ERROR: Oversized metadata index accepted or output not cleared",
              blosc2_store_vlmeta_to_schunk(vlmeta, &output) == BLOSC2_ERROR_INVALID_PARAM &&
              output == NULL && blosc2_store_vlmeta_get_length(vlmeta) == (size_t)count + 1);
    mu_assert("ERROR: Failed conversion modified source metadata",
              s_check_get(name, content, sizeof(content)));
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_schunk_reserved(void) {
    uint8_t content[] = {42, 0, 255};
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create reserved-name metadata", vlmeta != NULL);
    mu_assert("ERROR: Standalone metadata incorrectly reserves SChunk names",
              blosc2_store_vlmeta_add(vlmeta, "b2crypto", content, sizeof(content), NULL) == 0);
    mu_assert("ERROR: Could not add ordinary sibling",
              blosc2_store_vlmeta_add(vlmeta, "ordinary", content, sizeof(content), NULL) == 0);
    blosc2_schunk* output = (blosc2_schunk*)0x1;
    mu_assert("ERROR: Conversion bypassed SChunk reserved-name policy",
              blosc2_store_vlmeta_to_schunk(vlmeta, &output) == BLOSC2_ERROR_INVALID_PARAM &&
              output == NULL && blosc2_store_vlmeta_get_length(vlmeta) == 2 &&
              s_check_get("b2crypto", content, sizeof(content)));
    mu_assert("ERROR: Could not remove reserved entry",
              blosc2_store_vlmeta_delete(vlmeta, "b2crypto") == 1);
    mu_assert("ERROR: Reserved prefix incorrectly rejected",
              blosc2_store_vlmeta_add(vlmeta, "b2crypto.user", content, sizeof(content), NULL) == 0 &&
              blosc2_store_vlmeta_to_schunk(vlmeta, &converted) == 0);

    blosc2_metalayer* entry = converted->vlmetalayers[1];
    char* original_name = entry->name;
    entry->name = "b2crypto";
    blosc2_store_vlmeta* imported = (blosc2_store_vlmeta*)0x1;
    int rc = blosc2_store_vlmeta_from_schunk(converted, &imported);
    entry->name = original_name;  /* Restore ownership even if the assertion fails. */
    mu_assert("ERROR: Reserved SChunk vlmetalayer was imported",
              rc == BLOSC2_ERROR_DATA && imported == NULL && converted->nvlmetalayers == 2);
    mu_assert("ERROR: Reserved-name failure prevented later conversion",
              blosc2_store_vlmeta_from_schunk(converted, &imported) == 0 &&
              blosc2_store_vlmeta_get_length(imported) == 2);
    blosc2_store_vlmeta_free(imported);

    blosc2_schunk invalid = {0};
    invalid.nvlmetalayers = -1;
    mu_assert("ERROR: SChunk add accepted a negative metadata count",
              blosc2_vlmeta_add(&invalid, "x", content, sizeof(content), NULL) ==
                  BLOSC2_ERROR_INVALID_PARAM && invalid.nvlmetalayers == -1);
    invalid.nvlmetalayers = BLOSC2_MAX_VLMETALAYERS + 1;
    mu_assert("ERROR: SChunk add used an out-of-range metadata count",
              blosc2_vlmeta_add(&invalid, "x", content, sizeof(content), NULL) ==
                  BLOSC2_ERROR_INVALID_PARAM &&
              invalid.nvlmetalayers == BLOSC2_MAX_VLMETALAYERS + 1);
    return EXIT_SUCCESS;
}

static char* test_store_vlmeta_frame_validation(void) {
    uint8_t content[] = {42, 0, 1};
    vlmeta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create frame validation metadata", vlmeta != NULL);
    mu_assert("ERROR: Could not create frame validation SChunk",
              blosc2_store_vlmeta_add(vlmeta, "x", content, sizeof(content), NULL) == 0 &&
              blosc2_store_vlmeta_to_schunk(vlmeta, &converted) == 0);
    uint8_t* frame = NULL;
    bool needs_free = false;
    int64_t frame_len = blosc2_schunk_to_buffer(converted, &frame, &needs_free);
    mu_assert("ERROR: Could not serialize frame validation fixture", frame_len > 0 && !needs_free);
    uint8_t* snapshot = malloc((size_t)frame_len);
    mu_assert("ERROR: Could not allocate frame validation snapshot", snapshot != NULL);
    memcpy(snapshot, frame, (size_t)frame_len);
    blosc2_metalayer* entry = converted->vlmetalayers[0];
    blosc2_metalayer original = *entry;
    for (int kind = 0; kind < 6; kind++) {
        switch (kind) {
            case 0: entry->content_len = INT32_MAX; break;  /* No huge allocation or content read. */
            case 1: entry->content_len = -1; break;
            case 2: entry->content = NULL; break;
            case 3: entry->name = NULL; break;
            case 4: entry->name = "01234567890123456789012345678901"; break;
            case 5: converted->vlmetalayers[0] = NULL; break;
        }
        int rc = frame_update_trailer((blosc2_frame_s*)converted->frame, converted);
        *entry = original;
        converted->vlmetalayers[0] = entry;
        mu_assert("ERROR: Frame writer accepted invalid metadata", rc == BLOSC2_ERROR_INVALID_PARAM);
        uint8_t* after = NULL;
        bool after_needs_free = false;
        int64_t after_len = blosc2_schunk_to_buffer(converted, &after, &after_needs_free);
        mu_assert("ERROR: Failed trailer validation modified the frame",
                  after_len == frame_len && !after_needs_free &&
                  memcmp(after, snapshot, (size_t)frame_len) == 0);
    }
    free(snapshot);
    mu_assert("ERROR: Valid metadata cannot flush after rejected input",
              vlmetalayer_flush(converted) >= 0);
    return EXIT_SUCCESS;
}

static char* s_run_tests(void) {
    RUN_TEST(test_store_vlmeta_new);
    RUN_TEST(test_store_vlmeta_basic);
    RUN_TEST(test_store_vlmeta_small_set);
    RUN_TEST(test_store_vlmeta_many);
    RUN_TEST(test_store_vlmeta_validation);
    RUN_TEST(test_store_vlmeta_compression);
    RUN_TEST(test_store_vlmeta_iterator);
    RUN_TEST(test_store_vlmeta_schunk_empty);
    RUN_TEST(test_store_vlmeta_schunk_roundtrip);
    RUN_TEST(test_store_vlmeta_schunk_invalid);
    RUN_TEST(test_store_vlmeta_schunk_limit);
    RUN_TEST(test_store_vlmeta_schunk_reserved);
    RUN_TEST(test_store_vlmeta_frame_validation);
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
