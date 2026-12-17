/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

/*********************************************************************
  The code in this file is heavily based on FastLZ, a lightning-fast
  lossless compression library.  See LICENSES/FASTLZ.txt for details
  about copyright and rights to use.
**********************************************************************/

#ifndef BLOSC_BLOSCLZ_H
#define BLOSC_BLOSCLZ_H

#include "context.h"

#define BLOSCLZ_VERSION_STRING "2.7.2"

/* Windows used by the BloscLZ entropy probe on large streams. */
enum { BLOSCLZ_PROBE_HEAD = 2048, BLOSCLZ_PROBE_TAIL = 1024 };
bool blosclz_probe_passes(uint8_t* sample, int length, int clevel);

/* Per-thread hash table reused across (independent) blocks, avoiding the
 * table memsets and the 64 KB stack frame.  Must be zero-initialized. */
typedef struct {
  uint32_t base;    /* entries below base are stale (from previous blocks) */
  uint32_t tagged;  /* use base tags instead of clearing (hint from last probe) */
  uint32_t htab[1U << 14];
} blosclz_state;

static inline blosclz_state* blosclz_get_state(struct thread_context* worker) {
  if (worker->blosclz_state == NULL) {
    worker->blosclz_state = calloc(1, sizeof(blosclz_state));
  }
  return (blosclz_state*)worker->blosclz_state;
}

int blosclz_compress_state(int clevel, const void* input, int length,
                           void* output, int maxout, blosclz_state* state);

/* Blosc2LZ uses the same match search with extended tokens at every level. */
int blosclz_compress_extended(int clevel, const void* input, int length,
                              void* output, int maxout, blosclz_state* state);
int blosclz_decompress_extended(const void* input, int length, void* output, int maxout);

/**
  Compress a block of data in the input buffer and returns the size of
  compressed block. The size of input buffer is specified by
  length. The minimum input buffer size is 16.

  The output buffer must be at least 5% larger than the input buffer
  and can not be smaller than 66 bytes.

  If the input is not compressible, or output does not fit in maxout
  bytes, the return value will be 0 and you will have to discard the
  output buffer.

  The acceleration parameter is related with the frequency for
  updating the internal hash.  An acceleration of 1 means that the
  internal hash is updated at full rate.  A value < 1 is not allowed
  and will be silently set to 1.

  The input buffer and the output buffer can not overlap.
*/

int blosclz_compress(int opt_level, const void* input, int length,
                     void* output, int maxout, blosc2_context* ctx);

/**
  Decompress a block of compressed data and returns the size of the
  decompressed block. If error occurs, e.g. the compressed data is
  corrupted or the output buffer is not large enough, then 0 (zero)
  will be returned instead.

  The input buffer and the output buffer can not overlap.

  Decompression is memory safe and guaranteed not to write the output buffer
  more than what is specified in maxout.
 */

int blosclz_decompress(const void* input, int length, void* output, int maxout);

#endif /* BLOSC_BLOSCLZ_H */
