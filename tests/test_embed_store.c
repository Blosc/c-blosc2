/*
Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
*/

#include <fcntl.h>
#include <sys/stat.h>

#include "test_common.h"
#include <blosc2.h>
#include <stores.h>
#include "../blosc/embed-store/embed-store-private.h"
#include <utils/msgpack.h>

#define KEYS_LENGTH 3
#define SCHUNK_SIZE 2048

static blosc2_embed_store* es = NULL;

static blosc2_cparams cparams;
static blosc2_dparams dparams;
static blosc2_io io;
static blosc2_storage b2_storage = {0};
static uint8_t buffer[KEYS_LENGTH][SCHUNK_SIZE];
static size_t schunk_frame_len = 0;
static uint8_t* packed = NULL;
static size_t packed_size = 0;
static const char* packed_file = "test_embed_store.msgpack";
static const char* packed_file_v1 = "test_embed_store_v1.msgpack";
static const char* packed_file_v2 = "test_embed_store_v2.b2e";
static const uint8_t* embed_store_v1 = (const uint8_t*)"test_embed_store_v1.b2e";
static int s_default_chunksize = 256; // Bytes
static int s_default_blocksize = 65; // Bytes

static const uint8_t* keys[] = {
    (const uint8_t*)"/first_key",
    (const uint8_t*)"/second_key",
    (const uint8_t*)"/caterva"
};

static const uint8_t* s_V1[] = {
    (const uint8_t*)"/first_key",
    (const uint8_t*)"/second_key",
    (const uint8_t*)"/caterva"
};
static const size_t s_V1_length = 3;

static bool s_str_in_array(const uint8_t* candidate, const uint8_t** arr, size_t arr_size) {
    for (size_t i = 0; i < arr_size; i+=1) {
        if (strcmp((const char*)candidate, (const char*)arr[i]) == 0) {
            return true;
        }
    }
    return false;
}

static blosc2_schunk* schunks[KEYS_LENGTH];

static void s_tear_down() {
    if (es != NULL) {
        blosc2_embed_store_free(es);
        es = NULL;
    }
}

#define RUN_TEST(func)  \
    do { \
        mu_run_test(func); \
        s_tear_down(); \
        printf("FINISHED TEST: '" #func "'\n"); \
    } while (0);

int tests_run = 0; //  This variable is modified by test_common, it is declared as extern in another header


static int s_open_msgpack(const char* packed_file, uint8_t** out_buffer, size_t* size) {
    int fd = open(packed_file, O_RDONLY );
    if (fd < 0) {
        BLOSC_TRACE_ERROR("Could not open %s", packed_file);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    struct stat buf = {0};
    if (fstat(fd, &buf) != 0) {
        close(fd);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    size_t file_size = buf.st_size;
    uint8_t* buff = malloc(sizeof(uint8_t) * file_size);
    if (buff == NULL) {
        close(fd);
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    read(fd, buff, file_size);
    *size = file_size;
    *out_buffer = buff;
    close(fd);
    return BLOSC2_ERROR_SUCCESS;
}

BLOSC_ATTRIBUTE_UNUSED
static int s_write_msgpack(const char* destination_file, const uint8_t* packed_buffer, size_t packed_buffer_size) {
    FILE* file = fopen(destination_file, "wb");
    fwrite(packed_buffer, sizeof(uint8_t), packed_buffer_size, file);
    fclose(file);
    return BLOSC2_ERROR_SUCCESS;
}

static char* test_embed_store_new() {
    int rc = blosc2_embed_store_new(NULL, NULL, -1, -1);
    mu_assert("ERROR: This operation should fail with BLOSC2_ERROR_NULL_POINTER error", rc == BLOSC2_ERROR_NULL_POINTER);
    rc = blosc2_embed_store_new(&es, NULL, -1, -1);
    mu_assert("ERROR: Creation should have failed", rc == BLOSC2_ERROR_INVALID_PARAM);
    rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Creation should have succeed", rc == 0);
    mu_assert("ERROR: Wrong open mode detected, it should be BLOSC2_STORE_OPEN_MODE_RDWR", blosc2_embed_store_get_open_mode(es) == BLOSC2_STORE_OPEN_MODE_RDWR);
    blosc2_embed_store_free(es);
    es = NULL;
    rc = blosc2_embed_store_new(&es, &b2_storage, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: This should not work. EmbedStore's typedisze must be equal to 1", rc != 0);

    return NULL;
}

static char* test_embed_store_open_v1() {
    // TODO
    int rc = blosc2_embed_store_open(&es, embed_store_v1, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Could not open embed store", rc == 0);
    mu_assert("ERROR: embed store was no allocated", es != NULL);
    mu_assert("ERROR: Length was not the expected", blosc2_embed_store_get_length(es) == s_V1_length);

    return NULL;
}

static int s_set_elements(blosc2_embed_store* es);

// Creates (and persists to disk) a version 2 EmbedStore with the elements described by `s_set_elements`.
// The store is written using the current default version (V2), so it can later be opened with
// blosc2_embed_store_open using the version 2 deserialization path.
static int s_create_persisted_v2_store(const char* urlpath) {
    // Make sure we do not trip over a leftover store from a previous run
    remove(urlpath);

    blosc2_cparams cparams_v2 = blosc2_get_blosc2_cparams_defaults();
    cparams_v2.typesize = 1;
    blosc2_dparams dparams_v2 = blosc2_get_blosc2_dparams_defaults();
    blosc2_storage storage_v2 = {
        .contiguous = true,
        .cparams = &cparams_v2,
        .dparams = &dparams_v2,
        .io = NULL,
        .urlpath = (char*)urlpath,
    };

    blosc2_embed_store* writer = NULL;
    int rc = blosc2_embed_store_new(&writer, &storage_v2, s_default_chunksize, s_default_blocksize);
    if (rc != 0 || writer == NULL) {
        return rc != 0 ? rc : BLOSC2_ERROR_FAILURE;
    }

    rc = s_set_elements(writer);
    if (rc == 0) {
        rc = blosc2_embed_store_flush(writer);
    }
    // Freeing the writer flushes the backing frame to disk
    blosc2_embed_store_free(writer);
    return rc;
}

static char* test_embed_store_open_v2() {
    int rc = s_create_persisted_v2_store(packed_file_v2);
    mu_assert("ERROR: Could not create the persisted v2 embed store", rc == 0);

    rc = blosc2_embed_store_open(&es, (const uint8_t*)packed_file_v2, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Could not open the v2 embed store", rc == 0);
    mu_assert("ERROR: The opened v2 embed store was not allocated", es != NULL);
    mu_assert("ERROR: Wrong open mode detected, it should be BLOSC2_STORE_OPEN_MODE_RDONLY",
              blosc2_embed_store_get_open_mode(es) == BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Opened v2 embed store's length is not the expected",
              blosc2_embed_store_get_length(es) == KEYS_LENGTH);

    // Every key that was stored must be reachable, and its container loadable
    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        mu_assert("ERROR: A stored key is not present in the opened v2 embed store",
                  blosc2_embed_store_contains_key(es, keys[i]));
        blosc2_store_value item;
        rc = blosc2_embed_store_get(es, keys[i], &item);
        mu_assert("ERROR: Could not get a value from the opened v2 embed store", rc == 0);
        mu_assert("ERROR: item tag should be local", item.tag == BLOSC2_STORE_VALUE_SCHUNK);
        mu_assert("ERROR: The retrieved schunk is NULL", item.schunk != NULL);
        rc = blosc2_schunk_free(item.schunk);
        mu_assert("ERROR: Could not free the retrieved schunk", rc == 0);
    }

    // Iteration must yield exactly the stored keys
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(es);
    mu_assert("ERROR: Could not allocate an iterator over the opened v2 embed store", iter != NULL);
    size_t iterated = 0;
    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        mu_assert("ERROR: An unexpected key was found while iterating over the v2 embed store",
                  s_str_in_array(key, keys, KEYS_LENGTH));
        iterated += 1;
    }
    blosc2_embed_store_iter_free(iter);
    mu_assert("ERROR: The number of iterated keys is not the expected", iterated == KEYS_LENGTH);

    // A store opened as read-only must reject writes
    rc = blosc2_embed_store_set(es, (const uint8_t*)"/new_key", &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]});
    mu_assert("ERROR: set must fail on a read-only embed store", rc != 0);

    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close the opened v2 embed store", rc == 0);

    remove(packed_file_v2);
    return NULL;
}

static char* test_embed_store_open_v2_readwrite() {
    int rc = s_create_persisted_v2_store(packed_file_v2);
    mu_assert("ERROR: Could not create the persisted v2 embed store", rc == 0);

    rc = blosc2_embed_store_open(&es, (const uint8_t*)packed_file_v2, BLOSC2_STORE_OPEN_MODE_RDWR);
    mu_assert("ERROR: Could not open the v2 embed store in RDWR mode", rc == 0);
    mu_assert("ERROR: Wrong open mode detected, it should be BLOSC2_STORE_OPEN_MODE_RDWR",
              blosc2_embed_store_get_open_mode(es) == BLOSC2_STORE_OPEN_MODE_RDWR);

    // Writes must be accepted when the store is opened as RDWR
    rc = blosc2_embed_store_set(es, (const uint8_t*)"/new_key", &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]});
    mu_assert("ERROR: Could not set a new key in a RDWR-open embed store", rc == 0);
    mu_assert("ERROR: Length was not increased after setting a new key",
              blosc2_embed_store_get_length(es) == KEYS_LENGTH + 1);

    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close the RDWR v2 embed store", rc == 0);
    blosc2_embed_store_free(es);
    es = NULL;

    // Reopen in read-only mode and check that the change was persisted
    rc = blosc2_embed_store_open(&es, (const uint8_t*)packed_file_v2, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Could not reopen the v2 embed store", rc == 0);
    mu_assert("ERROR: The new key was not persisted", blosc2_embed_store_contains_key(es, (const uint8_t*)"/new_key"));
    mu_assert("ERROR: The reopened v2 embed store's length is not the expected",
              blosc2_embed_store_get_length(es) == KEYS_LENGTH + 1);

    blosc2_store_value item;
    rc = blosc2_embed_store_get(es, (const uint8_t*)"/new_key", &item);
    mu_assert("ERROR: Could not get the newly added key's value", rc == 0);
    mu_assert("ERROR: Item tag should be LOCAL", item.tag == BLOSC2_STORE_VALUE_SCHUNK);
    mu_assert("ERROR: The newly added key's schunk is NULL", item.schunk != NULL);
    blosc2_schunk_free(item.schunk);

    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close the reopened v2 embed store", rc == 0);
    blosc2_embed_store_free(es);
    es = NULL;

    remove(packed_file_v2);
    return NULL;
}

static char* test_embed_store_open_errors() {
    es = NULL;

    int rc = blosc2_embed_store_open(NULL, (const uint8_t*)packed_file_v2, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: open with a NULL store pointer should fail with BLOSC2_ERROR_NULL_POINTER",
              rc == BLOSC2_ERROR_NULL_POINTER);

    rc = blosc2_embed_store_open(&es, NULL, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: open with a NULL urlpath should fail with BLOSC2_ERROR_NULL_POINTER",
              rc == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: The store pointer should remain NULL after a failed open", es == NULL);

    rc = blosc2_embed_store_open(&es, (const uint8_t*)"whatever.b2e", (blosc2_store_open_mode)99);
    mu_assert("ERROR: open with an invalid open mode should fail with BLOSC2_ERROR_INVALID_PARAM",
              rc == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: The store pointer should remain NULL after a failed open", es == NULL);

    rc = blosc2_embed_store_open(&es, (const uint8_t*)"this_file_does_not_exist.b2e", BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: open with a non-existent file should fail", rc < 0);
    mu_assert("ERROR: The store pointer should remain NULL after a failed open", es == NULL);

    return NULL;
}

// BLOSC2_STORE_OPEN_MODE_WRONLY creates a fresh store on a non-existent path. The store must be usable
// (set/close) and, crucially, reopenable afterwards, which requires the version metalayer to
// be written at creation time.
static char* test_embed_store_open_wronly() {
    const char* wronly_file = "test_embed_store_wronly.b2e";
    remove(wronly_file);

    // A fresh store can be created in WRONLY mode, and it is a writing mode
    es = NULL;
    int rc = blosc2_embed_store_open(&es, (const uint8_t*)wronly_file, BLOSC2_STORE_OPEN_MODE_WRONLY);
    mu_assert("ERROR: Could not create a WRONLY embed store", rc == 0);
    mu_assert("ERROR: The WRONLY embed store was not allocated", es != NULL);
    mu_assert("ERROR: Wrong open mode detected, it should be BLOSC2_STORE_OPEN_MODE_WRONLY",
              blosc2_embed_store_get_open_mode(es) == BLOSC2_STORE_OPEN_MODE_WRONLY);

    rc = blosc2_embed_store_set(es, keys[0], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[0]});
    mu_assert("ERROR: set must be accepted on a WRONLY embed store", rc == 0);
    mu_assert("ERROR: The WRONLY embed store's length is not the expected",
              blosc2_embed_store_get_length(es) == 1);
    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close the WRONLY embed store", rc == 0);
    blosc2_embed_store_free(es);
    es = NULL;

    // Reopening must succeed: this pins down that the version metalayer was written
    rc = blosc2_embed_store_open(&es, (const uint8_t*)wronly_file, BLOSC2_STORE_OPEN_MODE_RDONLY);
    mu_assert("ERROR: Could not reopen the WRONLY-created embed store", rc == 0);
    mu_assert("ERROR: The reopened embed store was not allocated", es != NULL);
    mu_assert("ERROR: The persisted key is missing after reopening",
              blosc2_embed_store_contains_key(es, keys[0]));
    mu_assert("ERROR: The reopened embed store's length is not the expected",
              blosc2_embed_store_get_length(es) == 1);
    blosc2_embed_store_free(es);
    es = NULL;

    // A second WRONLY open on the now existing file must be rejected
    rc = blosc2_embed_store_open(&es, (const uint8_t*)wronly_file, BLOSC2_STORE_OPEN_MODE_WRONLY);
    mu_assert("ERROR: WRONLY open must reject an existing file", rc != 0);
    mu_assert("ERROR: The store pointer should remain NULL after a failed WRONLY open", es == NULL);

    remove(wronly_file);
    return NULL;
}

static int s_set_elements(blosc2_embed_store* es) {
    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        int rc = blosc2_embed_store_set(es, keys[i], &(blosc2_store_value){.tag = BLOSC2_STORE_VALUE_SCHUNK, .schunk = schunks[i]});
        if (rc != 0) {
            return rc;
        }
    }
    return BLOSC2_ERROR_SUCCESS;
}

static char* test_embed_store_set() {
    int rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create embed store", rc == 0);

    rc = s_set_elements(es);
    mu_assert("ERROR: Set operation failed", rc == 0);
    mu_assert("ERROR: EmbedStore's length was not setted properly", blosc2_embed_store_get_length(es) == KEYS_LENGTH);

    // Ahora, hay que comprobar el interior del EmbedStore y cerciorarnos de que los contenidos son correctos
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(es);
    mu_assert("ERROR: Could not allocate memory for the blosc2_embed_store_iter", iter != NULL);
    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        mu_assert("ERROR: A NULL key was found while iterating", key != NULL);
        blosc2_store_value item;
        rc = blosc2_embed_store_iter_get_container(iter, &item);
        blosc2_schunk* schunk = item.schunk;
        mu_assert("ERROR: Could not obtain container from iterator", rc == 0);
        mu_assert("ERROR: Could not retrieve schunk from comtainer", schunk != NULL);
        blosc2_schunk_free(schunk);
    }
    blosc2_embed_store_iter_free(iter);

    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close EmbedStore", rc == 0);
    return NULL;
}

static char* test_embed_store_get() {
    int rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create embed store", rc == 0);
    mu_assert("ERROR: EmbedStore cannot be NULL", es != NULL);
    rc = s_set_elements(es);
    mu_assert("ERROR: Set operation failed", rc == 0);
    mu_assert("ERROR: EmbedStore's length was not setted properly", blosc2_embed_store_get_length(es) == KEYS_LENGTH);

    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        blosc2_store_value item;
        rc = blosc2_embed_store_get(es, keys[i], &item);
        mu_assert("ERROR: Could not get element", rc == 0);
        mu_assert("ERROR: Item's tag should be local", item.tag == BLOSC2_STORE_VALUE_SCHUNK);
        mu_assert("ERROR: Schunk pointer unexpectedly equals to NULL", item.schunk != NULL);
        rc = blosc2_schunk_free(item.schunk);
        mu_assert("ERROR: Could not free schunk", rc == 0);
    }

    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close EmbedStore", rc == 0);
    return NULL;
}

static char* test_embed_store_remove() {
    int rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create embed store", rc == 0);
    rc = s_set_elements(es);
    mu_assert("ERROR: Set operation failed", rc == 0);
    mu_assert("ERROR: EmbedStore's length was not setted properly", blosc2_embed_store_get_length(es) == KEYS_LENGTH);

    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        rc = blosc2_embed_store_remove(es, keys[i]);
        mu_assert("ERROR: Key could not be removed", rc == 0);
        mu_assert("ERROR: The length of the embed store was not properly reduced", blosc2_embed_store_get_length(es) == KEYS_LENGTH - i - 1);
    }

    rc = blosc2_embed_store_flush(es);
    mu_assert("ERROR: Could not close EmbedStore", rc == 0);
    return NULL;
}

static char* test_serialize_embed_store() {
    int rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create embed store", rc == 0);

    // One entry makes the exact MessagePack bytes independent of hash iteration order.
    uint8_t key[257] = {0};
    memset(key, 'k', sizeof(key) - 1);
    b2_es_value val = {.tag = BLOSC2_STORE_VALUE_SCHUNK, .f_local = {.offset = 0x1234, .length = 0x12345678}};
    embed_store_private* es_private = priv_embed_store_private(es);
    mu_assert("ERROR: Could not insert test key", hash_map_set(&es_private->hm, key, &val) == 0);

    uint8_t* packed_buffer = NULL;
    size_t packed_size = 0;
    rc = msgpack_embed_store_serialize(es, &packed_buffer, &packed_size);
    mu_assert("ERROR: Could not serialize the embed store", rc == 0);
    const uint8_t prefix[] = {0x92, 0xcf, 0, 0, 0, 0, 0, 0, 0, 0,  // array, current offset
                              0xdf, 0, 0, 0, 1, 0xda, 1, 0};       // map32(1), str16(256)
    const uint8_t entry[] = {0x92, 0xcd, 0x12, 0x34, 0xce, 0x12, 0x34, 0x56, 0x78};
    mu_assert("ERROR: Incorrect MessagePack index size",
              packed_size == sizeof(prefix) + sizeof(key) - 1 + sizeof(entry));
    mu_assert("ERROR: Incorrect MessagePack map or string length", memcmp(packed_buffer, prefix, sizeof(prefix)) == 0);
    mu_assert("ERROR: Incorrect MessagePack offset or length",
              memcmp(packed_buffer + packed_size - sizeof(entry), entry, sizeof(entry)) == 0);
    free(packed_buffer);
    return NULL;
}

// Deserializes the canonical v2 fixture and re-serializes it, comparing the result against the
// fixture. The serialized index is a msgpack map, which is unordered, so the entry order produced
// by the hash-map iterator need not match the fixture's entry order. The comparison is therefore
// done on the encoded content (current_offset plus every key -> [offset, length]), while also
// checking that the encoded size matches exactly. This still catches encoding/value regressions
// (including the map-header serializer bug that produced a truncated buffer).
static char* test_serialize_matches_fixture() {
    blosc2_embed_store* fixture = NULL;
    int rc = blosc2_embed_store_new(&fixture, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create the fixture store", rc == 0);
    embed_store_private* fixture_private = priv_embed_store_private(fixture);

    rc = msgpack_embed_store_deserialize(packed, packed_size, fixture);
    //s_print_embed_store(fixture);
    mu_assert("ERROR: Could not deserialize the fixture", rc == 0);
    mu_assert("ERROR: The fixture's current_offset should be 100", fixture_private->current_offset == 100);

    uint8_t* out_buffer = NULL;
    size_t out_size = 0;
    rc = msgpack_embed_store_serialize(fixture, &out_buffer, &out_size);
    //s_write_msgpack("out_buf.msgpack", out_buffer, out_size);
    mu_assert("ERROR: Could not serialize the embed store", rc == 0);
    mu_assert("ERROR: Serialized size differs from the fixture size", out_size == packed_size);

    // Parse the produced buffer back and compare its content against the fixture
    blosc2_embed_store* roundtrip = NULL;
    rc = blosc2_embed_store_new(&roundtrip, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create the roundtrip store", rc == 0);
    embed_store_private* roundtrip_private = priv_embed_store_private(roundtrip);
    rc = msgpack_embed_store_deserialize(out_buffer, out_size, roundtrip);
    free(out_buffer);
    mu_assert("ERROR: Could not deserialize the re-serialized buffer", rc == 0);

    mu_assert("ERROR: current_offset does not match the fixture",
              roundtrip_private->current_offset == fixture_private->current_offset);
    mu_assert("ERROR: The number of keys does not match the fixture",
              roundtrip_private->hm.length == fixture_private->hm.length);

    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(fixture);
    mu_assert("ERROR: Could not allocate an iterator over the fixture", iter != NULL);
    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        b2_es_value* expected = (b2_es_value*)hash_map_get(&fixture_private->hm, key);
        b2_es_value* obtained = (b2_es_value*)hash_map_get(&roundtrip_private->hm, key);
        mu_assert("ERROR: A key from the fixture is missing in the re-serialized buffer", obtained != NULL);
        mu_assert("ERROR: Diverging tags found, they should be equal", expected->tag == obtained->tag);
        if (expected->tag == BLOSC2_STORE_VALUE_SCHUNK) {
            mu_assert("ERROR: The serialized offset does not match the fixture",
                              obtained->f_local.offset == expected->f_local.offset);
            mu_assert("ERROR: The serialized length does not match the fixture",
                      obtained->f_local.length == expected->f_local.length);
        } else if (expected->tag == BLOSC2_STORE_VALUE_REMOTE) {
            mu_assert("ERROR: urlbase strings does not match", strcmp((const char*)obtained->f_remote.urlbase, (const char*)expected->f_remote.urlbase) == 0);
            mu_assert("ERROR: path strings does not match", strcmp((const char*)obtained->f_remote.path, (const char*)expected->f_remote.path) == 0);
        } else {
            mu_assert("ERROR: Wrong tag found", false);
        }
    }
    blosc2_embed_store_iter_free(iter);

    blosc2_embed_store_free(fixture);
    blosc2_embed_store_free(roundtrip);
    return NULL;
}

static char* test_deserialize_embed_store_from_file() {
    int rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create embed store", rc == 0);

    rc = msgpack_embed_store_deserialize(packed, packed_size, es);
    mu_assert("ERROR: Could not deserialize embed store", rc == 0);
    mu_assert("ERROR: EmbedStore's length must be equal to 3", blosc2_embed_store_get_length(es) == 4);

    return NULL;
}

static char* test_serialize_version() {
    uint8_t* packed_buffer = NULL;
    size_t packed_size = 0;
    int rc = msgpack_container_serialize_version(1, &packed_buffer, &packed_size);
    mu_assert("ERROR: Could not serialize version", rc == 0);
    //s_write_msgpack("wrote.msgpack", packed_buffer, packed_size);
    rc = msgpack_validate_and_return_version(packed_buffer, packed_size);
    mu_assert("ERROR: Could not validate version serializer", rc > 0);
    uint8_t* v2 = NULL;
    size_t v2_size = 0;
    mu_assert("ERROR: Could not serialize V2 marker",
              msgpack_container_serialize_version(2, &v2, &v2_size) == 0);
    mu_assert("ERROR: V1 and V2 fixed markers must have equal sizes", packed_size == v2_size);
    mu_assert("ERROR: V2 marker is invalid", msgpack_validate_and_return_version(v2, v2_size) == 2);
    free(v2);
    packed_buffer[packed_size - 1] = 0xff; // Negative fixint, not an unsigned version.
    rc = msgpack_validate_and_return_version(packed_buffer, packed_size);
    mu_assert("ERROR: Malformed version should be rejected", rc == BLOSC2_ERROR_INVALID_PARAM);
    free(packed_buffer);
    return NULL;
}

static char* test_deserialize_embed_store_v1_from_file() {
    int rc = blosc2_embed_store_new(&es, NULL, s_default_chunksize, s_default_blocksize);
    mu_assert("ERROR: Could not create EmbedStore", rc == 0);

    uint8_t* packed_v1 = NULL;
    size_t packed_v1_size = 0;
    rc = s_open_msgpack(packed_file_v1, &packed_v1, &packed_v1_size);
    mu_assert("ERROR: Could not read v1 msgpack", rc == 0);
    rc = msgpack_embed_store_deserialize_v1(packed_v1, es);
    mu_assert("ERROR: Could not deserialize msgpack v1", rc == 0);
    free(packed_v1);

    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(es);
    mu_assert("ERROR: Could not allocate iter", iter != NULL);
    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        mu_assert("ERROR: Key was not found when it was expected",
            s_str_in_array(key, s_V1, s_V1_length) == true);
    }
    blosc2_embed_store_iter_free(iter);

    return NULL;
}

// Builds an in-memory SChunk carrying a valid (current default version, V2) EmbedStore
// index. It serializes a freshly built store populated with the shared `schunks` fixtures
// and re-hydrates it from the resulting cframe. The returned SChunk owns its own frame copy
// and must be freed by the caller, unless it is handed over to
// blosc2_embed_store_from_schunk() with `copy = false`, in which case the store adopts it.
static blosc2_schunk* s_build_embed_store_schunk(void) {
    blosc2_embed_store* writer = NULL;
    int rc = blosc2_embed_store_new(&writer, NULL, s_default_chunksize, s_default_blocksize);
    if (rc != 0 || writer == NULL) {
        return NULL;
    }

    rc = s_set_elements(writer);
    if (rc == 0) {
        rc = blosc2_embed_store_flush(writer);
    }
    if (rc != 0) {
        blosc2_embed_store_free(writer);
        return NULL;
    }

    uint8_t* frame = NULL;
    size_t frame_size = 0;
    rc = blosc2_embed_store_to_buffer(writer, &frame, &frame_size);
    blosc2_embed_store_free(writer);
    if (rc != 0 || frame == NULL) {
        free(frame);
        return NULL;
    }

    blosc2_schunk* schunk = blosc2_schunk_from_buffer(frame, (int64_t)frame_size, true);
    free(frame);
    return schunk;
}

// Creates a plain, in-memory SChunk with the given typesize and no EmbedStore metadata. It
// is only meant to exercise the rejection paths of blosc2_embed_store_from_schunk().
static blosc2_schunk* s_make_plain_schunk(int32_t typesize) {
    blosc2_cparams cparams_plain = blosc2_get_blosc2_cparams_defaults();
    cparams_plain.typesize = typesize;
    blosc2_dparams dparams_plain = blosc2_get_blosc2_dparams_defaults();
    blosc2_io io_plain = blosc2_get_blosc2_io_defaults();
    blosc2_storage storage_plain = blosc2_get_blosc2_storage_defaults();
    storage_plain.cparams = &cparams_plain;
    storage_plain.dparams = &dparams_plain;
    storage_plain.io = &io_plain;
    storage_plain.contiguous = true;
    return blosc2_schunk_new(&storage_plain);
}

static char* test_embed_store_from_schunk_errors() {
    es = NULL;

    // NULL arguments must be rejected
    int rc = blosc2_embed_store_from_schunk(NULL, schunks[0], false);
    mu_assert("ERROR: from_schunk with a NULL store pointer should fail with BLOSC2_ERROR_NULL_POINTER",
              rc == BLOSC2_ERROR_NULL_POINTER);

    rc = blosc2_embed_store_from_schunk(&es, NULL, false);
    mu_assert("ERROR: from_schunk with a NULL schunk should fail with BLOSC2_ERROR_NULL_POINTER",
              rc == BLOSC2_ERROR_NULL_POINTER);
    mu_assert("ERROR: The store pointer should remain NULL when schunk is NULL", es == NULL);

    // A schunk with typesize == 1 but without the EmbedStore version metalayer must be rejected
    blosc2_schunk* no_meta = s_make_plain_schunk(1);
    mu_assert("ERROR: Could not create a schunk without the EmbedStore metadata", no_meta != NULL);
    rc = blosc2_embed_store_from_schunk(&es, no_meta, false);
    mu_assert("ERROR: A schunk without the EmbedStore version metalayer must be rejected with BLOSC2_ERROR_NOT_FOUND",
              rc == BLOSC2_ERROR_NOT_FOUND);
    mu_assert("ERROR: The store pointer should remain NULL when validation fails", es == NULL);

    // A schunk whose typesize is not 1 must be rejected before anything else
    blosc2_schunk* bad_typesize = s_make_plain_schunk(4);
    mu_assert("ERROR: Could not create a schunk with a non-unit typesize", bad_typesize != NULL);
    rc = blosc2_embed_store_from_schunk(&es, bad_typesize, false);
    mu_assert("ERROR: A schunk with typesize != 1 must be rejected with BLOSC2_ERROR_INVALID_PARAM",
              rc == BLOSC2_ERROR_INVALID_PARAM);
    mu_assert("ERROR: The store pointer should remain NULL when validation fails", es == NULL);

    blosc2_schunk_free(no_meta);
    blosc2_schunk_free(bad_typesize);
    return NULL;
}

static char* test_embed_store_from_schunk_index_validation() {
    blosc2_schunk* schunk = s_make_plain_schunk(1);
    mu_assert("ERROR: Could not create a backing SChunk", schunk != NULL);

    uint8_t* version = NULL;
    size_t version_size = 0;
    int rc = msgpack_container_serialize_version(3, &version, &version_size);
    mu_assert("ERROR: Could not serialize version", rc == 0);
    rc = blosc2_meta_add(schunk, "b2embed", version, (int32_t)version_size);
    mu_assert("ERROR: Could not add b2embed", rc >= 0);

    blosc2_embed_store* opened = NULL;
    rc = blosc2_embed_store_from_schunk(&opened, schunk, false);
    mu_assert("ERROR: An unsupported version should fail even without an index",
              rc == BLOSC2_ERROR_INVALID_PARAM && opened == NULL);

    version[version_size - 1] = 2;
    rc = blosc2_meta_update(schunk, "b2embed", version, (int32_t)version_size);
    free(version);
    mu_assert("ERROR: Could not update b2embed", rc >= 0);

    rc = blosc2_embed_store_from_schunk(&opened, schunk, true);
    mu_assert("ERROR: A missing index should open as empty",
              rc == 0 && blosc2_embed_store_get_length(opened) == 0);
    blosc2_embed_store_free(opened);

    uint8_t invalid_index[] = {0xc0}; // MessagePack nil, not an EmbedStore index.
    rc = blosc2_vlmeta_add(schunk, "estore_metadata", invalid_index, sizeof(invalid_index), NULL);
    mu_assert("ERROR: Could not add an invalid index", rc >= 0);

    rc = blosc2_embed_store_from_schunk(&opened, schunk, true);
    mu_assert("ERROR: A malformed copied index should fail", rc < 0 && opened == NULL);
    rc = blosc2_embed_store_from_schunk(&opened, schunk, false);
    mu_assert("ERROR: A malformed borrowed index should fail", rc < 0 && opened == NULL);
    blosc2_schunk_free(schunk);
    return NULL;
}

// Exercises the happy path for the current default version (V2): a valid backing SChunk
// yields an EmbedStore whose index can be queried and iterated. The retrieved values must
// be loadable as well.
static char* test_embed_store_from_schunk_v2() {
    blosc2_schunk* schunk = s_build_embed_store_schunk();
    mu_assert("ERROR: Could not build an in-memory EmbedStore schunk", schunk != NULL);

    es = NULL;
    int rc = blosc2_embed_store_from_schunk(&es, schunk, false);
    mu_assert("ERROR: Could not build an EmbedStore from a valid schunk", rc == 0);
    mu_assert("ERROR: from_schunk did not allocate the EmbedStore", es != NULL);
    mu_assert("ERROR: The length of the EmbedStore built from a schunk is not the expected",
              blosc2_embed_store_get_length(es) == KEYS_LENGTH);

    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        mu_assert("ERROR: A stored key is missing from the EmbedStore built from a schunk",
                  blosc2_embed_store_contains_key(es, keys[i]));
        blosc2_store_value item;
        rc = blosc2_embed_store_get(es, keys[i], &item);
        mu_assert("ERROR: Could not get a value from the EmbedStore built from a schunk", rc == 0);
        mu_assert("ERROR: Item's tag should be local", item.tag == BLOSC2_STORE_VALUE_SCHUNK);
        mu_assert("ERROR: The value retrieved from the EmbedStore built from a schunk is NULL", item.schunk != NULL);
        rc = blosc2_schunk_free(item.schunk);
        mu_assert("ERROR: Could not free the value retrieved from the EmbedStore built from a schunk", rc == 0);
    }

    // Iteration over the reconstructed store must yield exactly the stored keys
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(es);
    mu_assert("ERROR: Could not allocate an iterator over the reconstructed EmbedStore", iter != NULL);
    size_t iterated = 0;
    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        mu_assert("ERROR: An unexpected key was found while iterating over the reconstructed EmbedStore",
                  s_str_in_array(key, keys, KEYS_LENGTH));
        iterated += 1;
    }
    blosc2_embed_store_iter_free(iter);
    mu_assert("ERROR: The number of iterated keys is not the expected", iterated == KEYS_LENGTH);

    // The EmbedStore now owns `schunk`; s_tear_down() releases both of them
    return NULL;
}

// Exercises the happy path for the legacy V1 format by opening the persisted V1 fixture as
// a plain SChunk and converting it through blosc2_embed_store_from_schunk().
static char* test_embed_store_from_schunk_v1() {
    blosc2_schunk* schunk = blosc2_schunk_open((const char*)embed_store_v1);
    mu_assert("ERROR: Could not open the V1 fixture as a schunk", schunk != NULL);

    es = NULL;
    int rc = blosc2_embed_store_from_schunk(&es, schunk, false);
    mu_assert("ERROR: Could not build an EmbedStore from a V1 schunk", rc == 0);
    mu_assert("ERROR: from_schunk did not allocate the V1 EmbedStore", es != NULL);
    mu_assert("ERROR: The length of the V1 EmbedStore built from a schunk is not the expected",
              blosc2_embed_store_get_length(es) == s_V1_length);

    for (size_t i = 0; i < s_V1_length; i+=1) {
        mu_assert("ERROR: A V1 key is missing from the EmbedStore built from a schunk",
                  blosc2_embed_store_contains_key(es, (const uint8_t*)s_V1[i]));
    }

    // The EmbedStore now owns `schunk`; s_tear_down() releases both of them
    return NULL;
}

// blosc2_embed_store_from_schunk() either adopts the supplied SChunk (copy == false) or
// works on a private copy of it (copy == true). This test pins down both ownership
// contracts through the backing SChunk pointer:
//   * copy == false: es->schunk is the very same SChunk, so freeing the store frees it.
//   * copy == true:  es->schunk is a distinct copy; freeing the store leaves the original
//                    untouched and the caller stays responsible for it.
static char* test_embed_store_from_schunk_ownership() {
    // copy == false: the store adopts the provided schunk
    blosc2_schunk* original = s_build_embed_store_schunk();
    mu_assert("ERROR: Could not build an in-memory EmbedStore schunk", original != NULL);

    es = NULL;
    int rc = blosc2_embed_store_from_schunk(&es, original, false);
    mu_assert("ERROR: Could not build an EmbedStore from an adopted schunk", rc == 0);
    mu_assert("ERROR: from_schunk(copy=false) must adopt the provided schunk", es->schunk == original);
    blosc2_embed_store_free(es);  // this releases the adopted schunk
    es = NULL;

    // copy == true: the store works on a private copy and the caller keeps the original
    original = s_build_embed_store_schunk();
    mu_assert("ERROR: Could not build an in-memory EmbedStore schunk", original != NULL);

    es = NULL;
    rc = blosc2_embed_store_from_schunk(&es, original, true);
    mu_assert("ERROR: Could not build an EmbedStore from a copied schunk", rc == 0);
    mu_assert("ERROR: from_schunk(copy=true) must not adopt the provided schunk", es->schunk != original);
    mu_assert("ERROR: The EmbedStore built from a copied schunk is not usable",
              blosc2_embed_store_get_length(es) == KEYS_LENGTH);

    blosc2_embed_store_free(es);  // this releases the copy only
    es = NULL;
    mu_assert("ERROR: The original schunk must remain valid when copy=true",
              blosc2_schunk_frame_len(original) > 0);
    rc = blosc2_schunk_free(original);
    mu_assert("ERROR: Could not free the original schunk", rc == 0);

    return NULL;
}

static char* test_mmap(void) {

    blosc2_embed_store* estore = NULL;

    {
        blosc2_io io = blosc2_get_blosc2_io_defaults();
        io.id = BLOSC2_IO_FILESYSTEM_MMAP;
        blosc2_stdio_mmap* mmap_file = malloc(sizeof(blosc2_stdio_mmap));
        memcpy(mmap_file, &BLOSC2_STDIO_MMAP_DEFAULTS, sizeof(blosc2_stdio_mmap));
        mmap_file->needs_free = true;
        io.params = mmap_file;
        mmap_file->mode = "r";
        int rc = blosc2_embed_store_open_udio(&estore, (const uint8_t*)"test_embed_store_v1.b2e", BLOSC2_STORE_OPEN_MODE_RDONLY, &io);
        mu_assert("ERROR: Could not create new EmbedStore with mmap options", rc == 0);
    }
    int rc = BLOSC2_ERROR_SUCCESS;
    blosc2_embed_store_iter* iter = blosc2_embed_store_iter_new(estore);
    mu_assert("ERROR: Could not allocate memory for the blosc2_embed_store_iter", iter != NULL);

    while (blosc2_embed_store_iter_next(iter)) {
        const uint8_t* key = blosc2_embed_store_iter_get_key(iter);
        mu_assert("ERROR: NULL key retrieved", key != NULL);
        blosc2_store_value item = {0};
        rc = blosc2_embed_store_iter_get_container(iter, &item);
        mu_assert("ERROR: Could not retrieve container", rc == 0);
        if (item.tag == BLOSC2_STORE_VALUE_SCHUNK) {
            blosc2_schunk* schunk = item.schunk;
            mu_assert("ERROR: Could not obtain schunk", schunk != NULL);
            blosc2_schunk_free(schunk);
        } else if (item.tag == BLOSC2_STORE_VALUE_REMOTE) {
            mu_assert("ERROR: urlbase shouldn't be NULL", item.remote.urlbase != NULL);
            mu_assert("ERROR: path shouldn't be NULL", item.remote.path != NULL);
        } else {
            mu_assert("ERROR: Invalid tag found", false);
        }
    }
    blosc2_embed_store_iter_free(iter);

    blosc2_embed_store_free(estore);

    return NULL;
}

static int s_copy_v1_store(const char* path) {
    FILE* source = fopen((const char*)embed_store_v1, "rb");
    if (source == NULL) return BLOSC2_ERROR_FILE_OPEN;
    FILE* destination = fopen(path, "wb");
    if (destination == NULL) {
        fclose(source);
        return BLOSC2_ERROR_FILE_OPEN;
    }
    uint8_t bytes[4096];
    size_t count;
    int rc = 0;
    while ((count = fread(bytes, 1, sizeof(bytes), source)) > 0) {
        if (fwrite(bytes, 1, count, destination) != count) {
            rc = BLOSC2_ERROR_FILE_WRITE;
            break;
        }
    }
    if (ferror(source)) rc = BLOSC2_ERROR_FILE_READ;
    fclose(source);
    if (fclose(destination) != 0) rc = BLOSC2_ERROR_FILE_WRITE;
    return rc;
}

static bool s_same_compressed_chunks(blosc2_schunk* first, blosc2_schunk* second) {
    if (first->nchunks != second->nchunks || first->nbytes != second->nbytes) return false;
    for (int64_t i = 0; i < first->nchunks; i++) {
        uint8_t *a = NULL, *b = NULL;
        bool free_a = false, free_b = false;
        int a_len = blosc2_schunk_get_chunk(first, i, &a, &free_a);
        int b_len = blosc2_schunk_get_chunk(second, i, &b, &free_b);
        bool equal = a_len > 0 && a_len == b_len && memcmp(a, b, (size_t)a_len) == 0;
        if (free_a) free(a);
        if (free_b) free(b);
        if (!equal) return false;
    }
    return true;
}

static char* test_embed_store_flush_upgrades_v1(void) {
    const char* path = "test_embed_store_upgrade.b2e";
    for (int mmap = 0; mmap < 2; mmap++) {
        remove(path);
        mu_assert("ERROR: Could not copy V1 fixture", s_copy_v1_store(path) == 0);
        blosc2_io upgrade_io = BLOSC2_IO_DEFAULTS;
        blosc2_stdio_mmap mapping = BLOSC2_STDIO_MMAP_DEFAULTS;
        if (mmap) {
            mapping.mode = "r+";
            mapping.needs_free = false;
            upgrade_io.id = BLOSC2_IO_FILESYSTEM_MMAP;
            upgrade_io.params = &mapping;
        }
        mu_assert("ERROR: Could not open V1 for migration",
                  blosc2_embed_store_open_udio(&es, (const uint8_t*)path,
                      BLOSC2_STORE_OPEN_MODE_RDWR, &upgrade_io) == 0);
        mu_assert("ERROR: Opening V1 must not change its version", blosc2_embed_store_get_version(es) == 1);
        blosc2_store_value remote = {0};
        blosc2_store_value_set_remote(&remote, (uint8_t*)"https://example.invalid", (uint8_t*)"new", false);
        mu_assert("ERROR: Could not add a remote entry",
                  blosc2_embed_store_set(es, (const uint8_t*)"/new_remote", &remote) == 0);
        mu_assert("ERROR: Could not remove a V1 entry", blosc2_embed_store_remove(es, s_V1[0]) == 0);
        mu_assert("ERROR: V1 migration flush failed", blosc2_embed_store_flush(es) == 0);
        mu_assert("ERROR: Flush left the V1 version marker", blosc2_embed_store_get_version(es) == 2);
        mu_assert("ERROR: Repeated V2 flush failed", blosc2_embed_store_flush(es) == 0);
        s_tear_down();

        mu_assert("ERROR: Could not reopen migrated V2",
                  blosc2_embed_store_open(&es, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Migration did not persist V2", blosc2_embed_store_get_version(es) == 2);
        mu_assert("ERROR: Migration lost entries", blosc2_embed_store_get_length(es) == s_V1_length);
        mu_assert("ERROR: Removed V1 entry reappeared", !blosc2_embed_store_contains_key(es, s_V1[0]));
        blosc2_store_value restored = {0};
        mu_assert("ERROR: Migration lost remote entry",
                  blosc2_embed_store_get(es, (const uint8_t*)"/new_remote", &restored) == 0);
        mu_assert("ERROR: Migration changed remote descriptor",
                  restored.tag == BLOSC2_STORE_VALUE_REMOTE &&
                  strcmp((char*)restored.remote.path, "new") == 0);
        blosc2_store_value_free(&restored);
        blosc2_embed_store* original = NULL;
        mu_assert("ERROR: Could not open original V1",
                  blosc2_embed_store_open(&original, embed_store_v1, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Migration changed compressed data chunks",
                  s_same_compressed_chunks(original->schunk, es->schunk));
        blosc2_embed_store_free(original);
        s_tear_down();
        remove(path);
    }
    return NULL;
}

static char* test_embed_store_flush_v1_empty_and_missing_index(void) {
    const char* path = "test_embed_store_upgrade_empty.b2e";
    for (int missing_index = 0; missing_index < 2; missing_index++) {
        remove(path);
        mu_assert("ERROR: Could not copy V1 fixture", s_copy_v1_store(path) == 0);
        mu_assert("ERROR: Could not open empty migration store",
                  blosc2_embed_store_open(&es, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
        for (size_t i = 0; i < s_V1_length; i++) {
            mu_assert("ERROR: Could not empty V1 index", blosc2_embed_store_remove(es, s_V1[i]) == 0);
        }
        if (missing_index) {
            mu_assert("ERROR: Could not remove V1 index vlmeta",
                      blosc2_vlmeta_delete(es->schunk, "estore_metadata") >= 0);
        }
        mu_assert("ERROR: Empty V1 migration failed", blosc2_embed_store_flush(es) == 0);
        s_tear_down();
        mu_assert("ERROR: Could not reopen empty migrated store",
                  blosc2_embed_store_open(&es, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
        mu_assert("ERROR: Empty migration is not V2", blosc2_embed_store_get_version(es) == 2);
        mu_assert("ERROR: Empty migration restored removed entries", blosc2_embed_store_get_length(es) == 0);
        s_tear_down();
        remove(path);
    }
    return NULL;
}

static char* test_embed_store_flush_v1_readonly(void) {
    mu_assert("ERROR: Could not open read-only V1",
              blosc2_embed_store_open(&es, embed_store_v1, BLOSC2_STORE_OPEN_MODE_RDONLY) == 0);
    uint8_t *before = NULL, *after = NULL;
    int32_t before_len = 0, after_len = 0;
    mu_assert("ERROR: Could not read original V1 index",
              blosc2_vlmeta_get(es->schunk, "estore_metadata", &before, &before_len) >= 0);
    mu_assert("ERROR: Read-only flush failed", blosc2_embed_store_flush(es) == 0);
    mu_assert("ERROR: Read-only flush changed version", blosc2_embed_store_get_version(es) == 1);
    mu_assert("ERROR: Could not read V1 index after read-only flush",
              blosc2_vlmeta_get(es->schunk, "estore_metadata", &after, &after_len) >= 0);
    mu_assert("ERROR: Read-only flush changed index",
              before_len == after_len && memcmp(before, after, (size_t)before_len) == 0);
    free(before);
    free(after);
    return NULL;
}

static blosc2_io_cb s_upgrade_stdio;
static int s_upgrade_writes;
static int s_upgrade_versions[32];
static int s_upgrade_fail;
static bool s_upgrade_record;

static int64_t s_upgrade_write(const void* ptr, int64_t size, int64_t nitems,
                               int64_t position, void* stream) {
    if (s_upgrade_record) {
        int index = blosc2_meta_exists(es->schunk, "b2embed");
        blosc2_metalayer* marker = es->schunk->metalayers[index];
        int version = marker->content[marker->content_len - 1];
        if (s_upgrade_writes < 32) s_upgrade_versions[s_upgrade_writes] = version;
        s_upgrade_writes++;
        if ((s_upgrade_fail == 1 && s_upgrade_writes == 1) ||
            (s_upgrade_fail == 2 && version == 2)) {
            return 0;
        }
    }
    return s_upgrade_stdio.write(ptr, size, nitems, position, stream);
}

static char* test_embed_store_flush_v1_write_order_and_errors(void) {
    s_upgrade_stdio = *blosc2_get_io_cb(BLOSC2_IO_FILESYSTEM);
    blosc2_io_cb callback = s_upgrade_stdio;
    callback.id = 245;
    callback.name = "embed-upgrade-test";
    callback.write = s_upgrade_write;
    mu_assert("ERROR: Could not register upgrade test I/O", blosc2_register_io_cb(&callback) == 0);
    const char* path = "test_embed_store_upgrade_io.b2e";
    for (int scenario = 0; scenario < 6; scenario++) {
        int failure = scenario % 3;
        remove(path);
        mu_assert("ERROR: Could not copy V1 fixture", s_copy_v1_store(path) == 0);
        blosc2_io upgrade_io = BLOSC2_IO_DEFAULTS;
        upgrade_io.id = callback.id;
        mu_assert("ERROR: Could not open migration test I/O",
                  blosc2_embed_store_open_udio(&es, (const uint8_t*)path,
                      BLOSC2_STORE_OPEN_MODE_RDWR, &upgrade_io) == 0);
        if (scenario >= 3) {
            mu_assert("ERROR: Could not exercise the missing-index add path",
                      blosc2_vlmeta_delete(es->schunk, "estore_metadata") >= 0);
        }
        s_upgrade_writes = 0;
        s_upgrade_fail = failure;
        s_upgrade_record = true;
        int rc = blosc2_embed_store_flush(es);
        s_upgrade_record = false;
        mu_assert("ERROR: Flush did not exercise the backing writer", s_upgrade_writes > 0);
        if (failure == 1) {
            mu_assert("ERROR: Flush ignored the vlmeta write error", rc < 0);
            mu_assert("ERROR: Failed vlmeta write changed version", blosc2_embed_store_get_version(es) == 1);
            for (int i = 0; i < s_upgrade_writes && i < 32; i++) {
                mu_assert("ERROR: Marker update attempted after vlmeta failure", s_upgrade_versions[i] == 1);
            }
        } else {
            mu_assert("ERROR: Unexpected migration write count", s_upgrade_writes >= 2 && s_upgrade_writes < 32);
            for (int i = 0; i < s_upgrade_writes - 1; i++) {
                mu_assert("ERROR: Marker updated before the vlmeta writes finished", s_upgrade_versions[i] == 1);
            }
            mu_assert("ERROR: Final write did not publish V2", s_upgrade_versions[s_upgrade_writes - 1] == 2);
            if (failure == 2) {
                mu_assert("ERROR: Flush ignored the marker write error", rc < 0);
            } else {
                mu_assert("ERROR: Marker update failed with normal I/O", rc == 0);
                int migration_writes = s_upgrade_writes;
                s_upgrade_writes = 0;
                s_upgrade_record = true;
                rc = blosc2_embed_store_flush(es);
                s_upgrade_record = false;
                mu_assert("ERROR: Repeated V2 flush failed", rc == 0);
                mu_assert("ERROR: V2 flush unnecessarily rewrote its marker",
                          s_upgrade_writes == migration_writes - 1);
            }
        }
        s_tear_down();
        remove(path);
    }
    return NULL;
}

static char* test_embed_store_flush_validates_marker_before_index(void) {
    const char* path = "test_embed_store_upgrade_invalid.b2e";
    remove(path);
    mu_assert("ERROR: Could not copy V1 fixture", s_copy_v1_store(path) == 0);
    mu_assert("ERROR: Could not open invalid marker test",
              blosc2_embed_store_open(&es, (const uint8_t*)path, BLOSC2_STORE_OPEN_MODE_RDWR) == 0);
    uint8_t *before = NULL, *after = NULL;
    int32_t before_len = 0, after_len = 0;
    mu_assert("ERROR: Could not read V1 index",
              blosc2_vlmeta_get(es->schunk, "estore_metadata", &before, &before_len) >= 0);
    int index = blosc2_meta_exists(es->schunk, "b2embed");
    blosc2_metalayer* marker = es->schunk->metalayers[index];
    marker->content_len--;
    int rc = blosc2_embed_store_flush(es);
    marker->content_len++;
    mu_assert("ERROR: Flush accepted an incompatible fixed marker size", rc < 0);
    marker->content[marker->content_len - 1] = 3;
    rc = blosc2_embed_store_flush(es);
    marker->content[marker->content_len - 1] = 1;
    mu_assert("ERROR: Flush accepted an unsupported version", rc < 0);
    mu_assert("ERROR: Could not read index after failed preflight",
              blosc2_vlmeta_get(es->schunk, "estore_metadata", &after, &after_len) >= 0);
    mu_assert("ERROR: Invalid marker changed the index",
              before_len == after_len && memcmp(before, after, (size_t)before_len) == 0);
    free(before);
    free(after);
    s_tear_down();
    remove(path);
    return NULL;
}

static char* s_run_tests(void) {
    RUN_TEST(test_embed_store_new);
    RUN_TEST(test_embed_store_set);
    RUN_TEST(test_embed_store_get);
    RUN_TEST(test_embed_store_open_v1);
    RUN_TEST(test_embed_store_open_v2);
    RUN_TEST(test_embed_store_open_v2_readwrite);
    RUN_TEST(test_embed_store_open_errors);
    RUN_TEST(test_embed_store_open_wronly);
    RUN_TEST(test_embed_store_remove);
    RUN_TEST(test_serialize_embed_store);
    RUN_TEST(test_serialize_matches_fixture);
    RUN_TEST(test_deserialize_embed_store_from_file);
    RUN_TEST(test_serialize_version);
    RUN_TEST(test_deserialize_embed_store_v1_from_file);
    RUN_TEST(test_embed_store_from_schunk_errors);
    RUN_TEST(test_embed_store_from_schunk_index_validation);
    RUN_TEST(test_embed_store_from_schunk_v2);
    RUN_TEST(test_embed_store_from_schunk_v1);
    RUN_TEST(test_embed_store_from_schunk_ownership);
    RUN_TEST(test_mmap);
    RUN_TEST(test_embed_store_flush_upgrades_v1);
    RUN_TEST(test_embed_store_flush_v1_empty_and_missing_index);
    RUN_TEST(test_embed_store_flush_v1_readonly);
    RUN_TEST(test_embed_store_flush_v1_write_order_and_errors);
    RUN_TEST(test_embed_store_flush_validates_marker_before_index);

    return NULL;
}

static void s_init_tests(void) {
    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        for (size_t j = 0; j < SCHUNK_SIZE; j+=1) {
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

    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
        blosc2_schunk* pschunk = blosc2_schunk_new(&b2_storage);
        blosc2_schunk_append_buffer(pschunk, buffer, KEYS_LENGTH * KEYS_LENGTH);
        schunks[i] = pschunk;
    }
    schunk_frame_len = blosc2_schunk_frame_len(schunks[0]);
}

static void s_destroy_tests(void) {
    for (size_t i = 0; i < KEYS_LENGTH; i+=1) {
       blosc2_schunk_free(schunks[i]);
    }
}

int main(void) {
    blosc2_init();

    if (s_open_msgpack(packed_file, &packed, &packed_size) != 0) {
        printf("Could not open packed at %s\n", packed_file);
        return -1;
    }
    s_init_tests();

    char* result = s_run_tests();
    if (result != NULL) {
        printf("\n (%s)\n", result);
    } else {
        printf("\n ALL TESTS PASSED\n");
    }
    printf("\tTests run: %d\n", tests_run);

    s_destroy_tests();
    blosc2_destroy();
    if (packed != NULL) free(packed);
    return result != EXIT_SUCCESS;
}
