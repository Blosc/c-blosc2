/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Tests for the persistence of the second-codec (chain) identity: the reserved
  "b2crypto" metalayer, the frame chain-active bit, and the open-time validation
  that keeps the bit, the frame version and the metalayer in agreement.

  No codec is registered at the encryption ids (the crypto milestone lands later),
  so these tests exercise metadata and frame paths only.  Compression with the
  reserved id attempts chained dispatch and fails at the codec lookup
  (BLOSC2_ERROR_CODEC_SUPPORT); a registered nonce-checksum stand-in at 170
  round-trips through raw contexts, where the read path resolves the outer codec
  from dparams.compcode2.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blosc-private.h"
#include "blosc2.h"
#include "frame.h"
#include "test_common.h"

int tests_run = 0;


/* Create a schunk with a given second codec (0 = no chain). */
static blosc2_schunk* new_schunk_with_chain(uint8_t compcode2) {
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode2 = compcode2;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;
  return blosc2_schunk_new(&storage);
}


/* Serialize a schunk into a freshly-allocated cframe buffer.
   Returns the length, or -1 on failure. */
static int64_t to_frame_buffer(blosc2_schunk *schunk, uint8_t **buf) {
  bool needs_free = false;
  int64_t len = blosc2_schunk_to_buffer(schunk, buf, &needs_free);
  if (len <= 0 || !needs_free) {
    return -1;
  }
  return len;
}


/* Locate the content bytes of the "b2crypto" metalayer inside a cframe, or -1.
   Layout (see get_meta_from_header in frame.c): the metalayer index stores
   [0xa0|nslen][name][0xd2 + int32 BE offset], and the content lives at
   [offset] as [0xc6][int32 BE content_len][content]. */
static int64_t find_crypto_content(const uint8_t *buf, int64_t len) {
  const char *name = BLOSC2_CRYPTO_METALAYER;
  size_t nlen = strlen(name);
  for (int64_t i = 0; i + (int64_t)nlen + 5 <= len; i++) {
    if (memcmp(buf + i, name, nlen) != 0) {
      continue;
    }
    const uint8_t *p = buf + i + (int64_t)nlen;
    if (*p != 0xd2) {
      return -1;
    }
    int32_t offset = ((int32_t)p[1] << 24) | ((int32_t)p[2] << 16) | ((int32_t)p[3] << 8) | (int32_t)p[4];
    if (offset < 0 || (int64_t)offset + 5 > len) {
      return -1;
    }
    if (buf[offset] != 0xc6) {
      return -1;
    }
    int32_t content_len = ((int32_t)buf[offset + 1] << 24) | ((int32_t)buf[offset + 2] << 16) |
                          ((int32_t)buf[offset + 3] << 8) | (int32_t)buf[offset + 4];
    if (content_len != BLOSC2_CRYPTO_METALAYER_MINLEN) {
      return -1;
    }
    return offset + 5;
  }
  return -1;
}


static char* test_create_rejects_non_encryption_compcode2(void) {
  /* A regular compressor id must not be accepted as the outer codec. */
  blosc2_schunk *s = new_schunk_with_chain(BLOSC_ZSTD);
  mu_assert("compcode2=BLOSC_ZSTD must fail schunk creation", s == NULL);
  /* 47 was the end of the draft encryption block; it is outside 128-159 now. */
  s = new_schunk_with_chain(47);
  mu_assert("compcode2=47 must fail schunk creation", s == NULL);
  /* User-registered range is also out of the reserved block. */
  s = new_schunk_with_chain(BLOSC2_USER_REGISTERED_CODECS_START);
  mu_assert("compcode2=BLOSC2_USER_REGISTERED_CODECS_START must fail schunk creation", s == NULL);
  return EXIT_SUCCESS;
}


static char* test_create_authors_metalayer(void) {
  blosc2_schunk *s = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", s != NULL);
  mu_assert("compcode2 not kept", s->compcode2 == BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("b2crypto metalayer missing", blosc2_meta_exists(s, BLOSC2_CRYPTO_METALAYER) >= 0);
  uint8_t *content = NULL;
  int32_t content_len = 0;
  mu_assert("blosc2_meta_get failed",
            blosc2_meta_get(s, BLOSC2_CRYPTO_METALAYER, &content, &content_len) >= 0);
  mu_assert("unexpected content length", content_len == BLOSC2_CRYPTO_METALAYER_MINLEN);
  mu_assert("unexpected content version", content[0] == BLOSC2_CRYPTO_METALAYER_VERSION);
  mu_assert("unexpected codec id", content[1] == BLOSC2_CODEC_CHACHA20_POLY1305);
  free(content);
  blosc2_schunk_free(s);
  return EXIT_SUCCESS;
}


static char* test_meta_api_refuses_reserved_name(void) {
  uint8_t junk[BLOSC2_CRYPTO_METALAYER_MINLEN] = {1, 2};

  /* On a chained schunk the metalayer exists; every write entry point must refuse it. */
  blosc2_schunk *s = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", s != NULL);
  mu_assert("meta_add must refuse the reserved name",
            blosc2_meta_add(s, BLOSC2_CRYPTO_METALAYER, junk, sizeof(junk)) == BLOSC2_ERROR_INVALID_PARAM);
  mu_assert("meta_update must refuse the reserved name",
            blosc2_meta_update(s, BLOSC2_CRYPTO_METALAYER, junk, sizeof(junk)) == BLOSC2_ERROR_INVALID_PARAM);
  mu_assert("vlmeta_add must refuse the reserved name",
            blosc2_vlmeta_add(s, BLOSC2_CRYPTO_METALAYER, junk, sizeof(junk), NULL) == BLOSC2_ERROR_INVALID_PARAM);
  mu_assert("vlmeta_update must refuse the reserved name",
            blosc2_vlmeta_update(s, BLOSC2_CRYPTO_METALAYER, junk, sizeof(junk), NULL) == BLOSC2_ERROR_INVALID_PARAM);
  mu_assert("vlmeta_delete must refuse the reserved name",
            blosc2_vlmeta_delete(s, BLOSC2_CRYPTO_METALAYER) == BLOSC2_ERROR_INVALID_PARAM);
  blosc2_schunk_free(s);

  /* The guard precedes the existence checks, so it also fires on chain-less schunks. */
  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *p = blosc2_schunk_new(&st);
  mu_assert("plain schunk creation failed", p != NULL);
  mu_assert("vlmeta_delete must refuse the reserved name even when absent",
            blosc2_vlmeta_delete(p, BLOSC2_CRYPTO_METALAYER) == BLOSC2_ERROR_INVALID_PARAM);
  blosc2_schunk_free(p);
  return EXIT_SUCCESS;
}


static char* test_copy_reauthors_metalayer(void) {
  blosc2_schunk *s = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", s != NULL);

  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *d = blosc2_schunk_copy(s, &storage);
  mu_assert("copy failed", d != NULL);
  mu_assert("copied compcode2 mismatch", d->compcode2 == BLOSC2_CODEC_CHACHA20_POLY1305);

  int count = 0;
  for (int i = 0; i < d->nmetalayers; i++) {
    if (strcmp(d->metalayers[i]->name, BLOSC2_CRYPTO_METALAYER) == 0) {
      count++;
    }
  }
  mu_assert("copied schunk must carry exactly one b2crypto metalayer", count == 1);

  uint8_t *content = NULL;
  int32_t content_len = 0;
  mu_assert("blosc2_meta_get on copy failed",
            blosc2_meta_get(d, BLOSC2_CRYPTO_METALAYER, &content, &content_len) >= 0);
  mu_assert("copied content version mismatch", content[0] == BLOSC2_CRYPTO_METALAYER_VERSION);
  mu_assert("copied codec id mismatch", content[1] == BLOSC2_CODEC_CHACHA20_POLY1305);
  free(content);

  blosc2_schunk_free(d);
  blosc2_schunk_free(s);
  return EXIT_SUCCESS;
}


static char* test_frame_roundtrip(void) {
  /* Plain frame: no chain after open. */
  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *plain = blosc2_schunk_new(&st);
  mu_assert("plain schunk creation failed", plain != NULL);
  uint8_t *buf = NULL;
  int64_t len = to_frame_buffer(plain, &buf);
  mu_assert("to_buffer (plain) failed", len > 0);
  mu_assert("plain frame must be pre-v4", (buf[FRAME_FLAGS] & 0x0fu) < BLOSC2_VERSION_FRAME_FORMAT_FLAGS);
  mu_assert("plain frame must not set the chain bit", !(buf[FRAME_OTHER_FLAGS2] & FRAME_USE_CRYPTO));
  blosc2_schunk *opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("open (plain) failed", opened != NULL);
  mu_assert("plain frame must open chain-less", opened->compcode2 == 0);
  mu_assert("plain frame must not carry b2crypto",
            blosc2_meta_exists(opened, BLOSC2_CRYPTO_METALAYER) < 0);
  blosc2_schunk_free(opened);
  free(buf);
  blosc2_schunk_free(plain);

  /* Chained frame: the chain identity must survive the round trip even though
     no codec is registered at the encryption id yet. */
  blosc2_schunk *chained = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", chained != NULL);
  len = to_frame_buffer(chained, &buf);
  mu_assert("to_buffer (chained) failed", len > 0);
  mu_assert("chained frame must be v4",
            (buf[FRAME_FLAGS] & 0x0fu) == BLOSC2_VERSION_FRAME_FORMAT_FLAGS);
  mu_assert("chained frame must set the chain bit", (buf[FRAME_OTHER_FLAGS2] & FRAME_USE_CRYPTO) != 0);
  mu_assert("chained frame must carry b2crypto", find_crypto_content(buf, len) >= 0);
  opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("open (chained) failed", opened != NULL);
  mu_assert("chain dropped on open", opened->compcode2 == BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("b2crypto missing after open", blosc2_meta_exists(opened, BLOSC2_CRYPTO_METALAYER) >= 0);
  blosc2_schunk_free(opened);
  free(buf);
  blosc2_schunk_free(chained);
  return EXIT_SUCCESS;
}


static char* test_file_roundtrip(void) {
  /* The chain identity must survive a round trip through an on-disk contiguous
     frame: the metalayer is read back through the file I/O path. */
  char *urlpath = "test_chain_metalayer.b2frame";
  remove(urlpath);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.contiguous = true;
  storage.urlpath = urlpath;
  storage.cparams = &cparams;
  blosc2_schunk *chained = blosc2_schunk_new(&storage);
  mu_assert("chained schunk creation (file) failed", chained != NULL);
  blosc2_schunk_free(chained);

  blosc2_schunk *opened = blosc2_schunk_open(urlpath);
  mu_assert("open (contiguous file) failed", opened != NULL);
  mu_assert("chain dropped on open (contiguous file)",
            opened->compcode2 == BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("b2crypto missing after open (contiguous file)",
            blosc2_meta_exists(opened, BLOSC2_CRYPTO_METALAYER) >= 0);
  blosc2_schunk_free(opened);
  remove(urlpath);
  return EXIT_SUCCESS;
}


static char* test_sframe_roundtrip(void) {
  /* Same through a sparse (directory) frame: the metalayer lives in the index file. */
  char *urlpath = "test_chain_metalayer_dir.b2frame";
  blosc2_remove_dir(urlpath);

  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.contiguous = false;
  storage.urlpath = urlpath;
  storage.cparams = &cparams;
  blosc2_schunk *chained = blosc2_schunk_new(&storage);
  mu_assert("chained schunk creation (sframe) failed", chained != NULL);
  blosc2_schunk_free(chained);

  blosc2_schunk *opened = blosc2_schunk_open(urlpath);
  mu_assert("open (sframe) failed", opened != NULL);
  mu_assert("chain dropped on open (sframe)", opened->compcode2 == BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("b2crypto missing after open (sframe)",
            blosc2_meta_exists(opened, BLOSC2_CRYPTO_METALAYER) >= 0);
  blosc2_schunk_free(opened);
  blosc2_remove_dir(urlpath);
  return EXIT_SUCCESS;
}


static char* test_open_rejects_pre_v4_frame_with_crypto_bit(void) {
  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *plain = blosc2_schunk_new(&st);
  mu_assert("plain schunk creation failed", plain != NULL);
  uint8_t *buf = NULL;
  int64_t len = to_frame_buffer(plain, &buf);
  mu_assert("to_buffer failed", len > 0);
  mu_assert("plain frame must be pre-v4", (buf[FRAME_FLAGS] & 0x0fu) < BLOSC2_VERSION_FRAME_FORMAT_FLAGS);

  buf[FRAME_OTHER_FLAGS2] |= FRAME_USE_CRYPTO;
  blosc2_schunk *opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("pre-v4 frame with the chain bit must not open", opened == NULL);

  free(buf);
  blosc2_schunk_free(plain);
  return EXIT_SUCCESS;
}


static char* test_open_rejects_v4_frame_without_chain_bit(void) {
  blosc2_schunk *chained = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", chained != NULL);
  uint8_t *buf = NULL;
  int64_t len = to_frame_buffer(chained, &buf);
  mu_assert("to_buffer failed", len > 0);
  mu_assert("chained frame must carry b2crypto", find_crypto_content(buf, len) >= 0);

  buf[FRAME_OTHER_FLAGS2] &= (uint8_t)~FRAME_USE_CRYPTO;
  blosc2_schunk *opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("v4 frame with b2crypto but without the chain bit must not open", opened == NULL);

  free(buf);
  blosc2_schunk_free(chained);
  return EXIT_SUCCESS;
}


static char* test_open_rejects_v4_frame_without_metalayer(void) {
  /* A plain frame has an empty metalayer section; claim v4 + chain via the header. */
  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *plain = blosc2_schunk_new(&st);
  mu_assert("plain schunk creation failed", plain != NULL);
  uint8_t *buf = NULL;
  int64_t len = to_frame_buffer(plain, &buf);
  mu_assert("to_buffer failed", len > 0);
  mu_assert("plain frame must be pre-v4", (buf[FRAME_FLAGS] & 0x0fu) < BLOSC2_VERSION_FRAME_FORMAT_FLAGS);

  buf[FRAME_FLAGS] = (uint8_t)((buf[FRAME_FLAGS] & (uint8_t)~0x0fu) | BLOSC2_VERSION_FRAME_FORMAT_FLAGS);
  buf[FRAME_OTHER_FLAGS2] |= FRAME_USE_CRYPTO;
  blosc2_schunk *opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("v4 frame with the chain bit but no b2crypto must not open", opened == NULL);

  free(buf);
  blosc2_schunk_free(plain);
  return EXIT_SUCCESS;
}


static char* test_open_rejects_unknown_other_flags2_bits(void) {
  /* other_flags2 is the dispatch byte for optional features: bits the library does
     not implement must be rejected, on any frame version that defines the byte. */
  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *plain = blosc2_schunk_new(&st);
  mu_assert("plain schunk creation failed", plain != NULL);
  uint8_t *buf = NULL;
  int64_t len = to_frame_buffer(plain, &buf);
  mu_assert("to_buffer failed", len > 0);
  mu_assert("plain frame must be v2", (buf[FRAME_FLAGS] & 0x0fu) == BLOSC2_VERSION_FRAME_FORMAT_RC1);

  /* A v2 frame with an unknown bit must not open. */
  buf[FRAME_OTHER_FLAGS2] |= 0x4;
  blosc2_schunk *opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("v2 frame with unknown other_flags2 bits must not open", opened == NULL);

  /* Same for a v3 frame. */
  buf[FRAME_FLAGS] = (uint8_t)((buf[FRAME_FLAGS] & (uint8_t)~0x0fu) | BLOSC2_VERSION_FRAME_FORMAT_VL_BLOCKS);
  opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("v3 frame with unknown other_flags2 bits must not open", opened == NULL);

  free(buf);
  blosc2_schunk_free(plain);

  /* Same for a v4 (chained) frame. */
  blosc2_schunk *chained = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", chained != NULL);
  len = to_frame_buffer(chained, &buf);
  mu_assert("to_buffer failed", len > 0);
  mu_assert("chained frame must be v4",
            (buf[FRAME_FLAGS] & 0x0fu) == BLOSC2_VERSION_FRAME_FORMAT_FLAGS);

  buf[FRAME_OTHER_FLAGS2] |= 0x4;
  opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("v4 frame with unknown other_flags2 bits must not open", opened == NULL);

  free(buf);
  blosc2_schunk_free(chained);
  return EXIT_SUCCESS;
}


static char* test_open_rejects_malformed_metalayer(void) {
  blosc2_schunk *chained = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", chained != NULL);
  uint8_t *buf = NULL;
  int64_t len = to_frame_buffer(chained, &buf);
  mu_assert("to_buffer failed", len > 0);
  int64_t off = find_crypto_content(buf, len);
  mu_assert("b2crypto content not found", off >= 0);
  mu_assert("unexpected content version", buf[off] == BLOSC2_CRYPTO_METALAYER_VERSION);
  mu_assert("unexpected codec id", buf[off + 1] == BLOSC2_CODEC_CHACHA20_POLY1305);

  /* Wrong content version. */
  buf[off] = 2;
  blosc2_schunk *opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("wrong content version must not open", opened == NULL);

  /* Content version ok, but the codec id is not an encryption id. */
  buf[off] = BLOSC2_CRYPTO_METALAYER_VERSION;
  buf[off + 1] = BLOSC_ZSTD;
  opened = blosc2_schunk_from_buffer(buf, len, true);
  mu_assert("non-encryption codec id must not open", opened == NULL);

  free(buf);
  blosc2_schunk_free(chained);
  return EXIT_SUCCESS;
}


static char* test_decompress_with_chain_fails_closed(void) {
  /* Agreement rule: a PLAIN chunk attached to a chained schunk must fail closed
     (the chunk has no chained bit, but the schunk claims an outer codec).  Build a
     plain chunk and attach it to a chained schunk via append_chunk (no compression
     involved), then decode through both. */
  uint8_t data[256];
  memset(data, 1, sizeof(data));

  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *plain = blosc2_schunk_new(&st);
  mu_assert("plain schunk creation failed", plain != NULL);
  mu_assert("append failed", blosc2_schunk_append_buffer(plain, data, sizeof(data)) == 1);
  uint8_t *chunk = NULL;
  bool needs_free = false;
  int cbytes = blosc2_schunk_get_chunk(plain, 0, &chunk, &needs_free);
  mu_assert("get_chunk failed", cbytes > 0);

  blosc2_schunk *chained = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", chained != NULL);
  mu_assert("append_chunk failed", blosc2_schunk_append_chunk(chained, chunk, true) == 1);

  /* Through the chained schunk: refused. */
  uint8_t dest[256];
  int rc = blosc2_schunk_decompress_chunk(chained, 0, dest, sizeof(dest));
  mu_assert("decode through a chained schunk must fail closed", rc == BLOSC2_ERROR_CODEC_PARAM);

  /* Through the plain schunk: fine, content intact. */
  rc = blosc2_schunk_decompress_chunk(plain, 0, dest, sizeof(dest));
  mu_assert("decode through the plain schunk failed", rc == (int)sizeof(data));
  mu_assert("content mismatch", memcmp(dest, data, sizeof(data)) == 0);

  /* Raw context route (no schunk): no predicate by design, decodes fine. */
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  blosc2_context *dctx = blosc2_create_dctx(dparams);
  mu_assert("dctx creation failed", dctx != NULL);
  rc = blosc2_decompress_ctx(dctx, chunk, cbytes, dest, sizeof(dest));
  mu_assert("raw-context decode failed", rc == (int)sizeof(data));
  blosc2_free_ctx(dctx);

  if (needs_free) {
    free(chunk);
  }
  blosc2_schunk_free(chained);
  blosc2_schunk_free(plain);
  return EXIT_SUCCESS;
}


/* Minimal checksum stand-in for the (still unregistered) core encryption codec:
   8 bytes per call (checksum only), so a chained write has something real to
   dispatch.  Registered at 170, outside the reserved 128-159 block.  Implements
   the extended callbacks: the chained dispatch requires them and never falls
   back to the legacy ones. */
#define METALAYER_CHAIN_CODEC 170

static uint32_t metalayer_checksum(const uint8_t* p, int32_t len) {
  uint32_t h = 2166136261u;
  for (int32_t i = 0; i < len; i++) {
    h ^= p[i];
    h *= 16777619u;
  }
  return h;
}

static int metalayer_chain_encoder2(blosc2_codec_params* params) {
  if (params->output_len < params->input_len + 8) {
    return 0;
  }
  uint32_t sum = metalayer_checksum(params->input, params->input_len);
  memcpy(params->output, &sum, sizeof(sum));
  memcpy(params->output + 4, params->input, (size_t)params->input_len);
  return params->input_len + 8;
}

static int metalayer_chain_decoder2(blosc2_codec_params* params) {
  if (params->input_len < 8) {
    return BLOSC2_ERROR_DATA;
  }
  uint32_t sum;
  memcpy(&sum, params->input, sizeof(sum));
  if (sum != metalayer_checksum(params->input + 4, params->input_len - 8)) {
    return BLOSC2_ERROR_DATA;
  }
  int32_t inner_len = params->input_len - 8;
  if (params->output_len < inner_len) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  memcpy(params->output, params->input + 4, (size_t)inner_len);
  return inner_len;
}

static char* test_compress_with_chain_dispatches(void) {
  /* Chained dispatch now exists: compressing with the reserved id attempts it and
     fails at the codec lookup (BLOSC2_ERROR_CODEC_SUPPORT), never silently dropping
     the chain.  With a registered stand-in, the raw route round-trips. */
  uint8_t data[256];
  memset(data, 1, sizeof(data));

  /* Schunk level: append is the user-visible path. */
  blosc2_schunk *s = new_schunk_with_chain(BLOSC2_CODEC_CHACHA20_POLY1305);
  mu_assert("chained schunk creation failed", s != NULL);
  int64_t rc = blosc2_schunk_append_buffer(s, data, sizeof(data));
  mu_assert("append with an unregistered chain must fail at dispatch",
            rc == BLOSC2_ERROR_CODEC_SUPPORT);
  mu_assert("a failed append must not write a chunk", s->nchunks == 0);
  blosc2_schunk_free(s);

  /* Context level: same failure through the raw compression route. */
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode2 = BLOSC2_CODEC_CHACHA20_POLY1305;
  blosc2_context *cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation with compcode2 failed", cctx != NULL);
  uint8_t dest[512];
  int cbytes = blosc2_compress_ctx(cctx, data, sizeof(data), dest, sizeof(dest));
  mu_assert("compress_ctx with an unregistered chain must fail at dispatch",
            cbytes == BLOSC2_ERROR_CODEC_SUPPORT);
  blosc2_free_ctx(cctx);

  /* With the stand-in registered, the same write succeeds and the read path
     resolves the outer codec from dparams.compcode2. */
  blosc2_codec standin = BLOSC2_CODEC_DEFAULTS;
  standin.compcode = METALAYER_CHAIN_CODEC;
  standin.compname = "metalayer_chain";
  standin.version = 1;
  standin.complib = METALAYER_CHAIN_CODEC;
  standin.encoder2 = metalayer_chain_encoder2;
  standin.decoder2 = metalayer_chain_decoder2;
  standin.max_expansion = 8;
  mu_assert("stand-in registration failed",
            blosc2_register_codec(&standin) == BLOSC2_ERROR_SUCCESS);

  cparams.compcode2 = METALAYER_CHAIN_CODEC;
  cctx = blosc2_create_cctx(cparams);
  mu_assert("cctx creation with the stand-in failed", cctx != NULL);
  cbytes = blosc2_compress_ctx(cctx, data, sizeof(data), dest, sizeof(dest));
  mu_assert("compress_ctx with a registered chain failed", cbytes > 0);
  blosc2_free_ctx(cctx);

  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  dparams.compcode2 = METALAYER_CHAIN_CODEC;
  blosc2_context *dctx = blosc2_create_dctx(dparams);
  mu_assert("dctx creation failed", dctx != NULL);
  uint8_t decoded[256];
  rc = blosc2_decompress_ctx(dctx, dest, cbytes, decoded, sizeof(decoded));
  mu_assert("chained round-trip failed", rc == (int)sizeof(data));
  mu_assert("chained round-trip data mismatch", memcmp(decoded, data, sizeof(data)) == 0);
  blosc2_free_ctx(dctx);
  return EXIT_SUCCESS;
}


static char* test_register_rejects_reserved_block(void) {
  /* The 128-159 block is reserved for the core encryption codecs: the generic
     registration paths must refuse it, while neighboring ids stay registerable. */
  blosc2_codec codec = BLOSC2_CODEC_DEFAULTS;

  codec.compcode = BLOSC2_CODEC_CHACHA20_POLY1305;
  codec.compname = "fake_aead_first";
  mu_assert("register_codec_private must reject the first reserved id",
            register_codec_private(&codec) == BLOSC2_ERROR_CODEC_PARAM);

  codec.compcode = BLOSC2_CODEC_ENCRYPTION_LAST;
  codec.compname = "fake_aead_last";
  mu_assert("register_codec_private must reject the last reserved id",
            register_codec_private(&codec) == BLOSC2_ERROR_CODEC_PARAM);

  codec.compcode = BLOSC2_CODEC_CHACHA20_POLY1305 - 1;
  codec.compname = "fake_codec_below_block";
  mu_assert("the id just below the block must stay registerable",
            register_codec_private(&codec) >= 0);

  codec.compcode = BLOSC2_USER_REGISTERED_CODECS_START;
  codec.compname = "fake_codec_user_range";
  mu_assert("the public API must keep accepting the user range",
            blosc2_register_codec(&codec) == BLOSC2_ERROR_SUCCESS);
  return EXIT_SUCCESS;
}


static char* all_tests(void) {
  mu_run_test(test_create_rejects_non_encryption_compcode2);
  mu_run_test(test_create_authors_metalayer);
  mu_run_test(test_meta_api_refuses_reserved_name);
  mu_run_test(test_copy_reauthors_metalayer);
  mu_run_test(test_frame_roundtrip);
  mu_run_test(test_file_roundtrip);
  mu_run_test(test_sframe_roundtrip);
  mu_run_test(test_open_rejects_pre_v4_frame_with_crypto_bit);
  mu_run_test(test_open_rejects_v4_frame_without_chain_bit);
  mu_run_test(test_open_rejects_v4_frame_without_metalayer);
  mu_run_test(test_open_rejects_unknown_other_flags2_bits);
  mu_run_test(test_open_rejects_malformed_metalayer);
  mu_run_test(test_decompress_with_chain_fails_closed);
  mu_run_test(test_compress_with_chain_dispatches);
  mu_run_test(test_register_rejects_reserved_block);
  return EXIT_SUCCESS;
}


int main(void) {
  char *result;

  blosc2_init();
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
