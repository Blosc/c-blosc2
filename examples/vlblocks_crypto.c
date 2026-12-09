/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Example program demonstrating variable-length-block chunks combined with a
  wrapping (outer) codec - the layout that the reserved encryption codec ids
  (128-159) will use once a crypto plugin is registered.

  The demo codec below is NOT cryptography.  It only models the outer-codec
  contract so the mechanics can run today: the extended encoder2/decoder2
  callbacks, a nonce bound to the (nchunk, nblock) stream coordinates, and
  the per-block cleartext size field arriving as associated data (AAD) that
  the codec must authenticate together with the payload.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blosc2.h"

/* Demo outer codec: XOR keystream plus a checksum tag over the AAD and the
   enveloped cdata.  Stands in for an AEAD codec; do not use as encryption. */
#define DEMO_WRAP_CODEC 170
#define DEMO_NONCE 4
#define DEMO_TAG 8
#define DEMO_EXPANSION (DEMO_NONCE + DEMO_TAG)

static const char string0[] = "short";
static const char string1[] = "a bit longer string";
static const char string2[] = "this is the longest string stored in the chunk";

static const void *srcs[] = {string0, string1, string2};
static const int32_t srcsizes[] = {
    (int32_t)sizeof(string0), (int32_t)sizeof(string1), (int32_t)sizeof(string2)};

static int32_t total_nbytes(void) {
  return srcsizes[0] + srcsizes[1] + srcsizes[2];
}

static uint32_t demo_hash(const uint8_t *p, int32_t len, uint32_t h) {
  for (int32_t i = 0; i < len; i++) {
    h ^= p[i];
    h *= 16777619u;
  }
  return h;
}

static uint32_t demo_nonce(int64_t nchunk, int32_t nblock) {
  return ((uint32_t)(nchunk & 0xFFFF) << 16) | (uint32_t)(nblock & 0xFFFF);
}

/* A fixed "key" so the demo is self-contained; a real codec would take the
   key from its params/meta. */
static uint8_t demo_mask(uint32_t nonce, int32_t i) {
  static const uint8_t demo_key[16] = "Not a real key!";
  return (uint8_t)(demo_key[i % 16] ^ (uint8_t)(nonce >> ((i % 4) * 8)));
}

static int demo_encoder2(blosc2_codec_params *params) {
  if (params->output_len < params->input_len + DEMO_EXPANSION) {
    return 0;
  }
  uint32_t nonce = demo_nonce(params->nchunk, params->nblock);
  memcpy(params->output, &nonce, sizeof(nonce));
  uint8_t *ct = params->output + DEMO_EXPANSION;
  for (int32_t i = 0; i < params->input_len; i++) {
    ct[i] = (uint8_t)(params->input[i] ^ demo_mask(nonce, i));
  }
  /* authenticate the AAD and the ciphertext, AEAD-style */
  uint32_t tag = demo_hash(params->aad, params->aad_len, 2166136261u);
  tag = demo_hash(ct, params->input_len, tag);
  memcpy(params->output + DEMO_NONCE, &tag, sizeof(tag));
  return params->input_len + DEMO_EXPANSION;
}

static int demo_decoder2(blosc2_codec_params *params) {
  if (params->input_len < DEMO_EXPANSION) {
    return BLOSC2_ERROR_DATA;
  }
  uint32_t nonce, tag;
  memcpy(&nonce, params->input, sizeof(nonce));
  memcpy(&tag, params->input + DEMO_NONCE, sizeof(tag));
  if (nonce != demo_nonce(params->nchunk, params->nblock)) {
    return BLOSC2_ERROR_DATA;
  }
  const uint8_t *ct = params->input + DEMO_EXPANSION;
  int32_t ct_len = params->input_len - DEMO_EXPANSION;
  uint32_t expected = demo_hash(params->aad, params->aad_len, 2166136261u);
  expected = demo_hash(ct, ct_len, expected);
  if (tag != expected) {
    return BLOSC2_ERROR_DATA;
  }
  for (int32_t i = 0; i < ct_len; i++) {
    params->output[i] = (uint8_t)(ct[i] ^ demo_mask(nonce, i));
  }
  return ct_len;
}

/* Compress the three demo strings into one wrapped VL-block chunk.  When
   schunk is given, its current chunk coordinate is refreshed first so the
   nonce binds the position the chunk will occupy. */
static int32_t demo_wrapped_vl_chunk(blosc2_schunk *schunk, blosc2_context *cctx, int64_t nchunk,
                                     uint8_t *dest, int32_t destsize) {
  if (schunk != NULL) {
    schunk->current_nchunk = nchunk;
  }
  return blosc2_vlcompress_ctx(cctx, srcs, srcsizes, 3, dest, destsize);
}

int main(void) {
  const char *urlpath = "vlblocks_crypto_example.b2frame";
  int rc = 1;
  blosc2_context *cctx = NULL;
  blosc2_context *dctx = NULL;
  blosc2_context *pctx = NULL;
  blosc2_schunk *schunk = NULL;
  uint8_t *chunk = NULL;
  uint8_t *buffer = NULL;

  blosc2_init();
  blosc2_remove_urlpath(urlpath);

  blosc2_codec demo = BLOSC2_CODEC_DEFAULTS;
  demo.compcode = DEMO_WRAP_CODEC;
  demo.compname = "demo-wrap";
  demo.version = 1;
  demo.complib = DEMO_WRAP_CODEC;
  demo.encoder2 = demo_encoder2;
  demo.decoder2 = demo_decoder2;
  demo.max_expansion = DEMO_EXPANSION;
  if (blosc2_register_codec(&demo) != BLOSC2_ERROR_SUCCESS) {
    fprintf(stderr, "cannot register the demo wrapper\n");
    goto cleanup;
  }

  /* --- a single wrapped VL-block chunk -------------------------------- */
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = 1;
  cparams.compcode2 = DEMO_WRAP_CODEC;
  cctx = blosc2_create_cctx(cparams);
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.compcode2 = DEMO_WRAP_CODEC;
  dctx = blosc2_create_dctx(dparams);
  if (cctx == NULL || dctx == NULL) {
    fprintf(stderr, "cannot create contexts\n");
    goto cleanup;
  }

  /* each block costs its inner stream + the 4-byte cleartext size field +
     the outer codec's expansion */
  int32_t destsize = total_nbytes() + BLOSC2_MAX_OVERHEAD + 3 * (4 + DEMO_EXPANSION) + 64;
  chunk = malloc((size_t)destsize);
  if (chunk == NULL) {
    fprintf(stderr, "cannot allocate chunk buffer\n");
    goto cleanup;
  }

  int32_t cbytes = demo_wrapped_vl_chunk(NULL, cctx, 0, chunk, destsize);
  if (cbytes <= 0) {
    fprintf(stderr, "wrapped VL-block compression failed: %d\n", cbytes);
    goto cleanup;
  }
  printf("wrapped %d bytes into one VL-block chunk of %d bytes (flags2=0x%x, version %d)\n",
         total_nbytes(), cbytes, chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2], chunk[BLOSC2_CHUNK_VERSION]);

  buffer = malloc((size_t)total_nbytes());
  if (buffer == NULL) {
    fprintf(stderr, "cannot allocate destination buffer\n");
    goto cleanup;
  }
  int32_t nbytes = blosc2_decompress_ctx(dctx, chunk, cbytes, buffer, total_nbytes());
  if (nbytes != total_nbytes() || memcmp(buffer, string0, srcsizes[0]) != 0 ||
      memcmp(buffer + srcsizes[0], string1, srcsizes[1]) != 0 ||
      memcmp(buffer + srcsizes[0] + srcsizes[1], string2, srcsizes[2]) != 0) {
    fprintf(stderr, "wrapped VL-block roundtrip mismatch\n");
    goto cleanup;
  }
  printf("roundtrip ok: \"%s\", \"%s\", \"%s\"\n", string0, string1, string2);

  /* authentication is live: flip one byte and the decode must fail */
  chunk[cbytes - 1] ^= 0x01;
  nbytes = blosc2_decompress_ctx(dctx, chunk, cbytes, buffer, total_nbytes());
  if (nbytes >= 0) {
    fprintf(stderr, "tampered chunk decoded successfully?\n");
    goto cleanup;
  }
  printf("tampered chunk rejected with error %d\n", nbytes);

  /* --- the same through a super-chunk and a frame -----------------------
     With a registered crypto plugin, naming the reserved id at creation
     (cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305) is all it takes and
     decompression works transparently, reopened frames included.  Until
     then, creation validation only accepts the reserved ids, so this demo
     points the schunk at the demo codec after creation. */
  blosc2_cparams scparams = BLOSC2_CPARAMS_DEFAULTS;
  scparams.typesize = 1;
  scparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_dparams sdparams = BLOSC2_DPARAMS_DEFAULTS;
  sdparams.compcode2 = DEMO_WRAP_CODEC;
  blosc2_storage storage = {
      .contiguous = true,
      .urlpath = (char *)urlpath,
      .cparams = &scparams,
      .dparams = &sdparams,
  };
  schunk = blosc2_schunk_new(&storage);
  if (schunk == NULL) {
    fprintf(stderr, "cannot create frame-backed schunk\n");
    goto cleanup;
  }
  schunk->compcode2 = DEMO_WRAP_CODEC;  /* demo backdoor; see note above */

  /* a producer context linked to the schunk: cparams.schunk hands the nonce
     coordinates to the wrap dispatch (nchunk comes from the schunk's current
     chunk, set per compress below) */
  blosc2_cparams pcparams = cparams;
  pcparams.schunk = schunk;
  pctx = blosc2_create_cctx(pcparams);
  if (pctx == NULL) {
    fprintf(stderr, "cannot create linked producer context\n");
    goto cleanup;
  }

  for (int64_t i = 0; i < 2; i++) {
    if (demo_wrapped_vl_chunk(schunk, pctx, i, chunk, destsize) <= 0) {
      fprintf(stderr, "wrapped VL-block compression for schunk failed\n");
      goto cleanup;
    }
    if (blosc2_schunk_append_chunk(schunk, chunk, true) != i + 1) {
      fprintf(stderr, "cannot append wrapped VL-block chunk to schunk\n");
      goto cleanup;
    }
  }
  blosc2_schunk_free(schunk);
  blosc2_free_ctx(pctx);
  pctx = NULL;

  schunk = blosc2_schunk_open(urlpath);
  if (schunk == NULL) {
    fprintf(stderr, "cannot reopen frame-backed schunk\n");
    goto cleanup;
  }
  schunk->compcode2 = DEMO_WRAP_CODEC;  /* demo backdoor; see note above */
  for (int64_t i = 0; i < 2; i++) {
    memset(buffer, 0, (size_t)total_nbytes());
    nbytes = blosc2_schunk_decompress_chunk(schunk, i, buffer, total_nbytes());
    if (nbytes != total_nbytes() ||
        memcmp(buffer + srcsizes[0], string1, srcsizes[1]) != 0) {
      fprintf(stderr, "reopened wrapped VL-block chunk %d mismatch\n", (int)i);
      goto cleanup;
    }
  }
  printf("reopened frame: both wrapped VL-block chunks decoded (flags2=0x%x)\n", schunk->flags2);
  blosc2_schunk_free(schunk);
  schunk = NULL;

  printf("SUCCESS\n");
  rc = 0;

cleanup:
  if (schunk != NULL) {
    blosc2_schunk_free(schunk);
  }
  if (pctx != NULL) {
    blosc2_free_ctx(pctx);
  }
  if (dctx != NULL) {
    blosc2_free_ctx(dctx);
  }
  if (cctx != NULL) {
    blosc2_free_ctx(cctx);
  }
  free(chunk);
  free(buffer);
  blosc2_remove_urlpath(urlpath);
  blosc2_destroy();
  return rc;
}
