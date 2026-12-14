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

/* Raw DEFLATE representation of "x"; no runtime compressor is required. */
static const uint8_t compressed_x[] = {0xab, 0x00, 0x00};

static bool add_compressed(zip_archive* zip, const char* name) {
    const uint8_t x = 'x';
    return mz_zip_writer_add_mem_ex(&zip->archive, name, compressed_x, sizeof(compressed_x),
        NULL, 0, MZ_ZIP_FLAG_COMPRESSED_DATA,
        1, (mz_uint32)mz_crc32(MZ_CRC32_INIT, &x, 1));
}

static bool create_fixture(const char* path, bool compressed_embed) {
    blosc2_embed_store* embed = NULL;
    blosc2_schunk* schunk = NULL;
    uint8_t *embed_buffer = NULL, *frame = NULL;
    size_t embed_size = 0;
    bool frame_owned = false, writing = false, ok = false;
    zip_archive zip = {0};
    blosc2_storage storage = {.contiguous = true};
    uint8_t bytes[4] = {1, 2, 3, 4};
    if (blosc2_embed_store_new(&embed, NULL, BLOSC2_EMBED_STORE_DEFAULT_CHUNKSIZE,
                               BLOSC2_EMBED_STORE_DEFAULT_BLOCKSIZE) < 0) goto cleanup;
    if (blosc2_embed_store_to_buffer(embed, &embed_buffer, &embed_size) < 0) goto cleanup;
    schunk = blosc2_schunk_new(&storage);
    if (schunk == NULL || blosc2_schunk_append_buffer(schunk, bytes, sizeof(bytes)) < 0) goto cleanup;
    int64_t frame_size = blosc2_schunk_to_buffer(schunk, &frame, &frame_owned);
    if (frame_size < 0 || !ziputils_writer_init_file(&zip, (const uint8_t*)path)) goto cleanup;
    writing = true;
    if (!ziputils_writer_add_entry(&zip, (const uint8_t*)"good.b2frame", frame, (size_t)frame_size) ||
        !add_compressed(&zip, "ignored.b2frame") ||
        !ziputils_writer_add_entry(&zip, (const uint8_t*)"nested/good.b2frame", frame, (size_t)frame_size) ||
        !add_compressed(&zip, "nested/ignored.b2frame")) goto cleanup;
    /* Put embed last to exercise cleanup after earlier entries were extracted. */
    if (compressed_embed) {
        if (!add_compressed(&zip, "embed.b2e")) goto cleanup;
    } else if (!ziputils_writer_add_entry(&zip, b2e_name, embed_buffer, embed_size)) goto cleanup;
    ok = ziputils_writer_finalize_file(&zip);
cleanup:
    if (writing) ziputils_writer_end(&zip);
    if (frame_owned) free(frame);
    free(embed_buffer);
    if (schunk != NULL) blosc2_schunk_free(schunk);
    if (embed != NULL) blosc2_embed_store_free(embed);
    return ok;
}

typedef struct {
    size_t count;
    bool unexpected;
} entry_context;

static int on_entry(void* opaque, b2_store_disk_entry* entry) {
    entry_context* ctx = opaque;
    const char* name = (const char*)entry->filename;
    if (strcmp(name, "good.b2frame") != 0 && strcmp(name, "nested/good.b2frame") != 0)
        ctx->unexpected = true;
    ctx->count++;
    free(entry->filename);
    return BLOSC2_ERROR_SUCCESS;
}

int main(void) {
    blosc2_init();
    int result = EXIT_FAILURE;
    char *directory = NULL, *path = NULL, *bad_path = NULL, *ignored_path = NULL;
    b2_store_persistence persistence = {0};
    blosc2_io io = blosc2_get_blosc2_io_defaults();
    blosc2_tree_store* tree = NULL;
    blosc2_dict_store* dict = NULL;
#define CHECK(condition, message) do { \
    if (!(condition)) { fprintf(stderr, "ERROR: %s\n", message); goto cleanup; } \
} while (0)
    CHECK(fs_create_tmp_dir(&directory) == 0, "Could not create fixture directory");
    CHECK(fs_path_join(directory, "mixed.b2z", &path) == 0, "Could not build fixture path");
    CHECK(fs_path_join(directory, "bad_embed.b2z", &bad_path) == 0, "Could not build bad fixture path");
    CHECK(create_fixture(path, false), "Could not create mixed ZIP fixture");
    CHECK(create_fixture(bad_path, true), "Could not create compressed EmbedStore fixture");
    const blosc2_store_open_mode modes[] = {BLOSC2_STORE_OPEN_MODE_RDONLY, BLOSC2_STORE_OPEN_MODE_RDWR};
    for (size_t m = 0; m < 2; m++) {
        for (int recursive = 0; recursive < 2; recursive++) {
            entry_context ctx = {0};
            int rc = recursive
                ? b2_store_persistence_open_recursive(&persistence, BLOSC2_STORE_B2Z,
                    (const uint8_t*)path, modes[m], &io, on_entry, &ctx)
                : b2_store_persistence_open(&persistence, BLOSC2_STORE_B2Z,
                    (const uint8_t*)path, modes[m], &io, on_entry, &ctx);
            CHECK(rc == 0, "Mixed ZIP should open successfully");
            CHECK(!ctx.unexpected && ctx.count == (recursive ? 2u : 1u),
                  "Compressed ZIP members reached the index callback");
            if (modes[m] == BLOSC2_STORE_OPEN_MODE_RDWR) {
                CHECK(fs_path_join((const char*)persistence.tmpdir, "ignored.b2frame", &ignored_path) == 0,
                      "Could not build ignored member path");
                CHECK(fs_file_exists(ignored_path) == BLOSC2_ERROR_NOT_FOUND, "Compressed member was extracted");
                free(ignored_path);
                ignored_path = NULL;
            }
            b2_store_persistence_destroy(&persistence);
            ctx = (entry_context){0};
            rc = recursive
                ? b2_store_persistence_open_recursive(&persistence, BLOSC2_STORE_B2Z,
                    (const uint8_t*)bad_path, modes[m], &io, on_entry, &ctx)
                : b2_store_persistence_open(&persistence, BLOSC2_STORE_B2Z,
                    (const uint8_t*)bad_path, modes[m], &io, on_entry, &ctx);
            CHECK(rc == BLOSC2_ERROR_FILE_OPEN, "Compressed EmbedStore must fail with FILE_OPEN");
            CHECK(persistence.estore == NULL && persistence.tmpdir == NULL && persistence.urlpath == NULL,
                  "Failed open did not release persistence resources");
            CHECK(blosc2_tree_store_open(&tree, (const uint8_t*)bad_path, modes[m]) == BLOSC2_ERROR_FILE_OPEN &&
                  tree == NULL, "TreeStore did not propagate compressed EmbedStore error");
            CHECK(blosc2_dict_store_open(&dict, (const uint8_t*)bad_path, modes[m]) == BLOSC2_ERROR_FILE_OPEN &&
                  dict == NULL, "DictStore did not propagate compressed EmbedStore error");
        }
        CHECK(blosc2_tree_store_open(&tree, (const uint8_t*)path, modes[m]) == 0,
              "TreeStore could not open mixed ZIP");
        CHECK(blosc2_tree_store_get_length(tree) == 2 &&
              !blosc2_tree_store_contains_key(tree, (const uint8_t*)"/ignored"),
              "TreeStore indexed a compressed entry");
        blosc2_store_value value = {0};
        CHECK(blosc2_tree_store_get(tree, (const uint8_t*)"/good", &value) == 0,
              "Stored TreeStore entry could not be read");
        blosc2_store_value_free(&value);
        blosc2_tree_store_free(tree);
        tree = NULL;
        CHECK(blosc2_dict_store_open(&dict, (const uint8_t*)path, modes[m]) == 0,
              "DictStore could not open mixed ZIP");
        CHECK(blosc2_dict_store_get_length(dict) == 1 &&
              !blosc2_dict_store_contains_key(dict, (const uint8_t*)"ignored"),
              "DictStore indexed a compressed entry");
        blosc2_dict_store_free(dict);
        dict = NULL;
    }
    puts("PASSED: compressed B2Z members skipped; compressed EmbedStore rejected.");
    result = EXIT_SUCCESS;
cleanup:
    blosc2_tree_store_free(tree);
    blosc2_dict_store_free(dict);
    b2_store_persistence_destroy(&persistence);
    free(ignored_path);
    if (directory != NULL && fs_remove_dir_recursive(directory) < 0) result = EXIT_FAILURE;
    free(path);
    free(bad_path);
    free(directory);
    blosc2_destroy();
    return result;
}
