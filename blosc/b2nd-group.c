/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd.h"

#include <stdlib.h>
#include <string.h>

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

int b2nd_group_counts(b2nd_array_t *keys, b2nd_array_t *values, b2nd_array_t *live, uint16_t *groups,
                      int64_t *counts, size_t capacity, size_t *ngroups, size_t decode_budget) {
  if (!ngroups) return BLOSC2_ERROR_INVALID_PARAM;
  *ngroups = 0;
  int width = native_width(keys, 'u'), value_width = native_width(values, 'f');
  if ((width != 1 && width != 2) ||
      (values && ((value_width != 4 && value_width != 8) || values->nitems != keys->nitems)) ||
      (live && (native_width(live, 'b') != 1 || live->nitems != keys->nitems))) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  size_t size = (size_t)keys->nitems, bins = (size_t)1 << (width * 8);
  size_t slots = size < bins ? size : bins;
  if (capacity < slots || (slots && (!counts || !groups))) return BLOSC2_ERROR_INVALID_PARAM;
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
  size_t used = 0;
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
    for (size_t i = 0; i < n; ++i) {
      if (live && !live_tile[i]) continue;
      uint16_t key;
      if (width == 1) key = key_tile[i];
      else memcpy(&key, key_tile + i * sizeof(key), sizeof(key));
      if (!values) histogram[key]++;
      else {
        /* A present group starts at one, even when its first value is null. */
        if (!histogram[key]) histogram[key] = 1;
        if (nonnan(value_tile + i * value_width, value_width)) histogram[key]++;
      }
      if ((size_t)key >= used) used = (size_t)key + 1;
    }
    start += n;
  }
  for (size_t key = 0; key < used; ++key) {
    if (!histogram[key]) continue;
    groups[*ngroups] = (uint16_t)key;
    counts[(*ngroups)++] = (int64_t)(histogram[key] - (values != NULL));
  }
done:
  free(histogram);
  b2nd_field_reader_free(live_reader);
  b2nd_field_reader_free(value_reader);
  b2nd_field_reader_free(key_reader);
  return rc;
}
