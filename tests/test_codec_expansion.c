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

/* Codec that actually expands its input with a trailing tag.  Expansion is
   honored only for the outer codec of a wrapped chunk (compcode2), so this codec
   cannot be used as the primary one; it serves to exercise the refusals. */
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

/* Codec reached through the extended (v2) callbacks: a passthrough that logs
   the coordinates of every stream it is asked to process.  Being
   expansion-free it is a valid primary codec, which the coordinate tests
   below need.  (Decode-side coordinates cannot be exercised with a
   primary-slot codec: a stream the codec encodes to exactly its input size
   is read back as a raw copy, bypassing the decoder.  That coverage moves to
   the outer-codec tests, where the codec wraps a whole block and every block
   reaches it.) */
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
  if (params->output_len < params->input_len) {
    return 0;
  }
  memcpy(params->output, params->input, (size_t)params->input_len);
  return params->input_len;
}

static int v2_decoder(blosc2_codec_params* params) {
  v2_log_coords(params);
  if (params->input_len > params->output_len) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  memcpy(params->output, params->input, (size_t)params->input_len);
  return params->input_len;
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

  /* Register the fixture codecs. */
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

  blosc2_codec v2codec = BLOSC2_CODEC_DEFAULTS;
  v2codec.compname = "v2logger";
  v2codec.version = 1;
  v2codec.compcode = V2_CODEC;
  v2codec.complib = V2_CODEC;
  v2codec.encoder2 = v2_encoder;
  v2codec.decoder2 = v2_decoder;
  v2codec.max_expansion = 0;
  rc = blosc2_register_codec(&v2codec);
  CUTEST_ASSERT("Error registering the v2 codec", rc == BLOSC2_ERROR_SUCCESS);

  /* The primary codec slot must be a compressor: a codec that declares
     expansion is honored only as the outer codec of a wrapped chunk (compcode2).
     Creating the context is fine; the compression itself is refused. */
  blosc2_cparams cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC;
  blosc2_context* cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  int cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Compressing with an expansion-declaring primary codec must be refused",
                cbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  /* Same through the super-chunk path. */
  blosc2_storage storage = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk = blosc2_schunk_new(&storage);
  CUTEST_ASSERT("Error creating the schunk", schunk != NULL);
  int64_t app_rc = blosc2_schunk_append_buffer(schunk, src, isize);
  CUTEST_ASSERT("Appending with an expansion-declaring primary codec must be refused",
                app_rc == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_schunk_free(schunk);

  /* A codec that truly expands is refused the same way. */
  cparams = data->cparams;
  cparams.compcode = EXPANSION_CODEC16;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Compressing with a truly expanding primary codec must be refused",
                cbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  /* The refusal is resolved at use time, not at context creation: a codec
     registered after the context was created must still be refused. */
  const int late_compcode = 165;
  cparams = data->cparams;
  cparams.compcode = late_compcode;   /* not registered yet */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);

  /* Register the codec only now. */
  blosc2_codec latecodec = exp16;
  latecodec.compcode = late_compcode;
  latecodec.complib = late_compcode;
  rc = blosc2_register_codec(&latecodec);
  CUTEST_ASSERT("Error registering the late codec", rc == BLOSC2_ERROR_SUCCESS);

  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Late registration must not bypass the inner-codec refusal",
                cbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  /* The extended callbacks receive the stream coordinates (nchunk, nblock,
     nstream) on the encode side.  Shape of the workload below: isize=20000,
     typesize=4, blocksize=4096 -> 5 blocks (4 full + 1 leftover); with split
     forced on, each full block yields 4 streams and the leftover block 1 (the
     default split heuristic only splits for the built-in fast codecs).  Use
     well-mixed data so that no stream takes a run-length shortcut that skips
     the codec. */
  cparams = data->cparams;
  cparams.compcode = V2_CODEC;
  cparams.blocksize = 4096;
  cparams.splitmode = BLOSC_ALWAYS_SPLIT;
  blosc2_storage v2storage = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* v2schunk = blosc2_schunk_new(&v2storage);
  CUTEST_ASSERT("Error creating the v2 schunk", v2schunk != NULL);

  uint32_t v2_xorshift = 0x9E3779B9u;
  for (int i = 0; i < CHUNKSIZE; i++) {
    v2_xorshift ^= v2_xorshift << 13;
    v2_xorshift ^= v2_xorshift >> 17;
    v2_xorshift ^= v2_xorshift << 5;
    src[i] = (int32_t)v2_xorshift;
  }

  v2_log_reset();
  app_rc = blosc2_schunk_append_buffer(v2schunk, src, isize);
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

  /* Decoding through the schunk must round-trip (the streams were encoded to
     exactly their input size, so they read back as raw copies). */
  memset(dest, 0, (size_t)isize);
  int dbytes = blosc2_schunk_decompress_chunk(v2schunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the first v2 chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(v2schunk, 1, dest, isize);
  CUTEST_ASSERT("Error decompressing the second v2 chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_schunk_free(v2schunk);

  /* Without a schunk the codec still works, and sees nchunk = -1. */
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the v2 compression context", cctx != NULL);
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

  blosc2_context* dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the v2 decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing without a schunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);

  /* A threaded round-trip through the v2 codec; coordinates may interleave
     across workers, so only the data is checked here. */
  cparams = data->cparams;
  cparams.compcode = V2_CODEC;
  cparams.blocksize = 4096;
  cparams.nthreads = 4;
  cparams.splitmode = BLOSC_ALWAYS_SPLIT;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the threaded v2 compression context", cctx != NULL);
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
  v2_log_enabled = true;
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }

  /* If a codec defines both the legacy and the extended callbacks, the
     extended ones take precedence. */
  blosc2_codec dualcodec = BLOSC2_CODEC_DEFAULTS;
  dualcodec.compname = "dual";
  dualcodec.version = 1;
  dualcodec.compcode = 167;
  dualcodec.complib = 167;
  dualcodec.encoder = codec_encoder;
  dualcodec.decoder = codec_decoder;
  dualcodec.encoder2 = v2_encoder;
  dualcodec.decoder2 = v2_decoder;
  dualcodec.max_expansion = 0;
  rc = blosc2_register_codec(&dualcodec);
  CUTEST_ASSERT("Codecs defining both callback sets must be accepted",
                rc == BLOSC2_ERROR_SUCCESS);

  cparams = data->cparams;
  cparams.compcode = 167;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  v2_log_reset();
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing with the dual-callback codec", cbytes > 0);
  CUTEST_ASSERT("The extended encoder must take precedence", v2_nlog > 0);
  blosc2_free_ctx(cctx);

  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing with the dual-callback codec", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
  blosc2_free_ctx(dctx);

  /* The version field is the codec's own: Blosc does not interpret it. */
  blosc2_codec vercodec = exp16;
  vercodec.compcode = 169;
  vercodec.version = 42;
  rc = blosc2_register_codec(&vercodec);
  CUTEST_ASSERT("The codec version field must remain free for the codec",
                rc == BLOSC2_ERROR_SUCCESS);

  /* Regular codecs keep all the legacy bypass encodings.  clevel 0 memcpys... */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.clevel = 0;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("clevel 0 with a regular codec must still memcpy", cbytes > 0);
  blosc2_free_ctx(cctx);

  /* ... small buffers (smaller than BLOSC_MIN_BUFFERSIZE) ... */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, 16, cbuffer, 256);
  CUTEST_ASSERT("Small buffers with a regular codec must still memcpy", cbytes > 0);
  blosc2_free_ctx(cctx);

  /* ... a destination too small for the header + block starts... */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.blocksize = 1024;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, 64);
  CUTEST_ASSERT("Regular codecs must keep the did-not-fit 0 return", cbytes == 0);
  blosc2_free_ctx(cctx);

  /* ... and a per-stream output budget of zero. */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, 36);
  CUTEST_ASSERT("Regular codecs must keep the did-not-fit 0 return", cbytes == 0);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* Special-value chunks (zeros, uninit, NaNs, repeated values) keep working
     for regular codecs... */
  uint8_t special_dest[BLOSC_EXTENDED_HEADER_LENGTH + sizeof(int32_t)];
  int32_t repeatval = 0x01020304;
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  rc = blosc2_chunk_zeros(cparams, isize, special_dest, sizeof(special_dest));
  CUTEST_ASSERT("zeros chunks with a regular codec must keep working",
                rc == BLOSC_EXTENDED_HEADER_LENGTH);
  rc = blosc2_chunk_repeatval(cparams, isize, special_dest, sizeof(special_dest), &repeatval);
  CUTEST_ASSERT("repeatval chunks with a regular codec must keep working",
                rc == BLOSC_EXTENDED_HEADER_LENGTH + (int32_t)sizeof(int32_t));

  /* ... through the schunk special-fill API too. */
  blosc2_storage storage_fill_ok = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk_fill_ok = blosc2_schunk_new(&storage_fill_ok);
  CUTEST_ASSERT("Error creating the schunk", schunk_fill_ok != NULL);
  int64_t fill_rc = blosc2_schunk_fill_special(schunk_fill_ok, 1000, BLOSC2_SPECIAL_ZERO,
                                               1000 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Special fills with a regular codec must keep working", fill_rc == 1);
  blosc2_schunk_free(schunk_fill_ok);

  /* Dictionary training keeps working for regular codecs. */
  cparams = data->cparams;
  cparams.compcode = BLOSC_LZ4;
  cparams.use_dict = 1;
  cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the compression context", cctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  cbytes = blosc2_compress_ctx(cctx, src, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Dictionary training with a regular codec must keep working", cbytes > 0);
  blosc2_free_ctx(cctx);
  free(cbuffer);

  /* Reader-side enforcement: a forged chunk that attributes its bypass
     encodings to an expansion-declaring codec must be refused, not
     materialized.  Compress with a regular codec (which emits the encodings)
     and then patch the header's compcode to the expanding codec.  Header
     bytes: 2 = flags (compformat in bits 5-7), 22 = udcompcode (extended
     header). */

  /* Runs of 0s (stream lengths of 0): first block all zeros, second all 0x5A,
     so that the chunk is not re-encoded as a special-value chunk. */
  cparams = data->cparams;
  cparams.compcode = BLOSC_BLOSCLZ;
  cparams.blocksize = isize / 2;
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

  /* Once the chunk pretends to name the expanding codec as its primary, it
     is refused at parse time. */
  cbuffer[2] = (uint8_t)((cbuffer[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  cbuffer[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Forged runs of 0s must be refused for expansion-declaring codecs",
                dbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(dctx);

  /* Partial reads must fail closed too. */
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("Forged runs of 0s must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_PARAM);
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

  /* Token bits 1-7 are reserved: a run token with a reserved bit set must be
     rejected, even though the run-length bit is set.  The token byte follows
     the negative csize at the start of the first block (bstarts[0], LE). */
  int32_t bstart0 = (int32_t)((uint32_t)cbuffer[BLOSC_EXTENDED_HEADER_LENGTH] |
                              ((uint32_t)cbuffer[BLOSC_EXTENDED_HEADER_LENGTH + 1] << 8) |
                              ((uint32_t)cbuffer[BLOSC_EXTENDED_HEADER_LENGTH + 2] << 16) |
                              ((uint32_t)cbuffer[BLOSC_EXTENDED_HEADER_LENGTH + 3] << 24));
  uint8_t *token = cbuffer + bstart0 + 4;
  CUTEST_ASSERT("the first stream must be a run token", *token == 0x1);
  *token |= 0x2;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("A run token with a reserved bit set must be rejected",
                dbytes == BLOSC2_ERROR_RUN_LENGTH);
  blosc2_free_ctx(dctx);
  *token = 0x1;

  cbuffer[2] = (uint8_t)((cbuffer[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  cbuffer[22] = EXPANSION_CODEC16;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("A forged constant run must be refused for expansion-declaring codecs",
                dbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(dctx);

  /* Partial reads must fail closed too. */
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("A forged constant run must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_PARAM);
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
  CUTEST_ASSERT("Forged raw streams must be refused for expansion-declaring codecs",
                dbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(dctx);
  free(cbuffer);
  for (int i = 0; i < CHUNKSIZE; i++) {
    src[i] = i * 33;
  }

  /* Reader-side enforcement for wrapping: a chunk that carries the wrapped
     flag (chunk format version 7 + bit 1 of the second-flags byte) must
     never claim an encoding that materializes data without the outer codec.
     Special values first.  Header byte 0 = version,
     BLOSC2_CHUNK_BLOSC2_FLAGS2 = second-flags byte. */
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

  /* Forged: claim the chunk is wrapped. */
  special_chunk[0] = BLOSC2_VERSION_FORMAT_FLAGS;
  special_chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] |= BLOSC2_WRAPPED;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, special_chunk, rc, dest, isize);
  CUTEST_ASSERT("A wrapped chunk claiming a special value must be refused",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  /* Partial reads must fail closed too. */
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, special_chunk, rc, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("A wrapped chunk claiming a special value must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  /* Same for a memcpy'ed payload. */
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

  /* Forged: claim the chunk is wrapped. */
  cbuffer[0] = BLOSC2_VERSION_FORMAT_FLAGS;
  cbuffer[BLOSC2_CHUNK_BLOSC2_FLAGS2] |= BLOSC2_WRAPPED;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("A wrapped chunk claiming a memcpy'ed payload must be refused",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);

  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the decompression context", dctx != NULL);
  dbytes = blosc2_getitem_ctx(dctx, cbuffer, cbytes, 0, 4, dest,
                              4 * (int32_t)sizeof(int32_t));
  CUTEST_ASSERT("A wrapped chunk claiming a memcpy'ed payload must be refused on partial reads",
                dbytes == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(dctx);
  free(cbuffer);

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
