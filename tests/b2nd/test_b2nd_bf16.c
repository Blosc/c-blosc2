/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include "blosc2/codecs-registry.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x)                                                                                             \
  do {                                                                                                       \
    if (!(x)) {                                                                                              \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                                \
      return 1;                                                                                              \
    }                                                                                                        \
  } while (0)

static int gemv(int k, uint8_t codec) {
  enum { M = 2051, K = 65 };
  static uint16_t a[M * K], rounded[M + 2];
  static float raw[M], actual[M];
  uint16_t x[K];
  for (int i = 0; i < M * k; ++i)
    a[i] = b2nd_float_to_bf16((float)((i % 13) - 6) + 0.125f);
  for (int i = 0; i < k; ++i)
    x[i] = b2nd_float_to_bf16((float)(i % 3) - 1);
  int64_t shape[] = {M, k};
  int32_t chunks[] = {128, k}, blocks[] = {8, k};
  const uint16_t one = 1;
  const char *dt = *(const uint8_t *)&one ? "<bfloat16" : ">bfloat16";
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 2;
  cp.compcode = codec;
  if (codec == BLOSC_BLOSC2LZ) {
    cp.clevel = 6;
    memset(cp.filters, 0, sizeof(cp.filters));
  }
  blosc2_storage st = BLOSC2_STORAGE_DEFAULTS;
  st.cparams = &cp;
  b2nd_context_t *ctx = b2nd_create_ctx(&st, 2, shape, chunks, blocks, dt, DTYPE_NUMPY_FORMAT, NULL, 0);
  b2nd_array_t *matrix = NULL;
  CHECK(ctx && b2nd_from_cbuffer(ctx, &matrix, a, (int64_t)M * k * 2) == 0);
  b2nd_matmul_view av = {
      .ndim = 2, .typesize = 2, .shape = {M, k}, .strides = {2 * k, 2}, .data = a, .nbytes = sizeof(a)};
  b2nd_matmul_view xv = {
      .ndim = 2, .typesize = 2, .shape = {k, 1}, .strides = {2, 0}, .data = x, .nbytes = sizeof(x)};
  b2nd_matmul_view y = {
      .ndim = 2, .typesize = 4, .shape = {M, 1}, .strides = {4, 0}, .data = raw, .nbytes = sizeof(raw)};
  b2nd_matmul_options options = {.nthreads = 1};
  b2nd_bf16_report r;
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, &options, false, &r) == 0);
  for (int i = 0; i < M; ++i) {
    double sum = 0;
    for (int j = 0; j < k; ++j)
      sum += (double)b2nd_bf16_to_float(a[i * k + j]) * b2nd_bf16_to_float(x[j]);
    CHECK(raw[i] == sum);
  }
  y.data = actual;
  options.nthreads = 8;
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, &options, false, &r) == 0);
  CHECK(r.matmul.execution.tasks == 8 && !memcmp(raw, actual, sizeof(raw)));
  av.array = matrix;
  av.data = NULL;
  for (int fused = 0; fused <= 1; ++fused) {
    memset(actual, 0xa5, sizeof(actual));
    options.max_scratch_bytes = 0;
    CHECK(b2nd_gemv_bf16(&av, &xv, &y, &options, fused, &r) == 0);
    CHECK(!memcmp(raw, actual, sizeof(raw)));
    CHECK(r.matmul.execution.tasks == 8 && r.matmul.execution.workers == 8);
    CHECK(r.matmul.execution.kernel_calls == M);
    if (codec == BLOSC_BLOSC2LZ) CHECK(r.buffered_blocks > 0 && r.fused_blocks == 0);
    else if (fused && k % 8 == 0 && *(const uint8_t *)&one) CHECK(r.fused_blocks > 0);

    // Four workers must cover the odd tail within this budget and respect the destination offset.
    memset(rounded, 0xa5, sizeof(rounded));
    b2nd_matmul_view y16 = {.ndim = 2, .typesize = 2, .shape = {M, 1}, .strides = {2, 0},
                            .data = rounded, .offset = 2, .nbytes = sizeof(rounded)};
    options.max_scratch_bytes = 384 * 1024;
    CHECK(b2nd_gemv_bf16(&av, &xv, &y16, &options, fused, &r) == 0);
    CHECK(r.matmul.execution.tasks == 4 && r.matmul.execution.workers == 4);
    CHECK(r.matmul.execution.scratch_bytes <= options.max_scratch_bytes);
    CHECK(rounded[0] == 0xa5a5 && rounded[M + 1] == 0xa5a5);
    for (int i = 0; i < M; ++i) CHECK(rounded[i + 1] == b2nd_float_to_bf16(raw[i]));
  }
  uint16_t rhs[K * 9];
  static float product[M * 9];
  for (int n = 2; n <= 9; n += 7) {
    for (int j = 0; j < k; ++j)
      for (int c = 0; c < n; ++c)
        rhs[j * n + c] = x[j];
    b2nd_matmul_view b = {
        .ndim = 2, .typesize = 2, .shape = {k, n}, .strides = {2 * n, 2}, .data = rhs, .nbytes = sizeof(rhs)};
    b2nd_matmul_view out = {.ndim = 2,
                            .typesize = 4,
                            .shape = {M, n},
                            .strides = {4 * n, 4},
                            .data = product,
                            .nbytes = sizeof(product)};
    for (int mode = B2ND_BF16_AUTO; mode <= B2ND_BF16_FUSED; ++mode) {
      CHECK(b2nd_matmul_bf16_views(&av, &b, &out, NULL, (b2nd_bf16_mode)mode, &r) == 0);
      for (int i = 0; i < M; ++i)
        for (int c = 0; c < n; ++c)
          CHECK(product[i * n + c] == raw[i]);
    }
    // The logical right operand is transposed. The public result uses batch-first storage.
    b2nd_matmul_view wt = av;
    wt.shape[0] = k; wt.shape[1] = M;
    wt.strides[0] = 2; wt.strides[1] = 2*k;
    b2nd_matmul_view batch = b;
    batch.shape[0] = n; batch.shape[1] = k;
    batch.strides[0] = 2; batch.strides[1] = 2*n;
    int64_t dest_shape[] = {n, M};
    int32_t dest_chunk[] = {n, M}, dest_block[] = {1, 23};
    b2nd_context_t *dest_ctx = b2nd_create_ctx(&st, 2, dest_shape, dest_chunk, dest_block,
                                               dt, DTYPE_NUMPY_FORMAT, NULL, 0);
    b2nd_array_t *dest = NULL;
    CHECK(dest_ctx && b2nd_zeros(dest_ctx, &dest) == 0);
    b2nd_matmul_view yt = {.ndim=2, .typesize=2, .shape={n, M}, .strides={2*M, 2}, .array=dest};
    b2nd_matmul_options proj_opts = {.nthreads=4, .max_scratch_bytes=16};
    CHECK(b2nd_matmul_bf16_views(&batch, &wt, &yt, &proj_opts, B2ND_BF16_AUTO, &r) == 1);
    proj_opts.max_scratch_bytes = 4*1024*1024;
    for (int c = 0; c < n; ++c)
      for (int j = 0; j < k; ++j)
        rhs[j*n+c] = b2nd_float_to_bf16((float)(c+1) * b2nd_bf16_to_float(x[j]));
    CHECK(b2nd_matmul_bf16_views(&batch, &wt, &yt, &proj_opts, B2ND_BF16_AUTO, &r) == 0);
    CHECK(dest->sc->nchunks == 1);
    if (codec == BLOSC_CODEC_NF12) {
      if (r.matmul.execution.backend != B2_MATMUL_BACKEND_CBLAS || r.matmul.isolated_blas)
        CHECK(r.matmul.execution.tasks > 1 && r.matmul.execution.workers > 1);
      if (k % 8 == 0 && *(const uint8_t *)&one) CHECK(r.fused_blocks > 0);
    }
    CHECK(r.matmul.execution.scratch_bytes <= proj_opts.max_scratch_bytes);
    uint16_t got[M * 9];
    CHECK(b2nd_to_cbuffer(dest, got, sizeof(got)) == 0);
    for (int c = 0; c < n; ++c)
      for (int i = 0; i < M; ++i) CHECK(got[c*M+i] == b2nd_float_to_bf16(raw[i]*(c+1)));
    b2nd_free(dest);
    b2nd_free_ctx(dest_ctx);
    options.max_scratch_bytes = 16;
    product[0] = 123;
    CHECK(b2nd_matmul_bf16_views(&av, &b, &out, &options, B2ND_BF16_AUTO, &r) == 1 && product[0] == 123);
    const int axis = 1;
    CHECK(b2nd_tensordot_bf16(&av, &b, 1, &axis, &axis, &out, NULL, &r) < 0 && product[0] == 123);
  }
  options.max_scratch_bytes = 16;
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, &options, true, &r) == 1);
  // A rank-one matrix view could span several stored chunks within one row.
  int64_t length = k;
  int32_t chunk = 16, block = 8;
  b2nd_context_t *vctx = b2nd_create_ctx(&st, 1, &length, &chunk, &block, dt, DTYPE_NUMPY_FORMAT, NULL, 0);
  b2nd_array_t *vector = NULL;
  CHECK(vctx && b2nd_from_cbuffer(vctx, &vector, x, k * 2) == 0);
  av.array = vector;
  av.shape[0] = y.shape[0] = 1;
  actual[0] = 17;
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, NULL, true, &r) == 1 && actual[0] == 17);
  b2nd_free(vector);
  b2nd_free_ctx(vctx);
  b2nd_free(matrix);
  b2nd_free_ctx(ctx);
  return 0;
}

static int edge_cases(void) {
  uint16_t a[] = {0x3f80, 0x7f80, 0xff80, 0x7fc3}, one = 0x3f80;
  float result[4] = {17, 17, 17, 17};
  b2nd_matmul_view av = {
      .ndim = 2, .typesize = 2, .shape = {4, 1}, .strides = {2, 2}, .data = a, .nbytes = sizeof(a)};
  b2nd_matmul_view xv = {
      .ndim = 2, .typesize = 2, .shape = {1, 1}, .strides = {2, 0}, .data = &one, .nbytes = 2};
  b2nd_matmul_view y = {
      .ndim = 2, .typesize = 4, .shape = {4, 1}, .strides = {4, 0}, .data = result, .nbytes = sizeof(result)};
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, NULL, false, NULL) == 0);
  CHECK(result[0] == 1 && result[1] == INFINITY && result[2] == -INFINITY && isnan(result[3]));
  b2nd_matmul_view alias = av;
  CHECK(b2nd_gemv_bf16(&av, &xv, &alias, NULL, false, NULL) < 0 && a[0] == one);
  av.shape[1] = 0;
  xv.shape[0] = 0;
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, NULL, false, NULL) == 0);
  for (int i = 0; i < 4; ++i)
    CHECK(result[i] == 0);
  av.shape[0] = 0;
  y.shape[0] = 0;
  CHECK(b2nd_gemv_bf16(&av, &xv, &y, NULL, false, NULL) == 0);
  return 0;
}

/* BF16 dot hardware may flush a subnormal input even when the product is normal. */
static int subnormal_dot(void) {
  uint16_t a[33] = {0}, x[33] = {0};
  float value = 0;
  b2nd_matmul_view av = {
      .ndim = 2, .typesize = 2, .shape = {1, 33}, .strides = {66, 2}, .data = a, .nbytes = sizeof(a)};
  b2nd_matmul_view xv = {
      .ndim = 2, .typesize = 2, .shape = {33, 1}, .strides = {2, 0}, .data = x, .nbytes = sizeof(x)};
  b2nd_matmul_view y = {
      .ndim = 2, .typesize = 4, .shape = {1, 1}, .strides = {4, 0}, .data = &value, .nbytes = 4};
  for (int i = 0; i < 2; ++i) {
    a[7] = i ? b2nd_float_to_bf16(0x1p30f) : 1;
    x[7] = i ? 1 : b2nd_float_to_bf16(0x1p30f);
    CHECK(b2nd_gemv_bf16(&av, &xv, &y, NULL, true, NULL) == 0 && value == 0x1p-103f);
  }
  return 0;
}

static int tensor_axes(void) {
  uint16_t a[24], b[24];
  float sum = 0, expected = 0;
  b2nd_matmul_view left = {
      .ndim = 3, .typesize = 2, .shape = {2, 3, 4}, .strides = {24, 8, 2}, .data = a, .nbytes = sizeof(a)};
  b2nd_matmul_view right = {
      .ndim = 3, .typesize = 2, .shape = {4, 2, 3}, .strides = {12, 6, 2}, .data = b, .nbytes = sizeof(b)};
  b2nd_matmul_view out = {.ndim = 0, .typesize = 4, .data = &sum, .nbytes = 4};
  for (int i = 0; i < 24; ++i) {
    a[i] = b2nd_float_to_bf16((float)i);
    b[i] = b2nd_float_to_bf16((float)(i - 7));
  }
  for (int i = 0; i < 2; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 4; ++k)
        expected += b2nd_bf16_to_float(a[(i * 3 + j) * 4 + k]) * b2nd_bf16_to_float(b[(k * 2 + i) * 3 + j]);
  int la[] = {1, 0, 2}, ra[] = {2, 1, 0};
  CHECK(b2nd_tensordot_bf16(&left, &right, 3, la, ra, &out, NULL, NULL) == 0 && sum == expected);
  la[1] = la[0];
  CHECK(b2nd_tensordot_bf16(&left, &right, 3, la, ra, &out, NULL, NULL) < 0 && sum == expected);
  out.typesize = 0;
  CHECK(b2nd_tensordot_bf16(&left, &right, 3, la, ra, &out, NULL, NULL) < 0);
  return 0;
}

int main(void) {
  blosc2_init();
  CHECK(tensor_axes() == 0);
  CHECK(edge_cases() == 0);
  CHECK(subnormal_dot() == 0);
  for (unsigned i = 0; i <= 65535; ++i) {
    float f = b2nd_bf16_to_float((uint16_t)i);
    uint32_t bits;
    memcpy(&bits, &f, 4);
    CHECK(bits == i << 16);
    if (!isnan(f)) CHECK(b2nd_float_to_bf16(f) == i);
  }
  CHECK(b2nd_float_to_bf16(1.00390625f) == 0x3f80);
  CHECK(b2nd_float_to_bf16(-1.01171875f) == 0xbf82);
  CHECK(gemv(64, BLOSC_BLOSC2LZ) == 0);
  const char *name = NULL;
  if (blosc2_compcode_to_compname(BLOSC_CODEC_NF12, &name) >= 0 && name && !strcmp(name, "nf12")) {
    CHECK(gemv(64, BLOSC_CODEC_NF12) == 0);
    CHECK(gemv(65, BLOSC_CODEC_NF12) == 0);
  }
  blosc2_destroy();
  return 0;
}
