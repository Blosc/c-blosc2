/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#undef NDEBUG
#include "b2nd-metal.h"
#include "b2nd-private.h"
#include "blizz-nf12.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

enum { M = 95, K = 128, B = 8, CHUNK = 32, BLOCK = 16 };
static uint16_t source[M*K];

static b2nd_array_t *compress_weights(void) {
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 2;
  cp.compcode = BLOSC_BLIZZ;
  cp.clevel = 1;
  cp.splitmode = BLOSC_NEVER_SPLIT;
  memset(cp.filters, 0, sizeof(cp.filters));
  blosc2_storage storage = {.contiguous=true, .cparams=&cp};
  int64_t shape[] = {M,K};
  int32_t chunks[] = {CHUNK,K}, blocks[] = {BLOCK,K};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks,
                                        "<bfloat16", DTYPE_NUMPY_FORMAT, NULL, 0);
  b2nd_array_t *a = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &a, source, sizeof(source)) == 0);
  b2nd_free_ctx(ctx);
  return a;
}

static void check(const b2nd_metal_weights *raw, const b2nd_metal_weights *packed, int batch, int first) {
  uint16_t x[B*K+1] = {0};
  float cpu[M*B+2] = {0}, y[M*B+2] = {0}, z[M*B+2] = {0};
  bool transpose = batch > 1 || first >= 0;
  b2nd_matmul_view v = {.data=x, .nbytes=sizeof(x), .offset=2, .typesize=2, .ndim=2,
                         .shape={transpose ? batch : K, transpose ? K : 1}, .strides={transpose ? 2*K : 2,2}};
  b2nd_matmul_view out = {.data=y, .nbytes=sizeof(y), .offset=4, .typesize=4, .ndim=2,
                           .shape={transpose ? batch : M, transpose ? M : 1}, .strides={transpose ? 4*M : 4,4}};
  for (int i = 0; i < batch*K; ++i)
    x[i+1] = b2nd_float_to_bf16(first >= 0 ? (i%K == first + i/K) : (i*37%113 - 56)/16.f);
  b2nd_metal_report r;
  assert(b2nd_metal_project(raw, transpose, &v, &out, NULL, &r) == 0 && r.used_metal);
  assert(!r.bf16.fused_blocks && r.bf16.matmul.execution.kernel_calls == 1);
  out.data = z;
  assert(b2nd_metal_project(packed, transpose, &v, &out, NULL, &r) == 0 && r.used_metal);
  assert(r.bf16.fused_blocks == 6 && !r.bf16.buffered_blocks);
  assert(!memcmp(y, z, sizeof(y)) && z[0] == 0 && z[batch*M+1] == 0);
  out.data = cpu;
  b2nd_set_matmul_backend(B2_MATMUL_BACKEND_NAIVE);
  assert(b2nd_metal_project(packed, transpose, &v, &out, NULL, &r) == 0 && !r.used_metal);
  b2nd_set_matmul_backend(B2_MATMUL_BACKEND_AUTO);
  for (int j = 0; j < batch; ++j) {
    for (int i = 0; i < M; ++i) {
      double sum = 0, scale = 0;
      for (int k = 0; k < K; ++k) {
        double product = (double)b2nd_bf16_to_float(source[i*K+k]) * b2nd_bf16_to_float(x[1+j*K+k]);
        sum += product;
        scale += fabs(product);
      }
      assert(fabs(z[1+j*M+i] - sum) <= 1e-6 * scale);
      assert(fabs(cpu[1+j*M+i] - sum) <= 1e-6 * scale);
      if (first >= 0) assert(z[1+j*M+i] == b2nd_bf16_to_float(source[i*K+first+j]));
    }
  }
}

static void check_frame(b2nd_matmul_view w) {
  uint8_t *chunk;
  const uint8_t *stream;
  bool owned, special;
  int bytes, size = blosc2_schunk_get_chunk(w.array->sc, 0, &chunk, &owned);
  assert(size > 0 && !owned);
  assert(!b2nd_nf12_stream(chunk, size, CHUNK*K*2, BLOCK*K*2, 0, &stream, &bytes, &special));
  nf12_block b;
  assert(!nf12_open(&b, stream, bytes, BLOCK*K*2) && b.nescapes && !nf12_load32(b.groups));
  b2nd_metal_weights *bad = NULL;
  uint8_t *p = (uint8_t *)stream;
  uint8_t tag = p[-1], base = p[1];
  p[-1] = 0;
  assert(b2nd_metal_prepare(&w, &bad) == 1 && !bad);
  p[-1] = tag;
  p[1] = 1;
  assert(b2nd_metal_prepare(&w, &bad) == 1 && !bad);
  p[1] = base;
  p[-5] ^= 1;  // Truncate or extend this slot by one byte.
  assert(b2nd_metal_prepare(&w, &bad) == BLOSC2_ERROR_DATA && !bad);
  p[-5] ^= 1;
  ((uint8_t *)b.escapes)[1] = 0x7f;
  assert(b2nd_metal_prepare(&w, &bad) == 1 && !bad);
  ((uint8_t *)b.escapes)[1] = 0x80;
  memset((uint8_t *)b.groups + 4, 0xff, 4);
  assert(b2nd_metal_prepare(&w, &bad) == BLOSC2_ERROR_DATA && !bad);
}

static void check_fallback(const b2nd_metal_weights *packed) {
  uint16_t x[K] = {0x3f80};
  float y[M] = {17};
  b2nd_matmul_view v = {.data=x, .nbytes=sizeof(x), .typesize=2, .ndim=2, .shape={K,1}, .strides={2,2}};
  b2nd_matmul_view out = {.data=y, .nbytes=sizeof(y), .typesize=4, .ndim=2, .shape={M,1}, .strides={4,4}};
  b2nd_matmul_options options = {.max_scratch_bytes=1};
  b2nd_metal_report r;
  assert(b2nd_metal_project(packed, false, &v, &out, &options, &r) == 1 && !r.used_metal && y[0] == 17);
  options.max_scratch_bytes = sizeof(x) + sizeof(y) + 2*sizeof(uint32_t);
  assert(!b2nd_metal_project(packed, false, &v, &out, &options, &r) && r.used_metal);
  assert(r.bf16.matmul.execution.scratch_bytes == options.max_scratch_bytes);
  y[0] = 17;
  options.nthreads = -1;
  assert(b2nd_metal_project(packed, false, &v, &out, &options, &r) < 0 && y[0] == 17);
  v.data = y;
  assert(b2nd_metal_project(packed, false, &v, &out, NULL, &r) < 0 && y[0] == 17);
  v.data = x;
  x[0] = 0x7fc0;
  assert(!b2nd_metal_project(packed, false, &v, &out, NULL, &r) && !r.used_metal && isnan(y[1]));
  x[0] = 0x3f80;
  uint16_t rounded[M];
  out.data = rounded;
  out.nbytes = sizeof(rounded);
  out.typesize = out.strides[0] = out.strides[1] = 2;
  assert(!b2nd_metal_project(packed, false, &v, &out, NULL, &r) && !r.used_metal);
  assert(rounded[1] == source[K]);
  // A non-specialized batch and a negative stride both belong on the CPU.
  v = (b2nd_matmul_view){.data=x, .nbytes=sizeof(x), .offset=2*(K-1), .typesize=2,
                          .ndim=2, .shape={3,K}, .strides={0,-2}};
  float batch[3*M];
  out = (b2nd_matmul_view){.data=batch, .nbytes=sizeof(batch), .typesize=4, .ndim=2,
                            .shape={3,M}, .strides={4*M,4}};
  assert(!b2nd_metal_project(packed, true, &v, &out, NULL, &r) && !r.used_metal);
  assert(batch[2*M] == b2nd_bf16_to_float(source[K-1]));
  v.shape[0] = out.shape[0] = 0;
  assert(!b2nd_metal_project(packed, true, &v, &out, NULL, &r) && !r.used_metal);
}

static void *concurrent(void *packed) {
  uint16_t x[K] = {0};
  float y[M];
  b2nd_matmul_view v = {.data=x, .nbytes=sizeof(x), .typesize=2, .ndim=2, .shape={K,1}, .strides={2,2}};
  b2nd_matmul_view out = {.data=y, .nbytes=sizeof(y), .typesize=4, .ndim=2, .shape={M,1}, .strides={4,4}};
  for (int i = 1; i < 6; ++i) {
    x[i-1] = 0;
    x[i] = 0x3f80;
    b2nd_metal_report r;
    assert(!b2nd_metal_project(packed, false, &v, &out, NULL, &r) && r.used_metal);
    for (int j = 0; j < M; ++j) assert(y[j] == b2nd_bf16_to_float(source[j*K+i]));
  }
  return NULL;
}

int main(void) {
  blosc2_init();
  uint32_t seed = 41;
  for (int i = 0; i < M*K; ++i) {
    seed = seed * 1664525u + 1013904223u;
    source[i] = (uint16_t)(0x3c00 | ((seed >> 16) & 0x83ff));
  }
  source[0] = 0x8000;
  source[1] = 0;
  uint16_t padded[M*K+1];
  memcpy(padded+1, source, sizeof(source));
  b2nd_matmul_view w = {.data=padded, .nbytes=sizeof(padded), .offset=2, .typesize=2, .ndim=2,
                         .shape={M,K}, .strides={2*K,2}};
  b2nd_metal_weights *raw = NULL, *packed = NULL;
  w.nbytes--;
  assert(b2nd_metal_prepare(&w, &raw) == BLOSC2_ERROR_INVALID_PARAM && !raw);
  w.nbytes++;
  if (!b2nd_metal_available()) {
    fprintf(stderr, "No supported Apple GPU\n");
    blosc2_destroy();
    return 77;
  }
  assert(b2nd_metal_prepare(&w, &raw) == 0);
  assert(b2nd_metal_bytes(raw) == sizeof(source));
  memset(padded, 0, sizeof(padded));
  padded[1] = 1;
  assert(b2nd_metal_prepare(&w, &packed) == 1 && !packed);
  w.data = NULL;
  w.offset = 0;
  w.array = compress_weights();
  assert(b2nd_metal_prepare(&w, &packed) == 0);
  assert(b2nd_metal_bytes(packed) < sizeof(source));
  check_frame(w);
  b2nd_free(w.array);
  pthread_t threads[4];
  for (int i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, concurrent, packed));
  for (int i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
  check_fallback(packed);
  for (int b = 1; b <= B; b *= 2) check(raw, packed, b, -1);
  // One-hot batches expose each reconstructed weight without rounding.
  for (int k = 0; k < K; k += B) check(raw, packed, B, k);
  check(raw, packed, 1, 0);
  b2nd_metal_free(packed);
  b2nd_metal_free(raw);
  // A later non-NF12 block declines the whole matrix.
  memset(source + CHUNK*K, 0, BLOCK*K*sizeof(*source));
  w.array = compress_weights();
  assert(b2nd_metal_prepare(&w, &packed) == 1 && !packed);
  b2nd_free(w.array);
  blosc2_destroy();
  return 0;
}
