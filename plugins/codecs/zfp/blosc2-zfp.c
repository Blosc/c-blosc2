/*
  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)
*/

#include "zfp.h"
#include "blosc2-zfp.h"
#include "../plugins/codecs/zfp/zfp-private.h"
#include "context.h"
#include "blosc2.h"
#include "b2nd.h"

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>


/*
 * Validate the b2nd geometry obtained from the (untrusted) "b2nd" metalayer
 * before it is used to drive zfp_decompress(), which writes
 * blockshape[0]*...*blockshape[ndim-1]*typesize bytes into `output`.
 *
 * The decompressors receive the real output-buffer capacity in `output_len`
 * (the block size `neblock` from the chunk header), but `blockshape` comes
 * from the metalayer, a separate attacker-controlled field of a crafted frame.
 * Without these checks a chunk whose blockshape is larger than its block buffer
 * makes zfp_decompress write far past `output`, a heap buffer overflow.
 * This mirrors the guard the NDLZ codec gained after CVE-2024-3204
 * (plugins/codecs/ndlz/ndlz4x4.c: "blockshape is bigger than the output buffer").
 *
 * Returns BLOSC2_ERROR_SUCCESS when the decompressed size is known to fit.
 */
static int zfp_check_output_size(int deserialize_rc, int8_t ndim,
                                 const int32_t *blockshape,
                                 int32_t typesize, int32_t output_len) {
  if (deserialize_rc < 0) {
    BLOSC_TRACE_ERROR("Cannot deserialize b2nd meta info");
    return BLOSC2_ERROR_FAILURE;
  }
  if (ndim <= 0 || ndim > ZFP_MAX_DIM) {
    BLOSC_TRACE_ERROR("ndim %d is out of range for ZFP", ndim);
    return BLOSC2_ERROR_FAILURE;
  }
  if (typesize <= 0) {
    BLOSC_TRACE_ERROR("Invalid typesize %d", typesize);
    return BLOSC2_ERROR_FAILURE;
  }
  if (output_len < 0) {
    BLOSC_TRACE_ERROR("Negative output length");
    return BLOSC2_ERROR_FAILURE;
  }
  /* Compute prod(blockshape) * typesize and compare against output_len without
   * ever overflowing int64_t: keep nbytes bounded by `cap` at every step, so a
   * crafted (large) blockshape cannot wrap the product past the guard. */
  const int64_t cap = (int64_t) output_len;
  int64_t nbytes = (int64_t) typesize;
  for (int i = 0; i < ndim; i++) {
    int32_t dim = blockshape[i];
    if (dim <= 0) {
      /* A zero or negative block dimension is malformed input; reject it rather
       * than letting a 0 dim slip past the size guard and into zfp_field_*. */
      BLOSC_TRACE_ERROR("Invalid blockshape dimension %d", dim);
      return BLOSC2_ERROR_FAILURE;
    }
    if (nbytes > cap / dim) {
      BLOSC_TRACE_ERROR("Decompressed block size exceeds the output buffer (%d bytes)", output_len);
      return BLOSC2_ERROR_FAILURE;
    }
    nbytes *= dim;
  }
  if (nbytes > cap) {
    BLOSC_TRACE_ERROR("Decompressed size (%lld bytes) is bigger than the output buffer (%d bytes)",
                      (long long) nbytes, output_len);
    return BLOSC2_ERROR_FAILURE;
  }
  return BLOSC2_ERROR_SUCCESS;
}

static int zfp_check_input_block_size(int8_t ndim, const int32_t *blockshape,
                                      int32_t typesize, int32_t input_len) {
  if (typesize <= 0 || input_len < 0) {
    return 0;
  }
  const int64_t cap = (int64_t) input_len;
  int64_t block_nbytes = (int64_t) typesize;
  for (int i = 0; i < ndim; i++) {
    int32_t dim = blockshape[i];
    if (dim <= 0 || block_nbytes > cap / dim) {
      return 0;
    }
    block_nbytes *= dim;
  }
  return block_nbytes == cap;
}

/* Allocate a word-aligned, zero-padded input buffer sized to zfp_stream_maximum_size()
 * and open a bitstream on it to guard against zfp's unbounded word reads. */
static int zfp_open_padded_stream(const uint8_t *input, int32_t input_len,
                                  zfp_stream *zfp, const zfp_field *field,
                                  bitstream **stream_out, uint8_t **padded_buf_out) {
  *stream_out = NULL;
  *padded_buf_out = NULL;

  if (input_len < 0) {
    BLOSC_TRACE_ERROR("ZFP: invalid negative input length %d", input_len);
    return BLOSC2_ERROR_FAILURE;
  }

  /* zfp's bitstream reader fetches whole stream words (up to 64 bits) with no
   * bounds checking (see stream_read_word() in zfp's bitstream.inl: "buffer
   * overruns are not caught"), so the decoder can touch bytes past the
   * validated input_len whenever the consumed bit count is not a whole
   * number of words (fixed-rate), or is data-dependent (fixed-accuracy /
   * fixed-precision).  Decompress from a zero-padded copy sized to
   * zfp_stream_maximum_size() -- zfp's own word-rounded upper bound for
   * this stream configuration -- so those reads stay inside the
   * allocation.  This cannot reject legitimate streams: it only widens
   * the buffer the decoder sees. */
  size_t zfp_maxin = zfp_stream_maximum_size(zfp, field);
  if (zfp_maxin == 0) {
    BLOSC_TRACE_ERROR("ZFP: cannot determine maximum bitstream size");
    return BLOSC2_ERROR_FAILURE;
  }
  size_t padded_len = zfp_maxin;
  if (padded_len < (size_t) input_len) {
    padded_len = (size_t) input_len;
  }
  if (padded_len > SIZE_MAX - (sizeof(uint64_t) - 1)) {
    BLOSC_TRACE_ERROR("ZFP: padded input buffer size overflow");
    return BLOSC2_ERROR_FAILURE;
  }
  /* round up to whole 64-bit words */
  padded_len = (padded_len + sizeof(uint64_t) - 1) & ~(sizeof(uint64_t) - 1);
  uint8_t *padded_input = malloc(padded_len);
  if (padded_input == NULL) {
    BLOSC_TRACE_ERROR("ZFP: cannot allocate padded input buffer (%zu bytes)", padded_len);
    return BLOSC2_ERROR_FAILURE;
  }
  memcpy(padded_input, input, (size_t) input_len);
  memset(padded_input + input_len, 0, padded_len - (size_t) input_len);
  bitstream *stream = stream_open(padded_input, padded_len);
  if (stream == NULL) {
    BLOSC_TRACE_ERROR("ZFP: cannot open padded bitstream");
    free(padded_input);
    return BLOSC2_ERROR_FAILURE;
  }
  zfp_stream_set_bit_stream(zfp, stream);
  zfp_stream_rewind(zfp);

  *stream_out = stream;
  *padded_buf_out = padded_input;
  return BLOSC2_ERROR_SUCCESS;
}

static void zfp_close_padded_stream(bitstream *stream, uint8_t *padded_buf) {
  if (stream != NULL) {
    stream_close(stream);
  }
  free(padded_buf);
}



int zfp_acc_compress(const uint8_t *input, int32_t input_len, uint8_t *output,
                     int32_t output_len, uint8_t meta, blosc2_cparams *cparams, const void *chunk) {
  BLOSC_UNUSED_PARAM(chunk);
  ZFP_ERROR_NULL(input);
  ZFP_ERROR_NULL(output);
  ZFP_ERROR_NULL(cparams);
  ZFP_ERROR_NULL(cparams->schunk);
  if (output_len <= 0) {
    return 0;
  }

  double tol = (int8_t) meta;
  int8_t ndim;
  int64_t *shape = malloc(B2ND_MAX_DIM * sizeof(int64_t));
  int32_t *chunkshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  int32_t *blockshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  uint8_t *smeta;
  int32_t smeta_len;
  if (blosc2_meta_get(cparams->schunk, "b2nd", &smeta, &smeta_len) < 0) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("b2nd layer not found!");
    return BLOSC2_ERROR_FAILURE;
  }
  int deserialize_rc = b2nd_deserialize_meta(smeta, smeta_len, &ndim, shape, chunkshape, blockshape, NULL, NULL);
  free(smeta);
  if (deserialize_rc < 0 || ndim <= 0 || ndim > ZFP_MAX_DIM) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("Invalid b2nd meta info (ndim %d)", ndim);
    return BLOSC2_ERROR_FAILURE;
  }

  for(int i = 0; i < ndim; i++) {
    if (blockshape[i] < 4) {
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP does not support blocks smaller than cells (4x...x4)");
      return BLOSC2_ERROR_FAILURE;
    }
  }

  /* The b2nd blockshape determines the dataset fed to ZFP, so the input must be
   * a complete block.  With split streams (e.g. SplitMode.ALWAYS_SPLIT) or any
   * partial buffer, input_len is smaller than the block: compressing would
   * overread the input, and the result would decompress to more bytes than the
   * stream slot it came from.  Store uncompressed in that case. */
  if (!zfp_check_input_block_size(ndim, blockshape, cparams->typesize, input_len)) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    return 0;
  }

  zfp_type type;     /* array scalar type */
  zfp_field *field;  /* array meta data */
  zfp_stream *zfp;   /* stream containing the real output buffer */
  zfp_stream *zfp_aux;   /* auxiliary compressed stream */
  bitstream *stream; /* bit stream to write to or read from */
  bitstream *stream_aux; /* auxiliary bit stream to write to or read from */
  size_t zfpsize;    /* byte size of compressed stream */
  double tolerance = pow(10, tol);

  int32_t typesize = cparams->typesize;

  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }

  zfp = zfp_stream_open(NULL);
  zfp_stream_set_accuracy(zfp, tolerance);
  stream = stream_open(output, output_len);
  zfp_stream_set_bit_stream(zfp, stream);
  zfp_stream_rewind(zfp);

  switch (ndim) {
    case 1:
      field = zfp_field_1d((void *) input, type, blockshape[0]);
      break;
    case 2:
      field = zfp_field_2d((void *) input, type, blockshape[1], blockshape[0]);
      break;
    case 3:
      field = zfp_field_3d((void *) input, type, blockshape[2], blockshape[1], blockshape[0]);
      break;
    case 4:
      field = zfp_field_4d((void *) input, type, blockshape[3], blockshape[2], blockshape[1], blockshape[0]);
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  size_t zfp_maxout = zfp_stream_maximum_size(zfp, field);
  zfp_stream_close(zfp);
  stream_close(stream);
  if (zfp_maxout == 0) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("ZFP: invalid auxiliary output buffer size (%zu bytes)", zfp_maxout);
    return BLOSC2_ERROR_FAILURE;
  }
  if (zfp_maxout > (size_t) INT32_MAX) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_INFO("ZFP: auxiliary output buffer size exceeds INT32_MAX (%zu bytes), storing raw", zfp_maxout);
    return 0;
  }
  uint8_t *aux_out = malloc(zfp_maxout);
  if (aux_out == NULL) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("ZFP: cannot allocate auxiliary output buffer (%zu bytes)", zfp_maxout);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  zfp_aux = zfp_stream_open(NULL);
  zfp_stream_set_accuracy(zfp_aux, tolerance);
  stream_aux = stream_open(aux_out, zfp_maxout);
  zfp_stream_set_bit_stream(zfp_aux, stream_aux);
  zfp_stream_rewind(zfp_aux);

  zfpsize = zfp_compress(zfp_aux, field);

  /* clean up */
  zfp_field_free(field);
  zfp_stream_close(zfp_aux);
  stream_close(stream_aux);
  free(shape);
  free(chunkshape);
  free(blockshape);

  if (zfpsize == 0) {
    BLOSC_TRACE_ERROR("\n ZFP: Compression failed\n");
    free(aux_out);
    return (int) zfpsize;
  }
  if (zfpsize >= (size_t) input_len || zfpsize > (size_t) output_len) {
    BLOSC_TRACE_ERROR("\n ZFP: Compressed data is bigger than input or output buffer! \n");
    free(aux_out);
    return 0;
  }

  memcpy(output, aux_out, zfpsize);
  free(aux_out);

  return (int) zfpsize;
}

int zfp_acc_decompress(const uint8_t *input, int32_t input_len, uint8_t *output,
                       int32_t output_len, uint8_t meta, blosc2_dparams *dparams, const void *chunk) {
  ZFP_ERROR_NULL(input);
  ZFP_ERROR_NULL(output);
  ZFP_ERROR_NULL(dparams);
  ZFP_ERROR_NULL(dparams->schunk);
  BLOSC_UNUSED_PARAM(chunk);

  blosc2_schunk *sc = dparams->schunk;
  int32_t typesize = sc->typesize;

  double tol = (int8_t) meta;
  int8_t ndim;
  int64_t *shape = malloc(B2ND_MAX_DIM * sizeof(int64_t));
  int32_t *chunkshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  int32_t *blockshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  uint8_t *smeta;
  int32_t smeta_len;
  if (blosc2_meta_get(sc, "b2nd", &smeta, &smeta_len) < 0) {
    BLOSC_TRACE_ERROR("Cannot access b2nd meta info");
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }
  int deserialize_rc = b2nd_deserialize_meta(smeta, smeta_len, &ndim, shape, chunkshape, blockshape, NULL, NULL);
  free(smeta);

  if (zfp_check_output_size(deserialize_rc, ndim, blockshape, typesize, output_len) < 0) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  zfp_type type;     /* array scalar type */
  zfp_field *field;  /* array meta data */
  zfp_stream *zfp;   /* compressed stream */
  bitstream *stream = NULL; /* bit stream to write to or read from */
  uint8_t *padded_input = NULL;
  size_t zfpsize;    /* byte size of compressed stream */
  double tolerance = pow(10, tol);

  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }

  zfp = zfp_stream_open(NULL);
  zfp_stream_set_accuracy(zfp, tolerance);

  switch (ndim) {
    case 1:
      field = zfp_field_1d((void *) output, type, blockshape[0]);
      break;
    case 2:
      field = zfp_field_2d((void *) output, type, blockshape[1], blockshape[0]);
      break;
    case 3:
      field = zfp_field_3d((void *) output, type, blockshape[2], blockshape[1], blockshape[0]);
      break;
    case 4:
      field = zfp_field_4d((void *) output, type, blockshape[3], blockshape[2], blockshape[1], blockshape[0]);
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  size_t blocks = zfp_field_blocks(field);
  size_t min_bytes = (blocks + CHAR_BIT - 1) / CHAR_BIT;
  if (min_bytes < 1) {
    min_bytes = 1;
  }
  if (input_len < 0 || (size_t) input_len < min_bytes) {
    BLOSC_TRACE_ERROR("ZFP acc: input too small (%d bytes) for the required "
                      "bitstream size (%zu bytes)", input_len, min_bytes);
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  if (zfp_open_padded_stream(input, input_len, zfp, field, &stream, &padded_input) != BLOSC2_ERROR_SUCCESS) {
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  zfpsize = zfp_decompress(zfp, field);

  /* clean up */
  zfp_field_free(field);
  zfp_stream_close(zfp);
  zfp_close_padded_stream(stream, padded_input);
  free(shape);
  free(chunkshape);
  free(blockshape);

  if (zfpsize == 0) {
    BLOSC_TRACE_ERROR("\n ZFP: Decompression failed\n");
    return (int) zfpsize;
  }

  return (int) output_len;
}

int zfp_prec_compress(const uint8_t *input, int32_t input_len, uint8_t *output,
                      int32_t output_len, uint8_t meta, blosc2_cparams *cparams, const void *chunk) {
  BLOSC_UNUSED_PARAM(chunk);
  ZFP_ERROR_NULL(input);
  ZFP_ERROR_NULL(output);
  ZFP_ERROR_NULL(cparams);
  ZFP_ERROR_NULL(cparams->schunk);
  if (output_len <= 0) {
    return 0;
  }

  int8_t ndim;
  int64_t *shape = malloc(B2ND_MAX_DIM * sizeof(int64_t));
  int32_t *chunkshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  int32_t *blockshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  uint8_t *smeta;
  int32_t smeta_len;
  if (blosc2_meta_get(cparams->schunk, "b2nd", &smeta, &smeta_len) < 0) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("b2nd layer not found!");
    return BLOSC2_ERROR_FAILURE;
  }
  int deserialize_rc = b2nd_deserialize_meta(smeta, smeta_len, &ndim, shape, chunkshape, blockshape, NULL, NULL);
  free(smeta);
  if (deserialize_rc < 0 || ndim <= 0 || ndim > ZFP_MAX_DIM) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("Invalid b2nd meta info (ndim %d)", ndim);
    return BLOSC2_ERROR_FAILURE;
  }

  for(int i = 0; i < ndim; i++) {
    if (blockshape[i] < 4) {
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP does not support blocks smaller than cells (4x...x4)");
      return BLOSC2_ERROR_FAILURE;
    }
  }

  /* The b2nd blockshape determines the dataset fed to ZFP, so the input must be
   * a complete block.  With split streams (e.g. SplitMode.ALWAYS_SPLIT) or any
   * partial buffer, input_len is smaller than the block: compressing would
   * overread the input, and the result would decompress to more bytes than the
   * stream slot it came from.  Store uncompressed in that case. */
  if (!zfp_check_input_block_size(ndim, blockshape, cparams->typesize, input_len)) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    return 0;
  }

  zfp_type type;     /* array scalar type */
  zfp_field *field;  /* array meta data */
  zfp_stream *zfp;   /* stream containing the real output buffer */
  zfp_stream *zfp_aux;   /* auxiliary compressed stream */
  bitstream *stream; /* bit stream to write to or read from */
  bitstream *stream_aux; /* auxiliary bit stream to write to or read from */
  size_t zfpsize;    /* byte size of compressed stream */

  uint prec;
  switch (ndim) {
    case 1:
      prec = meta + 5;
      break;
    case 2:
      prec = meta + 7;
      break;
    case 3:
      prec = meta + 9;
      break;
    case 4:
      prec = meta + 11;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  if (prec > ZFP_MAX_PREC) {
    BLOSC_TRACE_ERROR("Max precision for this codecs is %d", ZFP_MAX_PREC);
    prec = ZFP_MAX_PREC;
  }

  int32_t typesize = cparams->typesize;
  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }

  zfp = zfp_stream_open(NULL);
  zfp_stream_set_precision(zfp, prec);
  stream = stream_open(output, output_len);
  zfp_stream_set_bit_stream(zfp, stream);
  zfp_stream_rewind(zfp);

  switch (ndim) {
    case 1:
      field = zfp_field_1d((void *) input, type, blockshape[0]);
      break;
    case 2:
      field = zfp_field_2d((void *) input, type, blockshape[1], blockshape[0]);
      break;
    case 3:
      field = zfp_field_3d((void *) input, type, blockshape[2], blockshape[1], blockshape[0]);
      break;
    case 4:
      field = zfp_field_4d((void *) input, type, blockshape[3], blockshape[2], blockshape[1], blockshape[0]);
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  size_t zfp_maxout = zfp_stream_maximum_size(zfp, field);
  zfp_stream_close(zfp);
  stream_close(stream);
  if (zfp_maxout == 0) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("ZFP: invalid auxiliary output buffer size (%zu bytes)", zfp_maxout);
    return BLOSC2_ERROR_FAILURE;
  }
  if (zfp_maxout > (size_t) INT32_MAX) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_INFO("ZFP: auxiliary output buffer size exceeds INT32_MAX (%zu bytes), storing raw", zfp_maxout);
    return 0;
  }
  uint8_t *aux_out = malloc(zfp_maxout);
  if (aux_out == NULL) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("ZFP: cannot allocate auxiliary output buffer (%zu bytes)", zfp_maxout);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  zfp_aux = zfp_stream_open(NULL);
  zfp_stream_set_precision(zfp_aux, prec);
  stream_aux = stream_open(aux_out, zfp_maxout);
  zfp_stream_set_bit_stream(zfp_aux, stream_aux);
  zfp_stream_rewind(zfp_aux);

  zfpsize = zfp_compress(zfp_aux, field);

  /* clean up */
  zfp_field_free(field);
  zfp_stream_close(zfp_aux);
  stream_close(stream_aux);
  free(shape);
  free(chunkshape);
  free(blockshape);

  if (zfpsize == 0) {
    BLOSC_TRACE_ERROR("\n ZFP: Compression failed\n");
    free(aux_out);
    return (int) zfpsize;
  }
  if (zfpsize >= (size_t) input_len || zfpsize > (size_t) output_len) {
    BLOSC_TRACE_ERROR("\n ZFP: Compressed data is bigger than input or output buffer! \n");
    free(aux_out);
    return 0;
  }

  memcpy(output, aux_out, zfpsize);
  free(aux_out);

  return (int) zfpsize;
}

int zfp_prec_decompress(const uint8_t *input, int32_t input_len, uint8_t *output,
                        int32_t output_len, uint8_t meta, blosc2_dparams *dparams, const void *chunk) {
  ZFP_ERROR_NULL(input);
  ZFP_ERROR_NULL(output);
  ZFP_ERROR_NULL(dparams);
  ZFP_ERROR_NULL(dparams->schunk);
  BLOSC_UNUSED_PARAM(chunk);

  blosc2_schunk *sc = dparams->schunk;
  int32_t typesize = sc->typesize;
  int8_t ndim;
  int64_t *shape = malloc(B2ND_MAX_DIM * sizeof(int64_t));
  int32_t *chunkshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  int32_t *blockshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  uint8_t *smeta;
  int32_t smeta_len;
  if (blosc2_meta_get(sc, "b2nd", &smeta, &smeta_len) < 0) {
    BLOSC_TRACE_ERROR("Cannot access b2nd meta info");
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }
  int deserialize_rc = b2nd_deserialize_meta(smeta, smeta_len, &ndim, shape, chunkshape, blockshape, NULL, NULL);
  free(smeta);

  if (zfp_check_output_size(deserialize_rc, ndim, blockshape, typesize, output_len) < 0) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  zfp_type type;     /* array scalar type */
  zfp_field *field;  /* array meta data */
  zfp_stream *zfp;   /* compressed stream */
  bitstream *stream = NULL; /* bit stream to write to or read from */
  uint8_t *padded_input = NULL;
  size_t zfpsize;    /* byte size of compressed stream */

  uint prec;
  switch (ndim) {
    case 1:
      prec = meta + 5;
      break;
    case 2:
      prec = meta + 7;
      break;
    case 3:
      prec = meta + 9;
      break;
    case 4:
      prec = meta + 11;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  if (prec > ZFP_MAX_PREC) {
    BLOSC_TRACE_ERROR("Max precision for this codecs is %d", ZFP_MAX_PREC);
    prec = ZFP_MAX_PREC;
  }

  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }

  zfp = zfp_stream_open(NULL);
  zfp_stream_set_precision(zfp, prec);

  switch (ndim) {
    case 1:
      field = zfp_field_1d((void *) output, type, blockshape[0]);
      break;
    case 2:
      field = zfp_field_2d((void *) output, type, blockshape[1], blockshape[0]);
      break;
    case 3:
      field = zfp_field_3d((void *) output, type, blockshape[2], blockshape[1], blockshape[0]);
      break;
    case 4:
      field = zfp_field_4d((void *) output, type, blockshape[3], blockshape[2], blockshape[1], blockshape[0]);
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  size_t blocks = zfp_field_blocks(field);
  size_t min_bytes = (blocks + CHAR_BIT - 1) / CHAR_BIT;
  if (min_bytes < 1) {
    min_bytes = 1;
  }
  if (input_len < 0 || (size_t) input_len < min_bytes) {
    BLOSC_TRACE_ERROR("ZFP prec: input too small (%d bytes) for the required "
                      "bitstream size (%zu bytes)", input_len, min_bytes);
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  if (zfp_open_padded_stream(input, input_len, zfp, field, &stream, &padded_input) != BLOSC2_ERROR_SUCCESS) {
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  zfpsize = zfp_decompress(zfp, field);

  /* clean up */
  zfp_field_free(field);
  zfp_stream_close(zfp);
  zfp_close_padded_stream(stream, padded_input);
  free(shape);
  free(chunkshape);
  free(blockshape);

  if (zfpsize == 0) {
    BLOSC_TRACE_ERROR("\n ZFP: Decompression failed\n");
    return (int) zfpsize;
  }

  return (int) output_len;
}

int zfp_rate_compress(const uint8_t *input, int32_t input_len, uint8_t *output,
                      int32_t output_len, uint8_t meta, blosc2_cparams *cparams, const void *chunk) {
  BLOSC_UNUSED_PARAM(chunk);
  ZFP_ERROR_NULL(input);
  ZFP_ERROR_NULL(output);
  ZFP_ERROR_NULL(cparams);
  ZFP_ERROR_NULL(cparams->schunk);
  if (output_len <= 0) {
    return 0;
  }

  double ratio = (double) meta / 100.0;
  int8_t ndim;
  int64_t *shape = malloc(B2ND_MAX_DIM * sizeof(int64_t));
  int32_t *chunkshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  int32_t *blockshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  uint8_t *smeta;
  int32_t smeta_len;
  if (blosc2_meta_get(cparams->schunk, "b2nd", &smeta, &smeta_len) < 0) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("b2nd layer not found!");
    return BLOSC2_ERROR_FAILURE;
  }
  int deserialize_rc = b2nd_deserialize_meta(smeta, smeta_len, &ndim, shape, chunkshape, blockshape, NULL, NULL);
  free(smeta);
  if (deserialize_rc < 0 || ndim <= 0 || ndim > ZFP_MAX_DIM) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("Invalid b2nd meta info (ndim %d)", ndim);
    return BLOSC2_ERROR_FAILURE;
  }

  for(int i = 0; i < ndim; i++) {
    if (blockshape[i] < 4) {
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP does not support blocks smaller than cells (4x...x4)");
      return BLOSC2_ERROR_FAILURE;
    }
  }

  /* The b2nd blockshape determines the dataset fed to ZFP, so the input must be
   * a complete block.  With split streams (e.g. SplitMode.ALWAYS_SPLIT) or any
   * partial buffer, input_len is smaller than the block: compressing would
   * overread the input, and the result would decompress to more bytes than the
   * stream slot it came from.  Store uncompressed in that case. */
  if (!zfp_check_input_block_size(ndim, blockshape, cparams->typesize, input_len)) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    return 0;
  }

  zfp_type type;     /* array scalar type */
  zfp_field *field;  /* array meta data */
  zfp_stream *zfp;   /* stream containing the real output buffer */
  zfp_stream *zfp_aux;   /* auxiliary compressed stream */
  bitstream *stream; /* bit stream to write to or read from */
  bitstream *stream_aux; /* auxiliary bit stream to write to or read from */
  size_t zfpsize;    /* byte size of compressed stream */

  int32_t typesize = cparams->typesize;

  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }
  double rate = ratio * typesize * 8;     // convert from output size / input size to output bits per input value
  uint cellsize = 1u << (2 * ndim);
  double min_rate;
  if (type == zfp_type_float) {
    min_rate = (double) (1 + 8u) / cellsize;
    if (rate < min_rate) {
      BLOSC_TRACE_ERROR("ZFP minimum rate for this item type is %f. Compression will be done using this one.\n",
                        min_rate);
    }
  }
  else {
    min_rate = (double) (1 + 11u) / cellsize;
    if (rate < min_rate) {
      BLOSC_TRACE_ERROR("ZFP minimum rate for this item type is %f. Compression will be done using this one.\n",
                        min_rate);
    }
  }
  zfp = zfp_stream_open(NULL);
  stream = stream_open(output, output_len);
  zfp_stream_set_bit_stream(zfp, stream);
  zfp_stream_rewind(zfp);

  switch (ndim) {
    case 1:
      field = zfp_field_1d((void *) input, type, blockshape[0]);
      break;
    case 2:
      field = zfp_field_2d((void *) input, type, blockshape[1], blockshape[0]);
      break;
    case 3:
      field = zfp_field_3d((void *) input, type, blockshape[2], blockshape[1], blockshape[0]);
      break;
    case 4:
      field = zfp_field_4d((void *) input, type, blockshape[3], blockshape[2], blockshape[1], blockshape[0]);
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  zfp_stream_set_rate(zfp, rate, type, ndim, zfp_false);
  size_t zfp_maxout = zfp_stream_maximum_size(zfp, field);
  zfp_stream_close(zfp);
  stream_close(stream);
  if (zfp_maxout == 0) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("ZFP: invalid auxiliary output buffer size (%zu bytes)", zfp_maxout);
    return BLOSC2_ERROR_FAILURE;
  }
  if (zfp_maxout > (size_t) INT32_MAX) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_INFO("ZFP: auxiliary output buffer size exceeds INT32_MAX (%zu bytes), storing raw", zfp_maxout);
    return 0;
  }
  uint8_t *aux_out = malloc(zfp_maxout);
  if (aux_out == NULL) {
    zfp_field_free(field);
    free(shape);
    free(chunkshape);
    free(blockshape);
    BLOSC_TRACE_ERROR("ZFP: cannot allocate auxiliary output buffer (%zu bytes)", zfp_maxout);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  zfp_aux = zfp_stream_open(NULL);
  stream_aux = stream_open(aux_out, zfp_maxout);
  zfp_stream_set_bit_stream(zfp_aux, stream_aux);
  zfp_stream_rewind(zfp_aux);
  zfp_stream_set_rate(zfp_aux, rate, type, ndim, zfp_false);

  zfpsize = zfp_compress(zfp_aux, field);

  /* clean up */
  zfp_field_free(field);
  zfp_stream_close(zfp_aux);
  stream_close(stream_aux);
  free(shape);
  free(chunkshape);
  free(blockshape);

  if (zfpsize == 0) {
    BLOSC_TRACE_ERROR("\n ZFP: Compression failed\n");
    free(aux_out);
    return (int) zfpsize;
  }
  if (zfpsize >= (size_t) input_len || zfpsize > (size_t) output_len) {
    BLOSC_TRACE_ERROR("\n ZFP: Compressed data is bigger than input or output buffer! \n");
    free(aux_out);
    return 0;
  }

  memcpy(output, aux_out, zfpsize);
  free(aux_out);

  return (int) zfpsize;
}

int zfp_rate_decompress(const uint8_t *input, int32_t input_len, uint8_t *output,
                        int32_t output_len, uint8_t meta, blosc2_dparams *dparams, const void *chunk) {
  ZFP_ERROR_NULL(input);
  ZFP_ERROR_NULL(output);
  ZFP_ERROR_NULL(dparams);
  ZFP_ERROR_NULL(dparams->schunk);
  BLOSC_UNUSED_PARAM(chunk);

  blosc2_schunk *sc = dparams->schunk;
  int32_t typesize = sc->typesize;

  double ratio = (double) meta / 100.0;
  int8_t ndim;
  int64_t *shape = malloc(B2ND_MAX_DIM * sizeof(int64_t));
  int32_t *chunkshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  int32_t *blockshape = malloc(B2ND_MAX_DIM * sizeof(int32_t));
  uint8_t *smeta;
  int32_t smeta_len;
  if (blosc2_meta_get(sc, "b2nd", &smeta, &smeta_len) < 0) {
    BLOSC_TRACE_ERROR("Cannot access b2nd meta info");
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }
  int deserialize_rc = b2nd_deserialize_meta(smeta, smeta_len, &ndim, shape, chunkshape, blockshape, NULL, NULL);
  free(smeta);

  if (zfp_check_output_size(deserialize_rc, ndim, blockshape, typesize, output_len) < 0) {
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  zfp_type type;     /* array scalar type */
  zfp_field *field;  /* array meta data */
  zfp_stream *zfp;   /* compressed stream */
  bitstream *stream = NULL; /* bit stream to write to or read from */
  uint8_t *padded_input = NULL;
  size_t zfpsize;    /* byte size of compressed stream */

  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }
  double rate =
      ratio * (double) typesize * 8;     // convert from output size / input size to output bits per input value
  zfp = zfp_stream_open(NULL);
  zfp_stream_set_rate(zfp, rate, type, ndim, zfp_false);

  switch (ndim) {
    case 1:
      field = zfp_field_1d((void *) output, type, blockshape[0]);
      break;
    case 2:
      field = zfp_field_2d((void *) output, type, blockshape[1], blockshape[0]);
      break;
    case 3:
      field = zfp_field_3d((void *) output, type, blockshape[2], blockshape[1], blockshape[0]);
      break;
    case 4:
      field = zfp_field_4d((void *) output, type, blockshape[3], blockshape[2], blockshape[1], blockshape[0]);
      break;
    default:
      free(shape);
      free(chunkshape);
      free(blockshape);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }

  size_t blocks = zfp_field_blocks(field);
  uint n = 1u << (2 * ndim);
  uint bits = (uint) floor(n * rate + 0.5);
  switch (type) {
    case zfp_type_float:
      if (bits < 1 + 8u) {
        bits = 1 + 8u;
      }
      break;
    case zfp_type_double:
      if (bits < 1 + 11u) {
        bits = 1 + 11u;
      }
      break;
    default:
      break;
  }
  if (bits > 0 && blocks > SIZE_MAX / bits) {
    BLOSC_TRACE_ERROR("ZFP rate: required bits overflow size_t");
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }
  size_t required_bits = blocks * (size_t) bits;
  size_t required_bytes = (required_bits + CHAR_BIT - 1) / CHAR_BIT;
  if (required_bytes < 1) {
    required_bytes = 1;
  }
  if (input_len < 0 || (size_t) input_len < required_bytes) {
    BLOSC_TRACE_ERROR("ZFP rate: input too small (%d bytes) for the required "
                      "bitstream size (%zu bytes)", input_len, required_bytes);
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  if (zfp_open_padded_stream(input, input_len, zfp, field, &stream, &padded_input) != BLOSC2_ERROR_SUCCESS) {
    zfp_field_free(field);
    zfp_stream_close(zfp);
    free(shape);
    free(chunkshape);
    free(blockshape);
    return BLOSC2_ERROR_FAILURE;
  }

  zfpsize = zfp_decompress(zfp, field);

  /* clean up */
  zfp_field_free(field);
  zfp_stream_close(zfp);
  zfp_close_padded_stream(stream, padded_input);
  free(shape);
  free(chunkshape);
  free(blockshape);

  if (zfpsize == 0) {
    BLOSC_TRACE_ERROR("\n ZFP: Decompression failed\n");
    return (int) zfpsize;
  }

  return (int) output_len;
}

int zfp_getcell(void *thread_context, const uint8_t *block, int32_t cbytes, uint8_t *dest, int32_t destsize) {
  struct thread_context *thread_ctx = thread_context;
  blosc2_context *context = thread_ctx->parent_context;
  bool meta = false;
  int8_t ndim = ZFP_MAX_DIM + 1;
  int32_t blockmeta[ZFP_MAX_DIM];
  if (context->schunk->blockshape == NULL) {
    // blockshape is not filled yet.  Use the Blosc2 NDim layer to populate it.
    for (int nmetalayer = 0; nmetalayer < context->schunk->nmetalayers; nmetalayer++) {
      if (strcmp("b2nd", context->schunk->metalayers[nmetalayer]->name) == 0) {
        meta = true;
        int64_t shape[B2ND_MAX_DIM];
        int32_t chunkshape[B2ND_MAX_DIM];
        int32_t blockmeta_aux[B2ND_MAX_DIM];
        int deserialize_rc = b2nd_deserialize_meta_inline(
            context->schunk->metalayers[nmetalayer]->content,
            context->schunk->metalayers[nmetalayer]->content_len,
            &ndim, shape, chunkshape, blockmeta_aux, NULL, NULL);
        if (deserialize_rc < 0 || ndim <= 0 || ndim > ZFP_MAX_DIM) {
          BLOSC_TRACE_ERROR("Invalid b2nd meta info (ndim %d)", ndim);
          return BLOSC2_ERROR_DATA;
        }
        for (int8_t i = 0; i < ndim; i++) {
          if (blockmeta_aux[i] <= 0) {
            BLOSC_TRACE_ERROR("Invalid blockshape[%d] = %d", i, blockmeta_aux[i]);
            return BLOSC2_ERROR_DATA;
          }
          blockmeta[i] = blockmeta_aux[i];
        }
        context->schunk->ndim = ndim;
        context->schunk->blockshape = malloc(sizeof(int64_t) * ndim);
        BLOSC_ERROR_NULL(context->schunk->blockshape, BLOSC2_ERROR_MEMORY_ALLOC);
        for (int i = 0; i < ndim; ++i) {
          context->schunk->blockshape[i] = (int64_t) blockmeta[i];
        }
        break;
      }
    }
    if (!meta) {
      BLOSC_TRACE_ERROR("b2nd metalayer not found");
      return BLOSC2_ERROR_DATA;
    }
  }
  ndim = context->schunk->ndim;
  if (ndim <= 0 || ndim > ZFP_MAX_DIM) {
    BLOSC_TRACE_ERROR("ndim %d is out of range for ZFP", ndim);
    return BLOSC2_ERROR_DATA;
  }
  int64_t *blockshape = context->schunk->blockshape;

  // Compute the coordinates of the cell
  int64_t cell_start_ndim[ZFP_MAX_DIM];
  int64_t cell_ind_ndim[ZFP_MAX_DIM];
  int64_t ncell_ndim[ZFP_MAX_DIM];
  int64_t ind_strides[ZFP_MAX_DIM];
  int64_t cell_strides[ZFP_MAX_DIM];
  int64_t cell_ind, ncell;
  blosc2_unidim_to_multidim(ndim, blockshape, thread_ctx->zfp_cell_start, cell_start_ndim);
  for (int i = 0; i < ndim; ++i) {
    cell_ind_ndim[i] = cell_start_ndim[i] % ZFP_MAX_DIM;
    ncell_ndim[i] = cell_start_ndim[i] / ZFP_MAX_DIM;
  }
  ind_strides[ndim - 1] = cell_strides[ndim - 1] = 1;
  for (int i = ndim - 2; i >= 0; --i) {
    ind_strides[i] = ZFP_MAX_DIM * ind_strides[i + 1];
    cell_strides[i] = ((blockshape[i + 1] - 1) / ZFP_MAX_DIM + 1) * cell_strides[i + 1];
  }
  blosc2_multidim_to_unidim(cell_ind_ndim, (int8_t) ndim, ind_strides, &cell_ind);
  blosc2_multidim_to_unidim(ncell_ndim, (int8_t) ndim, cell_strides, &ncell);
  int cell_nitems = (int) (1u << (2 * ndim));
  // The items are consecutive in the block, so they can only be taken from a single
  // cell when they lie in one row of it, and in one row of the block (which may be
  // shorter than a cell row).  Else, let the caller decode the whole block.
  if ((cell_ind_ndim[ndim - 1] + thread_ctx->zfp_cell_nitems > ZFP_MAX_DIM) ||
      (cell_start_ndim[ndim - 1] + thread_ctx->zfp_cell_nitems > blockshape[ndim - 1]) ||
      (thread_ctx->zfp_cell_nitems * context->typesize > destsize)) {
    return 0;
  }

  if (cbytes <= 0) {
    BLOSC_TRACE_ERROR("ZFP getcell: invalid cbytes %d", cbytes);
    return BLOSC2_ERROR_FAILURE;
  }

  // Get the ZFP stream
  zfp_type type;     /* array scalar type */
  zfp_stream *zfp;   /* compressed stream */
  bitstream *stream; /* bit stream to write to or read from */
  int32_t typesize = context->typesize;

  switch (typesize) {
    case sizeof(float):
      type = zfp_type_float;
      break;
    case sizeof(double):
      type = zfp_type_double;
      break;
    default:
      BLOSC_TRACE_ERROR("ZFP is not available for typesize: %d", typesize);
      return BLOSC2_ERROR_FAILURE;
  }
  zfp = zfp_stream_open(NULL);
  uint8_t compmeta = context->compcode_meta;   // access to compressed chunk header
  double rate = (double) (compmeta * typesize * 8) /
                100.0;     // convert from output size / input size to output bits per input value
  zfp_stream_set_rate(zfp, rate, type, ndim, zfp_false);

  if (zfp->maxbits == 0) {
    BLOSC_TRACE_ERROR("ZFP getcell: maxbits is 0");
    zfp_stream_close(zfp);
    return BLOSC2_ERROR_FAILURE;
  }

  // Check that ncell is a valid index
  int ncells = (int) (((size_t) cbytes * 8) / zfp->maxbits);
  if (ncell >= ncells) {
    BLOSC_TRACE_ERROR("Invalid cell index");
    zfp_stream_close(zfp);
    return -1;
  }

  /* Allocate a word-aligned, zero-padded buffer to protect against
   * unbounded 64-bit word reads past cbytes. */
  size_t padded_len = (size_t) cbytes;
  if (padded_len < sizeof(uint64_t)) {
    padded_len = sizeof(uint64_t);
  }
  padded_len = (padded_len + sizeof(uint64_t) - 1) & ~(sizeof(uint64_t) - 1);
  uint8_t *padded_block = malloc(padded_len);
  if (padded_block == NULL) {
    BLOSC_TRACE_ERROR("ZFP: cannot allocate padded buffer (%zu bytes)", padded_len);
    zfp_stream_close(zfp);
    return BLOSC2_ERROR_FAILURE;
  }
  memcpy(padded_block, block, (size_t) cbytes);
  memset(padded_block + cbytes, 0, padded_len - (size_t) cbytes);

  stream = stream_open(padded_block, padded_len);
  if (stream == NULL) {
    BLOSC_TRACE_ERROR("ZFP: cannot open padded bitstream");
    free(padded_block);
    zfp_stream_close(zfp);
    return BLOSC2_ERROR_FAILURE;
  }
  zfp_stream_set_bit_stream(zfp, stream);
  zfp_stream_rewind(zfp);

  // Position the stream at the ncell bit offset for reading
  stream_rseek(zfp->stream, (size_t) (ncell * zfp->maxbits));

  // Get the cell
  size_t zfpsize;
  uint8_t *cell = malloc(cell_nitems * typesize);
  if (cell == NULL) {
    BLOSC_TRACE_ERROR("ZFP: cannot allocate cell buffer");
    zfp_close_padded_stream(stream, padded_block);
    zfp_stream_close(zfp);
    return BLOSC2_ERROR_FAILURE;
  }
  switch (ndim) {
    case 1:
      if (type == zfp_type_float) {
        zfpsize = zfp_decode_block_float_1(zfp, (float *) cell);
      }
      else {
        zfpsize = zfp_decode_block_double_1(zfp, (double *) cell);
      }
      break;
    case 2:
      if (type == zfp_type_float) {
        zfpsize = zfp_decode_block_float_2(zfp, (float *) cell);
      }
      else {
        zfpsize = zfp_decode_block_double_2(zfp, (double *) cell);
      }
      break;
    case 3:
      if (type == zfp_type_float) {
        zfpsize = zfp_decode_block_float_3(zfp, (float *) cell);
      }
      else {
        zfpsize = zfp_decode_block_double_3(zfp, (double *) cell);
      }
      break;
    case 4:
      if (type == zfp_type_float) {
        zfpsize = zfp_decode_block_float_4(zfp, (float *) cell);
      }
      else {
        zfpsize = zfp_decode_block_double_4(zfp, (double *) cell);
      }
      break;
    default:
      free(cell);
      zfp_close_padded_stream(stream, padded_block);
      zfp_stream_close(zfp);
      BLOSC_TRACE_ERROR("ZFP is not available for ndims: %d", ndim);
      return BLOSC2_ERROR_FAILURE;
  }
  // In fixed-rate mode, a cell takes maxbits bits (zfpsize counts the bits read)
  bool decoded = (zfpsize > 0) && (zfpsize <= zfp->maxbits);
  if (decoded) {
    memcpy(dest, &cell[cell_ind * typesize], thread_ctx->zfp_cell_nitems * typesize);
  }
  free(cell);
  zfp_close_padded_stream(stream, padded_block);
  zfp_stream_close(zfp);

  if (!decoded) {
    BLOSC_TRACE_ERROR("ZFP: cannot decode the cell");
    return -1;
  }

  return (int) (thread_ctx->zfp_cell_nitems * typesize);
}
