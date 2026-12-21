/*********************************************************************
  Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd-private.h"
#include "context.h"
#include "frame.h"
#include "blosc-checked.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "b2nd_exec_kernel.h"
#include "miniexpr_grid.h"

typedef struct {
  b2nd_array_t *array;
  double start, stop, step;
  bool endpoint, interpolate, swap, affine;
  bool integer, diagonal, flat_chunks;
  const uint8_t *one;
  int64_t istart, istep, k;
  char kind;
  size_t diagonal_component;
  uint8_t diagonal_one[16];
  int itemsize;
  int64_t nchunk;
  me_kernel *kernel;
  me_grid *grid;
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
        memcpy(output + pos * s->itemsize, s->one ? s->one : s->diagonal_one, s->diagonal_component);
      }
    }
    return 0;
  }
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
  else {
    /* Extreme endpoints can overflow stop-start or underflow the step. */
    for (int64_t j = 0; j < count; ++j) {
      double t = (double)(origin + j) / (double)(a->nitems - (s->endpoint ? 1 : 0));
      store_value(s, output + j * s->itemsize, (1.0 - t) * s->start + t * s->stop);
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
  int ndim = a->ndim;
  int64_t chunk = s->nchunk, block = p->nblock;
  int64_t base[B2ND_MAX_DIM], valid[B2ND_MAX_DIM] = {0};
  int64_t rows = 1;
  int64_t start = 0, stride = 1, flat_strides[B2ND_MAX_DIM];
  bool padded = false;
  for (int d = ndim - 1; d >= 0; --d) {
    int64_t chunkgrid = a->extshape[d] / a->chunkshape[d];
    int64_t blockgrid = a->extchunkshape[d] / a->blockshape[d];
    int64_t relative = (block % blockgrid) * a->blockshape[d];
    block /= blockgrid;
    base[d] = (chunk % chunkgrid) * a->chunkshape[d] + relative;
    chunk /= chunkgrid;
    if (s->flat_chunks) {
      int64_t chunk_start = base[d] - relative;
      start += chunk_start * a->item_array_strides[d] + relative * stride;
      flat_strides[d] = stride;
      int64_t length = a->shape[d] - chunk_start;
      stride *= length < a->chunkshape[d] ? length : a->chunkshape[d];
    }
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
    int64_t r = row, origin = s->flat_chunks ? start : base[ndim - 1];
    bool live = true;
    for (int d = ndim - 2; d >= 0; --d) {
      int64_t pos = r % a->blockshape[d];
      r /= a->blockshape[d];
      live &= pos < valid[d];
      origin += s->flat_chunks ? pos * flat_strides[d] : (base[d] + pos) * a->item_array_strides[d];
    }
    if (live) {
      int rc = ramp_span(s, p->output + row * a->blockshape[ndim - 1] * s->itemsize,
                         origin, valid[ndim - 1]);
      if (rc < 0) return rc;
    }
  }
  return 0;
}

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

static int ramp_create(b2nd_context_t *ctx, b2nd_array_t **out, ramp_state s, bool linspace) {
  if (out == NULL) return BLOSC2_ERROR_NULL_POINTER;
  *out = NULL;
  if (ctx == NULL) return BLOSC2_ERROR_NULL_POINTER;
  if (s.diagonal && ctx->ndim != 2) return BLOSC2_ERROR_INVALID_PARAM;
  double start = s.start, stop = s.stop, step = s.step;
  const me_kernel *generator = s.kernel;
  int rc = 0;
  if (generator) {
    me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
    size_t ninputs;
    if (me_describe(generator, &info) != ME_SUCCESS ||
        me_describe_input_count(generator, &ninputs) != ME_SUCCESS || ninputs ||
        info.cardinality != ME_ELEMENTWISE || ctx->ndim == 0 ||
        (info.context_ndim && info.context_ndim != (s.flat_chunks ? 1 : ctx->ndim)) ||
        !info.output_itemsize || info.output_itemsize != (size_t)ctx->b2_storage->cparams->typesize ||
        ctx->b2_storage->cparams->prefilter) return BLOSC2_ERROR_INVALID_PARAM;
    s.itemsize = (int)info.output_itemsize;
  } else if (s.one) {
    s.itemsize = ctx->b2_storage->cparams->typesize;
    if (s.itemsize <= 0 || s.diagonal_component != (size_t)s.itemsize ||
        ctx->b2_storage->cparams->prefilter) return BLOSC2_ERROR_INVALID_PARAM;
  } else {
    rc = ramp_dtype(ctx, &s);
  }
  if (rc < 0) return rc;
  if (!isfinite(start) || !isfinite(stop) || (!linspace && (!isfinite(step) || (!s.affine && step == 0)))) {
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
  if (!linspace && !s.affine) {
    double quotient = (stop - start) / step;
    if (!isfinite(quotient) || (long double)fmax(0, ceil(quotient)) != (long double)n) {
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  else if (linspace) {
    double delta = stop - start;
    s.step = n > 1 ? delta / (double)(n - (s.endpoint ? 1 : 0)) : 0;
    s.interpolate = n > 1 && (!isfinite(delta) || (s.step == 0 && delta != 0));
  }
  /* Validation precedes allocation/storage creation, especially for bad arange
   * lengths. Use a temporary compressor so no callback or stack state escapes. */
  rc = s.diagonal ? b2nd_zeros(ctx, &s.array) : b2nd_uninit(ctx, &s.array);
  if (rc < 0) return rc;
  blosc2_context *compressor = NULL;
  uint8_t *dummy = NULL, *chunk = NULL;
  if (n == 0 || (s.diagonal && (s.k <= -ctx->shape[0] || s.k >= ctx->shape[1]))) goto success;
  if (!generator && !s.diagonal_component) rc = ramp_compile(&s);
  if (rc >= 0 && s.kernel && !s.flat_chunks) rc = ramp_grid(&s);
  if (rc < 0) goto cleanup;
  blosc2_cparams cp = *ctx->b2_storage->cparams;
  blosc2_prefilter_params pre = {.user_data = &s};
  bool buffered = b2nd_buffer_output(&cp, false);
  if (!buffered) {
    cp.prefilter = ramp_prefilter;
    cp.preparams = &pre;
  }
  cp.schunk = s.array->sc;
  compressor = blosc2_create_cctx(cp);
  if (compressor == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto cleanup; }
  if (!buffered) rc = blosc2_set_prefilter_full_write(compressor, true);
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
    if (buffered) {
      rc = b2nd_fill_blocks(ramp_prefilter, &s, dummy, (size_t)bytes,
                            (size_t)s.array->blocknitems * s.itemsize);
      if (rc < 0) goto cleanup;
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
  if (!generator) me_kernel_free(s.kernel);
  me_grid_free(s.grid);
  free(dummy);
  free(chunk);
  if (s.array != NULL) b2nd_free(s.array);
  return rc;
}

int b2nd_linspace(b2nd_context_t *ctx, b2nd_array_t **array,
                  double start, double stop, bool endpoint) {
  return ramp_create(ctx, array, (ramp_state){.start = start, .stop = stop, .endpoint = endpoint}, true);
}

int b2nd_arange(b2nd_context_t *ctx, b2nd_array_t **array,
                double start, double stop, double step) {
  return ramp_create(ctx, array, (ramp_state){.start = start, .stop = stop, .step = step}, false);
}

int b2nd_affine(b2nd_context_t *ctx, b2nd_array_t **array, double start, double step) {
  return ramp_create(ctx, array, (ramp_state){.start = start, .step = step, .affine = true}, false);
}

int b2nd_integer_affine(b2nd_context_t *ctx, b2nd_array_t **array, int64_t start, int64_t step) {
  return ramp_create(ctx, array, (ramp_state){.affine = true, .integer = true,
                                             .istart = start, .istep = step}, false);
}

int b2nd_eye(b2nd_context_t *ctx, b2nd_array_t **array, int64_t k) {
  return ramp_create(ctx, array, (ramp_state){.affine = true, .diagonal = true, .k = k}, false);
}

int b2nd_diagonal(b2nd_context_t *ctx, b2nd_array_t **array, int64_t k,
                  const void *value, size_t width) {
  if (!value) {
    if (array) *array = NULL;
    return BLOSC2_ERROR_NULL_POINTER;
  }
  return ramp_create(ctx, array, (ramp_state){.affine = true, .diagonal = true, .k = k,
                                             .one = value, .diagonal_component = width}, false);
}

int b2nd_generate(b2nd_context_t *ctx, b2nd_array_t **out,
                  const me_kernel *kernel, const int64_t *diagonal) {
  if (!kernel) {
    if (out) *out = NULL;
    return BLOSC2_ERROR_NULL_POINTER;
  }
  return ramp_create(ctx, out, (ramp_state){.affine = true, .kernel = (me_kernel *)kernel,
                                           .diagonal = diagonal != NULL, .k = diagonal ? *diagonal : 0}, false);
}

int b2nd_generate_flat(b2nd_context_t *ctx, b2nd_array_t **out, const me_kernel *kernel) {
  if (!kernel) {
    if (out) *out = NULL;
    return BLOSC2_ERROR_NULL_POINTER;
  }
  return ramp_create(ctx, out, (ramp_state){.affine = true, .kernel = (me_kernel *)kernel,
                                           .flat_chunks = true}, false);
}
