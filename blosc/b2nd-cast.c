/*********************************************************************
  Copyright (c) 2026 Blosc Development Team
  License: BSD 3-Clause (see LICENSE.txt)
**********************************************************************/

#include "b2nd-cast.h"
#include "b2nd_exec.h"
#include "b2nd-f16.h"

#include <math.h>

/* The public B2ND dtype IDs and me_dtype share numeric ordering. */
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_AUTO == (int)ME_AUTO, dtype_auto);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_BOOL == (int)ME_BOOL, dtype_bool);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_INT8 == (int)ME_INT8, dtype_int8);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_INT16 == (int)ME_INT16, dtype_int16);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_INT32 == (int)ME_INT32, dtype_int32);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_INT64 == (int)ME_INT64, dtype_int64);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_UINT8 == (int)ME_UINT8, dtype_uint8);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_UINT16 == (int)ME_UINT16, dtype_uint16);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_UINT32 == (int)ME_UINT32, dtype_uint32);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_UINT64 == (int)ME_UINT64, dtype_uint64);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_FLOAT32 == (int)ME_FLOAT32, dtype_float32);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_FLOAT64 == (int)ME_FLOAT64, dtype_float64);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_COMPLEX64 == (int)ME_COMPLEX64, dtype_complex64);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_COMPLEX128 == (int)ME_COMPLEX128, dtype_complex128);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_STRING == (int)ME_STRING, dtype_string);
B2ND_STATIC_ASSERT((int)B2ND_DTYPE_BYTES == (int)ME_BYTES, dtype_bytes);
B2ND_STATIC_ASSERT((int)B2ND_FP_INVALID == (int)ME_FP_INVALID, fp_invalid);
B2ND_STATIC_ASSERT((int)B2ND_FP_DIVIDE == (int)ME_FP_DIVIDE, fp_divide);
B2ND_STATIC_ASSERT((int)B2ND_FP_OVERFLOW == (int)ME_FP_OVERFLOW, fp_overflow);
B2ND_STATIC_ASSERT((int)B2ND_FP_UNDERFLOW == (int)ME_FP_UNDERFLOW, fp_underflow);

const char b2nd_numeric_kinds[] = " biiiiuuuuffcc";

size_t b2nd_numeric_width(int dtype) {
  static const uint8_t bytes[] = {0, 1, 1, 2, 4, 8, 1, 2, 4, 8, 4, 8, 8, 16};
  return (unsigned)dtype < sizeof(bytes) ? bytes[dtype] : 0;
}

size_t b2nd_storage_width(unsigned t, char *kind) {
  if (t == B2ND_SORT_LONGDOUBLE) { *kind = 'f'; return sizeof(long double); }
  if (t == B2ND_SORT_CLONGDOUBLE) { *kind = 'c'; return (2*sizeof(long double)); }
  if (t == B2ND_SORT_FLOAT16) { *kind = 'f'; return 2; }
  size_t w = b2nd_numeric_width((int)t);
  if (w) *kind = b2nd_numeric_kinds[t];
  return w;
}

/* For byte and short results, narrow the truncated word as for integer casts. */
static uint64_t truncate_word(long double value, char kind, int width, unsigned *flags) {
  bool sign = width < 4 || kind == 'i';
  int bits = width < 4 ? 32 : width * 8;
  long double limit = sign ? (bits == 32 ? 0x1p31L : 0x1p63L) : (bits == 32 ? 0x1p32L : 0x1p64L);
  value = truncl(value);
  if (value >= (sign ? -limit : 0) && value < limit) {
    /* A speculative unsigned conversion of a negative lane would raise FE_INVALID. */
    uint64_t magnitude = (uint64_t)fabsl(value);
    return value < 0 ? 0 - magnitude : magnitude;
  }
  *flags |= ME_FP_INVALID;
  if (isnan(value)) return 0;
  if (value < 0) return sign ? UINT64_C(1) << (bits - 1) : 0;
  return UINT64_MAX >> (64 - bits + sign);
}

/* Load a whole group before storing so in-place casts also vectorize. */
bool b2nd_cast_numeric(const uint8_t *src, uint8_t *dst, size_t count, char kind, int width,
                       char target, int dest_width) {
#define CAST(S, D, expr) do { \
    bool reverse = src == dst && sizeof(S) < sizeof(D); \
    size_t j = 0; \
    for (; count - j >= 8; j += 8) { \
      size_t i = reverse ? count - j - 8 : j; \
      S a[8]; D b[8]; \
      memcpy(a, src + i*sizeof(S), sizeof(a)); \
      for (int k = 0; k < 8; k++) { S x = a[k]; b[k] = (D)(expr); } \
      memcpy(dst + i*sizeof(D), b, sizeof(b)); \
    } \
    for (; j < count; ++j) { \
      size_t i = reverse ? count - 1 - j : j; \
      S x; memcpy(&x, src + i*sizeof(S), sizeof(S)); \
      D y = (D)(expr); memcpy(dst + i*sizeof(D), &y, sizeof(D)); \
    } \
    return true; \
  } while (0)
#define AS_REAL(S) do { if (dest_width == 4) CAST(S, float, x); CAST(S, double, x); } while (0)
  if (target == 'f' && (dest_width == 4 || dest_width == 8)) {
    if (kind == 'b' && width == 1) {
      if (dest_width == 4) CAST(uint8_t, float, x != 0);
      CAST(uint8_t, double, x != 0);
    }
    if (kind == 'f' && width == 4) AS_REAL(float);
    if (kind == 'f' && width == 8) AS_REAL(double);
    if (kind == 'i') {
      if (width == 1) AS_REAL(int8_t);
      if (width == 2) AS_REAL(int16_t);
      if (width == 4) AS_REAL(int32_t);
      if (width == 8) AS_REAL(int64_t);
    }
    if (kind == 'u') {
      if (width == 1) AS_REAL(uint8_t);
      if (width == 2) AS_REAL(uint16_t);
      if (width == 4) AS_REAL(uint32_t);
      if (width == 8) AS_REAL(uint64_t);
    }
  }
#undef AS_REAL
  /* The scalar path handles saturation and non-finite values. */
#define AS_WORD(S) do { \
    unsigned invalid = 0; \
    for (size_t j = 0; j < count; ++j) { \
      S x; (memcpy)(&x, src + j*sizeof(S), sizeof(S)); \
      invalid |= (unsigned)!((x >= -0x1p31f) & (x < 0x1p31f)); \
    } \
    if (invalid) return false; \
    if (dest_width == 1) CAST(S, uint8_t, (int32_t)x); \
    if (dest_width == 2) CAST(S, uint16_t, (int32_t)x); \
    CAST(S, int32_t, x); \
  } while (0)
  if (kind == 'f' && ((target == 'i' && dest_width <= 4) || (target == 'u' && dest_width < 4))) {
    if (width == 4) AS_WORD(float);
    if (width == 8) AS_WORD(double);
  }
#undef AS_WORD
#undef CAST
  return false;
}

/* Widen backwards or narrow forwards in the same allocation. */
unsigned b2nd_convert_panel(uint8_t *panel, size_t count, char kind, int width, bool swap,
                            char target, int dest_width, bool conjugate) {
  unsigned flags = 0;
  int component = kind == 'c' ? width / 2 : width;
  if (swap && component > 1) {
    for (size_t i = 0; i < count * width; i += component)
      for (int j = 0; j < component / 2; j++) {
        uint8_t tmp = panel[i + j];
        panel[i + j] = panel[i + component - 1 - j];
        panel[i + component - 1 - j] = tmp;
      }
  }
  if (kind == target && width == dest_width) {
    if (!conjugate || kind != 'c') return 0;
    for (size_t i = 1; i < 2 * count; i += 2) {
      if (width == 8) ((float *)panel)[i] = -((float *)panel)[i];
      else if (width == 16) ((double *)panel)[i] = -((double *)panel)[i];
      else ((long double *)panel)[i] = -((long double *)panel)[i];
    }
    return 0;
  }
  if (b2nd_cast_numeric(panel, panel, count, kind, width, target, dest_width)) return 0;
  bool integer = kind == 'i' || kind == 'u' || kind == 'b';
  bool to_integer = target == 'i' || target == 'u';
  for (size_t lane = 0; lane < count; lane++) {
    size_t i = width < dest_width ? count - 1 - lane : lane;
    uint8_t *src = panel + i * width;
    uint8_t *dst = panel + i * dest_width;
    long double real = 0, imag = 0;
    uint64_t bits = 0;
    if (integer) {
      if (width == 1) bits = kind == 'i' ? (uint64_t)(int8_t)*src : (kind == 'b' ? !!*src : *src);
      else if (width == 2) {
        uint16_t x; memcpy(&x, src, 2); bits = kind == 'i' ? (uint64_t)(int16_t)x : x;
      } else if (width == 4) {
        uint32_t x; memcpy(&x, src, 4); bits = kind == 'i' ? (uint64_t)(int32_t)x : x;
      } else memcpy(&bits, src, 8);
      if (!to_integer) real = kind == 'i' ? (long double)(int64_t)bits : (long double)bits;
    } else if (component == 2) {
      uint16_t word; memcpy(&word, src, 2);
      if (kind == 'B') {
        uint32_t bits = (uint32_t)word << 16;
        float value; memcpy(&value, &bits, 4); real = value;
      } else real = b2nd_widen_half(word);
    } else if (component == 4) {
      float x[2] = {0}; memcpy(x, src, width); real = x[0]; imag = x[1];
    } else if (component == 8) {
      double x[2] = {0}; memcpy(x, src, width); real = x[0]; imag = x[1];
    } else {
      long double x[2] = {0}; memcpy(x, src, width); real = x[0]; imag = x[1];
    }
    if (to_integer) {
      if (!integer) bits = truncate_word(real, target, dest_width, &flags);
      if (dest_width == 1) *dst = (uint8_t)bits;
      if (dest_width == 2) { uint16_t x = (uint16_t)bits; memcpy(dst, &x, 2); }
      if (dest_width == 4) { uint32_t x = (uint32_t)bits; memcpy(dst, &x, 4); }
      if (dest_width == 8) memcpy(dst, &bits, 8);
      continue;
    }
    if (conjugate && kind == 'c') imag = -imag;
    int part = target == 'c' ? dest_width / 2 : dest_width;
    if (target == 'b') {
      *dst = real != 0 || imag != 0;
    } else if (part == 2) {
      float f = (float)real;
      /* Break false half-way ties introduced by rounding double to float. */
      if (isfinite(f) && f != real) {
        uint32_t word;
        memcpy(&word, &f, 4);
        if (!(word & 1u)) f = nextafterf(f, real > f ? INFINITY : -INFINITY);
      }
      uint16_t h = b2nd_narrow_half(f, &flags);
      memcpy(dst, &h, 2);
    } else if (part == 4) {
      float value = integer && width == 8 ? (kind == 'i' ? (float)(int64_t)bits : (float)bits) : (float)real;
      float x[] = {value, (float)imag}; memcpy(dst, x, dest_width);
    } else if (part == 8) {
      double x[] = {(double)real, (double)imag}; memcpy(dst, x, dest_width);
    } else {
      long double x[] = {real, imag}; memcpy(dst, x, dest_width);
    }
  }
  return flags;
}
