/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Regression test: the DELTA filter must roundtrip the trailing bytes of
  buffers/blocks whose size is not a multiple of the type size.  The
  encoder used to leave them unwritten (so they carried whatever the
  scratch buffer held) and the decoder left the encoded bytes in place,
  which silently corrupted the tail of the buffer.

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
 **********************************************************************/

#include "test_common.h"

int tests_run = 0;

static char fail_detail[256];

static char* roundtrip(int32_t nbytes, int32_t typesize, int delta, int shuffle, int codec) {
  uint8_t* in = malloc((size_t)nbytes);
  uint8_t* out = malloc((size_t)nbytes);
  int32_t cap = nbytes + 1024;
  uint8_t* chunk = malloc((size_t)cap);
  if (in == NULL || out == NULL || chunk == NULL) {
    return "ERROR: allocation failed";
  }
  for (int32_t i = 0; i < nbytes; i++) {
    in[i] = (uint8_t)(0x20 + (i % 97));
  }

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode = (uint8_t)codec;
  cparams.clevel = 5;
  cparams.typesize = (uint8_t)typesize;
  cparams.nthreads = 1;
  cparams.use_dict = 0;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    cparams.filters[i] = 0;
    cparams.filters_meta[i] = 0;
  }
  if (shuffle) {
    cparams.filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_SHUFFLE;
  }
  if (delta) {
    cparams.filters[BLOSC2_MAX_FILTERS - 2] = BLOSC_DELTA;
  }

  blosc2_context* cctx = blosc2_create_cctx(cparams);
  int32_t cbytes = blosc2_compress_ctx(cctx, in, nbytes, chunk, cap);
  blosc2_free_ctx(cctx);
  if (cbytes <= 0) {
    snprintf(fail_detail, sizeof(fail_detail),
             "ERROR: compression failed (nbytes=%d typesize=%d delta=%d shuffle=%d codec=%d rc=%d)",
             nbytes, typesize, delta, shuffle, codec, cbytes);
    free(in); free(out); free(chunk);
    return fail_detail;
  }

  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.nthreads = 1;
  blosc2_context* dctx = blosc2_create_dctx(dparams);
  memset(out, 0xEE, (size_t)nbytes);
  int32_t rc = blosc2_decompress_ctx(dctx, chunk, cbytes, out, nbytes);
  blosc2_free_ctx(dctx);

  char* result = NULL;
  if (rc != nbytes) {
    snprintf(fail_detail, sizeof(fail_detail),
             "ERROR: decompression returned %d instead of %d (nbytes=%d typesize=%d delta=%d shuffle=%d)",
             rc, nbytes, nbytes, typesize, delta, shuffle);
    result = fail_detail;
  }
  else {
    for (int32_t i = 0; i < nbytes; i++) {
      if (out[i] != in[i]) {
        snprintf(fail_detail, sizeof(fail_detail),
                 "ERROR: roundtrip mismatch at byte %d of %d (typesize=%d delta=%d shuffle=%d codec=%d: got 0x%02x want 0x%02x)",
                 i, nbytes, typesize, delta, shuffle, codec, out[i], in[i]);
        result = fail_detail;
        break;
      }
    }
  }

  free(in); free(out); free(chunk);
  return result;
}

/* Sizes deliberately include values that are not multiples of the type sizes
   below, which is what used to be silently truncated by the DELTA filter. */
static char* test_delta_tail_all_typesizes(void) {
  const int32_t sizes[] = {1, 2, 3, 5, 7, 13, 50, 51, 53, 99, 127, 129, 255, 258, 1000};
  const int32_t typesizes[] = {1, 2, 3, 4, 8, 16};
  const int codecs[] = {BLOSC_BLOSCLZ, BLOSC_LZ4};

  for (size_t c = 0; c < sizeof(codecs) / sizeof(codecs[0]); c++) {
    for (size_t t = 0; t < sizeof(typesizes) / sizeof(typesizes[0]); t++) {
      for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        for (int shuffle = 0; shuffle < 2; shuffle++) {
          char* res = roundtrip(sizes[s], typesizes[t], 1, shuffle, codecs[c]);
          mu_assert(res == NULL ? "" : res, res == NULL);
        }
      }
    }
  }
  return NULL;
}

/* Blocks are aligned here: the DELTA filter must keep working as before. */
static char* test_delta_aligned_blocks(void) {
  const int32_t sizes[] = {16, 64, 256, 1024, 4096};
  const int32_t typesizes[] = {1, 2, 4, 8, 16};
  for (size_t t = 0; t < sizeof(typesizes) / sizeof(typesizes[0]); t++) {
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
      char* res = roundtrip(sizes[s], typesizes[t], 1, 0, BLOSC_BLOSCLZ);
      mu_assert(res == NULL ? "" : res, res == NULL);
    }
  }
  return NULL;
}


static char* all_tests(void) {
  mu_run_test(test_delta_tail_all_typesizes);
  mu_run_test(test_delta_aligned_blocks);
  return NULL;
}

int main(void) {
  char* result;

  blosc2_init();
  blosc2_set_nthreads(1);
  printf("Blosc version info: %s (%s)\n", BLOSC2_VERSION_STRING, BLOSC2_VERSION_DATE);

  result = all_tests();
  if (result != EXIT_SUCCESS) {
    printf(" (%s)\n", result);
  }
  else {
    printf(" ALL TESTS PASSED");
  }
  printf("\tTests run: %d\n", tests_run);

  blosc2_destroy();
  return result != EXIT_SUCCESS;
}
