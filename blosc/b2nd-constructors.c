/*********************************************************************
  Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd.h"
#include "context.h"
#include "frame.h"
#include "blosc-checked.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef BLOSC2_HAVE_MINIEXPR
#include "b2nd_exec_kernel.h"
#include "miniexpr_grid.h"
#endif

typedef struct {
  b2nd_array_t *array;
  double start, stop, step;
  bool endpoint, interpolate, swap, affine;
  bool integer, diagonal;
  int64_t istart, istep, k;
  char kind;
  size_t diagonal_component;
  uint8_t diagonal_one[16];
  int itemsize;
  int64_t nchunk;
#ifdef BLOSC2_HAVE_MINIEXPR
  me_kernel *kernel;
  me_grid *grid;
#endif
} ramp_state;

/* b2nd storage treats dtype metadata as opaque. Generators need its numeric kind and width. */
static int ramp_dtype(b2nd_context_t *ctx, ramp_state *s) {
  if (ctx->dtype_format != DTYPE_NUMPY_FORMAT || ctx->dtype == NULL) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  const char *dtype = ctx->dtype;
  char order = '=';
  if (strchr("<>=|", dtype[0]) && dtype[0]) order = *dtype++;
  bool half = s->diagonal && strcmp(dtype, "f2") == 0;
  bool complex = s->diagonal && (strcmp(dtype, "c8") == 0 || strcmp(dtype, "c16") == 0);
  if (!complex && (strlen(dtype) != 2 || !strchr("1248", dtype[1]))) return BLOSC2_ERROR_INVALID_PARAM;
  s->kind = dtype[0];
  s->itemsize = complex ? (dtype[1] == '8' ? 8 : 16) : dtype[1] - '0';
  if (!half && !complex && !(s->kind == 'f' && !s->integer && s->itemsize >= 4) &&
      !((s->integer || s->diagonal) && (s->kind == 'i' || s->kind == 'u' ||
        (s->kind == 'b' && s->itemsize == 1)))) return BLOSC2_ERROR_INVALID_PARAM;
  if (ctx->b2_storage->cparams->typesize != s->itemsize ||
      ctx->b2_storage->cparams->prefilter != NULL) return BLOSC2_ERROR_INVALID_PARAM;
  const uint16_t one = 1;
  bool little = *(const uint8_t *)&one == 1;
  s->swap = (order == '<' && !little) || (order == '>' && little);
  if (half || complex) {
    size_t width = half ? 2 : (size_t)s->itemsize / 2;
    const uint16_t half_one = UINT16_C(0x3c00);
    const float float_one = 1.0f;
    const double double_one = 1.0;
    const uint8_t *one_bytes = width == 2 ? (const uint8_t *)&half_one :
                               width == 4 ? (const uint8_t *)&float_one : (const uint8_t *)&double_one;
    s->diagonal_component = width;
    for (size_t i = 0; i < width; ++i) {
      s->diagonal_one[i] = one_bytes[s->swap ? width - 1 - i : i];
    }
  }
  return 0;
}

static void store_value(ramp_state *s, uint8_t *output, double value) {
  if (s->itemsize == 4) {
    float f = (float)value;
    memcpy(output, &f, sizeof(f));
  }
  else memcpy(output, &value, sizeof(value));
}

static int ramp_span(ramp_state *s, uint8_t *output, int64_t origin, int64_t count) {
  b2nd_array_t *a = s->array;
  if (s->diagonal_component) {
    memset(output, 0, (size_t)count * s->itemsize);
    int64_t row = origin / a->shape[1];
    if (s->k >= -row && s->k < a->shape[1] - row) {
      int64_t pos = row + s->k - origin % a->shape[1];
      if (pos >= 0 && pos < count) {
        memcpy(output + pos * s->itemsize, s->diagonal_one, s->diagonal_component);
      }
    }
    return 0;
  }
#ifdef BLOSC2_HAVE_MINIEXPR
  if (s->kernel != NULL) {
    me_block d = {
        .struct_size = sizeof(d), .nitems = (size_t)count,
        .ndim = 1, .logical_shape = &a->nitems,
        .origin = &origin, .extent = &count};
    me_mut_buffer result = {output, (size_t)count * s->itemsize};
    if (me_eval_block(s->kernel, NULL, 0, result, &d, NULL, NULL) != ME_SUCCESS) {
      return BLOSC2_ERROR_FAILURE;
    }
  }
  else
#endif
  {
    for (int64_t j = 0; j < count; ++j) {
      int64_t i = origin + j;
      if (s->integer || s->diagonal) {
        uint64_t bits = s->diagonal ? (uint64_t)(i % a->shape[1] - i / a->shape[1] == s->k) :
                        (uint64_t)s->istart + (uint64_t)i * (uint64_t)s->istep;
        uint8_t *dst = output + j * s->itemsize;
        if (s->kind == 'f') store_value(s, dst, (double)bits);
        else if (s->itemsize == 1) *dst = s->kind == 'b' ? bits != 0 : (uint8_t)bits;
        else if (s->itemsize == 2) { uint16_t v = (uint16_t)bits; memcpy(dst, &v, 2); }
        else if (s->itemsize == 4) { uint32_t v = (uint32_t)bits; memcpy(dst, &v, 4); }
        else memcpy(dst, &bits, 8);
        continue;
      }
      double value;
      if (s->interpolate) {
        double t = (double)i / (double)(a->nitems - (s->endpoint ? 1 : 0));
        value = (1.0 - t) * s->start + t * s->stop;
      }
      else {
        /* Keep the multiply and add separate, matching miniexpr's strict ramp. */
        double offset = (double)i * s->step;
        value = s->start + offset;
      }
      store_value(s, output + j * s->itemsize, value);
    }
  }
  if (!s->affine && origin == 0) store_value(s, output, s->start);
  if (s->endpoint && a->nitems > 1 && origin + count == a->nitems) {
    store_value(s, output + (count - 1) * s->itemsize, s->stop);
  }
  if (s->swap) {
    for (int64_t i = 0; i < count; ++i) {
      uint8_t *p = output + i * s->itemsize;
      for (int j = 0; j < s->itemsize / 2; ++j) {
        uint8_t tmp = p[j];
        p[j] = p[s->itemsize - 1 - j];
        p[s->itemsize - 1 - j] = tmp;
      }
    }
  }
  return 0;
}

/* Physical chunks contain C-ordered blocks, each itself in C order. Generate
 * contiguous logical rows into those blocks; padding never advances the ramp. */
static int ramp_prefilter(blosc2_prefilter_params *p) {
  ramp_state *s = p->user_data;
  b2nd_array_t *a = s->array;
#ifdef BLOSC2_HAVE_MINIEXPR
  if (s->grid != NULL) {
    me_grid_block_info info = ME_GRID_BLOCK_INFO_INITIALIZER;
    if (me_grid_describe_block(s->grid, s->nchunk, p->nblock, &info, NULL) != ME_SUCCESS) return BLOSC2_ERROR_FAILURE;
    if (s->diagonal && (!info.valid_nitems ||
        info.origin[1] - (info.origin[0] + info.extent[0] - 1) > s->k ||
        info.origin[1] + info.extent[1] - 1 - info.origin[0] < s->k)) {
      memset(p->output, 0, (size_t)p->output_size);
      return 0;
    }
    if (me_grid_eval_block(s->grid, s->kernel, s->nchunk, p->nblock, NULL, 0,
            (me_mut_buffer){p->output, (size_t)p->output_size}, NULL, NULL) != ME_SUCCESS) {
      return BLOSC2_ERROR_FAILURE;
    }
    if (!info.valid_nitems) return 0;
    bool first = true, last = true;
    int64_t last_lane = 0, stride = 1;
    for (int d = a->ndim - 1; d >= 0; --d) {
      first &= info.origin[d] == 0;
      last &= info.origin[d] + info.extent[d] == a->shape[d];
      last_lane += (info.extent[d] - 1) * stride;
      stride *= a->blockshape[d];
    }
    if (!s->affine && first) store_value(s, p->output, s->start);
    if (last && s->endpoint && a->nitems > 1) {
      store_value(s, p->output + last_lane * s->itemsize, s->stop);
    }
    if (s->swap) {
      for (size_t i = 0; i < info.padded_nitems; i++) {
        uint8_t *value = p->output + i * s->itemsize;
        for (int j = 0; j < s->itemsize / 2; j++) {
          uint8_t tmp = value[j];
          value[j] = value[s->itemsize - 1 - j];
          value[s->itemsize - 1 - j] = tmp;
        }
      }
    }
    return 0;
  }
#endif
  int ndim = a->ndim;
  int64_t chunk = s->nchunk, block = p->nblock;
  int64_t base[B2ND_MAX_DIM], valid[B2ND_MAX_DIM];
  int64_t rows = 1;
  bool padded = false;
  for (int d = ndim - 1; d >= 0; --d) {
    int64_t chunkgrid = a->extshape[d] / a->chunkshape[d];
    int64_t blockgrid = a->extchunkshape[d] / a->blockshape[d];
    int64_t relative = (block % blockgrid) * a->blockshape[d];
    block /= blockgrid;
    base[d] = (chunk % chunkgrid) * a->chunkshape[d] + relative;
    chunk /= chunkgrid;
    int64_t live = a->shape[d] - base[d];
    int64_t in_chunk = a->chunkshape[d] - relative;
    if (live > in_chunk) live = in_chunk;
    if (live > a->blockshape[d]) live = a->blockshape[d];
    valid[d] = live > 0 ? live : 0;
    padded |= valid[d] != a->blockshape[d];
    if (d < ndim - 1) rows *= a->blockshape[d];
  }
  if (padded) memset(p->output, 0, (size_t)p->output_size);
  if (ndim == 0) return ramp_span(s, p->output, 0, 1);
  if (valid[ndim - 1] == 0) return 0;
  for (int64_t row = 0; row < rows; ++row) {
    int64_t r = row, origin = base[ndim - 1];
    bool live = true;
    for (int d = ndim - 2; d >= 0; --d) {
      int64_t pos = r % a->blockshape[d];
      r /= a->blockshape[d];
      live &= pos < valid[d];
      origin += (base[d] + pos) * a->item_array_strides[d];
    }
    if (live) {
      int rc = ramp_span(s, p->output + row * a->blockshape[ndim - 1] * s->itemsize,
                         origin, valid[ndim - 1]);
      if (rc < 0) return rc;
    }
  }
  return 0;
}

#ifdef BLOSC2_HAVE_MINIEXPR
static int ramp_compile(ramp_state *s) {
  if (s->interpolate) return 0;
  /* Binary captures preserve exact values without source/JSON formatting.
   * Their copies belong to the prepared kernel; s remains caller-owned. */
  me_capture captures[] = {
      {{"start", ME_FLOAT64, 0}, &s->start, ME_CAPTURE_TYPED},
      {{"step", ME_FLOAT64, 0}, &s->step, ME_CAPTURE_TYPED}};
  me_signature signature = ME_SIGNATURE_INITIALIZER;
  signature.captures = captures;
  signature.ncaptures = 2;
  signature.output_dtype = s->itemsize == 4 ? ME_FLOAT32 : ME_FLOAT64;
  if (s->integer || s->diagonal) {
    if (s->kind != 'f') {
      int width_index = s->itemsize == 8 ? 3 : s->itemsize == 4 ? 2 : s->itemsize == 2;
      signature.output_dtype = s->kind == 'b' ? ME_BOOL :
          (me_dtype)((s->kind == 'i' ? ME_INT8 : ME_UINT8) + width_index);
    }
    captures[0] = (me_capture){{s->diagonal ? "k" : "start", ME_INT64, 0},
                               s->diagonal ? &s->k : &s->istart, ME_CAPTURE_TYPED};
    captures[1] = (me_capture){{"step", ME_INT64, 0}, &s->istep, ME_CAPTURE_TYPED};
    signature.ncaptures = s->diagonal ? 1 : 2;
  }
  signature.cardinality = ME_ELEMENTWISE;
  signature.context_ndim = s->array->ndim ? s->array->ndim : 1;
  const char *source = "def ramp(start, step):\n    return start + _flat_idx * step\n";
  if (s->diagonal) source = "def eye(k):\n    return _i1 - _i0 == k\n";
  if (me_prepare_menudet("0.1", source, &signature, NULL, &s->kernel, NULL) != ME_SUCCESS) {
    return BLOSC2_ERROR_FAILURE;
  }
  return 0;
}

static int ramp_grid(ramp_state *s) {
  if (s->array->ndim) {
    me_grid_spec grid = {
        .struct_size = sizeof(grid), .ndim = s->array->ndim, .shape = s->array->shape,
        .chunkshape = s->array->chunkshape, .blockshape = s->array->blockshape};
    if (me_grid_create(&grid, &s->grid, NULL) != ME_SUCCESS) return BLOSC2_ERROR_FAILURE;
  }
  return 0;
}
#endif

static int ramp_create(b2nd_context_t *ctx, b2nd_array_t **out, double start,
                       double stop, double step, bool endpoint, bool linspace, bool affine,
                       const int64_t *integer, const int64_t *diagonal, const void *generator) {
  if (out == NULL) return BLOSC2_ERROR_NULL_POINTER;
  *out = NULL;
  if (ctx == NULL) return BLOSC2_ERROR_NULL_POINTER;
  ramp_state s = {.start = start, .stop = stop, .step = step, .endpoint = endpoint, .affine = affine};
  if (integer) { s.integer = true; s.istart = integer[0]; s.istep = integer[1]; }
  if (diagonal) {
    if (ctx->ndim != 2) return BLOSC2_ERROR_INVALID_PARAM;
    s.diagonal = true;
    s.k = *diagonal;
  }
  int rc = 0;
#ifdef BLOSC2_HAVE_MINIEXPR
  if (generator) {
    me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
    size_t ninputs;
    if (me_describe(generator, &info) != ME_SUCCESS ||
        me_describe_input_count(generator, &ninputs) != ME_SUCCESS || ninputs ||
        info.cardinality != ME_ELEMENTWISE || ctx->ndim == 0 ||
        (info.context_ndim && info.context_ndim != ctx->ndim) ||
        !info.output_itemsize || info.output_itemsize != (size_t)ctx->b2_storage->cparams->typesize ||
        ctx->b2_storage->cparams->prefilter) return BLOSC2_ERROR_INVALID_PARAM;
    s.kernel = (me_kernel *)generator;
    s.itemsize = (int)info.output_itemsize;
  } else
#endif
    rc = ramp_dtype(ctx, &s);
  if (rc < 0) return rc;
  if (!isfinite(start) || !isfinite(stop) || (!linspace && (!isfinite(step) || (!affine && step == 0)))) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int64_t n = 1;
  for (int d = 0; d < ctx->ndim; ++d) {
    if (!blosc2_checked_mul_i64_nonneg(n, ctx->shape[d], &n) ||
        (ctx->shape[d] > 0 && (ctx->chunkshape[d] <= 0 || ctx->blockshape[d] <= 0))) {
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  if (n > 0) {
    int64_t physical_items = 1;
    for (int d = 0; d < ctx->ndim; ++d) {
      int64_t chunks = ctx->shape[d] / ctx->chunkshape[d] +
                       (ctx->shape[d] % ctx->chunkshape[d] != 0);
      int64_t blocks = ctx->chunkshape[d] / ctx->blockshape[d] +
                       (ctx->chunkshape[d] % ctx->blockshape[d] != 0);
      int64_t extent = blocks * ctx->blockshape[d];
      if (!blosc2_checked_mul_i64_nonneg(physical_items, chunks, &physical_items) ||
          !blosc2_checked_mul_i64_nonneg(physical_items, extent, &physical_items) ||
          physical_items > INT64_MAX / s.itemsize) {
        return BLOSC2_ERROR_INVALID_PARAM;
      }
    }
  }
  if (!linspace && !affine) {
    double quotient = (stop - start) / step;
    if (!isfinite(quotient) || (long double)fmax(0, ceil(quotient)) != (long double)n) {
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  else if (linspace) {
    double delta = stop - start;
    s.step = n > 1 ? delta / (double)(n - (endpoint ? 1 : 0)) : 0;
    s.interpolate = n > 1 && (!isfinite(delta) || (s.step == 0 && delta != 0));
  }
  /* Validation precedes allocation/storage creation, especially for bad arange
   * lengths. Use a temporary compressor so no callback or stack state escapes. */
  rc = s.diagonal ? b2nd_zeros(ctx, &s.array) : b2nd_uninit(ctx, &s.array);
  if (rc < 0) return rc;
  blosc2_context *compressor = NULL;
  uint8_t *dummy = NULL, *chunk = NULL;
  if (n == 0 || (s.diagonal && (s.k <= -ctx->shape[0] || s.k >= ctx->shape[1]))) goto success;
#ifdef BLOSC2_HAVE_MINIEXPR
  if (!generator && !s.diagonal_component) rc = ramp_compile(&s);
  if (rc >= 0 && s.kernel) rc = ramp_grid(&s);
  if (rc < 0) goto cleanup;
#endif
  blosc2_cparams cp = *ctx->b2_storage->cparams;
  blosc2_prefilter_params pre = {.user_data = &s};
  cp.prefilter = ramp_prefilter;
  cp.preparams = &pre;
  cp.schunk = s.array->sc;
  compressor = blosc2_create_cctx(cp);
  if (compressor == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto cleanup; }
  rc = blosc2_set_prefilter_full_write(compressor, true);
  if (rc < 0) goto cleanup;
  int32_t bytes = s.array->sc->chunksize;
  dummy = calloc(1, (size_t)bytes);
  chunk = malloc((size_t)bytes + BLOSC2_MAX_OVERHEAD);
  if (dummy == NULL || chunk == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto cleanup; }
  int64_t row = s.diagonal && s.k < 0 ? -s.k : 0;
  for (s.nchunk = 0; s.nchunk < s.array->sc->nchunks; ++s.nchunk) {
    if (s.diagonal) {
      if (row >= ctx->shape[0] || (s.k >= 0 && row >= ctx->shape[1] - s.k)) break;
      int64_t col = row + s.k;
      if (col >= ctx->shape[1]) break;
      s.nchunk = row / ctx->chunkshape[0] * (1 + (ctx->shape[1] - 1) / ctx->chunkshape[1]) +
                 col / ctx->chunkshape[1];
      int64_t dr = ctx->chunkshape[0] - row % ctx->chunkshape[0];
      int64_t dc = ctx->chunkshape[1] - col % ctx->chunkshape[1];
      int64_t advance = dr < dc ? dr : dc;
      row += advance < ctx->shape[0] - row ? advance : ctx->shape[0] - row;
    }
    int cbytes = blosc2_compress_ctx(compressor, dummy, bytes, chunk, bytes + BLOSC2_MAX_OVERHEAD);
    if (cbytes <= 0) { rc = cbytes < 0 ? cbytes : BLOSC2_ERROR_FAILURE; goto cleanup; }
    if (blosc2_schunk_update_chunk(s.array->sc, s.nchunk, chunk, true) < 0) {
      rc = BLOSC2_ERROR_FAILURE;
      goto cleanup;
    }
  }
success:
  *out = s.array;
  s.array = NULL;
  rc = 0;
cleanup:
  if (compressor != NULL) blosc2_free_ctx(compressor);
#ifdef BLOSC2_HAVE_MINIEXPR
  if (!generator) me_kernel_free(s.kernel);
  me_grid_free(s.grid);
#endif
  free(dummy);
  free(chunk);
  if (s.array != NULL) b2nd_free(s.array);
  return rc;
}

int b2nd_linspace(b2nd_context_t *ctx, b2nd_array_t **array,
                  double start, double stop, bool endpoint) {
  return ramp_create(ctx, array, start, stop, 0, endpoint, true, false, NULL, NULL, NULL);
}

int b2nd_arange(b2nd_context_t *ctx, b2nd_array_t **array,
                double start, double stop, double step) {
  return ramp_create(ctx, array, start, stop, step, false, false, false, NULL, NULL, NULL);
}

int b2nd_affine(b2nd_context_t *ctx, b2nd_array_t **array, double start, double step) {
  return ramp_create(ctx, array, start, 0, step, false, false, true, NULL, NULL, NULL);
}

int b2nd_integer_affine(b2nd_context_t *ctx, b2nd_array_t **array, int64_t start, int64_t step) {
  int64_t captures[] = {start, step};
  return ramp_create(ctx, array, 0, 0, 0, false, false, true, captures, NULL, NULL);
}

int b2nd_eye(b2nd_context_t *ctx, b2nd_array_t **array, int64_t k) {
  return ramp_create(ctx, array, 0, 0, 0, false, false, true, NULL, &k, NULL);
}

#ifdef BLOSC2_HAVE_MINIEXPR
int b2nd_generate(b2nd_context_t *ctx, b2nd_array_t **out,
                  const me_kernel *kernel, const int64_t *diagonal) {
  if (!kernel) {
    if (out) *out = NULL;
    return BLOSC2_ERROR_NULL_POINTER;
  }
  return ramp_create(ctx, out, 0, 0, 0, false, false, true, NULL, diagonal, kernel);
}
#endif

int b2nd_repeat_bytes(b2nd_context_t *ctx, b2nd_array_t **out,
                      const uint8_t *pattern, size_t length) {
  if (!out) return BLOSC2_ERROR_NULL_POINTER;
  *out = NULL;
  if (!ctx || !pattern || !length || ctx->ndim != 1 || ctx->shape[0] < 0 ||
      ctx->chunkshape[0] <= 0 || !ctx->b2_storage || !ctx->b2_storage->cparams ||
      ctx->b2_storage->cparams->typesize != 1) return BLOSC2_ERROR_INVALID_PARAM;
  if (length == 1) return b2nd_full(ctx, out, pattern);
  int64_t total = ctx->shape[0];
  size_t capacity = (size_t)(total < ctx->chunkshape[0] ? total : ctx->chunkshape[0]);
  uint8_t *buffer = capacity ? malloc(capacity) : NULL;
  if (capacity && !buffer) return BLOSC2_ERROR_MEMORY_ALLOC;
  int rc = b2nd_uninit(ctx, out);
  if (rc >= 0) {
    for (int64_t start = 0; start < total;) {
      int64_t n = total-start < (int64_t)capacity ? total-start : (int64_t)capacity;
      size_t phase = (size_t)((uint64_t)start % length);
      size_t used = length-phase < (size_t)n ? length-phase : (size_t)n;
      memcpy(buffer, pattern+phase, used);
      size_t tail = phase < (size_t)n-used ? phase : (size_t)n-used;
      memcpy(buffer+used, pattern, tail);
      used += tail;
      while (used < (size_t)n) {
        size_t copy = used < (size_t)n-used ? used : (size_t)n-used;
        memcpy(buffer+used, buffer, copy);
        used += copy;
      }
      int64_t end = start+n;
      rc = b2nd_set_slice_cbuffer(buffer, &n, n, &start, &end, *out);
      if (rc < 0) {
        b2nd_free(*out);
        *out = NULL;
        break;
      }
      start = end;
    }
  }
  free(buffer);
  return rc;
}

/* PCG XSL RR 128/64, with the 128-bit state kept as two portable words. */
typedef struct {
  uint64_t lo, hi;
} pcg64_word;

static const pcg64_word pcg64_multiplier = {
  UINT64_C(4865540595714422341), UINT64_C(2549297995355413924)
};

static pcg64_word pcg64_multiply(pcg64_word a, pcg64_word b) {
#if defined(__SIZEOF_INT128__)
  __uint128_t product = (__uint128_t)a.lo * b.lo;
  return (pcg64_word){(uint64_t)product, a.hi*b.lo + a.lo*b.hi + (uint64_t)(product >> 64)};
#else
  uint64_t first = (uint64_t)(uint32_t)a.lo * (uint32_t)b.lo;
  uint64_t middle = (a.lo >> 32) * (uint32_t)b.lo + (first >> 32);
  uint64_t cross = (uint32_t)middle + (uint64_t)(uint32_t)a.lo * (b.lo >> 32);
  uint64_t upper = (a.lo >> 32) * (b.lo >> 32) + (middle >> 32) + (cross >> 32);
  return (pcg64_word){a.lo * b.lo, a.hi * b.lo + a.lo * b.hi + upper};
#endif
}

static pcg64_word pcg64_add(pcg64_word a, pcg64_word b) {
  uint64_t lo = a.lo + b.lo;
  return (pcg64_word){lo, a.hi + b.hi + (lo < a.lo)};
}

static uint64_t pcg64_next(pcg64_word *state, pcg64_word increment) {
  *state = pcg64_add(pcg64_multiply(*state, pcg64_multiplier), increment);
  unsigned shift = (unsigned)(state->hi >> 58);
  uint64_t bits = state->lo ^ state->hi;
  return (bits >> shift) | (bits << ((0u - shift) & 63));
}

static pcg64_word pcg64_advance(pcg64_word state, pcg64_word increment, size_t draws) {
  pcg64_word multiplier = pcg64_multiplier;
  /* Square the affine transition and apply the powers selected by draws. */
  for (; draws; draws >>= 1) {
    if (draws & 1) state = pcg64_add(pcg64_multiply(state, multiplier), increment);
    increment = pcg64_multiply(increment, pcg64_add(multiplier, (pcg64_word){1, 0}));
    multiplier = pcg64_multiply(multiplier, multiplier);
  }
  return state;
}

static void pcg64_fill(void *buffer, int width, size_t offset, size_t count, const uint64_t *initial) {
  pcg64_word increment = {initial[2], initial[3]};
  pcg64_word state = pcg64_advance((pcg64_word){initial[0], initial[1]}, increment,
                                   width == 8 ? offset : offset / 2);
  if (width == 8) {
    double *values = buffer;
    for (size_t i = 0; i < count; ++i) values[i] = (double)(pcg64_next(&state, increment) >> 11) * 0x1p-53;
  } else {
    float *values = buffer;
    size_t i = 0;
    /* An odd float32 offset starts with the high half of a 64-bit draw. */
    if ((offset & 1) && count) values[i++] = (float)(pcg64_next(&state, increment) >> 40) * 0x1p-24f;
    while (i < count) {
      uint64_t bits = pcg64_next(&state, increment);
      values[i++] = (float)((uint32_t)bits >> 8) * 0x1p-24f;
      if (i < count) values[i++] = (float)(bits >> 40) * 0x1p-24f;
    }
  }
}

typedef struct {
  const uint64_t *initial;
  size_t valid;
  const b2nd_array_t *array;
  size_t extent[B2ND_MAX_DIM], strides[B2ND_MAX_DIM];
} pcg64_block_source;

static int pcg64_prefilter(blosc2_prefilter_params *p) {
  const pcg64_block_source *source = p->user_data;
  int width = p->output_typesize;
  size_t start = (size_t)p->output_offset / width;
  size_t capacity = (size_t)p->output_size / width;
  const b2nd_array_t *a = source->array;
  if (a->ndim > 1) {
    if (capacity != (size_t)a->blocknitems || start % capacity) return BLOSC2_ERROR_INVALID_PARAM;
    size_t block = start / capacity, base[B2ND_MAX_DIM], valid[B2ND_MAX_DIM], rows = 1;
    int last = a->ndim - 1;
    bool padded = false;
    for (int d = last; d >= 0; --d) {
      size_t grid = a->extchunkshape[d] / a->blockshape[d];
      base[d] = block % grid * a->blockshape[d];
      block /= grid;
      if (base[d] >= source->extent[d]) {
        memset(p->output, 0, (size_t)p->output_size);
        return 0;
      }
      size_t left = source->extent[d] - base[d];
      valid[d] = left < (size_t)a->blockshape[d] ? left : (size_t)a->blockshape[d];
      padded |= valid[d] != (size_t)a->blockshape[d];
      if (d < last) rows *= a->blockshape[d];
    }
    if (padded) memset(p->output, 0, (size_t)p->output_size);
    for (size_t row = 0; row < rows; ++row) {
      size_t index = row, offset = base[last];
      bool live = true;
      for (int d = last - 1; d >= 0; --d) {
        size_t pos = index % a->blockshape[d];
        index /= a->blockshape[d];
        if (pos >= valid[d]) { live = false; break; }
        offset += (base[d] + pos) * source->strides[d];
      }
      if (live) pcg64_fill(p->output + row*a->blockshape[last]*width, width, offset,
                            valid[last], source->initial);
    }
    return 0;
  }
  size_t count = start < source->valid ? source->valid - start : 0;
  if (count > capacity) count = capacity;
  if (count) pcg64_fill(p->output, width, start, count, source->initial);
  if (count < capacity) memset(p->output + count * width, 0, (capacity - count) * width);
  return 0;
}

static bool pcg64_prefilter_params(const b2nd_array_t *out, int64_t max_lanes, blosc2_cparams *cp) {
  const blosc2_schunk *sc = out->sc;
  const blosc2_frame_s *frame = (const blosc2_frame_s *)sc->frame;
  if (max_lanes <= out->blocknitems ||
      (out->ndim > 1 && 2*(size_t)sc->chunksize + BLOSC2_MAX_OVERHEAD > 64*1024*1024) ||
      !sc->cctx || (frame && (frame->locking || frame->schunk != sc)) ||
      blosc2_ctx_get_cparams(sc->cctx, cp) < 0 ||
      cp->typesize != sc->typesize || cp->nthreads <= 1 || cp->prefilter || cp->use_dict || cp->compcode2 ||
      cp->compcode > BLOSC_ZSTD || cp->tuner_id != BLOSC_STUNE || cp->instr_codec) {
    return false;
  }
  for (size_t i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
    /* Filters such as delta can depend on the input of another block. */
    if (cp->filters[i] > BLOSC_BITSHUFFLE) return false;
  }
  return true;
}

/* Return 1 to use the buffered writer when prefilter setup cannot be used. */
static int pcg64_write_prefilter(b2nd_array_t *out, const uint64_t *states, size_t count,
                               blosc2_cparams cp) {
  pcg64_block_source source = {.array = out};
  blosc2_prefilter_params pre = {.user_data = &source};
  cp.prefilter = pcg64_prefilter;
  cp.preparams = &pre;
  cp.schunk = out->sc;
  cp.blocksize = (int32_t)(out->blocknitems * cp.typesize);
  blosc2_context *compressor = blosc2_create_cctx(cp);
  if (!compressor) return 1;
  /* Context creation reads environment overrides again. */
  if (compressor->typesize != cp.typesize || compressor->blocksize != cp.blocksize ||
      compressor->compcode != cp.compcode || compressor->clevel != cp.clevel ||
      compressor->nthreads <= 1 || compressor->tuner_id != cp.tuner_id ||
      memcmp(compressor->filters, cp.filters, sizeof(cp.filters)) ||
      blosc2_set_prefilter_full_write(compressor, true) < 0) {
    blosc2_free_ctx(compressor);
    return 1;
  }

  int32_t bytes = out->sc->chunksize;
  uint8_t *dummy = calloc(1, (size_t)bytes);
  uint8_t *chunk = malloc((size_t)bytes + BLOSC2_MAX_OVERHEAD);
  int rc = dummy && chunk ? 0 : 1;
  for (size_t i = 0; rc == 0 && i < count; ++i) {
    source.initial = states + 4*i;
    size_t index = i, stride = 1;
    for (int d = out->ndim - 1; d >= 0; --d) {
      size_t grid = 1 + (out->shape[d] - 1) / out->chunkshape[d];
      int64_t start = (int64_t)(index % grid) * out->chunkshape[d];
      index /= grid;
      int64_t left = out->shape[d] - start;
      source.extent[d] = (size_t)(left < out->chunkshape[d] ? left : out->chunkshape[d]);
      source.strides[d] = stride;
      stride *= source.extent[d];
    }
    source.valid = stride;
    int32_t cbytes = blosc2_compress_ctx(compressor, dummy, bytes, chunk, bytes + BLOSC2_MAX_OVERHEAD);
    if (cbytes <= 0) {
      rc = cbytes < 0 ? cbytes : BLOSC2_ERROR_FAILURE;
      break;
    }
    int64_t updated = blosc2_schunk_update_chunk(out->sc, (int64_t)i, chunk, true);
    if (updated < 0) rc = (int)updated;
  }
  free(chunk);
  free(dummy);
  blosc2_free_ctx(compressor);
  return rc;
}

int b2nd_random_pcg64(b2nd_array_t *out, const uint64_t *states, size_t count) {
  if (!out || !out->sc || !out->dtype || out->dtype_format != DTYPE_NUMPY_FORMAT ||
      out->ndim < 1 || out->ndim > B2ND_MAX_DIM || out->sc->nchunks < 0 ||
      (uint64_t)out->sc->nchunks != count || count > SIZE_MAX / (4 * sizeof(*states)) ||
      (count && !states)) return BLOSC2_ERROR_INVALID_PARAM;
  const uint16_t one = 1;
  char endian = *(const uint8_t *)&one ? '<' : '>';
  const char *dtype = out->dtype;
  if (*dtype == '=' || *dtype == endian) ++dtype;
  int width = strcmp(dtype, "f4") == 0 ? 4 : strcmp(dtype, "f8") == 0 ? 8 : 0;
  if (!width || width != out->sc->typesize) return BLOSC2_ERROR_INVALID_PARAM;
  if (!count) return 0;
  if (out->sc->chunksize <= 0) return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t chunk = 0; chunk < count; ++chunk) {
    if (!(states[4*chunk + 2] & 1)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  int64_t grid[B2ND_MAX_DIM], start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM], shape[B2ND_MAX_DIM];
  int64_t grid_count = 1, max_lanes = 1, block_items = 1, physical = 1, logical = 1;
  for (int d = 0; d < out->ndim; ++d) {
    if (out->chunkshape[d] <= 0 || out->shape[d] <= 0 || out->blockshape[d] <= 0)
      return BLOSC2_ERROR_INVALID_PARAM;
    grid[d] = 1 + (out->shape[d] - 1) / out->chunkshape[d];
    int64_t extent = out->shape[d] < out->chunkshape[d] ? out->shape[d] : out->chunkshape[d];
    int64_t blocks = 1 + ((int64_t)out->chunkshape[d] - 1) / out->blockshape[d], padded;
    if (!blosc2_checked_mul_i64_nonneg(grid_count, grid[d], &grid_count) ||
        !blosc2_checked_mul_i64_nonneg(max_lanes, extent, &max_lanes) ||
        !blosc2_checked_mul_i64_nonneg(blocks, out->blockshape[d], &padded) ||
        out->extchunkshape[d] != padded ||
        !blosc2_checked_mul_i64_nonneg(block_items, out->blockshape[d], &block_items) ||
        !blosc2_checked_mul_i64_nonneg(physical, padded, &physical) ||
        !blosc2_checked_mul_i64_nonneg(logical, out->shape[d], &logical) ||
        max_lanes > out->sc->chunksize / width) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if ((uint64_t)grid_count != count || out->sc->chunksize > BLOSC2_MAX_BUFFERSIZE ||
      block_items != out->blocknitems || logical != out->nitems || physical != out->extchunknitems ||
      physical > BLOSC2_MAX_BUFFERSIZE / width || physical * width != out->sc->chunksize) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (out->ndim > 1) {
    blosc2_cparams prefilter = BLOSC2_CPARAMS_DEFAULTS;
    if (pcg64_prefilter_params(out, max_lanes, &prefilter)) {
      int rc = pcg64_write_prefilter(out, states, count, prefilter);
      if (rc <= 0) return rc;
    }
    b2nd_random_options options = {sizeof(options), B2ND_RANDOM_UNIT_UNIFORM, 0, 1, 0, 0, false};
    int status = b2nd_random_sample(out, states, count, &options);
    if (status != 1) return status;
  }
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  if (pcg64_prefilter_params(out, max_lanes, &cp)) {
    int rc = pcg64_write_prefilter(out, states, count, cp);
    if (rc <= 0) return rc;
  }
  void *buffer = malloc((size_t)(max_lanes * width));
  if (!buffer) return BLOSC2_ERROR_MEMORY_ALLOC;
  int rc = 0;
  for (size_t chunk = 0; chunk < count; ++chunk) {
    size_t index = chunk;
    int64_t lanes = 1;
    for (int d = out->ndim - 1; d >= 0; --d) {
      start[d] = (int64_t)(index % (uint64_t)grid[d]) * out->chunkshape[d];
      index /= (uint64_t)grid[d];
      int64_t left = out->shape[d] - start[d];
      shape[d] = left < out->chunkshape[d] ? left : out->chunkshape[d];
      stop[d] = start[d] + shape[d];
      lanes *= shape[d];
    }
    pcg64_fill(buffer, width, 0, (size_t)lanes, states + 4*chunk);
    rc = b2nd_set_slice_cbuffer(buffer, shape, lanes * width, start, stop, out);
    if (rc < 0) break;
  }
  free(buffer);
  return rc;
}

#include "blosc-parallel.h"
/* Normal kernels and tables are adapted from NumPy random.
 * Copyright (c) 2019 Kevin Sheppard. See LICENSES/NUMPY.txt. */
#include "b2nd-random-tables.h"

typedef struct {
  pcg64_word state, increment;
  uint32_t buffered;
  bool has_buffered, fused;
} pcg64_stream;

static uint64_t sample_uint64(pcg64_stream *s) {
  return pcg64_next(&s->state, s->increment);
}

static uint32_t sample_uint32(pcg64_stream *s) {
  if (s->has_buffered) {
    s->has_buffered = false;
    return s->buffered;
  }
  uint64_t bits = sample_uint64(s);
  s->buffered = (uint32_t)(bits >> 32);
  s->has_buffered = true;
  return (uint32_t)bits;
}

static double sample_double(pcg64_stream *s) {
  return (double)(sample_uint64(s) >> 11) * 0x1p-53;
}

static float sample_float(pcg64_stream *s) {
  return (float)(sample_uint32(s) >> 8) * 0x1p-24f;
}

static double sample_normal_interpolate(pcg64_stream *s, double a, double b) {
  double u = sample_double(s);
  return s->fused ? fma(a, u, b) : a*u+b;
}

static float sample_normal_interpolate_f(pcg64_stream *s, float a, float b) {
  float u = sample_float(s);
  return s->fused ? fmaf(a, u, b) : a*u+b;
}

static double random_standard_normal(pcg64_stream *bitgen_state) {
  uint64_t r;
  int sign;
  uint64_t rabs;
  int idx;
  double x, xx, yy;
  for (;;) {
    /* r = e3n52sb8 */
    r = sample_uint64(bitgen_state);
    idx = r & 0xff;
    r >>= 8;
    sign = r & 0x1;
    rabs = (r >> 1) & 0x000fffffffffffff;
    x = rabs * wi_double[idx];
    if (sign & 0x1)
      x = -x;
    if (rabs < ki_double[idx])
      return x; /* 99.3% of the time return here */
    if (idx == 0) {
      for (;;) {
        /* Switch to 1.0 - U to avoid log(0.0), see GH 13361 */
        xx = -ziggurat_nor_inv_r * log1p(-sample_double(bitgen_state));
        yy = -log1p(-sample_double(bitgen_state));
        if (yy + yy > xx * xx)
          return ((rabs >> 8) & 0x1) ? -(ziggurat_nor_r + xx)
                                     : ziggurat_nor_r + xx;
      }
    } else {
      if (sample_normal_interpolate(bitgen_state, fi_double[idx - 1] - fi_double[idx], fi_double[idx]) < exp(-0.5 * x * x))
        return x;
    }
  }
}

static float random_standard_normal_f(pcg64_stream *bitgen_state) {
  uint32_t r;
  int sign;
  uint32_t rabs;
  int idx;
  float x, xx, yy;
  for (;;) {
    /* r = n23sb8 */
    r = sample_uint32(bitgen_state);
    idx = r & 0xff;
    sign = (r >> 8) & 0x1;
    rabs = (r >> 9) & 0x0007fffff;
    x = rabs * wi_float[idx];
    if (sign & 0x1)
      x = -x;
    if (rabs < ki_float[idx])
      return x; /* # 99.3% of the time return here */
    if (idx == 0) {
      for (;;) {
        /* Switch to 1.0 - U to avoid log(0.0), see GH 13361 */
        xx = -ziggurat_nor_inv_r_f * log1pf(-sample_float(bitgen_state));
        yy = -log1pf(-sample_float(bitgen_state));
        if (yy + yy > xx * xx)
          return ((rabs >> 8) & 0x1) ? -(ziggurat_nor_r_f + xx)
                                     : ziggurat_nor_r_f + xx;
      }
    } else {
      if (sample_normal_interpolate_f(bitgen_state, fi_float[idx - 1] - fi_float[idx], fi_float[idx]) < exp(-0.5 * x * x))
        return x;
    }
  }
}

static uint64_t sample_bounded(pcg64_stream *s, uint64_t offset, uint64_t range) {
  if (!range) return offset;
  if (range == UINT64_MAX) return offset + sample_uint64(s);
  if (range <= UINT32_MAX) {
    if (range == UINT32_MAX) return offset + sample_uint32(s);
    uint32_t bound = (uint32_t)range + 1, threshold = (0u - bound) % bound;
    uint64_t product;
    do { product = (uint64_t)sample_uint32(s) * bound; } while ((uint32_t)product < threshold);
    return offset + (product >> 32);
  }
  uint64_t bound = range + 1, threshold = (0 - bound) % bound;
  pcg64_word product;
  do { product = pcg64_multiply((pcg64_word){sample_uint64(s), 0}, (pcg64_word){bound, 0}); }
  while (product.lo < threshold);
  return offset + product.hi;
}

typedef struct {
  blosc2_context *compressor;
  uint8_t *values, *encoded;
  const uint64_t *initial;
  b2nd_random_options options;
  size_t valid;
  const b2nd_array_t *array;
  int64_t extent[B2ND_MAX_DIM];
  int width;
  int32_t bytes, cbytes;
} sample_job;

static void sample_chunk(void *opaque) {
  sample_job *job = opaque;
  const uint64_t *seed = job->initial;
  pcg64_stream stream = {{seed[0], seed[1]}, {seed[2], seed[3]}, 0, false, job->options.fused};
  const b2nd_random_options options = job->options;
  const size_t valid = job->valid;
  const int width = job->width;
  const b2nd_array_t *a = job->array;
  bool pack = a->ndim > 1;
  /* Reuse the encoded buffer for logical samples before packing/compression. */
  uint8_t *values = pack ? job->encoded : job->values;
  size_t valid_bytes = valid * (size_t)width;
  if (!pack) memset(values + valid_bytes, 0, (size_t)job->bytes - valid_bytes);
  for (size_t i = 0; i < valid; ++i) {
    if (options.kind == B2ND_RANDOM_INTEGERS) {
      uint64_t value = sample_bounded(&stream, options.offset, options.range);
      if (width == 4) {
        uint32_t narrow = (uint32_t)value;
        memcpy(values + i*4, &narrow, 4);
      } else memcpy(values + i*8, &value, 8);
    } else if (width == 8) {
      double z = options.kind <= B2ND_RANDOM_UNIFORM ? sample_double(&stream)
                                                       : random_standard_normal(&stream);
      if (options.kind == B2ND_RANDOM_STANDARD_NORMAL || options.kind == B2ND_RANDOM_UNIT_UNIFORM) {
        ((double *)values)[i] = z;
        continue;
      }
      ((double *)values)[i] = options.fused ? fma(options.scale, z, options.location)
                                           : options.location + options.scale*z;
    } else {
      ((float *)values)[i] = options.kind == B2ND_RANDOM_UNIT_UNIFORM
          ? (float)(sample_uint32(&stream) >> 8) * 0x1p-24f : random_standard_normal_f(&stream);
    }
  }
  if (pack) {
    memset(job->values, 0, (size_t)job->bytes);
    int64_t block_shape[B2ND_MAX_DIM], zero[B2ND_MAX_DIM] = {0};
    for (int d = 0; d < a->ndim; ++d) block_shape[d] = a->blockshape[d];
    for (int64_t block = 0; block < a->extchunknitems / a->blocknitems; ++block) {
      int64_t index = block, start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM];
      bool live = true;
      for (int d = a->ndim; d-- > 0;) {
        int64_t grid = a->extchunkshape[d] / a->blockshape[d];
        start[d] = (index % grid) * a->blockshape[d];
        index /= grid;
        stop[d] = start[d] + a->blockshape[d];
        if (stop[d] > job->extent[d]) stop[d] = job->extent[d];
        live &= start[d] < stop[d];
      }
      if (!live) continue;
      int rc = b2nd_copy_buffer2(a->ndim, width, values, job->extent, start, stop,
          job->values + block*a->blocknitems*width, block_shape, zero);
      if (rc < 0) { job->cbytes = rc; return; }
    }
  }
  job->cbytes = blosc2_compress_ctx(job->compressor, job->values, job->bytes,
                                   job->encoded, job->bytes + BLOSC2_MAX_OVERHEAD);
}

int b2nd_random_sample(b2nd_array_t *out, const uint64_t *states, size_t count,
                       const b2nd_random_options *options) {
  if (!out || !out->sc || !options || options->struct_size != sizeof(*options) ||
      out->ndim < 1 || out->ndim > B2ND_MAX_DIM || out->nitems < 0 || !out->dtype ||
      out->dtype_format != DTYPE_NUMPY_FORMAT || !out->sc->cctx ||
      options->kind < B2ND_RANDOM_UNIT_UNIFORM || options->kind > B2ND_RANDOM_STANDARD_NORMAL ||
      count != (uint64_t)out->sc->nchunks || (count && !states) ||
      count > SIZE_MAX / (4*sizeof(*states))) return BLOSC2_ERROR_INVALID_PARAM;
  const char *dtype = out->dtype;
  const uint16_t one = 1;
  char endian = *(const uint8_t *)&one ? '<' : '>';
  if (*dtype == '=' || *dtype == endian) ++dtype;
  int width = out->sc->typesize;
  if (width != 4 && width != 8) return BLOSC2_ERROR_INVALID_PARAM;
  if (strlen(dtype) != 2 || dtype[1] - '0' != width) return BLOSC2_ERROR_INVALID_PARAM;
  if (options->kind == B2ND_RANDOM_INTEGERS) {
    if (*dtype != 'i' && *dtype != 'u') return BLOSC2_ERROR_INVALID_PARAM;
    uint64_t mask = width == 4 ? UINT32_MAX : UINT64_MAX;
    uint64_t origin = options->offset ^ (*dtype == 'i' ? UINT64_C(1) << (width*8-1) : 0);
    if (options->offset > mask || options->range > mask - origin) return BLOSC2_ERROR_INVALID_PARAM;
  } else if (*dtype != 'f' || !isfinite(options->location) || !isfinite(options->scale) ||
             options->scale < 0 ||
             ((options->kind == B2ND_RANDOM_STANDARD_NORMAL || options->kind == B2ND_RANDOM_UNIT_UNIFORM) &&
               (options->location != 0 || options->scale != 1)) ||
             (width == 4 && options->kind != B2ND_RANDOM_STANDARD_NORMAL &&
               options->kind != B2ND_RANDOM_UNIT_UNIFORM)) return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t i = 0; i < count; ++i) {
    if (!(states[4*i+2] & 1)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (!count) return 0;
  int64_t grid[B2ND_MAX_DIM], grid_count = 1, logical = 1, physical = 1, block_items = 1, chunk_items = 1;
  for (int d = 0; d < out->ndim; ++d) {
    if (out->shape[d] <= 0 || out->chunkshape[d] <= 0 || out->blockshape[d] <= 0)
      return BLOSC2_ERROR_INVALID_PARAM;
    grid[d] = 1 + (out->shape[d] - 1) / out->chunkshape[d];
    int64_t blocks = 1 + ((int64_t)out->chunkshape[d] - 1) / out->blockshape[d], extent;
    if (!blosc2_checked_mul_i64_nonneg(blocks, out->blockshape[d], &extent) ||
        out->extchunkshape[d] != extent ||
        !blosc2_checked_mul_i64_nonneg(grid_count, grid[d], &grid_count) ||
        !blosc2_checked_mul_i64_nonneg(logical, out->shape[d], &logical) ||
        !blosc2_checked_mul_i64_nonneg(physical, extent, &physical) ||
        !blosc2_checked_mul_i64_nonneg(block_items, out->blockshape[d], &block_items) ||
        !blosc2_checked_mul_i64_nonneg(chunk_items, out->chunkshape[d], &chunk_items))
      return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (out->nitems != logical || out->blocknitems != block_items || out->chunknitems != chunk_items ||
      out->extchunknitems != physical || physical > BLOSC2_MAX_BUFFERSIZE / width ||
      (uint64_t)grid_count != count ||
      out->sc->chunksize <= 0 || out->sc->chunksize > BLOSC2_MAX_BUFFERSIZE ||
      (uint64_t)out->extchunknitems * width != (uint64_t)out->sc->chunksize) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  if (blosc2_ctx_get_cparams(out->sc->cctx, &cp) < 0 || cp.prefilter || cp.use_dict ||
      cp.compcode2 || cp.compcode > BLOSC_ZSTD || cp.tuner_id != BLOSC_STUNE || cp.instr_codec ||
      cp.typesize != width) return 1;
  for (size_t i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
    if (cp.filters[i] > BLOSC_DELTA) return 1;
  }
  const blosc2_frame_s *frame = (const blosc2_frame_s *)out->sc->frame;
  if (frame && (frame->locking || frame->schunk != out->sc)) return 1;
  /* Bound the pair of chunk buffers across all generation workers to 64 MiB. */
  size_t scratch = 2*(size_t)out->sc->chunksize + BLOSC2_MAX_OVERHEAD;
  size_t workers = (64*1024*1024) / scratch;
  if (!workers) return 1;
  if (workers > 32) workers = 32;
  if (workers > (size_t)cp.nthreads) workers = (size_t)cp.nthreads;
  if (workers > count) workers = count;
  cp.nthreads = 1;
  cp.blocksize = (int32_t)(out->blocknitems * width);
  sample_job jobs[32] = {0};
  int rc = 0;
  for (size_t j = 0; j < workers; ++j) {
    jobs[j].bytes = out->sc->chunksize;
    jobs[j].width = width;
    jobs[j].options = *options;
    jobs[j].array = out;
    jobs[j].values = malloc((size_t)jobs[j].bytes);
    jobs[j].encoded = malloc((size_t)jobs[j].bytes + BLOSC2_MAX_OVERHEAD);
    jobs[j].compressor = blosc2_create_cctx(cp);
    if (!jobs[j].values || !jobs[j].encoded || !jobs[j].compressor) {
      rc = BLOSC2_ERROR_MEMORY_ALLOC;
      goto done;
    }
    if (jobs[j].compressor->nthreads != cp.nthreads || jobs[j].compressor->blocksize != cp.blocksize ||
        jobs[j].compressor->typesize != width) {
      rc = 1;
      goto done;
    }
  }
  for (size_t base = 0; base < count;) {
    size_t n = count - base < workers ? count - base : workers;
    for (size_t j = 0; j < n; ++j) {
      jobs[j].initial = states + 4*(base+j);
      size_t index = base + j;
      jobs[j].valid = 1;
      for (int d = out->ndim; d-- > 0;) {
        int64_t start = (int64_t)(index % (uint64_t)grid[d]) * out->chunkshape[d];
        index /= (size_t)grid[d];
        int64_t left = out->shape[d] - start;
        jobs[j].extent[d] = left < out->chunkshape[d] ? left : out->chunkshape[d];
        jobs[j].valid *= (size_t)jobs[j].extent[d];
      }
    }
    rc = blosc2_run_parallel((int16_t)n, sample_chunk, sizeof(*jobs), jobs);
    if (rc < 0) goto done;
    for (size_t j = 0; j < n; ++j) {
      if (jobs[j].cbytes <= 0) { rc = jobs[j].cbytes < 0 ? jobs[j].cbytes : BLOSC2_ERROR_FAILURE; goto done; }
      int64_t updated = blosc2_schunk_update_chunk(out->sc, (int64_t)(base+j), jobs[j].encoded, true);
      if (updated < 0) { rc = (int)updated; goto done; }
    }
    base += n;
  }
done:
  for (size_t j = 0; j < workers; ++j) {
    if (jobs[j].compressor) blosc2_free_ctx(jobs[j].compressor);
    free(jobs[j].values);
    free(jobs[j].encoded);
  }
  return rc;
}
