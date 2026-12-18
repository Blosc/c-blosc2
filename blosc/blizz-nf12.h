/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#ifndef BLOSC_NF12_H
#define BLOSC_NF12_H
#include "blosc2.h"
#include <string.h>
#if defined(__aarch64__) && !defined(__AARCH64EB__)
#include <arm_neon.h>
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

/* Version 1, little endian: version, exponent base, 12-byte groups,
 * 16-byte verbatim escapes, then 0..7 unencoded words. */
typedef struct {
  const uint8_t *groups, *escapes, *tail;
  int ngroups, nescapes, ntail, base;
} nf12_block;

static inline uint16_t nf12_load16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }

static inline uint32_t nf12_load32(const uint8_t *p) {
  return nf12_load16(p) | (uint32_t)nf12_load16(p + 2) << 16;
}

static inline int nf12_open(nf12_block *b, const uint8_t *src, int size, int raw) {
  if (raw < 0 || raw % 2 || size < 2 || src[0] != 1 || src[1] < 1 || src[1] > 239) return BLOSC2_ERROR_DATA;
  b->ngroups = raw / 16;
  b->ntail = (raw % 16) / 2;
  int extra = size - 2 - 12 * b->ngroups - 2 * b->ntail;
  if (extra < 0 || extra % 16 || extra / 16 > b->ngroups) return BLOSC2_ERROR_DATA;
  b->nescapes = extra / 16;
  b->base = src[1];
  b->groups = src + 2;
  b->escapes = b->groups + (size_t)12 * b->ngroups;
  b->tail = b->escapes + extra;
  return 0;
}

#if defined(__APPLE__) && defined(__aarch64__) && !defined(__AARCH64EB__)
/* Four consecutive 12-byte slots. An escape sends the caller to unpack8. */
static inline bool nf12_dense32(const uint8_t *g, uint16x8_t base, uint16x8_t words[4]) {
  const uint8x16_t meta_index = {0, 1, 2, 3, 12, 13, 14, 15, 24, 25, 26, 27, 36, 37, 38, 39};
  const uint8x16_t low_index = {4, 5, 6, 7, 8, 9, 10, 11, 16, 17, 18, 19, 20, 21, 22, 23};
  const uint8x16x3_t slots = {{vld1q_u8(g), vld1q_u8(g + 16), vld1q_u8(g + 32)}};
  uint8x16_t m = vqtbl3q_u8(slots, meta_index);
  if (!vminvq_u32(vreinterpretq_u32_u8(m))) return false;
  uint8x16_t even = vandq_u8(m, vdupq_n_u8(0x87));
  uint8x16_t odd =
      vorrq_u8(vandq_u8(vshrq_n_u8(m, 3), vdupq_n_u8(7)), vandq_u8(vshlq_n_u8(m, 1), vdupq_n_u8(0x80)));
  uint8x16_t hi = vzip1q_u8(even, odd), lo = vqtbl3q_u8(slots, low_index);
  words[0] = vaddq_u16(base, vreinterpretq_u16_u8(vzip1q_u8(lo, hi)));
  words[1] = vaddq_u16(base, vreinterpretq_u16_u8(vzip2q_u8(lo, hi)));
  hi = vzip2q_u8(even, odd);
  lo = vqtbl3q_u8(slots, vaddq_u8(low_index, vdupq_n_u8(24)));
  words[2] = vaddq_u16(base, vreinterpretq_u16_u8(vzip1q_u8(lo, hi)));
  words[3] = vaddq_u16(base, vreinterpretq_u16_u8(vzip2q_u8(lo, hi)));
  return true;
}
#endif

/* Return native BF16 bit patterns. One zero 32-bit group marker is reserved. */
static inline int nf12_unpack8(const nf12_block *b, const uint8_t *g, uint16_t words[8]) {
  if (nf12_load32(g) == 0) {
    uint32_t index = nf12_load32(g + 4);
    if (index >= (uint32_t)b->nescapes) return BLOSC2_ERROR_DATA;
    const uint8_t *p = b->escapes + (size_t)index * 16;
    for (int i = 0; i < 8; ++i)
      words[i] = nf12_load16(p + i * 2);
  } else {
#if defined(__aarch64__) && !defined(__AARCH64EB__)
    uint8x8_t m = vreinterpret_u8_u32(vdup_n_u32(nf12_load32(g)));
    uint8x8_t even = vand_u8(m, vdup_n_u8(0x87));
    uint8x8_t odd =
        vorr_u8(vand_u8(vshr_n_u8(m, 3), vdup_n_u8(7)), vand_u8(vshl_n_u8(m, 1), vdup_n_u8(0x80)));
    uint8x8_t hi = vzip_u8(even, odd).val[0];
    uint16x8_t relative = vorrq_u16(vmovl_u8(vld1_u8(g + 4)), vshll_n_u8(hi, 8));
    vst1q_u16(words, vaddq_u16(relative, vdupq_n_u16((uint16_t)(b->base << 7))));
#elif defined(__SSE2__) || defined(_M_X64)
    __m128i m = _mm_cvtsi32_si128((int)nf12_load32(g));
    __m128i even = _mm_and_si128(m, _mm_set1_epi8((char)0x87));
    __m128i odd = _mm_or_si128(_mm_and_si128(_mm_srli_epi16(m, 3), _mm_set1_epi8(7)),
                                _mm_and_si128(_mm_slli_epi16(m, 1), _mm_set1_epi8((char)0x80)));
    __m128i hi = _mm_unpacklo_epi8(even, odd);
    __m128i lo = _mm_loadl_epi64((const __m128i*)(g + 4));
    __m128i relative = _mm_unpacklo_epi8(lo, hi);
    _mm_storeu_si128((__m128i*)words, _mm_add_epi16(relative, _mm_set1_epi16((short)(b->base << 7))));
#else
    for (int i = 0; i < 4; ++i) {
      unsigned m = g[i];
      unsigned even = ((m & 0x80) << 8) | ((m & 7) << 8) | g[4 + 2 * i];
      unsigned odd = ((m & 0x40) << 9) | ((m & 0x38) << 5) | g[5 + 2 * i];
      words[2 * i] = (uint16_t)(even + (b->base << 7));
      words[2 * i + 1] = (uint16_t)(odd + (b->base << 7));
    }
#endif
  }
  return 0;
}

int nf12_encode(const uint8_t *src, int32_t size, uint8_t *dst, int32_t cap);
int nf12_decode(const uint8_t *src, int32_t size, uint8_t *dst, int32_t raw);
#endif
