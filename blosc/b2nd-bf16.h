/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#ifndef B2ND_BF16_H
#define B2ND_BF16_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Nonzero magnitudes outside [2^-31, 2^33) use the widening kernel. Within
 * this window even cancellation leaves normal FP32 products and partial sums. */
enum { BFDOT_MIN_EXP = 96, BFDOT_EXP_LIMIT = 160 };
#ifdef __aarch64__
#include <arm_neon.h>
static inline uint16x8_t exceptional_bf16(uint16x8_t bits) {
  uint16x8_t mag = vandq_u16(bits, vdupq_n_u16(0x7fff));
  uint16x8_t delta = vsubq_u16(mag, vdupq_n_u16(BFDOT_MIN_EXP << 7));
  return vbicq_u16(mag, vcltq_u16(delta, vdupq_n_u16((BFDOT_EXP_LIMIT - BFDOT_MIN_EXP) << 7)));
}

static inline bool bf16_vector_safe(const uint8_t *x, size_t n) {
  uint16x8_t exceptional = vdupq_n_u16(0);
  size_t i = 0;
  for (; n - i >= 8; i += 8) {
    uint16x8_t words;
    memcpy(&words, x + (size_t)i * 2, sizeof(words));
    exceptional = vorrq_u16(exceptional, exceptional_bf16(words));
  }
  if (i < n) {
    uint16x8_t tail = vdupq_n_u16(0);
    memcpy(&tail, x + (size_t)i * 2, (size_t)(n - i) * 2);
    exceptional = vorrq_u16(exceptional, exceptional_bf16(tail));
  }
  return vmaxvq_u16(exceptional) == 0;
}

#else
static inline bool bf16_vector_safe(const uint8_t *x, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    uint16_t bits;
    memcpy(&bits, x + 2*i, 2);
    unsigned exp = (bits >> 7) & 255;
    if ((bits & 0x7fff) && (exp < BFDOT_MIN_EXP || exp >= BFDOT_EXP_LIMIT)) return false;
  }
  return true;
}
#endif
#endif
