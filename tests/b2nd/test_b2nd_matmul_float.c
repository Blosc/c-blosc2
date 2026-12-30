/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static b2nd_array_t *array(int m, int n, int width, int side, int threads, bool frame, const void *data) {
  int64_t shape[2] = {m,n};
  int32_t chunks[2] = {side == 1 ? 17 : 23, side == 1 ? 19 : 29};
  int32_t blocks[2] = {7, 11};
  char dtype[] = "=f8"; dtype[2] = (char)('0'+width);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS; cp.typesize = width; cp.nthreads = threads;
  cp.compcode = BLOSC_LZ4; cp.clevel = 1;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS; dp.nthreads = threads;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cp; storage.dparams = &dp; storage.contiguous = frame;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, dtype, DTYPE_NUMPY_FORMAT, NULL, 0);
  b2nd_array_t *a = NULL;
  int rc = data ? b2nd_from_cbuffer(ctx, &a, data, (int64_t)m*n*width) : b2nd_zeros(ctx, &a);
  b2nd_free_ctx(ctx);
  return rc < 0 ? NULL : a;
}

static double value(const void *p, int width, size_t i) {
  return width == 4 ? ((const float *)p)[i] : ((const double *)p)[i];
}

static int product(int width, int resident, int threads, int m, int k, int n, bool frame) {
  size_t na = (size_t)m*k, nb = (size_t)k*n, nc = (size_t)m*n;
  void *a = calloc(na+1, (size_t)width), *b = calloc(nb+1, (size_t)width), *c = calloc(nc+1, (size_t)width);
  CHECK(a && b && c);
  for (size_t i = 0; i < na; ++i) {
    double v = ((int)(i%31)-15)/7.0;
    if (width == 4) ((float *)a)[i] = (float)v; else ((double *)a)[i] = v;
  }
  for (size_t i = 0; i < nb; ++i) {
    double v = ((int)(i%23)-11)/13.0;
    if (width == 4) ((float *)b)[i] = (float)v; else ((double *)b)[i] = v;
  }
  b2nd_array_t *aa = array(m,k,width,1,threads,frame,a);
  b2nd_array_t *bb = array(k,n,width,2,threads,frame,b);
  b2nd_array_t *cc = array(m,n,width,0,threads,frame,NULL);
  CHECK(aa && bb && cc);
  b2nd_matmul_source left = {0}, right = {0};
  left.array = resident & 1 ? NULL : aa; left.data = a; left.nbytes = na*width;
  left.shape[0] = m; left.shape[1] = k; left.typesize = width;
  right.array = resident & 2 ? NULL : bb; right.data = b; right.nbytes = nb*width;
  right.shape[0] = k; right.shape[1] = n; right.typesize = width;
  b2nd_matmul_report report;
  b2nd_matmul_options options = {0}; options.nthreads = (int16_t)threads;
  CHECK(b2nd_matmul_float(&left, &right, cc, &options, &report) == 0);
  CHECK(report.scratch_bytes <= 64*1024*1024);
  CHECK(report.workers <= (size_t)threads);
  if (nc) {
    CHECK(report.tasks == (size_t)cc->sc->nchunks);
    CHECK(report.gemv == (m == 1 || n == 1));
  }
  CHECK(b2nd_to_cbuffer(cc, c, (int64_t)nc*width) == 0);
  for (int i = 0; i < m; ++i) for (int j = 0; j < n; ++j) {
    long double expected = 0, magnitude = 0;
    for (int p = 0; p < k; ++p) {
      long double term = (long double)value(a,width,(size_t)i*k+p)*value(b,width,(size_t)p*n+j);
      expected += term; magnitude += fabsl(term);
    }
    long double tolerance = (width == 4 ? FLT_EPSILON : DBL_EPSILON)*(k+2)*(magnitude+1);
    CHECK(fabsl(value(c,width,(size_t)i*n+j)-expected) <= tolerance);
  }
  if (k > 1000 && m && n) {
    options.max_scratch_bytes = 300000;
    CHECK(b2nd_matmul_float(&left, &right, cc, &options, &report) == 0);
    CHECK(report.scratch_bytes <= options.max_scratch_bytes);
    options.max_scratch_bytes = 0;
  }
  if (m && n) {
    options.max_scratch_bytes = 1;
    CHECK(b2nd_matmul_float(&left, &right, cc, &options, NULL) == 1);
    void *unchanged = calloc(nc, (size_t)width); CHECK(unchanged);
    CHECK(b2nd_to_cbuffer(cc, unchanged, (int64_t)nc*width) == 0);
    CHECK(memcmp(c, unchanged, nc*width) == 0); free(unchanged);
    options.max_scratch_bytes = 0;
  }
  if (na && (resident & 1)) {
    left.nbytes--;
    CHECK(b2nd_matmul_float(&left, &right, cc, &options, NULL) == BLOSC2_ERROR_INVALID_PARAM);
  }
  b2nd_free(aa); b2nd_free(bb); b2nd_free(cc); free(a); free(b); free(c);
  return 0;
}

static int invalid_inputs(void) {
  b2nd_array_t *a = array(7,7,8,1,1,false,NULL);
  b2nd_matmul_source s = {0}; s.array = a;
  CHECK(a);
  CHECK(b2nd_matmul_float(&s, &s, a, NULL, NULL) == BLOSC2_ERROR_INVALID_PARAM);
  CHECK(b2nd_matmul_float(NULL, &s, a, NULL, NULL) == BLOSC2_ERROR_INVALID_PARAM);
  b2nd_free(a);
  return 0;
}

int main(void) {
  blosc2_init();
  for (int backend = B2_MATMUL_BACKEND_AUTO; backend <= B2_MATMUL_BACKEND_NAIVE; ++backend) {
    b2nd_set_matmul_backend(backend);
    for (int width = 4; width <= 8; width += 4) for (int resident = 0; resident < 4; ++resident)
      for (int threads = 1; threads <= 4; threads += 3) {
        CHECK(product(width,resident,threads,39,53,47,false) == 0);
        CHECK(product(width,resident,threads,67,1031,1,false) == 0);
        CHECK(product(width,resident,threads,1,1031,43,false) == 0);
      }
  }
  b2nd_set_matmul_backend(B2_MATMUL_BACKEND_AUTO);
  CHECK(product(8,0,4,29,53,31,true) == 0);
  CHECK(product(4,0,1,3,0,7,false) == 0);
  CHECK(product(8,3,1,0,3,7,false) == 0);
  CHECK(product(8,3,1,3,7,0,false) == 0);
  CHECK(invalid_inputs() == 0);
  blosc2_destroy();
  puts("standalone float32/64 GEMM/GEMV: passed");
  return 0;
}
