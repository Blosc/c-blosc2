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

/* Codec reached through the extended (v2) callbacks: like exp16, but logging
   the coordinates of every stream it is asked to process. */
#define V2_CODEC 166
#define V2_MAX_LOG 128
static int64_t v2_log_nchunk[V2_MAX_LOG];
static int32_t v2_log_nblock[V2_MAX_LOG];
static int32_t v2_log_nstream[V2_MAX_LOG];
static bool v2_log_has_cparams[V2_MAX_LOG];
static bool v2_log_has_dparams[V2_MAX_LOG];
static int v2_nlog = 0;
static bool v2_log_enabled = true;

static void v2_log_reset(void) {
  v2_nlog = 0;
}

static void v2_log_coords(blosc2_codec_params* params) {
  if (!v2_log_enabled || v2_nlog >= V2_MAX_LOG) {
    return;
  }
  v2_log_nchunk[v2_nlog] = params->nchunk;
  v2_log_nblock[v2_nlog] = params->nblock;
  v2_log_nstream[v2_nlog] = params->nstream;
  v2_log_has_cparams[v2_nlog] = params->cparams != NULL;
  v2_log_has_dparams[v2_nlog] = params->dparams != NULL;
  v2_nlog++;
}

static int v2_encoder(blosc2_codec_params* params) {
  v2_log_coords(params);
  if (params->output_len < params->input_len + EXPANSION_NBYTES) {
    /* Not enough room for the expansion: signal "could not compress". */
    return 0;
  }
  memcpy(params->output, params->input, (size_t)params->input_len);
  memset(params->output + params->input_len, EXPANSION_TAG, EXPANSION_NBYTES);
  return params->input_len + EXPANSION_NBYTES;
}

static int v2_decoder(blosc2_codec_params* params) {
  v2_log_coords(params);
  if (params->input_len != params->output_len + EXPANSION_NBYTES) {
    return BLOSC2_ERROR_DATA;
  }
  for (int i = 0; i < EXPANSION_NBYTES; i++) {
    if (params->input[params->output_len + i] != EXPANSION_TAG) {
      return BLOSC2_ERROR_DATA;
    }
  }
  memcpy(params->output, params->input, (size_t)params->output_len);
  return params->output_len;
}

/* Prefilter that always fails; with disposable output its result is discarded. */
static int failing_prefilter(blosc2_prefilter_params* params) {
  BLOSC_UNUSED_PARAM(params);
  return 1;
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
  blosc2_codec expcodec = BLOSC2_CODEC_DEFAULTS;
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
  blosc2_codec exp16 = BLOSC2_CODEC_DEFAULTS;
  exp16.compname = "expander16";
  exp16.version = 1;
  exp16.compcode = EXPANSION_CODEC16;
  exp16.complib = EXPANSION_CODEC16;
  exp16.encoder = exp16_encoder;
  exp16.decoder = exp16_decoder;
  exp16.max_expansion = EXPANSION_NBYTES;
  rc = blosc2_register_codec(&exp16);
  CUTEST_ASSERT("Error registering the truly expanding codec", rc == BLOSC2_ERROR_SUCCESS);

  /* The same behavior through the extended (v2) callbacks. */
  blosc2_codec v2codec = BLOSC2_CODEC_DEFAULTS;
  v2codec.compname = "v2expander";
  v2codec.version = 1;
  v2codec.compcode = V2_CODEC;
  v2codec.complib = V2_CODEC;
  v2codec.encoder2 = v2_encoder;
  v2codec.decoder2 = v2_decoder;
  v2codec.max_expansion = EXPANSION_NBYTES;
  rc = blosc2_register_codec(&v2codec);
  CUTEST_ASSERT("Error registering the v2 codec", rc == BLOSC2_ERROR_SUCCESS);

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

  /* A constant stream must not fall back to the run-length encoding: that
     encoding stores the stream's value in cleartext, bypassing the codec.
     Expansion-declaring codecs must refuse to emit it. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  memset(src, 0x5A, (size_t)isize);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Run-length encodings must be refused for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);
  free(cbuffer);
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }

  /* Same for a disposable prefilter output: it must not be encoded as a
     fake run of 0s that readers materialize without involving the codec. */
  blosc2_prefilter_params preparams = {0};
  preparams.output_is_disposable = true;
  cparams.prefilter = failing_prefilter;
  cparams.preparams = &preparams;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Disposable outputs must be refused for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* Reader-side enforcement: a forged chunk pairing an expansion-declaring
     compcode with bypass encodings must not release plaintext.  Compress with
     a regular codec (which emits the encodings) and then patch the header's
     compcode to the expanding codec.  Header bytes: 2 = flags (compformat in
     bits 5-7), 22 = udcompcode (extended header). */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.blocksize = isize / 2;

  /* Runs of 0s (stream lengths of 0): first block all zeros, second all 0x5A,
     so that the chunk is not re-encoded as a special-value chunk. */
  memset(src, 0, (size_t)isize / 2);
  memset((uint8_t*)src + isize / 2, 0x5A, (size_t)isize / 2);
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with a regular codec", cbytes > 0);
  blosc2_free_ctx(cctx);
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing the runs of 0s", dbytes == isize);
  CUTEST_ASSERT("Runs of 0s data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);

  /* Once the chunk pretends to come from the expanding codec, the runs are
     refused rather than materialized without the codec. */
  cbuffer[2] = (uint8_t)((cbuffer[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  cbuffer[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Forged runs of 0s must be refused for expanding codecs",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  CUTEST_ASSERT("Expansion capability not propagated to the decompression context",
                dctx->codec_max_expansion == EXPANSION_NBYTES);
  blosc2_free_ctx(dctx);

  /* A run of a non-zero byte (a negative stream length + token). */
  memset(src, 0x5A, (size_t)isize);
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing a constant stream with a regular codec", cbytes > 0);
  blosc2_free_ctx(cctx);
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing the constant run", dbytes == isize);
  CUTEST_ASSERT("Constant run data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);

  cbuffer[2] = (uint8_t)((cbuffer[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  cbuffer[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("A forged constant run must be refused for expanding codecs",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  /* Partial reads must fail closed too. */
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("A forged constant run must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  /* A raw-copy stream (cbytes == neblock) is a cleartext bypass as well. */
  uint32_t xorshift = 0x12345678u;
  for (int i = 0; i < CHUNKSIZE; i++) {
    xorshift ^= xorshift << 13;
    xorshift ^= xorshift >> 17;
    xorshift ^= xorshift << 5;
    src[i] = (int32_t)xorshift;
  }
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing raw streams with a regular codec", cbytes > 0);
  blosc2_free_ctx(cctx);
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing the raw streams", dbytes == isize);
  CUTEST_ASSERT("Raw stream data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);

  cbuffer[2] = (uint8_t)((cbuffer[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  cbuffer[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Forged raw streams must be refused for expanding codecs",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);
  free(cbuffer);
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }

  /* The whole-chunk memcpy fallbacks must be refused for expanding codecs:
     they store the plaintext without ever involving the codec.  First
     clevel 0... */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cparams.clevel = 0;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("clevel 0 must be refused for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);

  /* ... then a buffer too small to compress (smaller than
     BLOSC_MIN_BUFFERSIZE)... */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, 16, cbuffer, 256);
  CUTEST_ASSERT("Small buffers must be refused for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);

  /* ... and a destination too small for the header + block starts. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cparams.blocksize = 1024;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, 64);
  CUTEST_ASSERT("A too-small destination must be refused for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* Regular codecs keep the fallbacks: clevel 0 and tiny buffers memcpy,
     and a small destination keeps the legacy "did not fit" 0 return. */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.clevel = 0;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("clevel 0 with a regular codec must still memcpy", cbytes > 0);
  blosc2_free_ctx(cctx);

  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, 16, cbuffer, 256);
  CUTEST_ASSERT("Small buffers with a regular codec must still memcpy", cbytes > 0);
  blosc2_free_ctx(cctx);

  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.blocksize = 1024;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, 64);
  CUTEST_ASSERT("Regular codecs must keep the did-not-fit 0 return", cbytes == 0);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* Dictionary training emits raw sample copies of the input without
     invoking the codec.  It cannot be combined with an expanding codec:
     use_dict is gated to LZ4/LZ4HC/ZSTD (which never declare expansion), so
     the combination is rejected at parameter validation. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cparams.use_dict = 1;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Dictionary training must not be reachable for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  cparams = data->cparams;
  cparams.compcode = BLOSC_LZ4;
  cparams.use_dict = 1;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Dictionary training with a regular codec must keep working", cbytes > 0);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* A per-stream output budget of zero (ntbytes already at destsize) must be
     refused for expanding codecs rather than degrade to a raw copy. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc(1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, 36);
  CUTEST_ASSERT("A zero per-stream budget must be refused for expanding codecs",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);

  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, 36);
  CUTEST_ASSERT("Regular codecs must keep the did-not-fit 0 return", cbytes == 0);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* Special-value chunks (zeros, uninit, NaNs, repeated values) are
     materialized by readers without involving the codec, so creating them
     must be refused for expanding codecs. */
  uint8_t special_dest[BLOSC_EXTENDED_HEADER_LENGTH + sizeof(int32_t)];
  int32_t repeatval = 0x01020304;
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  rc = blosc2_chunk_zeros(cparams, isize, special_dest, sizeof(special_dest));
  CUTEST_ASSERT("zeros chunks must be refused for expanding codecs",
                rc == BLOSC2_ERROR_CODEC_EXPANSION);
  rc = blosc2_chunk_uninit(cparams, isize, special_dest, sizeof(special_dest));
  CUTEST_ASSERT("uninit chunks must be refused for expanding codecs",
                rc == BLOSC2_ERROR_CODEC_EXPANSION);
  rc = blosc2_chunk_nans(cparams, isize, special_dest, sizeof(special_dest));
  CUTEST_ASSERT("nans chunks must be refused for expanding codecs",
                rc == BLOSC2_ERROR_CODEC_EXPANSION);
  rc = blosc2_chunk_repeatval(cparams, isize, special_dest, sizeof(special_dest), &repeatval);
  CUTEST_ASSERT("repeatval chunks must be refused for expanding codecs",
                rc == BLOSC2_ERROR_CODEC_EXPANSION);

  /* Regular codecs keep them. */
  cparams.compcode = BLOSC_BLOSCLZ;
  rc = blosc2_chunk_zeros(cparams, isize, special_dest, sizeof(special_dest));
  CUTEST_ASSERT("zeros chunks with a regular codec must keep working",
                rc == BLOSC_EXTENDED_HEADER_LENGTH);
  rc = blosc2_chunk_repeatval(cparams, isize, special_dest, sizeof(special_dest), &repeatval);
  CUTEST_ASSERT("repeatval chunks with a regular codec must keep working",
                rc == BLOSC_EXTENDED_HEADER_LENGTH + (int32_t)sizeof(int32_t));

  /* The same refusals apply through the schunk special-fill API (both its
     in-memory and frame paths build on the blosc2_chunk_* constructors). */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  blosc2_storage storage_fill = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk_fill = blosc2_schunk_new(&storage_fill);
  CUTEST_ASSERT("Error creating the schunk", schunk_fill != NULL);
  int64_t fill_rc = blosc2_schunk_fill_special(schunk_fill, 1000, BLOSC2_SPECIAL_ZERO,
                                               1000 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Special fills must be refused for expanding codecs", fill_rc < 0);
  blosc2_schunk_free(schunk_fill);

  cparams.compcode = BLOSC_BLOSCLZ;
  blosc2_storage storage_fill_ok = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk_fill_ok = blosc2_schunk_new(&storage_fill_ok);
  CUTEST_ASSERT("Error creating the schunk", schunk_fill_ok != NULL);
  fill_rc = blosc2_schunk_fill_special(schunk_fill_ok, 1000, BLOSC2_SPECIAL_ZERO,
                                       1000 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Special fills with a regular codec must keep working", fill_rc == 1);
  blosc2_schunk_free(schunk_fill_ok);

  /* Reader-side: a forged special-value chunk paired with an
     expansion-declaring compcode must be refused rather than materialized
     without the codec.  Header bytes: 2 = flags (compformat in bits 5-7),
     22 = udcompcode (extended header). */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  uint8_t special_chunk[BLOSC_EXTENDED_HEADER_LENGTH + sizeof(int32_t)];
  rc = blosc2_chunk_zeros(cparams, isize, special_chunk, BLOSC_EXTENDED_HEADER_LENGTH);
  CUTEST_ASSERT("Error creating a zeros chunk", rc == BLOSC_EXTENDED_HEADER_LENGTH);

  /* Positive control: the special chunk decodes fine with its own codec. */
  memset(dest, 0xFF, (size_t)isize);
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, special_chunk, rc, dest, isize);
  CUTEST_ASSERT("Error decompressing the special chunk", dbytes == isize);
  for (int i = 0; i < CHUNKSIZE; i++) {
    if (dest[i] != 0) {
      CUTEST_ASSERT("Special chunk data mismatch", 0);
    }
  }
  blosc2_free_ctx(dctx);

  /* Forged: attribute the special chunk to the expanding codec. */
  special_chunk[2] = (uint8_t)((special_chunk[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  special_chunk[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, special_chunk, rc, dest, isize);
  CUTEST_ASSERT("Forged special chunks must be refused for expanding codecs",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  /* Partial reads must fail closed too. */
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, special_chunk, rc, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Forged special chunks must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  /* Reader-side: a forged memcpy'ed chunk paired with an expansion-declaring
     compcode must be refused too — its payload is a plaintext copy that never
     went through the codec. */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.clevel = 0;   /* forces the memcpy'ed chunk format */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + BLOSC_EXTENDED_HEADER_LENGTH + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer,
                               isize + BLOSC_EXTENDED_HEADER_LENGTH + 1024);
  CUTEST_ASSERT("Error creating the memcpy'ed chunk",
                cbytes == BLOSC_EXTENDED_HEADER_LENGTH + isize);
  blosc2_free_ctx(cctx);

  /* Positive control: the memcpy'ed chunk decodes fine with its own codec. */
  memset(dest, 0, (size_t)isize);
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing the memcpy'ed chunk", dbytes == isize);
  CUTEST_ASSERT("Memcpy'ed chunk data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);

  /* Forged: attribute it to the expanding codec. */
  cbuffer[2] = (uint8_t)((cbuffer[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  cbuffer[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Forged memcpy'ed chunks must be refused for expanding codecs",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Forged memcpy'ed chunks must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* Schunk append accounts for the per-stream expansion, so incompressible
     data appends (and reads back) fine... */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  blosc2_storage storage16 = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk16 = blosc2_schunk_new(&storage16);
  CUTEST_ASSERT("Error creating the schunk", schunk16 != NULL);
  int64_t nchunks = blosc2_schunk_append_buffer(schunk16, src, isize);
  CUTEST_ASSERT("Schunk append with an expanding codec must work", nchunks == 1);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk16, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the appended chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  /* ...while data that would need a bypass encoding keeps failing closed. */
  memset(src, 0, (size_t)isize);
  nchunks = blosc2_schunk_append_buffer(schunk16, src, isize);
  CUTEST_ASSERT("Appends needing bypass encodings must keep failing closed",
                nchunks == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_schunk_free(schunk16);
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }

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

  /* If a codec defines both the legacy and the extended callbacks, the
     extended ones take precedence. */
  badcodec = exp16;
  badcodec.compcode = 167;
  badcodec.encoder2 = v2_encoder;
  badcodec.decoder2 = v2_decoder;
  rc = blosc2_register_codec(&badcodec);
  CUTEST_ASSERT("Codecs defining both callback sets must be accepted",
                rc == BLOSC2_ERROR_SUCCESS);

  cparams = data->cparams;
  cparams.compcode = 167;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  v2_log_reset();
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with the dual-callback codec", cbytes > 0);
  CUTEST_ASSERT("The extended encoder must take precedence", v2_nlog > 0);
  blosc2_free_ctx(cctx);

  v2_log_reset();
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing with the dual-callback codec", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  CUTEST_ASSERT("The extended decoder must take precedence", v2_nlog > 0);
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* The version field is the codec's own: Blosc does not interpret it. */
  badcodec = exp16;
  badcodec.compcode = 169;
  badcodec.version = 42;
  rc = blosc2_register_codec(&badcodec);
  CUTEST_ASSERT("The codec version field must remain free for the codec",
                rc == BLOSC2_ERROR_SUCCESS);

  /* The expansion capability is resolved at use time, not at context
     creation: a codec registered after the contexts were created must still
     trigger the refusals, and regular round-trips must keep working. */
  const int late_compcode = 165;
  cparams = data->cparams;
  cparams.compcode = late_compcode;   /* not registered yet */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  CUTEST_ASSERT("Unregistered codecs must not declare expansion at creation",
                cctx->codec_max_expansion == 0);
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);

  /* Register the codec only now. */
  blosc2_codec latecodec = exp16;
  latecodec.compcode = late_compcode;
  latecodec.complib = late_compcode;
  rc = blosc2_register_codec(&latecodec);
  CUTEST_ASSERT("Error registering the late codec", rc == BLOSC2_ERROR_SUCCESS);

  /* Write side: the guards must fire even though the cctx predates the codec. */
  memset(src, 0x5A, (size_t)isize);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Late registration must not disable the write-side refusals",
                cbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  CUTEST_ASSERT("Expansion capability must be re-resolved at compression time",
                cctx->codec_max_expansion == EXPANSION_NBYTES);

  /* Regular data must still round-trip through the late-registered codec,
     with both contexts predating the registration. */
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with the late-registered codec", cbytes > 0);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing with the late-registered codec", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(cctx);
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* The extended callbacks receive the stream coordinates (nchunk, nblock,
     nstream).  Shape of the workload below: isize=20000, typesize=4,
     blocksize=4096 -> 5 blocks (4 full + 1 leftover); with split forced on,
     each full block yields 4 streams and the leftover block 1 (the default
     split heuristic only splits for the built-in fast codecs). */
  cparams = data->cparams;
  cparams.compcode = V2_CODEC;
  cparams.blocksize = 4096;
  cparams.splitmode = BLOSC_ALWAYS_SPLIT;
  blosc2_storage v2storage = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* v2schunk = blosc2_schunk_new(&v2storage);
  CUTEST_ASSERT("Error creating the v2 schunk", v2schunk != NULL);

  /* src[i] = i*33 has constant zero bytes in the upper lanes of the first
     blocks (i*33 < 2^16 for small i), which the shuffle filter turns into
     run-length streams; those are refused for expanding codecs.  Use
     well-mixed data so that every stream reaches the codec. */
  uint32_t v2_xorshift = 0x9E3779B9u;
  for (int i = 0; i < CHUNKSIZE; i++) {
    v2_xorshift ^= v2_xorshift << 13;
    v2_xorshift ^= v2_xorshift >> 17;
    v2_xorshift ^= v2_xorshift << 5;
    src[i] = (int32_t)v2_xorshift;
  }

  v2_log_reset();
  int64_t app_rc = blosc2_schunk_append_buffer(v2schunk, src, isize);
  CUTEST_ASSERT("Error appending the first v2 chunk", app_rc == 1);
  app_rc = blosc2_schunk_append_buffer(v2schunk, src, isize);
  CUTEST_ASSERT("Error appending the second v2 chunk", app_rc == 2);

  /* 2 chunks x (4 blocks x 4 streams + 1 leftover block x 1 stream). */
  CUTEST_ASSERT("Every stream must reach the v2 encoder with its coordinates",
                v2_nlog == 2 * (4 * 4 + 1));
  int v2_idx = 0;
  for (int64_t nchunk = 0; nchunk < 2; nchunk++) {
    for (int32_t nblock = 0; nblock < 5; nblock++) {
      int32_t nstreams_expected = nblock < 4 ? 4 : 1;
      for (int32_t nstream = 0; nstream < nstreams_expected; nstream++) {
        CUTEST_ASSERT("Encode coordinates mismatch",
                      v2_log_nchunk[v2_idx] == nchunk &&
                      v2_log_nblock[v2_idx] == nblock &&
                      v2_log_nstream[v2_idx] == nstream);
        CUTEST_ASSERT("The encoder must receive cparams, not dparams",
                      v2_log_has_cparams[v2_idx] && !v2_log_has_dparams[v2_idx]);
        v2_idx++;
      }
    }
  }

  /* Decoding through the schunk delivers the same coordinates. */
  memset(dest, 0, (size_t)isize);
  v2_log_reset();
  dbytes = blosc2_schunk_decompress_chunk(v2schunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the first v2 chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  CUTEST_ASSERT("Every stream must reach the v2 decoder with its coordinates",
                v2_nlog == 4 * 4 + 1);
  v2_idx = 0;
  for (int32_t nblock = 0; nblock < 5; nblock++) {
    int32_t nstreams_expected = nblock < 4 ? 4 : 1;
    for (int32_t nstream = 0; nstream < nstreams_expected; nstream++) {
      CUTEST_ASSERT("Decode coordinates mismatch",
                    v2_log_nchunk[v2_idx] == 0 &&
                    v2_log_nblock[v2_idx] == nblock &&
                    v2_log_nstream[v2_idx] == nstream);
      CUTEST_ASSERT("The decoder must receive dparams, not cparams",
                    v2_log_has_dparams[v2_idx] && !v2_log_has_cparams[v2_idx]);
      v2_idx++;
    }
  }

  /* The second chunk reports its own index. */
  memset(dest, 0, (size_t)isize);
  v2_log_reset();
  dbytes = blosc2_schunk_decompress_chunk(v2schunk, 1, dest, isize);
  CUTEST_ASSERT("Error decompressing the second v2 chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  for (v2_idx = 0; v2_idx < v2_nlog; v2_idx++) {
    CUTEST_ASSERT("The second chunk must decode with nchunk 1",
                  v2_log_nchunk[v2_idx] == 1);
  }
  blosc2_schunk_free(v2schunk);

  /* Without a schunk the codec still works, and sees nchunk = -1. */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the v2 compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  v2_log_reset();
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing without a schunk", cbytes > 0);
  CUTEST_ASSERT("Every stream must reach the v2 encoder without a schunk",
                v2_nlog == 4 * 4 + 1);
  for (v2_idx = 0; v2_idx < v2_nlog; v2_idx++) {
    CUTEST_ASSERT("Schunkless compression must report nchunk -1",
                  v2_log_nchunk[v2_idx] == -1);
  }
  blosc2_free_ctx(cctx);

  v2_log_reset();
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the v2 decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing without a schunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  for (v2_idx = 0; v2_idx < v2_nlog; v2_idx++) {
    CUTEST_ASSERT("Schunkless decompression must report nchunk -1",
                  v2_log_nchunk[v2_idx] == -1);
  }
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* A threaded round-trip through the v2 codec; coordinates may interleave
     across workers, so only the data is checked here.  Split mode is forced
     on so that the per-stream scratch sizing for expanding codecs is
     exercised on worker threads too. */
  cparams = data->cparams;
  cparams.compcode = V2_CODEC;
  cparams.blocksize = 4096;
  cparams.nthreads = 4;
  cparams.splitmode = BLOSC_ALWAYS_SPLIT;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the threaded v2 compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  v2_log_enabled = false;
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with threads", cbytes > 0);
  blosc2_free_ctx(cctx);

  blosc2_dparams v2_dparams_threaded = data->dparams;
  v2_dparams_threaded.nthreads = 4;
  dctx = blosc2_create_dctx(v2_dparams_threaded);
  CUTEST_ASSERT("Error creating the threaded v2 decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing with threads", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);
  free(cbuffer);
  v2_log_enabled = true;
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }

  return BLOSC2_ERROR_SUCCESS;
}

CUTEST_TEST_TEARDOWN(expansion) {
  BLOSC_UNUSED_PARAM(data);
  blosc2_destroy();
}

int main() {
  CUTEST_TEST_RUN(expansion);
}
