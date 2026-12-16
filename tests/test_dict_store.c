/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)
*/

#include "context.h"
#include "test_common.h"
#include <blosc2.h>
#include <stores.h>
#include "dict-store/dict-store-private.h"

#include <errno.h>
#include <sys/stat.h>

#include "utils/filesystem.h"
#include "utils/key.h"
#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#endif

int tests_run = 0;

#define SCHUNKS_SIZE 40

#define RUN_TEST(func) \
    do { \
        mu_run_test(func); \
        s_teardown(); \
        printf("FINISHED TEST: '" #func "'\n"); \
    } while(0);

static blosc2_dict_store *ds = NULL;

/* Temporary directory used by the store metadata tests. */
static char* vlmeta_dir = NULL;

static blosc2_cparams cparams;
static blosc2_dparams dparams;
static blosc2_io io;
static blosc2_storage b2_storage = {0};

static blosc2_schunk* b2_schunks[SCHUNKS_SIZE];

/* By default, files created by a test are removed in the teardown. Tests that
   need to preserve an archive for the next test set this flag to true. */
static bool keep_file = false;

static const char* paths[SCHUNKS_SIZE] = {
    "archive/one/data0",
    "archive/raw/data1",
    "archive/raw/data2",
    "archive/processed/chunk0",
    "archive/processed/chunk1",
    "archive/processed/chunk2",
    "archive/public/arr0",
    "archive/public/arr1",
    "archive/public/arr3",
    "archive/extra",
    "archive_new/one/data0",
    "archive_new/raw/data1",
    "archive_new/raw/data2",
    "archive_new/processed/chunk0",
    "archive_new/processed/chunk1",
    "archive_new/processed/chunk2",
    "archive_new/public/arr0",
    "archive_new/public/arr1",
    "archive_new/public/arr3",
    "archive_new/extra",
    "archive_third/one/data0",
    "archive_third/raw/data1",
    "archive_third/raw/data2",
    "archive_third/processed/chunk0",
    "archive_third/processed/chunk1",
    "archive_third/processed/chunk2",
    "archive_third/public/arr0",
    "archive_third/public/arr1",
    "archive_third/public/arr3",
    "archive_third/extra",
    "archive_fourth/one/data0",
    "archive_fourth/raw/data1",
    "archive_fourth/raw/data2",
    "archive_fourth/processed/chunk0",
    "archive_fourth/processed/chunk1",
    "archive_fourth/processed/chunk2",
    "archive_fourth/public/arr0",
    "archive_fourth/public/arr1",
    "archive_fourth/public/arr3",
    "archive_fourth/extra",
};

static const uint8_t* archive_path = (const uint8_t*)"archive.b2z";
static const uint8_t* wrong_archive_path = (const uint8_t*)"archive.zip";

static const uint8_t* dir_path = (const uint8_t*)"dir.b2d";
static const uint8_t* wrong_dir_path = (const uint8_t*)"dir";
static const int64_t threshold = 64;

static uint8_t buffer[SCHUNKS_SIZE][SCHUNKS_SIZE * SCHUNKS_SIZE];

/* == Static functions == */

static bool s_exists_inode(const uint8_t* path) {
    struct stat buf;
    if (stat((const char*)path, &buf) == 0) {
        return true;
    }
    return false;
}

/* Remove a directory tree through the library's filesystem wrapper, so the test
   does not depend on a shell (cmd.exe / sh) and behaves the same on Windows. */
static int remove_dir_recursive(const uint8_t* path) {
    return fs_remove_dir_recursive((const char*)path);
}

static void s_setup_schunks(void) {

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        for (size_t j = 0; j < SCHUNKS_SIZE * SCHUNKS_SIZE; j+=1) {
            buffer[i][j] = j;
        }
    }

    cparams = blosc2_get_blosc2_cparams_defaults();
    dparams = blosc2_get_blosc2_dparams_defaults();
    io = blosc2_get_blosc2_io_defaults();

    b2_storage.contiguous = true;
    b2_storage.cparams = &cparams;
    b2_storage.dparams = &dparams;
    b2_storage.io = &io;

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        blosc2_schunk* pschunk = blosc2_schunk_new(&b2_storage);
        blosc2_schunk_append_buffer(pschunk, buffer[i], SCHUNKS_SIZE * SCHUNKS_SIZE);
        b2_schunks[i] = pschunk;
    }
}

static void s_teardown(void) {
    if (ds != NULL) {
        blosc2_dict_store_free(ds);
        ds = NULL;
    }
    if (!keep_file) {
        (void)blosc2_remove_urlpath((const char*)archive_path);
    }
    keep_file = false;
    /* b2d stores must not leak between tests either. */
    (void)fs_remove_dir_recursive((const char*)dir_path);
    if (vlmeta_dir != NULL) {
        (void)fs_remove_dir_recursive(vlmeta_dir);
        free(vlmeta_dir);
        vlmeta_dir = NULL;
    }
}

/* Insert every global paths[i] -> b2_schunks[i] pair. Returns 0 or first error. */
static int s_set_all_schunks(blosc2_dict_store* store) {
    blosc2_store_value value = {0};
    value.tag = BLOSC2_STORE_VALUE_SCHUNK;
    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        value.schunk = b2_schunks[i];
        int rc = blosc2_dict_store_set(store, (const uint8_t*)paths[i], &value);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

/* Get every global path[i] (checking non-NULL); free_each releases each one. */
static int s_get_all_schunks(blosc2_dict_store* store, bool free_each) {
    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        blosc2_store_value item = {0};
        int rc = blosc2_dict_store_get(store, (const uint8_t*)paths[i], &item);
        if (rc != 0 || item.schunk == NULL) {
            return rc != 0 ? rc : BLOSC2_ERROR_FAILURE;
        }
        if (free_each) {
            blosc2_store_value_free(&item);
        }
    }
    return 0;
}

/* Iterate, checking every key is non-NULL and present; writes the count. */
static int s_count_iterated(blosc2_dict_store* store, size_t* count) {
    blosc2_dict_store_iter* iter = blosc2_dict_store_iter_new(store);
    if (iter == NULL) {
        return BLOSC2_ERROR_FAILURE;
    }
    size_t n = 0;
    while (blosc2_dict_store_iter_next(iter)) {
        const uint8_t* key = blosc2_dict_store_iter_get_key(iter);
        if (key == NULL || !blosc2_dict_store_contains_key(store, key)) {
            blosc2_dict_store_iter_free(iter);
            return BLOSC2_ERROR_FAILURE;
        }
        n += 1;
    }
    blosc2_dict_store_iter_free(iter);
    *count = n;
    return 0;
}

/* Iterate, getting and releasing every container. Returns 0 or first error. */
static int s_get_all_containers_from_iter(blosc2_dict_store* store) {
    blosc2_dict_store_iter* iter = blosc2_dict_store_iter_new(store);
    if (iter == NULL) {
        return BLOSC2_ERROR_FAILURE;
    }
    int rc = 0;
    while (blosc2_dict_store_iter_next(iter)) {
        blosc2_store_value item = {0};
        rc = blosc2_dict_store_iter_get_container(iter, &item);
        if (rc != 0) {
            break;
        }
        if (item.schunk == NULL) {
            rc = BLOSC2_ERROR_FAILURE;
            break;
        }
        blosc2_store_value_free(&item);
    }
    blosc2_dict_store_iter_free(iter);
    return rc;
}

static int s_generate_b2z(const uint8_t* destination_urlpath) {
    int error_code = BLOSC2_ERROR_SUCCESS;
    blosc2_dict_store *store = NULL;

    remove_dir_recursive(dir_path);

    error_code = blosc2_dict_store_new(&store, dir_path, NULL, -1);
    if (error_code != 0) {
        return error_code;
    }

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        error_code = blosc2_dict_store_set(store, (const uint8_t*)paths[i], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i]});
        if (error_code != 0) {
            blosc2_dict_store_free(store);
            remove_dir_recursive(dir_path);
            return error_code;
        }
    }

    error_code = blosc2_dict_store_to_b2z(store, destination_urlpath);
    blosc2_dict_store_free(store);
    remove_dir_recursive(dir_path);
    return error_code;
}

static int s_generate_b2d(const uint8_t* urlpath) {
    int error_code = BLOSC2_ERROR_SUCCESS;
    blosc2_dict_store *store = NULL;

    remove_dir_recursive(urlpath);

    error_code = blosc2_dict_store_new(&store, urlpath, NULL, -1);
    if (error_code != 0) {
        return error_code;
    }

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        error_code = blosc2_dict_store_set(store, (const uint8_t*)paths[i], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i]});
        if (error_code != 0) {
            blosc2_dict_store_free(store);
            remove_dir_recursive(urlpath);
            return error_code;
        }
    }

    error_code = blosc2_dict_store_close(store);
    blosc2_dict_store_free(store);
    return error_code;
}

/* == END Static functions == */

static char* test_dict_store_new_memory(void) {
    mu_assert("ERROR: Returned success when error was expected",
        blosc2_dict_store_new(NULL, NULL, NULL, -1) != 0);

    mu_assert("ERROR: Returned failure when success was expected",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);
    mu_assert("ERROR: A new in-memory dict_store must be empty",
        blosc2_dict_store_get_length(ds) == 0);


    return EXIT_SUCCESS;
}

static char* test_dict_store_set_memory(void) {
    mu_assert("ERROR: Expected a NULL pointer error when ds is NULL",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0], NULL) == BLOSC2_ERROR_NULL_POINTER);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);

    mu_assert("ERROR: Expected an error when the container is NULL",
        blosc2_dict_store_set(ds, (const uint8_t*)"/some/path", NULL) != 0);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);

    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    size_t iters = 0;
    mu_assert("ERROR: Could not iterate the dict_store",
        s_count_iterated(ds, &iters) == 0);
    mu_assert("ERROR: The iterator did not yield all the inserted keys",
        iters == SCHUNKS_SIZE);


    return EXIT_SUCCESS;
}

static char* test_dict_store_get_memory(void) {
    mu_assert("ERROR: Expected an error when the output container is NULL",
        blosc2_dict_store_get(ds, (const uint8_t*)paths[0], NULL) != 0);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);

    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    /* For the sparse in-memory storage the returned pointer is borrowed, so it
       must be the very same schunk that was inserted. */
    blosc2_store_value item = {0};
    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        const uint8_t* key_to_get = (const uint8_t*)paths[i];
        mu_assert("ERROR: Could not get a schunk from the dict_store",
            blosc2_dict_store_get(ds, key_to_get, &item) == 0);
        mu_assert("ERROR: The returned container is not the expected schunk",
            item.schunk == b2_schunks[i]);
    }

    mu_assert("ERROR: The dict_store length changed after get operations",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);


    return EXIT_SUCCESS;
}

static char* test_dict_store_remove_memory(void) {
    mu_assert("ERROR: Expected an error when ds is NULL",
        blosc2_dict_store_remove(ds, (const uint8_t*)paths[0]) != 0);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);

    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        const uint8_t* key_to_remove = (const uint8_t*)paths[i];
        blosc2_dict_store_remove(ds, key_to_remove);
        size_t length = blosc2_dict_store_get_length(ds);
        size_t expected_length = SCHUNKS_SIZE - i - 1;
        mu_assert("ERROR: Unexpected dict_store length after removing a key",
            length == expected_length);
    }

    mu_assert("ERROR: The dict_store must be empty after removing all the keys",
        blosc2_dict_store_get_length(ds) == 0);


    return EXIT_SUCCESS;
}

static char* test_dict_store_to_b2z_memory(void) {
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Could not get a schunk from the dict_store",
        s_get_all_schunks(ds, false) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Expected a NULL pointer error when the destination is NULL",
        blosc2_dict_store_to_b2z(ds, NULL) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Expected an invalid parameter error with a non-b2z destination",
        blosc2_dict_store_to_b2z(ds, wrong_archive_path) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not dump the in-memory dict_store to b2z",
        blosc2_dict_store_to_b2z(ds, archive_path) == 0);
    mu_assert("ERROR: The b2z archive was not created", s_exists_inode(archive_path));

    /* The dumped archive must be a valid, reopenable b2z store. */
    blosc2_dict_store* reopened = NULL;
    mu_assert("ERROR: Could not reopen the dumped b2z archive",
        blosc2_dict_store_open(&reopened, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The dumped b2z archive has a wrong length",
        blosc2_dict_store_get_length(reopened) == SCHUNKS_SIZE);
    mu_assert("ERROR: Could not close the reopened b2z archive",
        blosc2_dict_store_close(reopened) == 0);
    blosc2_dict_store_free(reopened);


    return EXIT_SUCCESS;
}

static char* test_dict_store_new_b2z(void) {
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);
    /* A b2z store is only materialised on disk when it is closed. */
    mu_assert("ERROR: The b2z archive must not exist before closing",
        !s_exists_inode(archive_path));

    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: The b2z archive was not created on close",
        s_exists_inode(archive_path));


    return EXIT_SUCCESS;
}

static char* test_dict_store_set_b2z(void) {
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the b2z dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);
    /* Nothing is written to disk until the store is closed. */
    mu_assert("ERROR: The b2z archive must not exist before closing",
        !s_exists_inode(archive_path));

    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: The b2z archive was not created on close",
        s_exists_inode(archive_path));

    /* Keep the archive for test_dict_store_open_b2z */
    keep_file = true;


    return EXIT_SUCCESS;
}

static char* test_dict_store_open_b2z(void) {
    if (!s_exists_inode(archive_path)) {
        mu_assert("ERROR: Could not generate the b2z archive",
            s_generate_b2z(archive_path) == 0);
    }

    /* RDONLY */
    mu_assert("ERROR: Could not open the b2z archive in RDONLY mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: Unexpected dict_store length after opening the archive",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Could not get the schunks from the b2z dict_store",
        s_get_all_schunks(ds, true) == 0);

    mu_assert("ERROR: set() must fail when the dict_store was opened in RDONLY mode",
        blosc2_dict_store_set(ds, wrong_archive_path, &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) != 0);
    mu_assert("ERROR: close() must succeed in RDONLY mode",
        blosc2_dict_store_close(ds) == 0);

    blosc2_dict_store_free(ds);
    ds = NULL;

    /* WRONLY */
    mu_assert("ERROR: open() must fail when the archive already exists in WRONLY mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_WRONLY) != 0);
    mu_assert("ERROR: ds must remain NULL after a failed open", ds == NULL);

    remove((const char*)archive_path);

    mu_assert("ERROR: Could not open a new archive in WRONLY mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_WRONLY) == 0);
    mu_assert("ERROR: ds is NULL after a successful open", ds != NULL);
    mu_assert("ERROR: A newly opened WRONLY dict_store must be empty",
        blosc2_dict_store_get_length(ds) == 0);

    /* The length must grow monotonically with each new key. */
    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        mu_assert("ERROR: Could not set a schunk in a WRONLY dict_store",
            blosc2_dict_store_set(ds, (const uint8_t*)paths[i], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i]}) == 0);
        mu_assert("ERROR: Unexpected dict_store length after setting a schunk",
            blosc2_dict_store_get_length(ds) == i+1);
    }

    blosc2_store_value item = {0};
    mu_assert("ERROR: get() must fail when the dict_store was opened in WRONLY mode",
        blosc2_dict_store_get(ds, (const uint8_t*)paths[0], &item) != 0);
    mu_assert("ERROR: The returned container must be NULL in WRONLY mode", item.schunk == NULL);

    mu_assert("ERROR: Could not close the WRONLY dict_store",
        blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: The b2z archive was not created", s_exists_inode(archive_path));

    blosc2_dict_store_free(ds);
    ds = NULL;

    /* RDWR */
    mu_assert("ERROR: open() must fail with a non-existing archive in RDWR mode",
        blosc2_dict_store_open(&ds, wrong_archive_path, BLOSC2_STORE_OPEN_MODE_RDWR) != 0);

    mu_assert("ERROR: Could not open the b2z archive in RDWR mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    mu_assert("ERROR: ds is NULL after a successful open", ds != NULL);
    mu_assert("ERROR: Unexpected dict_store length after opening the archive",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Could not iterate the b2z dict_store",
        s_get_all_containers_from_iter(ds) == 0);

    for (size_t i = SCHUNKS_SIZE; i > 0; i-=1) {
        mu_assert("ERROR: Could not overwrite a schunk in a RDWR dict_store",
            blosc2_dict_store_set(ds, (const uint8_t*)paths[SCHUNKS_SIZE - i], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i - 1]}) == 0);
    }
    mu_assert("ERROR: The dict_store length changed after overwriting entries",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Could not close the RDWR dict_store",
        blosc2_dict_store_close(ds) == 0);


    return EXIT_SUCCESS;
}

static char* test_dict_store_new_b2d(void) {
    remove_dir_recursive(dir_path);

    mu_assert("ERROR: new() must fail when the path has no b2d extension",
        blosc2_dict_store_new(&ds, wrong_dir_path, NULL, -1) != 0);

    mu_assert("ERROR: Could not create a b2d dict_store",
        blosc2_dict_store_new(&ds, dir_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);
    /* A b2d store creates its backing directory right away. */
    mu_assert("ERROR: The b2d directory was not created", s_exists_inode(dir_path));

    mu_assert("ERROR: Could not set a schunk in the b2d dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Could not get the schunks from the b2d dict_store",
        s_get_all_schunks(ds, true) == 0);

    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: The b2d directory disappeared after closing", s_exists_inode(dir_path));
    remove_dir_recursive(dir_path);


    return EXIT_SUCCESS;
}

static char* test_dict_store_open_b2d(void) {
    mu_assert("ERROR: Could not generate the b2d archive",
        s_generate_b2d(dir_path) == 0);
    mu_assert("ERROR: The b2d directory was not created", s_exists_inode(dir_path));

    mu_assert("ERROR: Could not open the b2d archive in RDONLY mode",
        blosc2_dict_store_open(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: ds is NULL after a successful open", ds != NULL);

    mu_assert("ERROR: Unexpected dict_store length after opening the archive",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);
    mu_assert("ERROR: set() must fail when the dict_store was opened in RDONLY mode",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) != 0);

    mu_assert("ERROR: Could not iterate the b2d dict_store",
        s_get_all_containers_from_iter(ds) == 0);

    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: open() must fail when the directory already exists in WRONLY mode",
        blosc2_dict_store_open(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_WRONLY) != 0);
    mu_assert("ERROR: ds must remain NULL after a failed open", ds == NULL);

    mu_assert("ERROR: Could not open the b2d archive in RDWR mode",
        blosc2_dict_store_open(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    mu_assert("ERROR: ds is NULL after a successful open", ds != NULL);
    mu_assert("ERROR: Unexpected dict_store length after opening the archive",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    remove_dir_recursive(dir_path);


    return EXIT_SUCCESS;
}

static char* test_dict_store_to_b2z(void) {
    /* In-memory storage -> b2z */
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: Expected an invalid parameter error with a non-b2z destination",
        blosc2_dict_store_to_b2z(ds, wrong_archive_path) != 0);
    mu_assert("ERROR: Could not dump the in-memory dict_store to b2z",
        blosc2_dict_store_to_b2z(ds, archive_path) == 0);
    mu_assert("ERROR: The b2z archive was not created", s_exists_inode(archive_path));

    blosc2_dict_store_free(ds);
    ds = NULL;
    remove((const char*)archive_path);

    /* b2z storage -> b2z */
    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the b2z dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: to_b2z() must fail when the source is already a b2z store",
        blosc2_dict_store_to_b2z(ds, archive_path) != 0);
    mu_assert("ERROR: to_b2z() must fail with a non-b2z destination",
        blosc2_dict_store_to_b2z(ds, dir_path) != 0);

    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;
    remove((const char*)archive_path);

    /* b2d storage -> b2z */
    remove_dir_recursive(dir_path);

    mu_assert("ERROR: Could not create a b2d dict_store",
        blosc2_dict_store_new(&ds, dir_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the b2d dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: to_b2z() must fail when the source is already a b2d store",
        blosc2_dict_store_to_b2z(ds, dir_path) != 0);
    mu_assert("ERROR: Could not dump the b2d dict_store to b2z",
        blosc2_dict_store_to_b2z(ds, archive_path) == 0);
    mu_assert("ERROR: The b2z archive was not created from the b2d store",
        s_exists_inode(archive_path));

    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    remove_dir_recursive(dir_path);
    remove((const char*)archive_path);


    return EXIT_SUCCESS;
}

static char* test_dict_store_to_b2d(void) {
    /* In-memory storage -> b2d */
    remove_dir_recursive(dir_path);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: to_b2d() must fail with a non-b2d destination",
        blosc2_dict_store_to_b2d(ds, wrong_archive_path) != 0);
    mu_assert("ERROR: to_b2d() must fail with a b2z destination",
        blosc2_dict_store_to_b2d(ds, archive_path) != 0);
    mu_assert("ERROR: Could not dump the in-memory dict_store to b2d",
        blosc2_dict_store_to_b2d(ds, dir_path) == 0);
    mu_assert("ERROR: The b2d archive was not created", s_exists_inode(dir_path));

    mu_assert("ERROR: Could not close the in-memory dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;
    remove_dir_recursive(dir_path);

    /* b2z storage -> b2d */
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the b2z dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    mu_assert("ERROR: to_b2d() must fail with a non-b2d destination",
        blosc2_dict_store_to_b2d(ds, wrong_archive_path) != 0);
    mu_assert("ERROR: to_b2d() must fail with a b2z destination",
        blosc2_dict_store_to_b2d(ds, archive_path) != 0);
    mu_assert("ERROR: Could not dump the b2z dict_store to b2d",
        blosc2_dict_store_to_b2d(ds, dir_path) == 0);
    mu_assert("ERROR: The b2d directory was not created from the b2z store",
        s_exists_inode(dir_path));

    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    remove((const char*)archive_path);
    remove_dir_recursive(dir_path);


    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_basic(void) {

    int rc = blosc2_dict_store_new(&ds, NULL, NULL, threshold);
    mu_assert("ERROR: The DictStore should have been created", rc == 0);
    mu_assert("ERROR: The DictStore's inner EmbedStore should have been created",
              ds->store_storage.estore != NULL);
    mu_assert("ERROR: THe DictStore's threshold should be equal to the specified threshold",
              blosc2_dict_store_get_threshold(ds) == threshold);
    mu_assert("ERROR: A newly created DictStore should have 0 length", blosc2_dict_store_get_length(ds) == 0);

    const char* urlbase = "urlbase.com";
    const char* path = "@some/path";

    blosc2_store_value remote_value = {0};
    remote_value.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote_value.remote.urlbase = (uint8_t*)urlbase;
    remote_value.remote.path = (uint8_t*)path;

    rc = blosc2_dict_store_set(ds, (const uint8_t*)"/key", &remote_value);
    mu_assert("ERROR: The item should have been inserted", rc == 0);
    mu_assert("ERROR: The DictStore's length should be 1", blosc2_dict_store_get_length(ds) == 1);

    /* Every insertion is checked one by one: the length must grow with each key. */
    for (size_t i = 0; i < SCHUNKS_SIZE; i+= 1) {
        rc = blosc2_dict_store_set(ds, (const uint8_t*)paths[i], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i]});
        mu_assert("ERROR: Could not insert SChunk into DictStore", rc == 0);
        mu_assert("ERROR: DictStore is returning a wrong length number", blosc2_dict_store_get_length(ds) == i + 2);
    }

    blosc2_store_value item = {0};
    rc = blosc2_dict_store_get(ds, (const uint8_t*)"/key", &item);
    mu_assert("ERROR: Could not get item from EmbedStore", rc == 0);
    mu_assert("ERROR: Wrong item tag", item.tag == BLOSC2_STORE_VALUE_REMOTE);
    mu_assert("ERROR: urlbase is wrong", strcmp(urlbase, (const char*)item.remote.urlbase) == 0);
    mu_assert("ERROR: path is wrong", strcmp(path, (const char*)item.remote.path) == 0);
    blosc2_store_value_free(&item);

    /* The iterator mixes the inner EmbedStore entries with the DictStore ones. */
    blosc2_dict_store_iter* iter = blosc2_dict_store_iter_new(ds);
    size_t iters = 0;
    while (blosc2_dict_store_iter_next(iter)) {
        const uint8_t* key = blosc2_dict_store_iter_get_key(iter);
        mu_assert("ERROR: Could not get key from iterator", key != NULL);
        item = (blosc2_store_value){0};
        rc = blosc2_dict_store_iter_get_container(iter, &item);
        mu_assert("ERROR: Could not get container from iterator", rc == 0);
        blosc2_store_value_free(&item);
        iters += 1;
    }
    blosc2_dict_store_iter_free(iter);
    mu_assert("ERROR: The blosc2_dict_store_iter did not iterate blosc2_dict_store_get_length times", blosc2_dict_store_get_length(ds) == iters);

    rc = blosc2_dict_store_remove(ds, (const uint8_t*)"/key");
    mu_assert("ERROR: There was an unexpected error while trying to remove key", rc == 0);
    mu_assert("ERROR: The expected length was not matched", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    // Again, to show that the remove does nothing when the key was not found
    rc = blosc2_dict_store_remove(ds, (const uint8_t*)"/key");
    mu_assert("ERROR: There was an unexpected error while trying to remove key", rc == 0);
    mu_assert("ERROR: The expected length was not matched", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        const uint8_t* some_path = (const uint8_t*)paths[i];
        rc = blosc2_dict_store_remove(ds, some_path);
        mu_assert("ERROR: Could not remove item from DictStore", rc == 0);
    }

    mu_assert("ERROR: DictStore should be empty", blosc2_dict_store_get_length(ds) == 0);

    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_b2z(void) {

    int rc = blosc2_dict_store_new(&ds, archive_path, NULL, threshold);
    mu_assert("ERROR: Could not create DictStore", rc == 0);
    mu_assert("ERROR: DictStore is NULL when it shouldn't", ds != NULL);
    mu_assert("ERROR: An EmbedStore should have been created",
              ds->store_storage.estore != NULL);
    mu_assert("ERROR: Threshold has a wrong value",
              threshold == blosc2_dict_store_get_threshold(ds));

    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* path = (const uint8_t*)"path";

    blosc2_store_value remote_value = {0};
    remote_value.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote_value.remote.urlbase = (uint8_t*)urlbase;
    remote_value.remote.path = (uint8_t*)path;

    rc = blosc2_dict_store_set(ds, (const uint8_t*)"/key", &remote_value);
    mu_assert("ERROR: Could not insert remote value in DictStore", rc == 0);

    mu_assert("ERROR: Could not set SChunk in DictStore", s_set_all_schunks(ds) == 0);

    mu_assert("ERROR: DictStore's length is wrong", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);

    rc = blosc2_dict_store_close(ds);
    mu_assert("ERROR: The DictStore B2Z failed upon closing", rc == 0);
    mu_assert("ERROR: The file was not created", s_exists_inode(archive_path));
    blosc2_dict_store_free(ds);
    ds = NULL;

    rc = blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Could not open DictStore", rc == 0);
    mu_assert("ERROR: Length is wrong", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);

    blosc2_store_value item = {0};
    rc = blosc2_dict_store_get(ds, (const uint8_t*)"/key", &item);
    mu_assert("ERROR: Could not get EmbedStore's item", rc == 0);
    mu_assert("ERROR: Wrong tag, it should be BLOSC2_STORE_VALUE_REMOTE", item.tag == BLOSC2_STORE_VALUE_REMOTE);
    mu_assert("ERROR: urlbase is wrong", strcmp((const char*)urlbase, (const char*)item.remote.urlbase) == 0);
    mu_assert("ERROR: path is wrong", strcmp((const char*)path, (const char*)item.remote.path) == 0);
    blosc2_store_value_free(&item);

    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_b2d(void) {

    const uint8_t* key = (const uint8_t*)"/key";
    int rc = blosc2_dict_store_new(&ds, dir_path, NULL, threshold);
    mu_assert("ERROR: Could not create DictStore", rc == 0);
    mu_assert("ERROR: DictStore is NULL when it shouldn't", ds != NULL);
    mu_assert("ERROR: An EmbedStore should have been created",
              ds->store_storage.estore != NULL);
    mu_assert("ERROR: Threshold has a wrong value",
              threshold == blosc2_dict_store_get_threshold(ds));

    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* path = (const uint8_t*)"path";

    blosc2_store_value value = {0};
    value.tag = BLOSC2_STORE_VALUE_REMOTE;
    value.remote.urlbase = (uint8_t*)urlbase;
    value.remote.path = (uint8_t*)path;

    rc = blosc2_dict_store_set(ds, key, &value);
    mu_assert("ERROR: Could not insert remote value in DictStore", rc == 0);

    mu_assert("ERROR: Could not set SChunk in DictStore", s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: DictStore's length is wrong", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);

    rc = blosc2_dict_store_close(ds);
    mu_assert("ERROR: Could not close DicStore B2D with inner EmbedStore", rc == 0);
    blosc2_dict_store_free(ds);
    ds = NULL; // Avoid a double free in teardown if a later assertion fails

    const blosc2_store_open_mode modes[] = {
        BLOSC2_STORE_OPEN_MODE_RDONLY,
        BLOSC2_STORE_OPEN_MODE_RDWR
    };
    size_t len = sizeof(modes) / sizeof(blosc2_store_open_mode);

    for (size_t i = 0; i < len; i+=1) {
        blosc2_store_open_mode mode = modes[i];
        rc = blosc2_dict_store_open(&ds, dir_path, mode);
        mu_assert("ERROR: Could not open DictStore B2D with inner EmbedStore", rc == 0);
        mu_assert("ERROR: DictStore should have an inner EmbedStore",
                  ds->store_storage.estore != NULL);
        mu_assert("ERROR: EmbedStore should have the same open mode as DictStore",
                  blosc2_dict_store_get_open_mode(ds) ==
                      blosc2_embed_store_get_open_mode(ds->store_storage.estore));
        mu_assert("ERROR: DictStore's threshold should be 0",
                  blosc2_dict_store_get_threshold(ds) == 0);
        mu_assert("ERROR: DictStore's length is wrong", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);

        memset(&value, 0, sizeof(value));
        rc = blosc2_dict_store_get(ds, key, &value);
        mu_assert("ERROR: Could not get SChunk from the inner EmbedStore", rc == 0);
        mu_assert("ERROR: The value is invalid", value.tag == BLOSC2_STORE_VALUE_REMOTE);
        blosc2_store_value_free(&value);
        rc = blosc2_dict_store_close(ds);
        mu_assert("ERROR: Couldn't close DictStore", rc == 0);
        blosc2_dict_store_free(ds);
        ds = NULL; // Avoid a double free in teardown if a later assertion fails
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_introspection_memory(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new",
        ds != NULL);

    mu_assert("ERROR: A new in-memory dict_store must be opened in RDWR mode",
        blosc2_dict_store_get_open_mode(ds) == BLOSC2_STORE_OPEN_MODE_RDWR);
    mu_assert("ERROR: A new in-memory dict_store must be empty",
        blosc2_dict_store_get_length(ds) == 0);
    mu_assert("ERROR: The initial threshold must match the one requested",
        blosc2_dict_store_get_threshold(ds) == -1);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length after setting all the schunks",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE);


    return EXIT_SUCCESS;
}

static char* test_dict_store_threshold(void) {
    mu_assert("ERROR: set_threshold() must fail when dstore is NULL",
        blosc2_dict_store_set_threshold(NULL, 128) == BLOSC2_ERROR_NULL_POINTER);

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);

    mu_assert("ERROR: The threshold should be the one requested",
        blosc2_dict_store_get_threshold(ds) == -1);
    mu_assert("ERROR: Could not update the threshold",
        blosc2_dict_store_set_threshold(ds, 0) == 0);
    mu_assert("ERROR: The threshold was not updated",
        blosc2_dict_store_get_threshold(ds) == 0);
    mu_assert("ERROR: Could not update the threshold",
        blosc2_dict_store_set_threshold(ds, 4096) == 0);
    mu_assert("ERROR: The threshold was not updated",
        blosc2_dict_store_get_threshold(ds) == 4096);
    /* A negative threshold disables the use of the inner EmbedStore */
    mu_assert("ERROR: Could not update the threshold to a negative value",
        blosc2_dict_store_set_threshold(ds, -5) == 0);
    mu_assert("ERROR: The threshold was not updated",
        blosc2_dict_store_get_threshold(ds) == -5);


    return EXIT_SUCCESS;
}

static char* test_dict_store_contains_key_memory(void) {
    mu_assert("ERROR: contains_key() must return false for a NULL dstore",
        !blosc2_dict_store_contains_key(NULL, (const uint8_t*)paths[0]));

    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);

    mu_assert("ERROR: contains_key() must return false for a NULL key",
        !blosc2_dict_store_contains_key(ds, NULL));
    mu_assert("ERROR: contains_key() must return false in an empty store",
        !blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[0]));

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        mu_assert("ERROR: contains_key() must find an inserted key",
            blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
    }
    mu_assert("ERROR: contains_key() must return false for a missing key",
        !blosc2_dict_store_contains_key(ds, (const uint8_t*)"/missing/key"));


    return EXIT_SUCCESS;
}

static char* test_dict_store_overwrite_memory(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);

    mu_assert("ERROR: Could not insert the first schunk",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: Unexpected length after the first insertion",
        blosc2_dict_store_get_length(ds) == 1);

    /* Overwriting must keep the length and replace the value */
    mu_assert("ERROR: Could not overwrite an existing key",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[1]}) == 0);
    mu_assert("ERROR: The length changed after overwriting an entry",
        blosc2_dict_store_get_length(ds) == 1);

    blosc2_store_value item = {0};
    mu_assert("ERROR: Could not get the overwritten entry",
        blosc2_dict_store_get(ds, (const uint8_t*)paths[0], &item) == 0);
    mu_assert("ERROR: The entry was not overwritten",
        item.schunk == b2_schunks[1]);


    return EXIT_SUCCESS;
}

static char* test_dict_store_iter_count_memory(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);

    /* An empty dict_store must yield no entries */
    size_t iters = 0;
    mu_assert("ERROR: The iterator of an empty dict_store must be exhausted",
        s_count_iterated(ds, &iters) == 0);
    mu_assert("ERROR: The empty dict_store iterator must yield 0 entries",
        iters == 0);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);

    iters = 0;
    mu_assert("ERROR: Could not iterate the dict_store",
        s_count_iterated(ds, &iters) == 0);
    mu_assert("ERROR: The iterator did not yield all the inserted keys",
        iters == SCHUNKS_SIZE);


    return EXIT_SUCCESS;
}

static char* test_dict_store_invalid_params(void) {
    /* new() */
    mu_assert("ERROR: new() must fail when dstore is NULL",
        blosc2_dict_store_new(NULL, NULL, NULL, -1) != 0);
    mu_assert("ERROR: new() must fail with an empty urlpath",
        blosc2_dict_store_new(&ds, (const uint8_t*)"", NULL, -1) != 0);
    mu_assert("ERROR: ds must remain NULL after a failed new", ds == NULL);
    mu_assert("ERROR: new() must fail with an unknown extension",
        blosc2_dict_store_new(&ds, wrong_archive_path, NULL, -1) != 0);
    mu_assert("ERROR: ds must remain NULL after a failed new", ds == NULL);

    /* open() */
    mu_assert("ERROR: open() must fail when dstore is NULL",
        blosc2_dict_store_open(NULL, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) != 0);
    mu_assert("ERROR: open() must fail when urlpath is NULL",
        blosc2_dict_store_open(&ds, NULL, BLOSC2_STORE_OPEN_MODE_RDONLY) != 0);
    mu_assert("ERROR: open() must fail with an empty urlpath",
        blosc2_dict_store_open(&ds, (const uint8_t*)"", BLOSC2_STORE_OPEN_MODE_RDONLY) != 0);
    mu_assert("ERROR: open() must fail with an unknown extension",
        blosc2_dict_store_open(&ds, wrong_archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) != 0);
    mu_assert("ERROR: open() must fail with an unknown open mode",
        blosc2_dict_store_open(&ds, archive_path, (blosc2_store_open_mode)42) != 0);
    mu_assert("ERROR: ds must remain NULL after a failed open", ds == NULL);

    /* close() */
    mu_assert("ERROR: close() must fail when dstore is NULL",
        blosc2_dict_store_close(NULL) != 0);

    /* NULL arguments for the serialization helpers */
    mu_assert("ERROR: to_b2z() must fail when dstore is NULL",
        blosc2_dict_store_to_b2z(NULL, archive_path) != 0);
    mu_assert("ERROR: to_b2d() must fail when dstore is NULL",
        blosc2_dict_store_to_b2d(NULL, dir_path) != 0);
    void* dummy_buffer = NULL;
    mu_assert("ERROR: to_buffer() must fail when dstore is NULL",
        blosc2_dict_store_to_buffer(NULL, &dummy_buffer, NULL) != 0);


    return EXIT_SUCCESS;
}

static char* test_dict_store_to_from_buffer(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the dict_store",
        s_set_all_schunks(ds) == 0);

    void* buffer = NULL;
    size_t buffer_size = 0;
    mu_assert("ERROR: to_buffer() must fail with a NULL pbuffer",
        blosc2_dict_store_to_buffer(ds, NULL, &buffer_size) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: to_buffer() must fail with a NULL dstore",
        blosc2_dict_store_to_buffer(NULL, &buffer, &buffer_size) == BLOSC2_ERROR_NULL_POINTER);

    mu_assert("ERROR: Could not serialize the in-memory dict_store",
        blosc2_dict_store_to_buffer(ds, &buffer, &buffer_size) == 0);
    mu_assert("ERROR: The buffer is NULL after a successful to_buffer()", buffer != NULL);
    mu_assert("ERROR: The buffer size is 0 after a successful to_buffer()", buffer_size > 0);

    blosc2_dict_store* decoded = NULL;
    mu_assert("ERROR: from_buffer() must fail with a NULL dstore",
        blosc2_dict_store_from_buffer(NULL, buffer, buffer_size) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: from_buffer() must fail with a NULL buffer",
        blosc2_dict_store_from_buffer(&decoded, NULL, buffer_size) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: from_buffer() must fail with a size of 0",
        blosc2_dict_store_from_buffer(&decoded, buffer, 0) == BLOSC2_ERROR_INVALID_PARAM);

    uint8_t garbage[64];
    memset(garbage, 0xff, sizeof(garbage));
    decoded = NULL;
    mu_assert("ERROR: from_buffer() must fail with an invalid buffer",
        blosc2_dict_store_from_buffer(&decoded, garbage, sizeof(garbage)) != 0);
    mu_assert("ERROR: decoded must be NULL after a failed from_buffer()",
        decoded == NULL);

    mu_assert("ERROR: Could not create a dict_store from the buffer",
        blosc2_dict_store_from_buffer(&decoded, buffer, buffer_size) == 0);
    mu_assert("ERROR: decoded is NULL after a successful from_buffer()", decoded != NULL);
    mu_assert("ERROR: A decoded dict_store must be opened in RDONLY mode",
        blosc2_dict_store_get_open_mode(decoded) == BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Unexpected length after decoding the buffer",
        blosc2_dict_store_get_length(decoded) == SCHUNKS_SIZE);

    mu_assert("ERROR: set() must fail on a RDONLY decoded dict_store",
        blosc2_dict_store_set(decoded, (const uint8_t*)paths[0], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == BLOSC2_ERROR_FAILURE);

    /* The decoded store owns freshly opened schunks, so each one is checked and
       released individually. */
    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        mu_assert("ERROR: Could not find a key in the decoded dict_store",
            blosc2_dict_store_contains_key(decoded, (const uint8_t*)paths[i]));

        blosc2_store_value item = {0};
        mu_assert("ERROR: Could not get a schunk from the decoded dict_store",
            blosc2_dict_store_get(decoded, (const uint8_t*)paths[i], &item) == 0);
        mu_assert("ERROR: The decoded container is NULL", item.schunk != NULL);
        mu_assert("ERROR: The decoded container has a wrong tag",
            item.tag == BLOSC2_STORE_VALUE_SCHUNK);
        mu_assert("ERROR: The decoded container has a wrong size",
            item.schunk->nbytes == (int64_t)(SCHUNKS_SIZE * SCHUNKS_SIZE));
        blosc2_store_value_free(&item);
    }

    mu_assert("ERROR: Could not close the decoded dict_store",
        blosc2_dict_store_close(decoded) == 0);
    /* blosc2_dict_store_free() does not release the buffer for a
       B2_DS_MEMORY_CONTIGUOUS dictionary: the buffer is owned by the caller and
       must remain valid while the dictionary is alive. */
    blosc2_dict_store_free(decoded);
    free(buffer);


    return EXIT_SUCCESS;
}

static char* test_dict_store_remove_b2z(void) {
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the b2z dict_store",
        s_set_all_schunks(ds) == 0);

    /* remove() must delete both the backing file and the in-memory index entry */
    for (size_t i = 0; i < SCHUNKS_SIZE / 2; i+=1) {
        mu_assert("ERROR: Could not remove a key from the b2z dict_store",
            blosc2_dict_store_remove(ds, (const uint8_t*)paths[i]) == 0);
        mu_assert("ERROR: The removed key is still reported as present in the b2z dict_store",
            !blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
        blosc2_store_value item = {0};
        mu_assert("ERROR: get() must return NOT_FOUND after removing a key from the b2z dict_store",
            blosc2_dict_store_get(ds, (const uint8_t*)paths[i], &item) == BLOSC2_ERROR_NOT_FOUND);
    }
    mu_assert("ERROR: The length was not updated after removing keys from the b2z dict_store",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE - SCHUNKS_SIZE / 2);

    /* Removing a missing key must be a silent no-op */
    mu_assert("ERROR: remove() of a missing key must succeed",
        blosc2_dict_store_remove(ds, (const uint8_t*)"/does/not/exist") == 0);
    mu_assert("ERROR: The length changed after removing a missing key",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE - SCHUNKS_SIZE / 2);

    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    /* Reopen and verify the removal survived a roundtrip to disk */
    mu_assert("ERROR: Could not reopen the b2z dict_store",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The length after reopening the b2z dict_store is wrong",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE - SCHUNKS_SIZE / 2);
    for (size_t i = 0; i < SCHUNKS_SIZE / 2; i+=1) {
        mu_assert("ERROR: A removed key is present after reopening the b2z dict_store",
            !blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
    }
    for (size_t i = SCHUNKS_SIZE / 2; i < SCHUNKS_SIZE; i+=1) {
        mu_assert("ERROR: A surviving key is missing after reopening the b2z dict_store",
            blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
    }
    mu_assert("ERROR: Could not close the reopened b2z dict_store",
        blosc2_dict_store_close(ds) == 0);


    return EXIT_SUCCESS;
}

static char* test_dict_store_remove_b2d(void) {
    remove_dir_recursive(dir_path);

    mu_assert("ERROR: Could not create a b2d dict_store",
        blosc2_dict_store_new(&ds, dir_path, NULL, -1) == 0);
    mu_assert("ERROR: ds is NULL after a successful new", ds != NULL);

    mu_assert("ERROR: Could not set a schunk in the b2d dict_store",
        s_set_all_schunks(ds) == 0);

    /* remove() must delete both the backing file and the in-memory index entry */
    for (size_t i = 0; i < SCHUNKS_SIZE / 2; i+=1) {
        mu_assert("ERROR: Could not remove a key from the b2d dict_store",
            blosc2_dict_store_remove(ds, (const uint8_t*)paths[i]) == 0);
        mu_assert("ERROR: The removed key is still reported as present in the b2d dict_store",
            !blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
        blosc2_store_value item = {0};
        mu_assert("ERROR: get() must return NOT_FOUND after removing a key from the b2d dict_store",
            blosc2_dict_store_get(ds, (const uint8_t*)paths[i], &item) == BLOSC2_ERROR_NOT_FOUND);
    }
    mu_assert("ERROR: The length was not updated after removing keys from the b2d dict_store",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE - SCHUNKS_SIZE / 2);

    /* Removing a missing key must be a silent no-op */
    mu_assert("ERROR: remove() of a missing key must succeed",
        blosc2_dict_store_remove(ds, (const uint8_t*)"/does/not/exist") == 0);
    mu_assert("ERROR: The length changed after removing a missing key",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE - SCHUNKS_SIZE / 2);

    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    /* Reopen and verify the removal survived a roundtrip to disk */
    mu_assert("ERROR: Could not reopen the b2d dict_store",
        blosc2_dict_store_open(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The length after reopening the b2d dict_store is wrong",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE - SCHUNKS_SIZE / 2);
    for (size_t i = 0; i < SCHUNKS_SIZE / 2; i+=1) {
        mu_assert("ERROR: A removed key is present after reopening the b2d dict_store",
            !blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
    }
    for (size_t i = SCHUNKS_SIZE / 2; i < SCHUNKS_SIZE; i+=1) {
        mu_assert("ERROR: A surviving key is missing after reopening the b2d dict_store",
            blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
    }
    mu_assert("ERROR: Could not close the reopened b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    remove_dir_recursive(dir_path);


    return EXIT_SUCCESS;
}

static int s_remove_last_embedded(const uint8_t* urlpath) {
    const uint8_t* embedded_key = (const uint8_t*)"/embedded/key";
    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* remote_path = (const uint8_t*)"remote/path";

    blosc2_store_value remote = {0};
    remote.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote.remote.urlbase = (uint8_t*)urlbase;
    remote.remote.path = (uint8_t*)remote_path;

    blosc2_dict_store* store = NULL;
    if (blosc2_dict_store_new(&store, urlpath, NULL, threshold) != 0) return -1;
    if (blosc2_dict_store_set(store, embedded_key, &remote) != 0) return -2;
    if (blosc2_dict_store_set(store, (const uint8_t*)paths[0],
            &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) != 0) return -3;
    if (blosc2_dict_store_get_length(store) != 2) return -4;
    if (blosc2_dict_store_close(store) != 0) return -5;
    blosc2_dict_store_free(store);

    store = NULL;
    if (blosc2_dict_store_open(&store, urlpath, BLOSC2_STORE_OPEN_MODE_RDWR) != 0) return -6;
    if (blosc2_dict_store_get_length(store) != 2) return -7;
    if (blosc2_dict_store_remove(store, embedded_key) != 0) return -8;
    if (blosc2_dict_store_get_length(store) != 1) return -9;
    if (blosc2_dict_store_close(store) != 0) return -10;
    blosc2_dict_store_free(store);

    store = NULL;
    if (blosc2_dict_store_open(&store, urlpath, BLOSC2_STORE_OPEN_MODE_RDONLY) != 0) return -11;
    if (blosc2_dict_store_contains_key(store, embedded_key)) return -12;
    if (blosc2_dict_store_get_length(store) != 1) return -13;
    if (!blosc2_dict_store_contains_key(store, (const uint8_t*)paths[0])) return -14;
    if (blosc2_dict_store_close(store) != 0) return -15;
    blosc2_dict_store_free(store);

    return 0;
}

static char* test_dict_store_remove_last_embedded(void) {
    /* Removing the last embedded entry must survive reopening, both in b2z and b2d. */
    remove((const char*)archive_path);
    mu_assert("ERROR: Removing the last embedded key is undone after reopening the b2z dict_store",
        s_remove_last_embedded(archive_path) == 0);

    remove_dir_recursive(dir_path);
    mu_assert("ERROR: Removing the last embedded key is undone after reopening the b2d dict_store",
        s_remove_last_embedded(dir_path) == 0);
    remove_dir_recursive(dir_path);

    return EXIT_SUCCESS;
}

static bool s_embed_file_exists(const uint8_t* dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/embed.b2e", (const char*)dir);
    return s_exists_inode((const uint8_t*)path);
}

/* Exercise a store with an inner EmbedStore that holds a single remote key:
   create, persist, reopen (RDONLY/RDWR), remove the key and reopen again. When
   `is_b2d` is true the backing storage is a b2d directory, otherwise a b2z
   archive. Returns EXIT_SUCCESS, or an error message describing the failure. */
static char* s_embed_ops(const uint8_t* urlpath, bool is_b2d) {
    const uint8_t* key = (const uint8_t*)"/key";
    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* remote_path = (const uint8_t*)"remote/path";

    blosc2_store_value remote = {0};
    remote.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote.remote.urlbase = (uint8_t*)urlbase;
    remote.remote.path = (uint8_t*)remote_path;

    blosc2_dict_store* store = NULL;
    if (blosc2_dict_store_new(&store, urlpath, NULL, threshold) != 0) {
        return "ERROR: Could not create a dict_store with an inner EmbedStore";
    }
    /* Nothing must be persisted before closing the store. */
    if (is_b2d) {
        if (s_embed_file_exists(urlpath)) {
            return "ERROR: embed.b2e must not exist before closing";
        }
    } else if (s_exists_inode(urlpath)) {
        return "ERROR: The b2z archive must not exist before closing";
    }

    if (blosc2_dict_store_set(store, key, &remote) != 0) {
        return "ERROR: Could not set an embedded value";
    }
    if (!blosc2_dict_store_contains_key(store, key)) {
        return "ERROR: contains_key() must find the embedded key";
    }
    if (blosc2_dict_store_get_length(store) != 1) {
        return "ERROR: Unexpected length after setting the embedded key";
    }

    blosc2_store_value item = {0};
    if (blosc2_dict_store_get(store, key, &item) != 0) {
        return "ERROR: Could not get the embedded value";
    }
    if (item.tag != BLOSC2_STORE_VALUE_REMOTE) {
        return "ERROR: The embedded value has a wrong tag";
    }
    if (strcmp((const char*)item.remote.urlbase, (const char*)urlbase) != 0) {
        return "ERROR: The embedded value has a wrong urlbase";
    }
    if (strcmp((const char*)item.remote.path, (const char*)remote_path) != 0) {
        return "ERROR: The embedded value has a wrong path";
    }
    blosc2_store_value_free(&item);

    if (blosc2_dict_store_close(store) != 0) {
        return "ERROR: Could not close the dict_store";
    }
    if (is_b2d) {
        if (!s_embed_file_exists(urlpath)) {
            return "ERROR: embed.b2e was not written to the b2d directory";
        }
    } else if (!s_exists_inode(urlpath)) {
        return "ERROR: The b2z archive was not created";
    }
    blosc2_dict_store_free(store);

    /* RDONLY roundtrip: the embedded entry must survive a reopen. */
    store = NULL;
    if (blosc2_dict_store_open(&store, urlpath, BLOSC2_STORE_OPEN_MODE_RDONLY) != 0) {
        return "ERROR: Could not reopen the dict_store in RDONLY mode";
    }
    if (!blosc2_dict_store_contains_key(store, key)) {
        return "ERROR: The embedded key is missing after reopening";
    }
    if (blosc2_dict_store_get_length(store) != 1) {
        return "ERROR: Unexpected length after reopening";
    }
    item = (blosc2_store_value){0};
    if (blosc2_dict_store_get(store, key, &item) != 0) {
        return "ERROR: Could not get the embedded value after reopening";
    }
    if (item.tag != BLOSC2_STORE_VALUE_REMOTE) {
        return "ERROR: The embedded value is invalid after reopening";
    }
    blosc2_store_value_free(&item);
    if (blosc2_dict_store_close(store) != 0) {
        return "ERROR: Could not close the reopened dict_store";
    }
    blosc2_dict_store_free(store);

    /* RDWR: the inner EmbedStore must not leak as a bogus key; then remove. */
    store = NULL;
    if (blosc2_dict_store_open(&store, urlpath, BLOSC2_STORE_OPEN_MODE_RDWR) != 0) {
        return "ERROR: Could not reopen the dict_store in RDWR mode";
    }
    if (blosc2_dict_store_contains_key(store, (const uint8_t*)"embed")) {
        return "ERROR: The inner EmbedStore was exposed as a bogus 'embed' key";
    }
    if (!blosc2_dict_store_contains_key(store, key)) {
        return "ERROR: The embedded key is missing after reopening in RDWR mode";
    }
    if (blosc2_dict_store_remove(store, key) != 0) {
        return "ERROR: Could not remove the embedded key";
    }
    if (blosc2_dict_store_contains_key(store, key)) {
        return "ERROR: The embedded key is still present after removal";
    }
    if (blosc2_dict_store_close(store) != 0) {
        return "ERROR: Could not close the dict_store";
    }
    blosc2_dict_store_free(store);

    /* The removal must survive a reopen too. */
    store = NULL;
    if (blosc2_dict_store_open(&store, urlpath, BLOSC2_STORE_OPEN_MODE_RDONLY) != 0) {
        return "ERROR: Could not reopen the dict_store in RDONLY mode";
    }
    if (blosc2_dict_store_contains_key(store, key)) {
        return "ERROR: The removed embedded key came back after reopening";
    }
    if (blosc2_dict_store_get_length(store) != 0) {
        return "ERROR: The length is wrong after removing the embedded key";
    }
    if (blosc2_dict_store_close(store) != 0) {
        return "ERROR: Could not close the reopened dict_store";
    }
    blosc2_dict_store_free(store);

    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_b2d_ops(void) {
    remove_dir_recursive(dir_path);
    char* error = s_embed_ops(dir_path, true);
    remove_dir_recursive(dir_path);
    return error;
}

static char* test_dict_store_embed_b2z_ops(void) {
    remove((const char*)archive_path);
    return s_embed_ops(archive_path, false);
}

static char* test_dict_store_embed_overwrite(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, threshold) == 0);

    const uint8_t* key = (const uint8_t*)"/key";
    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* remote_path = (const uint8_t*)"path";

    blosc2_store_value remote = {0};
    remote.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote.remote.urlbase = (uint8_t*)urlbase;
    remote.remote.path = (uint8_t*)remote_path;

    mu_assert("ERROR: Could not set an embedded value",
        blosc2_dict_store_set(ds, key, &remote) == 0);
    blosc2_store_value invalid = remote;
    invalid.remote.path = NULL;
    blosc2_store_value previous = {0};
    mu_assert("ERROR: Failed embedded replacement lost the previous value",
        blosc2_dict_store_set(ds, key, &invalid) < 0 &&
        blosc2_dict_store_get(ds, key, &previous) == 0 &&
        previous.tag == BLOSC2_STORE_VALUE_REMOTE &&
        strcmp((const char*)previous.remote.path, (const char*)remote_path) == 0);
    blosc2_store_value_free(&previous);
    mu_assert("ERROR: Could not overwrite it with a schunk in the map",
        blosc2_dict_store_set(ds, key, &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: The length changed after overwriting across tiers",
        blosc2_dict_store_get_length(ds) == 1);

    blosc2_store_value item = {0};
    mu_assert("ERROR: Could not get the overwritten value",
        blosc2_dict_store_get(ds, key, &item) == 0);
    mu_assert("ERROR: The embedded copy shadowed the map value",
        item.tag == BLOSC2_STORE_VALUE_SCHUNK && item.schunk == b2_schunks[0]);

    mu_assert("ERROR: Could not overwrite it back with an embedded value",
        blosc2_dict_store_set(ds, key, &remote) == 0);
    mu_assert("ERROR: The length changed after the second overwrite",
        blosc2_dict_store_get_length(ds) == 1);

    item = (blosc2_store_value){0};
    mu_assert("ERROR: Could not get the value after the second overwrite",
        blosc2_dict_store_get(ds, key, &item) == 0);
    mu_assert("ERROR: The map copy shadowed the embedded value",
        item.tag == BLOSC2_STORE_VALUE_REMOTE);
    blosc2_store_value_free(&item);

    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_empty_persist(void) {
    remove_dir_recursive(dir_path);

    mu_assert("ERROR: Could not create a b2d dict_store",
        blosc2_dict_store_new(&ds, dir_path, NULL, threshold) == 0);
    mu_assert("ERROR: Could not set a schunk in the map",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0],
            &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen the b2d dict_store with an empty EmbedStore",
        blosc2_dict_store_open(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The map key is missing after reopening the b2d dict_store",
        blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[0]));
    mu_assert("ERROR: The length is wrong after reopening the b2d dict_store",
        blosc2_dict_store_get_length(ds) == 1);
    mu_assert("ERROR: Could not close the reopened b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;
    remove_dir_recursive(dir_path);

    remove((const char*)archive_path);
    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, threshold) == 0);
    mu_assert("ERROR: Could not set a schunk in the map",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0],
            &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen the b2z dict_store with an empty EmbedStore",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The map key is missing after reopening the b2z dict_store",
        blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[0]));
    mu_assert("ERROR: The length is wrong after reopening the b2z dict_store",
        blosc2_dict_store_get_length(ds) == 1);
    mu_assert("ERROR: Could not close the reopened b2z dict_store",
        blosc2_dict_store_close(ds) == 0);

    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_buffer_roundtrip(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, threshold) == 0);

    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* remote_path = (const uint8_t*)"path";

    blosc2_store_value remote = {0};
    remote.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote.remote.urlbase = (uint8_t*)urlbase;
    remote.remote.path = (uint8_t*)remote_path;

    mu_assert("ERROR: Could not set an embedded value",
        blosc2_dict_store_set(ds, (const uint8_t*)"/key", &remote) == 0);
    mu_assert("ERROR: Could not set a schunk in the map",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0],
            &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: Unexpected length before serializing",
        blosc2_dict_store_get_length(ds) == 2);

    void* buffer = NULL;
    size_t buffer_size = 0;
    mu_assert("ERROR: Could not serialize the dict_store",
        blosc2_dict_store_to_buffer(ds, &buffer, &buffer_size) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    blosc2_dict_store* decoded = NULL;
    mu_assert("ERROR: Could not decode the dict_store",
        blosc2_dict_store_from_buffer(&decoded, buffer, buffer_size) == 0);
    mu_assert("ERROR: The decoded dict_store lost the embedded entries",
        blosc2_dict_store_get_length(decoded) == 2);

    blosc2_store_value item = {0};
    mu_assert("ERROR: Could not get the embedded value from the decoded dict_store",
        blosc2_dict_store_get(decoded, (const uint8_t*)"/key", &item) == 0);
    mu_assert("ERROR: The decoded embedded value has a wrong tag",
        item.tag == BLOSC2_STORE_VALUE_REMOTE);
    blosc2_store_value_free(&item);

    blosc2_store_value item2 = {0};
    mu_assert("ERROR: Could not get the map value from the decoded dict_store",
        blosc2_dict_store_get(decoded, (const uint8_t*)paths[0], &item2) == 0);
    mu_assert("ERROR: The decoded map value is invalid",
        item2.tag == BLOSC2_STORE_VALUE_SCHUNK && item2.schunk != NULL);
    blosc2_store_value_free(&item2);

    /* A B2_DS_MEMORY_CONTIGUOUS store (as produced by from_buffer()) can also be
       dumped straight to a b2z file, keeping the inner EmbedStore entry. */
    remove((const char*)archive_path);
    mu_assert("ERROR: Could not dump the decoded contiguous dict_store to b2z",
        blosc2_dict_store_to_b2z(decoded, archive_path) == 0);

    blosc2_dict_store* reopened = NULL;
    mu_assert("ERROR: Could not reopen the b2z built from a contiguous dict_store",
        blosc2_dict_store_open(&reopened, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The b2z built from a contiguous dict_store has a wrong length",
        blosc2_dict_store_get_length(reopened) == 2);
    blosc2_store_value embedded = {0};
    mu_assert("ERROR: The b2z built from a contiguous dict_store lost the embedded entry",
        blosc2_dict_store_get(reopened, (const uint8_t*)"/key", &embedded) == 0);
    mu_assert("ERROR: The embedded entry has a wrong tag",
        embedded.tag == BLOSC2_STORE_VALUE_REMOTE);
    blosc2_store_value_free(&embedded);
    mu_assert("ERROR: Could not close the reopened b2z dict_store",
        blosc2_dict_store_close(reopened) == 0);
    blosc2_dict_store_free(reopened);

    /* The same contiguous store can be dumped to a b2d directory: map entries
       become files and the inner EmbedStore is persisted as embed.b2e. */
    remove_dir_recursive(dir_path);
    mu_assert("ERROR: Could not dump the decoded contiguous dict_store to b2d",
        blosc2_dict_store_to_b2d(decoded, dir_path) == 0);

    blosc2_dict_store* reopened_dir = NULL;
    mu_assert("ERROR: Could not reopen the b2d built from a contiguous dict_store",
        blosc2_dict_store_open(&reopened_dir, dir_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: The b2d built from a contiguous dict_store has a wrong length",
        blosc2_dict_store_get_length(reopened_dir) == 2);
    blosc2_store_value dir_embedded = {0};
    mu_assert("ERROR: The b2d built from a contiguous dict_store lost the embedded entry",
        blosc2_dict_store_get(reopened_dir, (const uint8_t*)"/key", &dir_embedded) == 0);
    mu_assert("ERROR: The embedded entry has a wrong tag",
        dir_embedded.tag == BLOSC2_STORE_VALUE_REMOTE);
    blosc2_store_value_free(&dir_embedded);
    mu_assert("ERROR: Could not close the reopened b2d dict_store",
        blosc2_dict_store_close(reopened_dir) == 0);
    blosc2_dict_store_free(reopened_dir);
    remove_dir_recursive(dir_path);

    blosc2_dict_store_close(decoded);
    blosc2_dict_store_free(decoded);
    free(buffer);

    return EXIT_SUCCESS;
}

static char* test_dict_store_to_buffer_null_size(void) {
    mu_assert("ERROR: Could not create an in-memory dict_store",
        blosc2_dict_store_new(&ds, NULL, NULL, -1) == 0);

    void* buffer = NULL;
    mu_assert("ERROR: to_buffer() must fail with a NULL psize instead of dereferencing it",
        blosc2_dict_store_to_buffer(ds, &buffer, NULL) == BLOSC2_ERROR_NULL_POINTER);

    return EXIT_SUCCESS;
}

/* Remove every ".b2.*" temporal directory left in the current working directory
   and return how many were found. Portable across POSIX and Windows. */
static int s_remove_tmpdirs_in_cwd(void) {
    int removed = 0;
#if defined(_WIN32)
    WIN32_FIND_DATAA find_data;
    HANDLE handle = FindFirstFileA(".b2.*", &find_data);
    if (handle == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        if (strcmp(find_data.cFileName, ".") == 0 || strcmp(find_data.cFileName, "..") == 0) {
            continue;
        }
        remove_dir_recursive((const uint8_t*)find_data.cFileName);
        removed += 1;
    } while (FindNextFileA(handle, &find_data));
    FindClose(handle);
#else
    DIR* dir = opendir(".");
    if (dir == NULL) {
        return 0;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, ".b2.", 4) == 0) {
            remove_dir_recursive((const uint8_t*)entry->d_name);
            removed += 1;
        }
    }
    closedir(dir);
#endif
    return removed;
}

static char* test_dict_store_close_b2z_preserves_original(void) {
    s_remove_tmpdirs_in_cwd();
    remove((const char*)archive_path);

    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    for (size_t i = 0; i < 3; i+=1) {
        mu_assert("ERROR: Could not set a schunk in the dict_store",
            blosc2_dict_store_set(ds, (const uint8_t*)paths[i],
                &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i]}) == 0);
    }
    mu_assert("ERROR: Could not close the b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    /* Reopen RDWR: the added key lives only in the store's temporal directory */
    mu_assert("ERROR: Could not reopen the b2z dict_store in RDWR mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    mu_assert("ERROR: Could not set a schunk in the reopened dict_store",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[3],
            &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[3]}) == 0);

    /* Sabotage the archive step by removing the store's temporal directory */
    mu_assert("ERROR: Could not find the dict_store's temporal directory",
        s_remove_tmpdirs_in_cwd() >= 1);

    mu_assert("ERROR: close() must fail when the archive cannot be written",
        blosc2_dict_store_close(ds) != 0);
    mu_assert("ERROR: Failed close marked the DictStore closed", !ds->closed);
    mu_assert("ERROR: Retried close incorrectly reported success",
        blosc2_dict_store_close(ds) != 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    /* The original archive must survive and keep its original keys */
    mu_assert("ERROR: The original b2z archive was destroyed by a failed close",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    for (size_t i = 0; i < 3; i+=1) {
        mu_assert("ERROR: An original key is missing after a failed close",
            blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[i]));
    }
    mu_assert("ERROR: A key written before the failed close leaked into the archive",
        !blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[3]));
    mu_assert("ERROR: Could not close the reopened b2z dict_store",
        blosc2_dict_store_close(ds) == 0);

    return EXIT_SUCCESS;
}

static char* test_dict_store_embed_threshold_key(void) {
    blosc2_storage storage = {0};
    storage.contiguous = true;
    storage.cparams = &cparams;
    storage.dparams = &dparams;
    storage.io = &io;
    blosc2_schunk* schunk_small = blosc2_schunk_new(&storage);
    uint8_t small_data[16] = {0};
    blosc2_schunk_append_buffer(schunk_small, small_data, sizeof(small_data));

    mu_assert("ERROR: Could not create an in-memory dict_store with an EmbedStore",
        blosc2_dict_store_new(&ds, NULL, NULL, threshold) == 0);

    const uint8_t* key = (const uint8_t*)"sample";

    /* Value >= threshold: it goes to the ordinary map */
    mu_assert("ERROR: Could not set a big value under a relative key",
        blosc2_dict_store_set(ds, key, &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: contains_key() must find a key stored in the map",
        blosc2_dict_store_contains_key(ds, key));
    blosc2_store_value item = {0};
    mu_assert("ERROR: get() must find the key that set() stored in the map",
        blosc2_dict_store_get(ds, key, &item) == 0);
    mu_assert("ERROR: get() returned a wrong schunk from the map", item.schunk == b2_schunks[0]);

    /* Same key, value < threshold: it moves to the EmbedStore */
    mu_assert("ERROR: Could not overwrite with a small value under the same key",
        blosc2_dict_store_set(ds, key, &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunk_small}) == 0);
    mu_assert("ERROR: The length changed when moving the key across the threshold",
        blosc2_dict_store_get_length(ds) == 1);
    item = (blosc2_store_value){0};
    mu_assert("ERROR: get() must find the key that set() stored in the EmbedStore",
        blosc2_dict_store_get(ds, key, &item) == 0);
    mu_assert("ERROR: get() returned a wrong schunk from the EmbedStore",
        item.tag == BLOSC2_STORE_VALUE_SCHUNK && item.schunk != NULL && item.schunk->nbytes == (int64_t)sizeof(small_data));
    blosc2_store_value_free(&item);

    /* And back to the map */
    mu_assert("ERROR: Could not overwrite back with a big value",
        blosc2_dict_store_set(ds, key, &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[1]}) == 0);
    item = (blosc2_store_value){0};
    mu_assert("ERROR: get() must find the key after moving it back to the map",
        blosc2_dict_store_get(ds, key, &item) == 0);
    mu_assert("ERROR: get() returned a wrong schunk after moving back", item.schunk == b2_schunks[1]);

    blosc2_schunk_free(schunk_small);
    return EXIT_SUCCESS;
}

static char* test_dict_store_no_leftover_tmpdirs(void) {
    /* A b2z store relies on a temporal directory internally; it must always be
       cleaned up, so no ".b2.*" directory is left behind in the working dir. */
    s_remove_tmpdirs_in_cwd();

    remove((const char*)archive_path);
    mu_assert("ERROR: Could not create a b2z dict_store",
        blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: Could not set a schunk in the b2z dict_store",
        blosc2_dict_store_set(ds, (const uint8_t*)paths[0],
            &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]}) == 0);
    mu_assert("ERROR: Could not close the newly created b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not open the b2z dict_store in RDONLY mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: Could not close the RDONLY b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not open the b2z dict_store in RDWR mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    mu_assert("ERROR: Could not close the RDWR b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    remove((const char*)archive_path);
    mu_assert("ERROR: Could not open a new b2z dict_store in WRONLY mode",
        blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_WRONLY) == 0);
    mu_assert("ERROR: Could not close the WRONLY b2z dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: A b2z dict_store left a temporal directory behind",
        s_remove_tmpdirs_in_cwd() == 0);

    return EXIT_SUCCESS;
}

static char* test_dict_store_open_udio_with_embed(void) {
    remove_dir_recursive(dir_path);

    /* Build a b2d dict_store that carries an inner EmbedStore with one entry, so
       that opening it with a custom I/O actually exercises the EmbedStore path. */
    const uint8_t* embedded_key = (const uint8_t*)"/embedded/key";
    const uint8_t* urlbase = (const uint8_t*)"urlbase";
    const uint8_t* remote_path = (const uint8_t*)"remote/path";

    mu_assert("ERROR: Could not create a b2d dict_store with an inner EmbedStore",
        blosc2_dict_store_new(&ds, dir_path, NULL, threshold) == 0);

    blosc2_store_value remote = {0};
    remote.tag = BLOSC2_STORE_VALUE_REMOTE;
    remote.remote.urlbase = (uint8_t*)urlbase;
    remote.remote.path = (uint8_t*)remote_path;
    mu_assert("ERROR: Could not set an embedded value",
        blosc2_dict_store_set(ds, embedded_key, &remote) == 0);
    mu_assert("ERROR: Could not set the schunks in the map",
        s_set_all_schunks(ds) == 0);
    mu_assert("ERROR: Unexpected dict_store length before closing",
        blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);
    mu_assert("ERROR: Could not close the b2d dict_store",
        blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    blosc2_io io = blosc2_get_blosc2_io_defaults();
    blosc2_stdio_mmap mmap_file = blosc2_get_blosc2_stdio_mmap_defaults();
    mmap_file.mode = "r";
    io.id = BLOSC2_IO_FILESYSTEM_MMAP;
    io.params = &mmap_file;

    mu_assert("ERROR: Could not open directory in RDONLY mode with mmap",
        blosc2_dict_store_open_udio(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_RDONLY, &io) == 0);
    mu_assert("ERROR: Length was wrong", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);

    blosc2_store_value embedded = {0};
    mu_assert("ERROR: Could not get the embedded element through mmap",
        blosc2_dict_store_get(ds, embedded_key, &embedded) == 0);
    mu_assert("ERROR: The embedded element has a wrong tag",
        embedded.tag == BLOSC2_STORE_VALUE_REMOTE);
    blosc2_store_value_free(&embedded);

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        blosc2_store_value value = {0};
        mu_assert("ERROR: Could not get element",
            blosc2_dict_store_get(ds, (const uint8_t*)paths[i], &value) == 0);
        blosc2_store_value_free(&value);
    }

    mu_assert("ERROR: Could not close DictStore", blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mmap_file = blosc2_get_blosc2_stdio_mmap_defaults();
    mmap_file.mode = "r+";
    mu_assert("ERROR: Could not open directory in RDWR mode with mmap",
        blosc2_dict_store_open_udio(&ds, dir_path, BLOSC2_STORE_OPEN_MODE_RDWR, &io) == 0);
    mu_assert("ERROR: Length was wrong", blosc2_dict_store_get_length(ds) == SCHUNKS_SIZE + 1);

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        blosc2_store_value value = {0};
        mu_assert("ERROR: Could not get element",
            blosc2_dict_store_get(ds, (const uint8_t*)paths[i], &value) == 0);
        blosc2_store_value_free(&value);
    }

    mu_assert("ERROR: Could not close DictStore", blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    remove_dir_recursive(dir_path);

    return EXIT_SUCCESS;
}

/* Escape `key`, check the encoded form is a single flat component, and verify
   that both key_unescape() and key_unescape_inplace() recover the original. */
static char* s_check_key_roundtrip(const char* key) {
    size_t key_length = strlen(key);

    uint8_t* escaped = NULL;
    mu_assert("ERROR: Could not escape key", key_escape((const uint8_t*)key, &escaped) == 0);
    mu_assert("ERROR: escaped should be different from NULL", escaped != NULL);

    /* The encoded key must be a single filesystem component: this is exactly what
       lets the b2d/b2z lookup avoid any recursive directory walk. */
    mu_assert("ERROR: The escaped key still contains a '/'",
        strchr((const char*)escaped, '/') == NULL);
    mu_assert("ERROR: The escaped key still contains a backslash",
        strchr((const char*)escaped, '\\') == NULL);
    mu_assert("ERROR: The escaped key is longer than the worst case",
        strlen((const char*)escaped) <= key_length * 3);

    uint8_t* roundtrip = NULL;
    mu_assert("ERROR: Could not unescape key", key_unescape(escaped, &roundtrip) == 0);
    mu_assert("ERROR: roundtrip should be different from NULL", roundtrip != NULL);
    mu_assert("ERROR: The roundtrip (copy) failed", strcmp(key, (char*)roundtrip) == 0);
    free(roundtrip);

    mu_assert("ERROR: Could not unescape key inplace", key_unescape_inplace(escaped) == 0);
    mu_assert("ERROR: The roundtrip (inplace) failed", strcmp(key, (char*)escaped) == 0);
    free(escaped);

    return EXIT_SUCCESS;
}

static char* test_key_encode(void) {
    /* A representative set of keys: empty, root, canonical, with characters that
        must be escaped ('/', '-', '%' and '\\'), with literal escape text, UTF-8, and
       '.' components (including a leading one). */
    static const char* keys[] = {
        "",
        "/",
        "/a",
        "/a/b/c",
        "/this/key",
        "/a/./b",
        "./this/key/./jáj",
        "/with space",
        "/with:colon",
        "/with_underscore",
        "/with.dot",
        "/trailing.dot.",
        "/double//slash",
        "/with-dash",
        "/-leading-dash",
        "/with\\backslash",
        "/literal\\x41",
        "/literal%41",
        "/literal%2d",
        "/with-dash%and\\backslash",
        "/percent%",
        "/unicode/ñ/日本語",
        "/emoji/😀",
    };
    for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
        char* message = s_check_key_roundtrip(keys[i]);
        if (message != NULL) {
            return message;
        }
    }

    static const char* plain[] = {"/with-dash", "/literal%41", "/with\\backslash", ".hidden",
                                  "a:b", "A", "con.txt", "lpt1", "COM2"};
    static const char* encoded[] = {"-with%2ddash", "-literal%2541", "-with%5cbackslash", "%2ehidden",
                                    "a%3ab", "%41", "%63on.txt", "%6cpt1", "%43%4f%4d2"};
    for (size_t i = 0; i < ARRAY_SIZE(plain); i++) {
        uint8_t* result = NULL;
        mu_assert("ERROR: Could not encode expected name", key_escape((const uint8_t*)plain[i], &result) == 0);
        bool matches = strcmp((const char*)result, encoded[i]) == 0;
        free(result);
        mu_assert("ERROR: Unexpected percent encoding", matches);
    }

    /* The encoding must be injective: two different keys cannot collide once
       escaped, or the on-disk lookup would return the wrong entry. */
    for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
        uint8_t* a = NULL;
        mu_assert("ERROR: Could not escape key", key_escape((const uint8_t*)keys[i], &a) == 0);
        for (size_t j = i + 1; j < ARRAY_SIZE(keys); j++) {
            uint8_t* b = NULL;
            mu_assert("ERROR: Could not escape key", key_escape((const uint8_t*)keys[j], &b) == 0);
            bool collision = strcmp((const char*)a, (const char*)b) == 0;
            free(b);
            mu_assert("ERROR: Two different keys escaped to the same string", !collision);
        }
        free(a);
    }

    /* Malformed escape sequences must be rejected, not silently decoded. */
    static const char* malformed[] = {
        "%",
        "%1",
        "%ZZ",
        "%00",
        "/ok/%0",
        "\\",
        "\\x",
        "\\x1",
        "\\xZZ",
        "\\x00",
        "/ok/\\x0",
    };
    for (size_t i = 0; i < ARRAY_SIZE(malformed); i++) {
        uint8_t* decoded = NULL;
        mu_assert("ERROR: key_unescape must reject a malformed escape",
            key_unescape((const uint8_t*)malformed[i], &decoded) != 0);
        mu_assert("ERROR: decoded must remain NULL on error", decoded == NULL);

        uint8_t buffer[64];
        snprintf((char*)buffer, sizeof(buffer), "%s", malformed[i]);
        mu_assert("ERROR: key_unescape_inplace must reject a malformed escape",
            key_unescape_inplace(buffer) != 0);
    }

    return EXIT_SUCCESS;
}

static char* test_dict_store_percent_keys(void) {
    static const char* keys[] = {
        "/with-dash", "/with%2ddash", "/with space", "/literal\\x41",
        "/literal%41", "/unicode/ñ/日本語", "/percent%",
        "con", "NUL", "a:b", "Case", "case", "com1.txt",
    };
    for (int backend = 0; backend < 2; backend++) {
        const uint8_t* path = backend ? archive_path : dir_path;
        blosc2_embed_store* embed = NULL;
        mu_assert("ERROR: Could not create contiguous EmbedStore",
                  blosc2_embed_store_new(&embed, NULL,
                      BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE, BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0);
        mu_assert("ERROR: Could not create percent-key store",
                  blosc2_dict_store_new(&ds, path, embed, 0) == 0);
        for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
            blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[i]};
            mu_assert("ERROR: Could not write percent-key value",
                      blosc2_dict_store_set(ds, (const uint8_t*)keys[i], &value) == 0);
        }
        mu_assert("ERROR: Could not persist percent-key store", blosc2_dict_store_close(ds) == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;
        for (int writable = 0; writable < 2; writable++) {
            mu_assert("ERROR: Could not reopen percent-key store",
                      blosc2_dict_store_open(&ds, path, writable ? BLOSC2_STORE_OPEN_MODE_RDWR
                                                                : BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            mu_assert("ERROR: Escaped keys collided", blosc2_dict_store_get_length(ds) == ARRAY_SIZE(keys));
            for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
                blosc2_store_value value = {0};
                mu_assert("ERROR: Could not read percent-key value",
                          blosc2_dict_store_get(ds, (const uint8_t*)keys[i], &value) == 0);
                uint8_t actual[sizeof(buffer[0])];
                int rc = blosc2_schunk_decompress_chunk(value.schunk, 0, actual, sizeof(actual));
                blosc2_store_value_free(&value);
                mu_assert("ERROR: Percent-key value changed",
                          rc == (int)sizeof(actual) && memcmp(actual, buffer[i], sizeof(actual)) == 0);
            }
            if (writable) {
                mu_assert("ERROR: Could not remove percent-key value",
                          blosc2_dict_store_remove(ds, (const uint8_t*)keys[0]) == 0);
                mu_assert("ERROR: Removing escaped key removed a literal escape",
                          blosc2_dict_store_contains_key(ds, (const uint8_t*)keys[1]));
            }
            mu_assert("ERROR: Could not close reopened percent-key store", blosc2_dict_store_close(ds) == 0);
            blosc2_dict_store_free(ds);
            ds = NULL;
        }
        s_teardown();
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_close_retry(void) {
    mu_assert("ERROR: Could not create close-retry store",
              blosc2_dict_store_new(&ds, archive_path, NULL, 0) == 0);
    blosc2_store_value value = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = b2_schunks[0]};
    mu_assert("ERROR: Could not populate close-retry store",
              blosc2_dict_store_set(ds, (const uint8_t*)paths[0], &value) == 0);
    /* A directory at the destination prevents publishing the archive. */
    mu_assert("ERROR: Could not block archive destination", fs_mkdir((const char*)archive_path) == 0);
    int rc = blosc2_dict_store_close(ds);
    bool remained_open = !ds->closed;
    int cleanup_rc = fs_remove_dir_recursive((const char*)archive_path);
    mu_assert("ERROR: Could not unblock archive destination", cleanup_rc == 0);
    mu_assert("ERROR: Failed publication reported success", rc < 0);
    mu_assert("ERROR: Failed publication marked store closed", remained_open);
    mu_assert("ERROR: Could not retry close after fixing destination", blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: Successful retry did not mark store closed", ds->closed);
    blosc2_dict_store_free(ds);
    ds = NULL;
    mu_assert("ERROR: Retried close did not publish archive",
              blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: Retried close lost stored value",
              blosc2_dict_store_contains_key(ds, (const uint8_t*)paths[0]));
    return EXIT_SUCCESS;
}

static char* test_dict_store_can_close_multiple_times(void) {
    int rc = blosc2_dict_store_new(&ds, archive_path, NULL, 0);
    mu_assert("ERROR: Could not create DictStore", rc == 0);

    rc = s_set_all_schunks(ds);
    mu_assert("ERROR: Could not set items", rc == 0);

    for (int i = 0; i < 100; i += 1) {
        rc = blosc2_dict_store_close(ds);
        mu_assert("ERROR: Could not close DictStore", rc == 0);
        mu_assert("ERROR: Successful close did not mark store closed", ds->closed);
    }

    return EXIT_SUCCESS;
}

static char* test_dict_store_member_window(void) {
    mu_assert("ERROR: Could not create window source",
              blosc2_dict_store_new(&ds, archive_path, NULL, -1) == 0);
    mu_assert("ERROR: Could not populate window source", s_set_all_schunks(ds) == 0);
    blosc2_store_value remote = {0};
    blosc2_store_value_set_remote(&remote, (uint8_t*)"https://example.com",
                                 (uint8_t*)"data.b2frame", false);
    mu_assert("ERROR: Could not add embedded remote",
              blosc2_dict_store_set(ds, (const uint8_t*)"/remote", &remote) == 0);
    int64_t offset = -1;
    size_t length = 99;
    mu_assert("ERROR: Writable source accepted",
              blosc2_dict_store_member_window(ds, (const uint8_t*)paths[0], &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Could not close window source", blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;
    mu_assert("ERROR: Could not reopen window source",
              blosc2_dict_store_open(&ds, archive_path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: NULL window key accepted",
              blosc2_dict_store_member_window(ds, NULL, &offset, &length) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Window failure did not clear outputs", offset == 0 && length == 0);
    mu_assert("ERROR: NULL window output accepted",
              blosc2_dict_store_member_window(ds, (const uint8_t*)paths[0], NULL, &length) == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: Empty window key accepted",
              blosc2_dict_store_member_window(ds, (const uint8_t*)"", &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Embedded remote window accepted",
              blosc2_dict_store_member_window(ds, (const uint8_t*)"/remote", &offset, &length) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Missing member did not return NOT_FOUND",
              blosc2_dict_store_member_window(ds, (const uint8_t*)"/missing", &offset, &length) == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: Could not get member window",
              blosc2_dict_store_member_window(ds, (const uint8_t*)paths[0], &offset, &length) == 0);
    mu_assert("ERROR: Member window is empty", offset > 0 && length > 0);
    blosc2_schunk* member = blosc2_schunk_open_offset((const char*)archive_path, offset);
    mu_assert("ERROR: Window offset is invalid", member != NULL);
    mu_assert("ERROR: Window points to wrong member", member->nbytes == b2_schunks[0]->nbytes);
    uint8_t actual[SCHUNKS_SIZE * SCHUNKS_SIZE];
    int rc = blosc2_schunk_decompress_chunk(member, 0, actual, sizeof(actual));
    blosc2_schunk_free(member);
    mu_assert("ERROR: Member contents changed",
              rc == (int)sizeof(actual) && memcmp(actual, buffer[0], sizeof(actual)) == 0);
    blosc2_store_value result = {0};
    mu_assert("ERROR: Could not read window member", blosc2_dict_store_get(ds, (const uint8_t*)paths[0], &result) == 0);
    uint8_t* frame = NULL;
    bool needs_free = false;
    int64_t size = blosc2_schunk_to_buffer(result.schunk, &frame, &needs_free);
    if (needs_free) free(frame);
    blosc2_store_value_free(&result);
    mu_assert("ERROR: Member length is incorrect", size > 0 && (size_t)size == length);
    return EXIT_SUCCESS;
}

/* == Store metadata tests == */

static void s_vlmeta_fill(uint8_t* buffer, size_t size, uint8_t seed) {
    for (size_t i = 0; i < size; i++) buffer[i] = (uint8_t)(seed + i);
    if (size > 1) buffer[1] = 0;
}

static blosc2_store_vlmeta* s_vlmeta_make(const char* prefix) {
    blosc2_store_vlmeta* meta = blosc2_store_vlmeta_new();
    if (meta == NULL) return NULL;
    for (int i = 0; i < 2; i++) {
        char name[16];
        uint8_t content[32];
        snprintf(name, sizeof(name), "%s%d", prefix, i);
        s_vlmeta_fill(content, sizeof(content), (uint8_t)(i + 1));
        if (blosc2_store_vlmeta_add(meta, name, content,
                                    (int32_t)sizeof(content), NULL) < 0) {
            blosc2_store_vlmeta_free(meta);
            return NULL;
        }
    }
    return meta;
}

static bool s_vlmeta_check(blosc2_store_vlmeta* meta, const char* prefix) {
    if (meta == NULL || blosc2_store_vlmeta_get_length(meta) != 2) return false;
    for (int i = 0; i < 2; i++) {
        char name[16];
        uint8_t expected[32];
        uint8_t* content = NULL;
        int32_t content_len = 0;
        snprintf(name, sizeof(name), "%s%d", prefix, i);
        s_vlmeta_fill(expected, sizeof(expected), (uint8_t)(i + 1));
        int rc = blosc2_store_vlmeta_get(meta, name, &content, &content_len);
        bool ok = rc == BLOSC2_ERROR_SUCCESS && (size_t)content_len == sizeof(expected) &&
                  memcmp(content, expected, sizeof(expected)) == 0;
        free(content);
        if (!ok) return false;
    }
    return true;
}

static bool s_vlmeta_has_key(void) {
    return ds != NULL && ds->store_storage.estore != NULL &&
           blosc2_vlmeta_exists(ds->store_storage.estore->schunk, "b2dict_vlmeta") >= 0;
}

static char* test_dict_store_vlmeta_memory(void) {
    blosc2_store_vlmeta* borrowed = NULL;
    mu_assert("ERROR: Could not create a memory DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    mu_assert("ERROR: New DictStore has metadata",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && borrowed == NULL);
    mu_assert("ERROR: NULL metadata accepted",
              blosc2_dict_store_set_vlmeta(ds, NULL) == BLOSC2_ERROR_NULL_POINTER);

    blosc2_store_vlmeta* first = s_vlmeta_make("a");
    mu_assert("ERROR: Could not build metadata", first != NULL);
    mu_assert("ERROR: Could not attach metadata",
              blosc2_dict_store_set_vlmeta(ds, first) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Borrowed metadata differs",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && borrowed == first);
    mu_assert("ERROR: Attached metadata is wrong", s_vlmeta_check(first, "a"));
    mu_assert("ERROR: Same-pointer set failed",
              blosc2_dict_store_set_vlmeta(ds, first) == BLOSC2_ERROR_SUCCESS);

    blosc2_store_vlmeta* second = s_vlmeta_make("b");
    mu_assert("ERROR: Could not build replacement metadata", second != NULL);
    mu_assert("ERROR: Could not replace metadata",
              blosc2_dict_store_set_vlmeta(ds, second) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Replacement was not adopted",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && borrowed == second);
    mu_assert("ERROR: Replacement metadata is wrong", s_vlmeta_check(second, "b"));

    mu_assert("ERROR: Could not delete metadata",
              blosc2_dict_store_delete_vlmeta(ds) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Metadata still attached after delete",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && borrowed == NULL);
    mu_assert("ERROR: delete_vlmeta is not idempotent",
              blosc2_dict_store_delete_vlmeta(ds) == BLOSC2_ERROR_SUCCESS);
    borrowed = first;  /* Getter must clear the output even on error. */
    mu_assert("ERROR: NULL store accepted by get",
              blosc2_dict_store_get_vlmeta(NULL, &borrowed) == BLOSC2_ERROR_NULL_POINTER &&
              borrowed == NULL);
    mu_assert("ERROR: NULL output accepted by get",
              blosc2_dict_store_get_vlmeta(ds, NULL) == BLOSC2_ERROR_NULL_POINTER);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_persist(void) {
    mu_assert("ERROR: Could not create test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    for (int kind = 0; kind < 2; kind++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/store.%s", vlmeta_dir, kind == 0 ? "b2d" : "b2z");
        mu_assert("ERROR: Could not create a disk DictStore",
                  blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
        blosc2_store_vlmeta* meta = s_vlmeta_make("k");
        mu_assert("ERROR: Could not build metadata", meta != NULL);
        mu_assert("ERROR: Could not attach metadata",
                  blosc2_dict_store_set_vlmeta(ds, meta) == BLOSC2_ERROR_SUCCESS);
        mu_assert("ERROR: Metadata key was not written before close", !s_vlmeta_has_key());
        mu_assert("ERROR: Could not close the DictStore", blosc2_dict_store_close(ds) == 0);
        mu_assert("ERROR: Metadata key was not persisted", s_vlmeta_has_key());
        blosc2_dict_store_free(ds);
        ds = NULL;

        mu_assert("ERROR: Could not reopen the DictStore",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Opening eagerly loaded metadata",
                  ds->vlmeta_state == B2_DS_VLMETA_UNLOADED && ds->vlmeta == NULL);
        blosc2_store_vlmeta* borrowed = NULL;
        mu_assert("ERROR: Metadata was not loaded",
                  blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && s_vlmeta_check(borrowed, "k"));
        blosc2_store_vlmeta* again = NULL;
        mu_assert("ERROR: Getter did not cache metadata",
                  blosc2_dict_store_get_vlmeta(ds, &again) == 0 && again == borrowed &&
                  ds->vlmeta_state == B2_DS_VLMETA_LOADED);
        mu_assert("ERROR: Metadata key is missing after reopen", s_vlmeta_has_key());
        blosc2_dict_store_free(ds);
        ds = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_empty_and_delete(void) {
    mu_assert("ERROR: Could not create test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/store.b2d", vlmeta_dir);
    mu_assert("ERROR: Could not create a disk DictStore",
              blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
    blosc2_store_vlmeta* empty = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create empty metadata", empty != NULL);
    mu_assert("ERROR: Could not attach empty metadata",
              blosc2_dict_store_set_vlmeta(ds, empty) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not close with empty metadata", blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: Empty metadata key was not persisted", s_vlmeta_has_key());
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen empty metadata",
              blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    blosc2_store_vlmeta* borrowed = NULL;
    mu_assert("ERROR: Empty metadata was not preserved",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && borrowed != NULL &&
              blosc2_store_vlmeta_get_length(borrowed) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen for deletion",
              blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    mu_assert("ERROR: Could not delete metadata",
              blosc2_dict_store_delete_vlmeta(ds) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not close after deletion", blosc2_dict_store_close(ds) == 0);
    mu_assert("ERROR: Metadata key was not removed", !s_vlmeta_has_key());
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen after deletion",
              blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: Deleted metadata reappeared",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && borrowed == NULL);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_buffer(void) {
    mu_assert("ERROR: Could not create a memory DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    blosc2_store_vlmeta* meta = s_vlmeta_make("m");
    mu_assert("ERROR: Could not build metadata", meta != NULL);
    mu_assert("ERROR: Could not attach metadata",
              blosc2_dict_store_set_vlmeta(ds, meta) == BLOSC2_ERROR_SUCCESS);

    void* buffer = NULL;
    size_t size = 0;
    mu_assert("ERROR: Could not serialize the DictStore",
              blosc2_dict_store_to_buffer(ds, &buffer, &size) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not load the DictStore from a buffer",
              blosc2_dict_store_from_buffer(&ds, buffer, size) == 0);
    blosc2_store_vlmeta* borrowed = NULL;
    mu_assert("ERROR: Buffer opening eagerly loaded metadata",
              ds->vlmeta_state == B2_DS_VLMETA_UNLOADED && ds->vlmeta == NULL);
    mu_assert("ERROR: Buffered metadata was not preserved",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && s_vlmeta_check(borrowed, "m"));
    blosc2_dict_store_free(ds);
    ds = NULL;
    free(buffer);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_conversions(void) {
    mu_assert("ERROR: Could not create test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    for (int kind = 0; kind < 2; kind++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/converted.%s", vlmeta_dir, kind == 0 ? "b2z" : "b2d");
        mu_assert("ERROR: Could not create a memory DictStore",
                  blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
        blosc2_store_vlmeta* meta = s_vlmeta_make("c");
        mu_assert("ERROR: Could not build metadata", meta != NULL);
        mu_assert("ERROR: Could not attach metadata",
                  blosc2_dict_store_set_vlmeta(ds, meta) == BLOSC2_ERROR_SUCCESS);
        int rc = kind == 0
                     ? blosc2_dict_store_to_b2z(ds, (const uint8_t*)path)
                     : blosc2_dict_store_to_b2d(ds, (const uint8_t*)path);
        mu_assert("ERROR: Could not convert the DictStore", rc == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;

        mu_assert("ERROR: Could not reopen the converted DictStore",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        blosc2_store_vlmeta* borrowed = NULL;
        mu_assert("ERROR: Converted metadata was not preserved",
                  blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && s_vlmeta_check(borrowed, "c"));
        blosc2_dict_store_free(ds);
        ds = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_modes(void) {
    mu_assert("ERROR: Could not create test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/modes.b2d", vlmeta_dir);
    mu_assert("ERROR: Could not create a disk DictStore",
              blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
    blosc2_store_vlmeta* meta = s_vlmeta_make("r");
    mu_assert("ERROR: Could not attach metadata",
              blosc2_dict_store_set_vlmeta(ds, meta) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not close the DictStore", blosc2_dict_store_close(ds) == 0);

    blosc2_store_vlmeta* rejected = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create rejected metadata", rejected != NULL);
    mu_assert("ERROR: Closed set_vlmeta succeeded",
              blosc2_dict_store_set_vlmeta(ds, rejected) == BLOSC2_ERROR_INVALID_PARAM);
    blosc2_store_vlmeta_free(rejected);
    mu_assert("ERROR: Closed delete_vlmeta succeeded",
              blosc2_dict_store_delete_vlmeta(ds) == BLOSC2_ERROR_INVALID_PARAM);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen read-only",
              blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    blosc2_store_vlmeta* borrowed = NULL;
    mu_assert("ERROR: RDONLY metadata is missing",
              blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0 && s_vlmeta_check(borrowed, "r"));
    rejected = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create rejected metadata", rejected != NULL);
    mu_assert("ERROR: RDONLY set_vlmeta succeeded",
              blosc2_dict_store_set_vlmeta(ds, rejected) == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: Rejected metadata was consumed",
              blosc2_store_vlmeta_get_length(rejected) == 0);
    blosc2_store_vlmeta_free(rejected);
    mu_assert("ERROR: RDONLY delete_vlmeta succeeded",
              blosc2_dict_store_delete_vlmeta(ds) == BLOSC2_ERROR_INVALID_PARAM);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_mutate_through_get(void) {
    mu_assert("ERROR: Could not create test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/mutate.b2d", vlmeta_dir);
    mu_assert("ERROR: Could not create a disk DictStore",
              blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
    blosc2_store_vlmeta* meta = s_vlmeta_make("x");
    mu_assert("ERROR: Could not attach metadata",
              blosc2_dict_store_set_vlmeta(ds, meta) == BLOSC2_ERROR_SUCCESS);

    blosc2_store_vlmeta* borrowed = NULL;
    mu_assert("ERROR: Could not borrow metadata", blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0);
    uint8_t extra[16];
    s_vlmeta_fill(extra, sizeof(extra), 77);
    mu_assert("ERROR: Could not mutate borrowed metadata",
              blosc2_store_vlmeta_add(borrowed, "extra", extra,
                                      (int32_t)sizeof(extra), NULL) == BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Could not close after direct mutation", blosc2_dict_store_close(ds) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;

    mu_assert("ERROR: Could not reopen after direct mutation",
              blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    mu_assert("ERROR: Could not reload metadata", blosc2_dict_store_get_vlmeta(ds, &borrowed) == 0);
    mu_assert("ERROR: Direct mutation was not persisted",
              borrowed != NULL && blosc2_store_vlmeta_get_length(borrowed) == 3);
    uint8_t* content = NULL;
    int32_t content_len = 0;
    mu_assert("ERROR: Could not read the mutated entry",
              blosc2_store_vlmeta_get(borrowed, "extra", &content, &content_len) ==
              BLOSC2_ERROR_SUCCESS);
    mu_assert("ERROR: Mutated entry changed",
              (size_t)content_len == sizeof(extra) && memcmp(content, extra, sizeof(extra)) == 0);
    free(content);
    return EXIT_SUCCESS;
}

/* The compressed payload must survive persistence byte-for-byte, even when
 * the reader uses legal non-minimal MessagePack length encodings. */
static char* test_dict_store_vlmeta_msgpack(void) {
    mu_assert("ERROR: Could not create codec DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    uint8_t input[1024];
    memset(input, 42, sizeof(input));
    uint8_t compressed[sizeof(input) + BLOSC2_MAX_OVERHEAD];
    blosc2_cparams cp = blosc2_get_blosc2_cparams_defaults();
    cp.clevel = 7;
    blosc2_context* ctx = blosc2_create_cctx(cp);
    mu_assert("ERROR: Could not create codec context", ctx != NULL);
    int cbytes = blosc2_compress_ctx(ctx, input, sizeof(input), compressed, sizeof(compressed));
    blosc2_free_ctx(ctx);
    mu_assert("ERROR: Could not compress codec payload", cbytes > 0 && cbytes < 256);
    blosc2_schunk* sc = ds->store_storage.estore->schunk;
    for (int kind = 0; kind < 3; kind++) {
        uint8_t packed[2048];
        size_t pos = 0;
        if (kind == 0) packed[pos++] = 0x81;
        else {
            packed[pos++] = kind == 1 ? 0xde : 0xdf;
            size_t width = kind == 1 ? 2 : 4;
            memset(packed + pos, 0, width);
            packed[pos + width - 1] = 1;
            pos += width;
        }
        /* str8/str16/str32, each spelling the same one-byte key. */
        packed[pos++] = (uint8_t)(0xd9 + kind);
        size_t width = (size_t)1 << kind;
        memset(packed + pos, 0, width);
        packed[pos + width - 1] = 1;
        pos += width;
        packed[pos++] = 'x';
        packed[pos++] = (uint8_t)(0xc4 + kind);
        memset(packed + pos, 0, width);
        packed[pos + width - 1] = (uint8_t)cbytes;
        pos += width;
        memcpy(packed + pos, compressed, (size_t)cbytes);
        pos += (size_t)cbytes;
        mu_assert("ERROR: Could not install MessagePack document",
                  (kind == 0 ? blosc2_vlmeta_add(sc, "b2dict_vlmeta", packed, (int32_t)pos, NULL)
                             : blosc2_vlmeta_update(sc, "b2dict_vlmeta", packed, (int32_t)pos, NULL)) >= 0);
        blosc2_store_vlmeta* meta = NULL;
        mu_assert("ERROR: Legal MessagePack lengths rejected",
                  b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &meta) == 0);
        mu_assert("ERROR: Could not rewrite MessagePack metadata",
                  b2_store_vlmeta_save(ds->store_storage.estore, "b2dict_vlmeta", meta) == 0);
        blosc2_store_vlmeta_free(meta);
        uint8_t* saved = NULL;
        int32_t saved_len = 0;
        mu_assert("ERROR: Could not read rewritten metadata",
                  blosc2_vlmeta_get(sc, "b2dict_vlmeta", &saved, &saved_len) == 0);
        mu_assert("ERROR: Compressed payload changed during roundtrip",
                  saved_len == cbytes + 8 && saved[0] == 0x81 && saved[1] == 0xa1 &&
                  saved[2] == 'x' && saved[3] == 0xc6 &&
                  memcmp(saved + 8, compressed, (size_t)cbytes) == 0);
        /* Every strict prefix is truncated; none may leave a partial map. */
        for (int32_t length = 0; length < saved_len; length++) {
            mu_assert("ERROR: Could not install truncated metadata",
                      blosc2_vlmeta_update(sc, "b2dict_vlmeta", saved, length, NULL) >= 0);
            meta = NULL;
            mu_assert("ERROR: Truncated metadata accepted",
                      b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &meta) < 0 &&
                      meta == NULL);
        }
        uint8_t duplicate[4096];
        duplicate[0] = 0x82;
        memcpy(duplicate + 1, saved + 1, (size_t)saved_len - 1);
        memcpy(duplicate + saved_len, saved + 1, (size_t)saved_len - 1);
        mu_assert("ERROR: Could not install duplicate names",
                  blosc2_vlmeta_update(sc, "b2dict_vlmeta", duplicate, 2 * saved_len - 1, NULL) >= 0);
        meta = NULL;
        mu_assert("ERROR: Duplicate names accepted",
                  b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &meta) < 0 &&
                  meta == NULL);

        /* Discovery also works with a caller-provided EmbedStore. */
        blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
        storage.contiguous = true;
        blosc2_embed_store* estore = NULL;
        mu_assert("ERROR: Could not create supplied EmbedStore",
                  blosc2_embed_store_new(&estore, &storage,
                      BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE, BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0);
        mu_assert("ERROR: Could not install supplied metadata",
                  blosc2_vlmeta_add(estore->schunk, "b2dict_vlmeta", saved, saved_len, NULL) >= 0);
        blosc2_dict_store* supplied = NULL;
        mu_assert("ERROR: Could not adopt supplied EmbedStore",
                  blosc2_dict_store_new(&supplied, NULL, estore, 0) == 0);
        mu_assert("ERROR: Supplied metadata was loaded eagerly",
                  supplied->vlmeta_state == B2_DS_VLMETA_UNLOADED && supplied->vlmeta == NULL);
        mu_assert("ERROR: Could not load supplied metadata",
                  blosc2_dict_store_get_vlmeta(supplied, &meta) == 0 &&
                  blosc2_store_vlmeta_exists(meta, "x") == 0);
        blosc2_dict_store_free(supplied);
        free(saved);
    }

    /* Exercise map16 and compressed bin32 payloads larger than 64 KiB. */
    blosc2_store_vlmeta* many = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create large metadata", many != NULL);
    uint8_t* large = malloc(70000);
    mu_assert("ERROR: Could not allocate large metadata", large != NULL);
    memset(large, 11, 70000);
    cp.clevel = 0;
    for (int i = 0; i < 16; i++) {
        char name[32];
        snprintf(name, sizeof(name), "%031d", i);
        mu_assert("ERROR: Could not add large metadata entry",
                  blosc2_store_vlmeta_add(many, name, large, 70000, &cp) == 0);
    }
    mu_assert("ERROR: Could not save large metadata",
              b2_store_vlmeta_save(ds->store_storage.estore, "b2dict_vlmeta", many) == 0);
    blosc2_store_vlmeta_free(many);
    many = NULL;
    mu_assert("ERROR: Could not load map16 metadata",
              b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &many) == 0 &&
              blosc2_store_vlmeta_get_length(many) == 16);
    uint8_t* decoded = NULL;
    int32_t decoded_len = 0;
    mu_assert("ERROR: Could not decode large entry",
              blosc2_store_vlmeta_get(many, "0000000000000000000000000000000",
                                      &decoded, &decoded_len) == 0 &&
              decoded_len == 70000 && memcmp(decoded, large, 70000) == 0);
    free(decoded);
    free(large);
    blosc2_store_vlmeta_free(many);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_lazy_errors(void) {
    mu_assert("ERROR: Could not create lazy DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    /* Bad documents must be rejected only when accessed, not on open/export. */
    const uint8_t bad[][12] = {
        {0xc0}, {0xde}, {0xdf, 0, 0}, {0x81}, {0x81, 0xa0},
        {0x81, 0xa1, 0}, {0x81, 0xa1, 'x', 0xc4},
        {0x81, 0xa1, 'x', 0xc4, 0}, {0x81, 0xa1, 'x', 0xc4, 1, 0},
        {0x81, 0xa1, 'x', 0xc6, 0x7f, 0xff, 0xff, 0xff},
        {0x80, 0}, {0xdf, 0, 0, 0x20, 1}, {'B', '2', 'V', 'M'},
        {0x81, 0xa1, 'x', 0xa1, 'v'}, {0x81, 0xd9, 32},
    };
    const size_t lengths[] = {1, 1, 3, 1, 2, 3, 4, 5, 6, 8, 2, 5, 4, 5, 3};
    blosc2_schunk* sc = ds->store_storage.estore->schunk;
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        mu_assert("ERROR: Could not install corrupt document",
                  (i == 0 ? blosc2_vlmeta_add(sc, "b2dict_vlmeta", (uint8_t*)bad[i],
                                               (int32_t)lengths[i], NULL)
                          : blosc2_vlmeta_update(sc, "b2dict_vlmeta", (uint8_t*)bad[i],
                                                  (int32_t)lengths[i], NULL)) >= 0);
        void* buffer = NULL;
        size_t size = 0;
        /* Simulate an untouched source before exporting the corrupt document. */
        ds->vlmeta_state = B2_DS_VLMETA_UNLOADED;
        mu_assert("ERROR: Could not export unloaded corrupt metadata",
                  blosc2_dict_store_to_buffer(ds, &buffer, &size) == 0);
        blosc2_dict_store* opened = NULL;
        mu_assert("ERROR: Opening inspected corrupt metadata",
                  blosc2_dict_store_from_buffer(&opened, buffer, size) == 0 &&
                  opened->vlmeta_state == B2_DS_VLMETA_UNLOADED && opened->vlmeta == NULL);
        for (int retry = 0; retry < 2; retry++) {
            blosc2_store_vlmeta* meta = NULL;
            mu_assert("ERROR: Invalid metadata accepted or state lost on failure",
                      blosc2_dict_store_get_vlmeta(opened, &meta) < 0 && meta == NULL &&
                      opened->vlmeta_state == B2_DS_VLMETA_UNLOADED && opened->vlmeta == NULL);
        }
        blosc2_dict_store_free(opened);
        free(buffer);
    }
    /* A failed load is retryable after the source has been repaired. */
    uint8_t empty = 0x80;
    mu_assert("ERROR: Could not repair metadata",
              blosc2_vlmeta_update(sc, "b2dict_vlmeta", &empty, 1, NULL) >= 0);
    blosc2_store_vlmeta* meta = NULL;
    mu_assert("ERROR: Could not retry repaired metadata",
              blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && meta != NULL &&
              blosc2_store_vlmeta_get_length(meta) == 0);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_unloaded(void) {
    mu_assert("ERROR: Could not create lazy test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    for (int kind = 0; kind < 2; kind++) {
        char path[512], exported[512];
        snprintf(path, sizeof(path), "%s/lazy.%s", vlmeta_dir, kind == 0 ? "b2d" : "b2z");
        snprintf(exported, sizeof(exported), "%s/exported.%s", vlmeta_dir, kind == 0 ? "b2z" : "b2d");
        mu_assert("ERROR: Could not create lazy disk DictStore",
                  blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
        blosc2_store_vlmeta* meta = s_vlmeta_make("l");
        mu_assert("ERROR: Could not attach lazy metadata",
                  meta != NULL && blosc2_dict_store_set_vlmeta(ds, meta) == 0);
        mu_assert("ERROR: Could not persist lazy metadata", blosc2_dict_store_close(ds) == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen lazy metadata",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        mu_assert("ERROR: Could not export unloaded metadata",
                  (kind == 0 ? blosc2_dict_store_to_b2z(ds, (const uint8_t*)exported)
                             : blosc2_dict_store_to_b2d(ds, (const uint8_t*)exported)) == 0);
        mu_assert("ERROR: Export materialized metadata",
                  ds->vlmeta == NULL && ds->vlmeta_state == B2_DS_VLMETA_UNLOADED);
        mu_assert("ERROR: Could not close unloaded metadata", blosc2_dict_store_close(ds) == 0);
        mu_assert("ERROR: Close materialized metadata", ds->vlmeta == NULL);
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen unloaded export",
                  blosc2_dict_store_open(&ds, (const uint8_t*)exported, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Export lost unloaded metadata",
                  blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && s_vlmeta_check(meta, "l"));
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen closed unloaded source",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        mu_assert("ERROR: Close lost unloaded metadata",
                  ds->vlmeta_state == B2_DS_VLMETA_UNLOADED);
        meta = s_vlmeta_make("n");
        mu_assert("ERROR: Could not replace unloaded metadata",
                  meta != NULL && blosc2_dict_store_set_vlmeta(ds, meta) == 0);
        mu_assert("ERROR: Could not save replacement", blosc2_dict_store_close(ds) == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen replacement",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        mu_assert("ERROR: Replacement did not persist",
                  blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && s_vlmeta_check(meta, "n"));
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen for unloaded deletion",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        mu_assert("ERROR: Could not delete unloaded metadata",
                  ds->vlmeta == NULL && blosc2_dict_store_delete_vlmeta(ds) == 0 &&
                  ds->vlmeta_state == B2_DS_VLMETA_ABSENT);
        mu_assert("ERROR: Could not save unloaded deletion", blosc2_dict_store_close(ds) == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen after unloaded deletion",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Unloaded deletion was not persisted",
                  blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && meta == NULL);
        blosc2_dict_store_free(ds);
        ds = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_msgpack_tags(void) {
    mu_assert("ERROR: Could not create MessagePack tag DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    blosc2_store_vlmeta* original = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not allocate tag metadata", original != NULL);
    uint8_t input[128];
    for (size_t i = 0; i < sizeof(input); i++) input[i] = (uint8_t)i;
    mu_assert("ERROR: Could not add tag metadata",
              blosc2_store_vlmeta_add(original, "x", input, sizeof(input), NULL) == 0);
    mu_assert("ERROR: Could not serialize tag metadata",
              b2_store_vlmeta_save(ds->store_storage.estore, "b2dict_vlmeta", original) == 0);
    blosc2_store_vlmeta_free(original);
    blosc2_schunk* sc = ds->store_storage.estore->schunk;
    uint8_t* packed = NULL;
    int32_t packed_len = 0;
    mu_assert("ERROR: Could not read tag fixture",
              blosc2_vlmeta_get(sc, "b2dict_vlmeta", &packed, &packed_len) == 0);
    mu_assert("ERROR: Unexpected tag fixture layout",
              packed_len > 8 && packed[0] == 0x81 && packed[1] == 0xa1 &&
              packed[2] == 'x' && packed[3] == 0xc6);

    /* Exhaust every byte tag at the map, key and value positions. With the
     * remaining bytes fixed, only the original tag is a valid document. */
    const size_t positions[] = {0, 1, 3};
    for (size_t field = 0; field < ARRAY_SIZE(positions); field++) {
        size_t pos = positions[field];
        uint8_t expected = packed[pos];
        for (int tag = 0; tag <= UINT8_MAX; tag++) {
            packed[pos] = (uint8_t)tag;
            mu_assert("ERROR: Could not install MessagePack tag mutation",
                      blosc2_vlmeta_update(sc, "b2dict_vlmeta", packed, packed_len, NULL) >= 0);
            blosc2_store_vlmeta* loaded = NULL;
            int rc = b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &loaded);
            if (tag == expected) {
                mu_assert("ERROR: Original tag was rejected", rc == 0 && loaded != NULL);
                uint8_t* content = NULL;
                int32_t content_len = 0;
                mu_assert("ERROR: Tag fixture content changed",
                          blosc2_store_vlmeta_get(loaded, "x", &content, &content_len) == 0 &&
                          content_len == sizeof(input) && memcmp(content, input, sizeof(input)) == 0);
                free(content);
                blosc2_store_vlmeta_free(loaded);
            } else {
                mu_assert("ERROR: Invalid MessagePack tag accepted",
                          rc == BLOSC2_ERROR_DATA && loaded == NULL);
            }
        }
        packed[pos] = expected;
    }

    /* Invalid second entries must release a first, successfully inserted
     * entry. This covers partial-map cleanup, not just header rejection. */
    const struct {
        uint8_t bytes[10];
        size_t length;
    } suffixes[] = {
        {{0}, 0},                             /* Missing second entry. */
        {{0xa0}, 1},                          /* Empty name. */
        {{0xa3, 'a', 0, 'b'}, 4},              /* Embedded NUL. */
        {{0xd9, 32}, 2},                      /* Name over the limit. */
        {{0xdb, 0xff, 0xff, 0xff, 0xff}, 5},   /* Overflow-sized name. */
        {{0xa1, 'y', 0xc0}, 3},                /* Non-binary value. */
        {{0xa1, 'y', 0xc4, 0}, 4},             /* Empty Blosc buffer. */
        {{0xa1, 'y', 0xc5, 0xff, 0xff}, 5},
        {{0xa1, 'y', 0xc6, 0xff, 0xff, 0xff, 0xff}, 7},
    };
    uint8_t* partial = malloc((size_t)packed_len + 10);
    mu_assert("ERROR: Could not allocate partial-map fixture", partial != NULL);
    memcpy(partial, packed, (size_t)packed_len);
    partial[0] = 0x82;
    for (size_t i = 0; i < ARRAY_SIZE(suffixes); i++) {
        memcpy(partial + packed_len, suffixes[i].bytes, suffixes[i].length);
        mu_assert("ERROR: Could not install partial-map fixture",
                  blosc2_vlmeta_update(sc, "b2dict_vlmeta", partial,
                                      packed_len + (int32_t)suffixes[i].length, NULL) >= 0);
        blosc2_store_vlmeta* loaded = NULL;
        mu_assert("ERROR: Invalid partial map was accepted",
                  b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &loaded) ==
                      BLOSC2_ERROR_DATA && loaded == NULL);
    }
    free(partial);

    /* The MessagePack envelope remains valid while the inner Blosc header
     * advertises zero/negative nbytes or a compressed size inconsistent with
     * the bin length. Integers in the Blosc header are little-endian. */
    const size_t offsets[] = {
        BLOSC2_CHUNK_NBYTES, BLOSC2_CHUNK_NBYTES,
        BLOSC2_CHUNK_CBYTES, BLOSC2_CHUNK_CBYTES,
    };
    const uint8_t replacements[][4] = {
        {0, 0, 0, 0}, {0xff, 0xff, 0xff, 0xff},
        {0, 0, 0, 0}, {0xff, 0xff, 0xff, 0x7f},
    };
    for (size_t i = 0; i < ARRAY_SIZE(offsets); i++) {
        uint8_t saved[4];
        size_t pos = 8 + offsets[i];
        memcpy(saved, packed + pos, sizeof(saved));
        memcpy(packed + pos, replacements[i], sizeof(saved));
        mu_assert("ERROR: Could not install corrupt Blosc header",
                  blosc2_vlmeta_update(sc, "b2dict_vlmeta", packed, packed_len, NULL) >= 0);
        blosc2_store_vlmeta* loaded = NULL;
        mu_assert("ERROR: Corrupt Blosc header accepted",
                  b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &loaded) ==
                      BLOSC2_ERROR_DATA && loaded == NULL);
        memcpy(packed + pos, saved, sizeof(saved));
    }
    free(packed);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_corrupt_disk_recovery(void) {
    mu_assert("ERROR: Could not create recovery test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    for (int kind = 0; kind < 2; kind++) {
        for (int action = 0; action < 3; action++) {
            char path[512];
            snprintf(path, sizeof(path), "%s/recovery-%d.%s", vlmeta_dir, action,
                     kind == 0 ? "b2d" : "b2z");
            mu_assert("ERROR: Could not create corrupt disk DictStore",
                      blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
            /* A valid Blosc vlmetalayer containing invalid MessagePack. */
            uint8_t bad = 0xc0;
            mu_assert("ERROR: Could not install corrupt disk metadata",
                      blosc2_vlmeta_add(ds->store_storage.estore->schunk, "b2dict_vlmeta",
                                       &bad, 1, NULL) >= 0);
            mu_assert("ERROR: Could not flush corrupt fixture",
                      b2_store_persistence_flush(&ds->store_storage) == 0);
            blosc2_dict_store_free(ds);
            ds = NULL;
            mu_assert("ERROR: Disk open eagerly decoded corrupt metadata",
                      blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0 &&
                      ds->vlmeta_state == B2_DS_VLMETA_UNLOADED && ds->vlmeta == NULL);
            if (action == 0) {
                /* The exact same handle must recover from an actual failure,
                 * not merely from being in the initial UNLOADED state. */
                blosc2_store_vlmeta* loaded = NULL;
                mu_assert("ERROR: Corrupt disk metadata was accepted",
                          blosc2_dict_store_get_vlmeta(ds, &loaded) == BLOSC2_ERROR_DATA &&
                          loaded == NULL && ds->vlmeta_state == B2_DS_VLMETA_UNLOADED);
            }
            if (action < 2) {
                blosc2_store_vlmeta* replacement = s_vlmeta_make("fixed");
                mu_assert("ERROR: Could not replace corrupt unloaded metadata",
                          replacement != NULL && blosc2_dict_store_set_vlmeta(ds, replacement) == 0);
            } else {
                mu_assert("ERROR: Could not delete corrupt unloaded metadata",
                          blosc2_dict_store_delete_vlmeta(ds) == 0 &&
                          ds->vlmeta_state == B2_DS_VLMETA_ABSENT);
            }
            mu_assert("ERROR: Could not persist recovered metadata", blosc2_dict_store_close(ds) == 0);
            blosc2_dict_store_free(ds);
            ds = NULL;
            mu_assert("ERROR: Could not reopen recovered metadata",
                      blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
            blosc2_store_vlmeta* loaded = NULL;
            mu_assert("ERROR: Could not get recovered metadata",
                      blosc2_dict_store_get_vlmeta(ds, &loaded) == 0);
            mu_assert("ERROR: Recovered metadata did not persist",
                      action < 2 ? s_vlmeta_check(loaded, "fixed") : loaded == NULL);
            blosc2_dict_store_free(ds);
            ds = NULL;
        }
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_readonly_mutation(void) {
    mu_assert("ERROR: Could not create read-only test directory", fs_create_tmp_dir(&vlmeta_dir) == 0);
    for (int kind = 0; kind < 2; kind++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/readonly.%s", vlmeta_dir, kind == 0 ? "b2d" : "b2z");
        mu_assert("ERROR: Could not create read-only fixture",
                  blosc2_dict_store_new(&ds, (const uint8_t*)path, NULL, 0) == 0);
        blosc2_store_vlmeta* meta = s_vlmeta_make("ro");
        mu_assert("ERROR: Could not attach read-only fixture metadata",
                  meta != NULL && blosc2_dict_store_set_vlmeta(ds, meta) == 0);
        mu_assert("ERROR: Could not persist read-only fixture", blosc2_dict_store_close(ds) == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen read-only fixture",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Could not borrow read-only metadata",
                  blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && meta != NULL);
        uint8_t changed[] = {0, 1, 0, 255};
        mu_assert("ERROR: Could not change borrowed read-only metadata",
                  blosc2_store_vlmeta_update(meta, "ro0", changed, sizeof(changed), NULL) == 0);
        mu_assert("ERROR: Could not delete borrowed read-only entry",
                  blosc2_store_vlmeta_delete(meta, "ro1") == 1);
        mu_assert("ERROR: Could not close read-only fixture", blosc2_dict_store_close(ds) == 0);
        blosc2_dict_store_free(ds);
        ds = NULL;
        mu_assert("ERROR: Could not reopen after read-only mutation",
                  blosc2_dict_store_open(&ds, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Read-only mutation was persisted",
                  blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && s_vlmeta_check(meta, "ro"));
        blosc2_dict_store_free(ds);
        ds = NULL;
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_deferred_decompression(void) {
    mu_assert("ERROR: Could not create deferred-decompression DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    uint8_t input[4096];
    for (size_t i = 0; i < sizeof(input); i++) input[i] = (uint8_t)(i % 11);
    uint8_t compressed[sizeof(input) + BLOSC2_MAX_OVERHEAD];
    blosc2_cparams cp = blosc2_get_blosc2_cparams_defaults();
    cp.typesize = 1;
    cp.blocksize = 256;
    blosc2_context* ctx = blosc2_create_cctx(cp);
    mu_assert("ERROR: Could not create deferred-decompression context", ctx != NULL);
    int cbytes = blosc2_compress_ctx(ctx, input, sizeof(input), compressed, sizeof(compressed));
    blosc2_free_ctx(ctx);
    mu_assert("ERROR: Deferred fixture was not block-compressed",
              cbytes > BLOSC_EXTENDED_HEADER_LENGTH + 4 && (size_t)cbytes < sizeof(input) &&
              (compressed[2] & BLOSC_MEMCPYED) == 0);
    /* Keep a valid header but make the first block's offset impossible. */
    memset(compressed + BLOSC_EXTENDED_HEADER_LENGTH, 0xff, 4);
    size_t nbytes = 0;
    mu_assert("ERROR: Deferred fixture does not have a valid header",
              blosc1_cbuffer_validate(compressed, (size_t)cbytes, &nbytes) == 0 &&
              nbytes == sizeof(input));
    uint8_t packed[sizeof(compressed) + 8] = {0x81, 0xa1, 'x', 0xc6};
    for (int i = 0; i < 4; i++) packed[4 + i] = (uint8_t)((uint32_t)cbytes >> (24 - 8 * i));
    memcpy(packed + 8, compressed, (size_t)cbytes);
    blosc2_embed_store* estore = ds->store_storage.estore;
    mu_assert("ERROR: Could not install deferred fixture",
              blosc2_vlmeta_add(estore->schunk, "b2dict_vlmeta", packed, cbytes + 8, NULL) >= 0);
    /* Use the normal open path rather than assigning the lazy state directly. */
    void* snapshot = NULL;
    size_t snapshot_size = 0;
    blosc2_store_vlmeta* loaded = NULL;
    mu_assert("ERROR: Loading metadata eagerly decompressed its contents",
              b2_store_vlmeta_load(estore, "b2dict_vlmeta", &loaded) == 0 && loaded != NULL);
    mu_assert("ERROR: Could not attach compressed deferred metadata",
              blosc2_dict_store_set_vlmeta(ds, loaded) == 0);
    mu_assert("ERROR: Could not export deferred metadata",
              blosc2_dict_store_to_buffer(ds, &snapshot, &snapshot_size) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;
    mu_assert("ERROR: Could not open deferred metadata",
              blosc2_dict_store_from_buffer(&ds, snapshot, snapshot_size) == 0);
    mu_assert("ERROR: Getter eagerly decompressed the corrupt attribute",
              blosc2_dict_store_get_vlmeta(ds, &loaded) == 0 && loaded != NULL);
    for (int retry = 0; retry < 2; retry++) {
        uint8_t* content = NULL;
        int32_t content_len = 0;
        mu_assert("ERROR: Corrupt compressed attribute was accepted",
                  blosc2_store_vlmeta_get(loaded, "x", &content, &content_len) < 0 &&
                  content == NULL && content_len == 0);
        mu_assert("ERROR: Failed attribute read invalidated the container",
                  ds->vlmeta_state == B2_DS_VLMETA_LOADED && ds->vlmeta == loaded);
    }
    mu_assert("ERROR: Could not repair corrupt compressed attribute",
              blosc2_store_vlmeta_update(loaded, "x", input, sizeof(input), NULL) == 0);
    uint8_t* content = NULL;
    int32_t content_len = 0;
    mu_assert("ERROR: Repaired compressed attribute is unreadable",
              blosc2_store_vlmeta_get(loaded, "x", &content, &content_len) == 0 &&
              content_len == sizeof(input) && memcmp(content, input, sizeof(input)) == 0);
    free(content);
    blosc2_dict_store_free(ds);
    ds = NULL;
    free(snapshot);
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_import_validation(void) {
    mu_assert("ERROR: Could not create shared-validation DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    uint8_t input[] = {1, 0, 42, 255};
    uint8_t compressed[sizeof(input) + BLOSC2_MAX_OVERHEAD];
    int cbytes = blosc2_compress(5, 0, 1, input, sizeof(input), compressed, sizeof(compressed));
    mu_assert("ERROR: Could not compress shared-validation fixture", cbytes > 0);
    blosc2_schunk fixture = {0};
    blosc2_metalayer first = {.name = "a", .content = compressed, .content_len = cbytes};
    blosc2_metalayer second = {0};
    fixture.nvlmetalayers = 2;
    fixture.vlmetalayers[0] = &first;
    fixture.vlmetalayers[1] = &second;
    for (int kind = 0; kind < 8; kind++) {
        uint8_t damaged[sizeof(compressed)];
        memcpy(damaged, compressed, (size_t)cbytes);
        second = (blosc2_metalayer){.name = "b", .content = damaged, .content_len = cbytes};
        switch (kind) {
            case 1: second.name = "a"; break;  /* Duplicate after one valid entry. */
            case 2: second.name = ""; break;
            case 3: second.name = "01234567890123456789012345678901"; break;
            case 4: second.content_len = 1; break;
            case 5: memset(damaged + BLOSC2_CHUNK_NBYTES, 0, 4); break;
            case 6: memset(damaged + BLOSC2_CHUNK_CBYTES, 0, 4); break;
            case 7:
                second.content_len = blosc2_compress(5, 0, 1, input, 0, damaged, sizeof(damaged));
                mu_assert("ERROR: Could not create empty shared-validation value", second.content_len > 0);
                break;
        }
        uint8_t packed[256] = {0x82};
        size_t pos = 1;
        for (int i = 0; i < 2; i++) {
            const blosc2_metalayer* entry = fixture.vlmetalayers[i];
            size_t name_len = strlen(entry->name);
            if (name_len < 32) packed[pos++] = (uint8_t)(0xa0 | name_len);
            else {
                packed[pos++] = 0xd9;
                packed[pos++] = (uint8_t)name_len;
            }
            memcpy(packed + pos, entry->name, name_len);
            pos += name_len;
            packed[pos++] = 0xc6;
            for (int j = 0; j < 4; j++)
                packed[pos++] = (uint8_t)((uint32_t)entry->content_len >> (24 - 8 * j));
            memcpy(packed + pos, entry->content, (size_t)entry->content_len);
            pos += (size_t)entry->content_len;
        }
        blosc2_schunk* backing = ds->store_storage.estore->schunk;
        mu_assert("ERROR: Could not install shared-validation document",
                  (kind == 0 ? blosc2_vlmeta_add(backing, "b2dict_vlmeta", packed, (int32_t)pos, NULL)
                             : blosc2_vlmeta_update(backing, "b2dict_vlmeta", packed, (int32_t)pos, NULL)) >= 0);
        blosc2_store_vlmeta* from_schunk = NULL;
        blosc2_store_vlmeta* from_msgpack = NULL;
        int sc_rc = blosc2_store_vlmeta_from_schunk(&fixture, &from_schunk);
        int mp_rc = b2_store_vlmeta_load(ds->store_storage.estore, "b2dict_vlmeta", &from_msgpack);
        mu_assert("ERROR: SChunk and MessagePack compressed-value validation differ",
                  sc_rc == mp_rc && sc_rc == (kind == 0 ? 0 : BLOSC2_ERROR_DATA));
        if (kind == 0) {
            mu_assert("ERROR: Shared validation lost valid entries",
                      blosc2_store_vlmeta_get_length(from_schunk) == 2 &&
                      blosc2_store_vlmeta_get_length(from_msgpack) == 2);
            blosc2_store_vlmeta_free(from_schunk);
            blosc2_store_vlmeta_free(from_msgpack);
        } else {
            mu_assert("ERROR: Shared validation returned a partial map",
                      from_schunk == NULL && from_msgpack == NULL);
        }
    }
    return EXIT_SUCCESS;
}

static char* test_dict_store_vlmeta_reserved_namespace(void) {
    mu_assert("ERROR: Could not create reserved-namespace DictStore",
              blosc2_dict_store_new(&ds, NULL, NULL, 0) == 0);
    uint8_t input[] = {0, 42, 255};
    blosc2_store_vlmeta* meta = blosc2_store_vlmeta_new();
    mu_assert("ERROR: Could not create reserved-namespace metadata", meta != NULL);
    mu_assert("ERROR: DictStore user namespace incorrectly reserves SChunk names",
              blosc2_store_vlmeta_add(meta, "b2crypto", input, sizeof(input), NULL) == 0 &&
              blosc2_dict_store_set_vlmeta(ds, meta) == 0);
    void* snapshot = NULL;
    size_t snapshot_size = 0;
    mu_assert("ERROR: Could not serialize reserved-namespace DictStore",
              blosc2_dict_store_to_buffer(ds, &snapshot, &snapshot_size) == 0);
    blosc2_dict_store_free(ds);
    ds = NULL;
    mu_assert("ERROR: Could not reopen reserved-namespace DictStore",
              blosc2_dict_store_from_buffer(&ds, snapshot, snapshot_size) == 0);
    mu_assert("ERROR: Shared validation rejected a DictStore user name",
              blosc2_dict_store_get_vlmeta(ds, &meta) == 0 && meta != NULL);
    uint8_t* content = NULL;
    int32_t content_len = 0;
    mu_assert("ERROR: Reserved-namespace user value changed",
              blosc2_store_vlmeta_get(meta, "b2crypto", &content, &content_len) == 0 &&
              content_len == sizeof(input) && memcmp(content, input, sizeof(input)) == 0);
    free(content);
    blosc2_dict_store_free(ds);
    ds = NULL;
    free(snapshot);
    return EXIT_SUCCESS;
}

static char* all_tests(void) {
    RUN_TEST(test_dict_store_close_retry);
    RUN_TEST(test_dict_store_percent_keys);
    RUN_TEST(test_dict_store_member_window);
    /* Tests when the dict_store data structure only stores data in memory */
    RUN_TEST(test_dict_store_new_memory);
    RUN_TEST(test_dict_store_introspection_memory); // It also tests get_capacity/get_storage_type/get_open_mode
    RUN_TEST(test_dict_store_threshold);
    RUN_TEST(test_dict_store_set_memory); // It also tests the iterator
    RUN_TEST(test_dict_store_get_memory);
    RUN_TEST(test_dict_store_contains_key_memory);
    RUN_TEST(test_dict_store_overwrite_memory);
    RUN_TEST(test_dict_store_iter_count_memory);
    RUN_TEST(test_dict_store_remove_memory);
    RUN_TEST(test_dict_store_to_b2z_memory);
    RUN_TEST(test_dict_store_to_from_buffer); // It also tests to_buffer/from_buffer
    RUN_TEST(test_dict_store_invalid_params);

    /* b2z tests */
    RUN_TEST(test_dict_store_new_b2z);
    RUN_TEST(test_dict_store_set_b2z);
    RUN_TEST(test_dict_store_open_b2z);
    RUN_TEST(test_dict_store_remove_b2z);

    /* b2d tests */
    RUN_TEST(test_dict_store_new_b2d);
    RUN_TEST(test_dict_store_open_b2d);
    RUN_TEST(test_dict_store_remove_b2d);
    RUN_TEST(test_dict_store_remove_last_embedded);
    RUN_TEST(test_dict_store_to_b2z);
    RUN_TEST(test_dict_store_to_b2d);

    /* EmbedStore tests */
    RUN_TEST(test_dict_store_embed_basic);
    RUN_TEST(test_dict_store_embed_b2z);
    RUN_TEST(test_dict_store_embed_b2d);
    RUN_TEST(test_dict_store_embed_b2d_ops);
    RUN_TEST(test_dict_store_embed_b2z_ops);
    RUN_TEST(test_dict_store_embed_overwrite);
    RUN_TEST(test_dict_store_embed_empty_persist);
    RUN_TEST(test_dict_store_embed_buffer_roundtrip);
    RUN_TEST(test_dict_store_to_buffer_null_size);
    RUN_TEST(test_dict_store_close_b2z_preserves_original);
    RUN_TEST(test_dict_store_no_leftover_tmpdirs);
    RUN_TEST(test_dict_store_embed_threshold_key);
    RUN_TEST(test_dict_store_open_udio_with_embed);

    /* Store metadata tests */
    RUN_TEST(test_dict_store_vlmeta_import_validation);
    RUN_TEST(test_dict_store_vlmeta_reserved_namespace);
    RUN_TEST(test_dict_store_vlmeta_msgpack_tags);
    RUN_TEST(test_dict_store_vlmeta_corrupt_disk_recovery);
    RUN_TEST(test_dict_store_vlmeta_readonly_mutation);
    RUN_TEST(test_dict_store_vlmeta_deferred_decompression);
    RUN_TEST(test_dict_store_vlmeta_msgpack);
    RUN_TEST(test_dict_store_vlmeta_lazy_errors);
    RUN_TEST(test_dict_store_vlmeta_unloaded);
    RUN_TEST(test_dict_store_vlmeta_memory);
    RUN_TEST(test_dict_store_vlmeta_persist);
    RUN_TEST(test_dict_store_vlmeta_empty_and_delete);
    RUN_TEST(test_dict_store_vlmeta_buffer);
    RUN_TEST(test_dict_store_vlmeta_conversions);
    RUN_TEST(test_dict_store_vlmeta_modes);
    RUN_TEST(test_dict_store_vlmeta_mutate_through_get);

    RUN_TEST(test_key_encode);
    RUN_TEST(test_dict_store_can_close_multiple_times);

    return EXIT_SUCCESS;
}

int main(void) {
    blosc2_init();

    remove((const char*)archive_path);
    remove_dir_recursive(dir_path);

    s_setup_schunks();

    const char* result = all_tests();
    if (result != EXIT_SUCCESS) {
        printf("(%s)\n", result);
    } else {
        printf(" ALL TESTS PASSED");
    }
    printf("\tTests run: %d\n", tests_run);

    if (ds != NULL) {
        blosc2_dict_store_free(ds);
        ds = NULL;
    }

    for (size_t i = 0; i < SCHUNKS_SIZE; i+=1) {
        blosc2_schunk_free(b2_schunks[i]);
    }

    remove((const char*)archive_path);
    remove_dir_recursive(dir_path);

    blosc2_destroy();
    return result != EXIT_SUCCESS;
}
