/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Tests for the wrapped-codec dispatch (G5's read path): a chunk written with
  compcode2 set (chunk format version 7 + the wrapped flag, every block region
  holding the outer codec's output) decodes again when the caller supplies the
  outer codec identity through dparams.compcode2 (raw contexts) or an attached
  wrapped super-chunk supplies it.

  No codec exists at the reserved encryption ids (128-159) yet -- the crypto
  milestone lands later -- so every scenario runs through raw contexts with a
  nonce-checksum stand-in at 170 (8 bytes per call, expansion declared).
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blosc-private.h"
#include "../blosc/context.h"
#include "frame.h"
#include "blosc2.h"
#include "test_common.h"

int tests_run = 0;

#define WRAP_CODEC 170        /* nonce-checksum outer stand-in, max_expansion 8 */
#define INNER_LOGGER_CODEC 171 /* passthrough inner codec logging stream coordinates */
#define FLAKY_CODEC 172        /* like 170, but returns 0 while flaky_fail is set */
#define LEGACY_CODEC 173       /* legacy-callback-only stand-in: refused as the outer codec */
#define EXPANSION 8
#define CHUNKSIZE (5 * 1000)
#define BLOCKSIZE 4096
#define LOGMAX 256

static int32_t block_start(const uint8_t* chunk, int32_t i) {
  return sw32_(chunk + BLOSC_EXTENDED_HEADER_LENGTH + i * sizeof(int32_t));
}

/* --- nonce-checksum outer stand-in (170) -------------------------------- */

static bool outer_log_enabled = true;
static int outer_nlog = 0;
static int32_t outer_nblock[LOGMAX];
static int32_t outer_nstream[LOGMAX];
static int32_t outer_inlen[LOGMAX];
static int32_t outer_first[LOGMAX];

/* One checksum over the associated data followed by the payload, so that
   both are authenticated (models AEAD AAD; see the aad fields of
   blosc2_codec_params). */
static uint32_t fnv1a_aad_payload(const uint8_t* aad, int32_t aad_len,
                                  const uint8_t* payload, int32_t payload_len) {
  uint32_t h = 2166136261u;
  for (int32_t i = 0; i < aad_len; i++) {
    h ^= aad[i];
    h *= 16777619u;
  }
  for (int32_t i = 0; i < payload_len; i++) {
    h ^= payload[i];
    h *= 16777619u;
  }
  return h;
}

/* The nonce binds (nchunk, nblock): a block region replayed from another
   position fails to decode even if its checksum is intact. */
static uint32_t wrap_nonce(int64_t nchunk, int32_t nblock) {
  return ((uint32_t)(nchunk & 0xFFFF) << 16) | (uint32_t)(nblock & 0xFFFF);
}

static int wrap_encoder2(blosc2_codec_params* params) {
  if (outer_log_enabled && outer_nlog < LOGMAX) {
    outer_nblock[outer_nlog] = params->nblock;
    outer_nstream[outer_nlog] = params->nstream;
    outer_inlen[outer_nlog] = params->input_len;
    outer_first[outer_nlog] = params->input_len >= 4 ? (int32_t)sw32_(params->input) : 0;
    outer_nlog++;
  }
  if (params->output_len < params->input_len + EXPANSION) {
    return 0;
  }
  uint32_t nonce = wrap_nonce(params->nchunk, params->nblock);
  uint32_t sum = fnv1a_aad_payload(params->aad, params->aad_len,
                                   params->input, params->input_len);
  memcpy(params->output, &nonce, sizeof(nonce));
  memcpy(params->output + 4, &sum, sizeof(sum));
  memcpy(params->output + EXPANSION, params->input, (size_t)params->input_len);
  return params->input_len + EXPANSION;
}

static int wrap_decoder2(blosc2_codec_params* params) {
  if (outer_log_enabled && outer_nlog < LOGMAX) {
    outer_nblock[outer_nlog] = params->nblock;
    outer_nstream[outer_nlog] = params->nstream;
    outer_inlen[outer_nlog] = params->input_len;
    outer_first[outer_nlog] = params->input_len >= 4 ? (int32_t)sw32_(params->input + EXPANSION) : 0;
    outer_nlog++;
  }
  if (params->input_len < EXPANSION) {
    return BLOSC2_ERROR_DATA;
  }
  uint32_t nonce, sum;
  memcpy(&nonce, params->input, sizeof(nonce));
  memcpy(&sum, params->input + 4, sizeof(sum));
  if (nonce != wrap_nonce(params->nchunk, params->nblock)) {
    return BLOSC2_ERROR_DATA;
  }
  if (sum != fnv1a_aad_payload(params->aad, params->aad_len,
                               params->input + EXPANSION, params->input_len - EXPANSION)) {
    return BLOSC2_ERROR_DATA;
  }
  int32_t inner_len = params->input_len - EXPANSION;
  if (params->output_len < inner_len) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  memcpy(params->output, params->input + EXPANSION, (size_t)inner_len);
  return inner_len;
}

/* --- flaky variant (172): returns 0 on demand, for the no-raw-fallback pins */

static bool flaky_fail = false;

static int flaky_encoder2(blosc2_codec_params* params) {
  if (flaky_fail) {
    return 0;
  }
  return wrap_encoder2(params);
}

static int flaky_decoder2(blosc2_codec_params* params) {
  if (flaky_fail) {
    return 0;
  }
  return wrap_decoder2(params);
}

/* --- legacy-callback-only variant (173): must be refused as the outer codec --- */

static int legacy_encoder(const uint8_t* input, int32_t input_len, uint8_t* output, int32_t output_len,
                          uint8_t meta, blosc2_cparams* cparams, const void* chunk) {
  BLOSC_UNUSED_PARAM(meta);
  BLOSC_UNUSED_PARAM(cparams);
  BLOSC_UNUSED_PARAM(chunk);
  if (output_len < input_len) {
    return 0;
  }
  memcpy(output, input, (size_t)input_len);
  return input_len;
}

static int legacy_decoder(const uint8_t* input, int32_t input_len, uint8_t* output, int32_t output_len,
                          uint8_t meta, blosc2_dparams* dparams, const void* chunk) {
  BLOSC_UNUSED_PARAM(meta);
  BLOSC_UNUSED_PARAM(dparams);
  BLOSC_UNUSED_PARAM(chunk);
  if (input_len > output_len) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  memcpy(output, input, (size_t)input_len);
  return input_len;
}

/* --- passthrough inner codec logging the per-stream coordinates (171) ------ */

static bool inner_log_enabled = true;
static int inner_nlog = 0;
static int64_t inner_nchunk[LOGMAX];
static int32_t inner_nblock[LOGMAX];
static int32_t inner_nstream[LOGMAX];

static void inner_log_coords(blosc2_codec_params* params) {
  if (!inner_log_enabled || inner_nlog >= LOGMAX) {
    return;
  }
  inner_nchunk[inner_nlog] = params->nchunk;
  inner_nblock[inner_nlog] = params->nblock;
  inner_nstream[inner_nlog] = params->nstream;
  inner_nlog++;
}

static int inner_logger_encoder2(blosc2_codec_params* params) {
  inner_log_coords(params);
  if (params->output_len < params->input_len) {
    return 0;
  }
  memcpy(params->output, params->input, (size_t)params->input_len);
  return params->input_len;
}

static int inner_logger_decoder2(blosc2_codec_params* params) {
  inner_log_coords(params);
  if (params->input_len > params->output_len) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  memcpy(params->output, params->input, (size_t)params->input_len);
  return params->input_len;
}


/* --- helpers --------------------------------------------------------------- */

static void fill_xorshift(int32_t* src, int32_t nitems, uint32_t seed) {
  uint32_t x = seed;
  for (int32_t i = 0; i < nitems; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    src[i] = (int32_t)x;
  }
}

static int32_t wrapped_compress(const int32_t* src, int32_t isize, uint8_t* chunk, int32_t chunk_cap,
                                int inner_compcode, int compcode2, int splitmode, int nthreads) {
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode = (uint8_t)inner_compcode;
  cparams.compcode2 = (uint8_t)compcode2;
  cparams.blocksize = BLOCKSIZE;
  cparams.splitmode = splitmode;
  cparams.nthreads = (int16_t)nthreads;
  blosc2_context* cctx = blosc2_create_cctx(cparams);
  if (cctx == NULL) {
    return BLOSC2_ERROR_NULL_POINTER;
  }
  int cbytes = blosc2_compress_ctx(cctx, src, isize, chunk, chunk_cap);
  blosc2_free_ctx(cctx);
  return cbytes;
}

static int wrapped_decompress(const uint8_t* chunk, int32_t cbytes, int32_t* dest, int32_t isize,
                              int compcode2, int nthreads) {
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.typesize = sizeof(int32_t);
  dparams.compcode2 = (uint8_t)compcode2;
  dparams.nthreads = (int16_t)nthreads;
  blosc2_context* dctx = blosc2_create_dctx(dparams);
  if (dctx == NULL) {
    return BLOSC2_ERROR_NULL_POINTER;
  }
  int dbytes = blosc2_decompress_ctx(dctx, chunk, cbytes, dest, isize);
  blosc2_free_ctx(dctx);
  return dbytes;
}


/* --- (a)+(c): round-trips, split on and off, threaded ---------------------- */

static char* test_roundtrip_split_modes(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE], dest[CHUNKSIZE];
  fill_xorshift(src, CHUNKSIZE, 0x12345678u);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  int inners[] = {BLOSC_BLOSCLZ, BLOSC_LZ4};
  int splits[] = {BLOSC_ALWAYS_SPLIT, BLOSC_NEVER_SPLIT};
  for (int t = 0; t < 2; t++) {
    for (int s = 0; s < 2; s++) {
      outer_log_enabled = false;
      int cbytes = wrapped_compress(src, isize, chunk, isize + 4096, inners[t], WRAP_CODEC, splits[s], 1);
      mu_assert("wrapped compression failed", cbytes > 0);
      memset(dest, 0, (size_t)isize);
      int dbytes = wrapped_decompress(chunk, cbytes, dest, isize, WRAP_CODEC, 1);
      mu_assert("wrapped decompression failed", dbytes == isize);
      mu_assert("round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);
    }
  }

  /* Threaded on both sides. */
  outer_log_enabled = false;
  int cbytes = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_LZ4, WRAP_CODEC,
                                BLOSC_ALWAYS_SPLIT, 4);
  mu_assert("threaded wrapped compression failed", cbytes > 0);
  memset(dest, 0, (size_t)isize);
  int dbytes = wrapped_decompress(chunk, cbytes, dest, isize, WRAP_CODEC, 4);
  mu_assert("threaded wrapped decompression failed", dbytes == isize);
  mu_assert("threaded round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- (a): coordinates seen by both layers ----------------------------------- */

static char* test_coordinates(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE], dest[CHUNKSIZE];
  fill_xorshift(src, CHUNKSIZE, 0x9E3779B9u);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  outer_log_enabled = true;
  inner_log_enabled = true;
  outer_nlog = 0;
  inner_nlog = 0;

  int cbytes = wrapped_compress(src, isize, chunk, isize + 4096, INNER_LOGGER_CODEC, WRAP_CODEC,
                                BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("wrapped compression failed", cbytes > 0);

  /* The outer codec wraps the whole block: one call per block, always nstream 0.
     No schunk is attached, so nchunk is -1 (checked inside the nonce below). */
  mu_assert("the outer codec must see one call per block", outer_nlog == 5);
  for (int i = 0; i < outer_nlog; i++) {
    mu_assert("the outer codec must see nstream 0", outer_nstream[i] == 0);
    mu_assert("the outer codec must see the block index", outer_nblock[i] == i);
  }

  /* The inner codec keeps its per-stream view inside the envelope: 4 full blocks
     of 4 streams, then the leftover block as a single stream. */
  mu_assert("the inner codec must see every stream", inner_nlog == 4 * 4 + 1);
  int idx = 0;
  for (int32_t nblock = 0; nblock < 5; nblock++) {
    int32_t nstreams_expected = nblock < 4 ? 4 : 1;
    for (int32_t nstream = 0; nstream < nstreams_expected; nstream++) {
      mu_assert("inner encode coordinates mismatch",
                inner_nchunk[idx] == -1 && inner_nblock[idx] == nblock &&
                inner_nstream[idx] == nstream);
      idx++;
    }
  }

  outer_nlog = 0;
  inner_nlog = 0;
  memset(dest, 0, (size_t)isize);
  int dbytes = wrapped_decompress(chunk, cbytes, dest, isize, WRAP_CODEC, 1);
  mu_assert("wrapped decompression failed", dbytes == isize);
  mu_assert("round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- (b): byte-level layout of a wrapped chunk ------------------------------- */

static char* test_layout(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE], dest[CHUNKSIZE];
  memset(src, 0x5A, (size_t)isize);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  outer_log_enabled = true;
  outer_nlog = 0;
  int cbytes = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_BLOSCLZ, WRAP_CODEC,
                                BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("wrapped compression failed", cbytes > 0);

  /* Version 7 with the wrapped bit set (and not the vl-blocks bit). */
  mu_assert("a wrapped chunk must be version 7", chunk[0] == BLOSC2_VERSION_FORMAT_FLAGS);
  mu_assert("the wrapped bit must be set", (chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_WRAPPED) != 0);
  mu_assert("a wrapped chunk is not a vl-blocks chunk",
            (chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_VL_BLOCKS) == 0);

  /* Each block region is exactly the outer's output: inner bytes + expansion.
     The constant input makes every inner stream a run token (5 bytes each:
     negative csize + token byte), so full blocks carry 20 inner bytes and the
     leftover block a single stream of 5.  Run tokens inside the envelope are
     legal -- the byte-level check is that the outer's input started with one. */
  mu_assert("expected 5 logged outer calls", outer_nlog == 5);
  for (int32_t i = 0; i < 4; i++) {
    mu_assert("a full block's inner streams must be run tokens", outer_inlen[i] == 20);
    mu_assert("the outer input must start with a run token", outer_first[i] < 0);
    mu_assert("bstarts delta must equal the wrapped block size",
              block_start(chunk, i + 1) - block_start(chunk, i) == outer_inlen[i] + EXPANSION);
  }
  mu_assert("the leftover block must be a single run-token stream", outer_inlen[4] == 5);
  mu_assert("last bstarts delta must equal the wrapped block size",
            cbytes - block_start(chunk, 4) == outer_inlen[4] + EXPANSION);

  memset(dest, 0, (size_t)isize);
  int dbytes = wrapped_decompress(chunk, cbytes, dest, isize, WRAP_CODEC, 1);
  mu_assert("wrapped decompression failed", dbytes == isize);
  mu_assert("constant data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- (d): forged and negative cases ------------------------------------------ */

static char* test_forged_negatives(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE], dest[CHUNKSIZE];
  fill_xorshift(src, CHUNKSIZE, 0xABCDEF01u);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  outer_log_enabled = false;
  int cbytes = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_LZ4, WRAP_CODEC,
                                BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("wrapped compression failed", cbytes > 0);

  /* A wrapped chunk through a dctx that supplies no outer codec identity must
     fail closed (and so must the global-context route). */
  int rc = wrapped_decompress(chunk, cbytes, dest, isize, 0, 1);
  mu_assert("decoding a wrapped chunk without compcode2 must fail closed",
            rc == BLOSC2_ERROR_CODEC_PARAM);
  memset(dest, 0, (size_t)isize);
  rc = blosc2_decompress(chunk, cbytes, dest, isize);
  mu_assert("the global route must fail closed too", rc == BLOSC2_ERROR_CODEC_PARAM);

  /* Precedence: the schunk's persisted claim wins over dparams.  The wrapped
     schunk names the (unregistered) reserved id 128; had dparams' 170 been
     used, the decode would have succeeded.  CODEC_SUPPORT proves 128 went to
     dispatch. */
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  blosc2_schunk* wrapped_schunk = blosc2_schunk_new(&storage);
  mu_assert("wrapped schunk creation failed", wrapped_schunk != NULL);
  mu_assert("attaching the wrapped chunk failed",
            blosc2_schunk_append_chunk(wrapped_schunk, chunk, true) == 1);
  memset(dest, 0, (size_t)isize);
  rc = blosc2_schunk_decompress_chunk(wrapped_schunk, 0, dest, isize);
  mu_assert("the schunk's compcode2 must win over dparams", rc == BLOSC2_ERROR_CODEC_SUPPORT);
  blosc2_schunk_free(wrapped_schunk);

  /* An outer codec that cannot produce its output is a hard error: no raw
     fallback, on either side. */
  flaky_fail = true;
  int cbytes_flaky = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_LZ4, FLAKY_CODEC,
                                      BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("an outer returning 0 on write must refuse the block",
            cbytes_flaky == BLOSC2_ERROR_CODEC_EXPANSION);
  flaky_fail = false;
  cbytes_flaky = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_LZ4, FLAKY_CODEC,
                                  BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("compression with the flaky stand-in (flag off) failed", cbytes_flaky > 0);
  flaky_fail = true;
  memset(dest, 0, (size_t)isize);
  rc = wrapped_decompress(chunk, cbytes_flaky, dest, isize, FLAKY_CODEC, 1);
  mu_assert("an outer returning 0 on read must refuse the block",
            rc == BLOSC2_ERROR_CODEC_EXPANSION);
  flaky_fail = false;

  /* A block region spliced from another position fails at the outer codec:
     the nonce binds (nchunk, nblock).  Two blocks with different content. */
  int32_t isize2 = 2 * BLOCKSIZE;
  static int32_t src2[2 * BLOCKSIZE / (int32_t)sizeof(int32_t)];
  memset(src2, 0x11, BLOCKSIZE);
  memset((uint8_t*)src2 + BLOCKSIZE, 0x22, BLOCKSIZE);
  cbytes = wrapped_compress(src2, isize2, chunk, isize2 + 4096, BLOSC_BLOSCLZ, WRAP_CODEC,
                            BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("two-block wrapped compression failed", cbytes > 0);
  int32_t bstarts[] = {block_start(chunk, 0), block_start(chunk, 1)};
  int32_t len0 = bstarts[1] - bstarts[0];
  int32_t len1 = cbytes - bstarts[1];
  mu_assert("equal blocks must wrap to equal sizes", len0 == len1);
  uint8_t* saved = malloc((size_t)len0);
  mu_assert("allocation failed", saved != NULL);
  memcpy(saved, chunk + bstarts[0], (size_t)len0);
  memcpy(chunk + bstarts[0], chunk + bstarts[1], (size_t)len1);
  memcpy(chunk + bstarts[1], saved, (size_t)len0);
  free(saved);
  memset(dest, 0, (size_t)isize2);
  rc = wrapped_decompress(chunk, cbytes, (int32_t*)dest, isize2, WRAP_CODEC, 1);
  mu_assert("a spliced block region must fail at the outer codec", rc == BLOSC2_ERROR_DATA);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- (e)+(f): write-side refusals with wrapping set --------------------------- */

static char* test_write_refusals(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE];
  fill_xorshift(src, CHUNKSIZE, 0x0BADF00Du);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);
  uint8_t special_dest[BLOSC_EXTENDED_HEADER_LENGTH + sizeof(int32_t)];
  int32_t repeatval = 0x01020304;

  /* Special-value chunks materialize data without the outer codec. */
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode2 = WRAP_CODEC;
  int rc = blosc2_chunk_zeros(cparams, isize, special_dest, sizeof(special_dest));
  mu_assert("zeros must refuse wrapping", rc == BLOSC2_ERROR_CODEC_EXPANSION);
  rc = blosc2_chunk_uninit(cparams, isize, special_dest, sizeof(special_dest));
  mu_assert("uninit must refuse wrapping", rc == BLOSC2_ERROR_CODEC_EXPANSION);
  rc = blosc2_chunk_nans(cparams, isize, special_dest, sizeof(special_dest));
  mu_assert("nans must refuse wrapping", rc == BLOSC2_ERROR_CODEC_EXPANSION);
  rc = blosc2_chunk_repeatval(cparams, isize, special_dest, sizeof(special_dest), &repeatval);
  mu_assert("repeatval must refuse wrapping", rc == BLOSC2_ERROR_CODEC_EXPANSION);

  /* The memcpy'ed fallbacks are plaintext too: clevel 0 forces that format. */
  cparams.clevel = 0;
  outer_log_enabled = false;
  blosc2_context* cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation failed", cctx != NULL);
  rc = blosc2_compress_ctx(cctx, src, isize, chunk, isize + 4096);
  mu_assert("clevel 0 must refuse wrapping", rc == BLOSC2_ERROR_CODEC_EXPANSION);
  blosc2_free_ctx(cctx);

  /* vl-blocks combine with wrapping: every block region holds the cleartext
     stream size followed by the outer codec's output for the cdata alone. */
  cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode2 = WRAP_CODEC;
  cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation failed", cctx != NULL);
  const void* srcs[2] = {src, (const uint8_t*)src + BLOCKSIZE};
  int32_t srcsizes[2] = {BLOCKSIZE, BLOCKSIZE};
  rc = blosc2_vlcompress_ctx(cctx, srcs, srcsizes, 2, chunk, BLOCKSIZE * 2 + 4096);
  mu_assert("vl-blocks must combine with wrapping", rc > 0);
  mu_assert("the wrapped VL chunk must carry both flags2 bits",
            (chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED)) ==
            (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED));
  mu_assert("the wrapped VL chunk must be version 7",
            chunk[BLOSC2_CHUNK_VERSION] == BLOSC2_VERSION_FORMAT_FLAGS);
  blosc2_free_ctx(cctx);

  /* Neither does the instrumented codec. */
  cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation failed", cctx != NULL);
  cctx->blosc2_flags |= BLOSC2_INSTR_CODEC;
  rc = blosc2_compress_ctx(cctx, src, isize, chunk, isize + 4096);
  mu_assert("instr_codec must refuse wrapping", rc == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  /* Neither do dictionaries (the trained dict would sit outside the envelope). */
  cparams.compcode = BLOSC_LZ4;
  cparams.use_dict = 1;
  cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation failed", cctx != NULL);
  rc = blosc2_compress_ctx(cctx, src, isize, chunk, isize + 4096);
  mu_assert("use_dict must refuse wrapping", rc == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- the outer codec must implement the extended callbacks ------------------- */

static char* test_outer_codec_requires_extended_callbacks(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE];
  fill_xorshift(src, CHUNKSIZE, 0x6D2B79F5u);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  /* Compression: the wrapped dispatch never falls back to the legacy callbacks,
     which cannot carry the stream coordinates an outer (encryption) codec
     derives its nonce from. */
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode2 = LEGACY_CODEC;
  blosc2_context* cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation failed", cctx != NULL);
  int cbytes = blosc2_compress_ctx(cctx, src, isize, chunk, isize + 4096);
  mu_assert("a legacy-only outer codec must refuse compression",
            cbytes == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(cctx);

  /* Decompression: a wrapped chunk whose outer id resolves to a legacy-only
     codec refuses the same way. */
  cbytes = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_LZ4, WRAP_CODEC,
                            BLOSC_NEVER_SPLIT, 1);
  mu_assert("wrapped compression failed", cbytes > 0);
  static int32_t dest[CHUNKSIZE];
  int dbytes = wrapped_decompress(chunk, cbytes, dest, isize, LEGACY_CODEC, 1);
  mu_assert("a legacy-only outer codec must refuse decompression",
            dbytes == BLOSC2_ERROR_CODEC_PARAM);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- getitem flows through the wrapped decode -------------------------------- */

static char* test_getitem(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE];
  static int32_t slice[512];
  fill_xorshift(src, CHUNKSIZE, 0x55AA33CCu);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  outer_log_enabled = false;
  int cbytes = wrapped_compress(src, isize, chunk, isize + 4096, BLOSC_LZ4, WRAP_CODEC,
                                BLOSC_ALWAYS_SPLIT, 1);
  mu_assert("wrapped compression failed", cbytes > 0);

  int start = 100, nitems = 200;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.typesize = sizeof(int32_t);
  dparams.compcode2 = WRAP_CODEC;
  blosc2_context* dctx = blosc2_create_dctx(dparams);
  mu_assert("dctx creation failed", dctx != NULL);
  int dbytes = blosc2_getitem_ctx(dctx, chunk, cbytes, start, nitems, slice,
                                  nitems * (int32_t)sizeof(int32_t));
  mu_assert("getitem through a wrapped chunk failed",
            dbytes == nitems * (int32_t)sizeof(int32_t));
  mu_assert("getitem data mismatch", memcmp(slice, src + start, (size_t)dbytes) == 0);
  blosc2_free_ctx(dctx);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- (h): reader validation of the version byte and blosc2_flags2 bits -------- */

static char* test_version_flags_validation(void) {
  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t src[CHUNKSIZE], dest[CHUNKSIZE];
  fill_xorshift(src, CHUNKSIZE, 0x12345678u);
  uint8_t* chunk = malloc((size_t)isize + 4096);
  mu_assert("allocation failed", chunk != NULL);

  int cbytes = blosc2_compress(9, BLOSC_SHUFFLE, (int32_t)sizeof(int32_t), src, isize,
                               chunk, isize + 4096);
  mu_assert("compression failed", cbytes > 0);
  mu_assert("a plain chunk must be version 5", chunk[0] == BLOSC2_VERSION_FORMAT_STABLE);
  mu_assert("a plain chunk must not set blosc2_flags2 bits",
            chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] == 0);

  memset(dest, 0, (size_t)isize);
  int rc = blosc2_decompress(chunk, cbytes, dest, isize);
  mu_assert("decoding a plain chunk must succeed", rc == isize);

  /* Flags are authoritative: known bits (here, none) are accepted on any
     version up to 7. */
  chunk[0] = BLOSC2_VERSION_FORMAT_FLAGS;
  memset(dest, 0, (size_t)isize);
  rc = blosc2_decompress(chunk, cbytes, dest, isize);
  mu_assert("a plain chunk stamped version 7 must still decode", rc == isize);
  mu_assert("round-trip data mismatch", memcmp(src, dest, (size_t)isize) == 0);

  /* An unknown optional-feature bit must be rejected on any version >= 5. */
  const uint8_t versions[] = {BLOSC2_VERSION_FORMAT_STABLE, BLOSC2_VERSION_FORMAT_VL_BLOCKS,
                              BLOSC2_VERSION_FORMAT_FLAGS};
  for (int i = 0; i < 3; i++) {
    chunk[0] = versions[i];
    chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] = 0x20;  /* first reserved bit */
    rc = blosc2_decompress(chunk, cbytes, dest, isize);
    mu_assert("an unknown blosc2_flags2 bit must be rejected",
              rc == BLOSC2_ERROR_VERSION_SUPPORT);
  }

  /* Version 7 is terminal: a higher version means structural changes. */
  chunk[0] = BLOSC2_VERSION_FORMAT_FLAGS + 1;
  chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] = 0;
  rc = blosc2_decompress(chunk, cbytes, dest, isize);
  mu_assert("a version higher than 7 must be rejected", rc == BLOSC2_ERROR_VERSION_SUPPORT);

  free(chunk);
  return EXIT_SUCCESS;
}


/* --- schunk-level wrapped VL-block scenarios ------------------------------- */

#define VLWRAP_NB 3
static int32_t vlwrap_src0[500];
static int32_t vlwrap_src1[37];
static int32_t vlwrap_src2[2000];

static int32_t vlwrap_total_nbytes(void) {
  return (500 + 37 + 2000) * (int32_t)sizeof(int32_t);
}

static void vlwrap_fill_sources(void) {
  fill_xorshift(vlwrap_src0, 500, 0xC0FFEE11u);
  fill_xorshift(vlwrap_src1, 37, 0xC0FFEE22u);
  fill_xorshift(vlwrap_src2, 2000, 0xC0FFEE33u);
}

/* Compare a contiguous buffer with the concatenation of the VL sources. */
static int vlwrap_check(const int32_t* dest, int32_t nbytes) {
  if (nbytes != vlwrap_total_nbytes()) {
    return -1;
  }
  if (memcmp(dest, vlwrap_src0, sizeof(vlwrap_src0)) != 0) {
    return -2;
  }
  if (memcmp((const uint8_t*)dest + sizeof(vlwrap_src0), vlwrap_src1, sizeof(vlwrap_src1)) != 0) {
    return -3;
  }
  if (memcmp((const uint8_t*)dest + sizeof(vlwrap_src0) + sizeof(vlwrap_src1),
             vlwrap_src2, sizeof(vlwrap_src2)) != 0) {
    return -4;
  }
  return 0;
}

/* Compress the canonical VL sources into a wrapped VL-block chunk destined
   for position nchunk of schunk (the stand-in nonce binds (nchunk, nblock),
   and schunk-level decompression decodes under that same coordinate). */
static int32_t vlwrap_compress(blosc2_schunk* schunk, blosc2_context* rctx, int64_t nchunk,
                               uint8_t* dest, int32_t destcap) {
  const void* vsrcs[VLWRAP_NB] = {vlwrap_src0, vlwrap_src1, vlwrap_src2};
  int32_t vsizes[VLWRAP_NB] = {
      500 * (int32_t)sizeof(int32_t), 37 * (int32_t)sizeof(int32_t), 2000 * (int32_t)sizeof(int32_t)};
  rctx->schunk = schunk;
  schunk->current_nchunk = nchunk;
  return blosc2_vlcompress_ctx(rctx, vsrcs, vsizes, VLWRAP_NB, dest, destcap);
}

static blosc2_context* vlwrap_raw_cctx(void) {
  blosc2_cparams rc = BLOSC2_CPARAMS_DEFAULTS;
  rc.typesize = sizeof(int32_t);
  rc.compcode = BLOSC_BLOSCLZ;
  rc.compcode2 = WRAP_CODEC;
  rc.nthreads = 1;
  return blosc2_create_cctx(rc);
}

/* Append wrapped VL chunks to a compcode2 schunk, decode through it, and
   check the cframe carries version 4 + FRAME_VL_BLOCKS + FRAME_USE_CRYPTO. */
static char* test_schunk_wrapped_vl_roundtrip(void) {
  vlwrap_fill_sources();
  int32_t tnb = vlwrap_total_nbytes();
  int32_t chunk_cap = tnb + BLOSC2_MAX_OVERHEAD + 4096;
  uint8_t* chunk0 = malloc((size_t)chunk_cap);
  uint8_t* chunk1 = malloc((size_t)chunk_cap);
  int32_t* dest = malloc((size_t)tnb);
  mu_assert("allocation failed", chunk0 != NULL && chunk1 != NULL && dest != NULL);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  /* the reserved id passes creation validation; no such codec is registered,
     so the chunks must be produced by the stand-in through a raw context */
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.typesize = sizeof(int32_t);
  dparams.compcode2 = WRAP_CODEC;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  storage.dparams = &dparams;
  storage.contiguous = true;
  blosc2_schunk* schunk = blosc2_schunk_new(&storage);
  mu_assert("wrapped schunk creation failed", schunk != NULL);
  /* schunk decode dispatches on schunk->compcode2 (reserved ids accept no
     registered stand-in at creation), so name the stand-in for decoding */
  schunk->compcode2 = WRAP_CODEC;

  blosc2_context* rctx = vlwrap_raw_cctx();
  mu_assert("raw cctx creation failed", rctx != NULL);
  int32_t c0 = vlwrap_compress(schunk, rctx, 0, chunk0, chunk_cap);
  mu_assert("wrapped VL compression failed", c0 > 0);
  mu_assert("the chunk must carry both flags2 bits",
            (chunk0[BLOSC2_CHUNK_BLOSC2_FLAGS2] & (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED)) ==
            (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED));
  mu_assert("cannot append wrapped VL chunk", blosc2_schunk_append_chunk(schunk, chunk0, true) == 1);
  int32_t c1 = vlwrap_compress(schunk, rctx, 1, chunk1, chunk_cap);
  mu_assert("wrapped VL compression failed", c1 > 0);
  mu_assert("cannot append wrapped VL chunk", blosc2_schunk_append_chunk(schunk, chunk1, true) == 2);
  mu_assert("the schunk must know both flags2 bits",
            (schunk->flags2 & (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED)) == (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED));

  memset(dest, 0, (size_t)tnb);
  int rc = blosc2_schunk_decompress_chunk(schunk, 0, dest, tnb);
  mu_assert("cannot decode wrapped VL chunk via schunk", rc == tnb);
  mu_assert("decoded chunk 0 mismatch", vlwrap_check(dest, rc) == 0);
  memset(dest, 0, (size_t)tnb);
  rc = blosc2_schunk_decompress_chunk(schunk, 1, dest, tnb);
  mu_assert("cannot decode wrapped VL chunk via schunk", rc == tnb);
  mu_assert("decoded chunk 1 mismatch", vlwrap_check(dest, rc) == 0);

  uint8_t* cframe = NULL;
  bool needs_free = false;
  int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
  mu_assert("cannot materialize the cframe", len > 0);
  mu_assert("wrapped VL frames must take the version-4 nibble",
            (cframe[FRAME_FLAGS] & 0x0f) == BLOSC2_VERSION_FRAME_FORMAT_FLAGS);
  mu_assert("wrapped VL frames must carry FRAME_VL_BLOCKS",
            (cframe[FRAME_FLAGS] & FRAME_VL_BLOCKS) != 0);
  mu_assert("wrapped VL frames must carry FRAME_USE_CRYPTO",
            (cframe[FRAME_OTHER_FLAGS2] & FRAME_USE_CRYPTO) != 0);
  if (needs_free) {
    free(cframe);
  }

  blosc2_free_ctx(rctx);
  blosc2_schunk_free(schunk);
  free(chunk0);
  free(chunk1);
  free(dest);
  return EXIT_SUCCESS;
}

/* Mixing rejection both ways around wrapped VL schunks. */
static char* test_schunk_wrapped_vl_mixing(void) {
  vlwrap_fill_sources();
  int32_t tnb = vlwrap_total_nbytes();
  int32_t chunk_cap = tnb + BLOSC2_MAX_OVERHEAD + 4096;
  uint8_t* wchunk = malloc((size_t)chunk_cap);
  uint8_t* pchunk = malloc((size_t)chunk_cap);
  mu_assert("allocation failed", wchunk != NULL && pchunk != NULL);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.compcode2 = WRAP_CODEC;

  /* a wrapped VL schunk takes neither plain nor wrapped fixed-length chunks */
  blosc2_schunk* schunk = blosc2_schunk_new(&(blosc2_storage){.cparams = &cparams, .dparams = &dparams});
  mu_assert("wrapped schunk creation failed", schunk != NULL);
  blosc2_context* rctx = vlwrap_raw_cctx();
  mu_assert("raw cctx creation failed", rctx != NULL);
  mu_assert("wrapped VL compression failed", vlwrap_compress(schunk, rctx, 0, wchunk, chunk_cap) > 0);
  mu_assert("cannot append wrapped VL chunk", blosc2_schunk_append_chunk(schunk, wchunk, true) == 1);

  const void* vsrcs[VLWRAP_NB] = {vlwrap_src0, vlwrap_src1, vlwrap_src2};
  int32_t vsizes[VLWRAP_NB] = {
      500 * (int32_t)sizeof(int32_t), 37 * (int32_t)sizeof(int32_t), 2000 * (int32_t)sizeof(int32_t)};
  blosc2_cparams pc = BLOSC2_CPARAMS_DEFAULTS;
  pc.typesize = sizeof(int32_t);
  pc.compcode = BLOSC_BLOSCLZ;
  blosc2_context* pctx = blosc2_create_cctx(pc);
  mu_assert("plain cctx creation failed", pctx != NULL);
  mu_assert("plain VL compression failed",
            blosc2_vlcompress_ctx(pctx, vsrcs, vsizes, VLWRAP_NB, pchunk, chunk_cap) > 0);
  mu_assert("a plain VL chunk must not enter a wrapped VL schunk",
            blosc2_schunk_append_chunk(schunk, pchunk, true) < 0);
  uint8_t fixed[4096];
  int32_t fc = blosc2_compress_ctx(rctx, vlwrap_src0, (int32_t)sizeof(vlwrap_src0), fixed, (int32_t)sizeof(fixed));
  mu_assert("wrapped fixed-length compression failed", fc > 0);
  mu_assert("a wrapped fixed-length chunk must not enter a wrapped VL schunk",
            blosc2_schunk_append_chunk(schunk, fixed, true) < 0);
  mu_assert("the rejected chunks must leave the schunk alone", schunk->nchunks == 1);
  blosc2_schunk_free(schunk);

  /* a plain VL schunk takes no wrapped chunk of any kind */
  blosc2_schunk* plain = blosc2_schunk_new(&(blosc2_storage){.cparams = &pc});
  mu_assert("plain schunk creation failed", plain != NULL);
  mu_assert("cannot append plain VL chunk", blosc2_schunk_append_chunk(plain, pchunk, true) == 1);
  mu_assert("a wrapped VL chunk must not enter a plain VL schunk",
            blosc2_schunk_append_chunk(plain, wchunk, true) < 0);
  mu_assert("a wrapped fixed-length chunk must not enter a plain VL schunk",
            blosc2_schunk_append_chunk(plain, fixed, true) < 0);
  mu_assert("the rejected chunks must leave the schunk alone", plain->nchunks == 1);
  blosc2_schunk_free(plain);

  blosc2_free_ctx(rctx);
  blosc2_free_ctx(pctx);
  free(wchunk);
  free(pchunk);
  return EXIT_SUCCESS;
}

/* The on-disk frame header keeps FRAME_VL_BLOCKS | FRAME_USE_CRYPTO across
   appends and updates with wrapped VL chunks. */
static char* test_schunk_wrapped_vl_frame_bits(void) {
  const char* urlpath = "test_wrap_vl_frame.b2frame";
  blosc2_remove_urlpath(urlpath);
  vlwrap_fill_sources();
  int32_t tnb = vlwrap_total_nbytes();
  int32_t chunk_cap = tnb + BLOSC2_MAX_OVERHEAD + 4096;
  uint8_t* chunk = malloc((size_t)chunk_cap);
  mu_assert("allocation failed", chunk != NULL);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.compcode2 = WRAP_CODEC;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  storage.dparams = &dparams;
  storage.urlpath = (char*)urlpath;
  storage.contiguous = true;
  blosc2_schunk* schunk = blosc2_schunk_new(&storage);
  mu_assert("frame schunk creation failed", schunk != NULL);

  blosc2_context* rctx = vlwrap_raw_cctx();
  mu_assert("raw cctx creation failed", rctx != NULL);
  mu_assert("wrapped VL compression failed", vlwrap_compress(schunk, rctx, 0, chunk, chunk_cap) > 0);
  mu_assert("cannot append wrapped VL chunk", blosc2_schunk_append_chunk(schunk, chunk, true) == 1);

  uint8_t hdr[FRAME_HEADER_MINLEN];
  FILE* f = fopen(urlpath, "rb");
  mu_assert("frame file missing", f != NULL);
  mu_assert("short frame header", fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr));
  fclose(f);
  mu_assert("wrapped VL frames must take the version-4 nibble",
            (hdr[FRAME_FLAGS] & 0x0f) == BLOSC2_VERSION_FRAME_FORMAT_FLAGS);
  mu_assert("appended wrapped VL chunks must keep FRAME_VL_BLOCKS",
            (hdr[FRAME_FLAGS] & FRAME_VL_BLOCKS) != 0);
  mu_assert("appended wrapped VL chunks must keep FRAME_USE_CRYPTO",
            (hdr[FRAME_OTHER_FLAGS2] & FRAME_USE_CRYPTO) != 0);

  /* an update with a fresh wrapped VL chunk must not disturb the bits */
  mu_assert("wrapped VL compression failed", vlwrap_compress(schunk, rctx, 0, chunk, chunk_cap) > 0);
  mu_assert("cannot update with a wrapped VL chunk", blosc2_schunk_update_chunk(schunk, 0, chunk, true) == 1);
  f = fopen(urlpath, "rb");
  mu_assert("frame file missing", f != NULL);
  mu_assert("short frame header", fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr));
  fclose(f);
  mu_assert("updated wrapped VL frames must keep FRAME_VL_BLOCKS",
            (hdr[FRAME_FLAGS] & FRAME_VL_BLOCKS) != 0);
  mu_assert("updated wrapped VL frames must keep FRAME_USE_CRYPTO",
            (hdr[FRAME_OTHER_FLAGS2] & FRAME_USE_CRYPTO) != 0);

  blosc2_free_ctx(rctx);
  blosc2_schunk_free(schunk);
  blosc2_remove_urlpath(urlpath);
  free(chunk);
  return EXIT_SUCCESS;
}

/* Reopening a wrapped VL frame yields the flags and the data back.  The chain
   is not persisted yet, so the outer codec identity is supplied on the dctx
   after opening (as dparams did at creation time). */
static char* test_schunk_wrapped_vl_reopen(void) {
  const char* urlpath = "test_wrap_vl_reopen.b2frame";
  blosc2_remove_urlpath(urlpath);
  vlwrap_fill_sources();
  int32_t tnb = vlwrap_total_nbytes();
  int32_t chunk_cap = tnb + BLOSC2_MAX_OVERHEAD + 4096;
  uint8_t* chunk = malloc((size_t)chunk_cap);
  int32_t* dest = malloc((size_t)tnb);
  mu_assert("allocation failed", chunk != NULL && dest != NULL);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.compcode2 = WRAP_CODEC;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  storage.dparams = &dparams;
  storage.urlpath = (char*)urlpath;
  storage.contiguous = true;
  blosc2_schunk* schunk = blosc2_schunk_new(&storage);
  mu_assert("frame schunk creation failed", schunk != NULL);

  blosc2_context* rctx = vlwrap_raw_cctx();
  mu_assert("raw cctx creation failed", rctx != NULL);
  for (int64_t i = 0; i < 2; i++) {
    mu_assert("wrapped VL compression failed", vlwrap_compress(schunk, rctx, i, chunk, chunk_cap) > 0);
    mu_assert("cannot append wrapped VL chunk", blosc2_schunk_append_chunk(schunk, chunk, true) == i + 1);
  }
  blosc2_free_ctx(rctx);
  blosc2_schunk_free(schunk);

  blosc2_schunk* reopened = blosc2_schunk_open(urlpath);
  mu_assert("cannot reopen wrapped VL frame", reopened != NULL);
  mu_assert("reopened schunk must know both flags2 bits",
            (reopened->flags2 & (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED)) == (BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED));
  /* the chain is not persisted yet, so name the outer codec for decoding
     (as schunk decode dispatches on schunk->compcode2) */
  reopened->compcode2 = WRAP_CODEC;
  for (int64_t i = 0; i < 2; i++) {
    memset(dest, 0, (size_t)tnb);
    int rc = blosc2_schunk_decompress_chunk(reopened, i, dest, tnb);
    mu_assert("cannot decode reopened wrapped VL chunk", rc == tnb);
    mu_assert("reopened chunk mismatch", vlwrap_check(dest, rc) == 0);
  }

  blosc2_schunk_free(reopened);
  blosc2_remove_urlpath(urlpath);
  free(chunk);
  free(dest);
  return EXIT_SUCCESS;
}


static const struct {
  blosc2_second_codec second_codec;
  int codec;
  uint8_t header_bits;
} secondary_cases[] = {
    {BLOSC2_SECOND_CODEC_BLOSCLZ,BLOSC_BLOSCLZ, 0x04},
    {BLOSC2_SECOND_CODEC_LZ4,    BLOSC_LZ4,     0x08},
    {BLOSC2_SECOND_CODEC_LZ4HC,  BLOSC_LZ4HC,   0x08},
    {BLOSC2_SECOND_CODEC_ZLIB,   BLOSC_ZLIB,    0x10},
    {BLOSC2_SECOND_CODEC_ZSTD,   BLOSC_ZSTD,    0x14},
};

/* A passthrough primary gives us complete control over the secondary's input. */
static char* test_secondary_codecs(void) {
  enum { bs = 4096, bytes = 3 * bs, capacity = bytes + 256 };
  int32_t src[bytes / 4], out[bytes / 4];
  uint8_t chunk[capacity];
  const void* blocks[] = {src, src + bs / 4, src + bs / 2};
  const int32_t sizes[] = {bs, bs, bs};
  blosc2_cparams cp = {.compcode = INNER_LOGGER_CODEC, .clevel = 5, .typesize = 4,
                      .blocksize = bs, .nthreads = 2, .splitmode = BLOSC_NEVER_SPLIT};
  inner_log_enabled = outer_log_enabled = false;
  const uint8_t reserved[] = {0x0c, 0x18, 0x1c};
  mu_assert("second codec disabled by default", BLOSC2_CPARAMS_DEFAULTS.second_codec == BLOSC2_SECOND_CODEC_NONE);
  mu_assert("omitted second codec disabled", cp.second_codec == BLOSC2_SECOND_CODEC_NONE);
  for (int i = 0; i < bytes / 4; i++) src[i] = i % 23;
  blosc2_context* plain = blosc2_create_cctx(cp);
  mu_assert("create context with omitted second codec", plain != NULL);
  int plain_size = blosc2_compress_ctx(plain, src, bytes, chunk, capacity);
  blosc2_free_ctx(plain);
  mu_assert("omitted second codec writes a plain chunk",
            plain_size > 0 && (chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK) == 0);
  const int invalid[] = {-2, BLOSC_LZ4, BLOSC_ZLIB, 255};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
    cp.second_codec = (blosc2_second_codec)invalid[i];
    mu_assert("reserved secondary encoder", blosc2_create_cctx(cp) == NULL);
  }
  for (size_t c = 0; c < sizeof(secondary_cases) / sizeof(secondary_cases[0]); c++) {
    cp.second_codec = secondary_cases[c].second_codec;
    const char* name;
    if (blosc2_compcode_to_compname(secondary_cases[c].codec, &name) < 0) {
      mu_assert("unavailable secondary encoder", blosc2_create_cctx(cp) == NULL);
      for (int i = 0; i < bytes / 4; i++) src[i] = i % 23;
      int n = blosc2_compress(5, BLOSC_NOSHUFFLE, 4, src, bytes, chunk, capacity);
      mu_assert("create a regular chunk for the header check", n > 0 && !(chunk[BLOSC2_CHUNK_FLAGS] & BLOSC_MEMCPYED));
      chunk[BLOSC2_CHUNK_VERSION] = BLOSC2_VERSION_FORMAT_FLAGS;
      chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] = secondary_cases[c].header_bits;
      mu_assert("unavailable secondary decoder", blosc2_decompress(chunk, n, out, bytes) == BLOSC2_ERROR_CODEC_SUPPORT);
      continue;
    }
    for (int crypto = 0; crypto <= 1; crypto++) {
      cp.compcode2 = crypto ? WRAP_CODEC : 0;
      blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
      dp.compcode2 = cp.compcode2;
      blosc2_context* encoder = blosc2_create_cctx(cp);
      blosc2_context* decoder = blosc2_create_dctx(dp);
      mu_assert("create contexts", encoder && decoder);
      mu_assert("short VL destination cannot hold the block table",
                blosc2_vlcompress_ctx(encoder, blocks, sizes, 3, chunk, BLOSC_EXTENDED_HEADER_LENGTH) < 0);
      blosc2_cparams requested;
      mu_assert("encoder choice retained", blosc2_ctx_get_cparams(encoder, &requested) == 0 &&
                requested.second_codec == cp.second_codec);
      for (int pattern = 0; pattern <= 2; pattern++) {
        for (int i = 0; i < bytes / 4; i++) src[i] = i % 23;
        if (pattern == 1) fill_xorshift(src + bs / 2, bs / 4, 17);
        if (pattern == 2) fill_xorshift(src, bytes / 4, 17);
        bool fallback = pattern == 2 || (pattern == 1 && cp.second_codec == BLOSC2_SECOND_CODEC_BLOSCLZ);
        int expected = fallback ? 0 : secondary_cases[c].header_bits;
        for (int vl = 0; vl <= 1; vl++) {
          int n = vl ? blosc2_vlcompress_ctx(encoder, blocks, sizes, 3, chunk, capacity) :
                       blosc2_compress_ctx(encoder, src, bytes, chunk, capacity);
          mu_assert("secondary compression failed", n > 0);
          mu_assert("chunk-wide fallback or selection", (chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK) == expected);
          mu_assert("wrapped fallback still encrypted", !!(chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_WRAPPED) == crypto);
          mu_assert("decode secondary chunk", blosc2_decompress_ctx(decoder, chunk, n, out, bytes) == bytes);
          mu_assert("secondary round trip", memcmp(src, out, bytes) == 0);
          if (vl) {
            uint8_t* block = NULL;
            int32_t len;
            mu_assert("VL random read", blosc2_vldecompress_block_ctx(decoder, chunk, n, 2, &block, &len) == bs);
            mu_assert("VL block mismatch", len == bs && memcmp(block, blocks[2], bs) == 0);
            free(block);
          } else {
            mu_assert("partial random read", blosc2_getitem_ctx(decoder, chunk, n, bs / 2 + 1, 7, out, 28) == 28);
            mu_assert("partial read mismatch", memcmp(out, src + bs / 2 + 1, 28) == 0);
          }
          if (expected) {
            mu_assert("version 7", chunk[BLOSC2_CHUNK_VERSION] == BLOSC2_VERSION_FORMAT_FLAGS);
            if (crypto) {
              /* Inspect the mock wrapper's tag for block 0, including the on-disk selector. */
              int start = block_start(chunk, 0);
              int end = block_start(chunk, 1);
              int prefix = vl ? (int)sizeof(int32_t) : 0;
              uint8_t aad[5];
              memcpy(aad, chunk + start, (size_t)prefix);
              aad[prefix] = (uint8_t)expected;
              const uint8_t* wrapped = chunk + start + prefix;
              uint32_t tag;
              memcpy(&tag, wrapped + sizeof(uint32_t), sizeof(tag));
              mu_assert("masked selector in associated data", tag == fnv1a_aad_payload(
                  aad, prefix + 1, wrapped + EXPANSION, end - start - prefix - EXPANSION));
              chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] &= (uint8_t)~BLOSC2_SECONDARY_MASK;
              mu_assert("selector authenticated", blosc2_decompress_ctx(decoder, chunk, n, out, bytes) < 0);
            } else {
              for (size_t i = 0; i < sizeof(reserved); i++) {
                chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] = reserved[i] | (vl ? BLOSC2_VL_BLOCKS : 0);
                mu_assert("reserved selector", blosc2_decompress_ctx(decoder, chunk, n, out, bytes) ==
                          BLOSC2_ERROR_VERSION_SUPPORT);
              }
              chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] = (uint8_t)(expected | (vl ? BLOSC2_VL_BLOCKS : 0));
              _sw32(chunk + block_start(chunk, 0) + (vl ? 4 : 0), INT32_MAX);
              mu_assert("invalid inner length", blosc2_decompress_ctx(decoder, chunk, n, out, bytes) < 0);
            }
          }
        }
      }
      blosc2_free_ctx(encoder);
      blosc2_free_ctx(decoder);
    }
  }
  inner_log_enabled = outer_log_enabled = true;
  return EXIT_SUCCESS;
}

static char* test_parallel_secondary_blocks(void) {
  enum { bs = 4096, bytes = 5 * bs + 1000, capacity = bytes + BLOSC2_MAX_OVERHEAD };
  int32_t src[bytes / 4], out[bytes / 4];
  uint8_t reference[capacity], chunk[capacity];
  blosc2_cparams cp = {.compcode = INNER_LOGGER_CODEC, .clevel = 1, .typesize = 4,
                      .blocksize = bs, .splitmode = BLOSC_ALWAYS_SPLIT};
  const blosc2_second_codec codecs[] = {BLOSC2_SECOND_CODEC_BLOSCLZ, BLOSC2_SECOND_CODEC_LZ4};
  inner_log_enabled = false;
  for (size_t i = 0; i < sizeof(codecs) / sizeof(codecs[0]); ++i) {
    for (int j = 0; j < bytes / 4; ++j) src[j] = (j % 23) + j / (bs / 4);
    cp.second_codec = codecs[i];
    cp.nthreads = 1;
    blosc2_context* serial = blosc2_create_cctx(cp);
    cp.nthreads = 3;
    blosc2_context* parallel = blosc2_create_cctx(cp);
    mu_assert("create secondary contexts", serial && parallel);
    int n = blosc2_compress_ctx(serial, src, bytes, reference, capacity);
    mu_assert("serial secondary selected", n > 0 && (reference[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK));
    memset(chunk, 0xa5, capacity);
    mu_assert("reject short destination", blosc2_compress_ctx(parallel, src, bytes, chunk, n - 1) <= 0);
    mu_assert("respect short destination", chunk[n - 1] == 0xa5);
    mu_assert("reuse with exact capacity", blosc2_compress_ctx(parallel, src, bytes, chunk, n) == n);
    mu_assert("same logical block order", memcmp(chunk, reference, n) == 0 && chunk[n] == 0xa5);
    mu_assert("decode partial last block", blosc2_decompress(chunk, n, out, bytes) == bytes &&
              memcmp(src, out, bytes) == 0);

    /* A zero block makes the primary smaller than raw. The random blocks
     * make the secondary lose, so gather the original blocks in order. */
    fill_xorshift(src, bytes / 4, 17);
    memset(src + bs / 4, 0, bs);
    n = blosc2_compress_ctx(serial, src, bytes, reference, capacity);
    mu_assert("retain primary", n > 0 && n < bytes && !(reference[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK));
    mu_assert("same primary on fallback", blosc2_compress_ctx(parallel, src, bytes, chunk, n) == n &&
              memcmp(chunk, reference, n) == 0);
    blosc2_free_ctx(serial);
    blosc2_free_ctx(parallel);
  }
  inner_log_enabled = true;
  return EXIT_SUCCESS;
}

static char* test_mixed_secondary_frame(void) {
  const char* path = "test_secondary.b2frame";
  blosc2_remove_urlpath(path);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.compcode = INNER_LOGGER_CODEC;
  cp.second_codec = BLOSC2_SECOND_CODEC_LZ4;
  cp.typesize = 4;
  cp.blocksize = BLOCKSIZE;
  cp.splitmode = BLOSC_ALWAYS_SPLIT;
  blosc2_storage storage = {.urlpath = (char*)path, .contiguous = true, .cparams = &cp};
  blosc2_schunk* sc = blosc2_schunk_new(&storage);
  mu_assert("create frame", sc);
  int32_t src[CHUNKSIZE], out[CHUNKSIZE];
  int bytes = (int)sizeof(src);
  fill_xorshift(src, CHUNKSIZE, 42);
  mu_assert("append plain chunk", blosc2_schunk_append_buffer(sc, src, bytes) == 1);
  for (int i = 0; i < CHUNKSIZE; i++) src[i] = i % 31;
  uint8_t selectors[1 + sizeof(secondary_cases) / sizeof(secondary_cases[0])] = {0};
  uint8_t encoded[sizeof(src) + BLOSC2_MAX_OVERHEAD];
  int nchunks = 1;
  for (size_t c = 0; c < sizeof(secondary_cases) / sizeof(secondary_cases[0]); c++) {
    const char* name;
    if (blosc2_compcode_to_compname(secondary_cases[c].codec, &name) < 0) continue;
    cp.second_codec = secondary_cases[c].second_codec;
    blosc2_context* encoder = blosc2_create_cctx(cp);
    mu_assert("create secondary encoder", encoder);
    mu_assert("compress chained chunk", blosc2_compress_ctx(encoder, src, bytes, encoded, sizeof(encoded)) > 0);
    blosc2_free_ctx(encoder);
    selectors[nchunks++] = secondary_cases[c].header_bits;
    mu_assert("append chained chunk", blosc2_schunk_append_chunk(sc, encoded, true) == nchunks);
  }
  blosc2_schunk_free(sc);
  sc = blosc2_schunk_open(path);
  mu_assert("reopen frame", sc && ((blosc2_frame_s*)sc->frame)->format_version == BLOSC2_VERSION_FRAME_FORMAT_FLAGS);
  for (int index = nchunks - 1; index >= 0; index--) {
    uint8_t* chunk;
    bool release;
    int n = blosc2_schunk_get_lazychunk(sc, index, &chunk, &release);
    mu_assert("get lazy chunk", n > 0);
    mu_assert("per-chunk selector", (chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK) == selectors[index]);
    if (!index) fill_xorshift(src, CHUNKSIZE, 42);
    mu_assert("read through lazy frame", blosc2_getitem_ctx(sc->dctx, chunk, n, 1000, 100, out, 400) == 400);
    mu_assert("lazy read mismatch", memcmp(out, src + 1000, 400) == 0);
    if (release) free(chunk);
  }
  blosc2_schunk_free(sc);
  blosc2_remove_urlpath(path);
  return EXIT_SUCCESS;
}

static char* all_tests(void) {
  mu_run_test(test_roundtrip_split_modes);
  mu_run_test(test_coordinates);
  mu_run_test(test_layout);
  mu_run_test(test_forged_negatives);
  mu_run_test(test_write_refusals);
  mu_run_test(test_outer_codec_requires_extended_callbacks);
  mu_run_test(test_getitem);
  mu_run_test(test_secondary_codecs);
  mu_run_test(test_parallel_secondary_blocks);
  mu_run_test(test_mixed_secondary_frame);
  mu_run_test(test_version_flags_validation);
  mu_run_test(test_schunk_wrapped_vl_roundtrip);
  mu_run_test(test_schunk_wrapped_vl_mixing);
  mu_run_test(test_schunk_wrapped_vl_frame_bits);
  mu_run_test(test_schunk_wrapped_vl_reopen);
  return EXIT_SUCCESS;
}


int main(void) {
  char* result;

  blosc2_init();

  blosc2_codec wrap = BLOSC2_CODEC_DEFAULTS;
  wrap.compcode = WRAP_CODEC;
  wrap.compname = "wrapcodec";
  wrap.version = 1;
  wrap.complib = WRAP_CODEC;
  wrap.encoder2 = wrap_encoder2;
  wrap.decoder2 = wrap_decoder2;
  wrap.max_expansion = EXPANSION;
  if (blosc2_register_codec(&wrap) != BLOSC2_ERROR_SUCCESS) {
    printf("cannot register the wrapper stand-in\n");
    return 1;
  }

  blosc2_codec logger = BLOSC2_CODEC_DEFAULTS;
  logger.compcode = INNER_LOGGER_CODEC;
  logger.compname = "innerlogger";
  logger.version = 1;
  logger.complib = INNER_LOGGER_CODEC;
  logger.encoder2 = inner_logger_encoder2;
  logger.decoder2 = inner_logger_decoder2;
  logger.max_expansion = 0;
  if (blosc2_register_codec(&logger) != BLOSC2_ERROR_SUCCESS) {
    printf("cannot register the inner logger\n");
    return 1;
  }

  blosc2_codec flaky = BLOSC2_CODEC_DEFAULTS;
  flaky.compcode = FLAKY_CODEC;
  flaky.compname = "flakywrap";
  flaky.version = 1;
  flaky.complib = FLAKY_CODEC;
  flaky.encoder2 = flaky_encoder2;
  flaky.decoder2 = flaky_decoder2;
  flaky.max_expansion = EXPANSION;
  if (blosc2_register_codec(&flaky) != BLOSC2_ERROR_SUCCESS) {
    printf("cannot register the flaky stand-in\n");
    return 1;
  }

  blosc2_codec legacy = BLOSC2_CODEC_DEFAULTS;
  legacy.compcode = LEGACY_CODEC;
  legacy.compname = "legacycodec";
  legacy.version = 1;
  legacy.complib = LEGACY_CODEC;
  legacy.encoder = legacy_encoder;
  legacy.decoder = legacy_decoder;
  if (blosc2_register_codec(&legacy) != BLOSC2_ERROR_SUCCESS) {
    printf("cannot register the legacy stand-in\n");
    return 1;
  }

  result = all_tests();
  blosc2_destroy();

  if (result != EXIT_SUCCESS) {
    printf(" (%s)\n", result);
  }
  else {
    printf(" ALL TESTS PASSED");
  }
  printf("\tTests run: %d\n", tests_run);

  return result != EXIT_SUCCESS;
}
