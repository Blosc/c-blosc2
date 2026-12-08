/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); return 1; } } while (0)

static b2nd_matmul_view view(void *data, size_t bytes, int ndim, const int64_t *shape, int width) {
  b2nd_matmul_view v = {0}; v.data = data; v.nbytes = bytes; v.ndim = (int8_t)ndim; v.typesize = width;
  int64_t stride = width;
  for (int d = ndim; d-- > 0;) { v.shape[d] = shape[d]; v.strides[d] = stride; stride *= shape[d]; }
  return v;
}

static b2nd_array_t *array(int ndim, const int64_t *shape, int width, const void *data, int side) {
  int32_t chunks[B2ND_MAX_DIM], blocks[B2ND_MAX_DIM]; int64_t count = 1;
  for (int d = 0; d < ndim; ++d) {
    chunks[d] = d < ndim-2 ? 2 : side ? 7 : 5;
    blocks[d] = d < ndim-2 ? 1 : 3;
    count *= shape[d];
  }
  char dtype[] = "=f8"; dtype[2] = (char)('0'+width);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS; cp.typesize = width; cp.nthreads = 4;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS; storage.cparams = &cp;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage,(int8_t)ndim,shape,chunks,blocks,dtype,DTYPE_NUMPY_FORMAT,NULL,0);
  b2nd_array_t *out = NULL;
  int rc = data ? b2nd_from_cbuffer(ctx,&out,data,count*width) : b2nd_zeros(ctx,&out);
  b2nd_free_ctx(ctx);
  return rc < 0 ? NULL : out;
}

static double value(const void *p, int width, int64_t i) {
  return width == 4 ? ((const float *)p)[i] : ((const double *)p)[i];
}
static void assign(void *p, int width, int64_t i, double x) {
  if (width == 4) ((float *)p)[i] = (float)x; else ((double *)p)[i] = x;
}

static int batches(int width, int resident) {
  int64_t ashape[4] = {2,1,7,9}, bshape[4] = {1,3,9,5}, cshape[4] = {2,3,7,5};
  void *a = malloc(126*(size_t)width), *b = malloc(135*(size_t)width), *c = malloc(210*(size_t)width);
  CHECK(a && b && c);
  for (int i = 0; i < 126; ++i) assign(a,width,i,i%7-3);
  for (int i = 0; i < 135; ++i) assign(b,width,i,i%5-2);
  b2nd_array_t *aa = array(4,ashape,width,a,1), *bb = array(4,bshape,width,b,0), *cc = array(4,cshape,width,NULL,1);
  CHECK(aa && bb && cc);
  b2nd_matmul_view x = view(a,126*(size_t)width,4,ashape,width);
  b2nd_matmul_view y = view(b,135*(size_t)width,4,bshape,width);
  b2nd_matmul_view z = view(c,210*(size_t)width,4,cshape,width);
  if (!(resident&1)) x.array = aa;
  if (!(resident&2)) y.array = bb;
  if (!(resident&4)) z.array = cc;
  b2nd_matmul_options options = {0}; options.nthreads = 4;
  b2nd_matmul_view_report report;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
  CHECK(report.execution.workers <= 4 && report.execution.scratch_bytes <= 64*1024*1024);
  if (z.array) CHECK(b2nd_to_cbuffer(cc,c,210*width) == 0);
  for (int i = 0; i < 2; ++i) for (int j = 0; j < 3; ++j)
    for (int m = 0; m < 7; ++m) for (int n = 0; n < 5; ++n) {
      double expected = 0;
      for (int k = 0; k < 9; ++k) expected += value(a,width,(i*7+m)*9+k)*value(b,width,(j*9+k)*5+n);
      CHECK(value(c,width,((i*3+j)*7+m)*5+n) == expected);
    }
  options.nthreads = 1;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
  size_t maximum = (x.array ? (size_t)aa->sc->nchunks : 0)+(y.array ? (size_t)bb->sc->nchunks : 0);
  CHECK(report.execution.decodes <= maximum);
  z.shape[1] = 4;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,NULL) == BLOSC2_ERROR_INVALID_PARAM);
  b2nd_free(aa); b2nd_free(bb); b2nd_free(cc); free(a); free(b); free(c);
  return 0;
}

static int strided(int width, int compressed) {
  int64_t ashape[2] = {9,7}, bshape[2] = {9,5}, cshape[2] = {7,5};
  void *a = malloc(63*(size_t)width), *b = malloc(45*(size_t)width), *c = malloc(35*(size_t)width);
  CHECK(a && b && c);
  for (int i = 0; i < 63; ++i) assign(a,width,i,i%7-3);
  for (int i = 0; i < 45; ++i) assign(b,width,i,i%5-2);
  b2nd_array_t *aa = array(2,ashape,width,a,1), *bb = array(2,bshape,width,b,0);
  CHECK(aa && bb);
  b2nd_matmul_view x = view(a,63*(size_t)width,2,ashape,width);
  b2nd_matmul_view y = view(b,45*(size_t)width,2,bshape,width);
  b2nd_matmul_view z = view(c,35*(size_t)width,2,cshape,width);
  x.shape[0] = 7; x.shape[1] = 9; x.strides[0] = width; x.strides[1] = -7*width; x.offset = 56*(size_t)width;
  if (compressed) { x.array = aa; y.array = bb; }
  x.strides[1] = 7*width; x.offset = 0;
  b2nd_matmul_view_report report;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,&report) == 0);
  if (!compressed && report.execution.backend != B2_MATMUL_BACKEND_NAIVE) CHECK(report.execution.gathered_bytes == 0);
  for (int m = 0; m < 7; ++m) for (int n = 0; n < 5; ++n) {
    double expected = 0;
    for (int k = 0; k < 9; ++k) expected += value(a,width,k*7+m)*value(b,width,k*5+n);
    CHECK(value(c,width,m*5+n) == expected);
  }
  x.strides[1] = -7*width; x.offset = 56*(size_t)width;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,NULL) == 0);
  for (int m = 0; m < 7; ++m) for (int n = 0; n < 5; ++n) {
    double expected = 0;
    for (int k = 0; k < 9; ++k) expected += value(a,width,(8-k)*7+m)*value(b,width,k*5+n);
    CHECK(value(c,width,m*5+n) == expected);
  }
  x.offset = 0;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,NULL) == BLOSC2_ERROR_INVALID_PARAM);
  x.offset = 56*(size_t)width; x.strides[1] = INT64_MIN;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,NULL) == BLOSC2_ERROR_INVALID_PARAM);
  x.strides[1] = -7*width; z.data = a;
  if (!compressed) CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,NULL) == BLOSC2_ERROR_INVALID_PARAM);
  b2nd_free(aa); b2nd_free(bb); free(a); free(b); free(c);
  return 0;
}

static int dot(int width) {
  int64_t shape[1] = {3}, xshape[3] = {3,1,11}, yshape[3] = {1,11,1}, zshape[3] = {3,1,1};
  uint8_t a[33*8], b[11*8], result[3*8];
  for (int i = 0; i < 33; ++i) assign(a,width,i,i%7-3);
  for (int i = 0; i < 11; ++i) assign(b,width,i,i%5-2);
  b2nd_array_t *out = array(1,shape,width,NULL,1); CHECK(out);
  b2nd_matmul_view x = view(a,33*(size_t)width,3,xshape,width);
  b2nd_matmul_view y = view(b,11*(size_t)width,3,yshape,width);
  b2nd_matmul_view z = view(result,3*(size_t)width,3,zshape,width); z.array = out;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,NULL) == 0);
  CHECK(b2nd_to_cbuffer(out,result,3*width) == 0);
  for (int row = 0; row < 3; ++row) {
    double expected = 0;
    for (int k = 0; k < 11; ++k) expected += value(a,width,row*11+k)*value(b,width,k);
    CHECK(value(result,width,row) == expected);
  }
  b2nd_free(out);
  return 0;
}

static int resident_dot(int width) {
  const int count = 1048579;
  void *a = malloc((size_t)count*width+1); CHECK(a);
  for (int i = 0; i < count; ++i) assign(a,width,i,i%7-3);
  uint8_t bytes[9] = {0};
  int64_t ashape[2] = {1,count}, bshape[2] = {count,1}, cshape[2] = {1,1};
  b2nd_matmul_view x = view(a,(size_t)count*width,2,ashape,width);
  b2nd_matmul_view y = view(a,(size_t)count*width,2,bshape,width);
  b2nd_matmul_view z = view(bytes,sizeof(bytes),2,cshape,width); z.offset = 1;
  b2nd_matmul_view_report report;
  b2nd_matmul_options options = {0}; options.nthreads = 1;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
  double expected = 0;
  for (int i = 0; i < count; ++i) expected += (i%7-3)*(i%7-3);
  union { float f; double d; } got = {0}; memcpy(&got,bytes+1,(size_t)width);
  CHECK((width == 4 ? got.f : got.d) == expected);
  CHECK(report.execution.gathered_bytes == 0 && report.execution.kernel_calls == 1);
  CHECK(report.execution.scratch_bytes < 1024);
  options.nthreads = 4;
  for (int repeat = 0; repeat < 3; ++repeat) {
    CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
    CHECK(report.execution.workers <= 4 && report.execution.gathered_bytes == 0);
    memcpy(&got,bytes+1,(size_t)width);
    CHECK((width == 4 ? got.f : got.d) == expected);
  }
  x.data = y.data = NULL; x.nbytes = y.nbytes = 0;
  x.shape[1] = y.shape[0] = 0;
  CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
  memcpy(&got,bytes+1,(size_t)width);
  CHECK((width == 4 ? got.f : got.d) == 0);
  free(a); return 0;
}

int main(void) {
  blosc2_init();
  CHECK(resident_dot(4) == 0); CHECK(resident_dot(8) == 0);
  for (int width = 4; width <= 8; width += 4) {
    for (int storage = 0; storage < 8; ++storage) CHECK(batches(width,storage) == 0);
    CHECK(strided(width,0) == 0); CHECK(strided(width,1) == 0); CHECK(dot(width) == 0);
  }
  blosc2_destroy();
  puts("standalone strided/batched float32/64 views: passed");
  return 0;
}
