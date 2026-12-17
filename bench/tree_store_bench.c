/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.

  Benchmark for TreeStore functionality
**********************************************************************/

#include <blosc2.h>
#include <stores.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utils/filesystem.h>

#define KEYS_LENGTH 1000
#define VALUE_SIZE (64 * 1024)
#define OPEN_REPEATS 5

#define PRINT_RESULT(label, totaltime) printf("[%s]: %.9f s\n", (const char*)label, totaltime)
#define PRINT_LABEL(label) printf("[%s]\n", label)

/* Preserve per-scenario frames in optimized profiling builds. */
#if defined(_MSC_VER)
#define BENCH_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define BENCH_NOINLINE __attribute__((noinline))
#else
#define BENCH_NOINLINE
#endif

/* == Static vars == */
static blosc2_tree_store* tstore = NULL;
static const uint8_t archive_path[] = "archive.b2z";
static const uint8_t dir_path[] = "dir.b2d";
static blosc2_schunk* schunks[KEYS_LENGTH] = {0};
static uint8_t keys[KEYS_LENGTH][64];
static size_t read_order[KEYS_LENGTH];
static char* bench_directory = NULL;
static char* archive_urlpath = NULL;
static char* dir_urlpath = NULL;
/* == END Static vars == */

static void s_end_bench(void) {
    blosc2_tree_store_free(tstore);
    tstore = NULL;
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        if (schunks[i] != NULL) blosc2_schunk_free(schunks[i]);
        schunks[i] = NULL;
    }
    if (bench_directory != NULL) (void)fs_remove_dir_recursive(bench_directory);
    free(archive_urlpath);
    free(dir_urlpath);
    free(bench_directory);
}

static int s_init_bench(void) {
    int rc = fs_create_tmp_dir(&bench_directory);
    if (rc < 0) return rc;
    rc = fs_path_join(bench_directory, (const char*)archive_path, &archive_urlpath);
    if (rc < 0) return rc;
    rc = fs_path_join(bench_directory, (const char*)dir_path, &dir_urlpath);
    if (rc < 0) return rc;

    blosc2_cparams cparams = blosc2_get_blosc2_cparams_defaults();
    cparams.typesize = 1;
    cparams.nthreads = 1;
    blosc2_dparams dparams = blosc2_get_blosc2_dparams_defaults();
    dparams.nthreads = 1;
    blosc2_storage storage = {.contiguous = true, .cparams = &cparams, .dparams = &dparams};
    uint8_t data[VALUE_SIZE];
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        snprintf((char*)keys[i], sizeof(keys[i]), "/group%02u/sub%02u/data%02u",
                 (unsigned)(i / 100), (unsigned)((i / 10) % 10), (unsigned)(i % 10));
        for (size_t j = 0; j < sizeof(data); j++) data[j] = (uint8_t)(i + j);
        schunks[i] = blosc2_schunk_new(&storage);
        if (schunks[i] == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
        int64_t chunks = blosc2_schunk_append_buffer(schunks[i], data, sizeof(data));
        if (chunks < 0) return (int)chunks;
        read_order[i] = i;
    }
    /* Fixed-seed Fisher-Yates: identical read order on every platform/run. */
    uint32_t state = 12345;
    for (size_t i = KEYS_LENGTH - 1; i > 0; i--) {
        state = state * UINT32_C(1664525) + UINT32_C(1013904223);
        size_t j = state % (i + 1);
        size_t tmp = read_order[i];
        read_order[i] = read_order[j];
        read_order[j] = tmp;
    }
    return BLOSC2_ERROR_SUCCESS;
}

static int s_set_pairs(void) {
    for (size_t i = 0; i < KEYS_LENGTH; i++) {
        blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[i]};
        int rc = blosc2_tree_store_set(tstore, keys[i], &value);
        if (rc < 0) return rc;
    }
    return BLOSC2_ERROR_SUCCESS;
}

/* Measures get + one-byte read + value release, consistently for all backends. */
static int s_get_pairs(void) {
    for (size_t n = 0; n < KEYS_LENGTH; n++) {
        size_t i = read_order[n];
        blosc2_store_value value = {0};
        int rc = blosc2_tree_store_get(tstore, keys[i], &value);
        if (rc < 0) return rc;
        uint8_t byte = 0;
        rc = blosc2_schunk_get_slice_buffer(value.schunk, 0, 1, &byte);
        blosc2_store_value_free(&value);
        if (rc < 0) return rc;
        if (byte != (uint8_t)i) return BLOSC2_ERROR_FAILURE;
    }
    return BLOSC2_ERROR_SUCCESS;
}

static int s_close_store(const char* label) {
    blosc_timestamp_t start, end;
    blosc_set_timestamp(&start);
    int rc = blosc2_tree_store_close(tstore);
    blosc_set_timestamp(&end);
    if (rc == 0) PRINT_RESULT(label, blosc_elapsed_secs(start, end));
    blosc2_tree_store_free(tstore);
    tstore = NULL;
    return rc;
}

static int s_bench_set_memory(void) {
    int rc = blosc2_tree_store_new(&tstore, NULL, NULL, -1);
    if (rc < 0) return rc;
    blosc_timestamp_t start, end;
    blosc_set_timestamp(&start);
    rc = s_set_pairs();
    blosc_set_timestamp(&end);
    if (rc < 0) return rc;
    PRINT_RESULT("Memory set (s/key)", blosc_elapsed_secs(start, end) / KEYS_LENGTH);
    return s_close_store("Memory close (s/store)");
}

static int s_bench_get_memory(void) {
    int rc = blosc2_tree_store_new(&tstore, NULL, NULL, -1);
    if (rc < 0) return rc;
    rc = s_set_pairs();
    if (rc < 0) return rc;
    blosc_timestamp_t start, end;
    blosc_set_timestamp(&start);
    rc = s_get_pairs();
    blosc_set_timestamp(&end);
    if (rc < 0) return rc;
    PRINT_RESULT("Memory get/read/free (s/key)", blosc_elapsed_secs(start, end) / KEYS_LENGTH);
    return s_close_store("Memory close after get (s/store)");
}

/* These paths are private to the directory created by s_init_bench(). */
static int s_remove_disk_store(const char* path) {
    if (strcmp(path, dir_urlpath) == 0) return fs_remove_dir_recursive(path);
    return remove(path) == 0 ? BLOSC2_ERROR_SUCCESS : BLOSC2_ERROR_FILE_REMOVE;
}

/* Fixture creation is deliberately separate from every timed benchmark. */
static BENCH_NOINLINE int s_prepare_disk_store(const char* path) {
    int rc = blosc2_tree_store_open(&tstore, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_WRONLY);
    if (rc < 0) return rc;
    rc = blosc2_tree_store_set_threshold(tstore, -1);
    if (rc == 0) rc = s_set_pairs();
    if (rc == 0) rc = blosc2_tree_store_close(tstore);
    blosc2_tree_store_free(tstore);
    tstore = NULL;
    return rc;
}

static int s_bench_set_disk(const char* path, const char* backend) {
    int rc = blosc2_tree_store_open(&tstore, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_WRONLY);
    if (rc < 0) return rc;
    rc = blosc2_tree_store_set_threshold(tstore, -1);
    if (rc < 0) return rc;
    blosc_timestamp_t start, end;
    blosc_set_timestamp(&start);
    rc = s_set_pairs();
    blosc_set_timestamp(&end);
    if (rc < 0) return rc;
    char label[96];
    snprintf(label, sizeof(label), "%s set (s/key)", backend);
    PRINT_RESULT(label, blosc_elapsed_secs(start, end) / KEYS_LENGTH);
    snprintf(label, sizeof(label), "%s close after set (s/store)", backend);
    rc = s_close_store(label);
    if (rc < 0) return rc;
    return s_remove_disk_store(path);
}

/* Volatile results prevent sibling-call optimization from removing these frames. */
static BENCH_NOINLINE int s_bench_set_b2d(void) {
    volatile int rc = s_bench_set_disk(dir_urlpath, "B2D");
    return rc;
}

static BENCH_NOINLINE int s_bench_set_b2z(void) {
    volatile int rc = s_bench_set_disk(archive_urlpath, "B2Z");
    return rc;
}

static int s_bench_get_disk(const char* path, const char* backend) {
    int rc = s_prepare_disk_store(path);
    if (rc < 0) return rc;
    const blosc2_store_open_mode modes[] = {BLOSC2_STORE_OPEN_MODE_RDONLY, BLOSC2_STORE_OPEN_MODE_RDWR};
    for (size_t m = 0; m < 2; m++) {
        rc = blosc2_tree_store_open(&tstore, (const uint8_t*)path, modes[m]);
        if (rc < 0) return rc;
        blosc_timestamp_t start, end;
        blosc_set_timestamp(&start);
        rc = s_get_pairs();
        blosc_set_timestamp(&end);
        if (rc < 0) return rc;
        char label[96];
        snprintf(label, sizeof(label), "%s get/read/free %s (s/key)", backend, m ? "RDWR" : "RDONLY");
        PRINT_RESULT(label, blosc_elapsed_secs(start, end) / KEYS_LENGTH);
        snprintf(label, sizeof(label), "%s close after get %s (s/store)", backend, m ? "RDWR" : "RDONLY");
        rc = s_close_store(label);
        if (rc < 0) return rc;
    }
    return s_remove_disk_store(path);
}

static BENCH_NOINLINE int s_bench_get_b2d(void) {
    volatile int rc = s_bench_get_disk(dir_urlpath, "B2D");
    return rc;
}

static BENCH_NOINLINE int s_bench_get_b2z(void) {
    volatile int rc = s_bench_get_disk(archive_urlpath, "B2Z");
    return rc;
}

static int s_bench_open(const char* path, const char* backend, blosc2_store_open_mode mode) {
    int rc = s_prepare_disk_store(path);
    if (rc < 0) return rc;
    double open_time = 0, close_time = 0;
    for (size_t i = 0; i < OPEN_REPEATS; i++) {
        blosc_timestamp_t start, end;
        blosc_set_timestamp(&start);
        rc = blosc2_tree_store_open(&tstore, (const uint8_t*)path, mode);
        blosc_set_timestamp(&end);
        if (rc < 0) return rc;
        open_time += blosc_elapsed_secs(start, end);
        if (blosc2_tree_store_get_length(tstore) != KEYS_LENGTH) return BLOSC2_ERROR_FAILURE;
        blosc_set_timestamp(&start);
        rc = blosc2_tree_store_close(tstore);
        blosc_set_timestamp(&end);
        if (rc < 0) return rc;
        close_time += blosc_elapsed_secs(start, end);
        blosc2_tree_store_free(tstore);
        tstore = NULL;
    }
    char label[96];
    const char* mode_name = mode == BLOSC2_STORE_OPEN_MODE_RDONLY ? "RDONLY" : "RDWR";
    snprintf(label, sizeof(label), "%s open %s (s/store)", backend, mode_name);
    PRINT_RESULT(label, open_time / OPEN_REPEATS);
    snprintf(label, sizeof(label), "%s close %s (s/store)", backend, mode_name);
    PRINT_RESULT(label, close_time / OPEN_REPEATS);
    return s_remove_disk_store(path);
}

// This also tests close
static BENCH_NOINLINE int s_bench_open_b2d_rdonly(void) {
    volatile int rc = s_bench_open(dir_urlpath, "B2D", BLOSC2_STORE_OPEN_MODE_RDONLY);
    return rc;
}

static BENCH_NOINLINE int s_bench_open_b2z_rdonly(void) {
    volatile int rc = s_bench_open(archive_urlpath, "B2Z", BLOSC2_STORE_OPEN_MODE_RDONLY);
    return rc;
}

// This also tests close
static BENCH_NOINLINE int s_bench_open_b2d_rdwr(void) {
    volatile int rc = s_bench_open(dir_urlpath, "B2D", BLOSC2_STORE_OPEN_MODE_RDWR);
    return rc;
}

static BENCH_NOINLINE int s_bench_open_b2z_rdwr(void) {
    volatile int rc = s_bench_open(archive_urlpath, "B2Z", BLOSC2_STORE_OPEN_MODE_RDWR);
    return rc;
}

#define RUN_BENCH(function) do { \
    rc = function(); \
    if (rc < 0) { fprintf(stderr, "ERROR: %s failed (%d)\n", #function, rc); goto cleanup; } \
} while (0)

int main(void) {
    blosc2_init();
    int rc = s_init_bench();
    if (rc < 0) goto cleanup;
    PRINT_LABEL("Bench start");
    printf("Keys: %d (10 groups x 10 subgroups x 10 leaves), bytes/value: %d\n",
           KEYS_LENGTH, VALUE_SIZE);
    printf("Ordered insertion; fixed-seed shuffled reads; disk embedding disabled.\n");
    printf("Open/close averages: %d sequential runs; filesystem cache is not cleared.\n", OPEN_REPEATS);

    RUN_BENCH(s_bench_set_memory);
    RUN_BENCH(s_bench_get_memory);
    RUN_BENCH(s_bench_set_b2d);
    RUN_BENCH(s_bench_set_b2z);
    RUN_BENCH(s_bench_get_b2d);
    RUN_BENCH(s_bench_get_b2z);
    RUN_BENCH(s_bench_open_b2d_rdonly);
    RUN_BENCH(s_bench_open_b2z_rdonly);
    RUN_BENCH(s_bench_open_b2d_rdwr);
    RUN_BENCH(s_bench_open_b2z_rdwr);

    PRINT_LABEL("End bench");
cleanup:
    if (rc < 0) fprintf(stderr, "ERROR: Benchmark aborted (%d)\n", rc);
    s_end_bench();
    blosc2_destroy();
    return rc < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
