/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd_exec.h"
#include "miniexpr_kernel.h"
#include "b2nd-private.h"
#include "blosc-parallel.h"
#include "blosc-private.h"
#include "context.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

static int native_width(const b2nd_array_t *array, char kind) {
  if (!array || !array->sc || !array->dtype || array->dtype_format != DTYPE_NUMPY_FORMAT ||
      array->ndim != 1 || array->shape[0] != array->nitems || array->nitems < 0 ||
      (uint64_t)array->nitems > SIZE_MAX) return 0;
  const uint16_t one = 1;
  const char *dtype = array->dtype;
  char endian = *(const uint8_t *)&one ? '<' : '>';
  if (*dtype == '=' || *dtype == endian || (*dtype == '|' && array->sc->typesize == 1)) ++dtype;
  if (dtype[0] != kind || strlen(dtype) != 2 || dtype[1] - '0' != array->sc->typesize) return 0;
  return array->sc->typesize;
}

static bool nonnan(const uint8_t *value, int width) {
  if (width == 4) {
    uint32_t bits;
    memcpy(&bits, value, sizeof(bits));
    return (bits & UINT32_C(0x7fffffff)) <= UINT32_C(0x7f800000);
  }
  uint64_t bits;
  memcpy(&bits, value, sizeof(bits));
  return (bits & UINT64_C(0x7fffffffffffffff)) <= UINT64_C(0x7ff0000000000000);
}

typedef struct {
  b2nd_field_reader_t *keys, *values;
  uint8_t *buffer;
  size_t start, count;
  int width, status;
} group_read_job;

static void group_read(void *opaque) {
  group_read_job *job = opaque;
  job->status = b2nd_field_reader_read_contiguous(job->keys, job->start, job->count,
                                                 job->buffer, job->count * job->width);
  if (job->status >= 0)
    job->status = b2nd_field_reader_read_contiguous(job->values, job->start, job->count,
        job->buffer + 65536 * job->width, job->count * 8);
}

static void group_numeric_span(const uint8_t *keys, const uint8_t *values, size_t count,
                                int width, bool skip_nan, uint64_t *histogram,
                                double *sums, uint8_t *present) {
  for (size_t i = 0; i < count; ++i) {
    uint16_t key;
    if (width == 1) key = keys[i];
    else memcpy(&key, keys + i * sizeof(key), sizeof(key));
    present[key] = 1;
    if (skip_nan && !nonnan(values + i*8, 8)) continue;
    double value;
    memcpy(&value, values + i*8, sizeof(value));
    histogram[key]++;
    sums[key] += value;
  }
}

static int group_reduce(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, uint16_t *groups,
                         int64_t *counts, double *results, int operation, bool skip_nan,
                         size_t capacity, size_t *ngroups, size_t decode_budget, uint8_t *valid) {
  if (!ngroups) return BLOSC2_ERROR_INVALID_PARAM;
  *ngroups = 0;
  int width = native_width(keys, 'u'), value_width = native_width(values, 'f');
  if ((width != 1 && width != 2) ||
      (values && ((value_width != 4 && value_width != 8) || values->nitems != keys->nitems)) ||
      (live && (native_width(live, 'b') != 1 || live->nitems != keys->nitems)) ||
      (operation && (!values || value_width != 8))) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  size_t size = (size_t)keys->nitems, bins = (size_t)1 << (width * 8);
  size_t slots = size < bins ? size : bins;
  if (capacity < slots || (slots && (!(operation ? (void *)results : (void *)counts) || !groups)))
    return BLOSC2_ERROR_INVALID_PARAM;
  if (!size) return 0;
  size_t key_cache = (size_t)keys->sc->chunksize;
  size_t value_cache = values ? (size_t)values->sc->chunksize : 0;
  size_t live_cache = live ? (size_t)live->sc->chunksize : 0;
  if (key_cache > decode_budget || value_cache > decode_budget - key_cache ||
      live_cache > decode_budget - key_cache - value_cache) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_field_reader_t *key_reader = NULL, *value_reader = NULL, *live_reader = NULL;
  int rc = b2nd_field_reader_open(keys, 0, (size_t)width, key_cache, &key_reader);
  if (rc < 0) return rc;
  uint64_t *histogram = NULL;
  double *sums = NULL;
  uint8_t *present = NULL;
  group_read_job jobs[8] = {0};
  size_t workers = 1;
  blosc2_pthread_mutex_t fetch_locks[2];
  bool fetch_lock_live[2] = {false, false};
  if (values) {
    rc = b2nd_field_reader_open(values, 0, (size_t)value_width, value_cache, &value_reader);
    if (rc < 0) goto done;
  }
  if (live) {
    rc = b2nd_field_reader_open(live, 0, 1, live_cache, &live_reader);
    if (rc < 0) goto done;
  }
  histogram = calloc(bins, sizeof(*histogram));
  if (!histogram) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
  if (operation) {
    sums = calloc(bins, sizeof(*sums));
    present = calloc(bins, sizeof(*present));
    if (!sums || !present) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
  }
  size_t used = operation ? bins : 0;
  blosc2_dparams key_dp, value_dp;
  if (operation && !live && size > 65536 && key_cache <= 1024*1024 && value_cache <= 1024*1024 &&
      b2nd_parallel_fields(keys->sc) && b2nd_parallel_fields(values->sc) &&
      blosc2_ctx_get_dparams(keys->sc->dctx, &key_dp) == 0 && !key_dp.postfilter &&
      blosc2_ctx_get_dparams(values->sc->dctx, &value_dp) == 0 && !value_dp.postfilter) {
    size_t limit = key_dp.nthreads < value_dp.nthreads ? key_dp.nthreads : value_dp.nthreads;
    workers = limit < 8 ? limit : 8;
    size_t tiles = 1 + (size - 1) / 65536;
    if (workers > tiles) workers = tiles;
    if (workers > decode_budget / (key_cache + value_cache))
      workers = decode_budget / (key_cache + value_cache);
    if (!workers) workers = 1;
  }
  if (workers > 1) {
    for (size_t i = 0; i < 2; ++i) {
      if (blosc2_pthread_mutex_init(&fetch_locks[i], NULL)) { rc = BLOSC2_ERROR_FAILURE; goto done; }
      fetch_lock_live[i] = true;
    }
    for (size_t i = 0; i < workers; ++i) {
      jobs[i].width = width;
      jobs[i].buffer = malloc(65536 * ((size_t)width + 8));
      if (!jobs[i].buffer) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
      if (!i) { jobs[i].keys = key_reader; jobs[i].values = value_reader; }
      else {
        rc = b2nd_field_reader_open(keys, 0, (size_t)width, key_cache, &jobs[i].keys);
        if (rc < 0) goto done;
        rc = b2nd_field_reader_open(values, 0, 8, value_cache, &jobs[i].values);
        if (rc < 0) goto done;
      }
      b2nd_field_reader_set_fetch_lock(jobs[i].keys, &fetch_locks[0]);
      b2nd_field_reader_set_fetch_lock(jobs[i].values, &fetch_locks[1]);
    }
    for (size_t start = 0; start < size;) {
      /* Balance the last jobs in whole value chunks so readers avoid duplicate decodes. */
      size_t chunk = (size_t)values->chunkshape[0];
      size_t tile = (1 + (size - start - 1) / chunk / workers) * chunk;
      if (tile > 65536) tile = 65536;
      size_t n = 0;
      for (; n < workers && start < size; ++n) {
        jobs[n].start = start;
        jobs[n].count = size - start < tile ? size - start : tile;
        start += jobs[n].count;
      }
      rc = blosc2_run_parallel((int16_t)n, group_read, sizeof(*jobs), jobs);
      if (rc < 0) goto done;
      /* Fold tiles in row order, independently of their decode completion order. */
      for (size_t i = 0; i < n; ++i) {
        if (jobs[i].status < 0) { rc = jobs[i].status; goto done; }
        group_numeric_span(jobs[i].buffer, jobs[i].buffer + 65536*width, jobs[i].count,
                            width, skip_nan, histogram, sums, present);
      }
    }
    goto emit;
  }
  for (size_t start = 0; start < size;) {
    uint8_t key_tile[1024 * 2], value_tile[1024 * 8], live_tile[1024];
    size_t n = size - start > 1024 ? 1024 : size - start;
    if (live) {
      rc = b2nd_field_reader_read_contiguous(live_reader, start, n, live_tile, n);
      if (rc < 0) goto done;
      size_t first = 0;
      while (first < n && !live_tile[first]) ++first;
      if (first == n) { start += n; continue; }
    }
    rc = b2nd_field_reader_read_contiguous(key_reader, start, n, key_tile, n * width);
    if (rc < 0) goto done;
    if (values) {
      rc = b2nd_field_reader_read_contiguous(value_reader, start, n, value_tile, n * value_width);
      if (rc < 0) goto done;
    }
    if (operation && !live) {
      group_numeric_span(key_tile, value_tile, n, width, skip_nan, histogram, sums, present);
      start += n;
      continue;
    }
    for (size_t i = 0; i < n; ++i) {
      if (live && !live_tile[i]) continue;
      uint16_t key;
      if (width == 1) key = key_tile[i];
      else memcpy(&key, key_tile + i * sizeof(key), sizeof(key));
      if (!values) histogram[key]++;
      else {
        /* A present group starts at one, even when its first value is null. */
        if (operation) present[key] = 1;
        else if (!histogram[key]) histogram[key] = 1;
        if (!skip_nan || nonnan(value_tile + i * value_width, value_width)) {
          histogram[key]++;
          if (operation) {
            double value;
            memcpy(&value, value_tile + i * value_width, sizeof(value));
            sums[key] += value;
          }
        }
      }
      if (!operation && (size_t)key >= used) used = (size_t)key + 1;
    }
    start += n;
  }
emit:
  for (size_t key = 0; key < used; ++key) {
    if (!(operation ? present[key] : histogram[key])) continue;
    groups[*ngroups] = (uint16_t)key;
    uint64_t count = histogram[key] - (values != NULL && !operation);
    if (valid) valid[*ngroups] = count != 0;
    if (operation) results[*ngroups] = !count ? NAN : operation == 2 ? sums[key] / (double)count : sums[key];
    else counts[*ngroups] = (int64_t)count;
    (*ngroups)++;
  }
done:
  for (size_t i = 0; i < workers; ++i) {
    free(jobs[i].buffer);
    if (i) { b2nd_field_reader_free(jobs[i].keys); b2nd_field_reader_free(jobs[i].values); }
  }
  free(histogram);
  free(sums);
  free(present);
  b2nd_field_reader_free(live_reader);
  b2nd_field_reader_free(value_reader);
  b2nd_field_reader_free(key_reader);
  for (size_t i = 0; i < 2; ++i) if (fetch_lock_live[i]) blosc2_pthread_mutex_destroy(&fetch_locks[i]);
  return rc;
}

int b2nd_group_counts(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, uint16_t *groups,
                      int64_t *counts, size_t capacity, size_t *ngroups, size_t decode_budget) {
  return group_reduce(keys, values, live, groups, counts, NULL, 0, true, capacity, ngroups, decode_budget, NULL);
}

int b2nd_group_sum_mean(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, bool mean, bool skip_nan,
                        uint16_t *groups, double *results, size_t capacity,
                        size_t *ngroups, size_t decode_budget) {
  return group_reduce(keys, values, live, groups, NULL, results, mean ? 2 : 1, skip_nan,
                        capacity, ngroups, decode_budget, NULL);
}

#include "b2nd-f16.h"

typedef struct {
  const b2nd_group_column *spec;
  b2nd_span_reader_t data, valid, offsets;
  const uint8_t *values, *mask, *bytes;
  const int64_t *starts;
  size_t rows;
} group_column;

typedef struct {
  const uint8_t *ptr;
  size_t size;
  bool null, nan;
} group_item;

typedef struct {
  uint8_t *data;
  size_t size, capacity;
} group_list;

typedef struct {
  uint8_t *data;
  size_t width, *counts, shared;
  int64_t *positions;
  bool lists, track_index;
} group_state;

typedef struct { uint64_t hash; size_t id; } group_slot;
typedef struct {
  const b2nd_group_request *q;
  group_column *columns;
  group_state *states;
  group_item *row;
  group_slot *slots;
  size_t groups, capacity;
} group_table;

#define GROUP_TRY(call) do { int rc_ = (call); if (rc_ < 0) return rc_; } while (0)
#define GROUP_CHECK(cond) do { if (!(cond)) return BLOSC2_ERROR_INVALID_PARAM; } while (0)

static int reserve_group(void **p, size_t old, size_t n, size_t width) {
  GROUP_CHECK(width && n >= old && n <= SIZE_MAX / width);
  if (!n) return 0;
  void *next = realloc(*p, n * width);
  if (!next) return BLOSC2_ERROR_MEMORY_ALLOC;
  *p = next;
  memset((uint8_t *)next + old * width, 0, (n - old) * width);
  return 0;
}

static int group_bind(group_column *c, const b2nd_group_column *s, bool key, size_t *budget) {
  c->spec = s;
  size_t w = s->width;
  bool integer = s->kind == 'u' || s->kind == 'i';
  GROUP_CHECK((integer && (w == 1 || w == 2 || w == 4 || w == 8)) ||
              (s->kind == 'b' && w == 1) || ((s->kind == 'M' || s->kind == 'm') && w == 8) ||
              (s->kind == 'f' && (w == 2 || w == 4 || w == 8 || w == sizeof(long double))) ||
              (s->kind == 'c' && (w == 8 || w == 16 || w == 2 * sizeof(long double))) ||
              (s->kind == 'S' && w) || (s->kind == 'U' && w && w % 4 == 0) ||
              (s->kind == 'T' && w == 1 && s->offsets.count && !s->swap) ||
              (s->kind == 'O' && w && s->compare && s->values.data && !s->sentinel));
  if (s->labels)
    GROUP_CHECK(integer && key && s->label_width && s->label_width % 4 == 0 &&
                s->nlabels <= SIZE_MAX / s->label_width);
  c->rows = s->values.count;
  if (s->kind == 'T') {
    GROUP_TRY(b2nd_open_span(&c->offsets, &s->offsets, 8, budget));
    c->rows = s->offsets.count - 1;
  }
  if (b2nd_span_bound(&s->valid)) GROUP_TRY(b2nd_open_span(&c->valid, &s->valid, 1, budget));
  return b2nd_open_span(&c->data, &s->values, w, budget);
}

static size_t available_rows(size_t size, size_t start, size_t n) {
  return start >= size ? 0 : n < size - start ? n : size - start;
}

static int group_offsets(group_column *c, size_t start, size_t *n) {
  size_t count = available_rows(c->rows, start, *n);
  if (!count) return 0;
  const uint8_t *p;
  GROUP_TRY(b2nd_read_span(&c->offsets, start, count + 1, &p));
  GROUP_CHECK((uintptr_t)p % sizeof(int64_t) == 0);
  c->starts = (const int64_t *)p;
  if (c->starts[0] < 0) return BLOSC2_ERROR_DATA;
  for (size_t i = 1; i <= count; ++i) {
    if (c->starts[i] < c->starts[i-1] || (uint64_t)c->starts[i] > c->data.src->count)
      return BLOSC2_ERROR_DATA;
    /* Bound a variable-length tile, allowing a single wider row. */
    if (i > 1 && c->starts[i] - c->starts[0] > 4 * 1024 * 1024) { *n = i - 1; break; }
  }
  return 0;
}

static int read_group_column(group_column *c, size_t start, size_t n) {
  size_t count = available_rows(c->rows, start, n);
  if (!count) return 0;
  if (c->valid.src)
    GROUP_TRY(b2nd_read_span(&c->valid, start, available_rows(c->valid.src->count, start, count), &c->mask));
  if (c->starts)
    return b2nd_read_span(&c->data, (size_t)c->starts[0], (size_t)(c->starts[count] - c->starts[0]), &c->bytes);
  return b2nd_read_span(&c->data, start, count, &c->values);
}

static uint64_t group_uint(const uint8_t *p, size_t width, bool swap) {
  uint64_t x = 0;
  const uint16_t one = 1;
  bool little = (*(const uint8_t *)&one != 0) != swap;
  for (size_t i = 0; i < width; ++i) x = (x << 8) | p[little ? width - 1 - i : i];
  return x;
}

static int64_t group_int(const b2nd_group_column *s, const uint8_t *p) {
  uint64_t x = group_uint(p, s->width, s->swap);
  if (s->kind == 'u' || s->kind == 'b') return (int64_t)x;
  uint64_t sign = UINT64_C(1) << (s->width * 8 - 1);
  return (int64_t)((x ^ sign) - sign);
}

static long double group_real(const uint8_t *p, size_t w, bool swap) {
  if (w == 2) return b2nd_widen_half((uint16_t)group_uint(p, 2, swap));
  uint8_t rev[sizeof(long double)] = {0};
  if (swap) {
    for (size_t i = 0; i < w; ++i) rev[i] = p[w - i - 1];
    p = rev;
  }
  if (w == 4) { float x; memcpy(&x, p, 4); return x; }
  if (w == 8) { double x; memcpy(&x, p, 8); return x; }
  long double x;
  memcpy(&x, p, sizeof(x));
  return x;
}

static int group_text_cmp(const uint8_t *x, const uint8_t *y, size_t n, bool swap) {
  for (size_t i = 0; i < n; i += 4) {
    uint64_t a = group_uint(x + i, 4, swap), b = group_uint(y + i, 4, swap);
    if (a != b) return a < b ? -1 : 1;
  }
  return 0;
}

static int compare_items(const b2nd_group_column *s, group_item a, group_item b, bool order, int *out) {
  if (a.null || b.null) *out = b.null - a.null;
  else if (s->kind == 'O') return s->compare(a.ptr, b.ptr, order, NULL, out);
  else if (s->kind == 'f' || s->kind == 'c') {
    size_t width = s->kind == 'c' ? s->width/2 : s->width;
    *out = 0;
    for (size_t k = 0; k < s->width && !*out; k += width) {
      long double x = group_real(a.ptr + k, width, s->swap), y = group_real(b.ptr + k, width, s->swap);
      *out = isnan(x) || isnan(y) ? !!isnan(x) - !!isnan(y) : (x > y) - (x < y);
    }
  } else if (!order || s->kind == 'T' || s->kind == 'S') {
    *out = memcmp(a.ptr, b.ptr, a.size < b.size ? a.size : b.size);
    if (!*out) *out = (a.size > b.size) - (a.size < b.size);
  } else if (s->kind == 'U') *out = group_text_cmp(a.ptr, b.ptr, a.size, s->swap);
  else if (s->labels) {
    size_t x = (size_t)group_int(s, a.ptr), y = (size_t)group_int(s, b.ptr);
    GROUP_CHECK(x < s->nlabels && y < s->nlabels);
    const uint8_t *labels = s->labels;
    *out = group_text_cmp(labels + x * s->label_width, labels + y * s->label_width, s->label_width, false);
  } else if (s->kind == 'u') {
    uint64_t x = group_uint(a.ptr, a.size, s->swap), y = group_uint(b.ptr, b.size, s->swap);
    *out = (x > y) - (x < y);
  } else {
    int64_t x = group_int(s, a.ptr), y = group_int(s, b.ptr);
    *out = (x > y) - (x < y);
  }
  return 0;
}

static uint64_t mix_key(uint64_t x) {
  x ^= x >> 30; x *= UINT64_C(0xbf58476d1ce4e5b9);
  x ^= x >> 27; x *= UINT64_C(0x94d049bb133111eb);
  return x ^ (x >> 31);
}

static int group_value(const group_column *c, size_t start, size_t i, group_item *item,
                       uint64_t *hash, bool *missing) {
  if (start + i >= c->rows || (c->valid.src && start + i >= c->valid.src->count))
    return BLOSC2_ERROR_DATA;
  const b2nd_group_column *s = c->spec;
  if (c->starts) {
    item->ptr = c->bytes + (c->starts[i] - c->starts[0]);
    item->size = (size_t)(c->starts[i+1] - c->starts[i]);
  } else {
    item->ptr = c->values + i * s->width;
    item->size = s->width;
  }
  item->null = c->mask && !c->mask[i];
  item->nan = false;
  uint64_t h = 0;
  if (!item->null) {
    if (s->kind == 'O') {
      int nan = 0;
      GROUP_TRY(s->compare(item->ptr, NULL, false, &h, &nan));
      item->nan = nan != 0;
    } else if (s->kind == 'f' || s->kind == 'c') {
      size_t width = s->kind == 'c' ? s->width/2 : s->width;
      for (size_t k = 0; k < s->width; k += width) {
        long double x = group_real(item->ptr + k, width, s->swap);
        item->nan |= isnan(x);
        if (hash) {
          double d = isnan(x) ? NAN : x == 0 ? 0.0 : (double)x;
          uint64_t bits;
          memcpy(&bits, &d, 8);
          h = h * 31 + bits;
        }
      }
    } else if (hash) {
      size_t k = 0;
      for (; item->size - k >= 8; k += 8) {
        uint64_t word;
        memcpy(&word, item->ptr + k, 8);
        h = h * UINT64_C(0x9e3779b97f4a7c15) + word;
      }
      for (; k < item->size; ++k) h = h * 257 + item->ptr[k];
    }
  }
  if (hash && c->valid.src && s->skip_nan && item->nan) item->null = true;
  *missing = item->null || (s->skip_nan && item->nan);
  if (!*missing && s->sentinel) {
    group_item sentinel = {s->sentinel, s->kind == 'T' ? s->sentinel_size : s->width, false, false};
    int cmp;
    GROUP_TRY(compare_items(s, *item, sentinel, false, &cmp));
    if (!cmp) {
      *missing = true;
      if (s->labels) item->null = true;
    }
  }
  if (s->labels && !item->null && (uint64_t)group_int(s, item->ptr) >= s->nlabels)
    return BLOSC2_ERROR_DATA;
  if (hash) *hash = mix_key(*hash ^ (item->null ? UINT64_MAX : h));
  return 0;
}

static void close_group_column(group_column *c) {
  b2nd_close_span(&c->data);
  b2nd_close_span(&c->valid);
  b2nd_close_span(&c->offsets);
}

static int compare_utf8_tiles(group_column c[2], size_t start, size_t count, b2nd_text_op_t op, uint8_t *out) {
  size_t end = start + count;
  while (start < end) {
    size_t n = available_rows(end, start, 65536);
    size_t pos[2] = {c[0].rows == 1 ? 0 : start, c[1].rows == 1 ? 0 : start};
    for (int k = 0; k < 2; k++) GROUP_TRY(group_offsets(c+k, pos[k], &n));
    for (int k = 0; k < 2; k++) GROUP_TRY(read_group_column(c+k, pos[k], n));
    for (size_t i = 0; i < n; i++) {
      group_item a, b;
      bool left_null, right_null;
      GROUP_TRY(group_value(c, pos[0], c[0].rows == 1 ? 0 : i, &a, NULL, &left_null));
      GROUP_TRY(group_value(c+1, pos[1], c[1].rows == 1 ? 0 : i, &b, NULL, &right_null));
      *out++ = !left_null && !right_null && b2nd_text_matches(op, 1, a.ptr, a.size, b.ptr, b.size);
    }
    start += n;
  }
  return 0;
}

int b2nd_compare_utf8(const b2nd_group_column inputs[2], size_t start, size_t count,
                      b2nd_text_op_t op, uint8_t *out, size_t capacity) {
  GROUP_CHECK(inputs && (!count || out) && count <= capacity && start <= SIZE_MAX - count &&
              (unsigned)op <= B2ND_TEXT_CONTAINS);
  group_column c[2] = {0};
  size_t budget = SIZE_MAX;
  int rc = 0;
  for (int k = 0; k < 2 && !rc; k++) {
    if (inputs[k].kind != 'T') rc = BLOSC2_ERROR_INVALID_PARAM;
    else rc = group_bind(c+k, inputs+k, true, &budget);
    if (!rc && c[k].rows != 1 && start + count > c[k].rows) rc = BLOSC2_ERROR_INVALID_PARAM;
  }
  if (!rc) rc = compare_utf8_tiles(c, start, count, op, out);
  close_group_column(c);
  close_group_column(c+1);
  return rc;
}

/* Formula inputs use native UTF-32 slots. Decode only the rows of this tile. */
static int unpack_utf8(const uint8_t *s, size_t n, uint32_t *dst, size_t units) {
  while (n) {
    uint32_t u = *s++;
    --n;
    if (u >= 128) {
      if (u < 0xc2 || u >= 0xf5) return BLOSC2_ERROR_DATA;
      size_t rest = u < 0xe0 ? 1 : u < 0xf0 ? 2 : 3;
      if (rest > n) return BLOSC2_ERROR_DATA;
      u &= 0x7f >> (rest + 1);
      for (size_t j = 0; j < rest; ++j) {
        if ((*s & 0xc0) != 0x80) return BLOSC2_ERROR_DATA;
        u = (u << 6) | (*s++ & 63);
      }
      n -= rest;
      if ((rest == 2 && u < 0x800) || (rest == 3 && u < 0x10000) || u > 0x10ffff ||
          (u >= 0xd800 && u <= 0xdfff)) return BLOSC2_ERROR_DATA;
    }
    if (units) { *dst++ = u; --units; }
  }
  return 0;
}

static int unpack_column(group_column *c, size_t tile, uint32_t *dst, size_t *width, bool swap) {
  if (!dst) *width = 0;
  if (!tile || tile > 65536) tile = 65536;
  for (size_t start = 0; start < c->rows;) {
    size_t n = available_rows(c->rows, start, tile);
    GROUP_TRY(group_offsets(c, start, &n));
    bool loaded = false;
    for (size_t i = 0; i < n; ++i) {
      size_t bytes = (size_t)(c->starts[i+1] - c->starts[i]);
      /* Shorter byte strings cannot improve the maximum codepoint count. */
      if (!dst && bytes <= *width) continue;
      if (!loaded) GROUP_TRY(read_group_column(c, start, n));
      loaded = true;
      const uint8_t *p = c->bytes + (c->starts[i] - c->starts[0]);
      if (dst) {
        memset(dst, 0, *width * 4);
        GROUP_TRY(unpack_utf8(p, bytes, dst, *width));
        if (swap)
          for (size_t j = 0; j < *width; ++j) dst[j] = (uint32_t)bswap32_((int32_t)dst[j]);
        dst += *width;
      } else {
        size_t chars = 0;
        for (size_t j = 0; j < bytes; ++j) chars += (p[j] & 0xc0) != 0x80;
        if (chars > *width) *width = chars;
      }
    }
    start += n;
  }
  return 0;
}

int b2nd_unpack_utf8(const b2nd_group_column *input, size_t tile_rows,
                     uint32_t *dst, size_t capacity, size_t *width, bool swap) {
  GROUP_CHECK(input && input->kind == 'T' && width && (!dst || (*width && *width <= SIZE_MAX / 4)));
  group_column c = {0};
  size_t budget = SIZE_MAX;
  int rc = group_bind(&c, input, true, &budget);
  if (!rc && dst && c.rows > capacity / (*width * 4)) rc = BLOSC2_ERROR_INVALID_PARAM;
  if (!rc) rc = unpack_column(&c, tile_rows, dst, width, swap);
  close_group_column(&c);
  return rc;
}

static size_t pack_utf8(uint8_t *dst, const uint32_t *s, size_t units) {
  size_t used = 0;
  while (units && !s[units-1]) --units;
  for (size_t i = 0; i < units; ++i) {
    uint32_t u = s[i];
    if (u < 128) { dst[used++] = (uint8_t)u; continue; }
    if (u >= 0x110000 || (u >= 0xd800 && u <= 0xdfff)) u = 0xfffd;
    unsigned rest = u < 0x800 ? 1 : u < 0x10000 ? 2 : 3;
    dst[used++] = (uint8_t)((0xffu << (7 - rest)) | (u >> (6 * rest)));
    while (rest) dst[used++] = (uint8_t)(0x80 | ((u >> (6 * --rest)) & 63));
  }
  return used;
}

typedef struct {
  group_column *cols;
  me_input_spec *specs;
  me_buffer *inputs;
  me_kernel *kernel;
  size_t width, used, capacity;
  uint8_t *scratch;
  const b2nd_group_column *sentinel;
} utf8_eval;

static me_dtype column_dtype(char kind, size_t width) {
  switch (kind) {
    case 'T': case 'U': return ME_STRING;
    case 'S': return ME_BYTES;
    case 'b': return ME_BOOL;
    case 'i': case 'u':
      return (me_dtype)((kind == 'i' ? ME_INT8 : ME_UINT8) +
                        (width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3));
    case 'f': return width == 8 ? ME_FLOAT64 : width <= 4 ? ME_FLOAT32 : ME_AUTO;
    case 'c': return width == 16 ? ME_COMPLEX128 : width == 8 ? ME_COMPLEX64 : ME_AUTO;
    default: return ME_AUTO;
  }
}

static int utf8_prepare(utf8_eval *s, const b2nd_utf8_eval_t *q, size_t rows, size_t *step) {
  bool changed = !s->kernel;
  size_t per = 0;
  for (size_t j = 0; j < q->ninputs; ++j) {
    group_column *c = s->cols + j;
    size_t width = c->spec->width;
    if (c->starts) {
      size_t widest = 1;
      for (size_t i = 0; i < rows; ++i) {
        size_t bytes = (size_t)(c->starts[i+1] - c->starts[i]);
        if (bytes > widest) widest = bytes;
      }
      GROUP_CHECK(widest <= INT32_MAX / 8);
      width = 4;
      while (width / 4 < widest) width *= 2;
    } else if (c->spec->kind == 'f' && width == 2) width = 4;
    changed |= s->specs[j].itemsize != width;
    s->specs[j].itemsize = width;
    GROUP_CHECK(width <= SIZE_MAX - 7 && width + 7 <= SIZE_MAX - per);
    per += (width + 7) & ~(size_t)7;
  }
  if (changed) {
    me_signature sig = ME_SIGNATURE_INITIALIZER;
    sig.inputs = s->specs;
    sig.ninputs = q->ninputs;
    me_kernel_free(s->kernel);
    s->kernel = NULL;
    me_kernel_info info = ME_KERNEL_INFO_INITIALIZER;
    if (me_prepare_formula(q->expression, &sig, NULL, &s->kernel, NULL) != ME_SUCCESS ||
        me_describe(s->kernel, &info) != ME_SUCCESS || (int)info.output_dtype != (int)q->dtype ||
        !info.output_itemsize) return BLOSC2_ERROR_INVALID_PARAM;
    s->width = info.output_itemsize;
  }
  if (q->dtype == B2ND_DTYPE_STRING) {
    size_t packed = s->sentinel ? s->sentinel->sentinel_size : 0;
    if (packed < s->width) packed = s->width;
    GROUP_CHECK(per <= SIZE_MAX - s->width && packed <= SIZE_MAX - per - s->width);
    per += packed + s->width;
  } else GROUP_CHECK(q->output && q->output_bytes / s->width >= q->rows);
  GROUP_CHECK(per <= SIZE_MAX - 16);
  per += 16;  /* null flag and packed offset, rounded up for alignment */
  size_t budget = q->scratch_bytes ? q->scratch_bytes : 64 * 1024 * 1024;
  *step = budget / per;
  if (!*step) *step = 1;
  if (*step > rows) *step = rows;
  size_t size = per * *step;
  if (size > s->capacity) {
    GROUP_TRY(reserve_group((void **)&s->scratch, s->capacity, size, 1));
    s->capacity = size;
  }
  return 0;
}

static int utf8_write(utf8_eval *s, const b2nd_utf8_eval_t *q, size_t start, size_t n,
                      const uint8_t *nulls, uint8_t *raw, int64_t *offsets) {
  uint8_t *packed = raw + n * s->width;
  size_t bytes = 0;
  for (size_t i = 0; i < n; ++i) {
    if (nulls[i] && s->sentinel) {
      size_t len = s->sentinel->sentinel_size;
      memcpy(packed + bytes, s->sentinel->sentinel, len);
      bytes += len;
    } else {
      bytes += pack_utf8(packed + bytes, (const uint32_t *)(raw + i*s->width), s->width / 4);
    }
    GROUP_CHECK(bytes <= (uint64_t)INT64_MAX - s->used);
    offsets[i] = (int64_t)(s->used + bytes);
  }
  if (bytes) {
    int64_t a = (int64_t)s->used, b = a + (int64_t)bytes, count = b - a;
    GROUP_TRY(b2nd_resize(q->data, &b, NULL));
    GROUP_TRY(b2nd_set_slice_cbuffer(packed, &count, count, &a, &b, q->data));
    s->used += bytes;
  }
  int64_t a = (int64_t)start + 1, b = a + (int64_t)n, count = (int64_t)n;
  return b2nd_set_slice_cbuffer(offsets, &count, count*8, &a, &b, q->offsets);
}

static int utf8_eval_tile(utf8_eval *s, const b2nd_utf8_eval_t *q, size_t start, size_t offset, size_t rows) {
  int64_t *offsets = (int64_t *)s->scratch;
  uint8_t *nulls = s->scratch + rows * 8, *dst = s->scratch + rows * 16;
  memset(nulls, 0, rows);
  for (size_t j = 0; j < q->ninputs; ++j) {
    group_column *c = s->cols + j;
    size_t width = s->specs[j].itemsize;
    me_buffer *in = s->inputs + j;
    in->capacity = rows * width;
    if (!c->starts) {
      size_t w = c->spec->width;
      const uint8_t *p = c->values + offset*w;
      if (w == width && !c->spec->swap) {
        in->data = p;
        continue;
      }
      if (w != width) {
        for (size_t i = 0; i < rows; ++i) {
          float x = b2nd_widen_half((uint16_t)group_uint(p + i*2, 2, c->spec->swap));
          memcpy(dst + i*4, &x, 4);
        }
      } else {
        size_t unit = c->spec->kind == 'c' ? w/2 : c->spec->kind == 'U' ? 4 : w;
        for (size_t i = 0; i < in->capacity; i += unit)
          for (size_t b = 0; b < unit; ++b) dst[i+b] = p[i+unit-1-b];
      }
    } else {
      memset(dst, 0, in->capacity);
      for (size_t i = 0; i < rows; ++i) {
        group_item item;
        bool missing;
        GROUP_TRY(group_value(c, start, offset + i, &item, NULL, &missing));
        if (missing) nulls[i] = 1;
        else GROUP_TRY(unpack_utf8(item.ptr, item.size, (uint32_t *)(dst + i*width), width/4));
      }
    }
    in->data = dst;
    dst += (in->capacity + 7) & ~(size_t)7;
  }
  bool string = q->dtype == B2ND_DTYPE_STRING;
  if (!string) dst = (uint8_t *)q->output + (start + offset)*s->width;
  me_mut_buffer result = {dst, rows * s->width};
  me_block block = ME_BLOCK_INITIALIZER;
  block.nitems = rows;
  if (me_eval_block(s->kernel, s->inputs, q->ninputs, result, &block, NULL, NULL) != ME_SUCCESS)
    return BLOSC2_ERROR_FAILURE;
  if (string) return utf8_write(s, q, start + offset, rows, nulls, dst, offsets);
  if (q->dtype == B2ND_DTYPE_BOOL)
    for (size_t i = 0; i < rows; ++i) if (nulls[i]) dst[i] = 0;
  return 0;
}

static int utf8_run(utf8_eval *s, const b2nd_utf8_eval_t *q, size_t *tiles) {
  bool string = q->dtype == B2ND_DTYPE_STRING;
  if (string) {
    GROUP_CHECK(q->data && q->offsets && q->data->sc && q->offsets->sc &&
                q->data->ndim == 1 && q->offsets->ndim == 1 && q->data->sc->typesize == 1 &&
                q->offsets->sc->typesize == 8 && q->data->nitems == 1 &&
                q->offsets->nitems > (int64_t)q->rows && !b2nd_array_may_alias(q->data, q->offsets));
  }
  size_t budget = SIZE_MAX;
  for (size_t j = 0; j < q->ninputs; ++j) {
    const b2nd_group_column *spec = q->columns + j;
    me_dtype dtype = column_dtype(spec->kind, spec->width);
    GROUP_CHECK(q->names[j] && dtype != ME_AUTO && !spec->labels &&
                (spec->kind == 'T' || (!spec->sentinel && !b2nd_span_bound(&spec->valid))));
    if (string) {
      const b2nd_array_t *sources[] = {spec->values.array, spec->offsets.array, spec->valid.array};
      for (size_t k = 0; k < 3; ++k)
        if (sources[k]) GROUP_CHECK(sources[k]->sc && !b2nd_array_may_alias(sources[k], q->offsets) &&
                                   !b2nd_array_may_alias(sources[k], q->data));
      if (spec->sentinel) {
        GROUP_CHECK(!s->sentinel || (s->sentinel->sentinel_size == spec->sentinel_size &&
                    !memcmp(s->sentinel->sentinel, spec->sentinel, spec->sentinel_size)));
        s->sentinel = spec;
      }
    }
    GROUP_TRY(group_bind(s->cols+j, spec, true, &budget));
    GROUP_CHECK(q->rows <= s->cols[j].rows);
    s->specs[j] = (me_input_spec){q->names[j], dtype, 0};
  }
  size_t tile = !q->tile_rows || q->tile_rows > 65536 ? 65536 : q->tile_rows;
  for (size_t start = 0; start < q->rows;) {
    size_t n = available_rows(q->rows, start, tile), step;
    for (size_t j = 0; j < q->ninputs; ++j)
      if (s->cols[j].offsets.src) GROUP_TRY(group_offsets(s->cols+j, start, &n));
    GROUP_TRY(utf8_prepare(s, q, n, &step));
    for (size_t j = 0; j < q->ninputs; ++j) GROUP_TRY(read_group_column(s->cols+j, start, n));
    for (size_t i = 0; i < n; i += step) {
      GROUP_TRY(utf8_eval_tile(s, q, start, i, available_rows(n, i, step)));
      if (tiles) ++*tiles;
    }
    start += n;
  }
  if (string) {
    int64_t zero = 0, one = 1, end = (int64_t)s->used;
    GROUP_TRY(b2nd_set_slice_cbuffer(&zero, &one, 8, &zero, &one, q->offsets));
    int64_t tail[512];
    for (size_t i = 0; i < 512; ++i) tail[i] = end;
    for (int64_t a = (int64_t)q->rows + 1; a < q->offsets->nitems;) {
      int64_t n = q->offsets->nitems - a;
      if (n > 512) n = 512;
      int64_t b = a + n;
      GROUP_TRY(b2nd_set_slice_cbuffer(tail, &n, 8*n, &a, &b, q->offsets));
      a = b;
    }
  }
  return 0;
}

int b2nd_eval_utf8(const b2nd_utf8_eval_t *q, size_t *tiles) {
  if (tiles) *tiles = 0;
  GROUP_CHECK(q && q->columns && q->names && q->expression && q->ninputs &&
              q->ninputs <= B2ND_EXEC_MAX_INPUTS && q->rows < (size_t)INT64_MAX);
  utf8_eval s = {0};
  s.cols = calloc(q->ninputs, sizeof(*s.cols));
  s.specs = calloc(q->ninputs, sizeof(*s.specs));
  s.inputs = calloc(q->ninputs, sizeof(*s.inputs));
  int rc = s.cols && s.specs && s.inputs ? utf8_run(&s, q, tiles) : BLOSC2_ERROR_MEMORY_ALLOC;
  if (s.cols)
    for (size_t j = 0; j < q->ninputs; ++j) close_group_column(s.cols+j);
  me_kernel_free(s.kernel);
  free(s.cols);
  free(s.specs);
  free(s.inputs);
  free(s.scratch);
  return rc;
}

static int group_grow(group_table *t) {
  size_t old = t->capacity;
  GROUP_CHECK(old <= SIZE_MAX / 4 / sizeof(group_slot));
  size_t cap = old ? old * 2 : (t->q->nkeys ? 32 : 1);
  group_slot *slots = calloc(2 * cap, sizeof(*slots));
  if (!slots) return BLOSC2_ERROR_MEMORY_ALLOC;
  for (size_t i = 0; i < old * 2; ++i) {
    group_slot slot = t->slots[i];
    if (!slot.id) continue;
    size_t bin = slot.hash & (cap * 2 - 1);
    while (slots[bin].id) bin = (bin + 1) & (cap * 2 - 1);
    slots[bin] = slot;
  }
  free(t->slots);
  t->slots = slots;
  for (size_t i = 0; i < t->q->nkeys + t->q->naggs; ++i) {
    group_state *s = &t->states[i];
    if (s->shared) continue;
    GROUP_TRY(reserve_group((void **)&s->counts, old, cap, sizeof(size_t)));
    GROUP_TRY(reserve_group((void **)&s->data, old, cap, s->width));
    if (s->track_index) GROUP_TRY(reserve_group((void **)&s->positions, old, cap, sizeof(int64_t)));
  }
  t->capacity = cap;
  return 0;
}

static group_item stored_item(const group_state *s, size_t g) {
  const uint8_t *p = s->data + g * s->width;
  group_item item = {p, s->width, !s->counts[g], false};
  if (s->lists) {
    const group_list *list = (const group_list *)p;
    item.ptr = list->data ? list->data : (const uint8_t *)"";
    item.size = list->size;
  }
  return item;
}

static int save_item(group_state *s, size_t g, group_item item) {
  uint8_t *dst = s->data + g * s->width;
  if (!s->lists) memcpy(dst, item.ptr, item.size);
  else {
    group_list *list = (group_list *)dst;
    GROUP_CHECK(item.size <= SIZE_MAX - list->size);
    size_t end = list->size + item.size;
    if (end > list->capacity) {
      size_t cap = end <= SIZE_MAX/2 && list->size ? end * 2 : end;
      GROUP_TRY(reserve_group((void **)&list->data, list->capacity, cap, 1));
      list->capacity = cap;
    }
    if (item.size) memcpy(list->data + list->size, item.ptr, item.size);
    list->size = end;
  }
  return 0;
}

static int group_find(group_table *t, uint64_t hash, bool insert, size_t *group) {
  if (!insert && !t->groups) { *group = SIZE_MAX; return 0; }
  if (insert && t->groups == t->capacity) GROUP_TRY(group_grow(t));
  size_t mask = t->capacity * 2 - 1, bin = hash & mask;
  for (; t->slots[bin].id; bin = (bin + 1) & mask) {
    if (t->slots[bin].hash != hash) continue;
    size_t g = t->slots[bin].id - 1;
    int cmp = 0;
    for (size_t i = 0; i < t->q->nkeys && !cmp; ++i)
      GROUP_TRY(compare_items(t->columns[i].spec, t->row[i], stored_item(&t->states[i], g), false, &cmp));
    if (!cmp) { *group = g; return 0; }
  }
  if (!insert) { *group = SIZE_MAX; return 0; }
  size_t g = t->groups++;
  t->slots[bin].hash = hash;
  t->slots[bin].id = g + 1;
  for (size_t i = 0; i < t->q->nkeys; ++i) {
    t->states[i].counts[g] = !t->row[i].null;
    GROUP_TRY(save_item(&t->states[i], g, t->row[i]));
  }
  *group = g;
  return 0;
}

static int group_update(group_table *t, size_t ix, size_t g, int64_t logical) {
  const b2nd_group_agg *agg = t->q->aggs + ix;
  group_state *s = t->states + t->q->nkeys + ix;
  if (s->shared) return 0;
  b2nd_group_op op = agg->op;
  if (op == B2ND_GROUP_SIZE) { ++s->counts[g]; return 0; }
  group_item item = t->row[agg->column];
  if (!item.ptr) return 0;
  const b2nd_group_column *c = t->columns[agg->column].spec;
  size_t old = s->counts[g]++;
  if (op == B2ND_GROUP_COUNT) return 0;
  if (op == B2ND_GROUP_COLLECT) return save_item(s, g, item);
  if (op == B2ND_GROUP_SUM || op == B2ND_GROUP_MEAN) {
    double *sum = (double *)(s->data + g * s->width);
    if (c->kind == 'f') sum[0] += (double)group_real(item.ptr, c->width, c->swap);
    else if (c->kind == 'c') {
      sum[0] += (double)group_real(item.ptr, c->width/2, c->swap);
      if (op == B2ND_GROUP_SUM) sum[1] += (double)group_real(item.ptr + c->width/2, c->width/2, c->swap);
    } else if (op == B2ND_GROUP_SUM) {
      ((uint64_t *)s->data)[g] += (uint64_t)group_int(c, item.ptr);
    } else if (c->kind == 'u') sum[0] += (double)group_uint(item.ptr, c->width, c->swap);
    else sum[0] += (double)group_int(c, item.ptr);
    return 0;
  }
  int cmp = 0;
  if (old && c->kind == 'f') {
    long double last = group_real(s->data + g * s->width, c->width, c->swap);
    if (isnan(last)) return 0;
    long double next = group_real(item.ptr, c->width, c->swap);
    cmp = (next > last) - (next < last);
  } else if (old) GROUP_TRY(compare_items(c, item, stored_item(s, g), true, &cmp));
  bool min = op == B2ND_GROUP_MIN || op == B2ND_GROUP_ARGMIN;
  if (!old || item.nan || (min ? cmp < 0 : cmp > 0)) {
    GROUP_TRY(save_item(s, g, item));
    if (s->positions) s->positions[g] = logical;
  }
  return 0;
}

/* A late sparse key promotes accumulated bins to the ordinary hash table.
 * No input is sampled twice, including callback-backed columns. */
typedef struct {
  uint64_t count;
  union { uint64_t integer; double real; } sum;
} group_bin;

static bool direct_bins(const b2nd_group_request *q, size_t rows) {
  const b2nd_group_column *k = q->columns;
  if (rows < 2048 || q->nkeys != 1 || q->naggs != 1 || k->swap || k->labels || k->sentinel ||
      b2nd_span_bound(&k->valid) || !(k->kind == 'u' || k->kind == 'i' || k->kind == 'b' ||
                                  (k->kind == 'f' && (k->width == 4 || k->width == 8)))) return false;
  b2nd_group_op op = q->aggs[0].op;
  if (op == B2ND_GROUP_SIZE) return q->ncolumns == 1;
  if (q->ncolumns != 2 || op > B2ND_GROUP_MEAN) return false;
  const b2nd_group_column *v = k + 1;
  return !v->swap && !v->sentinel && v->width == 8 &&
         (v->kind == 'f' || ((v->kind == 'i' || v->kind == 'u') && op != B2ND_GROUP_MEAN));
}

static inline uint64_t group_bin_key(const uint8_t *p, size_t w, bool real) {
  if (real) {
    double x;
    if (w == 4) { float f; memcpy(&f, p, 4); x = f; }
    else memcpy(&x, p, 8);
    return x >= 0 && x < 65536 && (uint16_t)x == x ? (uint16_t)x : UINT64_MAX;
  }
  if (w == 1) return *p;
  if (w == 2) { uint16_t x; memcpy(&x, p, 2); return x; }
  if (w == 4) { uint32_t x; memcpy(&x, p, 4); return x; }
  uint64_t x;
  memcpy(&x, p, 8);
  return x;
}

static size_t bin_rows(group_bin *bins, const group_column *cols, b2nd_group_op op,
                       const uint8_t *live, size_t n) {
  const b2nd_group_column *k = cols->spec;
  const group_column *v = op == B2ND_GROUP_SIZE ? NULL : cols + 1;
  size_t width = k->width;
  bool real = k->kind == 'f';
  uint64_t limit = !real && k->kind == 'i' && width <= 2 ? UINT64_C(1) << (width * 8 - 1) : 65536;
  for (size_t i = 0; i < n; ++i) {
    if (live && !live[i]) continue;
    uint64_t key = group_bin_key(cols->values + i*width, width, real);
    if (key >= limit) return i;
    group_bin *b = bins + key;
    if (v) {
      const uint8_t *p = v->values + i*8;
      if ((v->mask && !v->mask[i]) || (v->spec->kind == 'f' && v->spec->skip_nan && !nonnan(p, 8))) {
        b->count |= UINT64_C(1) << 63;
        continue;
      }
      if (op != B2ND_GROUP_COUNT) {
        if (v->spec->kind == 'f') { double x; memcpy(&x, p, 8); b->sum.real += x; }
        else { uint64_t x; memcpy(&x, p, 8); b->sum.integer += x; }
      }
    }
    ++b->count;
  }
  return n;
}

static int merge_bins(group_table *t, const group_bin *bins) {
  group_column k = t->columns[0];
  const uint16_t one = 1;
  size_t width = k.spec->width;
  for (uint64_t i = 0; i < 65536; ++i) {
    if (!bins[i].count) continue;
    double d = (double)i;
    float f = (float)i;
    k.values = k.spec->kind == 'f' ? (width == 4 ? (const uint8_t *)&f : (const uint8_t *)&d) :
               (const uint8_t *)&i + (*(const uint8_t *)&one ? 0 : 8-width);
    bool missing;
    size_t g;
    uint64_t hash = 0;
    GROUP_TRY(group_value(&k, 0, 0, t->row, &hash, &missing));
    GROUP_TRY(group_find(t, hash, true, &g));
    group_state *s = &t->states[1];
    s->counts[g] = (size_t)(bins[i].count & INT64_MAX);
    memcpy(s->data + g * 8, &bins[i].sum, 8);
  }
  return 0;
}

static int group_fold(group_table *t, b2nd_span_reader_t *live, size_t rows, size_t tile, group_bin *bins,
                      bool *ascending) {
  const b2nd_group_request *q = t->q;
  bool truth = !q->nkeys && q->naggs == 1 && q->ncolumns == 1 && q->columns[0].kind == 'b' &&
               (q->aggs[0].op == B2ND_GROUP_MIN || q->aggs[0].op == B2ND_GROUP_MAX);
  int64_t logical = 0;
  for (size_t start = 0; start < rows;) {
    size_t n = available_rows(rows, start, tile);
    const uint8_t *mask = NULL;
    if (live->src) {
      GROUP_TRY(b2nd_read_span(live, start, n, &mask));
      size_t i = 0;
      while (i < n && !mask[i]) ++i;
      if (i == n) { start += n; continue; }
    }
    for (size_t i = 0; i < q->ncolumns; ++i)
      if (t->columns[i].offsets.src) GROUP_TRY(group_offsets(&t->columns[i], start, &n));
    for (size_t i = 0; i < q->ncolumns; ++i) GROUP_TRY(read_group_column(&t->columns[i], start, n));
    size_t first = 0;
    if (bins) {
      group_column *cols = t->columns;
      if (start + n <= cols->rows && (q->ncolumns == 1 ||
          (start + n <= cols[1].rows && (!cols[1].valid.src || start + n <= cols[1].valid.src->count))))
        first = bin_rows(bins, cols, q->aggs[0].op, mask, n);
      if (first < n) {
        GROUP_TRY(merge_bins(t, bins));
        bins = NULL;
      }
    }
    for (size_t i = first; i < n; ++i) {
      if (mask && !mask[i]) continue;
      int64_t pos = logical++;
      uint64_t hash = 0;
      bool skip = false;
      for (size_t j = 0; j < q->ncolumns; ++j) {
        bool missing;
        bool key = j < q->nkeys;
        GROUP_TRY(group_value(&t->columns[j], start, i, &t->row[j], key ? &hash : NULL, &missing));
        if (missing && key && q->dropna) { skip = true; break; }
        if (missing && !key) t->row[j].ptr = NULL;
      }
      if (skip) continue;
      size_t g = 0;
      if (q->nkeys || !t->groups) GROUP_TRY(group_find(t, hash, true, &g));
      for (size_t j = 0; j < q->naggs; ++j) GROUP_TRY(group_update(t, j, g, pos));
      /* For all/any, the first decisive live value ends the entire scan. */
      if (truth && t->row[0].ptr && !!*t->row[0].ptr == (q->aggs[0].op == B2ND_GROUP_MAX)) return 0;
    }
    start += n;
  }
  if (bins) {
    GROUP_TRY(merge_bins(t, bins));
    *ascending = true;
  }
  return 0;
}

/* Index merge sort keeps the borrowed comparator local to this request. */
static int group_sort(group_table *t, size_t *order, size_t *tmp, size_t n) {
  if (n <= 1) return 0;
  size_t mid = n/2;
  GROUP_TRY(group_sort(t, order, tmp, mid));
  GROUP_TRY(group_sort(t, order + mid, tmp + mid, n - mid));
  size_t a = 0, b = mid;
  for (size_t i = 0; i < n; ++i) {
    int cmp = 0;
    if (a < mid && b < n && t->q->sort == B2ND_GROUP_SIZE_DESC) {
      size_t *counts = t->states[t->q->nkeys].counts;
      cmp = counts[order[a]] < counts[order[b]];
    } else if (a < mid && b < n) {
      for (size_t k = 0; k < t->q->nkeys && !cmp; ++k)
        GROUP_TRY(compare_items(t->columns[k].spec, stored_item(&t->states[k], order[a]),
                                stored_item(&t->states[k], order[b]), true, &cmp));
    }
    tmp[i] = a < mid && (b == n || cmp <= 0) ? order[a++] : order[b++];
  }
  memcpy(order, tmp, n * sizeof(*order));
  return 0;
}

static int group_emit(group_table *t, size_t i, const size_t *order, b2nd_group_output *out) {
  const b2nd_group_request *q = t->q;
  group_state *s = &t->states[i];
  const b2nd_group_agg *agg = i < q->nkeys ? NULL : q->aggs + (i - q->nkeys);
  if (s->shared) s = &t->states[s->shared];
  size_t n = t->groups;
  bool count = agg && (agg->op == B2ND_GROUP_COUNT || agg->op == B2ND_GROUP_SIZE);
  bool index = agg && (agg->op == B2ND_GROUP_ARGMIN || agg->op == B2ND_GROUP_ARGMAX);
  out->width = index || count ? 8 : s->width;
  if (s->lists && !count) {
    out->width = agg ? q->columns[agg->column].width : 1;
    GROUP_TRY(reserve_group((void **)&out->offsets, 0, n + 1, sizeof(size_t)));
    for (size_t k = 0; k < n; ++k) {
      const group_list *list = (const group_list *)s->data + order[k];
      size_t len = list->size / out->width;
      GROUP_CHECK(len <= SIZE_MAX - out->offsets[k]);
      out->offsets[k+1] = out->offsets[k] + len;
    }
  }
  GROUP_TRY(reserve_group(&out->data, 0, out->offsets ? out->offsets[n] : n, out->width));
  if (!count) GROUP_TRY(reserve_group((void **)&out->valid, 0, n, 1));
  for (size_t k = 0; k < n; ++k) {
    size_t g = order[k], m = s->counts[g];
    if (out->valid) out->valid[k] = m != 0;
    if (count) ((int64_t *)out->data)[k] = (int64_t)m;
    else if (index) ((int64_t *)out->data)[k] = m ? s->positions[g] : -1;
    else if (agg && agg->op == B2ND_GROUP_MEAN)
      ((double *)out->data)[k] = m ? ((double *)s->data)[g] / (double)m : NAN;
    else {
      group_item value = stored_item(s, g);
      size_t offset = out->offsets ? out->offsets[k] : k;
      if (value.size) memcpy((uint8_t *)out->data + offset * out->width, value.ptr, value.size);
    }
  }
  return 0;
}

static b2nd_group_op group_accumulator(b2nd_group_op op, char kind) {
  if (op == B2ND_GROUP_ARGMIN) return B2ND_GROUP_MIN;
  if (op == B2ND_GROUP_ARGMAX) return B2ND_GROUP_MAX;
  if (op == B2ND_GROUP_MEAN && kind == 'f') return B2ND_GROUP_SUM;
  return op;
}

static int group_execute(group_table *t, b2nd_span_reader_t *live, b2nd_group_result *out) {
  const b2nd_group_request *q = t->q;
  size_t budget = q->decode_budget ? q->decode_budget : SIZE_MAX;
  if (b2nd_span_bound(&q->live)) GROUP_TRY(b2nd_open_span(live, &q->live, 1, &budget));
  size_t rows = q->live.count;
  size_t tile = !q->tile_rows || q->tile_rows > 65536 ? 65536 : q->tile_rows;
  for (size_t i = 0; i < q->ncolumns; ++i) {
    const b2nd_group_column *col = q->columns + i;
    GROUP_TRY(group_bind(&t->columns[i], col, i < q->nkeys, &budget));
    if (!live->src) {
      if (!i) rows = t->columns[i].rows;
      GROUP_CHECK(rows == t->columns[i].rows && (!b2nd_span_bound(&col->valid) || rows == col->valid.count));
    }
    if (col->width > 1024*1024 / tile) tile = col->width > 1024*1024 ? 1 : 1024*1024 / col->width;
    if (i < q->nkeys) {
      t->states[i].lists = col->kind == 'T';
      t->states[i].width = col->kind == 'T' ? sizeof(group_list) : col->width;
    }
  }
  for (size_t i = 0; i < q->naggs; ++i) {
    const b2nd_group_agg *agg = q->aggs + i;
    group_state *s = t->states + q->nkeys + i;
    GROUP_CHECK(agg->op >= B2ND_GROUP_SIZE && agg->op <= B2ND_GROUP_COLLECT);
    s->width = 8;
    if (agg->op == B2ND_GROUP_SIZE) continue;
    GROUP_CHECK(agg->column >= q->nkeys && agg->column < q->ncolumns);
    const b2nd_group_column *v = q->columns + agg->column;
    GROUP_CHECK(v->kind != 'T' || agg->op == B2ND_GROUP_COUNT);
    if (agg->op == B2ND_GROUP_SUM || agg->op == B2ND_GROUP_MEAN) {
      if (v->kind == 'c') s->width = agg->op == B2ND_GROUP_SUM ? 16 : 8;
      else GROUP_CHECK(v->kind == 'b' || v->kind == 'i' || v->kind == 'u' || v->kind == 'f');
    } else if (agg->op == B2ND_GROUP_COLLECT) {
      s->lists = true;
      s->width = sizeof(group_list);
    } else if (agg->op != B2ND_GROUP_COUNT) s->width = v->width;
    s->track_index = agg->op == B2ND_GROUP_ARGMIN || agg->op == B2ND_GROUP_ARGMAX;
    /* A min and its argmin have the same winning value and row. The same
     * applies to max, and to the running sum behind a floating mean. */
    for (size_t j = 0; j < i; ++j) {
      const b2nd_group_agg *prev = q->aggs + j;
      group_state *other = t->states + q->nkeys + j;
      if (prev->column != agg->column || prev->op == B2ND_GROUP_SIZE || other->shared) continue;
      if (agg->op == B2ND_GROUP_COUNT ||
          group_accumulator(agg->op, v->kind) == group_accumulator(prev->op, v->kind)) {
        s->shared = q->nkeys + j;
        other->track_index |= s->track_index;
        break;
      }
    }
  }
  bool ascending = false;
  /* Dense bins discard the first-occurrence order needed for ties. */
  group_bin *bins = q->sort != B2ND_GROUP_SIZE_DESC && direct_bins(q, rows) ? calloc(65536, sizeof(*bins)) : NULL;
  int status = group_fold(t, live, rows, tile, bins, &ascending);
  free(bins);
  GROUP_TRY(status);
  out->ngroups = t->groups;
  const b2nd_group_column *k = q->columns;
  bool integer = k->kind == 'i' || k->kind == 'u' || k->kind == 'b';
  bool ordered = q->sort >= 1 || (q->nkeys == 1 &&
      ((integer && !k->labels) || (q->sort == -1 && (k->labels || k->kind == 'f' ||
                                                    k->kind == 'S' || k->kind == 'U'))));
  size_t *order = NULL;
  GROUP_TRY(reserve_group((void **)&order, 0, t->groups, 2 * sizeof(size_t)));
  for (size_t i = 0; i < t->groups; ++i) order[i] = i;
  int rc = 0;
  if (!ascending && ordered && t->groups > 1) rc = group_sort(t, order, order + t->groups, t->groups);
  for (size_t i = 0; !rc && i < out->ncolumns; ++i) rc = group_emit(t, i, order, out->columns + i);
  free(order);
  return rc;
}

static bool simple_group_column(const b2nd_group_column *s, char kind) {
  return s->values.array && !s->values.offset && !s->values.read && !s->values.data && !s->sentinel &&
         !s->swap && !s->labels && !b2nd_span_bound(&s->valid) &&
         s->kind == kind && s->width == (size_t)native_width(s->values.array, kind) &&
         s->values.count == (uint64_t)s->values.array->nitems;
}

/* Reuse the parallel dense reader for independent unsigned keys and real values. */
static int group_dense(const b2nd_group_request *q, b2nd_group_result *out) {
  const b2nd_group_column *k = q->columns;
  if (q->nkeys != 1 || q->naggs != 1 || (k->width != 1 && k->width != 2) ||
      !simple_group_column(k, 'u') || q->tile_rows || q->live.offset || q->live.read || q->live.data ||
      (q->live.array && q->live.count != k->values.count)) return 1;
  b2nd_group_op op = q->aggs[0].op;
  if (op > B2ND_GROUP_MEAN || op < B2ND_GROUP_SIZE) return 1;
  b2nd_array_t *values = NULL;
  bool skip_nan = false;
  if (op != B2ND_GROUP_SIZE) {
    if (q->ncolumns != 2 || q->aggs[0].column != 1) return 1;
    const b2nd_group_column *v = k + 1;
    if (!simple_group_column(v, 'f') || (v->width != 8 && (op != B2ND_GROUP_COUNT || v->width != 4)) ||
        v->values.count != k->values.count || (!v->skip_nan && op == B2ND_GROUP_COUNT)) return 1;
    values = v->values.array;
    skip_nan = v->skip_nan;
  } else if (q->ncolumns != 1) return 1;
  size_t cap = k->width == 1 ? 256 : 65536;
  if (k->values.count < cap) cap = k->values.count;
  b2nd_group_output *keys = out->columns, *result = keys + 1;
  keys->width = k->width;
  result->width = 8;
  GROUP_TRY(reserve_group(&keys->data, 0, cap, 2));
  GROUP_TRY(reserve_group(&result->data, 0, cap, 8));
  bool sum = op == B2ND_GROUP_SUM || op == B2ND_GROUP_MEAN;
  if (sum) GROUP_TRY(reserve_group((void **)&result->valid, 0, cap, 1));
  GROUP_TRY(group_reduce(k->values.array, values, q->live.array, keys->data, result->data, result->data,
                         !sum ? 0 : op == B2ND_GROUP_MEAN ? 2 : 1, skip_nan,
                         cap, &out->ngroups, q->decode_budget ? q->decode_budget : SIZE_MAX, result->valid));
  if (k->width == 1)
    for (size_t i = 0; i < out->ngroups; ++i)
      ((uint8_t *)keys->data)[i] = (uint8_t)((uint16_t *)keys->data)[i];
  return 0;
}

void b2nd_group_free(b2nd_group_result *result) {
  if (!result) return;
  if (result->columns) {
    for (size_t i = 0; i < result->ncolumns; ++i) {
      free(result->columns[i].data);
      free(result->columns[i].valid);
      free(result->columns[i].offsets);
    }
    free(result->columns);
  }
  memset(result, 0, sizeof(*result));
}

static void group_clear_state(group_state *s, size_t groups) {
  if (s->lists)
    for (size_t j = 0; j < groups; ++j) free(((group_list *)s->data)[j].data);
  free(s->data);
  free(s->counts);
  free(s->positions);
}

static int membership_rows(group_table *t, size_t count, const int64_t *rows,
                           bool match_null, uint8_t *out) {
  group_column *col = t->columns;
  for (size_t start = 0; start < count;) {
    size_t n = available_rows(count, start, 65536);
    size_t pos = start;
    if (rows) {
      GROUP_CHECK((uint64_t)rows[start] < col->rows);
      pos = (size_t)rows[start];
      /* Read consecutive positions together, leaving view order intact. */
      size_t run = 1;
      while (run < n && run < col->rows - pos && (uint64_t)rows[start + run] == pos + run) ++run;
      n = run;
    }
    if (col->spec->kind == 'T') GROUP_TRY(group_offsets(col, pos, &n));
    GROUP_TRY(read_group_column(col, pos, n));
    for (size_t i = 0; i < n; ++i) {
      size_t g = SIZE_MAX;
      uint64_t hash = 0;
      bool missing;
      GROUP_TRY(group_value(col, pos, i, t->row, &hash, &missing));
      /* Only candidates enter the hash table. A NaN never matches a data value. */
      if (!missing && !t->row->nan) GROUP_TRY(group_find(t, hash, out == NULL, &g));
      if (out) out[start + i] = missing ? match_null : g != SIZE_MAX;
    }
    start += n;
  }
  return 0;
}

int b2nd_isin(const b2nd_group_column inputs[2], bool match_null,
              const int64_t *rows, uint8_t *out, size_t count) {
  GROUP_CHECK(inputs && (out || !count) && inputs[0].kind == inputs[1].kind &&
              inputs[0].kind != 'O' && inputs[0].width == inputs[1].width &&
              inputs[0].swap == inputs[1].swap && !inputs[0].labels && !inputs[1].labels);
  bool text = inputs[0].kind == 'T';
  group_state state = {.lists=text, .width=text ? sizeof(group_list) : inputs[0].width};
  group_item row;
  b2nd_group_request q = {.columns=inputs, .nkeys=1, .ncolumns=1};
  group_table t = {.q=&q, .states=&state, .row=&row};
  int rc = 0;
  size_t budget = SIZE_MAX;
  for (int i = 1; i >= 0 && !rc; --i) {
    group_column col = {0};
    t.columns = &col;
    rc = group_bind(&col, inputs + i, true, &budget);
    if (!rc && !i && !rows && count > col.rows) rc = BLOSC2_ERROR_INVALID_PARAM;
    if (!rc) rc = membership_rows(&t, i ? col.rows : count, i ? NULL : rows, match_null, i ? NULL : out);
    close_group_column(&col);
  }
  group_clear_state(&state, t.groups);
  free(t.slots);
  return rc;
}

struct b2nd_utf8_dict {
  group_state keys;
  group_slot *slots;
  size_t groups, capacity;
};

void b2nd_utf8_dict_free(b2nd_utf8_dict *dict) {
  if (!dict) return;
  group_clear_state(&dict->keys, dict->groups);
  free(dict->slots);
  free(dict);
}

static int factorize_rows(group_table *t, size_t start, size_t count, int64_t *codes,
                          b2nd_group_result *out, bool sorted) {
  group_column *col = t->columns;
  size_t prior = t->groups, sentinel = SIZE_MAX;
  for (size_t offset = 0; offset < count;) {
    size_t pos = start + offset, n = available_rows(count, offset, 65536);
    GROUP_TRY(group_offsets(col, pos, &n));
    GROUP_TRY(read_group_column(col, pos, n));
    /* A masked fill and a genuine empty string share a key but have different ranks. */
    const uint8_t *valid = col->mask;
    col->mask = NULL;
    for (size_t i = 0; i < n; ++i) {
      size_t g;
      uint64_t hash = 0;
      bool missing;
      GROUP_TRY(group_value(col, pos, i, t->row, &hash, &missing));
      GROUP_TRY(group_find(t, hash, true, &g));
      if (missing) sentinel = g;
      codes[offset + i] = valid && !valid[i] ? -1 : (int64_t)g;
    }
    offset += n;
  }
  size_t added = t->groups - prior, nkeys = added - (sentinel != SIZE_MAX);
  size_t *order = NULL;
  GROUP_TRY(reserve_group((void **)&order, 0, added, 2 * sizeof(size_t)));
  for (size_t i = prior, j = 0; i < t->groups; ++i)
    order[i == sentinel ? nkeys : j++] = i;
  int rc = 0;
  if (sorted && added) {
    size_t *rank = order + added;
    rc = group_sort(t, order, rank, nkeys);
    for (size_t i = 0; i < added; ++i) rank[order[i]] = i;
    for (size_t i = 0; i < count; ++i) codes[i] = (int64_t)(codes[i] < 0 ? nkeys : rank[codes[i]]);
  }
  out->ngroups = added;
  group_table delta = *t;
  delta.groups = added;
  if (!rc) rc = group_emit(&delta, 0, order, out->columns);
  free(order);
  return rc;
}

int b2nd_factorize_utf8(const b2nd_group_column *input, size_t start, size_t count,
                        int64_t *codes, size_t capacity, b2nd_group_result *out,
                        b2nd_utf8_dict **history) {
  GROUP_CHECK(out);
  memset(out, 0, sizeof(*out));
  GROUP_CHECK(input && input->kind == 'T' && (!count || codes) && count <= capacity &&
              count <= SIZE_MAX / sizeof(int64_t) && start <= SIZE_MAX - count &&
              (!history || (!input->sentinel && !b2nd_span_bound(&input->valid))));
  b2nd_utf8_dict *dict = history ? *history : NULL;
  if (!dict) {
    dict = calloc(1, sizeof(*dict));
    if (!dict) return BLOSC2_ERROR_MEMORY_ALLOC;
    dict->keys.lists = true;
    dict->keys.width = sizeof(group_list);
  }
  group_column col = {0};
  group_item row;
  b2nd_group_request q = {.columns=input, .nkeys=1, .ncolumns=1};
  group_table t = {&q, &col, &dict->keys, &row, dict->slots, dict->groups, dict->capacity};
  size_t budget = SIZE_MAX;
  int rc = group_bind(&col, input, true, &budget);
  if (!rc && (start + count > col.rows || count > INT64_MAX - dict->groups)) rc = BLOSC2_ERROR_INVALID_PARAM;
  if (!rc) {
    out->ncolumns = 1;
    out->columns = calloc(1, sizeof(*out->columns));
    rc = out->columns ? factorize_rows(&t, start, count, codes, out, !history) : BLOSC2_ERROR_MEMORY_ALLOC;
  }
  close_group_column(&col);
  dict->slots = t.slots;
  dict->groups = t.groups;
  dict->capacity = t.capacity;
  if (rc) b2nd_group_free(out);
  if (history) *history = dict;
  else b2nd_utf8_dict_free(dict);
  return rc;
}

int b2nd_group_reduce(const b2nd_group_request *q, b2nd_group_result *out) {
  GROUP_CHECK(out);
  memset(out, 0, sizeof(*out));
  GROUP_CHECK(q && q->ncolumns && q->nkeys <= q->ncolumns && q->columns && q->naggs && q->aggs &&
              q->sort >= -1 && q->sort <= B2ND_GROUP_SIZE_DESC &&
              (q->sort != B2ND_GROUP_SIZE_DESC || q->aggs[0].op == B2ND_GROUP_SIZE) &&
              q->naggs <= SIZE_MAX - q->nkeys &&
              q->nkeys + q->naggs <= SIZE_MAX / sizeof(group_state) &&
              q->ncolumns <= SIZE_MAX / sizeof(group_column));
  out->ncolumns = q->nkeys + q->naggs;
  out->columns = calloc(out->ncolumns, sizeof(*out->columns));
  if (!out->columns) return BLOSC2_ERROR_MEMORY_ALLOC;
  int rc = q->sort == B2ND_GROUP_SIZE_DESC ? 1 : group_dense(q, out);
  if (rc == 1) {
    group_table t = {0};
    t.q = q;
    t.columns = calloc(q->ncolumns, sizeof(*t.columns));
    t.states = calloc(out->ncolumns, sizeof(*t.states));
    t.row = calloc(q->ncolumns, sizeof(*t.row));
    b2nd_span_reader_t live = {0};
    rc = !t.columns || !t.states || !t.row ? BLOSC2_ERROR_MEMORY_ALLOC : group_execute(&t, &live, out);
    if (t.columns) for (size_t i = 0; i < q->ncolumns; ++i) {
      close_group_column(t.columns + i);
    }
    if (t.states)
      for (size_t i = 0; i < out->ncolumns; ++i) group_clear_state(t.states + i, t.groups);
    b2nd_close_span(&live);
    free(t.slots);
    free(t.row);
    free(t.columns);
    free(t.states);
  }
  if (rc) b2nd_group_free(out);
  return rc;
}
