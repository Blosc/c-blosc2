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
#define NONCE_CODEC 170
#define NONCE_LEN 8
#define NONCE_KEY_LEN 32
#define NONCE_MAX_LOG 128

/* A stand-in for the future ChaCha20-Poly1305 codec.  It derives a
   deterministic nonce from the (nchunk, nblock, nstream) coordinates that the
   extended callbacks deliver, and prefixes an 8-byte keyed checksum computed
   over the nonce and the payload.  No real crypto and no new dependency, but
   the binding semantics are the real ones:

   - the checksum verifies only when the decoding coordinates match the
     encoding coordinates, so a stream spliced into another position (another
     chunk, block, or stream) fails closed instead of releasing plaintext;
   - every stream of a schunk round-trips only while current_nchunk stays
     coherent across the append/insert/update/decompress/getitem paths.

   The expansion machinery gives each stream NONCE_LEN extra output
   bytes, so this codec declares max_expansion = NONCE_LEN. */
static const uint8_t nonce_key[NONCE_KEY_LEN] = {
    0x4a, 0x79, 0x23, 0xfe, 0x11, 0x84, 0xc2, 0x5d,
    0x9b, 0x07, 0x6e, 0xa3, 0xd8, 0x50, 0x1c,
    0xf4, 0x62, 0x97, 0x3a, 0xcf, 0xe5, 0x08,
    0xb1, 0x4d, 0x86, 0x2b, 0xdc, 0x43, 0x70,
};

static uint64_t mix64(uint64_t x) {
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ull;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebull;
  x ^= x >> 31;
  return x;
}

/* The per-message nonce: unique per (nchunk, nblock, nstream) under one key,
   and unforgeable from other coordinates without the key material. */
static uint64_t nonce_derive(int64_t nchunk, int32_t nblock, int32_t nstream) {
  uint64_t n = mix64(0x9e3779b97f4a7c15ull ^ (uint64_t)nchunk);
  n = mix64(n ^ (uint32_t)nblock);
  n = mix64(n ^ (uint32_t)nstream);
  return n;
}

static uint64_t nonce_checksum(uint64_t nonce, const uint8_t *data, int32_t len) {
  uint64_t h = 0xcbf29ce484222325ull ^ nonce;
  for (int i = 0; i < NONCE_KEY_LEN; i++) {
    h ^= nonce_key[i];
    h *= 0x100000001b3ull;
  }
  for (int32_t i = 0; i < len; i++) {
    h ^= data[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

static void nonce_store64(uint8_t *dest, uint64_t v) {
  for (int i = 0; i < 8; i++) {
    dest[i] = (uint8_t)(v >> (8 * i));
  }
}

static uint64_t nonce_load64(const uint8_t *src) {
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) {
    v |= (uint64_t)src[i] << (8 * i);
  }
  return v;
}

/* Coordinate log, filled only on the serial paths (threaded workers may
   interleave; the threaded checks rely on the checksum self-verification
   instead). */
static int64_t nonce_log_nchunk[NONCE_MAX_LOG];
static int32_t nonce_log_nblock[NONCE_MAX_LOG];
static int32_t nonce_log_nstream[NONCE_MAX_LOG];
static bool nonce_log_has_cparams[NONCE_MAX_LOG];
static bool nonce_log_has_dparams[NONCE_MAX_LOG];
static int nonce_nlog = 0;
static bool nonce_log_enabled = true;

static void nonce_log_reset(void) {
  nonce_nlog = 0;
}

static void nonce_log_coords(blosc2_codec_params *params) {
  if (!nonce_log_enabled || nonce_nlog >= NONCE_MAX_LOG) {
    return;
  }
  nonce_log_nchunk[nonce_nlog] = params->nchunk;
  nonce_log_nblock[nonce_nlog] = params->nblock;
  nonce_log_nstream[nonce_nlog] = params->nstream;
  nonce_log_has_cparams[nonce_nlog] = params->cparams != NULL;
  nonce_log_has_dparams[nonce_nlog] = params->dparams != NULL;
  nonce_nlog++;
}

static int nonce_encoder(blosc2_codec_params *params) {
  nonce_log_coords(params);
  if (params->output_len < params->input_len + NONCE_LEN) {
    /* Not enough room for the expansion: signal "could not compress". */
    return 0;
  }
  uint64_t nonce = nonce_derive(params->nchunk, params->nblock, params->nstream);
  uint64_t cs = nonce_checksum(nonce, params->input, params->input_len);
  nonce_store64(params->output, cs);
  memcpy(params->output + NONCE_LEN, params->input, (size_t)params->input_len);
  return params->input_len + NONCE_LEN;
}

static int nonce_decoder(blosc2_codec_params *params) {
  nonce_log_coords(params);
  if (params->input_len != params->output_len + NONCE_LEN) {
    return BLOSC2_ERROR_DATA;
  }
  uint64_t nonce = nonce_derive(params->nchunk, params->nblock, params->nstream);
  uint64_t cs = nonce_checksum(nonce, params->input + NONCE_LEN, params->output_len);
  if (cs != nonce_load64(params->input)) {
    /* Coordinates do not match the ones the stream was encoded with (splice,
       renumbering, or corruption): fail closed, never release plaintext. */
    return BLOSC2_ERROR_DATA;
  }
  memcpy(params->output, params->input + NONCE_LEN, (size_t)params->output_len);
  return params->output_len;
}

/* A codec for which coordinates are mandatory (like the future encryption
   codec, which derives its nonces from them).  The coordinates contract
   delivers nchunk = -1 as-is on schunkless operations and lets the
   codec refuse; the recommended refusal is BLOSC2_ERROR_CODEC_PARAM.  The
   library normalizes any negative callback return to BLOSC2_ERROR_DATA at
   the dispatch boundary (blosc2.c:1483 and :2235), so the test pins the
   codec-side code here and asserts the surfaced code separately. */
#define COORDREQ_CODEC 171
static int coordreq_last_error = BLOSC2_ERROR_SUCCESS;

static int coordreq_guard(blosc2_codec_params *params) {
  if (params->nchunk < 0) {
    coordreq_last_error = BLOSC2_ERROR_CODEC_PARAM;
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  return BLOSC2_ERROR_SUCCESS;
}

static int coordreq_encoder(blosc2_codec_params *params) {
  int err = coordreq_guard(params);
  if (err < 0) {
    return err;
  }
  return nonce_encoder(params);
}

static int coordreq_decoder(blosc2_codec_params *params) {
  int err = coordreq_guard(params);
  if (err < 0) {
    return err;
  }
  return nonce_decoder(params);
}

static void fill_xorshift(int32_t *buf, int n, uint32_t seed) {
  uint32_t x = seed;
  for (int i = 0; i < n; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    buf[i] = (int32_t)x;
  }
}

static int32_t rd32le(const uint8_t *p) {
  return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

/* Number of streams per block in this test's shape: blocksize=4096,
   typesize=4, split forced on -> 4 full blocks of 4 streams plus a leftover
   block of 1 stream. */
static int32_t nonce_expected_nstreams(int32_t nblock) {
  return nblock < 4 ? 4 : 1;
}

CUTEST_TEST_DATA(nonce) {
  blosc2_cparams cparams;
  blosc2_dparams dparams;
};

CUTEST_TEST_SETUP(nonce) {
  blosc2_init();
  data->cparams = BLOSC2_CPARAMS_DEFAULTS;
  data->cparams.typesize = sizeof(int32_t);
  data->dparams = BLOSC2_DPARAMS_DEFAULTS;
}

CUTEST_TEST_TEST(nonce) {
  int rc;

  int32_t isize = CHUNKSIZE * (int32_t)sizeof(int32_t);
  static int32_t data_a[CHUNKSIZE];
  static int32_t data_b[CHUNKSIZE];
  static int32_t data_c[CHUNKSIZE];
  static int32_t data_d[CHUNKSIZE];
  static int32_t dest[CHUNKSIZE];
  /* Well-mixed data: the shuffle filter would turn the constant-zero upper
     lanes of simpler patterns into run-length streams, which are refused for
     expansion codecs before ever reaching the codec. */
  fill_xorshift(data_a, CHUNKSIZE, 0x9E3779B9u);
  fill_xorshift(data_b, CHUNKSIZE, 0x243F6A88u);
  fill_xorshift(data_c, CHUNKSIZE, 0x452821E6u);
  fill_xorshift(data_d, CHUNKSIZE, 0x85A308D3u);

  blosc2_codec ncodec = BLOSC2_CODEC_DEFAULTS;
  ncodec.compname = "ncodec";
  ncodec.version = 1;
  ncodec.compcode = NONCE_CODEC;
  ncodec.complib = NONCE_CODEC;
  ncodec.encoder2 = nonce_encoder;
  ncodec.decoder2 = nonce_decoder;
  ncodec.max_expansion = NONCE_LEN;
  rc = blosc2_register_codec(&ncodec);
  CUTEST_ASSERT("Error registering the nonce codec", rc == BLOSC2_ERROR_SUCCESS);

  /* A schunk with split forced on, so that streams carry all three
     coordinates.  isize=20000, blocksize=4096 -> 5 blocks (4 full + 1
     leftover); each full block yields 4 streams, the leftover 1. */
  blosc2_cparams cparams = data->cparams;
  cparams.compcode = NONCE_CODEC;
  cparams.blocksize = 4096;
  cparams.splitmode = BLOSC_ALWAYS_SPLIT;
  blosc2_storage storage = {.cparams=&cparams, .dparams=&data->dparams};
  blosc2_schunk* schunk = blosc2_schunk_new(&storage);
  CUTEST_ASSERT("Error creating the nonce schunk", schunk != NULL);

  /* Appends deliver the full coordinate sequence to the encoder. */
  nonce_log_reset();
  int64_t app_rc = blosc2_schunk_append_buffer(schunk, data_a, isize);
  CUTEST_ASSERT("Error appending the first chunk", app_rc == 1);
  app_rc = blosc2_schunk_append_buffer(schunk, data_b, isize);
  CUTEST_ASSERT("Error appending the second chunk", app_rc == 2);
  CUTEST_ASSERT("Every stream must reach the nonce encoder with its coordinates",
                nonce_nlog == 2 * (4 * 4 + 1));
  int idx = 0;
  for (int64_t nchunk = 0; nchunk < 2; nchunk++) {
    for (int32_t nblock = 0; nblock < 5; nblock++) {
      int32_t nstreams = nonce_expected_nstreams(nblock);
      for (int32_t nstream = 0; nstream < nstreams; nstream++) {
        CUTEST_ASSERT("Encode coordinates mismatch",
                      nonce_log_nchunk[idx] == nchunk &&
                      nonce_log_nblock[idx] == nblock &&
                      nonce_log_nstream[idx] == nstream);
        CUTEST_ASSERT("The encoder must receive cparams, not dparams",
                      nonce_log_has_cparams[idx] && !nonce_log_has_dparams[idx]);
        idx++;
      }
    }
  }

  /* Decompression through the schunk delivers the same coordinates, and the
     per-stream checksums (bound to them) verify. */
  nonce_log_reset();
  int dbytes = blosc2_schunk_decompress_chunk(schunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the first chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);
  CUTEST_ASSERT("Every stream must reach the nonce decoder with its coordinates",
                nonce_nlog == 4 * 4 + 1);
  idx = 0;
  for (int32_t nblock = 0; nblock < 5; nblock++) {
    int32_t nstreams = nonce_expected_nstreams(nblock);
    for (int32_t nstream = 0; nstream < nstreams; nstream++) {
      CUTEST_ASSERT("Decode coordinates mismatch",
                    nonce_log_nchunk[idx] == 0 &&
                    nonce_log_nblock[idx] == nblock &&
                    nonce_log_nstream[idx] == nstream);
      CUTEST_ASSERT("The decoder must receive dparams, not cparams",
                    nonce_log_has_dparams[idx] && !nonce_log_has_cparams[idx]);
      idx++;
    }
  }

  nonce_log_reset();
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 1, dest, isize);
  CUTEST_ASSERT("Error decompressing the second chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_b, dest, (size_t)isize) == 0);
  for (idx = 0; idx < nonce_nlog; idx++) {
    CUTEST_ASSERT("The second chunk must decode with nchunk 1",
                  nonce_log_nchunk[idx] == 1);
  }

  /* A slice read crossing the chunk boundary: the getitem/maskout path must
     keep current_nchunk coherent per chunk or the checksums would fail. */
  static int32_t slice_expect[1000];
  memcpy(slice_expect, data_a + 4500, 500 * sizeof(int32_t));
  memcpy(slice_expect + 500, data_b, 500 * sizeof(int32_t));
  static int32_t slice_dest[1000];
  memset(slice_dest, 0, sizeof(slice_dest));
  int slice_rc = blosc2_schunk_get_slice_buffer(schunk, 4500, 5500, slice_dest);
  CUTEST_ASSERT("Error reading a cross-chunk slice", slice_rc == BLOSC2_ERROR_SUCCESS);
  CUTEST_ASSERT("Slice data mismatch", memcmp(slice_expect, slice_dest, sizeof(slice_dest)) == 0);

  /* Updating chunk 0 with content bound to index 0 must decode there.
     update_chunk stores a pre-compressed chunk as-is, so the replacement is
     compressed through the schunk's own context right after a decompress of
     chunk 0, which leaves current_nchunk == 0. */
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing before the update", dbytes == isize);
  uint8_t* upd_chunk = malloc((size_t)isize + 1024);
  int upd_cbytes = blosc2_compress_ctx(schunk->cctx, data_c, isize, upd_chunk, isize + 1024);
  CUTEST_ASSERT("Error compressing the update chunk", upd_cbytes > 0);
  int64_t upd_rc = blosc2_schunk_update_chunk(schunk, 0, upd_chunk, false);
  CUTEST_ASSERT("Error updating chunk 0", upd_rc == 2);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the updated chunk", dbytes == isize);
  CUTEST_ASSERT("Updated data mismatch", memcmp(data_c, dest, (size_t)isize) == 0);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 1, dest, isize);
  CUTEST_ASSERT("Error decompressing chunk 1 after the update", dbytes == isize);
  CUTEST_ASSERT("Chunk 1 data mismatch", memcmp(data_b, dest, (size_t)isize) == 0);

  /* Inserting a chunk bound to position 1.  The chunk formerly at position 1
     (data_b, bound to nchunk 1) shifts to position 2: its stored checksums no
     longer match the re-derived nonces, so it must fail closed.  Position
     binding makes renumbering visible; recovering from an insert is policy
     work for the encryption layers, not something the codec hides. */
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 1, dest, isize);
  CUTEST_ASSERT("Error decompressing before the insert", dbytes == isize);
  uint8_t* ins_chunk = malloc((size_t)isize + 1024);
  int ins_cbytes = blosc2_compress_ctx(schunk->cctx, data_d, isize, ins_chunk, isize + 1024);
  CUTEST_ASSERT("Error compressing the insert chunk", ins_cbytes > 0);
  int64_t ins_rc = blosc2_schunk_insert_chunk(schunk, 1, ins_chunk, false);
  CUTEST_ASSERT("Error inserting at position 1", ins_rc == 3);

  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing chunk 0 after the insert", dbytes == isize);
  CUTEST_ASSERT("Chunk 0 data mismatch", memcmp(data_c, dest, (size_t)isize) == 0);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 1, dest, isize);
  CUTEST_ASSERT("Error decompressing the inserted chunk", dbytes == isize);
  CUTEST_ASSERT("Inserted data mismatch", memcmp(data_d, dest, (size_t)isize) == 0);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk, 2, dest, isize);
  CUTEST_ASSERT("A chunk renumbered by an insert must fail closed",
                dbytes == BLOSC2_ERROR_DATA);
  blosc2_schunk_free(schunk);

  /* Hand-spliced stream: two chunks with identical content differ only in
     their coordinate-bound checksums.  Copying chunk 1's first stream record
     over chunk 0's must make chunk 0 undecodable. */
  blosc2_schunk* schunk2 = blosc2_schunk_new(&storage);
  CUTEST_ASSERT("Error creating the splice schunk", schunk2 != NULL);
  app_rc = blosc2_schunk_append_buffer(schunk2, data_a, isize);
  CUTEST_ASSERT("Error appending to the splice schunk", app_rc == 1);
  app_rc = blosc2_schunk_append_buffer(schunk2, data_a, isize);
  CUTEST_ASSERT("Error appending to the splice schunk", app_rc == 2);

  bool needs_free;
  uint8_t* c0;
  int c0_cbytes = blosc2_schunk_get_chunk(schunk2, 0, &c0, &needs_free);
  CUTEST_ASSERT("Error getting chunk 0", c0_cbytes > 0);
  CUTEST_ASSERT("Unexpected chunk 0 allocation", !needs_free);
  uint8_t* c1;
  int c1_cbytes = blosc2_schunk_get_chunk(schunk2, 1, &c1, &needs_free);
  CUTEST_ASSERT("Error getting chunk 1", c1_cbytes > 0);
  CUTEST_ASSERT("Unexpected chunk 1 allocation", !needs_free);
  CUTEST_ASSERT("Identical content must compress to identical sizes",
                c0_cbytes == c1_cbytes);

  /* Stream record layout: 4-byte csize + neblock payload bytes + NONCE_LEN
     checksum bytes, right after the extended header and the bstarts array.
     neblock = blocksize / typesize = 1024. */
  int32_t rec_off = rd32le(c0 + BLOSC_EXTENDED_HEADER_LENGTH);
  const int32_t rec_len = 4 + 4096 / (int32_t)sizeof(int32_t) + NONCE_LEN;
  CUTEST_ASSERT("Spliced records must differ through the nonce binding",
                memcmp(c0 + rec_off, c1 + rec_off, (size_t)rec_len) != 0);

  uint8_t* spliced = malloc((size_t)c0_cbytes);
  memcpy(spliced, c0, (size_t)c0_cbytes);
  memcpy(spliced + rec_off, c1 + rec_off, (size_t)rec_len);
  int64_t spl_rc = blosc2_schunk_update_chunk(schunk2, 0, spliced, false);
  CUTEST_ASSERT("Error installing the spliced chunk", spl_rc == 2);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk2, 0, dest, isize);
  CUTEST_ASSERT("A hand-spliced stream must fail closed",
                dbytes == BLOSC2_ERROR_DATA);
  blosc2_schunk_free(schunk2);

  /* Single-bit tampering fails closed too, and the original can be restored
     by updating with a fresh copy of the untouched chunk. */
  blosc2_schunk* schunk3 = blosc2_schunk_new(&storage);
  CUTEST_ASSERT("Error creating the tamper schunk", schunk3 != NULL);
  app_rc = blosc2_schunk_append_buffer(schunk3, data_a, isize);
  CUTEST_ASSERT("Error appending to the tamper schunk", app_rc == 1);
  /* Copy the original chunk upfront: handing update_chunk a buffer with
     copy=false makes the schunk own it, and its previous chunk (the one
     get_chunk points at) is freed. */
  uint8_t* orig;
  int orig_cbytes = blosc2_schunk_get_chunk(schunk3, 0, &orig, &needs_free);
  CUTEST_ASSERT("Error getting the original chunk", orig_cbytes > 0);
  CUTEST_ASSERT("Unexpected original chunk allocation", !needs_free);
  uint8_t* orig_copy = malloc((size_t)orig_cbytes);
  memcpy(orig_copy, orig, (size_t)orig_cbytes);

  uint8_t* tampered = malloc((size_t)orig_cbytes);
  memcpy(tampered, orig_copy, (size_t)orig_cbytes);
  tampered[rd32le(tampered + BLOSC_EXTENDED_HEADER_LENGTH) + 4 + NONCE_LEN + 100] ^= 0x01;
  upd_rc = blosc2_schunk_update_chunk(schunk3, 0, tampered, false);
  CUTEST_ASSERT("Error installing the payload-tampered chunk", upd_rc == 1);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk3, 0, dest, isize);
  CUTEST_ASSERT("A payload-tampered stream must fail closed",
                dbytes == BLOSC2_ERROR_DATA);

  tampered = malloc((size_t)orig_cbytes);
  memcpy(tampered, orig_copy, (size_t)orig_cbytes);
  /* The stream record is [csize: 4][checksum: 8][payload]; flip a checksum
     byte (and not the csize field, which would trip a read error before the
     codec ever runs). */
  tampered[rd32le(tampered + BLOSC_EXTENDED_HEADER_LENGTH) + 4 + 2] ^= 0x01;
  upd_rc = blosc2_schunk_update_chunk(schunk3, 0, tampered, false);
  CUTEST_ASSERT("Error installing the checksum-tampered chunk", upd_rc == 1);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk3, 0, dest, isize);
  CUTEST_ASSERT("A checksum-tampered stream must fail closed",
                dbytes == BLOSC2_ERROR_DATA);

  uint8_t* restored = malloc((size_t)orig_cbytes);
  memcpy(restored, orig_copy, (size_t)orig_cbytes);
  upd_rc = blosc2_schunk_update_chunk(schunk3, 0, restored, false);
  CUTEST_ASSERT("Error restoring the original chunk", upd_rc == 1);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(schunk3, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the restored chunk", dbytes == isize);
  CUTEST_ASSERT("Restored data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);
  blosc2_schunk_free(schunk3);

  /* Schunkless contexts reach the codec with nchunk == -1 on both sides. */
  blosc2_context* cctx = blosc2_create_cctx(cparams);
  CUTEST_ASSERT("Error creating the schunkless compression context", cctx != NULL);
  uint8_t* cbuffer = malloc((size_t)isize + 1024);
  nonce_log_reset();
  int cbytes = blosc2_compress_ctx(cctx, data_a, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Error compressing without a schunk", cbytes > 0);
  CUTEST_ASSERT("Every stream must reach the nonce encoder without a schunk",
                nonce_nlog == 4 * 4 + 1);
  for (idx = 0; idx < nonce_nlog; idx++) {
    CUTEST_ASSERT("Schunkless compression must report nchunk -1",
                  nonce_log_nchunk[idx] == -1);
  }
  blosc2_free_ctx(cctx);

  nonce_log_reset();
  blosc2_context* dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the schunkless decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cbuffer, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing without a schunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);
  for (idx = 0; idx < nonce_nlog; idx++) {
    CUTEST_ASSERT("Schunkless decompression must report nchunk -1",
                  nonce_log_nchunk[idx] == -1);
  }
  blosc2_free_ctx(dctx);
  free(cbuffer);

  /* Threaded coherence: the nonce checksum embeds the coordinates, so
     byte-identical blocks between the serial and the nthreads=4 builds prove
     the threaded workers saw the same (nchunk, nblock, nstream) values. */
  blosc2_cparams tcparams = data->cparams;
  tcparams.compcode = NONCE_CODEC;
  tcparams.blocksize = 4096;
  tcparams.splitmode = BLOSC_NEVER_SPLIT;
  blosc2_context* sctx = blosc2_create_cctx(tcparams);
  CUTEST_ASSERT("Error creating the serial context", sctx != NULL);
  uint8_t* sbuf = malloc((size_t)isize + 1024);
  int scbytes = blosc2_compress_ctx(sctx, data_a, isize, sbuf, isize + 1024);
  CUTEST_ASSERT("Error compressing serially", scbytes > 0);
  blosc2_free_ctx(sctx);

  tcparams.nthreads = 4;
  nonce_log_enabled = false;
  blosc2_context* tctx = blosc2_create_cctx(tcparams);
  CUTEST_ASSERT("Error creating the threaded context", tctx != NULL);
  uint8_t* tbuf = malloc((size_t)isize + 1024);
  int tcbytes = blosc2_compress_ctx(tctx, data_a, isize, tbuf, isize + 1024);
  CUTEST_ASSERT("Error compressing with threads", tcbytes > 0);
  blosc2_free_ctx(tctx);

  /* The threaded path packs blocks into the chunk in completion order, so
     the physical layout may differ from the serial one (bstarts entries map
     blocks to their bytes, whichever order they landed in).  Compare block
     by block through the bstarts: identical bytes prove the threaded
     workers saw the same (nchunk, nblock, nstream) values as the serial
     loop, because the nonce checksums embed them. */
  CUTEST_ASSERT("Threaded compression must produce identical cbytes",
                tcbytes == scbytes);
  for (int b = 0; b < 5; b++) {
    int32_t s_off = rd32le(sbuf + BLOSC_EXTENDED_HEADER_LENGTH + 4 * b);
    int32_t t_off = rd32le(tbuf + BLOSC_EXTENDED_HEADER_LENGTH + 4 * b);
    int32_t bbytes = (b < 4) ? 4 + 4096 + NONCE_LEN
                             : 4 + (isize - 4 * 4096) + NONCE_LEN;
    CUTEST_ASSERT("Threaded blocks must be byte-identical to the serial ones",
                  memcmp(sbuf + s_off, tbuf + t_off, (size_t)bbytes) == 0);
  }

  blosc2_dparams tdparams = data->dparams;
  tdparams.nthreads = 4;
  blosc2_context* tdctx = blosc2_create_dctx(tdparams);
  CUTEST_ASSERT("Error creating the threaded decompression context", tdctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(tdctx, tbuf, tcbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing with threads", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);
  blosc2_free_ctx(tdctx);

  /* Threaded with split forced on: every stream of every block reaches the
     codec on a worker thread.  The checksum binds (nchunk, nblock, nstream),
     so a successful round-trip proves the threaded workers derived the same
     per-stream coordinates as the serial loop.  (This path needed the
     per-stream expansion scratch sizing fix in the compression workers.) */
  tcparams.splitmode = BLOSC_ALWAYS_SPLIT;
  blosc2_context* tsctx = blosc2_create_cctx(tcparams);
  CUTEST_ASSERT("Error creating the threaded split compression context", tsctx != NULL);
  cbytes = blosc2_compress_ctx(tsctx, data_a, isize, tbuf, isize + 1024);
  CUTEST_ASSERT("Error compressing threaded with split", cbytes > 0);
  blosc2_free_ctx(tsctx);
  blosc2_context* tsdctx = blosc2_create_dctx(tdparams);
  CUTEST_ASSERT("Error creating the threaded split decompression context", tsdctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(tsdctx, tbuf, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing the threaded split chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);
  blosc2_free_ctx(tsdctx);

  /* Shared-pool scratch coherence: a thread context sized by
     a non-expanding threaded job must be re-sized, not kept, when an
     expansion codec arrives with the same blocksize through the shared
     thread pool.  Before the ensure_thread_context_capacity keying fix this
     silently under-sized the per-stream scratch. */
  blosc2_cparams poolcp = data->cparams;
  poolcp.compcode = BLOSC_BLOSCLZ;
  poolcp.blocksize = 4096;
  poolcp.nthreads = 4;
  blosc2_context* poolctx = blosc2_create_cctx(poolcp);
  CUTEST_ASSERT("Error creating the pool-sizing context", poolctx != NULL);
  cbytes = blosc2_compress_ctx(poolctx, data_a, isize, tbuf, isize + 1024);
  CUTEST_ASSERT("Error on the non-expanding pool-sizing job", cbytes > 0);
  blosc2_free_ctx(poolctx);

  poolcp.compcode = NONCE_CODEC;
  poolcp.splitmode = BLOSC_ALWAYS_SPLIT;
  poolctx = blosc2_create_cctx(poolcp);
  CUTEST_ASSERT("Error creating the shared-pool expansion context", poolctx != NULL);
  cbytes = blosc2_compress_ctx(poolctx, data_a, isize, tbuf, isize + 1024);
  CUTEST_ASSERT("A shared-pool expansion job after a non-expanding one must work",
                cbytes > 0);
  blosc2_free_ctx(poolctx);
  blosc2_context* pooldctx = blosc2_create_dctx(tdparams);
  CUTEST_ASSERT("Error creating the pool scenario decompression context", pooldctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(pooldctx, tbuf, cbytes, dest, isize);
  CUTEST_ASSERT("Error decompressing the shared-pool expansion chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);
  blosc2_free_ctx(pooldctx);

  nonce_log_enabled = true;
  free(sbuf);
  free(tbuf);

  /* Policy record: schunkless contexts deliver nchunk = -1 as-is, and a
     codec that needs coordinates may refuse (there is deliberately no
     library-side refusal).  The refusal fails closed on both directions, and
     the same codec attached to a schunk works unchanged. */
  blosc2_codec creq = BLOSC2_CODEC_DEFAULTS;
  creq.compname = "coordreq";
  creq.version = 1;
  creq.compcode = COORDREQ_CODEC;
  creq.complib = COORDREQ_CODEC;
  creq.encoder2 = coordreq_encoder;
  creq.decoder2 = coordreq_decoder;
  creq.max_expansion = NONCE_LEN;
  rc = blosc2_register_codec(&creq);
  CUTEST_ASSERT("Error registering the coordinates-required codec",
                rc == BLOSC2_ERROR_SUCCESS);

  blosc2_cparams crparams = data->cparams;
  crparams.compcode = COORDREQ_CODEC;
  crparams.blocksize = 4096;
  blosc2_storage crstorage = {.cparams=&crparams, .dparams=&data->dparams};
  blosc2_schunk* crschunk = blosc2_schunk_new(&crstorage);
  CUTEST_ASSERT("Error creating the coordinates-required schunk", crschunk != NULL);
  app_rc = blosc2_schunk_append_buffer(crschunk, data_a, isize);
  CUTEST_ASSERT("A coordinates-required codec must work attached to a schunk",
                app_rc == 1);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(crschunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing with the coordinates-required codec",
                dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(data_a, dest, (size_t)isize) == 0);

  /* Schunkless compression is refused by the codec; the dispatch boundary
     surfaces the failure as BLOSC2_ERROR_DATA (see coordreq_guard). */
  blosc2_context* crcctx = blosc2_create_cctx(crparams);
  CUTEST_ASSERT("Error creating the schunkless coordinates-required context",
                crcctx != NULL);
  cbuffer = malloc((size_t)isize + 1024);
  coordreq_last_error = BLOSC2_ERROR_SUCCESS;
  cbytes = blosc2_compress_ctx(crcctx, data_a, isize, cbuffer, isize + 1024);
  CUTEST_ASSERT("Schunkless compression of a coordinates-required codec must fail closed",
                cbytes == BLOSC2_ERROR_DATA);
  CUTEST_ASSERT("The codec must have refused with BLOSC2_ERROR_CODEC_PARAM",
                coordreq_last_error == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(crcctx);

  /* Schunkless decompression of a chunk that was bound to index 0: the codec
     refuses before any checksum comparison. */
  uint8_t* cr_chunk;
  int cr_cbytes = blosc2_schunk_get_chunk(crschunk, 0, &cr_chunk, &needs_free);
  CUTEST_ASSERT("Error getting the coordinates-required chunk", cr_cbytes > 0);
  CUTEST_ASSERT("Unexpected chunk allocation", !needs_free);
  coordreq_last_error = BLOSC2_ERROR_SUCCESS;
  dctx = blosc2_create_dctx(data->dparams);
  CUTEST_ASSERT("Error creating the schunkless decompression context", dctx != NULL);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_decompress_ctx(dctx, cr_chunk, cr_cbytes, dest, isize);
  CUTEST_ASSERT("Schunkless decompression of a coordinates-required codec must fail closed",
                dbytes == BLOSC2_ERROR_DATA);
  CUTEST_ASSERT("The codec must have refused with BLOSC2_ERROR_CODEC_PARAM",
                coordreq_last_error == BLOSC2_ERROR_CODEC_PARAM);
  blosc2_free_ctx(dctx);
  free(cbuffer);
  blosc2_schunk_free(crschunk);

  /* Policy record: split + expansion stay legal because nstream keeps
     per-stream nonces well-defined; any dont_split restriction is a chaining
     policy matter, not something this plumbing decides.  A
     block whose streams all carry the same payload must still get a distinct
     binding per stream: with every byte of every item equal, the shuffle
     filter turns each block into typesize identical lane streams, and only
     nstream separates their nonces. */
  static int32_t dupdata[CHUNKSIZE];
  {
    uint32_t x = 0x9E3779B9u;
    for (int i = 0; i < CHUNKSIZE; i++) {
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      dupdata[i] = (int32_t)(0x01010101u * ((x >> 16) & 0xFFu));
    }
  }
  blosc2_schunk* dupschunk = blosc2_schunk_new(&storage);
  CUTEST_ASSERT("Error creating the identical-lanes schunk", dupschunk != NULL);
  app_rc = blosc2_schunk_append_buffer(dupschunk, dupdata, isize);
  CUTEST_ASSERT("Split + expansion must stay legal: append failed", app_rc == 1);

  uint8_t* dup_chunk;
  int dup_cbytes = blosc2_schunk_get_chunk(dupschunk, 0, &dup_chunk, &needs_free);
  CUTEST_ASSERT("Error getting the identical-lanes chunk", dup_cbytes > 0);
  CUTEST_ASSERT("Unexpected chunk allocation", !needs_free);
  int32_t dup_bstart = rd32le(dup_chunk + BLOSC_EXTENDED_HEADER_LENGTH);
  const int32_t dup_reclen = 4 + 4096 / (int32_t)sizeof(int32_t) + NONCE_LEN;
  /* Streams 0 and 1 of block 0 carry the same payload... */
  CUTEST_ASSERT("Identical lanes must produce identical stream payloads",
                memcmp(dup_chunk + dup_bstart + 4 + NONCE_LEN,
                       dup_chunk + dup_bstart + dup_reclen + 4 + NONCE_LEN,
                       (size_t)(4096 / (int32_t)sizeof(int32_t))) == 0);
  /* ...but a different nonce binding per stream. */
  CUTEST_ASSERT("nstream must distinguish the bindings of identical payloads",
                memcmp(dup_chunk + dup_bstart + 4,
                       dup_chunk + dup_bstart + dup_reclen + 4,
                       (size_t)NONCE_LEN) != 0);
  memset(dest, 0, (size_t)isize);
  dbytes = blosc2_schunk_decompress_chunk(dupschunk, 0, dest, isize);
  CUTEST_ASSERT("Error decompressing the identical-lanes chunk", dbytes == isize);
  CUTEST_ASSERT("Round-trip data mismatch", memcmp(dupdata, dest, (size_t)isize) == 0);
  blosc2_schunk_free(dupschunk);

  return BLOSC2_ERROR_SUCCESS;
}

CUTEST_TEST_TEARDOWN(nonce) {
  BLOSC_UNUSED_PARAM(data);
  blosc2_destroy();
}

int main() {
  CUTEST_TEST_RUN(nonce);
}
