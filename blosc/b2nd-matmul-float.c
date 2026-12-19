/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include "b2nd_matmul.h"
#include "b2nd-blas.h"
#include "b2nd-cast.h"
#include "b2nd-f16.h"
#ifdef BLOSC2_USE_METAL
#include "b2nd-metal.h"
#endif
#include "b2nd-private.h"
#include "blosc-checked.h"
#include "blosc-parallel.h"
#include "context.h"
#include "frame.h"
#include "blizz-nf12.h"
#if defined(USING_CMAKE)
#include <config.h>
#endif
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#if defined(HAVE_APPLE_BFDOT) && defined(__APPLE__) && defined(__aarch64__)
#define B2ND_APPLE_BFDOT 1
#include "b2nd-bf16.h"
#include <pthread.h>
#include <sys/sysctl.h>
#endif
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MATMUL_TILE 256
#define MATMUL_INNER 512
#define MATMUL_WORKERS 32
#define ND B2ND_MATMUL_MAX_DIM

typedef struct {
  b2nd_matmul_view view;
  b2nd_gather_fn read;
  b2nd_field_reader_t *reader;
  int leading, band_axis;
  int64_t band_size, chunk;
  const uint8_t *payload;
} matrix_reader;

typedef struct {
  int ndim;
  int64_t total, shape[ND], left_stride[ND], right_stride[ND];
} matrix_reduction;

typedef struct {
  b2nd_bf16_mode mode;
  bool gemv_only;
  b2nd_bf16_report *report;
  const matrix_reduction *reduction;
  const b2nd_contract_spec *types;
#ifdef BLOSC2_USE_METAL
  const b2nd_metal_request *metal;
#endif
} matrix_call;

typedef struct {
  const matrix_reduction *reduction;
  const b2nd_contract_spec *types;
  matrix_reader left, right;
  b2nd_matmul_view out;
  uint8_t *scratch, *a, *b, *c, *logical, *physical, *encoded;
  blosc2_context *compressor;
  int64_t start[ND], extent[ND], inner;
  uint8_t *projection_dst;
  size_t projection_pitch;
  int compute_width, width, backend, status, cbytes, tile_m, tile_n, tile_k, vector_leading;
  bool direct_gemv, vector_transpose, row_bands;
  int output_axes[B2ND_MAX_DIM];
  size_t calls, gathered;
  bool bf16, bf16_panels, stream_weights, fused, owns_chunk;
  bool use_bfdot;
  uint8_t *encoded_matrix;
  int encoded_size, active_block;
  int64_t active_chunk;
  nf12_block packed;
  const uint8_t *raw_block, *shared_vector;
  size_t fused_blocks, raw_blocks, buffered_blocks, special_blocks;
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
  if (b2nd_bf16_descriptor(d, a->dtype_format) && a->sc->typesize == 2 &&
      *d == (*(const uint8_t *)&one ? '<' : '>')) return 2;
  if (*d == '=' || *d == (*(const uint8_t *)&one ? '<' : '>')) ++d;
  if (strlen(d) != 2 || *d != 'f' || (d[1] != '4' && d[1] != '8') ||
      d[1]-'0' != a->sc->typesize) return 0;
  return a->sc->typesize;
}

static size_t magnitude(int64_t stride) {
  return stride < 0 ? (size_t)(-(stride+1))+1 : (size_t)stride;
}

static bool view_valid(b2nd_matmul_view *v, int width, bool typed) {
  if (v->ndim < 2 || v->ndim > ND || v->typesize != width) return false;
  if (v->array) {
    if ((!typed && float_width(v->array) != width) || v->array->nitems < 0 ||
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
  if (a->sc->compcode >= BLOSC_LAST_CODEC ||
      blosc2_ctx_get_dparams(a->sc->dctx, &dp) < 0 || dp.postfilter) return false;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) if (!b2nd_compute_filter(a->sc->filters[i])) return false;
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

static int read_panel(matrix_reader *r, size_t base, int64_t row, int64_t col,
                      int rows, int cols, void *dst, int width) {
  const b2nd_matmul_view *v = &r->view;
  int m = v->ndim-2, n = m+1;
  base = advance(advance(base,row,v->strides[m]),col,v->strides[n]);
  if (r->read) {
    size_t offsets[MATMUL_INNER];
    if (cols > MATMUL_INNER) return BLOSC2_ERROR_INVALID_PARAM;
    for (int i = 0; i < rows; ++i) {
      size_t byte = advance(base, i, v->strides[m]);
      for (int j = 0; j < cols; ++j) offsets[j] = advance(byte, j, v->strides[n]) / width;
      if (r->read(v->data, offsets, (size_t)cols, (uint8_t *)dst + (size_t)i*cols*width, (size_t)cols*width))
        return BLOSC2_ERROR_FAILURE;
    }
    return 0;
  }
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
          b2nd_copy_value((uint8_t *)dst+((size_t)i*cols+j)*width,
                     (const uint8_t *)v->data+byte+(size_t)i*width,width);
      }
    return 0;
  }
  if (r->reader && v->strides[m] == width && v->strides[n] > width && rows <= MATMUL_INNER && width <= 8) {
    /* Read the physical row once, then transpose the bounded panel. */
    uint8_t values[MATMUL_INNER*8];
    for (int j = 0; j < cols; ++j) {
      size_t byte = advance(base,j,v->strides[n]);
      int rc = b2nd_field_reader_read_range(r->reader,byte/width,(size_t)rows,values,(size_t)rows*width);
      if (rc < 0) return rc;
      for (int i = 0; i < rows; ++i)
        b2nd_copy_value((uint8_t *)dst+((size_t)i*cols+j)*width,values+(size_t)i*width,width);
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
      b2nd_copy_value(target+(size_t)j*width,(const uint8_t *)v->data+advance(byte,j,v->strides[n]),width);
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

static inline float widen_bf16(uint16_t word) {
  uint32_t bits = (uint32_t)word << 16;
  float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

float b2nd_bf16_to_float(uint16_t word) { return widen_bf16(word); }

uint16_t b2nd_float_to_bf16(float value) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  if ((bits & 0x7fffffffu) > 0x7f800000u) return (uint16_t)((bits >> 16) | 0x40);
  return (uint16_t)((bits + 0x7fff + ((bits >> 16) & 1)) >> 16);
}

/* Both routes use the same eight accumulator lanes and final reduction. */
static int bf16_dot(const uint8_t *raw, const nf12_block *packed, int offset, const uint8_t *x, int n,
                    float *result) {
  float lanes[8] = {0};
#if defined(__aarch64__)
  float32x4_t lo = vdupq_n_f32(0), hi = lo;
#endif
  int i = 0;
  for (; n - i >= 8 && (!packed || offset % 8 == 0); i += 8) {
    uint16_t a[8], b[8];
    if (packed) {
      int rc = nf12_unpack8(packed, packed->groups + (size_t)((offset + i) / 8) * 12, a);
      if (rc < 0) return rc;
    } else
      memcpy(a, raw + (size_t)i * 2, 16);
    memcpy(b, x + (size_t)i * 2, 16);
#if defined(__aarch64__)
    uint16x8_t va = vld1q_u16(a), vb = vld1q_u16(b);
    lo = vfmaq_f32(lo, vreinterpretq_f32_u32(vshll_n_u16(vget_low_u16(va), 16)),
                   vreinterpretq_f32_u32(vshll_n_u16(vget_low_u16(vb), 16)));
    hi = vfmaq_f32(hi, vreinterpretq_f32_u32(vshll_n_u16(vget_high_u16(va), 16)),
                   vreinterpretq_f32_u32(vshll_n_u16(vget_high_u16(vb), 16)));
#else
    for (int j = 0; j < 8; ++j)
      lanes[j] += b2nd_bf16_to_float(a[j]) * b2nd_bf16_to_float(b[j]);
#endif
  }
#if defined(__aarch64__)
  vst1q_f32(lanes, lo);
  vst1q_f32(lanes + 4, hi);
#endif
  for (; i < n; ++i) {
    uint16_t a, b;
    if (packed) {
      int pos = offset + i;
      if (pos / 8 == packed->ngroups)
        a = nf12_load16(packed->tail + 2 * (pos % 8));
      else {
        uint16_t group[8];
        int rc = nf12_unpack8(packed, packed->groups + (size_t)(pos / 8) * 12, group);
        if (rc < 0) return rc;
        a = group[pos % 8];
      }
    } else
      memcpy(&a, raw + (size_t)i * 2, 2);
    memcpy(&b, x + (size_t)i * 2, 2);
    lanes[i % 8] += b2nd_bf16_to_float(a) * b2nd_bf16_to_float(b);
  }
  for (int j = 0; j < 8; ++j)
    *result += lanes[j];
  return 0;
}

#ifdef B2ND_APPLE_BFDOT
static pthread_once_t bfdot_once = PTHREAD_ONCE_INIT;
static int apple_bfdot;

static void probe_bfdot(void) {
  int value = 0;
  size_t size = sizeof(value);
  apple_bfdot = sysctlbyname("hw.optional.arm.FEAT_BF16", &value, &size, NULL, 0) == 0 && value == 1;
}

static inline __attribute__((always_inline)) int bf16_load32(const uint8_t *raw, const nf12_block *packed,
                                                             int offset, uint16x8_t words[4], bool *check) {
  bool check_range = true;
  if (packed) {
    const uint8_t *group = packed->groups + (size_t)(offset / 8) * 12;
    if (nf12_dense32(group, vdupq_n_u16((uint16_t)(packed->base << 7)), words)) {
      check_range = !(packed->base >= BFDOT_MIN_EXP && packed->base + 15 < BFDOT_EXP_LIMIT);
    } else {
      for (int j = 0; j < 4; ++j) {
        uint16_t unpacked[8];
        int rc = nf12_unpack8(packed, group + 12 * j, unpacked);
        if (rc < 0) return rc;
        words[j] = vld1q_u16(unpacked);
      }
    }
  } else
    memcpy(words, raw, 4 * sizeof(*words));
  *check = check_range;
  return 0;
}

__attribute__((target("bf16"), noinline)) static int bf16_dot_apple(const uint8_t *raw,
                                                                    const nf12_block *packed, int offset,
                                                                    const uint8_t *x, int n, float *result) {
  if (n < 32 || offset % 8) return bf16_dot(raw, packed, offset, x, n, result);
  float32x4_t sums[4] = {0};
  uint16x8_t exceptional = vdupq_n_u16(0);
  int i = 0;
  for (; n - i >= 32; i += 32) {
    uint16x8_t words[4];
    bool check_range;
    int rc = bf16_load32(raw ? raw + 2*(size_t)i : NULL, packed, offset+i, words, &check_range);
    if (rc < 0) return rc;
    for (int j = 0; j < 4; ++j) {
      uint16x8_t b;
      memcpy(&b, x + ((size_t)i + 8 * j) * 2, sizeof(b));
      if (check_range) exceptional = vorrq_u16(exceptional, exceptional_bf16(words[j]));
      sums[j] = vbfdotq_f32(sums[j], vreinterpretq_bf16_u16(words[j]), vreinterpretq_bf16_u16(b));
    }
  }
  if (vmaxvq_u16(exceptional)) return bf16_dot(raw, packed, offset, x, n, result);
  *result += vaddvq_f32(vaddq_f32(vaddq_f32(sums[0], sums[1]), vaddq_f32(sums[2], sums[3])));
  if (i == n) return 0;
  return bf16_dot(raw ? raw + (size_t)i * 2 : NULL, packed, offset + i, x + (size_t)i * 2, n - i, result);
}

/* Share each unpacked weight vector between two independent dot products. */
__attribute__((target("bf16"))) static int bf16_dot_pair(const uint8_t *raw, const nf12_block *packed,
                                                         int offset, const uint16_t *x, int k, float *out) {
  float32x4_t a[4] = {0}, b[4] = {0};
  uint16x8_t exceptional = vdupq_n_u16(0);
  int pos = 0;
  for (; k - pos >= 32; pos += 32) {
    uint16x8_t w[4];
    bool check;
    int rc = bf16_load32(raw ? raw + 2 * (size_t)pos : NULL, packed, offset + pos, w, &check);
    if (rc < 0) return rc;
    for (int v = 0; v < 4; ++v) {
      if (check) exceptional = vorrq_u16(exceptional, exceptional_bf16(w[v]));
      bfloat16x8_t weight = vreinterpretq_bf16_u16(w[v]);
      a[v] = vbfdotq_f32(a[v], weight, vreinterpretq_bf16_u16(vld1q_u16(x + pos + 8 * v)));
      b[v] = vbfdotq_f32(b[v], weight, vreinterpretq_bf16_u16(vld1q_u16(x + k + pos + 8 * v)));
    }
  }
  if (vmaxvq_u16(exceptional))
    pos = 0;
  else {
    out[0] += vaddvq_f32(vaddq_f32(vaddq_f32(a[0], a[1]), vaddq_f32(a[2], a[3])));
    out[1] += vaddvq_f32(vaddq_f32(vaddq_f32(b[0], b[1]), vaddq_f32(b[2], b[3])));
  }
  if (pos == k) return 0;
  for (int j = 0; j < 2; ++j) {
    int rc = bf16_dot(raw ? raw + 2 * (size_t)pos : NULL, packed, offset + pos,
                      (const uint8_t *)(x + j * k + pos), k - pos, out + j);
    if (rc < 0) return rc;
  }
  return 0;
}
#endif

int b2nd_has_bfdot(void) {
#ifdef B2ND_APPLE_BFDOT
  pthread_once(&bfdot_once, probe_bfdot);
  return apple_bfdot;
#else
  return 0;
#endif
}

static int bf16_matrix_block(matrix_job *j, int64_t row) {
  b2nd_array_t *a = j->left.view.array;
  int64_t chunk = row / a->chunkshape[0];
  int block = (int)(row % a->chunkshape[0]) / a->blockshape[0];
  if (chunk != j->active_chunk) {
    if (j->owns_chunk) free(j->encoded_matrix);
    j->owns_chunk = false;
    j->encoded_matrix = NULL;
    j->active_chunk = chunk;
    j->active_block = -1;
    if (j->fused) {
      j->encoded_size = b2nd_encoded_chunk(j->left.reader, chunk, &j->encoded_matrix, &j->owns_chunk);
      if (j->encoded_size <= 0) return j->encoded_size < 0 ? j->encoded_size : BLOSC2_ERROR_DATA;
    }
  }
  if (block == j->active_block) return 0;
  j->active_block = block;
  j->raw_block = NULL;
  j->packed.groups = NULL;
  if (j->encoded_matrix) {
    const uint8_t *stream;
    bool special = false;
    int length;
    int raw = (int)(a->blocknitems * 2);
    int rc = b2nd_nf12_stream(j->encoded_matrix, j->encoded_size, a->sc->chunksize, raw, block, &stream,
                              &length, &special);
    if (rc < 0) return rc;
    if (rc == 0) {
      if (length == raw) {
        j->raw_block = stream;
        j->raw_blocks++;
        return 0;
      }
      rc = nf12_open(&j->packed, stream, length, raw);
      if (rc < 0) return rc;
      j->fused_blocks++;
      return 0;
    }
    if (special) j->special_blocks++;
  }
  j->buffered_blocks++;
  return 0;
}

static int bf16_product(matrix_job *j, int64_t first, int rows, uint8_t *dst) {
  b2nd_array_t *a = j->left.view.array;
  for (int i = 0; i < rows; ++i) {
    int64_t row = first + i;
    float sum = 0;
    int offset = 0;
    if (j->inner && a) {
      int rc = bf16_matrix_block(j, row);
      if (rc < 0) return rc;
      if (j->packed.groups || j->raw_block)
        offset = (int)(row % a->chunkshape[0] % a->blockshape[0]) * j->left.leading;
    }
    const uint8_t *p = NULL;
    if (j->inner && !j->packed.groups && !j->raw_block) {
      int rc = band_pointer(&j->left, row, 0, &p);
      if (rc < 0) return rc;
    }
    if (j->raw_block) p = j->raw_block + (size_t)offset * 2;
    for (int k = 0; k < j->inner;) {
      const uint8_t *x;
      int count = (int)j->inner - k, rc;
      if (j->shared_vector) x = j->shared_vector + (size_t)k * 2;
      else {
        count = band_span(&j->right, 0, k, count);
        rc = band_pointer(&j->right, k, 0, &x);
        if (rc < 0) return rc;
      }
      const uint8_t *raw = p ? p + (size_t)k * 2 : NULL;
      const nf12_block *packed = j->packed.groups ? &j->packed : NULL;
#ifdef B2ND_APPLE_BFDOT
      if (j->use_bfdot && (j->shared_vector || !j->right.view.array || bf16_vector_safe(x, count)))
        rc = bf16_dot_apple(raw, packed, offset + k, x, count, &sum);
      else
#endif
        rc = bf16_dot(raw, packed, offset + k, x, count, &sum);
      if (rc < 0) return rc;
      k += count;
    }
    if (j->width == 4)
      memcpy(dst + (size_t)i * 4, &sum, 4);
    else {
      uint16_t word = b2nd_float_to_bf16(sum);
      memcpy(dst + (size_t)i * 2, &word, 2);
    }
    j->calls++;
  }
  return 0;
}

/* Pack a bounded BF16 panel for the FP32 backend, widening backwards in place. */
static int widen_panel(matrix_reader *reader, size_t base, int64_t row, int64_t col, int rows, int cols,
                       uint8_t *panel) {
  int rc = read_panel(reader, base, row, col, rows, cols, panel, 2);
  if (rc < 0) return rc;
  for (size_t i = (size_t)rows * cols; i-- > 0;) {
    uint16_t bits;
    memcpy(&bits, panel + 2 * i, 2);
    ((float *)panel)[i] = widen_bf16(bits);
  }
  return 0;
}

/* Read an encoded row band directly. Narrow BFDOT tiles share the unpack in registers;
 * wider products decode once into a bounded FP32 panel reused by the BLAS backend. */
static int bf16_stream_tile(matrix_job *j, int64_t first, int64_t inner, int m, int k, int n, bool skinny,
                            bool safe_rhs) {
  b2nd_array_t *a = j->left.view.array;
  for (int i = 0; i < m; ++i) {
    int64_t row = first + i;
    int rc = bf16_matrix_block(j, row);
    if (rc < 0) return rc;
    int offset = (int)(row % a->chunkshape[0] % a->blockshape[0]) * j->left.leading + (int)inner;
    const uint8_t *raw = NULL;
    const nf12_block *packed = j->packed.groups ? &j->packed : NULL;
    if (j->raw_block)
      raw = j->raw_block + 2 * (size_t)offset;
    else if (!packed) {
      rc = band_pointer(&j->left, row, inner, &raw);
      if (rc < 0) return rc;
    }
#ifdef B2ND_APPLE_BFDOT
    if (skinny) {
      const uint16_t *x = (const uint16_t *)j->b;
      float *acc = (float *)j->c + (size_t)i * n;
      int col = 0;
      if (safe_rhs)
        for (; col + 1 < n; col += 2) {
          rc = bf16_dot_pair(raw, packed, offset, x + (size_t)col * k, k, acc + col);
          if (rc < 0) return rc;
        }
      for (; col < n; ++col) {
        const uint8_t *v = (const uint8_t *)(x + (size_t)col * k);
        rc = safe_rhs ? bf16_dot_apple(raw, packed, offset, v, k, acc + col)
                      : bf16_dot(raw, packed, offset, v, k, acc + col);
        if (rc < 0) return rc;
      }
      continue;
    }
#else
    (void)safe_rhs;
#endif
    float *dst = (float *)j->a + (size_t)i * k;
    if (raw) {
      for (int s = 0; s < k; ++s) {
        uint16_t bits;
        memcpy(&bits, raw + 2 * (size_t)s, 2);
        dst[s] = widen_bf16(bits);
      }
    } else
      for (int pos = 0; pos < k;) {
#ifdef B2ND_APPLE_BFDOT
        if (k - pos >= 32) {
          uint16x8_t w[4];
          bool check;
          rc = bf16_load32(NULL, packed, offset + pos, w, &check);
          if (rc < 0) return rc;
          for (int v = 0; v < 4; ++v) {
            vst1q_f32(dst + pos + 8 * v, vreinterpretq_f32_u32(vshll_n_u16(vget_low_u16(w[v]), 16)));
            vst1q_f32(dst + pos + 8 * v + 4, vreinterpretq_f32_u32(vshll_n_u16(vget_high_u16(w[v]), 16)));
          }
          pos += 32;
          continue;
        }
#endif
        uint16_t words[8];
        rc = nf12_unpack8(packed, packed->groups + 12 * (size_t)((offset + pos) / 8), words);
        if (rc < 0) return rc;
        int count = k - pos < 8 ? k - pos : 8;
        for (int s = 0; s < count; ++s)
          dst[pos + s] = widen_bf16(words[s]);
        pos += count;
      }
  }
  if (!skinny) b2nd_blas_multiply(j->backend, 4, m, k, n, j->a, j->b, j->c);
  return 0;
}

/* Return the K span consumed, stopping at an outer contraction-axis boundary. */
static int panel_product(matrix_job *job, size_t left, size_t right, int64_t row, int64_t col,
                              int64_t inner, int m, int k, int n) {
  int rc = 0;
  size_t left_base = left, right_base = right;
  int64_t position = inner;
  if (job->reduction) {
    const matrix_reduction *r = job->reduction;
    int64_t run = r->shape[r->ndim - 1];
    position = inner % run;
    if (k > run - position) k = (int)(run - position);
    int64_t index = inner / run;
    for (int d = r->ndim - 1; d-- > 0;) {
      int64_t coord = index % r->shape[d];
      left_base = advance(left_base, coord, r->left_stride[d]);
      right_base = advance(right_base, coord, r->right_stride[d]);
      index /= r->shape[d];
    }
  }
  if (job->types) {
    const b2nd_contract_spec *t = job->types;
    int aw = job->left.view.typesize, bw = job->right.view.typesize;
    rc = read_panel(&job->left, left_base, row, position, m, k, job->a, aw);
    if (rc < 0) return rc;
    rc = read_panel(&job->right, right_base, position, col, k, n, job->b, bw);
    if (rc < 0) return rc;
    job->gathered += (size_t)m*k*aw + (size_t)k*n*bw;
    b2nd_convert_panel(job->a, (size_t)m*k, t->kind[0], aw, t->swap[0], t->kind[2],
                       job->compute_width, t->conjugate);
    b2nd_convert_panel(job->b, (size_t)k*n, t->kind[1], bw, t->swap[1], t->kind[2],
                       job->compute_width, false);
    b2nd_multiply_panel(job->backend, t->kind[2], job->compute_width, m, k, n, job->a, job->b, job->c);
    return k;
  }
  bool skinny = job->stream_weights && job->use_bfdot;
  bool safe_rhs = false;
#ifdef B2ND_APPLE_BFDOT
  if (skinny) {
    uint16_t *columns = (uint16_t *)job->b;
    uint8_t *source = job->b + (size_t)2 * k * n;
    rc = read_panel(&job->right, right_base, position, col, k, n, source, 2);
    if (rc < 0) return rc;
    safe_rhs = bf16_vector_safe(source, k * n);
    for (int s = 0; s < k; ++s)
      for (int z = 0; z < n; ++z)
        memcpy(columns + (size_t)z * k + s, source + 2 * ((size_t)s * n + z), 2);
  }
#endif
  if (!skinny) rc = widen_panel(&job->right, right_base, position, col, k, n, job->b);
  if (rc < 0) return rc;
  job->gathered += (size_t)k * n * 2;
  if (job->stream_weights) {
    rc = bf16_stream_tile(job, row, inner, m, k, n, skinny, safe_rhs);
    if (rc < 0) return rc;
    return k;
  }
  rc = widen_panel(&job->left, left_base, row, position, m, k, job->a);
  if (rc < 0) return rc;
  job->gathered += (size_t)m * k * 2;
  b2nd_blas_multiply(job->backend, 4, m, k, n, job->a, job->b, job->c);
  return k;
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

static int encode_output_chunk(matrix_job *job) {
  b2nd_array_t *a = job->out.array;
  int width = job->width;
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
    int rc = b2nd_copy_buffer2(a->ndim,width,job->logical,shape,start,stop,
        job->physical+(size_t)block*a->blocknitems*width,blockshape,zero);
    if (rc < 0) return rc;
  }
  job->cbytes = blosc2_compress_ctx(job->compressor,job->physical,a->sc->chunksize,
      job->encoded,a->sc->chunksize+BLOSC2_MAX_OVERHEAD);
  return job->cbytes > 0 ? 0 : (job->cbytes < 0 ? job->cbytes : BLOSC2_ERROR_FAILURE);
}

/* Compute W @ X.T by weight rows and store each tile in batch-first order. */
static void projection_chunk(void *opaque) {
  matrix_job *j = opaque;
  const int width = j->width;
  const int64_t tokens = j->extent[0], features = j->extent[1];
  size_t pitch = (size_t)features;
  uint8_t *dst = j->logical;
  if (j->projection_dst) {
    dst = j->projection_dst;
    pitch = j->projection_pitch;
  } else if (!j->out.array) {
    pitch = (size_t)(j->out.strides[0] / width);
    dst = (uint8_t *)j->out.data + advance(advance(j->out.offset, j->start[0], j->out.strides[0]),
                                           j->start[1], j->out.strides[1]);
  }
  j->status = 0;
  j->calls = j->gathered = 0;
  int previous = b2nd_blas_thread_enter(j->backend);
  if (previous < 0) { j->status = BLOSC2_ERROR_FAILURE; return; }
  if (j->bf16) {
    j->status = bf16_product(j, j->start[1], (int)features, dst);
  } else for (int64_t f = 0; f < features; f += j->tile_m) {
    int m = features - f < j->tile_m ? (int)(features - f) : j->tile_m;
    for (int64_t t = 0; t < tokens; t += j->tile_n) {
      int n = tokens - t < j->tile_n ? (int)(tokens - t) : j->tile_n;
      memset(j->c, 0, (size_t)m * n * sizeof(float));
      for (int64_t pos = 0; pos < j->inner;) {
        int k = j->inner - pos < j->tile_k ? (int)(j->inner - pos) : j->tile_k;
        int used = panel_product(j, j->left.view.offset, j->right.view.offset, j->start[1] + f,
                                      j->start[0] + t, pos, m, k, n);
        if (used < 0) { j->status = used; goto done; }
        j->calls++;
        pos += used;
      }
      for (int token = 0; token < n; ++token) {
        uint8_t *row = dst + ((size_t)(t + token) * pitch + f) * width;
        for (int i = 0; i < m; ++i) {
          float value = ((float *)j->c)[(size_t)i * n + token];
          if (width == 4) memcpy(row + (size_t)i * 4, &value, 4);
          else {
            uint16_t word = b2nd_float_to_bf16(value);
            memcpy(row + (size_t)i * 2, &word, 2);
          }
        }
      }
    }
  }
  if (j->status == 0 && j->out.array && !j->projection_dst) j->status = encode_output_chunk(j);
done:
  b2nd_blas_thread_leave(j->backend, previous);
}

static void matrix_chunk(void *opaque) {
  matrix_job *job = opaque;
  const b2nd_matmul_view *out = &job->out;
  int ndim = out->ndim, m_axis = ndim-2, n_axis = ndim-1, width = job->width;
  int previous = b2nd_blas_thread_enter(job->backend);
  if (previous < 0) { job->status = BLOSC2_ERROR_FAILURE; return; }
  job->status = 0; job->calls = job->gathered = 0;
  int64_t rows = job->extent[m_axis], cols = job->extent[n_axis];
  if (job->bf16 && !out->array) {
    size_t offset = advance(out->offset, job->start[0], out->strides[0]);
    job->status = bf16_product(job, job->start[0], (int)rows, (uint8_t *)out->data + offset);
    goto done;
  }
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
    uint8_t *logical = (job->projection_dst ? job->projection_dst : job->logical) +
                       batch*(size_t)rows*cols*width;
    if (job->bf16) {
      job->status = bf16_product(job, job->start[0], (int)rows, logical);
      if (job->status < 0) goto done;
    } else if (job->row_bands) {
      job->status = row_band_product(job, (int)rows, (int)cols, logical);
      if (job->status < 0) goto done;
    } else for (int64_t row = 0; row < rows; row += job->tile_m) {
      int m = (int)(rows-row < job->tile_m ? rows-row : job->tile_m);
      for (int64_t col = 0; col < cols; col += job->tile_n) {
        int n = (int)(cols-col < job->tile_n ? cols-col : job->tile_n);
        int compute_width = job->compute_width;
        memset(job->c,0,(size_t)m*n*compute_width);
        bool direct_dot = !job->bf16_panels && !job->types && m == 1 && n == 1 && !job->left.reader && !job->right.reader &&
            job->left.view.strides[job->left.view.ndim-1] == width &&
            job->right.view.strides[job->right.view.ndim-2] == width;
        size_t abyte = advance(left,job->start[m_axis]+row,job->left.view.strides[job->left.view.ndim-2]);
        size_t bbyte = advance(right,job->start[n_axis]+col,job->right.view.strides[job->right.view.ndim-1]);
        direct_dot = direct_dot && ((uintptr_t)job->left.view.data+abyte)%width == 0 &&
                                  ((uintptr_t)job->right.view.data+bbyte)%width == 0;
        int lda = 0, ldb = 0; bool transa = false, transb = false;
        bool direct_gemm = !job->bf16_panels && !job->types && m > 1 && n > 1 && job->backend != B2_MATMUL_BACKEND_NAIVE &&
            blas_layout(&job->left.view,abyte,&lda,&transa) && blas_layout(&job->right.view,bbyte,&ldb,&transb);
        int step = direct_dot || job->direct_gemv ? INT_MAX : job->tile_k;
        for (int64_t inner = 0; inner < job->inner;) {
          int k = (int)(job->inner-inner < step ? job->inner-inner : step);
          const void *a = job->a, *b = job->b;
          if (job->bf16_panels || job->types) {
            int used = panel_product(job,left,right,job->start[m_axis]+row,job->start[n_axis]+col,inner,m,k,n);
            if (used < 0) { job->status = used; goto done; }
            inner += used;
            job->calls++;
            continue;
          }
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
          else b2nd_blas_multiply(job->backend,compute_width,m,k,n,a,b,job->c);
          job->calls++;
          inner += k;
        }
        for (int i = 0; i < m; ++i) {
          uint8_t *dst = logical+((size_t)(row+i)*cols+col)*width;
          if (width == compute_width) memcpy(dst,job->c+(size_t)i*n*width,(size_t)n*width);
          else for (int s = 0; s < n; ++s) {
            float value = ((float *)job->c)[(size_t)i*n+s];
            unsigned flags = 0;
            uint16_t bits = job->types && job->types->kind[2] == 'f'
                              ? b2nd_narrow_half(value, &flags) : b2nd_float_to_bf16(value);
            memcpy(dst + (size_t)s*2, &bits, 2);
          }
        }
      }
    }
    if (!out->array) {
      size_t base = batch_offset(out,coords,ndim);
      base = advance(advance(base,job->start[m_axis],out->strides[m_axis]),job->start[n_axis],out->strides[n_axis]);
      for (int64_t row = 0; row < rows; ++row)
        memcpy((uint8_t *)out->data+advance(base,row,out->strides[m_axis]),logical+(size_t)row*cols*width,(size_t)cols*width);
    }
  }
  if (out->array && !job->projection_dst) job->status = encode_output_chunk(job);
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
  if (side == 1 && a->ndim == 2 && v->shape[1] == 1 && a->shape[0] == 1 &&
      a->shape[1] == v->shape[0] && a->extchunkshape[0] == 1) {
    b2nd_matmul_view physical = *v;
    physical.shape[0] = 1;
    physical.shape[1] = v->shape[0];
    physical.strides[1] = v->typesize;
    if (!stored_grid(&physical, chunks, axes)) return false;
    r->band_axis = 0;
    r->band_size = a->chunkshape[1];
    return a->sc->nchunks == 1 + (a->shape[1] - 1) / r->band_size;
  }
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

static b2nd_matmul_view transpose2(b2nd_matmul_view v) {
  int64_t size = v.shape[0], stride = v.strides[0];
  v.shape[0] = v.shape[1]; v.strides[0] = v.strides[1];
  v.shape[1] = size; v.strides[1] = stride;
  return v;
}

static int matmul_views(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    const b2nd_matmul_view *output, const b2nd_matmul_options *options, b2nd_matmul_view_report *report,
    const matrix_call *call) {
  const b2nd_contract_spec *types = call ? call->types : NULL;
  bool bf16 = call && !types, gemv_only = bf16 && call->gemv_only;
  b2nd_bf16_mode mode = bf16 ? call->mode : B2ND_BF16_BUFFERED;
  const matrix_reduction *reduction = call ? call->reduction : NULL;
  b2nd_bf16_report *bf_report = bf16 ? call->report : NULL;
  b2nd_matmul_view_report result = {0};
  if (report) *report = result;
  if (!left || !right || !output || (options && options->nthreads < 0)) return BLOSC2_ERROR_INVALID_PARAM;
  int width = output->typesize;
  b2nd_matmul_view src[2] = {*left,*right}, out = *output;
  int input_width = bf16 ? 2 : width;
  bool typed = types != NULL;
  if (gemv_only && (out.ndim != 2 || left->ndim != 2 || right->ndim != 2 ||
      right->shape[1] != 1 || out.shape[1] != 1)) return 1;
  if ((!typed && (bf16 ? (width != 2 && width != 4) : (width != 4 && width != 8))) ||
      !view_valid(&out, width, typed) || !contiguous(&out) ||
      !view_valid(&src[0], typed ? src[0].typesize : input_width, typed) ||
      !view_valid(&src[1], typed ? src[1].typesize : input_width, typed) ||
      out.ndim != (src[0].ndim > src[1].ndim ? src[0].ndim : src[1].ndim) ||
      src[0].shape[src[0].ndim-1] != src[1].shape[src[1].ndim-2] ||
      src[0].shape[src[0].ndim-2] != out.shape[out.ndim-2] ||
      src[1].shape[src[1].ndim-1] != out.shape[out.ndim-1] ||
      ((!typed || !types->read[0]) && aliases(&src[0],&out)) ||
      ((!typed || !types->read[1]) && aliases(&src[1],&out))) return BLOSC2_ERROR_INVALID_PARAM;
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
  bool synchronous = !native_storage(src[0].array) || !native_storage(src[1].array);
  if (synchronous && !typed) return 1;
  if (types && (types->read[0] || types->read[1])) synchronous = true;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  int64_t chunks[ND], grid[ND];
  int output_axes[B2ND_MAX_DIM] = {0};
  if (out.array) {
    if (!stored_grid(&out,chunks,output_axes)) return BLOSC2_ERROR_INVALID_PARAM;
    if (blosc2_ctx_get_cparams(out.array->sc->cctx,&cp) < 0 || cp.prefilter || cp.instr_codec ||
        cp.typesize != width) return 1;
    if (cp.compcode >= BLOSC_LAST_CODEC || cp.use_dict || cp.compcode2 || cp.tuner_id != BLOSC_STUNE)
      synchronous = true;
    for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) if (!b2nd_compute_filter(cp.filters[i])) synchronous = true;
    const blosc2_frame_s *frame = (const blosc2_frame_s *)out.array->sc->frame;
    if (frame && (frame->locking || frame->schunk != out.array->sc)) synchronous = true;
    if (synchronous && !typed) return 1;
    cp.schunk = out.array->sc;
  } else {
    cp.nthreads = blosc2_get_nthreads();
    for (int d = 0; d < out.ndim; ++d) {
      int limit = d < out.ndim-2 ? (d == out.ndim-3 ? 64 : 1) : MATMUL_TILE;
      if (result.execution.gemv && d >= out.ndim-2) limit = MATMUL_INNER;
      chunks[d] = out.shape[d] < limit ? out.shape[d] : limit;
    }
  }
  int threads = options && options->nthreads ? options->nthreads : cp.nthreads;
  if (synchronous) threads = 1;
  if (threads < 1) return BLOSC2_ERROR_INVALID_PARAM;
  size_t budget = options && options->max_scratch_bytes ? options->max_scratch_bytes : 64*1024*1024;
#ifdef BLOSC2_USE_METAL
  if (bf16 && call->metal && mode != B2ND_BF16_BUFFERED && !out.array && width == 4 && out.ndim == 2 &&
      b2nd_get_matmul_backend() == B2_MATMUL_BACKEND_AUTO) {
    const b2nd_matmul_view *x = &src[call->metal->transpose ? 0 : 1];
    if (!x->array && contiguous(x)) {
      int rc = b2nd_metal_execute(call->metal, x, &out, budget);
      if (rc != 1) return rc;
    }
  }
#endif
  size_t tasks = 1, chunkitems = 1;
  for (int d = 0; d < out.ndim; ++d) {
    grid[d] = 1+(out.shape[d]-1)/chunks[d];
    if (!blosc2_checked_mul_size(tasks,(size_t)grid[d],&tasks) ||
        !blosc2_checked_mul_size(chunkitems,(size_t)chunks[d],&chunkitems)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (out.array && tasks != (uint64_t)out.array->sc->nchunks) return BLOSC2_ERROR_INVALID_PARAM;
  matrix_reader bands[2] = {0};
  bool left_band = src[0].ndim == 2 && (!src[0].array || src[0].array->ndim == 2) &&
      row_band_layout(&src[0],0,&bands[0]);
  bool projection = false;
  if (bf16 && mode != B2ND_BF16_BUFFERED && !gemv_only && !reduction && out.ndim == 2 && out.shape[1] > 1 &&
      (!left_band || !src[0].array || out.shape[1] >= out.shape[0]) && src[0].shape[1] > 0 && src[1].array && src[1].array->ndim == 2 &&
      (src[1].array->sc->clevel == 0 || src[1].array->sc->compcode == BLOSC_BLIZZ)) {
    b2nd_matmul_view weights = transpose2(src[1]);
    matrix_reader band = {0};
    if (row_band_layout(&weights, 0, &band) && weights.array->blockshape[1] == band.leading) {
      src[1] = transpose2(src[0]);
      src[0] = weights;
      bands[0] = band;
      left_band = projection = true;
    }
  }
  bool fused = mode == B2ND_BF16_FUSED ||
               (bf16 && mode == B2ND_BF16_AUTO && (projection || b2nd_has_bfdot()));
  const int ma = projection ? 1 : out.ndim - 2, na = projection ? 0 : out.ndim - 1;
  int m = result.execution.gemv && out.shape[na] == 1 ? MATMUL_INNER : MATMUL_TILE;
  int n = result.execution.gemv && out.shape[ma] == 1 ? MATMUL_INNER : MATMUL_TILE;
  if (m > chunks[ma]) m = (int)chunks[ma];
  if (n > chunks[na]) n = (int)chunks[na];
  if (m > out.shape[ma]) m = (int)out.shape[ma];
  if (n > out.shape[na]) n = (int)out.shape[na];
  int k = result.execution.gemv || (!src[0].array && !src[1].array) ? MATMUL_INNER : MATMUL_TILE;
  if (!call && out.shape[out.ndim-2] == 1 && out.shape[out.ndim-1] == 1 &&
      src[0].strides[src[0].ndim-1] == width && src[1].strides[src[1].ndim-2] == width)
    k = 32768;
  if (src[0].shape[src[0].ndim-1] < k) k = (int)src[0].shape[src[0].ndim-1];
  size_t backend_workers = (size_t)threads;
  bool bf16_vector = bf16 && !reduction && left_band && out.ndim == 2 && out.shape[na] == 1 &&
      row_band_layout(&src[1],1,&bands[1]) && bands[1].leading == 1;
  if (gemv_only && !bf16_vector && src[0].shape[1]) return 1;
  if (gemv_only && !src[0].shape[1]) bf16_vector = true;
  bool integral = types && strchr("biu", types->kind[2]);
  result.execution.backend = bf16_vector || integral ? B2_MATMUL_BACKEND_NAIVE :
      b2nd_blas_admit(b2nd_get_selected_matmul_backend(),threads,&backend_workers);
  bool row_bands = bf16_vector || (!call && result.execution.backend != B2_MATMUL_BACKEND_NAIVE &&
      src[0].shape[src[0].ndim-1] > 0 && (src[0].array || src[1].array) &&
      row_band_layout(&src[0],0,&bands[0]) && row_band_layout(&src[1],1,&bands[1]));
  bool stream_weights = bf16 && !reduction && !bf16_vector && fused && left_band && out.ndim == 2 &&
      src[0].array && src[0].array->blockshape[1] == bands[0].leading && bands[0].leading % 8 == 0;
  bool skinny = stream_weights && n <= 4 && b2nd_has_bfdot();
  if (skinny) {
    k = src[0].shape[1] < 32768 ? (int)src[0].shape[1] : 32768;
    result.execution.backend = B2_MATMUL_BACKEND_NAIVE;
    backend_workers = (size_t)threads;
  }
  int compute_width = bf16 || (typed && !integral && width == 2) ? 4 : width;
  int vector_leading = 0; bool vector_transpose = false;
  bool direct_gemv = !call && result.execution.backend != B2_MATMUL_BACKEND_NAIVE &&
      resident_gemv_layout(src,&out,&vector_leading,&vector_transpose);
  size_t left_panel = (direct_gemv || row_bands || skinny) ? 0 : (size_t)m*k*compute_width;
  size_t right_panel = (direct_gemv || row_bands) ? 0 : (size_t)k*n*compute_width;
  size_t panels = left_panel+right_panel+(row_bands ? 0 : (size_t)m*n*compute_width), buffers;
  /* A batch of row dots often fits in one output chunk. Divide it on
   * source chunk boundaries so workers do not decode each other's rows. */
  bool row_dots = out.ndim == 3 && out.shape[1] == 1 && out.shape[2] == 1 &&
                  !reduction && src[0].shape[src[0].ndim - 1] >= 32;
  /* A multi-axis contraction can reduce a large tensor to one output chunk.
   * Partition rows when sharing a resident right operand needs no extra decodes. */
  bool row_tiles = reduction && tasks == 1 && out.ndim == 2 && !src[1].array &&
                   out.shape[0] > MATMUL_TILE;
  int split_axis = projection ? 1 : 0;
  int64_t unit = MATMUL_TILE;
  if (row_tiles && src[0].array && src[0].array->ndim && src[0].strides[0] == src[0].typesize) {
    int32_t rows = src[0].array->chunkshape[src[0].array->ndim - 1];
    if (rows > 0) unit = rows;
  }
  if (row_dots) for (int s = 0; s < 2; s++) {
    b2nd_array_t *a = src[s].array;
    if (a && a->ndim == 2 && a->shape[0] == out.shape[0] && a->chunkshape[0] > 0) {
      unit = a->chunkshape[0];
      break;
    }
  }
  bool split = (projection || row_dots || row_tiles) && out.array && tasks < (size_t)threads && threads > 1 &&
               chunks[split_axis] > unit && out.shape[split_axis] > unit;
  size_t shared_bytes = 0;
  size_t output_bytes = out.array ? (size_t)out.array->sc->chunksize : 0;
  if (out.array) {
    if (!blosc2_checked_mul_size(3,output_bytes,&buffers) ||
        !blosc2_checked_add_size(buffers,BLOSC2_MAX_OVERHEAD,&buffers)) return BLOSC2_ERROR_INVALID_PARAM;
    if (split) { shared_bytes = buffers; buffers = 0; }
  } else if (bf16_vector || projection) buffers = 0;  // Write directly to the resident destination.
  else if (!blosc2_checked_mul_size(chunkitems,(size_t)width,&buffers)) return BLOSC2_ERROR_INVALID_PARAM;
  if (!blosc2_checked_add_size(buffers,panels,&buffers)) return BLOSC2_ERROR_INVALID_PARAM;
  const b2nd_array_t *matrix = src[0].array;
  bool encoded_reader = (bf16_vector || stream_weights) && matrix && matrix->ndim == 2 && matrix->nitems &&
      (matrix->sc->compcode == BLOSC_BLIZZ ? fused : matrix->sc->clevel == 0) &&
      bands[0].leading % 8 == 0 && matrix->blockshape[1] == bands[0].leading &&
      (*(const uint8_t *)&(const uint16_t){1} == 1);
  // Resident chunks are borrowed. In-memory frames can synthesize a special header.
  const blosc2_frame_s *frame = encoded_reader ? (const blosc2_frame_s *)matrix->sc->frame : NULL;
  size_t fetch_scratch = encoded_reader && frame ? BLOSC2_MAX_OVERHEAD : 0;
  if (frame && (frame->sframe || !frame->cframe)) fetch_scratch += (size_t)matrix->sc->chunksize;
  size_t minimum, cache_min[2] = {0};
  if (!blosc2_checked_add_size(buffers,65536,&minimum)) return BLOSC2_ERROR_INVALID_PARAM;
  for (int s = 0; s < 2; ++s) if (src[s].array && src[s].array->nitems) {
    if (src[s].array->sc->chunksize <= 0) return BLOSC2_ERROR_INVALID_PARAM;
    cache_min[s] = (size_t)src[s].array->sc->chunksize;
    if (s == 0 && !blosc2_checked_add_size(minimum,fetch_scratch,&minimum)) return BLOSC2_ERROR_INVALID_PARAM;
    if (!blosc2_checked_add_size(minimum,cache_min[s],&minimum)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (shared_bytes > budget || minimum > budget - shared_bytes) return 1;
  size_t worker_budget = budget - shared_bytes;
  bool direct_dot = !call && !out.array && items == 1 && !src[0].array && !src[1].array &&
      src[0].strides[src[0].ndim-1] == width && src[1].strides[src[1].ndim-2] == width &&
      ((uintptr_t)src[0].data+src[0].offset)%width == 0 &&
      ((uintptr_t)src[1].data+src[1].offset)%width == 0;
  if (direct_dot) {
    tasks = (size_t)(src[0].shape[src[0].ndim-1]/65536);
    if (!tasks) tasks = 1;
  }
  size_t workers = (size_t)threads < MATMUL_WORKERS ? (size_t)threads : MATMUL_WORKERS;
  if (workers > worker_budget/minimum) workers = worker_budget/minimum;
  if (workers > backend_workers) workers = backend_workers;
  int64_t row_units = 0, rows_per_unit = 1;
  if (!projection && bf16_vector && !out.array && tasks > 1 && workers > 1 && src[0].shape[1] > 0) {
    // Group borrowed chunks by block and fetched or decoded chunks by whole chunk.
    if (matrix) {
      rows_per_unit = matrix->chunkshape[0];
      // Higher levels normally need a whole chunk decoded. Keep it on one worker.
      if (encoded_reader && matrix->sc->clevel <= 5 && (!frame || (!frame->sframe && frame->cframe)) &&
          rows_per_unit % matrix->blockshape[0] == 0)
        rows_per_unit = matrix->blockshape[0];
    }
    int64_t units = 1 + (out.shape[0] - 1) / rows_per_unit;
    // Keep at least half the usual row tile per worker on small products.
    size_t useful = (size_t)out.shape[0] / (MATMUL_INNER / 2);
    if (useful > workers) useful = workers;
    // Keep the existing grid if whole storage units would serialize a large chunk.
    if ((size_t)units >= useful) {
      row_units = units;
      tasks = useful;
    }
  }
  size_t parallel_tasks = tasks;
  if (split) {
    int64_t features = chunks[split_axis] < out.shape[split_axis] ? chunks[split_axis] : out.shape[split_axis];
    parallel_tasks = (size_t)(1 + (features - 1) / unit);
  }
  if (workers > parallel_tasks) workers = parallel_tasks;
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
  uint8_t *shared_vector = NULL;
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
  bool use_bfdot = false;
#ifdef B2ND_APPLE_BFDOT
  use_bfdot = bf16_vector && src[1].shape[0] >= 32 && b2nd_has_bfdot() &&
      (src[1].array || bf16_vector_safe((const uint8_t *)src[1].data + src[1].offset, (int)src[1].shape[0]));
#endif
  for (size_t i = 0; i < workers; ++i) {
    matrix_job *j = &jobs[i];
    j->bf16 = bf16_vector;
    j->bf16_panels = bf16 && !bf16_vector;
    j->stream_weights = stream_weights;
    j->use_bfdot = use_bfdot || skinny;
    j->fused = encoded_reader;
    result.execution.scratch_bytes += fetch_scratch;
    j->active_chunk = j->active_block = -1;
    j->row_bands = row_bands;
    j->left = bands[0]; j->right = bands[1];
    j->out = out; j->width = width; j->backend = result.execution.backend;
    memcpy(j->output_axes,output_axes,sizeof(output_axes));
    j->reduction = reduction;
    j->types = types;
    j->compute_width = compute_width;
    j->inner = reduction ? reduction->total : src[0].shape[src[0].ndim-1];
    j->tile_m = m; j->tile_n = n; j->tile_k = k;
    j->direct_gemv = direct_gemv; j->vector_leading = vector_leading; j->vector_transpose = vector_transpose;
    size_t job_bytes = buffers + (i == 0 ? shared_bytes : 0);
    if (job_bytes) {
      j->scratch = malloc(job_bytes);
      if (!j->scratch) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
      j->a = j->scratch;
      j->b = j->a+left_panel;
      j->c = j->b+right_panel;
      j->logical = j->scratch+panels;
      if (out.array && (!split || i == 0)) {
        j->physical = j->logical + output_bytes;
        j->encoded = j->physical + output_bytes;
      }
      result.execution.scratch_bytes += job_bytes;
    }
    if (out.array && (!split || i == 0)) {
      j->compressor = blosc2_create_cctx(cp);
      if (!j->compressor) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
    }
    if (j->compressor && (j->compressor->nthreads != 1 || j->compressor->blocksize != cp.blocksize)) { rc = 1; goto done; }
    matrix_reader *readers[2] = {&j->left,&j->right};
    size_t extra = (worker_budget/workers-minimum)/2;
    for (int s = 0; s < 2; ++s) {
      readers[s]->view = src[s];
      if (types) readers[s]->read = types->read[s];
      if (!src[s].array) continue;
      size_t cache = row_bands ? (s == 1 ? right_cache : cache_min[s]) : cache_min[s]+extra;
      if (cache_min[s] && cache/cache_min[s] > 256) cache = cache_min[s]*256;
      int element = src[s].typesize;
      bool matrix_cache = (row_bands && s == 1 && right_cache > cache_min[s]) || src[s].ndim > 2 ||
          (src[s].shape[src[s].ndim-1] > 1 && src[s].strides[src[s].ndim-1] != element);
      rc = matrix_cache ? b2nd_field_reader_open_matrix(src[s].array,(size_t)element,cache,&readers[s]->reader) :
                        b2nd_field_reader_open(src[s].array,0,(size_t)element,cache,&readers[s]->reader);
      if (rc < 0) goto done;
      if (!synchronous) {
        rc = b2nd_field_reader_private_decoder(readers[s]->reader);
        if (rc < 0) goto done;
      }
      int lock = s == 1 && src[0].array && src[0].array->sc == src[1].array->sc ? 0 : s;
      b2nd_field_reader_set_fetch_lock(readers[s]->reader,&locks[lock]);
      size_t allocated = b2nd_field_reader_cache_bytes(readers[s]->reader);
      result.execution.cache_bytes += allocated;
      result.execution.scratch_bytes += allocated+b2nd_field_reader_metadata_bytes(readers[s]->reader);
    }
  }
  if (result.execution.scratch_bytes > budget) { rc = 1; goto done; }
  // Reuse a multi-chunk RHS across rows when it fits the remaining scratch budget.
  if (bf16_vector && src[1].array && src[1].array->sc->nchunks > 1 && jobs[0].inner) {
    size_t bytes = (size_t)jobs[0].inner * 2;
    if (bytes <= budget-result.execution.scratch_bytes) {
      shared_vector = malloc(bytes);
      if (!shared_vector) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
      rc = b2nd_field_reader_read_range(jobs[0].right.reader,src[1].offset/2,bytes/2,shared_vector,bytes);
      if (rc < 0) goto done;
#ifdef B2ND_APPLE_BFDOT
      use_bfdot = use_bfdot && bf16_vector_safe(shared_vector,(int)jobs[0].inner);
#endif
      for (size_t i = 0; i < workers; ++i) {
        jobs[i].shared_vector = shared_vector;
        jobs[i].use_bfdot = use_bfdot;
      }
      result.execution.scratch_bytes += bytes;
      result.execution.gathered_bytes += bytes;
    }
  }
  for (size_t base = 0; base < tasks;) {
    size_t count = tasks-base < workers ? tasks-base : workers;
    if (split) count = 1;
    for (size_t i = 0; i < count; ++i) {
      if (row_units) {
        int64_t start = (int64_t)i * row_units / (int64_t)count * rows_per_unit;
        int64_t stop = (int64_t)(i + 1) * row_units / (int64_t)count * rows_per_unit;
        jobs[i].start[0] = start;
        jobs[i].extent[0] = (stop < out.shape[0] ? stop : out.shape[0]) - start;
        jobs[i].extent[1] = 1;
        continue;
      }
      size_t index = base+i;
      for (int d = out.ndim; d-- > 0;) {
        jobs[i].start[d] = (int64_t)(index%(size_t)grid[d])*chunks[d]; index /= (size_t)grid[d];
        int64_t remain = out.shape[d]-jobs[i].start[d];
        jobs[i].extent[d] = remain < chunks[d] ? remain : chunks[d];
      }
    }
    size_t active = count;
    int64_t features = jobs[0].extent[split_axis];
    if (split) {
      int64_t units = 1 + (features - 1) / unit;
      active = (size_t)units < workers ? (size_t)units : workers;
      int64_t first = jobs[0].start[split_axis];
      for (size_t i = 0; i < active; ++i) {
        int64_t begin = (int64_t)i * units / (int64_t)active * unit;
        int64_t end = (int64_t)(i + 1) * units / (int64_t)active * unit;
        for (int d = 0; d < out.ndim; ++d) {
          jobs[i].start[d] = jobs[0].start[d];
          jobs[i].extent[d] = jobs[0].extent[d];
        }
        jobs[i].start[split_axis] = first + begin;
        jobs[i].extent[split_axis] = (end < features ? end : features) - begin;
        size_t pitch = row_tiles ? (size_t)jobs[0].extent[1] : 1;
        jobs[i].projection_dst = jobs[0].logical + (size_t)begin * pitch * width;
        jobs[i].projection_pitch = (size_t)features;
      }
    }
    if (synchronous) matrix_chunk(jobs);
    else rc = blosc2_run_parallel((int16_t)active,projection ? projection_chunk : matrix_chunk,sizeof(*jobs),jobs);
    if (rc < 0) goto done;
    for (size_t i = 0; i < active; ++i) {
      if (jobs[i].status < 0) { rc = jobs[i].status; goto done; }
      result.execution.tasks++; result.execution.kernel_calls += jobs[i].calls;
      result.execution.gathered_bytes += jobs[i].gathered;
    }
    if (split) {
      jobs[0].extent[split_axis] = features;
      rc = encode_output_chunk(&jobs[0]);
      if (rc < 0) goto done;
    }
    if (out.array) for (size_t i = 0; i < count; ++i) {
      int64_t updated = blosc2_schunk_update_chunk(out.array->sc,(int64_t)(base+i),jobs[i].encoded,true);
      if (updated < 0) { rc = (int)updated; goto done; }
    }
    base += count;
  }
done:
  free(shared_vector);
  for (size_t i = 0; i < workers; ++i) {
    matrix_reader *readers[2] = {&jobs[i].left,&jobs[i].right};
    for (int s = 0; s < 2; ++s) {
      size_t decodes = b2nd_field_reader_decodes(readers[s]->reader);
      result.execution.decodes += decodes; result.execution.decoded_bytes += decodes*cache_min[s];
      if (bf_report && s == 0) bf_report->encoded_bytes += b2nd_field_reader_encoded_bytes(readers[s]->reader);
      b2nd_field_reader_free(readers[s]->reader);
    }
    if (jobs[i].owns_chunk) free(jobs[i].encoded_matrix);
    if (bf_report) {
      bf_report->fused_blocks += jobs[i].fused_blocks;
      bf_report->raw_blocks += jobs[i].raw_blocks;
      bf_report->buffered_blocks += jobs[i].buffered_blocks;
      bf_report->special_blocks += jobs[i].special_blocks;
    }
    if (jobs[i].compressor) blosc2_free_ctx(jobs[i].compressor);
    free(jobs[i].scratch);
  }
  for (int s = 0; s < 2; ++s) if (lock_live[s]) blosc2_pthread_mutex_destroy(&locks[s]);
  if (report) *report = result;
  return rc;
}

int b2nd_matmul_float_views(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    const b2nd_matmul_view *out, const b2nd_matmul_options *options, b2nd_matmul_view_report *report) {
  return matmul_views(left, right, out, options, report, NULL);
}

static int bf16_views(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
                      const b2nd_matmul_view *out, const b2nd_matmul_options *options, matrix_call call) {
  b2nd_matmul_view_report *report = call.report ? &call.report->matmul : NULL;
  if (call.report) *call.report = (b2nd_bf16_report){0};
  if (call.mode < B2ND_BF16_AUTO || call.mode > B2ND_BF16_FUSED) return BLOSC2_ERROR_INVALID_PARAM;
  int rc = matmul_views(left, right, out, options, report, &call);
  if (rc == 1 && call.mode == B2ND_BF16_AUTO) {
    if (call.report) *call.report = (b2nd_bf16_report){0};
    call.mode = B2ND_BF16_BUFFERED;
    rc = matmul_views(left, right, out, options, report, &call);
  }
  return rc;
}

int b2nd_gemv_bf16(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
    const b2nd_matmul_view *out, const b2nd_matmul_options *options, bool fused, b2nd_bf16_report *report) {
  matrix_call call = {.mode=fused ? B2ND_BF16_FUSED : B2ND_BF16_BUFFERED, .gemv_only=true, .report=report};
  return bf16_views(left, right, out, options, call);
}

int b2nd_matmul_bf16_views(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
                           const b2nd_matmul_view *out, const b2nd_matmul_options *options,
                           b2nd_bf16_mode mode, b2nd_bf16_report *report) {
  return bf16_views(left, right, out, options, (matrix_call){.mode=mode, .report=report});
}

#ifdef BLOSC2_USE_METAL
int b2nd_metal_prepare(const b2nd_matmul_view *matrix, b2nd_metal_weights **out) {
  if (!out) return BLOSC2_ERROR_INVALID_PARAM;
  *out = NULL;
  if (!matrix) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_matmul_view w = *matrix;
  if (!view_valid(&w, 2, false)) return BLOSC2_ERROR_INVALID_PARAM;
  matrix_reader band = {0};
  if (w.ndim != 2 || !w.shape[0] || !w.shape[1] || w.shape[1] % 8 ||
      !native_storage(w.array) || !row_band_layout(&w, 0, &band)) return 1;
  if (w.array) {
    const blosc2_frame_s *f = (const blosc2_frame_s *)w.array->sc->frame;
    if (w.array->ndim != 2 || w.array->chunkshape[1] != w.shape[1] ||
        w.array->blockshape[1] != w.shape[1] || !f || !f->cframe || f->sframe) return 1;
  }
  return b2nd_metal_snapshot(&w, out);
}

int b2nd_metal_project(const b2nd_metal_weights *weights, bool transpose,
                       const b2nd_matmul_view *vectors, const b2nd_matmul_view *out,
                       const b2nd_matmul_options *options, b2nd_metal_report *report) {
  b2nd_metal_report local;
  if (!report) report = &local;
  *report = (b2nd_metal_report){0};
  if (!weights) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_matmul_view w = b2nd_metal_view(weights);
  if (transpose) w = transpose2(w);
  const b2nd_matmul_view *left = transpose ? vectors : &w, *right = transpose ? &w : vectors;
  b2nd_metal_request request = {weights, transpose, report};
  matrix_call call = {.mode=B2ND_BF16_AUTO, .gemv_only=!transpose, .report=&report->bf16, .metal=&request};
  return bf16_views(left, right, out, options, call);
}
#endif

/* Contracted axes share a mixed-radix K index. Uncontracted axes retain
 * NumPy output order and become broadcast batch, row, or column axes. */
static int tensor_product(const b2nd_matmul_view *left, const b2nd_matmul_view *right, int naxes,
                        const int *left_axes, const int *right_axes, const b2nd_matmul_view *output,
                        const b2nd_matmul_options *options, b2nd_bf16_report *report,
                        const b2nd_contract_spec *types, b2nd_matmul_view_report *execution) {
  if (report) memset(report, 0, sizeof(*report));
  if (!left || !right || !output || naxes < 0 || naxes > B2ND_MAX_DIM ||
      (naxes && (!left_axes || !right_axes)))
    return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_matmul_view physical[3] = {*left, *right, *output};
  const int *axes[2] = {left_axes, right_axes};
  bool used[2][ND] = {{false}};
  for (int s = 0; s < 3; ++s) {
    b2nd_matmul_view v = physical[s];
    if (v.ndim < 0 || v.ndim > B2ND_MAX_DIM || (s < 2 && naxes > v.ndim)) return BLOSC2_ERROR_INVALID_PARAM;
    while (v.ndim < 2) {
      v.strides[v.ndim] = 0;
      v.shape[v.ndim++] = 1;
    }
    if ((!types && s == 2 && v.typesize != 2 && v.typesize != 4) ||
        !view_valid(&v, !types && s < 2 ? 2 : v.typesize, types != NULL) ||
        (s == 2 && !contiguous(&v)))
      return BLOSC2_ERROR_INVALID_PARAM;
  }
  matrix_reduction red = {.ndim = naxes, .total = 1};
  for (int d = 0; d < naxes; ++d) {
    for (int s = 0; s < 2; ++s) {
      int axis = axes[s][d];
      if (axis < 0 || axis >= physical[s].ndim || used[s][axis]) return BLOSC2_ERROR_INVALID_PARAM;
      used[s][axis] = true;
    }
    int a = left_axes[d], b = right_axes[d];
    if (left->shape[a] != right->shape[b] ||
        !blosc2_checked_mul_i64_nonneg(red.total, left->shape[a], &red.total))
      return BLOSC2_ERROR_INVALID_PARAM;
    red.shape[d] = left->shape[a];
    red.left_stride[d] = left->strides[a];
    red.right_stride[d] = right->strides[b];
  }
  int free_a = left->ndim - naxes, free_b = right->ndim - naxes;
  int free_dims = free_a + free_b;
  if (output->ndim != free_dims) return BLOSC2_ERROR_INVALID_PARAM;
  bool use_m = free_a && free_b <= 1;
  bool use_n = free_b > 0;
  int batch = free_dims - use_m - use_n, rank = batch + 2;
  if (rank > ND) return 1;
  b2nd_matmul_view a = *left, b = *right, out = *output;
  a.ndim = b.ndim = out.ndim = rank;
  for (int d = 0; d < rank; ++d) {
    a.shape[d] = b.shape[d] = out.shape[d] = 1;
    a.strides[d] = b.strides[d] = out.strides[d] = 0;
  }
  int kdim = naxes ? naxes - 1 : 0;
  a.shape[batch + 1] = b.shape[batch] = naxes ? (red.total ? red.shape[kdim] : 0) : 1;
  a.strides[batch + 1] = red.left_stride[kdim];
  b.strides[batch] = red.right_stride[kdim];
  int target = 0, bat = 0;
  for (int s = 0; s < 2; ++s) {
    b2nd_matmul_view *v = s ? &b : &a;
    for (int d = 0; d < physical[s].ndim; ++d)
      if (!used[s][d]) {
        int axis;
        if (!s && use_m && target == free_a - 1)
          axis = batch;
        else if (s && use_n && target == free_dims - 1)
          axis = batch + 1;
        else
          axis = bat++;
        if (physical[s].shape[d] != output->shape[target]) return BLOSC2_ERROR_INVALID_PARAM;
        v->shape[axis] = out.shape[axis] = physical[s].shape[d];
        v->strides[axis] = physical[s].strides[d];
        out.strides[axis] = output->strides[target++];
      }
  }
  if (types) {
    matrix_call typed = {.types = types, .reduction = naxes > 1 ? &red : NULL};
    return matmul_views(&a, &b, &out, options, execution, &typed);
  }
  if (naxes <= 1) return b2nd_matmul_bf16_views(&a, &b, &out, options, B2ND_BF16_AUTO, report);
  matrix_call call = {.mode=B2ND_BF16_BUFFERED, .report=report, .reduction=&red};
  return bf16_views(&a, &b, &out, options, call);
}

int b2nd_tensordot_bf16(const b2nd_matmul_view *left, const b2nd_matmul_view *right, int naxes,
                        const int *left_axes, const int *right_axes, const b2nd_matmul_view *output,
                        const b2nd_matmul_options *options, b2nd_bf16_report *report) {
  return tensor_product(left, right, naxes, left_axes, right_axes, output, options, report, NULL, NULL);
}

static bool contract_type(const b2nd_matmul_view *v, char kind, bool swap) {
  int width = v->typesize;
  switch (kind) {
    case 'b': if (width != 1) return false; break;
    case 'i': case 'u': if (width != 1 && width != 2 && width != 4 && width != 8) return false; break;
    case 'B': if (width != 2) return false; break;
    case 'f': if (width != 2 && width != 4 && width != 8 && width != (int)sizeof(long double)) return false; break;
    case 'c': if (width != 8 && width != 16 && width != 2*(int)sizeof(long double)) return false; break;
    default: return false;
  }
  const b2nd_array_t *a = v->array;
  if (!a) return true;
  if (!a->sc || a->sc->typesize != width || !a->dtype || a->dtype_format != DTYPE_NUMPY_FORMAT ||
      a->ndim < 0 || a->ndim > B2ND_MAX_DIM) return false;
  const char *d = a->dtype;
  const uint16_t one = 1;
  char opposite = *(const uint8_t *)&one ? '>' : '<';
  if (width > 1 && (*d == opposite) != swap) return false;
  if (kind == 'B') return b2nd_bf16_descriptor(d, a->dtype_format);
  if (*d && strchr("<>=|", *d)) ++d;
  if (*d++ != kind) return false;
  return width < 10 ? d[0] == '0'+width && !d[1] :
         d[0] == '0'+width/10 && d[1] == '0'+width%10 && !d[2];
}

int b2nd_contract(const b2nd_matmul_view *left, const b2nd_matmul_view *right,
                  const b2nd_matmul_view *out, const b2nd_contract_spec *spec,
                  const b2nd_matmul_options *options, b2nd_matmul_view_report *report) {
  if (report) *report = (b2nd_matmul_view_report){0};
  if (!left || !right || !out || !spec || spec->naxes < -1 ||
      !contract_type(out, spec->kind[2], false)) return BLOSC2_ERROR_INVALID_PARAM;
  char target = spec->kind[2];
  for (int i = 0; i < 2; i++) {
    const b2nd_matmul_view *v = i ? right : left;
    char kind = spec->kind[i];
    if (!contract_type(v, kind, spec->swap[i]) || v->typesize > out->typesize ||
        (kind == 'c' && target != 'c') || (target == 'b' && kind != 'b') ||
        (strchr("iu", target) && !strchr("biu", kind))) return BLOSC2_ERROR_INVALID_PARAM;
    if (spec->read[i]) {
      if (v->array || v->ndim < 0 || v->ndim > ND || v->offset % v->typesize) return BLOSC2_ERROR_INVALID_PARAM;
      for (int d = 0; d < v->ndim; ++d)
        if (v->strides[d] % v->typesize) return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  if (spec->naxes >= 0)
    return tensor_product(left, right, spec->naxes, spec->axes[0], spec->axes[1],
                          out, options, NULL, spec, report);
  matrix_call call = {.types = spec};
  return matmul_views(left, right, out, options, report, &call);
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
