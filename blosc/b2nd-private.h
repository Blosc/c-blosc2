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
#include "blosc2/filters-registry.h"

#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

/* BYTEDELTA is bundled and block-local despite its registry ID. */
static inline bool b2nd_compute_filter(uint8_t filter) {
  return filter <= BLOSC_DELTA || filter == BLOSC_FILTER_BYTEDELTA;
}

/* Blizz needs both scratch buffers. DELTA also needs the previous unfiltered block. */
static inline bool b2nd_buffer_output(const blosc2_cparams *cp, bool writes_source) {
  return (cp->compcode == BLOSC_BLIZZ && !writes_source) || cp->compcode2 || cp->use_dict ||
         memchr(cp->filters, BLOSC_DELTA, BLOSC2_MAX_FILTERS);
}

static inline int b2nd_fill_blocks(blosc2_prefilter_fn fill, void *state, uint8_t *buffer,
                                    size_t bytes, size_t block) {
  if (!block || block > INT32_MAX || bytes > INT32_MAX || bytes % block)
    return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t offset = 0; offset < bytes; offset += block) {
    blosc2_prefilter_params p = {.user_data = state, .nblock = (int32_t)(offset / block),
        .output = buffer + offset, .output_size = (int32_t)block};
    int rc = fill(&p);
    if (rc) return rc;
  }
  return 0;
}

static inline bool b2nd_bf16_descriptor(const char *dtype, int8_t format) {
  return format == DTYPE_NUMPY_FORMAT && dtype && (dtype[0] == '<' || dtype[0] == '>') &&
      strcmp(dtype + 1, "bfloat16") == 0;
}

static inline void b2nd_copy_value(void *out, const void *in, size_t width) {
  if (width == 1) memcpy(out, in, 1);
  else if (width == 2) memcpy(out, in, 2);
  else if (width == 4) memcpy(out, in, 4);
  else if (width == 8) memcpy(out, in, 8);
  else memcpy(out, in, width);
}

static inline void b2nd_copy_strided(unsigned char *dst, size_t dst_stride,
                                          const unsigned char *src, size_t src_stride,
                                          size_t count, size_t width) {
    if (dst_stride == width && src_stride == width) {
        memcpy(dst, src, count * width);
        return;
    }
#define COPY_LANES(bytes) \
    for (size_t i = 0; i < count; i++) memcpy(dst + i * dst_stride, src + i * src_stride, bytes)
    switch (width) {
        case 1: COPY_LANES(1); break;
        case 2: COPY_LANES(2); break;
        case 4: COPY_LANES(4); break;
        case 8: COPY_LANES(8); break;
        default: COPY_LANES(width); break;
    }
#undef COPY_LANES
}

int b2nd_field_reader_open_matrix(b2nd_array_t *array, size_t width, size_t budget,
                                  b2nd_field_reader_t **out);
int b2nd_field_reader_open_bulk(b2nd_array_t *array, size_t offset, size_t width, size_t budget,
                                b2nd_field_reader_t **out);
int b2nd_field_reader_read_span(b2nd_field_reader_t *reader, size_t start, size_t step,
                                 size_t count, void *dst, size_t capacity);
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

typedef struct {
  const b2nd_span_input *src;
  b2nd_field_reader_t *reader;
  uint8_t *buffer;
  size_t capacity, width;
} b2nd_span_reader_t;

static inline bool b2nd_span_bound(const b2nd_span_input *src) {
  return src->array || src->read || src->data;
}

bool b2nd_array_may_alias(const b2nd_array_t *input, const b2nd_array_t *output);
bool b2nd_parallel_fields(const blosc2_schunk *sc);
int b2nd_open_span(b2nd_span_reader_t *r, const b2nd_span_input *src, size_t width, size_t *budget);
int b2nd_read_span(b2nd_span_reader_t *r, size_t start, size_t count, const uint8_t **out);
void b2nd_close_span(b2nd_span_reader_t *r);
bool b2nd_text_matches(int op, size_t unit, const uint8_t *a, size_t na, const uint8_t *b, size_t nb);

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

static inline bool b2nd_memory_overlap(const void *a, size_t na, const void *b, size_t nb) {
  if (!na || !nb) return false;
  uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
  return x <= y ? y - x < na : x - y < nb;
}

int b2nd_jacobi_columns(double *v, size_t k);

#endif /* BLOSC_B2ND_PRIVATE_H */
