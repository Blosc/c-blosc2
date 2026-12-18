/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "blizz-nf12.h"

static inline bool nf12_pack8(const uint8_t *p, int base, uint8_t *slot) {
  /* Testing the high four relative exponent bits catches both underflow and offsets above 15. */
#if defined(__aarch64__) && !defined(__AARCH64EB__)
  uint16x8_t words = vreinterpretq_u16_u8(vld1q_u8(p));
  uint16x8_t base_bits = vdupq_n_u16((uint16_t)(base << 7));
  uint16x8_t relative = vsubq_u16(words, base_bits);
  if (vmaxvq_u16(vandq_u16(relative, vdupq_n_u16(0x7800)))) return false;
  /* Each high-byte pair contributes two signs and two 3-bit exponent fields. */
  uint16x4_t pairs = vreinterpret_u16_u8(vshrn_n_u16(relative, 8));
  uint16x4_t meta = vorr_u16(vand_u16(pairs, vdup_n_u16(0x87)),
                             vand_u16(vshr_n_u16(pairs, 5), vdup_n_u16(0x38)));
  meta = vorr_u16(meta, vand_u16(vshr_n_u16(pairs, 9), vdup_n_u16(0x40)));
  uint32_t marker = vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(meta, meta))), 0);
  if (marker == 0) return false;
  memcpy(slot, &marker, sizeof(marker));
  vst1_u8(slot + 4, vmovn_u16(relative));
  return true;
#elif defined(__SSE2__) || defined(_M_X64)
  __m128i words = _mm_loadu_si128((const __m128i*)p);
  __m128i relative = _mm_sub_epi16(words, _mm_set1_epi16((short)(base << 7)));
  __m128i outside = _mm_and_si128(relative, _mm_set1_epi16(0x7800));
  if (_mm_movemask_epi8(_mm_cmpeq_epi16(outside, _mm_setzero_si128())) != 0xffff) return false;
  __m128i hi = _mm_srli_epi16(relative, 8);
  __m128i pairs = _mm_packus_epi16(hi, hi);
  __m128i meta = _mm_or_si128(_mm_and_si128(pairs, _mm_set1_epi16(0x87)),
                              _mm_and_si128(_mm_srli_epi16(pairs, 5), _mm_set1_epi16(0x38)));
  meta = _mm_or_si128(meta, _mm_and_si128(_mm_srli_epi16(pairs, 9), _mm_set1_epi16(0x40)));
  uint32_t marker = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(meta, meta));
  if (marker == 0) return false;
  memcpy(slot, &marker, sizeof(marker));
  __m128i lo = _mm_and_si128(relative, _mm_set1_epi16(255));
  _mm_storel_epi64((__m128i*)(slot + 4), _mm_packus_epi16(lo, lo));
  return true;
#else
  for (int i = 0; i < 4; ++i) {
    unsigned a = nf12_load16(p + 4 * i), b = nf12_load16(p + 4 * i + 2);
    unsigned ea = ((a >> 7) & 255u) - (unsigned)base;
    unsigned eb = ((b >> 7) & 255u) - (unsigned)base;
    if (ea > 15 || eb > 15) return false;
    slot[i] = (uint8_t)(((a >> 8) & 0x80) | ((b >> 9) & 0x40) | (ea >> 1) | ((eb >> 1) << 3));
    slot[4 + 2 * i] = (uint8_t)((a & 127) | (ea << 7));
    slot[5 + 2 * i] = (uint8_t)((b & 127) | (eb << 7));
  }
  return nf12_load32(slot) != 0;
#endif
}

int nf12_encode(const uint8_t *src, int32_t size, uint8_t *dst, int32_t cap) {
  if (size < 0 || size % 2) return BLOSC2_ERROR_CODEC_PARAM;
  int misses = 0;
  int groups = size / 16, tail = size % 16;
  /* Independent tallies on Arm avoid repeated updates to the same counters. */
#if defined(__aarch64__) && !defined(__AARCH64EB__)
  enum { LANES = 4 };
#else
  enum { LANES = 1 };
#endif
  int votes[LANES][241] = {{0}};
  /* Each eligible group votes for one contiguous interval of exponent bases. */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang loop unroll_count(4)
#endif
  for (int g = 0; g < groups; ++g) {
    const uint8_t *p = src + 16 * g;
#if defined(__aarch64__) && !defined(__AARCH64EB__)
    uint16x8_t words = vreinterpretq_u16_u8(vld1q_u8(p));
    uint8x8_t exponents = vshrn_n_u16(words, 7);
    int low = vminv_u8(exponents), high = vmaxv_u8(exponents);
    int sign = vmaxvq_u16(words) >> 15;
#elif defined(__SSE2__) || defined(_M_X64)
    __m128i words = _mm_loadu_si128((const __m128i*)p);
    __m128i exps = _mm_and_si128(_mm_srli_epi16(words, 7), _mm_set1_epi16(255));
    /* Reduce maxima of the exponents and their complements in parallel. */
    __m128i range = _mm_packus_epi16(exps, _mm_xor_si128(exps, _mm_set1_epi16(255)));
    range = _mm_max_epu8(range, _mm_srli_epi64(range, 32));
    range = _mm_max_epu8(range, _mm_srli_epi64(range, 16));
    range = _mm_max_epu8(range, _mm_srli_epi64(range, 8));
    int high = _mm_cvtsi128_si32(range) & 255;
    int low = 255 - (_mm_extract_epi16(range, 4) & 255);
    int sign = _mm_movemask_epi8(words) & 0xaaaa;
#else
    int low = 255, high = 0, sign = 0;
    for (int i = 0; i < 8; ++i) {
      unsigned word = nf12_load16(p + i * 2);
      int exp = (word >> 7) & 255;
      if (exp < low) low = exp;
      if (exp > high) high = exp;
      sign |= word >> 15;
    }
#endif
    int first = high > 16 ? high - 15 : 1;
    int last = low < 239 ? low : 239;
    /* All-positive groups with all relative exponents 0 or 1 collide with the marker. */
    if (!sign && last > high - 2) last = high - 2;
    if (first <= last) {
      int *lane = votes[g % LANES];
      lane[first]++;
      lane[last + 1]--;
    } else if (++misses * 4 >= groups) {
      /* Each mandatory escape costs 16 bytes, wiping out four groups' savings. */
      return 0;
    }
  }
  for (int i = 1; i <= 239; ++i) {
    for (int j = 1; j < LANES; ++j) votes[0][i] += votes[j][i];
  }
  int best = 0, base = 1, count = 0;
  for (int i = 1; i <= 239; ++i) {
    count += votes[0][i];
    if (count > best) {
      best = count;
      base = i;
    }
  }
  int64_t total = 2 + 12LL * groups + 16LL * (groups - best) + tail;
  if (total >= size || total > cap) return 0;
  dst[0] = 1;
  dst[1] = (uint8_t)base;
  uint8_t *escapes = dst + 2 + 12 * groups;
  unsigned index = 0;
  for (int g = 0; g < groups; ++g) {
    uint8_t *slot = dst + 2 + 12 * g;
    const uint8_t *p = src + 16 * g;
    if (!nf12_pack8(p, base, slot)) {
      memset(slot, 0, 12);
      for (int i = 0; i < 4; ++i)
        slot[4 + i] = (uint8_t)(index >> (8 * i));
      memcpy(escapes + (size_t)16 * index++, p, 16);
    }
  }
  memcpy(escapes + (size_t)16 * index, src + 16 * groups, tail);
  return (int)total;
}

int nf12_decode(const uint8_t *src, int32_t size, uint8_t *dst, int32_t raw) {
  nf12_block b;
  int rc = nf12_open(&b, src, size, raw);
  if (rc < 0) return rc;
  for (int g = 0; g < b.ngroups; ++g) {
#if defined(__APPLE__) && defined(__aarch64__) && !defined(__AARCH64EB__)
    uint16x8_t four[4];
    if (b.ngroups - g >= 4 && nf12_dense32(b.groups + 12 * g, vdupq_n_u16((uint16_t)(b.base << 7)), four)) {
      memcpy(dst + 16 * g, four, sizeof(four));
      g += 3;
      continue;
    }
#endif
    uint16_t words[8];
    rc = nf12_unpack8(&b, b.groups + 12 * g, words);
    if (rc < 0) return rc;
    const uint16_t one = 1;
    if (*(const uint8_t *)&one) {
      memcpy(dst + 16 * g, words, sizeof(words));
      continue;
    }
    for (int i = 0; i < 8; ++i) {
      dst[16 * g + 2 * i] = (uint8_t)words[i];
      dst[16 * g + 2 * i + 1] = (uint8_t)(words[i] >> 8);
    }
  }
  memcpy(dst + 16 * b.ngroups, b.tail, 2 * b.ntail);
  return raw;
}
