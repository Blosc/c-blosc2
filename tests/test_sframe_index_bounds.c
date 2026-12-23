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
      schunk->cbytes = INT64_MAX - 16;
      int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
      check(len <= 0, "counters: sizing a copy of the frame from a huge cbytes fails");
      if (needs_free && cframe != NULL) {
        free(cframe);
      }
      schunk->cbytes = INT64_MAX - 10;
      uint8_t *buffer = calloc(1, CHUNK_BYTES);
      int64_t rc = blosc2_schunk_append_buffer(schunk, buffer, CHUNK_BYTES);
      check(rc < 0, "counters: appending a chunk to a huge cbytes fails");
      check(schunk->nchunks == NCHUNKS, "counters: the failed append changes no counters");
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
