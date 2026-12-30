/*********************************************************************
  Copyright (c) 2026 Blosc Development Team <blosc@blosc.org>
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd-private.h"
#include "context.h"
#include "frame.h"
#include "blosc-checked.h"
#include "blosc-parallel.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <assert.h>
#include <float.h>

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

/* SeedSequence mixing, adapted from NumPy 2.4.0 bit_generator.pyx.
 * Copyright 2015 Melissa E. O'Neill and 2019 NumPy Developers.
 * See LICENSES/NUMPY.txt. Only the final spawn word varies between chunks. */
typedef struct {
  uint32_t *pool;
  size_t size;
  uint32_t hash;
} seed_pool;

static uint32_t seed_hash(uint32_t value, uint32_t *hash, uint32_t multiplier) {
  value ^= *hash;
  *hash *= multiplier;
  value *= *hash;
  return value ^ (value >> 16);
}

static void seed_mix(uint32_t *dst, uint32_t value, uint32_t *hash) {
  uint32_t x = 0xca01f9ddu * *dst - 0x4973f715u * seed_hash(value, hash, 0x931e8875u);
  *dst = x ^ (x >> 16);
}

static void seed_append(uint32_t *pool, size_t size, uint64_t index, uint32_t *hash) {
  do {
    for (size_t j = 0; j < size; j++) seed_mix(pool+j, (uint32_t)index, hash);
    index >>= 32;
  } while (index);
}

static int seed_begin(b2nd_random_seed *seed, seed_pool *call, bool spawn) {
  if (!seed || (!seed->words && seed->nwords) || seed->next_call == UINT64_MAX ||
      seed->nwords > SIZE_MAX / sizeof(uint32_t)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t n = seed->pool_size ? seed->pool_size : 4;
  if (n < 4 || n > SIZE_MAX / (2 * sizeof(uint32_t))) return BLOSC2_ERROR_INVALID_PARAM;
  uint32_t *pool = malloc(2 * n * sizeof(*pool));
  if (!pool) return BLOSC2_ERROR_MEMORY_ALLOC;
  uint32_t hash = 0x43b0d7e5u;
  for (size_t j = 0; j < n; j++)
    pool[j] = seed_hash(j < seed->nwords ? seed->words[j] : 0, &hash, 0x931e8875u);
  for (size_t i = 0; i < n; i++)
    for (size_t j = 0; j < n; j++) if (i != j) seed_mix(pool+j, pool[i], &hash);
  for (size_t i = n; i < seed->nwords; i++)
    for (size_t j = 0; j < n; j++) seed_mix(pool+j, seed->words[i], &hash);
  if (spawn) seed_append(pool, n, seed->next_call++, &hash);
  *call = (seed_pool){pool, n, hash};
  return 0;
}

static void seed_stream(const seed_pool *call, size_t chunk, bool spawn, uint64_t state[4]) {
  uint32_t *pool = call->pool;
  uint32_t hash = call->hash;
  if (spawn) {
    pool += call->size;
    memcpy(pool, call->pool, call->size * sizeof(*pool));
    seed_append(pool, call->size, chunk, &hash);
  }
  hash = 0x8b51f9ddu;
  uint64_t words[4];
  for (size_t i = 0; i < 4; i++) {
    uint64_t lo = seed_hash(pool[(2*i) % call->size], &hash, 0x58f38dedu);
    uint64_t hi = seed_hash(pool[(2*i+1) % call->size], &hash, 0x58f38dedu);
    words[i] = lo | (hi << 32);
  }
  pcg64_word inc = {(words[3] << 1) | 1, (words[2] << 1) | (words[3] >> 63)};
  pcg64_word value = pcg64_add(inc, (pcg64_word){words[1], words[0]});
  pcg64_next(&value, inc);
  state[0] = value.lo;
  state[1] = value.hi;
  state[2] = inc.lo;
  state[3] = inc.hi;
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
      cp->compcode >= BLOSC_LAST_CODEC || cp->compcode == BLOSC_BLIZZ || cp->tuner_id != BLOSC_STUNE || cp->instr_codec) {
    return false;
  }
  for (size_t i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
    /* Filters such as delta can depend on the input of another block. */
    if (cp->filters[i] > BLOSC_BITSHUFFLE) return false;
  }
  return true;
}

/* Return 1 to use the buffered writer when prefilter setup cannot be used. */
static int pcg64_write_prefilter(b2nd_array_t *out, const uint64_t *states, seed_pool *call, size_t count,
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
    uint64_t initial[4];
    if (call) seed_stream(call, i, true, initial);
    source.initial = call ? initial : states + 4*i;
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

/* Keep the PCG state in registers in the inner sampling loops. */
#if defined(_MSC_VER)
#define SAMPLE_INLINE static __forceinline
#define SAMPLE_NOINLINE static __declspec(noinline)
#elif defined(__GNUC__)
#define SAMPLE_INLINE static inline __attribute__((always_inline))
#define SAMPLE_NOINLINE static __attribute__((noinline))
#else
#define SAMPLE_INLINE static inline
#define SAMPLE_NOINLINE static
#endif

SAMPLE_INLINE double random_standard_normal(pcg64_stream *bitgen_state) {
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

SAMPLE_INLINE float random_standard_normal_f(pcg64_stream *bitgen_state) {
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

SAMPLE_INLINE uint64_t sample_bounded(pcg64_stream *s, uint64_t offset, uint64_t range) {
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

#ifndef MIN
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#endif
#include "b2nd-random-distributions.h"

static bool row_bit(const uint8_t *bits, size_t i) {
  return bits[i/8] & (1u << (i%8));
}

static void flip_row(uint8_t *bits, size_t i) {
  bits[i/8] ^= (uint8_t)(1u << (i%8));
}

/* Match Generator.choice without replacement. The table keeps physical
 * order, so only membership matters, not the final shuffle of the sample. */
static int draw_rows(pcg64_stream *stream, uint8_t *bits, size_t n, size_t take) {
  size_t first = n - take;
  if (n > 10000 && take > n / 50) {
    /* Replay the partial shuffle backwards on a bitset of the selected tail. */
    if (take > SIZE_MAX / sizeof(size_t)) return BLOSC2_ERROR_INVALID_PARAM;
    size_t *swaps = malloc(take * sizeof(*swaps));
    if (!swaps) return BLOSC2_ERROR_MEMORY_ALLOC;
    for (size_t i = n; i-- > first;) {
      swaps[i-first] = (size_t)sample_bounded(stream, 0, i);
      flip_row(bits, i);
    }
    for (size_t i = first; i < n; i++) {
      size_t j = swaps[i-first];
      if (row_bit(bits, i) != row_bit(bits, j)) {
        flip_row(bits, i);
        flip_row(bits, j);
      }
    }
    free(swaps);
  } else {
    /* Floyd's algorithm. A collision chooses the newly added rank. */
    for (size_t i = first; i < n; i++) {
      size_t j = (size_t)sample_bounded(stream, 0, i);
      flip_row(bits, row_bit(bits, j) ? i : j);
    }
  }
  return 0;
}

int b2nd_sample_rows(const b2nd_random_seed *root, const b2nd_span_input *valid,
                     size_t population, size_t take, b2nd_array_t *out) {
  if (!root || !valid || !out || !out->sc || out->ndim != 1 || out->sc->typesize != 1 ||
      out->nitems < 0 || valid->count != (uint64_t)out->nitems || population > valid->count ||
      take > population || out->chunkshape[0] <= 0 ||
      (valid->array && b2nd_array_may_alias(valid->array, out))) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_span_reader_t reader = {0};
  size_t budget = SIZE_MAX;
  int rc = b2nd_open_span(&reader, valid, 1, &budget);
  if (rc < 0) return rc;
  b2nd_random_seed seed = *root;
  seed_pool call = {0};
  size_t chunk = (size_t)out->chunkshape[0];
  uint8_t *bits = calloc(population/8 + 1, 1);
  uint8_t *mask = malloc(chunk);
  rc = bits && mask ? seed_begin(&seed, &call, false) : BLOSC2_ERROR_MEMORY_ALLOC;
  if (!rc) {
    uint64_t words[4];
    seed_stream(&call, 0, false, words);
    pcg64_stream stream = {{words[0], words[1]}, {words[2], words[3]}, 0, false, false};
    rc = draw_rows(&stream, bits, population, take);
  }
  size_t rank = 0;
  for (size_t i = 0; !rc && i < valid->count;) {
    size_t n = MIN(chunk, valid->count - i);
    const uint8_t *live;
    rc = b2nd_read_span(&reader, i, n, &live);
    if (rc < 0) break;
    for (size_t j = 0; j < n; j++) {
      if (live[j] && rank == population) { rc = BLOSC2_ERROR_DATA; break; }
      mask[j] = live[j] && row_bit(bits, rank++);
    }
    if (rc < 0) break;
    int64_t start = (int64_t)i, len = (int64_t)n, stop = start + len;
    rc = b2nd_set_slice_cbuffer(mask, &len, len, &start, &stop, out);
    i += n;
  }
  if (!rc && rank != population) rc = BLOSC2_ERROR_DATA;
  free(call.pool);
  free(bits);
  free(mask);
  b2nd_close_span(&reader);
  return rc;
}

/* Fisher-Yates uses rejection on a mask, unlike bounded integer draws. */
int b2nd_random_shuffle(b2nd_random_seed *seed, void *data, size_t capacity, size_t width,
                        int ndim, const int64_t *shape, int axis, bool independent) {
  if (ndim < 0 || ndim > B2ND_MAX_DIM || axis >= ndim || (ndim && !shape) || !width)
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t items = 1, step = 1;
  for (int d = ndim; d-- > 0;) {
    if (d == axis) step = items;
    if (shape[d] < 0 || (uint64_t)shape[d] > SIZE_MAX ||
        !blosc2_checked_mul_size(items, (size_t)shape[d], &items)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (items > capacity / width || (items && !data)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t n = axis < 0 ? items : (size_t)shape[axis];
  seed_pool call;
  int rc = seed_begin(seed, &call, true);
  if (rc < 0) return rc;
  uint64_t words[4];
  seed_stream(&call, 0, false, words);
  free(call.pool);
  if (!items || n < 2) return 0;
  pcg64_stream s = {{words[0], words[1]}, {words[2], words[3]}, 0, false, false};
  size_t lines = items / n;
  uint8_t *base = data;
  for (size_t line = 0; line < (independent ? lines : 1); line++) {
    for (size_t i = n - 1; i > 0; i--) {
      size_t j = (size_t)random_interval(&s, i);
      if (j == i) continue;
      for (size_t l = line; l < (independent ? line+1 : lines); l++) {
        size_t start = (l / step) * n * step + (l % step);
        uint8_t *a = base + (start + i*step)*width;
        uint8_t *b = base + (start + j*step)*width;
        for (size_t k = 0; k < width; k++) {
          uint8_t tmp = a[k]; a[k] = b[k]; b[k] = tmp;
        }
      }
    }
  }
  return 0;
}

int b2nd_random_permute(b2nd_random_seed *seed, const b2nd_array_t *array, const void *values,
                        size_t capacity, int axis, bool independent, b2nd_array_t *out) {
  if (!out || !out->sc || out->ndim < 0 || out->ndim > B2ND_MAX_DIM ||
      axis >= out->ndim || out->sc->typesize <= 0 ||
      (array && (values || !array->sc || array->ndim != out->ndim ||
                 array->sc->typesize != out->sc->typesize || array->nitems != out->nitems)))
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t width = (size_t)out->sc->typesize, bytes = width;
  for (int d = 0; d < out->ndim; d++) {
    if ((array && array->shape[d] != out->shape[d]) || (uint64_t)out->shape[d] > SIZE_MAX ||
        !blosc2_checked_mul_size(bytes, (size_t)out->shape[d], &bytes)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (bytes > (size_t)INT64_MAX || bytes/width != (uint64_t)out->nitems ||
      (values && bytes > capacity) || (!array && !values && (width != 8 || out->ndim != 1)))
    return BLOSC2_ERROR_INVALID_PARAM;
  uint8_t *temp = malloc(bytes ? bytes : 1);
  if (!temp) return BLOSC2_ERROR_MEMORY_ALLOC;
  int rc = 0;
  if (array && bytes) rc = b2nd_to_cbuffer(array, temp, (int64_t)bytes);
  else if (values) memcpy(temp, values, bytes);
  else for (int64_t i = 0; i < out->nitems; i++) ((int64_t *)temp)[i] = i;
  if (rc >= 0) rc = b2nd_random_shuffle(seed, temp, bytes, width, out->ndim, out->shape, axis, independent);
  if (rc >= 0 && bytes) {
    int64_t start[B2ND_MAX_DIM] = {0};
    rc = b2nd_set_slice_cbuffer(temp, out->shape, (int64_t)bytes, start, out->shape, out);
  }
  free(temp);
  return rc;
}

static bool valid_distribution(const b2nd_distribution *d, char type, size_t w) {
  if (!d || d->options.struct_size != sizeof(d->options) || !w || w > BLOSC2_MAX_BUFFERSIZE) return false;
  const b2nd_random_options *o = &d->options;
  double a = o->location, b = o->scale, c = d->third;
  const int64_t *n = d->counts;
  const double max_rate = 0x1p63 - 10 * sqrt(0x1p63);
  if (o->kind == B2ND_RANDOM_INTEGERS) {
    if (type == 'b') return w == 1 && o->offset <= 1 && o->range <= 1 - o->offset;
    if ((type != 'i' && type != 'u') || (w != 1 && w != 2 && w != 4 && w != 8)) return false;
    uint64_t mask = UINT64_MAX >> (64-w*8);
    uint64_t origin = o->offset ^ (type == 'i' ? UINT64_C(1) << (w*8-1) : 0);
    return o->offset <= mask && o->range <= mask - origin;
  }
  bool i64 = type == 'i' && w == 8;
  bool f64 = type == 'f' && w == 8;
  bool real = f64 || (type == 'f' && w == 4);
  if ((!real || o->kind == B2ND_RANDOM_UNIFORM) &&
      (!isfinite(a) || !isfinite(b) || !isfinite(c))) return false;
  /* A NaN parameter propagates to real-valued results without rejection sampling. */
  if (real && o->kind >= B2ND_RANDOM_NORMAL && o->kind < B2ND_RANDOM_CHOICE) {
    if (isnan(a)) a = 1;
    if (isnan(b)) b = 1;
    if (isnan(c)) c = 1;
  }
  switch (o->kind) {
    case B2ND_RANDOM_STANDARD_NORMAL:
    case B2ND_RANDOM_UNIT_UNIFORM: return real && a == 0 && b == 1;
    case B2ND_RANDOM_NORMAL:
    case B2ND_RANDOM_GUMBEL:
    case B2ND_RANDOM_LAPLACE:
    case B2ND_RANDOM_LOGISTIC:
    case B2ND_RANDOM_LOGNORMAL:
    case B2ND_RANDOM_UNIFORM:
    case B2ND_RANDOM_VONMISES: return f64 && !signbit(b);
    case B2ND_RANDOM_BETA:
    case B2ND_RANDOM_F:
    case B2ND_RANDOM_WALD: return f64 && a > 0 && b > 0;
    case B2ND_RANDOM_BINOMIAL: return i64 && n[0] >= 0 && b >= 0 && b <= 1;
    case B2ND_RANDOM_CHISQUARE:
    case B2ND_RANDOM_PARETO:
    case B2ND_RANDOM_POWER:
    case B2ND_RANDOM_STANDARD_T: return f64 && a > 0;
    case B2ND_RANDOM_EXPONENTIAL:
    case B2ND_RANDOM_RAYLEIGH:
    case B2ND_RANDOM_WEIBULL: return f64 && !signbit(a);
    case B2ND_RANDOM_GAMMA: return f64 && !signbit(a) && !signbit(b);
    case B2ND_RANDOM_GEOMETRIC: return i64 && a > 0 && a <= 1;
    case B2ND_RANDOM_HYPERGEOMETRIC: return i64 && n[0] >= 0 && n[0] < 1000000000 &&
        n[1] >= 0 && n[1] < 1000000000 && n[2] >= 0 && n[2] <= n[0]+n[1];
    case B2ND_RANDOM_LOGSERIES: return i64 && a > 0 && a < 1;
    case B2ND_RANDOM_NEGATIVE_BINOMIAL: return i64 && a > 0 && b > 0 && b <= 1 &&
        (a + 10*sqrt(a)) * ((1-b)/b) < max_rate;
    case B2ND_RANDOM_NONCENTRAL_CHISQUARE: return f64 && a > 0 && b >= 0 && b < 2*max_rate;
    case B2ND_RANDOM_NONCENTRAL_F: return f64 && a > 0 && b > 0 && c >= 0 && c < 2*max_rate;
    case B2ND_RANDOM_POISSON: return i64 && a >= 0 && a <= max_rate;
    case B2ND_RANDOM_STANDARD_CAUCHY: return f64;
    case B2ND_RANDOM_STANDARD_EXPONENTIAL:
    case B2ND_RANDOM_STANDARD_EXPONENTIAL_INV: return real;
    case B2ND_RANDOM_STANDARD_GAMMA: return real && !signbit(a) && (f64 || a <= FLT_MAX || isinf(a));
    case B2ND_RANDOM_TRIANGULAR: return f64 && a <= b && b <= c && a < c;
    case B2ND_RANDOM_ZIPF: return i64 && a > 1;
    default: break;
  }
  size_t k = d->k;
  if (!k || k > SIZE_MAX/sizeof(double)) return false;
  switch (o->kind) {
    case B2ND_RANDOM_MULTIVARIATE_HYPERGEOMETRIC: {
      if (!i64 || !d->data || k > d->data_bytes / sizeof(int64_t) || n[0] < 0) return false;
      const int64_t *colors = d->data;
      int64_t total = 0;
      for (size_t j = 0; j < k; j++) {
        if (colors[j] < 0 || colors[j] >= 1000000000 - total) return false;
        total += colors[j];
      }
      return n[0] <= total;
    }
    case B2ND_RANDOM_MULTIVARIATE_NORMAL: {
      if (!f64 || !d->weights || !d->data || k > d->data_bytes / sizeof(double) / k) return false;
      const double *cov = d->data;
      for (size_t j = 0; j < k; j++) if (!isfinite(d->weights[j])) return false;
      for (size_t j = 0; j < k*k; j++) if (!isfinite(cov[j])) return false;
      return true;
    }
    case B2ND_RANDOM_CHOICE:
      if (d->data ? k > d->data_bytes / w : !i64) return false;
      if (!d->weights) return true;
      break;
    case B2ND_RANDOM_MULTINOMIAL: if (!i64 || n[0] < 0) return false; break;
    case B2ND_RANDOM_DIRICHLET: if (!f64) return false; break;
    default: return false;
  }
  if (!d->weights) return false;
  double total = 0;
  for (size_t j = 0; j < k; j++) {
    double x = d->weights[j];
    if (!isfinite(x) || x < 0 || (o->kind != B2ND_RANDOM_DIRICHLET && x > 1)) return false;
    if (j+1 < k || o->kind != B2ND_RANDOM_MULTINOMIAL) total += x;
  }
  if (o->kind == B2ND_RANDOM_CHOICE) return fabs(total-1) <= sqrt(DBL_EPSILON);
  return o->kind == B2ND_RANDOM_DIRICHLET ? isfinite(total) : total <= 1 + 1e-12;
}

int b2nd_random_check(const b2nd_distribution *d, char type, size_t width) {
  return valid_distribution(d, type, width) ? 0 : BLOSC2_ERROR_INVALID_PARAM;
}


/* One-sided Jacobi SVD of the covariance. The rotated columns are U*S.
 * Divide by sqrt(S) to obtain the sampling transform, including singular PSDs. */
static int covariance_transform(const b2nd_distribution *d, double *v) {
  size_t k = d->k;
  const double *cov = d->data;
  double scale = 0;
  for (size_t i = 0; i < k*k; i++) scale = fmax(scale, fabs(cov[i]));
  if (!scale) { memset(v, 0, k*k*sizeof(*v)); return 0; }
  for (size_t i = 0; i < k*k; i++) v[i] = cov[i]/scale;
  if (b2nd_jacobi_columns(v, k) < 0) return BLOSC2_ERROR_FAILURE;
  for (size_t p = 0; p < k; p++) {
    size_t best = p;
    double max_norm = 0;
    for (size_t j = p; j < k; j++) {
      double norm = 0;
      for (size_t i = 0; i < k; i++) norm += v[i*k+j]*v[i*k+j];
      if (norm > max_norm) { best = j; max_norm = norm; }
    }
    double weight = max_norm ? sqrt(scale)/sqrt(sqrt(max_norm)) : 0;
    for (size_t i = 0; i < k; i++) {
      double x = v[i*k+best];
      v[i*k+best] = v[i*k+p];
      v[i*k+p] = x*weight;
    }
  }
  if (d->invalid_covariance) {
    *d->invalid_covariance = false;
    for (size_t i = 0; i < k; i++) for (size_t j = 0; j < k; j++) {
      double actual = 0;
      for (size_t l = 0; l < k; l++) actual += v[i*k+l] * v[j*k+l];
      if (fabs(actual - cov[i*k+j]) > 1e-8*(1+fabs(cov[i*k+j]))) *d->invalid_covariance = true;
    }
  }
  return 0;
}

static int prepare_vector(const b2nd_distribution *d, double **table) {
  const size_t k = d->k;
  if (d->options.kind == B2ND_RANDOM_MULTIVARIATE_NORMAL) {
    *table = malloc(k*k*sizeof(double));
    return *table ? covariance_transform(d, *table) : BLOSC2_ERROR_MEMORY_ALLOC;
  }
  if (d->options.kind == B2ND_RANDOM_DIRICHLET) {
    for (size_t i = 0; i < k; i++) if (d->weights[i] >= 0.1) return 0;
    double *tails = *table = malloc(k*sizeof(double));
    if (!tails) return BLOSC2_ERROR_MEMORY_ALLOC;
    double sum = 0;
    for (size_t i = k; i-- > 0;) tails[i] = (sum += d->weights[i]);
  }
  if (d->options.kind == B2ND_RANDOM_CHOICE && d->weights) {
    double *cdf = *table = malloc(k*sizeof(double));
    if (!cdf) return BLOSC2_ERROR_MEMORY_ALLOC;
    double sum = 0;
    for (size_t i = 0; i < k; i++) cdf[i] = (sum += d->weights[i]);
    for (size_t i = 0; i < k; i++) cdf[i] /= sum;
  }
  return 0;
}

SAMPLE_NOINLINE int draw_vectors(const b2nd_distribution *d, const double *table, pcg64_stream *s,
                        uint8_t *values, size_t count) {
  const size_t k = d->k;
  const double *weights = d->weights;
  binomial_t binomial = {0};
  if (d->options.kind == B2ND_RANDOM_MULTIVARIATE_HYPERGEOMETRIC) {
    const int64_t *colors = d->data;
    int64_t total = 0;
    for (size_t i = 0; i < k; i++) total += colors[i];
    memset(values, 0, count*sizeof(int64_t));
    random_multivariate_hypergeometric_marginals(s, total, k, colors, d->counts[0],
                                                 count/k, (int64_t *)values);
    return 0;
  }
  double *normal = NULL;
  if (d->options.kind == B2ND_RANDOM_MULTIVARIATE_NORMAL) {
    normal = malloc(k*sizeof(double));
    if (!normal) return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  for (size_t i = 0; i < count; i += k) {
    double *dst = (double *)values+i;
    if (normal) {
      for (size_t l = 0; l < k; l++) normal[l] = random_standard_normal(s);
      for (size_t j = 0; j < k; j++) {
        double value = 0;
        for (size_t l = 0; l < k; l++) value += table[j*k+l]*normal[l];
        dst[j] = value + weights[j];
      }
    } else if (d->options.kind == B2ND_RANDOM_MULTINOMIAL) {
      memset(dst, 0, k*sizeof(int64_t));
      random_multinomial(s, d->counts[0], (int64_t *)values+i, weights, k, &binomial);
    } else if (table) {
      /* Small concentrations need stick breaking to avoid all-zero gamma draws. */
      double remaining = table[0] > 0;
      for (size_t j = 0; j+1 < k; j++) {
        double v = !weights[j] ? 0 : !table[j+1] ? 1 : random_beta(s, weights[j], table[j+1]);
        dst[j] = remaining*v;
        remaining *= 1-v;
      }
      dst[k-1] = remaining;
    } else {
      double sum = 0;
      for (size_t j = 0; j < k; j++) {
        dst[j] = random_standard_gamma(s, weights[j]);
        sum += dst[j];
      }
      double inverse = 1/sum;
      for (size_t j = 0; j < k; j++) dst[j] *= inverse;
    }
  }
  free(normal);
  return 0;
}

static void narrow_integers(pcg64_stream *s, const b2nd_random_options *o, uint8_t *dst,
                            size_t count, int width, bool boolean) {
  unsigned bits = boolean ? 1 : (unsigned)width*8;
  uint32_t mask = (1u << bits)-1, bound = (uint32_t)o->range + 1;
  uint32_t threshold = (mask-(uint32_t)o->range) % bound;
  uint32_t buffer = 0, left = 0;
  for (size_t i = 0; i < count; i++) {
    uint32_t value = (uint32_t)o->offset;
    if (bound > 1) {
      uint32_t product;
      do {
        if (!left) { buffer = sample_uint32(s); left = 32; }
        product = (buffer & mask) * bound;
        buffer >>= bits;
        left -= bits;
      } while ((product & mask) < threshold);
      value += product >> bits;
    }
    if (width == 1) dst[i] = (uint8_t)value;
    else ((uint16_t *)dst)[i] = (uint16_t)value;
  }
}

SAMPLE_NOINLINE void draw_scalar(const b2nd_distribution *d, const double *table, pcg64_stream *s,
                        uint8_t *values, size_t count, size_t width) {
  const b2nd_random_kind kind = d->options.kind;
  double a = d->options.location, b = d->options.scale, c = d->third;
  const int64_t *n = d->counts;
  binomial_t binomial = {0};
  double *f = (double *)values;
  int64_t *z = (int64_t *)values;
  for (size_t i = 0; i < count; i++) {
    switch (kind) {
      case B2ND_RANDOM_BETA: f[i] = random_beta(s,a,b); break;
      case B2ND_RANDOM_BINOMIAL: z[i] = random_binomial(s,b,n[0],&binomial); break;
      case B2ND_RANDOM_CHISQUARE: f[i] = random_chisquare(s,a); break;
      case B2ND_RANDOM_EXPONENTIAL: f[i] = random_exponential(s,a); break;
      case B2ND_RANDOM_F: f[i] = random_f(s,a,b); break;
      case B2ND_RANDOM_GAMMA: f[i] = random_gamma(s,a,b); break;
      case B2ND_RANDOM_GEOMETRIC: z[i] = random_geometric(s,a); break;
      case B2ND_RANDOM_GUMBEL: f[i] = random_gumbel(s,a,b); break;
      case B2ND_RANDOM_HYPERGEOMETRIC: z[i] = random_hypergeometric(s,n[0],n[1],n[2]); break;
      case B2ND_RANDOM_LAPLACE: f[i] = random_laplace(s,a,b); break;
      case B2ND_RANDOM_LOGISTIC: f[i] = random_logistic(s,a,b); break;
      case B2ND_RANDOM_LOGNORMAL: f[i] = random_lognormal(s,a,b); break;
      case B2ND_RANDOM_LOGSERIES: z[i] = random_logseries(s,a); break;
      case B2ND_RANDOM_NEGATIVE_BINOMIAL: z[i] = random_negative_binomial(s,a,b); break;
      case B2ND_RANDOM_NONCENTRAL_CHISQUARE: f[i] = random_noncentral_chisquare(s,a,b); break;
      case B2ND_RANDOM_NONCENTRAL_F: f[i] = random_noncentral_f(s,a,b,c); break;
      case B2ND_RANDOM_PARETO: f[i] = random_pareto(s,a); break;
      case B2ND_RANDOM_POISSON: z[i] = random_poisson(s,a); break;
      case B2ND_RANDOM_POWER: f[i] = random_power(s,a); break;
      case B2ND_RANDOM_RAYLEIGH: f[i] = random_rayleigh(s,a); break;
      case B2ND_RANDOM_STANDARD_CAUCHY: f[i] = random_standard_cauchy(s); break;
      case B2ND_RANDOM_STANDARD_EXPONENTIAL:
        if (width == 4) ((float *)values)[i] = random_standard_exponential_f(s);
        else f[i] = random_standard_exponential(s);
        break;
      case B2ND_RANDOM_STANDARD_EXPONENTIAL_INV:
        if (width == 4) ((float *)values)[i] = (float)-log1p(-sample_float(s));
        else f[i] = -log1p(-sample_double(s));
        break;
      case B2ND_RANDOM_STANDARD_GAMMA:
        if (width == 4) ((float *)values)[i] = random_standard_gamma_f(s,(float)a);
        else f[i] = random_standard_gamma(s,a);
        break;
      case B2ND_RANDOM_STANDARD_T: f[i] = random_standard_t(s,a); break;
      case B2ND_RANDOM_TRIANGULAR: f[i] = random_triangular(s,a,b,c); break;
      case B2ND_RANDOM_VONMISES: f[i] = random_vonmises(s,a,b); break;
      case B2ND_RANDOM_WALD: f[i] = random_wald(s,a,b); break;
      case B2ND_RANDOM_WEIBULL: f[i] = random_weibull(s,a); break;
      case B2ND_RANDOM_ZIPF: z[i] = random_zipf(s,a); break;
      case B2ND_RANDOM_CHOICE: {
        size_t index = 0;
        if (table) {
          size_t high = d->k;
          double u = sample_double(s);
          while (index < high) {
            size_t mid = index + (high-index)/2;
            if (u < table[mid]) high = mid;
            else index = mid + 1;
          }
        } else index = (size_t)sample_bounded(s, 0, d->k-1);
        if (d->data) memcpy(values+i*width, (const uint8_t *)d->data+index*width, width);
        else z[i] = (int64_t)index;
        break;
      }
      default: assert(false);
    }
  }
}


typedef struct {
  blosc2_context *compressor;
  uint8_t *values, *encoded;
  uint64_t initial[4];
  const b2nd_distribution *dist;
  const double *table;
  bool boolean;
  size_t valid;
  const b2nd_array_t *array;
  int64_t extent[B2ND_MAX_DIM];
  int width;
  int32_t bytes, cbytes;
} sample_job;

SAMPLE_NOINLINE void draw_simple(const uint64_t *seed, b2nd_random_options options,
                                 uint8_t *values, size_t valid, int width) {
  pcg64_stream stream = {{seed[0], seed[1]}, {seed[2], seed[3]}, 0, false, options.fused};
  if (options.kind == B2ND_RANDOM_INTEGERS) {
    for (size_t i = 0; i < valid; ++i) {
      uint64_t value = sample_bounded(&stream, options.offset, options.range);
      if (width == 4) ((uint32_t *)values)[i] = (uint32_t)value;
      else ((uint64_t *)values)[i] = value;
    }
  } else if (width == 4) {
    for (size_t i = 0; i < valid; ++i) ((float *)values)[i] = random_standard_normal_f(&stream);
  } else if (options.kind == B2ND_RANDOM_STANDARD_NORMAL) {
    for (size_t i = 0; i < valid; ++i) ((double *)values)[i] = random_standard_normal(&stream);
  } else {
    const bool uniform = options.kind == B2ND_RANDOM_UNIFORM, fused = options.fused;
    const double scale = options.scale, location = options.location;
    for (size_t i = 0; i < valid; ++i) {
      double z = uniform ? sample_double(&stream) : random_standard_normal(&stream);
      ((double *)values)[i] = fused ? fma(scale, z, location) : location + scale*z;
    }
  }
}

static void sample_chunk(void *opaque) {
  sample_job *job = opaque;
  const uint64_t *seed = job->initial;
  pcg64_stream stream = {{seed[0], seed[1]}, {seed[2], seed[3]}, 0, false, job->dist->options.fused};
  const b2nd_random_options options = job->dist->options;
  const size_t valid = job->valid;
  const int width = job->width;
  const b2nd_array_t *a = job->array;
  bool pack = job->compressor && a->ndim > 1;
  /* Reuse the encoded buffer for logical samples before packing/compression. */
  uint8_t *values = pack ? job->encoded : job->values;
  size_t valid_bytes = valid * (size_t)width;
  if (!pack) memset(values + valid_bytes, 0, (size_t)job->bytes - valid_bytes);
  if (options.kind >= B2ND_RANDOM_NORMAL && options.kind < B2ND_RANDOM_CHOICE &&
      (isnan(options.location) || isnan(options.scale) || isnan(job->dist->third))) {
    if (width == 4) for (size_t i = 0; i < valid; i++) ((float *)values)[i] = NAN;
    else for (size_t i = 0; i < valid; i++) ((double *)values)[i] = NAN;
  } else if (options.kind >= B2ND_RANDOM_DIRICHLET) {
    int rc = draw_vectors(job->dist, job->table, &stream, values, valid);
    if (rc < 0) { job->cbytes = rc; return; }
  } else if (options.kind > B2ND_RANDOM_STANDARD_NORMAL) {
    draw_scalar(job->dist, job->table, &stream, values, valid, (size_t)width);
  } else if (options.kind == B2ND_RANDOM_INTEGERS && width < 4) {
    narrow_integers(&stream, &options, values, valid, width, job->boolean);
  } else if (options.kind == B2ND_RANDOM_UNIT_UNIFORM) {
    pcg64_fill(values, width, 0, valid, seed);
  } else {
    draw_simple(seed, options, values, valid, width);
  }
  if (!job->compressor) { job->cbytes = 1; return; }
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

static int generate(b2nd_array_t *out, const uint64_t *states, size_t count,
                    b2nd_random_seed *seed, const b2nd_distribution *dist) {
  if (!out || !out->sc || !dist || out->ndim < 0 || out->ndim > B2ND_MAX_DIM ||
      out->nitems < 0 || !out->dtype || out->dtype_format != DTYPE_NUMPY_FORMAT ||
      !out->sc->cctx || count != (uint64_t)out->sc->nchunks ||
      (!seed && count && (!states || count > SIZE_MAX / (4*sizeof(*states)))))
    return BLOSC2_ERROR_INVALID_PARAM;
  const b2nd_random_options *options = &dist->options;
  const char *dtype = out->dtype;
  const uint16_t one = 1;
  char endian = *(const uint8_t *)&one ? '<' : '>';
  if (*dtype == '=' || *dtype == endian || *dtype == '|') ++dtype;
  int width = out->sc->typesize;
  if (width <= 0 || !valid_distribution(dist, *dtype, (size_t)width)) return BLOSC2_ERROR_INVALID_PARAM;
  if (!(options->kind == B2ND_RANDOM_CHOICE && dist->data) &&
      (strlen(dtype) != 2 || dtype[1]-'0' != width)) return BLOSC2_ERROR_INVALID_PARAM;
  if (options->kind >= B2ND_RANDOM_DIRICHLET &&
      (!out->ndim || (uint64_t)out->shape[out->ndim-1] != dist->k ||
       (uint64_t)out->chunkshape[out->ndim-1] != dist->k)) return BLOSC2_ERROR_INVALID_PARAM;
  if (!seed) for (size_t i = 0; i < count; ++i) {
    if (!(states[4*i+2] & 1)) return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (!count) {
    if (out->nitems) return BLOSC2_ERROR_INVALID_PARAM;
    if (seed) {
      seed_pool empty;
      int rc = seed_begin(seed, &empty, true);
      if (rc < 0) return rc;
      free(empty.pool);
    }
    return 0;
  }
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
  seed_pool call = {0};
  int rc = seed ? seed_begin(seed, &call, true) : 0;
  if (rc < 0) return rc;
  sample_job jobs[32] = {0};
  double *table = NULL;
  size_t workers = 0;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  if (out->ndim && options->kind == B2ND_RANDOM_UNIT_UNIFORM &&
      pcg64_prefilter_params(out, chunk_items, &cp)) {
    rc = pcg64_write_prefilter(out, states, seed ? &call : NULL, count, cp);
    if (rc <= 0) goto done;
  }
  rc = prepare_vector(dist, &table);
  if (rc < 0) goto done;
  if (blosc2_ctx_get_cparams(out->sc->cctx, &cp) < 0) {
    rc = BLOSC2_ERROR_INVALID_PARAM;
    goto done;
  }
  const blosc2_frame_s *frame = (const blosc2_frame_s *)out->sc->frame;
  size_t scratch = 2*(size_t)out->sc->chunksize + BLOSC2_MAX_OVERHEAD;
  bool staged = !out->ndim || scratch > 64*1024*1024 || cp.prefilter || cp.use_dict || cp.compcode2 ||
      cp.compcode >= BLOSC_LAST_CODEC || cp.tuner_id != BLOSC_STUNE || cp.instr_codec ||
      cp.typesize != width || cp.nthreads < 1 || (frame && (frame->locking || frame->schunk != out->sc));
  for (size_t i = 0; i < BLOSC2_MAX_FILTERS; ++i) staged |= !b2nd_compute_filter(cp.filters[i]);
  /* Registered storage callbacks and large chunks use one synchronous slice. */
  workers = staged ? 1 : (64*1024*1024) / scratch;
  if (workers > 32) workers = 32;
  if (!staged && workers > (size_t)cp.nthreads) workers = (size_t)cp.nthreads;
  if (workers > count) workers = count;
  cp.nthreads = 1;
  cp.blocksize = (int32_t)(out->blocknitems * width);
  for (size_t j = 0; j < workers; ++j) {
    jobs[j].bytes = out->sc->chunksize;
    jobs[j].width = width;
    jobs[j].boolean = *dtype == 'b';
    jobs[j].dist = dist;
    jobs[j].table = table;
    jobs[j].array = out;
    jobs[j].values = malloc((size_t)jobs[j].bytes);
    if (!jobs[j].values) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
    if (staged) break;
    jobs[j].encoded = malloc((size_t)jobs[j].bytes + BLOSC2_MAX_OVERHEAD);
    jobs[j].compressor = blosc2_create_cctx(cp);
    if (!jobs[j].encoded || !jobs[j].compressor) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
    if (jobs[j].compressor->nthreads != cp.nthreads || jobs[j].compressor->blocksize != cp.blocksize ||
        jobs[j].compressor->typesize != width) {
      if (j) { rc = BLOSC2_ERROR_INVALID_PARAM; goto done; }
      blosc2_free_ctx(jobs[j].compressor);
      jobs[j].compressor = NULL;
      staged = true;
      workers = 1;
    }
  }
  int64_t starts[B2ND_MAX_DIM], stops[B2ND_MAX_DIM];
  for (size_t base = 0; base < count;) {
    size_t n = count - base < workers ? count - base : workers;
    for (size_t j = 0; j < n; ++j) {
      if (seed) seed_stream(&call, base+j, true, jobs[j].initial);
      else memcpy(jobs[j].initial, states+4*(base+j), sizeof(jobs[j].initial));
      size_t index = base + j;
      jobs[j].valid = 1;
      for (int d = out->ndim; d-- > 0;) {
        int64_t start = (int64_t)(index % (uint64_t)grid[d]) * out->chunkshape[d];
        index /= (size_t)grid[d];
        int64_t left = out->shape[d] - start;
        jobs[j].extent[d] = left < out->chunkshape[d] ? left : out->chunkshape[d];
        jobs[j].valid *= (size_t)jobs[j].extent[d];
        if (staged) { starts[d] = start; stops[d] = start + jobs[j].extent[d]; }
      }
    }
    if (staged) {
      sample_chunk(jobs);
      if (jobs->cbytes < 0) { rc = jobs->cbytes; goto done; }
      rc = b2nd_set_slice_cbuffer(jobs->values, jobs->extent, (int64_t)jobs->valid * width,
                                  starts, stops, out);
      if (rc < 0) goto done;
      base++;
      continue;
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
  free(call.pool);
  free(table);
  for (size_t j = 0; j < workers; ++j) {
    if (jobs[j].compressor) blosc2_free_ctx(jobs[j].compressor);
    free(jobs[j].values);
    free(jobs[j].encoded);
  }
  return rc;
}


int b2nd_random_generate(b2nd_array_t *out, b2nd_random_seed *seed, const b2nd_distribution *dist) {
  if (!seed || !out || !out->sc || (uint64_t)out->sc->nchunks > SIZE_MAX)
    return BLOSC2_ERROR_INVALID_PARAM;
  return generate(out, NULL, (size_t)out->sc->nchunks, seed, dist);
}

int b2nd_random_sample(b2nd_array_t *out, const uint64_t *states, size_t count,
                       const b2nd_random_options *options) {
  if (!options || options->kind > B2ND_RANDOM_STANDARD_NORMAL) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_distribution dist = {.options = *options};
  return generate(out, states, count, NULL, &dist);
}

int b2nd_random_pcg64(b2nd_array_t *out, const uint64_t *states, size_t count) {
  b2nd_random_options options = {sizeof(options), B2ND_RANDOM_UNIT_UNIFORM, 0, 1, 0, 0, false};
  return b2nd_random_sample(out, states, count, &options);
}
