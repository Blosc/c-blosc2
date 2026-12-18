/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/


#ifndef BLOSC_B2ND_PRIVATE_H
#define BLOSC_B2ND_PRIVATE_H

#include "b2nd.h"

#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

static inline bool b2nd_bf16_descriptor(const char *dtype, int8_t format) {
  return format == DTYPE_NUMPY_FORMAT && dtype && (dtype[0] == '<' || dtype[0] == '>') &&
      strcmp(dtype + 1, "bfloat16") == 0;
}

int b2nd_field_reader_open_matrix(b2nd_array_t *array, size_t width, size_t budget,
                                  b2nd_field_reader_t **out);
int b2nd_field_reader_read_range(b2nd_field_reader_t *reader, size_t start, size_t count,
                                  void *dst, size_t capacity);
int b2nd_field_reader_chunk_data(b2nd_field_reader_t *reader, int64_t chunk, const uint8_t **data);
size_t b2nd_field_reader_encoded_bytes(const b2nd_field_reader_t *reader);
int b2nd_encoded_chunk(b2nd_field_reader_t *reader, int64_t chunk, uint8_t **data, bool *owned);
#if BLOSC2_HAVE_COMPUTE
int b2nd_nf12_stream(const uint8_t *chunk, int size, int raw, int blocksize, int block,
                     const uint8_t **stream, int *length, bool *special);
#endif
int b2nd_field_reader_private_decoder(b2nd_field_reader_t *reader);

/* Borrow a caller-owned mutex while fetching encoded chunks in parallel readers. */
void b2nd_field_reader_set_fetch_lock(b2nd_field_reader_t *reader, void *lock);

/*********************************************************************

  Functions meant to be used internally.

*********************************************************************/

/**
 * @brief Get the chunk indexes needed to get the slice.
 *
 * @param array The b2nd array.
 * @param start The coordinates where the slice will begin.
 * @param stop The coordinates where the slice will end.
 * @param chunks_idx The pointer to the buffer where the indexes of the chunks will be written.
 *
 * @return The number of chunks needed to get the slice. If some problem is
 * detected, a negative code is returned instead.
 */
int64_t b2nd_get_slice_nchunks(const b2nd_array_t *array, const int64_t *start, const int64_t *stop,
                               int64_t **chunks_idx);

/**
 * @brief Zero a box of a C-order buffer, in as few and as long runs of bytes as its layout allows.
 *
 * @param ndim The number of dimensions of the buffer.
 * @param itemsize The size of an item in bytes.
 * @param dst The buffer.
 * @param dst_pad_shape The shape of the buffer.
 * @param box_start The coordinates where the box begins.
 * @param box_stop The coordinates where the box ends (exclusive); nothing is zeroed if the box is empty.
 */
void b2nd_zero_box(int8_t ndim, int32_t itemsize, void *dst, const int64_t *dst_pad_shape,
                   const int64_t *box_start, const int64_t *box_stop);

#endif /* BLOSC_B2ND_PRIVATE_H */
