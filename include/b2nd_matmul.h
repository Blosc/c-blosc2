/*
 * Copyright (c) 2019-present, Blosc Development Team <blosc@blosc.org>
 * All rights reserved.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Standalone float32/64 matrix products and their optional BLAS backends.
 */

#ifndef B2ND_MATMUL_H
#define B2ND_MATMUL_H

#include "b2nd.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum b2nd_matmul_backend {
    B2_MATMUL_BACKEND_AUTO = 0,
    B2_MATMUL_BACKEND_NAIVE = 1,
    B2_MATMUL_BACKEND_ACCELERATE = 2,
    B2_MATMUL_BACKEND_CBLAS = 3,
} b2nd_matmul_backend;

BLOSC_EXPORT int b2nd_has_accelerate(void);
BLOSC_EXPORT int b2nd_has_cblas(void);
/* Initialization-time configuration helpers: not thread-safe. Call them
 * before matrix products execute, not concurrently with each other or with
 * matmul functions. */
BLOSC_EXPORT void b2nd_clear_cblas_candidates(void);
BLOSC_EXPORT int b2nd_add_cblas_candidate(const char *path);
BLOSC_EXPORT int b2nd_init_cblas(void);
/* Initialization-time backend selection: not thread-safe. Keep the selected
 * backend stable while matrix products execute. */
BLOSC_EXPORT void b2nd_set_matmul_backend(int backend);
BLOSC_EXPORT int b2nd_get_matmul_backend(void);
BLOSC_EXPORT int b2nd_get_selected_matmul_backend(void);
BLOSC_EXPORT const char *b2nd_get_matmul_backend_name(void);
BLOSC_EXPORT const char *b2nd_get_selected_matmul_backend_name(void);
BLOSC_EXPORT const char *b2nd_get_loaded_cblas_path(void);

BLOSC_EXPORT int b2nd_gemm_accelerate_f32(const float *A, const float *B, float *C, int M, int K, int N);
BLOSC_EXPORT int b2nd_gemm_accelerate_f64(const double *A, const double *B, double *C, int M, int K, int N);
BLOSC_EXPORT int b2nd_gemm_cblas_f32(const float *A, const float *B, float *C, int M, int K, int N);
BLOSC_EXPORT int b2nd_gemm_cblas_f64(const double *A, const double *B, double *C, int M, int K, int N);


/** API revision for C-owned float32/64 GEMM and GEMV execution. */
#define B2ND_MATMUL_FLOAT_API 1

/** A two-dimensional source: set array for compressed storage, otherwise data,
 * nbytes, shape and typesize describe a contiguous native-endian resident view.
 * Promote vectors to (K, 1) or (1, K); singleton output axes select GEMV. */
typedef struct {
  b2nd_array_t *array;
  const void *data;
  size_t nbytes;
  int64_t shape[2];
  int32_t typesize;
} b2nd_matmul_source;

typedef struct {
  size_t max_scratch_bytes; /**< Zero selects 64 MiB, excluding codec internals. */
  int16_t nthreads; /**< Zero selects the output compression worker allowance. */
} b2nd_matmul_options;

typedef struct {
  size_t tasks, workers, kernel_calls, decodes, decoded_bytes;
  size_t scratch_bytes, cache_bytes, gathered_bytes;
  int backend; /**< Effective backend, including thread-budget admission. */
  bool gemv;
} b2nd_matmul_report;

/** Compute left @ right into a distinct, preallocated 2-D float32/64 array.
 * Inputs and output have the same native-endian dtype. Grids may differ.
 * C owns bounded packing, scheduling, accumulation and complete chunk writes.
 * K=0 writes zeros; empty outputs need no work. Accumulation stays in the input
 * precision; tiling/BLAS may change low bits. No NumPy-specific FP warning or
 * bitwise parity is promised. A failure after a write leaves partial output:
 * callers must propagate it, never replay a compatibility implementation.
 * Registered numerical/storage callbacks are outside this API's native scope.
 * Keep arrays, source buffers and backend configuration stable during execution.
 * Returns zero on success, one for an unsupported storage/resource contract
 * before any write, or a negative BLOSC2_ERROR code. All admission and
 * scratch allocation occur before the first output write. */
BLOSC_EXPORT int b2nd_matmul_float(const b2nd_matmul_source *left,
    const b2nd_matmul_source *right, b2nd_array_t *out,
    const b2nd_matmul_options *options, b2nd_matmul_report *report);

/** Additive view API: v1 structs and b2nd_matmul_float remain ABI-compatible. */
#define B2ND_MATMUL_VIEWS_API 1
#define B2ND_MATMUL_MAX_DIM (B2ND_MAX_DIM + 1)

/** Byte-strided native-endian float view, including broadcast/negative strides.
 * array borrows compressed storage; offsets/strides then address its logical
 * C-order bytes. Otherwise data/nbytes bound a resident owning allocation.
 * Input views are read-only. Resident output must be writable and distinct.
 * Compressed output may insert singleton matrix axes without changing its
 * stored public shape (for vector and grouped dot products). */
typedef struct {
  b2nd_array_t *array;
  void *data;
  size_t nbytes, offset;
  int32_t typesize;
  int8_t ndim;
  int64_t shape[B2ND_MATMUL_MAX_DIM], strides[B2ND_MATMUL_MAX_DIM];
} b2nd_matmul_view;

typedef struct {
  b2nd_matmul_report execution;
  int blas_threads;
  bool isolated_blas;
} b2nd_matmul_view_report;

/** One C request for batched/broadcast matmul of rank >= 2 views. Source axes
 * may be permuted without materialization. All view extents and broadcast
 * shapes are checked before writes. Numerical, budget and error contracts are
 * those of b2nd_matmul_float. Resident output is partitioned by C; compressed
 * output uses complete physical chunks. */
BLOSC_EXPORT int b2nd_matmul_float_views(const b2nd_matmul_view *left,
    const b2nd_matmul_view *right, const b2nd_matmul_view *out,
    const b2nd_matmul_options *options, b2nd_matmul_view_report *report);

/** Typed products use the same byte views and budgets as float products.
 * Supply kinds for left, right and native-order output (b, i, u, f, c or
 * B for bfloat16). Widths come from the views. The caller picks the promoted
 * result type. Binary16 and bfloat16 accumulate in float32. conjugate applies
 * to the left input. Set naxes to -1 for broadcast matrix multiplication or
 * supply paired nonnegative axes for a tensor product (zero for outer). */
#define B2ND_CONTRACT_API 1
/** Optional synchronous gather for an external operand. With read set, the
 * view's data is a caller-owned context and nbytes is its logical extent.
 * The callback fills count elements in the declared input representation. */
typedef struct {
  char kind[3];
  bool swap[2], conjugate;
  int naxes;
  const int *axes[2];
  b2nd_gather_fn read[2];
} b2nd_contract_spec;

BLOSC_EXPORT int b2nd_contract(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    const b2nd_matmul_view *out, const b2nd_contract_spec *spec,
    const b2nd_matmul_options *options, b2nd_matmul_view_report *report);

/** Matrix-vector product. Both inputs contain native BF16 bits.
 * The output is BF16 (width 2) or FP32 (width 4), accumulated in FP32.
 * Use contiguous views promoted to (M,K), (K,1), (M,1). A fused request
 * can use bounded ordinary decode for ineligible blocks. Eligible Apple CPUs
 * use BFDOT for groups of 32 ordinary values. Tails and extreme exponents
 * use widening FP32 arithmetic. Reduction order can change low bits.
 * Other return and lifetime conventions follow b2nd_matmul_float_views. */
#define B2ND_BF16_GEMV_API 2
/** Runtime availability of the Apple CPU BF16 dot kernel. */
BLOSC_EXPORT int b2nd_has_bfdot(void);
typedef struct {
  b2nd_matmul_view_report matmul;
  size_t fused_blocks, raw_blocks, buffered_blocks, special_blocks, encoded_bytes;
} b2nd_bf16_report;
BLOSC_EXPORT int b2nd_gemv_bf16(const b2nd_matmul_view *matrix, const b2nd_matmul_view *vector,
    const b2nd_matmul_view *out, const b2nd_matmul_options *options, bool fused, b2nd_bf16_report *report);
/** Batched and strided BF16 matmul. Accumulate in FP32 and round once for BF16 output.
 * AUTO consumes eligible transposed weight rows directly for batch-first projections;
 * it also selects direct left-hand weight rows on BFDOT-capable Apple CPUs. BUFFERED selects
 * ordinary block decoding. FUSED permits direct consumption on any CPU, with bounded panel
 * fallback for other layouts. All modes follow the scratch and status contracts above. */
#define B2ND_BF16_MATMUL_API 1
typedef enum { B2ND_BF16_AUTO = -1, B2ND_BF16_BUFFERED = 0, B2ND_BF16_FUSED = 1 } b2nd_bf16_mode;
BLOSC_EXPORT int b2nd_matmul_bf16_views(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    const b2nd_matmul_view *out, const b2nd_matmul_options *options, b2nd_bf16_mode mode, b2nd_bf16_report *report);
/** BF16 tensor contraction over paired distinct, nonnegative physical axes.
 * Views have their original ranks, including rank zero. Free left axes precede free right axes. */
BLOSC_EXPORT int b2nd_tensordot_bf16(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    int naxes, const int *left_axes, const int *right_axes, const b2nd_matmul_view *out,
    const b2nd_matmul_options *options, b2nd_bf16_report *report);
BLOSC_EXPORT float b2nd_bf16_to_float(uint16_t bits);
BLOSC_EXPORT uint16_t b2nd_float_to_bf16(float value);

#ifdef __cplusplus
}
#endif

#endif
