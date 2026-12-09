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

static int resident_gemv(int width, int vector_left, int transposed, int stored, int threads) {
  const int count = 513, inner = 517;
  int rows = vector_left ? inner : count, cols = vector_left ? count : inner;
  int leading = (transposed ? rows : cols)+3;
  size_t elements = (size_t)(transposed ? cols : rows)*leading+2;
  void *a = malloc(elements*width), *b = malloc((size_t)(2*inner+2)*width);
  void *c = malloc((size_t)(count+2)*width); CHECK(a && b && c);
  for (size_t i = 0; i < elements; ++i) assign(a,width,(int64_t)i,(int)(i%7)-3);
  for (int i = 0; i < 2*inner+2; ++i) assign(b,width,i,i%5-2);
  assign(c,width,0,123); assign(c,width,count+1,123);
  int64_t mshape[2] = {rows,cols}, vshape[2] = {vector_left ? 1 : inner,vector_left ? inner : 1};
  int64_t oshape[2] = {vector_left ? 1 : count,vector_left ? count : 1}, natural[1] = {count};
  b2nd_matmul_view matrix = view(a,elements*width,2,mshape,width);
  matrix.offset = (size_t)width;
  matrix.strides[0] = transposed ? width : leading*width;
  matrix.strides[1] = transposed ? leading*width : width;
  b2nd_matmul_view vector = view(b,(size_t)(2*inner+2)*width,2,vshape,width);
  b2nd_matmul_view out = view(c,(size_t)(count+2)*width,2,oshape,width); out.offset = (size_t)width;
  if (stored) { out.array = array(1,natural,width,NULL,1); out.offset = 0; CHECK(out.array); }
  b2nd_matmul_options options = {0}; options.nthreads = (int16_t)threads;
  for (int mode = 0; mode < 3; ++mode) {
    vector.offset = (size_t)(mode == 1 ? inner : 1)*width;
    vector.strides[vector_left ? 1 : 0] = (mode == 1 ? -1 : mode == 2 ? 2 : 1)*width;
    b2nd_matmul_view_report report;
    CHECK(b2nd_matmul_float_views(vector_left ? &vector : &matrix,vector_left ? &matrix : &vector,
                                  &out,&options,&report) == 0);
    CHECK(report.execution.workers <= (size_t)threads && report.execution.decodes == 0);
    if (!mode && report.execution.backend != B2_MATMUL_BACKEND_NAIVE) {
      CHECK(report.execution.gathered_bytes == 0);
      CHECK(report.execution.kernel_calls == report.execution.tasks);
      b2nd_matmul_options limited = options; limited.max_scratch_bytes = 100000;
      CHECK(b2nd_matmul_float_views(vector_left ? &vector : &matrix,vector_left ? &matrix : &vector,
                                    &out,&limited,&report) == 0);
      CHECK(report.execution.scratch_bytes <= 100000 && report.execution.gathered_bytes == 0);
    } else CHECK(report.execution.gathered_bytes > 0);
    if (stored) CHECK(b2nd_to_cbuffer(out.array,(uint8_t *)c+width,(int64_t)count*width) == 0);
    for (int i = 0; i < count; ++i) {
      double expected = 0;
      for (int k = 0; k < inner; ++k) {
        int row = vector_left ? k : i, col = vector_left ? i : k;
        int64_t ai = 1+row*(matrix.strides[0]/width)+col*(matrix.strides[1]/width);
        int bi = mode == 1 ? inner-k : 1+(mode == 2 ? 2 : 1)*k;
        expected += value(a,width,ai)*value(b,width,bi);
      }
      CHECK(value(c,width,1+i) == expected);
    }
    CHECK(value(c,width,0) == 123 && value(c,width,count+1) == 123);
    if (!mode && !stored) {
      double before = value(c,width,1);
      b2nd_matmul_view bad = matrix; bad.nbytes = bad.offset;
      CHECK(b2nd_matmul_float_views(vector_left ? &vector : &bad,vector_left ? &bad : &vector,
                                    &out,&options,NULL) == BLOSC2_ERROR_INVALID_PARAM);
      CHECK(value(c,width,1) == before);
    }
  }
  if (out.array) b2nd_free(out.array);
  free(a); free(b); free(c); return 0;
}

static int resident_gemv_batches(int width) {
  int64_t ashape[4] = {2,1,9,11}, bshape[4] = {1,3,11,1}, cshape[4] = {2,3,9,1};
  void *a = malloc(198*(size_t)width), *b = malloc(33*(size_t)width+3), *c = malloc(54*(size_t)width);
  CHECK(a && b && c);
  for (int i = 0; i < 198; ++i) assign(a,width,i,i%7-3);
  b2nd_matmul_view x = view(a,198*(size_t)width,4,ashape,width);
  x.offset = 99*(size_t)width; x.strides[0] = -99*width;
  b2nd_matmul_view y = view(b,33*(size_t)width+3,4,bshape,width);
  b2nd_matmul_view z = view(c,54*(size_t)width,4,cshape,width);
  b2nd_matmul_options options = {0}; options.nthreads = 4;
  for (int unaligned = 0; unaligned < 2; ++unaligned) {
    y.strides[1] = 11*width+unaligned;
    for (int j = 0; j < 3; ++j) for (int k = 0; k < 11; ++k) {
      union { float f; double d; } v = {.d = 0}; assign(&v,width,0,(j+k)%5-2);
      memcpy((uint8_t *)b+j*y.strides[1]+k*width,&v,(size_t)width);
    }
    b2nd_matmul_view_report report;
    CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
    if (!unaligned && report.execution.backend != B2_MATMUL_BACKEND_NAIVE)
      CHECK(report.execution.gathered_bytes == 0);
    else CHECK(report.execution.gathered_bytes > 0);
    for (int i = 0; i < 2; ++i) for (int j = 0; j < 3; ++j) for (int row = 0; row < 9; ++row) {
      double expected = 0;
      for (int k = 0; k < 11; ++k) expected += value(a,width,((1-i)*9+row)*11+k)*((j+k)%5-2);
      CHECK(value(c,width,(i*3+j)*9+row) == expected);
    }
  }
  free(a); free(b); free(c); return 0;
}

/* A single output tile spans four row bands, including the padded edge. */
static int row_bands(int width, bool contiguous_frame, bool tiled_blocks) {
  int64_t shape[] = {23, 17}, rhs_shape[] = {17, 7}, out_shape[] = {23, 7};
  int32_t chunks[] = {6, 17}, blocks[] = {3, tiled_blocks ? 5 : 17};
  void *a = malloc(23*17*(size_t)width), *b = malloc(17*7*(size_t)width);
  void *c = malloc(23*7*(size_t)width);
  CHECK(a && b && c);
  for (int i = 0; i < 23*17; ++i) assign(a,width,i,i%17-8);
  for (int i = 0; i < 17*7; ++i) assign(b,width,i,i%5-2);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS; cp.typesize = width; cp.clevel = 0;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.contiguous = contiguous_frame; storage.cparams = &cp;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage,2,shape,chunks,blocks,width == 4 ? "=f4" : "=f8",
                                        DTYPE_NUMPY_FORMAT,NULL,0);
  b2nd_array_t *matrix = NULL;
  CHECK(ctx && b2nd_from_cbuffer(ctx,&matrix,a,23*17*width) == 0);
  b2nd_free_ctx(ctx);
  b2nd_matmul_view x = view(NULL,0,2,shape,width); x.array = matrix;
  for (int n = 1; n <= 7; n += 6) {
    rhs_shape[1] = out_shape[1] = n;
    b2nd_matmul_view y = view(b,17*7*(size_t)width,2,rhs_shape,width);
    b2nd_matmul_view z = view(c,23*7*(size_t)width,2,out_shape,width);
    b2nd_matmul_view_report report;
    CHECK(b2nd_matmul_float_views(&x,&y,&z,NULL,&report) == 0);
    for (int i = 0; i < 23; ++i) for (int j = 0; j < n; ++j) {
      double sum = 0;
      for (int k = 0; k < 17; ++k) sum += value(a,width,i*17+k)*value(b,width,k*n+j);
      CHECK(value(c,width,i*n+j) == sum);
    }
    if (report.execution.backend != B2_MATMUL_BACKEND_NAIVE && !tiled_blocks) {
      CHECK(report.execution.gathered_bytes == 0 && report.execution.kernel_calls == 4);
      if (!contiguous_frame) CHECK(report.execution.decodes == 0);
    } else CHECK(report.execution.gathered_bytes != 0);
  }
  b2nd_free(matrix); free(a); free(b); free(c);
  return 0;
}

static int row_band_cache(int width) {
  enum { rows = 32, inner = 64, cols = 513 };
  int64_t a_shape[] = {rows, inner}, b_shape[] = {inner, cols}, c_shape[] = {rows, cols};
  int32_t chunks[] = {16, cols}, blocks[] = {4, cols};
  size_t b_bytes = inner*cols*(size_t)width;
  void *a = malloc(rows*inner*(size_t)width), *b = malloc(b_bytes);
  void *c = malloc(rows*cols*(size_t)width);
  CHECK(a && b && c);
  for (int i = 0; i < rows*inner; ++i) assign(a,width,i,i%5-2);
  for (int i = 0; i < inner*cols; ++i) assign(b,width,i,i%7-3);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS; cp.typesize = width; cp.clevel = 5;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS; storage.cparams = &cp;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage,2,b_shape,chunks,blocks,width == 4 ? "=f4" : "=f8",
                                        DTYPE_NUMPY_FORMAT,NULL,0);
  b2nd_array_t *matrix = NULL;
  CHECK(ctx && b2nd_from_cbuffer(ctx,&matrix,b,(int64_t)b_bytes) == 0);
  b2nd_free_ctx(ctx);
  b2nd_matmul_view x = view(a,rows*inner*(size_t)width,2,a_shape,width);
  b2nd_matmul_view y = view(NULL,0,2,b_shape,width); y.array = matrix;
  b2nd_matmul_view z = view(c,rows*cols*(size_t)width,2,c_shape,width);
  b2nd_matmul_options options = {0}; options.nthreads = 1;
  for (int limited = 0; limited < 2; ++limited) {
    options.max_scratch_bytes = limited ? 65536+(size_t)(rows*256+16*cols)*width : 0;
    b2nd_matmul_view_report report;
    CHECK(b2nd_matmul_float_views(&x,&y,&z,&options,&report) == 0);
    if (report.execution.backend == B2_MATMUL_BACKEND_NAIVE) break;
    CHECK(report.execution.gathered_bytes == 0);
    CHECK(report.execution.decodes == (limited ? 12 : 4));
    if (limited) CHECK(report.execution.scratch_bytes <= options.max_scratch_bytes);
    for (int i = 0; i < rows; ++i) for (int j = 0; j < cols; ++j) {
      double sum = 0;
      for (int k = 0; k < inner; ++k) sum += value(a,width,i*inner+k)*value(b,width,k*cols+j);
      CHECK(value(c,width,i*cols+j) == sum);
    }
  }
  b2nd_free(matrix); free(a); free(b); free(c);
  return 0;
}

int main(void) {
  blosc2_init();
  CHECK(resident_dot(4) == 0); CHECK(resident_dot(8) == 0);
  for (int width = 4; width <= 8; width += 4) {
    for (int left = 0; left < 2; ++left) for (int trans = 0; trans < 2; ++trans)
      for (int stored = 0; stored < 2; ++stored) for (int threads = 1; threads <= 4; threads += 3)
        CHECK(resident_gemv(width,left,trans,stored,threads) == 0);
    CHECK(resident_gemv_batches(width) == 0);
    CHECK(row_bands(width,false,false) == 0);
    CHECK(row_bands(width,true,false) == 0);
    CHECK(row_bands(width,false,true) == 0);
    CHECK(row_band_cache(width) == 0);
    b2nd_set_matmul_backend(B2_MATMUL_BACKEND_NAIVE);
    CHECK(resident_gemv(width,0,1,0,4) == 0); CHECK(resident_gemv(width,1,0,1,4) == 0);
    b2nd_set_matmul_backend(B2_MATMUL_BACKEND_AUTO);
    for (int storage = 0; storage < 8; ++storage) CHECK(batches(width,storage) == 0);
    CHECK(strided(width,0) == 0); CHECK(strided(width,1) == 0); CHECK(dot(width) == 0);
  }
  blosc2_destroy();
  puts("standalone strided/batched float32/64 views: passed");
  return 0;
}
