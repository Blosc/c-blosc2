/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/
#ifndef B2ND_SORT_H
#define B2ND_SORT_H

#include "b2nd_exec.h"
#include "miniexpr_reduce.h"
#include <float.h>
#include <math.h>
#include <string.h>

static bool extended_order(unsigned type) {
  return (type & ~B2ND_SORT_SWAPPED) == B2ND_SORT_LONGDOUBLE;
}

static size_t sort_width(b2nd_exec_dtype_t key) {
#if ME_ARGSORT_REFINE_API >= 3
  if (extended_order(key) || ((unsigned)key & ~B2ND_SORT_SWAPPED) == B2ND_SORT_ISNAN_LONGDOUBLE)
    return sizeof(long double);
  return me_order_itemsize((unsigned)key);
#else
  return key >= B2ND_DTYPE_BOOL && key <= B2ND_DTYPE_FLOAT64 ? b2nd_numeric_width(key) : 0;
#endif
}

/* Use the value, not padding bytes. A 15-bit exponent and 112 fraction
 * bits accommodate both x87 extended and IEEE binary128. */
static uint64_t extended_key(unsigned type, const uint8_t *p, bool low) {
  long double x;
  if (type & B2ND_SORT_SWAPPED) {
    for (size_t j = 0; j < sizeof(x); ++j) ((uint8_t *)&x)[j] = p[sizeof(x)-j-1];
  } else memcpy(&x, p, sizeof(x));
  if ((type & ~B2ND_SORT_SWAPPED) == B2ND_SORT_ISNAN_LONGDOUBLE) return !!isnan(x);
  if (isnan(x)) return UINT64_MAX;
  uint64_t hi = UINT64_C(0x8000000000000000), lo = 0;
  if (isinf(x)) hi |= UINT64_C(0x7fff000000000000);
  else if (x != 0) {
    int exponent;
    long double m = frexpl(fabsl(x), &exponent);
    int biased = exponent - LDBL_MIN_EXP + 1;
    if (biased < 1) {
      m = ldexpl(m, biased - 1);
      biased = 0;
    }
    long double top = ldexpl(m, 49);
    uint64_t part = (uint64_t)top;
    hi |= ((uint64_t)biased << 48) | (part & UINT64_C(0xffffffffffff));
    if (low) lo = (uint64_t)ldexpl(top - (long double)part, 64);
  }
  uint64_t word = low ? lo : hi;
  return x < 0 ? ~word : word;
}

static bool refine_key(b2nd_exec_dtype_t key, const void *values, size_t count,
                       int64_t *order, int64_t *scratch, uint64_t *keys) {
#if ME_ARGSORT_REFINE_API >= 3
  if (extended_order(key) || ((unsigned)key & ~B2ND_SORT_SWAPPED) == B2ND_SORT_ISNAN_LONGDOUBLE) {
    for (int low = extended_order(key); low >= 0; --low) {
      for (size_t i = 0; i < count; ++i)
        keys[i] = extended_key(key, (const uint8_t *)values + i*sizeof(long double), low != 0);
      if (!me_argsort_refine(ME_UINT64, keys, count, order, scratch, keys)) return false;
    }
    return true;
  }
  return me_argsort_refine_key((unsigned)key, values, count, order, scratch, keys);
#else
  return me_argsort_refine((me_dtype)key, values, count, order, scratch, keys);
#endif
}

#endif
