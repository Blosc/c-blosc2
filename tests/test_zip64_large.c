/*
 * Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
 * License: BSD 3-Clause (see LICENSE.txt)
 *
 * Opt-in integration test: BLOSC2_TEST_ZIP64_5G=1 ./test_zip64_large
 * Writes a real, uncompressed 5 GiB entry. Allow at least 6 GiB free disk space.
 */
#include "utils/filesystem.h"
#include "utils/ziputils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LARGE_SIZE (UINT64_C(5) * 1024 * 1024 * 1024)

static size_t generate_data(void* opaque, mz_uint64 offset, void* buffer, size_t size) {
    (void)opaque;
    if (offset >= LARGE_SIZE) return 0;
    if (size > LARGE_SIZE - offset) size = (size_t)(LARGE_SIZE - offset);
    memset(buffer, 0x5a, size);
    return size;
}

static size_t verify_data(void* opaque, mz_uint64 offset, const void* buffer, size_t size) {
    mz_uint64* verified = opaque;
    if (offset != *verified || offset > LARGE_SIZE || size > LARGE_SIZE - offset) return 0;
    const unsigned char* bytes = buffer;
    for (size_t i = 0; i < size; i++) {
        if (bytes[i] != 0x5a) return 0;
    }
    *verified += size;
    return size;
}

int main(void) {
    const char* enabled = getenv("BLOSC2_TEST_ZIP64_5G");
    if (enabled == NULL || strcmp(enabled, "1") != 0) {
        puts("SKIPPED: set BLOSC2_TEST_ZIP64_5G=1 to run the real 5 GiB ZIP64 test.");
        return 0;
    }

    int result = 1;
    char *directory = NULL, *filename = NULL;
    zip_archive archive = {0};
    bool writing = false, reading = false;
    const char tail[] = "small entry after 5 GiB";
    char recovered[sizeof(tail)] = {0};
    mz_zip_archive_file_stat stat;
    mz_uint64 verified = 0;

#define CHECK(condition, message) do { \
    if (!(condition)) { fprintf(stderr, "ERROR: %s\n", message); goto cleanup; } \
} while (0)

    CHECK(sizeof(size_t) >= 8, "This large-file test requires a 64-bit build");
    CHECK(fs_create_tmp_dir(&directory) == 0, "Could not create temporary directory");
    CHECK(fs_path_join(directory, "large.zip", &filename) == 0, "Could not build ZIP path");
    CHECK(ziputils_writer_init_file(&archive, (const uint8_t*)filename), "Could not initialize ZIP64 writer");
    writing = true;
    CHECK(mz_zip_writer_add_read_buf_callback(&archive.archive, "large.bin",
              generate_data, NULL, LARGE_SIZE, NULL, NULL, 0, MZ_NO_COMPRESSION,
              NULL, 0, NULL, 0), "Could not write the 5 GiB entry");
    CHECK(ziputils_writer_add_entry(&archive, (const uint8_t*)"tail.txt",
                                    (void*)tail, sizeof(tail)), "Could not write trailing entry");
    CHECK(ziputils_writer_finalize_file(&archive), "Could not finalize ZIP64 archive");
    ziputils_writer_end(&archive);
    writing = false;

    CHECK(ziputils_validate_file((const uint8_t*)filename), "ZIP header validation failed");
    CHECK(ziputils_reader_init_file(&archive, (const uint8_t*)filename), "Could not reopen ZIP64 archive");
    reading = true;
    CHECK(archive.archive.m_archive_size > LARGE_SIZE, "ZIP is not physically larger than 5 GiB");
    CHECK(archive.archive.m_total_files == 2, "Wrong number of entries");
    CHECK(mz_zip_reader_file_stat(&archive.archive, 0, &stat), "Could not stat large entry");
    CHECK(stat.m_uncomp_size == LARGE_SIZE && stat.m_comp_size == LARGE_SIZE,
          "Large entry sizes were truncated");
    CHECK(mz_zip_reader_extract_to_callback(&archive.archive, 0, verify_data, &verified, 0),
          "Could not read and verify the full 5 GiB entry");
    CHECK(verified == LARGE_SIZE, "Did not read all 5 GiB");
    CHECK(mz_zip_reader_file_stat(&archive.archive, 1, &stat), "Could not stat trailing entry");
    CHECK(stat.m_local_header_ofs > UINT32_MAX, "Trailing entry did not exercise a 64-bit offset");
    CHECK(mz_zip_reader_extract_to_mem(&archive.archive, 1, recovered, sizeof(recovered), 0),
          "Could not extract trailing entry");
    CHECK(memcmp(recovered, tail, sizeof(tail)) == 0, "Trailing entry contents changed");
    puts("PASSED: real 5 GiB entry, full content/CRC verification, and trailing 64-bit offset.");
    result = 0;

cleanup:
    if (reading) ziputils_reader_end(&archive);
    if (writing) ziputils_writer_end(&archive);
    if (filename != NULL && remove(filename) != 0) {
        fprintf(stderr, "ERROR: Could not remove %s\n", filename);
        result = 1;
    }
    if (directory != NULL && fs_remove_dir_recursive(directory) < 0) result = 1;
    free(filename);
    free(directory);
    return result;
}
