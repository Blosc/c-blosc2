/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd.h"
#include "b2nd-blas.h"
#include "b2nd-cast.h"
#include "blosc-checked.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  int64_t start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM], shape[B2ND_MAX_DIM];
} matrix_tile;

static int native_integer_type(const b2nd_array_t *array) {
  if (!array || !array->sc || !array->dtype || array->dtype_format != DTYPE_NUMPY_FORMAT ||
      array->ndim < 2 || array->ndim > B2ND_MAX_DIM) return 0;
  const char *dtype = array->dtype;
  char order = '=';
  if (*dtype && strchr("<>=|", *dtype)) order = *dtype++;
  if ((*dtype != 'i' && *dtype != 'u') || strlen(dtype) != 2 || !strchr("1248", dtype[1])) return 0;
  int width = dtype[1] - '0';
  const uint16_t one = 1;
  bool little = *(const uint8_t *)&one == 1;
  if (width != array->sc->typesize ||
      (width != 1 && (order == '|' || (order == '<' && !little) || (order == '>' && little)))) return 0;
  return *dtype == 'i' ? -width : width;
}

static bool aliases(const b2nd_array_t *src, const b2nd_array_t *out) {
  if (src->sc == out->sc) return true;
  const char *source_path = src->sc->storage->urlpath, *out_path = out->sc->storage->urlpath;
  return source_path && out_path && strcmp(source_path, out_path) == 0;
}

static void matrix_box(matrix_tile *tile, int ndim, int64_t row, int64_t col, int64_t rows, int64_t cols) {
  tile->start[ndim-2] = row;
  tile->start[ndim-1] = col;
  tile->stop[ndim-2] = row + rows;
  tile->stop[ndim-1] = col + cols;
  tile->shape[ndim-2] = rows;
  tile->shape[ndim-1] = cols;
}

static int64_t tile_extent(int64_t start, int64_t end, int32_t chunk, int64_t limit) {
  int64_t extent = chunk - start % chunk;
  if (extent > limit) extent = limit;
  return extent < end - start ? extent : end - start;
}

void b2nd_multiply_integer(int width, int64_t m, int64_t k, int64_t n,
                          const void *left, const void *right, void *target) {
#define MULTIPLY(T) do { \
    const T *a = left, *b = right; \
    T *dst = target; \
    for (int64_t i = 0; i < m; ++i) { \
      for (int64_t p = 0; p < k; ++p) { \
        uint64_t factor = a[i*k + p]; \
        for (int64_t j = 0; j < n; ++j) { \
          dst[i*n + j] = (T)(dst[i*n + j] + factor * b[p*n + j]); \
        } \
      } \
    } \
  } while (0)
  switch (width) {
    case 1: MULTIPLY(uint8_t); break;
    case 2: MULTIPLY(uint16_t); break;
    case 4: MULTIPLY(uint32_t); break;
    case 8: MULTIPLY(uint64_t); break;
  }
#undef MULTIPLY
}

void b2nd_multiply_panel(int backend, char target, int width, int m, int k, int n,
                         const void *a, const void *b, void *c) {
  if (target == 'c') b2nd_blas_complex(backend, width, m, k, n, a, b, c);
  else if (target == 'b') {
    const uint8_t *x = a, *y = b;
    uint8_t *z = c;
    for (int i = 0; i < m; ++i) for (int p = 0; p < k; ++p)
      if (x[i*k+p]) for (int j = 0; j < n; ++j) z[i*n+j] |= !!y[p*n+j];
  } else if (target == 'i' || target == 'u') b2nd_multiply_integer(width, m, k, n, a, b, c);
  else if (width > 8) {
    const long double *x = a, *y = b;
    long double *z = c;
    for (int i = 0; i < m; ++i) for (int p = 0; p < k; ++p)
      for (int j = 0; j < n; ++j) z[i*n+j] += x[i*k+p] * y[p*n+j];
  } else b2nd_blas_multiply(backend, width, m, k, n, a, b, c);
}

int b2nd_matmul_integer(const b2nd_array_t *left, const b2nd_array_t *right, b2nd_array_t *out) {
  int type = native_integer_type(out);
  if (!type || native_integer_type(left) != type || native_integer_type(right) != type ||
      aliases(left, out) || aliases(right, out)) return BLOSC2_ERROR_INVALID_PARAM;
  int alo = out->ndim - left->ndim, blo = out->ndim - right->ndim;
  if (alo < 0 || blo < 0 || (alo != 0 && blo != 0)) return BLOSC2_ERROR_INVALID_PARAM;
  const int m_axis = out->ndim-2, n_axis = out->ndim-1;
  const int64_t M = left->shape[left->ndim-2], K = left->shape[left->ndim-1], N = right->shape[right->ndim-1];
  if (M < 0 || K < 0 || N < 0 || out->shape[m_axis] != M || out->shape[n_axis] != N ||
      right->shape[right->ndim-2] != K) return BLOSC2_ERROR_INVALID_PARAM;
  int64_t batches = 1;
  for (int d = 0; d < m_axis; ++d) {
    int64_t a = d < alo ? 1 : left->shape[d-alo], b = d < blo ? 1 : right->shape[d-blo];
    int64_t expected = a == 1 ? b : a;
    if ((a != 1 && b != 1 && a != b) || out->shape[d] != expected ||
        !blosc2_checked_mul_i64_nonneg(batches, expected, &batches)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (!M || !N || !batches) return 0;
  int32_t row_chunk = out->chunkshape[m_axis], col_chunk = out->chunkshape[n_axis];
  if (row_chunk <= 0 || col_chunk <= 0) return BLOSC2_ERROR_INVALID_PARAM;
  int width = abs(type);
  int64_t row_tile = M < 128 ? M : 128, col_tile = N < 128 ? N : 128;
  int64_t inner_tile = K < 128 ? K : 128;
  size_t left_bytes = (size_t)(row_tile * inner_tile * width);
  size_t right_bytes = (size_t)(inner_tile * col_tile * width);
  size_t out_bytes = (size_t)(row_tile * col_tile * width);
  uint8_t *scratch = malloc(left_bytes + right_bytes + out_bytes);
  if (!scratch) return BLOSC2_ERROR_MEMORY_ALLOC;
  uint8_t *a = scratch, *b = scratch + left_bytes, *c = b + right_bytes;
  matrix_tile x = {0}, y = {0}, z = {0};
  int rc = 0;
  for (int64_t batch = 0; batch < batches && rc >= 0; ++batch) {
    int64_t index = batch;
    for (int d = m_axis - 1; d >= 0; --d) {
      int64_t coord = index % out->shape[d];
      index /= out->shape[d];
      z.start[d] = coord;
      z.stop[d] = coord + 1;
      z.shape[d] = 1;
      if (d >= alo) {
        x.start[d-alo] = left->shape[d-alo] == 1 ? 0 : coord;
        x.stop[d-alo] = x.start[d-alo] + 1;
        x.shape[d-alo] = 1;
      }
      if (d >= blo) {
        y.start[d-blo] = right->shape[d-blo] == 1 ? 0 : coord;
        y.stop[d-blo] = y.start[d-blo] + 1;
        y.shape[d-blo] = 1;
      }
    }
    for (int64_t i = 0, m; i < M && rc >= 0; i += m) {
      m = tile_extent(i, M, row_chunk, row_tile);
      for (int64_t j = 0, n; j < N && rc >= 0; j += n) {
        n = tile_extent(j, N, col_chunk, col_tile);
        memset(c, 0, (size_t)(m * n * width));
        for (int64_t p = 0, k; p < K; p += k) {
          k = K - p < inner_tile ? K - p : inner_tile;
          matrix_box(&x, left->ndim, i, p, m, k);
          matrix_box(&y, right->ndim, p, j, k, n);
          rc = b2nd_get_slice_cbuffer(left, x.start, x.stop, a, x.shape, m * k * width);
          if (rc < 0) break;
          rc = b2nd_get_slice_cbuffer(right, y.start, y.stop, b, y.shape, k * n * width);
          if (rc < 0) break;
          b2nd_multiply_integer(width, m, k, n, a, b, c);
        }
        if (rc >= 0) {
          matrix_box(&z, out->ndim, i, j, m, n);
          rc = b2nd_set_slice_cbuffer(c, z.shape, m * n * width, z.start, z.stop, out);
        }
      }
    }
  }
  free(scratch);
  return rc;
}
