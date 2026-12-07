/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd.h"
#include "b2nd-private.h"
#include "blosc-parallel.h"
#include "context.h"
#include "frame.h"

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

static bool parallel_fields(const blosc2_schunk *sc) {
  if (sc->compcode > BLOSC_ZSTD ||
      (sc->frame && ((const blosc2_frame_s *)sc->frame)->schunk != sc)) return false;
  for (size_t i = 0; i < BLOSC2_MAX_FILTERS; ++i)
    if (sc->filters[i] > BLOSC_DELTA) return false;
  return true;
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
                         size_t capacity, size_t *ngroups, size_t decode_budget) {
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
      parallel_fields(keys->sc) && parallel_fields(values->sc) &&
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
      size_t n = 0;
      for (; n < workers && start < size; ++n) {
        jobs[n].start = start;
        jobs[n].count = size - start < 65536 ? size - start : 65536;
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
    if (operation) results[*ngroups] = operation == 2 ? (count ? sums[key] / (double)count : NAN) : sums[key];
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
  return group_reduce(keys, values, live, groups, counts, NULL, 0, true, capacity, ngroups, decode_budget);
}

int b2nd_group_sum_mean(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, bool mean, bool skip_nan,
                        uint16_t *groups, double *results, size_t capacity,
                        size_t *ngroups, size_t decode_budget) {
  return group_reduce(keys, values, live, groups, NULL, results, mean ? 2 : 1, skip_nan,
                        capacity, ngroups, decode_budget);
}
