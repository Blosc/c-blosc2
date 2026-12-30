/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

/* Slice arithmetic at the edges of int64.
   The slice readers, the slice writers and schunk_get_slice_nchunks() used to compute the
   byte range of a slice and the size of the chunk index array with plain multiplications:
   item indexes near INT64_MAX overflowed (undefined behaviour) and a chunk count near a
   multiple of 2^61 wrapped the allocation size to (almost) zero, so the loop that fills the
   index array wrote far past its end.  They must now report an error and leave the
   super-chunk alone. */

#include "test_common.h"
#include "cutest.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

/* A plain in-memory super-chunk (no b2nd metalayer, so the slice helpers of schunk.c are the
   ones that run) with `nchunks` chunks of `itemsize` bytes each. */
static blosc2_schunk *plain_schunk(int32_t typesize, int nchunks, int32_t itemsize) {
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = typesize;
  cparams.nthreads = 1;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  storage.contiguous = true;
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  if (schunk == NULL) {
    return NULL;
  }
  uint8_t *buf = calloc((size_t) itemsize, 1);
  if (buf == NULL) {
    blosc2_schunk_free(schunk);
    return NULL;
  }
  for (int i = 0; i < nchunks; i++) {
    buf[0] = (uint8_t) i;
    if (blosc2_schunk_append_buffer(schunk, buf, itemsize) < 0) {
      free(buf);
      blosc2_schunk_free(schunk);
      return NULL;
    }
  }
  free(buf);
  return schunk;
}

CUTEST_TEST_DATA(schunk_slice_bounds) {
  bool placeholder;
};

CUTEST_TEST_SETUP(schunk_slice_bounds) {
  BLOSC_UNUSED_PARAM(data);
  blosc2_init();
}

CUTEST_TEST_TEST(schunk_slice_bounds) {
  BLOSC_UNUSED_PARAM(data);
  int64_t *chunks_idx = NULL;
  int64_t nchunks;

  /* A chunk count near 2^61 wraps nchunks * sizeof(int64_t): must fail, not allocate 0 bytes
     and fill it.  chunksize is 1 byte here, so stop is the chunk count too. */
  blosc2_schunk *schunk = plain_schunk(1, 4, 1);
  CUTEST_ASSERT("cannot build the 1-byte-item super-chunk", schunk != NULL);
  CUTEST_ASSERT("chunksize should be 1", schunk->chunksize == 1);

  int64_t start = 0;
  int64_t stop = (int64_t) 1 << 61;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(schunk, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice of 2^61 chunks must be refused, not overflow the index array",
                nchunks < 0);
  CUTEST_ASSERT("refused slice must not hand back an index array", chunks_idx == NULL);

  /* The same through the public slice read and write entry points. */
  uint8_t buffer[64] = {0};
  CUTEST_ASSERT("a slice read of 2^61 items must fail",
                blosc2_schunk_get_slice_buffer(schunk, 0, stop, buffer) < 0);
  CUTEST_ASSERT("a slice write of 2^61 items must fail",
                blosc2_schunk_set_slice_buffer(schunk, 0, stop, buffer) < 0);

  /* INT64_MAX / 2 items: the byte range still fits, but indexes 2^62 chunks. */
  stop = INT64_MAX / 2;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(schunk, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice of INT64_MAX / 2 chunks must be refused", nchunks < 0);
  CUTEST_ASSERT("refused slice must not hand back an index array", chunks_idx == NULL);

  /* typesize 8: start * typesize overflows an int64 well below INT64_MAX items. */
  blosc2_schunk *wide = plain_schunk(8, 4, 8);
  CUTEST_ASSERT("cannot build the 8-byte-item super-chunk", wide != NULL);
  start = INT64_MAX / 2;
  stop = start + 2;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(wide, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice whose byte range overflows an int64 must be refused", nchunks < 0);
  CUTEST_ASSERT("refused slice must not hand back an index array", chunks_idx == NULL);
  CUTEST_ASSERT("the overflowing slice read must fail",
                blosc2_schunk_get_slice_buffer(wide, start, stop, buffer) < 0);
  CUTEST_ASSERT("the overflowing slice write must fail",
                blosc2_schunk_set_slice_buffer(wide, start, stop, buffer) < 0);

  /* In-range slices keep working exactly as before, including the ones that cross chunks. */
  blosc2_schunk *items = plain_schunk(1, 4, 4);  /* 16 items of 1 byte, 4 per chunk */
  CUTEST_ASSERT("cannot build the 16-item super-chunk", items != NULL);
  CUTEST_ASSERT("chunksize should be 4", items->chunksize == 4);
  start = 0;
  stop = 8;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(items, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice of two chunks", nchunks == 2);
  CUTEST_ASSERT("first chunk index", chunks_idx != NULL && chunks_idx[0] == 0);
  CUTEST_ASSERT("second chunk index", chunks_idx != NULL && chunks_idx[1] == 1);
  free(chunks_idx);

  start = 3;   /* ends inside the second chunk */
  stop = 6;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(items, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice spanning chunks 0 and 1", nchunks == 2);
  free(chunks_idx);

  start = 4;   /* starts at a chunk boundary */
  stop = 8;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(items, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice of one whole chunk", nchunks == 1);
  CUTEST_ASSERT("chunk index", chunks_idx != NULL && chunks_idx[0] == 1);
  free(chunks_idx);

  uint8_t read[16] = {0};
  CUTEST_ASSERT("reading the whole super-chunk", blosc2_schunk_get_slice_buffer(items, 0, 16, read) == 0);
  for (int i = 0; i < 16; i++) {
    // Chunk n holds one item of 4 bytes: its index in the first byte, zeros after it
    CUTEST_ASSERT("byte copied by the slice read",
                  read[i] == (uint8_t) ((i % 4 == 0) ? i / 4 : 0));
  }
  uint8_t write[4] = {7, 8, 9, 10};
  CUTEST_ASSERT("writing a slice inside one chunk",
                blosc2_schunk_set_slice_buffer(items, 4, 8, write) == 0);
  uint8_t check[4] = {0};
  CUTEST_ASSERT("reading back the written slice",
                blosc2_schunk_get_slice_buffer(items, 4, 8, check) == 0);
  for (int i = 0; i < 4; i++) {
    CUTEST_ASSERT("byte written by the slice write", check[i] == write[i]);
  }

  /* A slice that ends past the stored items is refused before anything happens: the
     index is not sized by `stop` alone, and a write does not update the chunks that
     come before the missing ones. */
  start = 0;
  stop = 17;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(items, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice past the last item must be refused", nchunks < 0);
  CUTEST_ASSERT("refused slice must not hand back an index array", chunks_idx == NULL);
  start = 0;
  stop = (int64_t) 1 << 30;  /* 2^30 chunks of 1 byte: an 8 GiB index */
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(schunk, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("a slice of 2^30 items over 4 must be refused", nchunks < 0);
  CUTEST_ASSERT("refused slice must not hand back an index array", chunks_idx == NULL);
  uint8_t past[8] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7};
  CUTEST_ASSERT("a slice write past the last item must fail",
                blosc2_schunk_set_slice_buffer(items, 12, 20, past) < 0);
  CUTEST_ASSERT("a slice read past the last item must fail",
                blosc2_schunk_get_slice_buffer(items, 12, 20, past) < 0);
  CUTEST_ASSERT("reading the last chunk after the refused write",
                blosc2_schunk_get_slice_buffer(items, 12, 16, check) == 0);
  CUTEST_ASSERT("the refused write left the last chunk alone",
                check[0] == 3 && check[1] == 0 && check[2] == 0 && check[3] == 0);

  /* Typesize above BLOSC_MAX_TYPESIZE: chunks record a typesize of 1, and the byte
     accounting of the slice must still follow the super-chunk typesize. */
  blosc2_schunk *big = plain_schunk(1000, 2, 2000);  /* 4 items, 2 per chunk */
  CUTEST_ASSERT("cannot build the large-typesize super-chunk", big != NULL);
  start = 2;
  stop = 3;
  chunks_idx = NULL;
  nchunks = blosc2_get_slice_nchunks(big, &start, &stop, &chunks_idx);
  CUTEST_ASSERT("one large item in the second chunk", nchunks == 1);
  CUTEST_ASSERT("large item chunk index", chunks_idx != NULL && chunks_idx[0] == 1);
  free(chunks_idx);

  /* The reorder and delete entry points used to dereference their arguments unchecked. */
  CUTEST_ASSERT("reordering with a NULL order must fail",
                blosc2_schunk_reorder_offsets(items, NULL) < 0);
  /* An empty super-chunk with no attached frame has nothing to reorder, and it must
     keep succeeding as it did before (this is the path that takes the index array). */
  blosc2_cparams empty_cparams = BLOSC2_CPARAMS_DEFAULTS;
  empty_cparams.typesize = 4;
  empty_cparams.nthreads = 1;
  blosc2_storage empty_storage = BLOSC2_STORAGE_DEFAULTS;
  empty_storage.cparams = &empty_cparams;  /* contiguous stays false: no frame */
  blosc2_schunk *empty = blosc2_schunk_new(&empty_storage);
  CUTEST_ASSERT("cannot build the empty super-chunk", empty != NULL);
  int64_t no_order = 0;
  CUTEST_ASSERT("reordering an empty super-chunk",
                blosc2_schunk_reorder_offsets(empty, &no_order) == 0);
  blosc2_schunk_free(empty);
  CUTEST_ASSERT("deleting from a NULL super-chunk must fail",
                blosc2_schunk_delete_chunk(NULL, 0) < 0);
  int64_t order[4] = {3, 2, 1, 0};
  CUTEST_ASSERT("reordering the chunks", blosc2_schunk_reorder_offsets(items, order) == 0);
  CUTEST_ASSERT("reading after the reorder", blosc2_schunk_get_slice_buffer(items, 0, 16, read) == 0);
  CUTEST_ASSERT("the last chunk comes first now", read[0] == 3);

  blosc2_schunk_free(big);
  blosc2_schunk_free(items);
  blosc2_schunk_free(wide);
  blosc2_schunk_free(schunk);
  return 0;
}

CUTEST_TEST_TEARDOWN(schunk_slice_bounds) {
  BLOSC_UNUSED_PARAM(data);
  blosc2_destroy();
}

int main(void) {
  CUTEST_TEST_RUN(schunk_slice_bounds);
}
