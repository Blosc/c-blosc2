#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <blosc2.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FUZZ_EXPANSION_CODEC 160
#define FUZZ_EXPANSION_NBYTES 16
#define FUZZ_EXPANSION_TAG 0xAB
#define FUZZ_MAX_DEST (64 * 1024 * 1024)

static int fuzz_exp_encoder(const uint8_t* input, int32_t input_len,
                            uint8_t* output, int32_t output_len,
                            uint8_t meta,
                            blosc2_cparams* cparams, const void* chunk) {
  (void)meta;
  (void)cparams;
  (void)chunk;
  if (output_len < input_len + FUZZ_EXPANSION_NBYTES) {
    return 0;
  }
  memcpy(output, input, (size_t)input_len);
  memset(output + input_len, FUZZ_EXPANSION_TAG, FUZZ_EXPANSION_NBYTES);
  return input_len + FUZZ_EXPANSION_NBYTES;
}

/* An expanding codec (like an AEAD one would be): appends a tag to its
   input.  The decoder must stay strict so that arbitrary fuzzed bytes are
   rejected with an error, never read or written out of bounds. */
static int fuzz_exp_run(const uint8_t* input, int32_t input_len,
                        uint8_t* output, int32_t output_len) {
  if (input_len != output_len + FUZZ_EXPANSION_NBYTES) {
    return BLOSC2_ERROR_DATA;
  }
  for (int i = 0; i < FUZZ_EXPANSION_NBYTES; i++) {
    if (input[output_len + i] != FUZZ_EXPANSION_TAG) {
      return BLOSC2_ERROR_DATA;
    }
  }
  memcpy(output, input, (size_t)output_len);
  return output_len;
}

/* Extended callbacks too, so the codec qualifies for the wrapped (outer)
   slot; coordinates and AAD are ignored here (the tag check above is the
   strictness under test). */
static int fuzz_exp_encoder2(blosc2_codec_params* params) {
  if (params->output_len < params->input_len + FUZZ_EXPANSION_NBYTES) {
    return 0;
  }
  memcpy(params->output, params->input, (size_t)params->input_len);
  memset(params->output + params->input_len, FUZZ_EXPANSION_TAG, FUZZ_EXPANSION_NBYTES);
  return params->input_len + FUZZ_EXPANSION_NBYTES;
}

static int fuzz_exp_decoder2(blosc2_codec_params* params) {
  (void)params->aad;
  (void)params->aad_len;
  return fuzz_exp_run(params->input, params->input_len, params->output, params->output_len);
}

static int fuzz_exp_decoder(const uint8_t* input, int32_t input_len,
                            uint8_t* output, int32_t output_len,
                            uint8_t meta,
                            blosc2_dparams* dparams, const void* chunk) {
  (void)meta;
  (void)dparams;
  (void)chunk;
  return fuzz_exp_run(input, input_len, output, output_len);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  static int codec_registered = 0;
  int32_t nbytes = 0, cbytes = 0, blocksize = 0;
  uint8_t *chunk = NULL;
  void *output = NULL;

  if (size < BLOSC_EXTENDED_HEADER_LENGTH) {
    return 0;
  }

  blosc2_init();
  blosc2_set_nthreads(1);

  /* Registrations survive blosc2_init()/blosc2_destroy() cycles. */
  if (!codec_registered) {
    blosc2_codec expcodec = BLOSC2_CODEC_DEFAULTS;
    expcodec.compname = "fuzz-expander";
    expcodec.version = 1;
    expcodec.compcode = FUZZ_EXPANSION_CODEC;
    expcodec.complib = FUZZ_EXPANSION_CODEC;
    expcodec.encoder = fuzz_exp_encoder;
    expcodec.decoder = fuzz_exp_decoder;
    expcodec.encoder2 = fuzz_exp_encoder2;
    expcodec.decoder2 = fuzz_exp_decoder2;
    expcodec.max_expansion = FUZZ_EXPANSION_NBYTES;
    blosc2_register_codec(&expcodec);
    codec_registered = 1;
  }

  /* Attribute the chunk to the expansion codec so that the bypass encodings
     (run tokens, raw streams, special values, memcpy'ed payloads) hit the
     reader-side refusals instead of the regular codec paths.  Header bytes:
     2 = flags (compformat in bits 5-7), 22 = udcompcode (extended header). */
  chunk = malloc(size);
  if (chunk == NULL) {
    blosc2_destroy();
    return 0;
  }
  memcpy(chunk, data, size);
  chunk[2] = (uint8_t)((chunk[2] & 0x1F) | (BLOSC_UDCODEC_FORMAT << 5));
  chunk[22] = FUZZ_EXPANSION_CODEC;

  blosc2_cbuffer_sizes(chunk, &nbytes, &cbytes, &blocksize);
  if (nbytes <= 0 || nbytes > FUZZ_MAX_DEST) {
    free(chunk);
    blosc2_destroy();
    return 0;
  }

  output = malloc((size_t)nbytes);
  if (output != NULL) {
    /* Whatever the chunk contains (valid, corrupt or forged), this must
       return cleanly: either data or a negative error, never a crash. */
    blosc2_decompress(chunk, (int32_t)size, output, nbytes);
    free(output);
  }

  /* Partial reads go through the same header checks. */
  {
    void *slice = malloc(4 * 1024);
    if (slice != NULL) {
      blosc2_getitem(chunk, (int32_t)size, 0, 4, slice, 4 * 1024);
      free(slice);
    }
  }

  /* Wrapped VL-block variant: coerce the header so the chunk enters the
     wrapped (outer-codec) decode paths with both flags2 bits set - version 7,
     VL-block bstarts table, per-block cleartext size fields fed as AAD, and
     arbitrary (likely malformed) region tables.  Whatever the bytes contain,
     this must return cleanly: data or a negative error, never a crash. */
  {
    blosc2_dparams wdparams = BLOSC2_DPARAMS_DEFAULTS;
    wdparams.compcode2 = FUZZ_EXPANSION_CODEC;
    blosc2_context* wdctx = blosc2_create_dctx(wdparams);
    if (wdctx != NULL) {
      chunk[BLOSC2_CHUNK_VERSION] = BLOSC2_VERSION_FORMAT_FLAGS;
      chunk[BLOSC2_CHUNK_BLOSC2_FLAGS2] |= BLOSC2_VL_BLOCKS | BLOSC2_WRAPPED;
      /* keep the VL-block count small so the bstarts table stays in-bounds
         for any input size; the rest of the header stays fuzzed */
      chunk[BLOSC2_CHUNK_BLOCKSIZE] = (uint8_t)((data[0] % 4) + 1);  // nblocks for VL chunks
      chunk[BLOSC2_CHUNK_BLOCKSIZE + 1] = 0;
      chunk[BLOSC2_CHUNK_BLOCKSIZE + 2] = 0;
      chunk[BLOSC2_CHUNK_BLOCKSIZE + 3] = 0;
      if (output != NULL) {
        blosc2_decompress_ctx(wdctx, chunk, (int32_t)size, output, nbytes);
      }
      blosc2_free_ctx(wdctx);
    }
  }

  free(chunk);
  blosc2_destroy();
  return 0;
}

#ifdef __cplusplus
}
#endif
