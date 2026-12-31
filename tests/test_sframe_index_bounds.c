/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Cross-validation of the geometry a sparse (directory) frame declares in its index.

  The index of a sparse frame (`chunks.b2frame`) carries `nbytes`, `cbytes`,
  `chunksize` and the offsets chunk.  For a sparse frame `cbytes` is not a position in
  any file -- the chunks live in their own files -- so the checks that keep it from
  overflowing a frame position deliberately skip it.  It is, however, used as the size
  of the buffer that a copy of the frame is built in (blosc2_schunk_to_buffer(),
  blosc2_schunk_to_file(), blosc2_schunk_copy()) and accumulated into the super-chunk
  counters, so a header claiming an impossible size has to be rejected when reading it.

  Every case here feeds a header that a corrupt or crafted index can hold and checks
  that the library rejects it instead of overflowing an integer or asking the allocator
  for a size taken from the file.
*/

#include <blosc2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <direct.h>
#define MAKE_DIR(p) _mkdir(p)
#define REMOVE_DIR(p) _rmdir(p)
#define UNLINK(p) _unlink(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MAKE_DIR(p) mkdir(p, 0777)
#define REMOVE_DIR(p) rmdir(p)
#define UNLINK(p) unlink(p)
#endif

#define DIRNAME "test_sframe_index_bounds.b2frame"
#define INDEX_PATH DIRNAME "/chunks.b2frame"

/* Offsets inside the frame header (big endian), from blosc/frame.h */
#define F_HEADER_LEN 11
#define F_FRAME_LEN 16
#define F_NBYTES 30
#define F_CBYTES 39
#define F_TYPESIZE 48
#define F_BLOCKSIZE 53
#define F_CHUNKSIZE 58

#define NCHUNKS 4
#define CHUNK_BYTES 400
#define TYPESIZE 4

static int failures = 0;

static void check(int cond, const char *msg) {
  if (cond) {
    printf("ok: %s\n", msg);
  }
  else {
    printf("FAIL: %s\n", msg);
    failures++;
  }
}

static void clean_dir(void) {
  UNLINK(INDEX_PATH);
  for (int i = 0; i < NCHUNKS + 4; i++) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%08X.chunk", DIRNAME, (unsigned) i);
    UNLINK(path);
  }
  REMOVE_DIR(DIRNAME);
}

/* Create a sparse frame with NCHUNKS equal chunks of CHUNK_BYTES bytes */
static int make_sframe(void) {
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = TYPESIZE;
  cparams.nthreads = 1;
  cparams.blocksize = CHUNK_BYTES;  /* one block per chunk: no lazychunk trailer alignment corner */
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  storage.contiguous = false;
  storage.urlpath = (char *) DIRNAME;
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  if (schunk == NULL) {
    printf("FAIL: cannot create the sparse frame\n");
    failures++;
    return -1;
  }
  uint8_t *buffer = malloc(CHUNK_BYTES);
  for (int i = 0; i < CHUNK_BYTES; i++) {
    buffer[i] = (uint8_t) (i * 7 + 3);
  }
  for (int n = 0; n < NCHUNKS; n++) {
    buffer[0] = (uint8_t) n;
    if (blosc2_schunk_append_buffer(schunk, buffer, CHUNK_BYTES) < 0) {
      printf("FAIL: cannot append chunk %d\n", n);
      failures++;
      free(buffer);
      blosc2_schunk_free(schunk);
      return -1;
    }
  }
  free(buffer);
  blosc2_schunk_free(schunk);
  return 0;
}

/* Create a sparse frame with two chunks of different sizes (variable chunksize) */
static int make_variable_sframe(void) {
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = TYPESIZE;
  cparams.nthreads = 1;
  cparams.blocksize = CHUNK_BYTES;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  storage.contiguous = false;
  storage.urlpath = (char *) DIRNAME;
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  if (schunk == NULL) {
    printf("FAIL: cannot create the variable-chunksize sparse frame\n");
    failures++;
    return -1;
  }
  uint8_t *buffer = malloc(CHUNK_BYTES + 100);
  for (int i = 0; i < CHUNK_BYTES + 100; i++) {
    buffer[i] = (uint8_t) (i * 11 + 3);
  }
  if (blosc2_schunk_append_buffer(schunk, buffer, CHUNK_BYTES) < 0 ||
      blosc2_schunk_append_buffer(schunk, buffer, CHUNK_BYTES + 100) < 0 ||
      schunk->chunksize != 0) {
    printf("FAIL: cannot append variable-size chunks\n");
    failures++;
    free(buffer);
    blosc2_schunk_free(schunk);
    return -1;
  }
  free(buffer);
  blosc2_schunk_free(schunk);
  return 0;
}

/* Store `value` as `nbytes` big-endian bytes at `offset` of the frame index */
static int patch_index(int64_t offset, int64_t value, int nbytes) {
  FILE *fp = fopen(INDEX_PATH, "r+b");
  if (fp == NULL) {
    printf("FAIL: cannot open the index\n");
    failures++;
    return -1;
  }
  uint8_t encoded[8];
  for (int i = nbytes - 1; i >= 0; i--) {
    encoded[i] = (uint8_t) (value & 0xff);
    value >>= 8;
  }
  if (fseek(fp, (long) offset, SEEK_SET) != 0 ||
      fwrite(encoded, 1, (size_t) nbytes, fp) != (size_t) nbytes) {
    printf("FAIL: cannot patch the index\n");
    failures++;
    fclose(fp);
    return -1;
  }
  fclose(fp);
  return 0;
}

/* Rebuild the sparse frame from scratch, then run `mutate` and expect `open` to fail */
static void expect_open_fails(const char *what, int64_t offset, int64_t value, int nbytes) {
  clean_dir();
  if (make_sframe() != 0) {
    return;
  }
  if (patch_index(offset, value, nbytes) != 0) {
    return;
  }
  blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
  char msg[160];
  snprintf(msg, sizeof(msg), "%s: opening the sparse frame is rejected", what);
  check(schunk == NULL, msg);
  if (schunk != NULL) {
    /* If the header was accepted, converting it must not trust its sizes either */
    uint8_t *cframe = NULL;
    bool needs_free = false;
    int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
    snprintf(msg, sizeof(msg), "%s: converting the accepted frame fails cleanly", what);
    check(len <= 0, msg);
    if (needs_free && cframe != NULL) {
      free(cframe);
    }
    blosc2_schunk_free(schunk);
  }
}



/* Rebuild the sparse frame from scratch, then run `mutate` and expect it to still open:
   the value is large but the bounds allow it, and every chunk must decompress. */
static void expect_open_succeeds(const char *what, int64_t offset, int64_t value, int nbytes) {
  clean_dir();
  if (make_sframe() != 0) {
    return;
  }
  if (patch_index(offset, value, nbytes) != 0) {
    return;
  }
  blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
  char msg[200];
  snprintf(msg, sizeof(msg), "%s: the frame opens", what);
  check(schunk != NULL, msg);
  if (schunk != NULL) {
    uint8_t *dest = malloc(CHUNK_BYTES);
    int ok = (dest != NULL);
    for (int64_t n = 0; ok && n < schunk->nchunks; n++) {
      if (blosc2_schunk_decompress_chunk(schunk, n, dest, CHUNK_BYTES) != CHUNK_BYTES) {
        ok = 0;
      }
    }
    free(dest);
    snprintf(msg, sizeof(msg), "%s: every chunk still decompresses", what);
    check(ok, msg);
    blosc2_schunk_free(schunk);
  }
  clean_dir();
}
int main(void) {
  blosc2_init();
  clean_dir();

  /* Control: an untouched sparse frame round-trips, including the copy to memory */
  if (make_sframe() == 0) {
    blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
    check(schunk != NULL, "control: the sparse frame opens");
    if (schunk != NULL) {
      check(schunk->nchunks == NCHUNKS, "control: it reports its 4 chunks");
      uint8_t *dest = malloc(CHUNK_BYTES);
      int ok = 1;
      for (int64_t n = 0; n < schunk->nchunks; n++) {
        if (blosc2_schunk_decompress_chunk(schunk, n, dest, CHUNK_BYTES) != CHUNK_BYTES) {
          ok = 0;
        }
      }
      free(dest);
      check(ok, "control: every chunk decompresses");
      uint8_t *cframe = NULL;
      bool needs_free = false;
      int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
      check(len > 0, "control: it converts to an in-memory frame");
      if (len > 0) {
        blosc2_schunk *copy = blosc2_schunk_from_buffer(cframe, len, false);
        check(copy != NULL && copy->nchunks == NCHUNKS,
              "control: the converted frame holds the same chunks");
        if (copy != NULL) {
          blosc2_schunk_free(copy);
        }
      }
      if (needs_free && cframe != NULL) {
        free(cframe);
      }
      blosc2_schunk_free(schunk);
    }
  }

  /* nbytes and chunksize of an index cannot overflow when checked against each other */
  expect_open_fails("nbytes close to INT64_MAX", F_NBYTES, INT64_MAX - 15, 8);
  expect_open_fails("negative nbytes", F_NBYTES, -1, 8);
  /* A variable-chunksize header takes its chunk count from the offsets chunk, so
     nbytes must still fit the chunks that count declares. */
  clean_dir();
  if (make_variable_sframe() == 0 && patch_index(F_NBYTES, INT64_MAX - 15, 8) == 0) {
    blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
    check(schunk == NULL, "variable chunksize: nbytes close to INT64_MAX is rejected");
    if (schunk != NULL) {
      blosc2_schunk_free(schunk);
    }
  }
  clean_dir();
  if (make_variable_sframe() == 0 && patch_index(F_NBYTES, -1, 8) == 0) {
    blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
    check(schunk == NULL, "variable chunksize: negative nbytes is rejected");
    if (schunk != NULL) {
      blosc2_schunk_free(schunk);
    }
  }
  /* ... and cbytes cannot claim more than nchunks chunks can hold */
  expect_open_fails("cbytes of 2^62", F_CBYTES, (int64_t) 1 << 62, 8);
  expect_open_fails("cbytes close to INT64_MAX", F_CBYTES, INT64_MAX - 15, 8);
  expect_open_fails("cbytes of 1 TiB", F_CBYTES, (int64_t) 1 << 40, 8);
  /* The limit is the int32 a chunk stores its cbytes in, not the largest buffer a
     chunk may hold: a frame of NCHUNKS chunks of INT32_MAX bytes is large but
     possible, one byte more is not. */
  expect_open_succeeds("cbytes of NCHUNKS * INT32_MAX", F_CBYTES,
                       (int64_t) NCHUNKS * INT32_MAX, 8);
  expect_open_fails("cbytes of NCHUNKS * INT32_MAX + 1", F_CBYTES,
                    (int64_t) NCHUNKS * INT32_MAX + 1, 8);
  /* A sparse frame with no chunks has no compressed bytes either: one that claimed
     1 TiB used to open, and an append then rewrote its index before the trailer
     update rejected the new header, which left the frame unreadable. */
  clean_dir();
  {
    blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
    cparams.typesize = TYPESIZE;
    cparams.nthreads = 1;
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    storage.cparams = &cparams;
    storage.contiguous = false;
    storage.urlpath = (char *) DIRNAME;
    blosc2_schunk *schunk = blosc2_schunk_new(&storage);
    check(schunk != NULL, "empty: the sparse frame is created");
    if (schunk != NULL) {
      blosc2_schunk_free(schunk);
      if (patch_index(F_CBYTES, (int64_t) 1 << 40, 8) == 0) {
        schunk = blosc2_schunk_open(DIRNAME);
        check(schunk == NULL, "empty: a cbytes of 1 TiB for no chunks is rejected");
        if (schunk != NULL) {
          blosc2_schunk_free(schunk);
        }
      }
    }
  }
  /* ... but a sparse frame that only holds a chunk of 0 bytes is written by the
     library itself with nbytes 0, chunksize 0 and the cbytes of that chunk: it still
     opens. */
  clean_dir();
  {
    blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
    cparams.typesize = TYPESIZE;
    cparams.nthreads = 1;
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    storage.cparams = &cparams;
    storage.contiguous = false;
    storage.urlpath = (char *) DIRNAME;
    blosc2_schunk *schunk = blosc2_schunk_new(&storage);
    uint8_t none[1] = {0};
    check(schunk != NULL && blosc2_schunk_append_buffer(schunk, none, 0) == 1,
          "0-byte chunk: it can be appended to a sparse frame");
    if (schunk != NULL) {
      blosc2_schunk_free(schunk);
    }
    schunk = blosc2_schunk_open(DIRNAME);
    check(schunk != NULL, "0-byte chunk: the sparse frame still opens");
    if (schunk != NULL) {
      blosc2_schunk_free(schunk);
    }
    if (patch_index(F_CBYTES, (int64_t) 1 << 40, 8) == 0) {
      schunk = blosc2_schunk_open(DIRNAME);
      check(schunk == NULL, "0-byte chunk: a cbytes of 1 TiB is rejected too");
      if (schunk != NULL) {
        blosc2_schunk_free(schunk);
      }
    }
  }

  /* On a 32-bit build, a cbytes the bound allows (4 chunks of up to INT32_MAX bytes)
     can still exceed what realloc() takes: the copy must not size its buffer from the
     truncated capacity.  On 64 bits the same copy would ask for 4 GiB, so skip it. */
  if (sizeof(size_t) < sizeof(int64_t)) {
    clean_dir();
    if (make_sframe() == 0 && patch_index(F_CBYTES, (int64_t) 1 << 32, 8) == 0) {
      blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
      check(schunk != NULL, "32-bit: a cbytes of 2^32 for 4 chunks opens");
      if (schunk != NULL) {
        uint8_t *cframe = NULL;
        bool needs_free = false;
        int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
        check(len < 0, "32-bit: copying it to memory fails instead of truncating the size");
        if (needs_free && cframe != NULL) {
          free(cframe);
        }
        blosc2_schunk_free(schunk);
      }
    }
  }

  /* The same bounds hold for the counters of an already opened super-chunk: they can
     be near INT64_MAX (they come from the header) and must not wrap when a chunk is
     added or when a copy of the frame is sized from them. */
  clean_dir();
  if (make_sframe() == 0) {
    blosc2_schunk *schunk = blosc2_schunk_open(DIRNAME);
    check(schunk != NULL, "counters: the sparse frame opens");
    if (schunk != NULL) {
      uint8_t *cframe = NULL;
      bool needs_free = false;
      int64_t cbytes_orig = schunk->cbytes;
      schunk->cbytes = INT64_MAX - 16;
      int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
      check(len <= 0, "counters: sizing a copy of the frame from a huge cbytes fails");
      if (needs_free && cframe != NULL) {
        free(cframe);
      }
      /* The chunks must not be all zeros: a zero chunk is coded in its offset (no
         cbytes), so it would not reach the counter check at all. */
      const int32_t bigger = CHUNK_BYTES + 100;  /* also turns chunksize variable */
      uint8_t *buffer = malloc(bigger);
      for (int i = 0; i < bigger; i++) {
        buffer[i] = (uint8_t) (i * 13 + 1);
      }
      schunk->cbytes = INT64_MAX - 10;
      int64_t nbytes_before = schunk->nbytes;
      int32_t chunksize_before = schunk->chunksize;
      uint8_t flags2_before = schunk->flags2;
      int64_t rc = blosc2_schunk_append_buffer(schunk, buffer, CHUNK_BYTES);
      check(rc < 0, "counters: appending a chunk to a huge cbytes fails");
      rc = blosc2_schunk_append_buffer(schunk, buffer, bigger);
      check(rc < 0, "counters: appending a larger chunk to a huge cbytes fails");
      check(schunk->nchunks == NCHUNKS && schunk->nbytes == nbytes_before &&
            schunk->cbytes == INT64_MAX - 10,
            "counters: the failed appends change no counters");
      check(schunk->chunksize == chunksize_before && schunk->flags2 == flags2_before,
            "counters: the failed appends keep the chunk size and flags");

      blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
      cparams.typesize = TYPESIZE;
      cparams.nthreads = 1;
      blosc2_context *cctx = blosc2_create_cctx(cparams);
      uint8_t *chunk = malloc(CHUNK_BYTES + BLOSC2_MAX_OVERHEAD);
      int csize = blosc2_compress_ctx(cctx, buffer, CHUNK_BYTES, chunk,
                                      CHUNK_BYTES + BLOSC2_MAX_OVERHEAD);
      blosc2_free_ctx(cctx);
      check(csize > BLOSC2_MAX_OVERHEAD, "counters: a regular (not special) chunk to insert");
      rc = blosc2_schunk_insert_chunk(schunk, 0, chunk, true);
      check(rc == BLOSC2_ERROR_CHUNK_INSERT, "counters: inserting into a huge cbytes is an insert error");
      check(schunk->nchunks == NCHUNKS && schunk->cbytes == INT64_MAX - 10 &&
            schunk->chunksize == chunksize_before,
            "counters: the failed insert changes nothing");
      free(chunk);

      /* Updates replace the old chunk's sizes, so they must apply the delta through
         checked arithmetic as well (and leave everything as it was on failure). */
      uint32_t state = 123456789u;
      for (int i = 0; i < bigger; i++) {
        state = state * 1664525u + 1013904223u;
        buffer[i] = (uint8_t) (state >> 24);
      }
      schunk->cbytes = cbytes_orig;
      schunk->nbytes = INT64_MAX - 10;
      rc = blosc2_schunk_update_buffer(schunk, 0, buffer, bigger);
      check(rc < 0, "counters: updating a chunk to a huge nbytes fails");
      check(schunk->nchunks == NCHUNKS && schunk->nbytes == INT64_MAX - 10 &&
            schunk->cbytes == cbytes_orig && schunk->chunksize == chunksize_before &&
            schunk->flags2 == flags2_before,
            "counters: the failed update changes no counters or chunk size");
      schunk->nbytes = nbytes_before;
      schunk->cbytes = INT64_MAX - 1;
      rc = blosc2_schunk_update_buffer(schunk, 0, buffer, bigger);
      check(rc < 0, "counters: updating a chunk to a huge cbytes fails");
      check(schunk->nchunks == NCHUNKS && schunk->nbytes == nbytes_before &&
            schunk->cbytes == INT64_MAX - 1 && schunk->chunksize == chunksize_before &&
            schunk->flags2 == flags2_before,
            "counters: the failed update with a huge cbytes changes nothing");

      free(buffer);
      blosc2_schunk_free(schunk);
    }
  }

  clean_dir();
  blosc2_destroy();
  if (failures == 0) {
    printf("test_sframe_index_bounds: all checks passed\n");
    return EXIT_SUCCESS;
  }
  printf("test_sframe_index_bounds: %d check(s) failed\n", failures);
  return EXIT_FAILURE;
}
