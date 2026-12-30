/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#ifndef B2ND_F16_H
#define B2ND_F16_H

#include "miniexpr_types.h"
#include <stdint.h>
#include <string.h>

/* Preserve signed zero and NaN payloads, including on hosts without FP16. */
static inline float b2nd_widen_half(uint16_t h) {
  uint32_t exp = (h >> 10) & 31, frac = h & 1023;
  if (!exp && frac) {
    exp = 113;
    while (frac < 1024) { frac <<= 1; --exp; }
    frac -= 1024;
  } else if (exp) {
    exp = exp == 31 ? 255 : exp + 112;
  }
  uint32_t bits = ((uint32_t)(h & 0x8000) << 16) | (exp << 23) | (frac << 13);
  float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static inline uint16_t b2nd_narrow_half(float value, unsigned *flags) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  uint32_t exp = (bits >> 23) & 255, frac = bits & 0x7fffff;
  uint16_t sign = (uint16_t)((bits >> 16) & 0x8000);
  if (exp == 255) {
    uint32_t payload = frac >> 13;
    return (uint16_t)(sign | 0x7c00 | (frac && !payload ? 1 : payload));
  }
  if (exp < 102) {
    if (exp || frac) *flags |= ME_FP_UNDERFLOW;
    return sign;
  }
  uint32_t half = 0x7c00;
  if (exp < 143) {
    unsigned shift = exp < 113 ? 126 - exp : 13;
    if (exp < 113) frac |= 0x800000;
    half = (exp < 113 ? 0 : (exp - 112) << 10) | (frac >> shift);
    uint32_t mid = 1u << (shift - 1), remainder = frac & (2 * mid - 1);
    half += remainder > mid || (remainder == mid && (half & 1));
    if (half < 1024 && remainder) *flags |= ME_FP_UNDERFLOW;
  }
  if (half == 0x7c00) *flags |= ME_FP_OVERFLOW;
  return (uint16_t)(sign | half);
}
#endif
