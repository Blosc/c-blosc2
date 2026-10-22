/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)
*/

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "blosc2.h"
#include "cutest.h"
#include "../blosc/context.h"


#define CHUNKSIZE (5 * 1000)
#define EXPANSION_CODEC 160
#define EXPANSION_CODEC16 161
#define EXPANSION_NBYTES 16
#define EXPANSION_TAG 0xAB


/* Passthrough codec: declares expansion but returns exactly its input size. */
static int codec_encoder(const uint8_t* input, int32_t input_len,
                         uint8_t* output, int32_t output_len,
                         uint8_t meta,
                         blosc2_cparams* cparams, const void* chunk) {
  BLOSC_UNUSED_PARAM(meta);
  BLOSC_UNUSED_PARAM(cparams);
  BLOSC_UNUSED_PARAM(chunk);
  if (output_len < input_len) {
    return 0;
  }
  memcpy(output, input, (size_t)input_len);
  return input_len;
}

static int codec_decoder(const uint8_t* input, int32_t input_len,
                         uint8_t* output, int32_t output_len,
                         uint8_t meta,
                         blosc2_dparams* dparams, const void* chunk) {
  BLOSC_UNUSED_PARAM(meta);
  BLOSC_UNUSED_PARAM(dparams);
  BLOSC_UNUSED_PARAM(chunk);
  if (output_len < input_len) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  memcpy(output, input, (size_t)input_len);
  return input_len;
}

/* Codec that actually expands its input with a trailing tag. */
static int exp16_encoder(const uint8_t* input, int32_t input_len,
                         uint8_t* output, int32_t output_len,
                         uint8_t meta,
                         blosc2_cparams* cparams, const void* chunk) {
  BLOSC_UNUSED_PARAM(meta);
  BLOSC_UNUSED_PARAM(cparams);
  BLOSC_UNUSED_PARAM(chunk);
  if (output_len < input_len + EXPANSION_NBYTES) {
    /* Not enough room for the expansion: signal "could not compress". */
    return 0;
  }
  memcpy(output, input, (size_t)input_len);
  memset(output + input_len, EXPANSION_TAG, EXPANSION_NBYTES);
  return input_len + EXPANSION_NBYTES;
}

static int exp16_decoder(const uint8_t* input, int32_t input_len,
                         uint8_t* output, int32_t output_len,
                         uint8_t meta,
                         blosc2_dparams* dparams, const void* chunk) {
  BLOSC_UNUSED_PARAM(meta);
  BLOSC_UNUSED_PARAM(dparams);
  BLOSC_UNUSED_PARAM(chunk);
  if (input_len != output_len + EXPANSION_NBYTES) {
    return BLOSC2_ERROR_DATA;
  }
  for (int i = 0; i < EXPANSION_NBYTES; i++) {
    if (input[output_len + i] != EXPANSION_TAG) {
      return BLOSC2_ERROR_DATA;
    }
  }
  memcpy(output, input, (size_t)output_len);
  return output_len;
}

CUTEST_TEST_DATA(expansion) {
  blosc2_cparams cparams;
  blosc2_dparams dparams;
};

CUTEST_TEST_SETUP(expansion) {
  blosc2_init();
  data->cparams = BLOSC2_CPARAMS_DEFAULTS;
  data->cparams.typesize = sizeof(int32_t);
  data->dparams = BLOSC2_DPARAMS_DEFAULTS;
}

CUTEST_TEST_TEST(expansion) {
  int rc;

  /* Shared fixtures for the compressions below. */
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE];
  static int32_t dest[CHUNKSIZE];
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }
  uint8_t* cbuffer = malloc((size_t)isize + 1024);

  /* The declared expansion reaches the compression context. */
  blosc2_codec expcodec;
  expcodec.compname = "expander";
  expcodec.version = 1;
  expcodec.compcode = EXPANSION_CODEC;
  expcodec.complib = EXPANSION_CODEC;
  expcodec.encoder = codec_encoder;
  expcodec.decoder = codec_decoder;
  expcodec.max_expansion = EXPANSION_NBYTES;
  rc = blosc2_register_codec(&expcodec);
  CUTEST_ASSERT("Error registering the expanding codec", rc == BLOSC2_ERROR_SUCCESS);

  blosc2_cparams cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC;
  blosc2_context* cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  CUTEST_ASSERT("Expansion capability not propagated to the context",
                cctx->codec_max_expansion == EXPANSION_NBYTES);

  /* A codec that declares expansion but encodes a stream to exactly its
     uncompressed size must be refused: such a stream is indistinguishable
     from the raw-stream encoding and would be read back as plaintext. */
  int cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("A stream of exactly neblock from an expanding codec must be refused",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);

  /* Built-in codecs never expand. */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  CUTEST_ASSERT("Built-in codecs must not declare expansion",
                cctx->codec_max_expansion == 0);
  blosc2_free_ctx(cctx);

  /* Neither do unregistered user compcodes. */
  cparams.compcode = 200;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  CUTEST_ASSERT("Unregistered compcodes must not declare expansion",
                cctx->codec_max_expansion == 0);
  blosc2_free_ctx(cctx);

  /* The schunk path propagates the capability too. */
  cparams.compcode = EXPANSION_CODEC;
  blosc2_storage storage = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk = blosc2_schunk_new(&storage);
  CUTEST_ASSERT("Error creating the schunk", schunk != NULL);
  CUTEST_ASSERT("Expansion capability not propagated to the schunk",
                schunk->cctx->codec_max_expansion == EXPANSION_NBYTES);
  blosc2_schunk_free(schunk);

  /* A codec that truly expands gets the output room it declared.  Before the
     output budget accounted for expansion, its cbytes > neblock was rejected
     with BLOSC2_ERROR_WRITE_BUFFER. */
  blosc2_codec exp16;
  exp16.compname = "expander16";
  exp16.version = 1;
  exp16.compcode = EXPANSION_CODEC16;
  exp16.complib = EXPANSION_CODEC16;
  exp16.encoder = exp16_encoder;
  exp16.decoder = exp16_decoder;
  exp16.max_expansion = EXPANSION_NBYTES;
  rc = blosc2_register_codec(&exp16);
  CUTEST_ASSERT("Error registering the truly expanding codec", rc == BLOSC2_ERROR_SUCCESS);

  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  CUTEST_ASSERT("Expansion capability not propagated to the context",
                cctx->codec_max_expansion == EXPANSION_NBYTES);

  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with the truly expanding codec", cbytes > 0);
  CUTEST_ASSERT("Expanding chunks are larger than their uncompressed size", cbytes > isize);
  blosc2_free_ctx(cctx);

  blosc2_context* dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  int dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  /* Partial reads (getitem) must also handle streams larger than their
     uncompressed size. */
  int start = 100;
  int nitems = 200;
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, start, nitems, dest,
                              nitems * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Error in partial decompression", dbytes == nitems * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Partial read data mismatch",
                memcmp(src + start, dest, (size_t)dbytes) == 0);
  blosc2_free_ctx(dctx);

  /* A destination too small for the expanded output must fail with a distinct
     error, never silently degrade to a raw (plaintext) copy. */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize / 2 + 64);
  CUTEST_ASSERT("A too-small destination for an expanding codec must fail",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);

  /* A tampered tag must not release plaintext. */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with the truly expanding codec", cbytes > 0);
  blosc2_free_ctx(cctx);
  cbuffer[cbytes - 1] ^= 0xFF;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Decoding with a tampered tag must fail", dbytes < 0);
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* Multiple blocks (including a leftover one) with an expanding codec. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cparams.blocksize = 4096;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing multiple blocks with the expanding codec", cbytes > 0);
  blosc2_free_ctx(cctx);

  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing multiple blocks", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  /* A partial read spanning two blocks must work too. */
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, 900, 400, dest,
                              400 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Error in multi-block partial decompression",
                dbytes == 400 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Multi-block partial read data mismatch",
                memcmp(src + 900, dest, (size_t)dbytes) == 0);
  blosc2_free_ctx(dctx);

  /* The same through the threaded compression/decompression paths. */
  cparams.nthreads = 4;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with threads and the expanding codec", cbytes > 0);
  blosc2_free_ctx(cctx);

  blosc2_dparams dparams_threaded = data->dparams;
  dparams_threaded.nthreads = 4;
  dctx = blosc2_create_dctx(dparams_threaded);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing with threads", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* Schunk append must fail closed: it sizes the chunk buffer as
     nbytes + BLOSC2_MAX_OVERHEAD, leaving no room for the expansion.
     Callers will be made expansion-aware in the chaining work. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  blosc2_storage storage16 = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk16 = blosc2_schunk_new(&storage16);
  CUTEST_ASSERT("Error creating the schunk", schunk16 != NULL);
  int64_t nchunks = blosc2_schunk_append_buffer(schunk16, src, isize);
  CUTEST_ASSERT("Schunk append with an expanding codec must fail closed",
                nchunks == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_schunk_free(schunk16);

  /* Out-of-range expansions are rejected at registration time. */
  blosc2_codec badcodec;
  badcodec = exp16;
  badcodec.compcode = 162;
  badcodec.max_expansion = -1;
  rc = blosc2_register_codec(&badcodec);
  CUTEST_ASSERT("Negative max_expansion must be rejected", rc != BLOSC2_ERROR_SUCCESS);

  badcodec.compcode = 163;
  badcodec.max_expansion = 2147483647;  /* way over the sanity cap */
  rc = blosc2_register_codec(&badcodec);
  CUTEST_ASSERT("Excessive max_expansion must be rejected", rc != BLOSC2_ERROR_SUCCESS);

  badcodec.compcode = 164;
  badcodec.max_expansion = 0;
  rc = blosc2_register_codec(&badcodec);
  CUTEST_ASSERT("Zero max_expansion must be accepted", rc == BLOSC2_ERROR_SUCCESS);

  return BLOSC2_ERROR_SUCCESS;
}

CUTEST_TEST_TEARDOWN(expansion) {
  BLOSC_UNUSED_PARAM(data);
  blosc2_destroy();
}

int main() {
  CUTEST_TEST_RUN(expansion);
}
