/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd_exec.h"
#include "b2nd-private.h"
#include "b2nd-sort.h"
#include "b2nd-f16.h"
#include "b2nd-cast.h"
#include "blosc-parallel.h"
#include <threading.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool index_type(unsigned type, size_t width) {
  if (!width) return false;
  if (type == B2ND_DTYPE_BYTES || type == B2ND_DTYPE_STRING)
    return type == B2ND_DTYPE_BYTES || !(width % 4);
  if (type == B2ND_SORT_LONGDOUBLE) return width == 16 && width == sizeof(long double);
  if (type == B2ND_SORT_TIME64) return width == 8;
  if (type == B2ND_SORT_FLOAT16) return width == 2;
  return type >= B2ND_DTYPE_BOOL && type <= B2ND_DTYPE_FLOAT64 &&
         b2nd_numeric_width((int)type) == width;
}

static bool summary_type(unsigned type, size_t width) {
  return index_type(type, width) || (type == B2ND_SORT_CLONGDOUBLE && width == 2*sizeof(long double)) ||
         (type == B2ND_DTYPE_COMPLEX64 && width == 8) ||
         (type == B2ND_DTYPE_COMPLEX128 && width == 16);
}

/* Bounds and merge must compare keys in the same order as radix refinement. */
static int key_cmp(const uint8_t *a, const uint8_t *b, unsigned type, size_t width) {
#define LOAD(T) T x, y; memcpy(&x, a, sizeof(x)); memcpy(&y, b, sizeof(y))
#define CMP(T) do { LOAD(T); return (x > y) - (x < y); } while (0)
  switch (type) {
    case B2ND_DTYPE_BOOL:
    case B2ND_DTYPE_UINT8: return (int)*a - *b;
    case B2ND_DTYPE_UINT16: CMP(uint16_t);
    case B2ND_DTYPE_UINT32: CMP(uint32_t);
    case B2ND_DTYPE_UINT64: CMP(uint64_t);
    case B2ND_DTYPE_INT8: CMP(int8_t);
    case B2ND_DTYPE_INT16: CMP(int16_t);
    case B2ND_DTYPE_INT32: CMP(int32_t);
    case B2ND_DTYPE_INT64: CMP(int64_t);
    case B2ND_SORT_TIME64: {
      LOAD(int64_t);
      if (x == INT64_MIN || y == INT64_MIN) return (x == INT64_MIN) - (y == INT64_MIN);
      return (x > y) - (x < y);
    }
    case B2ND_DTYPE_STRING:
      for (size_t j = 0; j < width; j += 4) {
        LOAD(uint32_t);
        if (x != y) return (x > y) - (x < y);
        a += 4; b += 4;
      }
      return 0;
    case B2ND_DTYPE_BYTES: return memcmp(a, b, width);
    case B2ND_SORT_LONGDOUBLE: {
      LOAD(long double);
      if (isnan(x) || isnan(y)) return !!isnan(x) - !!isnan(y);
      return (x > y) - (x < y);
    }
    case B2ND_SORT_CLONGDOUBLE:
    case B2ND_DTYPE_COMPLEX64:
    case B2ND_DTYPE_COMPLEX128: {
      unsigned lane = type == B2ND_SORT_CLONGDOUBLE ? B2ND_SORT_LONGDOUBLE :
                          width == 8 ? B2ND_DTYPE_FLOAT32 : B2ND_DTYPE_FLOAT64;
      int real = key_cmp(a, b, lane, width/2);
      return real ? real : key_cmp(a+width/2, b+width/2, lane, width/2);
    }
    default: {
      double u, v;
      if (width == 8) { LOAD(double); u = x; v = y; }
      else if (width == 4) { LOAD(float); u = x; v = y; }
      else { LOAD(uint16_t); u = b2nd_widen_half(x); v = b2nd_widen_half(y); }
      return u > v ? 1 : u < v ? -1 : (int)(isnan(u) != 0) - (int)(isnan(v) != 0);
    }
  }
#undef LOAD
#undef CMP
}

typedef struct {
  b2nd_view_t values;
  const int64_t *ids;
  int64_t first;
  uint8_t *out;
  int64_t *positions;
  int rc;
} run_sort;

static void order_part(void *ptr) {
  run_sort *j = ptr;
  size_t n = (size_t)j->values.shape[0], w = j->values.itemsize;
  b2nd_view_t keys[2] = {j->values,
    {.base=j->ids, .capacity=n*8, .dtype=B2ND_DTYPE_INT64, .ndim=1, .itemsize=8, .shape={(int64_t)n}, .strides={8}}};
  j->rc = b2nd_argsort_views(keys, NULL, j->ids ? 2 : 1, j->positions, n*8, n*16);
  if (j->rc < 0) return;
  const uint8_t *data = (const uint8_t *)j->values.base + j->values.offset;
  for (size_t i = 0; i < n; i++) {
    size_t r = (size_t)j->positions[i];
    memcpy(j->out + i*w, data + r*w, w);
    j->positions[i] = j->ids ? j->ids[r] : j->first + (int64_t)r;
  }
}

static void merge_run(unsigned type, size_t w, const uint8_t *a, const int64_t *ia, size_t na,
                      const uint8_t *b, const int64_t *ib, size_t nb, uint8_t *out, int64_t *pos) {
  size_t i = 0, j = 0;
  while (i < na && j < nb) {
    int cmp = key_cmp(a + i*w, b + j*w, type, w);
    if (cmp < 0 || (!cmp && ia[i] <= ib[j])) {
      memcpy(out, a+i*w, w);
      *pos++ = ia[i++];
    } else {
      memcpy(out, b+j*w, w);
      *pos++ = ib[j++];
    }
    out += w;
  }
  if (i < na) { memcpy(out, a+i*w, (na-i)*w); memcpy(pos, ia+i, (na-i)*8); }
  if (j < nb) { memcpy(out, b+j*w, (nb-j)*w); memcpy(pos, ib+j, (nb-j)*8); }
}

typedef struct {
  const uint8_t *a, *b;
  const int64_t *ia, *ib;
  uint8_t *keys;
  int64_t *positions;
  size_t na, nb, first, last, w;
  unsigned type;
} merge_part;

/* Find how many left-hand keys belong in the first rank outputs. Equal
 * pairs from the left run stay first across worker boundaries. */
static size_t merge_cut(const merge_part *m, size_t rank) {
  size_t lo = rank > m->nb ? rank-m->nb : 0, hi = rank < m->na ? rank : m->na;
  while (lo < hi) {
    size_t i = lo + (hi-lo)/2, j = rank-i-1;
    int cmp = key_cmp(m->a+i*m->w, m->b+j*m->w, m->type, m->w);
    if (cmp < 0 || (!cmp && m->ia[i] <= m->ib[j])) lo = i+1;
    else hi = i;
  }
  return lo;
}

static void merge_range(void *ptr) {
  const merge_part *m = ptr;
  size_t a = merge_cut(m, m->first), b = m->first-a;
  size_t end = merge_cut(m, m->last);
  merge_run(m->type, m->w, m->a+a*m->w, m->ia+a, end-a, m->b+b*m->w, m->ib+b,
            m->last-end-b, m->keys, m->positions);
}

static size_t index_bound(const uint8_t *base, size_t n, size_t stride, unsigned type, size_t w,
                          const void *key, bool right) {
  size_t lo = 0;
  while (lo < n) {
    size_t i = lo + (n-lo)/2;
    int cmp = key_cmp(base + i*stride, key, type, w);
    if (cmp < 0 || (!cmp && right)) lo = i+1;
    else n = i;
  }
  return lo;
}

int b2nd_order_run(const b2nd_index_run_t *input, int64_t first, int16_t workers,
                   void *keys, int64_t *positions, size_t n) {
  if (!input || workers < 1 || (n && (!keys || !positions)) || n > SIZE_MAX / 16)
    return BLOSC2_ERROR_INVALID_PARAM;
  const b2nd_view_t *v = &input->keys;
  unsigned type = (unsigned)v->dtype;
  size_t w = v->itemsize;
  if (!index_type(type, w) || v->ndim != 1 || v->byte_order || v->offset > v->capacity ||
      v->shape[0] != (int64_t)n || n > (v->capacity - v->offset) / w ||
      (n && (!v->base || (uintptr_t)v->base > UINTPTR_MAX - v->capacity)) ||
      (n > 1 && (uint64_t)v->strides[0] != w) ||
      (!input->positions && n && first > INT64_MAX - (int64_t)(n-1)) ||
      b2nd_memory_overlap(keys, n*w, positions, n*8) ||
      b2nd_memory_overlap(keys, n*w, v->base, v->capacity) ||
      b2nd_memory_overlap(positions, n*8, v->base, v->capacity) ||
      b2nd_memory_overlap(keys, n*w, input, sizeof(*input)) ||
      b2nd_memory_overlap(positions, n*8, input, sizeof(*input)) ||
      (input->positions && (b2nd_memory_overlap(keys, n*w, input->positions, n*8) ||
                            b2nd_memory_overlap(positions, n*8, input->positions, n*8))))
    return BLOSC2_ERROR_INVALID_PARAM;
  if (!n) return 1;
  run_sort jobs[32];
  size_t parts = 1;
  bool odd = false;
  while (parts < 32 && 2*parts <= (size_t)workers && 2*parts <= n/16384) {
    parts *= 2;
    odd = !odd;
  }
  uint8_t *tmp = parts > 1 ? malloc(n*w) : NULL;
  int64_t *ids = parts > 1 ? malloc(n*8) : NULL;
  if (parts > 1 && (!tmp || !ids)) { free(tmp); free(ids); return BLOSC2_ERROR_MEMORY_ALLOC; }
  uint8_t *src = odd ? tmp : keys, *dst = odd ? keys : tmp;
  int64_t *in = odd ? ids : positions, *out = odd ? positions : ids;
  size_t length = 1 + (n-1)/parts;
  for (size_t j = 0; j < parts; j++) {
    size_t start = j*length;
    jobs[j] = (run_sort){.values=input->keys, .ids=input->positions ? input->positions + start : NULL,
                         .first=input->positions ? 0 : first+(int64_t)start,
                         .out=src + start*w, .positions=in+start};
    jobs[j].values.offset += start*w;
    jobs[j].values.shape[0] = (int64_t)(length < n-start ? length : n-start);
  }
  int rc = blosc2_run_parallel((int16_t)parts, order_part, sizeof(*jobs), jobs);
  for (size_t j = 0; j < parts; j++) if (jobs[j].rc < 0) rc = jobs[j].rc;
  size_t range = length;
  while (rc >= 0 && length < n) {
    merge_part merges[32];
    for (size_t j = 0; j < parts; j++) {
      size_t start = j*range, lo = start - start % (2*length);
      size_t mid = lo + length < n ? lo + length : n;
      size_t hi = mid + length < n ? mid + length : n;
      size_t stop = start + range < n ? start + range : n;
      merges[j] = (merge_part){src+lo*w, src+mid*w, in+lo, in+mid, dst+start*w, out+start,
                               mid-lo, hi-mid, start-lo, stop-lo, w, type};
    }
    rc = blosc2_run_parallel((int16_t)parts, merge_range, sizeof(*merges), merges);
    uint8_t *data_swap = src; src = dst; dst = data_swap;
    int64_t *id_swap = in; in = out; out = id_swap;
    length *= 2;
  }
  free(tmp); free(ids);
  return rc < 0 ? rc : (int)parts;
}

/* Keep a bounded window for each sorted run, including append sidecars. */
typedef struct {
  b2nd_array_t *values, *indices;
  int64_t *ids;
  uint8_t *keys;
  size_t end, next, length;
} index_reader;

static int load_window(index_reader *r, size_t lanes, size_t width, unsigned type) {
  size_t remaining = (size_t)r->indices->nitems - r->end;
  r->next = 0;
  r->length = remaining < lanes ? remaining : lanes;
  if (!r->length) return 0;
  int64_t start = (int64_t)r->end, n = (int64_t)r->length;
  r->end += r->length;
  int64_t stop = (int64_t)r->end;
  int rc = b2nd_get_slice_cbuffer(r->indices, &start, &stop, r->ids, &n, n * 8);
  if (rc < 0 || !width) return rc;
  rc = b2nd_get_slice_cbuffer(r->values, &start, &stop, r->keys, &n, n * (int64_t)width);
  if (rc < 0 || type == B2ND_DTYPE_BYTES) return rc;
  /* Put numeric keys and UTF-32 units in lexicographic byte order. */
  if ((type & ~B2ND_SORT_SWAPPED) == B2ND_DTYPE_STRING) {
    const uint16_t one = 1;
    if ((*(const uint8_t *)&one != 0) != ((type & B2ND_SORT_SWAPPED) != 0)) {
      for (size_t i = 0; i < r->length * width; i += 4) {
        uint8_t *s = r->keys + i;
        uint8_t a = s[0], b = s[1];
        s[0] = s[3]; s[1] = s[2]; s[2] = b; s[3] = a;
      }
    }
    return 0;
  }
#if ME_ARGSORT_REFINE_API >= 3
  for (size_t i = 0; i < r->length; ++i) {
    int64_t order = 0, scratch;
    uint64_t key;
    uint8_t *p = r->keys + i * width;
    if (extended_order(type)) {
      if (width != 16) return BLOSC2_ERROR_INVALID_PARAM;
      uint64_t hi = extended_key(type, p, false), lo = extended_key(type, p, true);
      for (size_t j = 8; j-- > 0; hi >>= 8, lo >>= 8) { p[j] = (uint8_t)hi; p[j+8] = (uint8_t)lo; }
      continue;
    }
    if (!me_argsort_refine_key(type, p, 1, &order, &scratch, &key)) return BLOSC2_ERROR_INVALID_PARAM;
    for (size_t j = width; j-- > 0; key >>= 8) p[j] = (uint8_t)key;
  }
  return 0;
#else
  return BLOSC2_ERROR_INVALID_PARAM;
#endif
}

static void swap_index_units(uint8_t *p, size_t bytes, size_t step) {
  for (size_t i = 0; i < bytes; i += step) {
    for (size_t j = 0; j < step/2; j++) {
      uint8_t tmp = p[i+j];
      p[i+j] = p[i+step-1-j];
      p[i+step-1-j] = tmp;
    }
  }
}

int b2nd_merge_index_runs(b2nd_array_t *left, b2nd_array_t *left_ids,
                          b2nd_array_t *right, b2nd_array_t *right_ids,
                          b2nd_exec_dtype_t dtype, b2nd_array_t *out, b2nd_array_t *positions) {
  b2nd_array_t *arrays[] = {left, left_ids, right, right_ids, out, positions};
  for (size_t i = 0; i < 6; i++) {
    b2nd_array_t *a = arrays[i];
    if (!a || !a->sc || a->ndim != 1 || a->nitems < 0 || (uint64_t)a->nitems > SIZE_MAX ||
        a->shape[0] != a->nitems || (i%2 && a->sc->typesize != 8) ||
        (i%2 && arrays[i-1]->nitems != a->nitems)) return BLOSC2_ERROR_INVALID_PARAM;
    if (i >= 4) {
      for (size_t k = 0; k < i; k++)
        if (b2nd_array_may_alias(arrays[k], a)) return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  unsigned type = (unsigned)dtype & ~B2ND_SORT_SWAPPED;
  size_t w = (size_t)out->sc->typesize, n = (size_t)out->nitems;
  if (out->sc->typesize <= 0 || !index_type(type, w) || left->sc->typesize != out->sc->typesize ||
      right->sc->typesize != out->sc->typesize || left->nitems != out->nitems-right->nitems)
    return BLOSC2_ERROR_INVALID_PARAM;
  if (!n) return 0;
  size_t lanes = (size_t)out->chunkshape[0];
  if (lanes > n) lanes = n;
  if (!lanes || w > SIZE_MAX/3-8 || lanes > SIZE_MAX/(3*(8+w))) return BLOSC2_ERROR_INVALID_PARAM;
  size_t unit = type == B2ND_DTYPE_STRING ? 4 : w;
  bool swap = type != B2ND_DTYPE_BYTES && (dtype & B2ND_SORT_SWAPPED);
  int64_t *ids = malloc(lanes*3*(8+w));
  if (!ids) return BLOSC2_ERROR_MEMORY_ALLOC;
  uint8_t *keys = (uint8_t *)(ids + 3*lanes);
  index_reader runs[] = {{.values=left, .indices=left_ids, .ids=ids+lanes, .keys=keys+lanes*w},
                         {.values=right, .indices=right_ids, .ids=ids+2*lanes, .keys=keys+2*lanes*w}};
  int rc = 0;
  for (size_t start = 0; start < n;) {
    size_t count = n-start < lanes ? n-start : lanes;
    for (size_t used = 0; used < count;) {
      /* Only consume a prefix for which neither unseen window can contribute. */
      size_t take = count-used;
      for (size_t k = 0; k < 2; k++) {
        index_reader *r = runs+k;
        if (r->next == r->length && r->end < (size_t)r->indices->nitems) {
          rc = load_window(r, lanes, w, B2ND_DTYPE_BYTES);
          if (rc < 0) goto done;
          if (swap) swap_index_units(r->keys, r->length*w, unit);
        }
        if (r->end < (size_t)r->indices->nitems && take > r->length-r->next) take = r->length-r->next;
      }
      index_reader *a = runs, *b = runs+1;
      merge_part m = {.a=a->keys+a->next*w, .b=b->keys+b->next*w, .ia=a->ids+a->next,
                      .ib=b->ids+b->next, .na=a->length-a->next, .nb=b->length-b->next,
                      .w=w, .type=type};
      size_t cut = merge_cut(&m, take);
      merge_run(type, w, m.a, m.ia, cut, m.b, m.ib, take-cut, keys+used*w, ids+used);
      a->next += cut;
      b->next += take-cut;
      used += take;
    }
    if (swap) swap_index_units(keys, count*w, unit);
    int64_t first = (int64_t)start, len = (int64_t)count, stop = first+len;
    rc = b2nd_set_slice_cbuffer(keys, &len, (int64_t)(count*w), &first, &stop, out);
    if (rc < 0) break;
    rc = b2nd_set_slice_cbuffer(ids, &len, len*8, &first, &stop, positions);
    if (rc < 0) break;
    start += count;
  }
done:
  free(ids);
  return rc;
}

#if ME_ARGSORT_REFINE_API >= 3
/* Short ties share a decoded record cache. Large ties can spend the whole
 * remaining budget on the existing in-memory or external sort. */
typedef struct {
  b2nd_field_reader_t *reader;
  uint8_t *scratch;
  size_t capacity;
} tie_workspace;

static void close_ties(tie_workspace *w) {
  b2nd_field_reader_free(w->reader);
  free(w->scratch);
  *w = (tie_workspace){0};
}

static int sort_ties(tie_workspace *w, b2nd_array_t *array, const size_t *offsets,
                     const b2nd_exec_dtype_t *types, size_t nkeys, int64_t *ids, size_t n, size_t budget) {
  size_t stride = (size_t)array->sc->typesize, width = 8;
  for (size_t k = 0; k < nkeys; ++k)
    if (sort_width(types[k]) > width) width = sort_width(types[k]);
  size_t cost = 24 + sizeof(size_t) + stride + width;
  size_t capacity = (budget - (size_t)array->sc->chunksize) / cost;
  if (capacity > 65536) capacity = 65536;
  if (capacity > (size_t)array->nitems) capacity = (size_t)array->nitems;
  if (n > capacity) {
    close_ties(w);
    return b2nd_argsort_subset(array, offsets, types, nkeys, ids, n, ids, n * 8, budget);
  }
  if (!w->reader) {
    int rc = b2nd_field_reader_open_matrix(array, stride, budget - capacity * cost, &w->reader);
    if (rc < 0) return rc;
    w->scratch = malloc(capacity * cost);
    if (!w->scratch) return BLOSC2_ERROR_MEMORY_ALLOC;
    w->capacity = capacity;
  }
  int64_t *order = (int64_t *)w->scratch, *tmp = order + w->capacity;
  uint64_t *keys = (uint64_t *)(tmp + w->capacity);
  size_t *indices = (size_t *)(keys + w->capacity);
  uint8_t *field = (uint8_t *)(indices + w->capacity), *records = field + w->capacity * width;
  for (size_t i = 0; i < n; ++i) {
    order[i] = (int64_t)i;
    indices[i] = (size_t)ids[i];
  }
  int rc = b2nd_field_reader_read(w->reader, indices, n, records, n * stride);
  if (rc < 0) return rc;
  for (size_t k = nkeys; k-- > 0;) {
    size_t width = sort_width(types[k]);
    for (size_t i = 0; i < n; ++i)
      memcpy(field + i * width, records + i * stride + offsets[k], width);
    if (!refine_key(types[k], field, n, order, tmp, keys))
      return BLOSC2_ERROR_INVALID_PARAM;
  }
  for (size_t i = 0; i < n; ++i) ids[i] = (int64_t)indices[order[i]];
  return 0;
}
#endif

static int compare_id(const void *p, const void *q) {
  int64_t a = *(const int64_t *)p, b = *(const int64_t *)q;
  return (a > b) - (a < b);
}

typedef struct {
  size_t chunk, start, count, dest;
} lookup_match;

typedef struct {
  const b2nd_index_query_t *q;
  const b2nd_index_source_t *run;
  b2nd_span_reader_t values, ids, segments;
  b2nd_index_result_t *result;
  lookup_match *matches;
  size_t n, step, total, selected;
  bool gather;
  int rc;
} lookup_job;

static size_t index_chunks(size_t size, size_t span) {
  return size ? 1 + (size-1)/span : 0;
}

static bool missing_key(const void *src, unsigned type) {
  if (type == B2ND_SORT_LONGDOUBLE) { long double x; memcpy(&x, src, sizeof(x)); return isnan(x); }
  if (type == B2ND_SORT_CLONGDOUBLE)
    return missing_key(src, B2ND_SORT_LONGDOUBLE) ||
           missing_key((const uint8_t *)src + sizeof(long double), B2ND_SORT_LONGDOUBLE);
  if (type == B2ND_DTYPE_COMPLEX64 || type == B2ND_DTYPE_COMPLEX128) {
    unsigned lane = type == B2ND_DTYPE_COMPLEX64 ? B2ND_DTYPE_FLOAT32 : B2ND_DTYPE_FLOAT64;
    return missing_key(src, lane) || missing_key((const uint8_t *)src+b2nd_numeric_width((int)lane), lane);
  }
  if (type == B2ND_SORT_TIME64) { int64_t v; memcpy(&v, src, 8); return v == INT64_MIN; }
  if (type == B2ND_SORT_FLOAT16) { uint16_t v; memcpy(&v, src, 2); return (v & 0x7fff) > 0x7c00; }
  if (type == B2ND_DTYPE_FLOAT32) { uint32_t v; memcpy(&v, src, 4); return (v & 0x7fffffff) > 0x7f800000; }
  if (type == B2ND_DTYPE_FLOAT64) {
    uint64_t v;
    memcpy(&v, src, 8);
    return (v & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000);
  }
  return false;
}

static bool intersects(const b2nd_index_query_t *q, const uint8_t *start, const uint8_t *end) {
  const b2nd_index_range_t *r = &q->range;
  if (r->lower && !missing_key(end, q->dtype)) {
    int cmp = key_cmp(end, r->lower, q->dtype, q->itemsize);
    if (cmp < 0 || (!cmp && !r->lower_inclusive)) return false;
  }
  if (r->upper && !missing_key(start, q->dtype)) {
    int cmp = key_cmp(start, r->upper, q->dtype, q->itemsize);
    if (cmp > 0 || (!cmp && !r->upper_inclusive)) return false;
  }
  return true;
}

static size_t span_len(const b2nd_span_input *in, size_t width, size_t start, size_t n) {
  size_t limit = width < 1048576 ? 1048576/width : 1;
  if (in->array) {
    size_t items = (size_t)in->array->chunkshape[0];
    if (items - start%items < limit) limit = items - start%items;
  }
  return n < limit ? n : limit;
}

int b2nd_summary_candidates(const b2nd_span_input *src, b2nd_exec_dtype_t dtype, size_t w,
                            const b2nd_index_range_t *range, uint8_t *mask, size_t capacity) {
  if (!src || !range || !summary_type(dtype, w) || w > (SIZE_MAX-1)/2 || src->count > capacity ||
      (src->count && !mask)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t stride = 2*w+1, budget = SIZE_MAX;
  if (src->count > SIZE_MAX/stride ||
      (src->data && b2nd_memory_overlap(src->data, src->count*stride, mask, src->count)))
    return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_index_query_t q = {.dtype=dtype, .itemsize=w, .range=*range};
  b2nd_span_reader_t input = {0};
  int rc = b2nd_open_span(&input, src, stride, &budget);
  for (size_t start = 0; !rc && start < src->count;) {
    size_t n = span_len(src, stride, start, src->count-start);
    const uint8_t *p;
    rc = b2nd_read_span(&input, start, n, &p);
    if (rc < 0) break;
    for (size_t i = 0; i < n; i++, p += stride)
      mask[start+i] = !(p[2*w] & B2ND_SUMMARY_EMPTY) && intersects(&q, p, p+w);
    start += n;
  }
  b2nd_close_span(&input);
  return rc;
}

static void fold_bounds(unsigned type, size_t w, uint8_t *dst, const uint8_t *lo, const uint8_t *hi) {
  bool empty = dst[2*w] & B2ND_SUMMARY_EMPTY;
  if (empty || key_cmp(lo, dst, type, w) <= 0) memcpy(dst, lo, w);
  if (empty || key_cmp(hi, dst+w, type, w) >= 0) memcpy(dst+w, hi, w);
  dst[2*w] &= B2ND_SUMMARY_HAS_NAN;
}

static void summarize_span(const b2nd_summary_request_t *q, uint8_t *dst, const uint8_t *p,
                           size_t n, const uint8_t *valid, size_t nvalid) {
  size_t w = q->itemsize;
  unsigned type = q->dtype;
  if (!valid && !q->sentinel && type <= B2ND_DTYPE_FLOAT64) {
    uint64_t lo, hi;
    uint8_t a[8], b[8];
    if (me_extrema_span((me_dtype)type, p, n, 0, false, true, &lo) &&
        me_extrema_span((me_dtype)type, p, n, 0, false, false, &hi) &&
        me_reduce_store_scalar((me_dtype)type, lo, a) && me_reduce_store_scalar((me_dtype)type, hi, b) &&
        !missing_key(a, type) && !missing_key(b, type)) {
      fold_bounds(type, w, dst, a, b);
      return;
    }
  }
  for (size_t i = 0; i < n; i++, p += w) {
    if ((i < nvalid && !valid[i]) || (q->sentinel && !key_cmp(p, q->sentinel, type, w))) continue;
    if (missing_key(p, type)) {
      dst[2*w] &= (uint8_t)~B2ND_SUMMARY_ALL_NULL;
      dst[2*w] |= B2ND_SUMMARY_HAS_NAN;
    }
    else fold_bounds(type, w, dst, p, p);
  }
}

/* A table can have capacity beyond the logical tail. Fold only complete
 * summaries. Rows in the straddling segment come from the live column. */
static int summary_prefix(const b2nd_summary_request_t *q, uint8_t *dst, size_t *start) {
  size_t n = q->count / q->prefix_len, w = q->itemsize, stride = 2*w+1, budget = SIZE_MAX;
  if (q->prefix.count < n) return BLOSC2_ERROR_INVALID_PARAM;
  memset(dst, 0, stride);
  dst[2*w] = B2ND_SUMMARY_EMPTY | B2ND_SUMMARY_ALL_NULL;
  b2nd_span_reader_t reader = {0};
  int rc = b2nd_open_span(&reader, &q->prefix, stride, &budget);
  for (size_t i = 0; !rc && i < n;) {
    size_t count = span_len(&q->prefix, stride, i, n-i);
    const uint8_t *p;
    rc = b2nd_read_span(&reader, i, count, &p);
    if (rc < 0) break;
    for (size_t k = 0; k < count; k++, p += stride) {
      dst[2*w] |= p[2*w] & B2ND_SUMMARY_HAS_NAN;
      if (!(p[2*w] & B2ND_SUMMARY_ALL_NULL)) dst[2*w] &= (uint8_t)~B2ND_SUMMARY_ALL_NULL;
      if (!(p[2*w] & B2ND_SUMMARY_EMPTY)) fold_bounds(q->dtype, w, dst, p, p+w);
    }
    i += count;
  }
  b2nd_close_span(&reader);
  *start = n*q->prefix_len;
  return rc;
}

static int sorted_bounds(const b2nd_summary_request_t *q, const b2nd_summary_level_t *level,
                         b2nd_span_reader_t *input) {
  size_t w = q->itemsize;
  uint8_t *out = level->records;
  for (size_t i = 0; i < q->count; out += 2*w) {
    size_t n = q->count-i < level->segment_len ? q->count-i : level->segment_len;
    const uint8_t *lo, *hi;
    int rc = b2nd_read_span(input, i, 1, &lo);
    if (rc < 0) return rc;
    memcpy(out, lo, w);
    rc = b2nd_read_span(input, i+n-1, 1, &hi);
    if (rc < 0) return rc;
    if (q->values.data && missing_key(hi, q->dtype) && !missing_key(out, q->dtype)) {
      size_t stop = index_bound(lo, n, w, q->dtype, w, hi, false);
      if (stop) hi = lo+(stop-1)*w;
    }
    memcpy(out+w, hi, w);
    i += n;
  }
  return 0;
}

int b2nd_summarize(const b2nd_summary_request_t *q, const b2nd_summary_level_t *levels, size_t nlevels) {
  if (!q || !levels || !nlevels || !summary_type(q->dtype, q->itemsize) || q->itemsize > (SIZE_MAX-1)/2 ||
      q->count > q->values.count || q->values.count > SIZE_MAX/q->itemsize ||
      (q->sorted && (q->sentinel || b2nd_span_bound(&q->valid))) ||
      (q->prefix_len && (q->sorted || nlevels != 1 || levels[0].segment_len < q->count)))
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t w = q->itemsize, stride = 2*w + (size_t)!q->sorted;
  if (q->prefix.count > SIZE_MAX/stride) return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t l = 0; l < nlevels; l++) {
    const b2nd_summary_level_t *dst = levels+l;
    if (!dst->segment_len || (q->count && !dst->records) ||
        index_chunks(q->count, dst->segment_len) > dst->capacity/stride ||
        (q->values.data && b2nd_memory_overlap(dst->records, dst->capacity, q->values.data, q->values.count*w)) ||
        (q->valid.data && b2nd_memory_overlap(dst->records, dst->capacity, q->valid.data, q->valid.count)) ||
        (q->prefix.data && b2nd_memory_overlap(dst->records, dst->capacity, q->prefix.data, q->prefix.count*stride)) ||
        (q->sentinel && b2nd_memory_overlap(dst->records, dst->capacity, q->sentinel, w)))
      return BLOSC2_ERROR_INVALID_PARAM;
    for (size_t j = 0; j < l; j++)
      if (b2nd_memory_overlap(dst->records, dst->capacity, levels[j].records, levels[j].capacity))
        return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (!q->count) return 0;
  size_t start = 0, budget = SIZE_MAX;
  int rc = q->prefix_len ? summary_prefix(q, levels->records, &start) : 0;
  if (rc < 0 || start == q->count) return rc;
  b2nd_span_reader_t values = {0}, valid = {0};
  rc = b2nd_open_span(&values, &q->values, w, &budget);
  if (!rc) rc = b2nd_open_span(&valid, &q->valid, 1, &budget);
  if (q->sorted) {
    for (size_t l = 0; !rc && l < nlevels; l++) rc = sorted_bounds(q, levels+l, &values);
  }
  while (!q->sorted && !rc && start < q->count) {
    size_t n = span_len(&q->values, w, start, q->count-start);
    size_t nv = start < q->valid.count ? q->valid.count - start : 0;
    if (nv > n) nv = n;
    const uint8_t *p, *mask = NULL;
    rc = b2nd_read_span(&values, start, n, &p);
    if (!rc && nv) rc = b2nd_read_span(&valid, start, nv, &mask);
    if (rc < 0) break;
    for (size_t l = 0; l < nlevels; l++) {
      size_t len = levels[l].segment_len;
      for (size_t off = 0; off < n;) {
        size_t row = start+off, k = len-row%len;
        if (k > n-off) k = n-off;
        uint8_t *dst = (uint8_t *)levels[l].records+(row/len)*stride;
        if (row%len == 0) {
          memset(dst, 0, stride);
          dst[2*w] = B2ND_SUMMARY_EMPTY | B2ND_SUMMARY_ALL_NULL;
        }
        summarize_span(q, dst, p+off*w, k, off < nv ? mask+off : NULL, off < nv ? nv-off : 0);
        off += k;
      }
    }
    start += n;
  }
  b2nd_close_span(&values);
  b2nd_close_span(&valid);
  return rc;
}

/* Within a candidate chunk the segment bounds and the keys are ordered.
 * A tail of NaNs or NaTs sorts last but never satisfies a comparison. */
static int lookup_chunk(lookup_job *j, lookup_match *m) {
  const b2nd_index_source_t *r = j->run;
  const b2nd_index_query_t *q = j->q;
  unsigned type = q->dtype;
  size_t w = q->itemsize, chunk = r->chunk_len, seg = r->segment_len;
  size_t start = m->chunk * chunk, n = r->keys.count - start;
  if (n > chunk) n = chunk;
  const uint8_t *p;
  const b2nd_index_range_t *range = &q->range;
  if (seg) {
    size_t s = index_chunks(n, seg), off = m->chunk * index_chunks(chunk, seg);
    int rc = b2nd_read_span(&j->segments, off, s, &p);
    if (rc < 0) return rc;
    size_t lo = range->lower ? index_bound(p+w, s, 2*w, type, w, range->lower, !range->lower_inclusive) : 0;
    size_t hi = range->upper ? index_bound(p, s, 2*w, type, w, range->upper, range->upper_inclusive) : s;
    if (lo >= hi) return 0;
    j->selected += hi-lo;
    start += lo*seg;
    n = (hi == s ? n : hi*seg) - lo*seg;
  }
  int rc = b2nd_read_span(&j->values, start, n, &p);
  if (rc < 0) return rc;
  size_t lo = range->lower ? index_bound(p, n, w, type, w, range->lower, !range->lower_inclusive) : 0;
  size_t hi = range->upper ? index_bound(p, n, w, type, w, range->upper, range->upper_inclusive) : n;
  if (hi && missing_key(p+(hi-1)*w, type))
    hi = index_bound(p, hi, w, type, w, p+(hi-1)*w, false);
  m->start = start + lo;
  m->count = hi > lo ? hi-lo : 0;
  return 0;
}

static uint64_t index_id(const uint8_t *p, size_t w) {
  if (w == 1) return *p;
  if (w == 2) { uint16_t v; memcpy(&v, p, 2); return v; }
  if (w == 4) { uint32_t v; memcpy(&v, p, 4); return v; }
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

static int gather_ids(lookup_job *j, const lookup_match *m) {
  if (!m->count) return 0;
  const uint8_t *p;
  int rc = b2nd_read_span(&j->ids, m->start, m->count, &p);
  if (rc < 0) return rc;
  size_t w = j->run->id_width, buckets = j->q->buckets;
  size_t base = j->q->local ? m->chunk * j->run->chunk_len : 0;
  size_t limit = buckets ? buckets : j->total - base;
  if (j->q->local && limit > j->run->chunk_len) limit = j->run->chunk_len;
  for (size_t i = 0; i < m->count; i++, p += w) {
    uint64_t id = index_id(p, w);
    if (id >= limit) return BLOSC2_ERROR_DATA;
    if (buckets) j->result->mask[m->chunk*buckets + id] = 1;
    else j->result->positions[m->dest+i] = (int64_t)(base + id);
  }
  return 0;
}

static void lookup_worker(void *arg) {
  lookup_job *j = arg;
  for (size_t i = 0; i < j->n; i += j->step) {
    lookup_match *m = &j->matches[i];
    j->rc = j->gather ? gather_ids(j, m) : lookup_chunk(j, m);
    if (j->rc < 0) break;
  }
}

#define LOOKUP_WORKERS 16
#define LOOKUP_TRY(call) do { int rc_ = (call); if (rc_ < 0) return rc_; } while (0)

static int reserve_ids(b2nd_index_result_t *result, size_t *capacity, size_t total) {
  if (result->count > *capacity) {
    size_t size = *capacity > total/2 ? total : 2 * *capacity;
    if (size < result->count) size = result->count;
    if (size > SIZE_MAX / 8) size = result->count;
    if (size > SIZE_MAX / 8) return BLOSC2_ERROR_MEMORY_ALLOC;
    int64_t *new_ids = realloc(result->positions, size * 8);
    if (!new_ids) return BLOSC2_ERROR_MEMORY_ALLOC;
    result->positions = new_ids;
    *capacity = size;
  }
  return 0;
}

static int lookup_batch(lookup_job *jobs, size_t workers, lookup_match *m, size_t n, size_t *capacity) {
  b2nd_index_result_t *result = jobs->result;
  if (workers > n) workers = n;
  if (workers > result->workers) result->workers = workers;
  for (size_t i = 0; i < workers; i++) {
    jobs[i].matches = m+i;
    jobs[i].n = n-i;
    jobs[i].step = workers;
    jobs[i].selected = 0;
    jobs[i].gather = false;
  }
  LOOKUP_TRY(blosc2_run_parallel((int16_t)workers, lookup_worker, sizeof(*jobs), jobs));
  for (size_t i = 0; i < workers; i++) {
    if (jobs[i].rc < 0) return jobs[i].rc;
    result->candidate_segments += jobs[i].selected;
    jobs[i].gather = true;
  }
  result->candidate_chunks += n;
  if (!jobs->q->buckets) {
    for (size_t i = 0; i < n; i++) {
      m[i].dest = result->count;
      if (m[i].count > jobs->total - result->count) return BLOSC2_ERROR_DATA;
      result->count += m[i].count;
    }
    LOOKUP_TRY(reserve_ids(result, capacity, jobs->total));
  }
  LOOKUP_TRY(blosc2_run_parallel((int16_t)workers, lookup_worker, sizeof(*jobs), jobs));
  for (size_t i = 0; i < workers; i++) if (jobs[i].rc < 0) return jobs[i].rc;
  return 0;
}

static int lookup_candidates(lookup_job *jobs, size_t workers, b2nd_span_reader_t *bounds,
                             b2nd_span_reader_t *ends, size_t *capacity, lookup_match *matches) {
  const b2nd_index_source_t *r = jobs->run;
  const b2nd_index_query_t *q = jobs->q;
  size_t chunks = index_chunks(r->keys.count, r->chunk_len);
  size_t stride = ends->src ? q->itemsize : 2*q->itemsize;
  for (size_t first = 0; first < chunks;) {
    size_t count = chunks-first > 1024 ? 1024 : chunks-first;
    const uint8_t *a = NULL, *b = NULL;
    if (bounds->src) {
      LOOKUP_TRY(b2nd_read_span(bounds, first, count, &a));
      if (ends->src) {
        LOOKUP_TRY(b2nd_read_span(ends, first, count, &b));
      } else b = a + q->itemsize;
    }
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
      if (a && !intersects(q, a+i*stride, b+i*stride)) continue;
      matches[n++] = (lookup_match){.chunk=first+i};
    }
    if (n) LOOKUP_TRY(lookup_batch(jobs, workers, matches, n, capacity));
    first += count;
  }
  return 0;
}

static bool index_parallel_input(const b2nd_span_input *in) {
  blosc2_dparams dp;
  if (in->read) return false;
  if (!in->array) return true;
  blosc2_schunk *sc = in->array->sc;
  return sc && b2nd_parallel_fields(sc) && sc->dctx &&
         blosc2_ctx_get_dparams(sc->dctx, &dp) == 0 && !dp.postfilter;
}

static int lookup_run(const b2nd_index_query_t *q, const b2nd_index_source_t *r, size_t total,
                      b2nd_index_result_t *result, size_t *capacity) {
  size_t w = q->itemsize, idw = r->id_width, n = r->keys.count;
  if (!r->chunk_len || n != r->ids.count || (idw != 1 && idw != 2 && idw != 4 && idw != 8))
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t chunks = index_chunks(n, r->chunk_len);
  bool bounds = b2nd_span_bound(&r->chunks), ends = b2nd_span_bound(&r->ends);
  if ((bounds && r->chunks.count != chunks) || (ends && (!bounds || r->ends.count != chunks)) ||
      (n && !!r->segment_len != b2nd_span_bound(&r->segments))) return BLOSC2_ERROR_INVALID_PARAM;
  if (!n) return 0;
  if (r->segment_len) {
    size_t row = index_chunks(r->chunk_len, r->segment_len);
    size_t last = index_chunks(n-(chunks-1)*r->chunk_len, r->segment_len);
    if (chunks > SIZE_MAX/row ||
        (r->segments.count != chunks*row && r->segments.count != (chunks-1)*row+last))
      return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (q->buckets) {
    if (chunks > SIZE_MAX/q->buckets) return BLOSC2_ERROR_INVALID_PARAM;
    result->count = chunks*q->buckets;
    result->mask = calloc(result->count, 1);
    if (!result->mask) return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  size_t budget = q->decode_budget;
  b2nd_span_reader_t starts = {0}, stops = {0};
  lookup_job jobs[LOOKUP_WORKERS] = {0};
  lookup_match *matches = malloc((chunks < 1024 ? chunks : 1024)*sizeof(*matches));
  if (!matches) return BLOSC2_ERROR_MEMORY_ALLOC;
  blosc2_pthread_mutex_t lock;
  bool locked = false;
  size_t workers = (size_t)q->workers;
  if (workers > LOOKUP_WORKERS) workers = LOOKUP_WORKERS;
  if (workers > chunks/8) workers = chunks/8;
  const b2nd_span_input *inputs[] = {&r->keys, &r->ids, &r->segments};
  size_t widths[] = {w, idw, 2*w};
  int rc = 0;
  if (bounds) rc = b2nd_open_span(&starts, &r->chunks, ends ? w : 2*w, &budget);
  if (!rc && ends) rc = b2nd_open_span(&stops, &r->ends, w, &budget);
  if (rc < 0) goto done;
  for (size_t i = 0; i < 3; i++)
    if (!index_parallel_input(inputs[i])) workers = 1;
  if (!workers) workers = 1;
  for (size_t i = 0; i < workers; i++) {
    size_t available = budget;
    jobs[i] = (lookup_job){.q=q, .run=r, .result=result, .total=total};
    b2nd_span_reader_t *readers[] = {&jobs[i].values, &jobs[i].ids, &jobs[i].segments};
    for (size_t k = 0; k < (r->segment_len ? 3u : 2u); k++) {
      rc = b2nd_open_span(readers[k], inputs[k], widths[k], &budget);
      if (rc < 0) goto done;
    }
    if (!i && available != budget && workers > available/(available-budget))
      workers = available/(available-budget);
    if (!i && workers > 1) {
      if (blosc2_pthread_mutex_init(&lock, NULL)) { rc = BLOSC2_ERROR_FAILURE; goto done; }
      locked = true;
    }
    for (size_t k = 0; k < 3; k++) {
      if (!readers[k]->reader || !index_parallel_input(inputs[k])) continue;
      rc = b2nd_field_reader_private_decoder(readers[k]->reader);
      if (rc < 0) goto done;
      if (locked) b2nd_field_reader_set_fetch_lock(readers[k]->reader, &lock);
    }
  }
  rc = lookup_candidates(jobs, workers, &starts, &stops, capacity, matches);
done:
  for (size_t i = 0; i < workers; i++) {
    b2nd_close_span(&jobs[i].values);
    b2nd_close_span(&jobs[i].ids);
    b2nd_close_span(&jobs[i].segments);
  }
  if (locked) blosc2_pthread_mutex_destroy(&lock);
  b2nd_close_span(&starts);
  b2nd_close_span(&stops);
  free(matches);
  return rc;
}

#undef LOOKUP_TRY
#undef LOOKUP_WORKERS

/* A bitmap makes dense selections linear. Sparse selections should cost
 * space proportional to the matches even on a multi-billion-row store. */
static int position_order(int64_t *ids, size_t count, size_t total) {
  size_t i = 1;
  while (i < count && ids[i-1] < ids[i]) i++;
  if (i >= count) return 0;
  size_t bytes = index_chunks(total, 8);
  uint8_t *bits = bytes <= count*8 ? calloc(bytes, 1) : NULL;
  if (!bits) {
    qsort(ids, count, 8, compare_id);
    for (i = 1; i < count; i++) if (ids[i-1] == ids[i]) return BLOSC2_ERROR_DATA;
    return 0;
  }
  for (i = 0; i < count; i++) bits[ids[i]/8] |= (uint8_t)(1u << (ids[i]%8));
  size_t used = 0;
  for (i = 0; i < bytes; i++) {
    unsigned mask = bits[i];
    for (size_t j = 0; mask; mask >>= 1, j++)
      if (mask & 1u) ids[used++] = (int64_t)(8*i+j);
  }
  free(bits);
  return used == count ? 0 : BLOSC2_ERROR_DATA;
}

int b2nd_mask_positions(const b2nd_span_input *mask, size_t data_chunks, b2nd_index_result_t *out) {
  if (!out) return BLOSC2_ERROR_INVALID_PARAM;
  *out = (b2nd_index_result_t){0};
  if (!mask) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_span_reader_t reader = {0};
  size_t budget = SIZE_MAX, capacity = 0;
  int rc = b2nd_open_span(&reader, mask, 1, &budget);
  if (rc < 0) return rc;
  size_t limit = data_chunks && data_chunks <= SIZE_MAX/500 ? data_chunks*500 : SIZE_MAX;
  if (limit < 50000) limit = 50000;
  for (size_t i = 0; i < mask->count;) {
    size_t n = mask->count - i;
    if (n > 65536) n = 65536;
    const uint8_t *live;
    rc = b2nd_read_span(&reader, i, n, &live);
    if (rc < 0) break;
    size_t start = out->count;
    for (size_t j = 0; j < n; j++) out->count += live[j] != 0;
    if (out->count >= limit) { rc = 1; break; }
    rc = reserve_ids(out, &capacity, mask->count);
    if (rc < 0) break;
    if (out->count != start) {
      for (size_t j = 0; j < n; j++) if (live[j]) out->positions[start++] = (int64_t)(i+j);
    }
    i += n;
  }
  b2nd_close_span(&reader);
  if (rc) b2nd_index_free(out);
  return rc;
}

int b2nd_mark_rows(b2nd_array_t *out, const int64_t *ids, size_t count) {
  if (!out || !out->sc || out->ndim != 1 || out->sc->typesize != 1 ||
      out->chunkshape[0] <= 0 || count > SIZE_MAX / 8 || (!ids && count))
    return BLOSC2_ERROR_INVALID_PARAM;
  if (!count) return 0;
  bool ordered = true;
  for (size_t i = 0; i < count; i++) {
    if (ids[i] < 0 || ids[i] >= out->nitems) return BLOSC2_ERROR_INVALID_PARAM;
    if (i && ids[i-1] > ids[i]) ordered = false;
  }
  int64_t *copy = NULL;
  if (!ordered) {
    copy = malloc(count * 8);
    if (!copy) return BLOSC2_ERROR_MEMORY_ALLOC;
    memcpy(copy, ids, count * 8);
    qsort(copy, count, 8, compare_id);
    ids = copy;
  }
  int64_t chunk = out->chunkshape[0];
  uint8_t *buf = malloc((size_t)chunk);
  int rc = buf ? 0 : BLOSC2_ERROR_MEMORY_ALLOC;
  for (size_t i = 0; !rc && i < count;) {
    int64_t start = ids[i] / chunk * chunk;
    int64_t n = out->nitems - start < chunk ? out->nitems - start : chunk;
    int64_t stop = start + n;
    rc = b2nd_get_slice_cbuffer(out, &start, &stop, buf, &n, n);
    if (rc < 0) break;
    while (i < count && ids[i] < stop) buf[ids[i++] - start] = 1;
    rc = b2nd_set_slice_cbuffer(buf, &n, n, &start, &stop, out);
  }
  free(buf);
  free(copy);
  return rc;
}

int b2nd_index_quantize(void *keys, size_t n, b2nd_exec_dtype_t type, unsigned bits) {
  if ((!keys && n) || type < B2ND_DTYPE_INT8 || type > B2ND_DTYPE_FLOAT64 || bits > 8)
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t w = b2nd_numeric_width(type);
  if (n > SIZE_MAX / w) return BLOSC2_ERROR_INVALID_PARAM;
  if (!bits || !n) return 0;
  const uint16_t one = 1;
  uint8_t mask = (uint8_t)((1u << bits) - 1);
  size_t low = *(const uint8_t *)&one ? 0 : w - 1;
  uint8_t *p = keys;
  for (size_t i = 0; i < n; i++, p += w) {
    /* For negative floats, increasing the magnitude rounds down. Equal
     * signed zeros must stay equal to keep a stable run sorted. */
    if (type == B2ND_DTYPE_FLOAT32) {
      uint32_t v;
      memcpy(&v, p, sizeof(v));
      if (!(v << 1) || (v << 1) >= UINT32_C(0xff000000)) continue;
      if (v >> 31) { p[low] |= mask; continue; }
    } else if (type == B2ND_DTYPE_FLOAT64) {
      uint64_t v;
      memcpy(&v, p, sizeof(v));
      if (!(v << 1) || (v << 1) >= UINT64_C(0xffe0000000000000)) continue;
      if (v >> 63) { p[low] |= mask; continue; }
    }
    p[low] &= (uint8_t)~mask;
  }
  return 0;
}

void b2nd_index_free(b2nd_index_result_t *result) {
  if (!result) return;
  free(result->positions);
  free(result->mask);
  *result = (b2nd_index_result_t){0};
}

int b2nd_index_lookup(const b2nd_index_query_t *q, b2nd_index_result_t *result) {
  if (!result) return BLOSC2_ERROR_INVALID_PARAM;
  *result = (b2nd_index_result_t){0};
  if (!q || !q->runs || !q->nruns || q->workers < 1 || !index_type(q->dtype, q->itemsize) ||
      q->itemsize > SIZE_MAX/2 || ((q->local || q->buckets) && q->nruns > 1) ||
      (q->local && q->buckets)) return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_index_query_t rounded;
  uint8_t lower[8];
  if (q->lossy_bits) {
    if (!q->buckets || q->itemsize > sizeof(lower) ||
        q->dtype < B2ND_DTYPE_INT8 || q->dtype > B2ND_DTYPE_FLOAT64 || q->lossy_bits > 8)
      return BLOSC2_ERROR_INVALID_PARAM;
    if (q->range.lower) {
      rounded = *q;
      memcpy(lower, q->range.lower, q->itemsize);
      /* Older indexes round negative zero to a negative subnormal. */
      if (q->dtype == B2ND_DTYPE_FLOAT32 && !key_cmp(lower, (const uint8_t *)&(float){0}, q->dtype, 4))
        memcpy(lower, &(uint32_t){UINT32_C(0x80000001)}, 4);
      if (q->dtype == B2ND_DTYPE_FLOAT64 && !key_cmp(lower, (const uint8_t *)&(double){0}, q->dtype, 8))
        memcpy(lower, &(uint64_t){UINT64_C(0x8000000000000001)}, 8);
      b2nd_index_quantize(lower, 1, q->dtype, q->lossy_bits);
      rounded.range.lower = lower;
      rounded.range.lower_inclusive = true;
      q = &rounded;
    }
  }
  size_t total = 0, capacity = 0;
  for (size_t i = 0; i < q->nruns; i++) {
    if (q->runs[i].keys.count > (size_t)INT64_MAX - total) return BLOSC2_ERROR_INVALID_PARAM;
    total += q->runs[i].keys.count;
  }
  int rc = 0;
  for (size_t i = 0; i < q->nruns && !rc; i++)
    rc = lookup_run(q, &q->runs[i], total, result, &capacity);
  if (!rc && !q->buckets) rc = position_order(result->positions, result->count, total);
  if (rc < 0) b2nd_index_free(result);
  return rc;
}

int b2nd_argsort_indexed(b2nd_array_t *array, b2nd_array_t *const *values, b2nd_array_t *const *indices,
                         size_t nruns, b2nd_exec_dtype_t primary, const size_t *offsets,
                         const b2nd_exec_dtype_t *types, size_t nkeys, const int64_t *subset,
                         size_t count, int64_t *out, size_t capacity, size_t *written, size_t budget) {
  if (!array || !array->sc || array->ndim != 1 || array->nitems < 0 || !written ||
      (uint64_t)array->nitems > SIZE_MAX || (!subset && count != (size_t)array->nitems) ||
      !values || !indices || !nruns || nruns > budget / sizeof(index_reader) ||
      (count && (!out || subset == out || count > capacity / sizeof(*out))) ||
      (nkeys && (!types || !offsets))) return BLOSC2_ERROR_INVALID_PARAM;
  *written = 0;
#if ME_ARGSORT_REFINE_API >= 3
  tie_workspace ties = {0};
  if (array->sc->typesize <= 0) return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t i = 0; i < nkeys; ++i) {
    size_t w = sort_width(types[i]);
    if (!w || w > (size_t)array->sc->typesize || offsets[i] > (size_t)array->sc->typesize - w)
      return BLOSC2_ERROR_INVALID_PARAM;
  }
#endif
  size_t total = 0, width = 0;
  for (size_t i = 0; i < nruns; ++i) {
    b2nd_array_t *ids = indices[i], *v = values[i];
    if (!ids || !v || !ids->sc || !v->sc || v->ndim != 1 || ids->ndim != 1 ||
        ids->nitems != v->nitems || ids->nitems < 0 || v->sc->typesize <= 0 ||
        ids->sc->typesize != 8 || (uint64_t)ids->nitems > (size_t)array->nitems - total ||
        (i && (size_t)v->sc->typesize != width)) return BLOSC2_ERROR_INVALID_PARAM;
    total += (size_t)ids->nitems;
    width = (size_t)v->sc->typesize;
  }
  if (total != (size_t)array->nitems) return BLOSC2_ERROR_INVALID_PARAM;
  if (!count) return 0;
  if (nruns == 1 && !nkeys) width = 0;  /* Filter positions without reading keys. */
  if (width && primary != B2ND_DTYPE_BYTES) {
    if (((unsigned)primary & ~B2ND_SORT_SWAPPED) == B2ND_DTYPE_STRING) {
      if (width % 4) return BLOSC2_ERROR_INVALID_PARAM;
    }
#if ME_ARGSORT_REFINE_API >= 3
    else if (sort_width(primary) != width) return BLOSC2_ERROR_INVALID_PARAM;
#else
    else return BLOSC2_ERROR_INVALID_PARAM;
#endif
  }
  budget -= nruns * sizeof(index_reader);
  if (budget < width) return BLOSC2_ERROR_INVALID_PARAM;
  budget -= width;
  int rc = BLOSC2_ERROR_INVALID_PARAM;
  int64_t *unordered = NULL;
  uint8_t *memory = NULL;
  index_reader *runs = NULL;
  if (subset) {
    bool sorted = true;
    for (size_t i = 0; i < count; ++i) {
      if (subset[i] < 0 || subset[i] >= array->nitems) return BLOSC2_ERROR_INVALID_INDEX;
      if (i && subset[i] < subset[i - 1]) sorted = false;
    }
    if (!sorted) {
      if (count > budget / 8) return BLOSC2_ERROR_MEMORY_ALLOC;
      unordered = malloc(count * 8);
      if (!unordered) return BLOSC2_ERROR_MEMORY_ALLOC;
      budget -= count * 8;
      memcpy(unordered, subset, count * 8);
      qsort(unordered, count, 8, compare_id);
      subset = unordered;
    }
  }
  size_t reserved = nkeys ? (size_t)array->sc->chunksize : 0;
  if (reserved > budget) goto done;
  size_t lanes = (budget - reserved) / nruns / (8 + width) / (nkeys ? 2 : 1);
  if (!lanes) goto done;
  if (lanes > 16384) lanes = 16384;
  if (lanes > total) lanes = total;
  if (!lanes) goto done;
  size_t scratch = nruns * lanes * (8 + width);
  budget -= scratch;
  rc = BLOSC2_ERROR_MEMORY_ALLOC;
  memory = malloc(scratch + width);
  runs = calloc(nruns, sizeof(*runs));
  if (!memory || !runs) goto done;
  uint8_t *previous = memory + scratch;
  for (size_t i = 0; i < nruns; ++i) {
    runs[i].values = values[i];
    runs[i].indices = indices[i];
    runs[i].ids = (int64_t *)memory + i * lanes;
    runs[i].keys = memory + nruns * lanes * 8 + i * lanes * width;
    rc = load_window(&runs[i], lanes, width, (unsigned)primary);
    if (rc < 0) goto done;
  }
  size_t group = 0, used = 0;
  for (;;) {
    index_reader *first = NULL;
    const uint8_t *key = NULL;
    int64_t id = 0;
    for (size_t i = 0; i < nruns; ++i) {
      index_reader *r = runs + i;
      if (r->next == r->length) continue;
      const uint8_t *candidate = r->keys + r->next * width;
      int cmp = first ? memcmp(candidate, key, width) : -1;
      if (cmp < 0 || (cmp == 0 && r->ids[r->next] < id)) {
        first = r;
        key = candidate;
        id = r->ids[r->next];
      }
    }
    if (nkeys && used > group && (!first || memcmp(key, previous, width))) {
      if (used - group > 1) {
#if ME_ARGSORT_REFINE_API >= 3
        rc = sort_ties(&ties, array, offsets, types, nkeys, out + group, used - group, budget);
#else
        rc = b2nd_argsort_subset(array, offsets, types, nkeys, out + group, used - group,
                                 out + group, (used - group) * 8, budget);
#endif
        if (rc < 0) goto done;
      }
      group = used;
    }
    if (!first) break;
    if (id < 0 || id >= array->nitems) { rc = BLOSC2_ERROR_INVALID_INDEX; goto done; }
    if (!subset || bsearch(&id, subset, count, 8, compare_id)) {
      if (used == count) { rc = BLOSC2_ERROR_INVALID_INDEX; goto done; }
      if (nkeys && used == group) memcpy(previous, key, width);
      out[used++] = id;
    }
    if (++first->next == first->length) {
      rc = load_window(first, lanes, width, (unsigned)primary);
      if (rc < 0) goto done;
    }
  }
  *written = used;
  rc = 0;
done:
#if ME_ARGSORT_REFINE_API >= 3
  close_ties(&ties);
#endif
  free(memory);
  free(runs);
  free(unordered);
  return rc;
}
