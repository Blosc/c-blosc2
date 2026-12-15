/*
 * Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
 * License: BSD 3-Clause (see LICENSE.txt)
 */
#include <blosc2.h>
#include <stores.h>
#include "utils/filesystem.h"
#include "utils/stores.h"
#include "utils/ziputils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int write_file(const char* root, const char* relative) {
    char* path = NULL;
    int rc = fs_path_join(root, relative, &path);
    if (rc < 0) return rc;
    rc = fs_create_dir_recursive(path);
    if (rc >= 0) {
        FILE* file = fopen(path, "wb");
        if (file == NULL) rc = BLOSC2_ERROR_FILE_OPEN;
        else {
            if (fwrite("contents", 1, 8, file) != 8) rc = BLOSC2_ERROR_FILE_WRITE;
            if (fclose(file) != 0) rc = BLOSC2_ERROR_FILE_WRITE;
        }
    }
    free(path);
    return rc;
}

typedef struct {
    size_t top;
    size_t nested;
    size_t embed;
    int64_t embed_length;
    bool unexpected;
} path_context;

static int collect(void* opaque, const char* relative, int64_t size) {
    path_context* ctx = opaque;
    if (!fs_relative_path_is_valid(relative) || size < 0) ctx->unexpected = true;
    if (strcmp(relative, "top.b2f") == 0) ctx->top++;
    else if (strcmp(relative, "group/data.b2f") == 0) ctx->nested++;
    else if (strcmp(relative, "embed.b2e") == 0) {
        ctx->embed++;
        ctx->embed_length = size;
    }
    else ctx->unexpected = true;
    return BLOSC2_ERROR_SUCCESS;
}

static int collect_zip(zip_archive* archive, void* opaque, zip_entry* entry) {
    (void)archive;
    int rc = collect(opaque, (const char*)entry->filename, (int64_t)entry->length);
    free(entry->filename);
    return rc;
}

static int collect_store(void* opaque, b2_store_disk_entry* entry) {
    int rc = collect(opaque, (const char*)entry->filename, (int64_t)entry->length);
    free(entry->filename);
    return rc;
}

static int stop_enumeration(void* ctx, const char* relative, int64_t size) {
    (void)ctx;
    (void)relative;
    (void)size;
    return BLOSC2_ERROR_FAILURE;
}

static bool prefix_rejects_short_file(const char* path, int64_t length) {
    zip_archive archive = {0};
    if (!ziputils_writer_init_heap(&archive)) return false;
    bool rejected = !ziputils_writer_add_file_prefix(&archive, (const uint8_t*)"member", path, length);
    ziputils_writer_end(&archive);
    return rejected;
}

/* Deliberately malformed names are written through the low-level ZIP wrapper.
   The store's materialization boundary must reject them without publishing. */
static int reject_archive(const char* destination, const uint8_t* embed, size_t embed_size,
                          const char* member, bool duplicate) {
    zip_archive archive = {0};
    void* buffer = NULL;
    size_t size = 0;
    int rc = BLOSC2_ERROR_FAILURE;
    if (!ziputils_writer_init_heap(&archive)) return rc;
    /* miniz's writer rejects absolute names itself. Use a same-size placeholder
       and replace it in the local and central headers to model an external ZIP. */
    char* stored_name = malloc(strlen(member) + 1);
    if (stored_name == NULL) {
        ziputils_writer_end(&archive);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    strcpy(stored_name, member);
    if (stored_name[0] == '/') stored_name[0] = 'x';
    bool ok = ziputils_writer_add_entry(&archive, b2e_name, (void*)embed, embed_size) &&
              ziputils_writer_add_entry(&archive, (const uint8_t*)stored_name, (void*)"contents", 8);
    if (ok && duplicate) {
        ok = ziputils_writer_add_entry(&archive, (const uint8_t*)member, (void*)"changed", 7);
    }
    if (ok) ok = ziputils_writer_finalize_heap(&archive, &buffer, &size);
    ziputils_writer_end(&archive);
    if (ok) {
        if (member[0] == '/') {
            size_t length = strlen(member);
            for (size_t i = 0; i + length <= size; i++) {
                if (memcmp((uint8_t*)buffer + i, stored_name, length) == 0)
                    memcpy((uint8_t*)buffer + i, member, length);
            }
        }
        rc = b2_store_to_b2d_from_buffer(buffer, size, (const uint8_t*)destination);
        if (rc >= 0 || fs_file_exists(destination) != BLOSC2_ERROR_NOT_FOUND)
            rc = BLOSC2_ERROR_FAILURE;
        else rc = BLOSC2_ERROR_SUCCESS;
    }
    free(buffer);
    free(stored_name);
    return rc;
}

int main(void) {
    blosc2_init();
    int result = EXIT_FAILURE;
    char *root = NULL, *directory = NULL, *trailing = NULL, *archive_path = NULL;
    char *embed_path = NULL, *bad_destination = NULL, *physical = NULL;
    uint8_t* embed_buffer = NULL;
    size_t embed_size = 0;
    blosc2_embed_store* embed = NULL;
    b2_store_persistence opened = {0};
    blosc2_io io = blosc2_get_blosc2_io_defaults();
#define CHECK(condition, message) do { \
    if (!(condition)) { fprintf(stderr, "ERROR: %s\n", message); goto cleanup; } \
} while (0)
    const char* invalid[] = {"", "/", "/absolute", "../escape", "a/../b", "./a",
                             "a//b", "a/", "a\\b", "\\absolute", "C:/file"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        CHECK(!fs_relative_path_is_valid(invalid[i]), "Invalid member name accepted");
    }
    CHECK(fs_relative_path_is_valid("group/data.b2f"), "Canonical member rejected");
    const struct {
        const char* base;
        const char* relative;
        const char* expected;
    } joins[] = {
        {"", "", ""},
        {"", "file", "file"},
        {"base", "", "base/"},
        {"base/", "", "base/"},
        {"base/", "file", "base/file"},
        {"/", "group/file", "/group/file"},
    };
    for (size_t i = 0; i < sizeof(joins) / sizeof(joins[0]); i++) {
        CHECK(fs_path_join(joins[i].base, joins[i].relative, &physical) == 0,
              "Could not join path edge case");
        size_t length = strlen(joins[i].expected);
        CHECK(strlen(physical) == length, "Joined path has incorrect length");
        for (size_t j = 0; j < length; j++) {
            char expected_char = joins[i].expected[j] == '/' ? PATH_SEPARATOR : joins[i].expected[j];
            CHECK(physical[j] == expected_char, "Joined path differs from expected native path");
        }
        free(physical);
        physical = NULL;
    }
    CHECK(fs_path_join("nonexistent-base", "group/data.b2f", &physical) == 0,
          "String composition unexpectedly required filesystem access");
    const char* expected = "nonexistent-base/group/data.b2f";
#ifdef _WIN32
    expected = "nonexistent-base\\group\\data.b2f";
#endif
    CHECK(strcmp(physical, expected) == 0, "Joined path does not use native separators");
    free(physical);
    physical = NULL;
    CHECK(fs_create_tmp_dir(&root) == 0, "Could not create fixture directory");
    CHECK(fs_path_join(root, "source folder.b2d", &directory) == 0, "Could not join native base");
    CHECK(fs_mkdir(directory) == 0, "Could not create source directory");
    CHECK(fs_path_join(directory, "", &trailing) == 0, "Could not add trailing separator");
    CHECK(fs_path_join(root, "result.b2z", &archive_path) == 0, "Could not build archive path");
    CHECK(fs_path_join(root, "rejected.b2d", &bad_destination) == 0, "Could not build destination");
    CHECK(write_file(directory, "top.b2f") == 0 &&
          write_file(directory, "group/data.b2f") == 0, "Could not write fixture members");
    CHECK(blosc2_embed_store_new(&embed, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                                BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) == 0, "Could not create EmbedStore");
    CHECK(blosc2_embed_store_flush(embed) == 0, "Could not flush EmbedStore");
    CHECK(blosc2_embed_store_to_buffer(embed, &embed_buffer, &embed_size) == 0, "Could not serialize EmbedStore");
    CHECK(fs_path_join(directory, "embed.b2e", &embed_path) == 0, "Could not build EmbedStore path");
    CHECK(blosc2_embed_store_to_file(embed, (const uint8_t*)embed_path) >= 0, "Could not write EmbedStore");
    /* Simulate Windows mmap padding on every platform. The ZIP must contain
       the logical frame only, not the physical file's trailing reservation. */
    FILE* padded = fopen(embed_path, "ab");
    CHECK(padded != NULL, "Could not open EmbedStore for padding");
    uint8_t padding[4096] = {0};
    bool padded_ok = fwrite(padding, 1, sizeof(padding), padded) == sizeof(padding);
    if (fclose(padded) != 0) padded_ok = false;
    CHECK(padded_ok, "Could not pad the EmbedStore fixture");
    CHECK(prefix_rejects_short_file(embed_path, (int64_t)embed_size + sizeof(padding) + 1),
          "Bounded ZIP writer accepted a source shorter than the requested length");

    path_context ctx = {0};
    CHECK(fs_directory_foreach(trailing, true, collect, &ctx) == 0 &&
          !ctx.unexpected && ctx.top == 1 && ctx.nested == 1 && ctx.embed == 1,
          "Recursive enumeration changed member names");
    ctx = (path_context){0};
    CHECK(fs_directory_foreach(directory, false, collect, &ctx) == 0 &&
          !ctx.unexpected && ctx.top == 1 && ctx.nested == 0 && ctx.embed == 1,
          "Flat enumeration descended into subdirectories");
    CHECK(fs_directory_foreach(directory, true, stop_enumeration, NULL) == BLOSC2_ERROR_FAILURE,
          "Enumeration did not propagate callback error");
    /* A borrowed source handle permits exercising a trailing separator without
       transferring ownership of the fixture path or EmbedStore. */
    b2_store_persistence source = {.urlpath = (uint8_t*)trailing, .estore = embed,
        .storage_type = BLOSC2_STORE_B2D, .mode = BLOSC2_STORE_OPEN_MODE_RDONLY};
    CHECK(b2_store_persistence_to_b2z(&source, (const uint8_t*)archive_path) == 0,
          "Could not archive directory with trailing separator");
    ctx = (path_context){0};
    CHECK(ziputils_reader_file_foreach((const uint8_t*)archive_path, &ctx, collect_zip) == 0 &&
          !ctx.unexpected && ctx.top == 1 && ctx.nested == 1 && ctx.embed == 1,
          "ZIP names were truncated or contain native separators");
    CHECK(ctx.embed_length == (int64_t)embed_size, "ZIP included EmbedStore mmap padding");
    const blosc2_store_open_mode modes[] = {BLOSC2_STORE_OPEN_MODE_RDONLY, BLOSC2_STORE_OPEN_MODE_RDWR};
    for (size_t i = 0; i < 2; i++) {
        ctx = (path_context){0};
        CHECK(b2_store_persistence_open_recursive(&opened, BLOSC2_STORE_B2Z,
              (const uint8_t*)archive_path, modes[i], &io, collect_store, &ctx) == 0,
              "Could not reopen archive");
        CHECK(!ctx.unexpected && ctx.top == 1 && ctx.nested == 1 && ctx.embed == 0,
              "Indexed names differ between open modes");
        if (modes[i] == BLOSC2_STORE_OPEN_MODE_RDWR) {
            CHECK(fs_path_join((const char*)opened.tmpdir, "group/data.b2f", &physical) == 0,
                  "Could not resolve extracted member");
            CHECK(fs_file_exists(physical) == 0, "Nested member was not extracted");
            free(physical);
            physical = NULL;
        }
        if (modes[i] == BLOSC2_STORE_OPEN_MODE_RDWR) {
            size_t length = strlen((const char*)opened.tmpdir) + 1;
            physical = malloc(length);
            CHECK(physical != NULL, "Could not copy working directory path");
            memcpy(physical, opened.tmpdir, length);
            CHECK(b2_store_persistence_flush(&opened) == 0, "Could not publish B2Z");
            CHECK(opened.tmpdir != NULL && fs_file_exists(physical) == 0,
                  "Flush removed the live working directory");
            CHECK(b2_store_persistence_flush(&opened) == 0, "Repeated flush lost its working directory");
            b2_store_persistence_destroy(&opened);
            CHECK(fs_file_exists(physical) == BLOSC2_ERROR_NOT_FOUND,
                  "Destroy left the working directory behind");
            free(physical);
            physical = NULL;
        } else {
            b2_store_persistence_destroy(&opened);
        }
    }
    const char* invalid_members[] = {"../escape.b2f", "a/../b.b2f", "group\\data.b2f",
                                      "/absolute.b2f", "a//b.b2f", "embed.b2e/child.b2f"};
    for (size_t i = 0; i < sizeof(invalid_members) / sizeof(invalid_members[0]); i++) {
        CHECK(reject_archive(bad_destination, embed_buffer, embed_size, invalid_members[i], false) == 0,
              "Unsafe archive was published");
    }
    CHECK(reject_archive(bad_destination, embed_buffer, embed_size, "duplicate.b2f", true) == 0,
          "Duplicate member overwrote an extracted file");
    CHECK(ziputils_reader_file_foreach((const uint8_t*)bad_destination, &ctx, collect_zip) ==
          BLOSC2_ERROR_FILE_OPEN, "Missing archive was reported as an empty successful enumeration");
#ifdef _WIN32
    const char* windows_invalid[] = {"NUL.b2f", "CON", "group/file:stream", "group./data", "data "};
    for (size_t i = 0; i < sizeof(windows_invalid) / sizeof(windows_invalid[0]); i++) {
        CHECK(!fs_relative_path_is_valid(windows_invalid[i]),
              "Windows-only path restriction was not enforced at validation");
    }
    CHECK(fs_path_join(directory, "GROUP/data.b2f", &physical) == 0,
          "Path composition unexpectedly checked existing component spelling");
    free(physical);
    physical = NULL;
#else
    char* link_path = NULL;
    CHECK(fs_path_join(directory, "cycle", &link_path) == 0, "Could not build symlink path");
    int link_rc = symlink(directory, link_path);
    free(link_path);
    CHECK(link_rc == 0, "Could not create directory symlink");
    ctx = (path_context){0};
    int enum_rc = fs_directory_foreach(directory, true, collect, &ctx);
    CHECK(fs_path_join(directory, "cycle", &link_path) == 0, "Could not rebuild symlink path");
    int unlink_rc = unlink(link_path);
    free(link_path);
    CHECK(unlink_rc == 0, "Could not remove directory symlink");
    CHECK(enum_rc == 0 && !ctx.unexpected && ctx.top == 1 && ctx.nested == 1 && ctx.embed == 1,
          "Enumeration followed a directory symlink");
#endif
    puts("PASSED: canonical store paths and native filesystem boundary.");
    result = EXIT_SUCCESS;
cleanup:
    b2_store_persistence_destroy(&opened);
    if (embed != NULL) blosc2_embed_store_free(embed);
    free(embed_buffer);
    free(physical);
    if (root != NULL && fs_remove_dir_recursive(root) < 0) result = EXIT_FAILURE;
    free(root);
    free(directory);
    free(trailing);
    free(archive_path);
    free(embed_path);
    free(bad_destination);
    blosc2_destroy();
    return result;
}
