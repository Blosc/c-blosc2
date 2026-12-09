/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include "b2nd-blas.h"
#include "b2nd-private.h"
#include "blosc-checked.h"
#include "blosc-parallel.h"
#include "context.h"
#include "frame.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MATMUL_TILE 256
#define MATMUL_INNER 512
#define MATMUL_WORKERS 32
#define ND B2ND_MATMUL_MAX_DIM

typedef struct {
  b2nd_matmul_view view;
  b2nd_field_reader_t *reader;
  int leading, band_axis;
  int64_t band_size, chunk;
  const uint8_t *payload;
} matrix_reader;

typedef struct {
  matrix_reader left, right;
  b2nd_matmul_view out;
  uint8_t *scratch, *a, *b, *c, *logical, *physical, *encoded;
  blosc2_context *compressor;
  int64_t start[ND], extent[ND], inner;
  int width, backend, status, cbytes, tile_m, tile_n, tile_k, vector_leading;
  bool direct_gemv, vector_transpose, row_bands;
  int output_axes[B2ND_MAX_DIM];
  size_t calls, gathered;
} matrix_job;

typedef struct {
  const uint8_t *left, *right;
  int64_t length;
  union { float f; double d; } sum;
  size_t calls;
  int width, backend, status;
} dot_job;

static void resident_dot_job(void *opaque) {
  dot_job *job = opaque;
  int previous = b2nd_blas_thread_enter(job->backend);
  if (previous < 0) { job->status = BLOSC2_ERROR_FAILURE; return; }
  job->sum.d = 0.0;
  for (int64_t start = 0; start < job->length;) {
    int count = job->length-start > INT_MAX ? INT_MAX : (int)(job->length-start);
    b2nd_blas_multiply(job->backend,job->width,1,count,1,
        job->left+(size_t)start*job->width,job->right+(size_t)start*job->width,&job->sum);
    job->calls++; start += count;
  }
  b2nd_blas_thread_leave(job->backend,previous);
}

static int float_width(const b2nd_array_t *a) {
  if (!a || !a->sc || !a->dtype || a->ndim < 0 || a->ndim > B2ND_MAX_DIM ||
      a->dtype_format != DTYPE_NUMPY_FORMAT) return 0;
  const uint16_t one = 1;
  const char *d = a->dtype;
  if (*d == '=' || *d == (*(const uint8_t *)&one ? '<' : '>')) ++d;
  if (strlen(d) != 2 || *d != 'f' || (d[1] != '4' && d[1] != '8') ||
      d[1]-'0' != a->sc->typesize) return 0;
  return a->sc->typesize;
}

static size_t magnitude(int64_t stride) {
  return stride < 0 ? (size_t)(-(stride+1))+1 : (size_t)stride;
}

static bool view_valid(b2nd_matmul_view *v, int width) {
  if (v->ndim < 2 || v->ndim > ND || v->typesize != width) return false;
  if (v->array) {
    if (float_width(v->array) != width || v->array->nitems < 0 ||
        (uint64_t)v->array->nitems > SIZE_MAX/(size_t)width) return false;
    v->nbytes = (size_t)v->array->nitems*width;
    if (v->offset % width) return false;
    for (int d = 0; d < v->ndim; ++d) if (v->strides[d] % width) return false;
  }
  size_t items = 1;
  for (int d = 0; d < v->ndim; ++d)
    if (v->shape[d] < 0 || (uint64_t)v->shape[d] > SIZE_MAX ||
        !blosc2_checked_mul_size(items, (size_t)v->shape[d], &items)) return false;
  if (v->offset > v->nbytes || (!v->array && items && !v->data)) return false;
  if (!items) return true;
  size_t low = v->offset, high = v->offset;
  for (int d = 0; d < v->ndim; ++d) {
    size_t span;
    uint64_t mag = v->strides[d] < 0 ? (uint64_t)(-(v->strides[d]+1))+1 : (uint64_t)v->strides[d];
    if (mag > SIZE_MAX) return false;
    if (!blosc2_checked_mul_size((size_t)(v->shape[d]-1), magnitude(v->strides[d]), &span)) return false;
    if (v->strides[d] < 0) {
      if (span > low) return false;
      low -= span;
    } else {
      if (span > v->nbytes-high) return false;
      high += span;
    }
  }
  return (size_t)width <= v->nbytes-high;
}

static bool contiguous(const b2nd_matmul_view *v) {
  size_t stride = (size_t)v->typesize;
  for (int d = v->ndim; d-- > 0;) {
    if (v->shape[d] > 1 && (v->strides[d] < 0 || (uint64_t)v->strides[d] != stride)) return false;
    if (!blosc2_checked_mul_size(stride, (size_t)v->shape[d], &stride)) return false;
  }
  return true;
}

static bool aliases(const b2nd_matmul_view *src, const b2nd_matmul_view *dst) {
  if (src->array && dst->array) {
    if (src->array->sc == dst->array->sc) return true;
    const char *a = src->array->sc->storage->urlpath, *b = dst->array->sc->storage->urlpath;
    return a && b && strcmp(a,b) == 0;
  }
  if (!src->array && !dst->array && src->nbytes && dst->nbytes) {
    uintptr_t a = (uintptr_t)src->data, b = (uintptr_t)dst->data;
    return a <= b ? b-a < src->nbytes : a-b < dst->nbytes;
  }
  return false;
}

static bool native_storage(const b2nd_array_t *a) {
  if (!a) return true;
  blosc2_dparams dp;
  if (a->sc->compcode > BLOSC_ZSTD ||
      blosc2_ctx_get_dparams(a->sc->dctx, &dp) < 0 || dp.postfilter) return false;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) if (a->sc->filters[i] > BLOSC_DELTA) return false;
  const blosc2_frame_s *f = (const blosc2_frame_s *)a->sc->frame;
  return !f || (!f->locking && f->schunk == a->sc);
}

static size_t advance(size_t offset, int64_t coord, int64_t stride) {
  size_t span = (size_t)coord*magnitude(stride);
  return stride < 0 ? offset-span : offset+span;
}

static size_t batch_offset(const b2nd_matmul_view *v, const int64_t *coords, int out_ndim) {
  size_t byte = v->offset;
  for (int d = 0; d < v->ndim-2; ++d)
    byte = advance(byte, v->shape[d] == 1 ? 0 : coords[d+out_ndim-v->ndim], v->strides[d]);
  return byte;
}

static inline void copy_value(void *out, const void *in, int width) {
  if (width == 4) memcpy(out,in,4); else memcpy(out,in,8);
}

static int read_panel(matrix_reader *r, size_t base, int64_t row, int64_t col,
                      int rows, int cols, void *dst, int width) {
  const b2nd_matmul_view *v = &r->view;
  int m = v->ndim-2, n = m+1;
  base = advance(advance(base,row,v->strides[m]),col,v->strides[n]);
  if ((cols == 1 || v->strides[n] == width) && (rows == 1 || v->strides[m] == (int64_t)cols*width)) {
    size_t count = (size_t)rows*cols;
    if (r->reader) return b2nd_field_reader_read_range(r->reader,base/width,count,dst,count*width);
    memcpy(dst,(const uint8_t *)v->data+base,count*width);
    return 0;
  }
  if (!r->reader && v->strides[m] == width) {
    for (int col0 = 0; col0 < cols; col0 += 16) for (int row0 = 0; row0 < rows; row0 += 16)
      for (int j = col0; j < cols && j < col0+16; ++j) {
        size_t byte = advance(base,j,v->strides[n]);
        for (int i = row0; i < rows && i < row0+16; ++i)
          copy_value((uint8_t *)dst+((size_t)i*cols+j)*width,
                     (const uint8_t *)v->data+byte+(size_t)i*width,width);
      }
    return 0;
  }
  if (r->reader && v->strides[m] == width && v->strides[n] > width && rows <= MATMUL_INNER) {
    /* Read the physical row once, then transpose the bounded panel. */
    uint8_t values[MATMUL_INNER*8];
    for (int j = 0; j < cols; ++j) {
      size_t byte = advance(base,j,v->strides[n]);
      int rc = b2nd_field_reader_read_range(r->reader,byte/width,(size_t)rows,values,(size_t)rows*width);
      if (rc < 0) return rc;
      for (int i = 0; i < rows; ++i)
        copy_value((uint8_t *)dst+((size_t)i*cols+j)*width,values+(size_t)i*width,width);
    }
    return 0;
  }
  for (int i = 0; i < rows; ++i) {
    size_t byte = advance(base,i,v->strides[m]);
    uint8_t *target = (uint8_t *)dst+(size_t)i*cols*width;
    if (v->strides[n] == width) {
      if (!r->reader) memcpy(target,(const uint8_t *)v->data+byte,(size_t)cols*width);
      else {
        int rc = b2nd_field_reader_read_range(r->reader,byte/width,(size_t)cols,target,(size_t)cols*width);
        if (rc < 0) return rc;
      }
    } else if (r->reader) {
      size_t indices[MATMUL_INNER];
      for (int j = 0; j < cols; ++j) indices[j] = advance(byte,j,v->strides[n])/width;
      int rc = b2nd_field_reader_read(r->reader,indices,(size_t)cols,target,(size_t)cols*width);
      if (rc < 0) return rc;
    } else for (int j = 0; j < cols; ++j)
      copy_value(target+(size_t)j*width,(const uint8_t *)v->data+advance(byte,j,v->strides[n]),width);
  }
  return 0;
}

static bool blas_layout(const b2nd_matmul_view *v, size_t byte, int *leading, bool *transpose) {
  if (v->array || ((uintptr_t)v->data+byte)%v->typesize) return false;
  int row = v->ndim-2, col = row+1;
  int64_t stride, count;
  if (v->strides[col] == v->typesize) {
    *transpose = false; stride = v->strides[row]; count = v->shape[col];
  } else if (v->strides[row] == v->typesize) {
    *transpose = true; stride = v->strides[col]; count = v->shape[row];
  } else return false;
  if (stride <= 0 || stride%v->typesize || stride/v->typesize < count || stride/v->typesize > INT_MAX) return false;
  *leading = (int)(stride/v->typesize);
  return true;
}

static bool resident_gemv_layout(const b2nd_matmul_view *src, const b2nd_matmul_view *out,
                                  int *leading, bool *transpose) {
  int64_t rows = out->shape[out->ndim-2], cols = out->shape[out->ndim-1];
  if (rows == 1 && cols == 1) return false;
  if (rows != 1 && cols != 1) return false;
  bool column = cols == 1;
  for (int s = 0; s < 2; ++s) {
    if (src[s].array || ((uintptr_t)src[s].data+src[s].offset)%src[s].typesize) return false;
    for (int d = 0; d < src[s].ndim-2; ++d)
      if (src[s].shape[d] > 1 && src[s].strides[d]%src[s].typesize) return false;
  }
  const b2nd_matmul_view *matrix = &src[column ? 0 : 1], *vector = &src[column ? 1 : 0];
  int axis = vector->ndim-(column ? 2 : 1);
  return vector->strides[axis] == vector->typesize &&
      blas_layout(matrix,matrix->offset,leading,transpose);
}

/* Stop a BLAS call at the next physical chunk boundary on this axis. */
static int band_span(const matrix_reader *r, int axis, int64_t start, int count) {
  if (!r->band_size || r->band_axis != axis) return count;
  int64_t remaining = r->band_size - start % r->band_size;
  return remaining < count ? (int)remaining : count;
}

static int band_pointer(matrix_reader *r, int64_t row, int64_t col, const uint8_t **ptr) {
  const b2nd_matmul_view *v = &r->view;
  if (!r->reader) {
    *ptr = (const uint8_t *)v->data + v->offset + ((size_t)row*r->leading + col)*v->typesize;
    return 0;
  }
  int64_t *axis = r->band_axis == 0 ? &row : &col;
  int64_t chunk = *axis / r->band_size;
  *axis %= r->band_size;
  if (!r->payload || r->chunk != chunk) {
    int rc = b2nd_field_reader_chunk_data(r->reader, chunk, &r->payload);
    if (rc < 0) return rc;
    r->chunk = chunk;
  }
  *ptr = r->payload + ((size_t)row*r->leading + col)*v->typesize;
  return 0;
}

static int row_band_product(matrix_job *job, int rows, int cols, uint8_t *output) {
  matrix_reader *left = &job->left, *right = &job->right;
  int64_t first = job->start[0], column = job->start[1];
  memset(output, 0, (size_t)rows*cols*job->width);
  for (int row = 0; row < rows;) {
    int m = band_span(left, 0, first+row, rows-row);
    void *c = output + (size_t)row*cols*job->width;
    for (int64_t inner = 0; inner < job->inner;) {
      int k = band_span(left, 1, inner, (int)(job->inner-inner));
      k = band_span(right, 0, inner, k);
      const uint8_t *a, *b;
      int rc = band_pointer(left, first+row, inner, &a);
      if (rc < 0) return rc;
      rc = band_pointer(right, inner, column, &b);
      if (rc < 0) return rc;
      if (job->out.shape[1] == 1 && right->leading == 1)
        b2nd_blas_gemv_views(job->backend, job->width, m, k, a, left->leading, false, b, c);
      else if (job->out.shape[0] == 1)
        b2nd_blas_gemv_views(job->backend, job->width, k, cols, b, right->leading, true, a, c);
      else
        b2nd_blas_gemm_views(job->backend, job->width, m, k, cols, a, left->leading, false,
                             b, right->leading, false, c);
      job->calls++;
      inner += k;
    }
    row += m;
  }
  return 0;
}

static void matrix_chunk(void *opaque) {
  matrix_job *job = opaque;
  const b2nd_matmul_view *out = &job->out;
  int ndim = out->ndim, m_axis = ndim-2, n_axis = ndim-1, width = job->width;
  int previous = b2nd_blas_thread_enter(job->backend);
  if (previous < 0) { job->status = BLOSC2_ERROR_FAILURE; return; }
  job->status = 0; job->calls = job->gathered = 0;
  int64_t rows = job->extent[m_axis], cols = job->extent[n_axis];
  size_t batches = 1;
  for (int d = 0; d < m_axis; ++d) batches *= (size_t)job->extent[d];
  for (size_t batch = 0; batch < batches; ++batch) {
    int64_t coords[ND];
    memcpy(coords,job->start,sizeof(coords));
    size_t index = batch;
    for (int d = m_axis; d-- > 0;) {
      coords[d] += (int64_t)(index%(size_t)job->extent[d]);
      index /= (size_t)job->extent[d];
    }
    size_t left = batch_offset(&job->left.view,coords,ndim);
    size_t right = batch_offset(&job->right.view,coords,ndim);
    uint8_t *logical = job->logical+batch*(size_t)rows*cols*width;
    if (job->row_bands) {
      job->status = row_band_product(job, (int)rows, (int)cols, logical);
      if (job->status < 0) goto done;
    } else for (int64_t row = 0; row < rows; row += job->tile_m) {
      int m = (int)(rows-row < job->tile_m ? rows-row : job->tile_m);
      for (int64_t col = 0; col < cols; col += job->tile_n) {
        int n = (int)(cols-col < job->tile_n ? cols-col : job->tile_n);
        memset(job->c,0,(size_t)m*n*width);
        bool direct_dot = m == 1 && n == 1 && !job->left.reader && !job->right.reader &&
            job->left.view.strides[job->left.view.ndim-1] == width &&
            job->right.view.strides[job->right.view.ndim-2] == width;
        size_t abyte = advance(left,job->start[m_axis]+row,job->left.view.strides[job->left.view.ndim-2]);
        size_t bbyte = advance(right,job->start[n_axis]+col,job->right.view.strides[job->right.view.ndim-1]);
        direct_dot = direct_dot && ((uintptr_t)job->left.view.data+abyte)%width == 0 &&
                                  ((uintptr_t)job->right.view.data+bbyte)%width == 0;
        int lda = 0, ldb = 0; bool transa = false, transb = false;
        bool direct_gemm = m > 1 && n > 1 && job->backend != B2_MATMUL_BACKEND_NAIVE &&
            blas_layout(&job->left.view,abyte,&lda,&transa) && blas_layout(&job->right.view,bbyte,&ldb,&transb);
        int step = direct_dot || job->direct_gemv ? INT_MAX : job->tile_k;
        for (int64_t inner = 0; inner < job->inner;) {
          int k = (int)(job->inner-inner < step ? job->inner-inner : step);
          const void *a = job->a, *b = job->b;
          if (direct_dot) {
            a = (const uint8_t *)job->left.view.data+abyte+(size_t)inner*width;
            b = (const uint8_t *)job->right.view.data+bbyte+(size_t)inner*width;
          } else if (direct_gemm || job->direct_gemv) {
            a = (const uint8_t *)job->left.view.data+advance(abyte,inner,job->left.view.strides[job->left.view.ndim-1]);
            b = (const uint8_t *)job->right.view.data+advance(bbyte,inner,job->right.view.strides[job->right.view.ndim-2]);
          } else {
            job->status = read_panel(&job->left,left,job->start[m_axis]+row,inner,m,k,job->a,width);
            if (job->status < 0) goto done;
            job->status = read_panel(&job->right,right,inner,job->start[n_axis]+col,k,n,job->b,width);
            if (job->status < 0) goto done;
            job->gathered += ((size_t)m*k+(size_t)k*n)*width;
          }
          if (job->direct_gemv && !direct_dot) {
            bool column = out->shape[n_axis] == 1, trans = job->vector_transpose;
            int mr = column ? m : k, mc = column ? k : n;
            b2nd_blas_gemv_views(job->backend,width,trans ? mc : mr,trans ? mr : mc,
                column ? a : b,job->vector_leading,column ? trans : !trans,column ? b : a,job->c);
          } else if (direct_gemm) b2nd_blas_gemm_views(job->backend,width,m,k,n,a,lda,transa,b,ldb,transb,job->c);
          else b2nd_blas_multiply(job->backend,width,m,k,n,a,b,job->c);
          job->calls++;
          inner += k;
        }
        for (int i = 0; i < m; ++i)
          memcpy(logical+((size_t)(row+i)*cols+col)*width,job->c+(size_t)i*n*width,(size_t)n*width);
      }
    }
    if (!out->array) {
      size_t base = batch_offset(out,coords,ndim);
      base = advance(advance(base,job->start[m_axis],out->strides[m_axis]),job->start[n_axis],out->strides[n_axis]);
      for (int64_t row = 0; row < rows; ++row)
        memcpy((uint8_t *)out->data+advance(base,row,out->strides[m_axis]),logical+(size_t)row*cols*width,(size_t)cols*width);
    }
  }
  if (out->array) {
    b2nd_array_t *a = out->array;
    memset(job->physical,0,(size_t)a->sc->chunksize);
    if (!a->ndim) memcpy(job->physical,job->logical,(size_t)width);
    else for (int64_t block = 0; block < a->extchunknitems/a->blocknitems; ++block) {
      int64_t start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM], blockshape[B2ND_MAX_DIM], shape[B2ND_MAX_DIM], zero[B2ND_MAX_DIM] = {0};
      int64_t index = block;
      bool live = true;
      for (int d = a->ndim; d-- > 0;) {
        int64_t grid = a->extchunkshape[d]/a->blockshape[d];
        blockshape[d] = a->blockshape[d];
        start[d] = (index%grid)*blockshape[d]; index /= grid;
        shape[d] = job->extent[job->output_axes[d]];
        stop[d] = start[d]+blockshape[d];
        if (stop[d] > shape[d]) stop[d] = shape[d];
        live &= start[d] < stop[d];
      }
      if (!live) continue;
      job->status = b2nd_copy_buffer2(a->ndim,width,job->logical,shape,start,stop,
          job->physical+(size_t)block*a->blocknitems*width,blockshape,zero);
      if (job->status < 0) goto done;
    }
    job->cbytes = blosc2_compress_ctx(job->compressor,job->physical,a->sc->chunksize,
        job->encoded,a->sc->chunksize+BLOSC2_MAX_OVERHEAD);
    if (job->cbytes <= 0) job->status = job->cbytes < 0 ? job->cbytes : BLOSC2_ERROR_FAILURE;
  }
done:
  b2nd_blas_thread_leave(job->backend,previous);
}

static bool stored_grid(const b2nd_matmul_view *v, int64_t *chunks, int *axes) {
  b2nd_array_t *a = v->array;
  if (v->offset || !contiguous(v)) return false;
  int axis = 0;
  for (int d = 0; d < v->ndim; ++d) {
    if (axis < a->ndim && v->shape[d] == a->shape[axis]) {
      axes[axis] = d;
      chunks[d] = a->chunkshape[axis++];
    } else if (v->shape[d] == 1) chunks[d] = 1;
    else return false;
  }
  if (axis != a->ndim) return false;
  int64_t physical = 1, logical = 1, blocks = 1;
  for (int d = 0; d < a->ndim; ++d) {
    if (a->chunkshape[d] <= 0 || a->blockshape[d] <= 0) return false;
    int64_t extent;
    if (!blosc2_checked_mul_i64_nonneg(1+((int64_t)a->chunkshape[d]-1)/a->blockshape[d],a->blockshape[d],&extent) ||
        extent != a->extchunkshape[d] || !blosc2_checked_mul_i64_nonneg(physical,extent,&physical) ||
        !blosc2_checked_mul_i64_nonneg(logical,a->chunkshape[d],&logical) ||
        !blosc2_checked_mul_i64_nonneg(blocks,a->blockshape[d],&blocks)) return false;
  }
  return physical == a->extchunknitems && logical == a->chunknitems && blocks == a->blocknitems &&
      a->sc->chunksize > 0 && a->sc->chunksize <= BLOSC2_MAX_BUFFERSIZE &&
      a->sc->chunksize % v->typesize == 0 && physical == a->sc->chunksize/v->typesize &&
      blocks <= INT32_MAX/v->typesize;
}

static bool row_band_layout(const b2nd_matmul_view *v, int side, matrix_reader *r) {
  if (v->ndim != 2 || !contiguous(v) || v->shape[0] > INT_MAX || v->shape[1] > INT_MAX) return false;
  r->leading = (int)v->shape[1];
  b2nd_array_t *a = v->array;
  if (!a) return ((uintptr_t)v->data + v->offset) % v->typesize == 0;
  int64_t chunks[ND];
  int axes[B2ND_MAX_DIM];
  if (!stored_grid(v, chunks, axes)) return false;
  if (a->ndim == 1 && v->shape[side] == 1) {
    r->band_axis = 1-side;
  } else if (a->ndim == 2 && a->chunkshape[1] >= a->shape[1] &&
             (a->blockshape[0] == 1 || a->blockshape[1] == a->extchunkshape[1])) {
    r->leading = (int)a->extchunkshape[1];
  } else return false;
  r->band_size = a->chunkshape[0];
  return a->sc->nchunks == 1+(a->shape[0]-1)/r->band_size;
}

int b2nd_matmul_float_views(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    const b2nd_matmul_view *output, const b2nd_matmul_options *options, b2nd_matmul_view_report *report) {
  b2nd_matmul_view_report result = {0};
  if (report) *report = result;
  if (!left || !right || !output || (options && options->nthreads < 0)) return BLOSC2_ERROR_INVALID_PARAM;
  int width = output->typesize;
  b2nd_matmul_view src[2] = {*left,*right}, out = *output;
  if ((width != 4 && width != 8) || !view_valid(&out,width) || !contiguous(&out) ||
      !view_valid(&src[0],width) || !view_valid(&src[1],width) ||
      out.ndim != (src[0].ndim > src[1].ndim ? src[0].ndim : src[1].ndim) ||
      src[0].shape[src[0].ndim-1] != src[1].shape[src[1].ndim-2] ||
      src[0].shape[src[0].ndim-2] != out.shape[out.ndim-2] ||
      src[1].shape[src[1].ndim-1] != out.shape[out.ndim-1] ||
      aliases(&src[0],&out) || aliases(&src[1],&out)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t items = 1;
  for (int d = 0; d < out.ndim; ++d) {
    if (d < out.ndim-2) {
      int da = d+src[0].ndim-out.ndim, db = d+src[1].ndim-out.ndim;
      int64_t a = da < 0 ? 1 : src[0].shape[da], b = db < 0 ? 1 : src[1].shape[db];
      if ((a != 1 && b != 1 && a != b) || out.shape[d] != (a == 1 ? b : a)) return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (!blosc2_checked_mul_size(items,(size_t)out.shape[d],&items)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (out.array && items != (uint64_t)out.array->nitems) return BLOSC2_ERROR_INVALID_PARAM;
  result.execution.gemv = out.shape[out.ndim-2] == 1 || out.shape[out.ndim-1] == 1;
  if (!items) { if (report) *report = result; return 0; }
  if (!native_storage(src[0].array) || !native_storage(src[1].array)) return 1;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  int64_t chunks[ND], grid[ND];
  int output_axes[B2ND_MAX_DIM] = {0};
  if (out.array) {
    if (!stored_grid(&out,chunks,output_axes)) return BLOSC2_ERROR_INVALID_PARAM;
    if (blosc2_ctx_get_cparams(out.array->sc->cctx,&cp) < 0 || cp.prefilter || cp.use_dict ||
        cp.compcode2 || cp.compcode > BLOSC_ZSTD || cp.tuner_id != BLOSC_STUNE || cp.instr_codec ||
        cp.typesize != width) return 1;
    for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) if (cp.filters[i] > BLOSC_DELTA) return 1;
    const blosc2_frame_s *frame = (const blosc2_frame_s *)out.array->sc->frame;
    if (frame && (frame->locking || frame->schunk != out.array->sc)) return 1;
  } else {
    cp.nthreads = blosc2_get_nthreads();
    for (int d = 0; d < out.ndim; ++d) {
      int limit = d < out.ndim-2 ? (d == out.ndim-3 ? 64 : 1) : MATMUL_TILE;
      if (result.execution.gemv && d >= out.ndim-2) limit = MATMUL_INNER;
      chunks[d] = out.shape[d] < limit ? out.shape[d] : limit;
    }
  }
  int threads = options && options->nthreads ? options->nthreads : cp.nthreads;
  if (threads < 1) return BLOSC2_ERROR_INVALID_PARAM;
  size_t tasks = 1, chunkitems = 1;
  for (int d = 0; d < out.ndim; ++d) {
    grid[d] = 1+(out.shape[d]-1)/chunks[d];
    if (!blosc2_checked_mul_size(tasks,(size_t)grid[d],&tasks) ||
        !blosc2_checked_mul_size(chunkitems,(size_t)chunks[d],&chunkitems)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (out.array && tasks != (uint64_t)out.array->sc->nchunks) return BLOSC2_ERROR_INVALID_PARAM;
  int m = result.execution.gemv && out.shape[out.ndim-1] == 1 ? MATMUL_INNER : MATMUL_TILE;
  int n = result.execution.gemv && out.shape[out.ndim-2] == 1 ? MATMUL_INNER : MATMUL_TILE;
  if (m > chunks[out.ndim-2]) m = (int)chunks[out.ndim-2];
  if (n > chunks[out.ndim-1]) n = (int)chunks[out.ndim-1];
  if (m > out.shape[out.ndim-2]) m = (int)out.shape[out.ndim-2];
  if (n > out.shape[out.ndim-1]) n = (int)out.shape[out.ndim-1];
  int k = result.execution.gemv || (!src[0].array && !src[1].array) ? MATMUL_INNER : MATMUL_TILE;
  if (out.shape[out.ndim-2] == 1 && out.shape[out.ndim-1] == 1 &&
      src[0].strides[src[0].ndim-1] == width && src[1].strides[src[1].ndim-2] == width)
    k = 32768;
  if (src[0].shape[src[0].ndim-1] < k) k = (int)src[0].shape[src[0].ndim-1];
  size_t backend_workers = (size_t)threads;
  result.execution.backend = b2nd_blas_admit(b2nd_get_selected_matmul_backend(),threads,&backend_workers);
  matrix_reader bands[2] = {0};
  bool row_bands = result.execution.backend != B2_MATMUL_BACKEND_NAIVE && src[0].shape[src[0].ndim-1] > 0 &&
      (src[0].array || src[1].array) && row_band_layout(&src[0], 0, &bands[0]) &&
      row_band_layout(&src[1], 1, &bands[1]);
  int vector_leading = 0; bool vector_transpose = false;
  bool direct_gemv = result.execution.backend != B2_MATMUL_BACKEND_NAIVE &&
      resident_gemv_layout(src,&out,&vector_leading,&vector_transpose);
  size_t left_panel = (direct_gemv || row_bands) ? 0 : (size_t)m*k*width;
  size_t right_panel = (direct_gemv || row_bands) ? 0 : (size_t)k*n*width;
  size_t panels = left_panel+right_panel+(row_bands ? 0 : (size_t)m*n*width), buffers;
  size_t output_bytes = out.array ? (size_t)out.array->sc->chunksize : 0;
  if (out.array) {
    if (!blosc2_checked_mul_size(3,output_bytes,&buffers) ||
        !blosc2_checked_add_size(buffers,BLOSC2_MAX_OVERHEAD,&buffers)) return BLOSC2_ERROR_INVALID_PARAM;
  } else if (!blosc2_checked_mul_size(chunkitems,(size_t)width,&buffers)) return BLOSC2_ERROR_INVALID_PARAM;
  if (!blosc2_checked_add_size(buffers,panels,&buffers)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t budget = options && options->max_scratch_bytes ? options->max_scratch_bytes : 64*1024*1024;
  size_t minimum, cache_min[2] = {0};
  if (!blosc2_checked_add_size(buffers,65536,&minimum)) return BLOSC2_ERROR_INVALID_PARAM;
  for (int s = 0; s < 2; ++s) if (src[s].array && src[s].array->nitems) {
    if (src[s].array->sc->chunksize <= 0) return BLOSC2_ERROR_INVALID_PARAM;
    cache_min[s] = (size_t)src[s].array->sc->chunksize;
    if (!blosc2_checked_add_size(minimum,cache_min[s],&minimum)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (minimum > budget) return 1;
  bool direct_dot = !out.array && items == 1 && !src[0].array && !src[1].array &&
      src[0].strides[src[0].ndim-1] == width && src[1].strides[src[1].ndim-2] == width &&
      ((uintptr_t)src[0].data+src[0].offset)%width == 0 &&
      ((uintptr_t)src[1].data+src[1].offset)%width == 0;
  if (direct_dot) {
    tasks = (size_t)(src[0].shape[src[0].ndim-1]/65536);
    if (!tasks) tasks = 1;
  }
  size_t workers = (size_t)threads < MATMUL_WORKERS ? (size_t)threads : MATMUL_WORKERS;
  if (workers > tasks) workers = tasks;
  if (workers > budget/minimum) workers = budget/minimum;
  if (workers > backend_workers) workers = backend_workers;
  result.execution.workers = workers;
  result.blas_threads = b2nd_blas_threads(result.execution.backend);
  result.isolated_blas = result.execution.backend == B2_MATMUL_BACKEND_CBLAS && b2nd_blas_isolated();
  if (direct_dot) {
    dot_job jobs[MATMUL_WORKERS] = {0};
    int64_t length = src[0].shape[src[0].ndim-1], base = 0;
    for (size_t i = 0; i < workers; ++i) {
      jobs[i].left = src[0].data; jobs[i].right = src[1].data;
      if (length) {
        jobs[i].left += src[0].offset+(size_t)base*width;
        jobs[i].right += src[1].offset+(size_t)base*width;
      }
      jobs[i].length = length/(int64_t)workers+(i < (size_t)(length%(int64_t)workers));
      jobs[i].width = width; jobs[i].backend = result.execution.backend;
      base += jobs[i].length;
    }
    int rc = blosc2_run_parallel((int16_t)workers,resident_dot_job,sizeof(*jobs),jobs);
    if (rc < 0) return rc;
    union { float f; double d; } sum = {.d = 0.0};
    for (size_t i = 0; i < workers; ++i) {
      if (jobs[i].status < 0) return jobs[i].status;
      if (width == 4) sum.f += jobs[i].sum.f; else sum.d += jobs[i].sum.d;
      result.execution.kernel_calls += jobs[i].calls;
    }
    memcpy((uint8_t *)out.data+out.offset,&sum,(size_t)width);
    result.execution.tasks = workers;
    result.execution.scratch_bytes = workers*sizeof(*jobs)+sizeof(sum);
    if (report) *report = result;
    return 0;
  }
  matrix_job jobs[MATMUL_WORKERS] = {0};
  blosc2_pthread_mutex_t locks[2];
  bool lock_live[2] = {false};
  int rc = 0;
  result.execution.scratch_bytes = sizeof(jobs)+sizeof(locks);
  cp.nthreads = 1;
  if (out.array) cp.blocksize = (int32_t)(out.array->blocknitems*width);
  for (int s = 0; s < 2; ++s) if (src[s].array) {
    if (blosc2_pthread_mutex_init(&locks[s],NULL)) { rc = BLOSC2_ERROR_FAILURE; goto done; }
    lock_live[s] = true;
  }
  size_t right_cache = cache_min[1];
  /* Parallel jobs keep one band each to limit their combined working set. */
  if (row_bands && !result.execution.gemv && right_cache && workers == 1 && tasks > 1) {
    size_t available = budget-minimum;
    uint64_t chunks_needed = (uint64_t)src[1].array->sc->nchunks;
    if (chunks_needed - 1 <= available/right_cache && chunks_needed <= 256)
      right_cache *= (size_t)chunks_needed;
  }
  for (size_t i = 0; i < workers; ++i) {
    matrix_job *j = &jobs[i];
    j->row_bands = row_bands;
    j->left = bands[0]; j->right = bands[1];
    j->out = out; j->width = width; j->backend = result.execution.backend;
    memcpy(j->output_axes,output_axes,sizeof(output_axes));
    j->inner = src[0].shape[src[0].ndim-1];
    j->tile_m = m; j->tile_n = n; j->tile_k = k;
    j->direct_gemv = direct_gemv; j->vector_leading = vector_leading; j->vector_transpose = vector_transpose;
    j->scratch = malloc(buffers);
    if (out.array) j->compressor = blosc2_create_cctx(cp);
    if (!j->scratch || (out.array && !j->compressor)) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
    if (j->compressor && (j->compressor->nthreads != 1 || j->compressor->blocksize != cp.blocksize)) { rc = 1; goto done; }
    j->a = j->scratch;
    j->b = j->a+left_panel;
    j->c = j->b+right_panel;
    j->logical = j->scratch+panels;
    j->physical = j->logical+output_bytes;
    j->encoded = j->physical+output_bytes;
    result.execution.scratch_bytes += buffers;
    matrix_reader *readers[2] = {&j->left,&j->right};
    size_t extra = (budget/workers-minimum)/2;
    for (int s = 0; s < 2; ++s) {
      readers[s]->view = src[s];
      if (!src[s].array) continue;
      size_t cache = row_bands ? (s == 1 ? right_cache : cache_min[s]) : cache_min[s]+extra;
      if (cache_min[s] && cache/cache_min[s] > 256) cache = cache_min[s]*256;
      bool matrix_cache = (row_bands && s == 1 && right_cache > cache_min[s]) || src[s].ndim > 2 ||
          (src[s].shape[src[s].ndim-1] > 1 && src[s].strides[src[s].ndim-1] != width);
      rc = matrix_cache ? b2nd_field_reader_open_matrix(src[s].array,(size_t)width,cache,&readers[s]->reader) :
                        b2nd_field_reader_open(src[s].array,0,(size_t)width,cache,&readers[s]->reader);
      if (rc < 0) goto done;
      rc = b2nd_field_reader_private_decoder(readers[s]->reader);
      if (rc < 0) goto done;
      int lock = s == 1 && src[0].array && src[0].array->sc == src[1].array->sc ? 0 : s;
      b2nd_field_reader_set_fetch_lock(readers[s]->reader,&locks[lock]);
      size_t allocated = b2nd_field_reader_cache_bytes(readers[s]->reader);
      result.execution.cache_bytes += allocated;
      result.execution.scratch_bytes += allocated+b2nd_field_reader_metadata_bytes(readers[s]->reader);
    }
  }
  if (result.execution.scratch_bytes > budget) { rc = 1; goto done; }
  for (size_t base = 0; base < tasks;) {
    size_t count = tasks-base < workers ? tasks-base : workers;
    for (size_t i = 0; i < count; ++i) {
      size_t index = base+i;
      for (int d = out.ndim; d-- > 0;) {
        jobs[i].start[d] = (int64_t)(index%(size_t)grid[d])*chunks[d]; index /= (size_t)grid[d];
        int64_t remain = out.shape[d]-jobs[i].start[d];
        jobs[i].extent[d] = remain < chunks[d] ? remain : chunks[d];
      }
    }
    rc = blosc2_run_parallel((int16_t)count,matrix_chunk,sizeof(*jobs),jobs);
    if (rc < 0) goto done;
    for (size_t i = 0; i < count; ++i) if (jobs[i].status < 0) { rc = jobs[i].status; goto done; }
    for (size_t i = 0; i < count; ++i) {
      if (out.array) {
        int64_t updated = blosc2_schunk_update_chunk(out.array->sc,(int64_t)(base+i),jobs[i].encoded,true);
        if (updated < 0) { rc = (int)updated; goto done; }
      }
      result.execution.tasks++; result.execution.kernel_calls += jobs[i].calls;
      result.execution.gathered_bytes += jobs[i].gathered;
    }
    base += count;
  }
done:
  for (size_t i = 0; i < workers; ++i) {
    matrix_reader *readers[2] = {&jobs[i].left,&jobs[i].right};
    for (int s = 0; s < 2; ++s) {
      size_t decodes = b2nd_field_reader_decodes(readers[s]->reader);
      result.execution.decodes += decodes; result.execution.decoded_bytes += decodes*cache_min[s];
      b2nd_field_reader_free(readers[s]->reader);
    }
    if (jobs[i].compressor) blosc2_free_ctx(jobs[i].compressor);
    free(jobs[i].scratch);
  }
  for (int s = 0; s < 2; ++s) if (lock_live[s]) blosc2_pthread_mutex_destroy(&locks[s]);
  if (report) *report = result;
  return rc;
}

static b2nd_matmul_view array_view(b2nd_array_t *array) {
  b2nd_matmul_view v = {0}; v.array = array;
  if (!array || !float_width(array)) return v;
  v.ndim = array->ndim; v.typesize = array->sc->typesize;
  int64_t stride = v.typesize;
  for (int d = v.ndim; d-- > 0;) {
    v.shape[d] = array->shape[d]; v.strides[d] = stride;
    if (!blosc2_checked_mul_i64_nonneg(stride,v.shape[d],&stride)) { v.typesize = 0; break; }
  }
  return v;
}

int b2nd_matmul_float(const b2nd_matmul_source *left, const b2nd_matmul_source *right,
    b2nd_array_t *out, const b2nd_matmul_options *options, b2nd_matmul_report *report) {
  if (report) memset(report,0,sizeof(*report));
  if (!left || !right || !out || out->ndim != 2 ||
      (left->array && left->array->ndim != 2) || (right->array && right->array->ndim != 2))
    return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_matmul_view sources[2], target = array_view(out);
  const b2nd_matmul_source *original[2] = {left,right};
  for (int s = 0; s < 2; ++s) {
    if (original[s]->array) sources[s] = array_view(original[s]->array);
    else {
      memset(&sources[s],0,sizeof(sources[s]));
      sources[s].data = (void *)original[s]->data; sources[s].nbytes = original[s]->nbytes;
      sources[s].ndim = 2; sources[s].typesize = original[s]->typesize;
      memcpy(sources[s].shape,original[s]->shape,sizeof(original[s]->shape));
      sources[s].strides[1] = sources[s].typesize;
      if (!blosc2_checked_mul_i64_nonneg(sources[s].shape[1],sources[s].typesize,&sources[s].strides[0]))
        return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  b2nd_matmul_view_report result;
  int rc = b2nd_matmul_float_views(&sources[0],&sources[1],&target,options,&result);
  if (report) *report = result.execution;
  return rc;
}
